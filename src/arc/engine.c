/* engine.c: the archive engine (engine.h). All policy is here; 7z.dll is reached only through arc7.h.
 *
 * Safety rules, in short:
 * - Extract: every entry goes through arc_path_check before any write, and arc_path_inside after each folder is
 *   made and after each temporary file is made. Alternate streams and anti items are never made. Links
 *   are never made on Windows, and Linux makes them last (make_link). Data goes
 *   to "<leaf>.conq-<job>-<index>.part" and gets its final name only when it is complete. Real bytes are counted
 *   against the byte limit, and the free space is read again every 64 MiB.
 * - Create and update: the output goes to a temporary sibling, is opened again and tested, and only then gets its
 *   final name. A journal in the journal folder lets arc_recover finish or remove that work after a crash. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wctype.h>

#include "../arcpath.h"
#include "../arctools.h"
#include "../ops.h"
#include "../plat/plat.h"
#include "../plat/plat_apps.h"
#include "../plat/plat_link.h"
#include "../plat/plat_seed.h"
#include "../plat/plat_shell.h"
#include "../util.h"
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
        if (plat_is_sep(*s)) l = s + 1;
    return l;
}

static bool ends_ci(const wchar_t *s, const wchar_t *tail) {
    size_t a = wcslen(s), b = wcslen(tail);
    return a >= b && !_wcsicmp(s + a - b, tail);
}

/* The archive path with "\" separators and no leading or trailing separator. */
static void norm_sep(wchar_t *p) {
    for (wchar_t *s = p; *s; s++)
        if (*s == L'/') *s = PLAT_SEP;
    size_t n = wcslen(p);
    while (n && p[n - 1] == PLAT_SEP) p[--n] = 0;
    size_t k = 0;
    while (p[k] == PLAT_SEP) k++;
    if (k) memmove(p, p + k, (wcslen(p + k) + 1) * sizeof *p);
}

/* A path that the file functions take beyond PLAT_PATH_MAX: "C:\x" -> "\\?\C:\x", "\\srv\s" -> "\\?\UNC\srv\s". */
static void long_path(wchar_t *out, size_t cap, const wchar_t *p) {
    if (!wcsncmp(p, L"\\\\?\\", 4)) swprintf(out, cap, L"%ls", p);
    else if (p[0] == L'\\' && p[1] == L'\\') swprintf(out, cap, L"\\\\?\\UNC\\%ls", p + 2);
    else if (p[0] && p[1] == L':') swprintf(out, cap, L"\\\\?\\%ls", p);
    else swprintf(out, cap, L"%ls", p);
}

static void join(wchar_t *out, size_t cap, const wchar_t *a, const wchar_t *b) {
    size_t n = wcslen(a);
    if (!b || !b[0]) swprintf(out, cap, L"%ls", a);
    else if (n && plat_is_sep(a[n - 1])) swprintf(out, cap, L"%ls%ls", a, b);
    else swprintf(out, cap, L"%ls" PLAT_SEPW L"%ls", a, b);
}

static bool exists(const wchar_t *p, uint32_t *attr) {
    wchar_t lp[LONGP];
    long_path(lp, LONGP, p);
    uint32_t a = plat_attrs(lp);
    if (attr) *attr = a;
    return a != PLAT_ATTR_INVALID;
}

static uint32_t random32(void) {
    uint32_t v = 0;
    if (!plat_random(&v, sizeof v)) v = (uint32_t)plat_ticks_ms() ^ (plat_process_id() << 16);
    return v;
}

/* ---- input: one file or consecutive volumes, read as one stream ---------------------------------------- */

typedef struct FileIn {
    PlatFile **h;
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
        uint32_t want = (uint32_t)(size < room ? size : room), n = 0;
        if (!plat_file_seek(f->h[k], (int64_t)(f->pos - f->start[k]), PLAT_SEEK_SET, NULL) ||
            !plat_file_read(f->h[k], data, want, &n))
            return false;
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
    for (int k = 0; k < f->n; k++) plat_file_close(f->h[k]);
    free(f->h);
    free(f->start);
    free(f);
}

/* Opens the files in order with the given sharing (PLAT_SHARE_ flags). NULL (and *err) when one fails. */
static FileIn *fin_open(const wchar_t *const *paths, int n, uint32_t share, uint32_t *err) {
    FileIn *f = calloc(1, sizeof *f);
    if (!f || !(f->h = calloc((size_t)n, sizeof *f->h)) || !(f->start = calloc((size_t)n + 1, sizeof *f->start))) {
        if (f) { free(f->h); free(f); }
        *err = PLAT_ERR_NOT_ENOUGH_MEMORY;
        return NULL;
    }
    f->n = n;
    for (int k = 0; k < n; k++) {
        wchar_t lp[LONGP];
        long_path(lp, LONGP, paths[k]);
        f->h[k] = plat_file_open(lp, PLAT_OPEN_READ | share | PLAT_OPEN_SEQUENTIAL);
        uint64_t sz = 0;
        if (!f->h[k] || !plat_file_size(f->h[k], &sz)) {
            *err = plat_last_error();
            fin_free(f);
            return NULL;
        }
        f->start[k + 1] = f->start[k] + sz;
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
    PlatAtomic stop;
    uint32_t stop_error;
    ArcPhase phase;
    /* the password, asked once in a job */
    wchar_t pw[PW_CAP];
    bool have_pw, asked_pw, refused_pw, wrong_before, encrypt_new;
    bool gave_pw;             /* the password was given since open_archive reset this */
    /* temporary outputs and the journal */
    uint32_t tag;
    Pair *pairs;
    int pair_count, pair_cap;
    wchar_t journal[LONGP];
    bool journaled;
    int published;            /* outputs that have their final name */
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
    j->gave_pw = true;
    wcsncpy_s(buf, (size_t)cap, j->pw, _TRUNCATE);
    return true;
}

static bool job_new_password(void *u, wchar_t *buf, int cap) {
    Job *j = u;
    return j->encrypt_new && job_password(u, false, buf, cap);
}

static bool job_cancelled(Job *j) {
    if (j->stop) return true;
    if (j->io->cancelled && j->io->cancelled(j->io->user)) plat_atomic_cas(&j->stop, STOP_CANCEL, 0);
    return j->stop != 0;
}

static bool job_progress(void *u, uint64_t done, uint64_t total) {
    Job *j = u;
    if (job_cancelled(j)) return false;
    if (j->io->progress) j->io->progress(j->io->user, j->phase, done, total);
    return true;
}

static void job_stop(Job *j, long why, uint32_t err) {
    if (plat_atomic_cas(&j->stop, why, 0) == 0) j->stop_error = err;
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
        plat_make_dir(j->r->journal_dir);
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
    if (j->journal[0]) plat_delete_file(j->journal);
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
        plat_delete_file(lp);
    }
    job_journal_end(j);
}

/* ---- output: one file or volumes, all temporary until publication ---------------------------------------- */

typedef struct VolOut {
    Job *j;
    const wchar_t *final;    /* the final path; volumes add .001, .002 ... */
    uint64_t vol;            /* volume size; 0: one file */
    PlatFile **h;
    int *pair;               /* the job's pair of each volume */
    int n, cap;
    uint64_t pos, size;
} VolOut;

