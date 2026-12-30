/* loud.c: see loud.h. Lines of the file: "<hash of path, size and time> <gain in dB>", the newest at the end. */
#include "loud.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bare.h"
#include "opts.h"
#include "soundrule.h"
#include "store.h"
#include "vis_feed.h"
#include "../plat/plat.h"
#include "../plat/plat_launch.h"
#include "../plat/plat_proc.h"
#include "../plat/plat_sync.h"
#include "../plat/plat_text.h"

#define KEPT 6000
#define WAITING 4
#define REPORT (64 * 1024)
#define NO_GAIN 1000.0      /* silence, or a file that ffmpeg cannot read */

typedef struct Known { uint64_t key; double gain; bool now; } Known;   /* now: ffmpeg did not run, so the next start tries again */
typedef struct Job { uint64_t key; wchar_t *path; } Job;

static struct {
    bool ready, can, dirty;
    Known *v;
    int n;
    wchar_t exe[PLAT_PATH_MAX];
    PlatLock lock;
    PlatCond wake;
    PlatThread *thread;
    Job job[WAITING];
    uint64_t busy;
    Known done[WAITING * 2];
    int ndone;
    PlatProc *proc;
    PlatAtomic quit;
} L;

static uint64_t key_of(const char *path, uint64_t size, uint64_t written) {
    uint64_t h = 0xCBF29CE484222325ull;
    for (const unsigned char *c = (const unsigned char *)path; *c; c++) h = (h ^ *c) * 0x100000001B3ull;
    h = (h ^ size) * 0x100000001B3ull;
    h = (h ^ written) * 0x100000001B3ull;
    return h ? h : 1;
}

/* The report of ffmpeg about one song, for free(). */
static char *measure(const wchar_t *path) {
    const wchar_t *args[] = { L.exe, L"-nostdin", L"-hide_banner", L"-nostats", L"-loglevel", L"info", L"-protocol_whitelist", L"file,pipe", L"-i", path,
                              L"-map", L"0:a:0", L"-vn", L"-sn", L"-dn", L"-af", L"ebur128=peak=true:framelog=quiet", L"-f", L"null", L"-" };
    int cap = (int)(wcslen(L.exe) + wcslen(path)) * 2 + 512, n = 0;
    wchar_t *cl = malloc(sizeof *cl * (size_t)cap);
    char *text = malloc(REPORT + 1);
    PlatFile *rd = NULL, *wr = NULL, *nul = NULL, *in = NULL;
    bool ok = cl && text;
    for (size_t i = 0; ok && i < sizeof args / sizeof *args; i++) ok = vis_arg_append(cl, cap, &n, args[i]);
    ok = ok && plat_pipe(&rd, &wr, 1 << 16, false, true) &&
         (nul = plat_file_open(PL("NUL"), PLAT_OPEN_WRITE | PLAT_SHARE_READ | PLAT_SHARE_WRITE | PLAT_OPEN_INHERIT)) != NULL &&
         (in = plat_file_open(PL("NUL"), PLAT_OPEN_READ | PLAT_SHARE_READ | PLAT_SHARE_WRITE | PLAT_OPEN_INHERIT)) != NULL;   /* Windows takes each handle once */
    PlatProc *proc = NULL;
    if (ok) {
        PlatProcSpec spec = { .exe = L.exe, .cmdline = cl, .flags = PLAT_PROC_NO_WINDOW | PLAT_PROC_LOW_PRIORITY | PLAT_PROC_KILL_ON_CLOSE | PLAT_PROC_INHERIT,
                              .std_in = in, .std_out = nul, .std_err = wr };
        bool failed = false;
        proc = plat_launch_helper(&spec, &failed);
        ok = proc != NULL;
    }
    if (wr) plat_file_close(wr);
    if (nul) plat_file_close(nul);
    if (in) plat_file_close(in);
    free(cl);
    size_t have = 0;
    if (ok) {
        plat_lock(&L.lock);
        L.proc = proc;
        if (plat_atomic_get(&L.quit)) plat_proc_kill(proc, 1);
        plat_unlock(&L.lock);
        uint32_t got = 0;
        while (plat_file_read(rd, text + have, REPORT - (uint32_t)have, &got) && got) {
            have += got;
            if (have > REPORT - 4096) { memmove(text, text + have / 2, have - have / 2); have -= have / 2; }   /* the summary is at the end */
        }
        plat_lock(&L.lock);
        L.proc = NULL;
        plat_unlock(&L.lock);
        plat_proc_free(proc);
    }
    if (rd) plat_file_close(rd);
    if (text) text[have] = 0;
    if (!ok) { free(text); return NULL; }
    return text;
}

