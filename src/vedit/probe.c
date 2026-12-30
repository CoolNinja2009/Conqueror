/* probe.c: finds ffmpeg and ffprobe, reads the data of a source, scans its keyframes and reads the encoders
 * (docs/plans/m13-video-edit.md, section 2.6).
 *
 * The tools come from fs_find_tool only: CONQUEROR_FFMPEG or CONQUEROR_FFPROBE, the folder of Conqueror.exe, or an
 * absolute folder on PATH. This file never downloads a program. Each input has -protocol_whitelist file, so the
 * tools open local files only. */
#include "vedit.h"
#include "fs.h"
#include "util.h"
#include "plat_base.h"
#include "plat_file.h"
#include "plat_sync.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))

static void set_err(char *err, int cap, const char *text) {
    if (err && cap > 0) snprintf(err, (size_t)cap, "%s", text);
}

static bool is_file(const wchar_t *path) {
    wchar_t api[VEDIT_PATH + 8];
    path_for_api(api, COUNT(api), path);
    uint32_t a = plat_attrs(api);
    return a != PLAT_ATTR_INVALID && !(a & PLAT_ATTR_DIRECTORY);
}

/* ---- the tools ------------------------------------------------------------------------------------------------- */

bool vedit_tools(wchar_t *ffmpeg, wchar_t *ffprobe, int cap) {
    if (!ffmpeg || !ffprobe || cap < 1) return false;
    ffmpeg[0] = ffprobe[0] = 0;
    bool have_ffmpeg = fs_find_tool(L"CONQUEROR_FFMPEG", L"ffmpeg" PLAT_EXE, ffmpeg, cap);
    if (!have_ffmpeg) ffmpeg[0] = 0;
    bool have_ffprobe = fs_find_tool(L"CONQUEROR_FFPROBE", L"ffprobe" PLAT_EXE, ffprobe, cap);
    if (!have_ffprobe) {
        ffprobe[0] = 0;
        /* ffprobe in the folder of the found ffmpeg */
        wchar_t dir[VEDIT_PATH], p[VEDIT_PATH];
        if (have_ffmpeg && path_parent(ffmpeg, dir, VEDIT_PATH) && path_join(p, VEDIT_PATH, dir, L"ffprobe" PLAT_EXE) &&
            wcslen(p) < (size_t)cap && is_file(p)) {
            wcscpy(ffprobe, p);
            have_ffprobe = true;
        }
    }
    return have_ffmpeg && have_ffprobe;
}

/* ---- text output ----------------------------------------------------------------------------------------------- */

typedef struct Text { char *p; size_t n, cap, limit; bool bad; } Text;

static void text_add(void *user, const char *b, int n) {
    Text *t = user;
    if (t->bad || n <= 0) return;
    if (t->n + (size_t)n + 1 > t->limit) { t->bad = true; return; }
    if (t->n + (size_t)n + 1 > t->cap) {
        size_t nc = t->cap ? t->cap * 2 : 4096;
        while (nc < t->n + (size_t)n + 1) nc *= 2;
        char *p = realloc(t->p, nc);
        if (!p) { t->bad = true; return; }
        t->p = p;
        t->cap = nc;
    }
    memcpy(t->p + t->n, b, (size_t)n);
    t->n += (size_t)n;
    t->p[t->n] = 0;
}

/* ---- the source data ------------------------------------------------------------------------------------------- */

