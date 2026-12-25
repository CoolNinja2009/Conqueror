/* disks_care.c: the request `care` of the session (docs/notes/disks-read-protocol.md). ConquerorAdmin.exe only.
 *
 * The care of a disk: TRIM of the free space, defragmentation of a hard disk, the state of a disk (offline, read-only), a drive in a
 * folder, the stop of the motor, the levels of power and noise, the write cache, hibernation, the space of the restore points, and the
 * format of a partition as a Dev Drive (the only one that erases). One of them works at a time. Each one finds its disk by its identity
 * first, as all other changes do. The programs of Windows that do some of the work start with their full path in the system folder. A test
 * disk (the fixture) starts none of them: its log gets the command line. */
#define COBJMACROS
#include "win.h"

#include <winioctl.h>
#include <ntddscsi.h>
#include <shlwapi.h>
#include <wbemidl.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../plat_file.h"
#include "../plat_launch.h"
#include "../plat_proc.h"
#include "../plat_sync.h"
#include "disks_engine.h"

static struct {
    void (*emit)(WdBuf *);
    bool (*forget)(int);
    PlatThread *thread;
    HANDLE stop;
    volatile LONG id, writes;
} C;

#define DEV_DRIVE_LEAST (50ull << 30)

/* ---- the request ------------------------------------------------------------------------------------------------------ */

static bool level_of(const JsonNode *a, const char *key, int *out, WdErr *e) {      /* 0: off. 1 to 254 */
    const JsonNode *n = json_get(a, key);
    *out = -1;
    if (!n) return true;
    double v = n->type == JSON_NUMBER ? n->number : -1;
    if (v != (int)v || v < 0 || v > 254) return wd_fail(e, "protocol", "The level isn't valid.");
    *out = (int)v;
    return true;
}
static bool flag_of(const JsonNode *a, const char *key, int *out, WdErr *e) {
    const JsonNode *n = json_get(a, key);
    *out = -1;
    if (!n) return true;
    if (n->type != JSON_TRUE && n->type != JSON_FALSE) return wd_fail(e, "protocol", "The value isn't valid.");
    *out = n->type == JSON_TRUE;
    return true;
}

/* "D:\\Drives\\Photos": a full path on a drive, without "..", and not the root of the drive. */
static bool folder_ok(const char *s) {
    if (!s || strlen(s) < 4 || strlen(s) > 240 || !isalpha((unsigned char)s[0]) || s[1] != ':' || s[2] != '\\') return false;
    if (strpbrk(s + 2, "/:*?\"<>|") || strstr(s, "\\\\")) return false;
    for (const char *p = strchr(s, '\\'); p; p = strchr(p + 1, '\\')) {
        const char *q = p + 1;
        size_t n = strcspn(q, "\\");
        if (!n || q[n - 1] == '.' || q[n - 1] == ' ') return false;      /* also "." and ".." */
    }
    return true;
}

bool wd_care_read(const JsonNode *o, WdCare *c, WdErr *e) {
    static const struct { const char *word; WdCareDo what; const char *keys; bool part; } all[] = {
        { "trim", WD_CARE_TRIM, "", true }, { "state", WD_CARE_STATE, " offline read_only ", false }, { "sleep", WD_CARE_SLEEP, "", false },
        { "power", WD_CARE_POWER, " apm aam ", false }, { "folder", WD_CARE_FOLDER, " folder on ", true },
        { "defrag", WD_CARE_DEFRAG, "", true }, { "cache", WD_CARE_CACHE, " on ", false }, { "hibernate", WD_CARE_HIBERNATE, " on ", false },
        { "keeps", WD_CARE_KEEPS, "", false }, { "devdrive", WD_CARE_DEVDRIVE, " label ", true },
        { "bitlocker", WD_CARE_BITLOCKER, " step secret id full ", true },
    };
    const JsonNode *a = json_get(o, "args"), *p = json_get(o, "part");
    const char *word = json_get_str(a, "do");
    memset(c, 0, sizeof *c);
    if (!word || !json_get(o, "disk") || !wd_ref_read(json_get(o, "disk"), &c->disk, e)) return e->code ? false : wd_fail(e, "protocol", "The request isn't valid.");
    int k = -1;
    for (int i = 0; i < (int)(sizeof all / sizeof all[0]); i++) if (!strcmp(all[i].word, word)) k = i;
    if (k < 0) return wd_fail(e, "unsupported", "The care isn't known.");
    c->what = all[k].what;
    for (const JsonNode *x = a->child; x; x = x->next) {
        char key[40];
        snprintf(key, sizeof key, " %s ", x->key ? x->key : "");
        if (strcmp(key, " do ") && !strstr(all[k].keys, key)) return wd_fail(e, "protocol", "The request has an unknown member.");
    }
    if (all[k].part) {
        double n = json_get_num(p, "number", 0), start = json_get_num(p, "start", -1), length = json_get_num(p, "length", 0);
        if (n < 1 || n > 1000 || start < 0 || length <= 0 || start != (double)(uint64_t)start || length != (double)(uint64_t)length) return wd_fail(e, "protocol", "The partition isn't valid.");
        c->part.number = (int)n;
        c->part.start = (uint64_t)start;
        c->part.length = (uint64_t)length;
    }
    if (!flag_of(a, "offline", &c->offline, e) || !flag_of(a, "read_only", &c->read_only, e) || !flag_of(a, "on", &c->on, e) || !level_of(a, "apm", &c->apm, e) || !level_of(a, "aam", &c->aam, e)) return false;
    if (c->what == WD_CARE_STATE && c->offline < 0 && c->read_only < 0) return wd_fail(e, "protocol", "The request has no state.");
    if (c->what == WD_CARE_HIBERNATE && c->on < 0) return wd_fail(e, "protocol", "The request has no state.");
    if (c->what == WD_CARE_BITLOCKER && !wd_bl_read(a, &c->bl, e)) return false;
    if (c->what == WD_CARE_DEVDRIVE) {
        const char *l = json_get_str(a, "label");
        if (!l || !wd_drive_label_ok(l)) return wd_fail(e, "protocol", "The name isn't valid.");
        snprintf(c->label, sizeof c->label, "%s", l);
    }
    if (c->what == WD_CARE_FOLDER) {
        const char *f = json_get_str(a, "folder");
        if (c->on < 0 || !folder_ok(f)) return wd_fail(e, "protocol", "The folder isn't valid.");
        snprintf(c->folder, sizeof c->folder, "%s", f);
    }
    return true;
}

