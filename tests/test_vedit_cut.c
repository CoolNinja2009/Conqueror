/* The worker processes and the minimal export of the video editor (src/vedit/run.c, probe.c, export.c), with the
 * real ffmpeg and ffprobe (docs/plans/m13-video-edit.md, step 2).
 *
 * The test makes its fixture videos with the found ffmpeg in a fixture folder under %TEMP%. When it does not find
 * ffmpeg.exe or ffprobe.exe, it returns 77 (ctest shows the test as skipped).
 *
 * The exit test of milestone 13: a stream copy gives the same video packets as the source range. The packet list
 * of a file comes from ffprobe -show_entries packet=pts_time,dts_time,flags,data_hash -show_data_hash md5. */
#include "test.h"
#include "vedit.h"

#include <tlhelp32.h>
#include <stdio.h>
#include <stdlib.h>

#define S(x) ((int64_t)((x) * 1000000.0 + ((x) >= 0 ? 0.5 : -0.5)))   /* seconds to microseconds */

static wchar_t g_ffmpeg[VEDIT_PATH], g_ffprobe[VEDIT_PATH];
static VeditCaps g_caps;

/* ---- helpers --------------------------------------------------------------------------------------------------- */

typedef struct Text { char *p; size_t n, cap; } Text;

static void text_add(void *user, const char *b, int n) {
    Text *t = user;
    if (t->n + (size_t)n + 1 > t->cap) {
        size_t nc = t->cap ? t->cap * 2 : 4096;
        while (nc < t->n + (size_t)n + 1) nc *= 2;
        char *p = realloc(t->p, nc);
        if (!p) return;
        t->p = p;
        t->cap = nc;
    }
    memcpy(t->p + t->n, b, (size_t)n);
    t->n += (size_t)n;
    t->p[t->n] = 0;
}

static int count_args(const wchar_t **args) {
    int n = 0;
    while (args[n]) n++;
    return n;
}

/* Runs a tool with a NULL-terminated argument list. Prints stderr when it fails. */
static int run_tool(const wchar_t *exe, const wchar_t **args, Text *out) {
    char tail[1024];
    int rc = vedit_run(exe, args, count_args(args), NULL, out ? text_add : NULL, out, NULL, tail, (int)sizeof tail);
    if (rc != 0) printf("  the tool failed (%d): %s\n", rc, tail);
    return rc;
}

static bool exists(const wchar_t *p) { return GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES; }

/* Size, write time and an FNV-1a hash of all bytes. */
typedef struct FileId { uint64_t size, mtime, hash; bool ok; } FileId;

static FileId file_id(const wchar_t *path) {
    FileId id = { 0 };
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (!GetFileAttributesExW(path, GetFileExInfoStandard, &a)) return id;
    id.size = ((uint64_t)a.nFileSizeHigh << 32) | a.nFileSizeLow;
    id.mtime = ((uint64_t)a.ftLastWriteTime.dwHighDateTime << 32) | a.ftLastWriteTime.dwLowDateTime;
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return id;
    uint64_t hash = 1469598103934665603ull;
    static unsigned char buf[1 << 16];
    DWORD got;
    while (ReadFile(h, buf, sizeof buf, &got, NULL) && got)
        for (DWORD i = 0; i < got; i++) { hash ^= buf[i]; hash *= 1099511628211ull; }
    CloseHandle(h);
    id.hash = hash;
    id.ok = true;
    return id;
}

static bool same_id(FileId a, FileId b) { return a.ok && b.ok && a.size == b.size && a.mtime == b.mtime && a.hash == b.hash; }

/* The number of .conqueror-edit-* folders in a folder. */
static int temp_dirs_in(const wchar_t *folder) {
    wchar_t pat[MAX_PATH * 2];
    _snwprintf(pat, MAX_PATH * 2, L"%ls\\.conqueror-edit-*", folder);
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileW(pat, &fd);
    if (f == INVALID_HANDLE_VALUE) return 0;
    int n = 0;
    do n++; while (FindNextFileW(f, &fd));
    FindClose(f);
    return n;
}

/* ---- packet lists ---------------------------------------------------------------------------------------------- */

typedef struct Pkt { int64_t pts, dts; bool key, has_pts; char hash[48]; } Pkt;
typedef struct Pkts { Pkt *p; int n, cap; } Pkts;

static void pk_free(Pkts *k) { free(k->p); memset(k, 0, sizeof *k); }