bool vedit_probe_source(const wchar_t *ffprobe, const wchar_t *path, VeditSource *out, volatile long *stop,
                        char *err, int cap) {
    set_err(err, cap, "");
    if (out) memset(out, 0, sizeof *out);
    if (!ffprobe || !ffprobe[0]) { set_err(err, cap, "ffmpeg wasn't found."); return false; }
    if (!path || !path[0] || wcslen(path) >= VEDIT_PATH) { set_err(err, cap, "Couldn't read this video."); return false; }

    wchar_t api[VEDIT_PATH + 8];
    path_for_api(api, COUNT(api), path);
    PlatStat st;
    if (!plat_stat(api, &st) || (st.attrs & PLAT_ATTR_DIRECTORY)) {
        set_err(err, cap, "Couldn't read this video.");
        return false;
    }

    const wchar_t *argv[] = {
        L"-v", L"error", L"-protocol_whitelist", L"file",
        L"-show_entries",
        L"format=format_name,start_time,duration:stream=index,codec_type,codec_name,duration,width,height,sample_aspect_ratio,pix_fmt,"
        L"r_frame_rate,time_base,sample_rate,channels:stream_side_data=rotation:chapter=start_time,end_time:"
        L"chapter_tags=title",
        L"-of", L"flat", api
    };
    Text t = { .limit = 1 << 20 };
    char tail[512];
    int rc = vedit_run(ffprobe, argv, COUNT(argv), NULL, text_add, &t, stop, tail, (int)sizeof tail);
    bool ok = false;
    if (rc != 0 || t.bad || !t.p) {
        set_err(err, cap, "Couldn't read this video.");
    } else if (!vedit_parse_source(t.p, out)) {
        set_err(err, cap, "This file has no video.");
    } else if (out->duration_us <= 0) {
        set_err(err, cap, "Couldn't read this video.");
    } else {
        wcscpy(out->path, path);
        out->size = st.size;
        out->mtime = st.written;
        out->keys = NULL;
        ok = true;
    }
    if (!ok) { free(out->chapters); out->chapters = NULL; out->nchapters = 0; }
    free(t.p);
    return ok;
}

bool vedit_probe_asset(const wchar_t *ffprobe, const wchar_t *path, VeditAssetKind kind, VeditAsset *out, volatile long *stop,
                       char *err, int cap) {
    set_err(err, cap, "");
    const char *bad = kind == VEDIT_ASSET_SOUND ? "Couldn't read the sound of this file." : "Couldn't read this picture.";
    memset(out, 0, sizeof *out);
    wchar_t api[VEDIT_PATH + 8];
    PlatStat st;
    if (!ffprobe || !ffprobe[0] || !path || wcslen(path) >= VEDIT_PATH) { set_err(err, cap, bad); return false; }
    path_for_api(api, COUNT(api), path);
    if (!plat_stat(api, &st) || (st.attrs & PLAT_ATTR_DIRECTORY)) { set_err(err, cap, bad); return false; }
    const wchar_t *argv[] = {
        L"-v", L"error", L"-protocol_whitelist", L"file", L"-show_entries",
        L"format=format_name,start_time,duration:stream=index,codec_type,codec_name,duration,width,height", L"-of", L"flat", api
    };
    Text t = { .limit = 1 << 20 };
    bool ok = vedit_run(ffprobe, argv, COUNT(argv), NULL, text_add, &t, stop, NULL, 0) == 0 && !t.bad && t.p &&
              vedit_parse_asset(t.p, kind, out);
    free(t.p);
    if (!ok) { set_err(err, cap, bad); return false; }
    wcscpy(out->path, path);
    out->size = st.size;
    out->mtime = st.written;
    return true;
}

/* ---- the keyframe scan ----------------------------------------------------------------------------------------- */

struct VeditScan {
    wchar_t     ffprobe[VEDIT_PATH], path[VEDIT_PATH];
    VeditKeys  *keys;
    int64_t     end_us;
    VeditWakeFn wake;
    void       *user;
    PlatThread *thread;
    volatile long stop;
    volatile long state;   /* VeditScanState */
};

static void scan_out(void *user, const char *b, int n) {
    VeditScan *s = user;
    vedit_keys_feed(s->keys, b, (size_t)n);
    if (s->wake) s->wake(s->user);
}

static unsigned scan_thread(void *arg) {
    VeditScan *s = arg;
    plat_thread_priority(NULL, PLAT_PRIORITY_BELOW_NORMAL);
    wchar_t api[VEDIT_PATH + 8];
    path_for_api(api, COUNT(api), s->path);
    /* csv without keys: "pts_time,dts_time,flags", the lines that vedit_keys_feed reads */
    const wchar_t *argv[] = {
        L"-v", L"error", L"-protocol_whitelist", L"file", L"-select_streams", L"v:0",
        L"-show_entries", L"packet=pts_time,dts_time,flags", L"-of", L"csv=p=0:nk=1", api
    };
    int rc = vedit_run_ex(s->ffprobe, argv, COUNT(argv), NULL, VEDIT_RUN_LOW_PRIORITY, scan_out, s, &s->stop, NULL, 0);
    if (rc == 0 && !s->stop) {
        vedit_keys_done(s->keys, s->end_us);
        plat_atomic_set(&s->state, VEDIT_SCAN_DONE);
    } else {
        plat_atomic_set(&s->state, VEDIT_SCAN_FAILED);
    }
    if (s->wake) s->wake(s->user);
    return 0;
}

