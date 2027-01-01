/* vis_feed.c: the sample reader of the visualiser (docs/plans/m4-audio-visualiser.md, decision 3 and section 2.3).
 *
 * One worker thread, one lock and one condition. The lock guards the ring, the positions and the requests. The
 * worker holds it only to copy a chunk and to read the requests, never in open, read or close of the source. Each
 * start request and each new source gets a new generation number: the worker drops a chunk of an old generation.
 *
 * The ffmpeg source starts ffmpeg.exe (no window, in a job object that ends it with this process). Its priority is
 * normal: with a lower one it gets no processor time while a build uses all cores, and the visualiser stays still. The
 * child gets three handles only (plat_launch_helper, as src/vedit/run.c does): NUL as standard input, a pipe of 64 KB
 * as standard output, and NUL as standard error. */
#include "../plat/plat_text.h"
#include "vis_feed.h"
#include "vis_dsp.h"
#include "plat_file.h"
#include "plat_launch.h"
#include "plat_proc.h"
#include "plat_sync.h"
#include "plat_time.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>

#define RING_MASK (VIS_FEED_RING - 1)
typedef char vis_ring_is_power_of_two[(VIS_FEED_RING & RING_MASK) == 0 ? 1 : -1];

struct VisFeed {
    PlatLock lock;
    PlatCond cond;
    PlatThread *thread;
    PlatAtomic refs;              /* the owner and the worker */
    int rate;
    int16_t *ring;
    int64_t ring_start, ring_end; /* sample indexes: the ring holds [ring_start, ring_end) */
    int64_t play;                 /* the play position, a sample index */
    VisSource src, next_src;
    bool src_change;              /* next_src waits for the worker */
    bool needs_close;             /* src was opened: close it before the next open */
    bool quit, paused, in_read, want, waiting;
    int64_t want_at;              /* the start that the worker must make */
    uint32_t gen;
    uint64_t last_open_ms;
    bool opened_once;
    VisFeedState state;
    int opens, closes, restarts;
    int64_t samples_read, max_ahead;
};

static void release(VisFeed *f) {
    if (plat_atomic_dec(&f->refs) != 0) return;
    free(f->ring);
    free(f);
}

static int64_t lead(const VisFeed *f, int64_t p) {
    int64_t at = p - (int64_t)(VIS_FEED_LEAD * f->rate);
    return at < 0 ? 0 : at;
}

static void wait_cond(VisFeed *f, uint32_t ms) {
    f->waiting = true;
    plat_cond_wait(&f->cond, &f->lock, ms);
    f->waiting = false;
}

/* Lock held. A new start at p - VIS_FEED_LEAD. A read that runs now stops (the source is cancelled). */
static void request(VisFeed *f, int64_t p) {
    f->want = true;
    f->want_at = lead(f, p);
    f->gen++;
    f->restarts++;
    if (f->in_read && f->src.cancel) f->src.cancel(f->src.self);
    plat_cond_wake_all(&f->cond);
}

/* Lock held. True when the play position p needs a new start (prev: the position before). */
static bool needs_start(const VisFeed *f, int64_t p, int64_t prev) {
    if (f->state == VIS_FEED_FAILED) {   /* try again only after a seek */
        int64_t jump = p > prev ? p - prev : prev - p;
        return jump > 2 * (int64_t)f->rate;
    }
    if (f->state == VIS_FEED_ENDED && p >= f->ring_start) return false;   /* after the end: zeros */
    if (p < f->ring_start) return true;
    /* Only a seek makes a new start after the ring. A source that is late (a busy PC) is never stopped for that: it reads much faster than the song plays. */
    return p > f->ring_end + (int64_t)(VIS_FEED_RESTART * f->rate) && p - prev > 2 * (int64_t)f->rate;
}

static void append(VisFeed *f, const int16_t *s, int n, int64_t play_at) {
    for (int i = 0; i < n; i++) f->ring[(f->ring_end + i) & RING_MASK] = s[i];
    f->ring_end += n;
    if (f->ring_end - f->ring_start > VIS_FEED_RING) f->ring_start = f->ring_end - VIS_FEED_RING;
    if (f->ring_end - play_at > f->max_ahead) f->max_ahead = f->ring_end - play_at;
}