/* Lines "pts_time,dts_time,flags,MD5:hash". */
static bool packets(const wchar_t *file, const wchar_t *stream, Pkts *out) {
    memset(out, 0, sizeof *out);
    const wchar_t *args[] = { L"-v", L"error", L"-select_streams", stream, L"-show_entries",
                              L"packet=pts_time,dts_time,flags,data_hash", L"-show_data_hash", L"md5",
                              L"-of", L"csv=p=0:nk=1", file, NULL };
    Text t = { 0 };
    if (run_tool(g_ffprobe, args, &t) != 0 || !t.p) { free(t.p); return false; }
    char *ctx = NULL;
    for (char *line = strtok_s(t.p, "\r\n", &ctx); line; line = strtok_s(NULL, "\r\n", &ctx)) {
        char *f[4] = { 0 };
        int nf = 0;
        char *c2 = NULL;
        for (char *x = strtok_s(line, ",", &c2); x && nf < 4; x = strtok_s(NULL, ",", &c2)) f[nf++] = x;
        if (nf < 4) continue;
        if (out->n == out->cap) {
            int nc = out->cap ? out->cap * 2 : 512;
            Pkt *p = realloc(out->p, (size_t)nc * sizeof *p);
            if (!p) break;
            out->p = p;
            out->cap = nc;
        }
        Pkt *k = &out->p[out->n++];
        memset(k, 0, sizeof *k);
        k->has_pts = vedit_parse_time_us(f[0], &k->pts);
        vedit_parse_time_us(f[1], &k->dts);
        k->key = strchr(f[2], 'K') != NULL;
        snprintf(k->hash, sizeof k->hash, "%s", f[3]);
    }
    free(t.p);
    return true;
}

/* The index in file order of the key packet at t (within 2 ms), or -1. */
static int key_index(const Pkts *k, int64_t t) {
    for (int i = 0; i < k->n; i++)
        if (k->p[i].key && k->p[i].has_pts && llabs(k->p[i].pts - t) <= 2000) return i;
    return -1;
}

/* True when out[at .. at + n) has the hashes of src[from .. to). */
static bool same_range(const Pkts *out, int at, const Pkts *src, int from, int to) {
    if (from < 0 || to < from || at + (to - from) > out->n) return false;
    for (int i = 0; i < to - from; i++)
        if (strcmp(out->p[at + i].hash, src->p[from + i].hash) != 0) return false;
    return true;
}

/* ---- sources and lists ----------------------------------------------------------------------------------------- */

static bool scan_keys(VeditSource *s) {
    VeditScan *scan = vedit_probe_keys_start(g_ffprobe, s, NULL, NULL);
    if (!scan) return false;
    DWORD t0 = GetTickCount();
    while (vedit_probe_keys_state(scan) == VEDIT_SCAN_RUNNING && GetTickCount() - t0 < 60000) Sleep(10);
    bool ok = vedit_probe_keys_state(scan) == VEDIT_SCAN_DONE;
    vedit_probe_keys_stop(scan);
    return ok;
}

/* A list with one source and its finished keyframe scan. */
static VeditList *open_list(const wchar_t *path) {
    VeditSource s;
    char err[256];
    if (!vedit_probe_source(g_ffprobe, path, &s, NULL, err, (int)sizeof err)) {
        printf("  probe failed: %s\n", err);
        return NULL;
    }
    s.keys = vedit_keys_new();
    if (!scan_keys(&s)) { printf("  the keyframe scan failed\n"); vedit_keys_free(s.keys); return NULL; }
    VeditList *l = vedit_list_new();
    if (vedit_add_source(l, &s) < 0) { vedit_keys_free(s.keys); vedit_list_free(l); return NULL; }
    return l;
}

static int cmp64(const void *a, const void *b) {
    int64_t x = *(const int64_t *)a, y = *(const int64_t *)b;
    return x < y ? -1 : x > y;
}

/* Makes the timeline the source ranges [in, out) in this order (source times from the start of the file; -1 as
 * out: the end of the source). Uses the operations of the list. */
