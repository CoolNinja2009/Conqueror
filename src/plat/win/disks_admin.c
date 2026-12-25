/* disks_admin.c: the session of ConquerorAdmin.exe with the Disks view (docs/notes/disks-protocol.md), and the processes of the disk
 * engine. Only `ConquerorAdmin.exe disks <pipe name>` runs it.
 *
 * Two threads: this one reads the requests; the worker does the plans and the jobs, one after the other. `stop`, `status` and `close`
 * have an answer at once.
 *
 * The rules:
 *   - A request has typed values only. This process builds each command line itself, and starts partmove.exe and ssdclone.exe only from
 *     its own folder, by their full path, with an environment that it makes itself.
 *   - A plan is a dry run and changes nothing. It keeps the identity of the disk that this process read. An apply is for the newest
 *     plan, one time. It examines the disk and the rules again from the start and compares all with the plan before it continues.
 *   - A normal process can write to the folder of a per-user installation. So the SHA-256 of the engine is compared right before each
 *     start, and nobody can change the file until the engine ended (wd_engine_open).
 *   - This process holds the disk open while the engine works: Windows then gives the number of the disk to no other disk.
 *   - One job at a time on this PC: a lock file in a folder where only administrators can write or hold it. A named mutex is not enough:
 *     each user can make a mutex with a known name first. The engine keeps the lock too, so it is not free while the engine
 *     works, also when this process ended.
 *   - A job never gets a kill. A stop closes the standard input of the engine, and this process waits for its end. */
#include "win.h"
#include <aclapi.h>
#include <sddl.h>
#include <shlobj.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "disks_engine.h"
#include "disks_wmi.h"
#include "../plat_file.h"
#include "../plat_hash.h"
#include "../plat_launch.h"
#include "../plat_proc.h"
#include "../plat_safety.h"
#include "../plat_sync.h"
#include "../plat_time.h"

enum { QUEUE = 16, ENGINE_LINE = 4 * 1024 * 1024 };

/* What this process found out about a request: the disks and their identities. */
typedef struct Facts {
    DiskList *list;
    const DiskInfo *disk, *target_disk;
    const DiskPartInfo *part;
    WdId id, target;
    WdJournal journal;
    bool has_journal, bad_journal;
} Facts;

typedef struct Plan {
    int number;                   /* 0: none */
    bool can_apply;
    WdReq req;
    WdId id, target;
} Plan;

static struct {
    PlatFile *in, *out;
    PlatLock out_lock;
    PlatLock lock;
    PlatCond cond;
    WdReq queue[QUEUE];
    int n_queue;
    bool working, job, closing;   /* job: an apply is in the queue or in work */
    int job_id;
    bool stop;
    PlatFile *engine_in;          /* the job in work: its end is the stop */
    PlatProc *dry;                /* a dry run in work: a kill is safe */
    bool cancel_dry;
    DiskOp job_op;
    int job_disk, job_part;
    uint64_t job_done, job_total;
    /* only the worker: */
    Plan *plan;
    int plans;
    /* set before the worker starts: */
    wchar_t dir[1024], journal[1100], log[1100], lock_file[1100], partmove[1100], ssdclone[1100];
    HANDLE dir_handles[2];
    WdErr store;                  /* why the folder of the journal cannot be used */
    bool have_partmove, have_ssdclone;
    WdHashes hashes;
} S;

/* ---- output -------------------------------------------------------------------------------------------------------- */

static void emit(WdBuf *b) {
    if (wd_buf_ok(b)) {
        wd_put(b, "\n");
        plat_lock(&S.out_lock);
        size_t at = 0;
        while (at < b->n) {
            uint32_t done = 0;
            if (!plat_file_write(S.out, b->s + at, (uint32_t)(b->n - at), &done) || !done) break;
            at += done;           /* Conqueror is gone: the end of the other pipe stops the job */
        }
        plat_unlock(&S.out_lock);
    }
    wd_buf_free(b);
}

static void emit_error(int id, const WdErr *e) {
    WdBuf b = { 0 };
    wd_error_line(&b, id, e);
    emit(&b);
}

/* The last event of a job. Before it goes out, the session is ready for the next request: Conqueror can send it at once. */
static void emit_last(WdBuf *b) {
    plat_lock(&S.lock);
    S.job = S.stop = false;
    S.job_id = 0;
    S.job_done = S.job_total = 0;
    plat_unlock(&S.lock);
    emit(b);
}

static void job_error(int id, const WdErr *e) {
    WdBuf b = { 0 };
    wd_error_line(&b, id, e);
    emit_last(&b);
}

/* ---- the folder of the journal ------------------------------------------------------------------------------------- */

static bool owner_is_admin(HANDLE h) {
    PSID owner = NULL;
    PSECURITY_DESCRIPTOR sd = NULL;
    if (GetSecurityInfo(h, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION, &owner, NULL, NULL, NULL, &sd)) return false;
    BYTE a[SECURITY_MAX_SID_SIZE], s[SECURITY_MAX_SID_SIZE];
    DWORD na = sizeof a, ns = sizeof s;
    bool ok = owner && CreateWellKnownSid(WinBuiltinAdministratorsSid, NULL, a, &na) && CreateWellKnownSid(WinLocalSystemSid, NULL, s, &ns) &&
              (EqualSid(owner, a) || EqualSid(owner, s));
    LocalFree(sd);
    return ok;
}

/* Opens a folder, or makes it with this security. The handle has no FILE_SHARE_DELETE: nobody can rename or replace the folder while this
 * process runs. */
static HANDLE admin_folder(const wchar_t *path, const wchar_t *sddl, WdErr *e) {
    PSECURITY_DESCRIPTOR sd = NULL;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &sd, NULL)) {
        wd_fail(e, "engine", "The security of the journal folder isn't valid.");
        return INVALID_HANDLE_VALUE;
    }
    SECURITY_ATTRIBUTES sa = { sizeof sa, sd, FALSE };
    bool made = CreateDirectoryW(path, &sa) != 0;
    DWORD err = GetLastError();
    HANDLE h = INVALID_HANDLE_VALUE;
    if (made || err == ERROR_ALREADY_EXISTS) {
        h = CreateFileW(path, READ_CONTROL | WRITE_DAC | FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
        err = GetLastError();
    }
    FILE_ATTRIBUTE_TAG_INFO tag = { 0 };
    if (h == INVALID_HANDLE_VALUE) {
        wd_fail(e, "denied", "The folder %ls can't be used (Win32 error %lu).", path, err);
    } else if (!GetFileInformationByHandleEx(h, FileAttributeTagInfo, &tag, sizeof tag) || !(tag.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
               (tag.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
        wd_fail(e, "denied", "The folder %ls is a link or not a folder. Nothing runs with it.", path);
        CloseHandle(h);
        h = INVALID_HANDLE_VALUE;
    } else if (!owner_is_admin(h)) {
        wd_fail(e, "denied", "The folder %ls doesn't belong to the administrators. Nothing runs with it.", path);
        CloseHandle(h);
        h = INVALID_HANDLE_VALUE;
    } else {
        PACL dacl = NULL;
        BOOL there = FALSE, def = FALSE;
        if (!GetSecurityDescriptorDacl(sd, &there, &dacl, &def) || !there ||
            SetSecurityInfo(h, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, NULL, NULL, dacl, NULL)) {
            wd_fail(e, "denied", "The security of the folder %ls can't be set.", path);
            CloseHandle(h);
            h = INVALID_HANDLE_VALUE;
        }
    }
    LocalFree(sd);
    return h;
}

static void store_open(void) {
    S.dir_handles[0] = S.dir_handles[1] = INVALID_HANDLE_VALUE;
    if (!plat_is_elevated()) {
        DWORD n = 0;
#ifdef CONQUEROR_DEV_TOOLS
        /* tests: a folder of the test. An elevated process never reads the variable. */
        n = GetEnvironmentVariableW(L"CONQUEROR_DISKS_DIR", S.dir, 1000);
#endif
        if (!n || n >= 1000) {
            S.dir[0] = 0;
            wd_fail(&S.store, "denied", "The helper has no administrator rights.");
            return;
        }
    } else {
        PWSTR data = NULL;
        if (FAILED(SHGetKnownFolderPath(&FOLDERID_ProgramData, 0, NULL, &data)) || wcslen(data) > 900) {
            CoTaskMemFree(data);
            wd_fail(&S.store, "engine", "Windows has no folder for the data of all users.");
            return;
        }
        /* administrators and SYSTEM write; users read, so Conqueror can show an interrupted job */
        static const wchar_t sddl[] = L"O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;0x1200a9;;;BU)";
        swprintf(S.dir, 1024, L"%ls\\Conqueror", data);
        CoTaskMemFree(data);
        S.dir_handles[0] = admin_folder(S.dir, sddl, &S.store);
        if (S.dir_handles[0] == INVALID_HANDLE_VALUE) return;
        wcscat(S.dir, L"\\disks");
        S.dir_handles[1] = admin_folder(S.dir, sddl, &S.store);
        if (S.dir_handles[1] == INVALID_HANDLE_VALUE) return;
    }
    swprintf(S.journal, 1100, L"%ls\\partmove.journal", S.dir);
    swprintf(S.log, 1100, L"%ls\\engine.log", S.dir);
    swprintf(S.lock_file, 1100, L"%ls\\job.lock", S.dir);
}

/* The one job on this PC. Users have no access to the file, so no user can hold it. */
void *wd_job_lock(WdErr *e) {
    PSECURITY_DESCRIPTOR sd = NULL;
    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, FALSE };
    if (plat_is_elevated()) {
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"O:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)", SDDL_REVISION_1, &sd, NULL)) {
            wd_fail(e, "engine", "The security of the job lock isn't valid.");
            return INVALID_HANDLE_VALUE;
        }
        sa.lpSecurityDescriptor = sd;
    }
    HANDLE h = CreateFileW(S.lock_file, GENERIC_READ | GENERIC_WRITE, 0, &sa, OPEN_ALWAYS, FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    DWORD err = GetLastError();
    if (sd) LocalFree(sd);
    if (h == INVALID_HANDLE_VALUE) {
        if (err == ERROR_SHARING_VIOLATION) wd_fail(e, "busy", "Another disk job is in work on this PC.");
        else wd_fail(e, "denied", "The job lock can't be opened (Win32 error %lu).", err);
    }
    return h;
}

