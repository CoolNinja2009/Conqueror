/* test_script.c: the Lua script runtime (src/script.c), headless. The test acts as the UI thread: it polls the
 * script, answers its command calls, and frees it. The tests cover the sandbox, each limit, the call channel, the
 * items, the log, script_free during a call, 50 starts and frees (no thread and no leak is left), and an
 * abandoned thread. The fixtures are under %TEMP% and are deleted at the end. */
#include "test.h"
#include "../src/script.h"

#include <crtdbg.h>
#include <tlhelp32.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static HANDLE woke;
static void on_wake(void *ctx) { SetEvent((HANDLE)ctx); }

typedef void (*Answerer)(const ScriptCall *c, ScriptAnswer *a, int index, void *ctx);

typedef struct Run {
    const char *text; size_t len;
    ScriptLimits lim;
    const char *const *paths; int npaths;
    bool dry;
    Answerer ans; void *actx;
    /* the result */
    ScriptState state;
    char error[256];
    int calls;
    int nlog;
    char log[SCRIPT_LOG_LINES][SCRIPT_LOG_BYTES + 16];
    ULONGLONG ms;
} Run;

static Run *new_run(const char *text) {
    Run *r = calloc(1, sizeof *r);
    r->text = text;
    return r;
}

static void run(Run *r) {
    ScriptStart st;
    memset(&st, 0, sizeof st);
    st.name = "test.lua";
    st.text = r->text;
    st.len = r->len ? r->len : strlen(r->text);
    st.rule = "Sort";
    st.trigger = "manual";
    st.paths = r->paths;
    st.npaths = r->npaths;
    st.dry_run = r->dry;
    st.limits = r->lim;
    st.wake = on_wake;
    st.ctx = woke;
    ULONGLONG t0 = GetTickCount64();
    Script *s = script_start(&st);
    CHECK(s != NULL);
    if (!s) return;
    r->state = SCRIPT_RUNNING;
    for (;;) {
        const ScriptCall *c = NULL;
        ScriptState state = script_poll(s, &c);
        if (state == SCRIPT_CALL) {
            CHECK(c != NULL);
            ScriptAnswer a;
            memset(&a, 0, sizeof a);
            a.ok = true;
            if (r->ans) r->ans(c, &a, r->calls, r->actx);
            r->calls++;
            script_answer(s, &a);
            continue;
        }
        if (state == SCRIPT_DONE || state == SCRIPT_FAILED) { r->state = state; break; }
        if (GetTickCount64() - t0 > 30000) { printf("  the script did not end in 30 s\n"); break; }
        WaitForSingleObject(woke, 50);
    }
    r->ms = GetTickCount64() - t0;
    snprintf(r->error, sizeof r->error, "%s", script_error(s));
    const char *lines[SCRIPT_LOG_LINES];
    r->nlog = script_log(s, lines, SCRIPT_LOG_LINES);
    for (int i = 0; i < r->nlog; i++) snprintf(r->log[i], sizeof r->log[i], "%s", lines[i]);
    script_free(s);
    if (r->state == SCRIPT_FAILED && r->error[0]) printf("    (error: %s)\n", r->error);
}

/* Runs text and checks that it ends DONE. */
static void expect_done(const char *text) {
    Run *r = new_run(text);
    run(r);
    CHECK(r->state == SCRIPT_DONE);
    free(r);
}

/* Runs text and checks that it fails with an error that has `part` in it (exact: the whole error). */
static void expect_fail(const char *text, const ScriptLimits *lim, const char *part, bool exact) {
    Run *r = new_run(text);
    if (lim) r->lim = *lim;
    run(r);
    CHECK(r->state == SCRIPT_FAILED);
    CHECK(exact ? strcmp(r->error, part) == 0 : strstr(r->error, part) != NULL);
    CHECK(r->ms < 15000);
    free(r);
}

