/* edlsp.c: a client of the Language Server Protocol: the programs, the process and its threads (edlsp.h). The parts
 * of the answers are in edlsp_read.c. */
#include "edlsp.h"
#include "../plat/plat_launch.h"
#include "../plat/plat_paths.h"
#include "../plat/plat_proc.h"
#include "../plat/plat_sync.h"
#include "../plat/plat_time.h"
#include "../util.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- the servers ------------------------------------------------------------------------------------------------ */

static const EdLspServer servers[] = {
    { "clangd", "", ".c=c;.h=c;.cpp=cpp;.cc=cpp;.cxx=cpp;.hpp=cpp;.hh=cpp;.hxx=cpp;.m=objective-c;.mm=objective-cpp;",
      "compile_commands.json;compile_flags.txt;.clangd;CMakeLists.txt" },
    { "rust-analyzer", "", ".rs=rust;", "Cargo.toml" },
    { "gopls", "", ".go=go;", "go.work;go.mod" },
    { "pyright-langserver", "--stdio", ".py=python;.pyi=python;.pyw=python;",
      "pyrightconfig.json;pyproject.toml;setup.py;setup.cfg;requirements.txt" },
    { "typescript-language-server", "--stdio",
      ".ts=typescript;.mts=typescript;.cts=typescript;.tsx=typescriptreact;.js=javascript;.mjs=javascript;.cjs=javascript;.jsx=javascriptreact;",
      "tsconfig.json;jsconfig.json;package.json" },
    { "lua-language-server", "", ".lua=lua;", ".luarc.json;.luarc.jsonc" },
    { "zls", "", ".zig=zig;", "build.zig" },
    { "bash-language-server", "start", ".sh=shellscript;.bash=shellscript;", "" },
};

int edlsp_server_count(void) { return countof(servers); }
const EdLspServer *edlsp_server_at(int i) { return i >= 0 && i < countof(servers) ? &servers[i] : NULL; }

const EdLspServer *edlsp_server_for(const char *name, char *id, int cap) {
    const char *dot = name ? strrchr(name, '.') : NULL;
    char key[16];
    if (!dot || strlen(dot) + 2 > sizeof key) return NULL;
    int n = 0;
    for (const char *p = dot; *p; p++) key[n++] = *p >= 'A' && *p <= 'Z' ? (char)(*p + 32) : *p;
    key[n++] = '=';
    key[n] = 0;
    for (int i = 0; i < countof(servers); i++) {
        const char *p = strstr(servers[i].exts, key);
        if (!p) continue;
        p += n;
        int k = (int)strcspn(p, ";");
        if (id) snprintf(id, (size_t)cap, "%.*s", k, p);
        return &servers[i];
    }
    return NULL;
}

static bool there(const PlatChar *dir, const char *name) {
    PlatChar w[128], p[1024];
    w_from_u8(w, countof(w), name, -1);
    return path_join(p, countof(p), dir, w) && plat_attrs(p) != PLAT_ATTR_INVALID;
}

bool edlsp_root(const EdLspServer *s, const PlatChar *file, PlatChar *out, int cap) {
    PlatChar dir[1024], up[1024];
    if (!path_parent(file, dir, countof(dir)) || (int)wcslen(dir) >= cap) return false;
    wcscpy(out, dir);
    for (int depth = 0; depth < 40; depth++) {
        char mark[64];
        for (const char *p = s->marks; *p;) {
            int k = (int)strcspn(p, ";");
            snprintf(mark, sizeof mark, "%.*s", k, p);
            if (k && there(dir, mark)) {
                if ((int)wcslen(dir) >= cap) return false;
                wcscpy(out, dir);
                return true;
            }
            p += k + (p[k] == ';');
        }
        if (there(dir, ".git")) {
            if ((int)wcslen(dir) >= cap) return false;
            wcscpy(out, dir);
            return true;
        }
        if (!path_parent(dir, up, countof(up)) || path_is_root(up)) break;
        wcscpy(dir, up);
    }
    return true;
}

bool edlsp_inside(const PlatChar *path, const PlatChar *folder) {
    for (const PlatChar *p = path; *p; p++)        /* ".." could leave the folder */
        if (p[0] == L'.' && p[1] == L'.' && (!p[2] || plat_is_sep(p[2])) && (p == path || plat_is_sep(p[-1]))) return false;
    size_t n = wcslen(folder);
    while (n && plat_is_sep(folder[n - 1])) n--;
    if (!n || wcslen(path) < n) return false;
    PlatChar head[1024], want[1024];
    if (n >= countof(head)) return false;
    memcpy(head, path, n * sizeof *head);
    memcpy(want, folder, n * sizeof *want);
    head[n] = want[n] = 0;
    return !plat_path_cmp(head, want) && (!path[n] || plat_is_sep(path[n]));
}

static bool ends_ci(const PlatChar *s, const PlatChar *end) {
    size_t n = wcslen(s), k = wcslen(end);
    return n >= k && !_wcsicmp(s + n - k, end);
}

