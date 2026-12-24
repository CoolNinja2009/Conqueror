/* test_shutjobs.c: "Back up, then turn off" (src/shutjobs.c). The function that ends the session is a false one here. */
#include "test.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "disk_tasks.h"
#include "shutjobs.h"

#define CHECK_INT(a, b) CHECK((long long)(a) == (long long)(b))

static int ends;
static PlatEnd ended;
static bool refuse;
static bool false_end(PlatEnd how) { ends++; ended = how; return !refuse; }

static void job(DiskTasks *l, const char *id, TaskWhen when, TaskResult r, int64_t last) {
    DiskTask *t = &l->v[l->n++];
    memset(t, 0, sizeof *t);
    snprintf(t->id, sizeof t->id, "%s", id);
    t->when = when;
    t->result = r;
    t->last = last;
}
#define NOW 1798000000000ll
static DiskTask v[8];
static DiskTasks jobs(void) {
    DiskTasks l = { v, 0 };
    job(&l, "00000000000000a1", TASK_SHUTDOWN, TASK_NEVER, 0);
    job(&l, "00000000000000a2", TASK_DAILY, TASK_FAILED, 0);                 /* another kind: never */
    job(&l, "00000000000000a3", TASK_SHUTDOWN, TASK_GOOD, NOW - 60000);      /* a good one a minute ago */
    job(&l, "00000000000000a4", TASK_SHUTDOWN, TASK_PART, NOW - 60000);
    job(&l, "00000000000000a5", TASK_SHUTDOWN, TASK_GOOD, NOW - 7200000);
    return l;
}

TEST(words) {
    PlatEnd h = PLAT_END_RESTART;
    CHECK(shut_how(NULL, &h) && h == PLAT_END_OFF);
    CHECK(shut_how("", &h) && h == PLAT_END_OFF);
    CHECK(shut_how("restart", &h) && h == PLAT_END_RESTART);
    CHECK(shut_how("signout", &h) && h == PLAT_END_SIGNOUT);
    CHECK(!shut_how("now", &h) && !shut_how("off ", &h));
}

TEST(flow) {
    DiskTasks l = jobs();
    ShutFlow f;
    ends = 0;
    shut_begin(&f, &l, PLAT_END_RESTART, false, NOW);
    CHECK_INT(f.n, 3);
    CHECK(f.state == SHUT_RUN && !strcmp(shut_job(&f), "00000000000000a1"));
    CHECK_INT(shut_tick(&f, 0, false_end), 0);          /* no countdown while jobs run */
    shut_done(&f);
    CHECK(!strcmp(shut_job(&f), "00000000000000a4"));
    shut_done(&f);
    CHECK(!strcmp(shut_job(&f), "00000000000000a5"));
    shut_done(&f);
    CHECK(f.state == SHUT_COUNT && !shut_job(&f) && ends == 0);
    CHECK_INT(shut_tick(&f, 100, false_end), 60);
    CHECK_INT(shut_tick(&f, 159.5, false_end), 1);
    CHECK_INT(ends, 0);
    shut_tick(&f, 160.1, false_end);
    CHECK(ends == 1 && ended == PLAT_END_RESTART && f.state == SHUT_ENDED);
    shut_tick(&f, 161, false_end);
    CHECK_INT(ends, 1);                                 /* one request only */
}

/* A partition that moves or a clone in work: the end of the session would stop it in the middle. */
TEST(disk_work_stays_on) {
    DiskTasks l = jobs();
    ShutFlow f;
    ends = 0;
    shut_begin(&f, &l, PLAT_END_OFF, false, NOW);
    shut_block(&f, "A disk job is running.");
    CHECK(f.state == SHUT_RUN);                         /* the backups go on: only the end must wait */
    for (int i = 0; i < 3; i++) shut_done(&f);
    CHECK(f.state == SHUT_COUNT);
    shut_tick(&f, 100, false_end);
    shut_block(&f, NULL);
    CHECK(f.state == SHUT_COUNT);
    shut_block(&f, "A disk job is running.");
    shut_tick(&f, 170, false_end);
    CHECK(ends == 0 && f.state == SHUT_FAILED && !strcmp(f.why, "A disk job is running."));
}