static bool arrange(VeditList *l, const double (*r)[2], int n) {
    const VeditSource *s = &l->sources[0];
    int64_t st = s->start_us, end = s->start_us + s->duration_us;
    int64_t cuts[32];
    int nc = 0;
    for (int i = 0; i < n; i++)
        for (int j = 0; j < 2; j++) {
            if (r[i][j] < 0) continue;
            int64_t t = st + S(r[i][j]);
            if (t > st && t < end) cuts[nc++] = t;
        }
    qsort(cuts, (size_t)nc, sizeof cuts[0], cmp64);
    for (int i = 0; i < nc; i++) {
        if (i > 0 && cuts[i] == cuts[i - 1]) continue;
        if (!vedit_split(l, cuts[i] - st)) { printf("  split at %lld failed (%d)\n", (long long)cuts[i], l->why); return false; }
    }
    int k = l->nclips;
    int64_t tol = vedit_min_clip_us(s) / 2;
    for (int i = 0; i < n; i++) {
        int64_t in = st + S(r[i][0]), out = r[i][1] < 0 ? end : st + S(r[i][1]);
        int c = -1;
        for (int j = 0; j < k; j++)
            if (llabs(l->clips[j].in_us - in) <= tol && llabs(l->clips[j].out_us - out) <= tol) c = j;
        if (c < 0 || !vedit_copy(l, c) || !vedit_paste(l, vedit_length(l))) { printf("  range %d not found\n", i); return false; }
    }
    for (int i = 0; i < k; i++) vedit_delete(l, 0);
    return l->nclips == n;
}

/* ---- fixtures -------------------------------------------------------------------------------------------------- */

typedef struct Fixture { const wchar_t *name; wchar_t path[MAX_PATH * 2]; FileId id; bool made; } Fixture;

static Fixture fx[3] = { { L"m4.mp4" }, { L"m4.mkv" }, { L"h264.mp4" } };
static wchar_t out_dir[MAX_PATH * 2];

static bool make_video(const wchar_t *path, const wchar_t *size, const wchar_t *seconds, const wchar_t *const *vcodec) {
    const wchar_t *args[64];
    int n = 0;
    const wchar_t *head[] = { L"-nostdin", L"-v", L"error", L"-f", L"lavfi", L"-i", size, L"-f", L"lavfi",
                              L"-i", L"aevalsrc=sin(2*PI*(220+40*t)*t):sample_rate=48000", L"-t", seconds };
    for (int i = 0; i < (int)(sizeof head / sizeof head[0]); i++) args[n++] = head[i];
    for (int i = 0; vcodec[i]; i++) args[n++] = vcodec[i];
    const wchar_t *tailargs[] = { L"-c:a", L"aac", L"-b:a", L"96k", path };
    for (int i = 0; i < 5; i++) args[n++] = tailargs[i];
    args[n] = NULL;
    return run_tool(g_ffmpeg, args, NULL) == 0 && exists(path);
}

static const wchar_t *const MPEG4[] = { L"-c:v", L"mpeg4", L"-g", L"30", L"-bf", L"2", L"-sc_threshold", L"0",
                                        L"-q:v", L"5", NULL };
static const wchar_t *const X264[] = { L"-c:v", L"libx264", L"-g", L"30", L"-bf", L"2", L"-sc_threshold", L"0",
                                       L"-pix_fmt", L"yuv420p", NULL };
static const wchar_t *const OH264[] = { L"-c:v", L"libopenh264", L"-g", L"30", L"-pix_fmt", L"yuv420p", NULL };

static void check_sources_same(void) {
    for (int i = 0; i < 3; i++)
        if (fx[i].made) CHECK(same_id(file_id(fx[i].path), fx[i].id));
}

/* Exports with the default options into out_dir. Checks that no temporary folder stays and that the sources did
 * not change. */
static VeditExportState export_list(VeditList *l, bool encode, wchar_t *done, char *err, int err_cap) {
    VeditOptions o = { 0 };
    o.encode = encode;
    o.preset = VEDIT_BALANCED;
    o.folder = out_dir;
    VeditPlan *p = vedit_plan_new();
    char perr[256] = "";
    if (!vedit_plan_build(l, &o, &g_caps, g_ffmpeg, p, perr, (int)sizeof perr)) {
        printf("  plan failed: %s\n", perr);
        free(p);
        snprintf(err, (size_t)err_cap, "%s", perr);
        return VEDIT_EXPORT_FAILED;
    }
    wchar_t temp_dir[VEDIT_PATH];
    wcscpy(temp_dir, p->temp_dir);
    VeditExportState st = vedit_export_run(p, NULL, done, VEDIT_PATH, err, err_cap);
    if (st != VEDIT_EXPORT_DONE) printf("  export: %s\n", err);
    CHECK(!exists(temp_dir));
    CHECK(temp_dirs_in(out_dir) == 0);
    check_sources_same();
    vedit_plan_free(p);
    free(p);
    return st;
}

/* ---- tests ----------------------------------------------------------------------------------------------------- */