bool edlsp_command(const PlatChar *program, const char *args, const PlatChar *root, EdLspCommand *o) {
    PlatChar wargs[128];
    memset(o, 0, sizeof *o);
    w_from_u8(wargs, countof(wargs), args ? args : "", -1);
    if (wcslen(program) >= countof(o->exe) || wcschr(program, L'"') || wcslen(root) >= countof(o->dir)) return false;
    int n;
    if (ends_ci(program, L".cmd") || ends_ci(program, L".bat")) {
        /* cmd.exe runs it. "%" would have a meaning there. It starts in the folder of the script, because cmd.exe
         * looks for programs in the current folder first. */
        PlatChar sys[600];
        if (wcschr(program, L'%') || !plat_system_dir(sys, countof(sys))) return false;
        if (!path_join(o->exe, countof(o->exe), sys, L"cmd.exe") || !path_parent(program, o->dir, countof(o->dir))) return false;
        n = _snwprintf(o->line, countof(o->line), L"\"%ls\" /d /s /c \"\"%ls\" %ls\"", o->exe, program, wargs);
    } else {
        wcscpy(o->exe, program);
        wcscpy(o->dir, root);
        n = _snwprintf(o->line, countof(o->line), wargs[0] ? L"\"%ls\" %ls" : L"\"%ls\"", program, wargs);
    }
    return n > 0 && n < countof(o->line);
}

static bool look_in(const PlatChar *dir, const char *name, const PlatChar *root, PlatChar *out, int cap) {
#ifdef _WIN32
    static const char *const ends[] = { ".exe", ".cmd" };
    bool full = dir[0] && ((dir[1] == L':' && plat_is_sep(dir[2])) || (plat_is_sep(dir[0]) && plat_is_sep(dir[1])));
#else
    static const char *const ends[] = { "" };
    bool full = dir[0] == L'/';
#endif
    if (!full || edlsp_inside(dir, root)) return false;   /* never a program of the project itself */
    for (int i = 0; i < countof(ends); i++) {
        char file[96];
        PlatChar w[96];
        snprintf(file, sizeof file, "%s%s", name, ends[i]);
        w_from_u8(w, countof(w), file, -1);
        if (!path_join(out, cap, dir, w)) continue;
        uint32_t a = plat_attrs(out);
        if (a != PLAT_ATTR_INVALID && !(a & PLAT_ATTR_DIRECTORY)) return true;
    }
    return false;
}

bool edlsp_program(const char *name, const PlatChar *root, PlatChar *found, int cap) {
#ifdef _WIN32
    static const PlatChar *const usual[] = { L"%USERPROFILE%\\.cargo\\bin", L"%USERPROFILE%\\go\\bin", L"%APPDATA%\\npm",
                                             L"%ProgramFiles%\\LLVM\\bin", L"%USERPROFILE%\\.local\\bin", L"%USERPROFILE%\\scoop\\shims" };
    const PlatChar sep = L';';
#else
    static const PlatChar *const usual[] = { L"/usr/local/bin", L"/usr/bin", L"/opt/homebrew/bin" };
    const PlatChar sep = L':';
#endif
    enum { PATH_CAP = 32768 };
    PlatChar dir[1024];
    PlatChar *path = malloc(sizeof *path * PATH_CAP);
    if (!path) return false;
    bool ok = false;
    if (plat_env_get(L"PATH", path, PATH_CAP) <= 0) path[0] = 0;
    for (PlatChar *p = path; *p && !ok;) {
        PlatChar *e = wcschr(p, sep);
        size_t n = e ? (size_t)(e - p) : wcslen(p);
        const PlatChar *a = p;
        size_t k = n;
        if (k >= 2 && a[0] == L'"' && a[k - 1] == L'"') { a++; k -= 2; }
        if (k && k < countof(dir)) {
            memcpy(dir, a, k * sizeof *dir);
            dir[k] = 0;
            ok = look_in(dir, name, root, found, cap);
        }
        p += n + (e != NULL);
    }
    free(path);
    for (int i = 0; i < countof(usual) && !ok; i++)
        ok = plat_env_expand(usual[i], dir, countof(dir)) > 0 && look_in(dir, name, root, found, cap);
    return ok;
}

bool edlsp_find(const EdLspServer *s, const PlatChar *root, EdLspCommand *o) {
    PlatChar found[1024];
    return edlsp_program(s->name, root, found, countof(found)) && edlsp_command(found, s->args, root, o);
}

/* ---- JSON text -------------------------------------------------------------------------------------------------- */

typedef struct Buf { char *p; size_t len, cap; bool bad; } Buf;

static void put(Buf *b, const char *s, size_t n) {
    if (b->bad) return;
    if (b->len + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap : 512;
        while (cap < b->len + n + 1) cap *= 2;
        char *p = realloc(b->p, cap);
        if (!p) { b->bad = true; return; }
        b->p = p;
        b->cap = cap;
    }
    memcpy(b->p + b->len, s, n);
    b->len += n;
    b->p[b->len] = 0;
}
static void puts_(Buf *b, const char *s) { put(b, s, strlen(s)); }
static void putf(Buf *b, const char *fmt, ...) {
    char t[256];
    va_list va;
    va_start(va, fmt);
    int n = vsnprintf(t, sizeof t, fmt, va);
    va_end(va);
    if (n > 0) put(b, t, n < (int)sizeof t ? (size_t)n : sizeof t - 1);
}
static void put_str(Buf *b, const char *s, size_t n) {
    put(b, "\"", 1);
    size_t from = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c >= 0x20 && c != '"' && c != '\\') continue;
        put(b, s + from, i - from);
        from = i + 1;
        if (c == '\n') put(b, "\\n", 2);
        else if (c == '\t') put(b, "\\t", 2);
        else if (c == '"') put(b, "\\\"", 2);
        else if (c == '\\') put(b, "\\\\", 2);
        else putf(b, "\\u%04x", c);
    }
    put(b, s + from, n - from);
    put(b, "\"", 1);
}

