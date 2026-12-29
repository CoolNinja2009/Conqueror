/* seed.c: seeds with the Cloud Files API (plat_seed.h). A seed is a placeholder without its bytes, in a sync root of the
 * process ConquerorSeeds. instant.c has the facts about the API that both files need. The facts about seeds, measured on Windows 11
 * build 26300, are in docs/plans/m27-seeds.md. The most important ones:
 * - The policy is FULL: a program gets its first byte when all bytes are there. With another policy CopyFile fails (error 379).
 * - CfUnregisterSyncRoot deletes each seed. So only plat_seeds_release calls it, after a walk that found no seed.
 * - Windows removes the bytes of a complete placeholder when a program asks for that. So a file with its bytes becomes an ordinary
 *   file (CfRevertPlaceholder), and on_dehydrate refuses.
 * - No callback comes for a folder that moves with its seeds. The host finds these seeds by their file ids. */
#include "cloud.h"

#include <shlobj.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../plat_paths.h"
#include "../plat_seed.h"

#define ID_MAGIC 0x31534E43u              /* "CNS1" */
#define ROOTS 256
#define GIVES 64                          /* so many seeds get bytes at a time */
#define PIECE (1u << 20)                  /* one transfer */
#define ALIVE_MS 10000                    /* a source that needs a long time to start: Windows gives up after 60 seconds */

typedef struct SeedId { uint32_t magic, version; PlatSeedId id; } SeedId;

/* path: "\\?\C:\x", no separator at the end. gone: this folder was deleted, and the path can be a new folder now */
typedef struct Root { PlatSeeds *p; wchar_t *path; CloudLink link; bool gone; } Root;

typedef struct Give {                     /* a request for bytes that runs */
    uint64_t seed;                        /* 0: free */
    CF_CONNECTION_KEY key;
    CF_TRANSFER_KEY transfer;
    int64_t size;
    volatile LONG64 sent;
} Give;

struct PlatSeeds {
    PlatSeedHost host;
    PlatLock lock;                        /* root, n, give */
    Root *root[ROOTS];
    int n;
    Give give[GIVES];
    PlatThread *alive;
    PlatEvent *quit;
};

/* ---- names ------------------------------------------------------------------------------------------------------------------ */

static size_t trimmed(const wchar_t *s) {
    size_t n = wcslen(s);
    while (n && s[n - 1] == L'\\') n--;
    return n;
}
/* path is dir or an item below it. Both without "\\?\". */
static bool within(const wchar_t *path, const wchar_t *dir) {
    const size_t n = trimmed(dir);
    return n && !_wcsnicmp(path, dir, n) && (!path[n] || path[n] == L'\\');
}
static const wchar_t *plain(const wchar_t *path) { return wcsncmp(path, L"\\\\?\\", 4) ? path : path + 4; }

/* The folder as the disk names it: without links, in "C:\x" form. */
static bool real_dir(const wchar_t *dir, wchar_t *out, int cap) {
    wchar_t *in = cloud_long_path(dir), *buf = malloc(WIN_CLOUD_PATH * sizeof *buf);
    HANDLE h = in && buf ? CreateFileW(in, FILE_READ_ATTRIBUTES, SHARE_ALL, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL)
                         : INVALID_HANDLE_VALUE;
    const DWORD n = h == INVALID_HANDLE_VALUE ? 0 : GetFinalPathNameByHandleW(h, buf, WIN_CLOUD_PATH, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    const DWORD e = GetLastError();
    bool ok = n && n < WIN_CLOUD_PATH && plain(buf)[1] == L':' && (int)wcslen(plain(buf)) < cap;
    if (ok) wcscpy_s(out, (size_t)cap, plain(buf));
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    free(in);
    free(buf);
    SetLastError(ok ? 0 : n ? ERROR_NOT_SUPPORTED : e);
    return ok;
}

static bool known(REFKNOWNFOLDERID id, wchar_t out[MAX_PATH]) {
    PWSTR s = NULL;
    const bool ok = SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_DONT_VERIFY, NULL, &s)) && wcslen(s) < MAX_PATH;
    if (ok) wcscpy_s(out, MAX_PATH, s);
    CoTaskMemFree(s);
    return ok;
}

/* The folder whose items can be roots: the profile of the user, the folder for temporary files or the drive. False: nothing in dir
 * can be a seed, because Windows or the installed programs use it. */
static bool base_of(const wchar_t *dir, wchar_t out[MAX_PATH]) {
    wchar_t s[MAX_PATH], tmp[MAX_PATH] = L"";
    if (GetTempPathW(MAX_PATH, s) && real_dir(s, tmp, MAX_PATH) && within(dir, tmp)) { wcscpy_s(out, MAX_PATH, tmp); return true; }
    const KNOWNFOLDERID *const no[] = { &FOLDERID_Windows, &FOLDERID_ProgramFiles, &FOLDERID_ProgramFilesX86, &FOLDERID_ProgramData,
                                        &FOLDERID_LocalAppData, &FOLDERID_RoamingAppData, &FOLDERID_LocalAppDataLow };
    for (size_t i = 0; i < sizeof no / sizeof *no; i++) if (known(no[i], s) && within(dir, s)) return false;
    static const wchar_t *const part[] = { L"\\$Recycle.Bin\\", L"\\System Volume Information\\", L"\\WindowsApps\\", L"\\.git\\" };
    wchar_t *all = malloc((wcslen(dir) + 2) * sizeof *all);
    bool bad = !all;
    if (all) {
        swprintf(all, wcslen(dir) + 2, L"%ls\\", dir);
        for (size_t i = 0; i < sizeof part / sizeof *part && !bad; i++) {
            const size_t n = wcslen(part[i]);
            for (const wchar_t *c = all; *c && !bad; c++) bad = !_wcsnicmp(c, part[i], n);
        }
    }
    free(all);
    if (bad) return false;
    if (known(&FOLDERID_Profile, s)) {
        if (within(dir, s)) { wcscpy_s(out, MAX_PATH, s); return true; }
        wchar_t *end = wcsrchr(s, L'\\');                /* the folder of all users */
        if (end && end > s + 2) { *end = 0; if (within(dir, s)) return false; }
    }
    swprintf(out, MAX_PATH, L"%c:", dir[0]);
    return true;
}