static unsigned run(void *arg) {
    (void)arg;
    plat_lock(&L.lock);
    while (!plat_atomic_get(&L.quit)) {
        if (!L.job[0].path) { plat_cond_wait(&L.wake, &L.lock, PLAT_FOREVER); continue; }
        Job j = L.job[0];
        memmove(L.job, L.job + 1, sizeof L.job - sizeof *L.job);
        L.job[WAITING - 1] = (Job){ 0 };
        L.busy = j.key;
        plat_unlock(&L.lock);
        char *report = measure(j.path);
        double lufs = 0, peak = 0, gain = report && loud_read(report, &lufs, &peak) ? loud_gain(lufs, peak) : NO_GAIN;
        bool ran = report && strstr(report, "Summary:");
        free(report);
        free(j.path);
        plat_lock(&L.lock);
        L.busy = 0;
        if (!plat_atomic_get(&L.quit) && L.ndone < WAITING * 2) L.done[L.ndone++] = (Known){ j.key, gain, !ran };
        bare_wake();
    }
    plat_unlock(&L.lock);
    return 0;
}

static void start(void) {
    if (L.ready) return;
    L.ready = true;
    L.can = vis_find_ffmpeg(L.exe, PLAT_PATH_MAX);
    L.v = malloc(sizeof *L.v * KEPT);
    wchar_t file[PLAT_PATH_MAX];
    char *text = L.v && !store_is_private() && opts_state_file(L"player-loudness.txt", file) ? store_read(file, 1 << 20, NULL) : NULL;
    for (char *s = text; s && *s && L.n < KEPT;) {
        char *end;
        uint64_t key = strtoull(s, &end, 16);
        double gain = strtod(end, NULL);
        if (key && (gain == NO_GAIN || (gain >= -24 && gain <= 12))) L.v[L.n++] = (Known){ key, gain };
        s += strcspn(s, "\n");
        if (*s) s++;
    }
    free(text);
}

static void collect(void) {
    plat_lock(&L.lock);
    for (int i = 0; i < L.ndone && L.v; i++) {
        if (L.n == KEPT) { memmove(L.v, L.v + KEPT / 4, sizeof *L.v * (KEPT - KEPT / 4)); L.n -= KEPT / 4; }
        L.v[L.n++] = L.done[i];
        L.dirty = true;
    }
    L.ndone = 0;
    plat_unlock(&L.lock);
}

bool loud_can(void) { start(); return L.can && L.v; }

bool loud_of(const char *path, uint64_t size, uint64_t written, bool soon, double *gain) {
    if (!loud_can()) return false;
    collect();
    uint64_t key = key_of(path, size, written);
    for (int i = L.n - 1; i >= 0; i--)
        if (L.v[i].key == key) { *gain = L.v[i].gain == NO_GAIN ? 0 : L.v[i].gain; return true; }
    plat_lock(&L.lock);
    bool asked = L.busy == key;
    for (int i = 0; i < WAITING; i++) asked = asked || (L.job[i].path && L.job[i].key == key);
    int cap = (int)strlen(path) + 1;
    wchar_t *w = asked ? NULL : malloc(sizeof *w * (size_t)cap);
    if (w && plat_utf8_to_utf16(path, -1, w, cap) > 0) {
        if (!L.thread) L.thread = plat_thread_start(run, NULL);
        int at = 0;
        while (!soon && at < WAITING - 1 && L.job[at].path) at++;
        free(L.job[WAITING - 1].path);
        memmove(L.job + at + 1, L.job + at, sizeof *L.job * (size_t)(WAITING - 1 - at));
        L.job[at] = (Job){ key, w };
        plat_cond_wake(&L.wake);
    } else free(w);
    plat_unlock(&L.lock);
    return false;
}

void loud_stop(void) {
    if (!L.ready) return;
    plat_lock(&L.lock);
    plat_atomic_set(&L.quit, 1);
    if (L.proc) plat_proc_kill(L.proc, 1);
    plat_cond_wake(&L.wake);
    plat_unlock(&L.lock);
    if (L.thread) { plat_thread_join(L.thread, 2000); plat_thread_free(L.thread); L.thread = NULL; }
    collect();
    wchar_t file[PLAT_PATH_MAX];
    size_t cap = (size_t)L.n * 32 + 1, n = 0;
    char *text = L.dirty && !store_is_private() && opts_state_file(L"player-loudness.txt", file) ? malloc(cap) : NULL;
    if (!text) return;
    for (int i = 0; i < L.n; i++) if (!L.v[i].now) n += (size_t)snprintf(text + n, cap - n, "%016" PRIx64 " %.2f\n", L.v[i].key, L.v[i].gain);
    store_write(file, text, n);
    free(text);
}
