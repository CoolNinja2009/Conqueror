/* ui_coder_blame.c: who changed the line of the caret last (git blame), as a quiet text after the line, and Run file in
 * the terminal pane. Git runs on its own worker (git_query), for one line at a time. */
#include "ui_coder.h"
#include "ui_commands.h"
#include "ui_term.h"
#include "db.h"
#include "git.h"
#include "gitlog.h"
#include "plat/plat_sync.h"
#include "plat/plat_time.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define DELAY 0.35                      /* seconds that the caret stays in the line */
#define KEEP 64

static struct {
    bool on;                            /* coder.blame */
    uint32_t uid;
    int line;                           /* of the text; -1: nothing */
    uint32_t changes;
    double since;
    uint64_t ticket;
    char want[80];                      /* the commit and the line of the question that runs */
    char text[300];                     /* what stands after the line ("" none) */
    struct { char key[80]; uint32_t uid; char text[300]; } old[KEEP];
    int next;
    BareLineNote *notes;                /* the notes of the server and this one */
    int cap;
} B = { .line = -1 };

bool coder_blame_on(void) { return B.on; }
void coder_blame_toggle(void) {
    B.on = !B.on;
    B.line = -1;
    db_set_bool("coder.blame", B.on);
}

static void field(const char *data, const char *name, char *out, size_t cap) {
    size_t n = strlen(name);
    out[0] = 0;
    for (const char *p = data; p && *p && *p != '\t'; p = strchr(p, '\n') ? strchr(p, '\n') + 1 : NULL) {
        if (strncmp(p, name, n) != 0) continue;
        size_t k = strcspn(p + n, "\r\n");
        if (k >= cap) { k = cap - 1; while (k && ((unsigned char)p[n + k] & 0xC0) == 0x80) k--; }
        memcpy(out, p + n, k);
        out[k] = 0;
        return;
    }
}

static void answer(const GitOutput *o) {
    char who[80], when[40], what[160], age[60];
    B.text[0] = 0;
    if (o->code || !o->data) return;
    field(o->data, "author ", who, sizeof who);
    field(o->data, "author-time ", when, sizeof when);
    field(o->data, "summary ", what, sizeof what);
    if (!who[0]) return;
    gl_age(age, sizeof age, (int64_t)time(NULL), strtoll(when, NULL, 10));
    snprintf(B.text, sizeof B.text, "%s, %s \xC2\xB7 %s", who, age, what);
}

/* marks: the changed lines against the commit oid, where the file is rel. settled: they are right now. */
void coder_blame_frame(uint32_t uid, const EdMark *m, int n, bool settled, const wchar_t *root, const char *oid, const char *rel) {
    CoderDoc d;
    if (!B.on || !coder_doc(uid, &d) || !d.doc) return;
    int line = bare_doc_caret(d.doc).line;
    if (B.ticket) {
        GitOutput o = { 0 };
        bool failed = false;
        if (git_query_take(B.ticket, &o, &failed)) {
            B.ticket = 0;
            if (!failed) answer(&o); else B.text[0] = 0;
            git_output_free(&o);
            snprintf(B.old[B.next].key, sizeof B.old[0].key, "%s", B.want);
            snprintf(B.old[B.next].text, sizeof B.old[0].text, "%s", B.text);
            B.old[B.next].uid = B.uid;
            B.next = (B.next + 1) % KEEP;
        }
    }
    if (B.uid != uid || B.line != line || B.changes != d.changes) {
        if (B.ticket) { git_query_forget(B.ticket); B.ticket = 0; }
        B.uid = uid;
        B.line = line;
        B.changes = d.changes;
        B.since = bare_time();
        B.want[0] = B.text[0] = 0;
    }
    if (B.want[0] || !oid || !oid[0]) return;
    double left = B.since + DELAY - bare_time();
    if (left > 0) { bare_wake_in((float)left); return; }
    if (!settled) { bare_wake_in(0.1f); return; }
    int len, base = edmarks_base_line(m, n, line);
    bare_doc_line(d.doc, line, &len);
    snprintf(B.want, sizeof B.want, "%.64s %d", oid, base);
    if (base < 0) { snprintf(B.text, sizeof B.text, "Not committed yet"); return; }
    if (!len) return;                   /* an empty line tells nothing */
    for (int i = 0; i < KEEP; i++)
        if (B.old[i].uid == uid && !strcmp(B.old[i].key, B.want)) { snprintf(B.text, sizeof B.text, "%s", B.old[i].text); return; }
    wchar_t range[40], woid[80], *wrel = malloc(sizeof(wchar_t) * ADDR_MAX);
    if (!wrel) return;
    swprintf(range, countof(range), L"%d,%d", base + 1, base + 1);
    w_from_u8(woid, countof(woid), oid, -1);
    w_from_u8(wrel, ADDR_MAX, rel, -1);
    /* no filter program of the repository runs, and nothing comes from the network */
    const wchar_t *args[] = { L"--no-lazy-fetch", L"blame", L"--no-textconv", L"--porcelain", L"-L", range, woid, L"--", wrel };
    B.ticket = git_query(root, args, countof(args), 64 * 1024);
    free(wrel);
}

const char *coder_blame_text(uint32_t uid) { return B.on && B.uid == uid ? B.text : ""; }