#ifdef _WIN32
/* True when the thread starts in the code of this program (the main thread and the threads of plat_thread_start).
 * The threads of the Windows thread pool and of the loader start in ntdll.dll, and Windows starts and ends them at
 * any time: under load one of them ended while the script thread still ran, and the leak check ran too early. */
typedef LONG (NTAPI *QueryThread)(HANDLE, int, void *, ULONG, ULONG *);
static bool own_thread(DWORD id) {
    static QueryThread query;
    static uintptr_t lo, hi;
    if (!query) {
        query = (QueryThread)(void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationThread");
        const BYTE *base = (const BYTE *)GetModuleHandleW(NULL);
        const IMAGE_NT_HEADERS *nt = (const IMAGE_NT_HEADERS *)(base + ((const IMAGE_DOS_HEADER *)base)->e_lfanew);
        lo = (uintptr_t)base;
        hi = lo + nt->OptionalHeader.SizeOfImage;
    }
    HANDLE h = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, id);
    if (!h) return true;   /* unknown: count it */
    void *at = NULL;
    bool known = query && query(h, 9 /* ThreadQuerySetWin32StartAddress */, &at, sizeof at, NULL) >= 0;
    CloseHandle(h);
    return !known || ((uintptr_t)at >= lo && (uintptr_t)at < hi);
}

/* The threads of this program (see own_thread), not the system threads in the process. */
static int thread_count(void) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return -1;
    THREADENTRY32 te;
    te.dwSize = sizeof te;
    int n = 0;
    DWORD pid = GetCurrentProcessId();
    if (Thread32First(snap, &te))
        do { if (te.th32OwnerProcessID == pid && own_thread(te.th32ThreadID)) n++; } while (Thread32Next(snap, &te));
    CloseHandle(snap);
    return n;
}

#else
static int thread_count(void) {
    DIR *d = opendir("/proc/self/task");
    int n = -2;                                  /* "." and ".." */
    while (d && readdir(d)) n++;
    if (d) closedir(d);
    return n;
}
#endif

/* True when the thread count falls to `before` or less within ms. */
static bool threads_back(int before, DWORD ms) {
    ULONGLONG t0 = GetTickCount64();
    for (;;) {
        int n = thread_count();
        if (n <= before) return true;
        if (GetTickCount64() - t0 > ms) { printf("    threads: %d, before: %d\n", n, before); return false; }
        Sleep(20);
    }
}

static void u8(char *out, int cap, const wchar_t *w) { WideCharToMultiByte(CP_UTF8, 0, w, -1, out, cap, NULL, NULL); }

/* ---- the sandbox ----------------------------------------------------------------------------------------------- */

