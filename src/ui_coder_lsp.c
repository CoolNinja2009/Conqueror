/* ui_coder_lsp.c: the language servers of the code editor (docs/notes/code-editor.md, "Language servers").
 *
 * This file connects the documents with the servers of src/ed/edlsp.c. A server runs only for a folder that the user
 * trusts (the setting coder.trust), because a server can run programs of a project. A worker thread looks for the
 * root folder and the program. A server that stops starts again after 1, 5 and 25 seconds, and then not again. The
 * lists, the sheets and the hover card are in ui_coder_lists.c. */
#include "ui_coder.h"
#include "db.h"
#include "ed/edlsp.h"
#include "plat/plat_sync.h"
#include "words.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TEXT_LIMIT (2u << 20)           /* a larger document has no server: each change sends all of it */
#define SEND_AFTER 0.2                  /* seconds without a key before a change goes to the server */
#define IDLE_STOP 60.0                  /* a server without documents ends after this time */
#define NOTES_MAX 500
#define ITEMS_MAX 1000
#define SERVERS 12

typedef struct Srv {
    const EdLspServer *def;
    wchar_t root[1024];
    EdLspCommand cmd;
    EdLsp *l;
    bool ready, failed;
    int tries;
    double retry, since, idle;          /* the next start; when it became ready; when the last document went (0: it has some) */
    char why[320];
} Srv;

typedef struct Probe {                  /* the work of the thread that looks for the server */
    struct Probe *next;
    uint32_t uid;
    const EdLspServer *def;
    wchar_t *path;
    wchar_t root[1024];
    bool found;
    EdLspCommand cmd;
} Probe;

typedef struct Ld {                     /* what this file knows about a document */
    uint32_t uid;
    wchar_t *path;
    char id[32];
    const EdLspServer *def;
    bool probing, known, found;
    wchar_t root[1024];
    EdLspCommand cmd;
    Srv *srv;
    bool open;
    uint32_t sent, seen;
    double changed_at;
    CoderNote *notes;
    int count, errors, warnings;
    BareLineNote *lines;
    bool stale;                         /* lines is of an older text; the next frame makes it again */
    uint32_t asked;                     /* the text that the server had at the last question for a rename */
    bool asked_ok;
} Ld;

typedef struct Ask { uint32_t id, uid, changes; Srv *srv; BareTextPos at; } Ask;

static struct {
    Srv *srv[SERVERS];
    Ld *docs;
    int count, cap;
    PlatLock lock;                      /* the finished probes */
    Probe *done;
    PlatAtomic probes;
    char *trust;                        /* the setting: one folder on each line */
    Ask hover, place, rename, format;
    bool place_refs;
    char new_name[200];
    void (*format_done)(uint32_t uid, bool ok);
    /* the completion */
    Ask comp;
    int comp_start;
    bool incomplete;
    EdLspItem *items;
    int nitems;
    bool look;                          /* the colours of the marks change with the theme */
    BareColor danger, warn;
} Q;

/* ---- trust ------------------------------------------------------------------------------------------------------- */

#define TRUST_CAP 16384

static void trust_load(void) {
    if (Q.trust) return;
    Q.trust = calloc(1, TRUST_CAP);
    if (Q.trust && !db_get_text("coder.trust", Q.trust, TRUST_CAP)) Q.trust[0] = 0;
}

/* The line of the setting that covers the folder, else NULL. */
static char *trust_line(const wchar_t *root, size_t *len) {
    trust_load();
    for (char *p = Q.trust; p && *p;) {
        size_t n = strcspn(p, "\n");
        wchar_t w[1024];
        w_from_u8(w, countof(w), p, (int)n);
        if (n && edlsp_inside(root, w)) { *len = n; return p; }
        p += n + (p[n] == '\n');
    }
    return NULL;
}

bool coder_trusted(const wchar_t *root) { size_t n; return root[0] && trust_line(root, &n) != NULL; }

void coder_trust(const wchar_t *root, bool on) {
    size_t n;
    char *p;
    free(Q.trust);                      /* a different window can have a newer list */
    Q.trust = NULL;
    trust_load();
    if (!Q.trust || !root[0]) return;
    if (on) {
        char u[4096];
        u8_from_w(u, sizeof u, root, -1);
        if (coder_trusted(root) || strchr(u, '\n') || strlen(Q.trust) + strlen(u) + 2 > TRUST_CAP) return;
        strcat(Q.trust, u);
        strcat(Q.trust, "\n");
    } else {
        while ((p = trust_line(root, &n)) != NULL) memmove(p, p + n + (p[n] == '\n'), strlen(p + n + (p[n] == '\n')) + 1);
    }
    db_set_text("coder.trust", Q.trust);
    for (int i = 0; i < SERVERS; i++) if (Q.srv[i] && edlsp_inside(Q.srv[i]->root, root)) { Q.srv[i]->failed = false; Q.srv[i]->tries = 0; }
    bare_wake();
}

/* ---- the probe --------------------------------------------------------------------------------------------------- */