static PlatSeedNo volume_of(const wchar_t *dir) {
    wchar_t volume[MAX_PATH + 1], fs[32] = L"";
    if (!GetVolumePathNameW(dir, volume, MAX_PATH + 1) || wcslen(volume) != 3 || GetDriveTypeW(volume) != DRIVE_FIXED ||
        !GetVolumeInformationW(volume, NULL, 0, NULL, NULL, NULL, fs, 32) || _wcsicmp(fs, L"NTFS")) return PLAT_SEED_NO_DISK;
    return PLAT_SEED_YES;
}

/* A sync root of seeds, also of a process that ended. */
static bool is_seed_root(const wchar_t *dir) {
    BYTE info[sizeof(CF_SYNC_ROOT_STANDARD_INFO) + 1024];
    DWORD got = 0;
    if (FAILED(CfGetSyncRootInfoByPath(dir, CF_SYNC_ROOT_INFO_STANDARD, info, sizeof info, &got))) return false;
    const CF_SYNC_ROOT_STANDARD_INFO *i = (const CF_SYNC_ROOT_STANDARD_INFO *)info;
    uint32_t magic = 0;
    if (i->SyncRootIdentityLength == sizeof magic) memcpy(&magic, i->SyncRootIdentity, sizeof magic);
    return magic == ID_MAGIC;
}

PlatSeedNo plat_seed_can_be_in(const PlatChar *dir) {
    wchar_t *real = malloc(WIN_CLOUD_PATH * sizeof *real), base[MAX_PATH];
    PlatSeedNo r = PLAT_SEED_NO_FILE;
    if (real && real_dir(dir, real, WIN_CLOUD_PATH)) {
        r = volume_of(real);
        if (!r && (!base_of(real, base) || trimmed(real) <= trimmed(base))) r = PLAT_SEED_NO_PLACE;
        if (!r && cloud_in_root(real) && !is_seed_root(real)) r = PLAT_SEED_NO_CLOUD;
    } else if (real && GetLastError() == ERROR_NOT_SUPPORTED) r = PLAT_SEED_NO_DISK;
    free(real);
    return r;
}

static bool read_id(HANDLE h, PlatSeedId *out) {
    BYTE info[sizeof(CF_PLACEHOLDER_BASIC_INFO) + 512];
    DWORD got = 0;
    SeedId id;
    if (FAILED(CfGetPlaceholderInfo(h, CF_PLACEHOLDER_INFO_BASIC, info, sizeof info, &got))) return false;
    const CF_PLACEHOLDER_BASIC_INFO *b = (const CF_PLACEHOLDER_BASIC_INFO *)info;
    if (b->FileIdentityLength != sizeof id) return false;
    memcpy(&id, b->FileIdentity, sizeof id);
    if (id.magic != ID_MAGIC) return false;
    if (out) *out = id.id;
    return true;
}

static HANDLE open_item(const wchar_t *path, DWORD access) {
    wchar_t *s = cloud_long_path(path);
    HANDLE h = s ? CreateFileW(s, access | FILE_READ_ATTRIBUTES, SHARE_ALL, NULL, OPEN_EXISTING,
                               FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, NULL) : INVALID_HANDLE_VALUE;
    const DWORD e = GetLastError();
    free(s);
    SetLastError(e);
    return h;
}

