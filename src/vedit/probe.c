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
    bool have_ffmpeg = fs_find_tool(L"CONQUEROR_FFMPEG", L"ffmpeg.exe", ffmpeg, cap);
    if (!have_ffmpeg) ffmpeg[0] = 0;
    bool have_ffprobe = fs_find_tool(L"CONQUEROR_FFPROBE", L"ffprobe.exe", ffprobe, cap);
    if (!have_ffprobe) {
        ffprobe[0] = 0;
        /* ffprobe in the folder of the found ffmpeg */
        wchar_t dir[VEDIT_PATH], p[VEDIT_PATH];
        if (have_ffmpeg && path_parent(ffmpeg, dir, VEDIT_PATH) && path_join(p, VEDIT_PATH, dir, L"ffprobe.exe") &&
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
    if (!ffprobe || !ffprobe[0]) { set_err(err, cap, "Conqueror did not find ffmpeg."); return false; }
    if (!path || !path[0] || wcslen(path) >= VEDIT_PATH) { set_err(err, cap, "Conqueror could not read this video."); return false; }

    wchar_t api[VEDIT_PATH + 8];
    path_for_api(api, COUNT(api), path);
    PlatStat st;
    if (!plat_stat(api, &st) || (st.attrs & PLAT_ATTR_DIRECTORY)) {
        set_err(err, cap, "Conqueror could not read this video.");
        return false;
    }

    const wchar_t *argv[] = {
        L"-v", L"error", L"-protocol_whitelist", L"file",
        L"-show_entries",
        L"format=format_name,start_time,duration:stream=index,codec_type,codec_name,duration,width,height,pix_fmt,"
        L"r_frame_rate,time_base,sample_rate,channels:stream_side_data=rotation",
        L"-of", L"flat", api
    };
    Text t = { .limit = 1 << 20 };
    char tail[512];
    int rc = vedit_run(ffprobe, argv, COUNT(argv), NULL, text_add, &t, stop, tail, (int)sizeof tail);
    bool ok = false;
    if (rc != 0 || t.bad || !t.p) {
        set_err(err, cap, "Conqueror could not read this video.");
    } else if (!vedit_parse_source(t.p, out)) {
        set_err(err, cap, "This file has no video.");
    } else if (out->duration_us <= 0) {
        set_err(err, cap, "Conqueror could not read this video.");
    } else {
        wcscpy(out->path, path);
        out->size = st.size;
        out->mtime = st.written;
        out->keys = NULL;
        ok = true;
    }
    free(t.p);
    return ok;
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

bool vedit_caps(const wchar_t *ffmpeg, VeditCaps *out) {
    memset(out, 0, sizeof *out);
    if (!ffmpeg || !ffmpeg[0] || wcslen(ffmpeg) >= VEDIT_PATH) return false;
    plat_lock(&caps_lock);
    bool kept = caps_for[0] && !wcscmp(caps_for, ffmpeg);
    if (kept) *out = caps_kept;
    plat_unlock(&caps_lock);
    if (kept) return true;

    const wchar_t *argv[] = { L"-hide_banner", L"-encoders" };
    Text t = { .limit = 1 << 20 };
    int rc = vedit_run(ffmpeg, argv, COUNT(argv), NULL, text_add, &t, NULL, NULL, 0);
    bool ok = rc == 0 && !t.bad && t.p;
    if (ok) {
        vedit_parse_encoders(t.p, out);
        plat_lock(&caps_lock);
        wcscpy(caps_for, ffmpeg);
        caps_kept = *out;
        plat_unlock(&caps_lock);
    }
    free(t.p);
    return ok;
}