/* ---- the work ---------------------------------------------------------------------------------------------------------- */

static bool win_fail(WdErr *e, const char *what, DWORD err) {
    return wd_fail(e, err == ERROR_ACCESS_DENIED ? "denied" : err == ERROR_INVALID_FUNCTION || err == ERROR_NOT_SUPPORTED ? "unsupported" : "io", "%s failed (Win32 error %lu).", what, err);
}

/* ---- the programs of Windows ------------------------------------------------------------------------------------------ */

bool wd_drive_label_ok(const char *s) {
    size_t n = s ? strlen(s) : 0;
    if (!n || n > 32 || s[0] == ' ' || s[n - 1] == ' ') return false;
    for (const char *p = s; *p; p++) if (!(isalnum((unsigned char)*p) || *p == ' ' || *p == '-' || *p == '_')) return false;     /* nothing that a command line reads */
    return true;
}

bool wd_care_command(const WdCare *c, char letter, const wchar_t *dir, wchar_t *exe, wchar_t *cmd, int cap) {
    const wchar_t *name = c->what == WD_CARE_TRIM || c->what == WD_CARE_DEFRAG ? L"Defrag.exe" : c->what == WD_CARE_HIBERNATE ? L"powercfg.exe"
                        : c->what == WD_CARE_DEVDRIVE ? L"format.com" : NULL;
    if (!name || swprintf(exe, cap, L"%ls\\%ls", dir, name) < 0) return false;
    if (c->what != WD_CARE_HIBERNATE && !isalpha((unsigned char)letter)) return false;
    int n;
    if (c->what == WD_CARE_TRIM) n = swprintf(cmd, cap, L"\"%ls\" %c: /L", exe, letter);
    else if (c->what == WD_CARE_DEFRAG) n = swprintf(cmd, cap, L"\"%ls\" %c: /O /U", exe, letter);
    else if (c->what == WD_CARE_HIBERNATE) n = swprintf(cmd, cap, L"\"%ls\" /hibernate %ls", exe, c->on ? L"on" : L"off");
    else {
        wchar_t label[40];
        if (!wd_drive_label_ok(c->label) || !MultiByteToWideChar(CP_UTF8, 0, c->label, -1, label, 40)) return false;
        n = swprintf(cmd, cap, L"\"%ls\" %c: /DevDrv /Q /V:\"%ls\" /Y", exe, letter, label);
    }
    return n > 0;
}

/* "Defragmentation:  12% complete". The report before it has lines as "Free space = 3%": they are no progress. */
int wd_defrag_percent(const char *text) {
    int out = -1;
    for (const char *p = strchr(text, '%'); p; p = strchr(p + 1, '%')) {
        const char *q = p, *line = p;
        while (q > text && q[-1] == ' ') q--;
        const char *end = q;
        while (q > text && isdigit((unsigned char)q[-1])) q--;
        while (line > text && line[-1] != '\n' && line[-1] != '\r') line--;
        if (q < end && end - q <= 3 && !memchr(line, '=', (size_t)(p - line)) && atoi(q) <= 100) out = atoi(q);
    }
    return out;
}

/* Ctrl+C to the console of the program, as a person would: it ends its own work. After 20 seconds it ends in any case. */
static void interrupt(PlatProc *p) {
    FreeConsole();
    plat_wait(p, 500);                          /* a program that just started has no console and no handler yet */
    if (AttachConsole(plat_proc_id(p))) {
        SetConsoleCtrlHandler(NULL, TRUE);      /* not this process */
        GenerateConsoleCtrlEvent(CTRL_C_EVENT, 0);
        plat_wait(p, 20000);
        FreeConsole();
        SetConsoleCtrlHandler(NULL, FALSE);
    }
    if (!plat_wait(p, 100)) plat_proc_kill(p, 1);
    plat_wait(p, 5000);
}