static void wake(void *user) { (void)user; bare_wake(); }

static unsigned probe_main(void *arg) {
    Probe *p = arg;
    if (!edlsp_root(p->def, p->path, p->root, countof(p->root))) p->root[0] = 0;
    wchar_t own[700];
    /* a test of the app can give its own server */
    if (plat_test_run() && plat_env_get(L"CONQUEROR_LSP_SERVER", own, countof(own)) > 0) p->found = edlsp_command(own, "", p->root, &p->cmd);
    else if (!plat_test_run()) p->found = p->root[0] && edlsp_find(p->def, p->root, &p->cmd);
    plat_lock(&Q.lock);
    p->next = Q.done;
    Q.done = p;
    plat_unlock(&Q.lock);
    plat_atomic_dec(&Q.probes);
    bare_wake();
    return 0;
}

static void probe_free(Probe *p) { if (p) { free(p->path); free(p); } }

static Ld *ld_of(uint32_t uid) {
    for (int i = 0; i < Q.count; i++) if (Q.docs[i].uid == uid) return &Q.docs[i];
    return NULL;
}

static void probe_start(Ld *d) {
    Probe *p = calloc(1, sizeof *p);
    if (!p || !(p->path = w_dup(d->path))) { probe_free(p); return; }
    p->uid = d->uid;
    p->def = d->def;
    d->probing = true;
    plat_atomic_inc(&Q.probes);
    if (!plat_thread_detach(probe_main, p)) { plat_atomic_dec(&Q.probes); probe_free(p); d->probing = false; d->known = true; }
}

static void probes_take(void) {
    plat_lock(&Q.lock);
    Probe *p = Q.done;
    Q.done = NULL;
    plat_unlock(&Q.lock);
    while (p) {
        Probe *next = p->next;
        Ld *d = ld_of(p->uid);
        if (d && d->probing && !wcscmp(d->path, p->path)) {
            d->probing = false;
            d->known = true;
            d->found = p->found;
            d->cmd = p->cmd;
            wcscpy(d->root, p->root);
        }
        probe_free(p);
        p = next;
    }
}

/* ---- documents --------------------------------------------------------------------------------------------------- */

static void notes_free(Ld *d) {
    for (int i = 0; i < d->count; i++) free(d->notes[i].text);
    free(d->notes);
    free(d->lines);
    d->notes = NULL;
    d->lines = NULL;
    d->count = d->errors = d->warnings = 0;
}

static void ld_leave(Ld *d) {           /* the document goes, or its file is a different one */
    if (d->open && d->srv && d->srv->l && d->srv->ready) edlsp_close(d->srv->l, d->path);
    notes_free(d);
    free(d->path);
}

static bool wants(const CoderDoc *d, char *id, const EdLspServer **def) {
    if (!d->doc || !d->loaded || d->preview || d->copy || d->compare || d->untitled || !d->path[0]) return false;
    if (d->info.disk.size > TEXT_LIMIT || (plat_is_sep(d->path[0]) && plat_is_sep(d->path[1]))) return false;   /* no network folders */
    return (*def = edlsp_server_for(d->name, id, 32)) != NULL;
}

static const char *doc_text(const CoderDoc *d, int *len) { return bare_doc_text(d->doc, len); }

/* The server gets the text as it is now. Each request calls this first. */
static void sync_now(Ld *d, const CoderDoc *c) {
    int n;
    if (!d->srv || !d->srv->ready || (d->open && d->sent == c->changes)) return;
    const char *t = doc_text(c, &n);
    if (n > (int)TEXT_LIMIT) return;
    if (!d->open) edlsp_open(d->srv->l, d->path, d->id, (int)c->changes, t, (size_t)n);
    else edlsp_change(d->srv->l, d->path, (int)c->changes, t, (size_t)n);
    d->open = true;
    d->sent = c->changes;
}

static Srv *srv_for(const Ld *d) {
    int room = -1;
    for (int i = 0; i < SERVERS; i++) {
        if (!Q.srv[i]) { if (room < 0) room = i; continue; }
        if (Q.srv[i]->def == d->def && !plat_path_cmp(Q.srv[i]->root, d->root)) return Q.srv[i];
    }
    if (room < 0) return NULL;
    Srv *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    s->def = d->def;
    s->cmd = d->cmd;
    wcscpy(s->root, d->root);
    return Q.srv[room] = s;
}

static void srv_stop(Srv *s) {
    edlsp_free(s->l);
    s->l = NULL;
    s->ready = false;
    if (Q.comp.srv == s) coder_lsp_complete_stop();
    if (Q.rename.srv == s) coder_rename_failed("the language server stopped");
    Ask *a[] = { &Q.hover, &Q.place, &Q.rename };
    for (int i = 0; i < countof(a); i++) if (a[i]->srv == s) memset(a[i], 0, sizeof *a[i]);
    if (Q.format.srv == s) {
        uint32_t uid = Q.format.uid;
        memset(&Q.format, 0, sizeof Q.format);
        if (Q.format_done) { void (*f)(uint32_t, bool) = Q.format_done; Q.format_done = NULL; f(uid, false); }
    }
    for (int i = 0; i < Q.count; i++) if (Q.docs[i].srv == s) { Q.docs[i].open = false; notes_free(&Q.docs[i]); }
}