TEST(sandbox) {
    expect_done(
        "assert(io == nil and os == nil and package == nil and debug == nil)\n"
        "assert(require == nil and dofile == nil and loadfile == nil and collectgarbage == nil)\n"
        "assert(string.dump == nil and ('').dump == nil)\n"
        "assert(load('return 1')() == 1)\n"
/* test-text: off */
        "local f, e = load('\\27Lua\\84\\0')\n"
        "assert(f == nil and e == \"Scripts can't load bytecode.\", e)\n"
        "local parts = { '\\27Lua', '\\84\\0' }\n"
/* test-text: on */
        "local g, e2 = load(function() return table.remove(parts, 1) end)\n"
        "assert(g == nil and e2:find('binary'), e2)\n"
        "assert(not pcall(setmetatable, {}, { __gc = function() end }))\n"
        "assert(getmetatable(setmetatable({}, { __index = {} })) ~= nil)\n"
        "assert(('abc'):find('b') == 2 and select('#', ('a b'):gsub(' ', '')) == 2)\n"
        "assert(coroutine and string and table and math and utf8 and print == conqueror.log)\n"
        "assert(conqueror.rule == 'Sort' and conqueror.trigger == 'manual' and conqueror.peer == nil)\n"
        "assert(conqueror.dry_run == false and #conqueror.items == 0)\n");

    /* A script file of bytecode does not load. */
    Run *r = new_run("\x1bLua\x54\x00 not text");
    r->len = 15;
    run(r);
    CHECK(r->state == SCRIPT_FAILED && strcmp(r->error, "Scripts can't load bytecode.") == 0);
    free(r);

    /* A NUL byte or a CR without LF: Lua reads them in a different way from the review sheet, so the script does
     * not run. CR LF and LF line ends run. */
    const char *hides = "The script has a NUL byte or a CR without LF. Save it with CR LF or LF line ends only.";
    static const char nul_text[] = "conqueror.log('a') -- \0\nconqueror.delete('C:\\\\Data\\\\a.txt')\n";
    r = new_run(nul_text);
    r->len = sizeof nul_text - 1;
    CHECK(r->text[r->len - 1] == '\n' && r->text[22] == 0);
    run(r);
    CHECK(r->state == SCRIPT_FAILED && strcmp(r->error, hides) == 0 && r->calls == 0 && r->nlog == 0);
    free(r);
    expect_fail("-- sort the logs\rconqueror.delete('C:\\\\Data\\\\a.txt')\n", NULL, hides, true);
    expect_fail("print(1)\r\n\r\rprint(2)\r\n", NULL, hides, true);
    expect_done("print(1)\r\nprint(2)\r\n");
    expect_done("print(1)\nprint(2)\n\r");

    expect_fail("x = = 1", NULL, "test.lua:1:", false);
    expect_fail("error('stop here')", NULL, "test.lua:1: stop here", true);
    /* An error that is not text: its __tostring does not run outside protected mode. */
    expect_fail("error(setmetatable({}, { __tostring = function() while true do end end }))", NULL,
                "The script stopped with an error that is not text.", true);

    size_t big = SCRIPT_FILE_MAX + 100;
    char *text = malloc(big + 1);
    memset(text, ' ', big);
    text[big] = 0;
    expect_fail(text, NULL, "The script file is too big.", true);
    free(text);
}

/* ---- the limits ------------------------------------------------------------------------------------------------ */

