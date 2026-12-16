/* ui_arc.c: archives in the UI. An archive opens as a folder in its tab (arcview.c lists it); this file has the
 * archive actions (Extract all…, Extract selected…, Test integrity, Quick ZIP, Quick 7z, opening an entry), the
 * password and conflict sheets, and the archive jobs in the transfer panel. The jobs run in ConquerorArc.exe
 * (arc.h). The words come from docs/notes/m5-wording.md. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "arcpath.h"
#include "arcview.h"
#include "clip.h"
#include "db.h"
#include "ops.h"

#include <shellapi.h>
#include <shlobj.h>   /* after app.h: commctrl.h, which it brings, has macros named like app.h's view modes */

#define MAX_JOBS 6
#define LISTED 8
#define ELLIPSIS "\xE2\x80\xA6"

typedef enum JobKind { J_EXTRACT = 1, J_TEST, J_CREATE, J_OPEN } JobKind;

typedef struct AJob {
    bool used;
    JobKind kind;
    ArcJob *job;
    wchar_t archive[ADDR_MAX];
    char name[NAME_MAX_U8];             /* the archive's file name, for the messages */
    wchar_t dest[ADDR_MAX];             /* extract: the folder; create: the folder of the new archive */
    char dest_u8[ADDR_MAX * 3];
    wchar_t open[ADDR_MAX];             /* J_OPEN: the extracted file to open */
    int count;                          /* entries or source items asked for (0: all) */
    char first[NAME_MAX_U8];            /* the only one, when count is 1 */
    uint64_t started;                   /* ms */
    bool cancelling, tried_saved, asked_apply;
    wchar_t *trying;                    /* a password typed for this job */
    bool ended;
    ArcResult res;
    ArcProgress prog;
    bool details;
    char lines[LISTED][NAME_MAX_U8 + 120];
    int nlines, more;
} AJob;

static AJob jobs[MAX_JOBS];
static wchar_t journal_dir[MAX_PATH];
static uint32_t next_job_id;
static bool escape;                 /* Esc went down this frame */

/* the password sheet: for a list (view) or a job */
static struct {
    bool open, focus;
    ArcView *view;
    int job;
    bool wrong, names;
    char pw[256];
} P;

/* the conflict sheet */
static struct {
    bool open;
    int job;
    int step;                           /* 0: the choice; 1: apply it to the rest? */
    ArcRule rule;
    ArcQuestion q;
} Q;

/* the extract sheet */
static struct {
    bool open, selected, focus;
    uint32_t tab;
    char dest[ADDR_MAX * 3];
    char error[300];
    int count;
} E;

/* the Quick ZIP / Quick 7z sheet */
static struct {
    bool open, replace_ask;
    uint32_t tab;
    ArcKind kind;
    wchar_t dir[ADDR_MAX];
    wchar_t out[NAME_MAX_U8];
    wchar_t **paths;
    int count;
} K;

/* ---- small things ------------------------------------------------------------------------------------------ */

static void wipe(wchar_t **pw) {
    if (!*pw) return;
    SecureZeroMemory(*pw, wcslen(*pw) * sizeof(wchar_t));
    free(*pw);
    *pw = NULL;
}

static const char *plural(int n, const char *one, const char *many) { return n == 1 ? one : many; }

static void duration(char *out, int cap, uint64_t ms) {
    uint64_t s = ms / 1000;
    if (s < 60) snprintf(out, (size_t)cap, "%u s", (unsigned)s);
    else if (s < 3600) snprintf(out, (size_t)cap, "%u min %u s", (unsigned)(s / 60), (unsigned)(s % 60));
    else snprintf(out, (size_t)cap, "%u h %u min", (unsigned)(s / 3600), (unsigned)(s / 60 % 60));
}

/* The archive's name without its archive extension: "photos" for photos.tar.gz. */
static void stem_of(const wchar_t *leaf, wchar_t *out, int cap) {
    static const wchar_t *const ext[] = { L".tar.gz", L".tar.bz2", L".tar.xz", L".zip.001", L".7z.001", L".tgz",
                                          L".tbz2", L".txz", L".zip", L".7z", L".rar", L".tar" };
    size_t n = wcslen(leaf);
    for (int i = 0; i < countof(ext); i++) {
        size_t e = wcslen(ext[i]);
        if (n > e && !_wcsicmp(leaf + n - e, ext[i])) { n -= e; break; }
    }
    if ((int)n >= cap) n = (size_t)cap - 1;
    memcpy(out, leaf, n * sizeof *out);
    out[n] = 0;
}

static ArcView *view_of(const Tab *t, wchar_t *archive, int acap, wchar_t *inner, int icap) {
    if (!t || !t->arc || t->kind != LOC_DIR || !arcview_split(t->path, archive, acap, inner, icap)) return NULL;
    return arcview_find(archive, false);
}

static int free_slot(void) {
    for (int i = 0; i < MAX_JOBS; i++)
        if (!jobs[i].used) return i;
    return -1;
}

static AJob *new_job(JobKind kind, const wchar_t *archive) {
    int i = free_slot();
    if (i < 0) { app_toast("Wait for an archive job to finish, then try again."); return NULL; }
    AJob *j = &jobs[i];
    memset(j, 0, sizeof *j);
    j->used = true;
    j->kind = kind;
    wcsncpy(j->archive, archive, ADDR_MAX - 1);
    u8_from_w(j->name, sizeof j->name, path_leaf(archive), -1);
    j->started = now_ms();
    return j;
}

static void job_drop(AJob *j) {
    arc_free(j->job);
    wipe(&j->trying);
    memset(j, 0, sizeof *j);
}

/* ---- start ------------------------------------------------------------------------------------------------- */

void ui_arc_init(void) {
    arcview_init(app_wake);
    next_job_id = (uint32_t)GetTickCount() * 2654435761u;
    const wchar_t *db = db_file();
    wchar_t dir[MAX_PATH];
    if (db && db[0] && path_parent(db, dir, MAX_PATH) && path_join(journal_dir, MAX_PATH, dir, L"archive-jobs")) {
        CreateDirectoryW(journal_dir, NULL);
        int n = arc_recover(journal_dir);   /* a create or update that was cut off: its temporary files go */
        if (n > 0) app_toast("An interrupted archive job was cleaned up. The original archives were kept.");
    }
}

void ui_arc_quit(void) {
    for (int i = 0; i < MAX_JOBS; i++)
        if (jobs[i].used) job_drop(&jobs[i]);
    free(K.paths);
    arcview_quit();
}

/* ---- the selection ------------------------------------------------------------------------------------------ */