/* ---- places ----------------------------------------------------------------------------------------------------- */

char *edlsp_uri(const PlatChar *path) {
    char *u = u8_dup_w(path);
    if (!u) return NULL;
    char *o = malloc(strlen(u) * 3 + 16);
    if (!o) { free(u); return NULL; }
    const char *s = u;
    strcpy(o, "file://");
    size_t n = 7;
    if (plat_is_sep(s[0]) && plat_is_sep(s[1])) s += 2;   /* \\server\share: the server is the host */
    else if (!plat_is_sep(s[0])) o[n++] = '/';
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (plat_is_sep((char)c)) o[n++] = '/';
        else if ((c >= '0' && c <= '9') || ((c | 32) >= 'a' && (c | 32) <= 'z') || strchr("-._~:", c)) o[n++] = (char)c;
        else n += (size_t)sprintf(o + n, "%%%02X", c);
    }
    o[n] = 0;
    free(u);
    return o;
}

static int hex(char c) {
    return c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1;
}

PlatChar *edlsp_path(const char *uri) {
    if (!uri || strncmp(uri, "file://", 7) != 0) return NULL;
    char *o = malloc(strlen(uri) + 4);
    if (!o) return NULL;
    size_t n = 0;
    const char *s = uri + 7;
    if (!strncmp(s, "localhost/", 10)) s += 9;
    if (*s != '/') { o[n++] = '/'; o[n++] = '/'; }        /* a host: \\server\share */
    for (; *s; s++) {
        if (*s == '%' && hex(s[1]) >= 0 && hex(s[2]) >= 0) {
            char c = (char)(hex(s[1]) * 16 + hex(s[2]));
            if (!c) { free(o); return NULL; }
            o[n++] = c;
            s += 2;
        } else {
            o[n++] = *s;
        }
    }
    o[n] = 0;
    char *p = o;
#ifdef _WIN32
    if (p[0] == '/' && p[1] && p[2] == ':') p++;          /* /C:/x */
    for (char *q = p; *q; q++) if (*q == '/') *q = PLAT_SEPC;
    if (p[0] >= 'a' && p[0] <= 'z' && p[1] == ':') p[0] = (char)(p[0] - 32);
    /* only a file on a drive: Windows sends the name of the user to each other computer that a path names */
    if (!(p[0] >= 'A' && p[0] <= 'Z' && p[1] == ':' && plat_is_sep(p[2]))) { free(o); return NULL; }
#endif
    PlatChar *w = w_dup_u8(p);
    free(o);
    return w;
}

/* ---- the stream ------------------------------------------------------------------------------------------------- */

#define FRAME_MAX (64u << 20)

bool edlsp_feed(EdLspFrames *f, const char *data, size_t n, void (*fn)(void *, const char *, size_t), void *user) {
    if (f->len + n + 1 > f->cap) {
        size_t cap = f->cap ? f->cap : 65536;
        while (cap < f->len + n + 1) cap *= 2;
        char *p = cap > FRAME_MAX * 2u ? NULL : realloc(f->buf, cap);
        if (!p) return false;
        f->buf = p;
        f->cap = cap;
    }
    memcpy(f->buf + f->len, data, n);
    f->len += n;
    size_t at = 0;
    bool ok = true;
    for (;;) {
        /* the end of the header: an empty line */
        size_t h = at, end = 0;
        size_t stop = f->len < at + 16384 ? f->len : at + 16384;
        for (; h + 3 < stop && !end; h++)
            if (f->buf[h] == '\r' && !memcmp(f->buf + h, "\r\n\r\n", 4)) end = h + 4;
        if (!end) { ok = f->len - at < 16384; break; }
        /* Content-Length, at the start of a line or after other output of the server */
        long long size = -1;
        for (size_t i = at; i + 15 < end; i++) {
            static const char want[] = "content-length:";
            size_t k = 0;
            while (k < 15 && (f->buf[i + k] | (want[k] == '-' || want[k] == ':' ? 0 : 32)) == want[k]) k++;
            if (k == 15) size = strtoll(f->buf + i + 15, NULL, 10);
        }
        if (size < 0 || size > (long long)FRAME_MAX) { ok = false; break; }
        if (f->len - end < (size_t)size) break;
        fn(user, f->buf + end, (size_t)size);
        at = end + (size_t)size;
    }
    if (at) {
        memmove(f->buf, f->buf + at, f->len - at);
        f->len -= at;
    }
    return ok;
}

/* ---- one server ------------------------------------------------------------------------------------------------- */

#define OUT_MAX (64u << 20)             /* more text than this waits: the server does not read */
#define PENDING 64
#define ANSWER_MS 10000
#define INIT_MS 60000
#define GRACE_MS 1500
#define STUCK_MS 500                    /* a write that takes longer: the server does not read */