bool wd_tool_run(const wchar_t *exe, const wchar_t *cmd, void *stop, void (*part)(const char *, void *), void *user, uint32_t *code, WdErr *e) {
    PlatFile *out_r = NULL, *out_w = NULL, *nul = plat_file_open(L"NUL", PLAT_OPEN_READ | PLAT_SHARE_READ | PLAT_SHARE_WRITE | PLAT_OPEN_INHERIT);
    wchar_t *line = _wcsdup(cmd), *env = wd_engine_env(), dir[MAX_PATH];      /* nothing of the environment of the user goes to a program with rights */
    PlatProc *p = NULL;
    *code = 1;
    if (line && nul && env && GetSystemDirectoryW(dir, MAX_PATH) && plat_pipe(&out_r, &out_w, 1 << 16, false, true)) {
        SetConsoleCtrlHandler(NULL, FALSE);     /* the program inherits this: a parent can have set "no Ctrl+C", and then no stop reaches it */
        /* no input: a question of the program gets its end, and the program stops */
        PlatProcSpec spec = { .exe = exe, .cmdline = line, .cwd = dir, .env = env, .flags = PLAT_PROC_UNICODE_ENV | PLAT_PROC_NO_WINDOW | PLAT_PROC_INHERIT | PLAT_PROC_LOW_PRIORITY,
                              .std_in = nul, .std_out = out_w, .std_err = out_w };
        bool failed = false;
        p = plat_launch_helper(&spec, &failed);
    }
    DWORD err = p ? 0 : GetLastError();
    if (out_w) plat_file_close(out_w);
    if (nul) plat_file_close(nul);
    bool stopped = false;
    for (bool ended = !p; !ended;) {
        ended = plat_wait(p, 100);              /* before the read, so the last output is not lost */
        uint32_t there = 0, got = 0;
        while (plat_pipe_available(out_r, &there) && there) {
            char text[1025];
            if (!plat_file_read(out_r, text, sizeof text - 1, &got) || !got) break;
            text[got] = 0;
            for (uint32_t i = 0; i < got; i++) if (!text[i]) text[i] = ' ';
            if (part) part(text, user);
        }
        if (!ended && stop && WaitForSingleObject(stop, 0) == WAIT_OBJECT_0) { interrupt(p); stopped = true; ended = true; }
    }
    if (p) { uint32_t c = 1; if (plat_proc_exit_code(p, &c)) *code = c; plat_proc_free(p); }
    if (out_r) plat_file_close(out_r);
    free(line);
    free(env);
    if (!p) return wd_fail(e, "engine", "The program of Windows didn't start (Win32 error %lu).", err);
    return !stopped || wd_fail(e, "stopped", "Stopped.");
}

typedef struct Run { int id, percent; } Run;

static void progress(const char *text, void *user) {
    Run *r = user;
    int n = wd_defrag_percent(text);
    if (n < 0 || n == r->percent) return;
    r->percent = n;
    WdBuf b = { 0 };
    wd_put(&b, "{\"id\":%d,\"event\":\"progress\",\"phase\":\"care\",\"done\":%d,\"total\":100}", r->id, n);
    C.emit(&b);
}

/* The program of this care. A test disk starts none: its log gets the command line, without the system folder. */
static bool program(const WdCare *c, char letter, int id, uint32_t *code, WdErr *e) {
    wchar_t dir[MAX_PATH], exe[MAX_PATH + 40], cmd[MAX_PATH + 120];
    UINT n = GetSystemDirectoryW(dir, MAX_PATH);
    if (!n || n >= MAX_PATH || !wd_care_command(c, letter, dir, exe, cmd, MAX_PATH + 40)) return wd_fail(e, "engine", "The command for Windows can't be made.");
    if (wd_fixture()) {
        char text[900], name[600] = "";
        WideCharToMultiByte(CP_UTF8, 0, wcsstr(cmd, L"\" ") ? wcsstr(cmd, L"\" ") + 2 : L"", -1, name, sizeof name - 1, NULL, NULL);
        snprintf(text, sizeof text, "run %ls %s", wcsrchr(exe, L'\\') + 1, name);
        wd_fixture_log(text);
        *code = 0;
        return true;
    }
    Run r = { id, -1 };
    bool ends = c->what == WD_CARE_TRIM || c->what == WD_CARE_DEFRAG;      /* a format never ends half way */
    return wd_tool_run(exe, cmd, ends ? C.stop : NULL, c->what == WD_CARE_DEFRAG ? progress : NULL, &r, code, e);
}

static bool letter_of(const DiskPartInfo *p, WdErr *e) {
    return (strlen(p->mount) == 2 && p->mount[1] == ':') || wd_fail(e, "unsupported", "The partition has no drive letter.");
}

