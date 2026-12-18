/* script.c: the Lua script runtime for rules (script.h; docs/plans/m11-lua-scripts.md, 2.4). No Bare, no Win32.
 *
 * Threads: the owner (the UI thread) calls the script_ functions. The script thread owns the lua_State and is the
 * only thread that uses it. They share the state, the call and the answer under `lock`, and `wake_lock` makes sure
 * that the thread does not call `wake` after script_free. Two references keep the Script: one for the owner and
 * one for the thread. The last one frees it, so an abandoned thread frees the run when it ends.
 *
 * Lua errors use longjmp. So a C function here that can raise an error holds no malloc memory and no lock across
 * a Lua call: the strings stay on the Lua stack, the folder listing is a userdata with __gc and __close, and the
 * work buffers are part of the Script. */
#include "script.h"

#include "util.h"
#include "plat/plat.h"

#include "lua.h"
#include "lauxlib.h"
#include "lualib.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HOOK_EVERY 10000                 /* the count hook runs after this many instructions */
#define WBUF 32768                       /* wide work buffers: the longest path */
#define PATH_U8 (WBUF * 3)
#define TABLE_MOVE_MAX (1 << 24)

enum { STOP_NONE, STOP_TIME, STOP_MEMORY, STOP_CALLS, STOP_CANCEL };

static const char *stop_text(int stop) {
    switch (stop) {
    case STOP_TIME: return "The script ran too long.";
    case STOP_MEMORY: return "The script used too much memory.";
    case STOP_CALLS: return "The script ran too many commands.";
    case STOP_CANCEL: return "The script was stopped.";
    default: return "";
    }
}

struct Script {
    PlatAtomic refs;                     /* the owner and the thread */
    PlatThread *thread;                  /* the owner's handle */
    PlatLock lock;                       /* state, call, answer, the times for script_overdue */
    PlatLock wake_lock;                  /* wake and owner_gone */
    PlatEvent *answer_ev;                /* automatic reset: an answer or a cancel */
    PlatAtomic cancel;
    PlatAtomic nlog;                     /* lines that are ready in `log` */

    /* under `lock` */
    ScriptState state;
    ScriptCall call;
    ScriptAnswer answer;
    bool answered;
    uint64_t start_ms, waited_ms, call_since;   /* plat_ticks_ms; call_since is 0 outside a call */
    char error[256];

    /* under `wake_lock` */
    bool owner_gone;

    /* copies of ScriptStart (read only after script_start) */
    char *name, *text, *rule, *trigger, *peer, *url;
    size_t len;
    char **paths;
    int npaths;
    bool dry_run, no_commands;
    ScriptLimits limits;
    void (*wake)(void *ctx);
    void *ctx;

    /* the script thread only */
    lua_State *L;
    size_t mem, mem_limit;
    uint64_t count;
    int stop;
    uint32_t calls;
    char warn[SCRIPT_LOG_BYTES + 1];
    int warn_len;
    bool warn_cont;
    char log[SCRIPT_LOG_LINES][SCRIPT_LOG_BYTES + 1];
    char **out_k, **out_v;               /* conqueror.put: written by the script thread, read after the end */
    int nout, out_cap;
    size_t out_bytes;
    wchar_t w_in[WBUF], w_full[WBUF], w_api[WBUF], w_join[WBUF];
    char u8[PATH_U8];
};

void script_default_limits(ScriptLimits *out) {
    out->instructions = 200000000ull;
    out->time_ms = 10000;
    out->memory_mb = 64;
    out->calls = 1000;
}

static Script *script_of(lua_State *L) {
    void *ud = NULL;
    lua_getallocf(L, &ud);
    return ud;
}

/* ---- text helpers (no Lua calls) ------------------------------------------------------------------------------- */

static bool utf8_ok(const char *s, size_t n) {
    const unsigned char *p = (const unsigned char *)s, *e = p + n;
    while (p < e) {
        unsigned c = *p++;
        if (c < 0x80) { if (!c) return false; continue; }
        int more = c >= 0xF0 && c <= 0xF4 ? 3 : c >= 0xE0 ? 2 : c >= 0xC2 && c < 0xE0 ? 1 : -1;
        if (more < 0 || e - p < more) return false;
        for (int i = 0; i < more; i++) if ((p[i] & 0xC0) != 0x80) return false;
        p += more;
    }
    return true;
}

/* Copies at most cap - 1 bytes and does not cut a UTF-8 sequence. */
static void copy_cut(char *out, size_t cap, const char *s, size_t n) {
    if (n > cap - 1) {
        n = cap - 1;
        while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80) n--;
    }
    memcpy(out, s, n);
    out[n] = 0;
}

static uint64_t unix_seconds(uint64_t filetime) {
    return filetime > PLAT_FILETIME_UNIX_EPOCH ? (filetime - PLAT_FILETIME_UNIX_EPOCH) / PLAT_FILETIME_PER_SECOND : 0;
}

/* ---- the log --------------------------------------------------------------------------------------------------- */

/* One line for each line of the text. Control characters other than tab become spaces. Only the script thread
 * writes; a line is complete before nlog counts it. */
