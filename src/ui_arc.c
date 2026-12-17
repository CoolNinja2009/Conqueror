/* ui_arc.c: archives in the UI. An archive opens as a folder in its tab (arcview.c lists it); this file has the
 * archive actions (Extract all…, Extract selected…, Test integrity, Add files…, Rename, Delete, Quick ZIP, Quick 7z,
 * Compress…, opening an entry), their sheets, and the archive jobs in the transfer panel. The jobs run in ConquerorArc.exe
 * (arc.h). The words come from docs/notes/m5-wording.md. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "plat/plat_ui.h"
#include "arcpath.h"
#include "arcview.h"
#include "clip.h"
#include "db.h"
#include "ops.h"
#include "rules_engine.h"


#define MAX_JOBS 6
#define LISTED 8
#define ELLIPSIS "\xE2\x80\xA6"

typedef enum JobKind { J_EXTRACT = 1, J_TEST, J_CREATE, J_OPEN, J_UPDATE, J_PREVIEW } JobKind;

typedef struct AJob {
    bool used;
    JobKind kind;
    ArcJob *job;
    wchar_t archive[ADDR_MAX];
    char name[NAME_MAX_U8];             /* the archive's file name, for the messages */
    wchar_t dest[ADDR_MAX];             /* extract: the folder; create: the folder of the new archive */
    char dest_u8[ADDR_MAX * 3];
    wchar_t open[ADDR_MAX];             /* J_OPEN: the extracted file to open */
    wchar_t select_in[ADDR_MAX];        /* J_UPDATE: the folder (in the archive) whose item is selected after */
    char select[NAME_MAX_U8];           /* J_UPDATE: that item */
    int count;                          /* entries or source items asked for (0: all) */
    char first[NAME_MAX_U8];            /* the only one, when count is 1 */
    uint64_t started;                   /* ms */
    bool cancelling, tried_saved, asked_apply;
    wchar_t *trying;                    /* a password typed for this job; J_CREATE: the new archive's password */
    bool ended;
    bool arrival;                       /* J_EXTRACT into the rules folder: rules_arrival_begin, before its end */
    ArcResult res;
    ArcProgress prog;
    bool details;
    char lines[LISTED][NAME_MAX_U8 + 120];
    int nlines, more;
} AJob;

static AJob jobs[MAX_JOBS];
static void quick_close(void);
static void delete_close(void);
static void add_close(void);
static void free_paths(wchar_t ***list, int *n);
static void preview_forget(void);
static wchar_t journal_dir[PLAT_PATH_MAX];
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

/* the Quick ZIP / Quick 7z review, and the Compress… sheet (custom) */
static struct {
    bool open, replace_ask, custom, focus;
    uint32_t tab;
    ArcKind kind;
    wchar_t dir[ADDR_MAX];              /* the destination and the output name, once they are checked */
    wchar_t out[NAME_MAX_U8];
    wchar_t **paths;
    int count;
    /* Compress… */
    char name[NAME_MAX_U8], dest[ADDR_MAX * 3], vol_text[32];
    int preset, threads, vol;           /* preset: Store, Fast, Normal, Ultra; threads: 0 = Auto; vol: an index */
    bool solid, encrypt, hide_names;
    struct { uint64_t size, mtime; uint32_t attr; } *stamps;   /* each source when the sheet opened */
    char changed[NAME_MAX_U8];          /* the first source that moved or changed: Some items changed */
    ArcMethod method;                   /* AUTO, or one of the format's methods */
    int dict;                           /* the dictionary as a power of two; 0 = Auto */
    bool save_ask;                      /* Save preset… asks before it saves */
    char pw[256], pw2[256];
    const char *error_title;
    char error[ADDR_MAX * 3 + 200];
} K;

/* the Rename sheet (one entry) */
static struct {
    bool open, focus;
    wchar_t path[ADDR_MAX];             /* the folder in the archive */
    char old[NAME_MAX_U8], name[NAME_MAX_U8], error[300];
} R;

/* the Delete question */
static struct {
    bool open, first_dir;
    wchar_t path[ADDR_MAX];
    wchar_t **items;                    /* paths in the archive */
    int count;
    char first[NAME_MAX_U8];
} DL;

/* items to add, when some names are taken: the Replace question */
static struct {
    bool open;
    wchar_t path[ADDR_MAX];             /* the folder in the archive */
    wchar_t **paths;
    bool *taken;
    int count, ntaken;
    char first_taken[NAME_MAX_U8];
} AD;

/* ---- small things ------------------------------------------------------------------------------------------ */

static void wipe(wchar_t **pw) {
    if (!*pw) return;
    plat_secure_zero(*pw, wcslen(*pw) * sizeof(wchar_t));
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
    if (j->arrival) rules_arrival_end();
    arc_free(j->job);
    wipe(&j->trying);
    memset(j, 0, sizeof *j);
}

/* ---- start ------------------------------------------------------------------------------------------------- */

void ui_arc_init(void) {
    arcview_init(app_wake);
    next_job_id = (uint32_t)plat_ticks_ms() * 2654435761u;
    const wchar_t *db = db_file();
    wchar_t dir[PLAT_PATH_MAX];
    if (db && db[0] && path_parent(db, dir, PLAT_PATH_MAX) && path_join(journal_dir, PLAT_PATH_MAX, dir, L"archive-jobs")) {
        plat_make_dir(journal_dir);
        int n = arc_recover(journal_dir);   /* a create or update that was cut off: its temporary files go */
        if (n > 0) app_toast("An interrupted archive job was cleaned up. The original archives were kept.");
    }
}

