/* games_play.c: see games_play.h. */
#include "games_play.h"
#include "util.h"
#include "plat/plat.h"

#include <stdio.h>
#include <string.h>

#define GAMES 8
#define FIRST_MS 180000u     /* a launcher can need this long before the game runs */
#define GONE_MS 30000u       /* a game can close its first program and start a second one */
#define TELL_SECONDS 60u     /* save the time each minute, so a crash loses little */

typedef struct Playing {
    char key[1024 * 3];
    wchar_t dir[1024];
    wchar_t exe[1024];       /* "": each program of dir counts */
    bool used, runs, seen, ended;
    uint64_t at;             /* the last look that found it, or the start */
    uint32_t ms;             /* counted and not taken */
} Playing;

static uint32_t step_ms = 5000;

static struct {
    PlatLock lock;
    Playing v[GAMES];
    PlatEvent *stop;
    PlatThread *th;
    bool works;              /* under the lock: the thread takes new games */
    void (*wake)(void);
} P;

static unsigned watch(void *arg) {
    (void)arg;
    uint64_t last = plat_ticks_ms();
    while (!plat_wait(P.stop, step_ms)) {
        uint64_t now = plat_ticks_ms(), step = now - last;
        last = now;
        if (step > step_ms * 3 + 10000) step = step_ms;   /* the PC slept */
        bool tell = false;
        for (int i = 0; i < GAMES; i++) {
            wchar_t dir[1024], exe[1024];
            plat_lock(&P.lock);
            bool look = P.v[i].used && !P.v[i].ended;
            wcscpy(dir, P.v[i].dir);
            wcscpy(exe, P.v[i].exe);
            plat_unlock(&P.lock);
            if (!look) continue;
            bool runs = exe[0] ? plat_proc_runs(exe) : plat_proc_runs_in(dir);
            plat_lock(&P.lock);
            Playing *p = &P.v[i];
            if (runs) {
                if (p->runs) p->ms += (uint32_t)step;
                p->seen = true;
                p->at = now;
            } else if (now > p->at && now - p->at > (p->seen ? GONE_MS : FIRST_MS)) p->ended = true;   /* a start can set `at` after `now` */
            if (p->runs != runs || p->ended || p->ms >= TELL_SECONDS * 1000) tell = true;
            p->runs = runs;
            plat_unlock(&P.lock);
        }
        if (tell && P.wake) P.wake();
        plat_lock(&P.lock);
        bool any = false;
        for (int i = 0; i < GAMES; i++) any |= P.v[i].used && !P.v[i].ended;
        if (!any) P.works = false;
        plat_unlock(&P.lock);
        if (!any) break;
    }
    return 0;
}

void games_play_every(uint32_t ms) { step_ms = ms; }

void games_play_start(const char *key, const wchar_t *dir, const wchar_t *exe, void (*wake)(void)) {
    if (!key || !dir || strlen(key) >= sizeof P.v[0].key || wcslen(dir) >= countof(P.v[0].dir)) return;
    if (exe && wcslen(exe) >= countof(P.v[0].exe)) return;
    if (!P.stop && !(P.stop = plat_event_new(true, false))) return;
    plat_lock(&P.lock);
    Playing *p = NULL;
    for (int i = 0; i < GAMES && !p; i++) if (P.v[i].used && !strcmp(P.v[i].key, key)) p = &P.v[i];
    for (int i = 0; i < GAMES && !p; i++)
        if (!P.v[i].used) { p = &P.v[i]; memset(p, 0, sizeof *p); p->used = true; }
    if (p) {
        strcpy(p->key, key);
        wcscpy(p->dir, dir);
        wcscpy(p->exe, exe ? exe : L"");
        p->ended = false;
        p->at = plat_ticks_ms();
        if (!p->runs) p->seen = false;
    }
    P.wake = wake;
    bool begin = p && !P.works;
    if (begin) P.works = true;
    plat_unlock(&P.lock);
    if (!begin) return;
    if (P.th) { plat_thread_join(P.th, PLAT_FOREVER); plat_thread_free(P.th); }   /* it left its loop */
    P.th = plat_thread_start(watch, NULL);
    if (!P.th) P.works = false;
}

bool games_play_runs(const char *key) {
    bool runs = false;
    plat_lock_shared(&P.lock);
    for (int i = 0; i < GAMES; i++) runs |= P.v[i].used && P.v[i].runs && !strcmp(P.v[i].key, key);
    plat_unlock_shared(&P.lock);
    return runs;
}

bool games_play_take(char *key, int cap, uint32_t *seconds) {
    bool got = false;
    plat_lock(&P.lock);
    for (int i = 0; i < GAMES && !got; i++) {
        Playing *p = &P.v[i];
        if (!p->used) continue;
        if (p->ms >= 1000 && (p->ended || p->ms >= TELL_SECONDS * 1000 || !P.works)) {
            snprintf(key, (size_t)cap, "%s", p->key);
            *seconds = p->ms / 1000;
            p->ms %= 1000;
            got = true;
        }
        if (p->ended && p->ms < 1000) p->used = false;
    }
    plat_unlock(&P.lock);
    return got;
}

void games_play_quit(void) {
    if (P.stop) plat_event_set(P.stop);
    if (P.th) { plat_thread_join(P.th, PLAT_FOREVER); plat_thread_free(P.th); P.th = NULL; }
    plat_lock(&P.lock);
    P.works = false;         /* games_play_take now gives also a part of a minute */
    plat_unlock(&P.lock);
}