static void log_add(Script *s, const char *prefix, const char *t, size_t n) {
    for (size_t i = 0;;) {
        long k = plat_atomic_get(&s->nlog);
        if (k >= SCRIPT_LOG_LINES) return;
        size_t e = i;
        while (e < n && t[e] != '\n') e++;
        size_t end = e > i && t[e - 1] == '\r' ? e - 1 : e;
        char *line = s->log[k];
        size_t pl = strlen(prefix);
        memcpy(line, prefix, pl);
        copy_cut(line + pl, sizeof s->log[k] - pl, t + i, end - i);
        for (char *c = line; *c; c++) if ((unsigned char)*c < 0x20 && *c != '\t') *c = ' ';
        plat_atomic_set(&s->nlog, k + 1);
        if (e + 1 >= n) return;   /* the end, or a newline at the end: no empty line after it */
        i = e + 1;
    }
}

static void sb_warn(void *ud, const char *msg, int tocont) {
    Script *s = ud;
    if (!s->warn_cont && !tocont && msg[0] == '@') return;   /* "@on", "@off": control messages */
    size_t n = strlen(msg);
    size_t room = sizeof s->warn - 1 - (size_t)s->warn_len;
    if (n > room) n = room;
    memcpy(s->warn + s->warn_len, msg, n);
    s->warn_len += (int)n;
    s->warn[s->warn_len] = 0;
    s->warn_cont = tocont != 0;
    if (!tocont) {
        log_add(s, "Warning: ", s->warn, (size_t)s->warn_len);
        s->warn_len = 0;
        s->warn[0] = 0;
    }
}

/* ---- memory, the hook, stops ----------------------------------------------------------------------------------- */

static void *sb_alloc(void *ud, void *ptr, size_t osize, size_t nsize) {
    Script *s = ud;
    size_t old = ptr ? osize : 0;
    if (nsize == 0) {
        free(ptr);
        s->mem -= old;
        return NULL;
    }
    if (nsize > old && s->mem - old + nsize > s->mem_limit) {
        s->stop = s->stop ? s->stop : STOP_MEMORY;
        return NULL;
    }
    void *p = realloc(ptr, nsize);
    if (!p) {
        if (nsize > old) s->stop = s->stop ? s->stop : STOP_MEMORY;
        return NULL;
    }
    s->mem = s->mem - old + nsize;
    return p;
}

static uint64_t script_time(Script *s, uint64_t now) {
    uint64_t used = now - s->start_ms;
    return used > s->waited_ms ? used - s->waited_ms : 0;
}

static void sb_hook(lua_State *L, lua_Debug *ar);

/* Raises the stop again. The hook then runs after each instruction, so the next instruction raises it too. The main
 * thread gets the same hook: when the stop is in a coroutine, coroutine.resume gives the error to the main thread,
 * which must not continue. A new coroutine gets the hook of the main thread. */
static int raise_stop(lua_State *L, Script *s) {
    lua_sethook(L, sb_hook, LUA_MASKCOUNT, 1);
    if (s->L && s->L != L) lua_sethook(s->L, sb_hook, LUA_MASKCOUNT, 1);
    return luaL_error(L, "%s", stop_text(s->stop));
}

static void sb_hook(lua_State *L, lua_Debug *ar) {
    (void)ar;
    Script *s = script_of(L);
    if (!s->stop) {
        s->count += HOOK_EVERY;
        if (s->count > s->limits.instructions || script_time(s, plat_ticks_ms()) > s->limits.time_ms) s->stop = STOP_TIME;
        else if (plat_atomic_get(&s->cancel)) s->stop = STOP_CANCEL;
    }
    if (s->stop) raise_stop(L, s);
}

/* ---- the sandbox wrappers -------------------------------------------------------------------------------------- */

/* Calls upvalue 1 with all arguments and returns all its results. */
static int call_original(lua_State *L) {
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_insert(L, 1);
    lua_call(L, lua_gettop(L) - 1, LUA_MULTRET);
    return lua_gettop(L);
}

static int protected_done(lua_State *L, int status, lua_KContext ctx) {
    (void)status; (void)ctx;
    Script *s = script_of(L);
    if (s->stop) return raise_stop(L, s);
    return lua_gettop(L);
}

/* pcall and xpcall: the original runs with a continuation, so a coroutine can still yield inside it. A stop that
 * the original caught is raised again. */
static int sb_pcall(lua_State *L) {
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_insert(L, 1);
    lua_callk(L, lua_gettop(L) - 1, LUA_MULTRET, 0, protected_done);
    return protected_done(L, LUA_OK, 0);
}

static int sb_load(lua_State *L) {
    if (lua_type(L, 1) == LUA_TSTRING) {
        size_t n;
        const char *c = lua_tolstring(L, 1, &n);
        if (n && c[0] == LUA_SIGNATURE[0]) {
            lua_pushnil(L);
            lua_pushliteral(L, "Scripts can't load bytecode.");
            return 2;
        }
    }
    if (lua_gettop(L) < 3) lua_settop(L, 3);   /* an env argument (4) stays as the script gave it, or none */
    lua_pushliteral(L, "t");
    lua_replace(L, 3);
    return call_original(L);
}

static int sb_pattern(lua_State *L) {
    size_t n = 0;
    if (lua_type(L, 1) == LUA_TSTRING) lua_tolstring(L, 1, &n);
    if (n > SCRIPT_PATTERN_MAX) return luaL_error(L, "The text is too long for a pattern (1 MB at most).");
    return call_original(L);
}

/* table.move runs its loop in C, where the hook cannot stop it. A range of more than TABLE_MOVE_MAX values cannot
 * hold values anyway (the memory limit), so it is refused. */