void ui_arc_quit(void) {
    for (int i = 0; i < MAX_JOBS; i++)
        if (jobs[i].used) job_drop(&jobs[i]);
    quick_close();
    delete_close();
    add_close();
    preview_forget();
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

/* Why entries of this archive can't be added, renamed or deleted, or NULL. The engine changes ZIP, 7z and tar
 * archives in one file; a compressed tar, a split archive and RAR stay as they are. */
static const char *change_refusal(const ArcView *v) {
    static char other[160];
    size_t n = wcslen(v->archive);
    switch (v->format) {
    case AV_RAR:
        return "Can't change a RAR archive. RAR archives are read-only here. Extract the files, then compress them "
               "into a new 7z or ZIP archive.";
    case AV_TGZ:
        return "tar.gz archives are created and extracted, not edited in place. Extract the files, change them, then "
               "compress them again.";
    case AV_OTHER: {
        const wchar_t *dot = wcsrchr(path_leaf(v->archive), L'.');
        char ext[32] = "these";
        if (dot && dot[1]) {
            u8_from_w(ext, sizeof ext, dot + 1, -1);
            for (char *c = ext; *c; c++)
                if (*c >= 'a' && *c <= 'z') *c = (char)(*c - 'a' + 'A');
        }
        snprintf(other, sizeof other, "This action isn't available for %s archives.", ext);
        return other;
    }
    default:
        break;
    }
    if (n > 4 && !_wcsicmp(v->archive + n - 4, L".001"))
        return "Can't change a split archive. Extract the files, then compress them into a new archive.";
    return NULL;
}

/* An update of this archive is running: one at a time, since each one starts from the archive as it is. */
static bool updating(const wchar_t *archive) {
    for (int i = 0; i < MAX_JOBS; i++)
        if (jobs[i].used && !jobs[i].ended && jobs[i].kind == J_UPDATE && !_wcsicmp(jobs[i].archive, archive)) return true;
    return false;
}

bool ui_arc_can_change(const Tab *t) {
    wchar_t a[ADDR_MAX], in[ADDR_MAX];
    ArcView *v = view_of(t, a, ADDR_MAX, in, ADDR_MAX);
    return v && v->state == AV_READY && !change_refusal(v) && !updating(v->archive) && free_slot() >= 0;
}

bool ui_arc_can_rename(const Tab *t) { return ui_arc_can_change(t) && selected_rows(t) == 1; }
bool ui_arc_can_delete(const Tab *t) { return ui_arc_can_change(t) && selected_rows(t) > 0; }

/* Why an action in an archive tab can't be done here (the disabled control's tooltip), or NULL. */
const char *ui_arc_why_not(const Tab *t, int action) {
    wchar_t a[ADDR_MAX], in[ADDR_MAX];
    ArcView *v = view_of(t, a, ADDR_MAX, in, ADDR_MAX);
    if (!v) return NULL;
    if (action == UI_ARC_CHANGE || action == UI_ARC_RENAME || action == UI_ARC_DELETE) {
        const char *why = change_refusal(v);
        if (why) return why;
        if (updating(v->archive)) return "Wait for the archive to finish updating, then try again.";
        if (action == UI_ARC_RENAME && selected_rows(t) > 1) return "Select one entry to rename.";
        if (action != UI_ARC_CHANGE && !selected_rows(t)) return "Select an entry to extract, rename or delete.";
        return NULL;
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
    PlatErr e = plat_make_dirs(dest);
    return e == PLAT_ERR_SUCCESS || e == PLAT_ERR_ALREADY_EXISTS || e == PLAT_ERR_FILE_EXISTS;
}

/* True when an extraction to dest can write into the rules folder: dest is the rules folder, a folder in it, or a
 * folder that has the rules folder in it. */
static bool reaches_rules(const wchar_t *dest) {
    const wchar_t *rf = rules_folder();
    if (!dest || !dest[0] || !rf || !rf[0]) return false;
    if (rules_in_folder(dest)) return true;
    size_t n = wcslen(dest);
    while (n > 0 && dest[n - 1] == L'\\') n--;
    return n > 0 && wcslen(rf) > n && !_wcsnicmp(rf, dest, n) && rf[n] == L'\\';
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
    r.expect_size = v->size;     /* the indices are valid for the archive as it was listed */
    r.expect_mtime = v->mtime;
    /* Files from an archive in the rules folder need review, also when they replace a reviewed file. Each reload
     * from here to the end of the job (job_ended) marks them. */
    bool arrival = reaches_rules(dest);
    if (arrival) rules_arrival_begin(RULE_SRC_ARCHIVE);
    start_job(j, &r);
    if (arrival) {
        if (j->job) j->arrival = true;
        else rules_arrival_end();   /* 7-Zip did not start: start_job dropped the job */
    }
    free(idx);
}

void ui_arc_extract_selected_to(Tab *t, const wchar_t *dest) {
    if (ui_arc_in_archive(dest)) { app_toast("Extract the entries to a folder first, then add them to the archive."); return; }
    extract_to(t, true, dest);
}

/* ---- dragging entries out ------------------------------------------------------------------------------------- */

struct ArcDrag {
    wchar_t archive[ADDR_MAX], base[ADDR_MAX], dir[ADDR_MAX];
    uint32_t *idx;
    int n;
    wchar_t **names;                    /* the selected rows, as they are named under base */
    int name_count;
    wchar_t *password;                  /* the one that opened the archive, if any */
    uint64_t size, mtime;               /* the archive as it was listed */
    bool done;
    wchar_t **paths;                    /* after files: dir\name for each name that was written */
    int got;
};

void ui_arc_drag_end(ArcDrag *d) {
    if (!d) return;
    /* The drop is done (or a transfer of Conqueror copies the files now). The drop target is not known here. When a
     * dragged name is a file of the rules folder, the drop can replace it, also after this call: rules_arrived marks
     * the changes of each reload in the next 60 seconds. A new name needs review anyway. */
    const wchar_t *rf = rules_folder();
    bool rules = false;
    for (int i = 0; d->got > 0 && rf && rf[0] && i < d->name_count && !rules; i++) {
        wchar_t p[ADDR_MAX];
        rules = path_join(p, ADDR_MAX, rf, d->names[i]) && plat_attrs(p) != PLAT_ATTR_INVALID;
    }
    if (rules) rules_arrived(RULE_SRC_ARCHIVE);
    free(d->idx);
    for (int i = 0; i < d->name_count; i++) free(d->names[i]);
    free(d->names);
    for (int i = 0; i < d->got; i++) free(d->paths[i]);
    free(d->paths);
    if (d->password) { plat_secure_zero(d->password, wcslen(d->password) * sizeof(wchar_t)); free(d->password); }
    free(d);
}

ArcDrag *ui_arc_drag_begin(Tab *t) {
    wchar_t archive[ADDR_MAX], inner[ADDR_MAX];
    ArcView *v = view_of(t, archive, ADDR_MAX, inner, ADDR_MAX);
    if (!v || v->state != AV_READY) return NULL;
    if (v->any_encrypted && !v->password) {
        app_toast("These entries need the archive's password. Use Extract selected, then drag the files.");
        return NULL;
    }
    ArcDrag *d = calloc(1, sizeof *d);
    int rows = selected_rows(t);
    if (!d || !rows || !(d->names = calloc((size_t)rows, sizeof *d->names))) { free(d); return NULL; }
    char first[NAME_MAX_U8];
    d->n = selected_indices(t, v, inner, &d->idx, first, sizeof first);
    for (int i = 0; i < tab_count(t) && d->name_count < rows; i++) {
        const FsEntry *e = tab_at(t, i);
        if (!(t->sel.count ? tab_selected(t, e->id) : e->id == t->focus)) continue;
        wchar_t w[NAME_MAX_U8];
        w_from_u8(w, countof(w), e->name, -1);
        if ((d->names[d->name_count] = w_dup(w))) d->name_count++;
    }
    if (!d->n || !d->name_count) { ui_arc_drag_end(d); return NULL; }
    wcsncpy(d->archive, archive, ADDR_MAX - 1);
    wcsncpy(d->base, inner, ADDR_MAX - 1);
    if (v->password) d->password = w_dup(v->password);
    d->size = v->size;
    d->mtime = v->mtime;
    return d;
}

/* Runs inside Windows's drag loop, when the drop target asks for the files: the UI waits until the entries are
 * out. A wrong or missing password ends the job, and the target gets no files. */
int ui_arc_drag_files(ArcDrag *d, const wchar_t *const **paths) {
    *paths = NULL;
    if (!d) return 0;
    if (!d->done) {
        d->done = true;
        wchar_t tmp[PLAT_PATH_MAX];
        plat_temp_dir(tmp, PLAT_PATH_MAX);
        _snwprintf(d->dir, ADDR_MAX, L"%lsConqueror-open\\drag-%08x", tmp, next_job_id++);
        d->dir[ADDR_MAX - 1] = 0;
        if (!make_dest(d->dir) || !(d->paths = calloc((size_t)d->name_count, sizeof *d->paths))) return 0;
        ArcRequest r;
        memset(&r, 0, sizeof r);
        r.op = ARC_OP_EXTRACT;
        r.archive = d->archive;
        r.dest = d->dir;
        r.base = d->base;
        r.indices = d->idx;
        r.index_count = (uint32_t)d->n;
        r.rule = ARC_RULE_REPLACE;
        r.expect_size = d->size;
        r.expect_mtime = d->mtime;
        ArcJob *j = arc_start(&r, NULL, NULL);
        if (!j) return 0;
        ArcResult res;
        bool asked = false;
        bool cancelled = false;
        uint64_t t0 = plat_ticks_ms();
        while (!arc_finished(j, &res)) {
            if (!cancelled && plat_ticks_ms() - t0 > 30000) {   /* too long: stop, and the target gets no files */
                cancelled = true;
                arc_cancel(j);
                app_toast("The extraction took too long. Try again.");
            }
            ArcQuestion q;
            if (arc_question(j, &q)) {
                if (q.kind == ARC_ASK_PASSWORD) {
                    arc_answer_password(j, asked ? NULL : d->password);   /* once: a second ask means it was wrong */
                    asked = true;
                } else {
                    arc_answer_conflict(j, ARC_RULE_REPLACE, true);
                }
            }
            plat_sleep(10);
        }
        arc_free(j);
        ui_dnd_log("drag out of %ls: status %d, %u done", d->archive, (int)res.status, res.done);
        if (res.status != ARC_OK && res.status != ARC_PARTIAL) return 0;
        for (int i = 0; i < d->name_count; i++) {
            wchar_t p[ADDR_MAX];
            if (path_join(p, ADDR_MAX, d->dir, d->names[i]) && plat_attrs(p) != PLAT_ATTR_INVALID &&
                (d->paths[d->got] = w_dup(p)))
                d->got++;
        }
    }
    *paths = (const wchar_t *const *)d->paths;
    return d->got;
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
    wchar_t tmp[PLAT_PATH_MAX], dest[ADDR_MAX], leaf[NAME_MAX_U8];
    plat_temp_dir(tmp, PLAT_PATH_MAX);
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
    r.expect_size = v->size;
    r.expect_mtime = v->mtime;
    start_job(j, &r);
    free(idx);
}

/* ---- preview copies ---------------------------------------------------------------------------------------- */

/* The preview pane shows an entry from a copy: one small entry at a time, extracted to a folder of its own (a
 * picture is cached by its path), removed when the focus moves on. A preview never asks for a password. */
static struct {
    wchar_t archive[ADDR_MAX];
    uint64_t id, gen;
    int job;
    wchar_t dir[ADDR_MAX], path[ADDR_MAX];
    bool ready;
} PV = { .job = -1 };

static void preview_forget(void) {
    if (PV.job >= 0 && jobs[PV.job].used && jobs[PV.job].kind == J_PREVIEW && jobs[PV.job].job) {
        jobs[PV.job].cancelling = true;
        arc_cancel(jobs[PV.job].job);
    }
    if (PV.path[0]) plat_delete_file(PV.path);
    if (PV.dir[0]) plat_remove_dir(PV.dir);
    memset(&PV, 0, sizeof PV);
    PV.job = -1;
}

const wchar_t *ui_arc_preview_path(Tab *t, const FsEntry *e) {
    wchar_t archive[ADDR_MAX], inner[ADDR_MAX];
    ArcView *v = view_of(t, archive, ADDR_MAX, inner, ADDR_MAX);
    if (!v || v->state != AV_READY || !e || fs_is_dir(e) || e->size > (16u << 20)) return NULL;
    if (PV.id == e->id && PV.gen == v->gen && !_wcsicmp(PV.archive, archive)) return PV.ready ? PV.path : NULL;
    preview_forget();
    PV.id = e->id;
    PV.gen = v->gen;
    wcsncpy(PV.archive, archive, ADDR_MAX - 1);
    if ((v->any_encrypted && !v->password) || free_slot() < 0) return NULL;
    uint64_t id = e->id;
    uint32_t *idx = NULL;
    if (arcview_indices(v, inner, &id, 1, NULL, 0, &idx) != 1) { free(idx); return NULL; }
    wchar_t tmp[PLAT_PATH_MAX], leaf[NAME_MAX_U8];
    plat_temp_dir(tmp, PLAT_PATH_MAX);
    _snwprintf(PV.dir, ADDR_MAX, L"%lsConqueror-open\\preview-%08x", tmp, next_job_id++);
    PV.dir[ADDR_MAX - 1] = 0;
    w_from_u8(leaf, countof(leaf), e->name, -1);
    AJob *j = make_dest(PV.dir) && path_join(PV.path, ADDR_MAX, PV.dir, leaf) ? new_job(J_PREVIEW, archive) : NULL;
    if (!j) { free(idx); PV.path[0] = 0; return NULL; }
    PV.job = (int)(j - jobs);
    wcsncpy(j->dest, PV.dir, ADDR_MAX - 1);
    ArcRequest r;
    memset(&r, 0, sizeof r);
    r.op = ARC_OP_EXTRACT;
    r.archive = archive;
    r.dest = PV.dir;
    r.base = inner;
    r.indices = idx;
    r.index_count = 1;
    r.rule = ARC_RULE_REPLACE;
    r.expect_size = v->size;
    r.expect_mtime = v->mtime;
    start_job(j, &r);
    free(idx);
    if (!jobs[PV.job].used) PV.job = -1;
    return NULL;
}

/* True while the preview copy of this entry is extracted (its J_PREVIEW job is in work). False when the copy is
 * there, when it failed, or when the entry gets no copy (a large entry, a password). */
bool ui_arc_preview_busy(Tab *t, const FsEntry *e) {
    wchar_t archive[ADDR_MAX], inner[ADDR_MAX];
    ArcView *v = e ? view_of(t, archive, ADDR_MAX, inner, ADDR_MAX) : NULL;
    if (!v || PV.id != e->id || PV.gen != v->gen || _wcsicmp(PV.archive, archive) != 0) return false;
    return !PV.ready && PV.job >= 0 && jobs[PV.job].used && jobs[PV.job].kind == J_PREVIEW;
}

/* Removes the folders entries were opened from in an earlier run. */
static void clean_open_folders(void) {
    wchar_t tmp[PLAT_PATH_MAX], root[PLAT_PATH_MAX + 32];
    plat_temp_dir(tmp, PLAT_PATH_MAX);
    _snwprintf(root, countof(root), L"%lsConqueror-open", tmp);
    root[countof(root) - 1] = 0;
    if (plat_attrs(root) == PLAT_ATTR_INVALID) return;
    plat_delete_tree_quiet(root);   /* a file still open in an app stays, and goes next time */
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
    if (ok && j->trying && v && j->kind != J_CREATE) {   /* the password that worked is kept with the archive's view */
        wipe(&v->password);
        v->password = j->trying;
        j->trying = NULL;
    }
    wipe(&j->trying);
    arc_free(j->job);
    j->job = NULL;
    j->ended = true;
    if (j->arrival) {   /* see extract_to */
        j->arrival = false;
        rules_arrival_end();
    }
    if (j->kind == J_PREVIEW) {
        if (PV.job == (int)(j - jobs)) {
            PV.job = -1;
            PV.ready = j->res.status == ARC_OK;
        }
        job_drop(j);
        app_wake();
        return;
    }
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
    if (j->kind == J_UPDATE) {
        if (v) arcview_reload(v);   /* the new list now, not at the next check of the file */
        if (j->res.status == ARC_REFUSED && j->res.refusal == ARC_REFUSE_CHANGED) return;   /* the panel says so */
        if (ok) {
            Tab *t = active_tab();
            if (j->select[0] && t && t->kind == LOC_DIR && t->path && !_wcsicmp(t->path, j->select_in))
                tab_select_soon(t, j->select);
            app_toast("Archive updated. Updated \"%s\" in %s.", j->name, j->dest_u8);
            job_drop(j);
            return;
        }
    }
    if ((j->res.status == ARC_CANCELLED || j->res.status == ARC_NO_PASSWORD) && j->res.done == 0) {
        if (j->kind == J_UPDATE) app_toast("Update canceled. The original archive was not changed.");
        else if (j->kind == J_CREATE) app_toast("Compression canceled. The incomplete archive was removed.");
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
                if (j->kind == J_PREVIEW) {   /* only the password that opened the archive; never a question */
                    bool saved = v && v->password && !q.wrong && !j->tried_saved;
                    j->tried_saved = true;
                    arc_answer_password(j->job, saved ? v->password : NULL);
                } else if (j->kind == J_CREATE && j->trying && !j->tried_saved) {   /* the password typed in Compress… */
                    j->tried_saved = true;
                    arc_answer_password(j->job, j->trying);
                } else if (j->kind == J_CREATE) {
                    arc_answer_password(j->job, NULL);
                } else if (v && v->password && !q.wrong && !j->tried_saved) {   /* the one that opened the archive */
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

static const wchar_t *ext_of_kind(ArcKind k) { return k == ARC_KIND_ZIP ? L".zip" : k == ARC_KIND_7Z ? L".7z" : L".tar.gz"; }
static const char *kind_name(ArcKind k) { return k == ARC_KIND_ZIP ? "ZIP" : k == ARC_KIND_7Z ? "7z" : "tar.gz"; }

static void quick_close(void) {
    free_paths(&K.paths, &K.count);
    free(K.stamps);
    K.stamps = NULL;
    plat_secure_zero(K.pw, sizeof K.pw);
    plat_secure_zero(K.pw2, sizeof K.pw2);
    K.open = false;
}

/* K for the selection of t: the sources, the destination (t's folder) and the name without an extension: the
 * selected item's name, or the folder's when several are selected. */
static bool compress_begin(Tab *t, ArcKind kind, wchar_t *base, int cap) {
    if (!ui_arc_can_compress(t)) return false;
    wchar_t **paths = NULL;
    int n = ui_xfer_selection(t, &paths);
    if (n <= 0) return false;
    quick_close();
    memset(&K, 0, sizeof K);
    K.tab = t->uid;
    K.kind = kind;
    K.paths = paths;
    K.count = n;
    K.stamps = calloc((size_t)n, sizeof *K.stamps);
    for (int i = 0; K.stamps && i < n; i++) {
        PlatStat a;
        if (!plat_stat(paths[i], &a)) continue;   /* attr 0: gone already */
        K.stamps[i].attr = a.attrs;
        K.stamps[i].size = a.size;
        K.stamps[i].mtime = a.written;
    }
    wcsncpy(K.dir, t->path, ADDR_MAX - 1);
    if (n == 1) stem_of(path_leaf(paths[0]), base, cap);
    else wcsncpy(base, path_leaf(t->path), (size_t)cap - 1);
    if (n == 1 && !base[0]) wcsncpy(base, path_leaf(paths[0]), (size_t)cap - 1);
    if (n == 1) {   /* a file's own extension goes: "report.pdf" gives "report.zip" */
        uint32_t a = plat_attrs(paths[0]);
        wchar_t *dot = wcsrchr(base, L'.');
        if (a != PLAT_ATTR_INVALID && !(a & PLAT_ATTR_DIRECTORY) && dot && dot != base) *dot = 0;
    }
    if (!base[0]) wcscpy(base, L"Archive");
    return true;
}

void ui_arc_quick(Tab *t, bool seven) {
    ArcKind kind = seven ? ARC_KIND_7Z : ARC_KIND_ZIP;
    wchar_t base[NAME_MAX_U8] = L"";
    if (!compress_begin(t, kind, base, countof(base) - 8)) return;
    K.open = true;
    K.preset = 2;
    K.solid = seven;
    wcscat(base, ext_of_kind(kind));
    if (!ops_free_name(K.dir, base, K.out, countof(K.out))) wcsncpy(K.out, base, countof(K.out) - 1);
}

static void preset_load(void);

void ui_arc_compress(Tab *t) {
    wchar_t base[NAME_MAX_U8] = L"", free_name[NAME_MAX_U8], with[NAME_MAX_U8];
    if (!compress_begin(t, ARC_KIND_ZIP, base, countof(base) - 8)) return;
    K.open = K.custom = K.focus = true;
    K.preset = 2;
    K.solid = true;
    preset_load();
    _snwprintf(with, countof(with), L"%ls.zip", base);   /* the suggested name is free for ZIP, the first format */
    with[countof(with) - 1] = 0;
    if (ops_free_name(K.dir, with, free_name, countof(free_name))) {
        size_t n = wcslen(free_name);
        if (n > 4) free_name[n - 4] = 0;
        u8_from_w(K.name, sizeof K.name, free_name, -1);
    } else u8_from_w(K.name, sizeof K.name, base, -1);
    u8_from_w(K.dest, sizeof K.dest, K.dir, -1);
}

/* The methods of a format in the order of the Method chips, Auto first; 0 for a format with no choice. */
static const ArcMethod zip_methods[] = { ARC_METHOD_AUTO, ARC_METHOD_DEFLATE, ARC_METHOD_DEFLATE64, ARC_METHOD_BZIP2,
                                         ARC_METHOD_LZMA, ARC_METHOD_PPMD };
static const ArcMethod seven_methods[] = { ARC_METHOD_AUTO, ARC_METHOD_LZMA2, ARC_METHOD_LZMA, ARC_METHOD_PPMD,
                                           ARC_METHOD_BZIP2 };

static int methods_of(ArcKind k, const ArcMethod **out) {
    *out = k == ARC_KIND_ZIP ? zip_methods : k == ARC_KIND_7Z ? seven_methods : NULL;
    return k == ARC_KIND_ZIP ? (int)countof(zip_methods) : k == ARC_KIND_7Z ? (int)countof(seven_methods) : 0;
}

static const char *method_name(ArcMethod m) {
    static const char *const names[] = { "Auto", "LZMA2", "LZMA", "PPMd", "BZip2", "Deflate", "Deflate64" };
    return m >= ARC_METHOD_AUTO && m <= ARC_METHOD_DEFLATE64 ? names[m] : "Auto";
}

static bool method_ok(ArcKind k, ArcMethod m) {
    const ArcMethod *ms;
    int n = methods_of(k, &ms);
    for (int i = 0; i < n; i++)
        if (ms[i] == m) return true;
    return m == ARC_METHOD_AUTO;
}

/* Auto is LZMA2 for 7z and Deflate for ZIP and tar.gz. */
static ArcMethod method_used(ArcKind k, ArcMethod m) {
    return m != ARC_METHOD_AUTO ? m : k == ARC_KIND_7Z ? ARC_METHOD_LZMA2 : ARC_METHOD_DEFLATE;
}

/* The Dictionary chips: Auto and the sizes, as powers of two. */
static const int dict_logs[] = { 0, 20, 24, 26, 28, 29 };
static const char *const dict_names[] = { "Auto", "1 MB", "16 MB", "64 MB", "256 MB", "512 MB" };

/* The largest dictionary of the method as a power of two; 0 when it has none (Deflate, BZip2). */
static int dict_max(ArcKind k, ArcMethod m) {
    m = method_used(k, m);
    if (k == ARC_KIND_TGZ || k == ARC_KIND_TAR) return 0;
    if (m == ARC_METHOD_PPMD) return k == ARC_KIND_ZIP ? 28 : 29;   /* ZIP's PPMd takes 256 MB at most */
    return m == ARC_METHOD_LZMA2 || m == ARC_METHOD_LZMA ? 29 : 0;
}

/* What compression is expected to use: Deflate little for each thread; BZip2 about 10 MB for each thread; LZMA
 * about 11.5 times its dictionary (LZMA2 for each pair of threads); PPMd its model memory. ZIP compresses one
 * file on each thread; gzip uses one small window. */
static uint64_t memory_for(ArcKind kind, int preset, int threads, ArcMethod method, int dict_log) {
    uint64_t cpus = (uint64_t)plat_cpu_count();
    uint64_t th = threads > 0 ? (uint64_t)threads : cpus;
    if (preset == 0 || kind == ARC_KIND_TAR || kind == ARC_KIND_TGZ) return 1000000;
    ArcMethod m = method_used(kind, method);
    if (m == ARC_METHOD_DEFLATE || m == ARC_METHOD_DEFLATE64) return th * (preset == 3 ? 4000000u : 2000000u);
    if (m == ARC_METHOD_BZIP2) return th * 10000000u;
    uint64_t encoders = kind == ARC_KIND_ZIP ? th : m == ARC_METHOD_LZMA2 ? (th + 1) / 2 : 1;
    if (m == ARC_METHOD_PPMD) {
        static const uint64_t mem[4] = { 0, 4u << 20, 16u << 20, 192u << 20 };
        return encoders * ((dict_log ? 1ull << dict_log : mem[preset]) + 2000000u);
    }
    static const uint64_t dict[4] = { 0, 1u << 20, 16u << 20, 64u << 20 };
    return encoders * ((dict_log ? 1ull << dict_log : dict[preset]) * 23 / 2 + 6000000u);
}

/* Save preset…: one saved set of options, without passwords, that Compress… opens with. */
#define PRESET_KEY "archive.compress_preset"

static void preset_save(void) {
    char v[96];
    snprintf(v, sizeof v, "1 %d %d %d %d %d %d %d %d %d %s", (int)K.kind, K.preset, (int)K.method, K.dict, K.threads,
             K.solid, K.vol, K.encrypt, K.hide_names, K.vol_text);
    db_set_text(PRESET_KEY, v);
}

static const uint64_t volumes[] = { 0, 5000000, 10000000, 25000000, 50000000, 100000000 };
#define VOL_OTHER ((int)countof(volumes))

/* The saved preset into K, when there is one and each value is one the sheet can show. */
static void preset_load(void) {
    char v[96];
    int f[9], used = 0;
    if (!db_get_text(PRESET_KEY, v, sizeof v)) return;
    if (sscanf(v, "1 %d %d %d %d %d %d %d %d %d %n", &f[0], &f[1], &f[2], &f[3], &f[4], &f[5], &f[6], &f[7], &f[8],
               &used) != 9) return;
    ArcKind kind = (ArcKind)f[0];
    bool dict_ok = false;
    for (int i = 0; i < (int)countof(dict_logs); i++) dict_ok |= dict_logs[i] == f[3];
    if ((kind != ARC_KIND_ZIP && kind != ARC_KIND_7Z && kind != ARC_KIND_TGZ) || f[1] < 0 || f[1] > 3 ||
        !method_ok(kind, (ArcMethod)f[2]) || !dict_ok || f[4] < 0 || f[4] > 64 || f[6] < 0 || f[6] > VOL_OTHER)
        return;
    K.kind = kind;
    K.preset = f[1];
    K.method = (ArcMethod)f[2];
    K.dict = f[3];
    K.threads = f[4];
    K.solid = f[5] != 0;
    K.vol = f[6];
    K.encrypt = f[7] != 0;
    K.hide_names = f[8] != 0;
    snprintf(K.vol_text, sizeof K.vol_text, "%s", v + used);
}

/* "20 MB", "1.5 GB", "700 KB" or a number of bytes; 0 when it can't be read. */
static uint64_t parse_size(const char *text) {
    char *end;
    double v = strtod(text, &end);
    if (end == text || v <= 0) return 0;
    while (*end == ' ') end++;
    double unit = 1;
    if (!_strnicmp(end, "KB", 2) || ((*end == 'k' || *end == 'K') && !end[1])) unit = 1e3;
    else if (!_strnicmp(end, "MB", 2) || ((*end == 'm' || *end == 'M') && !end[1])) unit = 1e6;
    else if (!_strnicmp(end, "GB", 2) || ((*end == 'g' || *end == 'G') && !end[1])) unit = 1e9;
    else if (*end && _stricmp(end, "B") && _stricmp(end, "bytes")) return 0;
    double b = v * unit;
    return b >= 65536 && b < 1e15 ? (uint64_t)b : 0;
}

/* True, with K.changed set, when a source is gone, is now a file instead of a folder (or the reverse), or is a
 * file with another size or time than when the sheet opened. A folder's own time changes with its items, so
 * folders are only checked for existence. */
static bool sources_changed(void) {
    for (int i = 0; K.stamps && i < K.count; i++) {
        PlatStat a;
        bool ok = plat_stat(K.paths[i], &a);
        bool dir = ok && (a.attrs & PLAT_ATTR_DIRECTORY);
        bool was_dir = (K.stamps[i].attr & PLAT_ATTR_DIRECTORY) != 0;
        bool same = ok && K.stamps[i].attr && dir == was_dir;
        if (same && !dir) {
            uint64_t size = a.size;
            uint64_t mtime = a.written;
            same = size == K.stamps[i].size && mtime == K.stamps[i].mtime;
        }
        if (!same) {
            u8_from_w(K.changed, sizeof K.changed, path_leaf(K.paths[i]), -1);
            return true;
        }
    }
    return false;
}

static void start_create(bool replace);

/* Starts the job unless a source changed since the sheet opened; then Some items changed asks instead. */
static bool start_checked(bool replace) {
    if (sources_changed()) return false;
    start_create(replace);
    return true;
}

static void start_create(bool replace) {
    Tab *t = app_tab_by_uid(K.tab);
    wchar_t archive[ADDR_MAX];
    if (!path_join(archive, ADDR_MAX, K.dir, K.out)) return;
    AJob *j = new_job(J_CREATE, archive);
    if (!j) return;
    bool seven = K.kind == ARC_KIND_7Z, tgz = K.kind == ARC_KIND_TGZ;
    if (K.custom && K.encrypt && !tgz) {   /* answered when the worker asks; wiped when the job ends */
        wchar_t w[256];
        w_from_u8(w, countof(w), K.pw, -1);
        j->trying = w_dup(w);
        plat_secure_zero(w, sizeof w);
    }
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
    static const int levels[4] = { 0, 1, 5, 9 };
    r.kind = K.kind;
    r.level = levels[K.preset & 3];
    r.solid = seven && K.solid;
    if (K.custom) {
        r.threads = K.threads;
        r.method = method_ok(K.kind, K.method) ? K.method : ARC_METHOD_AUTO;
        r.dict_log = dict_max(K.kind, r.method) >= K.dict ? K.dict : 0;
        r.volume_size = tgz ? 0 : K.vol == VOL_OTHER ? parse_size(K.vol_text) : volumes[K.vol];
        r.password = K.encrypt && !tgz;
        r.encrypt_headers = r.password && seven && K.hide_names;
    }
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

bool ui_arc_in_archive(const wchar_t *path) {
    wchar_t a[ADDR_MAX], in[ADDR_MAX];
    return path && arcview_split(path, a, ADDR_MAX, in, ADDR_MAX);
}

/* ---- changes: add, rename and delete, as one update job ---------------------------------------------------- */

static void free_paths(wchar_t ***list, int *n) {
    for (int i = 0; *list && i < *n; i++) free((*list)[i]);
    free(*list);
    *list = NULL;
    *n = 0;
}

/* inner\leaf, or leaf at the archive's root */
static bool inner_join(wchar_t *out, int cap, const wchar_t *inner, const wchar_t *leaf) {
    int n = inner[0] ? _snwprintf(out, (size_t)cap, L"%ls\\%ls", inner, leaf) : _snwprintf(out, (size_t)cap, L"%ls", leaf);
    if (n < 0 || n >= cap) { out[0] = 0; return false; }
    return true;
}

/* An entry is at path, or a folder is (folders may only be implied by the paths below them). */
static bool taken_in(const ArcView *v, const wchar_t *path) {
    size_t n = wcslen(path);
    for (int i = 0; i < v->count; i++) {
        const wchar_t *p = v->ents[i].path;
        if (!_wcsnicmp(p, path, n) && (p[n] == 0 || p[n] == L'\\')) return true;
    }
    return false;
}

static const char *name_problem(OpsName k, const char *name, char *buf, int cap) {
    switch (k) {
    case OPS_NAME_EMPTY: return "Enter a name.";
    case OPS_NAME_CHARS: return "Names can't contain \\ / : * ? \" < > |. Choose another name.";
    case OPS_NAME_RESERVED: snprintf(buf, (size_t)cap, "\"%s\" is reserved by Windows. Choose another name.", name); return buf;
    case OPS_NAME_DOTS: return "Use a name other than . or .., and remove any space or period at the end.";
    case OPS_NAME_LONG: return "That name is too long. Use 255 characters or fewer.";
    default: return NULL;
    }
}

/* One update of v's archive: the engine writes a temporary sibling, checks it, then puts it in place. The archive
 * must be as it was listed (size and time); encrypted entries keep their password, and hidden names stay hidden. */
static void start_update(ArcView *v, const ArcUpdateOp *ops, int n, const wchar_t *folder, const char *select) {
    AJob *j = new_job(J_UPDATE, v->archive);
    if (!j) return;
    if (!path_parent(v->archive, j->dest, ADDR_MAX)) j->dest[0] = 0;
    u8_from_w(j->dest_u8, sizeof j->dest_u8, j->dest, -1);
    j->count = n;
    if (folder) wcsncpy(j->select_in, folder, ADDR_MAX - 1);
    if (select) snprintf(j->select, sizeof j->select, "%s", select);
    ArcRequest r;
    memset(&r, 0, sizeof r);
    r.op = ARC_OP_UPDATE;
    r.archive = v->archive;
    r.edits = ops;
    r.edit_count = n;
    r.journal_dir = journal_dir[0] ? journal_dir : NULL;
    r.job_id = next_job_id++;
    r.expect_size = v->size;
    r.expect_mtime = v->mtime;
    r.password = v->any_encrypted || v->names_hidden;   /* new entries get the archive's password */
    r.encrypt_headers = v->names_hidden;
    start_job(j, &r);
}

/* The one row the action is for: the selected one, or the focused one with nothing selected. */
static const FsEntry *one_row(Tab *t) {
    if (t->sel.count > 1) return NULL;
    for (int i = 0, n = tab_count(t); i < n; i++) {
        const FsEntry *e = tab_at(t, i);
        if (t->sel.count ? tab_selected(t, e->id) : e->id == t->focus) return e;
    }
    return NULL;
}

void ui_arc_rename(Tab *t) {
    if (!ui_arc_can_rename(t)) {
        if (ui_arc_ready(t) && selected_rows(t) > 1) app_toast("Select one entry to rename.");
        return;
    }
    const FsEntry *e = one_row(t);
    if (!e) return;
    memset(&R, 0, sizeof R);
    R.open = R.focus = true;
    wcsncpy(R.path, t->path, ADDR_MAX - 1);
    snprintf(R.old, sizeof R.old, "%s", e->name);
    snprintf(R.name, sizeof R.name, "%s", e->name);
}

static void rename_submit(void) {
    wchar_t archive[ADDR_MAX], inner[ADDR_MAX], wn[NAME_MAX_U8], wo[NAME_MAX_U8], from[ADDR_MAX], to[ADDR_MAX];
    ArcView *v = arcview_split(R.path, archive, ADDR_MAX, inner, ADDR_MAX) ? arcview_find(archive, false) : NULL;
    if (!v || v->state != AV_READY) { R.open = false; return; }
    w_from_u8(wn, countof(wn), R.name, -1);
    w_from_u8(wo, countof(wo), R.old, -1);
    char buf[300];
    const char *problem = name_problem(ops_check_name(wn), R.name, buf, sizeof buf);
    if (problem) { snprintf(R.error, sizeof R.error, "%s", problem); return; }
    if (!wcscmp(wn, wo)) { R.open = false; return; }
    if (!inner_join(from, ADDR_MAX, inner, wo) || !inner_join(to, ADDR_MAX, inner, wn)) {
        snprintf(R.error, sizeof R.error, "That name is too long. Use 255 characters or fewer.");
        return;
    }
    if (_wcsicmp(wn, wo) && taken_in(v, to)) {   /* a change of case only is a rename of the same entry */
        snprintf(R.error, sizeof R.error, "An item named \"%s\" is already here. Choose another name.", R.name);
        return;
    }
    ArcUpdateOp op = { ARC_EDIT_RENAME, from, NULL, to };
    R.open = false;
    start_update(v, &op, 1, R.path, R.name);
}

static void delete_close(void) {
    free_paths(&DL.items, &DL.count);
    DL.open = false;
}

void ui_arc_delete(Tab *t) {
    if (!ui_arc_can_delete(t)) return;
    wchar_t archive[ADDR_MAX], inner[ADDR_MAX];
    if (!view_of(t, archive, ADDR_MAX, inner, ADDR_MAX)) return;
    delete_close();
    memset(&DL, 0, sizeof DL);
    int n = tab_count(t);
    DL.items = calloc((size_t)n + 1, sizeof *DL.items);
    if (!DL.items) return;
    for (int i = 0; i < n; i++) {
        const FsEntry *e = tab_at(t, i);
        if (!(t->sel.count ? tab_selected(t, e->id) : e->id == t->focus)) continue;
        wchar_t leaf[NAME_MAX_U8], full[ADDR_MAX];
        w_from_u8(leaf, countof(leaf), e->name, -1);
        if (!inner_join(full, ADDR_MAX, inner, leaf) || !(DL.items[DL.count] = w_dup(full))) continue;
        if (!DL.count) { snprintf(DL.first, sizeof DL.first, "%s", e->name); DL.first_dir = fs_is_dir(e); }
        DL.count++;
    }
    if (!DL.count) { delete_close(); return; }
    wcsncpy(DL.path, t->path, ADDR_MAX - 1);
    DL.open = true;
}

static void delete_submit(void) {
    wchar_t archive[ADDR_MAX], inner[ADDR_MAX];
    ArcView *v = arcview_split(DL.path, archive, ADDR_MAX, inner, ADDR_MAX) ? arcview_find(archive, false) : NULL;
    ArcUpdateOp *ops = v && v->state == AV_READY ? calloc((size_t)DL.count, sizeof *ops) : NULL;
    for (int i = 0; ops && i < DL.count; i++) {
        ops[i].edit = ARC_EDIT_DELETE;
        ops[i].path = DL.items[i];
    }
    if (ops) start_update(v, ops, DL.count, NULL, NULL);
    free(ops);
    delete_close();
}

static void add_close(void) {
    free_paths(&AD.paths, &AD.count);
    free(AD.taken);
    AD.taken = NULL;
    AD.open = false;
}

/* replace: items whose names are taken replace those entries (a folder is merged); otherwise they are left out */
static void add_start(bool replace) {
    wchar_t archive[ADDR_MAX], inner[ADDR_MAX];
    ArcView *v = arcview_split(AD.path, archive, ADDR_MAX, inner, ADDR_MAX) ? arcview_find(archive, false) : NULL;
    if (!v || v->state != AV_READY) { add_close(); return; }
    ArcUpdateOp *ops = calloc((size_t)AD.count, sizeof *ops);
    wchar_t (*names)[ADDR_MAX] = calloc((size_t)AD.count, sizeof *names);
    int k = 0;
    char first[NAME_MAX_U8] = "";
    for (int i = 0; ops && names && i < AD.count; i++) {
        if (AD.taken[i] && !replace) continue;
        if (!inner_join(names[k], ADDR_MAX, inner, path_leaf(AD.paths[i]))) continue;
        ops[k].edit = ARC_EDIT_ADD;
        ops[k].path = names[k];
        ops[k].disk = AD.paths[i];
        if (!k) u8_from_w(first, sizeof first, path_leaf(AD.paths[i]), -1);
        k++;
    }
    if (k) start_update(v, ops, k, AD.path, first);
    free(ops);
    free(names);
    add_close();
}

void ui_arc_add(const wchar_t *dest, const wchar_t *const *paths, int n) {
    wchar_t archive[ADDR_MAX], inner[ADDR_MAX];
    if (n <= 0 || !arcview_split(dest, archive, ADDR_MAX, inner, ADDR_MAX)) return;
    ArcView *v = arcview_find(archive, false);
    if (!v || v->state != AV_READY) { app_toast("Wait for the archive to open, then try again."); return; }
    const char *why = change_refusal(v);
    if (why) { app_toast("%s", why); return; }
    if (updating(v->archive)) { app_toast("Wait for the archive to finish updating, then try again."); return; }
    if (free_slot() < 0) { app_toast("Wait for an archive job to finish, then try again."); return; }
    for (int i = 0; i < n; i++)
        if (paths[i] && ops_inside(v->archive, paths[i])) { app_toast("Can't add an archive to itself."); return; }
    add_close();
    memset(&AD, 0, sizeof AD);
    AD.paths = calloc((size_t)n, sizeof *AD.paths);
    AD.taken = calloc((size_t)n, sizeof *AD.taken);
    if (!AD.paths || !AD.taken) { add_close(); return; }
    for (int i = 0; i < n; i++) {
        if (!paths[i] || !(AD.paths[AD.count] = w_dup(paths[i]))) continue;
        wchar_t full[ADDR_MAX];
        if (inner_join(full, ADDR_MAX, inner, path_leaf(paths[i])) && taken_in(v, full)) {
            AD.taken[AD.count] = true;
            if (!AD.ntaken++) u8_from_w(AD.first_taken, sizeof AD.first_taken, path_leaf(paths[i]), -1);
        }
        AD.count++;
    }
    wcsncpy(AD.path, dest, ADDR_MAX - 1);
    if (!AD.count) add_close();
    else if (AD.ntaken) AD.open = true;   /* asks: replace them, or skip them */
    else add_start(false);
}

void ui_arc_add_files(Tab *t) {
    wchar_t archive[ADDR_MAX], inner[ADDR_MAX], dir[ADDR_MAX];
    if (!ui_arc_can_change(t) || !view_of(t, archive, ADDR_MAX, inner, ADDR_MAX)) return;
    if (!path_parent(archive, dir, ADDR_MAX)) dir[0] = 0;
    wchar_t **list = NULL;
    int n = shell_pick_files(dir, L"Add files", &list);
    if (n > 0) ui_arc_add(t->path, (const wchar_t *const *)list, n);
    free_paths(&list, &n);
}

/* ---- sheets ------------------------------------------------------------------------------------------------------ */

bool ui_arc_sheet_open(void) { return P.open || Q.open || E.open || K.open || R.open || DL.open || AD.open; }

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
    plat_secure_zero(P.pw, sizeof P.pw);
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
    plat_secure_zero(w, sizeof w);
    P.open = false;
}

static void password_sheet(void) {
    const char *name;
    char buf[NAME_MAX_U8];
    bool job = !P.view;
    if (job) {
        if (P.job < 0 || !jobs[P.job].job) { P.open = false; plat_secure_zero(P.pw, sizeof P.pw); return; }
        name = jobs[P.job].name;
    } else {
        if (arcview_asking() != P.view) { P.open = false; plat_secure_zero(P.pw, sizeof P.pw); return; }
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
                if (plat_attrs(init) == PLAT_ATTR_INVALID && path_parent(init, parent, ADDR_MAX))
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

/* ---- Rename, Delete, and the Replace question for added items ---------------------------------------------- */

static void rename_sheet(void) {
    wchar_t archive[ADDR_MAX], inner[ADDR_MAX];
    if (escape || !arcview_split(R.path, archive, ADDR_MAX, inner, ADDR_MAX)) { R.open = false; return; }
    char an[NAME_MAX_U8], line[NAME_MAX_U8 * 2 + 40];
    u8_from_w(an, sizeof an, path_leaf(archive), -1);
    snprintf(line, sizeof line, "Rename \"%s\" in \"%s\".", R.old, an);
    SHEET("arc_rn", "Rename", 480) {
        title_row(IC_RENAME, "Rename", L.accent);
        body(line, L.muted);
        BareBox box = field_box(R.error[0] != 0);
        if (R.focus) { R.focus = false; bare_focus(BARE_ID("arc_rn_field")); bare_edit(BARE_ID("arc_rn_field"), BARE_EDIT_SELECT_ALL); }
        char before[sizeof R.name];
        memcpy(before, R.name, sizeof before);
        BareState f = bare_input(R.name, sizeof R.name, .id = BARE_ID("arc_rn_field"), .style = &box, .width = BARE_GROW,
                                 .caret = L.accent, .label = "Name");
        if (strcmp(before, R.name)) R.error[0] = 0;
        if (R.error[0]) note(R.error, L.danger);
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
            bool cancel = ui_button(BARE_ID("arc_rn_cancel"), 0, "Cancel", true, false).clicked;
            bool go = ui_button(BARE_ID("arc_rn_ok"), IC_RENAME, "Rename", R.name[0] != 0, true).clicked ||
                      (f.submitted && R.name[0]);
            if (cancel) R.open = false;
            else if (go) rename_submit();
        }
    }
}

static void delete_sheet(void) {
    wchar_t archive[ADDR_MAX], inner[ADDR_MAX];
    if (escape || !arcview_split(DL.path, archive, ADDR_MAX, inner, ADDR_MAX)) { delete_close(); return; }
    char an[NAME_MAX_U8], title[NAME_MAX_U8 + 32], line[NAME_MAX_U8 * 2 + 120];
    u8_from_w(an, sizeof an, path_leaf(archive), -1);
    if (DL.count == 1) {
        snprintf(title, sizeof title, "Delete \"%s\"?", DL.first);
        snprintf(line, sizeof line, DL.first_dir ? "This removes the folder \"%s\" and everything in it from \"%s\"."
                                                 : "This removes \"%s\" from \"%s\".", DL.first, an);
    } else {
        snprintf(title, sizeof title, "Delete %d entries?", DL.count);
        snprintf(line, sizeof line, "This removes %d entries from \"%s\". A folder is removed with everything in it.",
                 DL.count, an);
    }
    SHEET("arc_dl", title, 480) {
        title_row(IC_DELETE, title, L.danger);
        body(line, L.muted);
        note("Entries deleted from an archive don't go to the Recycle Bin. You can't undo this.", L.muted);
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
            bool cancel = ui_button(BARE_ID("arc_dl_cancel"), 0, "Cancel", true, false).clicked;
            bool go = ui_button(BARE_ID("arc_dl_ok"), IC_DELETE, "Delete", true, true).clicked ||
                      bare_key_pressed(BARE_KEY_ENTER);
            if (cancel) delete_close();
            else if (go) delete_submit();
        }
    }
}

static void add_sheet(void) {
    wchar_t archive[ADDR_MAX], inner[ADDR_MAX];
    if (escape || !arcview_split(AD.path, archive, ADDR_MAX, inner, ADDR_MAX)) { add_close(); return; }
    char an[NAME_MAX_U8], line[NAME_MAX_U8 * 2 + 120];
    u8_from_w(an, sizeof an, path_leaf(archive), -1);
    if (AD.ntaken == 1) snprintf(line, sizeof line, "\"%s\" already has \"%s\" in this folder.", an, AD.first_taken);
    else snprintf(line, sizeof line, "\"%s\" already has %d of these names in this folder.", an, AD.ntaken);
    SHEET("arc_ad", "Name already in use", 520) {
        title_row(IC_WARN, "Name already in use", L.accent);
        body(line, L.muted);
        note("Replace puts the new item in place of the entry. A folder is merged: entries that aren't in the new folder "
             "stay.", L.muted);
        bool some_free = AD.ntaken < AD.count;
        if (some_free) note("Skip adds only the items whose names are free.", L.muted);
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
            bool cancel = ui_button(BARE_ID("arc_ad_cancel"), 0, "Cancel", true, false).clicked;
            bool skip = some_free && ui_button(BARE_ID("arc_ad_skip"), 0, "Skip", true, false).clicked;
            bool replace = ui_button(BARE_ID("arc_ad_replace"), 0, "Replace", true, true).clicked ||
                           bare_key_pressed(BARE_KEY_ENTER);
            if (cancel) add_close();
            else if (skip) add_start(false);
            else if (replace) add_start(true);
        }
    }
}

/* ---- Compress… ------------------------------------------------------------------------------------------------ */

static void option_label(const char *label) {
    bare_row(.width = 130, .pad = { 6, 0, 0, 0 }) {
        bare_text(label, .font = app.font, .size = 12.5f, .color = L.muted, .nowrap = true, .shadow = L.text_shadow);
    }
}

/* One option as a row of chips, the label on the left; the chip clicked, or -1. why: when the option isn't
 * available for the chosen format, the chips are dimmed and why is their tooltip and accessible description. */
static int chips_with(const char *id, const char *label, const char *const *names, int n, int current, const char *why,
                      const char *button, bool *button_clicked) {
    int picked = -1;
    bare_row(.width = BARE_GROW, .gap = 12) {
        option_label(label);
        bare_row(.id = BARE_IDI(id, 99), .width = BARE_GROW, .gap = 6, .opacity = why ? 0.5f : 1.0f,
                 .a11y = { .role = BARE_ROLE_GROUP, .label = label, .help = why }) {
            for (int i = 0; i < n; i++) {
                bool on = i == current;
                bare_row(.id = BARE_IDI(id, (uint32_t)i), .pad = { 5, 11, 5, 11 }, .gap = 5, .align = BARE_CENTER,
                         .radius = L.liquid ? 999.0f : 4.0f, .color = on ? L.accent_soft : BARE_CLEAR, .border = 1,
                         .border_color = on ? L.accent : L.field_border,
                         .hover = { .color = why ? BARE_CLEAR : on ? L.accent_soft : L.hover },
                         .a11y = { .role = BARE_ROLE_RADIO, .label = names[i], .help = why, .checked = on,
                                   .disabled = why != NULL, .index = i + 1, .count = n },
                         .focusable = !why, .animate = L.fast) {
                    BareState s = bare_this();
                    ui_arc_tip(BARE_IDI(id, (uint32_t)i), s, why);
                    if (!why && (s.clicked || (s.focused && (bare_key_pressed(BARE_KEY_SPACE) || bare_key_pressed(BARE_KEY_ENTER)))))
                        picked = i;
                    if (on) ui_icon(IC_CHECK, 10, L.accent);
                    bare_text(names[i], .font = app.font, .size = 12.5f, .color = L.text, .nowrap = true);
                }
            }
        }
        if (button) *button_clicked = ui_button(BARE_IDI(id, 98), 0, button, true, false).clicked;
    }
    return picked;
}

static int chips(const char *id, const char *label, const char *const *names, int n, int current, const char *why) {
    return chips_with(id, label, names, n, current, why, NULL, NULL);
}

/* The output name with the format's extension added when it was left off. */
static void compress_output(wchar_t *out, int cap) {
    wchar_t name[NAME_MAX_U8];
    w_from_u8(name, countof(name), K.name, -1);
    const wchar_t *ext = ext_of_kind(K.kind);
    size_t n = wcslen(name), e = wcslen(ext);
    bool has = n > e && !_wcsicmp(name + n - e, ext);
    if (K.kind == ARC_KIND_TGZ && n > 4 && !_wcsicmp(name + n - 4, L".tgz")) has = true;
    _snwprintf(out, (size_t)cap, has ? L"%ls" : L"%ls%ls", name, ext);
    out[cap - 1] = 0;
}

static void compress_fail(const char *title, const char *text) {
    K.error_title = title;
    snprintf(K.error, sizeof K.error, "%s", text);
}

static void compress_submit(void) {
    bool tgz = K.kind == ARC_KIND_TGZ;
    wchar_t name[NAME_MAX_U8], out[NAME_MAX_U8], raw[ADDR_MAX], dest[ADDR_MAX], a[ADDR_MAX], in[ADDR_MAX];
    char buf[400], out8[NAME_MAX_U8];
    K.error_title = NULL;
    K.error[0] = 0;
    w_from_u8(name, countof(name), K.name, -1);
    if (ops_check_name(name) == OPS_NAME_EMPTY) { compress_fail("Name required", "Enter a name for the archive."); return; }
    compress_output(out, countof(out));
    u8_from_w(out8, sizeof out8, out, -1);
    OpsName k = ops_check_name(out);
    if (k != OPS_NAME_OK) { compress_fail("Name not allowed", name_problem(k, out8, buf, sizeof buf)); return; }
    w_from_u8(raw, ADDR_MAX, K.dest, -1);
    bool absolute = (raw[0] && raw[1] == L':' && (raw[2] == L'\\' || raw[2] == L'/')) || (raw[0] == L'\\' && raw[1] == L'\\');
    uint32_t at = absolute && path_normalize(dest, ADDR_MAX, raw) ? plat_attrs(dest) : PLAT_ATTR_INVALID;
    if (at == PLAT_ATTR_INVALID || !(at & PLAT_ATTR_DIRECTORY) || arcview_split(dest, a, ADDR_MAX, in, ADDR_MAX)) {
        snprintf(buf, sizeof buf, "%s isn't available or you can't write there. Pick another folder, then try again.",
                 K.dest[0] ? K.dest : "This destination");
        compress_fail("Choose another destination", buf);
        return;
    }
    for (int i = 0; i < K.count; i++)
        if (ops_inside(dest, K.paths[i])) {
            compress_fail("Choose another destination", "The new archive can't be saved inside a folder it compresses. "
                                                         "Pick another folder, then try again.");
            return;
        }
    if (K.encrypt && !tgz && !K.pw[0]) { compress_fail("Password required", "Turn off Encryption or enter a password."); return; }
    if (K.encrypt && !tgz && strcmp(K.pw, K.pw2)) {
        compress_fail("Passwords don't match", "Enter the same password in both fields.");
        return;
    }
    if (!tgz && K.vol == VOL_OTHER && !parse_size(K.vol_text)) {
        compress_fail("Option not available", "Split volumes needs a size of 64 KB or more. Enter a size such as 20 MB.");
        return;
    }
    wcsncpy(K.dir, dest, ADDR_MAX - 1);
    wcsncpy(K.out, out, countof(K.out) - 1);
    wchar_t full[ADDR_MAX];
    if (path_join(full, ADDR_MAX, K.dir, K.out) && plat_attrs(full) != PLAT_ATTR_INVALID) {
        K.replace_ask = true;   /* asks: replace it, or go back and choose another name */
        return;
    }
    if (start_checked(false)) quick_close();
}

static void compress_sheet(void) {
    bool zip = K.kind == ARC_KIND_ZIP, seven = K.kind == ARC_KIND_7Z, tgz = K.kind == ARC_KIND_TGZ;
    char title[64], out8[NAME_MAX_U8], items[32], mem[32];
    wchar_t out[NAME_MAX_U8];
    compress_output(out, countof(out));
    u8_from_w(out8, sizeof out8, out, -1);
    snprintf(title, sizeof title, K.count == 1 ? "Compress 1 item" : "Compress %d items", K.count);
    snprintf(items, sizeof items, K.count == 1 ? "1 item" : "%d items", K.count);
    fmt_size(mem, sizeof mem, memory_for(K.kind, K.preset, K.threads, K.custom ? K.method : ARC_METHOD_AUTO, K.custom ? K.dict : 0));
    int cpus = plat_cpu_count();
    float fields_h = app.win.y - 360;
    if (fields_h < 160) fields_h = 160;
    BareState nf = { 0 };
    SHEET("arc_cz", title, 660) {
        title_row(IC_ZIP, title, L.accent);
        body("Choose how to compress the selected items.", L.muted);
        bare_column(.id = BARE_ID("arc_cz_fields"), .width = BARE_GROW, .gap = 9, .max_height = fields_h,
                    .scroll = BARE_SCROLL_Y, .pad = { 0, 8, 0, 0 }) {
            bool name_bad = K.error_title && (!strcmp(K.error_title, "Name required") || !strcmp(K.error_title, "Name not allowed"));
            bare_row(.width = BARE_GROW, .gap = 12, .align = BARE_CENTER) {
                option_label("Output name");
                BareBox box = field_box(name_bad);
                if (K.focus) { K.focus = false; bare_focus(BARE_ID("arc_cz_name")); bare_edit(BARE_ID("arc_cz_name"), BARE_EDIT_SELECT_ALL); }
                nf = bare_input(K.name, sizeof K.name, .id = BARE_ID("arc_cz_name"), .style = &box, .width = BARE_GROW,
                                .caret = L.accent, .label = "Output name",
                                .help = "The file name for the new archive. The extension is added from the chosen format "
                                        "if you leave it off.");
            }
            bare_row(.width = BARE_GROW, .gap = 12, .align = BARE_CENTER) {
                option_label("Destination");
                BareBox box = field_box(K.error_title && !strcmp(K.error_title, "Choose another destination"));
                bare_input(K.dest, sizeof K.dest, .id = BARE_ID("arc_cz_dest"), .style = &box, .width = BARE_GROW,
                           .caret = L.accent, .label = "Destination", .help = "Where the new archive is saved.");
                if (ui_button(BARE_ID("arc_cz_pick"), IC_FOLDER, "Change folder" ELLIPSIS, true, false).clicked) {
                    wchar_t init[ADDR_MAX], picked[ADDR_MAX];
                    w_from_u8(init, ADDR_MAX, K.dest, -1);
                    if (shell_pick_folder(init, picked, ADDR_MAX)) u8_from_w(K.dest, sizeof K.dest, picked, -1);
                }
            }
            static const char *const formats[] = { "ZIP", "7z", "tar.gz" };
            int f = chips("arc_cz_fmt", "Format", formats, 3, zip ? 0 : seven ? 1 : 2, NULL);
            if (f >= 0) K.kind = f == 0 ? ARC_KIND_ZIP : f == 1 ? ARC_KIND_7Z : ARC_KIND_TGZ;
            if (tgz)
                note("tar.gz archives can be created and extracted here. They can't be edited in place or encrypted. "
                     "Choose 7z or ZIP if you need those options.", L.muted);
            static const char *const presets[] = { "Store", "Fast", "Normal", "Ultra" };
            bool save = false;
            int p = chips_with("arc_cz_pre", "Preset", presets, 4, K.preset, NULL, "Save preset" ELLIPSIS, &save);
            if (p >= 0) K.preset = p;
            if (save) K.save_ask = true;
            if (K.save_ask) {
                bare_row(.width = BARE_GROW, .gap = 12) {
                    option_label("");
                    bare_column(.width = BARE_GROW, .gap = 8) {
                        note(db_has(PRESET_KEY) ? "Save these options as a preset for next time. They replace the saved "
                                                  "preset. Passwords aren't saved in presets."
                                                : "Save these options as a preset for next time. Passwords aren't saved "
                                                  "in presets.", L.muted);
                        bare_row(.gap = 8) {
                            if (ui_button(BARE_ID("arc_cz_psave"), 0, "Save preset", true, false).clicked) {
                                preset_save();
                                K.save_ask = false;
                                app_toast("Preset saved. Compress" ELLIPSIS " opens with these options next time.");
                            }
                            if (ui_button(BARE_ID("arc_cz_pcancel"), 0, "Cancel", true, false).clicked) K.save_ask = false;
                        }
                    }
                }
            }
            if (!method_ok(K.kind, K.method)) K.method = ARC_METHOD_AUTO;
            const ArcMethod *ms;
            int nm = methods_of(K.kind, &ms);
            if (nm) {
                const char *mnames[8];
                int cur_m = 0;
                for (int i = 0; i < nm; i++) {
                    mnames[i] = method_name(ms[i]);
                    if (ms[i] == K.method) cur_m = i;
                }
                const char *m_why = K.preset == 0 ? "Store doesn't compress, so it uses no method. Choose another preset "
                                                    "to pick a method." : NULL;
                int mp = chips("arc_cz_meth", "Method", mnames, nm, m_why ? 0 : cur_m, m_why);
                if (mp >= 0) K.method = ms[mp];
            }
            int dmax = dict_max(K.kind, K.method);
            if (dmax) {
                if (K.dict > dmax) K.dict = 0;
                int nd = 0, cur_d = 0;
                while (nd < (int)countof(dict_logs) && dict_logs[nd] <= dmax) {
                    if (dict_logs[nd] == K.dict) cur_d = nd;
                    nd++;
                }
                const char *d_why = K.preset == 0 ? "Store doesn't compress, so it uses no dictionary. Choose another "
                                                    "preset to set one." : NULL;
                int dp = chips("arc_cz_dict", "Dictionary", dict_names, nd, d_why ? 0 : cur_d, d_why);
                if (dp >= 0) K.dict = dict_logs[dp];
            }
            const char *thread_names[7] = { "Auto" };
            static const char *const counts[] = { "1", "2", "4", "8", "16", "32" };
            static const int count_v[] = { 1, 2, 4, 8, 16, 32 };
            int nt = 1, cur_t = 0;
            for (int i = 0; i < 6 && count_v[i] <= cpus; i++) {
                if (K.threads == count_v[i]) cur_t = nt;
                thread_names[nt++] = counts[i];
            }
            int th = chips("arc_cz_thr", "Thread limit", thread_names, nt, cur_t, NULL);
            if (th >= 0) K.threads = th == 0 ? 0 : atoi(thread_names[th]);
            static const char *const on_off[] = { "On", "Off" };
            const char *solid_why = seven ? NULL : tgz ? "Solid mode isn't available for tar.gz. Choose 7z to compress files together."
                                                       : "Solid mode isn't available for ZIP. Choose another option or format.";
            int so = chips("arc_cz_solid", "Solid mode", on_off, 2, seven && K.solid ? 0 : 1, solid_why);
            if (so >= 0) K.solid = so == 0;
            static const char *const vols[] = { "None", "5 MB", "10 MB", "25 MB", "50 MB", "100 MB", "Other" ELLIPSIS };
            const char *vol_why = tgz ? "tar.gz doesn't support split volumes. Choose 7z instead." : NULL;
            int vo = chips("arc_cz_vol", "Split volumes", vols, 7, tgz ? 0 : K.vol, vol_why);
            if (vo >= 0) K.vol = vo;
            if (!tgz && K.vol == VOL_OTHER) {
                bare_row(.width = BARE_GROW, .gap = 12, .align = BARE_CENTER) {
                    option_label("Volume size");
                    BareBox box = field_box(K.error_title && !strcmp(K.error_title, "Option not available"));
                    bare_input(K.vol_text, sizeof K.vol_text, .id = BARE_ID("arc_cz_volsize"), .style = &box, .width = 160,
                               .caret = L.accent, .label = "Volume size", .help = "Enter a size such as 20 MB.");
                    note("Enter a size such as 20 MB.", L.muted);
                }
            }
            static const char *const encs[] = { "None", "AES-256" };
            const char *enc_why = tgz ? "tar.gz doesn't support encryption. Choose 7z or ZIP to add a password." : NULL;
            int en = chips("arc_cz_enc", "Encryption", encs, 2, K.encrypt && !tgz ? 1 : 0, enc_why);
            if (en >= 0) K.encrypt = en == 1;
            if (K.encrypt && !tgz) {
                bool pw_bad = K.error_title && (!strcmp(K.error_title, "Password required") || !strcmp(K.error_title, "Passwords don't match"));
                bare_row(.width = BARE_GROW, .gap = 12, .align = BARE_CENTER) {
                    option_label("Password");
                    BareBox box = field_box(pw_bad);
                    bare_input(K.pw, sizeof K.pw, .id = BARE_ID("arc_cz_pw"), .style = &box, .width = BARE_GROW,
                               .caret = L.accent, .password = true, .label = "Password",
                               .help = "Enter the password used to open the archive.");
                }
                bare_row(.width = BARE_GROW, .gap = 12, .align = BARE_CENTER) {
                    option_label("Confirm password");
                    BareBox box = field_box(pw_bad);
                    bare_input(K.pw2, sizeof K.pw2, .id = BARE_ID("arc_cz_pw2"), .style = &box, .width = BARE_GROW,
                               .caret = L.accent, .password = true, .label = "Confirm password",
                               .help = "Enter the same password again.");
                }
                static const char *const off_on[] = { "Off", "On" };
                const char *hide_why = zip ? "File names in ZIP archives stay visible. Choose 7z to encrypt file names." : NULL;
                int hn = chips("arc_cz_hide", "Encrypt file names", off_on, 2, seven && K.hide_names ? 1 : 0, hide_why);
                if (hn >= 0) K.hide_names = hn == 1;
                if (zip) {
                    bare_text("Compatibility", .font = app.font, .size = 12.5f, .weight = BARE_SEMIBOLD, .color = L.text,
                              .shadow = L.text_shadow);
                    note("Encrypted ZIP files need a tool that supports AES-256, such as 7-Zip or WinZip. Windows' built-in "
                         "zip support may not open them. Choose 7z if the recipient may not have a compatible tool.", L.muted);
                }
            }
        }
        char dest_line[ADDR_MAX * 3];
        snprintf(dest_line, sizeof dest_line, "%s", K.dest);
        bare_column(.width = BARE_GROW, .padding = 12, .gap = 6, .radius = L.liquid ? 12.0f : 4.0f, .color = L.field,
                    .border = 1, .border_color = L.hairline) {
            info_row("Destination", dest_line);
            info_row("Output name", out8);
            info_row("Format", kind_name(K.kind));
            info_row("Source items", items);
            info_row("Estimated memory", mem);
        }
        if (K.error_title) {
            bare_text(K.error_title, .font = app.font, .size = L.font, .weight = BARE_SEMIBOLD, .color = L.danger,
                      .shadow = L.text_shadow);
            note(K.error, L.danger);
        }
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
            bool cancel = ui_button(BARE_ID("arc_cz_cancel"), 0, "Cancel", true, false).clicked;
            bool go = ui_button(BARE_ID("arc_cz_ok"), IC_ZIP, "Compress", true, true).clicked || nf.submitted;
            if (cancel) quick_close();
            else if (go) compress_submit();
        }
    }
}

static void quick_sheet(void) {
    if (!app_tab_by_uid(K.tab)) { quick_close(); return; }
    if (escape) { quick_close(); return; }
    bool zip = K.kind == ARC_KIND_ZIP;
    char dest[ADDR_MAX * 3], out[NAME_MAX_U8], line[ADDR_MAX * 3 + NAME_MAX_U8 + 120], items[32], mem[32];
    u8_from_w(dest, sizeof dest, K.dir, -1);
    u8_from_w(out, sizeof out, K.out, -1);
    snprintf(items, sizeof items, K.count == 1 ? "1 item" : "%d items", K.count);
    fmt_size(mem, sizeof mem, memory_for(K.kind, K.preset, K.threads, K.custom ? K.method : ARC_METHOD_AUTO, K.custom ? K.dict : 0));
    const char *title = zip ? "Quick ZIP" : "Quick 7z";
    if (K.changed[0]) {
        snprintf(line, sizeof line, "%s moved or changed before compression started. Refresh the folder and select the "
                                    "items again.", K.changed);
        SHEET("arc_chg", "Some items changed", 500) {
            title_row(IC_WARN, "Some items changed", L.accent);
            body(line, L.muted);
            bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
                bool cancel = ui_button(BARE_ID("arc_chg_cancel"), 0, "Cancel", true, false).clicked;
                bool refresh = ui_button(BARE_ID("arc_chg_refresh"), 0, "Refresh", true, true).clicked;
                Tab *t = app_tab_by_uid(K.tab);
                if (refresh && t) tab_reload(t, true);
                if (cancel || refresh) quick_close();
            }
        }
        return;
    }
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
                else if (replace && start_checked(true)) quick_close();
            }
        }
        return;
    }
    if (K.custom) { compress_sheet(); return; }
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
                if (path_join(full, ADDR_MAX, K.dir, K.out) && plat_attrs(full) != PLAT_ATTR_INVALID)
                    K.replace_ask = true;   /* taken since the sheet opened */
                else if (start_checked(false)) quick_close();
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
    if (P.open) password_sheet();
    else if (Q.open) conflict_sheet();
    else if (E.open) extract_sheet();
    else if (K.open) quick_sheet();
    else if (R.open) rename_sheet();
    else if (DL.open) delete_sheet();
    else if (AD.open) add_sheet();
    tip_overlay();   /* last: over the sheets, whose options have tooltips too */
}

