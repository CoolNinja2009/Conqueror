/* test-text: as it is
 * disks_stub.c: a test program in the place of the disk engine (CONQUEROR_DISKS_STUB) for tests/test_disks_job.c. It opens no
 * disk and writes to no disk: it only reads requests and prints events of docs/notes/disks-protocol.md.
 *
 * DISKS_STUB selects the behaviour (see the code). DISKS_STUB_LOG names a file that gets each request line, and "eof" when
 * the input ends. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include "posix/win.h"
#endif

static const char *mode = "";

static int is(const char *m) { return !strcmp(mode, m); }

static void out(const char *line) {
    fputs(line, stdout);
    fputc('\n', stdout);
    fflush(stdout);
}

static void note(const char *text) {
    const char *f = getenv("DISKS_STUB_LOG");
    if (!f || !*f) return;
    FILE *m = fopen(f, "ab");
    if (!m) return;
    fprintf(m, "%s\n", text);
    fclose(m);
}

/* One event with an id: rest is the members after it. */
static void event(const char *name, int id, const char *rest) {
    char l[2048];
    snprintf(l, sizeof l, "{\"event\":\"%s\",\"id\":%d%s%s}", name, id, *rest ? "," : "", rest);
    out(l);
}

static void plan(int id, const char *op, const char *checks, const char *can) {
    char rest[1500];
    snprintf(rest, sizeof rest,
             "\"plan\":7,\"op\":\"%s\",\"loses_data\":false,\"can_apply\":%s,\"checks\":[%s],"
             "\"steps\":[{\"n\":1,\"kind\":\"format\",\"partition\":3,\"from\":null,\"to\":null,\"length\":1048576}],"
             "\"min\":1048576,\"max\":20000000000000", op, can, checks);
    event("plan", id, rest);
}

#define OK_CHECKS "{\"id\":\"identity\",\"status\":\"ok\",\"detail\":\"same\",\"fix\":null}," \
                  "{\"id\":\"battery\",\"status\":\"warn\",\"detail\":\"low \\\"battery\\\"\",\"fix\":\"charge\"}"

