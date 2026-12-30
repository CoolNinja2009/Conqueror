/* pickmsg.c: the messages between the dialog DLL and the picker, and the name rules of a Save dialog (pickmsg.h). */
#include "pickmsg.h"
#include "json.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *dup_s(const char *s) {
    if (!s) return NULL;
    size_t n = strlen(s) + 1;
    char *d = malloc(n);
    if (d) memcpy(d, s, n);
    return d;
}

static void take(char **dst, const JsonNode *m, const char *key) {
    const char *s = json_get_str(m, key);
    if (!s) return;
    char *d = dup_s(s);
    if (d) { free(*dst); *dst = d; }
}

static uint32_t u32(const JsonNode *m, const char *key, uint32_t def) {
    double v = json_get_num(m, key, def);
    return v >= 0 && v <= 4294967295.0 ? (uint32_t)v : def;
}
static int small(const JsonNode *m, const char *key, int def) {
    double v = json_get_num(m, key, def);
    return v >= 0 && v < 1e9 ? (int)v : def;
}

/* Ends a text of n bytes that was cut, at the start of a character. */
static void whole_u8(char *s, size_t n) {
    size_t k = n, need;
    while (k && ((unsigned char)s[k - 1] & 0xC0) == 0x80) k--;
    if (!k) return;
    unsigned char c = (unsigned char)s[k - 1];
    need = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
    if (n - (k - 1) < need) s[k - 1] = 0;
}

static void free_types(PickRequest *r) {
    for (int i = 0; i < r->n_types; i++) { free(r->types[i].name); free(r->types[i].spec); }
    free(r->types);
    r->types = NULL;
    r->n_types = 0;
}
static void free_ctls(PickCtl *c, int n) {
    for (int i = 0; i < n; i++) {
        free(c[i].label);
        for (int j = 0; j < c[i].n_items; j++) free(c[i].items[j].label);
        free(c[i].items);
    }
    free(c);
}

void pickmsg_free(PickRequest *r) {
    free_types(r);
    free_ctls(r->ctls, r->n_ctls);
    for (int i = 0; i < r->n_places; i++) free(r->places[i]);
    free(r->places);
    free(r->title); free(r->ok); free(r->cancel); free(r->label); free(r->name); free(r->ext);
    free(r->folder); free(r->default_folder); free(r->app); free(r->client);
    memset(r, 0, sizeof *r);
}

static void read_types(PickRequest *r, const JsonNode *a) {
    if (!a || a->type != JSON_ARRAY) return;
    free_types(r);
    r->types = calloc((size_t)a->count + 1, sizeof *r->types);
    if (!r->types) return;
    for (const JsonNode *p = a->child; p; p = p->next) {
        const char *name = json_str(json_at(p, 0)), *spec = json_str(json_at(p, 1));
        PickSpec *t = &r->types[r->n_types++];
        t->name = dup_s(name ? name : "");
        t->spec = dup_s(spec && spec[0] ? spec : "*.*");
    }
}

static void read_ctls(PickRequest *r, const JsonNode *a) {
    static const char *const words[] = { "menu", "button", "combo", "radio", "check", "edit", "separator", "text", "group", "open" };
    if (!a || a->type != JSON_ARRAY) return;
    PickCtl *c = calloc((size_t)a->count + 1, sizeof *c);
    int n = 0;
    if (!c) return;
    for (const JsonNode *p = a->child; p; p = p->next) {
        const char *kind = json_get_str(p, "kind"), *text = json_get_str(p, "text");
        int k = 0;
        while (k < 10 && (!kind || strcmp(kind, words[k]))) k++;
        if (k == 10) continue;
        PickCtl *x = &c[n++];
        x->kind = (PickCtlKind)k;
        x->id = u32(p, "id", 0);
        x->group = u32(p, "group", 0);
        x->state = u32(p, "state", PC_ENABLED | PC_VISIBLE);
        x->selected = u32(p, "selected", PC_NO_ITEM);
        x->on = json_get_num(p, "on", 0) != 0;
        x->prominent = json_get_num(p, "prominent", 0) != 0;
        x->label = dup_s(json_get_str(p, "label"));
        snprintf(x->text, sizeof x->text, "%s", text ? text : "");
        whole_u8(x->text, strlen(x->text));
        const JsonNode *items = json_get(p, "items");
        if (!items || items->type != JSON_ARRAY || !items->count) continue;
        x->items = calloc((size_t)items->count, sizeof *x->items);
        for (const JsonNode *q = x->items ? items->child : NULL; q; q = q->next) {
            PickCtlItem *it = &x->items[x->n_items++];
            it->id = u32(q, "id", 0);
            it->state = u32(q, "state", PC_ENABLED | PC_VISIBLE);
            it->label = dup_s(json_get_str(q, "label"));
        }
    }
    free_ctls(r->ctls, r->n_ctls);
    r->ctls = c;
    r->n_ctls = n;
}

