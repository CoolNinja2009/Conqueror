/* instant.c: files that are in a folder before their bytes are there, with the Cloud Files API (plat_instant.h). The root
 * is a sync root of this process, and each item that is not complete is a placeholder. The API gives this process a
 * callback when a program opens or reads such an item.
 *
 * Facts that this file depends on (measured on Windows 11 build 26300, docs/notes/instant-files.md):
 * - CfUnregisterSyncRoot deletes each placeholder without its bytes. So settle looks through the folder first.
 * - Windows accepts a sync root above another one, and the inner root then stops. So plat_instant_can refuses it.
 * - A security scan asks for all bytes that a file does not have when a program opens it. For a large video or sound file
 *   on_fetch refuses that request: the open succeeds, and the program gets the ranges that it reads. The scan is not lost.
 *   Windows scans the source file when this process opens it, and the finished file at its next open.
 * - Without VALIDATION_REQUIRED, Windows lets a read continue before its bytes are on the disk. The program then gets zeros
 *   without an error, or error 327 (ERROR_OFFSET_ALIGNMENT_VIOLATION) for a place that is no multiple of 4 KB.
 * - Two transfers for the same bytes at a time can lose the request of a program, and can stop all cloud files of the
 *   computer until a restart of Windows. So on_fetch sends only the required range, and one worker at a time asks for the
 *   bytes of an item (Play.owner). Windows also asks for the page after each such range, and does not wait for it. So the
 *   ranges have one page between them, and the last pass of the copy gets the pages that are not there.
 * - Windows asks for the page after a range at the same time as a program does. Then it gets that page two times, and sometimes
 *   it never asks for its validation: the read of the program waits until something else asks for bytes of the file. So the
 *   ranges of programs are in Due until their validation, and ahead_step asks again for one that is late.
 * - The end of a handle cancels its requests, and Windows can then lose a request that waits for the same bytes. hydrate
 *   finds that and asks again.
 * - A request for bytes that are on the disk already makes Windows validate each 4 KB of them, which is slow. So the copy
 *   asks only for the holes.
 * - CopyFile (Explorer, robocopy) reads in the kernel. It fails with error 379 (ERROR_CLOUD_FILE_NOT_SUPPORTED) when a file is
 *   only partly on the disk, with and without VALIDATION_REQUIRED. The policy FULL does not have this fault: each read waits
 *   for the complete file. So only a root with a large video or sound file is PROGRESSIVE (PlatInstant.parts).
 * - CfDisconnectSyncRoot at the same time as an answer (CfExecute) stops the cloud files too. See cloud.c.
 * - All requests of one file have one transfer key. A refusal ends each of them, also the read of a different program. */
#include "cloud.h"

#include <shlwapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../plat_file.h"
#include "../plat_instant.h"

#define PROVIDER L"Conqueror"
#define ID_MAGIC 0x31514E43u             /* "CNQ1" */
#define PATH_CAP WIN_CLOUD_PATH
#define CHUNK (1u << 20)
#define FIRST_CHUNK (256u << 10)         /* the first bytes for a program that waits */
#define SCAN_LIMIT (64ull << 20)         /* a video from this size on does not wait for a whole-file scan */
#define SCAN_REST (16ll << 20)           /* a request for all bytes that are left, from this size on, is a scan */
#define SLICE (4ll << 20)                /* the copy asks for this much at a time: a program waits only for one slice */
#define PAGE 4096ll
#define LOST_MS 500                      /* no callback in this time: Windows lost the request */
#define LEAD (8ll << 20)                 /* a program that plays the file has this much before a scan is refused */
#define PLAYS 8                          /* so many programs at a time have a read ahead */
#define PLAYS_MS 1500                    /* a program that read the file in this time still plays it */
#define FLYING 32                        /* so many requests of programs at a time can wait for each other */
#define DUES 64
#define LATE_MS 60                       /* the validation comes in less than 1 ms */
#define FINISH_STEP (64u << 10)          /* plat_instant_finish reads as a player does */
#define KEPT_ATTRS (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_ARCHIVE)

/* What each placeholder carries, so that a rename or a move inside the root changes nothing. */
typedef struct ItemId { uint32_t magic, item; uint64_t root; } ItemId;

/* A program that reads an item, and the thread that asks for its next bytes. Each program has its own place in the file. */
typedef struct Ahead {
    PlatInstant *p;
    volatile LONG64 who;         /* the process and the item + 1, or 0 */
    volatile LONG64 end, when;   /* the end of its last read, and the time */
    volatile LONG started;
    PlatEvent *go;
    PlatThread *t;
} Ahead;

struct PlatInstant {
    PlatInstantHost host;
    const PlatInstantItem *items;
    uint32_t count;
    uint64_t id;
    HANDLE dir;                /* the root, so that its path is known after a rename */
    PlatLock path_lock;
    wchar_t *root;             /* "\\?\C:\x", without a separator at the end */
    CloudLink link;
    bool streams;              /* the source can have named streams */
    bool parts;                /* it has a large video or sound file, which a program can use before all its bytes are there */
    volatile LONG *error;      /* for each item: the last error of host.read */
    volatile char *extras;     /* for each item: the named streams are copied */
    volatile char *zeros;      /* for each item: its bytes can never come, so it gets zeros (plat_instant_keep) */
    struct Play *play;         /* for each item: where a program reads it now */
    Ahead ahead[PLAYS];
    SRWLOCK flying_lock;
    struct Flying { uint32_t item; LONGLONG off, end; } flying[FLYING];     /* the small requests of programs that have no answer yet */
    SRWLOCK due_lock;
    struct Due { uint32_t item; LONGLONG off, end; ULONGLONG given; } due[DUES];      /* given: 0 while its bytes are not there */
    volatile LONG hungry;      /* so many requests for the next bytes of a program are not complete */
    volatile LONG quit;
    wchar_t **at;              /* for each item: its path below the root, when a program moved it (path_lock) */
};

typedef struct Play {
    volatile LONG64 when;        /* the time of the last read of a program */
    volatile LONG owner;         /* the worker that asks for bytes of the item: NOBODY, COPY or AHEAD */
    volatile LONG open;          /* so many handles of programs are open */
    volatile LONG busy;          /* so many callbacks send bytes of the item now */
    volatile LONG64 seen;        /* the time of the last start or end of such a callback */
} Play;
enum { NOBODY, COPY, AHEAD };

/* ---- paths --------------------------------------------------------------------------------------------------------- */

/* The path of the root now: the user can rename the folder while the copy runs. */
static void root_refresh(PlatInstant *p) {
    wchar_t *now = malloc(PATH_CAP * sizeof *now);
    DWORD n = now ? GetFinalPathNameByHandleW(p->dir, now, PATH_CAP, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS) : 0;
    if (n && n < PATH_CAP) {
        plat_lock(&p->path_lock);
        wchar_t *old = p->root;
        p->root = _wcsdup(now);
        if (p->root) free(old);
        else p->root = old;
        plat_unlock(&p->path_lock);
    }
    free(now);
}

static wchar_t *full_path(PlatInstant *p, const wchar_t *rel) {
    plat_lock_shared(&p->path_lock);
    size_t n = wcslen(p->root) + wcslen(rel) + 2;
    wchar_t *out = malloc(n * sizeof *out);
    if (out) swprintf(out, n, L"%ls\\%ls", p->root, rel);
    plat_unlock_shared(&p->path_lock);
    return out;
}

static wchar_t *item_path(PlatInstant *p, uint32_t item) {
    plat_lock_shared(&p->path_lock);
    wchar_t *rel = p->at[item] ? _wcsdup(p->at[item]) : NULL;
    plat_unlock_shared(&p->path_lock);
    wchar_t *out = full_path(p, rel ? rel : p->items[item].rel);
    free(rel);
    return out;
}

/* ---- where a root can be ----------------------------------------------------------------------------------------------- */