typedef struct Out { struct Out *next; size_t len; char data[1]; } Out;
typedef struct Pending { uint32_t id, wire; EdLspAsk what; uint64_t until; char *body; } Pending;

struct EdLsp {
    PlatLock lock;
    PlatCond cond;
    PlatAtomic stop;                    /* the owner gave it back */
    EdLspCommand cmd;
    PlatChar root[1024];
    void (*wake)(void *user);
    void *user;
    PlatThread *writer, *reader, *errors;
    PlatProc *proc;
    PlatFile *in, *out, *err;           /* our ends */
    /* below: with the lock */
    Out *first, *last;
    size_t waiting;
    size_t writing;                    /* the bytes of the write that runs now */
    uint64_t write_since;              /* when it started */
    EdLspEvent *ev_first, *ev_last;
    EdLspState state;
    bool told_stop;
    unsigned can;
    int busy;
    char triggers[32];
    char words[300];
    /* the thread of the owner only */
    Pending pending[PENDING];
    uint32_t next_id, next_wire;
    int late;                           /* requests without an answer, one after the other */
};

static void wake(EdLsp *l) { if (l->wake && !plat_atomic_get(&l->stop)) l->wake(l->user); }

static void send_body(EdLsp *l, const Buf *b) {
    if (b->bad || !b->p) return;
    char head[48];
    int h = snprintf(head, sizeof head, "Content-Length: %zu\r\n\r\n", b->len);
    Out *o = malloc(sizeof *o + (size_t)h + b->len);
    if (!o) return;
    o->next = NULL;
    o->len = (size_t)h + b->len;
    memcpy(o->data, head, (size_t)h);
    memcpy(o->data + h, b->p, b->len);
    plat_lock(&l->lock);
    if (l->state == EDLSP_STOPPED || l->waiting > OUT_MAX) {
        plat_unlock(&l->lock);
        free(o);
        return;
    }
    if (l->last) l->last->next = o; else l->first = o;
    l->last = o;
    l->waiting += o->len;
    plat_cond_wake_all(&l->cond);
    plat_unlock(&l->lock);
}
static void send_free(EdLsp *l, Buf *b) { send_body(l, b); free(b->p); }

static void push(EdLsp *l, EdLspEvent *e) {
    plat_lock(&l->lock);
    if (l->ev_last) l->ev_last->next = e; else l->ev_first = e;
    l->ev_last = e;
    plat_unlock(&l->lock);
    wake(l);
}

/* The process is gone, or did not start. */
static void stopped(EdLsp *l, const char *why) {
    EdLspEvent *e = calloc(1, sizeof *e);
    plat_lock(&l->lock);
    bool told = l->told_stop;
    l->told_stop = true;
    l->state = EDLSP_STOPPED;
    plat_cond_wake_all(&l->cond);
    plat_unlock(&l->lock);
    if (told || !e) { free(e); return; }
    e->kind = EDLSP_EV_STOPPED;
    snprintf(e->error, sizeof e->error, "%s", why);
    push(l, e);
}

static bool provides(const JsonNode *caps, const char *key) {
    const JsonNode *n = json_get(caps, key);
    return n && (n->type == JSON_TRUE || n->type == JSON_OBJECT);
}

static void init_done(EdLsp *l, const JsonNode *result) {
    const JsonNode *caps = json_get(result, "capabilities");
    unsigned can = 0;
    if (provides(caps, "completionProvider")) can |= EDLSP_CAN_COMPLETE;
    if (provides(caps, "hoverProvider")) can |= EDLSP_CAN_HOVER;
    if (provides(caps, "definitionProvider")) can |= EDLSP_CAN_DEFINITION;
    if (provides(caps, "referencesProvider")) can |= EDLSP_CAN_REFERENCES;
    if (provides(caps, "renameProvider")) can |= EDLSP_CAN_RENAME;
    if (provides(caps, "documentFormattingProvider")) can |= EDLSP_CAN_FORMAT;
    const char *enc = json_get_str(caps, "positionEncoding");
    if (enc && !strcmp(enc, "utf-8")) can |= EDLSP_UTF8;
    const JsonNode *sync = json_get(caps, "textDocumentSync");
    if (json_num(sync, 0) > 0 || json_get_num(sync, "change", 0) > 0) can |= EDLSP_SYNC;
    const JsonNode *save = json_get(sync, "save");
    if (save && (save->type == JSON_TRUE || save->type == JSON_OBJECT)) can |= EDLSP_SAVE;
    char tr[32] = "";
    const JsonNode *list = json_get(json_get(caps, "completionProvider"), "triggerCharacters");
    int n = 0;
    for (const JsonNode *c = list ? list->child : NULL; c && n < (int)sizeof tr - 1; c = c->next) {
        const char *s = json_str(c);
        if (s && s[0] && !s[1] && s[0] != ' ') tr[n++] = s[0];
    }
    tr[n] = 0;
    Buf b = { 0 };
    puts_(&b, "{\"jsonrpc\":\"2.0\",\"method\":\"initialized\",\"params\":{}}");
    send_free(l, &b);
    plat_lock(&l->lock);
    if (l->state == EDLSP_STARTING) l->state = EDLSP_READY;
    l->can = can;
    memcpy(l->triggers, tr, sizeof tr);
    plat_unlock(&l->lock);
}