/* The text of the journal, NULL when none. *bad: it is there and it cannot be read. */
static char *journal_text(bool *bad) {
    *bad = false;
    HANDLE h = CreateFileW(S.journal, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                           FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        *bad = GetLastError() != ERROR_FILE_NOT_FOUND;
        return NULL;
    }
    LARGE_INTEGER size;
    char *b = NULL;
    DWORD got = 0;
    bool ok = GetFileSizeEx(h, &size) && size.QuadPart > 0 && size.QuadPart < 8 * 1024 * 1024 && (b = malloc((size_t)size.QuadPart + 1)) != NULL &&
              ReadFile(h, b, (DWORD)size.QuadPart, &got, NULL) && got == (DWORD)size.QuadPart && !memchr(b, 0, got);
    CloseHandle(h);
    if (!ok) { free(b); *bad = true; return NULL; }
    b[got] = 0;
    return b;
}

static void read_journal(Facts *f) {
    f->has_journal = f->bad_journal = false;
    char *t = journal_text(&f->bad_journal);
    if (t) {
        f->has_journal = wd_journal_parse(t, &f->journal);
        f->bad_journal = !f->has_journal;
    }
    free(t);
}

/* Windows gave the disk another number since the job stopped. The journal has the GUID of the disk, and the disk of the request has it too. */
static bool renumber_journal(int disk, WdErr *e) {
    bool bad = false;
    char *t = journal_text(&bad), *next = t ? wd_journal_renumber(t, disk) : NULL;
    free(t);
    wchar_t tmp[1120];
    swprintf(tmp, 1120, L"%ls.new", S.journal);
    bool ok = false;
    if (next) {
        HANDLE h = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_FLAG_WRITE_THROUGH | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
        DWORD n = (DWORD)strlen(next), done = 0;
        ok = h != INVALID_HANDLE_VALUE && WriteFile(h, next, n, &done, NULL) && done == n && FlushFileBuffers(h);
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
        ok = ok && MoveFileExW(tmp, S.journal, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
        if (!ok) DeleteFileW(tmp);
    }
    free(next);
    return ok || wd_fail(e, "engine", "The journal of the interrupted job can't be changed.");
}

/* ---- the engine ---------------------------------------------------------------------------------------------------- */

/* The environment of the engine. Nothing of the environment of this process goes to it: a user can change that one. */
wchar_t *wd_engine_env(void) {
    wchar_t win[MAX_PATH], sys[MAX_PATH];
    PWSTR data = NULL, files = NULL;
    if (!GetSystemWindowsDirectoryW(win, MAX_PATH) || !GetSystemDirectoryW(sys, MAX_PATH)) return NULL;
    bool ok = SUCCEEDED(SHGetKnownFolderPath(&FOLDERID_ProgramData, 0, NULL, &data)) &&
              SUCCEEDED(SHGetKnownFolderPath(&FOLDERID_ProgramFiles, 0, NULL, &files));
    const size_t cap = 8192;
    wchar_t *b = ok ? calloc(cap, sizeof *b) : NULL;
    if (b) {
        size_t n = 0;
#define ENV(...) do { int k = swprintf(b + n, cap - n - 1, __VA_ARGS__); if (k < 0) { ok = false; k = 0; } n += (size_t)k + 1; } while (0)
        /* in alphabetical order, as CreateProcessW wants it */
        ENV(L"ComSpec=%ls\\cmd.exe", sys);
        ENV(L"DISK_MANAGE_LANG=en");
        ENV(L"PATH=%ls;%ls;%ls\\Wbem;%ls\\WindowsPowerShell\\v1.0", sys, win, sys, sys);
        ENV(L"PATHEXT=.COM;.EXE;.BAT;.CMD");
        ENV(L"ProgramData=%ls", data);
        ENV(L"ProgramFiles=%ls", files);
        ENV(L"PSModulePath=%ls\\WindowsPowerShell\\v1.0\\Modules", sys);
        ENV(L"SystemDrive=%.2ls", win);
        ENV(L"SystemRoot=%ls", win);
        ENV(L"TEMP=%ls\\Temp", win);
        ENV(L"TMP=%ls\\Temp", win);
        ENV(L"windir=%ls", win);
#undef ENV
        if (!ok) { free(b); b = NULL; }
    }
    CoTaskMemFree(data);
    CoTaskMemFree(files);
    return b;
}

/* The engine cannot lock a volume, and tries again for some seconds. A program that only watches the volume loses it here. */
static void release_busy(WdRun *r, WdErr *why) {
    int volume = r->busy;
    r->busy = 0;
    why->code = NULL;
    if (r->dry || !r->disk || wd_release_volume(volume, r->disk->number, why)) return;
    WdErr other = { 0 };
    if (r->target && wd_release_volume(volume, r->target->number, &other)) why->code = NULL;
}

static void engine_lines(PlatFile *f, WdRun *r) {
    WdErr why = { 0 };
    char *b = malloc(ENGINE_LINE);
    size_t n = 0;
    bool skip = false;
    while (b) {
        uint32_t got = 0;
        if (!plat_file_read(f, b + n, (uint32_t)(ENGINE_LINE - 1 - n), &got) || !got) break;
        n += got;
        char *from = b, *end;
        while ((end = memchr(from, '\n', n - (size_t)(from - b))) != NULL) {
            *end = 0;
            if (end > from && end[-1] == '\r') end[-1] = 0;
            WdBuf out = { 0 };
            if (!skip && *from && wd_run_line(r, from, &out)) emit(&out);
            else wd_buf_free(&out);
            if (r->busy) release_busy(r, &why);
            skip = false;
            from = end + 1;
        }
        n -= (size_t)(from - b);
        memmove(b, from, n);
        if (n >= ENGINE_LINE - 1) { n = 0; skip = r->broken = true; }
    }
    /* without memory: take all the output, so the engine does not wait */
    char rest[4096];
    uint32_t got = 0;
    while (!b && plat_file_read(f, rest, sizeof rest, &got) && got) r->broken = true;
    free(b);
    /* the engine knows only that the lock failed */
    if (why.code && r->error.code && !strcmp(r->error.code, "locked")) memcpy(r->error.text, why.text, sizeof why.text);
}

/* Runs the engine and reads its lines until its end. A dry run ends when this process ends; a job never does: when this process goes away,
 * the end of the standard input stops it at a safe place. False: it did not start, r->error says why. */
static bool engine_run(const wchar_t *exe, wchar_t *cmd, HANDLE lock, WdRun *r, uint32_t *code) {
    *code = 1;
    if (!cmd) return wd_fail(&r->error, "protocol", "A value of the request can't go to the engine.");
    wchar_t path[1200];
    HANDLE proved = wd_engine_open(exe, exe == S.ssdclone ? S.hashes.ssdclone : S.hashes.partmove, path, 1200, &r->error);
    if (!proved) return false;
    PlatFile keep = { .h = lock };
    PlatFile *out_r = NULL, *out_w = NULL, *in_r = NULL, *in_w = NULL;
    PlatFile *nul = plat_file_open(L"NUL", PLAT_OPEN_WRITE | PLAT_SHARE_READ | PLAT_SHARE_WRITE | PLAT_OPEN_INHERIT);
    wchar_t *env = wd_engine_env(), dir[MAX_PATH];
    bool ok = nul && env && GetSystemDirectoryW(dir, MAX_PATH) && plat_pipe(&out_r, &out_w, 1 << 16, false, true) &&
              plat_pipe(&in_r, &in_w, 0, true, false);
    PlatProc *p = NULL;
    if (ok) {
        PlatProcSpec spec = { .exe = path, .cmdline = cmd, .cwd = dir, .env = env, .keep = lock ? &keep : NULL,
                              .flags = PLAT_PROC_NO_WINDOW | PLAT_PROC_INHERIT | PLAT_PROC_UNICODE_ENV | (r->dry ? PLAT_PROC_KILL_ON_CLOSE : 0u),
                              .std_in = in_r, .std_out = out_w, .std_err = nul };
        bool create_failed = false;
        p = plat_launch_helper(&spec, &create_failed);
    }
    DWORD err = GetLastError();
    if (out_w) plat_file_close(out_w);
    if (in_r) plat_file_close(in_r);
    if (nul) plat_file_close(nul);
    free(env);
    if (!p) {
        if (in_w) plat_file_close(in_w);
        if (out_r) plat_file_close(out_r);
        CloseHandle(proved);
        return wd_fail(&r->error, "engine", "The disk engine didn't start (Win32 error %lu).", err);
    }
    plat_lock(&S.lock);
    if (r->dry) {
        S.dry = p;
        if (S.cancel_dry) plat_proc_kill(p, 1);
    } else {
        S.engine_in = in_w;
        in_w = NULL;
        if (S.stop) { plat_file_close(S.engine_in); S.engine_in = NULL; }
    }
    plat_unlock(&S.lock);
    engine_lines(out_r, r);
    plat_wait(p, PLAT_FOREVER);
    plat_lock(&S.lock);
    S.dry = NULL;
    if (S.engine_in) { plat_file_close(S.engine_in); S.engine_in = NULL; }
    plat_unlock(&S.lock);
    if (!plat_proc_exit_code(p, code)) *code = 1;
    plat_proc_free(p);
    plat_file_close(out_r);
    if (in_w) plat_file_close(in_w);
    CloseHandle(proved);
    return true;
}

/* An open disk that is the disk of id. Its number stays with it until wd_close. */
static WdDisk *hold_disk(const WdId *id, WdErr *e) {
    WdDisk *d = wd_open(id->number, false, e);
    if (d && wd_prove(d, id, e)) return d;
    wd_close(d);
    return NULL;
}

/* ---- the examination of a request ---------------------------------------------------------------------------------- */

static void facts_free(Facts *f) {
    if (!f) return;
    if (f->list) plat_disks_free(f->list);
    free(f);
}

static const DiskInfo *disk_number(const DiskList *l, int number) {
    for (int i = 0; i < l->count; i++) if (l->disks[i].number == number) return &l->disks[i];
    return NULL;
}

/* The disk of the request, read by this process, with the values that the user saw. */
bool wd_same_disk(const DiskList *l, const WdDiskRef *ref, const DiskInfo **info, WdId *id, WdErr *e) {
    const DiskInfo *d = disk_number(l, ref->number);
    if (!d) return wd_fail(e, "identity", "Disk %d isn't connected.", ref->number);
    if (d->error) return wd_fail(e, d->error == ERROR_ACCESS_DENIED ? "denied" : "io", "Disk %d can't be read (Win32 error %u).", ref->number, d->error);
    WdDisk *h = wd_open(ref->number, false, e);
    bool ok = h && wd_read_id(h, id, e);
    wd_close(h);
    if (!ok) return false;
    const char *diff = wd_id_diff_ref(id, ref);
    if (!diff && strcmp(d->model, ref->model)) diff = "model";
    if (!diff && (strcmp(d->serial, id->serial) || d->size != id->size || d->style != id->style)) diff = "state";     /* it changed in between */
    if (diff) return wd_fail(e, "identity", "Disk %d isn't the disk of the request: the %s is different.", ref->number, diff);
    *info = d;
    return true;
}

bool wd_can(DiskWhyNot why, WdErr *e) {
    switch (why) {
    case DISK_CAN: return true;
    case DISK_NOT_SYSTEM: return wd_fail(e, "check", "The disk has the running Windows.");
    case DISK_NOT_BOOT: return wd_fail(e, "check", "The running Windows starts from this partition or is on it.");
    case DISK_NOT_LOCKED: return wd_fail(e, "locked", "BitLocker locks the partition.");
    case DISK_NOT_STYLE: return wd_fail(e, "unsupported", "The engine can't do this with the partition table of this disk.");
    case DISK_NOT_FS: return wd_fail(e, "unsupported", "The engine can't do this with this file system.");
    case DISK_NOT_KIND: return wd_fail(e, "check", "This kind of partition stays as it is.");
    case DISK_NOT_ROOM: return wd_fail(e, "check", "The disk has no room for this.");
    case DISK_NOT_READONLY: return wd_fail(e, "check", "The disk is read-only or offline.");
    case DISK_NOT_HEALTH: return wd_fail(e, "check", "The disk is failing. A change can be its last work.");
    case DISK_NOT_IDENTITY: return wd_fail(e, "identity", "The disk has no serial number and no GUID, so another disk can look the same.");
    case DISK_NOT_MOVING: return wd_fail(e, "busy", "An interrupted job has to continue first.");
    default: return wd_fail(e, "unsupported", "The engine can't do this here.");
    }
}

/* A disk that this process does not know, or a second disk with the same identity, never gets a write. */
bool wd_no_twin(const DiskList *l, const DiskInfo *mine, WdErr *e) {
    for (int i = 0; i < l->count; i++) {
        const DiskInfo *d = &l->disks[i];
        if (d != mine && d->size == mine->size && !strcmp(d->serial, mine->serial) && !strcmp(d->guid, mine->guid) && !strcmp(d->model, mine->model))
            return wd_fail(e, "identity", "Two disks have the same %s%ssize and model%s. Disconnect one of them.", mine->serial[0] ? "serial number, " : "",
                           mine->guid[0] ? "GUID, " : "", mine->serial[0] || mine->guid[0] ? "" : ", and no serial number or GUID");
    }
    return true;
}

/* An interrupted move has the only copy of some data: its disk waits for its end. A job with a folder for the files has that copy on another
 * disk, and the journal does not name that disk with its identity. So all disks wait. */
bool wd_no_journal(const WdId *id, WdErr *e) {
    Facts *f = calloc(1, sizeof *f);
    if (!f) return wd_fail(e, "engine", "Not enough memory.");
    read_journal(f);
    bool waits = f->bad_journal || (f->has_journal && (f->journal.kind == WD_JOURNAL_STAGE || !strcmp(f->journal.guid, id->guid)));
    free(f);
    return !waits || wd_fail(e, "busy", "An interrupted job has to continue first.");
}

const wchar_t *wd_job_folder(void) { return S.dir; }
const WdErr *wd_store_error(void) { return S.store.code ? &S.store : NULL; }

/* The engine writes a journal for these. It has one file for it, so a job of another disk that waits stops them too. */
static bool has_steps(const WdReq *r) {
    return r->op == DISK_OP_ALLOCATE || r->op == DISK_OP_MOVE || r->op == DISK_OP_SPLIT || r->op == DISK_OP_MERGE || r->op == DISK_OP_CLUSTER ||
           (r->op == DISK_OP_CONVERT_FS && r->stage[0]);
}

/* The folder that holds the files while the partition gets its new file system: empty, on another volume of a disk that can take a write. */
static bool stage_ready(const WdReq *r, const Facts *f, WdErr *e) {
    char drive[3] = { r->stage[0] >= 'a' ? (char)(r->stage[0] - 32) : r->stage[0], ':', 0 };
    for (int i = 0; i < f->list->count; i++) {
        const DiskInfo *d = &f->list->disks[i];
        for (int k = 0; k < d->n_parts; k++) {
            const DiskPartInfo *p = &d->parts[k];
            if (strcmp(p->mount, drive)) continue;
            if (p == f->part) return wd_fail(e, "check", "The folder for the files is on the partition that changes.");
            if (d->read_only || d->offline) return wd_can(DISK_NOT_READONLY, e);
            if (d->health.level == DISK_HEALTH_FAILING) return wd_fail(e, "check", "The disk with the folder for the files is failing.");
            if (p->locked) return wd_can(DISK_NOT_LOCKED, e);
            WdPartRef at = { .number = p->number, .start = p->start, .length = p->length };
            return wd_folder(d->number, &at, r->stage, true, e);
        }
    }
    return wd_fail(e, "check", "The folder for the files isn't on a disk that Conqueror can examine.");
}

static bool folders_ready(const WdReq *r, const Facts *f, WdErr *e) {
    for (int i = 0; i < r->n_folders; i++) if (!wd_folder(f->id.number, &r->part, r->folders[i], false, e)) return false;
    if (r->op == DISK_OP_SPLIT && r->letter[0] && !r->letter[1] && !wd_letter_free(r->letter[0]))
        return wd_fail(e, "check", "The drive letter %s: is in use.", r->letter);
    return !r->stage[0] || stage_ready(r, f, e);
}

/* Reads the disks and applies all rules. A plan and its apply both start with it. NULL and *e when the operation must not run. */
static Facts *examine(const WdReq *r, WdErr *e) {
    if (S.store.code) { *e = S.store; return NULL; }
    Facts *f = calloc(1, sizeof *f);
    if (!f) { wd_fail(e, "engine", "Not enough memory."); return NULL; }
    uint32_t err = 0;
    f->list = wd_list(&err);
    if (!f->list) { wd_fail(e, "engine", "The disks can't be read (Win32 error %u).", err); goto bad; }
    if (!wd_same_disk(f->list, &r->disk, &f->disk, &f->id, e)) goto bad;
    if (r->op == DISK_OP_CLONE) {
        if (!wd_same_disk(f->list, &r->target, &f->target_disk, &f->target, e)) goto bad;
        if (f->target_disk->system) { wd_fail(e, "check", "The target has the running Windows."); goto bad; }
        if (!f->target.serial[0] && !f->target.guid[0]) { wd_can(DISK_NOT_IDENTITY, e); goto bad; }
    }
    if (r->has_part) {
        if (!wd_id_part(&f->id, &r->part)) { wd_fail(e, "identity", "The partition isn't the partition of the request."); goto bad; }
        for (int i = 0; i < f->disk->n_parts; i++)
            if (f->disk->parts[i].number == r->part.number && f->disk->parts[i].start == r->part.start) f->part = &f->disk->parts[i];
        if (!f->part) { wd_fail(e, "identity", "The partition isn't the partition of the request."); goto bad; }
    }
    if (r->from) {
        bool there = false;
        for (int i = 0; i < f->id.n; i++) there = there || (f->id.e[i].number == (uint32_t)r->from && f->id.e[i].start == r->from_start);
        if (!there) { wd_fail(e, "identity", "The second partition isn't the partition of the request."); goto bad; }
    }
    if (r->op != DISK_OP_BACKUP && !wd_no_twin(f->list, r->op == DISK_OP_CLONE ? f->target_disk : f->disk, e)) goto bad;

    /* the rules of the shared model, on what this process read */
    DiskSeg seg = { f->part, r->has_part ? r->part.start : r->offset, r->has_part ? r->part.length : r->size ? r->size : DISK_FREE_MIN, 0, 0 };
    bool in_disk = r->has_part || r->op == DISK_OP_CREATE || r->op == DISK_OP_RESTORE;
    DiskWhyNot why = disk_can(f->disk, in_disk ? &seg : NULL, r->op);
    if (r->op == DISK_OP_REPAIR && why == DISK_NOT_BOOT) {
        wd_fail(e, "check", "Windows runs from this partition, so Windows can repair it only at its next start. Conqueror doesn't order that.");
        goto bad;
    }
    if (!wd_can(why, e)) goto bad;
    if (r->op != DISK_OP_RESUME) {
        DiskRequest q = { .op = r->op, .disk = f->disk, .part = f->part, .target = f->target_disk, .offset = r->offset, .size = r->size,
                          .from = r->from, .full = r->full, .grow = r->grow, .cluster = r->cluster, .n_folders = r->n_folders,
                          .accept_loss = r->accept_loss };
        memcpy(q.folders, r->folders, sizeof q.folders);
        snprintf(q.stage, sizeof q.stage, "%s", r->stage);
        snprintf(q.fs, sizeof q.fs, "%s", r->fs);
        snprintf(q.label, sizeof q.label, "%s", r->label);
        snprintf(q.letter, sizeof q.letter, "%s", r->letter);
        snprintf(q.style, sizeof q.style, "%s", r->style == DISK_MBR ? "mbr" : "gpt");
        snprintf(q.file, sizeof q.file, "%s", r->file);
        char *line = disk_request_json(&q, 1);
        bool ok = line != NULL;
        free(line);
        if (!ok) { wd_fail(e, "check", "The values of the request aren't valid for this disk."); goto bad; }
    }

    read_journal(f);
    bool journal = f->has_journal && r->op != DISK_OP_RESUME;
    if (r->op == DISK_OP_RESUME) {
        if (f->bad_journal) { wd_fail(e, "engine", "The journal of the interrupted job can't be read."); goto bad; }
        if (!f->has_journal) { wd_fail(e, "check", "No interrupted job is on this PC."); goto bad; }
        if (f->journal.kind == WD_JOURNAL_OTHER) { wd_fail(e, "unsupported", "The interrupted job is of another program."); goto bad; }
        if (strcmp(f->journal.guid, f->id.guid)) { wd_fail(e, "identity", "The interrupted job is on another disk."); goto bad; }
        if (f->disk->system && f->journal.kind != WD_JOURNAL_ALLOC) { wd_can(DISK_NOT_SYSTEM, e); goto bad; }
        for (int i = 0; i < f->list->count; i++)
            if (&f->list->disks[i] != f->disk && !strcmp(f->list->disks[i].guid, f->journal.guid)) {
                wd_fail(e, "identity", "Two disks have the GUID of the interrupted job. Disconnect the other one.");
                goto bad;
            }
    } else if (f->bad_journal || (journal && (has_steps(r) || f->journal.kind == WD_JOURNAL_STAGE || !strcmp(f->journal.guid, f->id.guid) ||
                                              (r->op == DISK_OP_CLONE && !strcmp(f->journal.guid, f->target.guid))))) {
        wd_fail(e, "busy", "An interrupted job has to continue first.");
        goto bad;
    }
    if (!folders_ready(r, f, e)) goto bad;
    return f;
bad:
    facts_free(f);
    return NULL;
}

/* label, letter and setup never use the engine; an MBR disk never does. */
static bool is_native(const WdReq *r) {
    return r->op == DISK_OP_LABEL || r->op == DISK_OP_LETTER || r->op == DISK_OP_SETUP ||
           (r->disk.style == DISK_MBR && (r->op == DISK_OP_FORMAT || r->op == DISK_OP_CREATE || r->op == DISK_OP_DELETE || r->op == DISK_OP_RESIZE ||
                                          r->op == DISK_OP_REPAIR));
}

static bool is_long(const WdReq *r) {
    return r->op == DISK_OP_ALLOCATE || r->op == DISK_OP_RESUME || r->op == DISK_OP_CLONE || r->op == DISK_OP_BACKUP || r->op == DISK_OP_RESTORE ||
           (r->op == DISK_OP_FORMAT && r->full) || r->op > DISK_OP_RESUME;       /* move and all operations after it */
}

bool wd_battery_low(int *percent) {
    SYSTEM_POWER_STATUS s;
    if (wd_fixture() || !GetSystemPowerStatus(&s) || s.ACLineStatus != 0 || s.BatteryLifePercent > 100) return false;
    *percent = s.BatteryLifePercent;
    return s.BatteryLifePercent < 50;
}

/* A backup never replaces a file. A name that is not valid counts as a file that is there. */
static bool file_there(const WdReq *r) {
    wchar_t file[1024];
    return !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, r->file, -1, file, 1024) || GetFileAttributesW(file) != INVALID_FILE_ATTRIBUTES;
}