PickMsg pickmsg_read(const char *text, size_t len, PickRequest *r, int64_t *id, int *answer) {
    JsonNode *m = json_parse(text, len);
    const char *type = json_get_str(m, "type");
    PickMsg out = PM_BAD;
    if (type && !strcmp(type, "answer")) {
        *id = (int64_t)json_get_num(m, "id", 0);
        *answer = (int)json_get_num(m, "r", 0);
        out = PM_ANSWER;
    } else if (type && !strcmp(type, "close")) {
        out = PM_CLOSE;
    } else if (type && (!strcmp(type, "state") || (!strcmp(type, "open") && json_get_num(m, "v", 0) == 1))) {
        out = !strcmp(type, "open") ? PM_OPEN : PM_STATE;
        r->options = u32(m, "options", r->options);
        int type_rev = small(m, "type_rev", r->type_rev);
        /* a state from before the user chose another type has the old index: only a new number makes it a change of the app */
        if (out == PM_OPEN || type_rev != r->type_rev || !json_get(m, "type_rev")) r->index = small(m, "index", r->index);
        r->name_rev = small(m, "name_rev", r->name_rev);
        r->type_rev = type_rev;
        r->folder_rev = small(m, "folder_rev", r->folder_rev);
        take(&r->title, m, "title");
        take(&r->ok, m, "ok");
        take(&r->cancel, m, "cancel");
        take(&r->label, m, "label");
        take(&r->name, m, "name");
        take(&r->ext, m, "ext");
        take(&r->folder, m, "folder");
        read_types(r, json_get(m, "types"));
        read_ctls(r, json_get(m, "controls"));
        if (out == PM_OPEN) {
            const char *mode = json_get_str(m, "mode");
            r->save = mode && !strcmp(mode, "save");
            r->owner = (int64_t)json_get_num(m, "owner", 0);
            r->hidden = (int64_t)json_get_num(m, "hidden", 0);
            r->forget = json_get_num(m, "forget", 0) != 0;
            take(&r->default_folder, m, "default_folder");
            take(&r->app, m, "app");
            take(&r->client, m, "client");
            const JsonNode *a = json_get(m, "places");
            r->places = a && a->type == JSON_ARRAY && a->count ? calloc((size_t)a->count, sizeof *r->places) : NULL;
            for (const JsonNode *p = r->places ? a->child : NULL; p; p = p->next)
                if (json_str(p) && (r->places[r->n_places] = dup_s(json_str(p))) != NULL) r->n_places++;
        }
        if (r->index < 1 || r->index > r->n_types) r->index = 1;
    }
    json_free(m);
    return out;
}

/* ---- the messages of the picker ---------------------------------------------------------------------------------- */

static void put(PickOut *o, const char *s, size_t n) {
    if (o->bad) return;
    if (o->n + n + 1 > o->cap) {
        size_t cap = (o->cap ? o->cap * 2 : 512) + n;
        char *p = realloc(o->p, cap);
        if (!p) { o->bad = true; return; }
        o->p = p;
        o->cap = cap;
    }
    memcpy(o->p + o->n, s, n);
    o->n += n;
    o->p[o->n] = 0;
}
static void quote(PickOut *o, const char *s) {
    put(o, "\"", 1);
    for (; s && *s; s++) {
        char t[8];
        if (*s == '"' || *s == '\\') { t[0] = '\\'; t[1] = *s; put(o, t, 2); }
        else if ((unsigned char)*s < 32) put(o, t, (size_t)snprintf(t, sizeof t, "\\u%04x", (unsigned)(unsigned char)*s));
        else put(o, s, 1);
    }
    put(o, "\"", 1);
}
static void key(PickOut *o, const char *k) { put(o, ",", 1); quote(o, k); put(o, ":", 1); }

void pickmsg_begin(PickOut *o, const char *type, int64_t id) {
    memset(o, 0, sizeof *o);
    put(o, "{\"type\":", 8);
    quote(o, type);
    pickmsg_num(o, "id", id);
}
void pickmsg_num(PickOut *o, const char *k, int64_t v) {
    char t[32];
    key(o, k);
    put(o, t, (size_t)snprintf(t, sizeof t, "%lld", (long long)v));
}
void pickmsg_str(PickOut *o, const char *k, const char *v) { key(o, k); quote(o, v); }
void pickmsg_list(PickOut *o, const char *k, char *const *v, int n) {
    key(o, k);
    put(o, "[", 1);
    for (int i = 0; i < n; i++) { if (i) put(o, ",", 1); quote(o, v[i]); }
    put(o, "]", 1);
}
void pickmsg_controls(PickOut *o, const PickRequest *r) {
    key(o, "controls");
    put(o, "[", 1);
    bool first = true;
    for (int i = 0; i < r->n_ctls; i++) {
        const PickCtl *c = &r->ctls[i];
        if (c->kind != PC_CHECK && c->kind != PC_EDIT && c->kind != PC_COMBO && c->kind != PC_RADIO && c->kind != PC_OPEN) continue;
        put(o, first ? "{\"x\":0" : ",{\"x\":0", first ? 6 : 7);
        first = false;
        pickmsg_num(o, "id", c->id);
        pickmsg_num(o, "on", c->on);
        pickmsg_num(o, "selected", c->selected);
        if (c->kind == PC_EDIT) pickmsg_str(o, "text", c->text);
        put(o, "}", 1);
    }
    put(o, "]", 1);
}
char *pickmsg_end(PickOut *o, size_t *len) {
    put(o, "}", 1);
    if (o->bad) { free(o->p); o->p = NULL; }
    *len = o->bad ? 0 : o->n;
    return o->p;
}