/* Puts the id of a request of the server into the answer: a number or a text. */
static void put_id(Buf *b, const JsonNode *id) {
    if (id->type == JSON_STRING) put_str(b, id->string, id->length);
    else putf(b, "%.0f", id->number);
}

/* The requests of the server get an answer at once: some servers wait for it. */
static void answer(EdLsp *l, const JsonNode *id, const char *method, const JsonNode *params) {
    Buf b = { 0 };
    puts_(&b, "{\"jsonrpc\":\"2.0\",\"id\":");
    put_id(&b, id);
    if (!strcmp(method, "workspace/configuration")) {
        const JsonNode *items = json_get(params, "items");
        puts_(&b, ",\"result\":[");
        for (int i = 0; items && i < items->count; i++) puts_(&b, i ? ",null" : "null");
        puts_(&b, "]}");
    } else if (!strcmp(method, "workspace/applyEdit")) {   /* only the user changes files */
        puts_(&b, ",\"result\":{\"applied\":false}}");
    } else if (!strcmp(method, "client/registerCapability") || !strcmp(method, "client/unregisterCapability") ||
               !strcmp(method, "window/workDoneProgress/create") || !strcmp(method, "window/showMessageRequest") ||
               !strcmp(method, "workspace/workspaceFolders") || !strncmp(method, "workspace/", 10)) {
        puts_(&b, ",\"result\":null}");
    } else {
        puts_(&b, ",\"error\":{\"code\":-32601,\"message\":\"not supported\"}}");
    }
    send_free(l, &b);
}

static void on_message(void *user, const char *body, size_t len) {
    EdLsp *l = user;
    JsonNode *m = json_parse(body, len);
    if (!m) return;
    const JsonNode *id = json_get(m, "id");
    const char *method = json_get_str(m, "method");
    if (method && id && id->type != JSON_NULL) {
        answer(l, id, method, json_get(m, "params"));
    } else if (method && !strcmp(method, "$/progress")) {
        const char *kind = json_get_str(json_get(json_get(m, "params"), "value"), "kind");
        plat_lock(&l->lock);
        if (kind && !strcmp(kind, "begin")) l->busy++;
        else if (kind && !strcmp(kind, "end") && l->busy > 0) l->busy--;
        plat_unlock(&l->lock);
        wake(l);
    } else if ((method && !strcmp(method, "textDocument/publishDiagnostics")) || (!method && id && id->type == JSON_NUMBER)) {
        EdLspEvent *e = calloc(1, sizeof *e);
        if (e) {
            e->kind = method ? EDLSP_EV_DIAGNOSTICS : EDLSP_EV_ANSWER;
            e->message = m;
            e->result = json_get(m, method ? "params" : "result");
            if (!method) {
                const JsonNode *err = json_get(m, "error");
                e->id = (uint32_t)id->number;
                if (err && err->type == JSON_OBJECT) {
                    const char *s = json_get_str(err, "message");
                    e->failed = true;
                    snprintf(e->error, sizeof e->error, "%s", s ? s : "error");
                }
                if (e->id == 1) {
                    if (e->failed) {
                        char why[256];
                        snprintf(why, sizeof why, "%s", e->error);
                        edlsp_event_free(e);
                        stopped(l, why);
                        return;
                    }
                    init_done(l, e->result);
                    e->kind = EDLSP_EV_READY;
                }
            }
            push(l, e);
            return;
        }
    }
    json_free(m);
}

static unsigned reader_main(void *arg) {
    EdLsp *l = arg;
    EdLspFrames f = { 0 };
    char *buf = malloc(65536);
    uint32_t got = 0;
    bool ok = buf != NULL;
    while (ok && plat_file_read(l->out, buf, 65536, &got) && got) ok = edlsp_feed(&f, buf, got, on_message, l);
    free(buf);
    free(f.buf);
    stopped(l, ok ? "" : "its answers aren't readable");
    if (!ok) plat_proc_kill_tree(l->proc, 1);
    return 0;
}

static unsigned errors_main(void *arg) {
    EdLsp *l = arg;
    char buf[4096], line[300];
    int n = 0;
    uint32_t got = 0;
    while (plat_file_read(l->err, buf, sizeof buf, &got) && got) {
        for (uint32_t i = 0; i < got; i++) {
            if (buf[i] == '\n' || buf[i] == '\r') {
                line[n] = 0;
                if (n > 1) {
                    plat_lock(&l->lock);
                    memcpy(l->words, line, (size_t)n + 1);
                    plat_unlock(&l->lock);
                }
                n = 0;
            } else if (n < (int)sizeof line - 1) {
                line[n++] = buf[i];
            }
        }
    }
    return 0;
}

static bool start_process(EdLsp *l) {
    PlatFile *cin = NULL, *cout = NULL, *cerr = NULL;
    bool create_failed = false;
    if (plat_pipe(&cin, &l->in, 1u << 16, true, false) && plat_pipe(&l->out, &cout, 1u << 16, false, true) &&
        plat_pipe(&l->err, &cerr, 1u << 12, false, true)) {
        PlatProcSpec sp = { .exe = l->cmd.exe, .cmdline = l->cmd.line, .cwd = l->cmd.dir,
                            .flags = PLAT_PROC_NO_WINDOW | PLAT_PROC_LOW_PRIORITY | PLAT_PROC_KILL_ON_CLOSE | PLAT_PROC_INHERIT,
                            .std_in = cin, .std_out = cout, .std_err = cerr };
        PlatProc *proc = plat_launch_helper(&sp, &create_failed);
        plat_lock(&l->lock);
        l->proc = proc;
        plat_unlock(&l->lock);
    }
    if (cin) plat_file_close(cin);
    if (cout) plat_file_close(cout);
    if (cerr) plat_file_close(cerr);
    return l->proc != NULL;
}