TEST(limits) {
    ScriptLimits few = { 1000000, 0, 0, 0 };            /* a small instruction limit */
    ScriptLimits short_time = { 1000000000000ull, 300, 0, 0 };   /* a big instruction limit, 300 ms */
    const char *too_long = "The script ran too long.";

    expect_fail("while true do end", &few, too_long, true);
    {
        Run *r = new_run("while true do end");
        r->lim = short_time;
        run(r);
        CHECK(r->state == SCRIPT_FAILED && strcmp(r->error, too_long) == 0);
        CHECK(r->ms >= 250 && r->ms < 5000);
        free(r);
    }
    expect_fail("while true do pcall(function() while true do end end) end", &few, too_long, true);
    expect_fail("while true do pcall(function() while true do end end) end", &short_time, too_long, true);
    expect_fail("while true do xpcall(function() while true do end end, function(m) return m end) end", &few,
                too_long, true);
    expect_fail("local ok = pcall(error, 'x') while true do end", &few, too_long, true);
    expect_fail("coroutine.wrap(function() while true do end end)()", &few, too_long, true);
    expect_fail("while true do local co = coroutine.create(function() while true do end end) coroutine.resume(co) end",
                &few, too_long, true);
    expect_fail("while true do local co = coroutine.create(function() while true do end end) coroutine.resume(co) end",
                &short_time, too_long, true);
    /* The stop inside a coroutine that the main code then ends: the run still fails. */
    expect_fail("coroutine.resume(coroutine.create(function() while true do end end))", &few, too_long, true);
    /* After a stop that coroutine.resume caught, the main code runs no command, info or list. */
    {
        Run *r = new_run("local co = coroutine.create(function() while true do end end)\n"
                         "coroutine.resume(co)\n"
                         "conqueror.delete('C:\\\\Data\\\\a.txt')\n");
        r->lim = few;
        run(r);
        CHECK(r->state == SCRIPT_FAILED && strcmp(r->error, too_long) == 0);
        CHECK(r->calls == 0);
        free(r);
        r = new_run("local co = coroutine.create(function() while true do end end)\n"
                    "print(coroutine.resume(co))\n"
                    "print(pcall(conqueror.info, 'C:\\\\'))\n"
                    "print(pcall(conqueror.list, 'C:\\\\'))\n"
                    "for i = 1, 1e9 do coroutine.wrap(function() conqueror.run('notify', nil, 'x') end)() end\n");
        r->lim = few;
        run(r);
        CHECK(r->state == SCRIPT_FAILED && strcmp(r->error, too_long) == 0);
        CHECK(r->calls == 0);
        CHECK(r->nlog <= 1);   /* only the result of resume can be logged, before the next instruction stops */
        free(r);
    }

    /* pcall still lets a coroutine yield inside it. */
    expect_done(
        "local co = coroutine.wrap(function()\n"
        "  local ok, v = pcall(function() return coroutine.yield(1) + 1 end)\n"
        "  coroutine.yield(ok and v)\n"
        "end)\n"
        "assert(co() == 1)\n"
        "assert(co(41) == 42)\n");

    const char *memory = "The script used too much memory.";
    expect_fail("local s = string.rep('x', 1 << 30)", NULL, memory, true);
    expect_fail("pcall(string.rep, 'x', 1 << 30) print('after')", NULL, memory, true);
    expect_fail("local t = {} for i = 1, 1e9 do t[i] = i end", NULL, memory, true);
    {
        ScriptLimits small = { 0, 0, 8, 0 };   /* 8 MB */
        expect_fail("local t = {} for i = 1, 1e9 do t[#t + 1] = tostring(i) end", &small, memory, true);
    }

    const char *pattern = "The text is too long for a pattern (1 MB at most).";
    expect_fail("local s = string.rep('a', 2 * 1024 * 1024) s:find('b')", NULL, pattern, false);
    expect_done(
        "local s = string.rep('a', 2 * 1024 * 1024)\n"
        "for _, f in ipairs({ string.find, string.match, string.gmatch, string.gsub }) do\n"
        "  local ok, e = pcall(f, s, 'b', '')\n"
        "  assert(not ok and e:find('too long for a pattern', 1, true), e)\n"
        "end\n"
        "assert(string.rep('a', 1024 * 1024):find('b') == nil)\n"
        "local ok, e = pcall(table.move, {}, 1, 1e15, 2)\n"
        "assert(not ok and e:find('The range of table.move is too big.', 1, true), e)\n"
        "assert(table.move({ 1, 2, 3 }, 1, 3, 2)[4] == 3)\n");

    /* The 1001st call. A pcall does not catch the stop. */
    for (int v = 0; v < 2; v++) {
        Run *r = new_run(v ? "for i = 1, 1001 do pcall(conqueror.notify, 'x') end print('not here')"
                           : "for i = 1, 1001 do conqueror.notify('x') end");
        run(r);
        CHECK(r->state == SCRIPT_FAILED && strcmp(r->error, "The script ran too many commands.") == 0);
        CHECK(r->calls == 1000);
        CHECK(r->nlog == 0);
        free(r);
    }
}

/* ---- the calls ------------------------------------------------------------------------------------------------- */

static char p1[1024], p2[1024], weird[1024], dest[1024], root8[1024];