PlatErr plat_instant_can(const PlatChar *dir, bool new_root) {
    wchar_t volume[MAX_PATH + 1], fs[32] = L"";
    if (!dir || dir[0] == L'\\') return PLAT_ERR_NOT_SUPPORTED;        /* a share or a device path */
    if (!GetVolumePathNameW(dir, volume, MAX_PATH + 1)) return GetLastError();
    if (GetDriveTypeW(volume) != DRIVE_FIXED) return PLAT_ERR_NOT_SUPPORTED;
    if (!GetVolumeInformationW(volume, NULL, 0, NULL, NULL, NULL, fs, 32)) return GetLastError();
    if (_wcsicmp(fs, L"NTFS")) return PLAT_ERR_NOT_SUPPORTED;
    DWORD a = GetFileAttributesW(dir);
    if (a == INVALID_FILE_ATTRIBUTES) return GetLastError();
    if (!(a & FILE_ATTRIBUTE_DIRECTORY)) return PLAT_ERR_DIRECTORY;
    if (a & (FILE_ATTRIBUTE_ENCRYPTED | FILE_ATTRIBUTE_COMPRESSED)) return PLAT_ERR_NOT_SUPPORTED;
    if (!new_root) {
        size_t v = wcslen(volume), d = wcslen(dir);
        while (v && volume[v - 1] == L'\\') v--;
        while (d && dir[d - 1] == L'\\') d--;
        if (d <= v) return PLAT_ERR_NOT_SUPPORTED;                     /* the root of a volume cannot be a sync root */
        if (a & FILE_ATTRIBUTE_REPARSE_POINT) return PLAT_ERR_NOT_SUPPORTED;
        if (cloud_below(dir)) return PLAT_ERR_NOT_SUPPORTED;
    }
    return cloud_in_root(dir) ? PLAT_ERR_NOT_SUPPORTED : PLAT_ERR_SUCCESS;
}

bool plat_instant_files_only(void) { return false; }               /* a root cannot be in another root */
void plat_instant_recover(const PlatChar *root, uint64_t id) { (void)root; (void)id; }   /* Windows reads the folder always */
bool plat_instant_covers(const PlatChar *dir) { (void)dir; return false; }       /* each item has its recall attribute */
bool plat_instant_no_file(const PlatChar *path) { (void)path; return false; }
bool plat_instant_in_use(void) { return false; }                   /* settle ends only when the files are ordinary files */
void plat_instant_watch_end(PlatAtomic *quit) { (void)quit; }      /* a stop at any time loses nothing */

bool plat_instant_waits(const PlatChar *path) {
    DWORD a = GetFileAttributesW(path);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY) && (a & NO_BYTES_ATTRS);
}

static bool mine(HANDLE h) {
    BYTE info[sizeof(CF_PLACEHOLDER_BASIC_INFO) + 64];
    DWORD got = 0;
    ItemId id;
    const CF_PLACEHOLDER_BASIC_INFO *b = (const CF_PLACEHOLDER_BASIC_INFO *)info;
    if (FAILED(CfGetPlaceholderInfo(h, CF_PLACEHOLDER_INFO_BASIC, info, sizeof info, &got)) || b->FileIdentityLength != sizeof id) return false;
    memcpy(&id, b->FileIdentity, sizeof id);
    return id.magic == ID_MAGIC;
}