/* The archive indices of the selected rows (or the focused one). */
static int selected_indices(Tab *t, ArcView *v, const wchar_t *inner, uint32_t **out, char *first, int first_cap) {
    int n = tab_count(t), files = 0, dirs = 0;
    uint64_t *ids = malloc(((size_t)n + 1) * sizeof *ids);
    const char **names = malloc(((size_t)n + 1) * sizeof *names);
    *out = NULL;
    if (!ids || !names) { free(ids); free(names); return 0; }
    first[0] = 0;
    for (int i = 0; i < n; i++) {
        const FsEntry *e = tab_at(t, i);
        bool on = t->sel.count ? tab_selected(t, e->id) : e->id == t->focus;
        if (!on) continue;
        if (!first[0]) snprintf(first, (size_t)first_cap, "%s", e->name);
        if (fs_is_dir(e)) names[dirs++] = e->name;
        else ids[files++] = e->id;
    }
    int got = arcview_indices(v, inner, ids, files, names, dirs, out);
    free(ids);
    free(names);
    return got;
}

static int selected_rows(const Tab *t) {
    if (!t || !tab_lists(t)) return 0;
    return t->sel.count ? t->sel.count : t->focus ? 1 : 0;
}

/* ---- what can be done ---------------------------------------------------------------------------------------- */

bool ui_arc_ready(const Tab *t) {
    wchar_t a[ADDR_MAX], in[ADDR_MAX];
    ArcView *v = view_of(t, a, ADDR_MAX, in, ADDR_MAX);
    return v && v->state == AV_READY;
}

bool ui_arc_can_extract(const Tab *t, bool selected) {
    if (!ui_arc_ready(t) || free_slot() < 0) return false;
    return !selected || selected_rows(t) > 0;
}

bool ui_arc_can_test(const Tab *t) { return ui_arc_ready(t) && free_slot() >= 0; }

bool ui_arc_can_compress(const Tab *t) {
    return t && t->kind == LOC_DIR && !t->arc && tab_lists(t) && !tab_searching(t) && selected_rows(t) > 0 &&
           free_slot() >= 0;
}

/* Why an action in an archive tab can't be done here (the disabled control's tooltip), or NULL. */
const char *ui_arc_why_not(const Tab *t, int action) {
    wchar_t a[ADDR_MAX], in[ADDR_MAX];
    ArcView *v = view_of(t, a, ADDR_MAX, in, ADDR_MAX);
    if (!v) return NULL;
    if (action == UI_ARC_CHANGE) {
        if (v->format == AV_RAR)
            return "Can't change a RAR archive. RAR archives are read-only here. Extract the files, then compress them "
                   "into a new 7z or ZIP archive.";
        if (v->format == AV_TGZ || v->format == AV_TAR || v->format == AV_OTHER)
            return "tar.gz archives are created and extracted, not edited in place. Extract the files, change them, "
                   "then compress them again.";
        return "Adding, renaming and deleting entries comes in a later version. Extract the files, change them, then "
               "compress them again.";
    }
    if (action == UI_ARC_SELECT && !selected_rows(t)) return "Select an entry to extract, rename or delete.";
    return NULL;
}

/* ---- jobs ---------------------------------------------------------------------------------------------------- */

static void start_job(AJob *j, const ArcRequest *r) {
    j->job = arc_start(r, NULL, app_wake);
    if (!j->job) { app_toast("Couldn't start 7-Zip. Try again."); job_drop(j); }
}

static bool make_dest(const wchar_t *dest) {
    int e = SHCreateDirectoryExW(NULL, dest, NULL);
    return e == ERROR_SUCCESS || e == ERROR_ALREADY_EXISTS || e == ERROR_FILE_EXISTS;
}

static void extract_to(Tab *t, bool selected, const wchar_t *dest) {
    wchar_t archive[ADDR_MAX], inner[ADDR_MAX];
    ArcView *v = view_of(t, archive, ADDR_MAX, inner, ADDR_MAX);
    if (!v || v->state != AV_READY) return;
    uint32_t *idx = NULL;
    char first[NAME_MAX_U8] = "";
    int n = 0;
    if (selected) {
        n = selected_indices(t, v, inner, &idx, first, sizeof first);
        if (!n) { app_toast("Select an entry to extract, rename or delete."); return; }
    }
    if (!make_dest(dest)) {
        char d[ADDR_MAX * 3];
        u8_from_w(d, sizeof d, dest, -1);
        app_toast("%s isn't available or you can't write there. Pick another folder, then try again.", d);
        free(idx);
        return;
    }
    AJob *j = new_job(J_EXTRACT, archive);
    if (!j) { free(idx); return; }
    wcsncpy(j->dest, dest, ADDR_MAX - 1);
    u8_from_w(j->dest_u8, sizeof j->dest_u8, dest, -1);
    j->count = selected ? (selected_rows(t) == 1 ? 1 : n) : 0;
    if (selected && selected_rows(t) == 1) snprintf(j->first, sizeof j->first, "%s", first);
    ArcRequest r;
    memset(&r, 0, sizeof r);
    r.op = ARC_OP_EXTRACT;
    r.archive = archive;
    r.dest = dest;
    r.base = selected ? inner : NULL;
    r.indices = idx;
    r.index_count = (uint32_t)n;
    r.rule = ARC_RULE_ASK;
    start_job(j, &r);
    free(idx);
}

void ui_arc_test(Tab *t) {
    wchar_t archive[ADDR_MAX], inner[ADDR_MAX];
    ArcView *v = view_of(t, archive, ADDR_MAX, inner, ADDR_MAX);
    if (!v || v->state != AV_READY) return;
    AJob *j = new_job(J_TEST, archive);
    if (!j) return;
    j->count = v->count;
    ArcRequest r;
    memset(&r, 0, sizeof r);
    r.op = ARC_OP_TEST;
    r.archive = archive;
    start_job(j, &r);
}

/* An entry opened from the archive: extracted to a folder of its own in %TEMP%, then opened with its app. */
void ui_arc_open_entry(Tab *t, const FsEntry *e) {
    wchar_t archive[ADDR_MAX], inner[ADDR_MAX];
    ArcView *v = view_of(t, archive, ADDR_MAX, inner, ADDR_MAX);
    if (!v || v->state != AV_READY || fs_is_dir(e)) return;
    uint64_t id = e->id;
    uint32_t *idx = NULL;
    if (arcview_indices(v, inner, &id, 1, NULL, 0, &idx) != 1) { free(idx); return; }
    wchar_t tmp[MAX_PATH], dest[ADDR_MAX], leaf[NAME_MAX_U8];
    GetTempPathW(MAX_PATH, tmp);
    _snwprintf(dest, ADDR_MAX, L"%lsConqueror-open\\%08x", tmp, next_job_id++);
    dest[ADDR_MAX - 1] = 0;
    if (!make_dest(dest)) { free(idx); app_toast("Couldn't make a temporary folder to open it."); return; }
    AJob *j = new_job(J_OPEN, archive);
    if (!j) { free(idx); return; }
    w_from_u8(leaf, countof(leaf), e->name, -1);
    wcsncpy(j->dest, dest, ADDR_MAX - 1);
    path_join(j->open, ADDR_MAX, dest, leaf);
    j->count = 1;
    snprintf(j->first, sizeof j->first, "%s", e->name);
    ArcRequest r;
    memset(&r, 0, sizeof r);
    r.op = ARC_OP_EXTRACT;
    r.archive = archive;
    r.dest = dest;
    r.base = inner;
    r.indices = idx;
    r.index_count = 1;
    r.rule = ARC_RULE_REPLACE;
    start_job(j, &r);
    free(idx);
}