/* ---- places ------------------------------------------------------------------------------------------------------ */

static bool utf8_of(const Srv *s) { return s && s->l && (edlsp_can(s->l) & EDLSP_UTF8); }

static BareTextPos to_doc(const BareDoc *doc, int line, int col, bool utf8) {
    int n, lines = bare_doc_lines(doc);
    if (line >= lines) { line = lines - 1; col = 1 << 30; }
    if (line < 0) return (BareTextPos){ 0, 0 };
    const char *s = bare_doc_line(doc, line, &n);
    return (BareTextPos){ line, edlsp_bytes(s, n, col, utf8) };
}
static int to_units(const BareDoc *doc, BareTextPos p, bool utf8) {
    int n;
    const char *s = bare_doc_line(doc, p.line, &n);
    return edlsp_units(s, n, p.col, utf8);
}

/* The edits of a server in the places of the document (the caller frees it). */
static BareTextEdit *doc_edits(const BareDoc *doc, const EdLspEdit *e, int n, bool utf8) {
    BareTextEdit *v = calloc((size_t)(n ? n : 1), sizeof *v);
    for (int i = 0; v && i < n; i++)
        v[i] = (BareTextEdit){ to_doc(doc, e[i].at.line, e[i].at.col, utf8), to_doc(doc, e[i].at.end_line, e[i].at.end_col, utf8), e[i].text, -1 };
    return v;
}

bool coder_apply_edits(uint32_t uid, const EdLspEdit *e, int n, bool utf8) {
    CoderDoc d;
    if (!coder_doc(uid, &d) || !d.doc || d.read_only) return false;
    BareTextPos at = bare_doc_caret(d.doc);
    int lines = bare_doc_lines(d.doc), above = 0;
    BareTextEdit *v = doc_edits(d.doc, e, n, utf8);
    if (!v) return false;
    for (int i = 0; i < n; i++) {       /* the caret stays on its line */
        if (v[i].start.line >= at.line) break;
        int had = (v[i].end.line < at.line ? v[i].end.line : at.line) - v[i].start.line, has = 0;
        for (const char *p = v[i].text; *p; p++) has += *p == '\n';
        if (v[i].end.line > at.line && has > had) has = had;    /* the caret is in the text that changes */
        above += has - had;
    }
    bool ok = bare_doc_apply(d.doc, v, n);
    free(v);
    if (ok) {
        int now = bare_doc_lines(d.doc), len;
        at.line += above;
        if (at.line >= now) at.line = now - 1;
        if (at.line < 0) at.line = 0;
        bare_doc_line(d.doc, at.line, &len);
        if (at.col > len) at.col = len;
        bare_doc_select(d.doc, at, at);
    }
    (void)lines;
    return ok;
}

/* ---- diagnostics ------------------------------------------------------------------------------------------------- */

static void lines_make(Ld *d) {
    free(d->lines);
    d->stale = false;
    d->lines = d->count ? calloc((size_t)d->count, sizeof *d->lines) : NULL;
    for (int i = 0; d->lines && i < d->count; i++) {
        const CoderNote *n = &d->notes[i];
        d->lines[i] = (BareLineNote){ .line = n->line, .start = n->col, .end = n->end > n->col ? n->end : n->col + 1,
                                      .color = n->severity == 1 ? L.danger : n->severity == 2 ? L.warn : L.accent };
    }
}

static void take_notes(Srv *s, const JsonNode *params) {
    PlatChar *path;
    int version;
    EdLspNote *v;
    int n = edlsp_notes(params, &v, NOTES_MAX, &path, &version);
    Ld *d = NULL;
    CoderDoc c;
    for (int i = 0; path && i < Q.count && !d; i++)
        if (Q.docs[i].srv == s && Q.docs[i].open && !plat_path_cmp(Q.docs[i].path, path)) d = &Q.docs[i];
    free(path);
    /* the notes of an older text are at the wrong places: the server sends new ones soon */
    if (d && coder_doc(d->uid, &c) && c.doc && (version < 0 || (uint32_t)version == c.changes)) {
        notes_free(d);
        d->notes = n ? calloc((size_t)n, sizeof *d->notes) : NULL;
        bool utf8 = utf8_of(s);
        for (int i = 0; d->notes && i < n; i++) {
            BareTextPos a = to_doc(c.doc, v[i].at.line, v[i].at.col, utf8), b = to_doc(c.doc, v[i].at.end_line, v[i].at.end_col, utf8);
            int len;
            bare_doc_line(c.doc, a.line, &len);
            d->notes[i] = (CoderNote){ a.line, a.col, b.line > a.line ? len : b.col, v[i].severity, v[i].text };
            v[i].text = NULL;
            if (v[i].severity == 1) d->errors++;
            else if (v[i].severity == 2) d->warnings++;
        }
        d->count = d->notes ? n : 0;
        lines_make(d);
    }
    edlsp_notes_free(v, n);
}

