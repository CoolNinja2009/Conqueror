/* ui_coder_format.c: what the editor does with a text before a save (format, spaces at line ends, the last new line),
 * and the .editorconfig files. All changes go through the document as one step of Undo. The save itself stays in
 * ui_coder.c. A document without changes gets none here. */
#include "ui_coder.h"
#include "db.h"
#include "ed/edconfig.h"
#include "plat/plat_sync.h"

#include <stdlib.h>
#include <string.h>

typedef struct Job { wchar_t *path; EdConfig c; PlatAtomic done, cancel, refs; } Job;
typedef struct Cd { uint32_t uid; Job *job; bool have; EdConfig c; } Cd;
static Cd *v;
static int count;
static bool on_format, on_trim, on_newline;
static struct { uint32_t uid; bool force; int then; } wait;    /* the save that waits for a format */

static void job_drop(Job *j) {
    if (!j || plat_atomic_dec(&j->refs) > 0) return;
    free(j->path);
    free(j);
}
static unsigned job_main(void *arg) {
    Job *j = arg;
    edconfig_read(j->path, &j->c, &j->cancel);
    plat_atomic_set(&j->done, 1);
    job_drop(j);
    bare_wake();
    return 0;
}

static Cd *find(uint32_t uid) {
    for (int i = 0; i < count; i++) if (v[i].uid == uid) return &v[i];
    return NULL;
}
static void job_stop(Cd *c) {
    if (!c->job) return;
    plat_atomic_set(&c->job->cancel, 1);
    job_drop(c->job);
    c->job = NULL;
}

void coder_config_read(uint32_t uid) {
    CoderDoc d;
    if (!coder_doc(uid, &d) || !d.path[0] || d.compare || d.copy) return;
    Cd *c = find(uid);
    if (!c) {
        Cd *p = realloc(v, sizeof *v * (size_t)(count + 1));
        if (!p) return;
        v = p;
        c = &v[count++];
        *c = (Cd){ .uid = uid };
    }
    job_stop(c);
    Job *j = calloc(1, sizeof *j);
    if (!j) return;
    j->path = w_dup(d.path);
    j->refs = 2;
    if (j->path && plat_thread_detach(job_main, j)) c->job = j;
    else { j->refs = 1; job_drop(j); }
}

void coder_format_frame(void) {
    for (int i = 0; i < count; i++) {
        CoderDoc d;
        if (!coder_doc(v[i].uid, &d)) {
            job_stop(&v[i]);
            v[i--] = v[--count];
            continue;
        }
        if (!v[i].job || !plat_atomic_get(&v[i].job->done) || !d.doc) continue;
        v[i].c = v[i].job->c;
        v[i].have = true;
        job_stop(&v[i]);
        coder_set_indent(v[i].uid, edconfig_indent(&v[i].c, d.indent));
    }
}

/* ---- before a save ----------------------------------------------------------------------------------------------- */

/* The spaces at the end of a line in a string are a part of the string. */
static bool in_string(const CoderDoc *d, int line, int n) {
    EdSpan s[256];
    int k = d->syn ? edsyntax_spans(d->syn, &d->text, line, s, 256) : 0;
    for (int i = 0; i < k; i++) if (s[i].start < n && s[i].end >= n && (s[i].tok == ED_TOK_STRING || s[i].tok == ED_TOK_RAW)) return true;
    return false;
}

void coder_tidy(uint32_t uid) {
    CoderDoc d;
    if (!coder_doc(uid, &d) || !d.doc || d.read_only) return;
    const Cd *c = find(uid);
    bool markdown = d.lang && !strcmp(edlang_name(d.lang), "Markdown");    /* two spaces are a line break there */
    bool trim = c && c->have && c->c.trim >= 0 ? c->c.trim == 1 : on_trim && !markdown;
    bool newline = c && c->have && c->c.final_newline >= 0 ? c->c.final_newline == 1 : on_newline;
    if (d.lang && !edsyntax_known(d.syn)) trim = false;    /* no one knows yet which spaces are in a string */
    int lines = bare_doc_lines(d.doc), n = 0, cap = 0, len;
    BareTextEdit *e = NULL;
    for (int i = trim ? 0 : lines - 1; i < lines && (trim || newline); i++) {
        const char *s = bare_doc_line(d.doc, i, &len);
        int k = len;
        while (trim && k && (s[k - 1] == ' ' || s[k - 1] == '\t')) k--;
        bool cut = k < len && !in_string(&d, i, len), add = newline && i == lines - 1 && (cut ? k : len) > 0;
        if (!cut && !add) continue;
        if (n == cap) {
            cap = cap ? cap * 2 : 64;
            BareTextEdit *p = realloc(e, sizeof *e * (size_t)cap);
            if (!p) break;
            e = p;
        }
        e[n++] = (BareTextEdit){ { i, cut ? k : len }, { i, len }, add ? "\n" : "", add ? 1 : 0 };
    }
    BareTextPos at = bare_doc_caret(d.doc);
    int sel;
    bare_doc_selected(d.doc, &sel);
    if (n && bare_doc_apply(d.doc, e, n) && !sel && bare_doc_selections(d.doc) == 1) {     /* the caret stays in its line */
        bare_doc_line(d.doc, at.line, &len);
        if (at.col > len) at.col = len;
        bare_doc_select(d.doc, at, at);
    }
    free(e);
}

static void formatted(uint32_t uid, bool ok) {
    if (wait.uid != uid) return;
    bool force = wait.force;
    int then = wait.then;
    CoderDoc d;
    wait.uid = 0;
    if (!coder_doc(uid, &d)) return;
    if (!ok) app_toast("Saved \"%s\" without the format because the language server didn't answer in time.", d.name);
    coder_save_after_format(uid, force, then);
}

bool coder_format_first(uint32_t uid, bool force, int then) {
    if (wait.uid == uid) {              /* it waits already */
        wait.force |= force;
        if (then) wait.then = then;
        return true;
    }
    if (!on_format || !coder_lsp_can_format(uid)) return false;
    if (wait.uid) return false;                                 /* another document waits: this one is saved now */
    wait.uid = uid;
    wait.force = force;
    wait.then = then;
    if (coder_lsp_format(uid, 2000, formatted)) return true;
    wait.uid = 0;
    return false;
}

bool coder_format_toggle(int what) {
    bool *b = what == 0 ? &on_format : what == 1 ? &on_trim : &on_newline;
    *b = !*b;
    db_set_bool(what == 0 ? "coder.format" : what == 1 ? "coder.trim" : "coder.newline", *b);
    return *b;
}

void coder_format_init(void) {
    on_format = db_get_bool("coder.format", false);
    on_trim = db_get_bool("coder.trim", false);
    on_newline = db_get_bool("coder.newline", false);
}
void coder_format_quit(void) {
    for (int i = 0; i < count; i++) job_stop(&v[i]);
    free(v);
    v = NULL;
    count = 0;
    wait.uid = 0;
}
