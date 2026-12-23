/* dbus.c: loads libdbus (dbus.h), and reads a message into a tree of values. */
#include "dbus.h"
#include "linux.h"

#include <dlfcn.h>
#include <pthread.h>

LxDbus lx_dbus;
static const char *const dbus_names[] = {
    "dbus_error_init", "dbus_error_free", "dbus_bus_get_private", "dbus_bus_add_match", "dbus_bus_request_name", "dbus_connection_set_exit_on_disconnect",
    "dbus_connection_read_write", "dbus_connection_pop_message", "dbus_connection_send", "dbus_connection_send_with_reply_and_block",
    "dbus_connection_flush", "dbus_connection_get_is_connected", "dbus_message_new_method_call", "dbus_message_new_method_return",
    "dbus_message_new_error", "dbus_message_set_auto_start", "dbus_message_unref", "dbus_message_is_signal", "dbus_message_get_type", "dbus_message_get_member",
    "dbus_message_get_no_reply", "dbus_message_iter_init", "dbus_message_iter_get_arg_type", "dbus_message_iter_recurse",
    "dbus_message_iter_next", "dbus_message_iter_get_basic", "dbus_message_iter_init_append", 
    "dbus_message_iter_open_container", "dbus_message_iter_close_container", "dbus_message_iter_append_basic",
    "dbus_connection_open_private", "dbus_bus_register", "dbus_connection_close", "dbus_connection_unref", "dbus_message_get_path",
    "dbus_message_get_interface", "dbus_message_get_error_name", "dbus_message_get_reply_serial",
    "dbus_connection_get_unix_fd" };
_Static_assert(sizeof lx_dbus == sizeof dbus_names, "one name for each function");

static bool loaded;
static void load(void) {
    void *h = dlopen("libdbus-1.so.3", RTLD_NOW | RTLD_LOCAL);
    if (!h) return;
    for (size_t i = 0; i < sizeof dbus_names / sizeof *dbus_names; i++) {
        void *p = dlsym(h, dbus_names[i]);
        if (!p) return;
        memcpy((char *)&lx_dbus + i * sizeof p, &p, sizeof p);
    }
    loaded = true;
}
static bool ready(void) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, load);
    return loaded;
}
static LxBus *own(LxBus *c, LxBusError *e) {
    lx_dbus.error_free(e);
    if (c) lx_dbus.connection_set_exit_on_disconnect(c, 0);
    return c;
}
LxBus *lx_dbus_session(void) {
    if (!ready()) return NULL;
    LxBusError e;
    lx_dbus.error_init(&e);
    return own(lx_dbus.bus_get_private(0, &e), &e);
}
LxBus *lx_dbus_system(void) {
    if (!ready()) return NULL;
    LxBusError e;
    lx_dbus.error_init(&e);
    const char *address = getenv("CONQUEROR_DISKS_BUS");
    if (!address || !*address) return own(lx_dbus.bus_get_private(1, &e), &e);
    LxBus *c = lx_dbus.connection_open_private(address, &e);
    if (c && !lx_dbus.bus_register(c, &e)) { lx_dbus_close(c); c = NULL; }
    return own(c, &e);
}
void lx_dbus_close(LxBus *c) {
    if (!c) return;
    lx_dbus.connection_close(c);
    lx_dbus.connection_unref(c);
}

/* ---- the tree of values ---- */

/* All memory of a tree is in blocks that hang on its root. */
typedef struct Block { struct Block *next; size_t used, cap; } Block;
typedef struct Root { LxVal v; Block *blocks; bool failed; } Root;

static void *take(Root *r, size_t n) {
    n = (n + 15) & ~(size_t)15;
    if (!r->blocks || r->blocks->cap - r->blocks->used < n) {
        size_t cap = n > 32000 ? n : 32000;
        Block *b = malloc(sizeof *b + 16 + cap);
        if (!b) { r->failed = true; return NULL; }
        b->next = r->blocks;
        b->used = 0;
        b->cap = cap;
        r->blocks = b;
    }
    char *base = (char *)(((uintptr_t)(r->blocks + 1) + 15) & ~(uintptr_t)15);
    void *p = base + r->blocks->used;
    r->blocks->used += n;
    memset(p, 0, n);
    return p;
}
static const char *keep(Root *r, const char *s) {
    size_t n = strlen(s);
    char *p = take(r, n + 1);
    if (p) memcpy(p, s, n);
    return p ? p : "";
}

enum { T_BYTE = 'y', T_ARRAY = 'a', T_STRUCT = 'r', T_VARIANT = 'v', T_ENTRY = 'e' };

static void read_one(Root *r, LxIter *it, LxVal *v, int depth);