PlatSeedNo plat_seed_can(const PlatChar *path) {
    HANDLE h = open_item(path, 0);
    BY_HANDLE_FILE_INFORMATION i;
    if (h == INVALID_HANDLE_VALUE) return PLAT_SEED_NO_FILE;
    const bool ok = GetFileInformationByHandle(h, &i) != 0, seed = ok && (i.dwFileAttributes & NO_BYTES_ATTRS) && read_id(h, NULL);
    CloseHandle(h);
    if (!ok || (i.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return PLAT_SEED_NO_FILE;
    if (seed) return PLAT_SEED_IS_SEED;
    if (i.dwFileAttributes & (NO_BYTES_ATTRS | FILE_ATTRIBUTE_PINNED | FILE_ATTRIBUTE_UNPINNED)) return PLAT_SEED_NO_CLOUD;
    if (i.nNumberOfLinks > 1) return PLAT_SEED_NO_LINKS;
    if (i.dwFileAttributes & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_ENCRYPTED | FILE_ATTRIBUTE_COMPRESSED |
                              FILE_ATTRIBUTE_SPARSE_FILE | FILE_ATTRIBUTE_REPARSE_POINT)) return PLAT_SEED_NO_ATTRS;
    wchar_t *dir = _wcsdup(path), *end = dir ? wcsrchr(dir, L'\\') : NULL;
    if (end) end[end > dir && end[-1] == L':' ? 1 : 0] = 0;
    const PlatSeedNo r = end ? plat_seed_can_be_in(dir) : PLAT_SEED_NO_FILE;
    free(dir);
    return r;
}

bool plat_seed_read(const PlatChar *path, PlatSeedId *out) {
    HANDLE h = open_item(path, 0);
    if (h == INVALID_HANDLE_VALUE) return false;
    FILE_ATTRIBUTE_TAG_INFO t;
    const bool ok = GetFileInformationByHandleEx(h, FileAttributeTagInfo, &t, sizeof t) && (t.FileAttributes & NO_BYTES_ATTRS) && read_id(h, out);
    CloseHandle(h);
    if (!ok) SetLastError(ERROR_NOT_FOUND);
    return ok;
}

static bool zone_value(const char *text, const char *name, char *out, int cap) {
    const char *at = strstr(text, name);
    out[0] = 0;
    if (!at) return false;
    at += strlen(name);
    const size_t len = strcspn(at, "\r\n");
    if (!len || len >= (size_t)cap || (_strnicmp(at, "https://", 8) && _strnicmp(at, "http://", 7))) return false;
    memcpy(out, at, len);
    out[len] = 0;
    return true;
}

bool plat_seed_origin(const PlatChar *path, char *url, char *page, int cap) {
    static const wchar_t suffix[] = L":Zone.Identifier";
    const size_t n = wcslen(path) + 8 + sizeof suffix / sizeof *suffix;
    wchar_t *s = malloc(n * sizeof *s), *full = cloud_long_path(path);
    char buf[8192];
    DWORD got = 0;
    if (s && full) {
        swprintf(s, n, L"%ls%ls", full, suffix);
        HANDLE h = CreateFileW(s, GENERIC_READ, SHARE_ALL, NULL, OPEN_EXISTING, 0, NULL);
        if (h != INVALID_HANDLE_VALUE) {
            if (!ReadFile(h, buf, sizeof buf - 1, &got, NULL)) got = 0;
            CloseHandle(h);
        }
    }
    free(s);
    free(full);
    buf[got] = 0;
    zone_value(buf, "ReferrerUrl=", page, cap);
    return zone_value(buf, "HostUrl=", url, cap);
}

/* ---- the callbacks -------------------------------------------------------------------------------------------------------------- */

static bool by_program(const CF_CALLBACK_INFO *ci) { return !ci->ProcessInfo || ci->ProcessInfo->ProcessId != GetCurrentProcessId(); }

static bool id_of(const CF_CALLBACK_INFO *ci, PlatSeedId *out) {
    SeedId id;
    if (ci->FileIdentityLength != sizeof id) return false;
    memcpy(&id, ci->FileIdentity, sizeof id);
    *out = id.id;
    return id.magic == ID_MAGIC;
}

static wchar_t *path_of(const CF_CALLBACK_INFO *ci) {
    const wchar_t *v = ci->VolumeDosName ? ci->VolumeDosName : L"", *s = ci->NormalizedPath ? ci->NormalizedPath : L"";
    const size_t n = wcslen(v) + wcslen(s) + 1;
    wchar_t *out = malloc(n * sizeof *out);
    if (out) {
        swprintf(out, n, L"%ls%ls", v, s);
        if (!wcsncmp(out, L"\\\\?\\", 4)) memmove(out, out + 4, (wcslen(out) - 3) * sizeof *out);    /* Windows gives both forms */
    }
    return out;
}

/* One fetch: the range [off, end) in blocks. put cuts each block into pieces, so that Windows sees that the work goes on. */
typedef struct Fetch {
    const CF_CALLBACK_INFO *ci;
    CloudLink *link;
    Give *give;
    int64_t off, end;
    uint32_t first, count;                /* its blocks */
    uint8_t *there;
    uint32_t next;
    bool failed;
} Fetch;

static int64_t fetch_next(void *to) {
    Fetch *f = to;
    if (f->failed || f->link->leaving) return -1;
    while (f->next < f->count && f->there[f->next]) f->next++;
    return f->next < f->count ? (int64_t)f->first + f->next : -1;
}

static bool fetch_put(void *to, uint32_t block, const void *bytes, uint32_t n) {
    Fetch *f = to;
    if (f->failed || f->link->leaving) return false;
    if (block < f->first || block >= f->first + f->count || f->there[block - f->first]) return true;
    const int64_t start = (int64_t)block * PLAT_SEED_BLOCK, a = max(start, f->off), b = min(start + (int64_t)n, f->end);
    for (int64_t at = a; at < b;) {
        const int64_t len = min(b - at, (int64_t)PIECE);
        if (FAILED(cloud_transfer(f->ci, (const char *)bytes + (at - start), at, len, false))) { f->failed = true; return false; }
        InterlockedAdd64(&f->give->sent, len);
        at += len;
    }
    f->there[block - f->first] = 1;
    return true;
}

/* A second request for a seed that gets its bytes already: the first one gives them. Two answers for the same bytes at a time can
 * stop the cloud files of the computer (instant.c). */
static Give *give_start(PlatSeeds *p, const CF_CALLBACK_INFO *ci, uint64_t seed, bool *again) {
    *again = false;
    for (;;) {
        Give *g = NULL;
        bool same = false;
        plat_lock(&p->lock);
        for (int i = 0; i < GIVES; i++) {
            if (p->give[i].seed == seed) same = true;
            else if (!p->give[i].seed && !g) g = &p->give[i];
        }
        if (g && !same) *g = (Give){ seed, ci->ConnectionKey, ci->TransferKey, ci->FileSize.QuadPart, 0 };
        plat_unlock(&p->lock);
        if (g && !same) return g;
        if (same) *again = true;
        Sleep(20);
    }
}
static void give_end(PlatSeeds *p, Give *g) { plat_lock(&p->lock); g->seed = 0; plat_unlock(&p->lock); }

void plat_seed_mark_web(const PlatChar *path) {
    static const char text[] = "[ZoneTransfer]\r\nZoneId=3\r\n";
    wchar_t *s = cloud_long_path(path), *name = s ? malloc((wcslen(s) + 20) * sizeof *name) : NULL;
    DWORD put;
    if (name) {
        swprintf(name, wcslen(s) + 20, L"%ls:Zone.Identifier", s);
        HANDLE h = CreateFileW(name, GENERIC_WRITE, SHARE_ALL, NULL, CREATE_ALWAYS, 0, NULL);
        if (h != INVALID_HANDLE_VALUE) { WriteFile(h, text, sizeof text - 1, &put, NULL); CloseHandle(h); }
    }
    free(name);
    free(s);
}
uint32_t plat_seed_mode(const PlatChar *path) { (void)path; return 0; }

/* All bytes of the range are on the disk. */
static bool range_there(const wchar_t *path, int64_t off, int64_t end) {
    HANDLE h = open_item(path, 0);
    CF_FILE_RANGE r = { 0 };
    LARGE_INTEGER from = { .QuadPart = off }, len = { .QuadPart = end - off };
    DWORD got = 0;
    if (h == INVALID_HANDLE_VALUE) return false;
    const HRESULT hr = CfGetPlaceholderRangeInfo(h, CF_PLACEHOLDER_RANGE_INFO_ONDISK, from, len, &r, sizeof r, &got);
    CloseHandle(h);
    return SUCCEEDED(hr) && got == sizeof r && r.StartingOffset.QuadPart <= off && r.StartingOffset.QuadPart + r.Length.QuadPart >= end;
}

static void on_fetch_in(Root *r, const CF_CALLBACK_INFO *ci, const CF_CALLBACK_PARAMETERS *cp) {
    PlatSeeds *p = r->p;
    Fetch f = { .ci = ci, .link = &r->link, .off = cp->FetchData.RequiredFileOffset.QuadPart };
    PlatSeedId id;
    f.end = f.off + cp->FetchData.RequiredLength.QuadPart;
    if (r->link.leaving) {
        InterlockedExchange64(&r->link.fetched, (LONG64)GetTickCount64());
        cloud_transfer(ci, NULL, f.off, f.end - f.off, true);
        return;
    }
    if (!id_of(ci, &id) || (uint64_t)ci->FileSize.QuadPart != id.size || f.end > ci->FileSize.QuadPart || f.end <= f.off) {
        cloud_transfer(ci, NULL, f.off, f.end - f.off, true);
        return;
    }
    wchar_t *path = path_of(ci);
    bool again;
    f.give = give_start(p, ci, id.seed, &again);
    if (again && path && range_there(path, f.off, f.end)) { give_end(p, f.give); free(path); return; }
    f.first = (uint32_t)(f.off / PLAT_SEED_BLOCK);
    f.count = (uint32_t)((f.end - 1) / PLAT_SEED_BLOCK) - f.first + 1;
    f.there = calloc(f.count, 1);
    PlatSeedAsk ask = { .to = &f, .next = fetch_next, .put = fetch_put };
    if (by_program(ci) && ci->ProcessInfo && ci->ProcessInfo->ImagePath) {
        const wchar_t *name = wcsrchr(ci->ProcessInfo->ImagePath, L'\\');
        wcsncpy_s(ask.program, 96, name ? name + 1 : ci->ProcessInfo->ImagePath, _TRUNCATE);
    }
    if (f.there) p->host.give(p->host.user, &id, &ask);
    bool all = f.there != NULL && !f.failed;
    for (uint32_t i = 0; all && i < f.count; i++) all = f.there[i] != 0;
    if (!all) {
        int64_t at = f.off;                              /* the first byte that did not come */
        for (uint32_t i = 0; f.there && i < f.count && f.there[i]; i++) at = min(((int64_t)f.first + i + 1) * PLAT_SEED_BLOCK, f.end);
        if (at < f.end) cloud_transfer(ci, NULL, at, f.end - at, true);
    }
    give_end(p, f.give);
    if (all && path) p->host.finish(p->host.user, &id, path);
    free(f.there);
    free(path);
}

/* The host compared the bytes with their hash. */
static void on_validate_in(Root *r, const CF_CALLBACK_INFO *ci, const CF_CALLBACK_PARAMETERS *cp) {
    CF_OPERATION_INFO oi = { 0 };
    CF_OPERATION_PARAMETERS op = { 0 };
    (void)r;
    oi.StructSize = sizeof oi;
    oi.Type = CF_OPERATION_TYPE_ACK_DATA;
    oi.ConnectionKey = ci->ConnectionKey;
    oi.TransferKey = ci->TransferKey;
    op.ParamSize = CF_SIZE_OF_OP_PARAM(AckData);
    op.AckData.Offset = cp->ValidateData.RequiredFileOffset;
    op.AckData.Length = cp->ValidateData.RequiredLength;
    CfExecute(&oi, &op);
}

/* Another program wants the bytes to go: only plat_seeds_shrink does that. */
static void on_dehydrate_in(Root *r, const CF_CALLBACK_INFO *ci, const CF_CALLBACK_PARAMETERS *cp) {
    CF_OPERATION_INFO oi = { 0 };
    CF_OPERATION_PARAMETERS op = { 0 };
    (void)r;
    (void)cp;
    oi.StructSize = sizeof oi;
    oi.Type = CF_OPERATION_TYPE_ACK_DEHYDRATE;
    oi.ConnectionKey = ci->ConnectionKey;
    oi.TransferKey = ci->TransferKey;
    op.ParamSize = CF_SIZE_OF_OP_PARAM(AckDehydrate);
    op.AckDehydrate.CompletionStatus = by_program(ci) ? (NTSTATUS)0xC000CF18L : 0;   /* STATUS_CLOUD_FILE_NOT_SUPPORTED */
    CfExecute(&oi, &op);
}

static void on_closed_in(Root *r, const CF_CALLBACK_INFO *ci, const CF_CALLBACK_PARAMETERS *cp) {
    PlatSeedId id;
    if (!by_program(ci) || (cp->CloseCompletion.Flags & CF_CALLBACK_CLOSE_COMPLETION_FLAG_DELETED) || !id_of(ci, &id)) return;
    wchar_t *path = path_of(ci);
    if (path) r->p->host.finish(r->p->host.user, &id, path);
    free(path);
}

static void on_renamed_in(Root *r, const CF_CALLBACK_INFO *ci, const CF_CALLBACK_PARAMETERS *cp) {
    PlatSeedId id;
    (void)cp;
    if (!id_of(ci, &id)) return;
    wchar_t *path = path_of(ci);
    if (path) r->p->host.moved(r->p->host.user, &id, path);
    free(path);
}

static void on_deleted_in(Root *r, const CF_CALLBACK_INFO *ci, const CF_CALLBACK_PARAMETERS *cp) {
    PlatSeedId id;
    (void)cp;
    if (id_of(ci, &id)) r->p->host.removed(r->p->host.user, &id);
}

#define CALLBACK_OF(name)                                                                                  \
    static void CALLBACK name(const CF_CALLBACK_INFO *ci, const CF_CALLBACK_PARAMETERS *cp) {              \
        Root *r = ci->CallbackContext;                                                                     \
        if (!cloud_enter(&r->link)) return;                                                                \
        name##_in(r, ci, cp);                                                                              \
        cloud_leave(&r->link);                                                                             \
    }
CALLBACK_OF(on_fetch)
CALLBACK_OF(on_validate)
CALLBACK_OF(on_dehydrate)
CALLBACK_OF(on_closed)
CALLBACK_OF(on_renamed)
CALLBACK_OF(on_deleted)

/* A source can need a long time before its first byte, for example an archive that must be read from its start. */
static unsigned keep_alive(void *arg) {
    PlatSeeds *p = arg;
    while (!plat_wait(p->quit, ALIVE_MS)) {
        plat_lock(&p->lock);
        for (int i = 0; i < GIVES; i++) {
            const Give *g = &p->give[i];
            LARGE_INTEGER total = { .QuadPart = g->size }, done = { .QuadPart = g->sent };
            if (g->seed) CfReportProviderProgress(g->key, g->transfer, total, done);
        }
        plat_unlock(&p->lock);
    }
    return 0;
}

/* ---- the roots ------------------------------------------------------------------------------------------------------------------- */

PlatSeeds *plat_seeds_open(const PlatChar *state_dir, const PlatSeedHost *host) {
    (void)state_dir;
    PlatSeeds *p = calloc(1, sizeof *p);
    if (!p) return NULL;
    p->host = *host;
    p->quit = plat_event_new(true, false);
    p->alive = p->quit ? plat_thread_start(keep_alive, p) : NULL;
    if (!p->alive) { if (p->quit) plat_event_free(p->quit); free(p); SetLastError(ERROR_NOT_ENOUGH_MEMORY); return NULL; }
    return p;
}

static Root *root_at(PlatSeeds *p, const wchar_t *dir, int *at) {      /* p->lock is held */
    for (int i = 0; i < p->n; i++)
        if (!p->root[i]->gone && within(plain(dir), plain(p->root[i]->path))) { if (at) *at = i; return p->root[i]; }
    return NULL;
}

static bool root_below(PlatSeeds *p, const wchar_t *dir) {             /* p->lock is held */
    for (int i = 0; i < p->n; i++) if (!p->root[i]->gone && within(plain(p->root[i]->path), plain(dir))) return true;
    return false;
}

bool plat_seeds_root_for(PlatSeeds *p, const PlatChar *dir, PlatChar *out, int cap) {
    wchar_t *real = malloc(WIN_CLOUD_PATH * sizeof *real), base[MAX_PATH];
    bool ok = false;
    out[0] = 0;
    if (!real || !real_dir(dir, real, WIN_CLOUD_PATH) || !base_of(real, base)) { free(real); return false; }
    plat_lock(&p->lock);
    const Root *there = root_at(p, real, NULL);
    if (there && (int)wcslen(plain(there->path)) < cap) { wcscpy_s(out, (size_t)cap, plain(there->path)); ok = true; }
    plat_unlock(&p->lock);
    const size_t all = trimmed(real);
    for (size_t n = trimmed(base); !ok && !there && n < all;) {
        for (n++; n < all && real[n] != L'\\'; n++) {}
        const wchar_t c = real[n];
        real[n] = 0;
        const DWORD a = GetFileAttributesW(real);
        plat_lock(&p->lock);
        const bool below = root_below(p, real);
        plat_unlock(&p->lock);
        ok = a != INVALID_FILE_ATTRIBUTES && !(a & (FILE_ATTRIBUTE_ENCRYPTED | FILE_ATTRIBUTE_COMPRESSED | FILE_ATTRIBUTE_SYSTEM)) &&
             !below && !cloud_below(real) && (!cloud_in_root(real) || is_seed_root(real)) &&
             !(p->host.in_use && p->host.in_use(p->host.user, real)) && (int)n < cap;
        if (ok) wcscpy_s(out, (size_t)cap, real);
        real[n] = c;
    }
    free(real);
    SetLastError(ok ? 0 : ERROR_NOT_SUPPORTED);
    return ok;
}

static void root_free(Root *r) { if (r) free(r->path); free(r); }

static HRESULT root_register(const Root *r) {
    CF_SYNC_REGISTRATION s = { 0 };
    CF_SYNC_POLICIES pol = { 0 };
    const uint32_t magic = ID_MAGIC;
    s.StructSize = sizeof s;
    s.ProviderName = L"Conqueror Seeds";
    s.ProviderVersion = L"1";
    s.SyncRootIdentity = &magic;
    s.SyncRootIdentityLength = sizeof magic;
    pol.StructSize = sizeof pol;
    pol.Hydration.Primary = CF_HYDRATION_POLICY_FULL;
    pol.Hydration.Modifier = CF_HYDRATION_POLICY_MODIFIER_VALIDATION_REQUIRED;
    pol.Population.Primary = CF_POPULATION_POLICY_ALWAYS_FULL;
    pol.InSync = CF_INSYNC_POLICY_NONE;
    pol.HardLink = CF_HARDLINK_POLICY_ALLOWED;               /* other programs make links between ordinary files here */
    const CF_REGISTER_FLAGS f = CF_REGISTER_FLAG_DISABLE_ON_DEMAND_POPULATION_ON_ROOT | CF_REGISTER_FLAG_MARK_IN_SYNC_ON_ROOT;
    HRESULT hr = CfRegisterSyncRoot(r->path, &s, &pol, f);
    if (hr == HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS)) hr = CfRegisterSyncRoot(r->path, &s, &pol, f | CF_REGISTER_FLAG_UPDATE);
    return hr;
}