/* Removes the folders entries were opened from in an earlier run. */
static void clean_open_folders(void) {
    wchar_t tmp[MAX_PATH], root[MAX_PATH + 32];
    GetTempPathW(MAX_PATH, tmp);
    _snwprintf(root, countof(root), L"%lsConqueror-open", tmp);
    root[countof(root) - 1] = 0;
    if (GetFileAttributesW(root) == INVALID_FILE_ATTRIBUTES) return;
    wchar_t from[MAX_PATH + 34];
    _snwprintf(from, countof(from), L"%ls%lc", root, 0);   /* double NUL */
    SHFILEOPSTRUCTW op = { 0 };
    op.wFunc = FO_DELETE;
    op.pFrom = from;
    op.fFlags = FOF_NO_UI;
    SHFileOperationW(&op);   /* a file still open in an app stays, and goes next time */
}

/* ---- results ------------------------------------------------------------------------------------------------- */

static const char *reason(ArcItemState st, ArcWhy why, uint32_t detail, char *buf, int cap) {
    switch (why) {
    case ARC_WHY_PATH:
        switch ((ArcPath)detail) {
        case ARC_PATH_TRAVERSAL: return "skipped because the path goes up out of the folder";
        case ARC_PATH_ABSOLUTE: return "skipped because the path is an absolute path";
        case ARC_PATH_TOO_LONG: return "skipped because the path is too long";
        case ARC_PATH_EMPTY: return "skipped because the name is empty";
        default: return "skipped because Windows doesn't allow this name";
        }
    case ARC_WHY_ALT_STREAM: return "skipped because Windows doesn't allow this name";
    case ARC_WHY_LINK: return "skipped because links aren't extracted";
    case ARC_WHY_OUTSIDE: return "skipped because the link goes through another link outside the folder";
    case ARC_WHY_ANTI: return "skipped because it only marks a deleted entry";
    case ARC_WHY_NOT_A_FOLDER: return "failed because a file is in the place of one of its folders";
    case ARC_WHY_DATA: return "failed because its data is damaged or the password is wrong";
    case ARC_WHY_WIN32:
        snprintf(buf, (size_t)cap, "failed because Windows reported error %u", detail);
        return buf;
    default:
        return st == ARC_ITEM_SKIPPED ? "skipped" : "failed";
    }
}

static void take_results(AJob *j) {
    int n = 0;
    const ArcItemResult *it = arc_item_results(j->job, &n);
    j->nlines = j->more = 0;
    for (int i = 0; i < n; i++) {
        if (it[i].state == ARC_ITEM_SKIPPED && it[i].why == ARC_WHY_NONE && j->kind != J_EXTRACT) continue;
        if (j->nlines == LISTED) { j->more++; continue; }
        char name[NAME_MAX_U8], buf[64];
        u8_from_w(name, sizeof name, it[i].path ? it[i].path : L"", -1);
        snprintf(j->lines[j->nlines++], sizeof j->lines[0], "%s: %s.", name, reason(it[i].state, it[i].why, it[i].detail,
                                                                                   buf, sizeof buf));
    }
}

static void job_ended(AJob *j) {
    arc_finished(j->job, &j->res);
    arc_progress(j->job, &j->prog);
    take_results(j);
    bool ok = j->res.status == ARC_OK || j->res.status == ARC_PARTIAL;
    ArcView *v = arcview_find(j->archive, false);
    if (ok && j->trying && v) {   /* the password that worked is kept with the archive's view */
        wipe(&v->password);
        v->password = j->trying;
        j->trying = NULL;
    }
    wipe(&j->trying);
    arc_free(j->job);
    j->job = NULL;
    j->ended = true;
    if (j->kind == J_OPEN) {
        if (j->res.status == ARC_OK) {
            wchar_t err[512];
            if (!addr_open(j->open, err, countof(err))) {
                char msg[600];
                u8_from_w(msg, sizeof msg, err, -1);
                app_toast("%s", msg);
            }
            job_drop(j);
        } else if (j->res.status == ARC_CANCELLED || j->res.status == ARC_NO_PASSWORD) {
            job_drop(j);
        }
        return;
    }
    if (j->kind == J_TEST && j->res.status == ARC_OK) {
        app_toast("Archive is intact. Tested %d %s in \"%s\". No errors found.", j->count,
                  plural(j->count, "entry", "entries"), j->name);
        job_drop(j);
        return;
    }
    if ((j->res.status == ARC_CANCELLED || j->res.status == ARC_NO_PASSWORD) && j->res.done == 0) {
        if (j->kind == J_CREATE) app_toast("Compression canceled. The incomplete archive was removed.");
        else if (j->kind == J_EXTRACT) app_toast("Extraction canceled. No entries were extracted.");
        job_drop(j);
        return;
    }
    if (j->kind == J_CREATE && j->res.status == ARC_OK) {
        Tab *t = active_tab();
        if (t && t->kind == LOC_DIR && t->path && !_wcsicmp(t->path, j->dest)) tab_select_soon(t, j->first);
    }
}

void ui_arc_update(void) {
    static bool cleaned;
    if (!cleaned) { cleaned = true; clean_open_folders(); }
    arcview_update();
    for (int i = 0; i < MAX_JOBS; i++) {
        AJob *j = &jobs[i];
        if (!j->used || !j->job) continue;
        ArcQuestion q;
        bool asking = (P.open && !P.view && P.job == i) || (Q.open && Q.job == i);
        if (!asking && arc_question(j->job, &q)) {
            if (q.kind == ARC_ASK_PASSWORD) {
                ArcView *v = arcview_find(j->archive, false);
                if (v && v->password && !q.wrong && !j->tried_saved) {   /* the one that opened the archive */
                    j->tried_saved = true;
                    arc_answer_password(j->job, v->password);
                } else if (!P.open) {
                    memset(&P, 0, sizeof P);
                    P.open = P.focus = true;
                    P.job = i;
                    P.wrong = q.wrong;
                }
            } else if (q.kind == ARC_ASK_CONFLICT && !Q.open) {
                memset(&Q, 0, sizeof Q);
                Q.open = true;
                Q.job = i;
                Q.q = q;
            }
        }
        if (j->job && arc_finished(j->job, NULL)) job_ended(j);
        else if (j->job) bare_wake_in(0.25f);   /* the progress */
    }
    ArcView *v = arcview_asking();
    if (v && !P.open) {
        memset(&P, 0, sizeof P);
        P.open = P.focus = true;
        P.view = v;
        P.job = -1;
        P.wrong = v->wrong;
        P.names = true;
    }
}

/* ---- the commands ---------------------------------------------------------------------------------------------- */

static void default_dest(const wchar_t *archive, char *out, int cap) {
    wchar_t dir[ADDR_MAX], stem[NAME_MAX_U8], d[ADDR_MAX];
    if (!path_parent(archive, dir, ADDR_MAX)) { out[0] = 0; return; }
    stem_of(path_leaf(archive), stem, countof(stem));
    if (!stem[0]) wcscpy(stem, L"Extracted");
    path_join(d, ADDR_MAX, dir, stem);
    u8_from_w(out, cap, d, -1);
}