/* The program for a request, or NULL. */
static const wchar_t *program_of(const WdReq *r, WdErr *e) {
    bool clone = r->op == DISK_OP_CLONE;
    if (clone ? S.have_ssdclone : S.have_partmove) return clone ? S.ssdclone : S.partmove;
    wd_fail(e, "unsupported", "%s isn't in the folder of Conqueror.", clone ? "ssdclone.exe" : "partmove.exe");
    return NULL;
}

/* ---- plan ---------------------------------------------------------------------------------------------------------- */

static bool loses_data(const WdReq *r) {
    return r->op == DISK_OP_FORMAT || r->op == DISK_OP_DELETE || r->op == DISK_OP_SETUP || r->op == DISK_OP_CLONE ||
           (r->op == DISK_OP_RESTORE && r->has_part) || (r->op == DISK_OP_CONVERT_FS && r->accept_loss);
}

/* What the check that only reads found: the plan of a repair. */
static void found_check(WdRun *run, WdVerdict v, const char *summary) {
    char text[600];
    if (v == WD_CLEAN) { wd_check(&run->checks, "errors", DISK_CHECK_OK, "Windows found no errors.", NULL); return; }
    snprintf(text, sizeof text, "%s%s%s", v == WD_CLEANUP ? "The file system needs some work, but Windows found no errors."
                                                          : "Windows found errors, or it can't check all of the partition while it is in use.",
             summary[0] ? " " : "", summary);
    wd_check(&run->checks, v == WD_CLEANUP ? "cleanup" : "errors", DISK_CHECK_WARN, text, "Start the repair.");
}