PlatErr plat_seeds_attach(PlatSeeds *p, const PlatChar *root) {
    static const CF_CALLBACK_REGISTRATION cb[] = { { CF_CALLBACK_TYPE_FETCH_DATA, on_fetch }, { CF_CALLBACK_TYPE_VALIDATE_DATA, on_validate },
        { CF_CALLBACK_TYPE_NOTIFY_DEHYDRATE, on_dehydrate }, { CF_CALLBACK_TYPE_NOTIFY_FILE_CLOSE_COMPLETION, on_closed },
        { CF_CALLBACK_TYPE_NOTIFY_RENAME_COMPLETION, on_renamed }, { CF_CALLBACK_TYPE_NOTIFY_DELETE_COMPLETION, on_deleted },
        CF_CALLBACK_REGISTRATION_END };
    wchar_t *at = cloud_long_path(root);
    const bool fresh = at && GetFileAttributesW(at) != INVALID_FILE_ATTRIBUTES && !cloud_in_root(at);      /* a folder that nobody registered */
    free(at);
    plat_lock(&p->lock);
    Root *old = root_at(p, root, NULL);
    bool same = old && trimmed(plain(old->path)) == trimmed(plain(root));
    if (same && fresh) { old->gone = true; old = NULL; same = false; }       /* deleted and made again: it needs its own registration */
    const bool bad = (old && !same) || (!old && (root_below(p, root) || p->n == ROOTS));
    plat_unlock(&p->lock);
    if (same) return PLAT_ERR_SUCCESS;
    if (bad) return PLAT_ERR_NOT_SUPPORTED;
    Root *r = calloc(1, sizeof *r);
    if (!r || !(r->path = cloud_long_path(root))) { root_free(r); return PLAT_ERR_NOT_ENOUGH_MEMORY; }
    r->path[4 + trimmed(r->path + 4)] = 0;
    r->p = p;
    HRESULT hr = root_register(r);
    if (SUCCEEDED(hr)) hr = cloud_connect(&r->link, r->path, cb, r);
    if (FAILED(hr)) { root_free(r); return cloud_err(hr); }        /* the registration stays: seeds can be in the folder */
    plat_lock(&p->lock);
    p->root[p->n++] = r;
    plat_unlock(&p->lock);
    return PLAT_ERR_SUCCESS;
}