/* The notes for the text area: those of the language server, and the blame after the line of the caret. */
const BareLineNote *coder_notes(uint32_t uid, int *n) {
    const BareLineNote *v = coder_lsp_lines(uid, n);
    if (!B.on || B.uid != uid || !B.text[0] || B.line < 0) return v;
    for (int i = 0; i < *n; i++) if (v[i].line == B.line && v[i].text) return v;    /* a problem is more important */
    if (*n + 1 > B.cap) {
        BareLineNote *p = realloc(B.notes, sizeof *p * (size_t)(*n + 32));
        if (!p) return v;
        B.notes = p;
        B.cap = *n + 32;
    }
    int k = 0, i = 0;
    while (i < *n && v[i].line <= B.line) B.notes[k++] = v[i++];
    B.notes[k++] = (BareLineNote){ B.line, 0, 0, L.faint, B.text };
    while (i < *n) B.notes[k++] = v[i++];
    *n = k;
    return B.notes;
}

/* ---- Run file ---------------------------------------------------------------------------------------------------- */

typedef struct Runner { const char *ends; const char *progs[3]; const char *args; } Runner;
static const Runner runners[] = {
    { "|py|pyw|", { "python", "py", "python3" }, NULL }, { "|js|mjs|cjs|", { "node", "bun" }, NULL },
    { "|ts|mts|", { "tsx", "bun", "ts-node" }, NULL },   { "|lua|", { "lua", "luajit" }, NULL },
    { "|sh|bash|", { "bash" }, NULL },                   { "|ps1|", { "pwsh", "powershell" }, "-File" },
    { "|go|", { "go" }, "run" },                         { "|rb|", { "ruby" }, NULL },
    { "|pl|", { "perl" }, NULL },                        { "|php|", { "php" }, NULL },
    { "|r|", { "Rscript" }, NULL },
};

/* The search of the program is on a worker: PATH can have a network folder. */
static struct {
    PlatThread *thread;
    PlatAtomic done;
    const Runner *run;                  /* NULL: the file is a program itself */
    wchar_t folder[ADDR_MAX], prog[1024];
    char leaf[NAME_MAX_U8];
} R;

static unsigned find_main(void *arg) {
    (void)arg;
    R.prog[0] = 0;
    bool ok = false;
    for (int i = 0; i < 3 && R.run->progs[i] && !ok; i++) ok = edlsp_program(R.run->progs[i], R.folder, R.prog, countof(R.prog));
    if (!ok) R.prog[0] = 0;
    plat_atomic_set(&R.done, 1);
    bare_wake();
    return 0;
}

static void run_now(void) {
    char prog[3072], file[NAME_MAX_U8 + 4];
    const char *argv[4];
    int n = 0;
    snprintf(file, sizeof file, "./%s", R.leaf);        /* a name that starts with '-' is no option */
    if (R.run) {
        if (!R.prog[0]) { app_toast("%s isn't on this PC. Install it, then run the file again.", R.run->progs[0]); return; }
        u8_from_w(prog, sizeof prog, R.prog, -1);
        argv[n++] = prog;
        if (R.run->args) argv[n++] = R.run->args;
    } else {
#ifdef _WIN32
        snprintf(file, sizeof file, ".\\%s", R.leaf);
#endif
    }
    argv[n++] = file;
#ifdef _WIN32
    size_t pn = wcslen(R.prog);         /* cmd.exe reads the names for a batch file one more time */
    if ((!R.run || (pn > 4 && (!_wcsicmp(R.prog + pn - 4, L".cmd") || !_wcsicmp(R.prog + pn - 4, L".bat")))) && strpbrk(R.leaf, "&|<>^%!\"")) {
        app_toast("\"%s\" can't run because of a character in its name. Rename it first.", R.leaf);
        return;
    }
#endif
    ui_term_type(R.folder, argv, n);
}

bool coder_run_file(uint32_t uid) {
    CoderDoc d;
    if (!coder_doc(uid, &d) || !d.doc || !d.path[0] || R.thread) return false;
    if (d.copy || d.compare) { app_toast("This is a copy from an archive. Extract it, then run it."); return false; }
    char low[24] = "|";
    const char *dot = strrchr(d.name, '.');
    int k = 1;
    for (const char *p = dot ? dot + 1 : ""; *p && k < (int)sizeof low - 2; p++) low[k++] = (char)(*p >= 'A' && *p <= 'Z' ? *p + 32 : *p);
    low[k++] = '|';
    low[k] = 0;
    R.run = NULL;
    for (int i = 0; dot && i < countof(runners); i++) if (strstr(runners[i].ends, low)) R.run = &runners[i];
#ifdef _WIN32
    bool self = dot && (!strcmp(low, "|bat|") || !strcmp(low, "|cmd|"));
#else
    int len;
    const char *first = bare_doc_line(d.doc, 0, &len);
    bool self = !R.run && len > 2 && first[0] == '#' && first[1] == '!';
#endif
    if (!R.run && !self) { app_toast("Conqueror doesn't know how to run this kind of file."); return false; }
    if (!path_parent(d.path, R.folder, ADDR_MAX)) return false;
    snprintf(R.leaf, sizeof R.leaf, "%s", d.name);
    if (!R.run) { run_now(); return true; }
    plat_atomic_set(&R.done, 0);
    R.thread = plat_thread_start(find_main, NULL);
    return R.thread != NULL;
}

void coder_run_frame(void) {
    if (!R.thread || !plat_atomic_get(&R.done)) return;
    plat_thread_join(R.thread, PLAT_FOREVER);
    plat_thread_free(R.thread);
    R.thread = NULL;
    run_now();
}

void coder_blame_init(void) { B.on = db_get_bool("coder.blame", true); }
void coder_blame_quit(void) {
    if (R.thread) { plat_thread_join(R.thread, PLAT_FOREVER); plat_thread_free(R.thread); R.thread = NULL; }
    free(B.notes);
    B.notes = NULL;
    B.cap = 0;
}