void ui_arc_extract(Tab *t, bool selected) {
    if (!ui_arc_can_extract(t, selected)) {
        if (selected && ui_arc_ready(t)) app_toast("Select an entry to extract, rename or delete.");
        return;
    }
    wchar_t archive[ADDR_MAX], inner[ADDR_MAX];
    if (!view_of(t, archive, ADDR_MAX, inner, ADDR_MAX)) return;
    memset(&E, 0, sizeof E);
    E.open = E.focus = true;
    E.selected = selected;
    E.tab = t->uid;
    E.count = selected ? selected_rows(t) : 0;
    default_dest(archive, E.dest, sizeof E.dest);
}

void ui_arc_quick(Tab *t, bool seven) {
    ArcKind kind = seven ? ARC_KIND_7Z : ARC_KIND_ZIP;
    if (!ui_arc_can_compress(t)) return;
    wchar_t **paths = NULL;
    int n = ui_xfer_selection(t, &paths);
    if (n <= 0) return;
    free(K.paths);
    memset(&K, 0, sizeof K);
    K.open = true;
    K.tab = t->uid;
    K.kind = kind;
    K.paths = paths;
    K.count = n;
    wcsncpy(K.dir, t->path, ADDR_MAX - 1);
    wchar_t base[NAME_MAX_U8];
    if (n == 1) stem_of(path_leaf(paths[0]), base, countof(base));
    else wcsncpy(base, path_leaf(t->path), countof(base) - 1);
    if (n == 1 && !base[0]) wcsncpy(base, path_leaf(paths[0]), countof(base) - 1);
    if (n == 1) {   /* a file's own extension goes: "report.pdf" gives "report.zip" */
        DWORD a = GetFileAttributesW(paths[0]);
        wchar_t *dot = wcsrchr(base, L'.');
        if (a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY) && dot && dot != base) *dot = 0;
    }
    wcscat(base, kind == ARC_KIND_ZIP ? L".zip" : L".7z");
    if (!ops_free_name(K.dir, base, K.out, countof(K.out))) wcsncpy(K.out, base, countof(K.out) - 1);
}

static void start_create(bool replace) {
    Tab *t = app_tab_by_uid(K.tab);
    wchar_t archive[ADDR_MAX];
    if (!path_join(archive, ADDR_MAX, K.dir, K.out)) return;
    AJob *j = new_job(J_CREATE, archive);
    if (!j) return;
    wcsncpy(j->dest, K.dir, ADDR_MAX - 1);
    u8_from_w(j->dest_u8, sizeof j->dest_u8, K.dir, -1);
    j->count = K.count;
    snprintf(j->first, sizeof j->first, "%s", j->name);
    ArcSource *src = calloc((size_t)K.count, sizeof *src);
    if (!src) { job_drop(j); return; }
    for (int i = 0; i < K.count; i++) {
        src[i].disk = K.paths[i];
        src[i].name = path_leaf(K.paths[i]);
    }
    ArcRequest r;
    memset(&r, 0, sizeof r);
    r.op = ARC_OP_CREATE;
    r.archive = archive;
    r.kind = K.kind;
    r.level = 5;
    r.solid = K.kind == ARC_KIND_7Z;
    r.rule = replace ? ARC_RULE_REPLACE : ARC_RULE_ASK;
    r.journal_dir = journal_dir[0] ? journal_dir : NULL;
    r.job_id = next_job_id++;
    r.sources = src;
    r.source_count = K.count;
    start_job(j, &r);
    free(src);
    (void)t;
}

void ui_arc_enter_password(Tab *t) {
    wchar_t a[ADDR_MAX], in[ADDR_MAX];
    ArcView *v = view_of(t, a, ADDR_MAX, in, ADDR_MAX);
    if (v) arcview_retry(v);
}

/* ---- sheets ------------------------------------------------------------------------------------------------------ */

bool ui_arc_sheet_open(void) { return P.open || Q.open || E.open || K.open; }

static void title_row(uint32_t glyph, const char *text, BareColor c) {
    bare_row(.gap = 10, .align = BARE_CENTER) {
        ui_icon(glyph, 18, c);
        bare_text(text, .font = app.font, .size = 17, .weight = BARE_SEMIBOLD, .color = L.text, .shadow = L.text_shadow);
    }
}

static void body(const char *text, BareColor c) {
    bare_text(text, .font = app.font, .size = L.font, .color = c, .shadow = L.text_shadow);
}

static void note(const char *text, BareColor c) {
    bare_text(text, .font = app.font, .size = 12.5f, .color = c, .shadow = L.text_shadow);
}

static BareBox field_box(bool error) {
    return (BareBox){ .padding = 9, .radius = L.liquid ? 12.0f : 4.0f, .color = L.field, .border = 1,
                      .border_color = error ? L.danger : L.accent };
}

#define SHEET(idv, lbl, w)                                                                                          \
    bare_stack(.id = BARE_ID(idv "_scrim"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW,       \
               .a11y = { .role = BARE_ROLE_DIALOG, .label = (lbl) }, .align = BARE_CENTER,                          \
               .color = BARE_RGBA(0, 0, 0, L.liquid ? 60 : 110))                                                     \
        bare_column(.id = BARE_ID(idv), .width = (w), .padding = 22, .gap = 12, .radius = L.liquid ? 26.0f : 8.0f,   \
                    .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 },                                            \
                    .color = L.liquid ? BARE_RGBA(0, 0, 0, 0) : L.bar, .border = 1, .border_color = L.hairline,      \
                    .shadow = L.float_shadow, .animate = L.ui)

static void password_answer(bool give) {
    wchar_t w[256];
    w_from_u8(w, countof(w), P.pw, -1);
    SecureZeroMemory(P.pw, sizeof P.pw);
    if (P.view) arcview_answer(P.view, give ? w : NULL);
    else if (P.job >= 0 && jobs[P.job].job) {
        AJob *j = &jobs[P.job];
        if (give) {
            wipe(&j->trying);
            size_t n = wcslen(w) + 1;
            j->trying = malloc(n * sizeof(wchar_t));
            if (j->trying) memcpy(j->trying, w, n * sizeof(wchar_t));
        }
        arc_answer_password(j->job, give ? w : NULL);
    }
    SecureZeroMemory(w, sizeof w);
    P.open = false;
}