static bool native_plan(const WdReq *r, const Facts *f, WdRun *run, WdErr *e) {
    char text[200];
    int part = r->has_part ? r->part.number : 0;
    if (f->id.n && !f->id.e[0].start && (r->op == DISK_OP_CREATE || r->op == DISK_OP_DELETE || r->op == DISK_OP_RESIZE)) {
        wd_check(&run->checks, "part", DISK_CHECK_FAIL, "The disk has a volume but no partition table.", "Set up the disk first.");
        return true;
    }
    switch (r->op) {
    case DISK_OP_LETTER:
        if (r->letter[0] && !r->letter[1] && !wd_letter_free(r->letter[0]) && !(f->part->mount[0] == r->letter[0] && f->part->mount[1] == ':')) {
            snprintf(text, sizeof text, "The drive letter %s: is in use.", r->letter);
            wd_check(&run->checks, "letter", DISK_CHECK_FAIL, text, "Select another drive letter.");
        }
        break;
    case DISK_OP_CREATE: case DISK_OP_DELETE: {
        int primary = 0;
        bool extended = false;
        for (int i = 0; i < f->id.n; i++) {
            const WdEntry *w = &f->id.e[i];
            uint8_t t = w->type[0];
            bool box = t == 0x05 || t == 0x0F || t == 0x85;
            if (r->op == DISK_OP_CREATE && r->offset < w->start + w->length && w->start < r->offset + r->size)
                wd_check(&run->checks, "place", DISK_CHECK_FAIL, box ? "The place is inside an extended partition." : "The place isn't free.", NULL);
            extended = extended || box;
        }
        for (int i = 0; i < f->disk->n_parts; i++) if (!f->disk->parts[i].logical) primary++;
        if (r->op == DISK_OP_CREATE && primary + extended >= 4)
            wd_check(&run->checks, "slots", DISK_CHECK_FAIL, "The disk already has four primary partitions, the most that MBR permits.", NULL);
        if (r->op == DISK_OP_DELETE && f->part->logical)
            return wd_fail(e, "unsupported", "A partition inside an extended partition can't be deleted here.");
        break;
    }
    case DISK_OP_RESIZE: {
        WdDisk *d = wd_open(r->disk.number, false, e);
        bool ok = d && wd_resize_range(d, &f->id, &r->part, &run->min, &run->max, e);
        wd_close(d);
        if (!ok) return false;
        if (r->size && (r->size < run->min || r->size > run->max))
            wd_check(&run->checks, "size", DISK_CHECK_FAIL, "The size isn't in the range that the partition permits.", "Select a size in the range.");
        if (r->size) wd_step(&run->steps, &run->n_steps, "resize", part, r->part.length, r->size,
                             r->size > r->part.length ? r->size - r->part.length : r->part.length - r->size);
        break;
    }
    case DISK_OP_REPAIR: {
        if (!f->part->mount[0]) {
            wd_check(&run->checks, "letter", DISK_CHECK_FAIL, "Windows can check a partition only when it has a drive letter.", "Give the partition a drive letter.");
            break;
        }
        WdVerdict v = WD_NO_VERDICT;
        WdDisk *d = wd_open(r->disk.number, false, e);
        bool ok = d && wd_chkdsk(d, &f->id, &r->part, false, NULL, &S.cancel_dry, &v, e);
        wd_close(d);
        if (!ok) return false;
        found_check(run, v, "");
        break;
    }
    case DISK_OP_SETUP:
        wd_step(&run->steps, &run->n_steps, "erase", 0, 0, 0, r->disk.size);
        wd_step(&run->steps, &run->n_steps, "create", 1, 1024 * 1024, 1024 * 1024, r->disk.size - 2 * 1024 * 1024);
        wd_step(&run->steps, &run->n_steps, "format", 1, 0, 0, 0);
        break;
    default: break;
    }
    wd_check(&run->checks, "identity", DISK_CHECK_OK, "The disk is the disk of the request.", NULL);
    if (!run->n_steps && r->op != DISK_OP_RESIZE)
        wd_step(&run->steps, &run->n_steps, disk_op_word(r->op), part, r->has_part ? r->part.start : r->offset, r->has_part ? r->part.start : r->offset,
                r->has_part ? r->part.length : r->size);
    return true;
}