TEST(test_probe) {
    for (int i = 0; i < 3; i++) {
        if (!fx[i].made) continue;
        printf("  %ls\n", fx[i].name);
        VeditSource s;
        char err[256];
        CHECK(vedit_probe_source(g_ffprobe, fx[i].path, &s, NULL, err, (int)sizeof err));
        CHECK(s.width == 320 && s.height == 240);
        CHECK(s.fps_den > 0 && s.fps_num == 30 * s.fps_den);
        CHECK(llabs(s.duration_us - S(8)) <= S(0.1));
        CHECK(s.has_audio && s.sample_rate == 48000);
        CHECK(s.size == fx[i].id.size && s.mtime == fx[i].id.mtime);
        CHECK(!wcscmp(s.path, fx[i].path));
        s.keys = vedit_keys_new();
        CHECK(scan_keys(&s));
        CHECK(vedit_keys_is_done(s.keys));
        /* A key at each second. The mpeg4 encoder can also make the last frame a key (7.966667 s). */
        int nk = vedit_keys_count(s.keys);
        printf("    %d keys\n", nk);
        CHECK(nk >= 8);
        for (int k = 0; k < nk; k++) {
            VeditKey key;
            CHECK(vedit_keys_get(s.keys, k, &key) && key.has_dts);
            if (k < 8) CHECK(llabs(key.pts_us - (s.start_us + S(k))) <= 2000);
            else CHECK(key.pts_us > s.start_us + S(7.9));
        }
        vedit_keys_free(s.keys);
    }
    /* A file that is not a video, and a file that is not there. */
    wchar_t p[MAX_PATH * 2];
    fx_path(p, L"not a video.txt");
    fx_file(L"not a video.txt", "hello");
    VeditSource s;
    char err[256];
    CHECK(!vedit_probe_source(g_ffprobe, p, &s, NULL, err, (int)sizeof err) && err[0]);
    fx_path(p, L"missing.mp4");
    CHECK(!vedit_probe_source(g_ffprobe, p, &s, NULL, err, (int)sizeof err) && err[0]);
}

/* The exit test: a stream copy from 2 s to 4 s. */
static void exit_test(Fixture *f) {
    printf("  %ls: 2 s to 4 s\n", f->name);
    VeditList *l = open_list(f->path);
    CHECK(l != NULL);
    if (!l) return;
    static const double r[1][2] = { { 2, 4 } };
    CHECK(arrange(l, r, 1));
    CHECK(vedit_copy_check(l) == VEDIT_COPY_OK);
    wchar_t done[VEDIT_PATH] = L"";
    char err[512];
    CHECK(export_list(l, false, done, err, (int)sizeof err) == VEDIT_EXPORT_DONE);

    Pkts sv = { 0 }, sa = { 0 }, ov = { 0 }, oa = { 0 };
    CHECK(packets(f->path, L"v:0", &sv) && packets(f->path, L"a:0", &sa));
    CHECK(packets(done, L"v:0", &ov) && packets(done, L"a:0", &oa));
    int64_t st = l->sources[0].start_us;
    int from = key_index(&sv, st + S(2)), to = key_index(&sv, st + S(4));
    CHECK(from >= 0 && to > from);
    CHECK(ov.n == to - from);
    CHECK(same_range(&ov, 0, &sv, from, to));
    printf("    video: %d packets, source %d to %d\n", ov.n, from, to);

    /* The audio packets: one continuous run of the source packets. */
    int at = -1;
    for (int i = 0; oa.n > 0 && i < sa.n; i++)
        if (!strcmp(sa.p[i].hash, oa.p[0].hash)) { at = i; break; }
    CHECK(at >= 0);
    if (at >= 0) {
        CHECK(same_range(&oa, 0, &sa, at, at + oa.n));
        double a0 = (double)(sa.p[at].pts - st) / 1e6, a1 = (double)(sa.p[at + oa.n - 1].pts - st) / 1e6;
        printf("    audio: %d packets, %.6f s to %.6f s\n", oa.n, a0, a1);
        CHECK(a0 >= 1.9 && a0 <= 2.03);
        CHECK(a1 >= 3.85 && a1 <= 4.03);
    }
    pk_free(&sv); pk_free(&sa); pk_free(&ov); pk_free(&oa);
    DeleteFileW(done);
    vedit_list_free(l);
}