static void password_sheet(void) {
    const char *name;
    char buf[NAME_MAX_U8];
    bool job = !P.view;
    if (job) {
        if (P.job < 0 || !jobs[P.job].job) { P.open = false; SecureZeroMemory(P.pw, sizeof P.pw); return; }
        name = jobs[P.job].name;
    } else {
        if (arcview_asking() != P.view) { P.open = false; SecureZeroMemory(P.pw, sizeof P.pw); return; }
        u8_from_w(buf, sizeof buf, path_leaf(P.view->archive), -1);
        name = buf;
    }
    if (escape) { password_answer(false); return; }
    char line[NAME_MAX_U8 + 200];
    const char *title = P.wrong ? "Wrong password" : "Password needed";
    if (P.wrong && job)
        snprintf(line, sizeof line, "The password didn't open \"%s\". Try again with another password, or cancel. "
                                    "Entries already extracted are listed in the transfer panel.", name);
    else if (P.wrong)
        snprintf(line, sizeof line, "That password didn't open \"%s\". Check the password and try again, or cancel to "
                                    "leave it as it is.", name);
    else if (P.names) snprintf(line, sizeof line, "Enter the password for \"%s\" to see its file names.", name);
    else snprintf(line, sizeof line, "\"%s\" is encrypted. Enter its password to continue.", name);
    SHEET("arc_pw", title, 460) {
        title_row(IC_LOCK, title, P.wrong ? L.danger : L.accent);
        body(line, L.muted);
        BareBox box = field_box(P.wrong);
        if (P.focus) { P.focus = false; bare_focus(BARE_ID("arc_pw_field")); }
        BareState f = bare_input(P.pw, sizeof P.pw, .id = BARE_ID("arc_pw_field"), .style = &box, .width = BARE_GROW,
                                 .caret = L.accent, .password = true, .label = "Password");
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
            bool cancel = ui_button(BARE_ID("arc_pw_cancel"), 0, "Cancel", true, false).clicked;
            bool ok = ui_button(BARE_ID("arc_pw_ok"), 0, P.wrong ? "Try again" : "Unlock", P.pw[0] != 0, true).clicked ||
                      (f.submitted && P.pw[0]);
            if (cancel) password_answer(false);
            else if (ok) password_answer(true);
        }
    }
}

static void conflict_sheet(void) {
    AJob *j = Q.job >= 0 ? &jobs[Q.job] : NULL;
    if (!j || !j->job) { Q.open = false; return; }
    if (escape) { arc_answer_conflict(j->job, ARC_RULE_ASK, false); Q.open = false; return; }
    char name[NAME_MAX_U8], line[ADDR_MAX * 3 + NAME_MAX_U8 + 120];
    u8_from_w(name, sizeof name, Q.q.rel, -1);
    if (Q.step == 0) {
        snprintf(line, sizeof line, "%s already contains \"%s\". Choose what to do with this archive entry.", j->dest_u8,
                 name);
        SHEET("arc_cf", "Name already in use", 540) {
            title_row(IC_WARN, "Name already in use", L.accent);
            body(line, L.muted);
            note("Replace puts the archive entry in place of the existing file.", L.muted);
            char both_help[NAME_MAX_U8 + 120], stem[NAME_MAX_U8];
            const char *leaf = strrchr(name, '\\') ? strrchr(name, '\\') + 1 : name;
            snprintf(stem, sizeof stem, "%s", leaf);
            char *dot = strrchr(stem, '.');
            if (dot && dot != stem) *dot = 0;
            const char *ext = strrchr(leaf, '.') && strrchr(leaf, '.') != leaf ? strrchr(leaf, '.') : "";
            snprintf(both_help, sizeof both_help, "Keep both extracts the entry under a free name such as \"%s (2)%s\". Nothing "
                     "already there is replaced.", stem, ext);
            note(both_help, L.muted);
            note("Skip leaves the existing item and doesn't extract this entry.", L.muted);
            bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
                bool cancel = ui_button(BARE_ID("arc_cf_cancel"), 0, "Cancel", true, false).clicked;
                bool replace = ui_button(BARE_ID("arc_cf_replace"), 0, "Replace", true, false).clicked;
                bool skip = ui_button(BARE_ID("arc_cf_skip"), 0, "Skip", true, false).clicked;
                bool both = ui_button(BARE_ID("arc_cf_both"), 0, "Keep both", true, true).clicked ||
                            bare_key_pressed(BARE_KEY_ENTER);   /* the answer that loses nothing */
                ArcRule r = replace ? ARC_RULE_REPLACE : skip ? ARC_RULE_SKIP : both ? ARC_RULE_KEEP_BOTH : ARC_RULE_ASK;
                if (cancel) { arc_answer_conflict(j->job, ARC_RULE_ASK, false); Q.open = false; }
                else if (r != ARC_RULE_ASK && j->asked_apply) { arc_answer_conflict(j->job, r, false); Q.open = false; }
                else if (r != ARC_RULE_ASK) { Q.rule = r; Q.step = 1; j->asked_apply = true; }
            }
        }
    } else {
        SHEET("arc_cf2", "Apply to remaining conflicts?", 480) {
            title_row(IC_WARN, "Apply to remaining conflicts?", L.accent);
            body("Use this choice for the remaining name conflicts in this job? Review the affected names first.", L.muted);
            bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
                bool cancel = ui_button(BARE_ID("arc_cf2_cancel"), 0, "Cancel", true, false).clicked;
                bool one = ui_button(BARE_ID("arc_cf2_one"), 0, "This item only", true, false).clicked;
                bool all = ui_button(BARE_ID("arc_cf2_all"), 0, "Apply to all", true, true).clicked ||
                           bare_key_pressed(BARE_KEY_ENTER);
                if (cancel) { arc_answer_conflict(j->job, ARC_RULE_ASK, false); Q.open = false; }
                else if (one || all) { arc_answer_conflict(j->job, Q.rule, all); Q.open = false; }
            }
        }
    }
}

static void extract_submit(void) {
    Tab *t = app_tab_by_uid(E.tab);
    if (!t) { E.open = false; return; }
    wchar_t raw[ADDR_MAX], dest[ADDR_MAX], a[ADDR_MAX], in[ADDR_MAX];
    w_from_u8(raw, ADDR_MAX, E.dest, -1);
    bool absolute = (raw[0] && raw[1] == L':' && (raw[2] == L'\\' || raw[2] == L'/')) || (raw[0] == L'\\' && raw[1] == L'\\');
    if (!absolute || !path_normalize(dest, ADDR_MAX, raw) || arcview_split(dest, a, ADDR_MAX, in, ADDR_MAX)) {
        snprintf(E.error, sizeof E.error, "%s isn't available or you can't write there. Pick another folder, then try "
                                          "again.", E.dest[0] ? E.dest : "This destination");
        return;
    }
    E.open = false;
    extract_to(t, E.selected, dest);
}