VeditScan *vedit_probe_keys_start(const wchar_t *ffprobe, const VeditSource *source, VeditWakeFn wake, void *user) {
    if (!ffprobe || !ffprobe[0] || !source || !source->keys || wcslen(ffprobe) >= VEDIT_PATH) return NULL;
    VeditScan *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    wcscpy(s->ffprobe, ffprobe);
    wcscpy(s->path, source->path);
    s->keys = source->keys;
    s->end_us = source->start_us + source->duration_us;
    s->wake = wake;
    s->user = user;
    s->state = VEDIT_SCAN_RUNNING;
    s->thread = plat_thread_start(scan_thread, s);
    if (!s->thread) { free(s); return NULL; }
    return s;
}

VeditScanState vedit_probe_keys_state(VeditScan *s) {
    return s ? (VeditScanState)plat_atomic_get(&s->state) : VEDIT_SCAN_FAILED;
}

void vedit_probe_keys_stop(VeditScan *s) {
    if (!s) return;
    plat_atomic_set(&s->stop, 1);
    /* vedit_run sees the stop within 30 ms, kills ffprobe and waits 2 seconds at most */
    plat_thread_join(s->thread, PLAT_FOREVER);
    plat_thread_free(s->thread);
    free(s);
}

/* ---- the encoders ---------------------------------------------------------------------------------------------- */

static PlatLock caps_lock = PLAT_LOCK_INIT;
static wchar_t  caps_for[VEDIT_PATH];
static VeditCaps caps_kept;
/* The test encodes (vedit_hw_start): one thread for each program run, for the ffmpeg of hw_for. */
static wchar_t  hw_for[VEDIT_PATH];
static VeditCaps hw_kept;          /* works, hw_tested, d3d12_adapter and hwdec */
static bool     hw_done;
static PlatThread *hw_thread;
static volatile long hw_stop;
static void   (*hw_wake)(void);

/* Copies the result of the test encodes into out when they are for this ffmpeg. Call it with caps_lock. */
static void merge_hw(const wchar_t *ffmpeg, VeditCaps *out) {
    if (!hw_done || wcscmp(hw_for, ffmpeg) != 0) return;
    memcpy(out->works, hw_kept.works, sizeof out->works);
    out->hw_tested = hw_kept.hw_tested;
    out->d3d12_adapter = hw_kept.d3d12_adapter;
    out->hwdec = hw_kept.hwdec;
}

bool vedit_caps(const wchar_t *ffmpeg, VeditCaps *out) {
    memset(out, 0, sizeof *out);
    out->d3d12_adapter = -1;
    if (!ffmpeg || !ffmpeg[0] || wcslen(ffmpeg) >= VEDIT_PATH) return false;
    plat_lock(&caps_lock);
    bool kept = caps_for[0] && !wcscmp(caps_for, ffmpeg);
    if (kept) { *out = caps_kept; merge_hw(ffmpeg, out); }
    plat_unlock(&caps_lock);
    if (kept) return true;

    const wchar_t *argv[] = { L"-hide_banner", L"-encoders" };
    Text t = { .limit = 1 << 20 };
    int rc = vedit_run(ffmpeg, argv, COUNT(argv), NULL, text_add, &t, NULL, NULL, 0);
    bool ok = rc == 0 && !t.bad && t.p;
    if (ok) {
        vedit_parse_encoders(t.p, out);
        const wchar_t *fargv[] = { L"-hide_banner", L"-filters" };
        Text f = { .limit = 1 << 20 };
        if (vedit_run(ffmpeg, fargv, COUNT(fargv), NULL, text_add, &f, NULL, NULL, 0) == 0 && !f.bad && f.p)
            out->no_filter = vedit_parse_filters(f.p);
        free(f.p);
        plat_lock(&caps_lock);
        wcscpy(caps_for, ffmpeg);
        caps_kept = *out;
        merge_hw(ffmpeg, out);
        plat_unlock(&caps_lock);
    }
    free(t.p);
    return ok;
}

/* ---- the test encodes ------------------------------------------------------------------------------------------ */