/* The text changed: the marks below move with their lines, and those in the changed part go. */
void coder_lsp_edited(uint32_t uid, const BareDocChange *c) {
    Ld *d = ld_of(uid);
    if (!d || !d->count) return;
    int k = 0, by = c->new_end.line - c->old_end.line;
    for (int i = 0; i < d->count; i++) {
        CoderNote n = d->notes[i];
        bool gone = c->reset;
        if (n.line > c->old_end.line) n.line += by;
        else if (n.line == c->old_end.line && n.col >= c->old_end.col) {
            int move = c->new_end.col - c->old_end.col;
            n.line += by;
            n.col += move;
            n.end += move;
        } else if (n.line >= c->start.line && !(n.line == c->start.line && n.end <= c->start.col)) gone = true;
        if (gone) {
            if (n.severity == 1) d->errors--;
            else if (n.severity == 2) d->warnings--;
            free(n.text);
            continue;
        }
        d->notes[k++] = n;
    }
    d->count = k;
    d->stale = true;                    /* the text area can read the old list until the end of this frame */
}

const CoderNote *coder_lsp_notes(uint32_t uid, int *count) {
    Ld *d = ld_of(uid);
    *count = d ? d->count : 0;
    return d ? d->notes : NULL;
}

const BareLineNote *coder_lsp_lines(uint32_t uid, int *count) {
    if (memcmp(&Q.danger, &L.danger, sizeof L.danger) || memcmp(&Q.warn, &L.warn, sizeof L.warn)) {
        Q.danger = L.danger;
        Q.warn = L.warn;
        for (int i = 0; i < Q.count; i++) lines_make(&Q.docs[i]);
    }
    Ld *d = ld_of(uid);
    if (d && d->stale) lines_make(d);
    *count = d && d->lines ? d->count : 0;
    return d ? d->lines : NULL;
}

/* ---- requests ---------------------------------------------------------------------------------------------------- */

/* The document and its server for a request; the reason in a message when there is none. */
static Ld *ready_doc(uint32_t uid, CoderDoc *c, unsigned can, const char *what, bool say) {
    Ld *d = ld_of(uid);
    if (!coder_doc(uid, c) || !c->doc) return NULL;
    if (d && d->srv && d->srv->ready && (edlsp_can(d->srv->l) & can)) {
        sync_now(d, c);
        if (d->open && d->sent == c->changes) return d;
        if (say) app_toast("%s isn't available because \"%s\" is too large.", what, c->name);
        return NULL;
    }
    if (!say) return NULL;
    if (!d || (d->known && !d->found)) app_toast("%s needs a language server, and this PC has none for \"%s\".", what, c->name);
    else if (d->known && !coder_trusted(d->root)) coder_trust_open(uid);
    else if (d->srv && d->srv->failed) app_toast("%s isn't available because %s stopped.", what, d->def->name);
    else if (d->srv && d->srv->ready) app_toast("%s can't do this.", d->def->name);
    else app_toast("%s is starting. Try again in a moment.", d->def->name);
    return NULL;
}

static uint32_t send_ask(Ask *a, Ld *d, const CoderDoc *c, EdLspAsk what, BareTextPos at, const char *arg, uint32_t limit) {
    if (a->id && a->srv && a->srv->l) edlsp_cancel(a->srv->l, a->id);
    EdLspRequest r = { .what = what, .path = d->path, .line = at.line, .col = to_units(c->doc, at, utf8_of(d->srv)), .arg = arg,
                       .width = c->indent.width, .tabs = c->indent.tabs, .limit = limit };
    *a = (Ask){ edlsp_ask(d->srv->l, &r), d->uid, c->changes, d->srv, at };
    return a->id;
}

bool coder_lsp_can_hover(uint32_t uid) {
    Ld *d = ld_of(uid);
    return d && d->srv && d->srv->ready && (edlsp_can(d->srv->l) & EDLSP_CAN_HOVER);
}
void coder_lsp_hover(uint32_t uid, BareTextPos at) {
    CoderDoc c;
    Ld *d = ready_doc(uid, &c, EDLSP_CAN_HOVER, "", false);
    if (d) send_ask(&Q.hover, d, &c, EDLSP_ASK_HOVER, at, NULL, 4000);
}
void coder_lsp_hover_stop(void) {
    if (Q.hover.id && Q.hover.srv && Q.hover.srv->l) edlsp_cancel(Q.hover.srv->l, Q.hover.id);
    memset(&Q.hover, 0, sizeof Q.hover);
}