static void read_list(Root *r, LxIter *in, LxVal *v, int depth) {
    LxVal **tail = &v->child;
    for (int t; (t = lx_dbus.message_iter_get_arg_type(in)) != 0; lx_dbus.message_iter_next(in)) {
        LxVal *c = take(r, sizeof *c);
        if (!c) return;
        c->key = c->s = "";
        if (t == T_ENTRY) {
            LxIter e;
            LxVal key = { .key = "", .s = "" };
            v->type = '{';
            lx_dbus.message_iter_recurse(in, &e);
            read_one(r, &e, &key, depth + 1);
            lx_dbus.message_iter_next(&e);
            read_one(r, &e, c, depth + 1);
            c->key = key.s;
        } else read_one(r, in, c, depth + 1);
        *tail = c;
        tail = &c->next;
        v->n++;
    }
}
static void read_bytes(Root *r, LxIter *in, LxVal *v) {
    size_t n = 0, cap = 0;
    char *b = NULL;
    v->type = 's';
    for (; lx_dbus.message_iter_get_arg_type(in) == T_BYTE; lx_dbus.message_iter_next(in)) {
        if (n + 1 >= cap) {
            char *more = realloc(b, cap = cap ? cap * 2 : 64);
            if (!more) { r->failed = true; break; }
            b = more;
        }
        unsigned char c = 0;
        lx_dbus.message_iter_get_basic(in, &c);
        b[n++] = (char)c;
    }
    if (b) { b[n] = 0; v->s = keep(r, b); }
    free(b);
}
static void read_one(Root *r, LxIter *it, LxVal *v, int depth) {
    int t = lx_dbus.message_iter_get_arg_type(it);
    LxIter in;
    union { const char *s; double d; uint64_t t; int64_t x; uint32_t u; int32_t i; uint16_t q; int16_t n; unsigned char y; } b = { .t = 0 };
    if (depth > 32) return;                            /* D-Bus permits more, UDisks2 has no such value */
    switch (t) {
    case T_VARIANT:
        lx_dbus.message_iter_recurse(it, &in);
        read_one(r, &in, v, depth + 1);
        return;
    case T_ARRAY:
    case T_STRUCT:
        v->type = 'a';
        lx_dbus.message_iter_recurse(it, &in);
        if (t == T_ARRAY && lx_dbus.message_iter_get_arg_type(&in) == T_BYTE) read_bytes(r, &in, v);
        else read_list(r, &in, v, depth + 1);
        return;
    case 's': case 'o': case 'g':
        lx_dbus.message_iter_get_basic(it, &b);
        v->type = 's';
        v->s = keep(r, b.s);
        return;
    case 0: case 'h': return;
    default: break;
    }
    lx_dbus.message_iter_get_basic(it, &b);
    v->type = t == 'd' ? 'd' : 'n';
    switch (t) {
    case 'd': v->d = b.d; break;
    case 'y': v->u = b.y; break;
    case 'q': v->u = b.q; break;
    case 'n': v->u = (uint64_t)(int64_t)b.n; break;
    case 'i': v->u = (uint64_t)(int64_t)b.i; break;
    case 'b': case 'u': v->u = b.u; break;
    default: v->u = b.t; break;
    }
}

LxVal *lx_val_read(LxMsg *m) {
    Root *r = calloc(1, sizeof *r);
    LxIter it;
    if (!r) return NULL;
    r->v.type = 'a';
    r->v.key = r->v.s = "";
    if (m && lx_dbus.message_iter_init(m, &it)) read_list(r, &it, &r->v, 0);
    if (r->failed) { lx_val_free(&r->v); return NULL; }
    return &r->v;
}
void lx_val_free(LxVal *root) {
    if (!root) return;
    Root *r = (Root *)root;
    for (Block *b = r->blocks, *next; b; b = next) { next = b->next; free(b); }
    free(r);
}
const LxVal *lx_get(const LxVal *dict, const char *key) {
    if (!dict || dict->type != '{') return NULL;
    for (const LxVal *c = dict->child; c; c = c->next) if (!strcmp(c->key, key)) return c;
    return NULL;
}
const LxVal *lx_at(const LxVal *array, int i) {
    if (!array || array->type != 'a' || i < 0) return NULL;
    const LxVal *c = array->child;
    while (c && i--) c = c->next;
    return c;
}
const char *lx_text(const LxVal *dict, const char *key) {
    const LxVal *v = lx_get(dict, key);
    return v && v->type == 's' ? v->s : "";
}
uint64_t lx_num(const LxVal *dict, const char *key, uint64_t def) {
    const LxVal *v = lx_get(dict, key);
    return v && v->type == 'n' ? v->u : def;
}
double lx_real(const LxVal *dict, const char *key, double def) {
    const LxVal *v = lx_get(dict, key);
    return !v ? def : v->type == 'd' ? v->d : v->type == 'n' ? (double)v->u : def;
}

void lx_opt(LxIter *dict, const char *key, int type, const void *value) {
    LxIter e, v;
    char sig[2] = { (char)type, 0 };
    lx_dbus.message_iter_open_container(dict, T_ENTRY, NULL, &e);
    lx_dbus.message_iter_append_basic(&e, 's', &key);
    lx_dbus.message_iter_open_container(&e, T_VARIANT, sig, &v);
    lx_dbus.message_iter_append_basic(&v, type, value);
    lx_dbus.message_iter_close_container(&e, &v);
    lx_dbus.message_iter_close_container(dict, &e);
}