/* Starts the program, writes what waits, and at the end removes all. */
static unsigned writer_main(void *arg) {
    EdLsp *l = arg;
    if (!start_process(l)) {
        stopped(l, "it didn't start");
    } else {
        l->reader = plat_thread_start(reader_main, l);
        l->errors = plat_thread_start(errors_main, l);
        if (!l->reader) stopped(l, "it didn't start");
    }
    for (;;) {
        plat_lock(&l->lock);
        while (!l->first && !plat_atomic_get(&l->stop)) plat_cond_wait(&l->cond, &l->lock, PLAT_FOREVER);
        Out *o = l->first;
        if (o) {
            l->first = o->next;
            if (!l->first) l->last = NULL;
            l->waiting -= o->len;
            l->writing = o->len;
            l->write_since = plat_ticks_ms();
        }
        bool gone = l->state == EDLSP_STOPPED;
        plat_unlock(&l->lock);
        if (!o) break;                  /* stop, and all is written */
        if (!gone && l->in) plat_file_write_all(l->in, o->data, o->len);
        free(o);
        plat_lock(&l->lock);
        l->writing = 0;
        plat_unlock(&l->lock);
    }
    if (l->in) { plat_file_close(l->in); l->in = NULL; }
    if (l->proc) {
        plat_wait(l->proc, GRACE_MS);
        plat_proc_kill_tree(l->proc, 1);
    }
    bool free_all = true;
    PlatThread *t[2] = { l->reader, l->errors };
    for (int i = 0; i < 2; i++) {
        if (!t[i]) continue;
        if (!plat_thread_join(t[i], 2000)) {
            plat_thread_cancel_io(t[i]);
            if (!plat_thread_join(t[i], 2000)) free_all = false;
        }
        plat_thread_free(t[i]);
    }
    if (l->proc) plat_proc_free(l->proc);
    if (!free_all) return 0;            /* a thread still uses it: better a small leak than a crash */
    if (l->out) plat_file_close(l->out);
    if (l->err) plat_file_close(l->err);
    while (l->ev_first) { EdLspEvent *e = l->ev_first; l->ev_first = e->next; edlsp_event_free(e); }
    plat_thread_free(l->writer);
    free(l);
    return 0;
}

EdLsp *edlsp_start(const EdLspCommand *cmd, const PlatChar *root, void (*wake_fn)(void *), void *user) {
    EdLsp *l = calloc(1, sizeof *l);
    if (!l || wcslen(root) >= countof(l->root)) { free(l); return NULL; }
    plat_lock_init(&l->lock);
    plat_cond_init(&l->cond);
    l->cmd = *cmd;
    wcscpy(l->root, root);
    l->wake = wake_fn;
    l->user = user;
    l->next_id = l->next_wire = 1;
    char *uri = edlsp_uri(root), *path = u8_dup_w(root), *name = u8_dup_w(path_leaf(root));
    Buf b = { 0 };
    if (uri && path && name) {
        puts_(&b, "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{\"processId\":null,\"clientInfo\":{\"name\":\"Conqueror\"},\"rootPath\":");
        put_str(&b, path, strlen(path));
        puts_(&b, ",\"rootUri\":");
        put_str(&b, uri, strlen(uri));
        puts_(&b, ",\"workspaceFolders\":[{\"uri\":");
        put_str(&b, uri, strlen(uri));
        puts_(&b, ",\"name\":");
        put_str(&b, name, strlen(name));
        puts_(&b, "}],\"capabilities\":{"
            "\"general\":{\"positionEncodings\":[\"utf-8\",\"utf-16\"]},"
            "\"window\":{\"workDoneProgress\":true},"
            "\"workspace\":{\"configuration\":true,\"workspaceFolders\":true,\"applyEdit\":false,\"workspaceEdit\":{\"documentChanges\":true}},"
            "\"textDocument\":{"
            "\"synchronization\":{\"didSave\":true},"
            "\"publishDiagnostics\":{\"versionSupport\":true},"
            "\"completion\":{\"completionItem\":{\"snippetSupport\":false,\"documentationFormat\":[\"plaintext\"]},\"contextSupport\":true},"
            "\"hover\":{\"contentFormat\":[\"plaintext\",\"markdown\"]},"
            "\"definition\":{\"linkSupport\":true},\"references\":{},\"rename\":{},\"formatting\":{}}}}}");
        send_body(l, &b);
    }
    free(b.p);
    free(uri);
    free(path);
    free(name);
    l->pending[0] = (Pending){ 1, 1, EDLSP_ASK_INIT, plat_ticks_ms() + INIT_MS, NULL };
    l->writer = plat_thread_start(writer_main, l);
    if (!l->writer) {
        while (l->first) { Out *o = l->first; l->first = o->next; free(o); }
        free(l);
        return NULL;
    }
    return l;
}