/* Two clips in a changed order: 5 s to 7 s, then 1 s to 3 s. */
static void two_clips(Fixture *f) {
    printf("  %ls: 5 s to 7 s, then 1 s to 3 s\n", f->name);
    VeditList *l = open_list(f->path);
    CHECK(l != NULL);
    if (!l) return;
    static const double r[2][2] = { { 5, 7 }, { 1, 3 } };
    CHECK(arrange(l, r, 2));
    wchar_t done[VEDIT_PATH] = L"";
    char err[512];
    CHECK(export_list(l, false, done, err, (int)sizeof err) == VEDIT_EXPORT_DONE);
    Pkts sv = { 0 }, ov = { 0 };
    CHECK(packets(f->path, L"v:0", &sv) && packets(done, L"v:0", &ov));
    int64_t st = l->sources[0].start_us;
    int a = key_index(&sv, st + S(5)), b = key_index(&sv, st + S(7));
    int c = key_index(&sv, st + S(1)), d = key_index(&sv, st + S(3));
    CHECK(a >= 0 && b > a && c >= 0 && d > c);
    CHECK(ov.n == (b - a) + (d - c));
    CHECK(same_range(&ov, 0, &sv, a, b));
    CHECK(same_range(&ov, b - a, &sv, c, d));

    /* ffmpeg decodes it without a message. */
    const wchar_t *args[] = { L"-nostdin", L"-v", L"error", L"-i", done, L"-f", L"null", L"-", NULL };
    Text t = { 0 };
    char tail[1024];
    int rc = vedit_run(g_ffmpeg, args, count_args(args), NULL, text_add, &t, NULL, tail, (int)sizeof tail);
    CHECK(rc == 0 && t.n == 0 && tail[0] == 0);
    if (tail[0]) printf("    ffmpeg said: %s\n", tail);
    free(t.p);

    VeditSource o;
    CHECK(vedit_probe_source(g_ffprobe, done, &o, NULL, err, (int)sizeof err));
    /* With an open GOP (B-frames after a key in file order that show before it), a copy that ends before a key
     * can not keep the frames that need that key: two frames for each clip of the mpeg4 fixture. MP4 gives the
     * shorter length, MKV gives the length of the duration lines. */
    bool open_gop = false;
    for (int i = 0; i + 1 < sv.n; i++)
        if (i > 0 && sv.p[i].key && sv.p[i + 1].has_pts && sv.p[i + 1].pts < sv.p[i].pts) open_gop = true;
    printf("    length %.6f s%s\n", (double)o.duration_us / 1e6, open_gop ? " (open GOP)" : "");
    CHECK(o.duration_us <= S(4.05) && o.duration_us >= (open_gop ? S(3.85) : S(3.95)));
    pk_free(&sv); pk_free(&ov);
    DeleteFileW(done);
    vedit_list_free(l);
}

/* A clip from the first packet and a clip to the end of the source. */
static void edges(Fixture *f) {
    printf("  %ls: 0 s to 1 s, 7 s to the end\n", f->name);
    VeditList *l = open_list(f->path);
    CHECK(l != NULL);
    if (!l) return;
    static const double r[2][2] = { { 0, 1 }, { 7, -1 } };
    CHECK(arrange(l, r, 2));
    wchar_t done[VEDIT_PATH] = L"";
    char err[512];
    CHECK(export_list(l, false, done, err, (int)sizeof err) == VEDIT_EXPORT_DONE);
    Pkts sv = { 0 }, ov = { 0 };
    CHECK(packets(f->path, L"v:0", &sv) && packets(done, L"v:0", &ov));
    int64_t st = l->sources[0].start_us;
    int a = key_index(&sv, st), b = key_index(&sv, st + S(1)), c = key_index(&sv, st + S(7));
    CHECK(a == 0 && b > a && c > b);
    CHECK(ov.n == (b - a) + (sv.n - c));
    CHECK(same_range(&ov, 0, &sv, a, b));
    CHECK(same_range(&ov, b - a, &sv, c, sv.n));
    pk_free(&sv); pk_free(&ov);
    DeleteFileW(done);
    vedit_list_free(l);
}

TEST(test_copy) {
    for (int i = 0; i < 3; i++) {
        if (!fx[i].made) continue;
        exit_test(&fx[i]);
        two_clips(&fx[i]);
        edges(&fx[i]);
    }
}

/* A cut at 2.5 s with on_keys off: no copy; the encode gives 60 frames. */
TEST(test_encode_cut) {
    VeditList *l = open_list(fx[0].path);
    CHECK(l != NULL);
    if (!l) return;
    l->on_keys = false;
    static const double r[1][2] = { { 2.5, 4.5 } };
    CHECK(arrange(l, r, 1));
    CHECK(vedit_copy_check(l) == VEDIT_COPY_NOT_KEY);
    wchar_t done[VEDIT_PATH] = L"";
    char err[512];
    CHECK(export_list(l, true, done, err, (int)sizeof err) == VEDIT_EXPORT_DONE);
    Pkts ov = { 0 };
    CHECK(packets(done, L"v:0", &ov));
    printf("  %d video frames\n", ov.n);
    CHECK(ov.n >= 59 && ov.n <= 61);
    pk_free(&ov);
    DeleteFileW(done);
    vedit_list_free(l);
}