static unsigned worker(void *arg) {
    VisFeed *f = arg;
    int16_t *chunk = malloc(sizeof(int16_t) * VIS_FEED_CHUNK);
    plat_lock(&f->lock);
    while (!f->quit) {
        if (f->src_change) {   /* a new file: close and free the old source */
            VisSource old = f->src;
            bool close_old = f->needs_close;
            f->src = f->next_src;
            memset(&f->next_src, 0, sizeof f->next_src);
            f->src_change = false;
            f->needs_close = false;
            f->ring_start = f->ring_end = 0;
            f->state = f->src.read ? VIS_FEED_STARTING : VIS_FEED_NONE;
            f->want = f->src.read != NULL;
            f->want_at = lead(f, f->play);
            plat_cond_wake_all(&f->cond);
            plat_unlock(&f->lock);
            if (close_old && old.close) old.close(old.self);
            if (old.free) old.free(old.self);
            plat_lock(&f->lock);
            if (close_old) f->closes++;
            continue;
        }
        if (!f->src.read || f->paused || !chunk) {
            wait_cond(f, PLAT_FOREVER);
            continue;
        }
        if (f->want) {   /* a start: at most one in VIS_FEED_GAP_MS, at the newest position */
            uint64_t now = plat_ticks_ms();
            if (f->opened_once && now - f->last_open_ms < VIS_FEED_GAP_MS) {
                wait_cond(f, (uint32_t)(VIS_FEED_GAP_MS - (now - f->last_open_ms)));
                continue;
            }
            int64_t at = f->want_at;
            uint32_t gen = f->gen;
            bool close_old = f->needs_close;
            VisSource s = f->src;
            f->want = false;
            f->needs_close = true;
            f->last_open_ms = now;
            f->opened_once = true;
            f->ring_start = f->ring_end = at;
            f->state = VIS_FEED_STARTING;
            plat_cond_wake_all(&f->cond);
            plat_unlock(&f->lock);
            if (close_old && s.close) s.close(s.self);
            bool ok = s.open && s.open(s.self, (double)at / f->rate);
            plat_lock(&f->lock);
            if (close_old) f->closes++;
            f->opens++;
            if (!ok && gen == f->gen) {
                f->state = VIS_FEED_FAILED;
                plat_cond_wake_all(&f->cond);
            }
            continue;
        }
        if ((f->state == VIS_FEED_STARTING || f->state == VIS_FEED_RUNNING) &&
            f->ring_end < f->play + (int64_t)(VIS_FEED_AHEAD * f->rate)) {
            uint32_t gen = f->gen;
            int64_t play_at = f->play;
            VisSource s = f->src;
            f->in_read = true;
            plat_unlock(&f->lock);
            int n = s.read(s.self, chunk, VIS_FEED_CHUNK);
            plat_lock(&f->lock);
            f->in_read = false;
            if (n > 0) f->samples_read += n;
            if (gen != f->gen || f->quit || f->src_change || f->want) continue;   /* old samples: drop them */
            if (n > 0) {
                append(f, chunk, n > VIS_FEED_CHUNK ? VIS_FEED_CHUNK : n, play_at);
                f->state = VIS_FEED_RUNNING;
            } else {
                f->state = n == 0 ? VIS_FEED_ENDED : VIS_FEED_FAILED;
            }
            plat_cond_wake_all(&f->cond);
            continue;
        }
        wait_cond(f, PLAT_FOREVER);
    }
    VisSource s = f->src, next = f->next_src;
    bool close_s = f->needs_close;
    memset(&f->src, 0, sizeof f->src);
    memset(&f->next_src, 0, sizeof f->next_src);
    f->needs_close = false;
    plat_unlock(&f->lock);
    if (close_s && s.close) s.close(s.self);
    if (s.free) s.free(s.self);
    if (next.free) next.free(next.self);
    plat_lock(&f->lock);
    if (close_s) f->closes++;
    plat_unlock(&f->lock);
    free(chunk);
    release(f);
    return 0;
}