/* The second part of the plan of a repair: chkdsk without /f. The caller holds the disk. */
static void look_for_errors(const WdReq *r, const Facts *f, const wchar_t *exe, WdRun *run) {
    WdRun look = { .op = r->op, .id = r->id, .dry = true, .req = r, .disk = &f->id };
    WdPaths paths = { exe, S.journal, S.log };
    wchar_t *cmd = wd_command_check(r, &paths, &f->id);
    uint32_t code = 0;
    if (engine_run(exe, cmd, NULL, &look, &code) && look.has_plan && !look.error.code && look.verdict != WD_NO_VERDICT) found_check(run, look.verdict, look.summary);
    else wd_check(&run->checks, "errors", DISK_CHECK_FAIL, look.error.code ? look.error.text : "Windows didn't check the partition.", NULL);
    free(cmd);
    wd_run_free(&look);
}

static bool engine_plan(const WdReq *r, Facts *f, WdRun *run, WdErr *e) {
    const wchar_t *exe = program_of(r, e);
    if (!exe) return false;
    if (r->op == DISK_OP_RESUME && f->journal.disk != r->disk.number) {
        /* a job of another session can use this journal: change it only with the lock, and read it again first */
        HANDLE lock = wd_job_lock(e);
        if (lock == INVALID_HANDLE_VALUE) return false;
        char guid[sizeof f->journal.guid];
        memcpy(guid, f->journal.guid, sizeof guid);
        read_journal(f);
        bool ok = f->has_journal && !strcmp(guid, f->journal.guid) ? renumber_journal(r->disk.number, e)
                                                                   : wd_fail(e, "check", "The interrupted job changed.");
        CloseHandle(lock);
        if (!ok) return false;
    }
    WdDisk *held = hold_disk(&f->id, e), *held_target = held && r->op == DISK_OP_CLONE ? hold_disk(&f->target, e) : NULL;
    if (!held || (r->op == DISK_OP_CLONE && !held_target)) { wd_close(held); return false; }
    WdPaths paths = { exe, S.journal, S.log };
    bool used = r->op == DISK_OP_CLONE && f->target.n > 0;
    wchar_t *cmd = wd_command(r, &paths, false, &f->id, &f->target, f->disk->system, f->journal.kind == WD_JOURNAL_ALLOC, used);
    uint32_t code = 1;
    bool started = engine_run(exe, cmd, NULL, run, &code);
    free(cmd);
    if (started && r->op == DISK_OP_REPAIR && run->has_dry_run && !run->error.code && !run->checks.failed && !S.cancel_dry) look_for_errors(r, f, exe, run);
    wd_close(held);
    wd_close(held_target);
    if (!started) { *e = run->error; return false; }
    if (S.cancel_dry) return wd_fail(e, "busy", "A newer request ended this plan.");
    if (!run->has_plan || (run->error.code && (!strcmp(run->error.code, "identity") || !strcmp(run->error.code, "denied")))) {
        if (!run->error.code) wd_fail(&run->error, "engine", "The engine ended with the code %u and made no plan.", code);
        *e = run->error;
        return false;
    }
    /* the engine refuses with a message; some of its operations have no check for the reason */
    if (run->error.code && !run->checks.failed) wd_check(&run->checks, "engine", DISK_CHECK_FAIL, run->error.text, NULL);
    if (!run->error.code && (!run->has_dry_run || code || run->broken))
        wd_check(&run->checks, "engine", DISK_CHECK_FAIL, "The engine didn't complete its plan.", NULL);
    if (r->op == DISK_OP_CLONE) {
        wd_check(&run->checks, "target", f->target.n ? DISK_CHECK_WARN : DISK_CHECK_OK,
                 f->target.n ? "The target has partitions. All of them go away before the copy." : "The target is empty.", NULL);
    }
    return true;
}

