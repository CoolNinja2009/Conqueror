/* disks_care.c: the request `care` of the session (docs/notes/disks-read-protocol.md). ConquerorAdmin.exe only.
 *
 * The care of a disk changes no file and no partition: TRIM of the free space, the state of a disk (offline, read-only), a drive in a
 * folder, the stop of the motor, and the levels of power and noise of a hard disk. One of them works at a time. Each one finds its disk by
 * its identity first, as all other changes do. */
#include "win.h"

#include <winioctl.h>
#include <ntddscsi.h>
#include <shlwapi.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../plat_sync.h"
#include "disks_engine.h"

static struct {
    void (*emit)(WdBuf *);
    bool (*forget)(int);
    PlatThread *thread;
    HANDLE stop;
    volatile LONG id;
} C;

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
    };
    const JsonNode *a = json_get(o, "args"), *p = json_get(o, "part");
    const char *word = json_get_str(a, "do");
    memset(c, 0, sizeof *c);
    if (!word || !json_get(o, "disk") || !wd_ref_read(json_get(o, "disk"), &c->disk, e)) return e->code ? false : wd_fail(e, "protocol", "The request isn't valid.");
    int k = -1;
    for (int i = 0; i < 5; i++) if (!strcmp(all[i].word, word)) k = i;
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