static void extract_sheet(void) {
    Tab *t = app_tab_by_uid(E.tab);
    if (!t || !ui_arc_ready(t)) { E.open = false; return; }
    if (escape) { E.open = false; return; }
    wchar_t archive[ADDR_MAX], inner[ADDR_MAX];
    ArcView *v = view_of(t, archive, ADDR_MAX, inner, ADDR_MAX);
    char name[NAME_MAX_U8], line[NAME_MAX_U8 + 120];
    u8_from_w(name, sizeof name, path_leaf(archive), -1);
    const char *title = E.selected ? "Extract selected" : "Extract all";
    if (E.selected) snprintf(line, sizeof line, E.count == 1 ? "Extract 1 selected item from \"%s\"."
                                                             : "Extract %d selected items from \"%s\".", E.count, name);
    else snprintf(line, sizeof line, "Extract all %d %s from \"%s\".", v ? v->count : 0,
                  plural(v ? v->count : 0, "entry", "entries"), name);
    SHEET("arc_ex", title, 540) {
        title_row(IC_DOWNLOAD, title, L.accent);
        body(line, L.muted);
        note("Destination", L.muted);
        BareBox box = field_box(E.error[0] != 0);
        if (E.focus) { E.focus = false; bare_focus(BARE_ID("arc_ex_dest")); bare_edit(BARE_ID("arc_ex_dest"), BARE_EDIT_SELECT_ALL); }
        BareState f = { 0 };
        char before[sizeof E.dest];
        memcpy(before, E.dest, sizeof before);
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
            f = bare_input(E.dest, sizeof E.dest, .id = BARE_ID("arc_ex_dest"), .style = &box, .width = BARE_GROW,
                           .caret = L.accent, .label = "Destination");
            if (ui_button(BARE_ID("arc_ex_pick"), IC_FOLDER, "Change folder" ELLIPSIS, true, false).clicked) {
                wchar_t init[ADDR_MAX], picked[ADDR_MAX];
                w_from_u8(init, ADDR_MAX, E.dest, -1);
                wchar_t parent[ADDR_MAX];
                if (GetFileAttributesW(init) == INVALID_FILE_ATTRIBUTES && path_parent(init, parent, ADDR_MAX))
                    wcscpy(init, parent);
                if (shell_pick_folder(init, picked, ADDR_MAX)) {
                    u8_from_w(E.dest, sizeof E.dest, picked, -1);
                    E.error[0] = 0;
                }
            }
        }
        if (strcmp(before, E.dest)) E.error[0] = 0;
        note("Entries are extracted into this folder. It is made if it doesn't exist. You choose what happens to "
              "names that are already there.", L.muted);
        if (E.error[0]) note(E.error, L.danger);
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
            bool cancel = ui_button(BARE_ID("arc_ex_cancel"), 0, "Cancel", true, false).clicked;
            bool go = ui_button(BARE_ID("arc_ex_ok"), IC_DOWNLOAD, "Extract", E.dest[0] != 0, true).clicked ||
                      (f.submitted && E.dest[0]);
            if (cancel) E.open = false;
            else if (go) extract_submit();
        }
    }
}

static void info_row(const char *label, const char *value) {
    bare_row(.width = BARE_GROW, .gap = 12) {
        bare_row(.width = 130) {
            bare_text(label, .font = app.font, .size = 12.5f, .color = L.muted, .nowrap = true, .shadow = L.text_shadow);
        }
        bare_row(.width = BARE_GROW, .clip = true) {
            bare_text(value, .font = app.font, .size = 12.5f, .color = L.text, .nowrap = true, .ellipsis = true,
                      .shadow = L.text_shadow);
        }
    }
}

static void quick_close(void) {
    for (int i = 0; i < K.count; i++) free(K.paths[i]);
    free(K.paths);
    K.paths = NULL;
    K.open = false;
}

static void quick_sheet(void) {
    if (!app_tab_by_uid(K.tab)) { quick_close(); return; }
    if (escape) { quick_close(); return; }
    bool zip = K.kind == ARC_KIND_ZIP;
    char dest[ADDR_MAX * 3], out[NAME_MAX_U8], line[ADDR_MAX * 3 + NAME_MAX_U8 + 120], items[32], mem[32];
    u8_from_w(dest, sizeof dest, K.dir, -1);
    u8_from_w(out, sizeof out, K.out, -1);
    snprintf(items, sizeof items, K.count == 1 ? "1 item" : "%d items", K.count);
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    unsigned cpus = si.dwNumberOfProcessors ? si.dwNumberOfProcessors : 1;
    /* Normal preset: Deflate needs little per thread; LZMA2 with its 16 MB dictionary about 190 MB per two */
    fmt_size(mem, sizeof mem, zip ? (uint64_t)cpus * 2000000u : (uint64_t)((cpus + 1) / 2) * 190000000u);
    const char *title = zip ? "Quick ZIP" : "Quick 7z";
    if (K.replace_ask) {
        snprintf(line, sizeof line, "%s already has \"%s\". Choose another name, or replace it. The new archive is "
                                    "checked before the old one is replaced.", dest, out);
        SHEET("arc_qk2", "Archive already exists", 500) {
            title_row(IC_WARN, "Archive already exists", L.accent);
            body(line, L.muted);
            bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
                bool cancel = ui_button(BARE_ID("arc_qk2_cancel"), 0, "Cancel", true, true).clicked;
                bool replace = ui_button(BARE_ID("arc_qk2_replace"), 0, "Replace", true, false).clicked;
                if (cancel) K.replace_ask = false;
                else if (replace) { start_create(true); quick_close(); }
            }
        }
        return;
    }
    if (K.count == 1) snprintf(line, sizeof line, "Compress 1 item into \"%s\" in %s.", out, dest);
    else snprintf(line, sizeof line, "Compress %d items into \"%s\" in %s.", K.count, out, dest);
    SHEET("arc_qk", title, 520) {
        title_row(IC_ZIP, title, L.accent);
        body(line, L.muted);
        bare_column(.width = BARE_GROW, .padding = 12, .gap = 6, .radius = L.liquid ? 12.0f : 4.0f, .color = L.field,
                    .border = 1, .border_color = L.hairline) {
            info_row("Destination", dest);
            info_row("Output name", out);
            info_row("Format", zip ? "ZIP" : "7z");
            info_row("Source items", items);
            info_row("Estimated memory", mem);
        }
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
            bool cancel = ui_button(BARE_ID("arc_qk_cancel"), 0, "Cancel", true, false).clicked;
            bool go = ui_button(BARE_ID("arc_qk_ok"), IC_ZIP, "Compress", true, true).clicked ||
                      bare_key_pressed(BARE_KEY_ENTER);
            if (cancel) quick_close();
            else if (go) {
                wchar_t full[ADDR_MAX];
                if (path_join(full, ADDR_MAX, K.dir, K.out) && GetFileAttributesW(full) != INVALID_FILE_ATTRIBUTES)
                    K.replace_ask = true;   /* taken since the sheet opened */
                else { start_create(false); quick_close(); }
            }
        }
    }
}

/* ---- tooltips for disabled controls --------------------------------------------------------------------------- */

static struct { BareId id; BareRect r; char text[400]; double since; uint64_t frame; } TIP;
static uint64_t frame_count;

void ui_arc_tip(BareId id, BareState s, const char *text) {
    if (!text || !s.hovered) return;
    if (TIP.id != id || TIP.frame + 1 < frame_count) TIP.since = bare_time();
    TIP.id = id;
    TIP.r = s.rect;
    TIP.frame = frame_count;
    snprintf(TIP.text, sizeof TIP.text, "%s", text);
}