const char *wd_defrag_why(const DiskInfo *d, const DiskPartInfo *p, int seek) {
    if (d->bus == DISK_BUS_NVME || seek == 0) return "Defragmentation is for hard disks. This one has no seek time: run TRIM instead.";
    if (d->removable || d->bus == DISK_BUS_SD || d->bus == DISK_BUS_VIRTUAL) return "Defragmentation is for hard disks that stay in the PC or in a USB case.";
    if (seek < 0) return "Windows doesn't tell what kind of disk this is, so Conqueror doesn't defragment it.";
    if (d->health.level == DISK_HEALTH_FAILING) return "The disk is failing. Copy its files to another disk first.";
    if (d->read_only || d->offline) return "The disk is read-only or offline.";
    if (!p || p->locked || (strcmp(p->fs, "NTFS") && strcmp(p->fs, "FAT32"))) return "Defragmentation is for an open NTFS or FAT32 drive.";
    return NULL;
}

const char *wd_devdrive_why(const DiskInfo *d, const DiskPartInfo *p) {
    bool system = d->system;
    for (int i = 0; i < d->n_parts; i++) system = system || d->parts[i].system;
    if (system) return "This isn't possible on the disk of Windows.";
    if (d->health.level == DISK_HEALTH_FAILING) return "The disk is failing. Copy its files to another disk first.";
    if (d->read_only || d->offline) return "The disk is read-only or offline.";
    if (d->removable || d->bus == DISK_BUS_USB || d->bus == DISK_BUS_SD) return "A Dev Drive stays in the PC. This disk can be removed.";
    if (!p || p->kind != DISK_PART_DATA) return "Select a partition for files.";
    if (p->locked) return "This drive is locked. Unlock it first.";
    if (p->length < DEV_DRIVE_LEAST) return "A Dev Drive needs a partition of 50 GB or more.";
    return NULL;
}

/* ---- the restore points ------------------------------------------------------------------------------------------------ */

static uint64_t number_of(IWbemClassObject *o, const wchar_t *name) {      /* WMI gives 64-bit numbers as text */
    VARIANT v;
    VariantInit(&v);
    uint64_t out = 0;
    if (SUCCEEDED(IWbemClassObject_Get(o, name, 0, &v, NULL, NULL)) && v.vt == VT_BSTR) out = _wcstoui64(v.bstrVal, NULL, 10);
    VariantClear(&v);
    return out;
}

static bool restore_points(uint64_t *used, uint64_t *most, WdErr *e) {
    *used = *most = 0;
    if (wd_fixture()) { wd_fixture_log("keeps"); *used = 5000000000ull; *most = 20000000000ull; return true; }
    IWbemLocator *l = NULL;
    IWbemServices *s = NULL;
    IEnumWbemClassObject *rows = NULL;
    BSTR space = SysAllocString(L"ROOT\\CIMV2"), wql = SysAllocString(L"WQL"), query = SysAllocString(L"SELECT UsedSpace, MaxSpace FROM Win32_ShadowStorage");
    HRESULT r = CoCreateInstance(&CLSID_WbemLocator, NULL, CLSCTX_INPROC_SERVER, &IID_IWbemLocator, (void **)&l);
    if (SUCCEEDED(r)) r = IWbemLocator_ConnectServer(l, space, NULL, NULL, NULL, 0, NULL, NULL, &s);
    if (SUCCEEDED(r)) r = CoSetProxyBlanket((IUnknown *)s, RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, NULL, RPC_C_AUTHN_LEVEL_CALL, RPC_C_IMP_LEVEL_IMPERSONATE, NULL, EOAC_NONE);
    if (SUCCEEDED(r)) r = IWbemServices_ExecQuery(s, wql, query, WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY, NULL, &rows);
    while (SUCCEEDED(r)) {
        IWbemClassObject *o = NULL;
        ULONG got = 0;
        r = IEnumWbemClassObject_Next(rows, 30000, 1, &o, &got);
        if (r != WBEM_S_NO_ERROR || !got) break;
        uint64_t m = number_of(o, L"MaxSpace");
        *used += number_of(o, L"UsedSpace");
        *most = m == UINT64_MAX || *most == UINT64_MAX ? UINT64_MAX : *most + m;
        IWbemClassObject_Release(o);
    }
    if (rows) IEnumWbemClassObject_Release(rows);
    if (s) IWbemServices_Release(s);
    if (l) IWbemLocator_Release(l);
    SysFreeString(space);
    SysFreeString(wql);
    SysFreeString(query);
    return SUCCEEDED(r) || wd_fail(e, "io", "Windows doesn't tell the space of the restore points (0x%lx).", r);
}

/* The program of Windows that does the weekly work too. It writes no file, so a stop can end it at once. */
static bool trim(const WdCare *c, const DiskPartInfo *p, int id, WdErr *e) {
    uint32_t code = 1;
    if (!letter_of(p, e) || !program(c, p->mount[0], id, &code, e)) return false;
    /* 0x8900002A and similar: the hardware has no TRIM */
    return !code || wd_fail(e, code >= 0x89000000u ? "unsupported" : "engine", "The TRIM ended with the code 0x%x.", code);
}