static bool vol_open(VolOut *o, int k) {
    while (o->n <= k) {
        if (o->n == o->cap) {
            int cap = o->cap ? o->cap * 2 : 4;
            PlatFile **h = realloc(o->h, (size_t)cap * sizeof *h);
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
        PlatFile *h = plat_file_open(lp, PLAT_OPEN_READ | PLAT_OPEN_WRITE | PLAT_CREATE_NEW | PLAT_NEW_HIDDEN);
        if (!h) {
            job_stop(o->j, STOP_IO, plat_last_error());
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
        uint32_t want = (uint32_t)(size < room ? size : room), w = 0;
        if (!plat_file_seek(o->h[k], (int64_t)off, PLAT_SEEK_SET, NULL) || !plat_file_write(o->h[k], data, want, &w) ||
            w != want) {
            uint32_t e = plat_last_error();
            job_stop(o->j, e == PLAT_ERR_DISK_FULL || e == PLAT_ERR_HANDLE_DISK_FULL ? STOP_DISK_FULL : STOP_IO, e);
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
    int64_t at = (int64_t)(o->vol ? size - (uint64_t)last * o->vol : size);
    if (!plat_file_seek(o->h[last], at, PLAT_SEEK_SET, NULL) || !plat_file_truncate(o->h[last])) return false;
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
        ok = plat_file_flush(o->h[k]) && ok;
        plat_file_close(o->h[k]);
    }
    free(o->h);
    o->h = NULL;
    return ok;
}

/* ---- format choice and opening ------------------------------------------------------------------------- */

/* The volume callback: one leaf name with no separator or wildcard, checked, in the archive's own folder. */
static bool open_volume(void *u, const wchar_t *leaf, Arc7In *in) {
    Job *j = u;
    if (!leaf || !leaf[0] || (PLAT_ROOT_LEN > 1 && wcspbrk(leaf, L"\\/:*?\"<>|"))) return false;
    wchar_t checked[PLAT_PATH_MAX];
    if (arc_path_check(leaf, checked, PLAT_PATH_MAX, NULL) != ARC_PATH_OK || wcscmp(checked, leaf)) return false;
    wchar_t path[LONGP];
    join(path, LONGP, j->arc_dir, leaf);
    uint32_t err = 0;
    const wchar_t *one[1] = { path };
    FileIn *f = fin_open(one, 1, PLAT_SHARE_READ, &err);
    if (!f) return false;
    fin_as(f, in);
    return true;
}

typedef struct Opened {
    Arc7 *outer;                /* the file's own handler */
    Arc7 *arc;                  /* what to list and extract: outer, or the tar that was inside it */
    int format;                 /* of arc */
    bool single;                /* one compressed stream (gz, bz2, xz) and no tar inside */
    wchar_t single_name[PLAT_PATH_MAX];
    wchar_t scratch[LONGP];     /* the tar taken out of a gz, bz2 or xz; deleted at close */
} Opened;

static void close_opened(Opened *o) {
    if (o->arc && o->arc != o->outer) arc7_close(o->arc);
    if (o->outer) arc7_close(o->outer);
    if (o->scratch[0]) {
        wchar_t lp[LONGP];
        long_path(lp, LONGP, o->scratch);
        plat_delete_file(lp);
    }
    memset(o, 0, sizeof *o);
}

static int fmt(const wchar_t *name) { return arc7_format_by_name(name); }

static bool is_stream_format(int f) {
    const Arc7Format *a = arc7_format(f);
    return a && (!_wcsicmp(a->name, L"gzip") || !_wcsicmp(a->name, L"bzip2") ||
                 !_wcsicmp(a->name, L"xz") || !_wcsicmp(a->name, L"zstd") || !_wcsicmp(a->name, L"lzma") || !_wcsicmp(a->name, L"Z"));
}

/* A disk image: its one item has no name. */
static bool is_image_format(int f) {
    const Arc7Format *a = arc7_format(f);
    return a && (!_wcsicmp(a->name, L"VHD") || !_wcsicmp(a->name, L"VHDX") || !_wcsicmp(a->name, L"VMDK") || !_wcsicmp(a->name, L"VDI"));
}

/* Formats to try for a file name, best first. */
static int formats_for(const wchar_t *name, int *out, int cap) {
    int n = 0;
#define TRY(x) do { int f_ = fmt(x); if (f_ >= 0 && n < cap) out[n++] = f_; } while (0)
    if (ends_ci(name, L".zip") || ends_ci(name, L".jar") || ends_ci(name, L".apk") ||
        ends_ci(name, L".xpi") || ends_ci(name, L".epub") || ends_ci(name, L".whl") || ends_ci(name, L".nupkg"))
        TRY(L"zip");
    else if (ends_ci(name, L".7z")) TRY(L"7z");
    else if (ends_ci(name, L".tar")) TRY(L"tar");
    else if (ends_ci(name, L".tgz") || ends_ci(name, L".gz")) TRY(L"gzip");
    else if (ends_ci(name, L".tbz2") || ends_ci(name, L".bz2")) TRY(L"bzip2");
    else if (ends_ci(name, L".txz") || ends_ci(name, L".xz")) TRY(L"xz");
    else if (ends_ci(name, L".tzst") || ends_ci(name, L".tar.zst") || ends_ci(name, L".zst")) TRY(L"zstd");
    else if (ends_ci(name, L".rar")) { TRY(L"Rar5"); TRY(L"Rar"); }
    else if (ends_ci(name, L".wim") || ends_ci(name, L".swm") || ends_ci(name, L".esd")) TRY(L"wim");
    else if (ends_ci(name, L".cab")) TRY(L"Cab");
    else if (ends_ci(name, L".iso")) TRY(L"Iso");
    else if (ends_ci(name, L".udf")) TRY(L"Udf");
    else if (ends_ci(name, L".dmg")) TRY(L"Dmg");
    else if (ends_ci(name, L".xar")) TRY(L"Xar");
    else if (ends_ci(name, L".cpio")) TRY(L"Cpio");
    else if (ends_ci(name, L".ar") || ends_ci(name, L".deb")) TRY(L"Ar");
    else if (ends_ci(name, L".arj")) TRY(L"Arj");
    else if (ends_ci(name, L".lzh") || ends_ci(name, L".lha")) TRY(L"Lzh");
    else if (ends_ci(name, L".rpm")) TRY(L"Rpm");
    else if (ends_ci(name, L".lzma")) TRY(L"lzma");
    else if (ends_ci(name, L".z")) TRY(L"Z");
    else if (ends_ci(name, L".chm")) TRY(L"Chm");
    else if (ends_ci(name, L".vhd")) TRY(L"VHD");
    else if (ends_ci(name, L".vhdx")) TRY(L"VHDX");
    else if (ends_ci(name, L".vmdk")) TRY(L"VMDK");
    else if (ends_ci(name, L".vdi")) TRY(L"VDI");
    else if (ends_ci(name, L".squashfs")) TRY(L"SquashFS");
    else if (ends_ci(name, L".cramfs")) TRY(L"CramFS");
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
        /* 7z.dll gives the signatures of ZIP in another form: a local header, or the end record of an empty archive */
        else if (got >= 4 && !_wcsicmp(a->name, L"zip") && (!memcmp(head, "PK\3\4", 4) || !memcmp(head, "PK\5\6", 4)))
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
    uint64_t avail = 0;
    wchar_t dir[LONGP];
    swprintf(dir, LONGP, L"%ls", path);
    for (;;) {
        if (plat_disk_space(dir, &avail, NULL, NULL)) return avail;
        wchar_t *cut = wcsrchr(dir, PLAT_SEP);
        if (!cut || cut == dir) return UINT64_MAX;
        *cut = 0;
    }
}

/* A sink into a file handle, for the tar taken out of a gz (counted against the free space). */
typedef struct FileSink { Job *j; PlatFile *h; uint64_t written, check_at; const wchar_t *where; } FileSink;

static bool sink_write(void *u, const void *data, uint32_t size) {
    FileSink *s = u;
    if (job_cancelled(s->j)) return false;
    uint32_t w = 0;
    if (!plat_file_write(s->h, data, size, &w) || w != size) {
        uint32_t e = plat_last_error();
        job_stop(s->j, e == PLAT_ERR_DISK_FULL || e == PLAT_ERR_HANDLE_DISK_FULL ? STOP_DISK_FULL : STOP_IO, e);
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
    wchar_t tmpdir[PLAT_PATH_MAX];
    if (!plat_temp_dir(tmpdir, PLAT_PATH_MAX)) return ARC_IO;
    swprintf(o->scratch, LONGP, L"%lsconq-%08x-inner.tar", tmpdir, j->tag);
    PlatFile *h = plat_file_open(o->scratch, PLAT_OPEN_WRITE | PLAT_CREATE_ALWAYS | PLAT_NEW_TEMPORARY);
    if (!h) { j->res->error = plat_last_error(); o->scratch[0] = 0; return ARC_IO; }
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
    plat_file_close(h);
    if (j->stop == STOP_CANCEL) return ARC_CANCELLED;
    if (j->stop == STOP_DISK_FULL) return ARC_DISK_FULL;
    if (hr != ARC7_OK || in.result != ARC7_RES_OK) return ARC_BROKEN;
    const wchar_t *one[1] = { o->scratch };
    uint32_t err = 0;
    FileIn *f = fin_open(one, 1, PLAT_SHARE_READ, &err);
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
static ArcStatus open_archive(Job *j, const wchar_t *const *paths, int n, const wchar_t *name, uint32_t share,
                              bool volumes, Opened *o) {
    memset(o, 0, sizeof *o);
    uint32_t err = 0;
    FileIn *probe = fin_open(paths, n, share, &err);
    if (!probe) {
        j->res->error = err;
        return err == PLAT_ERR_FILE_NOT_FOUND || err == PLAT_ERR_PATH_NOT_FOUND ? ARC_IO : ARC_IO;
    }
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
        j->gave_pw = false;
        int hr = arc7_open(&in, order[k], &c, &a);
        if (hr == ARC7_OK) { o->outer = o->arc = a; o->format = order[k]; break; }
        if (j->stop == STOP_CANCEL) return ARC_CANCELLED;
        if (j->refused_pw) return ARC_NO_PASSWORD;
        if (j->gave_pw) return ARC_WRONG_PASSWORD;   /* encrypted headers: the password did not open them */
    }
    /* none opened it: damaged when its content starts like an archive, else not an archive at all (a text file
     * named .zip) */
    if (!o->outer) return ns ? ARC_BROKEN : ARC_NOT_ARCHIVE;
    if (is_stream_format(o->format) || is_image_format(o->format)) {
        Arc7Item it;
        arc7_item(o->outer, 0, &it);
        const wchar_t *lf = leaf_of(name);
        if (it.path && it.path[0]) swprintf(o->single_name, PLAT_PATH_MAX, L"%ls", leaf_of(it.path));
        else {
            swprintf(o->single_name, PLAT_PATH_MAX, L"%ls", lf);
            wchar_t *dot = wcsrchr(o->single_name, L'.');
            if (dot) {
                bool short_tar = !_wcsicmp(dot, L".tgz") || !_wcsicmp(dot, L".tbz2") || !_wcsicmp(dot, L".txz") ||
                                 !_wcsicmp(dot, L".tzst");
                if (short_tar) wcscpy_s(dot, PLAT_PATH_MAX - (size_t)(dot - o->single_name), L".tar");
                else *dot = 0;
            }
            if (is_image_format(o->format)) wcscat_s(o->single_name, PLAT_PATH_MAX, L".img");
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
    wchar_t *cut = wcsrchr(j->arc_dir, PLAT_SEP);
    if (cut) *cut = 0;
    wchar_t **vols = NULL;
    int nv = split_volumes(name, &vols);
    if (split) *split = nv > 0;
    ArcStatus st;
    if (nv > 0) {
        wchar_t base[LONGP];
        swprintf(base, LONGP, L"%.*ls", (int)(wcslen(name) - 4), name);   /* x.7z.001 -> x.7z */
        st = open_archive(j, (const wchar_t *const *)vols, nv, base, PLAT_SHARE_READ, false, o);
    } else {
        const wchar_t *one[1] = { name };
        st = open_archive(j, one, 1, name, PLAT_SHARE_READ, true, o);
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
        if (it->attrib & PLAT_ATTR_REPARSE_POINT) return true;
        if ((it->attrib & 0x8000) && (((it->attrib >> 16) & 0170000) == 0120000)) return true;   /* unix mode */
    }
    return it->has_posix && (it->posix_mode & 0170000) == 0120000;
}

/* ---- list and test ------------------------------------------------------------------------------------- */

static void emit_info(Job *j, Opened *o, bool split) {
    if (!j->io->info) return;
    Arc7Info ai;
    arc7_info(o->arc, &ai);
    ArcInfo out;
    memset(&out, 0, sizeof out);
    if (o->outer && o->outer != o->arc) {
        Arc7Info outer_info;
        arc7_info(o->outer, &outer_info);
        swprintf(out.format_name, 32, L"%ls+%ls", outer_info.format_name, ai.format_name);
        out.phy_size = outer_info.phy_size;
        arc7_info_free(&outer_info);
    } else {
        wcsncpy_s(out.format_name, 32, ai.format_name, _TRUNCATE);
        out.phy_size = ai.phy_size;
    }
    wcsncpy_s(out.method, 96, ai.method, _TRUNCATE);
    wchar_t *zip_cmt = NULL;
    if (ai.comment && ai.comment[0]) out.comment = ai.comment;
    else if (j->r->archive && arc_is_zip_ext(j->r->archive) && arc_zip_read_comment(j->r->archive, &zip_cmt, NULL))
        out.comment = zip_cmt;
    out.error_flags = ai.error_flags;
    out.warning_flags = ai.warning_flags;
    out.volumes = ai.volumes;
    out.has_error = ai.has_error;
    out.solid = ai.solid;
    out.encrypted_headers = ai.encrypted_headers || j->have_pw;
    out.is_volume = ai.is_volume;
    out.split = split;
    out.headers_size = ai.headers_size;
    out.offset = ai.offset;
    j->io->info(j->io->user, &out);
    free(zip_cmt);
    arc7_info_free(&ai);
}

static void op_list(Job *j, Opened *o, bool split) {
    emit_info(j, o, split);
    uint32_t n = arc7_count(o->arc);
    for (uint32_t i = 0; i < n && !job_cancelled(j); i++) {
        Arc7Item it;
        if (!arc7_item(o->arc, i, &it)) continue;
        const wchar_t *p = path_of(o, &it);
        wchar_t rel[PLAT_PATH_MAX * 4];
        ArcEntry e;
        memset(&e, 0, sizeof e);
        e.index = i;
        e.path = p;
        e.comment = it.comment;
        e.link_target = it.link_target;
        wcsncpy_s(e.method, 32, it.method, _TRUNCATE);
        e.is_dir = it.is_dir;
        e.encrypted = it.encrypted;
        e.link = is_link(&it);
        e.has_crc = it.has_crc;
        e.crc = it.crc;
        e.has_block = it.has_block;
        e.block = it.block;
        e.size = it.size;
        e.pack_size = it.pack_size;
        e.mtime = it.mtime;
        e.ctime = it.ctime;
        e.atime = it.atime;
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

/* Links in archives. Windows refuses them. Linux makes them, because its archives often have links: after all files, so that no
 * file goes through a link of the archive, and only when the target stays in the target folder (link_target_ok). */
static const bool links_on = PLAT_ROOT_LEN == 1;
#define LINK_MAX_BYTES 4096
typedef struct Link {
    uint32_t index;
    wchar_t *path, *rel, *target;   /* in the archive, on the disk, and what the link says */
    bool hard;                      /* target: another item of the archive */
} Link;

/* The Unix permissions of an item, 0 when the archive has none. */
static uint32_t unix_mode(const Arc7Item *it) {
    uint32_t m = it->has_posix ? it->posix_mode : it->has_attrib && (it->attrib & 0x8000) ? it->attrib >> 16 : 0;
    return m & 0777;
}

/* A small file is unpacked to memory, and a pool of threads makes the files. For an archive of small files almost all of the time
 * goes to the opening, the closing (the virus scanner reads each file then) and the names, not to the unpacking. Only the thread
 * of the job reports items, so the host sees one after the other as before. */
enum { SMALL_MAX = 1 << 20, SMALL_THREADS = 48, SMALL_WAITING = 256, SMALL_BYTES = 64 << 20 };

typedef struct Small {
    struct Small *next;
    uint32_t index;
    wchar_t *path, *trel, *final;   /* as the archive names it; the temporary file below dest; the last name */
    size_t final_len;
    uint8_t *data;
    uint32_t n, cap;
    uint64_t mtime;                 /* 0: none */
    uint32_t attrs, mode;
    bool replace;
    ArcItemState state;             /* the result */
    ArcWhy why;
    uint32_t detail;
} Small;

typedef struct SmallPool {
    Job *j;
    const wchar_t *dest;
    PlatLock lock;
    PlatCond work, room;
    PlatThread *threads[SMALL_THREADS];
    int thread_count;
    Small *first, *last;            /* not begun */
    Small *busy[SMALL_THREADS];
    Small *finished, *finished_last;
    int waiting;                    /* first and busy together */
    uint64_t bytes;
    bool quit;
    wchar_t *root;                  /* where dest really is, with a separator at the end; NULL: not known */
    size_t root_len;
} SmallPool;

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
    PlatFile *h;
    bool replace, keep_both, encrypted;
    uint64_t mtime;
    bool has_mtime, has_attrib;
    uint32_t attrib;
    wchar_t rel[LONGP], temp[LONGP], final[LONGP];
    uint32_t mode;            /* the Unix permissions of the item, 0: none */
    Link *links;              /* made after all files (make_links) */
    int link_n, link_cap;
    bool capture;             /* the data of the item is the target of a link */
    char target[LINK_MAX_BYTES + 1];
    uint32_t target_n;
    SmallPool pool;
    Small *small;             /* the current item, when it goes to memory first */
    bool parent_new;          /* ... and this job made it, so only the files in names can be in it */
    uint64_t *names;          /* a set of hashes of the files that this job gave to the pool */
    uint32_t name_count, name_cap;
    wchar_t parent[LONGP];    /* the folder that make_folders checked last; its files need no new check (small_make has one) */
} Ex;

static bool free_name(const wchar_t *dir, const wchar_t *leaf, wchar_t *out, int cap);
static void set_mode(const wchar_t *path, uint32_t mode);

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

/* ---- the pool of small files ---- */

static void small_free(Small *s) {
    if (!s) return;
    free(s->path);
    free(s->trel);
    free(s->final);
    free(s->data);
    free(s);
}

static void stop_for_error(Job *j, uint32_t e) {
    job_stop(j, e == PLAT_ERR_DISK_FULL || e == PLAT_ERR_HANDLE_DISK_FULL ? STOP_DISK_FULL : STOP_IO, e);
}

/* A new file on Windows: it has its last name from the start, but it is marked to go when it closes until its data is complete. No
 * program can open it before, and when this process ends early, Windows removes it. This needs one open file in place of the four
 * of a temporary name, and the place of the file comes from its handle. False: nothing was made, and s has the reason. */
static bool small_make_new(SmallPool *p, Small *s, const wchar_t *lf, wchar_t *real) {
    PlatFile *h = plat_file_open(lf, PLAT_OPEN_WRITE | PLAT_OPEN_DELETE | PLAT_CREATE_NEW);
    if (!h) { s->detail = plat_last_error(); return false; }
    uint32_t w = 0;
    bool ok = plat_file_delete_on_close(h, true);
    if (!ok) {
        s->detail = plat_last_error();
    } else if (!plat_file_opened_path(h, real, LONGP) || plat_path_ncmp(real, p->root, p->root_len)) {
        ok = false;                         /* a folder changed after the check */
        s->state = ARC_ITEM_REFUSED;
        s->why = ARC_WHY_OUTSIDE;
        s->detail = 0;
    } else if (s->n && (!plat_file_write(h, s->data, s->n, &w) || w != s->n)) {
        ok = false;
        s->detail = plat_last_error();
        stop_for_error(p->j, s->detail);
    } else {
        if (s->mtime) plat_file_set_times(h, 0, 0, s->mtime);   /* 0 keeps a time */
        if (s->attrs && s->attrs != PLAT_ATTR_ARCHIVE) plat_file_set_attrs(h, s->attrs);   /* a new file has "archive" */
        ok = plat_file_delete_on_close(h, false);
        if (!ok) s->detail = plat_last_error();
    }
    plat_file_close(h);
    if (ok) {
        s->state = ARC_ITEM_DONE;
        s->why = ARC_WHY_NONE;
        s->detail = 0;
    }
    return ok;
}

/* Makes the file under its temporary name, checks that it is inside dest, and gives it its name through the same handle. */
static void small_make(SmallPool *p, Small *s) {
    wchar_t *temp = malloc(LONGP * sizeof *temp), *lt = malloc(LONGP * sizeof *lt), *lf = malloc(LONGP * sizeof *lf);
    s->state = ARC_ITEM_FAILED;
    s->why = ARC_WHY_WIN32;
    s->detail = PLAT_ERR_NOT_ENOUGH_MEMORY;
    if (temp && lt && lf) {
        join(temp, LONGP, p->dest, s->trel);
        long_path(lt, LONGP, temp);
        long_path(lf, LONGP, s->final);
        if (p->root && !s->replace) {
            small_make_new(p, s, lf, temp);
            goto end;
        }
        PlatFile *h = plat_file_open(lt, PLAT_OPEN_WRITE | PLAT_OPEN_DELETE | PLAT_CREATE_NEW | PLAT_NEW_HIDDEN);
        uint32_t w = 0;
        bool ok = false;
        if (!h) {
            s->detail = plat_last_error();
        } else if (!arc_path_inside(p->dest, s->trel)) {   /* a folder changed after the check */
            s->state = ARC_ITEM_REFUSED;
            s->why = ARC_WHY_OUTSIDE;
            s->detail = 0;
        } else if (s->n && (!plat_file_write(h, s->data, s->n, &w) || w != s->n)) {
            s->detail = plat_last_error();
            stop_for_error(p->j, s->detail);
        } else {
            if (s->mtime) plat_file_set_times(h, 0, 0, s->mtime);   /* 0 keeps a time */
            if (s->replace) plat_set_attrs(lf, PLAT_ATTR_NORMAL);
            plat_file_set_attrs(h, s->attrs ? s->attrs : PLAT_ATTR_NORMAL);
            if (s->mode) set_mode(lt, s->mode);
            ok = plat_file_rename(h, lf, s->replace);
            if (!ok) s->detail = plat_last_error();
        }
        if (h) plat_file_close(h);
        if (ok) {
            s->state = ARC_ITEM_DONE;
            s->why = ARC_WHY_NONE;
            s->detail = 0;
        } else if (h) {
            plat_set_attrs(lt, PLAT_ATTR_NORMAL);
            plat_delete_file(lt);
        }
    }
end:
    free(temp);
    free(lt);
    free(lf);
}

typedef struct SmallArg { SmallPool *p; int slot; } SmallArg;

static unsigned small_thread(void *arg) {
    SmallArg a = *(SmallArg *)arg;
    free(arg);
    SmallPool *p = a.p;
    plat_lock(&p->lock);
    for (;;) {
        Small *s = p->first;
        if (!s) {
            if (p->quit) break;
            plat_cond_wait(&p->work, &p->lock, 1000);
            continue;
        }
        p->first = s->next;
        if (!p->first) p->last = NULL;
        s->next = NULL;
        p->busy[a.slot] = s;
        plat_unlock(&p->lock);
        bool dropped = p->j->stop != 0;     /* a job that stopped makes no more files, and reports nothing for them */
        if (!dropped) small_make(p, s);
        plat_lock(&p->lock);
        p->busy[a.slot] = NULL;
        p->waiting--;
        p->bytes -= s->n;
        if (dropped) {
            small_free(s);
        } else {
            if (p->finished_last) p->finished_last->next = s;
            else p->finished = s;
            p->finished_last = s;
        }
        plat_cond_wake_all(&p->room);
    }
    plat_unlock(&p->lock);
    return 0;
}

/* Reports the files that are ready. wait: first waits until no file is open. */
static void small_report(Ex *x, bool wait) {
    SmallPool *p = &x->pool;
    if (!p->thread_count) return;
    plat_lock(&p->lock);
    while (wait && p->waiting) plat_cond_wait(&p->room, &p->lock, 1000);
    Small *s = p->finished;
    p->finished = p->finished_last = NULL;
    plat_unlock(&p->lock);
    while (s) {
        Small *next = s->next;
        report(x->j, s->index, s->path, s->state, s->why, s->detail);
        if (s->state == ARC_ITEM_DONE && x->j->io->after_item) x->j->io->after_item(x->j->io->user, s->index);
        small_free(s);
        s = next;
    }
}

/* Waits when a file that is not ready yet has this path, so the next look at the disk is correct. */
static void small_settle(Ex *x, const wchar_t *path) {
    SmallPool *p = &x->pool;
    if (!p->thread_count) return;
    size_t n = wcslen(path);
    bool same = false;
    plat_lock(&p->lock);
    for (const Small *s = p->first; s && !same; s = s->next) same = s->final_len == n && !plat_path_ncmp(s->final, path, n);
    for (int i = 0; i < p->thread_count && !same; i++)
        same = p->busy[i] && p->busy[i]->final_len == n && !plat_path_ncmp(p->busy[i]->final, path, n);
    plat_unlock(&p->lock);
    if (same) small_report(x, true);
}

/* Adds the path to the set. False when it was there, or can have been. */
static bool new_name(Ex *x, const wchar_t *path) {
    uint64_t h = 14695981039346656037ull;
    for (const wchar_t *p = path; *p; p++) h = (h ^ (uint64_t)towlower(*p)) * 1099511628211ull;
    if (!h) h = 1;
    if ((x->name_count + 1) * 2 > x->name_cap) {
        uint32_t cap = x->name_cap ? x->name_cap * 2 : 1024;
        uint64_t *v = calloc(cap, sizeof *v);
        if (!v) return false;
        for (uint32_t i = 0; i < x->name_cap; i++) {
            if (!x->names[i]) continue;
            uint32_t k = (uint32_t)(x->names[i] & (cap - 1));
            while (v[k]) k = (k + 1) & (cap - 1);
            v[k] = x->names[i];
        }
        free(x->names);
        x->names = v;
        x->name_cap = cap;
    }
    uint32_t k = (uint32_t)(h & (x->name_cap - 1));
    while (x->names[k] && x->names[k] != h) k = (k + 1) & (x->name_cap - 1);
    if (x->names[k]) return false;
    x->names[k] = h;
    x->name_count++;
    return true;
}

static void small_give(Ex *x, Small *s) {
    SmallPool *p = &x->pool;
    plat_lock(&p->lock);
    while (p->waiting >= SMALL_WAITING || (p->waiting && p->bytes + s->n > SMALL_BYTES)) plat_cond_wait(&p->room, &p->lock, 1000);
    if (p->last) p->last->next = s;
    else p->first = s;
    p->last = s;
    p->waiting++;
    p->bytes += s->n;
    int threads = p->thread_count, waiting = p->waiting;
    plat_unlock(&p->lock);
    plat_cond_wake(&p->work);
    if (waiting > threads && threads < SMALL_THREADS) {      /* one more thread each time that all have work */
        SmallArg *a = malloc(sizeof *a);
        if (a) {
            *a = (SmallArg){ p, threads };
            p->threads[threads] = plat_thread_start(small_thread, a);
            if (p->threads[threads]) p->thread_count++;
            else free(a);
        }
    }
    small_report(x, x->j->io->after_item != NULL);
}

static void small_begin(Ex *x) {
    SmallPool *p = &x->pool;
    p->j = x->j;
    p->dest = x->dest;
    plat_lock_init(&p->lock);
    plat_cond_init(&p->work);
    plat_cond_init(&p->room);
    if (!links_on) {                        /* other systems don't remove a file of a process that ended */
        wchar_t *real = malloc((LONGP + 1) * sizeof *real), ld[LONGP];
        long_path(ld, LONGP, x->dest);
        PlatFile *d = real ? plat_file_open(ld, PLAT_OPEN_ATTRS | PLAT_SHARE_ALL | PLAT_OPEN_DIR) : NULL;
        if (d && plat_file_opened_path(d, real, LONGP) && real[0]) {
            size_t n = wcslen(real);
            if (real[n - 1] != PLAT_SEP) { real[n++] = PLAT_SEP; real[n] = 0; }
            p->root = real;
            p->root_len = n;
            real = NULL;
        }
        if (d) plat_file_close(d);
        free(real);
    }
    SmallArg *a = malloc(sizeof *a);
    if (!a) return;                         /* without a thread, all files go the way of the large ones */
    *a = (SmallArg){ p, 0 };
    p->threads[0] = plat_thread_start(small_thread, a);
    if (p->threads[0]) p->thread_count = 1;
    else free(a);
}

static void small_end(Ex *x) {
    SmallPool *p = &x->pool;
    small_report(x, true);
    plat_lock(&p->lock);
    p->quit = true;
    plat_unlock(&p->lock);
    plat_cond_wake_all(&p->work);
    for (int i = 0; i < p->thread_count; i++) { plat_thread_join(p->threads[i], PLAT_FOREVER); plat_thread_free(p->threads[i]); }
    p->thread_count = 0;
    free(p->root);
    p->root = NULL;
    free(x->names);
    x->names = NULL;
    small_free(x->small);
    x->small = NULL;
}

/* The file is larger than the archive said: from here it goes to the disk as a large one. */
static bool small_to_disk(Ex *x) {
    Small *s = x->small;
    wchar_t lt[LONGP];
    long_path(lt, LONGP, x->temp);
    x->small = NULL;
    x->h = plat_file_open(lt, PLAT_OPEN_WRITE | PLAT_CREATE_NEW | PLAT_NEW_HIDDEN);
    uint32_t w = 0;
    bool ok = x->h && arc_path_inside(x->dest, s->trel) && (!s->n || (plat_file_write(x->h, s->data, s->n, &w) && w == s->n));
    if (!ok) stop_for_error(x->j, plat_last_error());
    small_free(s);
    return ok;
}

static bool ex_write(void *u, const void *data, uint32_t size) {
    Ex *x = u;
    Job *j = x->j;
    if (job_cancelled(j)) return false;
    if (x->limit && x->used + size > x->limit) { job_stop(j, STOP_LIMIT, 0); return false; }
    uint32_t w = 0;
    Small *s = x->small;
    if (s && size > SMALL_MAX - s->n) {
        if (!small_to_disk(x)) return false;
        s = NULL;
    }
    if (s) {
        if (size > s->cap - s->n) {
            uint32_t cap = s->n + size > s->cap * 2 ? s->n + size : s->cap * 2;
            uint8_t *d = realloc(s->data, cap);
            if (!d) { job_stop(j, STOP_IO, PLAT_ERR_NOT_ENOUGH_MEMORY); return false; }
            s->data = d;
            s->cap = cap;
        }
        memcpy(s->data + s->n, data, size);
        s->n += w = size;
    } else if (!plat_file_write(x->h, data, size, &w) || w != size) {
        stop_for_error(j, plat_last_error());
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
    size_t n = wcslen(rel), above = whole ? n : 0;
    bool made = false;
    if (!whole) {
        const wchar_t *cut = wcsrchr(rel, PLAT_SEP);
        above = cut ? (size_t)(cut - rel) : 0;
        if (!above || (wcslen(x->parent) == above && !wcsncmp(x->parent, rel, above))) return true;
    }
    for (size_t i = 0; i <= n; i++) {
        if (rel[i] != PLAT_SEP && rel[i] != 0) continue;
        if (rel[i] == 0 && !whole) break;
        swprintf(part, LONGP, L"%.*ls", (int)i, rel);
        wchar_t path[LONGP], lp[LONGP];
        join(path, LONGP, x->dest, part);
        long_path(lp, LONGP, path);
        small_settle(x, path);
        uint32_t a = plat_attrs(lp);
        made = false;
        if (a == PLAT_ATTR_INVALID) {
            made = plat_make_dir(lp);
            if (!made && plat_last_error() != PLAT_ERR_ALREADY_EXISTS) {
                *why = ARC_WHY_WIN32;
                *detail = plat_last_error();
                return false;
            }
        } else if (!(a & PLAT_ATTR_DIRECTORY)) {
            *why = ARC_WHY_NOT_A_FOLDER;
            *detail = 0;
            return false;
        }
        if (!arc_path_inside(x->dest, part)) { *why = ARC_WHY_OUTSIDE; *detail = 0; return false; }
    }
    if (above) { wmemcpy(x->parent, rel, above); x->parent[above] = 0; x->parent_new = made; }
    return true;
}

static bool add_link(Ex *x, uint32_t index, const wchar_t *path, const wchar_t *target, bool hard) {
    if (x->link_n == x->link_cap) {
        int cap = x->link_cap ? x->link_cap * 2 : 16;
        Link *v = realloc(x->links, (size_t)cap * sizeof *v);
        if (!v) return false;
        x->links = v;
        x->link_cap = cap;
    }
    Link *l = &x->links[x->link_n];
    *l = (Link){ index, wdup(path), wdup(x->rel), wdup(target), hard };
    x->link_n++;                              /* free_links takes a part that is there */
    return l->path && l->rel && l->target;
}

static void free_links(Ex *x) {
    for (int i = 0; i < x->link_n; i++) { free(x->links[i].path); free(x->links[i].rel); free(x->links[i].target); }
    free(x->links);
}

static bool target_write(void *u, const void *data, uint32_t size) {
    Ex *x = u;
    if (size > LINK_MAX_BYTES - x->target_n) return false;
    memcpy(x->target + x->target_n, data, size);
    x->target_n += size;
    return true;
}

/* The permissions of the archive, without the ones that a new file does not get here (umask). */
static void set_mode(const wchar_t *path, uint32_t mode) {
    PlatPerms now;
    if (!plat_perms_get(path, &now)) return;
    uint32_t may = now.mode | (now.mode & 0444) >> 2 | 0700;
    plat_perms_set(path, (mode & may) | 0400, 0777, false);
}

/* The link rel can have the target: it is relative, its ".." parts are all at the start, and there are not more of them than
 * folders above the link. As each link of the archive has this form, no chain of them goes outside. */
static bool link_target_ok(const wchar_t *rel, const wchar_t *target) {
    int up = 0, depth = 0;
    bool name = false;
    if (!target[0] || target[0] == L'/') return false;
    for (const wchar_t *p = rel; *p; p++) depth += *p == PLAT_SEP;
    for (const wchar_t *p = target; *p; ) {
        size_t n = wcscspn(p, L"/");
        if (n == 2 && p[0] == L'.' && p[1] == L'.') { if (name) return false; up++; }
        else if (n && !(n == 1 && p[0] == L'.')) name = true;
        p += n + (p[n] != 0);
    }
    return up <= depth;
}

/* No folder above rel is a link. */
static bool plain_parents(Ex *x, const wchar_t *rel) {
    wchar_t part[LONGP], path[LONGP];
    for (size_t i = 0; rel[i]; i++) {
        if (rel[i] != PLAT_SEP) continue;
        swprintf(part, LONGP, L"%.*ls", (int)i, rel);
        join(path, LONGP, x->dest, part);
        PlatStat st;
        if (!plat_stat(path, &st) || (st.attrs & PLAT_ATTR_REPARSE_POINT) || !(st.attrs & PLAT_ATTR_DIRECTORY)) return false;
    }
    return true;
}

static void make_link(Ex *x, const Link *l) {
    Job *j = x->j;
    ArcWhy why = ARC_WHY_OUTSIDE;
    uint32_t detail = 0;
    wchar_t from[LONGP], full[LONGP];
    if (l->hard) {   /* the other item: checked as a path of the archive, and a plain file on the disk */
        wchar_t rel[LONGP];
        PlatStat st;
        const wchar_t *r = rel;
        bool ok = arc_path_check(l->target, rel, LONGP, NULL) == ARC_PATH_OK;
        if (ok && x->base_len) {
            ok = wcslen(rel) > x->base_len && rel[x->base_len] == PLAT_SEP && !plat_path_ncmp(rel, x->base, x->base_len);
            r = rel + x->base_len + 1;
        }
        if (ok) join(from, LONGP, x->dest, r);
        if (!ok || !plain_parents(x, r) || !arc_path_inside(x->dest, r) || !plat_stat(from, &st) ||
            (st.attrs & (PLAT_ATTR_REPARSE_POINT | PLAT_ATTR_DIRECTORY))) {
            report(j, l->index, l->path, ARC_ITEM_REFUSED, ARC_WHY_OUTSIDE, 0);
            return;
        }
    } else if (!link_target_ok(l->rel, l->target)) {
        report(j, l->index, l->path, ARC_ITEM_REFUSED, ARC_WHY_OUTSIDE, 0);
        return;
    }
    if (!make_folders(x, l->rel, false, &why, &detail) || !plain_parents(x, l->rel)) {
        report(j, l->index, l->path, why == ARC_WHY_WIN32 ? ARC_ITEM_FAILED : ARC_ITEM_REFUSED, why == ARC_WHY_WIN32 || why == ARC_WHY_NOT_A_FOLDER ? why : ARC_WHY_OUTSIDE, detail);
        return;
    }
    join(full, LONGP, x->dest, l->rel);
    PlatStat old;
    bool replace = false;
    if (plat_stat(full, &old)) {
        ArcRule rule = x->rule;
        bool for_all = false, folder = (old.attrs & PLAT_ATTR_DIRECTORY) && !(old.attrs & PLAT_ATTR_REPARSE_POINT);
        if (rule == ARC_RULE_ASK && !folder)
            rule = j->io->conflict ? j->io->conflict(j->io->user, l->rel, 0, 0, old.size, old.written, &for_all) : ARC_RULE_SKIP;
        if (rule == ARC_RULE_ASK && !folder) { job_stop(j, STOP_CANCEL, 0); return; }
        if (for_all) x->rule = rule;
        if (rule == ARC_RULE_KEEP_BOTH) {
            wchar_t dir[LONGP], name[PLAT_PATH_MAX];
            swprintf(dir, LONGP, L"%ls", full);
            wchar_t *cut = wcsrchr(dir, PLAT_SEP);
            if (cut) *cut = 0;
            if (free_name(dir, leaf_of(full), name, PLAT_PATH_MAX)) join(full, LONGP, dir, name);
        } else if (folder || rule != ARC_RULE_REPLACE) {
            if (folder) report(j, l->index, l->path, ARC_ITEM_FAILED, ARC_WHY_WIN32, PLAT_ERR_ALREADY_EXISTS);
            else report(j, l->index, l->path, ARC_ITEM_SKIPPED, ARC_WHY_NONE, 0);
            return;
        } else replace = true;
    }
    wchar_t temp[LONGP];
    swprintf(temp, LONGP, L"%ls.conq-%08x-%u.part", full, j->tag, l->index);
    uint32_t e = l->hard ? plat_link_hard(temp, from) : plat_link_create(temp, l->target);
    if (!e && !plat_move(temp, full, replace ? PLAT_MOVE_REPLACE : 0)) { e = plat_last_error(); plat_delete_file(temp); }
    if (e) report(j, l->index, l->path, ARC_ITEM_FAILED, ARC_WHY_WIN32, e);
    else report(j, l->index, l->path, ARC_ITEM_DONE, ARC_WHY_NONE, 0);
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
    else if (!links_on && is_link(&it)) why = ARC_WHY_LINK;
    else ok = true;
    if (!ok) {
        /* "." is the root folder of a tar made with "tar -c .": there is nothing to make, and nothing is lost. */
        if (!(pc == ARC_PATH_EMPTY && it.is_dir && p[0])) report(j, index, p, ARC_ITEM_REFUSED, why, detail);
        arc7_item_free(&it);
        return false;
    }
    if (x->base_len) {   /* written without the base folder's part */
        size_t n = wcslen(x->rel);
        bool in = n > x->base_len && x->rel[x->base_len] == PLAT_SEP && !plat_path_ncmp(x->rel, x->base, x->base_len);
        if (!in) {   /* the base folder itself, or an item outside it */
            bool self = n == x->base_len && !plat_path_ncmp(x->rel, x->base, n);
            report(j, index, p, self ? ARC_ITEM_DONE : ARC_ITEM_SKIPPED, ARC_WHY_NONE, 0);
            arc7_item_free(&it);
            return false;
        }
        memmove(x->rel, x->rel + x->base_len + 1, (n - x->base_len) * sizeof(wchar_t));
    }
    if ((j->r->include_mask && j->r->include_mask[0]) || (j->r->exclude_mask && j->r->exclude_mask[0])) {
        if (!it.is_dir && !arc_filter_allows(j->r->include_mask, j->r->exclude_mask, x->rel)) {
            report(j, index, p, ARC_ITEM_SKIPPED, ARC_WHY_NONE, 0);
            arc7_item_free(&it);
            return false;
        }
    }
    if (j->r->path_mode == ARC_PATH_FLATTEN) {
        if (it.is_dir) {   /* not made on purpose, so not a skip: a skip tells the caller to keep the archive */
            arc7_item_free(&it);
            return false;
        }
        const wchar_t *lf = leaf_of(x->rel);
        if (lf != x->rel) memmove(x->rel, lf, (wcslen(lf) + 1) * sizeof(wchar_t));
    }
    if (links_on && is_link(&it)) {
        bool data = false;
        if (it.link_target && it.link_target[0]) {
            if (!add_link(x, index, p, it.link_target, it.hard_link)) job_stop(j, STOP_IO, PLAT_ERR_NOT_ENOUGH_MEMORY);
        } else {   /* ZIP and 7z: the target is the data of the item */
            x->active = x->capture = data = true;
            x->index = index;
            x->encrypted = it.encrypted;
            x->target_n = 0;
            out->user = x;
            out->write = target_write;
        }
        arc7_item_free(&it);
        return data;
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
    PlatStat old = { 0 };
    wchar_t lf[LONGP];
    long_path(lf, LONGP, x->final);
    /* A new file in a folder that this job made: nothing else can have its name, and the pool never replaces a file by accident. */
    const wchar_t *cut = wcsrchr(x->rel, PLAT_SEP);
    size_t above = cut ? (size_t)(cut - x->rel) : 0;
    bool fresh = new_name(x, x->final) && above && x->parent_new && wcslen(x->parent) == above && !wcsncmp(x->parent, x->rel, above);
    if (!fresh) small_settle(x, x->final);
    bool exists_now = !fresh && plat_stat(lf, &old);
    if (!exists_now && x->rule == ARC_RULE_FRESHEN) {
        report(j, index, p, ARC_ITEM_SKIPPED, ARC_WHY_NONE, 0);
        arc7_item_free(&it);
        return false;
    }
    if (exists_now) {
        if (old.attrs & PLAT_ATTR_DIRECTORY) {
            report(j, index, p, ARC_ITEM_FAILED, ARC_WHY_WIN32, PLAT_ERR_ALREADY_EXISTS);
            arc7_item_free(&it);
            return false;
        }
        ArcRule rule = x->rule;
        if (rule == ARC_RULE_OLDER || rule == ARC_RULE_FRESHEN) {
            /* Replace only when the archive entry is strictly newer than the existing file on disk. */
            rule = (it.has_mtime && it.mtime > old.written) ? ARC_RULE_REPLACE : ARC_RULE_SKIP;
        }
        if (rule == ARC_RULE_ASK) {
            bool for_all = false;
            uint64_t osz = old.size;
            uint64_t omt = old.written;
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
        if (x->keep_both) small_report(x, true);   /* the search for a free name must see all files */
    }
    /* the temporary file, in the final folder */
    wchar_t trel[LONGP], lt[LONGP];
    swprintf(trel, LONGP, L"%ls.conq-%08x-%u.part", x->rel, j->tag, index);
    join(x->temp, LONGP, x->dest, trel);
    long_path(lt, LONGP, x->temp);
    if (x->pool.thread_count && it.size <= SMALL_MAX && !x->keep_both && !j->r->keep_broken) {
        Small *s = x->small = calloc(1, sizeof *s);
        if (s) {
            s->index = index;
            s->path = wdup(p);
            s->trel = wdup(trel);
            s->final = wdup(x->final);
            s->final_len = wcslen(x->final);
            s->cap = it.size ? (uint32_t)it.size : 1;
            s->data = malloc(s->cap);
            s->replace = x->replace;
        }
        if (!s || !s->path || !s->trel || !s->final || !s->data) {
            small_free(s);
            x->small = NULL;
            job_stop(j, STOP_IO, PLAT_ERR_NOT_ENOUGH_MEMORY);
            arc7_item_free(&it);
            return false;
        }
    }
    if (!x->small) x->h = plat_file_open(lt, PLAT_OPEN_WRITE | PLAT_CREATE_NEW | PLAT_NEW_HIDDEN);
    if (!x->small && !x->h) {
        report(j, index, p, ARC_ITEM_FAILED, ARC_WHY_WIN32, plat_last_error());
        arc7_item_free(&it);
        return false;
    }
    if (x->h && !arc_path_inside(x->dest, trel)) {   /* a folder changed after the check */
        plat_file_close(x->h);
        x->h = NULL;
        plat_delete_file(lt);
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
    x->mode = unix_mode(&it);
    arc7_item_free(&it);
    out->user = x;
    out->write = ex_write;
    return true;
}

/* Keep both: the final name becomes one that is free now. */
static void free_final(Ex *x) {
    wchar_t dir[LONGP], name[PLAT_PATH_MAX];
    swprintf(dir, LONGP, L"%ls", x->final);
    wchar_t *cut = wcsrchr(dir, PLAT_SEP);
    if (cut) *cut = 0;
    if (free_name(dir, leaf_of(x->final), name, PLAT_PATH_MAX)) join(x->final, LONGP, dir, name);
    new_name(x, x->final);   /* an item of the archive can have this name too */
}

static void ex_end(void *u, uint32_t index, int result) {
    Job *j = u;
    Ex *x = j->ctx;
    if (!x->active || index != x->index) return;
    x->active = false;
    Arc7Item it;
    arc7_item(x->o->arc, index, &it);
    const wchar_t *p = path_of(x->o, &it);
    if (x->capture) {
        x->capture = false;
        wchar_t target[LINK_MAX_BYTES + 1];
        x->target[x->target_n] = 0;
        if (result == ARC7_RES_WRONG_PASSWORD || (x->encrypted && j->have_pw && (result == ARC7_RES_DATA_ERROR || result == ARC7_RES_CRC_ERROR)))
            job_stop(j, STOP_WRONG_PW, 0);
        if (result != ARC7_RES_OK) report(j, index, p, ARC_ITEM_FAILED, ARC_WHY_DATA, (uint32_t)result);
        else if (x->target_n > LINK_MAX_BYTES - 1 || !w_from_u8(target, LINK_MAX_BYTES + 1, x->target, -1) || !target[0])
            report(j, index, p, ARC_ITEM_REFUSED, ARC_WHY_OUTSIDE, 0);
        else if (!add_link(x, index, p, target, false)) job_stop(j, STOP_IO, PLAT_ERR_NOT_ENOUGH_MEMORY);
        arc7_item_free(&it);
        return;
    }
    /* the attributes of the archive that a file gets */
    uint32_t attrs = !x->has_attrib ? 0 : x->attrib &
        ((links_on && x->mode ? 0 : PLAT_ATTR_READONLY) | PLAT_ATTR_HIDDEN | PLAT_ATTR_SYSTEM | PLAT_ATTR_ARCHIVE);
    if (x->small && result == ARC7_RES_OK && !j->stop) {
        Small *s = x->small;
        x->small = NULL;
        s->mtime = x->has_mtime ? x->mtime : 0;
        s->attrs = attrs;
        s->mode = links_on ? x->mode : 0;
        arc7_item_free(&it);
        small_give(x, s);
        return;
    }
    wchar_t lt[LONGP], lf[LONGP];
    long_path(lt, LONGP, x->temp);
    bool on_disk = x->h != NULL;
    small_free(x->small);
    x->small = NULL;
    if (x->has_mtime && result == ARC7_RES_OK) plat_file_set_times(x->h, 0, 0, x->mtime);   /* 0 keeps a time */
    plat_file_close(x->h);
    x->h = NULL;
    if (result != ARC7_RES_OK || j->stop) {
        bool wrong = result == ARC7_RES_WRONG_PASSWORD ||
                     (x->encrypted && j->have_pw && (result == ARC7_RES_DATA_ERROR || result == ARC7_RES_CRC_ERROR));
        /* the output of a wrong password is no damaged file: it never takes the place of a good one */
        bool keep = j->r->keep_broken && !j->stop && !wrong &&
                    (result == ARC7_RES_DATA_ERROR || result == ARC7_RES_CRC_ERROR || result == ARC7_RES_UNEXPECTED_END);
        if (keep) {
            if (x->keep_both) free_final(x);
            long_path(lf, LONGP, x->final);
            if (x->replace) plat_set_attrs(lf, PLAT_ATTR_NORMAL);
            plat_set_attrs(lt, PLAT_ATTR_NORMAL);
            keep = plat_move(lt, lf, x->replace ? PLAT_MOVE_REPLACE : 0);
        }
        if (!keep && on_disk) plat_delete_file(lt);
        if (wrong) job_stop(j, STOP_WRONG_PW, 0);
        if (result != ARC7_RES_OK) report(j, index, p, ARC_ITEM_FAILED, ARC_WHY_DATA, (uint32_t)result);
        arc7_item_free(&it);
        return;
    }
    if (x->keep_both) free_final(x);
    long_path(lf, LONGP, x->final);
    if (x->replace) plat_set_attrs(lf, PLAT_ATTR_NORMAL);
    uint32_t flags = x->replace ? PLAT_MOVE_REPLACE : 0;   /* no write-through: the data of the file has none either */
    plat_set_attrs(lt, PLAT_ATTR_NORMAL);
    if (links_on && x->mode) set_mode(lt, x->mode);
    if (!plat_move(lt, lf, flags)) {
        uint32_t e = plat_last_error();
        plat_delete_file(lt);
        report(j, index, p, ARC_ITEM_FAILED, ARC_WHY_WIN32, e);
    } else {
        if (attrs) plat_set_attrs(lf, attrs);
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
    uint32_t a;
    if (!r->dest || !exists(r->dest, &a) || !(a & PLAT_ATTR_DIRECTORY)) {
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
    x->h = NULL;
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
    small_begin(x);
    int hr = arc7_extract(o->arc, idx, idx ? r->index_count : 0, false, &cb);
    small_end(x);
    if (x->active && !x->capture && x->h) {   /* stopped inside an item */
        plat_file_close(x->h);
        wchar_t lt[LONGP];
        long_path(lt, LONGP, x->temp);
        plat_delete_file(lt);
    }
    for (int i = 0; i < x->link_n && !j->stop && !job_cancelled(j); i++) make_link(x, &x->links[i]);
    free_links(x);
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
    uint64_t size, mtime, ctime, atime;   /* ctime and atime: 0 when they are not saved */
    uint32_t attrib;
    wchar_t *link;     /* a symbolic link: its target (Linux), else NULL */
    wchar_t *key;      /* an old item: the path as the view shows it, when it is not path ("./a" shows as "a") */
} NewItem;

#define ITEM_KEY(it) ((it)->key ? (it)->key : (it)->path)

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
    for (int i = 0; i < l->n; i++) { free(l->v[i].path); free(l->v[i].disk); free(l->v[i].link); free(l->v[i].key); }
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
    PlatStat d;
    if (!plat_stat(lp, &d)) { j->res->error = plat_last_error(); return ARC_IO; }
    wchar_t target[LINK_MAX_BYTES];
    bool link = (d.attrs & PLAT_ATTR_REPARSE_POINT) != 0;
    PlatSeedId seed;
    if (link && plat_seed_read(lp, &seed)) {                 /* a seed on Linux: the archive gets its bytes */
        link = false;
        d.attrs &= ~(uint32_t)(PLAT_ATTR_REPARSE_POINT | PLAT_ATTR_DIRECTORY);
        d.size = seed.size;
        d.written = seed.written;
    }
    if (link && (!links_on || !plat_shell_link_target(lp, target, LINK_MAX_BYTES))) {
        report(j, (uint32_t)l->n, name, ARC_ITEM_REFUSED, ARC_WHY_LINK, 0);
        return ARC_OK;
    }
    if (link) d.attrs &= ~(uint32_t)PLAT_ATTR_DIRECTORY;     /* the link itself, not the folder that it shows */
    bool is_dir = (d.attrs & PLAT_ATTR_DIRECTORY) != 0;
    if (!is_dir && ((j->r->include_mask && j->r->include_mask[0]) || (j->r->exclude_mask && j->r->exclude_mask[0]))) {
        if (!arc_filter_allows(j->r->include_mask, j->r->exclude_mask, name)) { j->res->skipped++; return ARC_OK; }
    }
    if (is_dir && j->r->exclude_mask && j->r->exclude_mask[0] && arc_mask_match(j->r->exclude_mask, name, false)) {
        j->res->skipped++;   /* the caller keeps the sources when something is left out */
        return ARC_OK;
    }
    if (is_dir && j->r->path_mode == ARC_PATH_FLATTEN) {
        /* Skip directory entry itself; walk its files directly into archive root. */
    } else {
        NewItem *it = list_add(l);
        if (!it) return ARC_IO;
        it->path = wdup(j->r->path_mode == ARC_PATH_FLATTEN ? leaf_of(name) : name);
        it->disk = wdup(disk);
        it->props = true;
        it->is_dir = is_dir;
        it->size = is_dir ? 0 : d.size;
        it->mtime = d.written;
        it->ctime = j->r->keep_ctime ? d.created : 0;
        it->atime = j->r->keep_atime ? d.accessed : 0;
        it->attrib = d.attrs & (PLAT_ATTR_READONLY | PLAT_ATTR_HIDDEN | PLAT_ATTR_SYSTEM | PLAT_ATTR_ARCHIVE |
                                PLAT_ATTR_DIRECTORY);
        PlatPerms pm;
        if (link) {
            char u8[LINK_MAX_BYTES * 3];
            it->link = wdup(target);
            if (!it->link || !u8_from_w(u8, sizeof u8, target, -1)) return ARC_IO;
            it->size = strlen(u8);
            it->attrib = 0x8000 | 0120777u << 16;
        } else if (links_on && plat_perms_get(lp, &pm)) {
            it->attrib |= 0x8000 | ((is_dir ? 0040000u : 0100000u) | pm.mode) << 16;
        }
        if (!it->path || !it->disk) return ARC_IO;
        if (!is_dir) return ARC_OK;
    }
    join(pattern, LONGP, lp, L"*");
    PlatDir *f = plat_dir_open(pattern, PLAT_DIR_PATTERN | PLAT_DIR_LARGE_FETCH);
    if (!f) {
        uint32_t e = plat_last_error();
        if (e == PLAT_ERR_FILE_NOT_FOUND) return ARC_OK;
        j->res->error = e;
        return ARC_IO;
    }
    ArcStatus st = ARC_OK;
    PlatDirEntry fd;
    while (st == ARC_OK && plat_dir_next(f, &fd)) {
        if (!wcscmp(fd.name, L".") || !wcscmp(fd.name, L"..")) continue;
        wchar_t *cd = malloc(LONGP * sizeof *cd), *cn = malloc(LONGP * sizeof *cn);
        if (!cd || !cn) st = ARC_IO;
        else {
            join(cd, LONGP, disk, fd.name);
            join(cn, LONGP, name, fd.name);
            st = walk(j, l, cd, cn);
        }
        free(cd);
        free(cn);
    }
    plat_dir_close(f);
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
    out->ctime = it->ctime;
    out->atime = it->atime;
    out->attrib = it->attrib;
    out->link_target = it->link;
}

static bool empty_read(void *u, void *data, uint32_t size, uint32_t *got) {
    (void)u; (void)data; (void)size;
    *got = 0;
    return true;
}

typedef struct TextIn { size_t size, at; char text[LINK_MAX_BYTES * 3]; } TextIn;
static bool text_read(void *u, void *data, uint32_t size, uint32_t *got) {
    TextIn *t = u;
    size_t n = t->size - t->at < size ? t->size - t->at : size;
    memcpy(data, t->text + t->at, n);
    t->at += n;
    *got = (uint32_t)n;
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
    if (up->l->v[index].link) {      /* the text of a link is its data */
        TextIn *t = calloc(1, sizeof *t);
        if (!t || !u8_from_w(t->text, sizeof t->text, up->l->v[index].link, -1)) { free(t); return false; }
        t->size = strlen(t->text);
        memset(in, 0, sizeof *in);
        in->user = t;
        in->read = text_read;
        in->close = free;
        return true;
    }
    const wchar_t *one[1] = { up->l->v[index].disk };
    uint32_t err = 0;
    FileIn *f = fin_open(one, 1, PLAT_SHARE_READ, &err);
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
    if (!flushed) { j->res->error = plat_last_error(); return ARC_IO; }
    return ARC_OK;
}

/* Opens the temporary output again and tests every item. */
static ArcStatus verify(Job *j, VolOut *vo, const wchar_t *name, uint32_t expect) {
    j->phase = ARC_PHASE_VERIFY;
    const wchar_t **temps = calloc((size_t)(vo->n ? vo->n : 1), sizeof *temps);
    if (!temps) return ARC_IO;
    for (int k = 0; k < vo->n; k++) temps[k] = j->pairs[vo->pair[k]].temp;
    Opened o;
    ArcStatus st = open_archive(j, temps, vo->n, name, PLAT_SHARE_READ, false, &o);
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
        /* An update tests the old items too, so a wrong password is a question again, and no damage. */
        bool ask = st == ARC_WRONG_PASSWORD && j->r->op == ARC_OP_UPDATE;
        if (st != ARC_OK && st != ARC_CANCELLED && st != ARC_NO_PASSWORD && !ask) st = ARC_BROKEN;
    }
    close_opened(&o);
    return st;
}

/* Gives every temporary output its final name. The journal says "publishing" first. */
static ArcStatus publish(Job *j, const wchar_t *final, uint64_t vol, int volumes) {
    j->phase = ARC_PHASE_PUBLISH;
    if (!job_journal(j, 2)) { j->res->error = plat_last_error(); return ARC_IO; }
    for (int i = 0; i < j->pair_count; i++) {
        wchar_t lt[LONGP], lf[LONGP];
        long_path(lt, LONGP, j->pairs[i].temp);
        if (!j->pairs[i].final) { plat_delete_file(lt); continue; }
        long_path(lf, LONGP, j->pairs[i].final);
        uint32_t was = plat_attrs(lf);
        plat_set_attrs(lf, PLAT_ATTR_NORMAL);
        plat_set_attrs(lt, PLAT_ATTR_NORMAL);
        bool moved;
        for (int tries = 0; !(moved = plat_move(lt, lf, PLAT_MOVE_REPLACE | PLAT_MOVE_WRITE_THROUGH)); tries++) {
            uint32_t e = j->res->error = plat_last_error();   /* a virus scanner can have the file open for a moment */
            if ((e != PLAT_ERR_SHARING_VIOLATION && e != PLAT_ERR_ACCESS_DENIED) || tries == 10) break;
            plat_sleep(100);
        }
        if (!moved) {   /* after a part of the volumes, the journal stays: arc_recover finishes the work */
            if (was != PLAT_ATTR_INVALID) plat_set_attrs(lf, was);
            return ARC_IO;
        }
        j->res->error = 0;
        j->published++;
    }
    if (vol) {   /* volumes of an older, longer archive with the same name */
        for (int k = volumes + 1; k < 10000; k++) {
            wchar_t p[LONGP], lp[LONGP];
            swprintf(p, LONGP, L"%ls.%03d", final, k);
            long_path(lp, LONGP, p);
            if (!plat_delete_file(lp)) break;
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

/* After a failure: keep the work for arc_recover only when some volumes have their final name. Else the user hears that
 * nothing changed, and a later start must not replace the archive. */
static void finish_failed(Job *j) {
    if (j->published && j->journal[0]) return;
    job_discard(j);
}

/* ---- create -------------------------------------------------------------------------------------------- */

static ArcStatus op_create(Job *j) {
    const ArcRequest *r = j->r;
    const wchar_t *final = r->archive;
    if (!final || !final[0] || !r->source_count) { j->res->refusal = ARC_REFUSE_DEST; return ARC_REFUSED; }
    wchar_t dir[LONGP];
    swprintf(dir, LONGP, L"%ls", final);
    wchar_t *cut = wcsrchr(dir, PLAT_SEP);
    uint32_t a = 0;
    if (cut) *cut = 0;
    if (!cut || !exists(dir, &a) || !(a & PLAT_ATTR_DIRECTORY)) {
        j->res->refusal = ARC_REFUSE_DEST;
        return ARC_REFUSED;
    }
    bool is_tar_stream = r->kind == ARC_KIND_TGZ || r->kind == ARC_KIND_TBZ2 || r->kind == ARC_KIND_TXZ;
    bool is_single_stream = r->kind == ARC_KIND_GZIP || r->kind == ARC_KIND_BZIP2 || r->kind == ARC_KIND_XZ;
    if (r->password && r->kind != ARC_KIND_ZIP && r->kind != ARC_KIND_7Z) {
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
    static const wchar_t *const method_names[] = { NULL, L"LZMA2", L"LZMA", L"PPMd", L"BZip2", L"Deflate", L"Deflate64", L"ZSTD" };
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
        has_dict = (r->kind == ARC_KIND_ZIP || r->kind == ARC_KIND_7Z) &&
                   (m == ARC_METHOD_LZMA2 || m == ARC_METHOD_LZMA || m == ARC_METHOD_PPMD);
        if (!has_dict || r->dict_log < 20 || r->dict_log > hi) {
            list_free(&l);
            j->res->refusal = ARC_REFUSE_FORMAT;
            return ARC_REFUSED;
        }
    }

    j->encrypt_new = r->password;
    Arc7Prop props[18];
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
        if (r->word_size > 0 && level > 0) np = add_prop(props, np, L"fb", 0, (uint32_t)r->word_size, NULL, false);
        if (r->kind == ARC_KIND_7Z && r->match_finder && r->match_finder[0] && level > 0)
            np = add_prop(props, np, L"mf", 1, 0, r->match_finder, false);
        if (r->threads > 0) np = add_prop(props, np, L"mt", 0, (uint32_t)r->threads, NULL, false);
        if (r->kind == ARC_KIND_7Z) {
            if (r->solid && r->solid_block && r->solid_block[0])
                np = add_prop(props, np, L"s", 1, 0, r->solid_block, false);
            else
                np = add_prop(props, np, L"s", 2, 0, NULL, r->solid);
            if (r->keep_ctime) np = add_prop(props, np, L"tc", 2, 0, NULL, true);
            if (r->keep_atime) np = add_prop(props, np, L"ta", 2, 0, NULL, true);
            if (r->password) np = add_prop(props, np, L"he", 2, 0, NULL, r->encrypt_headers);
        } else {
            if (r->keep_ctime) np = add_prop(props, np, L"tc", 2, 0, NULL, true);
            if (r->keep_atime) np = add_prop(props, np, L"ta", 2, 0, NULL, true);
            if (r->password) {
                const wchar_t *em = r->enc_mode == ARC_ENC_AES192 ? L"AES192"
                                  : r->enc_mode == ARC_ENC_AES128 ? L"AES128"
                                  : r->enc_mode == ARC_ENC_ZIPCRYPTO ? L"ZipCrypto"
                                  : L"AES256";
                np = add_prop(props, np, L"em", 1, 0, em, false);
            }
        }
        st = write_archive(j, NULL, format, props, np, &l, final, r->volume_size, &vo);
    } else if (r->kind == ARC_KIND_TAR) {
        st = write_archive(j, NULL, fmt(L"tar"), NULL, 0, &l, final, r->volume_size, &vo);
    } else if (r->kind == ARC_KIND_WIM) {
        int wf = fmt(L"wim");
        if (wf < 0) { st = ARC_REFUSED; j->res->refusal = ARC_REFUSE_FORMAT; }
        else st = write_archive(j, NULL, wf, NULL, 0, &l, final, 0, &vo);
    } else if (is_single_stream) {
        if (l.n != 1 || l.v[0].is_dir) { st = ARC_REFUSED; j->res->refusal = ARC_REFUSE_FORMAT; }
        else {
            const wchar_t *fn = r->kind == ARC_KIND_GZIP ? L"gzip" : r->kind == ARC_KIND_BZIP2 ? L"bzip2" : L"xz";
            int sf = fmt(fn);
            if (sf < 0) { st = ARC_REFUSED; j->res->refusal = ARC_REFUSE_FORMAT; }
            else {
                np = add_prop(props, np, L"x", 0, level, NULL, false);
                if (r->kind == ARC_KIND_XZ && r->threads > 0) np = add_prop(props, np, L"mt", 0, (uint32_t)r->threads, NULL, false);
                st = write_archive(j, NULL, sf, props, np, &l, final, 0, &vo);
            }
        }
    } else if (is_tar_stream) {
        const wchar_t *fn = r->kind == ARC_KIND_TGZ ? L"gzip" : r->kind == ARC_KIND_TBZ2 ? L"bzip2" : L"xz";
        const wchar_t *short_ext = r->kind == ARC_KIND_TGZ ? L".tgz" : r->kind == ARC_KIND_TBZ2 ? L".tbz2" : L".txz";
        const wchar_t *long_ext = r->kind == ARC_KIND_TGZ ? L".gz" : r->kind == ARC_KIND_TBZ2 ? L".bz2" : L".xz";
        int sf = fmt(fn);
        if (sf < 0) { st = ARC_REFUSED; j->res->refusal = ARC_REFUSE_FORMAT; }
        else {
            /* the tar first, as a temporary file that is deleted on publish, then one compressed stream of it */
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
                wchar_t inner[PLAT_PATH_MAX];
                swprintf(inner, PLAT_PATH_MAX, L"%ls", leaf_of(final));
                wchar_t *dot = wcsrchr(inner, L'.');
                if (dot && !_wcsicmp(dot, short_ext)) wcscpy_s(dot, PLAT_PATH_MAX - (size_t)(dot - inner), L".tar");
                else if (dot && !_wcsicmp(dot, long_ext)) *dot = 0;
                if (!ends_ci(inner, L".tar")) wcscat_s(inner, PLAT_PATH_MAX, L".tar");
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
                    if (r->kind == ARC_KIND_TXZ && r->threads > 0) np = add_prop(props, np, L"mt", 0, (uint32_t)r->threads, NULL, false);
                    uint64_t keep_in = j->res->bytes_in;
                    st = write_archive(j, NULL, sf, props, np, &g, final, r->volume_size, &vo);
                    j->res->bytes_in = keep_in;
                }
                list_free(&g);
            } else if (st == ARC_OK) st = ARC_BROKEN;
            free(tv.h);
            free(tv.pair);
        }
    } else {
        st = ARC_REFUSED;
        j->res->refusal = ARC_REFUSE_FORMAT;
    }
    if (st == ARC_OK) st = verify(j, &vo, final, expect);   /* the final name decides the format */
    if (st == ARC_OK) st = publish(j, final, r->volume_size, vo.n);
    if (st == ARC_OK && r->kind == ARC_KIND_ZIP && !r->volume_size && r->comment && r->comment[0])
        arc_zip_set_comment(final, r->comment, NULL);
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
    /* The view merges folder names without case, so the edit does the same. */
    if (plat_path_ncmp(p, path, n) || (p[n] && p[n] != PLAT_SEP)) return false;
    if (rest) *rest = p + n;
    return true;
}

/* Checks that the archive on disk is as it was listed (size and time), when the request says so. The entry
 * indices of the request are valid only for that state of the archive. */
static ArcStatus check_expected(Job *j) {
    const ArcRequest *r = j->r;
    if (!r->expect_size && !r->expect_mtime) return ARC_OK;
    PlatStat d;
    wchar_t lp[LONGP];
    long_path(lp, LONGP, r->archive);
    if (!plat_stat(lp, &d)) { j->res->error = plat_last_error(); return ARC_IO; }
    if ((r->expect_size && d.size != r->expect_size) || (r->expect_mtime && d.written != r->expect_mtime)) {
        j->res->refusal = ARC_REFUSE_CHANGED;
        return ARC_REFUSED;
    }
    return ARC_OK;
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
        PlatStat d;
        wchar_t lp[LONGP];
        long_path(lp, LONGP, r->archive);
        if (!plat_stat(lp, &d)) { j->res->error = plat_last_error(); st = ARC_IO; }
        else {
            uint64_t size = d.size;
            uint64_t mt = d.written;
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
    wchar_t *key = malloc(LONGP * sizeof *key);
    bool *hit = calloc((size_t)(ne ? ne : 1), sizeof *hit);   /* a delete or rename that found its item */
    if (!now || !moved || !key || !hit) st = ARC_IO;
    for (uint32_t i = 0; st == ARC_OK && i < n; i++) {
        Arc7Item it;
        if (!arc7_item(o.arc, i, &it)) continue;
        swprintf(now, LONGP, L"%ls", it.path ? it.path : L"");
        norm_sep(now);
        /* the edits name items as the view shows them */
        if (arc_path_check(now, key, LONGP, NULL) != ARC_PATH_OK) swprintf(key, LONGP, L"%ls", now);
        bool drop = false, renamed = false;
        for (int e = 0; e < ne; e++) {
            const wchar_t *rest;
            const ArcUpdateOp *op = &r->edits[e];
            if (op->edit == ARC_EDIT_DELETE && under(key, epath[e], NULL)) drop = hit[e] = true;
            else if (op->edit == ARC_EDIT_RENAME && under(key, epath[e], &rest)) {
                swprintf(moved, LONGP, L"%ls%ls", eto[e], rest);
                swprintf(key, LONGP, L"%ls", moved);
                swprintf(now, LONGP, L"%ls", moved);
                renamed = hit[e] = true;
            }
        }
        if (!drop) {
            NewItem *ni = list_add(&l);
            if (!ni || !(ni->path = wdup(now)) || (wcscmp(key, now) && !(ni->key = wdup(key)))) st = ARC_IO;
            else {
                ni->old = i;
                ni->props = renamed;
                ni->is_dir = it.is_dir;
                ni->size = it.size;
                ni->mtime = it.mtime;
                ni->attrib = it.has_attrib ? it.attrib : (it.is_dir ? PLAT_ATTR_DIRECTORY : 0);
                if (it.has_posix && !(ni->attrib & 0x8000)) ni->attrib |= 0x8000 | it.posix_mode << 16;   /* tar */
                ni->ctime = it.ctime;
                ni->atime = it.atime;
                if (renamed && it.link_target && !_wcsicmp(f->name, L"tar")) {   /* 7-Zip writes a new header for a new name */
                    if (it.hard_link) { j->res->refusal = ARC_REFUSE_FORMAT; st = ARC_REFUSED; }   /* it would lose its target */
                    else if (!(ni->link = wdup(it.link_target))) st = ARC_IO;
                }
            }
        }
        arc7_item_free(&it);
    }
    free(now);
    free(moved);
    free(key);
    /* nothing to change is a failure, not an update */
    for (int e = 0; st == ARC_OK && e < ne; e++)
        if ((r->edits[e].edit == ARC_EDIT_DELETE || r->edits[e].edit == ARC_EDIT_RENAME) && !hit[e]) st = ARC_REFUSED;
    free(hit);
    /* a renamed item must not land on another item's name */
    for (int a2 = 0; st == ARC_OK && a2 < l.n; a2++)
        if (l.v[a2].props)
            for (int b2 = 0; b2 < l.n; b2++)
                if (b2 != a2 && !plat_path_cmp(ITEM_KEY(&l.v[a2]), ITEM_KEY(&l.v[b2]))) { st = ARC_EXISTS; break; }
    /* the added items replace old items with the same path */
    int first_new = l.n;
    for (int e = 0; st == ARC_OK && e < ne; e++) {
        if (r->edits[e].edit == ARC_EDIT_ADD) st = walk(j, &l, r->edits[e].disk, epath[e]);
        else if (r->edits[e].edit == ARC_EDIT_MKDIR) {
            NewItem *ni = list_add(&l);
            if (!ni || !(ni->path = wdup(epath[e]))) st = ARC_IO;
            else {
                ni->props = true;
                ni->is_dir = true;
                ni->disk = wdup(L"");   /* non-NULL triggers new_data=1, empty_read for tar */
                ni->attrib = PLAT_ATTR_DIRECTORY;
                if (!ni->disk) st = ARC_IO;
            }
        }
    }
    for (int a2 = first_new; st == ARC_OK && a2 < l.n; a2++)
        for (int b2 = 0; b2 < first_new; b2++)
            if (l.v[b2].path && !plat_path_cmp(l.v[a2].path, ITEM_KEY(&l.v[b2]))) {
                /* a new folder (it has an empty disk path) never takes the place of a file */
                if (l.v[a2].disk && !l.v[a2].disk[0] && !l.v[b2].is_dir) { st = ARC_EXISTS; break; }
                free(l.v[b2].path);
                l.v[b2].path = NULL;   /* removed below */
            }
    int added = l.n - first_new, k = 0;
    for (int a2 = 0; a2 < l.n; a2++) {
        if (l.v[a2].path) l.v[k++] = l.v[a2];
        else { free(l.v[a2].disk); free(l.v[a2].key); free(l.v[a2].link); }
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

/* ---- convert, repair, split, combine, comment, benchmark ----------------------------------------------- */

static void tool_progress(void *u, uint64_t done, uint64_t total) {
    Job *j = u;
    if (j->io->progress) j->io->progress(j->io->user, j->phase, done, total);
}

static bool tool_cancelled(void *u) {
    Job *j = u;
    return job_cancelled(j);
}

static ArcStatus op_convert(Job *j) {
    const ArcRequest *r = j->r;
    if (!r->archive || !r->dest || !plat_path_cmp(r->archive, r->dest)) {
        j->res->refusal = ARC_REFUSE_DEST;
        return ARC_REFUSED;
    }
    wchar_t tmpdir[PLAT_PATH_MAX], stage[LONGP];
    if (!plat_temp_dir(tmpdir, PLAT_PATH_MAX)) return ARC_IO;
    swprintf(stage, LONGP, L"%lsconq-conv-%08x", tmpdir, j->tag);
    if (!plat_make_dir(stage)) { j->res->error = plat_last_error(); return ARC_IO; }

    /* Step 1: extract source archive into stage */
    Opened o;
    ArcStatus st = open_request(j, &o, NULL);
    if (st == ARC_OK) {
        ArcRequest ex_r = *r;
        ex_r.op = ARC_OP_EXTRACT;
        ex_r.dest = stage;
        ex_r.base = NULL;
        ex_r.indices = NULL;
        ex_r.index_count = 0;
        ex_r.rule = ARC_RULE_REPLACE;
        ex_r.path_mode = ARC_PATH_RELATIVE;
        ex_r.include_mask = NULL;
        ex_r.exclude_mask = NULL;
        const ArcRequest *keep = j->r;
        j->r = &ex_r;
        st = op_extract(j, &o);
        j->r = keep;
        close_opened(&o);
    }
    if (st != ARC_OK) {   /* also ARC_PARTIAL: a new archive without all entries must not look complete */
        plat_delete_tree_quiet(stage);
        return st;
    }
    /* The new archive and its check use the new password from here on. */
    if (r->new_password && r->new_password[0]) {
        plat_secure_zero(j->pw, sizeof j->pw);
        wcsncpy_s(j->pw, PW_CAP, r->new_password, _TRUNCATE);
        j->have_pw = true;
    }

    /* Step 2: gather extracted top-level entries and create target archive at r->dest */
    wchar_t pat[LONGP];
    join(pat, LONGP, stage, L"*");
    PlatDir *d = plat_dir_open(pat, PLAT_DIR_PATTERN | PLAT_DIR_LARGE_FETCH);
    if (!d) { plat_delete_tree_quiet(stage); j->res->error = plat_last_error(); return ARC_IO; }
    ArcSource *srcs = NULL;
    int ns = 0, cap = 0;
    PlatDirEntry fd;
    while (plat_dir_next(d, &fd)) {
        if (!wcscmp(fd.name, L".") || !wcscmp(fd.name, L"..")) continue;
        if (ns == cap) {
            int nc = cap ? cap * 2 : 32;
            ArcSource *p = realloc(srcs, (size_t)nc * sizeof *p);
            if (!p) break;
            srcs = p;
            cap = nc;
        }
        wchar_t full[LONGP];
        join(full, LONGP, stage, fd.name);
        srcs[ns].disk = wdup(full);
        srcs[ns].name = wdup(fd.name);
        if (srcs[ns].disk && srcs[ns].name) ns++;
    }
    plat_dir_close(d);

    ArcStatus cst = ARC_REFUSED;
    if (ns > 0) {
        ArcRequest cr = *r;
        cr.op = ARC_OP_CREATE;
        cr.archive = r->dest;
        cr.sources = srcs;
        cr.source_count = ns;
        cr.rule = r->rule == ARC_RULE_REPLACE ? ARC_RULE_REPLACE : ARC_RULE_ASK;
        cr.include_mask = NULL;
        cr.exclude_mask = NULL;
        const ArcRequest *keep = j->r;
        uint32_t keep_done = j->res->done;
        j->res->done = 0;
        j->r = &cr;
        cst = op_create(j);
        j->r = keep;
        if (cst != ARC_OK && cst != ARC_PARTIAL) j->res->done = keep_done;
    } else {
        j->res->refusal = ARC_REFUSE_DEST;
    }
    for (int i = 0; i < ns; i++) { free((void *)srcs[i].disk); free((void *)srcs[i].name); }
    free(srcs);
    plat_delete_tree_quiet(stage);
    return cst;
}

static ArcStatus op_repair_zip(Job *j) {
    const ArcRequest *r = j->r;
    if (!r->archive || !r->dest) { j->res->refusal = ARC_REFUSE_DEST; return ARC_REFUSED; }
    j->phase = ARC_PHASE_READ;
    wchar_t from[LONGP], to[LONGP];
    long_path(from, LONGP, r->archive);
    long_path(to, LONGP, r->dest);
    ArcRepairResult rr = arc_zip_repair(from, to, tool_progress, tool_cancelled, j);
    if (j->stop == STOP_CANCEL) return ARC_CANCELLED;
    if (!rr.ok) {
        j->res->error = rr.error;
        return rr.error == PLAT_ERR_FILE_CORRUPT || rr.error == PLAT_ERR_BAD_FORMAT ? ARC_BROKEN : ARC_IO;
    }
    j->res->done = rr.recovered;
    j->res->skipped = rr.skipped;
    j->res->bytes_out = rr.bytes_out;
    return rr.skipped ? ARC_PARTIAL : ARC_OK;
}

static ArcStatus op_split(Job *j) {
    const ArcRequest *r = j->r;
    if (!r->archive || !r->dest || r->volume_size < 1024) { j->res->refusal = ARC_REFUSE_DEST; return ARC_REFUSED; }
    j->phase = ARC_PHASE_COMPRESS;
    wchar_t from[LONGP], to[LONGP];
    long_path(from, LONGP, r->archive);
    long_path(to, LONGP, r->dest);
    ArcSplitResult sr = arc_file_split(from, to, r->volume_size, r->rule == ARC_RULE_REPLACE, tool_progress, tool_cancelled, j);
    if (sr.cancelled || j->stop == STOP_CANCEL) return ARC_CANCELLED;
    if (!sr.ok) {
        j->res->error = sr.error;
        return sr.error == PLAT_ERR_ALREADY_EXISTS ? ARC_EXISTS : ARC_IO;
    }
    j->res->done = sr.parts;
    j->res->bytes_in = sr.bytes;
    j->res->bytes_out = sr.bytes;
    return ARC_OK;
}

static ArcStatus op_combine(Job *j) {
    const ArcRequest *r = j->r;
    if (!r->archive || !r->dest) { j->res->refusal = ARC_REFUSE_DEST; return ARC_REFUSED; }
    j->phase = ARC_PHASE_READ;
    wchar_t from[LONGP], to[LONGP];
    long_path(from, LONGP, r->archive);
    long_path(to, LONGP, r->dest);
    ArcSplitResult sr = arc_file_combine(from, to, r->rule == ARC_RULE_REPLACE, tool_progress,
                                         tool_cancelled, j);
    if (sr.cancelled || j->stop == STOP_CANCEL) return ARC_CANCELLED;
    if (!sr.ok) {
        j->res->error = sr.error;
        if (sr.error == PLAT_ERR_ALREADY_EXISTS) return ARC_EXISTS;
        if (sr.error == PLAT_ERR_FILE_NOT_FOUND && sr.parts) {   /* a gap: done is the last part before it */
            j->res->done = sr.parts;
            return ARC_BROKEN;
        }
        return ARC_IO;
    }
    j->res->done = sr.parts;
    j->res->bytes_in = sr.bytes;
    j->res->bytes_out = sr.bytes;
    return ARC_OK;
}

static ArcStatus op_set_comment(Job *j) {
    const ArcRequest *r = j->r;
    if (!r->archive || !arc_is_zip_ext(r->archive)) { j->res->refusal = ARC_REFUSE_FORMAT; return ARC_REFUSED; }
    uint32_t err = 0;
    wchar_t lp[LONGP];
    long_path(lp, LONGP, r->archive);
    if (!arc_zip_set_comment(lp, r->comment, &err)) {
        j->res->error = err;
        return err == PLAT_ERR_BAD_FORMAT ? ARC_BROKEN : ARC_IO;
    }
    j->res->done = 1;
    return ARC_OK;
}

static ArcStatus op_benchmark(Job *j) {
    /* Benchmark real 7z LZMA2 compression & decompression throughput on a deterministic 4 MiB sample file. */
    const uint32_t bench_size = 4u << 20;
    wchar_t tmpdir[PLAT_PATH_MAX], src_path[LONGP], arc_path[LONGP];
    if (!plat_temp_dir(tmpdir, PLAT_PATH_MAX)) return ARC_IO;
    swprintf(src_path, LONGP, L"%lsconq-bench-%08x.bin", tmpdir, j->tag);
    swprintf(arc_path, LONGP, L"%lsconq-bench-%08x.7z", tmpdir, j->tag);

    PlatFile *f = plat_file_open(src_path, PLAT_OPEN_WRITE | PLAT_CREATE_ALWAYS);
    if (!f) { j->res->error = plat_last_error(); return ARC_IO; }
    uint8_t chunk[65536];
    uint32_t seed = 0x12345678u;
    for (uint32_t off = 0; off < bench_size; off += sizeof chunk) {
        /* Mix repetitive text-like bytes with LCG entropy (~2:1 compressible like real workloads) */
        for (size_t i = 0; i < sizeof chunk; i++) {
            seed = seed * 1664525u + 1013904223u;
            chunk[i] = (i & 3) == 0 ? (uint8_t)(seed >> 24) : (uint8_t)('a' + ((seed >> 16) % 26));
        }
        uint32_t w = 0;
        plat_file_write(f, chunk, sizeof chunk, &w);
    }
    plat_file_close(f);

    /* Compress */
    j->phase = ARC_PHASE_COMPRESS;
    uint64_t t0 = plat_ticks_ms();
    ArcSource src = { src_path, L"bench.bin" };
    ArcRequest cr;
    memset(&cr, 0, sizeof cr);
    cr.op = ARC_OP_CREATE;
    cr.archive = arc_path;
    cr.kind = ARC_KIND_7Z;
    cr.level = 5;
    cr.threads = j->r->threads;
    cr.rule = ARC_RULE_REPLACE;
    cr.sources = &src;
    cr.source_count = 1;
    const ArcRequest *keep = j->r;
    j->r = &cr;
    ArcStatus st = op_create(j);
    uint64_t comp_ms = plat_ticks_ms() - t0;
    if (comp_ms == 0) comp_ms = 1;
    j->r = keep;

    /* Decompress (test) */
    uint64_t decomp_ms = 1;
    if (st == ARC_OK) {
        j->phase = ARC_PHASE_VERIFY;
        t0 = plat_ticks_ms();
        Opened o;
        ArcRequest tr;
        memset(&tr, 0, sizeof tr);
        tr.op = ARC_OP_TEST;
        tr.archive = arc_path;
        j->r = &tr;
        st = open_request(j, &o, NULL);
        if (st == ARC_OK) {
            st = test_items(j, &o, NULL, 0);
            close_opened(&o);
        }
        decomp_ms = plat_ticks_ms() - t0;
        if (decomp_ms == 0) decomp_ms = 1;
        j->r = keep;
    }

    plat_delete_file(arc_path);
    plat_delete_file(src_path);
    if (st == ARC_OK) {
        j->res->bytes_in = bench_size;
        j->res->comp_bps = (uint64_t)bench_size * 1000ull / comp_ms;
        j->res->decomp_bps = (uint64_t)bench_size * 1000ull / decomp_ms;
        j->res->done = 1;
    }
    return st;
}

/* ---- the run ------------------------------------------------------------------------------------------- */

bool arc_engine_load(const wchar_t *dll_path) { return arc7_load(dll_path); }

void arc_engine_run(const ArcRequest *r, const ArcIO *io, bool wrong_password, ArcResult *out) {
    memset(out, 0, sizeof *out);
    if (!arc7_format_count() && r->op != ARC_OP_REPAIR_ZIP && r->op != ARC_OP_SPLIT &&
        r->op != ARC_OP_COMBINE && r->op != ARC_OP_SET_COMMENT) {
        out->status = ARC_NOT_AVAILABLE;
        return;
    }
    Job *j = calloc(1, sizeof *j);
    if (!j) { out->status = ARC_IO; out->error = PLAT_ERR_NOT_ENOUGH_MEMORY; return; }
    j->r = r;
    j->io = io;
    j->res = out;
    j->wrong_before = wrong_password;
    j->tag = r->job_id ? r->job_id : random32();
    ArcStatus st;
    if (r->op == ARC_OP_CREATE) st = op_create(j);
    else if (r->op == ARC_OP_UPDATE) st = op_update(j);
    else if (r->op == ARC_OP_CONVERT) st = op_convert(j);
    else if (r->op == ARC_OP_REPAIR_ZIP) st = op_repair_zip(j);
    else if (r->op == ARC_OP_SPLIT) st = op_split(j);
    else if (r->op == ARC_OP_COMBINE) st = op_combine(j);
    else if (r->op == ARC_OP_SET_COMMENT) st = op_set_comment(j);
    else if (r->op == ARC_OP_BENCHMARK) st = op_benchmark(j);
    else if (!r->archive) st = ARC_PROTOCOL;
    else {
        Opened o;
        bool split = false;
        st = open_request(j, &o, &split);
        if (st == ARC_OK) {
            if (r->op == ARC_OP_LIST) {
                op_list(j, &o, split);
                st = j->stop ? ARC_CANCELLED : ARC_OK;
            } else if (r->op == ARC_OP_INFO) {
                emit_info(j, &o, split);
                st = j->stop ? ARC_CANCELLED : ARC_OK;
            } else if (r->op == ARC_OP_TEST) {
                st = test_items(j, &o, r->indices, r->indices ? r->index_count : 0);
            } else if (r->op == ARC_OP_EXTRACT) {
                st = check_expected(j);
                if (st == ARC_OK) st = op_extract(j, &o);
            } else st = ARC_PROTOCOL;
            close_opened(&o);
        }
    }
    out->status = st;
    plat_secure_zero(j->pw, sizeof j->pw);
    for (int i = 0; i < j->pair_count; i++) { free(j->pairs[i].temp); free(j->pairs[i].final); }
    free(j->pairs);
    free(j);
}