VisFeed *vis_feed_new(int rate) {
    VisFeed *f = calloc(1, sizeof *f);
    if (!f) return NULL;
    f->rate = rate > 0 ? rate : VIS_RATE;
    f->ring = malloc(sizeof(int16_t) * VIS_FEED_RING);
    plat_lock_init(&f->lock);
    plat_cond_init(&f->cond);
    f->refs = 2;
    if (f->ring) f->thread = plat_thread_start(worker, f);
    if (!f->thread) {
        free(f->ring);
        free(f);
        return NULL;
    }
    return f;
}

void vis_feed_open(VisFeed *f, VisSource src) {
    if (!f) {
        if (src.free) src.free(src.self);
        return;
    }
    plat_lock(&f->lock);
    VisSource drop = f->next_src;   /* a source that the worker did not take yet: it was never opened */
    bool had = f->src_change;
    f->next_src = src;
    f->src_change = true;
    f->want = false;
    f->gen++;
    if (f->in_read && f->src.cancel) f->src.cancel(f->src.self);
    plat_cond_wake_all(&f->cond);
    plat_unlock(&f->lock);
    if (had && drop.free) drop.free(drop.self);
}

void vis_feed_set_time(VisFeed *f, double t) {
    if (!f) return;
    int64_t p = t > 0 ? (int64_t)(t * f->rate + 0.5) : 0;
    plat_lock(&f->lock);
    int64_t prev = f->play;
    f->play = p;
    if (f->src.read && !f->src_change && !f->quit) {
        if (f->want) f->want_at = lead(f, p);   /* a drag: the newest position only */
        else if (needs_start(f, p, prev)) request(f, p);
    }
    if (f->waiting) plat_cond_wake_all(&f->cond);
    plat_unlock(&f->lock);
}

int vis_feed_window(VisFeed *f, double t, float *out, int n) {
    if (!f || !out || n <= 0) return 0;
    int64_t c = (int64_t)(t * f->rate + (t >= 0 ? 0.5 : -0.5)), start = c - n / 2;
    int real = 0;
    plat_lock(&f->lock);
    for (int i = 0; i < n; i++) {
        int64_t idx = start + i;
        if (idx >= f->ring_start && idx < f->ring_end) {
            out[i] = (float)f->ring[idx & RING_MASK] / 32768.0f;
            real++;
        } else {
            out[i] = 0;
        }
    }
    plat_unlock(&f->lock);
    return real;
}

void vis_feed_pause(VisFeed *f, bool paused) {
    if (!f) return;
    plat_lock(&f->lock);
    f->paused = paused;
    plat_cond_wake_all(&f->cond);
    plat_unlock(&f->lock);
}

bool vis_feed_wait(VisFeed *f, double t, uint32_t ms) {
    if (!f) return false;
    int64_t c = (int64_t)(t * f->rate + (t >= 0 ? 0.5 : -0.5));
    int64_t lo = c - VIS_FFT_N / 2, hi = c + VIS_FFT_N / 2;
    if (lo < 0) lo = 0;
    uint64_t deadline = plat_ticks_ms() + ms;
    bool result = false;
    plat_lock(&f->lock);
    for (;;) {
        if (!f->src_change && !f->want) {
            if (!f->src.read) break;
            if (lo >= f->ring_start && hi <= f->ring_end) { result = true; break; }
            if (f->state == VIS_FEED_ENDED) { result = true; break; }   /* the end is before t */
            if (f->state == VIS_FEED_FAILED) break;
        }
        uint64_t now = plat_ticks_ms();
        if (now >= deadline) break;
        plat_cond_wait(&f->cond, &f->lock, (uint32_t)(deadline - now));
    }
    plat_unlock(&f->lock);
    return result;
}

VisFeedInfo vis_feed_info(VisFeed *f) {
    VisFeedInfo i;
    memset(&i, 0, sizeof i);
    if (!f) return i;
    plat_lock(&f->lock);
    i.state = f->state;
    i.opens = f->opens;
    i.closes = f->closes;
    i.restarts = f->restarts;
    i.samples_read = f->samples_read;
    i.ring_size = VIS_FEED_RING;
    i.ring_start = (double)f->ring_start / f->rate;
    i.ring_end = (double)f->ring_end / f->rate;
    i.max_ahead = f->max_ahead;
    i.paused = f->paused;
    plat_unlock(&f->lock);
    return i;
}