static bool defrag(const WdCare *c, const DiskInfo *d, const DiskPartInfo *p, int id, WdErr *e) {
    int seek = wd_disk_seek(d->number);
    const char *why = wd_defrag_why(d, p, seek);
    if (!why && !wd_fixture()) {                    /* the values of the disk itself, when it gives them */
        DiskHealth h = d->health;
        if (wd_smart_read(d->number, d->bus, &h) && h.level == DISK_HEALTH_FAILING) why = "The disk is failing. Copy its files to another disk first.";
    }
    if (why) return wd_fail(e, "check", "%s", why);
    uint32_t code = 1;
    if (!letter_of(p, e)) return false;
    WdDisk *h = wd_open(d->number, false, e);          /* pins the number of the disk */
    bool ok = h && program(c, p->mount[0], id, &code, e);
    wd_close(h);
    return ok && (!code || wd_fail(e, "engine", "The defragmentation ended with the code 0x%x.", code));
}

static bool hibernate(const WdCare *c, int id, WdErr *e) {
    uint32_t code = 1;
    if (!program(c, 0, id, &code, e)) return false;
    return !code || wd_fail(e, "engine", "Windows didn't change hibernation (code %u). Some PCs don't have it.", code);
}

static bool dev_drive(const WdCare *c, WdDisk *h, const WdId *want, const DiskInfo *d, const DiskPartInfo *p, int id, WdErr *e) {
    const char *why = wd_devdrive_why(d, p);
    if (why) return wd_fail(e, "check", "%s", why);
    uint32_t code = 1;
    if (!letter_of(p, e) || !wd_format_ready(h, want, &c->part, p->mount[0], e) || !program(c, p->mount[0], id, &code, e)) return false;
    if (wd_fixture()) return true;
    wchar_t root[4] = { (wchar_t)p->mount[0], L':', L'\\', 0 }, fs[16] = L"";
    for (int i = 0; i < 25 && !GetVolumeInformationW(root, NULL, 0, NULL, NULL, NULL, fs, 16); i++) Sleep(200);
    if (code) return wd_fail(e, "engine", "The format ended with the code %u. A Dev Drive needs a new Windows 11.", code);
    return !_wcsicmp(fs, L"ReFS") || wd_fail(e, "engine", "The drive doesn't have ReFS after the format.");
}

static bool in_folder(const WdCare *c, const wchar_t *volume, WdErr *e) {
    wchar_t dir[260], there[64] = L"", root[4], fs[32] = L"";
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, c->folder, -1, dir, 250);
    if (n < 5) return wd_fail(e, "protocol", "The folder isn't valid.");
    if (dir[n - 2] != L'\\') { dir[n - 1] = L'\\'; dir[n] = 0; }
    if (!c->on) {
        if (!GetVolumeNameForVolumeMountPointW(dir, there, 64) || _wcsicmp(there, volume)) return wd_fail(e, "changed", "The folder doesn't show this drive.");
        return DeleteVolumeMountPointW(dir) || win_fail(e, "The change of the folder", GetLastError());
    }
    swprintf(root, 4, L"%c:\\", dir[0]);
    if (GetDriveTypeW(root) != DRIVE_FIXED || !GetVolumeInformationW(root, NULL, 0, NULL, NULL, NULL, fs, 32) || _wcsicmp(fs, L"NTFS")) return wd_fail(e, "folder", "The folder isn't on a local NTFS drive.");
    DWORD attr = GetFileAttributesW(dir);
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY) || (attr & FILE_ATTRIBUTE_REPARSE_POINT)) return wd_fail(e, "folder", "The folder isn't a usual folder.");
    if (!PathIsDirectoryEmptyW(dir)) return wd_fail(e, "folder", "The folder isn't empty.");
    return SetVolumeMountPointW(dir, volume) || win_fail(e, "The change of the folder", GetLastError());
}

typedef struct Ata { uint8_t command, feature, count; uint8_t *in; } Ata;      /* in: 512 bytes from the disk, or NULL */