static void tip_overlay(void) {
    if (TIP.frame + 1 < frame_count || !TIP.text[0]) return;
    double wait = bare_time() - TIP.since;
    if (wait < 0.5) { bare_wake_in((float)(0.51 - wait)); return; }
    float w = 320, x = TIP.r.x, y = TIP.r.y + TIP.r.h + 6;
    if (x + w > app.win.x - 8) x = app.win.x - 8 - w;
    if (x < 8) x = 8;
    bare_column(.id = BARE_ID("arc_tip"), .position = BARE_ABSOLUTE, .x = x, .y = y, .width = w, .padding = 10,
                .radius = L.liquid ? 10.0f : 4.0f, .color = L.liquid ? (L.dark ? BARE_RGBA(30, 32, 44, 240)
                                                                                : BARE_RGBA(255, 255, 255, 245)) : L.bar,
                .border = 1, .border_color = L.hairline, .shadow = L.float_shadow, .passthrough = true) {
        bare_text(TIP.text, .font = app.font, .size = 12.5f, .color = L.text);
    }
}

void ui_arc_sheet(void) {
    static bool escape_was_down;   /* a focused field takes Esc's press: the key going down is what counts */
    bool escape_down = bare_key_down(BARE_KEY_ESCAPE);
    escape = escape_down && !escape_was_down;
    escape_was_down = escape_down;
    frame_count++;
    tip_overlay();
    if (P.open) password_sheet();
    else if (Q.open) conflict_sheet();
    else if (E.open) extract_sheet();
    else if (K.open) quick_sheet();
}

/* ---- the transfer panel ---------------------------------------------------------------------------------------- */

bool ui_arc_panel_wanted(void) {
    for (int i = 0; i < MAX_JOBS; i++)
        if (jobs[i].used && (jobs[i].ended || now_ms() - jobs[i].started > 400 || jobs[i].cancelling)) return true;
    return false;
}

static void outcome(const AJob *j, const char **title, char *text, int cap, bool *problem) {
    const ArcResult *r = &j->res;
    *problem = true;
    bool create = j->kind == J_CREATE;
    switch (r->status) {
    case ARC_OK:
        *problem = false;
        if (create) { *title = "Archive created"; snprintf(text, (size_t)cap, "Created \"%s\" in %s.", j->name, j->dest_u8); }
        else if (j->kind == J_TEST) { *title = "Archive is intact"; snprintf(text, (size_t)cap, "No errors found."); }
        else {
            *title = "Extraction complete";
            if (j->count == 1 && j->first[0]) snprintf(text, (size_t)cap, "Extracted \"%s\" to %s.", j->first, j->dest_u8);
            else snprintf(text, (size_t)cap, "Extracted %u %s to %s.", r->done, plural((int)r->done, "entry", "entries"),
                          j->dest_u8);
        }
        return;
    case ARC_PARTIAL:
        if (j->kind == J_TEST) {
            *title = "This archive has problems";
            snprintf(text, (size_t)cap, "%u %s failed the integrity test. Review the transfer panel before extracting.",
                     r->failed + r->refused, plural((int)(r->failed + r->refused), "entry", "entries"));
        } else if (r->done == 0 && r->failed == 0 && r->refused) {
            *title = "No entries were extracted";
            snprintf(text, (size_t)cap, "Every entry in \"%s\" was skipped because it could write outside %s or uses a "
                                        "name Windows doesn't allow.", j->name, j->dest_u8);
        } else if (r->failed == 0 && r->refused) {
            *title = r->refused == 1 ? "One entry was skipped" : "Some entries were skipped";
            if (r->refused == 1)
                snprintf(text, (size_t)cap, "One entry in \"%s\" could write outside %s or uses a name Windows doesn't "
                                            "allow. It was skipped. Review the transfer panel.", j->name, j->dest_u8);
            else
                snprintf(text, (size_t)cap, "%u entries in \"%s\" could write outside %s or use names Windows doesn't "
                                            "allow. They were skipped. Other entries were extracted. Review the transfer "
                                            "panel.", r->refused, j->name, j->dest_u8);
        } else {
            *title = "Extraction finished with problems";
            snprintf(text, (size_t)cap, "%u entries extracted, %u failed and %u skipped. Review the transfer panel "
                                        "before using the extracted files.", r->done, r->failed, r->refused + r->skipped);
        }
        return;
    case ARC_CANCELLED: case ARC_NO_PASSWORD:
        *problem = false;
        if (create) { *title = "Compression canceled"; snprintf(text, (size_t)cap, "The incomplete archive was removed."); }
        else if (j->kind == J_TEST) { *title = "Test canceled"; snprintf(text, (size_t)cap, "The archive was not changed."); }
        else {
            *title = "Extraction canceled";
            snprintf(text, (size_t)cap, "%u %s extracted before cancellation. Review the transfer panel.", r->done,
                     r->done == 1 ? "entry was" : "entries were");
        }
        return;
    case ARC_WRONG_PASSWORD:
        *title = "Wrong password";
        snprintf(text, (size_t)cap, "The password didn't open \"%s\". Try again with another password.", j->name);
        return;
    case ARC_DISK_FULL: case ARC_LIMIT:
        *title = "Not enough space";
        if (create)
            snprintf(text, (size_t)cap, "There isn't enough free space in %s. Free some space, then try again. The "
                                        "original archive was not changed.", j->dest_u8);
        else
            snprintf(text, (size_t)cap, "There isn't enough free space in %s for the extracted files. Free some space or "
                                        "choose another folder, then try again.", j->dest_u8);
        return;
    case ARC_BROKEN:
        if (j->kind == J_TEST || !create) {
            *title = j->kind == J_TEST ? "This archive has problems" : "Extraction stopped";
            snprintf(text, (size_t)cap, "\"%s\" is damaged, incomplete or a part is missing. Copy or download it again, "
                                        "then try again.", j->name);
        } else {
            *title = "Couldn't verify the archive";
            snprintf(text, (size_t)cap, "The new archive didn't pass verification, so the original was kept. Try again, "
                                        "and check that the drive isn't full or failing.");
        }
        return;
    case ARC_WORKER_STOPPED: case ARC_PROTOCOL:
        *title = create ? "Compression stopped unexpectedly" : "7-Zip stopped unexpectedly";
        if (create)
            snprintf(text, (size_t)cap, "7-Zip stopped while compressing \"%s\". The original archive was kept and "
                                        "incomplete files were removed. Try again.", j->name);
        else
            snprintf(text, (size_t)cap, "7-Zip stopped while reading \"%s\". Entries already extracted are listed in "
                                        "the transfer panel. Try again.", j->name);
        return;
    case ARC_NOT_AVAILABLE:
        *title = "Archive engine missing";
        snprintf(text, (size_t)cap, "The 7-Zip engine isn't installed with this copy of Conqueror. Install Conqueror "
                                    "again, then try again.");
        return;
    case ARC_EXISTS:
        *title = "Archive already exists";
        snprintf(text, (size_t)cap, "%s already has \"%s\". Choose another name, then try again.", j->dest_u8, j->name);
        return;
    case ARC_REFUSED:
        *title = "Choose another destination";
        snprintf(text, (size_t)cap, "%s isn't available or you can't write there. Pick another folder, then try again.",
                 j->dest_u8);
        return;
    default:
        *title = create ? "Couldn't save the archive" : "Extraction stopped";
        if (create)
            snprintf(text, (size_t)cap, "The original archive was kept and the temporary file was removed. Check free "
                                        "space and permissions in %s, then try again.", j->dest_u8);
        else
            snprintf(text, (size_t)cap, "Windows reported error %u. Check the destination, then try again.", r->error);
        return;
    }
}