static void answer_calls(const ScriptCall *c, ScriptAnswer *a, int index, void *ctx) {
    (void)ctx;
    switch (index) {
    case 0:
        CHECK(strcmp(c->command, "move") == 0);
        CHECK(c->npaths == 2 && strcmp(c->paths[0], p1) == 0 && strcmp(c->paths[1], p2) == 0);
        CHECK(c->argc == 1 && strcmp(c->argv[0], dest) == 0);
        a->done = 2;
        break;
    case 1:
        CHECK(strcmp(c->command, "copy") == 0);
        CHECK(c->npaths == 1 && strcmp(c->paths[0], weird) == 0);
        CHECK(c->argc == 1 && strcmp(c->argv[0], dest) == 0);
        a->done = 1;
        break;
    case 2:
        CHECK(strcmp(c->command, "tab new") == 0);
        CHECK(c->npaths == 0 && c->argc == 1 && strcmp(c->argv[0], dest) == 0);
        a->ok = false;
        snprintf(a->message, sizeof a->message, "This command can't run in a script.");
        break;
    case 3:
        CHECK(strcmp(c->command, "notify") == 0);
        CHECK(c->npaths == 0 && c->argc == 1 && strcmp(c->argv[0], "a; delete b {x}") == 0);
        break;
    case 4:
        CHECK(strcmp(c->command, "delete") == 0);
        CHECK(c->npaths == 2 && strcmp(c->paths[0], p1) == 0 && strcmp(c->paths[1], weird) == 0);
        CHECK(c->argc == 0);
        a->done = 1;
        a->skipped = 1;
        break;
    case 5:
        CHECK(strcmp(c->command, "x y") == 0);
        CHECK(c->npaths == 0 && c->argc == 3 && strcmp(c->argv[0], "1") == 0 && strcmp(c->argv[1], "two words") == 0 &&
              strcmp(c->argv[2], "") == 0);
        break;
    default:
        CHECK(!"too many calls");
    }
}

TEST(calls) {
    fx_begin(L"script");
    fx_file(L"a.txt", "a");
    fx_file(L"b.txt", "bb");
    fx_file(L"a; delete b {x}.txt", "w");
    fx_dir(L"dest");
    wchar_t w[MAX_PATH * 2];
    fx_path(w, L"a.txt"); u8(p1, sizeof p1, w);
    fx_path(w, L"b.txt"); u8(p2, sizeof p2, w);
    fx_path(w, L"a; delete b {x}.txt"); u8(weird, sizeof weird, w);
    fx_path(w, L"dest"); u8(dest, sizeof dest, w);
    u8(root8, sizeof root8, fixture_root);
    char slashed[1024];   /* the same path as weird, with / and a ".." part: the call gets the normal form */
    snprintf(slashed, sizeof slashed, "%s/dest/../a; delete b {x}.txt", root8);
    for (char *c = slashed; *c; c++) if (*c == '\\') *c = '/';

    static char text[8192];
    snprintf(text, sizeof text,
        "local ok, r = conqueror.move(conqueror.items, [==[%s]==])\n"
        "assert(ok == true and r.done == 2 and r.failed == 0 and r.skipped == 0 and r.message == nil, 'move')\n"
        "local ok2, r2 = conqueror.copy([==[%s]==], [==[%s]==])\n"
        "assert(ok2 == true and r2.done == 1, 'copy')\n"
        "local ok3, r3 = conqueror.open_tab([==[%s]==])\n"
        "assert(ok3 == false and r3.message == \"This command can't run in a script.\", 'refused')\n"
        "conqueror.notify('a; delete b {x}')\n"
        "local ok5, r5 = conqueror.delete({ conqueror.items[1], [==[%s]==] })\n"
        "assert(ok5 and r5.done == 1 and r5.skipped == 1, 'delete')\n"
        "conqueror.run('x y', nil, 1, 'two words', '')\n"
        "print('calls ok', conqueror.dry_run)\n",
        dest, weird, dest, dest, slashed);
    const char *paths[] = { p1, p2 };
    for (int dry = 0; dry < 2; dry++) {
        Run *r = new_run(text);
        r->paths = paths;
        r->npaths = 2;
        r->dry = dry != 0;
        r->ans = answer_calls;
        run(r);
        CHECK(r->state == SCRIPT_DONE);
        CHECK(r->calls == 6);
        CHECK(r->nlog == 1 && strcmp(r->log[0], dry ? "calls ok\ttrue" : "calls ok\tfalse") == 0);
        free(r);
    }

    expect_fail("conqueror.move('a.txt', 'C:\\\\x')", NULL, "test.lua:1: An item must be a full path", false);
    expect_fail("local t = {} for i = 1, 5001 do t[i] = 'C:\\\\x' .. i end\nconqueror.delete(t)", NULL,
                "test.lua:2: A command call can have 5000 items at most.", true);
    expect_fail("conqueror.move({ {} }, 'C:\\\\x')", NULL, "must be a path", false);
    expect_fail("conqueror.run('move', 5)", NULL, "The items must be", false);
    expect_fail("conqueror.run('move', nil, {})", NULL, "Word 1 of the command must be text", false);
    expect_fail("conqueror.run('')", NULL, "The command name is not valid.", false);
    fx_end();
}

