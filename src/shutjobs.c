/* shutjobs.c: see shutjobs.h. */
#include "shutjobs.h"

#include <stdio.h>
#include <string.h>

bool shut_how(const char *word, PlatEnd *how) {
    static const char *const v[] = { "off", "restart", "signout" };
    if (!word || !word[0]) { *how = PLAT_END_OFF; return true; }
    for (int i = 0; i < 3; i++) if (!strcmp(word, v[i])) { *how = (PlatEnd)i; return true; }
    return false;
}

static void count(ShutFlow *f) { f->state = SHUT_COUNT; f->deadline = 0; }

void shut_begin(ShutFlow *f, const DiskTasks *l, PlatEnd how, bool ask, int64_t now) {
    memset(f, 0, sizeof *f);
    f->how = how;
    for (int i = 0; i < l->n && f->n < TASK_MOST; i++) if (task_due_off(&l->v[i], now)) snprintf(f->id[f->n++], sizeof *f->id, "%s", l->v[i].id);
    if (ask) f->state = SHUT_ASK;
    else if (f->n) f->state = SHUT_RUN;
    else count(f);
}
void shut_yes(ShutFlow *f) {
    if (f->state != SHUT_ASK) return;
    if (f->n) f->state = SHUT_RUN; else count(f);
}
const char *shut_job(const ShutFlow *f) { return f->state == SHUT_RUN && f->at < f->n ? f->id[f->at] : NULL; }
void shut_done(ShutFlow *f) {
    if (f->state != SHUT_RUN) return;
    if (++f->at >= f->n) count(f);
}
void shut_fail(ShutFlow *f, const char *name, const char *why) {
    if (f->state != SHUT_RUN) return;
    f->state = SHUT_FAILED;
    snprintf(f->why, sizeof f->why, "%s: %s", name, why);
}
void shut_block(ShutFlow *f, const char *why) {
    if (!why || f->state != SHUT_COUNT) return;
    f->state = SHUT_FAILED;
    snprintf(f->why, sizeof f->why, "%s", why);
}
int shut_tick(ShutFlow *f, double clock, ShutEnd end) {
    if (f->state != SHUT_COUNT) return 0;
    if (f->deadline == 0) f->deadline = clock + SHUT_COUNT_SECONDS;
    double left = f->deadline - clock;
    if (left > 0) return (int)left + (left > (int)left);
    if (left < -SHUT_LATE_SECONDS) {
        f->state = SHUT_FAILED;
        snprintf(f->why, sizeof f->why, "This PC was asleep during the countdown, so it stays on.");
    } else if (end(f->how)) f->state = SHUT_ENDED;
    else {
        f->state = SHUT_FAILED;
        snprintf(f->why, sizeof f->why, "%s", f->how == PLAT_END_SIGNOUT ? "Couldn't sign out." : f->how == PLAT_END_RESTART ? "Couldn't restart this PC." : "Couldn't turn off this PC.");
    }
    return 0;
}
void shut_cancel(ShutFlow *f) {
    if (f->state == SHUT_ASK || shut_active(f)) f->state = SHUT_CANCELLED;
}
bool shut_active(const ShutFlow *f) { return f->state == SHUT_RUN || f->state == SHUT_COUNT; }

const char *shut_title(PlatEnd how) {
    return how == PLAT_END_SIGNOUT ? "Back up, then sign out" : how == PLAT_END_RESTART ? "Back up, then restart" : "Back up, then turn off";
}
const char *shut_count_text(PlatEnd how) {
    return how == PLAT_END_SIGNOUT ? "Conqueror signs you out" : how == PLAT_END_RESTART ? "This PC restarts" : "This PC turns off";
}