/* ---- labels and names --------------------------------------------------------------------------------------------- */

PickCtl *pickmsg_ctl(PickRequest *r, uint32_t id) {
    for (int i = 0; i < r->n_ctls; i++) if (r->ctls[i].id == id && r->ctls[i].kind != PC_SEPARATOR) return &r->ctls[i];
    return NULL;
}

void pick_label(char *out, size_t cap, const char *s) {
    size_t n = 0;
    for (; s && *s && n + 1 < cap; s++) {
        if (*s == '&' && *++s == 0) break;
        out[n++] = *s;
    }
    if (!cap) return;
    out[n] = 0;
    whole_u8(out, n);
}

void pick_first_ext(char *out, size_t cap, const char *spec) {
    out[0] = 0;
    if (!spec) return;
    while (*spec == ' ') spec++;
    if (strncmp(spec, "*.", 2)) return;
    size_t n = strcspn(spec + 2, "; ");
    if (!n || n >= cap || strcspn(spec + 2, "*?") < n) return;
    memcpy(out, spec + 2, n);
    out[n] = 0;
}

static bool same_ci(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++)
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) return false;
    return true;
}

/* The length of the extension of name that spec lists ("a.tar.gz" and "*.tar.gz" give 7, with the dot), or 0. */
static size_t spec_ext(const char *spec, const char *name) {
    size_t len = strlen(name), best = 0;
    while (spec && *spec) {
        while (*spec == ' ' || *spec == ';') spec++;
        size_t n = strcspn(spec, ";");
        size_t e = n;
        while (e && spec[e - 1] == ' ') e--;
        if (e > 2 && spec[0] == '*' && spec[1] == '.' && strcspn(spec + 1, "*?") >= e - 1 && len > e - 1 &&
            same_ci(name + len - (e - 1), spec + 1, e - 1) && e - 1 > best) best = e - 1;
        spec += n;
    }
    return best;
}

bool pick_known_ext(const PickRequest *r, const char *name) {
    for (int i = 0; i < r->n_types; i++) if (spec_ext(r->types[i].spec, name)) return true;
    return false;
}

void pick_retype(char *name, size_t cap, const PickRequest *r, int index) {
    char ext[128];
    size_t cut = 0;
    if (index < 1 || index > r->n_types || !name[0] || strpbrk(name, "*?\"")) return;
    pick_first_ext(ext, sizeof ext, r->types[index - 1].spec);
    if (!ext[0] || spec_ext(r->types[index - 1].spec, name)) return;
    for (int i = 0; i < r->n_types; i++) {
        size_t n = spec_ext(r->types[i].spec, name);
        if (n > cut) cut = n;
    }
    size_t len = strlen(name);
    if (!cut || len - cut + strlen(ext) + 2 > cap) return;
    snprintf(name + len - cut, cap - (len - cut), ".%s", ext);
}

void pick_add_ext(char *out, size_t cap, const PickRequest *r, int index, const char *name, bool known) {
    out[0] = 0;
    const PickSpec *t = index >= 1 && index <= r->n_types ? &r->types[index - 1] : NULL;
    if (r->options & PO_NO_VALIDATE) return;
    if (t && spec_ext(t->spec, name)) return;
    if (!(r->options & PO_STRICT_TYPES) && (known || pick_known_ext(r, name))) return;
    if (!r->ext) return;   /* Windows adds an extension only after SetDefaultExtension */
    if (t) pick_first_ext(out, cap, t->spec);
    const char *def = r->ext;
    while (*def == '.') def++;
    if (!out[0]) snprintf(out, cap, "%s", def);
    else if (*def) {   /* the default extension wins when the type lists it: "*.jpg;*.jpeg" with "jpeg" */
        char probe[160];
        snprintf(probe, sizeof probe, "x.%s", def);
        if (spec_ext(t->spec, probe)) snprintf(out, cap, "%s", def);
    }
}

int pick_names(const char *s, char ***out) {
    int n = 0;
    char **v = NULL;
    *out = NULL;
    while (*s == ' ') s++;
    if (*s != '"') return 0;
    while (*s) {
        while (*s == ' ') s++;
        if (!*s) break;
        const char *end = *s == '"' ? strchr(s + 1, '"') : s + strcspn(s, " ");
        const char *from = *s == '"' ? s + 1 : s;
        if (!end) end = s + strlen(s);
        if (end > from) {
            char **g = realloc(v, ((size_t)n + 1) * sizeof *v);
            char *d = malloc((size_t)(end - from) + 1);
            if (g) v = g;
            if (!g || !d) { free(d); break; }
            memcpy(d, from, (size_t)(end - from));
            d[end - from] = 0;
            v[n++] = d;
        }
        s = *end ? end + 1 : end;
        if (*end == ' ') s = end;
    }
    *out = v;
    return n;
}