static int sb_table_move(lua_State *L) {
    lua_Integer f = luaL_checkinteger(L, 2), e = luaL_checkinteger(L, 3);
    if (e >= f && (lua_Unsigned)e - (lua_Unsigned)f >= TABLE_MOVE_MAX) return luaL_error(L, "The range of table.move is too big.");
    return call_original(L);
}

static int sb_setmetatable(lua_State *L) {
    if (lua_type(L, 2) == LUA_TTABLE) {
        lua_pushliteral(L, "__gc");
        if (lua_rawget(L, 2) != LUA_TNIL) return luaL_error(L, "A script can't use __gc.");
        lua_pop(L, 1);
    }
    return call_original(L);
}

/* Replaces t[name] (t at index idx) with fn, which gets the old value as upvalue 1. */
static void wrap(lua_State *L, int idx, const char *name, lua_CFunction fn) {
    idx = lua_absindex(L, idx);
    lua_getfield(L, idx, name);
    lua_pushcclosure(L, fn, 1);
    lua_setfield(L, idx, name);
}

static void set_nil(lua_State *L, int idx, const char *name) {
    idx = lua_absindex(L, idx);
    lua_pushnil(L);
    lua_setfield(L, idx, name);
}

/* ---- paths ----------------------------------------------------------------------------------------------------- */

/* An error of the conqueror functions, at the line of the script: the frames of the prelude are skipped. */
static int api_error(lua_State *L, const char *fmt, ...) {
    lua_Debug ar;
    bool where = false;
    for (int level = 1; !where && lua_getstack(L, level, &ar); level++) {
        lua_getinfo(L, "Sl", &ar);
        if (ar.currentline > 0 && strcmp(ar.short_src, "prelude") != 0) {
            lua_pushfstring(L, "%s:%d: ", ar.short_src, ar.currentline);
            where = true;
        }
    }
    if (!where) lua_pushliteral(L, "");
    va_list ap;
    va_start(ap, fmt);
    lua_pushvfstring(L, fmt, ap);
    va_end(ap);
    lua_concat(L, 2);
    return lua_error(L);
}

static bool is_full(const char *p) {
    bool drive = ((p[0] >= 'A' && p[0] <= 'Z') || (p[0] >= 'a' && p[0] <= 'z')) && p[1] == ':' && (p[2] == '\\' || p[2] == '/');
    bool unc = (p[0] == '\\' || p[0] == '/') && (p[1] == '\\' || p[1] == '/');
    return drive || unc;
}

/* The value at idx as a full path after path_normalize, in s->w_full, and pushed as UTF-8. Raises an error for a
 * value that is not text or not a full path. */
static void push_full_path(lua_State *L, Script *s, int idx, const char *what) {
    size_t n = 0;
    const char *p = lua_type(L, idx) == LUA_TSTRING ? lua_tolstring(L, idx, &n) : NULL;
    if (!p) api_error(L, "%s must be a path (text), not %s.", what, luaL_typename(L, idx));
    if (!n || n > WBUF - 1 || !utf8_ok(p, n) || !is_full(p))
        api_error(L, "%s must be a full path, such as C:\\Data\\a.txt.", what);
    if (w_from_u8(s->w_in, WBUF, p, (int)n) <= 0 || !path_normalize(s->w_full, WBUF, s->w_in))
        api_error(L, "%s must be a full path, such as C:\\Data\\a.txt.", what);
    if (u8_from_w(s->u8, PATH_U8, s->w_full, -1) <= 0) api_error(L, "%s is not a valid path.", what);
    lua_pushstring(L, s->u8);
}

static void set_int(lua_State *L, const char *k, lua_Integer v) { lua_pushinteger(L, v); lua_setfield(L, -2, k); }
static void set_str(lua_State *L, const char *k, const char *v) { if (v) { lua_pushstring(L, v); lua_setfield(L, -2, k); } }
static void set_bool(lua_State *L, const char *k, bool v) { lua_pushboolean(L, v); lua_setfield(L, -2, k); }
static void set_time(lua_State *L, const char *k, uint64_t ft) { if (ft) set_int(L, k, (lua_Integer)unix_seconds(ft)); }

/* ---- conqueror.info, conqueror.list ---------------------------------------------------------------------------- */

static int sb_info(lua_State *L) {
    Script *s = script_of(L);
    if (s->stop) return raise_stop(L, s);   /* a stop that a coroutine.resume caught */
    push_full_path(L, s, 1, "The path");
    path_for_api(s->w_api, WBUF, s->w_full);
    PlatFileInfo fi;
    if (!plat_path_info(s->w_api, false, &fi)) { lua_pushnil(L); return 1; }
    lua_createtable(L, 0, 4);
    set_bool(L, "is_dir", (fi.attrs & PLAT_ATTR_DIRECTORY) != 0);
    set_int(L, "size", (lua_Integer)fi.size);
    set_time(L, "modified", fi.written);
    set_time(L, "created", fi.created);
    return 1;
}

typedef struct DirBox { PlatDir *d; } DirBox;

static int dir_close(lua_State *L) {
    DirBox *b = luaL_checkudata(L, 1, "conqueror.dir");
    if (b->d) { plat_dir_close(b->d); b->d = NULL; }
    return 0;
}