/* An encode with all filters. The output has the size after the crop and the rotation. */
TEST(test_encode_filters) {
    VeditList *l = open_list(fx[0].path);
    CHECK(l != NULL);
    if (!l) return;
    VeditFilters f;
    vedit_filters_reset(&f);
    f.crop_w = 200; f.crop_h = 160; f.crop_x = 20; f.crop_y = 10;
    f.rotate = 90;
    f.speed = 1.5;
    f.brightness = 0.05; f.contrast = 1.1; f.saturation = 1.2;
    f.gain_db = 2;
    f.fade_in_s = 0.5; f.fade_out_s = 0.5;
    CHECK(vedit_set_filters(l, &f));
    CHECK(vedit_copy_check(l) == VEDIT_COPY_FILTERS);
    wchar_t done[VEDIT_PATH] = L"";
    char err[512];
    CHECK(export_list(l, true, done, err, (int)sizeof err) == VEDIT_EXPORT_DONE);
    VeditSource o;
    CHECK(vedit_probe_source(g_ffprobe, done, &o, NULL, err, (int)sizeof err));
    printf("  %d x %d, %.3f s\n", o.width, o.height, (double)o.duration_us / 1e6);
    CHECK(o.width == 160 && o.height == 200);
    CHECK(llabs(o.duration_us - S(8.0 / 1.5)) <= S(0.1));
    CHECK(o.has_audio);
    DeleteFileW(done);
    vedit_list_free(l);
}

/* With "m4 (edited).mp4" there, the output is "m4 (edited 2).mp4" and the first file does not change. */
TEST(test_name_in_use) {
    fx_file(L"m4 (edited).mp4", "this file is in use");
    wchar_t first[MAX_PATH * 2], second[MAX_PATH * 2];
    fx_path(first, L"m4 (edited).mp4");
    fx_path(second, L"m4 (edited 2).mp4");
    FileId before = file_id(first);
    VeditList *l = open_list(fx[0].path);
    CHECK(l != NULL);
    if (!l) return;
    static const double r[1][2] = { { 1, 3 } };
    CHECK(arrange(l, r, 1));
    VeditOptions o = { 0 };
    VeditPlan *p = vedit_plan_new();
    char err[512] = "";
    CHECK(vedit_plan_build(l, &o, &g_caps, g_ffmpeg, p, err, (int)sizeof err));
    CHECK_WSTR(p->final_path, second);
    wchar_t temp_dir[VEDIT_PATH], done[VEDIT_PATH];
    wcscpy(temp_dir, p->temp_dir);
    CHECK(vedit_export_run(p, NULL, done, VEDIT_PATH, err, (int)sizeof err) == VEDIT_EXPORT_DONE);
    CHECK_WSTR(done, second);
    CHECK(same_id(file_id(first), before));
    CHECK(!exists(temp_dir) && temp_dirs_in(fixture_root) == 0);
    check_sources_same();
    DeleteFileW(second);

    /* A file with the final name that comes after the plan: the export takes the next free name. */
    vedit_plan_free(p);
    CHECK(vedit_plan_build(l, &o, &g_caps, g_ffmpeg, p, err, (int)sizeof err));
    CHECK_WSTR(p->final_path, second);
    fx_file(L"m4 (edited 2).mp4", "this file came later");
    FileId later = file_id(second);
    wchar_t third[MAX_PATH * 2];
    fx_path(third, L"m4 (edited 3).mp4");
    CHECK(vedit_export_run(p, NULL, done, VEDIT_PATH, err, (int)sizeof err) == VEDIT_EXPORT_DONE);
    CHECK_WSTR(done, third);
    CHECK(same_id(file_id(second), later));
    CHECK(temp_dirs_in(fixture_root) == 0);
    DeleteFileW(first);
    DeleteFileW(second);
    DeleteFileW(third);
    vedit_plan_free(p);
    free(p);
    vedit_list_free(l);
}