/* The definition of a name from the symbols of the open documents, for a file without a server. */
static bool symbol_place(const CoderDoc *c, BareTextPos at) {
    int len, a, b;
    const char *s = bare_doc_line(c->doc, at.line, &len);
    char word[128];
    a = edwords_start(s, at.col);
    for (b = at.col; b < len && edwords_byte((unsigned char)s[b]); b++) {}
    if (b - a < 1 || b - a >= (int)sizeof word) return false;
    snprintf(word, sizeof word, "%.*s", b - a, s + a);
    EdSymbol *v = malloc(sizeof *v * 4000);
    bool found = false;
    for (int i = -1; v && i < coder_count() && !found; i++) {
        CoderDoc o;
        if (i < 0) o = *c;
        else if (!coder_at(i, &o) || o.uid == c->uid || o.lang != c->lang) continue;
        if (!o.doc || !o.syn || o.compare || bare_doc_lines(o.doc) > 50000) continue;
        int n = edsyntax_symbols(o.syn, &o.text, v, 4000);
        for (int k = 0; k < n && !found; k++) {
            if (strcmp(v[k].name, word) != 0 || (o.uid == c->uid && v[k].line == at.line && at.col >= v[k].col && at.col <= v[k].col + (b - a))) continue;
            coder_mark_place();
            coder_go(o.uid, v[k].line, v[k].col, b - a);
            found = true;
        }
    }
    free(v);
    return found;
}

bool coder_lsp_definition(uint32_t uid) {
    CoderDoc c;
    if (!coder_doc(uid, &c) || !c.doc) return false;
    BareTextPos at = bare_doc_caret(c.doc);
    Ld *k = ld_of(uid), *d = k && k->srv && k->srv->ready ? ready_doc(uid, &c, EDLSP_CAN_DEFINITION, "Go to definition", false) : NULL;
    if (!d) {
        if (symbol_place(&c, at)) return true;
        if (!k || (k->known && !k->found)) { app_toast("No definition found in the open documents."); return false; }
        return ready_doc(uid, &c, EDLSP_CAN_DEFINITION, "Go to definition", true) != NULL;
    }
    Q.place_refs = false;
    return send_ask(&Q.place, d, &c, EDLSP_ASK_DEFINITION, at, NULL, 0) != 0;
}

bool coder_lsp_references(uint32_t uid) {
    CoderDoc c;
    Ld *d = ready_doc(uid, &c, EDLSP_CAN_REFERENCES, "Find references", true);
    if (!d) return false;
    Q.place_refs = true;
    return send_ask(&Q.place, d, &c, EDLSP_ASK_REFERENCES, bare_doc_caret(c.doc), NULL, 20000) != 0;
}

bool coder_lsp_can_rename(uint32_t uid) {
    CoderDoc c;
    return ready_doc(uid, &c, EDLSP_CAN_RENAME, "Rename", true) != NULL;
}
bool coder_lsp_rename(uint32_t uid, BareTextPos at, const char *to) {
    CoderDoc c;
    Ld *d = ready_doc(uid, &c, EDLSP_CAN_RENAME, "Rename", true);
    if (!d) return false;
    snprintf(Q.new_name, sizeof Q.new_name, "%s", to);
    for (int i = 0; i < Q.count; i++) { /* the answer is for the text of all open documents as it is now */
        Ld *o = &Q.docs[i];
        CoderDoc x;
        o->asked_ok = false;
        if (o->srv != d->srv || !coder_doc(o->uid, &x) || !x.doc) continue;
        sync_now(o, &x);
        o->asked_ok = o->open && o->sent == x.changes;
        o->asked = o->sent;
    }
    return send_ask(&Q.rename, d, &c, EDLSP_ASK_RENAME, at, to, 20000) != 0;
}

/* The edits of the last rename are for the text of this document: the server had it, or it is the text of the file. */
bool coder_lsp_rename_knows(uint32_t uid, int version) {
    CoderDoc c;
    Ld *d = ld_of(uid);
    if (!coder_doc(uid, &c) || !c.doc) return false;
    if (d && d->asked_ok) return d->asked == c.changes && (version < 0 || (uint32_t)version == c.changes);
    return !c.modified;
}
void coder_lsp_file_changed(const wchar_t *path) {
    for (int i = 0; i < SERVERS; i++)
        if (Q.srv[i] && Q.srv[i]->l && Q.srv[i]->ready && edlsp_inside(path, Q.srv[i]->root)) edlsp_file_changed(Q.srv[i]->l, path);
}

bool coder_lsp_can_format(uint32_t uid) {
    Ld *d = ld_of(uid);
    return d && d->srv && d->srv->ready && (edlsp_can(d->srv->l) & EDLSP_CAN_FORMAT);
}
bool coder_lsp_format(uint32_t uid, uint32_t limit, void (*done)(uint32_t uid, bool ok)) {
    CoderDoc c;
    if (Q.format_done) {                /* first: it saves, and can close, its document */
        void (*f)(uint32_t, bool) = Q.format_done;
        uint32_t old = Q.format.uid;
        Q.format_done = NULL;
        if (Q.format.id && Q.format.srv && Q.format.srv->l) edlsp_cancel(Q.format.srv->l, Q.format.id);
        memset(&Q.format, 0, sizeof Q.format);
        f(old, false);
    }
    Ld *d = ready_doc(uid, &c, EDLSP_CAN_FORMAT, "Format", !done);
    if (!d || c.read_only) return false;
    if (!send_ask(&Q.format, d, &c, EDLSP_ASK_FORMAT, bare_doc_caret(c.doc), NULL, limit)) return false;
    Q.format_done = done;
    return true;
}