void vis_feed_free(VisFeed *f) {
    if (!f) return;
    plat_lock(&f->lock);
    f->quit = true;
    if (f->in_read && f->src.cancel) f->src.cancel(f->src.self);
    plat_cond_wake_all(&f->cond);
    plat_unlock(&f->lock);
    /* A source that does not return from read keeps the worker: then the worker frees the feed when it ends. */
    plat_thread_join(f->thread, 1500);
    plat_thread_free(f->thread);
    release(f);
}

/* ---- the ffmpeg source --------------------------------------------------------------------------------------- */

#define PIPE_SIZE 65536
#define PATH_CAP 32768

static void (*g_on_start)(void *user, uint32_t pid);
static void *g_on_start_user;

void vis_ffmpeg_on_start(void (*fn)(void *user, uint32_t pid), void *user) {
    g_on_start = fn;
    g_on_start_user = user;
}

typedef struct FfSource {
    wchar_t *exe, *file;
    int stream, rate;
    PlatProc *proc;
    PlatFile *out;
    PlatAtomic cancelled;
    int64_t produced;             /* samples since the open */
    bool have_odd;                /* a read ended in the middle of a sample */
    uint8_t odd;
} FfSource;

/* Appends one argument with the quoting rules of the Windows command line (the rules of win_arg_append in
 * src/util.c: a quote for an empty argument or one with a space, a tab or a quote; backslashes doubled before a
 * quote). */
bool vis_arg_append(wchar_t *cmd, int cap, int *n, const wchar_t *arg) {
    int k = *n;
    bool quote = !*arg || wcspbrk(arg, L" \t\"") != NULL;
    if (k && k < cap) cmd[k++] = L' ';
    if (quote && k < cap) cmd[k++] = L'"';
    for (const wchar_t *p = arg;; p++) {
        int slashes = 0;
        while (*p == L'\\') { p++; slashes++; }
        int times = !*p ? (quote ? slashes * 2 : slashes) : *p == L'"' ? slashes * 2 + 1 : slashes;
        for (int i = 0; i < times && k < cap; i++) cmd[k++] = L'\\';
        if (!*p) break;
        if (k < cap) cmd[k++] = *p;
    }
    if (quote && k < cap) cmd[k++] = L'"';
    if (k >= cap) return false;
    cmd[k] = 0;
    *n = k;
    return true;
}

static wchar_t *make_cmdline(const FfSource *s, double start) {
    int cap = (int)(wcslen(s->exe) + wcslen(s->file)) * 2 + 512;
    wchar_t *cl = malloc(sizeof(wchar_t) * (size_t)cap);
    if (!cl) return NULL;
    wchar_t ss[48], map[32], ar[16];
    long long ms = (long long)(start * 1000 + 0.5);
    if (ms < 0) ms = 0;
    swprintf(ss, 48, L"%lld.%03d", ms / 1000, (int)(ms % 1000));
    if (s->stream >= 0) swprintf(map, 32, L"0:%d", s->stream);
    else wcscpy(map, L"0:a:0");
    swprintf(ar, 16, L"%d", s->rate);
    const wchar_t *args[] = { s->exe, L"-nostdin", L"-hide_banner", L"-loglevel", L"error", L"-protocol_whitelist",
                              L"file,pipe", L"-ss", ss, L"-i", s->file, L"-map", map, L"-vn", L"-sn", L"-dn",
                              L"-ac", L"1", L"-ar", ar, L"-f", L"s16le", L"-" };
    int n = 0;
    cl[0] = 0;
    for (size_t i = 0; i < sizeof args / sizeof args[0]; i++) {
        if (!vis_arg_append(cl, cap, &n, args[i])) {
            free(cl);
            return NULL;
        }
    }
    return cl;
}