static int sb_list(lua_State *L) {
    Script *s = script_of(L);
    if (s->stop) return raise_stop(L, s);   /* a stop that a coroutine.resume caught */
    push_full_path(L, s, 1, "The folder");
    wcscpy(s->w_in, s->w_full);   /* w_in keeps the folder; w_full can change below */
    path_for_api(s->w_api, WBUF, s->w_in);
    DirBox *b = lua_newuserdatauv(L, sizeof *b, 0);
    b->d = NULL;
    luaL_setmetatable(L, "conqueror.dir");
    lua_toclose(L, -1);
    int box = lua_gettop(L);
    b->d = plat_dir_open(s->w_api, PLAT_DIR_LARGE_FETCH);
    if (!b->d) { lua_pushnil(L); return 1; }
    lua_newtable(L);
    int n = 0;
    PlatDirEntry e;
    while (n < SCRIPT_LIST_MAX && plat_dir_next(b->d, &e)) {
        if (!wcscmp(e.name, L".") || !wcscmp(e.name, L"..")) continue;
        if (!path_join(s->w_join, WBUF, s->w_in, e.name)) continue;
        lua_createtable(L, 0, 5);
        if (u8_from_w(s->u8, PATH_U8, e.name, -1) <= 0) { lua_pop(L, 1); continue; }
        set_str(L, "name", s->u8);
        if (u8_from_w(s->u8, PATH_U8, s->w_join, -1) <= 0) { lua_pop(L, 1); continue; }
        set_str(L, "path", s->u8);
        set_bool(L, "is_dir", (e.attrs & PLAT_ATTR_DIRECTORY) != 0);
        set_int(L, "size", (lua_Integer)e.size);
        set_time(L, "modified", e.written);
        lua_rawseti(L, -2, ++n);
    }
    lua_closeslot(L, box);
    return 1;
}

/* conqueror.read(path [, max]): the first bytes of a file as text (max: SCRIPT_READ_MAX at most and by default), or
 * nil. It only reads. The buffer is a userdata, so an error after the open frees it; no Lua call runs while the file
 * is open. */
static int sb_read(lua_State *L) {
    Script *s = script_of(L);
    if (s->stop) return raise_stop(L, s);
    lua_Integer max = luaL_optinteger(L, 2, SCRIPT_READ_MAX);
    if (max <= 0 || max > SCRIPT_READ_MAX) max = SCRIPT_READ_MAX;
    push_full_path(L, s, 1, "The file");
    path_for_api(s->w_api, WBUF, s->w_full);
    char *buf = lua_newuserdatauv(L, (size_t)max, 0);
    uint32_t total = 0;
    bool ok = false;
    PlatFile *f = plat_file_open(s->w_api, PLAT_OPEN_READ | PLAT_SHARE_ALL | PLAT_OPEN_SEQUENTIAL);
    if (f) {
        ok = true;
        uint32_t got = 0;
        while (total < (uint32_t)max && (ok = plat_file_read(f, buf + total, (uint32_t)max - total, &got)) && got) total += got;
        plat_file_close(f);
    }
    if (!ok) { lua_pushnil(L); return 1; }
    lua_pushlstring(L, buf, total);
    return 1;
}

/* ---- conqueror.now, conqueror.date, conqueror.log -------------------------------------------------------------- */

static int sb_now(lua_State *L) {
    lua_pushinteger(L, (lua_Integer)unix_seconds(plat_time_now()));
    return 1;
}

static int sb_date(lua_State *L) {
    lua_Integer sec = luaL_checkinteger(L, 1);
    luaL_argcheck(L, sec >= 0 && sec < 253402300800ll, 1, "the time must be from 1970 to 9999");
    PlatDate d;
    if (!plat_time_to_local((uint64_t)sec * PLAT_FILETIME_PER_SECOND + PLAT_FILETIME_UNIX_EPOCH, &d)) {
        lua_pushnil(L);
        return 1;
    }
    lua_createtable(L, 0, 7);
    set_int(L, "year", d.year);
    set_int(L, "month", d.month);
    set_int(L, "day", d.day);
    set_int(L, "hour", d.hour);
    set_int(L, "min", d.minute);
    set_int(L, "sec", d.second);
    set_int(L, "wday", d.weekday + 1);
    return 1;
}

/* conqueror.put(key, value): one result pair for the owner (plugins: a cell, a preview text, a sidebar entry). The
 * strings are copied before anything can raise an error after the malloc. */
static int sb_put(lua_State *L) {
    Script *s = script_of(L);
    if (s->stop) return raise_stop(L, s);
    size_t kn, vn;
    const char *k = luaL_checklstring(L, 1, &kn);
    const char *v = luaL_tolstring(L, 2, &vn);
    if (kn > SCRIPT_PUT_KEY || !utf8_ok(k, kn)) return api_error(L, "The key must be UTF-8 text of %d bytes at most.", SCRIPT_PUT_KEY);
    if (!utf8_ok(v, vn)) return api_error(L, "The value must be UTF-8 text.");
    if (s->nout >= SCRIPT_PUT_MAX || s->out_bytes + kn + vn > SCRIPT_PUT_BYTES) return api_error(L, "The script gave too many results.");
    if (s->nout == s->out_cap) {
        int nc = s->out_cap ? s->out_cap * 2 : 64;
        char **a = realloc(s->out_k, sizeof *a * (size_t)nc);
        if (!a) return api_error(L, "%s", stop_text(STOP_MEMORY));
        s->out_k = a;
        char **b = realloc(s->out_v, sizeof *b * (size_t)nc);
        if (!b) return api_error(L, "%s", stop_text(STOP_MEMORY));
        s->out_v = b;
        s->out_cap = nc;
    }
    char *kc = malloc(kn + 1), *vc = malloc(vn + 1);
    if (!kc || !vc) { free(kc); free(vc); return api_error(L, "%s", stop_text(STOP_MEMORY)); }
    memcpy(kc, k, kn + 1);
    memcpy(vc, v, vn + 1);
    s->out_k[s->nout] = kc;
    s->out_v[s->nout] = vc;
    s->nout++;
    s->out_bytes += kn + vn;
    return 0;
}