/* ---- completion -------------------------------------------------------------------------------------------------- */

void coder_lsp_complete_stop(void) {
    if (Q.comp.id && Q.comp.srv && Q.comp.srv->l) edlsp_cancel(Q.comp.srv->l, Q.comp.id);
    memset(&Q.comp, 0, sizeof Q.comp);
    edlsp_items_free(Q.items, Q.nitems);
    Q.items = NULL;
    Q.nitems = 0;
    Q.incomplete = false;
}
void coder_lsp_complete_ask(uint32_t uid, BareTextPos at, int start) {
    CoderDoc c;
    Ld *d = ready_doc(uid, &c, EDLSP_CAN_COMPLETE, "", false);
    if (!d) return;
    int n;
    const char *s = bare_doc_line(c.doc, at.line, &n);
    char tr[2] = { at.col == start && at.col > 0 && edlsp_trigger(d->srv->l, s[at.col - 1]) ? s[at.col - 1] : 0, 0 };
    send_ask(&Q.comp, d, &c, EDLSP_ASK_COMPLETE, at, tr, 5000);
    Q.comp_start = start;
}
bool coder_lsp_complete_again(uint32_t uid) { return Q.incomplete && Q.comp.uid == uid && !Q.comp.id; }
bool coder_lsp_on(uint32_t uid) {
    Ld *d = ld_of(uid);
    return d && d->srv && d->srv->ready && (edlsp_can(d->srv->l) & EDLSP_CAN_COMPLETE);
}
bool coder_lsp_trigger(uint32_t uid, char ch) {
    Ld *d = ld_of(uid);
    return d && d->srv && d->srv->ready && edlsp_trigger(d->srv->l, ch);
}
int coder_lsp_complete_items(uint32_t uid, CoderCompletion *out, int i) {
    if (Q.comp.uid != uid) return 0;
    if (!out) return Q.nitems;
    if (i < 0 || i >= Q.nitems) return 0;
    const EdLspItem *t = &Q.items[i];
    int order = Q.nitems > 1 ? 40 - i * 40 / (Q.nitems - 1) : 40;
    *out = (CoderCompletion){ t->label, t->filter, t->detail, t->insert, order };
    return 1;
}
bool coder_lsp_complete_apply(uint32_t uid, int i, BareTextPos start, BareTextPos caret) {
    CoderDoc d;
    if (Q.comp.uid != uid || i < 0 || i >= Q.nitems || !coder_doc(uid, &d) || !d.doc) return false;
    const EdLspItem *t = &Q.items[i];
    bool utf8 = utf8_of(Q.comp.srv);
    if (t->ranged && t->at.line == start.line) {
        BareTextPos s = to_doc(d.doc, t->at.line, t->at.col, utf8);
        if (s.col <= caret.col) start = s;
    }
    const char *text = t->insert ? t->insert : t->label;
    BareTextEdit *v = calloc((size_t)t->more_count + 1, sizeof *v), *more = doc_edits(d.doc, t->more, t->more_count, utf8);
    if (!v || !more) { free(v); free(more); return false; }
    int n = 0, line = start.line, col = start.col;
    bool put = false;
    for (int k = 0; k <= t->more_count; k++) {
        const BareTextEdit *e = k < t->more_count ? &more[k] : NULL;
        if (!put && (!e || e->start.line > start.line || (e->start.line == start.line && e->start.col >= start.col))) {
            v[n++] = (BareTextEdit){ start, caret, text, -1 };
            put = true;
        }
        if (!e) break;
        if (e->start.line == start.line || e->end.line == start.line) {
            if (e->end.line > start.line || (e->end.line == start.line && e->end.col > start.col)) continue;   /* it is not safe with the new text */
        }
        v[n++] = *e;
        if (!put) {                     /* above: the caret moves with the lines */
            for (const char *p = e->text; *p; p++) line += *p == '\n';
            line -= e->end.line - e->start.line;
            if (e->end.line == start.line && !strchr(e->text, '\n') && e->start.line == e->end.line) col += (int)strlen(e->text) - (e->end.col - e->start.col);
        }
    }
    bool ok = bare_doc_apply(d.doc, v, n);
    if (ok) {
        for (const char *p = text; *p; p++) {
            if (*p == '\n') { line++; col = 0; }
            else col++;
        }
        bare_doc_select(d.doc, (BareTextPos){ line, col }, (BareTextPos){ line, col });
    }
    free(v);
    free(more);
    return ok;
}

/* ---- the answers ------------------------------------------------------------------------------------------------- */

static bool still(const Ask *a, CoderDoc *c) { return coder_doc(a->uid, c) && c->doc && c->changes == a->changes; }