static bool ff_open(void *self, double start) {
    FfSource *s = self;
    plat_atomic_set(&s->cancelled, 0);
    s->produced = 0;
    s->have_odd = false;
    wchar_t *cl = make_cmdline(s, start);
    PlatFile *rd = NULL, *wr = NULL, *in = NULL, *err = NULL;
    bool ok = cl && plat_pipe(&rd, &wr, PIPE_SIZE, false, true);
    if (ok) {
        in = plat_file_open(PL("NUL"), PLAT_OPEN_READ | PLAT_SHARE_READ | PLAT_SHARE_WRITE | PLAT_OPEN_INHERIT);
        err = plat_file_open(PL("NUL"), PLAT_OPEN_WRITE | PLAT_SHARE_READ | PLAT_SHARE_WRITE | PLAT_OPEN_INHERIT);
        ok = in && err;
    }
    PlatProc *proc = NULL;
    if (ok) {
        PlatProcSpec spec = { .exe = s->exe, .cmdline = cl,
                              .flags = PLAT_PROC_NO_WINDOW | PLAT_PROC_KILL_ON_CLOSE | PLAT_PROC_INHERIT,
                              .std_in = in, .std_out = wr, .std_err = err };
        bool create_failed = false;
        proc = plat_launch_helper(&spec, &create_failed);
        ok = proc != NULL;
    }
    /* Only the child keeps the write end now: the pipe breaks when it ends. */
    if (wr) plat_file_close(wr);
    if (in) plat_file_close(in);
    if (err) plat_file_close(err);
    free(cl);
    if (!ok) {
        if (rd) plat_file_close(rd);
        return false;
    }
    s->proc = proc;
    s->out = rd;
    if (g_on_start) g_on_start(g_on_start_user, plat_proc_id(proc));
    return true;
}

/* The pipe ended: the end of the file, or a failure when ffmpeg gave no sample and an error code. */
static int ff_end(FfSource *s) {
    if (plat_atomic_get(&s->cancelled)) return -1;
    plat_wait(s->proc, 2000);
    uint32_t code = 0;
    if (!plat_proc_exit_code(s->proc, &code)) return s->produced ? 0 : -1;
    return code != 0 && s->produced == 0 ? -1 : 0;
}

static int ff_read(void *self, int16_t *out, int max) {
    FfSource *s = self;
    if (!s->out || !s->proc || max <= 0) return -1;
    uint8_t *bytes = (uint8_t *)out;
    uint32_t cap = (uint32_t)max * 2, have = 0;
    if (s->have_odd) {
        bytes[0] = s->odd;
        have = 1;
        s->have_odd = false;
    }
    while (have < 2) {
        uint32_t got = 0;
        bool ok = plat_file_read(s->out, bytes + have, cap - have, &got);
        if (plat_atomic_get(&s->cancelled)) return -1;
        if (!ok || got == 0) return ff_end(s);
        have += got;
    }
    if (have & 1) {
        s->odd = bytes[have - 1];
        s->have_odd = true;
    }
    int n = (int)(have / 2);
    s->produced += n;
    return n;
}

static void ff_cancel(void *self) {
    FfSource *s = self;
    plat_atomic_set(&s->cancelled, 1);
    if (s->proc) plat_proc_kill(s->proc, 1);
    if (s->out) plat_file_cancel_io(s->out);
}

static void ff_close(void *self) {
    FfSource *s = self;
    if (s->proc) {
        uint32_t code;
        if (!plat_proc_exit_code(s->proc, &code)) plat_proc_kill(s->proc, 1);
        plat_wait(s->proc, 1000);
        plat_proc_free(s->proc);   /* PLAT_PROC_KILL_ON_CLOSE: the process can not stay */
        s->proc = NULL;
    }
    if (s->out) {
        plat_file_close(s->out);
        s->out = NULL;
    }
}

static void ff_free(void *self) {
    FfSource *s = self;
    if (!s) return;
    ff_close(s);
    free(s->exe);
    free(s->file);
    free(s);
}

static wchar_t *wdup(const wchar_t *w) {
    size_t n = wcslen(w) + 1;
    wchar_t *p = malloc(n * sizeof(wchar_t));
    if (p) memcpy(p, w, n * sizeof(wchar_t));
    return p;
}

bool vis_ffmpeg_source(const wchar_t *file, int stream_index, int rate, VisSource *out) {
    memset(out, 0, sizeof *out);
    if (!file || !*file) return false;
    wchar_t *exe = malloc(sizeof(wchar_t) * PATH_CAP);
    if (!exe) return false;
    if (!vis_find_ffmpeg(exe, PATH_CAP)) {
        free(exe);
        return false;
    }
    FfSource *s = calloc(1, sizeof *s);
    if (s) {
        s->exe = wdup(exe);
        s->file = wdup(file);
    }
    free(exe);
    if (!s || !s->exe || !s->file) {
        if (s) { free(s->exe); free(s->file); free(s); }
        return false;
    }
    s->stream = stream_index;
    s->rate = rate > 0 ? rate : VIS_RATE;
    out->open = ff_open;
    out->read = ff_read;
    out->cancel = ff_cancel;
    out->close = ff_close;
    out->free = ff_free;
    out->self = s;
    return true;
}