static int sb_log(lua_State *L) {
    Script *s = script_of(L);
    int n = lua_gettop(L);
    luaL_Buffer b;
    luaL_buffinit(L, &b);
    for (int i = 1; i <= n; i++) {
        if (i > 1) luaL_addchar(&b, '\t');
        luaL_tolstring(L, i, NULL);
        luaL_addvalue(&b);
    }
    luaL_pushresult(&b);
    size_t len;
    const char *t = lua_tolstring(L, -1, &len);
    log_add(s, "", t, len);
    return 0;
}

/* ---- conqueror.run: the call channel --------------------------------------------------------------------------- */

/* Adds the item at idx (a path or a table with a path field) to the table at list. */
static void add_item(lua_State *L, Script *s, int idx, int list, int *n) {
    idx = lua_absindex(L, idx);
    if (lua_type(L, idx) == LUA_TTABLE) {
        lua_getfield(L, idx, "path");
        idx = lua_gettop(L);
    }
    if (*n >= SCRIPT_CALL_ITEMS) api_error(L, "A command call can have %d items at most.", SCRIPT_CALL_ITEMS);
    push_full_path(L, s, idx, "An item");
    lua_rawseti(L, list, ++*n);
}

static int sb_run(lua_State *L) {
    Script *s = script_of(L);
    if (s->stop) return raise_stop(L, s);   /* a stop that a coroutine.resume caught */
    if (s->no_commands) {   /* a plugin column, previewer or sidebar section: false, and the reason */
        lua_pushboolean(L, 0);
        lua_createtable(L, 0, 4);
        set_int(L, "done", 0);
        set_int(L, "failed", 0);
        set_int(L, "skipped", 0);
        set_str(L, "message", "A plugin column, previewer or sidebar section can't run commands.");
        return 2;
    }
    size_t cl;
    const char *command = luaL_checklstring(L, 1, &cl);
    if (!cl || cl >= sizeof s->call.command) return api_error(L, "The command name is not valid.");
    for (size_t i = 0; i < cl; i++)
        if ((unsigned char)command[i] < 0x20 || (unsigned char)command[i] > 0x7E)
            return api_error(L, "The command name is not valid.");
    int nwords = lua_gettop(L) - 2;
    if (nwords < 0) nwords = 0;
    if (nwords > CMD_MAX_ARGS) return api_error(L, "A command call can have %d words at most.", CMD_MAX_ARGS);
    lua_settop(L, nwords + 2);
    for (int i = 3; i <= nwords + 2; i++) {
        int t = lua_type(L, i);
        if (t != LUA_TSTRING && t != LUA_TNUMBER)
            return api_error(L, "Word %d of the command must be text, not %s.", i - 2, luaL_typename(L, i));
        size_t wl;
        const char *w = lua_tolstring(L, i, &wl);   /* a number becomes text in place */
        if (wl > CMD_LINE_MAX || !utf8_ok(w, wl)) return api_error(L, "Word %d of the command is not valid text.", i - 2);
    }

    /* The items: a new table of full paths (the strings stay there during the wait). */
    lua_newtable(L);
    int list = lua_gettop(L);
    int n = 0;
    int it = 2;
    if (lua_type(L, it) == LUA_TSTRING) add_item(L, s, it, list, &n);
    else if (lua_type(L, it) == LUA_TTABLE) {
        lua_getfield(L, it, "path");
        bool one = !lua_isnil(L, -1);
        lua_pop(L, 1);
        if (one) add_item(L, s, it, list, &n);
        else {
            lua_Integer count = luaL_len(L, it);
            for (lua_Integer i = 1; i <= count; i++) {
                lua_geti(L, it, i);
                add_item(L, s, -1, list, &n);
                lua_settop(L, list);
            }
        }
    } else if (!lua_isnil(L, it) && !lua_isnone(L, it))
        return api_error(L, "The items must be a path, an item or a list of them, not %s.", luaL_typename(L, it));
    lua_settop(L, list);
    const char **paths = lua_newuserdatauv(L, sizeof(char *) * (size_t)(n ? n : 1), 0);
    for (int i = 0; i < n; i++) {
        lua_rawgeti(L, list, i + 1);
        paths[i] = lua_tostring(L, -1);   /* the string stays in `list` */
        lua_pop(L, 1);
    }

    if (++s->calls > s->limits.calls) {
        s->stop = STOP_CALLS;
        return raise_stop(L, s);
    }
    if (plat_atomic_get(&s->cancel)) {
        s->stop = s->stop ? s->stop : STOP_CANCEL;
        return raise_stop(L, s);
    }

    /* Post the call. From here to the answer, no Lua call raises an error and no lock is held across one. */
    plat_lock(&s->lock);
    memset(&s->call, 0, sizeof s->call);
    memcpy(s->call.command, command, cl);
    s->call.argc = nwords;
    for (int i = 0; i < nwords; i++) s->call.argv[i] = lua_tostring(L, i + 3);
    s->call.npaths = n;
    s->call.paths = paths;
    s->answered = false;
    s->call_since = plat_ticks_ms();
    s->state = SCRIPT_CALL;
    plat_unlock(&s->lock);
    plat_lock(&s->wake_lock);
    if (!s->owner_gone && s->wake) s->wake(s->ctx);
    plat_unlock(&s->wake_lock);

    ScriptAnswer a;
    memset(&a, 0, sizeof a);
    bool cancelled = false;
    for (;;) {
        plat_wait(s->answer_ev, PLAT_FOREVER);
        plat_lock(&s->lock);
        bool done = s->answered;
        cancelled = !done && plat_atomic_get(&s->cancel);
        if (done || cancelled) {
            a = s->answer;
            if (s->call_since) s->waited_ms += plat_ticks_ms() - s->call_since;   /* script_answer did it */
            s->call_since = 0;
            memset(&s->call, 0, sizeof s->call);
            s->state = SCRIPT_RUNNING;
        }
        plat_unlock(&s->lock);
        if (done || cancelled) break;
    }
    if (cancelled) {
        s->stop = s->stop ? s->stop : STOP_CANCEL;
        return raise_stop(L, s);
    }

    lua_pushboolean(L, a.ok);
    lua_createtable(L, 0, 4);
    set_int(L, "done", a.done);
    set_int(L, "failed", a.failed);
    set_int(L, "skipped", a.skipped);
    a.message[sizeof a.message - 1] = 0;
    if (a.message[0]) set_str(L, "message", a.message);
    return 2;
}

