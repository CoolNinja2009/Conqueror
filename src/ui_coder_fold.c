/* ui_coder_fold.c: what belongs to the lines of a document in the editor: the ranges that fold, the lines of the function
 * that stay at the top, and the bookmarks. The ranges come from edsyntax.c. */
#include "ui_coder.h"
#include "ui_commands.h"
#include "db.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DOCS 64
#define INDENT_LINES 100000             /* no folds by indent in a longer text */
#define PINS_MAX 1000
#define FILES_MAX 200                   /* files with saved bookmarks */

typedef struct Fd {
    uint32_t uid;
    uint64_t version;                   /* of the tree or of the text that the folds are from */
    bool made;
    EdFoldScan *scan;
    EdFold *v;
    BareFold *b;                        /* the same for Bare */
    int n;
    int *pins, npins;
    bool pins_read;
} Fd;
static Fd *docs[DOCS];
static bool sticky_on;

static Fd *fd_find(uint32_t uid) {
    for (int i = 0; i < DOCS; i++) if (docs[i] && docs[i]->uid == uid) return docs[i];
    return NULL;
}
static void fd_free(int i) {
    if (!docs[i]) return;
    edsyntax_folds_free(docs[i]->scan);
    free(docs[i]->v);
    free(docs[i]->b);
    free(docs[i]->pins);
    free(docs[i]);
    docs[i] = NULL;
}
static Fd *fd_get(uint32_t uid) {
    Fd *f = fd_find(uid);
    if (f) return f;
    for (int i = 0; i < DOCS; i++) {
        CoderDoc d;
        if (docs[i] && !coder_doc(docs[i]->uid, &d)) fd_free(i);
        if (docs[i]) continue;
        docs[i] = calloc(1, sizeof **docs);
        if (docs[i]) docs[i]->uid = uid;
        return docs[i];
    }
    return NULL;
}

/* ---- folds ------------------------------------------------------------------------------------------------------- */

static void folds_set(Fd *f, const EdFold *v, int n) {
    EdFold *nv = malloc(sizeof *nv * (size_t)(n + 1));
    BareFold *nb = malloc(sizeof *nb * (size_t)(n + 1));
    if (!nv || !nb) { free(nv); free(nb); return; }
    if (n) memcpy(nv, v, sizeof *nv * (size_t)n);
    for (int i = 0; i < n; i++) nb[i] = (BareFold){ v[i].line, v[i].count };
    free(f->v);
    free(f->b);
    f->v = nv;
    f->b = nb;
    f->n = n;
}

static void folds_work(Fd *f, const CoderDoc *d) {
    if (d->syn && !edsyntax_too_large(d->syn)) {
        uint64_t ver = edsyntax_version(d->syn);
        if (!f->scan && (!f->made || f->version != ver)) {
            f->scan = edsyntax_folds_new(d->syn);   /* NULL: the parse did not end yet */
            f->version = ver;
        }
        if (!f->scan) return;
        int r = edsyntax_folds_step(f->scan, d->syn, &d->text, 2.0);
        if (r > 0) { bare_wake(); return; }
        if (r == 0) {
            int n;
            const EdFold *v = edsyntax_folds(f->scan, &n);
            folds_set(f, v, n);
            f->made = true;
        } else bare_wake();
        edsyntax_folds_free(f->scan);
        f->scan = NULL;
        if (r < 0) f->made = false;
    } else if (!f->made || f->version != d->changes) {
        int lines = bare_doc_lines(d->doc), n = 0;
        EdFold *v = lines <= INDENT_LINES && !d->compare ? malloc(sizeof *v * (size_t)(lines + 1)) : NULL;
        if (v) n = edsyntax_indent_folds(&d->text, d->indent.width, v, lines);
        folds_set(f, v, n);
        free(v);
        f->made = true;
        f->version = d->changes;
    }
}

const BareFold *coder_folds(uint32_t uid, int *n) {
    CoderDoc d;
    Fd *f = coder_doc(uid, &d) && d.doc ? fd_get(uid) : NULL;
    *n = 0;
    if (!f) return NULL;
    folds_work(f, &d);
    *n = f->n;
    return f->b;
}

int coder_sticky(void *user, const BareDoc *doc, int line, int *out, int cap) {
    Fd *f = fd_find(*(const uint32_t *)user);
    int k = 0;
    (void)doc;
    if (!f || !sticky_on) return 0;
    for (int i = 0; i < f->n && f->v[i].line <= line && k < cap; i++) {
        int head = f->v[i].head;
        if (head >= 0 && head < line && line <= f->v[i].line + f->v[i].count && (!k || out[k - 1] < head)) out[k++] = head;
    }
    return k;
}
bool coder_sticky_on(void) { return sticky_on; }
void coder_sticky_toggle(void) {
    sticky_on = !sticky_on;
    db_set_bool("coder.sticky", sticky_on);
}