static void take_places(const EdLspEvent *e) {
    Ask a = Q.place;
    memset(&Q.place, 0, sizeof Q.place);
    if (e->failed) { app_toast("%s gave no answer: %s.", a.srv->def->name, e->error); return; }
    EdLspPlace *v;
    int n = edlsp_places(e->result, &v, 2000);
    bool utf8 = utf8_of(a.srv);
    if (!n) app_toast(Q.place_refs ? "No references found." : "No definition found.");
    else if (n == 1 && !Q.place_refs) {
        coder_mark_place();
        coder_go_path(v[0].path, v[0].at.line, v[0].at.col, v[0].at.end_line == v[0].at.line ? v[0].at.end_col - v[0].at.col : 0, !utf8);
    } else {
        coder_places_show(Q.place_refs ? "References" : "Definitions", v, n, utf8);
        return;                         /* the list has the places now */
    }
    edlsp_places_free(v, n);
}

static void take_rename(const EdLspEvent *e) {
    Ask a = Q.rename;
    memset(&Q.rename, 0, sizeof Q.rename);
    CoderDoc c;
    if (e->failed) { coder_rename_failed(e->error); return; }
    if (!still(&a, &c)) { coder_rename_failed("the text changed"); return; }
    EdLspFile *v;
    int n = edlsp_files(e->result, &v);
    if (n < 0) coder_rename_failed("it also moves, makes or deletes files, or its changes overlap");
    else if (!n) coder_rename_failed("there is nothing to change here");
    else coder_rename_review(Q.new_name, v, n, utf8_of(a.srv));
}

static void take_format(const EdLspEvent *e) {
    Ask a = Q.format;
    void (*done)(uint32_t, bool) = Q.format_done;
    memset(&Q.format, 0, sizeof Q.format);
    Q.format_done = NULL;
    CoderDoc c;
    EdLspEdit *v = NULL;
    bool ok = !e->failed && still(&a, &c);
    int n = ok ? edlsp_edits(e->result, &v) : 0;
    if (n < 0) { n = 0; ok = false; }
    if (ok && n) coder_apply_edits(a.uid, v, n, utf8_of(a.srv));
    edlsp_edits_free(v, n);
    if (done) done(a.uid, ok);
    else if (e->failed) app_toast("%s couldn't format the document: %s.", a.srv->def->name, e->error);
    else if (!ok) app_toast("The document changed while %s formatted it. Try again.", a.srv->def->name);
    else if (!n) app_toast("The format is right already.");
}

static void take_event(Srv *s, EdLspEvent *e) {
    switch (e->kind) {
    case EDLSP_EV_READY:
        s->ready = true;
        s->since = bare_time();
        break;
    case EDLSP_EV_DIAGNOSTICS: take_notes(s, e->result); break;
    case EDLSP_EV_STOPPED: {
        char last[300];
        if (s->since > 0 && bare_time() - s->since > 300) s->tries = 0;
        static const double pause[] = { 1, 5, 25 };
        edlsp_last_words(s->l, last, sizeof last);
        snprintf(s->why, sizeof s->why, "%s", e->error[0] ? e->error : last);
        s->failed = s->tries >= countof(pause);
        if (!s->failed) s->retry = bare_time() + pause[s->tries++];
        s->since = 0;
        srv_stop(s);
        break;
    }
    case EDLSP_EV_ANSWER:
        if (e->id == Q.comp.id && Q.comp.srv == s) {
            uint32_t uid = Q.comp.uid;
            Q.comp.id = 0;
            if (e->failed) break;
            edlsp_items_free(Q.items, Q.nitems);
            Q.nitems = edlsp_items(e->result, &Q.items, ITEMS_MAX, &Q.incomplete);
            coder_complete_refresh(uid);
        } else if (e->id == Q.hover.id && Q.hover.srv == s) {
            char text[3000] = "";
            CoderDoc c;
            if (!e->failed && still(&Q.hover, &c)) edlsp_hover(e->result, text, sizeof text);
            coder_hover_text(Q.hover.uid, Q.hover.at, text);
            memset(&Q.hover, 0, sizeof Q.hover);
        } else if (e->id == Q.place.id && Q.place.srv == s) take_places(e);
        else if (e->id == Q.rename.id && Q.rename.srv == s) take_rename(e);
        else if (e->id == Q.format.id && Q.format.srv == s) take_format(e);
        break;
    }
}

/* ---- each frame -------------------------------------------------------------------------------------------------- */