int main(void) {
    static char line[70000];
    const char *m = getenv("DISKS_STUB");
    if (m) mode = m;
    if (is("end_before_ready")) return 3;
    if (is("error_before_ready")) out("{\"event\":\"error\",\"code\":\"denied\",\"message\":\"no\"}");
    else if (is("ready_wrong_v")) out("{\"event\":\"ready\",\"v\":2,\"engine\":\"stub\",\"ops\":[\"format\"]}");
    else if (is("few_ops")) out("{\"event\":\"ready\",\"v\":1,\"engine\":\"stub\",\"ops\":[\"label\"]}");
    else if (is("all_ops")) out("{\"event\":\"ready\",\"v\":1,\"engine\":\"stub\",\"ops\":[\"label\",\"letter\",\"setup\",\"format\",\"create\",\"delete\",\"resize\",\"allocate\","
                                "\"backup\",\"restore\",\"move\",\"split\",\"merge\",\"cluster\",\"convert\",\"convert_fs\",\"repair\",\"clone\"]}");
    else out("{\"event\":\"ready\",\"v\":1,\"engine\":\"stub 1\",\"ops\":[\"format\",\"label\",\"letter\",\"create\","
             "\"delete\",\"resize\",\"setup\",\"allocate\",\"clone\",\"backup\",\"restore\"]}");
    int job = 0, plans = 0;
    while (fgets(line, sizeof line, stdin)) {
        line[strcspn(line, "\r\n")] = 0;
        note(line);
        const char *p = strstr(line, "\"id\":");
        int id = p ? atoi(p + 5) : 0;
        char op[32] = "";
        p = strstr(line, "\"op\":\"");
        if (p) {
            p += 6;
            size_t n = strcspn(p, "\"");
            if (n < sizeof op) memcpy(op, p, n), op[n] = 0;
        }
        if (strstr(line, "\"req\":\"plan\"")) {
            plans++;
            if (is("silent")) continue;
            if (is("end_in_plan")) return 2;
            if (is("check_fail")) plan(id, op, "{\"id\":\"a_new_check\",\"status\":\"fail\",\"detail\":\"no\"}", "true");
            else if (is("check_status")) plan(id, op, "{\"id\":\"identity\",\"status\":\"maybe\"}", "true");
            else if (is("check_unknown_ok")) plan(id, op, "{\"id\":\"a_new_check\",\"status\":\"ok\"}", "true");
            else if (is("cant_apply")) plan(id, op, OK_CHECKS, "false");
            else if (is("unknown_event")) event("surprise", id, "");
            else if (is("broken_plan")) out("{\"event\":\"plan\",\"id\":");
            else if (is("not_event")) out("hello");
            else if (is("event_wrong_v")) event("warning", id, "\"v\":2,\"message\":\"x\"");
            else if (is("no_id")) out("{\"event\":\"warning\",\"message\":\"x\"}");
            else if (is("done_in_plan")) event("done", id, "\"seconds\":1");
            else if (is("long_line")) {
                for (int i = 0; i < (1 << 20) + 5000; i++) putchar('x');
                out("");
                plan(id, op, OK_CHECKS, "true");
            } else if (is("plan_without_checks"))
                event("plan", id, "\"plan\":7,\"op\":\"format\",\"loses_data\":true,\"can_apply\":true,\"steps\":[]");
            else if (is("plan_number"))
                event("plan", id, "\"plan\":-1,\"op\":\"format\",\"loses_data\":true,\"can_apply\":true,\"checks\":[],\"steps\":[]");
            else if (is("plan_other_op")) plan(id, "delete", OK_CHECKS, "true");
            else if (is("error_plan")) event("error", id, "\"code\":\"identity\",\"message\":\"other disk\"");
            else if (is("old_id")) {
                event("done", 999999, "");
                plan(id + 1000, op, OK_CHECKS, "true");
                event("error", 999999, "\"code\":\"io\"");
                plan(id, op, OK_CHECKS, "true");
            } else if (is("second_plan_old_events") && plans == 2) {
                event("error", id - 1, "\"code\":\"io\"");     /* of a request before */
                plan(id, op, OK_CHECKS, "true");
            } else {
                event("warning", id, "\"message\":\"slow disk\"");
                plan(id, op, OK_CHECKS, "true");
                if (is("error_after_plan")) event("error", id, "\"code\":\"busy\",\"message\":\"in use\"");
                if (is("two_plans")) plan(id, op, OK_CHECKS, "true");
                if (is("error_later")) { Sleep(300); event("error", id, "\"code\":\"identity\",\"message\":\"gone\""); note("error sent"); }
                if (is("end_after_plan")) return 0;
            }
        } else if (strstr(line, "\"req\":\"apply\"") || strstr(line, "\"req\":\"resume\"")) {
            job = id;
            event("progress", id, "\"phase\":\"format\",\"step\":1,\"steps\":1,\"done\":50,\"total\":100,\"rate\":10");
            if (is("job_error")) event("error", id, "\"code\":\"io\",\"message\":\"write failed\"");
            else if (is("job_check")) event("error", id, "\"code\":\"check\",\"message\":\"no\",\"check\":\"unreadable\"");
            else if (is("job_end")) return 0;
            else if (is("job_end_code")) return 5;
            else if (is("job_broken")) { out("{\"event\":\"do"); event("done", id, "\"seconds\":1"); }
            else if (is("job_unknown")) { event("surprise", id, ""); event("done", id, "\"seconds\":1"); }
            else if (is("job_wrong_v")) { out("{\"v\":3,\"event\":\"done\",\"id\":1}"); event("done", id, ""); }
            else if (is("job_plan_again")) { plan(id, "format", OK_CHECKS, "true"); event("done", id, ""); }
            else if (is("job_old_done")) { event("done", id - 1, ""); event("done", 999999, ""); return 0; }
            else if (is("job_wait") || is("job_broken_wait")) {
                if (is("job_broken_wait")) out("junk");
            } else {
                event("warning", id, "\"message\":\"almost\"");
                event("done", id, "\"seconds\":1");
            }
        } else if (strstr(line, "\"req\":\"stop\"")) {
            if (is("job_wait") || is("job_broken_wait")) {
                Sleep(100);
                event("stopped", job ? job : id, "\"resumable\":true");
            }
        } else if (strstr(line, "\"req\":\"health\"")) {
            if (is("health_error")) event("error", id, "\"code\":\"unsupported\",\"message\":\"no SMART\"");
            else if (is("health_bad")) event("health", id, "\"level\":\"great\"");
            else if (is("health_end")) return 0;
            else event("health", id, "\"level\":\"watch\",\"detailed\":true,\"needs_admin\":false,\"celsius\":41,\"wear_percent\":7,"
                       "\"hours\":1234,\"bad_sectors\":8,\"media_errors\":null,\"bytes_written\":20000000000000,"
                       "\"reason\":\"8 bad sectors\"");
        } else if (strstr(line, "\"req\":\"close\"")) {
            break;
        }
    }
    note("eof");
    return 0;
}