static bool ata(HANDLE h, const Ata *a, bool usb) {
    DWORD got = 0;
    if (!usb) {
        struct { ATA_PASS_THROUGH_EX p; uint8_t data[512]; } b;
        memset(&b, 0, sizeof b);
        b.p.Length = sizeof b.p;
        b.p.AtaFlags = (USHORT)(ATA_FLAGS_DRDY_REQUIRED | (a->in ? ATA_FLAGS_DATA_IN : 0));
        b.p.DataTransferLength = a->in ? 512 : 0;
        b.p.DataBufferOffset = a->in ? (ULONG_PTR)((uint8_t *)b.data - (uint8_t *)&b) : 0;
        b.p.TimeOutValue = 30;
        b.p.CurrentTaskFile[0] = a->feature;
        b.p.CurrentTaskFile[1] = a->count;
        b.p.CurrentTaskFile[5] = 0xA0;
        b.p.CurrentTaskFile[6] = a->command;
        DWORD len = a->in ? sizeof b : sizeof b.p;
        if (DeviceIoControl(h, IOCTL_ATA_PASS_THROUGH, &b, len, &b, len, &got, NULL) && !(b.p.CurrentTaskFile[6] & 1)) {
            if (a->in) memcpy(a->in, b.data, 512);
            return true;
        }
    }
    struct { SCSI_PASS_THROUGH p; DWORD align; uint8_t sense[32]; uint8_t data[512]; } s;
    memset(&s, 0, sizeof s);
    s.p.Length = sizeof s.p;
    s.p.CdbLength = 16;
    s.p.SenseInfoLength = sizeof s.sense;
    s.p.SenseInfoOffset = (ULONG)((uint8_t *)s.sense - (uint8_t *)&s);
    s.p.DataIn = a->in ? SCSI_IOCTL_DATA_IN : SCSI_IOCTL_DATA_UNSPECIFIED;
    s.p.DataTransferLength = a->in ? 512 : 0;
    s.p.DataBufferOffset = (ULONG_PTR)((uint8_t *)s.data - (uint8_t *)&s);
    s.p.TimeOutValue = 30;
    s.p.Cdb[0] = 0x85;                           /* ATA PASS-THROUGH(16) */
    s.p.Cdb[1] = a->in ? 4 << 1 : 3 << 1;
    s.p.Cdb[2] = a->in ? 0x0E : 0;
    s.p.Cdb[4] = a->feature;
    s.p.Cdb[6] = a->in ? 1 : a->count;
    s.p.Cdb[13] = 0xA0;
    s.p.Cdb[14] = a->command;
    if (!DeviceIoControl(h, IOCTL_SCSI_PASS_THROUGH, &s, sizeof s, &s, sizeof s, &got, NULL) || s.p.ScsiStatus) return false;
    if (a->in) memcpy(a->in, s.data, 512);
    return !a->in || s.p.DataTransferLength == 512;
}

/* The levels of IDENTIFY DEVICE. -1: the disk has no such level. 0: it is off. */
void wd_care_levels(const uint8_t id[512], int *apm, int *aam) {
    #define WORD_AT(n) ((unsigned)id[(n) * 2] | (unsigned)id[(n) * 2 + 1] << 8)
    bool known = (WORD_AT(83) & 0xC000) == 0x4000;
    *apm = known && (WORD_AT(83) & 1u << 3) ? (WORD_AT(86) & 1u << 3 ? (int)(WORD_AT(91) & 0xFF) : 0) : -1;
    *aam = known && (WORD_AT(83) & 1u << 9) ? (WORD_AT(86) & 1u << 9 ? (int)(WORD_AT(94) & 0xFF) : 0) : -1;
    if (*apm > 254) *apm = -1;
    if (*aam > 254) *aam = -1;
    #undef WORD_AT
}

static bool levels(WdCare *c, HANDLE h, bool usb, WdErr *e) {
    uint8_t id[512];
    int apm, aam;
    if (!ata(h, &(Ata){ 0xEC, 0, 0, id }, usb)) return wd_fail(e, "unsupported", "The disk doesn't tell its levels.");
    wd_care_levels(id, &apm, &aam);
    if ((c->apm >= 0 && apm < 0) || (c->aam >= 0 && aam < 0)) return wd_fail(e, "unsupported", "The disk doesn't have this level.");
    if (c->apm >= 0 && !ata(h, &(Ata){ 0xEF, c->apm ? 0x05 : 0x85, (uint8_t)c->apm, NULL }, usb)) return wd_fail(e, "io", "The disk refused the power level.");
    if (c->aam >= 0 && !ata(h, &(Ata){ 0xEF, c->aam ? 0x42 : 0xC2, (uint8_t)c->aam, NULL }, usb)) return wd_fail(e, "io", "The disk refused the noise level.");
    if ((c->apm >= 0 || c->aam >= 0) && ata(h, &(Ata){ 0xEC, 0, 0, id }, usb)) wd_care_levels(id, &apm, &aam);
    c->apm = apm;
    c->aam = aam;
    return true;
}

/* First all bytes in its cache go to the disk, then the motor stops. The next access starts it again. */
static bool sleep_now(HANDLE h, bool usb, WdErr *e) {
    struct { SCSI_PASS_THROUGH p; DWORD align; uint8_t sense[32]; } s;
    for (int i = 0; i < 2; i++) {
        DWORD got = 0;
        memset(&s, 0, sizeof s);
        s.p.Length = sizeof s.p;
        s.p.CdbLength = i ? 6 : 10;
        s.p.SenseInfoLength = sizeof s.sense;
        s.p.SenseInfoOffset = (ULONG)((uint8_t *)s.sense - (uint8_t *)&s);
        s.p.DataIn = SCSI_IOCTL_DATA_UNSPECIFIED;
        s.p.TimeOutValue = 60;
        s.p.Cdb[0] = i ? 0x1B : 0x35;            /* START STOP UNIT with START 0; SYNCHRONIZE CACHE */
        bool ok = DeviceIoControl(h, IOCTL_SCSI_PASS_THROUGH, &s, sizeof s, &s, sizeof s, &got, NULL) && !s.p.ScsiStatus;
        if (i && !ok && !ata(h, &(Ata){ 0xE0, 0, 0, NULL }, usb)) return wd_fail(e, "unsupported", "The disk didn't stop its motor.");
    }
    return true;
}