/* Failed exports leave no output and no temporary folder. */
TEST(test_failed_exports) {
    wchar_t victim[MAX_PATH * 2], changed[MAX_PATH * 2];
    fx_path(victim, L"victim.mp4");
    fx_path(changed, L"changed.mp4");
    CHECK(CopyFileW(fx[0].path, victim, TRUE));
    CHECK(CopyFileW(fx[0].path, changed, TRUE));
    VeditOptions o = { 0 };
    o.folder = out_dir;
    char err[512];
    wchar_t done[VEDIT_PATH];

    /* The source deleted after the plan was made. */
    VeditList *l = open_list(victim);
    CHECK(l != NULL);
    if (l) {
        static const double r[2][2] = { { 1, 2 }, { 4, 6 } };
        CHECK(arrange(l, r, 2));
        VeditPlan *p = vedit_plan_new();
        CHECK(vedit_plan_build(l, &o, &g_caps, g_ffmpeg, p, err, (int)sizeof err));
        CHECK(DeleteFileW(victim));
        CHECK(vedit_export_run(p, NULL, done, VEDIT_PATH, err, (int)sizeof err) == VEDIT_EXPORT_FAILED);
        printf("  deleted source: %s\n", err);
        CHECK(err[0] && !exists(p->final_path) && !exists(p->temp_dir));
        CHECK(temp_dirs_in(out_dir) == 0);
        vedit_plan_free(p);
        free(p);
        vedit_list_free(l);
    }

    /* A source that changed after the plan was made: the export refuses it. */
    l = open_list(changed);
    CHECK(l != NULL);
    if (l) {
        VeditPlan *p = vedit_plan_new();
        CHECK(vedit_plan_build(l, &o, &g_caps, g_ffmpeg, p, err, (int)sizeof err));
        HANDLE h = CreateFileW(changed, FILE_APPEND_DATA, 0, NULL, OPEN_EXISTING, 0, NULL);
        DWORD w;
        CHECK(h != INVALID_HANDLE_VALUE && WriteFile(h, "x", 1, &w, NULL));
        CloseHandle(h);
        CHECK(vedit_export_run(p, NULL, done, VEDIT_PATH, err, (int)sizeof err) == VEDIT_EXPORT_FAILED);
        printf("  changed source: %s\n", err);
        CHECK(strstr(err, "changed") != NULL);
        CHECK(!exists(p->final_path) && !exists(p->temp_dir));
        vedit_plan_free(p);
        free(p);
        vedit_list_free(l);
    }

    /* ffmpeg fails in the last step, after the parts are written. */
    l = open_list(fx[0].path);
    CHECK(l != NULL);
    if (l) {
        static const double r[2][2] = { { 1, 2 }, { 4, 6 } };
        CHECK(arrange(l, r, 2));
        VeditPlan *p = vedit_plan_new();
        CHECK(vedit_plan_build(l, &o, &g_caps, g_ffmpeg, p, err, (int)sizeof err));
        CHECK(p->nsteps == 3);
        VeditStep *last = &p->steps[p->nsteps - 1];
        bool changed_arg = false;
        for (int i = 0; i < last->argc; i++)
            if (!wcscmp(last->argv[i], L"concat")) { free(last->argv[i]); last->argv[i] = _wcsdup(L"nosuchformat"); changed_arg = true; }
        CHECK(changed_arg);
        CHECK(vedit_export_run(p, NULL, done, VEDIT_PATH, err, (int)sizeof err) == VEDIT_EXPORT_FAILED);
        printf("  failed step: %s\n", err);
        CHECK(err[0] && !exists(p->final_path) && !exists(p->temp_dir));
        CHECK(temp_dirs_in(out_dir) == 0);
        check_sources_same();
        vedit_plan_free(p);
        free(p);
        vedit_list_free(l);
    }
}

