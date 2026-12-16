/* engine.c: the archive engine (engine.h). All policy is here; 7z.dll is reached only through arc7.h.
 *
 * Safety rules, in short:
 * - Extract: every entry goes through arc_path_check before any write, and arc_path_inside after each folder is
 *   made and after each temporary file is made. Links, alternate streams and anti items are never made. Data goes
 *   to "<leaf>.conq-<job>-<index>.part" and gets its final name only when it is complete. Real bytes are counted
 *   against the byte limit, and the free space is read again every 64 MiB.
 * - Create and update: the output goes to a temporary sibling, is opened again and tested, and only then gets its
 *   final name. A journal in the journal folder lets arc_recover finish or remove that work after a crash. */
#include <windows.h>
#include <bcrypt.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../arcpath.h"
#include "../ops.h"
#include "arc7.h"
#include "engine.h"
#include "journal.h"

#define RESERVE (64ull << 20)       /* free space kept on the destination */
#define RECHECK (64ull << 20)       /* read the free space again after this many bytes */
#define PW_CAP 512
#define LONGP 32768

enum { STOP_NONE = 0, STOP_CANCEL, STOP_LIMIT, STOP_DISK_FULL, STOP_IO, STOP_WRONG_PW };

/* ---- strings and paths ------------------------------------------------------------------------------- */

static wchar_t *wdup(const wchar_t *s) {
    if (!s) return NULL;
    size_t n = wcslen(s) + 1;
    wchar_t *d = malloc(n * sizeof *d);
    if (d) memcpy(d, s, n * sizeof *d);
    return d;
}

static const wchar_t *leaf_of(const wchar_t *p) {
    const wchar_t *l = p;
    for (const wchar_t *s = p; *s; s++)
        if (*s == L'\\' || *s == L'/') l = s + 1;
    return l;
}

static bool ends_ci(const wchar_t *s, const wchar_t *tail) {
    size_t a = wcslen(s), b = wcslen(tail);
    return a >= b && !_wcsicmp(s + a - b, tail);
}

/* The archive path with "\" separators and no leading or trailing separator. */
static void norm_sep(wchar_t *p) {
    for (wchar_t *s = p; *s; s++)
        if (*s == L'/') *s = L'\\';
    size_t n = wcslen(p);
    while (n && p[n - 1] == L'\\') p[--n] = 0;
    size_t k = 0;
    while (p[k] == L'\\') k++;
    if (k) memmove(p, p + k, (wcslen(p + k) + 1) * sizeof *p);
}

/* A path that the file functions take beyond MAX_PATH: "C:\x" -> "\\?\C:\x", "\\srv\s" -> "\\?\UNC\srv\s". */
static void long_path(wchar_t *out, size_t cap, const wchar_t *p) {
    if (!wcsncmp(p, L"\\\\?\\", 4)) swprintf(out, cap, L"%ls", p);
    else if (p[0] == L'\\' && p[1] == L'\\') swprintf(out, cap, L"\\\\?\\UNC\\%ls", p + 2);
    else if (p[0] && p[1] == L':') swprintf(out, cap, L"\\\\?\\%ls", p);
    else swprintf(out, cap, L"%ls", p);
}

static void join(wchar_t *out, size_t cap, const wchar_t *a, const wchar_t *b) {
    size_t n = wcslen(a);
    if (!b || !b[0]) swprintf(out, cap, L"%ls", a);
    else if (n && (a[n - 1] == L'\\' || a[n - 1] == L'/')) swprintf(out, cap, L"%ls%ls", a, b);
    else swprintf(out, cap, L"%ls\\%ls", a, b);
}

static bool exists(const wchar_t *p, DWORD *attr) {
    wchar_t lp[LONGP];
    long_path(lp, LONGP, p);
    DWORD a = GetFileAttributesW(lp);
    if (attr) *attr = a;
    return a != INVALID_FILE_ATTRIBUTES;
}