/* The change moves what is below it. Until the next parse, the folds are nearly right. */
void coder_fold_edited(uint32_t uid, const BareDocChange *c) {
    Fd *f = fd_find(uid);
    int by = c->new_end.line - c->old_end.line;
    if (!f || c->reset || !by) return;
    for (int i = 0; i < f->n; i++) {
        if (f->v[i].line > c->start.line) {
            f->v[i].line += by;
            if (f->v[i].line < c->start.line) f->v[i].line = c->start.line;
            if (f->v[i].head > c->start.line) f->v[i].head += by;
        } else if (f->v[i].line + f->v[i].count > c->start.line) {
            f->v[i].count += by;
            if (f->v[i].count < 1) f->v[i].count = 1;
        }
        f->b[i] = (BareFold){ f->v[i].line, f->v[i].count };
    }
    int k = 0;
    for (int i = 0; i < f->npins; i++) {
        int p = f->pins[i];
        if (p > c->old_end.line || (p == c->old_end.line && c->old_end.col == 0)) p += by;
        else if (p > c->start.line) p = c->start.line;
        if (!k || f->pins[k - 1] < p) f->pins[k++] = p;
    }
    f->npins = k;
}

void coder_fold_here(uint32_t uid, bool open) {
    CoderDoc d;
    int n;
    if (!coder_doc(uid, &d) || !d.doc) return;
    coder_folds(uid, &n);
    Fd *f = fd_find(uid);
    int line = bare_doc_caret(d.doc).line, best = -1;
    if (open) {
        if (bare_doc_folded(d.doc, line)) bare_doc_fold(d.doc, line, 0);
        else app_toast("Nothing is folded in this line.");
        return;
    }
    for (int i = 0; f && i < f->n && f->v[i].line <= line; i++)
        if (line <= f->v[i].line + f->v[i].count + 1 && !bare_doc_folded(d.doc, f->v[i].line) &&
            (line <= f->v[i].line + f->v[i].count || best < 0)) best = i;     /* the last one is the inner one */
    if (best < 0) app_toast("There is nothing to fold here.");
    else bare_doc_fold(d.doc, f->v[best].line, f->v[best].count);
}

void coder_fold_all(uint32_t uid, bool open) {
    CoderDoc d;
    int n;
    if (!coder_doc(uid, &d) || !d.doc) return;
    if (open) { bare_doc_unfold_all(d.doc); return; }
    const BareFold *b = coder_folds(uid, &n);
    for (int i = 0; i < n; i++) bare_doc_fold(d.doc, b[i].line, b[i].count);
}

/* ---- bookmarks --------------------------------------------------------------------------------------------------- */

/* The setting "coder.bookmarks": a line for each file, the newest first: the path, a tab, and the lines from 0. */
static char *saved_all(void) {
    enum { CAP = 256 * 1024 };
    char *s = malloc(CAP);
    if (s && !db_get_text("coder.bookmarks", s, CAP)) s[0] = 0;
    return s;
}

static void pins_read(Fd *f, const CoderDoc *d) {
    if (f->pins_read) return;
    f->pins_read = true;
    char path[ADDR_MAX * 3];
    char *all = d->path[0] ? saved_all() : NULL;
    if (!all) return;
    u8_from_w(path, sizeof path, d->path, -1);
    size_t n = strlen(path);
    for (char *p = all; p && *p; p = strchr(p, '\n') ? strchr(p, '\n') + 1 : NULL) {
        if (strncmp(p, path, n) != 0 || p[n] != '\t') continue;
        f->pins = malloc(sizeof *f->pins * PINS_MAX);
        for (p += n; f->pins && (*p == '\t' || *p == ',') && f->npins < PINS_MAX;) {
            int line = (int)strtol(p + 1, &p, 10);
            if (line >= 0 && line < bare_doc_lines(d->doc) && (!f->npins || line > f->pins[f->npins - 1])) f->pins[f->npins++] = line;
        }
        break;
    }
    free(all);
}

static void pins_save(Fd *f, const CoderDoc *d) {
    if (!d->path[0] || d->copy) return;
    char path[ADDR_MAX * 3];
    char *all = saved_all();
    u8_from_w(path, sizeof path, d->path, -1);
    size_t n = strlen(path), cap = (all ? strlen(all) : 0) + n + (size_t)f->npins * 12 + 8, k = 0;
    char *out = malloc(cap);
    if (all && out) {
        out[0] = 0;
        if (f->npins) {
            k = (size_t)snprintf(out, cap, "%s", path);
            for (int i = 0; i < f->npins; i++) k += (size_t)snprintf(out + k, cap - k, "%c%d", i ? ',' : '\t', f->pins[i]);
            k += (size_t)snprintf(out + k, cap - k, "\n");
        }
        int files = 1;
        for (char *p = all, *e; *p && files < FILES_MAX; p = e + 1, files++) {
            e = strchr(p, '\n');
            if (!e) break;
            if (!strncmp(p, path, n) && p[n] == '\t') continue;
            memcpy(out + k, p, (size_t)(e + 1 - p));
            k += (size_t)(e + 1 - p);
            out[k] = 0;
        }
        db_set_text("coder.bookmarks", out);
    }
    free(all);
    free(out);
}