static void finish_file(const wchar_t *path, PlatAtomic *cancel, char *buf) {
    HANDLE h = CreateFileW(path, GENERIC_READ, SHARE_ALL, NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD got = 0;
    if (mine(h)) while (!plat_atomic_get(cancel) && ReadFile(h, buf, FINISH_STEP, &got, NULL) && got) {}
    CloseHandle(h);
}

static void finish_below(const wchar_t *dir, PlatAtomic *cancel, char *buf) {
    const size_t n = wcslen(dir);
    wchar_t *path = malloc((n + MAX_PATH + 3) * sizeof *path);
    if (!path) return;
    swprintf(path, n + MAX_PATH + 3, L"%ls\\*", dir);
    WIN32_FIND_DATAW d;
    HANDLE f = FindFirstFileExW(path, FindExInfoBasic, &d, FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
    if (f != INVALID_HANDLE_VALUE) {
        do {
            if (!wcscmp(d.cFileName, L".") || !wcscmp(d.cFileName, L"..")) continue;
            swprintf(path, n + MAX_PATH + 3, L"%ls\\%ls", dir, d.cFileName);
            const bool link = (d.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && IsReparseTagNameSurrogate(d.dwReserved0);
            if (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) { if (!link) finish_below(path, cancel, buf); }
            else if (d.dwFileAttributes & NO_BYTES_ATTRS) finish_file(path, cancel, buf);
        } while (!plat_atomic_get(cancel) && FindNextFileW(f, &d));
        FindClose(f);
    }
    free(path);
}

void plat_instant_finish(const PlatChar *path, PlatAtomic *cancel) {
    const DWORD a = GetFileAttributesW(path);
    if (a == INVALID_FILE_ATTRIBUTES) return;
    const bool folder = (a & FILE_ATTRIBUTE_DIRECTORY) != 0;      /* a root can be below it */
    if (!folder && !(a & NO_BYTES_ATTRS)) return;
    wchar_t *full = cloud_long_path(path);
    char *buf = malloc(FINISH_STEP);
    if (full && buf) { if (folder) finish_below(full, cancel, buf); else finish_file(full, cancel, buf); }
    free(buf);
    free(full);
}

/* ---- the bytes ----------------------------------------------------------------------------------------------------------- */

/* Large files of these types can be used from a part of their bytes, and no program runs them. */
static bool plays_in_parts(const wchar_t *path) {
    static const wchar_t *const ext[] = { L".mp4", L".mkv", L".mov", L".avi", L".webm", L".m4v", L".mpg", L".mpeg",
                                          L".ts", L".m2ts", L".mts", L".wmv", L".flv", L".mxf", L".wav", L".flac",
                                          L".mp3", L".m4a", L".aac", L".ogg", L".opus", L".aiff" };
    const wchar_t *e = PathFindExtensionW(path);
    for (size_t i = 0; i < sizeof ext / sizeof *ext; i++)
        if (!_wcsicmp(e, ext[i])) return true;
    return false;
}

static bool is_ours(const PlatInstant *p, const void *identity, DWORD n, uint32_t *item) {
    ItemId id;
    if (n != sizeof id) return false;
    memcpy(&id, identity, sizeof id);
    if (id.magic != ID_MAGIC || id.root != p->id || id.item >= p->count) return false;
    *item = id.item;
    return true;
}

static bool by_program(const CF_CALLBACK_INFO *ci) {
    return !ci->ProcessInfo || ci->ProcessInfo->ProcessId != GetCurrentProcessId();
}

/* After the answer for a range, Windows asks for the page after it by itself. When a program waits for that page in a different
 * request, the same bytes are then under way twice, and Windows forgets the next read of the program: it waits until the copy
 * comes to this place. Windows makes such pairs: one page, and the rest of a read that does not start at a multiple of 4 KB.
 * So the request of the rest gets its answer first. */
static int flying_add(PlatInstant *p, uint32_t item, LONGLONG off, LONGLONG end) {
    int at = -1;
    AcquireSRWLockExclusive(&p->flying_lock);
    for (int i = 0; i < FLYING && at < 0; i++) if (!p->flying[i].end) { p->flying[i] = (struct Flying){ item, off, end }; at = i; }
    ReleaseSRWLockExclusive(&p->flying_lock);
    return at;
}
static void flying_end(PlatInstant *p, int at) {
    if (at < 0) return;
    AcquireSRWLockExclusive(&p->flying_lock);
    p->flying[at].end = 0;
    ReleaseSRWLockExclusive(&p->flying_lock);
}
static bool flying_from(PlatInstant *p, uint32_t item, LONGLONG off) {
    bool yes = false;
    AcquireSRWLockShared(&p->flying_lock);
    for (int i = 0; i < FLYING; i++) yes |= p->flying[i].end && p->flying[i].item == item && p->flying[i].off == off;
    ReleaseSRWLockShared(&p->flying_lock);
    return yes;
}
/* Before the last bytes of a range that ends at end. page: the other request of the pair comes at the same time, perhaps later. */
static void after_the_next(PlatInstant *p, uint32_t item, LONGLONG end, bool page) {
    LARGE_INTEGER hz, from, now;
    QueryPerformanceFrequency(&hz);
    QueryPerformanceCounter(&from);
    for (bool seen = false; !p->link.leaving;) {
        const bool there = flying_from(p, item, end);
        QueryPerformanceCounter(&now);
        const LONGLONG ms = (now.QuadPart - from.QuadPart) * 1000 / hz.QuadPart;
        if (!there && (seen || !page || ms >= 2)) return;
        if (there && ms > 3000) return;                      /* its source gives no bytes: this program does not wait for that */
        seen |= there;
        if (there) Sleep(1); else SwitchToThread();
    }
}

/* Bytes of the source to the file, from *off on. first: the start of a small request of a program, else -1. False: the request
 * has its end. */
static bool send_bytes(PlatInstant *p, const CF_CALLBACK_INFO *ci, uint32_t item, char *buf, LONGLONG *off, LONGLONG end,
                       DWORD step, bool urgent, LONGLONG first) {
    DWORD n = (DWORD)min(end - *off, (LONGLONG)step);
    if (*off + n < ci->FileSize.QuadPart && n >= 4096) n &= ~4095u;   /* multiples of 4 KB, except at the end */
    PlatErr e = PLAT_ERR_SUCCESS;
    if (p->zeros[item]) memset(buf, 0, n);
    else e = p->host.read(p->host.user, item, (uint64_t)*off, buf, n, urgent);
    if (e) {
        InterlockedExchange(&p->error[item], (LONG)e);
        cloud_transfer(ci, NULL, *off, end - *off, true);
        return false;
    }
    if (first >= 0 && *off + n >= end) after_the_next(p, item, end, end - first <= PAGE);
    if (FAILED(cloud_transfer(ci, buf, *off, n, false))) return false;      /* the program went away, or the disk is full */
    *off += n;
    return *off < end;
}

/* ---- the ranges of programs that Windows did not validate yet ---- */
static void due_add(PlatInstant *p, uint32_t item, LONGLONG off, LONGLONG end) {
    AcquireSRWLockExclusive(&p->due_lock);
    for (int i = 0; i < DUES; i++) if (!p->due[i].end) { p->due[i] = (struct Due){ item, off, end, 0 }; break; }
    ReleaseSRWLockExclusive(&p->due_lock);
}
static void due_given(PlatInstant *p, uint32_t item, LONGLONG off, LONGLONG end, bool ok) {
    AcquireSRWLockExclusive(&p->due_lock);
    for (int i = 0; i < DUES; i++) {
        struct Due *d = &p->due[i];
        if (!d->end || d->item != item || d->off < off || d->end > end) continue;
        if (ok) d->given = GetTickCount64(); else d->end = 0;
    }
    ReleaseSRWLockExclusive(&p->due_lock);
}
static void due_valid(PlatInstant *p, uint32_t item, LONGLONG off, LONGLONG end) {
    AcquireSRWLockExclusive(&p->due_lock);
    for (int i = 0; i < DUES; i++) {
        struct Due *d = &p->due[i];
        if (!d->end || d->item != item || off >= d->end || end <= d->off) continue;
        if (off <= d->off) d->off = end;                     /* its start, or all of it */
        else d->end = off;                                   /* the rest is a different question of Windows */
        if (d->off >= d->end) d->end = 0;
    }
    ReleaseSRWLockExclusive(&p->due_lock);
}
static bool due_late(PlatInstant *p, uint32_t item, LONGLONG *off, LONGLONG *end) {
    const ULONGLONG now = GetTickCount64();
    bool late = false;
    AcquireSRWLockExclusive(&p->due_lock);
    for (int i = 0; i < DUES && !late; i++) {
        struct Due *d = &p->due[i];
        if (!d->end || d->item != item || !d->given || now - d->given < LATE_MS) continue;
        *off = d->off;
        *end = d->end;
        d->end = 0;                                          /* one time: the program can be away */
        late = true;
    }
    ReleaseSRWLockExclusive(&p->due_lock);
    return late;
}

static unsigned read_ahead(void *arg);

static bool recent(const volatile LONG64 *when) {
    return GetTickCount64() - (ULONGLONG)InterlockedCompareExchange64((volatile LONG64 *)when, 0, 0) < PLAYS_MS;
}
static bool plays_now(PlatInstant *p, uint32_t item) { return recent(&p->play[item].when); }

/* A program read up to end: its next bytes come before it asks for them. */
static void plays(PlatInstant *p, uint32_t item, const CF_CALLBACK_INFO *ci, LONGLONG end) {
    const LONG64 now = (LONG64)GetTickCount64(), who = (LONG64)(ci->ProcessInfo ? ci->ProcessInfo->ProcessId : 0) << 32 | (item + 1);
    Ahead *a = NULL;
    InterlockedExchange64(&p->play[item].when, now);
    for (int i = 0; i < PLAYS && !a; i++) if (p->ahead[i].who == who) a = &p->ahead[i];
    for (int i = 0; i < PLAYS && !a; i++) if (!InterlockedCompareExchange64(&p->ahead[i].who, who, 0)) a = &p->ahead[i];
    if (!a || p->quit) return;                           /* without a thread, each read only waits longer */
    InterlockedExchange64(&a->end, end);
    InterlockedExchange64(&a->when, now);
    if (!InterlockedCompareExchange(&a->started, 1, 0) && !(a->t = plat_thread_start(read_ahead, a))) a->started = 2;
    plat_event_set(a->go);
}

/* A program uses an item that it can read in parts. */
static bool in_parts(PlatInstant *p, uint32_t item) {
    return p->items[item].size >= SCAN_LIMIT && plays_in_parts(p->items[item].rel) && (p->play[item].open > 0 || plays_now(p, item));
}

static void on_opened_in(const CF_CALLBACK_INFO *ci, const CF_CALLBACK_PARAMETERS *cp) {
    PlatInstant *p = ci->CallbackContext;
    uint32_t item = 0;
    (void)cp;
    if (by_program(ci) && is_ours(p, ci->FileIdentity, ci->FileIdentityLength, &item)) InterlockedIncrement(&p->play[item].open);
}
static void on_closed_in(const CF_CALLBACK_INFO *ci, const CF_CALLBACK_PARAMETERS *cp) {
    PlatInstant *p = ci->CallbackContext;
    uint32_t item = 0;
    (void)cp;
    if (!by_program(ci) || !is_ours(p, ci->FileIdentity, ci->FileIdentityLength, &item)) return;
    const LONG left = InterlockedDecrement(&p->play[item].open);
    if (left < 0) InterlockedIncrement(&p->play[item].open);     /* opened before this process */
    if (left <= 0) InterlockedExchange64(&p->play[item].when, 0);
}

static void on_fetch_in(const CF_CALLBACK_INFO *ci, const CF_CALLBACK_PARAMETERS *cp) {
    PlatInstant *p = ci->CallbackContext;
    LONGLONG off = cp->FetchData.RequiredFileOffset.QuadPart;
    const LONGLONG size = ci->FileSize.QuadPart, end = off + cp->FetchData.RequiredLength.QuadPart;
    uint32_t item = 0;
    char *buf = NULL;
    if (p->link.leaving) {
        InterlockedExchange64(&p->link.fetched, (LONG64)GetTickCount64());
        cloud_transfer(ci, NULL, off, end - off, true);
        return;
    }
    if (is_ours(p, ci->FileIdentity, ci->FileIdentityLength, &item) && ((uint64_t)size == p->items[item].size || p->zeros[item]))
        buf = VirtualAlloc(NULL, CHUNK, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!buf) { cloud_transfer(ci, NULL, off, end - off, true); return; }
    Play *play = &p->play[item];
    InterlockedIncrement(&play->busy);
    InterlockedExchange64(&play->seen, (LONG64)GetTickCount64());
    const bool program = by_program(ci), urgent = program || plays_now(p, item);
    const LONGLONG first = off;
    const bool brief = program && end - off <= CHUNK;
    const int flies = brief ? flying_add(p, item, off, end) : -1;
    bool more = true, due = false;
    if (program && end - off >= SCAN_REST && !cp->FetchData.OptionalLength.QuadPart && (uint64_t)size >= SCAN_LIMIT &&
        plays_in_parts(ci->NormalizedPath)) {
        /* While this request waits, Windows adds the reads of other programs to it and does not tell. So a program that plays
         * the file gets its next bytes first, and the refusal comes when it does not wait. */
        for (int i = 0; i < PLAYS && more; i++) {
            const Ahead *a = &p->ahead[i];
            LONGLONG next = off;
            while (more && (uint32_t)a->who == item + 1 && recent(&a->when)) {
                const LONGLONG at = a->end & ~(PAGE - 1);
                if (at > next) next = at;                /* it is after the first missing byte, or it moved */
                if (at + LEAD <= next || next >= end) break;
                more = send_bytes(p, ci, item, buf, &next, end, CHUNK, true, -1) || next >= end;
            }
        }
        if (more) cloud_transfer(ci, NULL, off, end - off, true);
        more = false;
    } else if (program && p->parts && (uint64_t)size > SLICE) {
        due = end - off <= CHUNK / 4;                        /* the read of a program, and not a part of a scan */
        if (due) due_add(p, item, off, end);
        plays(p, item, ci, end);
    }
    for (DWORD step = urgent ? FIRST_CHUNK : CHUNK; more; step = CHUNK) {
        if (p->link.leaving) { cloud_transfer(ci, NULL, off, end - off, true); break; }
        /* the request of the copy for the complete file, and now a program opened it: the copy goes on in slices */
        if (!program && end - off > SLICE && in_parts(p, item)) { cloud_transfer(ci, NULL, off, end - off, true); break; }
        /* a program waits for bytes of the same disk: the copy gets only a small part of the time */
        for (int ms = 0; !urgent && p->hungry > 0 && !p->link.leaving && ms < 250; ms += 10) Sleep(10);
        more = send_bytes(p, ci, item, buf, &off, end, step, urgent, brief ? first : -1);
    }
    flying_end(p, flies);
    if (due) due_given(p, item, first, end, off >= end);
    InterlockedExchange64(&play->seen, (LONG64)GetTickCount64());
    InterlockedDecrement(&play->busy);
    VirtualFree(buf, 0, MEM_RELEASE);
}

/* The bytes that a program reads are on the disk now. They came from this process, so there is nothing to compare. */
static void on_validate_in(const CF_CALLBACK_INFO *ci, const CF_CALLBACK_PARAMETERS *cp) {
    PlatInstant *p = ci->CallbackContext;
    CF_OPERATION_INFO oi = { 0 };
    CF_OPERATION_PARAMETERS op = { 0 };
    uint32_t item = 0;
    oi.StructSize = sizeof oi;
    oi.Type = CF_OPERATION_TYPE_ACK_DATA;
    oi.ConnectionKey = ci->ConnectionKey;
    oi.TransferKey = ci->TransferKey;
    op.ParamSize = CF_SIZE_OF_OP_PARAM(AckData);
    op.AckData.CompletionStatus = 0;
    op.AckData.Offset = cp->ValidateData.RequiredFileOffset;
    op.AckData.Length = cp->ValidateData.RequiredLength;
    if (is_ours(p, ci->FileIdentity, ci->FileIdentityLength, &item)) {
        const LONGLONG end = op.AckData.Offset.QuadPart + op.AckData.Length.QuadPart;
        due_valid(p, item, op.AckData.Offset.QuadPart, end);
        if (by_program(ci) && p->parts && p->items[item].size > SLICE) plays(p, item, ci, end);
    }
    CfExecute(&oi, &op);
}

/* ---- the items ------------------------------------------------------------------------------------------------------------ */

/* The named streams of the source (the Mark of the Web is one). An ordinary copy has them too. */
static bool copy_streams(const wchar_t *from, const wchar_t *to) {
    WIN32_FIND_STREAM_DATA sd;
    HANDLE f = FindFirstStreamW(from, FindStreamInfoStandard, &sd, 0);
    if (f == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_HANDLE_EOF || GetLastError() == ERROR_INVALID_PARAMETER;
    bool ok = true;
    char *buf = NULL;
    do {
        if (!wcscmp(sd.cStreamName, L"::$DATA")) continue;
        size_t a = wcslen(from) + wcslen(sd.cStreamName) + 1, b = wcslen(to) + wcslen(sd.cStreamName) + 1;
        wchar_t *src = malloc(a * sizeof *src), *dst = malloc(b * sizeof *dst);
        if (!buf) buf = malloc(64 << 10);
        HANDLE r = INVALID_HANDLE_VALUE, w = INVALID_HANDLE_VALUE;
        if (src && dst && buf) {
            swprintf(src, a, L"%ls%ls", from, sd.cStreamName);
            swprintf(dst, b, L"%ls%ls", to, sd.cStreamName);
            r = CreateFileW(src, GENERIC_READ, SHARE_ALL, NULL, OPEN_EXISTING, 0, NULL);
            w = CreateFileW(dst, GENERIC_WRITE, SHARE_ALL, NULL, CREATE_ALWAYS, 0, NULL);
        }
        if (r != INVALID_HANDLE_VALUE && w != INVALID_HANDLE_VALUE) {
            DWORD n, put;
            while (ReadFile(r, buf, 64 << 10, &n, NULL) && n)
                if (!WriteFile(w, buf, n, &put, NULL) || put != n) { ok = false; break; }
        } else ok = false;
        if (r != INVALID_HANDLE_VALUE) CloseHandle(r);
        if (w != INVALID_HANDLE_VALUE) CloseHandle(w);
        free(src);
        free(dst);
    } while (FindNextStreamW(f, &sd));
    FindClose(f);
    free(buf);
    return ok;
}

static void copy_extras(PlatInstant *p, uint32_t item, const wchar_t *path) {
    if (!p->streams || InterlockedExchange8(&p->extras[item], 1)) return;
    wchar_t *from = malloc(PATH_CAP * sizeof *from);
    if (from && p->host.from && p->host.from(p->host.user, item, from, PATH_CAP)) {
        /* a write to a named stream changes the time of the file: keep the time that it has */
        HANDLE h = CreateFileW(path, FILE_READ_ATTRIBUTES | FILE_WRITE_ATTRIBUTES, SHARE_ALL, NULL, OPEN_EXISTING,
                               FILE_FLAG_OPEN_REPARSE_POINT, NULL);
        FILE_BASIC_INFO b = { 0 }, set = { 0 };
        bool timed = h != INVALID_HANDLE_VALUE && GetFileInformationByHandleEx(h, FileBasicInfo, &b, sizeof b);
        copy_streams(from, path);
        if (timed) {
            set.LastWriteTime = b.LastWriteTime;
            SetFileInformationByHandle(h, FileBasicInfo, &set, sizeof set);
        }
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    }
    free(from);
}

/* Files that Windows or an app can run or trust: their Mark of the Web must be there before a user can open them. */
static bool wants_mark_first(const wchar_t *name) {
    static const wchar_t *const safe[] = { L".jpg", L".jpeg", L".png", L".gif", L".heic", L".bmp", L".tif", L".tiff",
                                           L".raw", L".cr2", L".cr3", L".nef", L".arw", L".dng", L".mp4", L".mkv", L".mov",
                                           L".avi", L".webm", L".m4v", L".mpg", L".mp3", L".flac", L".wav", L".m4a", L".ogg",
                                           L".txt", L".md", L".c", L".h", L".cpp", L".rs", L".go", L".json" };
    const wchar_t *e = PathFindExtensionW(name);
    for (size_t i = 0; i < sizeof safe / sizeof *safe; i++)
        if (!_wcsicmp(e, safe[i])) return false;
    return true;
}

static HRESULT make_placeholders(PlatInstant *p, const wchar_t *dir, const uint32_t *which, DWORD n, bool partial) {
    CF_PLACEHOLDER_CREATE_INFO *ci = calloc(n, sizeof *ci);
    ItemId *id = calloc(n, sizeof *id);
    HRESULT hr = ci && id ? S_OK : E_OUTOFMEMORY;
    for (DWORD i = 0; SUCCEEDED(hr) && i < n; i++) {
        const PlatInstantItem *it = &p->items[which[i]];
        const wchar_t *leaf = wcsrchr(it->rel, L'\\');
        id[i] = (ItemId){ ID_MAGIC, which[i], p->id };
        ci[i].RelativeFileName = leaf ? leaf + 1 : it->rel;
        ci[i].FsMetadata.FileSize.QuadPart = (LONGLONG)it->size;
        FILE_BASIC_INFO *b = &ci[i].FsMetadata.BasicInfo;
        b->CreationTime.QuadPart = (LONGLONG)it->created;
        b->LastWriteTime.QuadPart = b->ChangeTime.QuadPart = (LONGLONG)it->written;
        b->LastAccessTime.QuadPart = (LONGLONG)it->written;
        /* READONLY comes at the end: it would stop the copy of the named streams */
        DWORD a = it->attrs & KEPT_ATTRS & ~(DWORD)FILE_ATTRIBUTE_READONLY;
        b->FileAttributes = a ? a : FILE_ATTRIBUTE_NORMAL;
        ci[i].FileIdentity = &id[i];
        ci[i].FileIdentityLength = sizeof id[i];
        ci[i].Flags = CF_PLACEHOLDER_CREATE_FLAG_MARK_IN_SYNC;
    }
    if (SUCCEEDED(hr)) {
        DWORD made = 0;
        hr = CfCreatePlaceholders(dir, ci, n, CF_CREATE_FLAG_NONE, &made);
        HRESULT first = S_OK;
        bool each = false;                   /* the result of an item says more than the result of the call */
        for (DWORD i = 0; i < n; i++) {
            if (SUCCEEDED(ci[i].Result)) continue;
            each = true;
            if (partial && ci[i].Result == HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS)) continue;
            if (SUCCEEDED(first)) first = ci[i].Result;
        }
        if (each) hr = first;
    }
    free(ci);
    free(id);
    return hr;
}

static bool make_empty(const wchar_t *path, const PlatInstantItem *it, bool partial) {
    HANDLE h = path ? CreateFileW(path, FILE_WRITE_DATA | FILE_WRITE_ATTRIBUTES, SHARE_ALL, NULL, CREATE_NEW, 0, NULL)
                    : INVALID_HANDLE_VALUE;
    DWORD e = GetLastError();
    if (h != INVALID_HANDLE_VALUE) {
        FILE_BASIC_INFO b = { 0 };
        b.CreationTime.QuadPart = (LONGLONG)it->created;
        b.LastWriteTime.QuadPart = (LONGLONG)it->written;
        b.FileAttributes = it->attrs & KEPT_ATTRS;
        SetFileInformationByHandle(h, FileBasicInfo, &b, sizeof b);
        CloseHandle(h);
    }
    SetLastError(e);
    return h != INVALID_HANDLE_VALUE || (partial && e == ERROR_FILE_EXISTS);
}

static size_t dir_len(const wchar_t *rel) {
    const wchar_t *s = wcsrchr(rel, L'\\');
    return s ? (size_t)(s - rel) : 0;
}

/* Folders first, then the files of each folder in one call. The engine gives the files of a folder one after the other. */
static HRESULT make_all(PlatInstant *p, bool partial) {
    enum { BATCH = 1024 };
    uint32_t *batch = malloc(BATCH * sizeof *batch);
    if (!batch) return E_OUTOFMEMORY;
    HRESULT hr = S_OK;
    for (uint32_t i = 0; i < p->count && SUCCEEDED(hr); i++) {
        const PlatInstantItem *it = &p->items[i];
        if (!(it->attrs & PLAT_ATTR_DIRECTORY)) continue;
        wchar_t *path = full_path(p, it->rel);
        if (!path) { hr = E_OUTOFMEMORY; break; }
        if (!CreateDirectoryW(path, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) hr = HRESULT_FROM_WIN32(GetLastError());
        else if (it->attrs & (KEPT_ATTRS & ~(DWORD)FILE_ATTRIBUTE_ARCHIVE)) SetFileAttributesW(path, it->attrs & KEPT_ATTRS);
        free(path);
    }
    uint32_t i = 0;
    while (i < p->count && SUCCEEDED(hr)) {
        DWORD n = 0;
        size_t d = 0;
        const wchar_t *first = NULL;
        for (; i < p->count && n < BATCH; i++) {
            const PlatInstantItem *it = &p->items[i];
            if ((it->attrs & PLAT_ATTR_DIRECTORY) || it->done) continue;
            if (!it->size) {
                wchar_t *path = full_path(p, it->rel);
                if (!make_empty(path, it, partial)) hr = HRESULT_FROM_WIN32(GetLastError());
                else if (p->streams && wants_mark_first(it->rel)) copy_extras(p, i, path);
                free(path);
                if (FAILED(hr)) break;
                continue;
            }
            size_t len = dir_len(it->rel);
            if (!n) { first = it->rel; d = len; }
            else if (len != d || wcsncmp(it->rel, first, d)) break;
            batch[n++] = i;
        }
        if (!n || FAILED(hr)) continue;
        wchar_t *part = malloc((d + 1) * sizeof *part);
        if (!part) { hr = E_OUTOFMEMORY; break; }
        wmemcpy(part, first, d);
        part[d] = 0;
        wchar_t *dir = d ? full_path(p, part) : full_path(p, L"");
        free(part);
        if (!dir) { hr = E_OUTOFMEMORY; break; }
        if (!d) dir[wcslen(dir) - 1] = 0;
        hr = make_placeholders(p, dir, batch, n, partial);
        for (DWORD k = 0; SUCCEEDED(hr) && p->streams && k < n; k++) {
            if (!wants_mark_first(p->items[batch[k]].rel)) continue;
            wchar_t *path = full_path(p, p->items[batch[k]].rel);
            if (path) copy_extras(p, batch[k], path);
            free(path);
        }
        free(dir);
    }
    free(batch);
    return hr;
}

static HRESULT root_register(PlatInstant *p) {
    CF_SYNC_REGISTRATION r = { 0 };
    CF_SYNC_POLICIES pol = { 0 };
    ItemId id = { ID_MAGIC, 0, p->id };
    r.StructSize = sizeof r;
    r.ProviderName = PROVIDER;
    r.ProviderVersion = L"1";
    r.SyncRootIdentity = &id;
    r.SyncRootIdentityLength = sizeof id;
    pol.StructSize = sizeof pol;
    pol.Hydration.Primary = p->parts ? CF_HYDRATION_POLICY_PROGRESSIVE : CF_HYDRATION_POLICY_FULL;
    pol.Hydration.Modifier = CF_HYDRATION_POLICY_MODIFIER_VALIDATION_REQUIRED;   /* no read before its bytes are on the disk */
    pol.Population.Primary = CF_POPULATION_POLICY_ALWAYS_FULL;
    pol.InSync = CF_INSYNC_POLICY_NONE;
    pol.HardLink = CF_HARDLINK_POLICY_NONE;
    const CF_REGISTER_FLAGS f = CF_REGISTER_FLAG_DISABLE_ON_DEMAND_POPULATION_ON_ROOT | CF_REGISTER_FLAG_MARK_IN_SYNC_ON_ROOT;
    HRESULT hr = CfRegisterSyncRoot(p->root, &r, &pol, f);
    if (hr == HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS)) hr = CfRegisterSyncRoot(p->root, &r, &pol, f | CF_REGISTER_FLAG_UPDATE);
    return hr;
}

static void ahead_end(PlatInstant *p);

#define CALLBACK_OF(name)                                                                                  \
    static void CALLBACK name(const CF_CALLBACK_INFO *ci, const CF_CALLBACK_PARAMETERS *cp) {              \
        CloudLink *link = &((PlatInstant *)ci->CallbackContext)->link;                                     \
        if (!cloud_enter(link)) return;                                                                    \
        name##_in(ci, cp);                                                                                 \
        cloud_leave(link);                                                                                 \
    }
CALLBACK_OF(on_fetch)
CALLBACK_OF(on_validate)
CALLBACK_OF(on_opened)
CALLBACK_OF(on_closed)

static HRESULT root_connect(PlatInstant *p) {
    const CF_CALLBACK_REGISTRATION cb[] = { { CF_CALLBACK_TYPE_FETCH_DATA, on_fetch }, { CF_CALLBACK_TYPE_VALIDATE_DATA, on_validate },
                                            { CF_CALLBACK_TYPE_NOTIFY_FILE_OPEN_COMPLETION, on_opened },
                                            { CF_CALLBACK_TYPE_NOTIFY_FILE_CLOSE_COMPLETION, on_closed },
                                            CF_CALLBACK_REGISTRATION_END };
    return cloud_connect(&p->link, p->root, cb, p);
}

static bool source_has_streams(PlatInstant *p) {
    wchar_t *from = malloc(PATH_CAP * sizeof *from), *volume = malloc(PATH_CAP * sizeof *volume);
    bool yes = false;
    for (uint32_t i = 0; from && volume && i < p->count; i++) {
        if (p->items[i].attrs & PLAT_ATTR_DIRECTORY) continue;
        DWORD flags = 0;
        yes = p->host.from && p->host.from(p->host.user, i, from, PATH_CAP) && GetVolumePathNameW(from, volume, PATH_CAP) &&
              GetVolumeInformationW(volume, NULL, 0, NULL, NULL, &flags, NULL, 0) && (flags & FILE_NAMED_STREAMS);
        break;
    }
    free(from);
    free(volume);
    return yes;
}

PlatInstant *plat_instant_open(const PlatChar *root, uint64_t id, const PlatInstantItem *items, uint32_t count,
                               PlatInstantStart start, bool new_root, const PlatInstantHost *host) {
    (void)new_root;
    PlatInstant *p = calloc(1, sizeof *p);
    if (!p) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return NULL; }
    p->host = *host;
    p->items = items;
    p->count = count;
    p->id = id;
    p->dir = INVALID_HANDLE_VALUE;
    p->root = cloud_long_path(root);
    p->error = calloc((size_t)count + 1, sizeof *p->error);
    p->extras = calloc((size_t)count + 1, 1);
    p->zeros = calloc((size_t)count + 1, 1);
    p->play = calloc((size_t)count + 1, sizeof *p->play);
    p->at = calloc((size_t)count + 1, sizeof *p->at);
    bool events = true;
    for (int i = 0; i < PLAYS; i++) {
        p->ahead[i].p = p;
        p->ahead[i].go = plat_event_new(false, false);
        events &= p->ahead[i].go != NULL;
    }
    HRESULT hr = p->root && p->error && p->extras && p->zeros && p->play && p->at && events ? S_OK : E_OUTOFMEMORY;
    if (SUCCEEDED(hr)) {
        p->dir = CreateFileW(p->root, FILE_READ_ATTRIBUTES, SHARE_ALL, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
        if (p->dir == INVALID_HANDLE_VALUE) hr = HRESULT_FROM_WIN32(GetLastError());
    }
    bool registered = false;
    if (SUCCEEDED(hr)) {
        root_refresh(p);
        p->streams = source_has_streams(p);
        for (uint32_t i = 0; i < count && !p->parts; i++)
            p->parts = !(items[i].attrs & PLAT_ATTR_DIRECTORY) && items[i].size >= SCAN_LIMIT && plays_in_parts(items[i].rel);
        hr = root_register(p);
        registered = SUCCEEDED(hr);
    }
    if (SUCCEEDED(hr)) hr = root_connect(p);
    if (SUCCEEDED(hr) && start != PLAT_INSTANT_READY) hr = make_all(p, start == PLAT_INSTANT_PARTIAL);
    if (SUCCEEDED(hr)) return p;
    PlatErr e = cloud_err(hr);
    /* A new root goes back to what it was: the items that this call made have no bytes, and the end of the registration
     * deletes exactly these. A root that continues keeps its registration, so that nothing is lost. */
    if (p->link.connected) cloud_disconnect(&p->link);
    if (registered && start == PLAT_INSTANT_NEW) CfUnregisterSyncRoot(p->root);
    plat_instant_close(p);
    SetLastError(e);
    return NULL;
}

/* Opens an item without a read of its data, and checks that it is the item of this root. PLAT_ERR_FILE_NOT_FOUND: the
 * item is gone, or an ordinary file is in its place (*ordinary). For a delete, no program can have it open to write: its data
 * would go away. */
static PlatErr item_open(PlatInstant *p, uint32_t item, DWORD access, HANDLE *out, wchar_t **path, bool *ordinary) {
    *out = INVALID_HANDLE_VALUE;
    *ordinary = false;
    for (int round = 0; round < 2; round++) {
        *path = item_path(p, item);
        if (!*path) return PLAT_ERR_NOT_ENOUGH_MEMORY;
        HANDLE h = CreateFileW(*path, access | FILE_READ_ATTRIBUTES, access & DELETE ? SHARE_ALL & ~FILE_SHARE_WRITE : SHARE_ALL, NULL,
                               OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, NULL);
        DWORD e = GetLastError();
        if (h != INVALID_HANDLE_VALUE) {
            BYTE info[sizeof(CF_PLACEHOLDER_BASIC_INFO) + 64];
            DWORD got = 0;
            uint32_t which = 0;
            HRESULT hr = CfGetPlaceholderInfo(h, CF_PLACEHOLDER_INFO_BASIC, info, sizeof info, &got);
            const CF_PLACEHOLDER_BASIC_INFO *b = (const CF_PLACEHOLDER_BASIC_INFO *)info;
            if (SUCCEEDED(hr) && is_ours(p, b->FileIdentity, b->FileIdentityLength, &which) && which == item) {
                *out = h;
                return PLAT_ERR_SUCCESS;
            }
            CloseHandle(h);
            *ordinary = hr == HRESULT_FROM_WIN32(ERROR_NOT_A_CLOUD_FILE);
            free(*path);
            *path = NULL;
            return PLAT_ERR_FILE_NOT_FOUND;
        }
        free(*path);
        *path = NULL;
        if (e != ERROR_FILE_NOT_FOUND && e != ERROR_PATH_NOT_FOUND) return e;
        if (!round) root_refresh(p);
    }
    return PLAT_ERR_FILE_NOT_FOUND;
}

/* A program wrote to the item before it was complete. */
static bool changed(HANDLE h) {
    BYTE info[sizeof(CF_PLACEHOLDER_STANDARD_INFO) + 64];
    DWORD got = 0;
    return SUCCEEDED(CfGetPlaceholderInfo(h, CF_PLACEHOLDER_INFO_STANDARD, info, sizeof info, &got)) &&
           ((const CF_PLACEHOLDER_STANDARD_INFO *)info)->ModifiedDataSize.QuadPart > 0;
}

/* All bytes are on the disk. */
static bool complete(HANDLE h, uint64_t size) {
    BYTE info[sizeof(CF_PLACEHOLDER_STANDARD_INFO) + 64];
    DWORD got = 0;
    if (FAILED(CfGetPlaceholderInfo(h, CF_PLACEHOLDER_INFO_STANDARD, info, sizeof info, &got))) return false;
    const CF_PLACEHOLDER_STANDARD_INFO *s = (const CF_PLACEHOLDER_STANDARD_INFO *)info;
    LARGE_INTEGER now;
    if (GetFileSizeEx(h, &now)) size = (uint64_t)now.QuadPart;   /* a program can have written more */
    return (uint64_t)s->OnDiskDataSize.QuadPart >= size;
}

/* Two handles of an item: ask is overlapped, for hydrate only. look is an ordinary one. */
typedef struct Hands { HANDLE ask, look; } Hands;

static bool hands_open(Hands *h, const wchar_t *path) {
    const DWORD access = FILE_READ_ATTRIBUTES | FILE_WRITE_ATTRIBUTES;
    h->look = CreateFileW(path, access, SHARE_ALL, NULL, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    h->ask = h->look == INVALID_HANDLE_VALUE ? NULL : CreateFileW(path, access, SHARE_ALL, NULL, OPEN_EXISTING,
                                                                  FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_OVERLAPPED, NULL);
    if (h->look != INVALID_HANDLE_VALUE && h->ask != INVALID_HANDLE_VALUE) return true;
    const DWORD e = GetLastError();
    if (h->look != INVALID_HANDLE_VALUE) CloseHandle(h->look);
    *h = (Hands){ 0 };
    SetLastError(e);
    return false;
}
static void hands_close(Hands *h) {
    if (h->ask) CloseHandle(h->ask);
    if (h->look) CloseHandle(h->look);
    *h = (Hands){ 0 };
}

/* Ends each request of the item that waits, with an error. A request can wait for an answer of a helper that is not there
 * any more, and each later request for the same bytes then waits too. */
static void end_requests(PlatInstant *p, const Hands *h) {
    CF_CALLBACK_INFO ci = { 0 };
    if (!GetFileSizeEx(h->look, &ci.FileSize) || FAILED(CfGetTransferKey(h->look, &ci.TransferKey))) return;
    ci.ConnectionKey = p->link.key;
    cloud_transfer(&ci, NULL, 0, ci.FileSize.QuadPart, true);
    CfReleaseTransferKey(h->look, &ci.TransferKey);
}

/* Asks Windows for a range of an item, and waits for it. */
static HRESULT hydrate(PlatInstant *p, uint32_t item, const Hands *h, LONGLONG at, LONGLONG n) {
    Play *play = &p->play[item];
    LARGE_INTEGER from, len;
    OVERLAPPED *ov = calloc(1, sizeof *ov);
    if (!ov) return E_OUTOFMEMORY;
    ov->hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!ov->hEvent) { free(ov); return HRESULT_FROM_WIN32(GetLastError()); }
    from.QuadPart = at;
    len.QuadPart = n;
    InterlockedExchange64(&play->seen, (LONG64)GetTickCount64());
    HRESULT hr = CfHydratePlaceholder(h->ask, from, len, CF_HYDRATE_FLAG_NONE, ov);
    if (hr == HRESULT_FROM_WIN32(ERROR_IO_PENDING)) {
        DWORD got = 0;
        int lost = 0;
        while (WaitForSingleObject(ov->hEvent, 200) == WAIT_TIMEOUT) {
            /* Windows can write the result of a cancelled request and not set its event. It can still use the memory: ov stays */
            if (lost > 1 && HasOverlappedIoCompleted(ov)) return HRESULT_FROM_WIN32(ERROR_OPERATION_ABORTED);
            if (play->busy || GetTickCount64() - (ULONGLONG)play->seen <= LOST_MS) continue;
            if (!lost++) end_requests(p, h);
            else CancelIoEx(h->ask, ov);
        }
        hr = GetOverlappedResult(h->ask, ov, &got, FALSE) ? S_OK : HRESULT_FROM_WIN32(GetLastError());
    }
    CloseHandle(ov->hEvent);
    free(ov);
    return hr;
}
/* The request ended because of another one: the refusal of a scan, the end of a program, or a request that Windows lost. It is
 * no error of the source or the target. */
static bool ask_again(HRESULT hr) {
    return hr == HRESULT_FROM_WIN32(ERROR_CLOUD_FILE_UNSUCCESSFUL) || hr == HRESULT_FROM_WIN32(ERROR_CLOUD_FILE_REQUEST_CANCELED) ||
           hr == HRESULT_FROM_WIN32(ERROR_CLOUD_FILE_REQUEST_ABORTED) || hr == HRESULT_FROM_WIN32(ERROR_OPERATION_ABORTED);
}

/* The first bytes from *at on that are not on the disk: [*at, *end). False: all are there. */
static bool next_hole(HANDLE h, LONGLONG *at, LONGLONG *end, LONGLONG size) {
    while (*at < size) {
        CF_FILE_RANGE there[2] = { 0 };
        LARGE_INTEGER from, len;
        DWORD got = 0;
        from.QuadPart = *at;
        len.QuadPart = CF_EOF;
        *end = size;
        const HRESULT hr = CfGetPlaceholderRangeInfo(h, CF_PLACEHOLDER_RANGE_INFO_ONDISK, from, len, there, sizeof there, &got);
        if (FAILED(hr) && hr != HRESULT_FROM_WIN32(ERROR_MORE_DATA)) return true;      /* nothing after *at is on the disk */
        const DWORD n = got / (DWORD)sizeof *there;
        if (!n) return true;
        if (there[0].StartingOffset.QuadPart > *at) { *end = min(there[0].StartingOffset.QuadPart, size); return true; }
        *at = max(*at, there[0].StartingOffset.QuadPart + there[0].Length.QuadPart);
        if (n > 1 && there[1].StartingOffset.QuadPart > *at) {
            *end = min(there[1].StartingOffset.QuadPart, size);
            return *at < size;
        }
    }
    return false;
}

/* From at to the free page at the end of its block. */
static LONGLONG to_free_page(LONGLONG at, LONGLONG block, LONGLONG size) {
    const LONGLONG end = (at / block + 1) * block;
    return end >= size ? size - at : end - PAGE - at;
}

/* The bytes that a program needs next. *next: where the last call was. False: it has enough. */
static bool ahead_step(PlatInstant *p, uint32_t item, const Hands *h, LONGLONG end_of_read, LONGLONG *next) {
    const LONGLONG size = (LONGLONG)p->items[item].size, at = end_of_read & ~(PAGE - 1);
    LONGLONG from, to;
    if (due_late(p, item, &from, &to)) {                       /* the bytes are there, so this makes only the validation */
        hydrate(p, item, h, from, to - from);
        return true;
    }
    if (at > *next || at + LEAD < *next) *next = at;             /* it goes on, or it went to a different place */
    if (*next >= size || *next >= at + LEAD) return false;
    LONGLONG end;
    if (!next_hole(h->look, next, &end, size)) { *next = size; return false; }
    if (*next >= at + LEAD) return false;
    const LONGLONG n = min(end - *next, to_free_page(*next, SLICE, size));
    if (n > 0) {
        InterlockedIncrement(&p->hungry);
        const HRESULT hr = hydrate(p, item, h, *next, n);
        InterlockedDecrement(&p->hungry);
        if (FAILED(hr)) return false;
    }
    *next += n > 0 ? n : PAGE;
    return true;
}

/* All bytes to the disk. One request for the complete file is much faster than slices. But it holds each program that reads or
 * opens the file until the copy comes to its place, so a video that a program uses gets slices. */
static HRESULT fill_bytes(PlatInstant *p, uint32_t item, const wchar_t *path) {
    Play *play = &p->play[item];
    Hands h;
    LARGE_INTEGER now;
    if (!hands_open(&h, path)) return HRESULT_FROM_WIN32(GetLastError());
    const LONGLONG size = GetFileSizeEx(h.look, &now) ? now.QuadPart : (LONGLONG)p->items[item].size;   /* a program can write */
    while (InterlockedCompareExchange(&play->owner, COPY, NOBODY) != NOBODY) Sleep(5);
    HRESULT hr = S_OK;
    LONGLONG next[PLAYS] = { 0 };
    int again = 0;
    bool last = false;                                           /* the last pass gets the free pages */
    for (LONGLONG at = 0;;) {
        const bool parts = in_parts(p, item);
        LONGLONG end;
        if (!parts) { at = 0; last = true; }
        for (bool more = parts; more;) {
            more = false;
            for (int i = 0; i < PLAYS; i++)
                if ((uint32_t)p->ahead[i].who == item + 1 && recent(&p->ahead[i].when)) more |= ahead_step(p, item, &h, p->ahead[i].end, &next[i]);
        }
        if (!next_hole(h.look, &at, &end, size)) {
            if (last) break;
            last = true;
            at = 0;
            continue;
        }
        LONGLONG n = min(end - at, to_free_page(at, SLICE, size));
        if (!parts) n = CF_EOF;
        else if (last) n = min(end - at, SLICE);
        if (n <= 0 && parts) { at += PAGE; continue; }
        hr = hydrate(p, item, &h, at, n);
        if (SUCCEEDED(hr)) {
            again = parts ? 0 : again + 1;                       /* all bytes, or a program wrote to the file */
            if (parts) at += n;
            if (again < 5) continue;
            break;
        }
        if (!ask_again(hr) || p->error[item] || ++again > 500) break;
        Sleep(10);
    }
    InterlockedExchange(&play->owner, NOBODY);
    hands_close(&h);
    return hr;
}

static PlatErr fill_open(PlatInstant *p, uint32_t item, HANDLE h, const wchar_t *path) {
    copy_extras(p, item, path);
    InterlockedExchange(&p->error[item], 0);
    HRESULT hr = fill_bytes(p, item, path);
    PlatErr e = (PlatErr)InterlockedExchange(&p->error[item], 0);
    if (FAILED(hr)) return e ? e : cloud_err(hr);
    if (!complete(h, p->items[item].size)) return e ? e : PLAT_ERR_IO_INCOMPLETE;
    /* an ordinary file from now on. A program that has it open can stop this; settle does it then */
    CfRevertPlaceholder(h, CF_REVERT_FLAG_NONE, NULL);
    if (p->items[item].attrs & FILE_ATTRIBUTE_READONLY) {
        FILE_BASIC_INFO b;
        if (GetFileInformationByHandleEx(h, FileBasicInfo, &b, sizeof b) && !(b.FileAttributes & FILE_ATTRIBUTE_READONLY) &&
            (uint64_t)b.LastWriteTime.QuadPart == p->items[item].written) {
            FILE_BASIC_INFO set = { 0 };
            set.FileAttributes = b.FileAttributes | FILE_ATTRIBUTE_READONLY;
            SetFileInformationByHandle(h, FileBasicInfo, &set, sizeof set);
        }
    }
    return PLAT_ERR_SUCCESS;
}

/* The next bytes of a file that a program plays, when the copy does not work on it. The handles stay open for a short time after
 * the last request, so that their end cancels nothing. */
static unsigned read_ahead(void *arg) {
    Ahead *a = arg;
    PlatInstant *p = a->p;
    Hands h = { 0 };
    LONG64 of = 0;
    LONGLONG next = 0;
    ULONGLONG used = 0;
    while (!p->quit) {
        const LONG64 me = a->who;
        if (h.ask && (me != of || GetTickCount64() - used > 500)) hands_close(&h);
        if (me != of) next = 0;
        of = me;
        if (!me) { plat_wait(a->go, PLAT_FOREVER); continue; }
        const uint32_t item = (uint32_t)me - 1;
        bool more = false;
        if (!recent(&a->when) || !p->play[item].when) {
            if (!h.ask) { InterlockedExchange64(&a->who, 0); continue; }
        } else if (InterlockedCompareExchange(&p->play[item].owner, AHEAD, NOBODY) == NOBODY) {
            HANDLE is;
            wchar_t *path;
            bool ordinary;
            if (!h.ask && !item_open(p, item, 0, &is, &path, &ordinary)) {
                if (hands_open(&h, path)) used = GetTickCount64();
                CloseHandle(is);
                free(path);
            }
            more = h.ask && ahead_step(p, item, &h, a->end, &next);
            if (more) used = GetTickCount64();
            InterlockedExchange(&p->play[item].owner, NOBODY);
        }
        if (!more) plat_wait(a->go, 20);
    }
    hands_close(&h);
    return 0;
}

static void ahead_end(PlatInstant *p) {
    InterlockedExchange(&p->quit, 1);
    for (int i = 0; i < PLAYS; i++) {
        Ahead *a = &p->ahead[i];
        if (!a->started) continue;
        while (!a->t && a->started == 1) Sleep(1);       /* plays starts it now */
        plat_event_set(a->go);
        if (a->t) { plat_thread_join(a->t, PLAT_FOREVER); plat_thread_free(a->t); }
        a->t = NULL;
        a->started = 0;
    }
}

PlatErr plat_instant_fill(PlatInstant *p, uint32_t item) {
    if (item >= p->count) return PLAT_ERR_INVALID_PARAMETER;
    HANDLE h;
    wchar_t *path;
    bool ordinary;
    PlatErr e = item_open(p, item, FILE_WRITE_ATTRIBUTES | WRITE_DAC, &h, &path, &ordinary);
    if (e) return ordinary ? PLAT_ERR_SUCCESS : e;
    e = fill_open(p, item, h, path);
    CloseHandle(h);
    free(path);
    return e;
}

/* ---- the walk ----------------------------------------------------------------------------------------------------------------- */

typedef struct Walk { PlatInstant *p; uint32_t *out; int cap, found; bool unread; size_t base; } Walk;

static void walk(Walk *w, const wchar_t *dir) {
    size_t n = wcslen(dir);
    wchar_t *pattern = malloc((n + 3) * sizeof *pattern);
    if (!pattern) { w->unread = true; return; }
    swprintf(pattern, n + 3, L"%ls\\*", dir);
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileExW(pattern, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
    free(pattern);
    if (f == INVALID_HANDLE_VALUE) {
        /* a folder that this user cannot read got no item from this user */
        DWORD e = GetLastError();
        if (e != ERROR_ACCESS_DENIED && e != ERROR_FILE_NOT_FOUND && e != ERROR_PATH_NOT_FOUND) w->unread = true;
        return;
    }
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        bool sub = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (sub && (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && IsReparseTagNameSurrogate(fd.dwReserved0)) continue;
        if (!sub && !(fd.dwFileAttributes & NO_BYTES_ATTRS)) continue;
        size_t m = n + wcslen(fd.cFileName) + 2;
        wchar_t *path = malloc(m * sizeof *path);
        if (!path) { w->unread = true; break; }
        swprintf(path, m, L"%ls\\%ls", dir, fd.cFileName);
        if (sub) walk(w, path);
        else {
            HANDLE h = CreateFileW(path, FILE_READ_ATTRIBUTES, SHARE_ALL, NULL, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, NULL);
            if (h == INVALID_HANDLE_VALUE) {
                DWORD e = GetLastError();
                if (e != ERROR_FILE_NOT_FOUND && e != ERROR_PATH_NOT_FOUND) w->unread = true;
            } else {
                BYTE info[sizeof(CF_PLACEHOLDER_BASIC_INFO) + 64];
                DWORD got = 0;
                uint32_t item = 0;
                const CF_PLACEHOLDER_BASIC_INFO *b = (const CF_PLACEHOLDER_BASIC_INFO *)info;
                if (SUCCEEDED(CfGetPlaceholderInfo(h, CF_PLACEHOLDER_INFO_BASIC, info, sizeof info, &got)) &&
                    is_ours(w->p, b->FileIdentity, b->FileIdentityLength, &item)) {
                    const wchar_t *rel = path + w->base;
                    plat_lock(&w->p->path_lock);
                    free(w->p->at[item]);
                    w->p->at[item] = wcscmp(rel, w->p->items[item].rel) ? _wcsdup(rel) : NULL;
                    plat_unlock(&w->p->path_lock);
                    if (w->found < w->cap) w->out[w->found] = item;
                    w->found++;
                }
                if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
            }
        }
        free(path);
    } while (FindNextFileW(f, &fd));
    if (GetLastError() != ERROR_NO_MORE_FILES) w->unread = true;
    FindClose(f);
}

int plat_instant_left(PlatInstant *p, uint32_t *out, int cap) {
    root_refresh(p);
    plat_lock_shared(&p->path_lock);
    wchar_t *root = _wcsdup(p->root);
    plat_unlock_shared(&p->path_lock);
    if (!root) return -1;
    Walk w = { p, out, cap, 0, false, wcslen(root) + 1 };
    walk(&w, root);
    free(root);
    return w.unread ? -1 : w.found;
}

/* ---- the end ---------------------------------------------------------------------------------------------------------------------- */

static bool delete_open(HANDLE h) {
    /* the name goes away now, also when a program has the file open. Else a stop waits for the end of a player */
    FILE_DISPOSITION_INFO_EX now = { FILE_DISPOSITION_FLAG_DELETE | FILE_DISPOSITION_FLAG_POSIX_SEMANTICS };
    if (SetFileInformationByHandle(h, FileDispositionInfoEx, &now, sizeof now)) return true;
    FILE_DISPOSITION_INFO d = { TRUE };
    return SetFileInformationByHandle(h, FileDispositionInfo, &d, sizeof d) != 0;
}

void plat_instant_drop(PlatInstant *p, uint32_t item) {
    if (item >= p->count) return;
    HANDLE h;
    wchar_t *path;
    bool ordinary;
    if (item_open(p, item, DELETE, &h, &path, &ordinary)) return;
    if (!complete(h, p->items[item].size) && !changed(h)) delete_open(h);
    CloseHandle(h);
    free(path);
}

void plat_instant_keep(PlatInstant *p, uint32_t item) {
    if (item >= p->count) return;
    HANDLE h;
    wchar_t *path;
    bool ordinary;
    if (item_open(p, item, FILE_WRITE_ATTRIBUTES | WRITE_DAC, &h, &path, &ordinary)) return;
    if (changed(h)) {
        InterlockedExchange8(&p->zeros[item], 1);
        fill_open(p, item, h, path);
    }
    CloseHandle(h);
    free(path);
}

PlatErr plat_instant_renew(PlatInstant *p, uint32_t item, const PlatInstantItem *now) {
    if (item >= p->count) return PLAT_ERR_INVALID_PARAMETER;
    HANDLE h;
    wchar_t *path;
    bool ordinary;
    PlatErr e = item_open(p, item, DELETE, &h, &path, &ordinary);
    if (e) return e;
    if (changed(h)) e = PLAT_ERR_LOCK_VIOLATION;
    else if (!delete_open(h)) e = GetLastError();
    CloseHandle(h);
    if (!e && GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES) e = PLAT_ERR_SHARING_VIOLATION;
    if (!e) {
        InterlockedExchange8(&p->extras[item], 0);
        if (!now->size) {
            if (!make_empty(path, now, false)) e = GetLastError();
        } else {
            /* the item goes back to the folder where it is now, with its first name */
            *wcsrchr(path, L'\\') = 0;
            e = cloud_err(make_placeholders(p, path, &item, 1, false));
        }
    }
    free(path);
    return e;
}

PlatErr plat_instant_settle(PlatInstant *p) {
    if (plat_instant_left(p, NULL, 0) != 0) return PLAT_ERR_BUSY;
    ahead_end(p);                                       /* all bytes are there */
    if (p->link.connected) {
        HRESULT hr = cloud_disconnect(&p->link);
        if (FAILED(hr)) return cloud_err(hr);
    }
    /* no program can take bytes away again, so the walk above is still correct */
    HRESULT hr = CfUnregisterSyncRoot(p->root);
    if (FAILED(hr) && hr != HRESULT_FROM_WIN32(ERROR_CLOUD_FILE_NOT_UNDER_SYNC_ROOT) && hr != HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) &&
        hr != HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND)) {
        root_connect(p);
        return cloud_err(hr);
    }
    return PLAT_ERR_SUCCESS;
}

void plat_instant_close(PlatInstant *p) {
    if (!p) return;
    ahead_end(p);
    if (p->link.connected) cloud_disconnect(&p->link);               /* no callback runs after this */
    ahead_end(p);                                       /* a callback can have started a thread */
    for (int i = 0; i < PLAYS; i++) if (p->ahead[i].go) plat_event_free(p->ahead[i].go);
    if (p->dir != INVALID_HANDLE_VALUE) CloseHandle(p->dir);
    free(p->root);
    free((void *)p->error);
    free((void *)p->extras);
    free((void *)p->zeros);
    for (uint32_t i = 0; p->at && i < p->count; i++) free(p->at[i]);
    free(p->at);
    free(p->play);
    free(p);
}

/* ---- the helper process ---------------------------------------------------------------------------------------------------------- */

bool plat_instant_at_sign_in(const PlatChar *label, const PlatChar *exe, const PlatChar *args, bool on) {
    static const wchar_t run[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
    /* one value for each state folder: a portable Conqueror does not change the value of the installed one */
    uint32_t hash = 2166136261u;
    for (const wchar_t *c = args; *c; c++) hash = (hash ^ (uint32_t)towlower(*c)) * 16777619u;
    wchar_t name[64];
    swprintf(name, 64, L"%.50ls %08x", label, hash);
    if (!on) {
        LSTATUS e = RegDeleteKeyValueW(HKEY_CURRENT_USER, run, name);
        return !e || e == ERROR_FILE_NOT_FOUND;
    }
    size_t n = wcslen(exe) + wcslen(args) + 4;
    wchar_t *line = malloc(n * sizeof *line);
    if (!line) return false;
    swprintf(line, n, L"\"%ls\" %ls", exe, args);
    LSTATUS e = RegSetKeyValueW(HKEY_CURRENT_USER, run, name, REG_SZ, line, (DWORD)((wcslen(line) + 1) * sizeof *line));
    free(line);
    return !e;
}

void *plat_instant_lock(const PlatChar *lock_file) {
    HANDLE h = CreateFileW(lock_file, GENERIC_READ | GENERIC_WRITE | DELETE, 0, NULL, OPEN_ALWAYS, FILE_FLAG_DELETE_ON_CLOSE, NULL);
    return h == INVALID_HANDLE_VALUE ? NULL : h;
}

void plat_instant_unlock(void *lock) { if (lock) CloseHandle(lock); }