/* ---- the items ------------------------------------------------------------------------------------------------- */

TEST(items) {
    fx_begin(L"script-items");
    fx_file(L"\x041f\x0440\x0438\x0432\x0435\x0442 \x4e16\x754c.txt", "hello");
    wchar_t w[MAX_PATH * 2];
    char path[1024];
    fx_path(w, L"\x041f\x0440\x0438\x0432\x0435\x0442 \x4e16\x754c.txt");
    u8(path, sizeof path, w);
    u8(root8, sizeof root8, fixture_root);
    static char text[8192];
    snprintf(text, sizeof text,
        "local it = conqueror.items[1]\n"
        "assert(it.path == [==[%s]==], it.path)\n"
        "assert(it.name == '\xd0\x9f\xd1\x80\xd0\xb8\xd0\xb2\xd0\xb5\xd1\x82 \xe4\xb8\x96\xe7\x95\x8c.txt', it.name)\n"
        "assert(it.stem == '\xd0\x9f\xd1\x80\xd0\xb8\xd0\xb2\xd0\xb5\xd1\x82 \xe4\xb8\x96\xe7\x95\x8c', it.stem)\n"
        "assert(it.ext == 'txt' and it.size == 5 and it.is_dir == false)\n"
        "assert(it.dir == [==[%s]==], it.dir)\n"
        "assert(it.modified > 1600000000 and it.created > 1600000000)\n"
        "local i = conqueror.info(it.path)\n"
        "assert(i and i.size == 5 and i.is_dir == false and i.modified == it.modified)\n"
        "assert(conqueror.info(it.dir).is_dir)\n"
        "assert(conqueror.info(it.dir .. '\\\\nothere') == nil)\n"
        "local found = false\n"
        "for _, e in ipairs(conqueror.list(it.dir)) do\n"
        "  if e.name == it.name then found = e.path == it.path and e.size == 5 and not e.is_dir end\n"
        "end\n"
        "assert(found, 'list')\n"
        "assert(conqueror.list(it.dir .. '\\\\nothere') == nil)\n"
        "local now = conqueror.now()\n"
        "assert(now > 1600000000)\n"
        "local d = conqueror.date(now)\n"
        "assert(d.year >= 2026 and d.month >= 1 and d.day >= 1 and d.wday >= 1 and d.wday <= 7 and d.min and d.sec)\n"
        "assert(conqueror.date(0).year <= 1970)\n",
        path, root8);
    const char *paths[] = { path };
    Run *r = new_run(text);
    r->paths = paths;
    r->npaths = 1;
    run(r);
    CHECK(r->state == SCRIPT_DONE);
    free(r);

    /* An item that is not there: no size and no times. */
    char gone[1100];
    snprintf(gone, sizeof gone, "%s\\gone.txt", root8);
    const char *paths2[] = { gone };
    r = new_run("local it = conqueror.items[1]\n"
                "assert(it.name == 'gone.txt' and it.size == nil and it.modified == nil and it.is_dir == false)\n");
    r->paths = paths2;
    r->npaths = 1;
    run(r);
    CHECK(r->state == SCRIPT_DONE);
    free(r);
    fx_end();
}