static void running_row(AJob *j, int i) {
    ArcProgress p;
    arc_progress(j->job, &p);
    char title[NAME_MAX_U8 + 64], sub[200], a[32], b[32], el[32];
    const char *verb = j->kind == J_TEST ? "Testing" : j->kind == J_CREATE ? "Compressing" : "Extracting";
    if (j->kind == J_CREATE && p.phase == ARC_PHASE_VERIFY) verb = "Verifying";
    if (j->kind == J_CREATE && p.phase == ARC_PHASE_PUBLISH) verb = "Saving";
    snprintf(title, sizeof title, "%s \"%s\"", verb, j->name);
    duration(el, sizeof el, now_ms() - j->started);
    fmt_size(a, sizeof a, p.done);
    fmt_size(b, sizeof b, p.total);
    if (j->cancelling) snprintf(sub, sizeof sub, "Stopping");
    else if (p.total) snprintf(sub, sizeof sub, "%s %s of %s  \xC2\xB7  Elapsed %s",
                               j->kind == J_CREATE ? "Input" : j->kind == J_TEST ? "Tested" : "Extracted", a, b, el);
    else snprintf(sub, sizeof sub, "Elapsed %s", el);
    double f = p.total ? (double)p.done / (double)p.total : 0;
    if (f > 1) f = 1;
    bare_text(title, .font = app.font, .size = L.font, .weight = BARE_SEMIBOLD, .color = L.text, .nowrap = true,
              .ellipsis = true, .shadow = L.text_shadow);
    bare_text(sub, .font = app.font, .size = 12.5f, .color = L.muted, .nowrap = true, .ellipsis = true,
              .shadow = L.text_shadow);
    char pct[16];
    snprintf(pct, sizeof pct, "%d%%", (int)(f * 100 + 0.5));
    bare_row(.width = BARE_GROW, .height = 4, .radius = 2, .color = L.hairline,
             .a11y = { .role = BARE_ROLE_PROGRESS, .label = title, .value = pct, .now = (float)(f * 100), .max = 100 }) {
        bare_box(.width = 348.0f * (float)f, .height = 4, .radius = 2, .color = L.accent, .animate = L.fast);
    }
    bare_row(.width = BARE_GROW, .justify = BARE_END) {
        BareState s = ui_button(BARE_IDI("arc_job_cancel", (uint32_t)i), 0, j->cancelling ? "Stopping" : "Cancel",
                                !j->cancelling, false);
        if (s.clicked) { j->cancelling = true; arc_cancel(j->job); }
    }
}

static void ended_row(AJob *j, int i) {
    const char *title = "";
    char text[ADDR_MAX * 3 + NAME_MAX_U8 + 200];
    bool problem;
    outcome(j, &title, text, sizeof text, &problem);
    bare_row(.gap = 8, .align = BARE_CENTER) {
        ui_icon(problem ? IC_WARN : IC_CHECK, 16, problem ? L.danger : L.good);
        bare_text(title, .font = app.font, .size = L.font, .weight = BARE_SEMIBOLD, .color = L.text, .shadow = L.text_shadow);
    }
    note(text, L.text);
    if (j->kind == J_CREATE && j->res.status == ARC_OK && j->res.bytes_in) {
        char a[32], b[32], m[120];
        fmt_size(a, sizeof a, j->res.bytes_in);
        fmt_size(b, sizeof b, j->res.bytes_out);
        double ratio = 100.0 * (double)j->res.bytes_out / (double)j->res.bytes_in;
        snprintf(m, sizeof m, "Input %s  \xC2\xB7  Output %s  \xC2\xB7  Ratio %.1f%%", a, b, ratio);
        note(m, L.muted);
    }
    if (j->details) {
        bare_column(.width = BARE_GROW, .padding = 10, .gap = 3, .radius = L.liquid ? 12.0f : 4.0f, .color = L.field,
                    .border = 1, .border_color = L.hairline) {
            for (int k = 0; k < j->nlines; k++)
                bare_text(j->lines[k], .font = app.font, .size = 12, .color = L.text, .shadow = L.text_shadow);
            if (j->more) {
                char more[64];
                snprintf(more, sizeof more, "and %d more", j->more);
                bare_text(more, .font = app.font, .size = 12, .color = L.muted);
            }
        }
    }
    bool can_open = (j->kind == J_EXTRACT || j->kind == J_CREATE) && j->dest[0] &&
                    (j->res.status == ARC_OK || j->res.status == ARC_PARTIAL || j->res.done);
    bare_row(.width = BARE_GROW, .gap = 6, .justify = BARE_END) {
        if (j->nlines && ui_button(BARE_IDI("arc_job_details", (uint32_t)i), 0, j->details ? "Hide details" : "View details",
                                   true, false).clicked)
            j->details = !j->details;
        if (j->kind == J_CREATE && j->res.status == ARC_OK) {
            if (ui_button(BARE_IDI("arc_job_copy", (uint32_t)i), 0, "Copy archive", true, false).clicked) {
                const wchar_t *one = j->archive;
                if (clip_put_files(&one, 1, false, GetActiveWindow())) app_toast("Copied \"%s\"", j->name);
            }
        }
        if (can_open && ui_button(BARE_IDI("arc_job_open", (uint32_t)i), 0, "Open destination", true, false).clicked) {
            app_new_tab(LOC_DIR, j->dest, true);
            if (j->kind == J_CREATE) { Tab *t = active_tab(); if (t) tab_select_soon(t, j->name); }
        }
        if (ui_button(BARE_IDI("arc_job_dismiss", (uint32_t)i), 0, "Dismiss", true, !can_open).clicked) job_drop(j);
    }
}

void ui_arc_panel(void) {
    for (int i = 0; i < MAX_JOBS; i++) {
        AJob *j = &jobs[i];
        if (!j->used) continue;
        if (!j->ended && now_ms() - j->started <= 400 && !j->cancelling) { bare_wake_in(0.45f); continue; }
        char label[NAME_MAX_U8 + 32];
        snprintf(label, sizeof label, "Archive job: %s", j->name);
        bare_column(.id = BARE_IDI("arc_job", (uint32_t)i), .width = 380, .padding = 16, .gap = 9,
                    .radius = L.liquid ? 20.0f : 8.0f, .a11y = { .role = BARE_ROLE_GROUP, .label = label },
                    .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 }, .color = L.liquid ? BARE_RGBA(0, 0, 0, 0) : L.bar,
                    .border = 1, .border_color = L.hairline, .shadow = L.float_shadow, .animate = L.ui) {
            if (j->ended) ended_row(j, i);
            else running_row(j, i);
        }
    }
}