void coder_lsp_frame(void) {
    probes_take();
    double now = bare_time();
    /* documents that went, or that have a different file now */
    for (int i = 0; i < Q.count; i++) {
        CoderDoc c;
        char id[32];
        const EdLspServer *def;
        if (coder_doc(Q.docs[i].uid, &c) && wants(&c, id, &def) && def == Q.docs[i].def && !wcscmp(c.path, Q.docs[i].path)) continue;
        ld_leave(&Q.docs[i]);
        Q.docs[i--] = Q.docs[--Q.count];
    }
    for (int i = 0; i < coder_count(); i++) {
        CoderDoc c;
        char id[32];
        const EdLspServer *def;
        if (!coder_at(i, &c) || !wants(&c, id, &def) || ld_of(c.uid)) continue;
        if (Q.count == Q.cap) {
            int cap = Q.cap ? Q.cap * 2 : 8;
            Ld *p = realloc(Q.docs, sizeof *p * (size_t)cap);
            if (!p) break;
            Q.docs = p;
            Q.cap = cap;
        }
        Ld *d = &Q.docs[Q.count];
        memset(d, 0, sizeof *d);
        if (!(d->path = w_dup(c.path))) break;
        Q.count++;
        d->uid = c.uid;
        d->def = def;
        d->seen = c.changes;
        snprintf(d->id, sizeof d->id, "%s", id);
        probe_start(d);
    }
    for (int i = 0; i < Q.count; i++) {
        Ld *d = &Q.docs[i];
        CoderDoc c;
        Srv *srv = d->known && d->found && coder_trusted(d->root) ? srv_for(d) : NULL;
        if (srv != d->srv) { d->open = false; notes_free(d); }       /* a new server has no document yet */
        d->srv = srv;
        if (!d->srv || !coder_doc(d->uid, &c)) continue;
        d->srv->idle = -1;
        if (d->seen != c.changes) { d->seen = c.changes; d->changed_at = now; }
        if (!d->srv->ready) continue;
        if (!d->open) sync_now(d, &c);
        else if (d->sent != c.changes) {
            double left = d->changed_at + SEND_AFTER - now;
            if (left <= 0) sync_now(d, &c);
            else bare_wake_in((float)left);
        }
    }
    for (int i = 0; i < SERVERS; i++) {
        Srv *s = Q.srv[i];
        if (!s) continue;
        bool used = s->idle < 0;
        if (used) s->idle = 0;
        else if (s->idle == 0) s->idle = now;
        if (!used && (now - s->idle > IDLE_STOP || !coder_trusted(s->root))) {
            srv_stop(s);
            free(s);
            Q.srv[i] = NULL;
            continue;
        }
        if (!used) bare_wake_in((float)(IDLE_STOP - (now - s->idle)) + 0.1f);
        if (!s->l && used && !s->failed) {
            if (s->retry > now) bare_wake_in((float)(s->retry - now));
            else {
                s->l = edlsp_start(&s->cmd, s->root, wake, NULL);
                if (!s->l) { s->failed = true; snprintf(s->why, sizeof s->why, "there isn't enough memory"); }
            }
        }
        uint64_t from = plat_ticks_ms();
        for (EdLspEvent *e; s->l && (e = edlsp_take(s->l)) != NULL;) {
            take_event(s, e);
            edlsp_event_free(e);
            if (plat_ticks_ms() - from > 8) { bare_wake(); break; }     /* the rest comes in the next frame */
        }
        if (s->l && (!s->ready || Q.comp.id || Q.hover.id || Q.place.id || Q.rename.id || Q.format.id)) bare_wake_in(0.25f);   /* the time limits */
    }
}

void coder_lsp_saved(uint32_t uid) {
    CoderDoc c;
    Ld *d = ld_of(uid);
    if (!d || !d->srv || !d->srv->ready || !coder_doc(uid, &c)) return;
    sync_now(d, &c);
    if (d->open) edlsp_saved(d->srv->l, d->path);
}

void coder_lsp_state(uint32_t uid, CoderServer *o) {
    Ld *d = ld_of(uid);
    memset(o, 0, sizeof *o);
    if (!d || !d->known) return;
    o->name = d->def->name;
    o->root = d->root;
    o->errors = d->errors;
    o->warnings = d->warnings;
    if (!d->found) o->state = CODER_SERVER_MISSING;
    else if (!coder_trusted(d->root)) o->state = CODER_SERVER_ASK;
    else if (d->srv && d->srv->failed) { o->state = CODER_SERVER_FAILED; o->why = d->srv->why; }
    else if (d->srv && d->srv->ready) { o->state = CODER_SERVER_READY; o->busy = edlsp_busy(d->srv->l); }
    else o->state = CODER_SERVER_STARTING;
}

void coder_lsp_restart(uint32_t uid) {
    Ld *d = ld_of(uid);
    if (!d || !d->srv) return;
    if (d->srv->l) srv_stop(d->srv);
    d->srv->failed = false;
    d->srv->tries = 0;
    d->srv->retry = 0;
    bare_wake();
}

void coder_lsp_quit(void) {
    coder_lsp_complete_stop();
    Q.format_done = NULL;
    for (int i = 0; i < SERVERS; i++) if (Q.srv[i]) { srv_stop(Q.srv[i]); free(Q.srv[i]); Q.srv[i] = NULL; }
    for (int i = 0; i < Q.count; i++) { notes_free(&Q.docs[i]); free(Q.docs[i].path); }
    free(Q.docs);
    Q.docs = NULL;
    Q.count = Q.cap = 0;
    free(Q.trust);
    Q.trust = NULL;
}