static uint32_t random32(void) {
    uint32_t v = 0;
    if (BCryptGenRandom(NULL, (PUCHAR)&v, sizeof v, BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
        v = GetTickCount() ^ (GetCurrentProcessId() << 16);
    return v;
}

/* ---- input: one file or consecutive volumes, read as one stream ---------------------------------------- */

typedef struct FileIn {
    HANDLE *h;
    uint64_t *start;     /* start[k]: where volume k begins; start[n]: the total */
    int n;
    uint64_t pos;
} FileIn;

static bool fin_read(void *u, void *data, uint32_t size, uint32_t *got) {
    FileIn *f = u;
    *got = 0;
    uint64_t total = f->start[f->n];
    while (size && f->pos < total) {
        int k = 0;
        while (k + 1 < f->n && f->start[k + 1] <= f->pos) k++;
        uint64_t room = f->start[k + 1] - f->pos;
        DWORD want = (DWORD)(size < room ? size : room), n = 0;
        LARGE_INTEGER at;
        at.QuadPart = (LONGLONG)(f->pos - f->start[k]);
        if (!SetFilePointerEx(f->h[k], at, NULL, FILE_BEGIN) || !ReadFile(f->h[k], data, want, &n, NULL)) return false;
        if (!n) break;
        f->pos += n;
        *got += n;
        data = (uint8_t *)data + n;
        size -= n;
    }
    return true;
}

static bool fin_seek(void *u, int64_t off, int origin, uint64_t *pos) {
    FileIn *f = u;
    int64_t base = origin == 0 ? 0 : origin == 1 ? (int64_t)f->pos : (int64_t)f->start[f->n];
    if (base + off < 0) return false;
    f->pos = (uint64_t)(base + off);
    if (pos) *pos = f->pos;
    return true;
}

static uint64_t fin_size(void *u) { FileIn *f = u; return f->start[f->n]; }

static void fin_free(void *u) {
    FileIn *f = u;
    if (!f) return;
    for (int k = 0; k < f->n; k++)
        if (f->h[k] != INVALID_HANDLE_VALUE) CloseHandle(f->h[k]);
    free(f->h);
    free(f->start);
    free(f);
}

/* Opens the files in order with the given sharing. NULL (and *err) when one fails. */
static FileIn *fin_open(const wchar_t *const *paths, int n, DWORD share, DWORD *err) {
    FileIn *f = calloc(1, sizeof *f);
    if (!f || !(f->h = calloc((size_t)n, sizeof *f->h)) || !(f->start = calloc((size_t)n + 1, sizeof *f->start))) {
        if (f) { free(f->h); free(f); }
        *err = ERROR_NOT_ENOUGH_MEMORY;
        return NULL;
    }
    for (int k = 0; k < n; k++) f->h[k] = INVALID_HANDLE_VALUE;
    f->n = n;
    for (int k = 0; k < n; k++) {
        wchar_t lp[LONGP];
        long_path(lp, LONGP, paths[k]);
        f->h[k] = CreateFileW(lp, GENERIC_READ, share, NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
        LARGE_INTEGER sz;
        if (f->h[k] == INVALID_HANDLE_VALUE || !GetFileSizeEx(f->h[k], &sz)) {
            *err = GetLastError();
            fin_free(f);
            return NULL;
        }
        f->start[k + 1] = f->start[k] + (uint64_t)sz.QuadPart;
    }
    return f;
}

static void fin_as(FileIn *f, Arc7In *in) {
    memset(in, 0, sizeof *in);
    in->user = f;
    in->read = fin_read;
    in->seek = fin_seek;
    in->size = fin_size;
    in->close = fin_free;
}

/* ---- the job ------------------------------------------------------------------------------------------- */

typedef struct Pair { wchar_t *temp, *final; } Pair;

typedef struct Job {
    const ArcRequest *r;
    const ArcIO *io;
    ArcResult *res;
    volatile LONG stop;
    DWORD stop_error;
    ArcPhase phase;
    /* the password, asked once in a job */
    wchar_t pw[PW_CAP];
    bool have_pw, asked_pw, refused_pw, wrong_before, encrypt_new;
    /* temporary outputs and the journal */
    uint32_t tag;
    Pair *pairs;
    int pair_count, pair_cap;
    wchar_t journal[LONGP];
    bool journaled;
    wchar_t arc_dir[LONGP];   /* the archive's folder: sibling volumes come only from here */
    void *ctx;                /* the operation's own state */
} Job;

static bool job_password(void *u, bool wrong, wchar_t *buf, int cap) {
    (void)wrong;
    Job *j = u;
    if (!j->have_pw) {
        j->asked_pw = true;
        if (j->refused_pw || !j->io->password || !j->io->password(j->io->user, j->wrong_before, j->pw, PW_CAP)) {
            j->refused_pw = true;
            return false;
        }
        j->pw[PW_CAP - 1] = 0;
        j->have_pw = true;
    }
    wcsncpy_s(buf, (size_t)cap, j->pw, _TRUNCATE);
    return true;
}

static bool job_new_password(void *u, wchar_t *buf, int cap) {
    Job *j = u;
    return j->encrypt_new && job_password(u, false, buf, cap);
}

static bool job_cancelled(Job *j) {
    if (j->stop) return true;
    if (j->io->cancelled && j->io->cancelled(j->io->user)) InterlockedCompareExchange(&j->stop, STOP_CANCEL, 0);
    return j->stop != 0;
}

static bool job_progress(void *u, uint64_t done, uint64_t total) {
    Job *j = u;
    if (job_cancelled(j)) return false;
    if (j->io->progress) j->io->progress(j->io->user, j->phase, done, total);
    return true;
}

static void job_stop(Job *j, LONG why, DWORD err) {
    if (InterlockedCompareExchange(&j->stop, why, 0) == 0) j->stop_error = err;
}

static void report(Job *j, uint32_t index, const wchar_t *path, ArcItemState st, ArcWhy why, uint32_t detail) {
    switch (st) {
    case ARC_ITEM_DONE: j->res->done++; break;
    case ARC_ITEM_SKIPPED: j->res->skipped++; break;
    case ARC_ITEM_REFUSED: j->res->refused++; break;
    case ARC_ITEM_FAILED: j->res->failed++; break;
    }
    if (j->io->item) j->io->item(j->io->user, index, path, st, why, detail);
}

static void common_of(Job *j, Arc7Common *c) {
    memset(c, 0, sizeof *c);
    c->user = j;
    c->password = job_password;
    c->progress = job_progress;
}

/* ---- the journal (journal.c) -------------------------------------------------------------------------- */

static bool job_journal(Job *j, uint32_t state) {
    if (!j->r->journal_dir) return true;
    if (!j->journal[0]) {
        CreateDirectoryW(j->r->journal_dir, NULL);
        arc_journal_path(j->r->journal_dir, j->tag, j->journal, LONGP);
    }
    const wchar_t **t = calloc((size_t)(j->pair_count ? j->pair_count : 1), sizeof *t);
    const wchar_t **f = calloc((size_t)(j->pair_count ? j->pair_count : 1), sizeof *f);
    j->journaled = false;
    if (t && f) {
        for (int i = 0; i < j->pair_count; i++) { t[i] = j->pairs[i].temp; f[i] = j->pairs[i].final; }
        j->journaled = arc_journal_save(j->journal, state == 2, t, f, j->pair_count);
    }
    free((void *)t);
    free((void *)f);
    return j->journaled;
}

static void job_journal_end(Job *j) {
    if (j->journal[0]) DeleteFileW(j->journal);
    j->journal[0] = 0;
}

static int add_pair(Job *j, const wchar_t *temp, const wchar_t *final) {
    if (j->pair_count == j->pair_cap) {
        int cap = j->pair_cap ? j->pair_cap * 2 : 8;
        Pair *p = realloc(j->pairs, (size_t)cap * sizeof *p);
        if (!p) return -1;
        j->pairs = p;
        j->pair_cap = cap;
    }
    j->pairs[j->pair_count].temp = wdup(temp);
    j->pairs[j->pair_count].final = final ? wdup(final) : NULL;
    return j->pair_count++;
}

/* Removes every temporary output of the job and its journal (a failed or cancelled create or update). */
static void job_discard(Job *j) {
    for (int i = 0; i < j->pair_count; i++) {
        wchar_t lp[LONGP];
        long_path(lp, LONGP, j->pairs[i].temp);
        DeleteFileW(lp);
    }
    job_journal_end(j);
}

/* ---- output: one file or volumes, all temporary until publication ---------------------------------------- */

typedef struct VolOut {
    Job *j;
    const wchar_t *final;    /* the final path; volumes add .001, .002 ... */
    uint64_t vol;            /* volume size; 0: one file */
    HANDLE *h;
    int *pair;               /* the job's pair of each volume */
    int n, cap;
    uint64_t pos, size;
} VolOut;

static bool vol_open(VolOut *o, int k) {
    while (o->n <= k) {
        if (o->n == o->cap) {
            int cap = o->cap ? o->cap * 2 : 4;
            HANDLE *h = realloc(o->h, (size_t)cap * sizeof *h);
            if (!h) return false;
            o->h = h;
            int *p = realloc(o->pair, (size_t)cap * sizeof *p);
            if (!p) return false;
            o->pair = p;
            o->cap = cap;
        }
        wchar_t final[LONGP], temp[LONGP], lp[LONGP];
        if (o->vol) swprintf(final, LONGP, L"%ls.%03d", o->final, o->n + 1);
        else swprintf(final, LONGP, L"%ls", o->final);
        swprintf(temp, LONGP, L"%ls.conq-%08x.tmp", final, o->j->tag);
        int pair = add_pair(o->j, temp, final);
        if (pair < 0 || !job_journal(o->j, 1)) return false;   /* in the journal before its first byte */
        long_path(lp, LONGP, temp);
        HANDLE h = CreateFileW(lp, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_HIDDEN, NULL);
        if (h == INVALID_HANDLE_VALUE) {
            job_stop(o->j, STOP_IO, GetLastError());
            return false;
        }
        o->h[o->n] = h;
        o->pair[o->n] = pair;
        o->n++;
    }
    return true;
}

static bool vol_write(void *u, const void *data, uint32_t size) {
    VolOut *o = u;
    while (size) {
        if (job_cancelled(o->j)) return false;
        int k = o->vol ? (int)(o->pos / o->vol) : 0;
        uint64_t off = o->vol ? o->pos % o->vol : o->pos;
        uint64_t room = o->vol ? o->vol - off : size;
        if (!vol_open(o, k)) return false;
        DWORD want = (DWORD)(size < room ? size : room), w = 0;
        LARGE_INTEGER at;
        at.QuadPart = (LONGLONG)off;
        if (!SetFilePointerEx(o->h[k], at, NULL, FILE_BEGIN) || !WriteFile(o->h[k], data, want, &w, NULL) || w != want) {
            DWORD e = GetLastError();
            job_stop(o->j, e == ERROR_DISK_FULL || e == ERROR_HANDLE_DISK_FULL ? STOP_DISK_FULL : STOP_IO, e);
            return false;
        }
        o->pos += w;
        if (o->pos > o->size) o->size = o->pos;
        o->j->res->bytes_out += w;
        data = (const uint8_t *)data + w;
        size -= w;
    }
    return true;
}

static bool vol_seek(void *u, int64_t off, int origin, uint64_t *pos) {
    VolOut *o = u;
    int64_t base = origin == 0 ? 0 : origin == 1 ? (int64_t)o->pos : (int64_t)o->size;
    if (base + off < 0) return false;
    o->pos = (uint64_t)(base + off);
    if (pos) *pos = o->pos;
    return true;
}

static bool vol_set_size(void *u, uint64_t size) {
    VolOut *o = u;
    int last = o->vol ? (int)((size ? size - 1 : 0) / o->vol) : 0;
    if (!vol_open(o, last)) return false;
    LARGE_INTEGER at;
    at.QuadPart = (LONGLONG)(o->vol ? size - (uint64_t)last * o->vol : size);
    if (!SetFilePointerEx(o->h[last], at, NULL, FILE_BEGIN) || !SetEndOfFile(o->h[last])) return false;
    o->size = size;
    return true;
}

static void vol_as(VolOut *o, Arc7Out *out) {
    memset(out, 0, sizeof *out);
    out->user = o;
    out->write = vol_write;
    out->seek = vol_seek;
    out->set_size = vol_set_size;
}

static bool vol_close(VolOut *o) {
    bool ok = true;
    for (int k = 0; k < o->n; k++) {
        ok = FlushFileBuffers(o->h[k]) && ok;
        CloseHandle(o->h[k]);
    }
    free(o->h);
    o->h = NULL;
    return ok;
}

/* ---- format choice and opening ------------------------------------------------------------------------- */

/* The volume callback: one leaf name with no separator or wildcard, checked, in the archive's own folder. */
static bool open_volume(void *u, const wchar_t *leaf, Arc7In *in) {
    Job *j = u;
    if (!leaf || !leaf[0] || wcspbrk(leaf, L"\\/:*?\"<>|")) return false;
    wchar_t checked[MAX_PATH];
    if (arc_path_check(leaf, checked, MAX_PATH, NULL) != ARC_PATH_OK || wcscmp(checked, leaf)) return false;
    wchar_t path[LONGP];
    join(path, LONGP, j->arc_dir, leaf);
    DWORD err = 0;
    const wchar_t *one[1] = { path };
    FileIn *f = fin_open(one, 1, FILE_SHARE_READ, &err);
    if (!f) return false;
    fin_as(f, in);
    return true;
}

typedef struct Opened {
    Arc7 *outer;                /* the file's own handler */
    Arc7 *arc;                  /* what to list and extract: outer, or the tar that was inside it */
    int format;                 /* of arc */
    bool single;                /* one compressed stream (gz, bz2, xz) and no tar inside */
    wchar_t single_name[MAX_PATH];
    wchar_t scratch[LONGP];     /* the tar taken out of a gz, bz2 or xz; deleted at close */
} Opened;

static void close_opened(Opened *o) {
    if (o->arc && o->arc != o->outer) arc7_close(o->arc);
    if (o->outer) arc7_close(o->outer);
    if (o->scratch[0]) {
        wchar_t lp[LONGP];
        long_path(lp, LONGP, o->scratch);
        DeleteFileW(lp);
    }
    memset(o, 0, sizeof *o);
}

static int fmt(const wchar_t *name) { return arc7_format_by_name(name); }

static bool is_stream_format(int f) {
    const Arc7Format *a = arc7_format(f);
    return a && (!_wcsicmp(a->name, L"gzip") || !_wcsicmp(a->name, L"bzip2") || !_wcsicmp(a->name, L"xz"));
}

/* Formats to try for a file name, best first. */
static int formats_for(const wchar_t *name, int *out, int cap) {
    int n = 0;
#define TRY(x) do { int f_ = fmt(x); if (f_ >= 0 && n < cap) out[n++] = f_; } while (0)
    if (ends_ci(name, L".zip")) TRY(L"zip");
    else if (ends_ci(name, L".7z")) TRY(L"7z");
    else if (ends_ci(name, L".tar")) TRY(L"tar");
    else if (ends_ci(name, L".tgz") || ends_ci(name, L".gz")) TRY(L"gzip");
    else if (ends_ci(name, L".tbz2") || ends_ci(name, L".bz2")) TRY(L"bzip2");
    else if (ends_ci(name, L".txz") || ends_ci(name, L".xz")) TRY(L"xz");
    else if (ends_ci(name, L".rar")) { TRY(L"Rar5"); TRY(L"Rar"); }
#undef TRY
    return n;
}

/* Formats whose signature matches the first bytes. */
static int formats_by_signature(FileIn *f, int *out, int cap) {
    uint8_t head[512];
    uint32_t got = 0;
    f->pos = 0;
    if (!fin_read(f, head, sizeof head, &got)) got = 0;
    f->pos = 0;
    int n = 0;
    for (int i = 0; i < arc7_format_count() && n < cap; i++) {
        const Arc7Format *a = arc7_format(i);
        if (a->sig_len > 0 && a->sig_offset + (uint32_t)a->sig_len <= got &&
            !memcmp(head + a->sig_offset, a->sig, (size_t)a->sig_len))
            out[n++] = i;
    }
    return n;
}

/* The volumes of "x.ext.001": .001, .002 ... while they exist. */
static int split_volumes(const wchar_t *first, wchar_t ***out) {
    size_t len = wcslen(first);
    *out = NULL;
    if (len < 5 || wcscmp(first + len - 4, L".001")) return 0;
    int n = 0, cap = 0;
    wchar_t **v = NULL;
    for (int k = 1; k < 10000; k++) {
        wchar_t p[LONGP];
        swprintf(p, LONGP, L"%.*ls.%03d", (int)(len - 4), first, k);
        if (!exists(p, NULL)) break;
        if (n == cap) {
            cap = cap ? cap * 2 : 8;
            wchar_t **nv = realloc(v, (size_t)cap * sizeof *nv);
            if (!nv) break;
            v = nv;
        }
        v[n++] = wdup(p);
    }
    *out = v;
    return n;
}

static void free_list(wchar_t **v, int n) {
    for (int i = 0; i < n; i++) free(v[i]);
    free(v);
}

/* Free bytes for the caller on the volume of path. */
static uint64_t free_space(const wchar_t *path) {
    ULARGE_INTEGER avail;
    wchar_t dir[LONGP];
    swprintf(dir, LONGP, L"%ls", path);
    for (;;) {
        if (GetDiskFreeSpaceExW(dir, &avail, NULL, NULL)) return avail.QuadPart;
        wchar_t *cut = wcsrchr(dir, L'\\');
        if (!cut || cut == dir) return UINT64_MAX;
        *cut = 0;
    }
}

/* A sink into a file handle, for the tar taken out of a gz (counted against the free space). */
typedef struct FileSink { Job *j; HANDLE h; uint64_t written, check_at; const wchar_t *where; } FileSink;

static bool sink_write(void *u, const void *data, uint32_t size) {
    FileSink *s = u;
    if (job_cancelled(s->j)) return false;
    DWORD w = 0;
    if (!WriteFile(s->h, data, size, &w, NULL) || w != size) {
        DWORD e = GetLastError();
        job_stop(s->j, e == ERROR_DISK_FULL || e == ERROR_HANDLE_DISK_FULL ? STOP_DISK_FULL : STOP_IO, e);
        return false;
    }
    s->written += w;
    if (s->written >= s->check_at) {
        s->check_at = s->written + RECHECK;
        if (free_space(s->where) < RESERVE) { job_stop(s->j, STOP_DISK_FULL, 0); return false; }
    }
    return true;
}

/* The single item of a gz, bz2 or xz written to a scratch file in %TEMP%, then opened as a tar. */
typedef struct Inner { Job *j; FileSink sink; int result; } Inner;
static Inner *inner_now;   /* one job at a time in a process (the worker runs one job) */
static bool take_begin(void *u, uint32_t index, bool test, Arc7Out *out) {
    (void)u; (void)index;
    if (test) return true;
    out->user = &inner_now->sink;
    out->write = sink_write;
    return true;
}
static void take_end(void *u, uint32_t index, int result) { (void)u; (void)index; inner_now->result = result; }

static ArcStatus take_inner(Job *j, Opened *o, const Arc7Common *c) {
    wchar_t tmpdir[MAX_PATH];
    if (!GetTempPathW(MAX_PATH, tmpdir)) return ARC_IO;
    swprintf(o->scratch, LONGP, L"%lsconq-%08x-inner.tar", tmpdir, j->tag);
    HANDLE h = CreateFileW(o->scratch, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY, NULL);
    if (h == INVALID_HANDLE_VALUE) { j->res->error = GetLastError(); o->scratch[0] = 0; return ARC_IO; }
    Inner in;
    memset(&in, 0, sizeof in);
    in.j = j;
    in.sink.j = j;
    in.sink.h = h;
    in.sink.where = tmpdir;
    in.sink.check_at = RECHECK;
    in.result = -1;
    inner_now = &in;
    Arc7Extract x;
    memset(&x, 0, sizeof x);
    x.common = *c;
    x.begin = take_begin;
    x.end = take_end;
    uint32_t zero = 0;
    int hr = arc7_extract(o->outer, &zero, 1, false, &x);
    inner_now = NULL;
    CloseHandle(h);
    if (j->stop == STOP_CANCEL) return ARC_CANCELLED;
    if (j->stop == STOP_DISK_FULL) return ARC_DISK_FULL;
    if (hr != ARC7_OK || in.result != ARC7_RES_OK) return ARC_BROKEN;
    const wchar_t *one[1] = { o->scratch };
    DWORD err = 0;
    FileIn *f = fin_open(one, 1, FILE_SHARE_READ, &err);
    if (!f) { j->res->error = err; return ARC_IO; }
    Arc7In ain;
    fin_as(f, &ain);
    Arc7 *tar = NULL;
    if (arc7_open(&ain, fmt(L"tar"), c, &tar) != ARC7_OK) return ARC_BROKEN;
    o->arc = tar;
    o->format = fmt(L"tar");
    return ARC_OK;
}

/* Opens the archive made of paths (one file, or volumes in order). name: the name that decides the format. */
static ArcStatus open_archive(Job *j, const wchar_t *const *paths, int n, const wchar_t *name, DWORD share,
                              bool volumes, Opened *o) {
    memset(o, 0, sizeof *o);
    DWORD err = 0;
    FileIn *probe = fin_open(paths, n, share, &err);
    if (!probe) { j->res->error = err; return err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND ? ARC_IO : ARC_IO; }
    int by_name[8], by_sig[32], order[40], no = 0;
    int nn = formats_for(name, by_name, 8), ns = formats_by_signature(probe, by_sig, 32);
    fin_free(probe);
    for (int i = 0; i < nn; i++) order[no++] = by_name[i];
    for (int i = 0; i < ns; i++) {
        bool seen = false;
        for (int k = 0; k < no; k++) seen |= order[k] == by_sig[i];
        if (!seen) order[no++] = by_sig[i];
    }
    if (!no) return ARC_NOT_ARCHIVE;
    Arc7Common c;
    common_of(j, &c);
    if (volumes && n == 1) {
        c.volume = open_volume;
        c.first_volume = leaf_of(paths[0]);
    }
    j->phase = ARC_PHASE_READ;
    for (int k = 0; k < no && !o->outer; k++) {
        FileIn *f = fin_open(paths, n, share, &err);
        if (!f) { j->res->error = err; return ARC_IO; }
        Arc7In in;
        fin_as(f, &in);
        Arc7 *a = NULL;
        int hr = arc7_open(&in, order[k], &c, &a);
        if (hr == ARC7_OK) { o->outer = o->arc = a; o->format = order[k]; break; }
        if (j->stop == STOP_CANCEL) return ARC_CANCELLED;
        if (j->refused_pw) return ARC_NO_PASSWORD;
        if (j->have_pw) return ARC_WRONG_PASSWORD;   /* encrypted headers: the password did not open them */
    }
    /* none opened it: damaged when its content starts like an archive, else not an archive at all (a text file
     * named .zip) */
    if (!o->outer) return ns ? ARC_BROKEN : ARC_NOT_ARCHIVE;
    if (is_stream_format(o->format)) {
        Arc7Item it;
        arc7_item(o->outer, 0, &it);
        const wchar_t *lf = leaf_of(name);
        if (it.path && it.path[0]) swprintf(o->single_name, MAX_PATH, L"%ls", leaf_of(it.path));
        else {
            swprintf(o->single_name, MAX_PATH, L"%ls", lf);
            wchar_t *dot = wcsrchr(o->single_name, L'.');
            if (dot) {
                bool short_tar = !_wcsicmp(dot, L".tgz") || !_wcsicmp(dot, L".tbz2") || !_wcsicmp(dot, L".txz");
                if (short_tar) wcscpy_s(dot, MAX_PATH - (size_t)(dot - o->single_name), L".tar");
                else *dot = 0;
            }
        }
        arc7_item_free(&it);
        o->single = true;
        if (ends_ci(o->single_name, L".tar")) {
            ArcStatus st = take_inner(j, o, &c);
            if (st != ARC_OK) { close_opened(o); return st; }
            o->single = false;
        }
    }
    return ARC_OK;
}

/* Opens r->archive (a .001 reads all its volumes) with read sharing only. */
static ArcStatus open_request(Job *j, Opened *o, bool *split) {
    const wchar_t *name = j->r->archive;
    swprintf(j->arc_dir, LONGP, L"%ls", name);
    wchar_t *cut = wcsrchr(j->arc_dir, L'\\');
    if (cut) *cut = 0;
    wchar_t **vols = NULL;
    int nv = split_volumes(name, &vols);
    if (split) *split = nv > 0;
    ArcStatus st;
    if (nv > 0) {
        wchar_t base[LONGP];
        swprintf(base, LONGP, L"%.*ls", (int)(wcslen(name) - 4), name);   /* x.7z.001 -> x.7z */
        st = open_archive(j, (const wchar_t *const *)vols, nv, base, FILE_SHARE_READ, false, o);
    } else {
        const wchar_t *one[1] = { name };
        st = open_archive(j, one, 1, name, FILE_SHARE_READ, true, o);
    }
    free_list(vols, nv);
    return st;
}

/* The item's path in the archive ("" when it has none); the single stream's name for a gz without a tar. */
static const wchar_t *path_of(const Opened *o, const Arc7Item *it) {
    if (it->path && it->path[0]) return it->path;
    return o->single ? o->single_name : L"";
}

static bool is_link(const Arc7Item *it) {
    if (it->link) return true;
    if (it->has_attrib) {
        if (it->attrib & FILE_ATTRIBUTE_REPARSE_POINT) return true;
        if ((it->attrib & 0x8000) && (((it->attrib >> 16) & 0170000) == 0120000)) return true;   /* unix mode */
    }
    return it->has_posix && (it->posix_mode & 0170000) == 0120000;
}

/* ---- list and test ------------------------------------------------------------------------------------- */

static void op_list(Job *j, Opened *o) {
    uint32_t n = arc7_count(o->arc);
    for (uint32_t i = 0; i < n && !job_cancelled(j); i++) {
        Arc7Item it;
        if (!arc7_item(o->arc, i, &it)) continue;
        const wchar_t *p = path_of(o, &it);
        wchar_t rel[MAX_PATH * 4];
        ArcEntry e;
        memset(&e, 0, sizeof e);
        e.index = i;
        e.path = p;
        e.is_dir = it.is_dir;
        e.encrypted = it.encrypted;
        e.link = is_link(&it);
        e.size = it.size;
        e.pack_size = it.pack_size;
        e.mtime = it.mtime;
        e.attrib = it.attrib;
        e.check = (int)arc_path_check(p, rel, sizeof rel / sizeof rel[0], NULL);
        if (j->io->entry) j->io->entry(j->io->user, &e);
        arc7_item_free(&it);
    }
}

typedef struct TestCtx { Job *j; Opened *o; bool *encrypted; int bad; } TestCtx;
static TestCtx *test_now;
static bool test_begin(void *u, uint32_t index, bool test, Arc7Out *out) {
    (void)u; (void)index; (void)test; (void)out;
    return true;
}
static void test_end(void *u, uint32_t index, int result) {
    Job *j = u;
    TestCtx *t = test_now;
    Arc7Item it;
    arc7_item(t->o->arc, index, &it);
    if (result == ARC7_RES_OK) report(j, index, path_of(t->o, &it), ARC_ITEM_DONE, ARC_WHY_NONE, 0);
    else {
        if (result == ARC7_RES_WRONG_PASSWORD ||
            (it.encrypted && j->have_pw && (result == ARC7_RES_DATA_ERROR || result == ARC7_RES_CRC_ERROR)))
            t->bad |= 2;
        else t->bad |= 1;
        report(j, index, path_of(t->o, &it), ARC_ITEM_FAILED, ARC_WHY_DATA, (uint32_t)result);
    }
    arc7_item_free(&it);
}

/* Tests the items (all when indices is NULL). Returns ARC_OK, ARC_WRONG_PASSWORD, ARC_BROKEN or a stop. */
static ArcStatus test_items(Job *j, Opened *o, const uint32_t *indices, uint32_t count) {
    TestCtx t;
    memset(&t, 0, sizeof t);
    t.j = j;
    t.o = o;
    test_now = &t;
    Arc7Extract x;
    memset(&x, 0, sizeof x);
    common_of(j, &x.common);
    x.begin = test_begin;
    x.end = test_end;
    int hr = arc7_extract(o->arc, indices, count, true, &x);
    test_now = NULL;
    if (j->stop == STOP_CANCEL) return ARC_CANCELLED;
    if (j->refused_pw) return ARC_NO_PASSWORD;
    if (t.bad & 2) return ARC_WRONG_PASSWORD;
    if (t.bad || hr != ARC7_OK) return ARC_BROKEN;
    return ARC_OK;
}

/* ---- extract ------------------------------------------------------------------------------------------- */

typedef struct Ex {
    Job *j;
    Opened *o;
    const wchar_t *dest;
    wchar_t base[LONGP];   /* the request's base folder, checked; base_len 0: none */
    size_t base_len;
    ArcRule rule;
    uint64_t limit, used, check_at;
    /* the current item */
    bool active;
    uint32_t index;
    HANDLE h;
    bool replace, keep_both, encrypted;
    uint64_t mtime;
    bool has_mtime, has_attrib;
    uint32_t attrib;
    wchar_t rel[LONGP], temp[LONGP], final[LONGP];
} Ex;

static bool free_name(const wchar_t *dir, const wchar_t *leaf, wchar_t *out, int cap);

static ArcStatus status_of_stop(Job *j) {
    switch (j->stop) {
    case STOP_CANCEL: return ARC_CANCELLED;
    case STOP_LIMIT: return ARC_LIMIT;
    case STOP_DISK_FULL: return ARC_DISK_FULL;
    case STOP_WRONG_PW: return ARC_WRONG_PASSWORD;
    case STOP_IO: j->res->error = j->stop_error; return ARC_IO;
    default: return ARC_OK;
    }
}

static bool ex_write(void *u, const void *data, uint32_t size) {
    Ex *x = u;
    Job *j = x->j;
    if (job_cancelled(j)) return false;
    if (x->limit && x->used + size > x->limit) { job_stop(j, STOP_LIMIT, 0); return false; }
    DWORD w = 0;
    if (!WriteFile(x->h, data, size, &w, NULL) || w != size) {
        DWORD e = GetLastError();
        job_stop(j, e == ERROR_DISK_FULL || e == ERROR_HANDLE_DISK_FULL ? STOP_DISK_FULL : STOP_IO, e);
        return false;
    }
    x->used += w;
    j->res->bytes_out += w;
    if (x->used >= x->check_at) {
        x->check_at = x->used + RECHECK;
        if (free_space(x->dest) < RESERVE) { job_stop(j, STOP_DISK_FULL, 0); return false; }
    }
    return true;
}

/* Makes the folders of rel (all of it when whole) under dest, and checks each one stays inside dest. */
static bool make_folders(Ex *x, const wchar_t *rel, bool whole, ArcWhy *why, uint32_t *detail) {
    wchar_t part[LONGP];
    size_t n = wcslen(rel);
    for (size_t i = 0; i <= n; i++) {
        if (rel[i] != L'\\' && rel[i] != 0) continue;
        if (rel[i] == 0 && !whole) break;
        swprintf(part, LONGP, L"%.*ls", (int)i, rel);
        wchar_t path[LONGP], lp[LONGP];
        join(path, LONGP, x->dest, part);
        long_path(lp, LONGP, path);
        DWORD a = GetFileAttributesW(lp);
        if (a == INVALID_FILE_ATTRIBUTES) {
            if (!CreateDirectoryW(lp, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) {
                *why = ARC_WHY_WIN32;
                *detail = GetLastError();
                return false;
            }
        } else if (!(a & FILE_ATTRIBUTE_DIRECTORY)) {
            *why = ARC_WHY_NOT_A_FOLDER;
            *detail = 0;
            return false;
        }
        if (!arc_path_inside(x->dest, part)) { *why = ARC_WHY_OUTSIDE; *detail = 0; return false; }
    }
    return true;
}

static bool ex_begin(void *u, uint32_t index, bool test, Arc7Out *out) {
    Job *j = u;
    Ex *x = j->ctx;
    (void)test;
    x->active = false;
    if (job_cancelled(j)) return false;
    Arc7Item it;
    if (!arc7_item(x->o->arc, index, &it)) return false;
    const wchar_t *p = path_of(x->o, &it);
    ArcWhy why = ARC_WHY_NONE;
    uint32_t detail = 0;
    ArcPath pc = arc_path_check(p, x->rel, LONGP, NULL);
    bool ok = false;
    if (pc != ARC_PATH_OK) { why = ARC_WHY_PATH; detail = (uint32_t)pc; }
    else if (it.alt_stream) why = ARC_WHY_ALT_STREAM;
    else if (it.anti) why = ARC_WHY_ANTI;
    else if (is_link(&it)) why = ARC_WHY_LINK;
    else ok = true;
    if (!ok) {
        report(j, index, p, ARC_ITEM_REFUSED, why, detail);
        arc7_item_free(&it);
        return false;
    }
    if (x->base_len) {   /* written without the base folder's part */
        size_t n = wcslen(x->rel);
        bool in = n > x->base_len && x->rel[x->base_len] == L'\\' && !_wcsnicmp(x->rel, x->base, x->base_len);
        if (!in) {   /* the base folder itself, or an item outside it */
            bool self = n == x->base_len && !_wcsnicmp(x->rel, x->base, n);
            report(j, index, p, self ? ARC_ITEM_DONE : ARC_ITEM_SKIPPED, ARC_WHY_NONE, 0);
            arc7_item_free(&it);
            return false;
        }
        memmove(x->rel, x->rel + x->base_len + 1, (n - x->base_len) * sizeof(wchar_t));
    }
    if (it.is_dir) {
        if (make_folders(x, x->rel, true, &why, &detail)) report(j, index, p, ARC_ITEM_DONE, ARC_WHY_NONE, 0);
        else report(j, index, p, why == ARC_WHY_WIN32 ? ARC_ITEM_FAILED : ARC_ITEM_REFUSED, why, detail);
        arc7_item_free(&it);
        return false;
    }
    if (!make_folders(x, x->rel, false, &why, &detail)) {
        report(j, index, p, why == ARC_WHY_WIN32 ? ARC_ITEM_FAILED : ARC_ITEM_REFUSED, why, detail);
        arc7_item_free(&it);
        return false;
    }
    join(x->final, LONGP, x->dest, x->rel);
    x->replace = x->keep_both = false;
    WIN32_FILE_ATTRIBUTE_DATA old;
    wchar_t lf[LONGP];
    long_path(lf, LONGP, x->final);
    if (GetFileAttributesExW(lf, GetFileExInfoStandard, &old)) {
        if (old.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            report(j, index, p, ARC_ITEM_FAILED, ARC_WHY_WIN32, ERROR_ALREADY_EXISTS);
            arc7_item_free(&it);
            return false;
        }
        ArcRule rule = x->rule;
        if (rule == ARC_RULE_ASK) {
            bool for_all = false;
            uint64_t osz = ((uint64_t)old.nFileSizeHigh << 32) | old.nFileSizeLow;
            uint64_t omt = ((uint64_t)old.ftLastWriteTime.dwHighDateTime << 32) | old.ftLastWriteTime.dwLowDateTime;
            rule = j->io->conflict ? j->io->conflict(j->io->user, x->rel, it.size, it.mtime, osz, omt, &for_all)
                                   : ARC_RULE_SKIP;
            if (rule == ARC_RULE_ASK) { job_stop(j, STOP_CANCEL, 0); arc7_item_free(&it); return false; }
            if (for_all) x->rule = rule;
        }
        if (rule == ARC_RULE_SKIP) {
            report(j, index, p, ARC_ITEM_SKIPPED, ARC_WHY_NONE, 0);
            arc7_item_free(&it);
            return false;
        }
        x->replace = rule == ARC_RULE_REPLACE;
        x->keep_both = rule == ARC_RULE_KEEP_BOTH;
    }
    /* the temporary file, in the final folder */
    wchar_t trel[LONGP], lt[LONGP];
    swprintf(trel, LONGP, L"%ls.conq-%08x-%u.part", x->rel, j->tag, index);
    join(x->temp, LONGP, x->dest, trel);
    long_path(lt, LONGP, x->temp);
    x->h = CreateFileW(lt, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_HIDDEN, NULL);
    if (x->h == INVALID_HANDLE_VALUE) {
        report(j, index, p, ARC_ITEM_FAILED, ARC_WHY_WIN32, GetLastError());
        arc7_item_free(&it);
        return false;
    }
    if (!arc_path_inside(x->dest, trel)) {   /* a folder changed after the check */
        CloseHandle(x->h);
        x->h = INVALID_HANDLE_VALUE;
        DeleteFileW(lt);
        report(j, index, p, ARC_ITEM_REFUSED, ARC_WHY_OUTSIDE, 0);
        arc7_item_free(&it);
        return false;
    }
    x->active = true;
    x->index = index;
    x->encrypted = it.encrypted;
    x->mtime = it.mtime;
    x->has_mtime = it.has_mtime;
    x->attrib = it.attrib;
    x->has_attrib = it.has_attrib;
    arc7_item_free(&it);
    out->user = x;
    out->write = ex_write;
    return true;
}

static void ex_end(void *u, uint32_t index, int result) {
    Job *j = u;
    Ex *x = j->ctx;
    if (!x->active || index != x->index) return;
    x->active = false;
    Arc7Item it;
    arc7_item(x->o->arc, index, &it);
    const wchar_t *p = path_of(x->o, &it);
    wchar_t lt[LONGP], lf[LONGP];
    long_path(lt, LONGP, x->temp);
    if (x->has_mtime && result == ARC7_RES_OK) {
        FILETIME ft = { (DWORD)x->mtime, (DWORD)(x->mtime >> 32) };
        SetFileTime(x->h, NULL, NULL, &ft);
    }
    CloseHandle(x->h);
    x->h = INVALID_HANDLE_VALUE;
    if (result != ARC7_RES_OK || j->stop) {
        DeleteFileW(lt);
        if (result == ARC7_RES_WRONG_PASSWORD ||
            (x->encrypted && j->have_pw && (result == ARC7_RES_DATA_ERROR || result == ARC7_RES_CRC_ERROR)))
            job_stop(j, STOP_WRONG_PW, 0);
        if (result != ARC7_RES_OK) report(j, index, p, ARC_ITEM_FAILED, ARC_WHY_DATA, (uint32_t)result);
        arc7_item_free(&it);
        return;
    }
    if (x->keep_both) {
        wchar_t dir[LONGP], name[MAX_PATH];
        swprintf(dir, LONGP, L"%ls", x->final);
        wchar_t *cut = wcsrchr(dir, L'\\');
        if (cut) *cut = 0;
        if (free_name(dir, leaf_of(x->final), name, MAX_PATH)) join(x->final, LONGP, dir, name);
    }
    long_path(lf, LONGP, x->final);
    if (x->replace) SetFileAttributesW(lf, FILE_ATTRIBUTE_NORMAL);
    DWORD flags = MOVEFILE_WRITE_THROUGH | (x->replace ? MOVEFILE_REPLACE_EXISTING : 0);
    SetFileAttributesW(lt, FILE_ATTRIBUTE_NORMAL);
    if (!MoveFileExW(lt, lf, flags)) {
        DWORD e = GetLastError();
        DeleteFileW(lt);
        report(j, index, p, ARC_ITEM_FAILED, ARC_WHY_WIN32, e);
    } else {
        if (x->has_attrib) {
            DWORD a = x->attrib & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM |
                                   FILE_ATTRIBUTE_ARCHIVE);
            if (a) SetFileAttributesW(lf, a);
        }
        report(j, index, p, ARC_ITEM_DONE, ARC_WHY_NONE, 0);
        if (j->io->after_item) j->io->after_item(j->io->user, index);
    }
    arc7_item_free(&it);
}

/* A free name in dir as Explorer makes it: "name (2).ext", "name (3).ext"... */
static bool free_name(const wchar_t *dir, const wchar_t *leaf, wchar_t *out, int cap) {
    const wchar_t *dot = wcsrchr(leaf, L'.');
    if (!dot || dot == leaf) dot = leaf + wcslen(leaf);
    for (int i = 2; i < 10000; i++) {
        wchar_t path[LONGP];
        swprintf(out, (size_t)cap, L"%.*ls (%d)%ls", (int)(dot - leaf), leaf, i, dot);
        join(path, LONGP, dir, out);
        if (!exists(path, NULL)) return true;
    }
    return false;
}

static int cmp_u32(const void *a, const void *b) {
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

static ArcStatus op_extract(Job *j, Opened *o) {
    const ArcRequest *r = j->r;
    DWORD a;
    if (!r->dest || !exists(r->dest, &a) || !(a & FILE_ATTRIBUTE_DIRECTORY)) {
        j->res->refusal = ARC_REFUSE_DEST;
        return ARC_REFUSED;
    }
    Ex *x = calloc(1, sizeof *x);
    if (!x) return ARC_IO;
    x->j = j;
    x->o = o;
    x->dest = r->dest;
    if (r->base && r->base[0]) {
        if (arc_path_check(r->base, x->base, LONGP, NULL) != ARC_PATH_OK) {
            free(x);
            j->res->refusal = ARC_REFUSE_DEST;
            return ARC_REFUSED;
        }
        x->base_len = wcslen(x->base);
    }
    x->rule = r->rule;
    x->h = INVALID_HANDLE_VALUE;
    x->limit = r->byte_limit;
    x->check_at = RECHECK;
    uint64_t room = free_space(r->dest);
    if (room < RESERVE) { free(x); return ARC_DISK_FULL; }
    if (!x->limit || x->limit > room - RESERVE) x->limit = room - RESERVE;
    uint32_t *idx = NULL;
    if (r->indices && r->index_count) {
        idx = malloc(r->index_count * sizeof *idx);
        if (!idx) { free(x); return ARC_IO; }
        memcpy(idx, r->indices, r->index_count * sizeof *idx);
        qsort(idx, r->index_count, sizeof *idx, cmp_u32);
    }
    j->ctx = x;
    Arc7Extract cb;
    memset(&cb, 0, sizeof cb);
    common_of(j, &cb.common);
    cb.begin = ex_begin;
    cb.end = ex_end;
    j->phase = ARC_PHASE_READ;
    int hr = arc7_extract(o->arc, idx, idx ? r->index_count : 0, false, &cb);
    if (x->active) {   /* stopped inside an item */
        CloseHandle(x->h);
        wchar_t lt[LONGP];
        long_path(lt, LONGP, x->temp);
        DeleteFileW(lt);
    }
    j->ctx = NULL;
    free(x);
    free(idx);
    if (j->stop) return status_of_stop(j);
    if (j->refused_pw) return ARC_NO_PASSWORD;
    if (hr != ARC7_OK) return ARC_BROKEN;
    return j->res->refused || j->res->failed ? ARC_PARTIAL : ARC_OK;
}

/* ---- create and update: the item list ----------------------------------------------------------------- */

typedef struct NewItem {
    wchar_t *path;     /* in the archive */
    wchar_t *disk;     /* new data from here; NULL for an old item */
    int64_t old;       /* old index, or -1 */
    bool props;        /* new properties (a new or renamed item) */
    bool is_dir;
    uint64_t size, mtime;
    uint32_t attrib;
} NewItem;

typedef struct List { NewItem *v; int n, cap; } List;

static NewItem *list_add(List *l) {
    if (l->n == l->cap) {
        int cap = l->cap ? l->cap * 2 : 64;
        NewItem *v = realloc(l->v, (size_t)cap * sizeof *v);
        if (!v) return NULL;
        l->v = v;
        l->cap = cap;
    }
    NewItem *it = &l->v[l->n++];
    memset(it, 0, sizeof *it);
    it->old = -1;
    return it;
}

static void list_free(List *l) {
    for (int i = 0; i < l->n; i++) { free(l->v[i].path); free(l->v[i].disk); }
    free(l->v);
    memset(l, 0, sizeof *l);
}

/* Adds disk (a file, or a folder and its items) under the archive path name. Links are refused, not followed. */
static ArcStatus walk_in(Job *j, List *l, const wchar_t *disk, const wchar_t *name, wchar_t *lp, wchar_t *pattern);

static ArcStatus walk(Job *j, List *l, const wchar_t *disk, const wchar_t *name) {
    wchar_t *lp = malloc(LONGP * sizeof *lp), *pattern = malloc(LONGP * sizeof *pattern);
    ArcStatus st = lp && pattern ? walk_in(j, l, disk, name, lp, pattern) : ARC_IO;
    free(lp);
    free(pattern);
    return st;
}

static ArcStatus walk_in(Job *j, List *l, const wchar_t *disk, const wchar_t *name, wchar_t *lp, wchar_t *pattern) {
    if (job_cancelled(j)) return ARC_CANCELLED;
    long_path(lp, LONGP, disk);
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (!GetFileAttributesExW(lp, GetFileExInfoStandard, &d)) { j->res->error = GetLastError(); return ARC_IO; }
    if (d.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
        report(j, (uint32_t)l->n, name, ARC_ITEM_REFUSED, ARC_WHY_LINK, 0);
        return ARC_OK;
    }
    NewItem *it = list_add(l);
    if (!it) return ARC_IO;
    it->path = wdup(name);
    it->disk = wdup(disk);
    it->props = true;
    it->is_dir = (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    it->size = it->is_dir ? 0 : ((uint64_t)d.nFileSizeHigh << 32) | d.nFileSizeLow;
    it->mtime = ((uint64_t)d.ftLastWriteTime.dwHighDateTime << 32) | d.ftLastWriteTime.dwLowDateTime;
    it->attrib = d.dwFileAttributes & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM |
                                       FILE_ATTRIBUTE_ARCHIVE | FILE_ATTRIBUTE_DIRECTORY);
    if (!it->path || !it->disk) return ARC_IO;
    if (!it->is_dir) return ARC_OK;
    join(pattern, LONGP, lp, L"*");
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileExW(pattern, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
    if (f == INVALID_HANDLE_VALUE) {
        DWORD e = GetLastError();
        if (e == ERROR_FILE_NOT_FOUND) return ARC_OK;
        j->res->error = e;
        return ARC_IO;
    }
    ArcStatus st = ARC_OK;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        wchar_t *cd = malloc(LONGP * sizeof *cd), *cn = malloc(LONGP * sizeof *cn);
        if (!cd || !cn) st = ARC_IO;
        else {
            join(cd, LONGP, disk, fd.cFileName);
            join(cn, LONGP, name, fd.cFileName);
            st = walk(j, l, cd, cn);
        }
        free(cd);
        free(cn);
    } while (st == ARC_OK && FindNextFileW(f, &fd));
    FindClose(f);
    return st;
}

typedef struct Up { Job *j; List *l; } Up;

static void up_item(void *u, uint32_t index, Arc7UpdateItem *out) {
    Job *j = u;
    Up *up = j->ctx;
    if (index >= (uint32_t)up->l->n) return;
    NewItem *it = &up->l->v[index];
    out->new_data = it->disk != NULL;
    out->new_props = it->props;
    out->old_index = it->old;
    out->path = it->path;
    out->is_dir = it->is_dir;
    out->size = it->size;
    out->mtime = it->mtime;
    out->attrib = it->attrib;
}

static bool empty_read(void *u, void *data, uint32_t size, uint32_t *got) {
    (void)u; (void)data; (void)size;
    *got = 0;
    return true;
}

static bool up_source(void *u, uint32_t index, Arc7In *in) {
    Job *j = u;
    Up *up = j->ctx;
    if (index >= (uint32_t)up->l->n || !up->l->v[index].disk) return false;
    if (up->l->v[index].is_dir) {   /* tar asks for the data of a folder too: there is none */
        memset(in, 0, sizeof *in);
        in->read = empty_read;
        return true;
    }
    const wchar_t *one[1] = { up->l->v[index].disk };
    DWORD err = 0;
    FileIn *f = fin_open(one, 1, FILE_SHARE_READ, &err);
    if (!f) {
        report(j, index, up->l->v[index].path, ARC_ITEM_FAILED, ARC_WHY_WIN32, err);
        job_stop(j, STOP_IO, err);
        return false;
    }
    j->res->bytes_in += f->start[1];
    fin_as(f, in);
    return true;
}

/* Writes the list to final (as temporary files), with format and props. existing: the archive to update. */
static ArcStatus write_archive(Job *j, Arc7 *existing, int format, const Arc7Prop *props, int np, List *l,
                               const wchar_t *final, uint64_t vol, VolOut *vo) {
    memset(vo, 0, sizeof *vo);
    vo->j = j;
    vo->final = final;
    vo->vol = vol;
    Arc7Out out;
    vol_as(vo, &out);
    Up up = { j, l };
    j->ctx = &up;
    Arc7Update cb;
    memset(&cb, 0, sizeof cb);
    common_of(j, &cb.common);
    cb.new_password = job_new_password;
    cb.count = (uint32_t)l->n;
    cb.item = up_item;
    cb.open_source = up_source;
    j->phase = ARC_PHASE_COMPRESS;
    int hr = arc7_update(existing, format, props, np, &out, &cb);
    j->ctx = NULL;
    bool flushed = vol_close(vo);
    if (j->stop) return status_of_stop(j);
    if (j->refused_pw) return ARC_NO_PASSWORD;
    if (hr != ARC7_OK) return ARC_BROKEN;
    if (!flushed) { j->res->error = GetLastError(); return ARC_IO; }
    return ARC_OK;
}

/* Opens the temporary output again and tests every item. */
static ArcStatus verify(Job *j, VolOut *vo, const wchar_t *name, uint32_t expect) {
    j->phase = ARC_PHASE_VERIFY;
    const wchar_t **temps = calloc((size_t)(vo->n ? vo->n : 1), sizeof *temps);
    if (!temps) return ARC_IO;
    for (int k = 0; k < vo->n; k++) temps[k] = j->pairs[vo->pair[k]].temp;
    Opened o;
    ArcStatus st = open_archive(j, temps, vo->n, name, FILE_SHARE_READ, false, &o);
    free((void *)temps);
    if (st != ARC_OK) return st == ARC_CANCELLED ? st : ARC_BROKEN;
    if (arc7_count(o.arc) != expect) st = ARC_BROKEN;
    else {
        uint32_t keep_done = j->res->done, keep_failed = j->res->failed;
        const ArcIO *io = j->io;
        ArcIO quiet = *io;
        quiet.item = NULL;
        j->io = &quiet;
        st = test_items(j, &o, NULL, 0);
        j->io = io;
        j->res->done = keep_done;
        j->res->failed = keep_failed;
        if (st != ARC_OK && st != ARC_CANCELLED && st != ARC_NO_PASSWORD) st = ARC_BROKEN;
    }
    close_opened(&o);
    return st;
}

/* Gives every temporary output its final name. The journal says "publishing" first. */
static ArcStatus publish(Job *j, const wchar_t *final, uint64_t vol, int volumes) {
    j->phase = ARC_PHASE_PUBLISH;
    if (!job_journal(j, 2)) { j->res->error = GetLastError(); return ARC_IO; }
    for (int i = 0; i < j->pair_count; i++) {
        wchar_t lt[LONGP], lf[LONGP];
        long_path(lt, LONGP, j->pairs[i].temp);
        if (!j->pairs[i].final) { DeleteFileW(lt); continue; }
        long_path(lf, LONGP, j->pairs[i].final);
        SetFileAttributesW(lf, FILE_ATTRIBUTE_NORMAL);
        SetFileAttributesW(lt, FILE_ATTRIBUTE_NORMAL);
        if (!MoveFileExW(lt, lf, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            j->res->error = GetLastError();
            return ARC_IO;   /* the journal stays: arc_recover finishes the work */
        }
    }
    if (vol) {   /* volumes of an older, longer archive with the same name */
        for (int k = volumes + 1; k < 10000; k++) {
            wchar_t p[LONGP], lp[LONGP];
            swprintf(p, LONGP, L"%ls.%03d", final, k);
            long_path(lp, LONGP, p);
            if (!DeleteFileW(lp)) break;
        }
    }
    job_journal_end(j);
    return ARC_OK;
}

static int add_prop(Arc7Prop *p, int n, const wchar_t *name, int kind, uint32_t u, const wchar_t *s, bool b) {
    p[n].name = name;
    p[n].kind = kind;
    p[n].u = u;
    p[n].s = s;
    p[n].b = b;
    return n + 1;
}

/* After a failure: keep the work for arc_recover only when the publication started. */
static void finish_failed(Job *j) {
    if (j->phase == ARC_PHASE_PUBLISH && j->journal[0]) return;
    job_discard(j);
}

/* ---- create -------------------------------------------------------------------------------------------- */

static ArcStatus op_create(Job *j) {
    const ArcRequest *r = j->r;
    const wchar_t *final = r->archive;
    if (!final || !final[0] || !r->source_count) { j->res->refusal = ARC_REFUSE_DEST; return ARC_REFUSED; }
    wchar_t dir[LONGP];
    swprintf(dir, LONGP, L"%ls", final);
    wchar_t *cut = wcsrchr(dir, L'\\');
    DWORD a = 0;
    if (cut) *cut = 0;
    if (!cut || !exists(dir, &a) || !(a & FILE_ATTRIBUTE_DIRECTORY)) {
        j->res->refusal = ARC_REFUSE_DEST;
        return ARC_REFUSED;
    }
    if (r->password && (r->kind == ARC_KIND_TAR || r->kind == ARC_KIND_TGZ)) {
        j->res->refusal = ARC_REFUSE_FORMAT;
        return ARC_REFUSED;
    }
    wchar_t probe[LONGP];
    if (r->volume_size) swprintf(probe, LONGP, L"%ls.001", final);
    else swprintf(probe, LONGP, L"%ls", final);
    if (exists(probe, NULL) && r->rule != ARC_RULE_REPLACE) return ARC_EXISTS;

    List l = { 0 };
    ArcStatus st = ARC_OK;
    for (int i = 0; st == ARC_OK && i < r->source_count; i++) {
        wchar_t name[LONGP];
        if (!r->sources[i].disk || !r->sources[i].name ||
            arc_path_check(r->sources[i].name, name, LONGP, NULL) != ARC_PATH_OK) {
            j->res->refusal = ARC_REFUSE_DEST;
            st = ARC_REFUSED;
            break;
        }
        st = walk(j, &l, r->sources[i].disk, name);
    }
    if (st == ARC_OK && !l.n) { j->res->refusal = ARC_REFUSE_DEST; st = ARC_REFUSED; }   /* all refused */
    if (st != ARC_OK) { list_free(&l); return st; }

    uint32_t level = (uint32_t)(r->level < 0 ? 5 : r->level > 9 ? 9 : r->level);
    /* the method: one of the format's own, and a size only where the method has one */
    static const wchar_t *const method_names[] = { NULL, L"LZMA2", L"LZMA", L"PPMd", L"BZip2", L"Deflate", L"Deflate64" };
    const wchar_t *method = NULL;
    bool has_dict = false;
    if (r->method != ARC_METHOD_AUTO && level > 0) {
        bool ok = r->method > ARC_METHOD_AUTO && r->method <= ARC_METHOD_DEFLATE64 &&
                  (r->kind == ARC_KIND_7Z ? r->method <= ARC_METHOD_BZIP2
                                          : r->kind == ARC_KIND_ZIP && r->method != ARC_METHOD_LZMA2);
        if (!ok) { list_free(&l); j->res->refusal = ARC_REFUSE_FORMAT; return ARC_REFUSED; }
        method = method_names[r->method];
    }
    if (r->dict_log && level > 0) {
        ArcMethod m = r->method != ARC_METHOD_AUTO ? r->method : r->kind == ARC_KIND_7Z ? ARC_METHOD_LZMA2 : ARC_METHOD_DEFLATE;
        int hi = m == ARC_METHOD_PPMD && r->kind == ARC_KIND_ZIP ? 28 : 29;   /* ZIP's PPMd takes 1 to 256 MB */
        has_dict = m == ARC_METHOD_LZMA2 || m == ARC_METHOD_LZMA || m == ARC_METHOD_PPMD;
        if (!has_dict || r->dict_log < 20 || r->dict_log > hi) {
            list_free(&l);
            j->res->refusal = ARC_REFUSE_FORMAT;
            return ARC_REFUSED;
        }
    }

    j->encrypt_new = r->password;
    Arc7Prop props[10];
    int np = 0;
    VolOut vo;
    memset(&vo, 0, sizeof vo);
    uint32_t expect = (uint32_t)l.n;
    if (r->kind == ARC_KIND_ZIP || r->kind == ARC_KIND_7Z) {
        int format = fmt(r->kind == ARC_KIND_ZIP ? L"zip" : L"7z");
        np = add_prop(props, np, L"x", 0, level, NULL, false);
        if (method) np = add_prop(props, np, L"m", 1, 0, method, false);   /* the method before its size */
        if (has_dict) {
            bool ppmd = r->method == ARC_METHOD_PPMD;
            np = add_prop(props, np, ppmd ? L"mem" : L"d", 0, (uint32_t)r->dict_log, NULL, false);   /* a power of two */
        }
        if (r->threads > 0) np = add_prop(props, np, L"mt", 0, (uint32_t)r->threads, NULL, false);
        if (r->kind == ARC_KIND_7Z) {
            np = add_prop(props, np, L"s", 2, 0, NULL, r->solid);
            if (r->password) np = add_prop(props, np, L"he", 2, 0, NULL, r->encrypt_headers);
        } else if (r->password) {
            np = add_prop(props, np, L"em", 1, 0, L"AES256", false);
        }
        st = write_archive(j, NULL, format, props, np, &l, final, r->volume_size, &vo);
    } else if (r->kind == ARC_KIND_TAR) {
        st = write_archive(j, NULL, fmt(L"tar"), NULL, 0, &l, final, r->volume_size, &vo);
    } else if (r->kind == ARC_KIND_TGZ) {
        /* the tar first, as a temporary file that is deleted on publish, then one gzip stream of it */
        wchar_t tar[LONGP];
        swprintf(tar, LONGP, L"%ls.conq-%08x-inner.tar", final, j->tag);
        VolOut tv;
        st = write_archive(j, NULL, fmt(L"tar"), NULL, 0, &l, tar, 0, &tv);
        if (st == ARC_OK && tv.n == 1) {
            Pair *tp = &j->pairs[tv.pair[0]];
            free(tp->final);
            tp->final = NULL;   /* the inner tar: delete it, never publish it */
            job_journal(j, 1);
            List g = { 0 };
            NewItem *it = list_add(&g);
            wchar_t inner[MAX_PATH];
            swprintf(inner, MAX_PATH, L"%ls", leaf_of(final));
            wchar_t *dot = wcsrchr(inner, L'.');
            if (dot && !_wcsicmp(dot, L".tgz")) wcscpy_s(dot, MAX_PATH - (size_t)(dot - inner), L".tar");
            else if (dot && !_wcsicmp(dot, L".gz")) *dot = 0;
            if (!ends_ci(inner, L".tar")) wcscat_s(inner, MAX_PATH, L".tar");
            if (it) {
                it->path = wdup(inner);
                it->disk = wdup(tp->temp);
                it->props = true;
                it->size = tv.size;
                it->mtime = l.v[0].mtime;
                if (!it->path || !it->disk) st = ARC_IO;
            } else st = ARC_IO;
            if (st == ARC_OK) {
                np = add_prop(props, np, L"x", 0, level, NULL, false);
                uint64_t keep_in = j->res->bytes_in;
                st = write_archive(j, NULL, fmt(L"gzip"), props, np, &g, final, r->volume_size, &vo);
                j->res->bytes_in = keep_in;
            }
            list_free(&g);
        } else if (st == ARC_OK) st = ARC_BROKEN;
        free(tv.h);
        free(tv.pair);
    } else {
        st = ARC_REFUSED;
        j->res->refusal = ARC_REFUSE_FORMAT;
    }
    if (st == ARC_OK) st = verify(j, &vo, final, expect);   /* the final name decides the format */
    if (st == ARC_OK) st = publish(j, final, r->volume_size, vo.n);
    if (st == ARC_OK) {
        for (int i = 0; i < l.n; i++) report(j, (uint32_t)i, l.v[i].path, ARC_ITEM_DONE, ARC_WHY_NONE, 0);
        st = j->res->refused ? ARC_PARTIAL : ARC_OK;
    } else finish_failed(j);
    free(vo.h);
    free(vo.pair);
    list_free(&l);
    return st;
}

/* ---- update -------------------------------------------------------------------------------------------- */

/* Whether p is path, or an item under it. rest: what follows path in p ("" or "\x"). */
static bool under(const wchar_t *p, const wchar_t *path, const wchar_t **rest) {
    size_t n = wcslen(path);
    if (wcsncmp(p, path, n) || (p[n] && p[n] != L'\\')) return false;
    if (rest) *rest = p + n;
    return true;
}

#define EDIT_CAP 4096

static ArcStatus op_update(Job *j) {
    const ArcRequest *r = j->r;
    Opened o;
    bool split = false;
    ArcStatus st = open_request(j, &o, &split);
    if (st != ARC_OK) return st;
    bool hidden = j->have_pw;   /* the password opened the archive: its names are encrypted, and they stay so */
    const Arc7Format *f = arc7_format(o.format);
    if (split) { j->res->refusal = ARC_REFUSE_SPLIT; st = ARC_REFUSED; }
    else if (o.arc != o.outer || o.single) { j->res->refusal = ARC_REFUSE_STREAM; st = ARC_REFUSED; }
    else if (!f || !f->update || (_wcsicmp(f->name, L"zip") && _wcsicmp(f->name, L"7z") && _wcsicmp(f->name, L"tar"))) {
        j->res->refusal = ARC_REFUSE_FORMAT;
        st = ARC_REFUSED;
    } else {
        Arc7Info info;
        arc7_info(o.arc, &info);
        if (info.error_flags || info.has_error) { j->res->refusal = ARC_REFUSE_ERRORS; st = ARC_REFUSED; }
    }
    if (st == ARC_OK && (r->expect_size || r->expect_mtime)) {
        WIN32_FILE_ATTRIBUTE_DATA d;
        wchar_t lp[LONGP];
        long_path(lp, LONGP, r->archive);
        if (!GetFileAttributesExW(lp, GetFileExInfoStandard, &d)) { j->res->error = GetLastError(); st = ARC_IO; }
        else {
            uint64_t size = ((uint64_t)d.nFileSizeHigh << 32) | d.nFileSizeLow;
            uint64_t mt = ((uint64_t)d.ftLastWriteTime.dwHighDateTime << 32) | d.ftLastWriteTime.dwLowDateTime;
            if ((r->expect_size && size != r->expect_size) || (r->expect_mtime && mt != r->expect_mtime)) {
                j->res->refusal = ARC_REFUSE_CHANGED;
                st = ARC_REFUSED;
            }
        }
    }
    if (st != ARC_OK) { close_opened(&o); return st; }

    /* the edits, checked */
    int ne = r->edit_count;
    wchar_t (*epath)[EDIT_CAP] = calloc((size_t)(ne ? ne : 1), sizeof *epath);
    wchar_t (*eto)[EDIT_CAP] = calloc((size_t)(ne ? ne : 1), sizeof *eto);
    if (!epath || !eto) { free(epath); free(eto); close_opened(&o); return ARC_IO; }
    for (int e = 0; st == ARC_OK && e < ne; e++) {
        const ArcUpdateOp *op = &r->edits[e];
        if (!op->path || arc_path_check(op->path, epath[e], EDIT_CAP, NULL) != ARC_PATH_OK) st = ARC_REFUSED;
        if (op->edit == ARC_EDIT_RENAME && (!op->to || arc_path_check(op->to, eto[e], EDIT_CAP, NULL) != ARC_PATH_OK))
            st = ARC_REFUSED;
        if (op->edit == ARC_EDIT_ADD && !op->disk) st = ARC_REFUSED;
    }
    if (st != ARC_OK) j->res->refusal = ARC_REFUSE_DEST;

    /* the old items, with renames and deletes */
    List l = { 0 };
    uint32_t n = arc7_count(o.arc);
    wchar_t *now = malloc(LONGP * sizeof *now), *moved = malloc(LONGP * sizeof *moved);
    if (!now || !moved) st = ARC_IO;
    for (uint32_t i = 0; st == ARC_OK && i < n; i++) {
        Arc7Item it;
        if (!arc7_item(o.arc, i, &it)) continue;
        swprintf(now, LONGP, L"%ls", it.path ? it.path : L"");
        norm_sep(now);
        bool drop = false, renamed = false;
        for (int e = 0; e < ne; e++) {
            const wchar_t *rest;
            const ArcUpdateOp *op = &r->edits[e];
            if (op->edit == ARC_EDIT_DELETE && under(now, epath[e], NULL)) drop = true;
            else if (op->edit == ARC_EDIT_RENAME && under(now, epath[e], &rest)) {
                swprintf(moved, LONGP, L"%ls%ls", eto[e], rest);
                swprintf(now, LONGP, L"%ls", moved);
                renamed = true;
            }
        }
        if (!drop) {
            NewItem *ni = list_add(&l);
            if (!ni || !(ni->path = wdup(now))) st = ARC_IO;
            else {
                ni->old = i;
                ni->props = renamed;
                ni->is_dir = it.is_dir;
                ni->size = it.size;
                ni->mtime = it.mtime;
                ni->attrib = it.has_attrib ? it.attrib : (it.is_dir ? FILE_ATTRIBUTE_DIRECTORY : 0);
            }
        }
        arc7_item_free(&it);
    }
    free(now);
    free(moved);
    /* a renamed item must not land on another item's name */
    for (int a2 = 0; st == ARC_OK && a2 < l.n; a2++)
        if (l.v[a2].props)
            for (int b2 = 0; b2 < l.n; b2++)
                if (b2 != a2 && !wcscmp(l.v[a2].path, l.v[b2].path)) { st = ARC_EXISTS; break; }
    /* the added items replace old items with the same path */
    int first_new = l.n;
    for (int e = 0; st == ARC_OK && e < ne; e++)
        if (r->edits[e].edit == ARC_EDIT_ADD) st = walk(j, &l, r->edits[e].disk, epath[e]);
    for (int a2 = first_new; st == ARC_OK && a2 < l.n; a2++)
        for (int b2 = 0; b2 < first_new; b2++)
            if (l.v[b2].path && !wcscmp(l.v[a2].path, l.v[b2].path)) {
                free(l.v[b2].path);
                l.v[b2].path = NULL;   /* removed below */
            }
    int added = l.n - first_new, k = 0;
    for (int a2 = 0; a2 < l.n; a2++) {
        if (l.v[a2].path) l.v[k++] = l.v[a2];
        else free(l.v[a2].disk);
    }
    l.n = k;
    free(epath);
    free(eto);

    VolOut vo;
    memset(&vo, 0, sizeof vo);
    if (st == ARC_OK) {
        j->encrypt_new = r->password || hidden;
        Arc7Prop props[2];
        int np = 0;
        if (j->encrypt_new && !_wcsicmp(f->name, L"zip")) np = add_prop(props, np, L"em", 1, 0, L"AES256", false);
        if (j->encrypt_new && !_wcsicmp(f->name, L"7z") && (hidden || r->encrypt_headers))
            np = add_prop(props, np, L"he", 2, 0, NULL, true);
        st = write_archive(j, o.arc, o.format, props, np, &l, r->archive, 0, &vo);
    }
    close_opened(&o);   /* the archive must be closed before it is replaced */
    if (st == ARC_OK) st = verify(j, &vo, r->archive, (uint32_t)l.n);
    if (st == ARC_OK) st = publish(j, r->archive, 0, vo.n);
    if (st == ARC_OK) {
        for (int i = l.n - added; i < l.n; i++) report(j, (uint32_t)i, l.v[i].path, ARC_ITEM_DONE, ARC_WHY_NONE, 0);
        st = j->res->refused ? ARC_PARTIAL : ARC_OK;
    } else finish_failed(j);
    free(vo.h);
    free(vo.pair);
    list_free(&l);
    return st;
}

/* ---- the run ------------------------------------------------------------------------------------------- */

bool arc_engine_load(const wchar_t *dll_path) { return arc7_load(dll_path); }

void arc_engine_run(const ArcRequest *r, const ArcIO *io, bool wrong_password, ArcResult *out) {
    memset(out, 0, sizeof *out);
    if (!arc7_format_count()) { out->status = ARC_NOT_AVAILABLE; return; }
    Job *j = calloc(1, sizeof *j);
    if (!j) { out->status = ARC_IO; out->error = ERROR_NOT_ENOUGH_MEMORY; return; }
    j->r = r;
    j->io = io;
    j->res = out;
    j->wrong_before = wrong_password;
    j->tag = r->job_id ? r->job_id : random32();
    ArcStatus st;
    if (r->op == ARC_OP_CREATE) st = op_create(j);
    else if (r->op == ARC_OP_UPDATE) st = op_update(j);
    else if (!r->archive) st = ARC_PROTOCOL;
    else {
        Opened o;
        st = open_request(j, &o, NULL);
        if (st == ARC_OK) {
            if (r->op == ARC_OP_LIST) {
                op_list(j, &o);
                st = j->stop ? ARC_CANCELLED : ARC_OK;
            } else if (r->op == ARC_OP_TEST) {
                st = test_items(j, &o, r->indices, r->indices ? r->index_count : 0);
            } else if (r->op == ARC_OP_EXTRACT) {
                st = op_extract(j, &o);
            } else st = ARC_PROTOCOL;
            close_opened(&o);
        }
    }
    out->status = st;
    SecureZeroMemory(j->pw, sizeof j->pw);
    for (int i = 0; i < j->pair_count; i++) { free(j->pairs[i].temp); free(j->pairs[i].final); }
    free(j->pairs);
    free(j);
}