TEST(failed_job_stays_on) {
    DiskTasks l = jobs();
    ShutFlow f;
    ends = 0;
    shut_begin(&f, &l, PLAT_END_OFF, false, NOW);
    shut_fail(&f, "Photos", "The drive isn't connected.");
    CHECK(f.state == SHUT_FAILED && !strcmp(f.why, "Photos: The drive isn't connected."));
    shut_done(&f);
    shut_tick(&f, 0, false_end);
    shut_tick(&f, 1000, false_end);
    CHECK(ends == 0 && !shut_active(&f));
}

TEST(cancel_late_and_refused) {
    DiskTasks l = { v, 0 };                              /* no job: the countdown starts at once */
    ShutFlow f;
    ends = 0;
    shut_begin(&f, &l, PLAT_END_OFF, false, NOW);
    CHECK(f.state == SHUT_COUNT);
    shut_tick(&f, 5, false_end);
    shut_cancel(&f);
    shut_tick(&f, 500, false_end);
    CHECK(f.state == SHUT_CANCELLED && ends == 0);
    /* the PC slept during the countdown */
    shut_begin(&f, &l, PLAT_END_OFF, false, NOW);
    shut_tick(&f, 5, false_end);
    shut_tick(&f, 5000, false_end);
    CHECK(f.state == SHUT_FAILED && ends == 0);
    shut_begin(&f, &l, PLAT_END_SIGNOUT, false, NOW);
    refuse = true;
    shut_tick(&f, 5, false_end);
    shut_tick(&f, 66, false_end);
    refuse = false;
    CHECK(f.state == SHUT_FAILED && ends == 1 && !strcmp(f.why, "Couldn't sign out."));
}

TEST(after_a_try_it_asks) {
    DiskTasks l = jobs();
    ShutFlow f;
    shut_begin(&f, &l, PLAT_END_OFF, true, NOW);
    CHECK(f.state == SHUT_ASK && !shut_job(&f) && !shut_active(&f));
    shut_yes(&f);
    CHECK(f.state == SHUT_RUN && shut_job(&f));
    shut_begin(&f, &l, PLAT_END_OFF, true, NOW);
    shut_cancel(&f);
    shut_yes(&f);
    CHECK(f.state == SHUT_CANCELLED);
}

TEST(due_and_saved) {
    DiskTasks l = jobs();
    CHECK(task_due_off(&l.v[0], NOW) && !task_due_off(&l.v[1], NOW) && !task_due_off(&l.v[2], NOW));
    CHECK(task_due_off(&l.v[2], NOW + 3600000));
    CHECK(!task_next(&l.v[0]) && !task_due(&l.v[0], NOW));      /* the schedule never starts it */
    CHECK(!plat_session_may_hold(0x40000000u) && !plat_session_may_hold(1) && plat_session_may_hold(0) && plat_session_may_hold(0x80000000u));
    DiskTask t;
    task_init(&t, TASK_FILES, "00000000000000aa", NOW);
    snprintf(t.name, sizeof t.name, "Photos");
    snprintf(t.to, sizeof t.to, "E:\\Backup");
    task_source(&t, "C:\\Photos");
    t.when = TASK_SHUTDOWN;
    DiskTasks one = { &t, 1 }, r = { 0 };
    char *s = tasks_write(&one, false), text[200];
    CHECK(s && tasks_read(&r, s) && r.n == 1 && r.v[0].when == TASK_SHUTDOWN);
    task_when_text(&t, text, sizeof text);
    CHECK(!strcmp(text, "Before you turn off the PC"));
    free(s);
    tasks_free(&r);
    task_free(&t);
}

int main(void) {
    RUN(words);
    RUN(flow);
    RUN(failed_job_stays_on);
    RUN(cancel_late_and_refused);
    RUN(after_a_try_it_asks);
    RUN(due_and_saved);
    return TEST_EXIT();
}