/* ---- the log --------------------------------------------------------------------------------------------------- */

/* test-text: off */
TEST(log_lines) {
    Run *r = new_run("for i = 1, 105 do print('line ' .. i) end");
    run(r);
    CHECK(r->state == SCRIPT_DONE);
    CHECK(r->nlog == SCRIPT_LOG_LINES);
    CHECK(strcmp(r->log[0], "line 1") == 0 && strcmp(r->log[99], "line 100") == 0);
    free(r);

    r = new_run("print('a', 1, nil, true)\n"
                "conqueror.log(string.rep('\xc3\xa9', 300))\n"
                "print('x\\ny\\n')\n"
                "warn('@on')\n"
                "warn('hello ', 'world')\n");
    run(r);
    CHECK(r->state == SCRIPT_DONE);
    CHECK(r->nlog == 5);
    CHECK(strcmp(r->log[0], "a\t1\tnil\ttrue") == 0);
    CHECK(strlen(r->log[1]) == 200 && (unsigned char)r->log[1][198] == 0xc3);   /* cut between characters */
    CHECK(strcmp(r->log[2], "x") == 0 && strcmp(r->log[3], "y") == 0);
    CHECK(strcmp(r->log[4], "Warning: hello world") == 0);
    free(r);
}
/* test-text: on */

/* ---- script_free, threads and leaks ---------------------------------------------------------------------------- */

static Script *start_text(const char *text, const ScriptLimits *lim) {
    ScriptStart st;
    memset(&st, 0, sizeof st);
    st.name = "test.lua";
    st.text = text;
    st.len = strlen(text);
    if (lim) st.limits = *lim;
    st.wake = on_wake;
    st.ctx = woke;
    return script_start(&st);
}

static ScriptState wait_state(Script *s, ScriptState want, DWORD ms) {
    ULONGLONG t0 = GetTickCount64();
    ScriptState st;
    while ((st = script_poll(s, NULL)) != want && GetTickCount64() - t0 < ms) WaitForSingleObject(woke, 20);
    return st;
}

TEST(free_during_call) {
    Script *s = start_text("conqueror.notify('wait') print('never')", NULL);
    CHECK(s != NULL);
    if (!s) return;
    CHECK(wait_state(s, SCRIPT_CALL, 5000) == SCRIPT_CALL);
    CHECK(!script_overdue(s));
    ULONGLONG t0 = GetTickCount64();
    script_free(s);
    CHECK(GetTickCount64() - t0 < 500);

    /* A cancel while the call waits: the run fails at once, and the log is empty. */
    s = start_text("conqueror.notify('wait') print('never')", NULL);
    CHECK(wait_state(s, SCRIPT_CALL, 5000) == SCRIPT_CALL);
    script_cancel(s);
    CHECK(wait_state(s, SCRIPT_FAILED, 2000) == SCRIPT_FAILED);
    CHECK(strcmp(script_error(s), "The script was stopped.") == 0);
    const char *lines[4];
    CHECK(script_log(s, lines, 4) == 0);
    script_free(s);

    /* The time of a call does not count as script time. */
    ScriptLimits lim = { 0, 300, 0, 0 };
    s = start_text("conqueror.notify('wait') for i = 1, 200000 do end print('after')", &lim);
    CHECK(wait_state(s, SCRIPT_CALL, 5000) == SCRIPT_CALL);
    Sleep(600);
    CHECK(!script_overdue(s));
    ScriptAnswer a;
    memset(&a, 0, sizeof a);
    a.ok = true;
    script_answer(s, &a);
    CHECK(wait_state(s, SCRIPT_DONE, 5000) == SCRIPT_DONE);
    CHECK(script_log(s, lines, 4) == 1 && strcmp(lines[0], "after") == 0);
    script_free(s);
}