void edlsp_free(EdLsp *l) {
    if (!l) return;
    for (int i = 0; i < PENDING; i++) free(l->pending[i].body);
    Buf b = { 0 };
    puts_(&b, "{\"jsonrpc\":\"2.0\",\"id\":999999999,\"method\":\"shutdown\"}");
    send_free(l, &b);
    b = (Buf){ 0 };
    puts_(&b, "{\"jsonrpc\":\"2.0\",\"method\":\"exit\"}");
    send_free(l, &b);
    plat_lock(&l->lock);
    /* The pipe holds 64 KB: also a short write waits for ever when the server does not read. */
    bool stuck = (l->waiting + l->writing > 65536 && l->state != EDLSP_STARTING) ||
                 (l->writing && plat_ticks_ms() - l->write_since > STUCK_MS);
    uint32_t pid = stuck && l->proc ? plat_proc_id(l->proc) : 0;
    plat_atomic_set(&l->stop, 1);
    plat_cond_wake_all(&l->cond);
    plat_unlock(&l->lock);
    if (pid) plat_proc_kill_tree_id(pid, 1);   /* it does not read: no polite end */
}

EdLspState edlsp_state(EdLsp *l) {
    plat_lock(&l->lock);
    EdLspState s = l->state;
    plat_unlock(&l->lock);
    return s;
}
unsigned edlsp_can(EdLsp *l) {
    plat_lock(&l->lock);
    unsigned c = l->state == EDLSP_READY ? l->can : 0;
    plat_unlock(&l->lock);
    return c;
}
bool edlsp_busy(EdLsp *l) {
    plat_lock(&l->lock);
    bool b = l->busy > 0;
    plat_unlock(&l->lock);
    return b;
}
bool edlsp_trigger(EdLsp *l, char c) {
    plat_lock(&l->lock);
    bool b = c && l->state == EDLSP_READY && strchr(l->triggers, c);
    plat_unlock(&l->lock);
    return b;
}
void edlsp_last_words(EdLsp *l, char *out, int cap) {
    plat_lock(&l->lock);
    snprintf(out, (size_t)cap, "%s", l->words);
    plat_unlock(&l->lock);
}

/* ---- what the owner sends --------------------------------------------------------------------------------------- */

static void put_uri(Buf *b, const PlatChar *path) {
    char *u = edlsp_uri(path);
    if (!u) { b->bad = true; return; }
    put_str(b, u, strlen(u));
    free(u);
}

void edlsp_open(EdLsp *l, const PlatChar *path, const char *id, int version, const char *text, size_t len) {
    Buf b = { 0 };
    puts_(&b, "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didOpen\",\"params\":{\"textDocument\":{\"uri\":");
    put_uri(&b, path);
    puts_(&b, ",\"languageId\":");
    put_str(&b, id, strlen(id));
    putf(&b, ",\"version\":%d,\"text\":", version);
    put_str(&b, text, len);
    puts_(&b, "}}}");
    send_free(l, &b);
}

void edlsp_change(EdLsp *l, const PlatChar *path, int version, const char *text, size_t len) {
    if (!(edlsp_can(l) & EDLSP_SYNC)) return;
    Buf b = { 0 };
    puts_(&b, "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/didChange\",\"params\":{\"textDocument\":{\"uri\":");
    put_uri(&b, path);
    putf(&b, ",\"version\":%d},\"contentChanges\":[{\"text\":", version);
    put_str(&b, text, len);
    puts_(&b, "}]}}");
    send_free(l, &b);
}

static void doc_note(EdLsp *l, const char *method, const PlatChar *path) {
    Buf b = { 0 };
    putf(&b, "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/%s\",\"params\":{\"textDocument\":{\"uri\":", method);
    put_uri(&b, path);
    puts_(&b, "}}}");
    send_free(l, &b);
}
void edlsp_saved(EdLsp *l, const PlatChar *path) { if (edlsp_can(l) & EDLSP_SAVE) doc_note(l, "didSave", path); }
void edlsp_file_changed(EdLsp *l, const PlatChar *path) {
    Buf b = { 0 };
    puts_(&b, "{\"jsonrpc\":\"2.0\",\"method\":\"workspace/didChangeWatchedFiles\",\"params\":{\"changes\":[{\"uri\":");
    put_uri(&b, path);
    puts_(&b, ",\"type\":2}]}}");
    send_free(l, &b);
}
void edlsp_close(EdLsp *l, const PlatChar *path) { doc_note(l, "didClose", path); }

static void send_request(EdLsp *l, uint32_t wire, const char *body) {
    Buf b = { 0 };
    putf(&b, "{\"jsonrpc\":\"2.0\",\"id\":%u,", wire);
    puts_(&b, body);
    send_free(l, &b);
}