/* The program of Windows that does the weekly work too. It writes no file, so a stop can end it at once. */
static bool trim(const DiskInfo *d, const DiskPartInfo *p, WdErr *e) {
    wchar_t sys[MAX_PATH], exe[MAX_PATH + 20], cmd[MAX_PATH + 60];
    if (strlen(p->mount) != 2 || p->mount[1] != ':') return wd_fail(e, "unsupported", "The partition has no drive letter.");
    if (wd_fixture_trim(d->number, p->mount)) return true;
    UINT n = GetSystemDirectoryW(sys, MAX_PATH);
    if (!n || n >= MAX_PATH) return wd_fail(e, "engine", "Windows has no system folder.");
    swprintf(exe, MAX_PATH + 20, L"%ls\\Defrag.exe", sys);
    swprintf(cmd, MAX_PATH + 60, L"\"%s\" %c: /L", exe, p->mount[0]);
    STARTUPINFOW si = { sizeof si };
    PROCESS_INFORMATION pi;
    wchar_t *env = wd_engine_env();                  /* nothing of the environment of the user goes to a program with rights */
    if (!env) return wd_fail(e, "engine", "Windows has no system folder.");
    BOOL started = CreateProcessW(exe, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS | CREATE_UNICODE_ENVIRONMENT, env, sys, &si, &pi);
    DWORD err = GetLastError();
    free(env);
    if (!started) return win_fail(e, "The start of the TRIM", err);
    HANDLE w[2] = { pi.hProcess, C.stop };
    DWORD code = 1, r = WaitForMultipleObjects(2, w, FALSE, INFINITE);
    if (r != WAIT_OBJECT_0) { TerminateProcess(pi.hProcess, 1); WaitForSingleObject(pi.hProcess, 5000); }
    else GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (r != WAIT_OBJECT_0) return wd_fail(e, "stopped", "Stopped.");
    /* 0x8900002A and similar: the hardware has no TRIM */
    return !code || wd_fail(e, code >= 0x89000000u ? "unsupported" : "engine", "The TRIM ended with the code 0x%lx.", code);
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

/* The rules, on what Windows says now. */
static bool permitted(const WdCare *c, const DiskList *l, const DiskInfo *d, const DiskPartInfo *p, const WdId *id, WdErr *e) {
    bool system = d->system, state = c->what == WD_CARE_STATE, on = c->what == WD_CARE_FOLDER && c->on == 1;
    for (int i = 0; i < d->n_parts; i++) system = system || d->parts[i].system;
    if (c->part.number && !p) return wd_fail(e, "identity", "The partition changed.");
    if (c->what != WD_CARE_POWER && c->what != WD_CARE_SLEEP && (!wd_no_twin(l, d, e) || !wd_no_journal(id, e))) return false;
    if (system && (state || c->what == WD_CARE_SLEEP || (c->what == WD_CARE_FOLDER && p->system))) return wd_fail(e, "check", "The disk has the running Windows.");
    /* a disk of a pool or a dynamic disk: Windows can lose the volumes of the other disks too. The way back stays open */
    if (state && d->style == DISK_OTHER && (c->offline == 1 || c->read_only == 1)) return wd_can(DISK_NOT_STYLE, e);
    if (state && c->offline == 1 && wd_reader_uses(d->number)) return wd_fail(e, "busy", "A read of this disk is in work.");
    if (on && p->kind != DISK_PART_DATA) return wd_can(DISK_NOT_KIND, e);
    return !((on || c->what == WD_CARE_TRIM) && p->locked) || wd_can(DISK_NOT_LOCKED, e);
}

static bool work_locked(WdCare *c, WdErr *e) {
    uint32_t err = 0;
    const DiskInfo *d = NULL;
    const DiskPartInfo *p = NULL;
    WdId id;
    DiskList *l = wd_list(&err);
    if (!l) return wd_fail(e, "engine", "The disks can't be read (Win32 error %u).", err);
    bool ok = wd_same_disk(l, &c->disk, &d, &id, e);
    bool usb = ok && d->bus == DISK_BUS_USB;
    for (int i = 0; ok && i < d->n_parts; i++)
        if (c->part.number && d->parts[i].number == c->part.number && d->parts[i].start == c->part.start && d->parts[i].length == c->part.length) p = &d->parts[i];
    if (ok) ok = permitted(c, l, d, p, &id, e);
    if (ok && c->what == WD_CARE_TRIM) ok = trim(d, p, e);
    else if (ok) {
        bool write = c->what != WD_CARE_FOLDER;
        WdDisk *h = wd_open(c->disk.number, write, e);
        wchar_t volume[64];
        if (!h || !wd_prove(h, &id, e)) ok = false;
        else if (c->what == WD_CARE_STATE) ok = wd_state(h, &id, c->offline, c->read_only, e);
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
static bool work(WdCare *c, WdErr *e) {
    if (c->what == WD_CARE_POWER && c->apm < 0 && c->aam < 0) return work_locked(c, e);      /* it only reads */
    HANDLE lock = wd_job_lock(e);
    if (lock == INVALID_HANDLE_VALUE) return false;
    bool ok = work_locked(c, e);
    CloseHandle(lock);
    return ok;
}

typedef struct Job { int id; WdCare c; } Job;

static unsigned care_thread(void *arg) {
    Job *j = arg;
    WdErr e = { 0 };
    WdBuf b = { 0 };
    bool com = plat_thread_os_begin(PLAT_APARTMENT_MULTI);
    bool ok = work(&j->c, &e);
    if (com) plat_thread_os_end();
    if (ok) {
        wd_put(&b, "{\"id\":%d,\"event\":\"done\"", j->id);
        if (j->c.what == WD_CARE_POWER) wd_put(&b, ",\"apm\":%d,\"aam\":%d", j->c.apm, j->c.aam);
        wd_put(&b, "}");
    } else if (!strcmp(e.code, "stopped")) wd_put(&b, "{\"id\":%d,\"event\":\"stopped\"}", j->id);
    else wd_error_line(&b, j->id, &e);
    int id = j->id;
    free(j);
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
    if (!wd_care_read(o, &j->c, e)) { free(j); return false; }
    ResetEvent(C.stop);
    InterlockedExchange(&C.id, id);
    C.thread = plat_thread_start(care_thread, j);
    if (C.thread) return true;
    InterlockedExchange(&C.id, 0);
    free(j);
    return wd_fail(e, "engine", "Not enough memory.");
}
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