TEST(start_free_cycles) {
    int before = thread_count();
    const char *wait_call = "conqueror.notify('wait')";
    const char *busy = "local t = {} while true do t[#t % 100 + 1] = tostring(#t) end";
    const char *quick = "print(string.format('%d', 42))";
#ifdef _DEBUG
    _CrtMemState m0, m1, diff;
#endif
    for (int i = -1; i < 50; i++) {
#ifdef _DEBUG
        if (i == 0) _CrtMemCheckpoint(&m0);   /* after one round, so one-time allocations are not counted */
#endif
        int kind = (i + 3) % 3;
        Script *s = start_text(kind == 0 ? wait_call : kind == 1 ? busy : quick, NULL);
        CHECK(s != NULL);
        if (!s) continue;
        if (kind == 0) CHECK(wait_state(s, SCRIPT_CALL, 5000) == SCRIPT_CALL);
        else if (kind == 1) Sleep(20);
        else CHECK(wait_state(s, SCRIPT_DONE, 5000) == SCRIPT_DONE);
        script_free(s);
    }
    CHECK(threads_back(before, 2000));
#ifdef _DEBUG
    _CrtMemCheckpoint(&m1);
    CHECK(!_CrtMemDifference(&diff, &m0, &m1));
    if (diff.lSizes[_NORMAL_BLOCK]) printf("    leak: %ld bytes in normal blocks\n", (long)diff.lSizes[_NORMAL_BLOCK]);
#endif
}

/* A long C call that the hook cannot stop: the watchdog sees it, script_free does not wait long, and the
 * abandoned thread frees the run itself when the call ends. */
TEST(abandon) {
    int before = thread_count();
#ifdef _DEBUG
    _CrtMemState m0, m1, diff;
    _CrtMemCheckpoint(&m0);
#endif
    ScriptLimits lim = { 0, 100, 0, 0 };
    Script *s = start_text("local s = string.rep('a', 2200) string.find(s, '.-.-b') print('never')", &lim);
    CHECK(s != NULL);
    if (!s) return;
    Sleep(500);
    CHECK(script_poll(s, NULL) == SCRIPT_RUNNING && !script_overdue(s));
    ULONGLONG t0 = GetTickCount64();
    while (!script_overdue(s) && GetTickCount64() - t0 < 10000) Sleep(20);
    CHECK(script_overdue(s));
    ULONGLONG t1 = GetTickCount64();
    script_free(s);
    printf("    overdue after %llu ms, script_free took %llu ms\n", t1 - t0 + 500, GetTickCount64() - t1);
    CHECK(GetTickCount64() - t1 < 1000);
    t1 = GetTickCount64();
    CHECK(threads_back(before, 120000));   /* the thread ends when the C call ends */
    printf("    the abandoned thread ended after %llu ms\n", GetTickCount64() - t1);
#ifdef _DEBUG
    _CrtMemCheckpoint(&m1);
    CHECK(!_CrtMemDifference(&diff, &m0, &m1));
    if (diff.lSizes[_NORMAL_BLOCK]) printf("    leak: %ld bytes in normal blocks\n", (long)diff.lSizes[_NORMAL_BLOCK]);
#endif
}

int main(void) {
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
    woke = CreateEventW(NULL, FALSE, FALSE, NULL);
    ScriptLimits d;
    script_default_limits(&d);
    CHECK(d.instructions == 200000000ull && d.time_ms == 10000 && d.memory_mb == 64 && d.calls == 1000);
    RUN(sandbox);
    RUN(limits);
    RUN(calls);
    RUN(items);
    RUN(log_lines);
    RUN(free_during_call);
    RUN(start_free_cycles);
    RUN(abandon);
    CloseHandle(woke);
    CHECK(GetFileAttributesW(fixture_root) == INVALID_FILE_ATTRIBUTES);
    return TEST_EXIT();
}