/* ---- the state of a run ---------------------------------------------------------------------------------------- */

/* The wrappers of the prelude. They call conqueror.run, so the owner sees the same calls. */
static const char prelude[] =
    "local run, tostring = conqueror.run, tostring\n"
    "function conqueror.move(items, folder) return run('move', items, folder) end\n"
    "function conqueror.copy(items, folder) return run('copy', items, folder) end\n"
    "function conqueror.delete(items) return run('delete', items) end\n"
    "function conqueror.notify(text) return run('notify', nil, tostring(text)) end\n"
    "function conqueror.open_tab(folder) return run('tab new', nil, folder) end\n";

static void push_item(lua_State *L, Script *s, const char *path) {
    lua_createtable(L, 0, 9);
    set_str(L, "path", path);
    const char *nm = path;
    for (const char *p = path; *p; p++) if (*p == '\\' || *p == '/') nm = p + 1;
    set_str(L, "name", nm);
    const char *dot = strrchr(nm, '.');
    bool has_ext = dot && dot != nm;
    lua_pushlstring(L, nm, has_ext ? (size_t)(dot - nm) : strlen(nm));
    lua_setfield(L, -2, "stem");
    set_str(L, "ext", has_ext ? dot + 1 : "");
    size_t dl = (size_t)(nm - path);
    if (dl > 3) dl--;   /* without the separator, but "C:\" stays */
    lua_pushlstring(L, path, dl);
    lua_setfield(L, -2, "dir");
    PlatFileInfo fi;
    bool ok = w_from_u8(s->w_in, WBUF, path, -1) > 0;
    if (ok) path_for_api(s->w_api, WBUF, s->w_in);
    if (ok && plat_path_info(s->w_api, false, &fi)) {
        set_bool(L, "is_dir", (fi.attrs & PLAT_ATTR_DIRECTORY) != 0);
        set_int(L, "size", (lua_Integer)fi.size);
        set_time(L, "modified", fi.written);
        set_time(L, "created", fi.created);
    } else set_bool(L, "is_dir", false);
}

/* True when Lua reads the text in a different way from the review sheet, which could then hide a part of the
 * script: a NUL byte (the sheet stops at it, but Lua reads past it in a comment or a long string), or a CR that is
 * not in a CR LF or LF CR pair (Lua starts a new line at it, but the sheet shows a space). The pairs are found as
 * the Lua lexer finds them (inclinenumber in llex.c). */
static bool text_hides(const char *t, size_t n) {
    for (size_t i = 0; i < n; i++) {
        char c = t[i];
        if (!c) return true;
        if (c != '\n' && c != '\r') continue;
        if (i + 1 < n && (t[i + 1] == '\n' || t[i + 1] == '\r') && t[i + 1] != c) i++;   /* a pair: one line end */
        else if (c == '\r') return true;
    }
    return false;
}