static void do_plan(const WdReq *r) {
    WdErr e = { 0 };
    WdRun run = { .op = r->op, .id = r->id, .dry = true, .req = r };
    if (S.plan) S.plan->number = 0;              /* also when this plan fails, the plan before is not the newest */
    Facts *f = examine(r, &e);
    bool ok = f != NULL;
    if (ok) {
        run.disk = &f->id;
        run.target = &f->target;
        int percent = 0;
        if (is_long(r) && wd_battery_low(&percent)) {
            char text[120];
            snprintf(text, sizeof text, "The battery has %d%%. This job needs 50%% or a power supply.", percent);
            wd_check(&run.checks, "battery", DISK_CHECK_FAIL, text, "Connect the power supply.");
        }
        if (r->op == DISK_OP_FORMAT && r->full && !strcmp(r->fs, "NTFS")) {
            WdDisk *d = wd_open(r->disk.number, false, &e);
            ok = d != NULL;
            if (d && wd_thin(d))
                wd_check(&run.checks, "full", DISK_CHECK_FAIL, "Windows can't check this disk for bad sectors, because the disk takes its space only when files need it.",
                         "Turn off the check for bad sectors.");
            wd_close(d);
        }
        if (r->op == DISK_OP_BACKUP && file_there(r))
            wd_check(&run.checks, "file", DISK_CHECK_FAIL, "A file with this name is already there.", "Select another name.");
        ok = ok && (is_native(r) ? native_plan(r, f, &run, &e) : engine_plan(r, f, &run, &e));
    }
    WdBuf b = { 0 };
    if (ok) {
        bool range = r->op == DISK_OP_RESIZE && !r->size;
        int number = S.plans + 1;
        wd_put(&b, "{\"event\":\"plan\",\"id\":%d,\"plan\":%d,\"op\":\"%s\",\"loses_data\":%s,\"can_apply\":%s,\"checks\":[%s],\"steps\":[%s]", r->id, number,
               disk_op_word(r->op), loses_data(r) ? "true" : "false", !run.checks.failed && !range ? "true" : "false",
               run.checks.json.s ? run.checks.json.s : "", run.steps.s ? run.steps.s : "");
        if (run.min) wd_put(&b, ",\"min\":%llu", (unsigned long long)run.min);
        if (run.max) wd_put(&b, ",\"max\":%llu", (unsigned long long)run.max);
        if (run.files) wd_put(&b, ",\"files\":%llu,\"bytes\":%llu", (unsigned long long)run.files, (unsigned long long)run.bytes);
        wd_put(&b, "}");
        if (run.checks.json.bad || run.steps.bad || !wd_buf_ok(&b)) ok = wd_fail(&e, "engine", "The plan is too long.");
        if (ok && !S.plan) S.plan = calloc(1, sizeof *S.plan);
        if (ok && !S.plan) ok = wd_fail(&e, "engine", "Not enough memory.");
        if (ok) {
            S.plans = number;
            S.plan->can_apply = !run.checks.failed && !range;
            S.plan->req = *r;
            S.plan->id = f->id;
            S.plan->target = f->target;
            S.plan->number = number;
        }
    }
    if (ok) emit(&b);
    else {
        wd_buf_free(&b);
        emit_error(r->id, &e);
    }
    wd_run_free(&run);
    facts_free(f);
}

/* ---- apply --------------------------------------------------------------------------------------------------------- */

typedef struct Native { int id, step, steps; uint64_t last; } Native;

static void job_progress(uint64_t done, uint64_t total) {
    plat_lock(&S.lock);
    S.job_done = done;
    S.job_total = total;
    plat_unlock(&S.lock);
}

static void native_progress(void *user, const char *phase, uint64_t done, uint64_t total) {
    Native *n = user;
    if (done == n->last) return;
    n->last = done;
    job_progress(done, total);
    WdBuf b = { 0 };
    wd_put(&b, "{\"event\":\"progress\",\"id\":%d,\"phase\":\"%s\",\"step\":%d,\"steps\":%d,\"done\":%llu,\"total\":%llu,\"rate\":0}", n->id, phase, n->step,
           n->steps, (unsigned long long)done, (unsigned long long)total);
    emit(&b);
}

static bool native_job(const WdReq *r, const WdId *id, int job, HANDLE lock, WdErr *e) {
    Native n = { job, r->op == DISK_OP_SETUP ? 3 : r->op == DISK_OP_CREATE ? 2 : 1, r->op == DISK_OP_SETUP ? 3 : r->op == DISK_OP_CREATE ? 2 : 1, UINT64_MAX };
    WdDisk *d = wd_open(r->disk.number, r->op != DISK_OP_LABEL && r->op != DISK_OP_LETTER, e);
    if (!d) return false;
    bool ok = false;
    switch (r->op) {
    case DISK_OP_LABEL: ok = wd_label(d, id, &r->part, r->label, e); break;
    case DISK_OP_LETTER: ok = wd_letter(d, id, &r->part, r->letter, e); break;
    case DISK_OP_FORMAT: ok = wd_format(d, id, &r->part, r->fs, r->label, r->full, r->cluster, native_progress, &n, e); break;
    case DISK_OP_CREATE: ok = wd_create(d, id, r->offset, r->size, r->fs, r->label, r->letter, native_progress, &n, e); break;
    case DISK_OP_DELETE: ok = wd_delete(d, id, &r->part, e); break;
    case DISK_OP_RESIZE: ok = wd_resize(d, id, &r->part, r->size, e); break;
    case DISK_OP_SETUP: ok = wd_setup(d, id, r->style, r->fs, r->label, native_progress, &n, e); break;
    case DISK_OP_REPAIR: {
        WdVerdict v = WD_NO_VERDICT;
        native_progress(&n, "repair", 0, 0);         /* chkdsk tells no progress that this process can read */
        ok = wd_chkdsk(d, id, &r->part, true, lock, NULL, &v, e) && (v != WD_ERRORS || wd_fail(e, "engine", "Windows didn't repair the file system."));
        break;
    }
    default: wd_fail(e, "engine", "This operation has no code here."); break;
    }
    wd_close(d);
    return ok;
}

static bool stopped_now(int id) {
    plat_lock(&S.lock);
    bool stop = S.stop;
    plat_unlock(&S.lock);
    if (stop) {
        WdBuf b = { 0 };
        wd_put(&b, "{\"event\":\"stopped\",\"id\":%d,\"resumable\":false}", id);
        emit_last(&b);
    }
    return stop;
}

/* The job itself. The last event goes out here, after the engine ended. */
static void run_job(const WdReq *r, Facts *f, int id, HANDLE lock) {
    WdErr e = { 0 };
    if (stopped_now(id)) return;                  /* a stop, or the end of the session, during the examination */
    uint64_t t0 = plat_ticks_ms();
    if (is_native(r)) {
        if (native_job(r, &f->id, id, lock, &e)) {
            WdBuf b = { 0 };
            wd_put(&b, "{\"event\":\"done\",\"id\":%d,\"seconds\":%llu}", id, (unsigned long long)((plat_ticks_ms() - t0) / 1000));
            emit_last(&b);
        } else job_error(id, &e);
        return;
    }
    const wchar_t *exe = program_of(r, &e);
    if (!exe) { job_error(id, &e); return; }
    /* open until the end of the engine: the number of each disk stays with it */
    WdDisk *target = NULL, *held = hold_disk(&f->id, &e);
    if (!held) { job_error(id, &e); return; }
    if (r->op == DISK_OP_CLONE) {
        target = wd_open(r->target.number, true, &e);
        WdId *now = malloc(sizeof *now);
        bool ok = target && now && wd_erase(target, &f->target, DISK_GPT, now, &e);
        if (ok) f->target = *now;
        free(now);
        if (!ok) { wd_close(held); wd_close(target); job_error(id, &e); return; }
    }
    /* chkdsk and convert take the volume away from all programs. A program with open files must stop the job, as for a format. */
    if ((r->op == DISK_OP_REPAIR || (r->op == DISK_OP_CONVERT_FS && !r->stage[0])) && !wd_quiet(held, &f->id, &r->part, &e)) {
        wd_close(held);
        job_error(id, &e);
        return;
    }
    if (stopped_now(id)) { wd_close(held); wd_close(target); return; }
    WdPaths paths = { exe, S.journal, S.log };
    WdRun run = { .op = r->op, .id = id, .disk = &f->id, .target = r->op == DISK_OP_CLONE ? &f->target : NULL };
    wchar_t *cmd = wd_command(r, &paths, true, &f->id, &f->target, f->disk->system, f->journal.kind == WD_JOURNAL_ALLOC, false);
    uint32_t code = 1;
    engine_run(exe, cmd, lock, &run, &code);
    free(cmd);
    wd_close(held);
    wd_close(target);
    WdBuf b = { 0 };
    wd_run_end(&run, code, &b);
    emit_last(&b);
    wd_run_free(&run);
}