/* A stopped export of an encode of a 60 s video, and a stopped keyframe scan. */
TEST(test_stop) {
    wchar_t long_video[MAX_PATH * 2];
    fx_path(long_video, L"m60.mp4");
    CHECK(make_video(long_video, L"testsrc2=size=640x360:rate=30", L"60", MPEG4));
    VeditList *l = open_list(long_video);
    CHECK(l != NULL);
    if (!l) return;
    FileId before = file_id(long_video);
    VeditOptions o = { 0 };
    o.encode = true;
    o.preset = VEDIT_HIGH;
    o.folder = out_dir;
    VeditPlan *p = vedit_plan_new();
    char err[512];
    CHECK(vedit_plan_build(l, &o, &g_caps, g_ffmpeg, p, err, (int)sizeof err));
    wchar_t temp_dir[VEDIT_PATH], final_path[VEDIT_PATH];
    wcscpy(temp_dir, p->temp_dir);
    wcscpy(final_path, p->final_path);
    VeditExport *x = vedit_export_start(p);
    CHECK(x != NULL);
    if (!x) { vedit_plan_free(p); free(p); vedit_list_free(l); return; }
    Sleep(100);
    CHECK(vedit_export_state(x, NULL, 0, NULL, 0) == VEDIT_EXPORT_RUNNING);
    DWORD t0 = GetTickCount();
    vedit_export_stop(x);
    VeditExportState st;
    while ((st = vedit_export_state(x, NULL, 0, err, (int)sizeof err)) == VEDIT_EXPORT_RUNNING && GetTickCount() - t0 < 15000) Sleep(10);
    printf("  stopped in %lu ms: %s\n", (unsigned long)(GetTickCount() - t0), err);
    CHECK(st == VEDIT_EXPORT_STOPPED);
    CHECK(!exists(final_path) && !exists(temp_dir) && temp_dirs_in(out_dir) == 0);
    CHECK(same_id(file_id(long_video), before));
    vedit_export_free(x);   /* frees the plan */

    /* The keyframe scan stops at once. */
    VeditSource s = l->sources[0];
    s.keys = vedit_keys_new();
    VeditScan *scan = vedit_probe_keys_start(g_ffprobe, &s, NULL, NULL);
    CHECK(scan != NULL);
    t0 = GetTickCount();
    vedit_probe_keys_stop(scan);
    CHECK(GetTickCount() - t0 < 3000);
    vedit_keys_free(s.keys);

    /* A run that is stopped before it starts does not start. */
    volatile long stop = 1;
    const wchar_t *args[] = { L"-version", NULL };
    CHECK(vedit_run(g_ffmpeg, args, 1, NULL, NULL, NULL, &stop, NULL, 0) == -1);
    vedit_list_free(l);
}

/* No ffmpeg.exe or ffprobe.exe that this test started stays. */
static int children_left(void) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return -1;
    PROCESSENTRY32W e;
    e.dwSize = sizeof e;
    int n = 0;
    DWORD me = GetCurrentProcessId();
    if (Process32FirstW(snap, &e)) {
        do {
            if (e.th32ParentProcessID == me && (!_wcsicmp(e.szExeFile, L"ffmpeg.exe") || !_wcsicmp(e.szExeFile, L"ffprobe.exe"))) n++;
        } while (Process32NextW(snap, &e));
    }
    CloseHandle(snap);
    return n;
}

TEST(test_no_children) {
    int n = children_left();
    for (int i = 0; i < 30 && n > 0; i++) { Sleep(100); n = children_left(); }
    CHECK(n == 0);
}

int main(void) {
    bool found = vedit_tools(g_ffmpeg, g_ffprobe, VEDIT_PATH);
    printf("ffmpeg:  %ls\nffprobe: %ls\n", g_ffmpeg[0] ? g_ffmpeg : L"(not found)", g_ffprobe[0] ? g_ffprobe : L"(not found)");
    if (!found) {
        printf("skipped: ffmpeg.exe or ffprobe.exe was not found\n");
        return 77;
    }
    CHECK(vedit_caps(g_ffmpeg, &g_caps));
    printf("encoders: libx264 %d, libopenh264 %d, h264_mf %d, mpeg4 %d, aac %d\n", g_caps.libx264, g_caps.libopenh264,
           g_caps.h264_mf, g_caps.mpeg4, g_caps.aac);

    fx_begin(L"vedit_cut");
    fx_dir(L"out");
    fx_path(out_dir, L"out");
    for (int i = 0; i < 3; i++) fx_path(fx[i].path, fx[i].name);
    fx[0].made = make_video(fx[0].path, L"testsrc2=size=320x240:rate=30", L"8", MPEG4);
    fx[1].made = make_video(fx[1].path, L"testsrc2=size=320x240:rate=30", L"8", MPEG4);
    if (g_caps.libx264) fx[2].made = make_video(fx[2].path, L"testsrc2=size=320x240:rate=30", L"8", X264);
    else if (g_caps.libopenh264) fx[2].made = make_video(fx[2].path, L"testsrc2=size=320x240:rate=30", L"8", OH264);
    else printf("h264.mp4: no H.264 encoder in this ffmpeg\n");
    CHECK(fx[0].made && fx[1].made);
    for (int i = 0; i < 3; i++) if (fx[i].made) fx[i].id = file_id(fx[i].path);

    if (fx[0].made) {
        RUN(test_probe);
        RUN(test_copy);
        RUN(test_encode_cut);
        RUN(test_encode_filters);
        RUN(test_name_in_use);
        RUN(test_failed_exports);
        RUN(test_stop);
    }
    RUN(test_no_children);
    fx_end();
    return TEST_EXIT();
}