/* Runs in protected mode: the sandbox, the conqueror table, the prelude, then the script. */
static int sb_main(lua_State *L) {
    Script *s = script_of(L);
    static const luaL_Reg libs[] = {
        { LUA_GNAME, luaopen_base }, { LUA_COLIBNAME, luaopen_coroutine }, { LUA_STRLIBNAME, luaopen_string },
        { LUA_TABLIBNAME, luaopen_table }, { LUA_MATHLIBNAME, luaopen_math }, { LUA_UTF8LIBNAME, luaopen_utf8 },
    };
    for (size_t i = 0; i < sizeof libs / sizeof libs[0]; i++) {
        luaL_requiref(L, libs[i].name, libs[i].func, 1);
        lua_pop(L, 1);
    }
    lua_pushglobaltable(L);
    int g = lua_gettop(L);
    set_nil(L, g, "dofile");
    set_nil(L, g, "loadfile");
    set_nil(L, g, "require");
    set_nil(L, g, "collectgarbage");
    wrap(L, g, "load", sb_load);
    wrap(L, g, "pcall", sb_pcall);
    wrap(L, g, "xpcall", sb_pcall);
    wrap(L, g, "setmetatable", sb_setmetatable);
    lua_getfield(L, g, LUA_STRLIBNAME);   /* also the methods of strings: the string metatable uses this table */
    set_nil(L, -1, "dump");
    wrap(L, -1, "find", sb_pattern);
    wrap(L, -1, "match", sb_pattern);
    wrap(L, -1, "gmatch", sb_pattern);
    wrap(L, -1, "gsub", sb_pattern);
    lua_pop(L, 1);
    lua_getfield(L, g, LUA_TABLIBNAME);
    wrap(L, -1, "move", sb_table_move);
    lua_pop(L, 1);
    /* package.loaded keeps the libraries: no script can reach it without require. */

    luaL_newmetatable(L, "conqueror.dir");
    lua_pushcfunction(L, dir_close);
    lua_setfield(L, -2, "__gc");
    lua_pushcfunction(L, dir_close);
    lua_setfield(L, -2, "__close");
    lua_pop(L, 1);

    static const luaL_Reg api[] = {
        { "run", sb_run }, { "log", sb_log }, { "info", sb_info }, { "list", sb_list }, { "now", sb_now },
        { "date", sb_date }, { "put", sb_put }, { "read", sb_read }, { NULL, NULL },
    };
    luaL_newlib(L, api);
    set_str(L, "rule", s->rule);
    set_str(L, "trigger", s->trigger);
    set_str(L, "peer", s->peer);
    set_str(L, "url", s->url);
    set_bool(L, "dry_run", s->dry_run);
    lua_createtable(L, s->npaths, 0);
    for (int i = 0; i < s->npaths; i++) {
        push_item(L, s, s->paths[i]);
        lua_rawseti(L, -2, i + 1);
    }
    lua_setfield(L, -2, "items");
    lua_getfield(L, -1, "log");
    lua_setfield(L, g, "print");
    lua_setfield(L, g, "conqueror");

    if (luaL_loadbufferx(L, prelude, sizeof prelude - 1, "=prelude", "t") != LUA_OK) return lua_error(L);
    lua_call(L, 0, 0);

    if (s->len > SCRIPT_FILE_MAX) {
        lua_pushliteral(L, "The script file is too big.");
        return lua_error(L);
    }
    if (s->len && s->text[0] == LUA_SIGNATURE[0]) {
        lua_pushliteral(L, "Scripts can't load bytecode.");
        return lua_error(L);
    }
    if (text_hides(s->text, s->len)) {
        lua_pushliteral(L, "The script has a NUL byte or a CR without LF. Save it with CR LF or LF line ends only.");
        return lua_error(L);
    }
    char chunk[128];
    snprintf(chunk, sizeof chunk, "=%s", s->name);
    if (luaL_loadbufferx(L, s->text, s->len, chunk, "t") != LUA_OK) return lua_error(L);
    lua_call(L, 0, 0);
    return 0;
}

/* ---- the script thread ----------------------------------------------------------------------------------------- */

static void release(Script *s) {
    if (plat_atomic_dec(&s->refs) != 0) return;
    if (s->answer_ev) plat_event_free(s->answer_ev);
    for (int i = 0; i < s->npaths; i++) free(s->paths[i]);
    free(s->paths);
    for (int i = 0; i < s->nout; i++) { free(s->out_k[i]); free(s->out_v[i]); }
    free(s->out_k);
    free(s->out_v);
    free(s->name);
    free(s->text);
    free(s->rule);
    free(s->trigger);
    free(s->peer);
    free(s->url);
    free(s);
}

static void finish(Script *s, bool ok, const char *err) {
    plat_lock(&s->lock);
    if (!ok) {
        const char *e = *err ? err : "The script failed.";
        copy_cut(s->error, sizeof s->error, e, strlen(e));
    }
    s->state = ok ? SCRIPT_DONE : SCRIPT_FAILED;
    plat_unlock(&s->lock);
    plat_lock(&s->wake_lock);
    if (!s->owner_gone && s->wake) s->wake(s->ctx);
    plat_unlock(&s->wake_lock);
}

static unsigned script_main(void *arg) {
    Script *s = arg;
    char err[256] = "";
    lua_State *L = lua_newstate(sb_alloc, s);
    bool ok = false;
    if (!L) snprintf(err, sizeof err, "%s", stop_text(STOP_MEMORY));
    else {
        s->L = L;
        lua_setwarnf(L, sb_warn, s);
        lua_sethook(L, sb_hook, LUA_MASKCOUNT, HOOK_EVERY);
        lua_pushcfunction(L, sb_main);
        int st = lua_pcall(L, 0, 0, 0);
        if (s->stop) snprintf(err, sizeof err, "%s", stop_text(s->stop));
        else if (st == LUA_ERRMEM) snprintf(err, sizeof err, "%s", stop_text(STOP_MEMORY));
        else if (st != LUA_OK) {
            size_t n = 0;
            const char *m = lua_type(L, -1) == LUA_TSTRING ? lua_tolstring(L, -1, &n) : NULL;
            if (m) copy_cut(err, sizeof err, m, n);
            else snprintf(err, sizeof err, "The script stopped with an error that is not text.");
        } else ok = true;
        lua_close(L);
        s->L = NULL;
    }
    finish(s, ok, err);
    release(s);
    return 0;
}