static bool bl_reads(const WdCare *c) { return c->what == WD_CARE_BITLOCKER && (c->bl.step == WD_BL_READ || c->bl.step == WD_BL_KEY); }
/* The rules, on what Windows says now. */
static bool permitted(const WdCare *c, const DiskList *l, const DiskInfo *d, const DiskPartInfo *p, const WdId *id, WdErr *e) {
    bool system = d->system, state = c->what == WD_CARE_STATE, on = c->what == WD_CARE_FOLDER && c->on == 1;
    for (int i = 0; i < d->n_parts; i++) system = system || d->parts[i].system;
    if (c->part.number && !p) return wd_fail(e, "identity", "The partition changed.");
    bool only = c->what == WD_CARE_POWER || c->what == WD_CARE_SLEEP || c->what == WD_CARE_HIBERNATE || (c->what == WD_CARE_CACHE && c->on < 0) || bl_reads(c);
    if (!only && (!wd_no_twin(l, d, e) || !wd_no_journal(id, e))) return false;
    if (system && (state || c->what == WD_CARE_SLEEP || (c->what == WD_CARE_FOLDER && p->system))) return wd_fail(e, "check", "The disk has the running Windows.");
    /* a disk of a pool or a dynamic disk: Windows can lose the volumes of the other disks too. The way back stays open */
    if (d->style == DISK_OTHER && (c->what == WD_CARE_DEVDRIVE || (state && (c->offline == 1 || c->read_only == 1)))) return wd_can(DISK_NOT_STYLE, e);
    if ((c->what == WD_CARE_DEVDRIVE || (state && c->offline == 1)) && wd_reader_uses(d->number)) return wd_fail(e, "busy", "A read of this disk is in work.");
    if ((on || c->what == WD_CARE_BITLOCKER) && p->kind != DISK_PART_DATA) return wd_can(DISK_NOT_KIND, e);
    return !((on || c->what == WD_CARE_TRIM || c->what == WD_CARE_DEFRAG || c->what == WD_CARE_DEVDRIVE) && p->locked) || wd_can(DISK_NOT_LOCKED, e);
}