static void do_apply(const WdReq *a) {
    WdErr e = { 0 };
    Plan *p = S.plan;
    if (!p || !p->number || p->number != a->plan) { wd_fail(&e, "protocol", "The plan isn't the newest plan, or it was used."); job_error(a->id, &e); return; }
    p->number = 0;                                /* one time, also when it fails */
    if (!p->can_apply) { wd_fail(&e, "check", "The plan has a failed check."); job_error(a->id, &e); return; }
    if ((p->req.op == DISK_OP_RESUME) != (a->kind == WD_RESUME)) { wd_fail(&e, "protocol", "The plan is for another request."); job_error(a->id, &e); return; }
    if (stopped_now(a->id)) return;
    int percent = 0;
    if (is_long(&p->req) && wd_battery_low(&percent)) { wd_fail(&e, "check", "The battery has %d%%. Connect the power supply.", percent); job_error(a->id, &e); return; }

    HANDLE lock = S.store.code ? INVALID_HANDLE_VALUE : wd_job_lock(&e);
    if (S.store.code) e = S.store;
    Facts *f = lock != INVALID_HANDLE_VALUE ? examine(&p->req, &e) : NULL;
    if (f) {
        const char *diff = wd_id_diff(&p->id, &f->id);
        bool reads = wd_reader_uses(f->id.number) || (p->req.op == DISK_OP_CLONE && wd_reader_uses(f->target.number));
        if (!diff && p->req.op == DISK_OP_CLONE) diff = wd_id_diff(&p->target, &f->target);
        if (reads) wd_fail(&e, "busy", "A read of this disk is in work.");
        else if (!diff && p->req.op == DISK_OP_BACKUP && file_there(&p->req)) wd_fail(&e, "check", "A file with this name is already there.");
        else if (diff) wd_fail(&e, "identity", "The disk changed after the plan: the %s is different. Nothing was written.", diff);
        else {
            SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED);
            run_job(&p->req, f, a->id, lock);
            SetThreadExecutionState(ES_CONTINUOUS);
        }
    }
    if (e.code) job_error(a->id, &e);
    facts_free(f);
    if (lock != INVALID_HANDLE_VALUE) CloseHandle(lock);
}

/* ---- health and status --------------------------------------------------------------------------------------------- */

static void do_health(const WdReq *r) {
    WdErr e = { 0 };
    uint32_t err = 0;
    DiskList *l = wd_list(&err);
    const DiskInfo *d = l ? disk_number(l, r->disk.number) : NULL;
    if (!d || strcmp(d->serial, r->disk.serial) || d->size != r->disk.size || strcmp(d->model, r->disk.model)) {
        wd_fail(&e, "identity", "Disk %d isn't the disk of the request.", r->disk.number);
        emit_error(r->id, &e);
    } else {
        DiskHealth h = d->health, smart;
        if (!h.detailed && wd_smart_read(d->number, d->bus, &smart)) {
            if (h.level > smart.level) {          /* what Windows says counts too */
                smart.level = h.level;
                memcpy(smart.reason, h.reason, sizeof smart.reason);
            }
            h = smart;
        }
        WdBuf b = { 0 };
        wd_health_line(&b, r->id, &h);
        emit(&b);
    }
    if (l) plat_disks_free(l);
}

static void do_status(int id) {
    WdBuf b = { 0 };
    wd_put(&b, "{\"event\":\"status\",\"id\":%d,\"job\":", id);
    plat_lock(&S.lock);
    bool job = S.job;
    if (job) wd_put(&b, "{\"op\":\"%s\",\"disk\":%d,\"part\":%d,\"done\":%llu,\"total\":%llu,\"error\":null}", disk_op_word(S.job_op), S.job_disk < 0 ? 0 : S.job_disk, S.job_part,
                    (unsigned long long)S.job_done, (unsigned long long)S.job_total);
    plat_unlock(&S.lock);
    if (!job) {
        Facts *f = S.store.code ? NULL : calloc(1, sizeof *f);
        if (f) read_journal(f);
        if (f && f->has_journal)
            wd_put(&b, "{\"op\":\"%s\",\"disk\":%d,\"part\":null,\"done\":%llu,\"total\":%llu,\"error\":\"interrupted\"}",
                   disk_op_word(f->journal.op), f->journal.disk, (unsigned long long)f->journal.done,
                   (unsigned long long)f->journal.total);
        else if (f && f->bad_journal) wd_put(&b, "{\"op\":\"resume\",\"disk\":null,\"part\":null,\"done\":0,\"total\":0,\"error\":\"unreadable\"}");
        else wd_put(&b, "null");
        free(f);
    }
    wd_put(&b, "}");
    emit(&b);
}

/* ---- the two threads ------------------------------------------------------------------------------------------------ */

static unsigned worker(void *arg) {
    (void)arg;
    bool com = plat_thread_os_begin(PLAT_APARTMENT_MULTI);
    WdReq *r = malloc(sizeof *r);
    plat_lock(&S.lock);
    while (r) {
        while (!S.n_queue && !S.closing) plat_cond_wait(&S.cond, &S.lock, PLAT_FOREVER);
        if (!S.n_queue) break;
        *r = S.queue[0];
        memmove(S.queue, S.queue + 1, (size_t)--S.n_queue * sizeof S.queue[0]);
        bool skip = S.closing;                    /* nothing new starts after the end of the session */
        S.working = true;
        S.cancel_dry = false;
        plat_unlock(&S.lock);
        if (skip) {}
        else if (r->kind == WD_PLAN) do_plan(r);
        else if (r->kind == WD_HEALTH) do_health(r);
        else {
            if (S.plan) {
                plat_lock(&S.lock);
                S.job_op = S.plan->req.op;
                S.job_disk = S.plan->req.disk.number;
                S.job_part = S.plan->req.part.number;
                plat_unlock(&S.lock);
            }
            do_apply(r);
        }
        plat_lock(&S.lock);
        S.working = false;
    }
    plat_unlock(&S.lock);
    free(r);
    if (com) plat_thread_os_end();
    return 0;
}

/* With the lock held: the running job gets its stop. */
static void stop_job(void) {
    S.stop = true;
    if (S.engine_in) { plat_file_close(S.engine_in); S.engine_in = NULL; }
}

/* One request. False: the session ends. */
static bool on_request(const char *line) {
    WdErr e = { 0 };
    JsonNode *o = json_parse(line, strlen(line));
    const char *word = json_get_str(o, "req");
    if (word && (!strcmp(word, "read") || !strcmp(word, "read_stop") || !strcmp(word, "read_say"))) {
        plat_lock(&S.lock);
        int busy = !S.job ? -1 : S.job_op == DISK_OP_CLONE ? -2 : S.job_disk;      /* a clone has two disks */
        plat_unlock(&S.lock);
        if (wd_writer_writes()) busy = -2;
        wd_reader_request(o, line, busy);
        json_free(o);
        return true;
    }
    json_free(o);
    WdReq *r = malloc(sizeof *r);
    if (!r) return false;
    bool go = true;
    if (!wd_parse_request(line, r, &e)) {
        emit_error(r->id, &e);
    } else if (r->kind == WD_CLOSE) {
        go = false;
    } else if (r->kind == WD_STATUS) {
        do_status(r->id);
    } else if (r->kind == WD_STOP) {
        plat_lock(&S.lock);
        /* the answer is the last event of the job. Without this job there is nothing to stop, and its last event is already out. */
        if (S.job && r->id == S.job_id) stop_job();
        plat_unlock(&S.lock);
    } else {
        bool job = r->kind == WD_APPLY || r->kind == WD_RESUME;
        plat_lock(&S.lock);
        if (disks_look_only() && r->kind != WD_HEALTH) wd_fail(&e, "unsupported", DISKS_LOOK_TEXT);
        else if (S.job || wd_writer_writes() || wd_care_writes() || wd_wmi_writes()) wd_fail(&e, "busy", "A disk job is in work.");
        else if (S.n_queue == QUEUE) wd_fail(&e, "busy", "Too many requests wait.");
        else {
            if (r->kind == WD_PLAN) {
                S.cancel_dry = S.working;         /* only the newest plan counts */
                if (S.dry) plat_proc_kill(S.dry, 1);
            }
            if (job) { S.job = true; S.job_id = r->id; S.stop = false; S.job_part = 0; S.job_disk = -2; }
            S.queue[S.n_queue++] = *r;
            plat_cond_wake(&S.cond);
        }
        plat_unlock(&S.lock);
        if (e.code) emit_error(r->id, &e);
    }
    free(r);
    return go;
}