const int *coder_pins(uint32_t uid, int *n) {
    CoderDoc d;
    Fd *f = coder_doc(uid, &d) && d.doc ? fd_get(uid) : NULL;
    *n = 0;
    if (!f) return NULL;
    pins_read(f, &d);
    while (f->npins && f->pins[f->npins - 1] >= bare_doc_lines(d.doc)) f->npins--;
    *n = f->npins;
    return f->pins;
}

void coder_pin_toggle(uint32_t uid) {
    CoderDoc d;
    int n, i = 0;
    coder_pins(uid, &n);
    Fd *f = fd_find(uid);
    if (!f || !coder_doc(uid, &d) || !d.doc) return;
    if (!f->pins && !(f->pins = malloc(sizeof *f->pins * PINS_MAX))) return;
    int line = bare_doc_caret(d.doc).line;
    while (i < f->npins && f->pins[i] < line) i++;
    bool on = i == f->npins || f->pins[i] != line;
    if (on && f->npins == PINS_MAX) { app_toast("This document has %d bookmarks. Remove one first.", PINS_MAX); return; }
    if (on) {
        memmove(f->pins + i + 1, f->pins + i, sizeof *f->pins * (size_t)(f->npins - i));
        f->pins[i] = line;
        f->npins++;
    } else {
        memmove(f->pins + i, f->pins + i + 1, sizeof *f->pins * (size_t)(f->npins - i - 1));
        f->npins--;
    }
    pins_save(f, &d);
    char said[60];
    snprintf(said, sizeof said, on ? "Bookmark in line %d." : "No bookmark in line %d.", line + 1);
    bare_announce(said, false);
}

/* After a save, the lines on the disk are the lines of the bookmarks. */
void coder_fold_saved(uint32_t uid) {
    CoderDoc d;
    Fd *f = fd_find(uid);
    if (f && f->pins_read && (f->npins || f->pins) && coder_doc(uid, &d) && d.doc) pins_save(f, &d);
}

bool coder_pin_go(uint32_t uid, int dir) {
    CoderDoc d;
    int n, to = -1;
    const int *v = coder_pins(uid, &n);
    if (!coder_doc(uid, &d) || !d.doc) return false;
    if (!n) { app_toast("\"%s\" has no bookmarks.", d.name); return false; }
    int line = bare_doc_caret(d.doc).line;
    for (int i = 0; i < n; i++) {
        if (dir > 0 && v[i] > line) { to = i; break; }
        if (dir < 0 && v[i] < line) to = i;
    }
    if (to < 0) to = dir > 0 ? 0 : n - 1;
    coder_go(uid, v[to], 0, 0);
    return true;
}

/* All bookmarks of all files, in the list below the text. */
void coder_pins_show(void) {
    enum { MOST = 2000 };
    for (int i = 0; i < coder_count(); i++) {
        CoderDoc d;
        int n;
        if (coder_at(i, &d) && d.doc) coder_pins(d.uid, &n);
    }
    char *all = saved_all();
    EdLspPlace *v = calloc(MOST, sizeof *v);
    int k = 0;
    for (char *p = all, *e; v && p && *p && k < MOST; p = e + 1) {
        e = strchr(p, '\n');
        char *tab = strchr(p, '\t');
        if (!e) break;
        if (!tab || tab > e) continue;
        *tab = 0;
        wchar_t path[ADDR_MAX];
        CoderDoc d;
        w_from_u8(path, ADDR_MAX, p, -1);
        if (coder_find(path, &d) && d.doc) {        /* the lines of an open document can be different now */
            int n;
            const int *q = coder_pins(d.uid, &n);
            for (int i = 0; i < n && k < MOST; i++) v[k++] = (EdLspPlace){ w_dup(path), { q[i], 0, q[i], 0 } };
        } else {
            for (p = tab; (p == tab || *p == ',') && k < MOST;) {
                int line = (int)strtol(p + 1, &p, 10);
                v[k++] = (EdLspPlace){ w_dup(path), { line, 0, line, 0 } };
            }
        }
    }
    free(all);
    if (k) coder_places_show("Bookmarks", v, k, false);
    else { free(v); app_toast("There are no bookmarks. Ctrl+F2 adds one."); }
}

void coder_fold_init(void) { sticky_on = db_get_bool("coder.sticky", true); }
void coder_fold_quit(void) { for (int i = 0; i < DOCS; i++) fd_free(i); }