/* ---- the transfer panel ---------------------------------------------------------------------------------------- */

bool ui_arc_panel_wanted(void) {
    for (int i = 0; i < MAX_JOBS; i++)
        if (jobs[i].used && jobs[i].kind != J_PREVIEW && (jobs[i].ended || now_ms() - jobs[i].started > 400 || jobs[i].cancelling)) return true;
    return false;
}

static void outcome(const AJob *j, const char **title, char *text, int cap, bool *problem) {
    const ArcResult *r = &j->res;
    *problem = true;
    bool update = j->kind == J_UPDATE, create = j->kind == J_CREATE || update;
    if (update && r->status == ARC_REFUSED) {
        switch (r->refusal) {
        case ARC_REFUSE_CHANGED:
            *title = "The archive changed";
            snprintf(text, (size_t)cap, "\"%s\" changed after Conqueror read it, so nothing was changed. Conqueror read it "
                                        "again. Try again.", j->name);
            return;
        case ARC_REFUSE_ERRORS:
            *title = "Can't change this archive";
            snprintf(text, (size_t)cap, "\"%s\" has errors, so it can't be changed safely. Extract the files, then "
                                        "compress them into a new archive.", j->name);
            return;
        case ARC_REFUSE_DEST:
            *title = "Name not allowed";
            snprintf(text, (size_t)cap, "A name isn't allowed in an archive. The archive was not changed. Choose another "
                                        "name.");
            return;
        default:
            *title = "Can't change this archive";
            snprintf(text, (size_t)cap, "This action isn't available for this archive. \"%s\" was not changed.", j->name);
            return;
        }
    }
    if (update && r->status == ARC_EXISTS) {
        *title = "Name already in use";
        snprintf(text, (size_t)cap, "\"%s\" already has an item with that name in this folder. The archive was not "
                                    "changed. Choose another name.", j->name);
        return;
    }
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
        if (update) { *title = "Update canceled"; snprintf(text, (size_t)cap, "The original archive was not changed."); }
        else if (create) { *title = "Compression canceled"; snprintf(text, (size_t)cap, "The incomplete archive was removed."); }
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
            snprintf(text, (size_t)cap, "7-Zip stopped while %s \"%s\". The original archive was kept and "
                                        "incomplete files were removed. Try again.", update ? "updating" : "compressing",
                     j->name);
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
    bool writes = j->kind == J_CREATE || j->kind == J_UPDATE;
    const char *verb = j->kind == J_TEST ? "Testing" : j->kind == J_CREATE ? "Compressing"
                     : j->kind == J_UPDATE ? "Updating" : "Extracting";
    if (writes && p.phase == ARC_PHASE_VERIFY) verb = "Verifying";
    if (writes && p.phase == ARC_PHASE_PUBLISH) verb = "Saving";
    snprintf(title, sizeof title, "%s \"%s\"", verb, j->name);
    duration(el, sizeof el, now_ms() - j->started);
    fmt_size(a, sizeof a, p.done);
    fmt_size(b, sizeof b, p.total);
    if (j->cancelling) snprintf(sub, sizeof sub, "Stopping");
    else if (p.total) snprintf(sub, sizeof sub, "%s %s of %s  \xC2\xB7  Elapsed %s",
                               writes ? "Input" : j->kind == J_TEST ? "Tested" : "Extracted", a, b, el);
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
                if (clip_put_files(&one, 1, false, plat_ui_owner())) app_toast("Copied \"%s\"", j->name);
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
        if (!j->used || j->kind == J_PREVIEW) continue;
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