static Root *root_take(PlatSeeds *p, const wchar_t *root) {
    int i = 0;
    plat_lock(&p->lock);
    Root *r = root_at(p, root, &i);
    if (r && trimmed(plain(r->path)) != trimmed(plain(root))) r = NULL;
    if (r) p->root[i] = p->root[--p->n];
    plat_unlock(&p->lock);
    return r;
}

void plat_seeds_detach(PlatSeeds *p, const PlatChar *root) {
    Root *r = root_take(p, root);
    if (r && SUCCEEDED(cloud_disconnect(&r->link))) root_free(r);
}

/* 0: no seed below dir. 1: a seed. -1: a folder could not be read. */
static int seeds_below(const wchar_t *dir) {
    const size_t n = wcslen(dir);
    wchar_t *s = malloc((n + 3) * sizeof *s);
    WIN32_FIND_DATAW fd;
    if (!s) return -1;
    swprintf(s, n + 3, L"%ls\\*", dir);
    HANDLE f = FindFirstFileExW(s, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
    free(s);
    if (f == INVALID_HANDLE_VALUE) {
        const DWORD e = GetLastError();
        return e == ERROR_ACCESS_DENIED || e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND ? 0 : -1;
    }
    int found = 0;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        const bool sub = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (sub && (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && IsReparseTagNameSurrogate(fd.dwReserved0)) continue;
        if (!sub && !(fd.dwFileAttributes & NO_BYTES_ATTRS)) continue;
        const size_t m = n + wcslen(fd.cFileName) + 2;
        s = malloc(m * sizeof *s);
        if (!s) { found = -1; break; }
        swprintf(s, m, L"%ls\\%ls", dir, fd.cFileName);
        found = sub ? seeds_below(s) : 1;                    /* any file without its bytes: the end of the registration deletes it */
        free(s);
    } while (!found && FindNextFileW(f, &fd));
    if (!found && GetLastError() != ERROR_NO_MORE_FILES) found = -1;
    FindClose(f);
    return found;
}

bool plat_seeds_release(PlatSeeds *p, const PlatChar *root) {
    wchar_t *path = cloud_long_path(root);
    if (!path) return false;
    path[4 + trimmed(path + 4)] = 0;
    bool ok = GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES && seeds_below(path) == 0;
    if (ok) {
        Root *r = root_take(p, path);
        if (r) {
            if (SUCCEEDED(cloud_disconnect(&r->link))) root_free(r);
            else { plat_lock(&p->lock); p->root[p->n++] = r; plat_unlock(&p->lock); ok = false; }
        }
        /* a seed can have come into the folder after the first walk */
        if (ok) ok = is_seed_root(path) && seeds_below(path) == 0 && SUCCEEDED(CfUnregisterSyncRoot(path));
    }
    free(path);
    return ok;
}

void plat_seeds_close(PlatSeeds *p) {
    if (!p) return;
    while (p->n) {
        Root *r = p->root[--p->n];
        if (SUCCEEDED(cloud_disconnect(&r->link))) root_free(r);
    }
    plat_event_set(p->quit);
    plat_thread_join(p->alive, PLAT_FOREVER);
    plat_thread_free(p->alive);
    plat_event_free(p->quit);
    free(p);
}

/* ---- one file --------------------------------------------------------------------------------------------------------------------- */

struct PlatSeedLock { HANDLE guard; };

PlatSeedLock *plat_seed_lock(const PlatChar *path) {
    wchar_t *s = cloud_long_path(path);
    PlatSeedLock *l = calloc(1, sizeof *l);
    const HRESULT hr = s && l ? CfOpenFileWithOplock(s, CF_OPEN_FILE_FLAG_EXCLUSIVE | CF_OPEN_FILE_FLAG_WRITE_ACCESS, &l->guard) : E_OUTOFMEMORY;
    free(s);
    if (FAILED(hr)) { free(l); SetLastError(cloud_err(hr)); return NULL; }
    return l;
}

/* The handle for one call. The lock cannot end in this time: a program that opens the file waits. */
static HANDLE lock_take(PlatSeedLock *l) {
    if (CfReferenceProtectedHandle(l->guard)) return CfGetWin32HandleFromProtectedHandle(l->guard);
    SetLastError(ERROR_SHARING_VIOLATION);
    return INVALID_HANDLE_VALUE;
}
static void lock_give(PlatSeedLock *l) { const DWORD e = GetLastError(); CfReleaseProtectedHandle(l->guard); SetLastError(e); }

bool plat_seed_lock_read(PlatSeedLock *l, uint64_t off, void *buf, uint32_t n) {
    HANDLE h = lock_take(l);
    if (h == INVALID_HANDLE_VALUE) return false;
    OVERLAPPED ov = { .hEvent = CreateEventW(NULL, TRUE, FALSE, NULL) };       /* the handle of the lock is overlapped */
    bool ok = ov.hEvent != NULL;
    for (uint32_t have = 0; ok && have < n;) {
        DWORD got = 0;
        ov.Offset = (DWORD)(off + have);
        ov.OffsetHigh = (DWORD)((off + have) >> 32);
        ok = ReadFile(h, (char *)buf + have, n - have, &got, &ov) || (GetLastError() == ERROR_IO_PENDING && GetOverlappedResult(h, &ov, &got, TRUE));
        if (ok && !got) { ok = false; SetLastError(ERROR_HANDLE_EOF); }
        have += got;
    }
    if (ov.hEvent) { const DWORD e = GetLastError(); CloseHandle(ov.hEvent); SetLastError(e); }
    lock_give(l);
    return ok;
}

bool plat_seed_lock_info(PlatSeedLock *l, PlatFileInfo *out) {
    HANDLE h = lock_take(l);
    if (h == INVALID_HANDLE_VALUE) return false;
    PlatFile f = { h };
    const bool ok = plat_file_info(&f, out);
    lock_give(l);
    return ok;
}

void plat_seed_unlock(PlatSeedLock *l) { if (l) { CfCloseHandle(l->guard); free(l); } }

PlatErr plat_seeds_shrink(PlatSeeds *p, PlatSeedLock *l, const PlatSeedId *id) {
    const SeedId is = { ID_MAGIC, 1, *id };
    (void)p;
    HANDLE h = lock_take(l);
    if (h == INVALID_HANDLE_VALUE) return PLAT_ERR_SHARING_VIOLATION;
    FILE_BASIC_INFO b;
    LARGE_INTEGER size = { 0 }, zero = { 0 }, all = { .QuadPart = CF_EOF };
    const bool known_now = GetFileInformationByHandleEx(h, FileBasicInfo, &b, sizeof b) && GetFileSizeEx(h, &size);
    lock_give(l);
    if (!known_now) return GetLastError();
    if ((uint64_t)size.QuadPart != id->size || (uint64_t)b.LastWriteTime.QuadPart != id->written) return PLAT_ERR_INVALID_DATA;
    HRESULT hr = CfConvertToPlaceholder(l->guard, &is, sizeof is, CF_CONVERT_FLAG_MARK_IN_SYNC, NULL, NULL);
    if (FAILED(hr)) return cloud_err(hr);
    hr = CfDehydratePlaceholder(l->guard, zero, all, CF_DEHYDRATE_FLAG_NONE, NULL);
    if (FAILED(hr)) {
        CfRevertPlaceholder(l->guard, CF_REVERT_FLAG_NONE, NULL);
        return hr == HRESULT_FROM_WIN32(ERROR_CLOUD_FILE_IN_USE) ? PLAT_ERR_SHARING_VIOLATION : cloud_err(hr);
    }
    return PLAT_ERR_SUCCESS;
}

bool plat_seeds_is(PlatSeeds *p, const PlatChar *path, const PlatSeedId *id) {
    PlatSeedId is;
    (void)p;
    return plat_seed_read(path, &is) && is.seed == id->seed && is.size == id->size && !memcmp(is.sha, id->sha, sizeof is.sha);
}
void plat_seeds_tidy(PlatSeeds *p, const PlatChar *path, const PlatSeedId *id) { (void)p; (void)path; (void)id; }     /* Windows does it in one step */

PlatErr plat_seeds_make(PlatSeeds *p, const PlatChar *path, const PlatSeedId *id) {
    const SeedId is = { ID_MAGIC, 1, *id };
    CF_PLACEHOLDER_CREATE_INFO ci = { 0 };
    DWORD made = 0;
    (void)p;
    wchar_t *dir = cloud_long_path(path), *leaf = dir ? wcsrchr(dir, L'\\') : NULL;
    if (!leaf) { free(dir); return PLAT_ERR_INVALID_PARAMETER; }
    *leaf++ = 0;
    ci.RelativeFileName = leaf;
    ci.FsMetadata.FileSize.QuadPart = (LONGLONG)id->size;
    FILE_BASIC_INFO *b = &ci.FsMetadata.BasicInfo;
    b->LastWriteTime.QuadPart = b->ChangeTime.QuadPart = b->LastAccessTime.QuadPart = (LONGLONG)id->written;
    b->CreationTime.QuadPart = (LONGLONG)plat_time_now();
    b->FileAttributes = FILE_ATTRIBUTE_ARCHIVE;
    ci.FileIdentity = &is;
    ci.FileIdentityLength = sizeof is;
    ci.Flags = CF_PLACEHOLDER_CREATE_FLAG_MARK_IN_SYNC;
    HRESULT hr = CfCreatePlaceholders(dir, &ci, 1, CF_CREATE_FLAG_NONE, &made);
    if (SUCCEEDED(hr)) hr = ci.Result;
    free(dir);
    return cloud_err(hr);
}

static bool complete(HANDLE h) {
    BYTE info[sizeof(CF_PLACEHOLDER_STANDARD_INFO) + 512];
    DWORD got = 0;
    LARGE_INTEGER size;
    return SUCCEEDED(CfGetPlaceholderInfo(h, CF_PLACEHOLDER_INFO_STANDARD, info, sizeof info, &got)) && GetFileSizeEx(h, &size) &&
           ((const CF_PLACEHOLDER_STANDARD_INFO *)info)->OnDiskDataSize.QuadPart >= size.QuadPart;
}

/* The open file was a seed, and now it is an ordinary file: on_fetch finished it. */
static bool ordinary(HANDLE h, uint64_t size) {
    BYTE info[sizeof(CF_PLACEHOLDER_STANDARD_INFO) + 512];
    DWORD got = 0;
    LARGE_INTEGER now;
    return CfGetPlaceholderInfo(h, CF_PLACEHOLDER_INFO_STANDARD, info, sizeof info, &got) == HRESULT_FROM_WIN32(ERROR_NOT_A_CLOUD_FILE) &&
           GetFileSizeEx(h, &now) && (uint64_t)now.QuadPart == size;
}

/* Opens the seed at path. *e: why not. PLAT_ERR_SUCCESS with no handle: an ordinary file is there. */
static HANDLE open_seed(const wchar_t *path, const PlatSeedId *id, DWORD access, PlatErr *e) {
    PlatSeedId is;
    HANDLE h = open_item(path, access);
    if (h == INVALID_HANDLE_VALUE) {
        *e = GetLastError();
        if (*e == PLAT_ERR_FILE_NOT_FOUND || *e == PLAT_ERR_PATH_NOT_FOUND) *e = PLAT_ERR_NOT_FOUND;
        return h;
    }
    *e = PLAT_ERR_SUCCESS;
    if (read_id(h, &is)) {
        if (is.seed == id->seed && !memcmp(is.sha, id->sha, 32)) return h;
        *e = PLAT_ERR_NOT_FOUND;                             /* a different seed */
    }
    CloseHandle(h);
    return INVALID_HANDLE_VALUE;
}

PlatErr plat_seeds_finish(PlatSeeds *p, const PlatChar *path, const PlatSeedId *id) {
    PlatErr e;
    (void)p;
    HANDLE h = open_seed(path, id, FILE_WRITE_ATTRIBUTES | WRITE_DAC, &e);
    if (h == INVALID_HANDLE_VALUE) return e;
    if (!complete(h)) e = PLAT_ERR_NOT_READY;
    else {
        const HRESULT hr = CfRevertPlaceholder(h, CF_REVERT_FLAG_NONE, NULL);
        if (FAILED(hr)) e = PLAT_ERR_BUSY;
    }
    CloseHandle(h);
    return e;
}

PlatErr plat_seeds_fill(PlatSeeds *p, const PlatChar *path, const PlatSeedId *id) {
    PlatErr e;
    HRESULT hr = S_OK;
    HANDLE look = open_seed(path, id, FILE_WRITE_ATTRIBUTES, &e);
    if (look == INVALID_HANDLE_VALUE) return e;
    wchar_t *s = cloud_long_path(path);
    for (int again = 0; s && again < 4 && !complete(look) && !ordinary(look, id->size); again++) {
        HANDLE h = CreateFileW(s, FILE_READ_ATTRIBUTES | FILE_WRITE_ATTRIBUTES, SHARE_ALL, NULL, OPEN_EXISTING,
                               FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_OVERLAPPED, NULL);
        OVERLAPPED *ov = calloc(1, sizeof *ov);              /* it stays when Windows can still use it */
        LARGE_INTEGER zero = { 0 }, all = { .QuadPart = CF_EOF };
        if (h == INVALID_HANDLE_VALUE || !ov || !(ov->hEvent = CreateEventW(NULL, TRUE, FALSE, NULL))) {
            hr = HRESULT_FROM_WIN32(GetLastError());
            if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
            free(ov);
            break;
        }
        hr = CfHydratePlaceholder(h, zero, all, CF_HYDRATE_FLAG_NONE, ov);
        bool kept = false;
        if (hr == HRESULT_FROM_WIN32(ERROR_IO_PENDING)) {
            ULONGLONG seen = GetTickCount64();
            DWORD got = 0;
            while (WaitForSingleObject(ov->hEvent, 200) == WAIT_TIMEOUT) {
                bool runs = false;
                plat_lock(&p->lock);
                for (int i = 0; i < GIVES; i++) runs |= p->give[i].seed == id->seed;
                plat_unlock(&p->lock);
                if (runs) seen = GetTickCount64();
                else if (GetTickCount64() - seen > 6000) { kept = true; break; }
                else if (GetTickCount64() - seen > 2000) CancelIoEx(h, ov);     /* no callback came: Windows lost the request */
            }
            hr = kept ? HRESULT_FROM_WIN32(ERROR_OPERATION_ABORTED)
                      : GetOverlappedResult(h, ov, &got, FALSE) ? S_OK : HRESULT_FROM_WIN32(GetLastError());
        }
        CloseHandle(h);
        if (!kept) { CloseHandle(ov->hEvent); free(ov); }
        if (FAILED(hr) && hr != HRESULT_FROM_WIN32(ERROR_OPERATION_ABORTED)) break;
    }
    free(s);
    if (complete(look)) e = plat_seeds_finish(p, path, id);
    else e = FAILED(hr) ? cloud_err(hr) : PLAT_ERR_IO_INCOMPLETE;
    if (e == PLAT_ERR_BUSY) e = PLAT_ERR_SUCCESS;            /* the close of the program finishes it */
    /* on_fetch can finish the file between two of these steps: then a step finds an ordinary file */
    if (e && ordinary(look, id->size)) e = PLAT_ERR_SUCCESS;
    CloseHandle(look);
    return e;
}

bool plat_seed_source_sync(const PlatChar *path) {
    enum { SETTLED_S = 300 };                                /* Windows writes changed pages to the disk after some seconds */
    wchar_t *s = cloud_long_path(path);
    HANDLE h = s ? CreateFileW(s, GENERIC_WRITE, SHARE_ALL, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL) : INVALID_HANDLE_VALUE;
    bool ok = h != INVALID_HANDLE_VALUE && FlushFileBuffers(h);
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    if (!ok && s) {                                          /* read-only, or a program holds it: an old file is on the disk already */
        FILE_BASIC_INFO b = { 0 };
        FILETIME t;
        h = CreateFileW(s, FILE_READ_ATTRIBUTES, SHARE_ALL, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        GetSystemTimeAsFileTime(&t);
        const LONGLONG now = (LONGLONG)((ULONGLONG)t.dwHighDateTime << 32 | t.dwLowDateTime);
        if (h != INVALID_HANDLE_VALUE && GetFileInformationByHandleEx(h, FileBasicInfo, &b, sizeof b)) {
            LONGLONG last = b.ChangeTime.QuadPart > b.CreationTime.QuadPart ? b.ChangeTime.QuadPart : b.CreationTime.QuadPart;
            if (b.LastWriteTime.QuadPart > last) last = b.LastWriteTime.QuadPart;
            ok = now - last > SETTLED_S * 10000000ll;
        }
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    }
    free(s);
    return ok;
}

bool plat_seed_in_memory(const PlatChar *path) {
    wchar_t root[MAX_PATH];
    return plat_drive_root(path, root, MAX_PATH) && GetDriveTypeW(root) == DRIVE_RAMDISK;
}