/* ---- the owner's functions ------------------------------------------------------------------------------------- */

static char *dup_or_null(const char *t) {
    if (!t) return NULL;
    size_t n = strlen(t);
    char *c = malloc(n + 1);
    if (c) memcpy(c, t, n + 1);
    return c;
}

Script *script_start(const ScriptStart *st) {
    if (!st || !st->text) return NULL;
    Script *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    s->refs = 1;
    plat_lock_init(&s->lock);
    plat_lock_init(&s->wake_lock);
    s->answer_ev = plat_event_new(false, false);
    s->name = dup_or_null(st->name && *st->name ? st->name : "script.lua");
    s->text = malloc(st->len ? st->len : 1);
    s->len = st->len;
    if (s->text) memcpy(s->text, st->text, st->len);
    s->rule = dup_or_null(st->rule);
    s->trigger = dup_or_null(st->trigger);
    s->peer = dup_or_null(st->peer);
    s->url = dup_or_null(st->url);
    bool ok = s->answer_ev && s->name && s->text && (!st->rule || s->rule) && (!st->trigger || s->trigger) &&
              (!st->peer || s->peer) && (!st->url || s->url);
    if (ok && st->npaths > 0) {
        s->paths = calloc((size_t)st->npaths, sizeof *s->paths);
        ok = s->paths != NULL;
        for (int i = 0; ok && i < st->npaths; i++) {
            s->paths[i] = dup_or_null(st->paths[i] ? st->paths[i] : "");
            ok = s->paths[i] != NULL;
            s->npaths = i + 1;
        }
    }
    if (!ok) { release(s); return NULL; }
    s->dry_run = st->dry_run;
    s->no_commands = st->no_commands;
    script_default_limits(&s->limits);
    if (st->limits.instructions) s->limits.instructions = st->limits.instructions;
    if (st->limits.time_ms) s->limits.time_ms = st->limits.time_ms;
    if (st->limits.memory_mb) s->limits.memory_mb = st->limits.memory_mb;
    if (st->limits.calls) s->limits.calls = st->limits.calls;
    s->mem_limit = (size_t)s->limits.memory_mb * 1024 * 1024;
    s->wake = st->wake;
    s->ctx = st->ctx;
    s->state = SCRIPT_RUNNING;
    s->start_ms = plat_ticks_ms();
    s->refs = 2;
    s->thread = plat_thread_start(script_main, s);
    if (!s->thread) { s->refs = 1; release(s); return NULL; }
    return s;
}

ScriptState script_poll(Script *s, const ScriptCall **call) {
    plat_lock(&s->lock);
    ScriptState st = s->state;
    if (call) *call = st == SCRIPT_CALL ? &s->call : NULL;
    plat_unlock(&s->lock);
    return st;
}

void script_answer(Script *s, const ScriptAnswer *a) {
    bool set = false;
    plat_lock(&s->lock);
    if (s->state == SCRIPT_CALL && !s->answered) {
        s->answer = *a;
        s->answered = true;
        s->state = SCRIPT_RUNNING;   /* script_poll does not give the same call again */
        s->waited_ms += plat_ticks_ms() - s->call_since;   /* the wait ends now, for script_overdue too */
        s->call_since = 0;
        set = true;
    }
    plat_unlock(&s->lock);
    if (set) plat_event_set(s->answer_ev);
}

bool script_overdue(Script *s) {
    plat_lock(&s->lock);
    bool over = s->state == SCRIPT_RUNNING &&
                script_time(s, plat_ticks_ms()) > (uint64_t)s->limits.time_ms + SCRIPT_OVERDUE_MS;
    plat_unlock(&s->lock);
    return over;
}

void script_cancel(Script *s) {
    plat_atomic_set(&s->cancel, 1);
    plat_event_set(s->answer_ev);
}

int script_log(Script *s, const char **lines, int cap) {
    int n = (int)plat_atomic_get(&s->nlog);
    if (n > cap) n = cap;
    for (int i = 0; i < n; i++) lines[i] = s->log[i];
    return n;
}

int script_output(Script *s, int i, const char **key, const char **value) {
    plat_lock(&s->lock);
    bool ended = s->state == SCRIPT_DONE || s->state == SCRIPT_FAILED;
    plat_unlock(&s->lock);
    if (!ended) return 0;
    if (i < 0 || i >= s->nout) return s->nout;
    if (key) *key = s->out_k[i];
    if (value) *value = s->out_v[i];
    return s->nout;
}

const char *script_error(Script *s) {
    plat_lock(&s->lock);
    const char *e = s->state == SCRIPT_FAILED ? s->error : "";
    plat_unlock(&s->lock);
    return e;
}

void script_free(Script *s) {
    if (!s) return;
    bool overdue = script_overdue(s);
    script_cancel(s);
    plat_thread_join(s->thread, overdue ? 50 : 2000);
    plat_lock(&s->wake_lock);
    s->owner_gone = true;
    plat_unlock(&s->wake_lock);
    plat_thread_free(s->thread);
    s->thread = NULL;
    release(s);
}