static bool work_locked(WdCare *c, int request, WdErr *e) {
    uint32_t err = 0;
    const DiskInfo *d = NULL;
    const DiskPartInfo *p = NULL;
    WdId id;
    if (c->what == WD_CARE_KEEPS) return restore_points(&c->used, &c->most, e);
    DiskList *l = wd_list(&err);
    if (!l) return wd_fail(e, "engine", "The disks can't be read (Win32 error %u).", err);
    bool ok = wd_same_disk(l, &c->disk, &d, &id, e);
    bool usb = ok && d->bus == DISK_BUS_USB;
    for (int i = 0; ok && i < d->n_parts; i++)
        if (c->part.number && d->parts[i].number == c->part.number && d->parts[i].start == c->part.start && d->parts[i].length == c->part.length) p = &d->parts[i];
    if (ok) ok = permitted(c, l, d, p, &id, e);
    if (ok && c->what == WD_CARE_TRIM) ok = trim(c, p, request, e);
    else if (ok && c->what == WD_CARE_DEFRAG) ok = defrag(c, d, p, request, e);
    else if (ok && c->what == WD_CARE_HIBERNATE) ok = hibernate(c, request, e);
    else if (ok) {
        bool write = c->what != WD_CARE_FOLDER && c->what != WD_CARE_DEVDRIVE && c->what != WD_CARE_BITLOCKER;
        WdDisk *h = wd_open(c->disk.number, write, e);
        wchar_t volume[64];
        if (!h || !wd_prove(h, &id, e)) ok = false;
        else if (c->what == WD_CARE_STATE) ok = wd_state(h, &id, c->offline, c->read_only, e);
        else if (c->what == WD_CARE_CACHE) ok = wd_cache(h, &id, c->on, &c->on, e);
        else if (c->what == WD_CARE_DEVDRIVE) ok = dev_drive(c, h, &id, d, p, request, e);
        else if (c->what == WD_CARE_BITLOCKER) {
            ok = wd_volume_at(h, &c->part, volume, e);
            if (ok && wd_fixture()) wd_fixture_log("bitlocker");
            else if (ok) ok = wd_bl_run(volume, &c->bl, e);
        }
        else if (c->what == WD_CARE_FOLDER) ok = wd_volume_at(h, &c->part, volume, e) && (wd_fixture() || in_folder(c, volume, e));
        else {
            wchar_t path[64];
            swprintf(path, 64, L"\\\\.\\PhysicalDrive%d", c->disk.number);
            /* these requests need write access on the handle. None of them writes a sector. h pins the number of the disk */
            HANDLE raw = wd_fixture() ? INVALID_HANDLE_VALUE : CreateFileW(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
            if (raw == INVALID_HANDLE_VALUE) ok = wd_fixture() ? wd_fail(e, "unsupported", "The test disk has no motor.") : win_fail(e, "The open of the disk", GetLastError());
            else {
                ok = c->what == WD_CARE_SLEEP ? sleep_now(raw, usb, e) : levels(c, raw, usb, e);
                CloseHandle(raw);
            }
        }
        wd_close(h);
    }
    plat_disks_free(l);
    return ok;
}

/* No care while a job is in work, also a job of another window: it can use this disk, or the folder for its files can be on it. A job does
 * not start while the care works. */
static bool work(WdCare *c, int request, WdErr *e) {
    if (c->what == WD_CARE_KEEPS || bl_reads(c) || (c->what == WD_CARE_CACHE && c->on < 0) || (c->what == WD_CARE_POWER && c->apm < 0 && c->aam < 0)) return work_locked(c, request, e);      /* it only reads */
    HANDLE lock = wd_job_lock(e);
    if (lock == INVALID_HANDLE_VALUE) return false;
    bool ok = work_locked(c, request, e);
    CloseHandle(lock);
    return ok;
}

typedef struct Job { int id; WdCare c; } Job;

static unsigned care_thread(void *arg) {
    Job *j = arg;
    WdErr e = { 0 };
    WdBuf b = { 0 };
    bool com = plat_thread_os_begin(PLAT_APARTMENT_MULTI);
    bool ok = work(&j->c, j->id, &e);
    if (com) plat_thread_os_end();
    if (ok) {
        wd_put(&b, "{\"id\":%d,\"event\":\"done\"", j->id);
        if (j->c.what == WD_CARE_POWER) wd_put(&b, ",\"apm\":%d,\"aam\":%d", j->c.apm, j->c.aam);
        if (j->c.what == WD_CARE_CACHE) wd_put(&b, ",\"on\":%s", j->c.on ? "true" : "false");
        if (j->c.what == WD_CARE_KEEPS) wd_put(&b, ",\"used\":%llu,\"most\":%lld", (unsigned long long)j->c.used, j->c.most == UINT64_MAX ? -1ll : (long long)j->c.most);
        if (j->c.what == WD_CARE_BITLOCKER) wd_bl_answer(&b, &j->c.bl);
        wd_put(&b, "}");
    } else if (!strcmp(e.code, "stopped")) wd_put(&b, "{\"id\":%d,\"event\":\"stopped\"}", j->id);
    else wd_error_line(&b, j->id, &e);
    int id = j->id;
    SecureZeroMemory(j, sizeof *j);                     /* a password and recovery keys */
    free(j);
    InterlockedExchange(&C.writes, 0);
    InterlockedExchange(&C.id, 0);
    if (C.forget(id)) C.emit(&b); else wd_buf_free(&b);
    return 0;
}

void wd_care_init(void (*emit)(WdBuf *), bool (*forget)(int)) {
    memset(&C, 0, sizeof C);
    C.emit = emit;
    C.forget = forget;
    C.stop = CreateEventW(NULL, TRUE, FALSE, NULL);
}
bool wd_care_start(int id, const JsonNode *o, WdErr *e) {
    if (C.id) return wd_fail(e, "busy", "Other care of a disk is in work.");
    if (C.thread) { plat_thread_join(C.thread, PLAT_FOREVER); plat_thread_free(C.thread); C.thread = NULL; }
    Job *j = calloc(1, sizeof *j);
    if (!j) return wd_fail(e, "engine", "Not enough memory.");
    j->id = id;
    if (!wd_care_read(o, &j->c, e)) { SecureZeroMemory(j, sizeof *j); free(j); return false; }
    ResetEvent(C.stop);
    InterlockedExchange(&C.writes, j->c.what == WD_CARE_DEFRAG || j->c.what == WD_CARE_DEVDRIVE);
    InterlockedExchange(&C.id, id);
    C.thread = plat_thread_start(care_thread, j);
    if (C.thread) return true;
    InterlockedExchange(&C.id, 0);
    InterlockedExchange(&C.writes, 0);
    SecureZeroMemory(j, sizeof *j);
    free(j);
    return wd_fail(e, "engine", "Not enough memory.");
}
bool wd_care_writes(void) { return C.writes != 0; }
bool wd_care_stop(int id) {
    if (C.id != id) return false;
    SetEvent(C.stop);
    return true;
}
void wd_care_end(void) {
    if (C.stop) SetEvent(C.stop);
    if (C.thread) { plat_thread_join(C.thread, PLAT_FOREVER); plat_thread_free(C.thread); }
    if (C.stop) CloseHandle(C.stop);
    memset(&C, 0, sizeof C);
}