uint32_t edlsp_ask(EdLsp *l, const EdLspRequest *r) {
    static const struct { unsigned can; const char *method; } how[] = {
        [EDLSP_ASK_INIT] = { 0, NULL },
        [EDLSP_ASK_COMPLETE] = { EDLSP_CAN_COMPLETE, "completion" },
        [EDLSP_ASK_HOVER] = { EDLSP_CAN_HOVER, "hover" },
        [EDLSP_ASK_DEFINITION] = { EDLSP_CAN_DEFINITION, "definition" },
        [EDLSP_ASK_REFERENCES] = { EDLSP_CAN_REFERENCES, "references" },
        [EDLSP_ASK_RENAME] = { EDLSP_CAN_RENAME, "rename" },
        [EDLSP_ASK_FORMAT] = { EDLSP_CAN_FORMAT, "formatting" },
    };
    if (r->what <= EDLSP_ASK_INIT || !(edlsp_can(l) & how[r->what].can)) return 0;
    Pending *p = NULL;
    for (int i = 0; i < PENDING && !p; i++) if (!l->pending[i].id) p = &l->pending[i];
    if (!p) return 0;
    Buf b = { 0 };
    putf(&b, "\"method\":\"textDocument/%s\",\"params\":{\"textDocument\":{\"uri\":", how[r->what].method);
    put_uri(&b, r->path);
    puts_(&b, "}");
    if (r->what == EDLSP_ASK_FORMAT)
        putf(&b, ",\"options\":{\"tabSize\":%d,\"insertSpaces\":%s}", r->width > 0 ? r->width : 4, r->tabs ? "false" : "true");
    else
        putf(&b, ",\"position\":{\"line\":%d,\"character\":%d}", r->line, r->col);
    if (r->what == EDLSP_ASK_REFERENCES) puts_(&b, ",\"context\":{\"includeDeclaration\":true}");
    if (r->what == EDLSP_ASK_RENAME) {
        puts_(&b, ",\"newName\":");
        put_str(&b, r->arg, strlen(r->arg));
    }
    if (r->what == EDLSP_ASK_COMPLETE) {
        putf(&b, ",\"context\":{\"triggerKind\":%d", r->arg && r->arg[0] ? 2 : 1);
        if (r->arg && r->arg[0]) { puts_(&b, ",\"triggerCharacter\":"); put_str(&b, r->arg, strlen(r->arg)); }
        puts_(&b, "}");
    }
    puts_(&b, "}}");
    if (b.bad) { free(b.p); return 0; }
    *p = (Pending){ ++l->next_id, ++l->next_wire, r->what, plat_ticks_ms() + (r->limit ? r->limit : ANSWER_MS), b.p };
    send_request(l, p->wire, b.p);
    return p->id;
}

static void forget(Pending *p) {
    free(p->body);
    memset(p, 0, sizeof *p);
}

static void send_cancel(EdLsp *l, uint32_t wire) {
    Buf b = { 0 };
    putf(&b, "{\"jsonrpc\":\"2.0\",\"method\":\"$/cancelRequest\",\"params\":{\"id\":%u}}", wire);
    send_free(l, &b);
}

void edlsp_cancel(EdLsp *l, uint32_t id) {
    if (!l || !id) return;
    for (int i = 0; i < PENDING; i++) {
        if (l->pending[i].id != id) continue;
        send_cancel(l, l->pending[i].wire);
        forget(&l->pending[i]);
    }
}

EdLspEvent *edlsp_take(EdLsp *l) {
    for (;;) {
        plat_lock(&l->lock);
        EdLspEvent *e = l->ev_first;
        if (e) {
            l->ev_first = e->next;
            if (!l->ev_first) l->ev_last = NULL;
            e->next = NULL;
        }
        plat_unlock(&l->lock);
        if (!e) break;
        if (e->kind == EDLSP_EV_READY) { forget(&l->pending[0]); return e; }
        if (e->kind != EDLSP_EV_ANSWER) return e;
        Pending *p = NULL;
        for (int i = 0; i < PENDING && !p; i++) if (l->pending[i].id && l->pending[i].wire == e->id) p = &l->pending[i];
        l->late = 0;
        if (!p) { edlsp_event_free(e); continue; }        /* cancelled, or too late */
        int code = (int)json_get_num(json_get(e->message, "error"), "code", 0);
        if (e->failed && (code == -32801 || code == -32802) && p->body) {   /* the text changed: once more */
            p->wire = ++l->next_wire;
            send_request(l, p->wire, p->body);
            free(p->body);
            p->body = NULL;
            edlsp_event_free(e);
            continue;
        }
        e->id = p->id;
        e->what = p->what;
        forget(p);
        return e;
    }
    uint64_t now = plat_ticks_ms();
    for (int i = 0; i < PENDING; i++) {
        Pending *p = &l->pending[i];
        if (!p->id || now < p->until) continue;
        EdLspEvent *e = calloc(1, sizeof *e);
        if (!e) return NULL;
        EdLspAsk what = p->what;
        e->id = p->id;
        send_cancel(l, p->wire);
        forget(p);
        e->what = what;
        e->failed = e->late = true;
        e->kind = EDLSP_EV_ANSWER;
        snprintf(e->error, sizeof e->error, "no answer");
        if (what == EDLSP_ASK_INIT || ++l->late >= 3) {   /* it hangs: the owner starts a new one */
            edlsp_event_free(e);
            plat_lock(&l->lock);
            uint32_t pid = l->proc ? plat_proc_id(l->proc) : 0;
            plat_unlock(&l->lock);
            if (pid) plat_proc_kill_tree_id(pid, 1);
            stopped(l, "it doesn't answer");
            continue;
        }
        return e;
    }
    return NULL;
}

void edlsp_event_free(EdLspEvent *e) {
    if (!e) return;
    json_free(e->message);
    free(e);
}