enum { TEST_MS = 15000, TEST_PARALLEL = 4 };

/* One test: 10 frames of a test picture of 640 x 360 to the null output, with the arguments of the export for the
 * family (the device and the upload of Direct3D 12, the hardware switch of Media Foundation). */
typedef struct HwTest {
    const wchar_t *ffmpeg;
    VeditEnc enc;
    int adapter;                 /* Direct3D 12: -1 the default adapter, else its number */
    volatile long *stop;
    bool ok;
    PlatThread *thread;
} HwTest;

static bool run_test(const wchar_t *ffmpeg, VeditEnc e, int adapter, volatile long *stop) {
    const VeditEncInfo *info = vedit_enc_info(e);
    if (!info) return false;
    wchar_t name[40], dev[40];
    _snwprintf(name, 39, L"%hs", info->name);
    name[39] = 0;
    const wchar_t *argv[40];
    int n = 0;
    argv[n++] = L"-hide_banner"; argv[n++] = L"-nostdin"; argv[n++] = L"-v"; argv[n++] = L"error";
    bool d3d12 = info->family == VEDIT_FAM_D3D12;
    if (d3d12) {
        if (adapter >= 0) _snwprintf(dev, 39, L"d3d12va=hw:%d", adapter);
        else _snwprintf(dev, 39, L"d3d12va=hw");
        dev[39] = 0;
        argv[n++] = L"-init_hw_device"; argv[n++] = dev; argv[n++] = L"-filter_hw_device"; argv[n++] = L"hw";
    }
    bool vaapi = info->family == VEDIT_FAM_VAAPI;
    if (vaapi) { argv[n++] = L"-init_hw_device"; argv[n++] = L"vaapi=hw"; argv[n++] = L"-filter_hw_device"; argv[n++] = L"hw"; }
    argv[n++] = L"-f"; argv[n++] = L"lavfi"; argv[n++] = L"-i"; argv[n++] = L"testsrc2=s=640x360:r=30:d=1";
    argv[n++] = L"-frames:v"; argv[n++] = L"10";
    argv[n++] = L"-vf"; argv[n++] = d3d12 || vaapi ? L"format=yuv420p,format=nv12,hwupload" : L"format=yuv420p";
    argv[n++] = L"-c:v"; argv[n++] = name;
    if (info->family == VEDIT_FAM_MF_HW) { argv[n++] = L"-hw_encoding"; argv[n++] = L"1"; }
    argv[n++] = L"-b:v"; argv[n++] = L"1000000";
    argv[n++] = L"-f"; argv[n++] = L"null"; argv[n++] = L"-";
    return vedit_run_timed(ffmpeg, argv, n, TEST_MS, stop, NULL, 0) == 0;
}

static unsigned test_thread(void *arg) {
    HwTest *t = arg;
    t->ok = run_test(t->ffmpeg, t->enc, t->adapter, t->stop);
    return 0;
}

/* The device of the decoder starts (the decode of a source uses it with -hwaccel). */
static bool test_hwdec(const wchar_t *ffmpeg, volatile long *stop) {
    const wchar_t *argv[] = { L"-hide_banner", L"-nostdin", L"-v", L"error", L"-init_hw_device", L"" VEDIT_HWDEC "=dx",
                              L"-f", L"lavfi", L"-i", L"nullsrc=s=64x64:d=0.1", L"-frames:v", L"1", L"-f", L"null",
                              L"-" };
    return vedit_run_timed(ffmpeg, argv, COUNT(argv), TEST_MS, stop, NULL, 0) == 0;
}