static void send_ready(void) {
    WdBuf b = { 0 };
    wd_put(&b, "{\"event\":\"ready\",\"v\":1,\"engine\":\"disk-manage 0.6.6\",\"ops\":[\"label\",\"letter\",\"setup\",\"format\",\"create\",\"delete\",\"resize\"");
    if (S.have_partmove) wd_put(&b, ",\"allocate\",\"backup\",\"restore\",\"move\",\"split\",\"merge\",\"cluster\",\"convert\",\"convert_fs\",\"repair\"");
    if (S.have_ssdclone) wd_put(&b, ",\"clone\"");
    wd_put(&b, "]}");
    emit(&b);
}

void *wd_engine_open(const wchar_t *path, const uint8_t want[32], wchar_t *run, int cap, WdErr *e) {
    const wchar_t *name = wcsrchr(path, L'\\') ? wcsrchr(path, L'\\') + 1 : path;
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        wd_fail(e, "engine", "%ls can't be opened (Win32 error %lu).", name, GetLastError());
        return NULL;
    }
    enum { PIECE = 1 << 16 };
    uint8_t *b = malloc(PIECE), is[32];          /* the worker and the reader can come here at the same time */
    DWORD got = 0;
    BY_HANDLE_FILE_INFORMATION info;
    PlatHash *hash = plat_hash_new(PLAT_HASH_SHA256);
    bool ok = b && hash && GetFileInformationByHandle(h, &info) && !(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT));
    while (ok && (ok = ReadFile(h, b, PIECE, &got, NULL) != 0) && got) ok = plat_hash_add(hash, b, got);
    ok = ok && plat_hash_finish(hash, is, sizeof is) == 32;
    plat_hash_free(hash);
    free(b);
    if (!ok) wd_fail(e, "engine", "%ls can't be read.", name);
    else if (memcmp(is, want, 32)) ok = wd_fail(e, "engine", "%ls isn't the file that belongs to this Conqueror, so it didn't start. Install Conqueror again.", name);
    else {
        /* a folder in the path can be a link that somebody changes now. The path behind the handle has no link, and Windows renames no
         * folder of it while the file is open. */
        DWORD n = GetFinalPathNameByHandleW(h, run, (DWORD)cap, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
        if (!n || n >= (DWORD)cap) ok = wd_fail(e, "engine", "The path of %ls isn't valid.", name);
    }
    if (ok) return h;
    CloseHandle(h);
    return NULL;
}

/* Tests: the stub in the place of the two programs. An elevated process never reads the variable. */
static void test_hashes(void) {
#ifdef CONQUEROR_DEV_TOOLS
    wchar_t hex[80];
    if (plat_is_elevated() || GetEnvironmentVariableW(L"CONQUEROR_DISKS_HASH", hex, 80) != 64) return;
    for (int i = 0; i < 32; i++) {
        unsigned v = 0;
        if (swscanf(hex + 2 * i, L"%2x", &v) != 1) return;
        S.hashes.partmove[i] = S.hashes.ssdclone[i] = (uint8_t)v;
    }
#endif
}

static const uint8_t *writer_hash(const uint8_t *built) {
    static uint8_t stub[32];
    WdHashes real = S.hashes;
    memset(&S.hashes, 0, sizeof S.hashes);
    test_hashes();
    memcpy(stub, S.hashes.partmove, sizeof stub);
    S.hashes = real;
    for (int i = 0; i < 32; i++) if (stub[i]) return stub;
    return built;
}

static bool find_engines(const WdHashes *hashes) {
    static const uint8_t none[32] = { 0 };
    S.hashes = *hashes;
    test_hashes();
    wchar_t exe[1024];
    DWORD n = GetModuleFileNameW(NULL, exe, 1024);
    wchar_t *slash = n && n < 1000 ? wcsrchr(exe, L'\\') : NULL;
    if (!slash) return false;
    slash[1] = 0;
    swprintf(S.partmove, 1100, L"%lspartmove.exe", exe);
    swprintf(S.ssdclone, 1100, L"%lsssdclone.exe", exe);
    DWORD a = GetFileAttributesW(S.partmove), b = GetFileAttributesW(S.ssdclone);
    S.have_partmove = memcmp(S.hashes.partmove, none, 32) && a != INVALID_FILE_ATTRIBUTES && !(a & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT));
    S.have_ssdclone = memcmp(S.hashes.ssdclone, none, 32) && b != INVALID_FILE_ATTRIBUTES && !(b & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT));
    return true;
}

uint32_t wd_session(const wchar_t *pipe, const WdHashes *hashes, const uint8_t reader[32], const uint8_t disk_writer[32]) {
    wchar_t name[256];
    if (wcslen(pipe) + 5 >= 256) return ERROR_INVALID_NAME;
    swprintf(name, 256, L"%ls-out", pipe);
    S.out = plat_admin_pipe_open(name, true);
    if (!S.out) return GetLastError();
    swprintf(name, 256, L"%ls-in", pipe);
    S.in = plat_admin_pipe_open(name, false);
    if (!S.in) { uint32_t e = GetLastError(); plat_file_close(S.out); return e; }
    plat_lock_init(&S.out_lock);
    plat_lock_init(&S.lock);
    plat_cond_init(&S.cond);
    wd_fixture_init();
    if (!find_engines(hashes)) return ERROR_PATH_NOT_FOUND;
    store_open();
    wd_reader_init(reader, writer_hash(disk_writer), S.dir, emit);
    PlatThread *t = plat_thread_start(worker, NULL);
    char *b = malloc(WD_ASK_CAP);
    if (!t || !b) return ERROR_NOT_ENOUGH_MEMORY;
    send_ready();
    size_t n = 0;
    bool go = true, skip = false;
    while (go) {
        uint32_t got = 0;
        if (!plat_file_read(S.in, b + n, (uint32_t)(WD_ASK_CAP - 1 - n), &got) || !got) break;
        n += got;
        char *from = b, *end;
        while (go && (end = memchr(from, '\n', n - (size_t)(from - b))) != NULL) {
            *end = 0;
            if (end > from && end[-1] == '\r') end[-1] = 0;
            if (!skip && *from) go = strlen(from) + 2 >= (size_t)(end - from) && on_request(from);
            SecureZeroMemory(from, (size_t)(end - from));         /* a request can have a password */
            skip = false;
            from = end + 1;
        }
        size_t was = n;
        n -= (size_t)(from - b);
        memmove(b, from, n);
        SecureZeroMemory(b + n, was - n);
        if (n >= WD_ASK_CAP - 1) {
            WdErr e = { "protocol", "The request is too long." };
            if (!skip) emit_error(0, &e);
            n = 0;
            skip = true;
        }
    }
    wd_reader_end();
    /* the end of the session: a dry run ends now, a job stops at a safe place and this process waits for it */
    plat_lock(&S.lock);
    S.closing = true;
    if (S.dry) plat_proc_kill(S.dry, 1);
    S.cancel_dry = true;
    if (S.job) stop_job();
    plat_cond_wake_all(&S.cond);
    plat_unlock(&S.lock);
    plat_thread_join(t, PLAT_FOREVER);
    plat_thread_free(t);
    SecureZeroMemory(b, WD_ASK_CAP);
    free(b);
    plat_file_close(S.in);
    plat_file_close(S.out);
    for (int i = 0; i < 2; i++) if (S.dir_handles[i] && S.dir_handles[i] != INVALID_HANDLE_VALUE) CloseHandle(S.dir_handles[i]);
    free(S.plan);
    return 0;
}