/* ---- finding ffmpeg ------------------------------------------------------------------------------------------ */

static bool is_file(const wchar_t *p) {
    uint32_t a = plat_attrs(p);
    return a != PLAT_ATTR_INVALID && !(a & PLAT_ATTR_DIRECTORY);
}

static bool is_absolute(const wchar_t *d) {
    return plat_is_abs(d);
}

/* dir + "\ffmpeg.exe" into out when that file exists. */
static bool try_dir(const wchar_t *dir, size_t len, wchar_t *out, int cap) {
    static const wchar_t name[] = L"ffmpeg" PLAT_EXE;
    while (len && plat_is_sep(dir[len - 1])) len--;
    if (!len || len + 1 + wcslen(name) + 1 > (size_t)cap) return false;
    wmemcpy(out, dir, len);
    out[len] = PLAT_SEP;
    wcscpy(out + len + 1, name);
    return is_file(out);
}

/* The folder of a program: its folder ffmpeg first, as fs_tool_beside does. */
static bool try_app(const wchar_t *dir, size_t len, wchar_t *out, int cap) {
    static const wchar_t sub[] = PLAT_SEPW L"ffmpeg";
    wchar_t *in = malloc(sizeof(wchar_t) * len + sizeof sub);
    if (!in) return false;
    wmemcpy(in, dir, len);
    wcscpy(in + len, sub);
    bool found = try_dir(in, len + wcslen(sub), out, cap);
    free(in);
    return found || try_dir(dir, len, out, cap);
}

static bool same_name(const wchar_t *a, size_t n, const wchar_t *b) {
    if (wcslen(b) != n) return false;
    for (size_t i = 0; i < n; i++)
        if (towlower(a[i]) != towlower(b[i])) return false;
    return true;
}

bool vis_find_ffmpeg(wchar_t *out, int cap) {
    if (!out || cap < 2) return false;
    wchar_t *p = malloc(sizeof(wchar_t) * PATH_CAP);
    if (!p) return false;
    bool found = false;
    int n = plat_env_get(L"CONQUEROR_FFMPEG", p, PATH_CAP);
    if (n > 0 && n < PATH_CAP && n < cap && is_absolute(p) && is_file(p)) {
        wcscpy(out, p);
        found = true;
    }
    if (!found) {
        n = plat_exe_path(p, PATH_CAP);
        wchar_t *slash = n > 0 && n < PATH_CAP ? wcsrchr(p, PLAT_SEP) : NULL;
        if (slash) {
            size_t dir_len = (size_t)(slash - p);
            found = try_app(p, dir_len, out, cap);
            if (!found) {   /* the installed layout: <app>\player\ConquerorPlayer.exe and <app>\ffmpeg */
                *slash = 0;
                wchar_t *up = wcsrchr(p, PLAT_SEP);
                if (up && same_name(up + 1, wcslen(up + 1), L"player")) found = try_app(p, (size_t)(up - p), out, cap);
            }
        }
    }
    if (!found) {
        n = plat_env_get(L"PATH", p, PATH_CAP);
        if (n > 0 && n < PATH_CAP) {
            for (wchar_t *d = p; !found && *d;) {
                wchar_t *end = wcschr(d, PLAT_PATH_LIST[0]);
                size_t len = end ? (size_t)(end - d) : wcslen(d);
                wchar_t *dir = d;
                if (len >= 2 && dir[0] == L'"' && dir[len - 1] == L'"') dir++, len -= 2;
                wchar_t save = dir[len];
                dir[len] = 0;
                if (is_absolute(dir)) found = try_dir(dir, len, out, cap);   /* never the current folder */
                dir[len] = save;
                if (!end) break;
                d = end + 1;
            }
        }
    }
    free(p);
    if (!found) out[0] = 0;
    return found;
}