void vedit_hw_probe(const wchar_t *ffmpeg, VeditCaps *caps, volatile long *stop) {
    if (!ffmpeg || !caps) return;
    memset(caps->works, 0, sizeof caps->works);
    caps->d3d12_adapter = -1;
    caps->hwdec = false;
    caps->hw_tested = false;
    /* All encoders except Direct3D 12 at the same time, TEST_PARALLEL at most. */
    HwTest tests[VEDIT_ENC_COUNT];
    int nt = 0;
    for (int e = VEDIT_ENC_NONE + 1; e < VEDIT_ENC_COUNT; e++) {
        const VeditEncInfo *info = vedit_enc_info((VeditEnc)e);
        if (!info || info->family == VEDIT_FAM_SOFTWARE || info->family == VEDIT_FAM_D3D12 || !caps->listed[e]) continue;
        tests[nt++] = (HwTest){ ffmpeg, (VeditEnc)e, -1, stop, false, NULL };
    }
    for (int first = 0; first < nt && !(stop && *stop); first += TEST_PARALLEL) {
        int last = first + TEST_PARALLEL < nt ? first + TEST_PARALLEL : nt;
        for (int i = first; i < last; i++) {
            tests[i].thread = plat_thread_start(test_thread, &tests[i]);
            if (!tests[i].thread) tests[i].ok = run_test(ffmpeg, tests[i].enc, -1, stop);
        }
        for (int i = first; i < last; i++)
            if (tests[i].thread) {
                plat_thread_join(tests[i].thread, PLAT_FOREVER);
                plat_thread_free(tests[i].thread);
                tests[i].thread = NULL;
            }
    }
    for (int i = 0; i < nt; i++) caps->works[tests[i].enc] = tests[i].ok ? 1 : 0;

    /* Direct3D 12: the default adapter can be a card with no video encoder (a computer can have two cards). Try the
     * default, then the adapters 1 to 3, with the H.264, HEVC or AV1 encoder that ffmpeg lists first. */
    VeditEnc d12[3] = { VEDIT_ENC_H264_D3D12, VEDIT_ENC_HEVC_D3D12, VEDIT_ENC_AV1_D3D12 };
    bool any12 = caps->listed[d12[0]] || caps->listed[d12[1]] || caps->listed[d12[2]];
    if (any12 && !(stop && *stop)) {
        static const int adapters[4] = { -1, 1, 2, 3 };
        for (int a = 0; a < 4 && !(stop && *stop); a++) {
            bool found = false;
            for (int c = 0; c < 3; c++) {
                if (!caps->listed[d12[c]]) continue;
                if (run_test(ffmpeg, d12[c], adapters[a], stop)) { caps->works[d12[c]] = 1; found = true; }
            }
            if (found) { caps->d3d12_adapter = adapters[a]; break; }
        }
    }
    if (!(stop && *stop)) caps->hwdec = test_hwdec(ffmpeg, stop);
    caps->hw_tested = !(stop && *stop);
}

static unsigned hw_thread_fn(void *arg) {
    (void)arg;
    wchar_t ffmpeg[VEDIT_PATH];
    plat_lock(&caps_lock);
    wcscpy(ffmpeg, hw_for);
    plat_unlock(&caps_lock);
    VeditCaps c;
    bool ok = vedit_caps(ffmpeg, &c);
    if (ok) vedit_hw_probe(ffmpeg, &c, &hw_stop);
    plat_lock(&caps_lock);
    if (ok && c.hw_tested) { hw_kept = c; hw_done = true; }
    void (*wake)(void) = hw_wake;
    plat_unlock(&caps_lock);
    if (wake) wake();
    return 0;
}

bool vedit_hw_start(const wchar_t *ffmpeg, void (*wake)(void)) {
    if (!ffmpeg || !ffmpeg[0] || wcslen(ffmpeg) >= VEDIT_PATH) return false;
    plat_lock(&caps_lock);
    bool same = hw_for[0] && !wcscmp(hw_for, ffmpeg);
    bool done = same && hw_done;
    bool running = hw_thread && same;
    hw_wake = wake;
    plat_unlock(&caps_lock);
    if (done || running) return done;
    /* Another ffmpeg (CONQUEROR_FFMPEG changed), or the first call: end the old thread, then start. */
    if (hw_thread) {
        hw_stop = 1;
        plat_thread_join(hw_thread, PLAT_FOREVER);
        plat_thread_free(hw_thread);
        hw_thread = NULL;
    }
    plat_lock(&caps_lock);
    wcscpy(hw_for, ffmpeg);
    hw_done = false;
    hw_stop = 0;
    plat_unlock(&caps_lock);
    hw_thread = plat_thread_start(hw_thread_fn, NULL);
    return false;
}

void vedit_hw_shutdown(void) {
    if (!hw_thread) return;
    hw_stop = 1;   /* vedit_run kills the test within 30 ms */
    plat_thread_join(hw_thread, PLAT_FOREVER);
    plat_thread_free(hw_thread);
    hw_thread = NULL;
}
