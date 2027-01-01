/* ui_arc.c: archives in the UI. An archive opens as a folder in its tab (arcview.c lists it); this file has the
 * archive actions (Extract all…, Extract selected…, Test integrity, Add files…, Rename, Delete, Quick ZIP, Quick 7z,
 * Compress…, opening an entry), their sheets, and the archive jobs in the transfer panel. The jobs run in ConquerorArc.exe
 * (arc.h). The words come from docs/notes/m5-wording.md. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "plat/plat_fileop.h"
#include "plat/plat_ui.h"
#include "ui_commands.h"
#include "ui_openalways.h"
#include "ui_seeds.h"
#include "arcpath.h"
#include "arctools.h"
#include "arcview.h"
#include "clip.h"
#include "db.h"
#include "ops.h"
#include "rules_engine.h"


#define MAX_JOBS 6
#define LISTED 8
#define ELLIPSIS "\xE2\x80\xA6"

typedef enum JobKind {
    J_EXTRACT = 1, J_TEST, J_CREATE, J_OPEN, J_UPDATE, J_PREVIEW,
    J_CONVERT, J_REPAIR, J_SPLIT, J_COMBINE, J_COMMENT, J_BENCHMARK
} JobKind;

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
    wchar_t **recycle_after;            /* paths to send to Recycle Bin after ARC_OK */
    int recycle_count;
    bool keep_originals;                /* a mask or a selection leaves items out: recycle_after stays */
    bool open_after;                    /* open destination folder after ARC_OK */
    int count;                          /* entries or source items asked for (0: all) */
    char first[NAME_MAX_U8];            /* the only one, when count is 1 */
    uint64_t started;                   /* ms */
    bool cancelling, tried_saved, asked_apply;
    int vault_idx;                      /* next session vault password to try */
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
static void info_sheet(void);
static void comment_sheet(void);
static void repair_sheet(void);
static void convert_sheet(void);
static void mkdir_sheet(void);
static void split_sheet(void);
static void combine_sheet(void);
static void vault_sheet(void);
static void bench_sheet(void);
static void option_label(const char *label);
static int chips(const char *id, const char *label, const char *const *names, int n, int current, const char *why);

static bool escape;                 /* Esc went down this frame */

/* the password sheet: for a list (view) or a job */
static struct {
    bool open, focus, remember;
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

/* the extract sheet (full WinRAR/7-Zip options; works for an open tab OR right-clicked archive paths) */
static struct {
    bool open, selected, focus, from_paths;
    uint32_t tab;
    wchar_t **paths;
    int path_count;
    char dest[ADDR_MAX * 3];
    char error[300];
    int count;
    int dest_mode;                      /* 0: to dest, 1: into <stem>\, 2: smart */
    int path_mode;                      /* 0: relative, 1: flatten (no paths) */
    int rule;                           /* ArcRule index: Ask, Replace, Skip, Keep both, Older, Freshen */
    char inc_mask[256], exc_mask[256], pw[256];
    bool keep_broken, delete_after, open_after;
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
    int preset, threads, vol;           /* preset: Store, Fastest, Fast, Normal, Max, Ultra; threads: 0 = Auto */
    bool solid, encrypt, hide_names;
    struct { uint64_t size, mtime; uint32_t attr; } *stamps;   /* each source when the sheet opened */
    char changed[NAME_MAX_U8];          /* the first source that moved or changed: Some items changed */
    ArcMethod method;                   /* AUTO, or one of the format's methods */
    int dict;                           /* the dictionary as a power of two; 0 = Auto */
    int word_size;                      /* 0 = Auto, 32, 64, 128, 256 */
    int mf;                             /* 0 = Auto, 1=bt2, 2=bt3, 3=bt4, 4=hc4 */
    int solid_block;                    /* 0 = default, 1=1m, 2=4m, 3=16m, 4=64m, 5=256m, 6=1g, 7=4g, 8=e */
    int enc_mode;                       /* 0=AES256, 1=AES192, 2=AES128, 3=ZipCrypto */
    int path_mode;                      /* 0=relative, 1=flatten */
    char inc_mask[256], exc_mask[256], comment[512];
    bool keep_ctime, keep_atime, delete_after, separate;
    bool save_ask;                      /* Save preset… asks before it saves */
    char pw[256], pw2[256];
    const char *error_title;
    char error[ADDR_MAX * 3 + 200];
} K;

/* Archive Info / Properties sheet */
static struct {
    bool open;
    int tab;                            /* 0: Overview, 1: Details, 2: Comment, 3: Safety */
    wchar_t archive[ADDR_MAX];
    char comment_edit[4096];
    bool comment_loaded;
} IN;

/* Direct ZIP Comment editor sheet */
static struct {
    bool open, focus;
    wchar_t archive[ADDR_MAX];
    char text[4096];
    char error[200];
} CM;

/* Repair ZIP sheet */
static struct {
    bool open, focus;
    wchar_t archive[ADDR_MAX];
    char dest[ADDR_MAX * 3];
    char error[200];
    char replace_for[ADDR_MAX * 3];     /* as CV.replace_for */
} RP;

/* Convert Archive sheet */
static struct {
    bool open, focus;
    wchar_t archive[ADDR_MAX];
    char dest[ADDR_MAX * 3];
    ArcKind kind;
    int preset;                         /* 0..5 */
    bool solid, encrypt, hide_names, delete_after;
    int vol;
    char pw[256], pw2[256];
    char error[200];
    char replace_for[ADDR_MAX * 3];     /* the output that is there, after the question: a second click replaces it */
} CV;

/* New Folder in Archive sheet */
static struct {
    bool open, focus;
    wchar_t path[ADDR_MAX];
    char name[NAME_MAX_U8], error[240];
} MK;

/* Split File sheet */
static struct {
    bool open, focus;
    wchar_t src[ADDR_MAX];
    char out_dir[ADDR_MAX * 3];
    char size_text[32];
    int preset;                         /* index into split_sizes */
    char error[200];
    char replace_for[ADDR_MAX * 3 + 48]; /* the choices with parts that are there, after the question */
} SP;

/* Combine Files sheet */
static struct {
    bool open, focus;
    wchar_t first[ADDR_MAX];
    char out_path[ADDR_MAX * 3];
    char error[200];
    char replace_for[ADDR_MAX * 3];     /* as CV.replace_for */
} CB;

/* Session password vault sheet */
static struct {
    bool open, focus;
    char add_pw[256];
} PW;

/* Archive Benchmark sheet */
static struct {
    bool open, running;
    int threads;
    int job;
    bool done;
    uint64_t comp_bps, decomp_bps;
    char error[200];
} BM = { .job = -1 };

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
    free_paths(&j->recycle_after, &j->recycle_count);
    memset(j, 0, sizeof *j);
}

static void extract_close(void) {
    free_paths(&E.paths, &E.path_count);
    plat_secure_zero(E.pw, sizeof E.pw);
    E.open = false;
}

static void convert_close(void) {
    plat_secure_zero(CV.pw, sizeof CV.pw);
    plat_secure_zero(CV.pw2, sizeof CV.pw2);
    CV.open = false;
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
        if (n > 0)
            app_toast("Removed temporary files from an interrupted archive job. The original archives were kept.");
    }
}

void ui_arc_quit(void) {
    for (int i = 0; i < MAX_JOBS; i++)
        if (jobs[i].used) job_drop(&jobs[i]);
    extract_close();
    convert_close();
    quick_close();
    delete_close();
    add_close();
    preview_forget();
    arc_vault_clear();
    plat_secure_zero(PW.add_pw, sizeof PW.add_pw);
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
        bool on = t->sel.count ? tab_selected(t, e->id) : e->id == t->focus && ui_files_focus_shown();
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
    return t->sel.count ? t->sel.count : t->focus && ui_files_focus_shown() ? 1 : 0;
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
        return "RAR archives are read-only. Extract the files, then compress them into a new 7z or ZIP archive.";
    case AV_TGZ:
        return "tar.gz archives can't be edited. Extract the files, change them, then compress them again.";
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
        if (jobs[i].used && !jobs[i].ended && jobs[i].kind == J_UPDATE && !plat_path_cmp(jobs[i].archive, archive)) return true;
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
    while (n > 0 && dest[n - 1] == PLAT_SEP) n--;
    return n > 0 && wcslen(rf) > n && !plat_path_ncmp(rf, dest, n) && rf[n] == PLAT_SEP;
}

/* Starts the extract job j of r, which asks about each conflict. size and mtime: the archive as it was listed, for
 * which the indices are valid. */
static void start_extract(AJob *j, ArcRequest *r, uint64_t size, uint64_t mtime) {
    r->op = ARC_OP_EXTRACT;
    r->rule = ARC_RULE_ASK;
    r->expect_size = size;
    r->expect_mtime = mtime;
    /* Files from an archive in the rules folder need review, also when they replace a reviewed file. Each reload
     * from here to the end of the job (job_ended) marks them. */
    bool arrival = reaches_rules(r->dest);
    if (arrival) rules_arrival_begin(RULE_SRC_ARCHIVE);
    start_job(j, r);
    if (arrival) {
        if (j->job) j->arrival = true;
        else rules_arrival_end();   /* 7-Zip did not start: start_job dropped the job */
    }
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
        app_toast("%s isn't available or you can't write there. Choose another folder, then try again.", d);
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
    r.archive = archive;
    r.dest = dest;
    r.base = selected ? inner : NULL;
    r.indices = idx;
    r.index_count = (uint32_t)n;
    start_extract(j, &r, v->size, v->mtime);
    free(idx);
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
    int more_refs;                      /* owners other than the first */
};

ArcDrag *ui_arc_drag_ref(ArcDrag *d) {
    if (d) d->more_refs++;
    return d;
}

/* A drop of the dragged entries on a folder: the same extract job as Extract selected, without the sheet. It uses
 * what the drag took at its start, because the tab can show a different folder now. */
void ui_arc_extract_drag_to(ArcDrag *d, const wchar_t *dest) {
    if (!d) return;
    if (ui_arc_in_archive(dest)) { app_toast("Extract the entries to a folder first, then add them to the archive."); return; }
    if (!make_dest(dest)) {
        char u[ADDR_MAX * 3];
        u8_from_w(u, sizeof u, dest, -1);
        app_toast("%s isn't available or you can't write there. Choose another folder, then try again.", u);
        return;
    }
    AJob *j = new_job(J_EXTRACT, d->archive);
    if (!j) return;
    wcsncpy(j->dest, dest, ADDR_MAX - 1);
    u8_from_w(j->dest_u8, sizeof j->dest_u8, dest, -1);
    j->count = d->name_count == 1 ? 1 : d->n;
    if (d->name_count == 1) u8_from_w(j->first, sizeof j->first, d->names[0], -1);
    if (d->password) j->trying = w_dup(d->password);
    ArcRequest r;
    memset(&r, 0, sizeof r);
    r.archive = d->archive;
    r.dest = dest;
    r.base = d->base;
    r.indices = d->idx;
    r.index_count = (uint32_t)d->n;
    start_extract(j, &r, d->size, d->mtime);
}

void ui_arc_drag_end(ArcDrag *d) {
    if (!d) return;
    if (d->more_refs > 0) { d->more_refs--; return; }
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
        _snwprintf(d->dir, ADDR_MAX, L"%lsConqueror-open" PLAT_SEPW L"p%u" PLAT_SEPW L"drag-%08x", tmp,
                   (unsigned)plat_process_id(), next_job_id++);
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
    int n = arcview_indices(v, inner, &id, 1, NULL, 0, &idx);   /* a tar can have a name twice: the last one wins */
    if (n < 1) return;
    wchar_t tmp[PLAT_PATH_MAX], dest[ADDR_MAX], leaf[NAME_MAX_U8];
    plat_temp_dir(tmp, PLAT_PATH_MAX);
    _snwprintf(dest, ADDR_MAX, L"%lsConqueror-open" PLAT_SEPW L"p%u" PLAT_SEPW L"%08x", tmp,
               (unsigned)plat_process_id(), next_job_id++);
    dest[ADDR_MAX - 1] = 0;
    if (!make_dest(dest)) { free(idx); app_toast("Couldn't create a temporary folder to open the file."); return; }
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
    r.index_count = n;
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
    if (PV.id == e->id && PV.gen == v->gen && !plat_path_cmp(PV.archive, archive)) return PV.ready ? PV.path : NULL;
    preview_forget();
    PV.id = e->id;
    PV.gen = v->gen;
    wcsncpy(PV.archive, archive, ADDR_MAX - 1);
    if ((v->any_encrypted && !v->password) || free_slot() < 0) return NULL;
    uint64_t id = e->id;
    uint32_t *idx = NULL;
    int n = arcview_indices(v, inner, &id, 1, NULL, 0, &idx);
    if (n < 1) return NULL;
    wchar_t tmp[PLAT_PATH_MAX], leaf[NAME_MAX_U8];
    plat_temp_dir(tmp, PLAT_PATH_MAX);
    _snwprintf(PV.dir, ADDR_MAX, L"%lsConqueror-open" PLAT_SEPW L"p%u" PLAT_SEPW L"preview-%08x", tmp,
               (unsigned)plat_process_id(), next_job_id++);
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
    r.index_count = n;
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
    if (!v || PV.id != e->id || PV.gen != v->gen || plat_path_cmp(PV.archive, archive) != 0) return false;
    return !PV.ready && PV.job >= 0 && jobs[PV.job].used && jobs[PV.job].kind == J_PREVIEW;
}

/* Removes the folders entries were opened from in an earlier run. */
static void clean_open_folders(void) {
    wchar_t tmp[PLAT_PATH_MAX], root[PLAT_PATH_MAX + 32];
    plat_temp_dir(tmp, PLAT_PATH_MAX);
    _snwprintf(root, countof(root), L"%lsConqueror-open", tmp);
    root[countof(root) - 1] = 0;
    if (plat_attrs(root) == PLAT_ATTR_INVALID) return;
    /* Each process has its folder p<id>. The folder of another window that still runs stays, because the user can
     * have saved edits in it. A file still open in an app stays also, and goes next time. */
    PlatDir *d = plat_dir_open(root, 0);
    if (!d) return;
    PlatDirEntry e;
    while (plat_dir_next(d, &e)) {
        if (!wcscmp(e.name, L".") || !wcscmp(e.name, L"..")) continue;
        uint32_t pid = e.name[0] == L'p' ? (uint32_t)wcstoul(e.name + 1, NULL, 10) : 0;
        if (pid && pid != plat_process_id() && plat_process_alive(pid)) continue;
        wchar_t one[ADDR_MAX];
        if (path_join(one, ADDR_MAX, root, e.name)) plat_delete_tree_quiet(one);
    }
    plat_dir_close(d);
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
        default: return "skipped because " W_OS " doesn't allow this name";
        }
    case ARC_WHY_ALT_STREAM: return "skipped because " W_OS " doesn't allow this name";
    case ARC_WHY_LINK: return "skipped because links aren't extracted";
    case ARC_WHY_OUTSIDE: return "skipped because the link goes through another link outside the folder";
    case ARC_WHY_ANTI: return "skipped because it only marks a deleted entry";
    case ARC_WHY_NOT_A_FOLDER: return "failed because a file is in the place of one of its folders";
    case ARC_WHY_DATA: return "failed because its data is damaged or the password is wrong";
    case ARC_WHY_WIN32:
        snprintf(buf, (size_t)cap, "failed (" W_ERR_TEXT ")", W_ERR_ARG(detail));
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
    if (j->arrival) {   /* see start_extract */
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
            if (!ui_openalways_start(j->open) && !addr_open(j->open, err, countof(err))) {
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
        int tested = j->count ? j->count : (int)j->res.done;   /* a test from the file list doesn't know the count */
        app_toast("Archive is intact. Tested %d %s in \"%s\".", tested,
                  plural(tested, "entry", "entries"), j->name);
        job_drop(j);
        return;
    }
    if (j->kind == J_UPDATE) {
        if (v) arcview_reload(v);   /* the new list now, not at the next check of the file */
        if (j->res.status == ARC_REFUSED && j->res.refusal == ARC_REFUSE_CHANGED) return;   /* the panel says so */
        if (ok) {
            Tab *t = active_tab();
            if (j->select[0] && t && t->kind == LOC_DIR && t->path && !plat_path_cmp(t->path, j->select_in))
                tab_select_soon(t, j->select);
            if (j->res.status == ARC_PARTIAL) return;   /* the panel tells what was left out */
            app_toast("Updated \"%s\" in %s.", j->name, j->dest_u8);
            job_drop(j);
            return;
        }
    }
    if (j->kind == J_BENCHMARK) {
        if (BM.job == (int)(j - jobs)) {
            BM.running = false;
            BM.job = -1;
            if (j->res.status == ARC_OK) {
                BM.done = true;
                BM.comp_bps = j->res.comp_bps;
                BM.decomp_bps = j->res.decomp_bps;
            } else if (j->res.status != ARC_CANCELLED) {
                snprintf(BM.error, sizeof BM.error, "Benchmark failed (status %d).", (int)j->res.status);
            }
        }
        job_drop(j);
        app_wake();
        return;
    }
    if ((j->res.status == ARC_CANCELLED || j->res.status == ARC_NO_PASSWORD) && j->res.done == 0) {
        if (j->kind == J_UPDATE) app_toast("Update canceled. The original archive was not changed.");
        else if (j->kind == J_CREATE) app_toast("Compression canceled. The incomplete archive was removed.");
        else if (j->kind == J_EXTRACT) app_toast("Extraction canceled. No entries were extracted.");
        job_drop(j);
        return;
    }
    if (j->kind == J_COMMENT) {
        if (v) arcview_reload(v);
        if (j->res.status == ARC_OK) app_toast("Comment saved to \"%s\".", j->name);
        else app_toast("Couldn't save the comment to \"%s\".", j->name);
        job_drop(j);
        return;
    }
    if (j->kind == J_REPAIR) {
        if (ok) {
            app_toast("Repaired \"%s\" and recovered %u %s%s.", j->name, j->res.done,
                      plural((int)j->res.done, "entry", "entries"),
                      j->res.skipped ? ", but skipped some damaged entries" : "");
            if (j->res.status == ARC_OK) { job_drop(j); return; }
        }
    }
    if (j->kind == J_SPLIT && ok) {
        app_toast("Split \"%s\" into %u %s.", j->name, j->res.done, plural((int)j->res.done, "part", "parts"));
        job_drop(j);
        return;
    }
    if (j->kind == J_COMBINE && ok) {
        app_toast("Combined %u %s into \"%s\".", j->res.done, plural((int)j->res.done, "part", "parts"), j->dest_u8);
        job_drop(j);
        return;
    }
    if (ok && j->recycle_count > 0 && (j->keep_originals || j->res.status != ARC_OK || j->res.skipped)) {
        app_toast("Kept the original files, because some items were left out.");
        free_paths(&j->recycle_after, &j->recycle_count);
    }
    if (ok && j->res.status == ARC_OK && j->recycle_count > 0) {
        /* the message tells why the files stay */
        PlatFileOpItem *items = ui_seeds_free_or_say((const wchar_t *const *)j->recycle_after, j->recycle_count) ? calloc((size_t)j->recycle_count, sizeof *items) : NULL;
        if (items) {
            for (int ri = 0; ri < j->recycle_count; ri++) items[ri].path = j->recycle_after[ri];
            bool aborted = false;
            plat_fileop_run(PLAT_FILEOP_DELETE, true, false, plat_ui_owner(), items, j->recycle_count, NULL, &aborted);
            free(items);
        }
        free_paths(&j->recycle_after, &j->recycle_count);
    }
    if (ok && j->open_after && j->dest[0] && (j->kind == J_EXTRACT || j->kind == J_CONVERT)) {
        app_new_tab(LOC_DIR, j->dest, true);
    }
    if (j->kind == J_CREATE && j->res.status == ARC_OK) {
        Tab *t = active_tab();
        if (t && t->kind == LOC_DIR && t->path && !plat_path_cmp(t->path, j->dest)) tab_select_soon(t, j->first);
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
                } else if (j->trying && !q.wrong && !j->tried_saved) {   /* pre-filled password from Extract… / Convert… */
                    j->tried_saved = true;
                    arc_answer_password(j->job, j->trying);
                } else if (v && v->password && !q.wrong && !j->tried_saved) {   /* the one that opened the archive */
                    j->tried_saved = true;
                    arc_answer_password(j->job, v->password);
                } else if (j->vault_idx < arc_vault_count()) {
                    wchar_t pw[512];
                    if (arc_vault_get(j->vault_idx++, pw, 512)) {
                        wipe(&j->trying);
                        j->trying = w_dup(pw);
                        arc_answer_password(j->job, pw);
                        plat_secure_zero(pw, sizeof pw);
                    }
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
    arc_stem_of(path_leaf(archive), stem, countof(stem));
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
    extract_close();
    memset(&E, 0, sizeof E);
    E.open = E.focus = true;
    E.selected = selected;
    E.tab = t->uid;
    E.count = selected ? selected_rows(t) : 0;
    E.dest_mode = 0;
    default_dest(archive, E.dest, sizeof E.dest);
}

static const wchar_t *ext_of_kind(ArcKind k) { return arc_kind_ext(k); }
static const char *kind_name(ArcKind k) { return arc_kind_label(k); }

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
    else if (path_leaf(t->path) != t->path) wcsncpy(base, path_leaf(t->path), (size_t)cap - 1);   /* a root: "Archive" */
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
    K.preset = 3;
    K.solid = seven;
    wcscat(base, ext_of_kind(kind));
    if (!ops_free_name(K.dir, base, K.out, countof(K.out))) wcsncpy(K.out, base, countof(K.out) - 1);
}

static void preset_load(void);

void ui_arc_compress(Tab *t) {
    wchar_t base[NAME_MAX_U8] = L"", free_name[NAME_MAX_U8], with[NAME_MAX_U8];
    if (!compress_begin(t, ARC_KIND_ZIP, base, countof(base) - 8)) return;
    K.open = K.custom = K.focus = true;
    K.preset = 3;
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
    static const char *const names[] = { "Auto", "LZMA2", "LZMA", "PPMd", "BZip2", "Deflate", "Deflate64", "Zstd" };
    return m >= ARC_METHOD_AUTO && m <= ARC_METHOD_ZSTD ? names[m] : "Auto";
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
        static const uint64_t mem[6] = { 0, 2u << 20, 4u << 20, 16u << 20, 64u << 20, 192u << 20 };
        int pi = preset < 0 ? 0 : preset > 5 ? 5 : preset;
        return encoders * ((dict_log ? 1ull << dict_log : mem[pi]) + 2000000u);
    }
    static const uint64_t dict[6] = { 0, 1u << 20, 4u << 20, 16u << 20, 32u << 20, 64u << 20 };
    int pi = preset < 0 ? 0 : preset > 5 ? 5 : preset;
    return encoders * ((dict_log ? 1ull << dict_log : dict[pi]) * 23 / 2 + 6000000u);
}

/* Save preset…: one saved set of options, without passwords, that Compress… opens with. */
#define PRESET_KEY "archive.compress_preset"

static void preset_save(void) {
    char v[96];
    snprintf(v, sizeof v, "1 %d %d %d %d %d %d %d %d %d %s", (int)K.kind, K.preset, (int)K.method, K.dict, K.threads,
             K.solid, K.vol, K.encrypt, K.hide_names, K.vol_text);
    db_set_text(PRESET_KEY, v);
}

static const uint64_t volumes[] = { 0, 5000000, 10000000, 25000000, 50000000, 100000000,
                                    700000000ull, 1000000000ull, 4000000000ull, 4700000000ull };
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
    if (kind < ARC_KIND_ZIP || kind > ARC_KIND_XZ || f[1] < 0 || f[1] > 5 ||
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

static void copy_recycle_list(AJob *j, const wchar_t *const *paths, int n) {
    if (!paths || n <= 0) return;
    j->recycle_after = calloc((size_t)n, sizeof *j->recycle_after);
    if (!j->recycle_after) return;
    for (int i = 0; i < n; i++)
        if (paths[i] && (j->recycle_after[j->recycle_count] = w_dup(paths[i]))) j->recycle_count++;
}

static void start_create_one(bool replace, const wchar_t *archive_path, const wchar_t *const *srcs, int nsrc) {
    AJob *j = new_job(J_CREATE, archive_path);
    if (!j) return;
    bool zip = K.kind == ARC_KIND_ZIP, seven = K.kind == ARC_KIND_7Z;
    bool can_enc = zip || seven;
    bool can_split = zip || seven || K.kind == ARC_KIND_TAR;
    if (K.custom && K.encrypt && can_enc) {   /* answered when the worker asks; wiped when the job ends */
        wchar_t w[256];
        w_from_u8(w, countof(w), K.pw, -1);
        j->trying = w_dup(w);
        plat_secure_zero(w, sizeof w);
    }
    wcsncpy(j->dest, K.dir, ADDR_MAX - 1);
    u8_from_w(j->dest_u8, sizeof j->dest_u8, K.dir, -1);
    j->count = nsrc;
    snprintf(j->first, sizeof j->first, "%s", j->name);
    if (K.custom && K.delete_after) copy_recycle_list(j, srcs, nsrc);
    j->keep_originals = K.custom && (K.inc_mask[0] || K.exc_mask[0]);
    ArcSource *src = calloc((size_t)nsrc, sizeof *src);
    if (!src) { job_drop(j); return; }
    for (int i = 0; i < nsrc; i++) {
        src[i].disk = srcs[i];
        src[i].name = path_leaf(srcs[i]);
    }
    static const int levels[6] = { 0, 1, 3, 5, 7, 9 };
    static const int word_sizes[5] = { 0, 32, 64, 128, 256 };
    static const wchar_t *const mfs[5] = { NULL, L"bt2", L"bt3", L"bt4", L"hc4" };
    static const wchar_t *const sblocks[9] = { NULL, L"1m", L"4m", L"16m", L"64m", L"256m", L"1g", L"4g", L"e" };
    wchar_t inc_w[256] = L"", exc_w[256] = L"", cmt_w[512] = L"";
    ArcRequest r;
    memset(&r, 0, sizeof r);
    r.op = ARC_OP_CREATE;
    r.archive = archive_path;
    r.kind = K.kind;
    r.level = K.custom ? levels[K.preset >= 0 && K.preset < 6 ? K.preset : 3] : 5;
    r.solid = seven && K.solid;
    if (K.custom) {
        r.threads = K.threads;
        r.method = method_ok(K.kind, K.method) ? K.method : ARC_METHOD_AUTO;
        r.dict_log = dict_max(K.kind, r.method) >= K.dict ? K.dict : 0;
        r.word_size = K.word_size >= 0 && K.word_size < 5 ? word_sizes[K.word_size] : 0;
        r.match_finder = seven && K.mf > 0 && K.mf < 5 ? mfs[K.mf] : NULL;
        r.solid_block = seven && K.solid && K.solid_block > 0 && K.solid_block < 9 ? sblocks[K.solid_block] : NULL;
        r.volume_size = !can_split ? 0 : K.vol == VOL_OTHER ? parse_size(K.vol_text) : volumes[K.vol];
        r.password = K.encrypt && can_enc;
        r.encrypt_headers = r.password && seven && K.hide_names;
        r.enc_mode = (ArcEncMode)(K.enc_mode == 1 ? ARC_ENC_AES192 : K.enc_mode == 2 ? ARC_ENC_AES128 :
                                  K.enc_mode == 3 ? ARC_ENC_ZIPCRYPTO : ARC_ENC_AES256);
        r.path_mode = K.path_mode ? ARC_PATH_FLATTEN : ARC_PATH_RELATIVE;
        r.keep_ctime = K.keep_ctime;
        r.keep_atime = K.keep_atime;
        if (K.inc_mask[0]) { w_from_u8(inc_w, countof(inc_w), K.inc_mask, -1); r.include_mask = inc_w; }
        if (K.exc_mask[0]) { w_from_u8(exc_w, countof(exc_w), K.exc_mask, -1); r.exclude_mask = exc_w; }
        if (zip && !r.volume_size && K.comment[0]) { w_from_u8(cmt_w, countof(cmt_w), K.comment, -1); r.comment = cmt_w; }
    }
    r.rule = replace ? ARC_RULE_REPLACE : ARC_RULE_ASK;
    r.journal_dir = journal_dir[0] ? journal_dir : NULL;
    r.job_id = next_job_id++;
    r.sources = src;
    r.source_count = nsrc;
    start_job(j, &r);
    free(src);
}

static void start_create(bool replace) {
    if (K.custom && K.separate && K.count > 1) {
        int started = 0;
        for (int i = 0; i < K.count; i++) {
            if (free_slot() < 0) {
                app_toast("Started %d %s. The queue is full, so the rest didn't start.", started, plural(started, "archive", "archives"));
                break;
            }
            wchar_t stem[NAME_MAX_U8], out[NAME_MAX_U8], full[ADDR_MAX];
            arc_stem_of(path_leaf(K.paths[i]), stem, countof(stem));
            if (!stem[0]) wcsncpy(stem, path_leaf(K.paths[i]), countof(stem) - 1);
            _snwprintf(out, countof(out), L"%ls%ls", stem, ext_of_kind(K.kind));
            out[countof(out) - 1] = 0;
            if (!path_join(full, ADDR_MAX, K.dir, out)) continue;
            const wchar_t *one[1] = { K.paths[i] };
            start_create_one(replace, full, one, 1);
            started++;
        }
        return;
    }
    wchar_t archive[ADDR_MAX];
    if (!path_join(archive, ADDR_MAX, K.dir, K.out)) return;
    start_create_one(replace, archive, (const wchar_t *const *)K.paths, K.count);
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
    int n = inner[0] ? _snwprintf(out, (size_t)cap, L"%ls" PLAT_SEPW L"%ls", inner, leaf) : _snwprintf(out, (size_t)cap, L"%ls", leaf);
    if (n < 0 || n >= cap) { out[0] = 0; return false; }
    return true;
}

/* An entry is at path, or a folder is (folders may only be implied by the paths below them). */
static bool taken_in(const ArcView *v, const wchar_t *path) {
    size_t n = wcslen(path);
    for (int i = 0; i < v->count; i++) {
        const wchar_t *p = v->ents[i].path;
        if (!plat_path_ncmp(p, path, n) && (p[n] == 0 || p[n] == PLAT_SEP)) return true;
    }
    return false;
}

static const char *name_problem(OpsName k, const char *name, char *buf, int cap) {
    switch (k) {
    case OPS_NAME_EMPTY: return "Enter a name.";
    case OPS_NAME_CHARS: return PLAT_ROOT_LEN == 1 ? "Names can't contain /. Choose another name." : "Names can't contain \\ / : * ? \" < > |. Choose another name.";
    case OPS_NAME_RESERVED: snprintf(buf, (size_t)cap, "\"%s\" is reserved by " W_OS ". Choose another name.", name); return buf;
    case OPS_NAME_DOTS: return PLAT_ROOT_LEN == 1 ? "Use a name other than . or .." : "Use a name other than . or .., and remove any space or period at the end.";
    case OPS_NAME_LONG: return "That name is too long. Use 255 characters or fewer.";
    default: return NULL;
    }
}

/* One update of v's archive: the engine writes a temporary sibling, checks it, then puts it in place. The archive
 * must be as it was listed (size and time); encrypted entries keep their password, and hidden names stay hidden. */
static void start_update(ArcView *v, const ArcUpdateOp *ops, int n, const wchar_t *folder, const char *select) {
    const wchar_t *one[1] = { v->archive };
    if (!ui_seeds_free_or_say(one, 1)) return;          /* the archive can be the source of seeds */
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
    if (plat_path_cmp(wn, wo) && taken_in(v, to)) {   /* a change of case only is a rename of the same entry */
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

bool ui_arc_sheet_open(void) {
    return P.open || Q.open || E.open || K.open || R.open || DL.open || AD.open ||
           IN.open || CM.open || RP.open || CV.open || MK.open || SP.open || CB.open || PW.open || BM.open;
}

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
                    .color = L.liquid ? BARE_RGBA(0, 0, 0, 0) : L.bar, .border = 1, .border_color = L.edge,      \
                    .shadow = L.float_shadow, .animate = L.ui)

static void password_answer(bool give) {
    wchar_t w[256];
    w_from_u8(w, countof(w), P.pw, -1);
    plat_secure_zero(P.pw, sizeof P.pw);
    if (give && P.remember && w[0]) arc_vault_add(w);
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
        bare_row(.id = BARE_ID("arc_pw_rem"), .gap = 8, .align = BARE_CENTER, .pad = { 2, 0, 2, 0 }) {
            if (bare_this().clicked) P.remember = !P.remember;
            bare_stack(.width = 16, .height = 16, .radius = 4, .align = BARE_CENTER,
                       .color = P.remember ? L.accent : L.field, .border = 1,
                       .border_color = P.remember ? L.accent : L.field_border) {
                if (P.remember) ui_icon(IC_CHECK, 10, BARE_WHITE);
            }
            bare_text("Remember the password until Conqueror closes", .font = app.font, .size = 12.5f, .color = L.muted);
        }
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
            const char *leaf = strrchr(name, PLAT_SEPC) ? strrchr(name, PLAT_SEPC) + 1 : name;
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

static void extract_start_path(const wchar_t *archive, const wchar_t *dest, ArcRule rule, ArcPathMode pmode,
                               const wchar_t *inc_mask, const wchar_t *exc_mask, const wchar_t *prefill_pw,
                               bool keep_broken, bool recycle_after, bool open_after) {
    if (!make_dest(dest)) {
        char d[ADDR_MAX * 3];
        u8_from_w(d, sizeof d, dest, -1);
        app_toast("%s isn't available or you can't write there. Choose another folder, then try again.", d);
        return;
    }
    AJob *j = new_job(J_EXTRACT, archive);
    if (!j) return;
    wcsncpy(j->dest, dest, ADDR_MAX - 1);
    u8_from_w(j->dest_u8, sizeof j->dest_u8, dest, -1);
    if (prefill_pw && prefill_pw[0]) j->trying = w_dup(prefill_pw);
    if (recycle_after) {
        const wchar_t *one[1] = { archive };
        copy_recycle_list(j, one, 1);
    }
    j->keep_originals = (inc_mask && inc_mask[0]) || (exc_mask && exc_mask[0]);
    j->open_after = open_after;
    ArcRequest r;
    memset(&r, 0, sizeof r);
    r.op = ARC_OP_EXTRACT;
    r.archive = archive;
    r.dest = dest;
    r.rule = rule;
    r.path_mode = pmode;
    r.include_mask = inc_mask && inc_mask[0] ? inc_mask : NULL;
    r.exclude_mask = exc_mask && exc_mask[0] ? exc_mask : NULL;
    r.keep_broken = keep_broken;
    bool arrival = reaches_rules(dest);
    if (arrival) rules_arrival_begin(RULE_SRC_ARCHIVE);
    start_job(j, &r);
    if (arrival) {
        if (j->job) j->arrival = true;
        else rules_arrival_end();
    }
}

static void toggle_row(const char *id, const char *label, bool *val) {
    bare_row(.id = BARE_ID(id), .gap = 8, .align = BARE_CENTER, .pad = { 2, 0, 2, 0 }) {
        if (bare_this().clicked) *val = !*val;
        bare_stack(.width = 16, .height = 16, .radius = 4, .align = BARE_CENTER,
                   .color = *val ? L.accent : L.field, .border = 1,
                   .border_color = *val ? L.accent : L.field_border) {
            if (*val) ui_icon(IC_CHECK, 10, BARE_WHITE);
        }
        bare_text(label, .font = app.font, .size = 12.5f, .color = L.text, .nowrap = true);
    }
}

static void extract_submit(void) {
    wchar_t raw[ADDR_MAX], base_dest[ADDR_MAX], a[ADDR_MAX], in[ADDR_MAX];
    w_from_u8(raw, ADDR_MAX, E.dest, -1);
    bool absolute = plat_is_abs(raw);
    if (!absolute || !path_normalize(base_dest, ADDR_MAX, raw) || arcview_split(base_dest, a, ADDR_MAX, in, ADDR_MAX)) {
        snprintf(E.error, sizeof E.error, "%s isn't available or you can't write there. Choose another folder, then try "
                                          "again.", E.dest[0] ? E.dest : "This destination");
        return;
    }
    wchar_t inc_w[256] = L"", exc_w[256] = L"", pw_w[256] = L"";
    if (E.inc_mask[0]) w_from_u8(inc_w, countof(inc_w), E.inc_mask, -1);
    if (E.exc_mask[0]) w_from_u8(exc_w, countof(exc_w), E.exc_mask, -1);
    if (E.pw[0]) w_from_u8(pw_w, countof(pw_w), E.pw, -1);
    ArcRule rule = (ArcRule)E.rule;
    ArcPathMode pmode = E.path_mode ? ARC_PATH_FLATTEN : ARC_PATH_RELATIVE;
    bool keep_broken = E.keep_broken, del_after = E.delete_after, open_after = E.open_after;
    int dest_mode = E.dest_mode;

    if (E.from_paths) {
        for (int i = 0; i < E.path_count; i++) {
            wchar_t dest[ADDR_MAX];
            if (dest_mode == 1) {
                wchar_t stem[NAME_MAX_U8];
                arc_stem_of(path_leaf(E.paths[i]), stem, countof(stem));
                if (!stem[0]) wcscpy(stem, L"Extracted");
                path_join(dest, ADDR_MAX, base_dest, stem);
            } else {
                wcsncpy(dest, base_dest, ADDR_MAX - 1);
                dest[ADDR_MAX - 1] = 0;
            }
            extract_start_path(E.paths[i], dest, rule, pmode, inc_w, exc_w, pw_w, keep_broken, del_after, open_after && i == 0);
        }
        plat_secure_zero(pw_w, sizeof pw_w);
        extract_close();
        return;
    }

    Tab *t = app_tab_by_uid(E.tab);
    if (!t) { plat_secure_zero(pw_w, sizeof pw_w); extract_close(); return; }
    wchar_t archive[ADDR_MAX], inner[ADDR_MAX], final_dest[ADDR_MAX];
    ArcView *v = view_of(t, archive, ADDR_MAX, inner, ADDR_MAX);
    if (!v) { plat_secure_zero(pw_w, sizeof pw_w); extract_close(); return; }
    wcsncpy(final_dest, base_dest, ADDR_MAX - 1);
    final_dest[ADDR_MAX - 1] = 0;
    if (dest_mode == 1 || (dest_mode == 2 && arcview_smart_needs_dir(v))) {
        wchar_t stem[NAME_MAX_U8];
        arc_stem_of(path_leaf(archive), stem, countof(stem));
        if (!stem[0]) wcscpy(stem, L"Extracted");
        path_join(final_dest, ADDR_MAX, base_dest, stem);
    }
    bool selected = E.selected;
    plat_secure_zero(E.pw, sizeof E.pw);
    extract_close();

    uint32_t *idx = NULL;
    char first[NAME_MAX_U8] = "";
    int n = 0;
    if (selected) {
        n = selected_indices(t, v, inner, &idx, first, sizeof first);
        if (!n) { plat_secure_zero(pw_w, sizeof pw_w); app_toast("Select an entry to extract, rename or delete."); return; }
    }
    if (!make_dest(final_dest)) {
        char d[ADDR_MAX * 3];
        u8_from_w(d, sizeof d, final_dest, -1);
        app_toast("%s isn't available or you can't write there. Choose another folder, then try again.", d);
        free(idx);
        plat_secure_zero(pw_w, sizeof pw_w);
        return;
    }
    AJob *j = new_job(J_EXTRACT, archive);
    if (!j) { free(idx); plat_secure_zero(pw_w, sizeof pw_w); return; }
    wcsncpy(j->dest, final_dest, ADDR_MAX - 1);
    u8_from_w(j->dest_u8, sizeof j->dest_u8, final_dest, -1);
    j->count = selected ? (selected_rows(t) == 1 ? 1 : n) : 0;
    if (selected && selected_rows(t) == 1) snprintf(j->first, sizeof j->first, "%s", first);
    if (pw_w[0]) j->trying = w_dup(pw_w);
    if (del_after) { const wchar_t *one[1] = { archive }; copy_recycle_list(j, one, 1); }
    j->keep_originals = selected || inc_w[0] || exc_w[0];
    j->open_after = open_after;
    ArcRequest r;
    memset(&r, 0, sizeof r);
    r.op = ARC_OP_EXTRACT;
    r.archive = archive;
    r.dest = final_dest;
    r.base = selected ? inner : NULL;
    r.indices = idx;
    r.index_count = (uint32_t)n;
    r.rule = rule;
    r.path_mode = pmode;
    r.include_mask = inc_w[0] ? inc_w : NULL;
    r.exclude_mask = exc_w[0] ? exc_w : NULL;
    r.keep_broken = keep_broken;
    r.expect_size = v->size;
    r.expect_mtime = v->mtime;
    bool arrival = reaches_rules(final_dest);
    if (arrival) rules_arrival_begin(RULE_SRC_ARCHIVE);
    start_job(j, &r);
    if (arrival) {
        if (j->job) j->arrival = true;
        else rules_arrival_end();
    }
    free(idx);
    plat_secure_zero(pw_w, sizeof pw_w);
}

static void extract_sheet(void) {
    char name[NAME_MAX_U8] = "", line[NAME_MAX_U8 + 160];
    const char *title = E.from_paths ? (E.path_count == 1 ? "Extract archive" : "Extract archives")
                                     : (E.selected ? "Extract selected" : "Extract all");
    if (escape) { extract_close(); return; }
    if (E.from_paths) {
        if (E.path_count == 1) {
            u8_from_w(name, sizeof name, path_leaf(E.paths[0]), -1);
            snprintf(line, sizeof line, "Choose extraction options for \"%s\".", name);
        } else {
            snprintf(line, sizeof line, "Choose extraction options for %d archives.", E.path_count);
        }
    } else {
        Tab *t = app_tab_by_uid(E.tab);
        if (!t || !ui_arc_ready(t)) { extract_close(); return; }
        wchar_t archive[ADDR_MAX], inner[ADDR_MAX];
        ArcView *v = view_of(t, archive, ADDR_MAX, inner, ADDR_MAX);
        u8_from_w(name, sizeof name, path_leaf(archive), -1);
        if (E.selected && E.count == 1) snprintf(line, sizeof line, "Extract 1 selected item from \"%s\".", name);
        else if (E.selected) snprintf(line, sizeof line, "Extract %d selected items from \"%s\".", E.count, name);
        else snprintf(line, sizeof line, "Extract all %d %s from \"%s\".", v ? v->count : 0,
                      plural(v ? v->count : 0, "entry", "entries"), name);
    }
    float fields_h = app.win.y - 300;
    if (fields_h < 180) fields_h = 180;
    SHEET("arc_ex", title, 640) {
        title_row(IC_DOWNLOAD, title, L.accent);
        body(line, L.muted);
        bare_column(.id = BARE_ID("arc_ex_fields"), .width = BARE_GROW, .gap = 9, .max_height = fields_h,
                    .scroll = BARE_SCROLL_Y, .pad = { 0, 6, 0, 0 }) {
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
                    wchar_t init[ADDR_MAX], picked[ADDR_MAX], parent[ADDR_MAX];
                    w_from_u8(init, ADDR_MAX, E.dest, -1);
                    if (plat_attrs(init) == PLAT_ATTR_INVALID && path_parent(init, parent, ADDR_MAX))
                        wcscpy(init, parent);
                    if (shell_pick_folder(init, picked, ADDR_MAX)) {
                        u8_from_w(E.dest, sizeof E.dest, picked, -1);
                        E.error[0] = 0;
                    }
                }
            }
            if (strcmp(before, E.dest)) E.error[0] = 0;
            static const char *const dmodes[] = { "To folder", "Subfolder", "Smart" };
            int dm = chips("arc_ex_dmode", "Folder mode", dmodes, E.from_paths ? 2 : 3, E.dest_mode, NULL);
            if (dm >= 0) E.dest_mode = dm;
            static const char *const pmodes[] = { "Relative paths", "No paths (flatten)" };
            int pm = chips("arc_ex_pmode", "Path mode", pmodes, 2, E.path_mode, NULL);
            if (pm >= 0) E.path_mode = pm;
            static const char *const rules[] = { "Ask", "Replace", "Skip", "Keep both", "Update older", "Freshen" };
            int rl = chips("arc_ex_rule", "Overwrite", rules, 6, E.rule, NULL);
            if (rl >= 0) E.rule = rl;
            bare_row(.width = BARE_GROW, .gap = 12, .align = BARE_CENTER) {
                option_label("Include mask");
                BareBox fb = field_box(false);
                bare_input(E.inc_mask, sizeof E.inc_mask, .id = BARE_ID("arc_ex_inc"), .style = &fb, .width = BARE_GROW,
                           .caret = L.accent, .label = "Include mask", .help = "Optional wildcard list, such as *.jpg;*.png");
            }
            bare_row(.width = BARE_GROW, .gap = 12, .align = BARE_CENTER) {
                option_label("Exclude mask");
                BareBox fb = field_box(false);
                bare_input(E.exc_mask, sizeof E.exc_mask, .id = BARE_ID("arc_ex_exc"), .style = &fb, .width = BARE_GROW,
                           .caret = L.accent, .label = "Exclude mask", .help = "Optional wildcard list, such as *.tmp;*.log");
            }
            bare_row(.width = BARE_GROW, .gap = 12, .align = BARE_CENTER) {
                option_label("Password");
                BareBox fb = field_box(false);
                bare_input(E.pw, sizeof E.pw, .id = BARE_ID("arc_ex_pw"), .style = &fb, .width = BARE_GROW,
                           .caret = L.accent, .password = true, .label = "Password",
                           .help = "Optional. Leave blank to be asked when needed.");
            }
            bare_row(.width = BARE_GROW, .gap = 18, .align = BARE_CENTER) {
                toggle_row("arc_ex_kb", "Keep broken files", &E.keep_broken);
                toggle_row("arc_ex_del", "Recycle archive on success", &E.delete_after);
                toggle_row("arc_ex_open", "Open folder when done", &E.open_after);
            }
            if (E.error[0]) note(E.error, L.danger);
            bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
                bool cancel = ui_button(BARE_ID("arc_ex_cancel"), 0, "Cancel", true, false).clicked;
                bool go = ui_button(BARE_ID("arc_ex_ok"), IC_DOWNLOAD, "Extract", E.dest[0] != 0, true).clicked ||
                          (f.submitted && E.dest[0]);
                if (cancel) extract_close();
                else if (go) extract_submit();
            }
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
        note("Entries deleted from an archive don't go to the " W_BIN ". You cannot undo this.", L.muted);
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
        note("Replace puts the new item in place of the entry. A folder is merged, so entries that aren't in the new "
             "folder stay.", L.muted);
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
    bool can_enc = K.kind == ARC_KIND_ZIP || K.kind == ARC_KIND_7Z;
    bool can_split = K.kind == ARC_KIND_ZIP || K.kind == ARC_KIND_7Z || K.kind == ARC_KIND_TAR;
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
    bool absolute = plat_is_abs(raw);
    uint32_t at = absolute && path_normalize(dest, ADDR_MAX, raw) ? plat_attrs(dest) : PLAT_ATTR_INVALID;
    if (at == PLAT_ATTR_INVALID || !(at & PLAT_ATTR_DIRECTORY) || arcview_split(dest, a, ADDR_MAX, in, ADDR_MAX)) {
        snprintf(buf, sizeof buf, "%s isn't available or you can't write there. Choose another folder, then try again.",
                 K.dest[0] ? K.dest : "This destination");
        compress_fail("Choose another destination", buf);
        return;
    }
    for (int i = 0; i < K.count; i++)
        if (ops_inside(dest, K.paths[i])) {
            compress_fail("Choose another destination", "The new archive can't be saved inside a folder it compresses. "
                                                         "Choose another folder, then try again.");
            return;
        }
    if (K.encrypt && can_enc && !K.pw[0]) { compress_fail("Password required", "Turn off Encryption or enter a password."); return; }
    if (K.encrypt && can_enc && strcmp(K.pw, K.pw2)) {
        compress_fail("Passwords don't match", "Enter the same password in both fields.");
        return;
    }
    if (can_split && K.vol == VOL_OTHER && !parse_size(K.vol_text)) {
        compress_fail("Option not available", "Split volumes needs a size of 64 KB or more. Enter a size such as 20 MB.");
        return;
    }
    wcsncpy(K.dir, dest, ADDR_MAX - 1);
    wcsncpy(K.out, out, countof(K.out) - 1);
    if (!(K.separate && K.count > 1)) {
        wchar_t full[ADDR_MAX], file[NAME_MAX_U8 + 8];
        _snwprintf(file, countof(file), can_split && K.vol ? L"%ls.001" : L"%ls", K.out);   /* the first volume */
        if (path_join(full, ADDR_MAX, K.dir, file) && plat_attrs(full) != PLAT_ATTR_INVALID) {
            K.replace_ask = true;
            return;
        }
    }
    if (start_checked(false)) quick_close();
}

static void compress_sheet(void) {
    bool zip = K.kind == ARC_KIND_ZIP, seven = K.kind == ARC_KIND_7Z;
    bool is_tar_like = K.kind == ARC_KIND_TGZ || K.kind == ARC_KIND_TBZ2 || K.kind == ARC_KIND_TXZ;
    bool is_single = K.kind == ARC_KIND_GZIP || K.kind == ARC_KIND_BZIP2 || K.kind == ARC_KIND_XZ;
    bool can_enc = zip || seven;
    bool can_split = zip || seven || K.kind == ARC_KIND_TAR;
    char title[64], out8[NAME_MAX_U8], items[32], mem[32];
    wchar_t out[NAME_MAX_U8];
    compress_output(out, countof(out));
    u8_from_w(out8, sizeof out8, out, -1);
    snprintf(title, sizeof title, K.count == 1 ? "Compress 1 item" : "Compress %d items", K.count);
    snprintf(items, sizeof items, K.count == 1 ? "1 item" : "%d items", K.count);
    fmt_size(mem, sizeof mem, memory_for(K.kind, K.preset, K.threads, K.custom ? K.method : ARC_METHOD_AUTO, K.custom ? K.dict : 0));
    int cpus = plat_cpu_count();
    float fields_h = app.win.y - 340;
    if (fields_h < 180) fields_h = 180;
    BareState nf = { 0 };
    SHEET("arc_cz", title, 700) {
        title_row(IC_ZIP, title, L.accent);
        body("Choose compression, encryption, splitting, and filter options.", L.muted);
        bare_column(.id = BARE_ID("arc_cz_fields"), .width = BARE_GROW, .gap = 8, .max_height = fields_h,
                    .scroll = BARE_SCROLL_Y, .pad = { 0, 8, 0, 0 }) {
            bool name_bad = K.error_title && (!strcmp(K.error_title, "Name required") || !strcmp(K.error_title, "Name not allowed"));
            bare_row(.width = BARE_GROW, .gap = 12, .align = BARE_CENTER) {
                option_label("Output name");
                BareBox box = field_box(name_bad);
                if (K.focus) { K.focus = false; bare_focus(BARE_ID("arc_cz_name")); bare_edit(BARE_ID("arc_cz_name"), BARE_EDIT_SELECT_ALL); }
                nf = bare_input(K.name, sizeof K.name, .id = BARE_ID("arc_cz_name"), .style = &box, .width = BARE_GROW,
                                .caret = L.accent, .label = "Output name",
                                .help = "The name of the new archive, with the format's extension added if you leave it out.");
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
            static const char *const formats[] = { "ZIP", "7z", "tar.gz", "tar.bz2", "tar.xz", "tar", "WIM" };
            static const ArcKind fkinds[] = { ARC_KIND_ZIP, ARC_KIND_7Z, ARC_KIND_TGZ, ARC_KIND_TBZ2, ARC_KIND_TXZ, ARC_KIND_TAR, ARC_KIND_WIM };
            int cur_f = 0;
            for (int fi = 0; fi < (int)countof(fkinds); fi++) if (fkinds[fi] == K.kind) cur_f = fi;
            int f = chips("arc_cz_fmt", "Format", formats, (int)countof(formats), cur_f, NULL);
            if (f >= 0) K.kind = fkinds[f];
            if (is_tar_like || is_single)
                note("You can create and extract these formats, but you can't edit or encrypt them.", L.muted);
            static const char *const presets[] = { "Store", "Fastest", "Fast", "Normal", "Max", "Ultra" };
            bool save = false;
            int p = chips_with("arc_cz_pre", "Level", presets, 6, K.preset, NULL, "Save preset" ELLIPSIS, &save);
            if (p >= 0) K.preset = p;
            if (save) K.save_ask = true;
            if (K.save_ask) {
                bare_row(.width = BARE_GROW, .gap = 12) {
                    option_label("");
                    bare_column(.width = BARE_GROW, .gap = 8) {
                        note("Save these options as the default preset. Passwords are never saved.", L.muted);
                        bare_row(.gap = 8) {
                            if (ui_button(BARE_ID("arc_cz_psave"), 0, "Save preset", true, false).clicked) {
                                preset_save();
                                K.save_ask = false;
                                app_toast("Preset saved.");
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
                const char *m_why = K.preset == 0 ? "Store doesn't compress." : NULL;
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
                const char *d_why = K.preset == 0 ? "Store uses no dictionary." : NULL;
                int dp = chips("arc_cz_dict", "Dictionary", dict_names, nd, d_why ? 0 : cur_d, d_why);
                if (dp >= 0) K.dict = dict_logs[dp];
            }
            if ((zip || seven) && K.preset > 0) {
                static const char *const ws_names[] = { "Auto", "32", "64", "128", "256" };
                int wp = chips("arc_cz_ws", "Word size", ws_names, 5, K.word_size, NULL);
                if (wp >= 0) K.word_size = wp;
            }
            if (seven && K.preset > 0) {
                static const char *const mf_names[] = { "Auto", "bt2", "bt3", "bt4", "hc4" };
                int mp = chips("arc_cz_mf", "Match finder", mf_names, 5, K.mf, NULL);
                if (mp >= 0) K.mf = mp;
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
            if (seven) {
                static const char *const on_off[] = { "On", "Off" };
                int so = chips("arc_cz_solid", "Solid mode", on_off, 2, K.solid ? 0 : 1, NULL);
                if (so >= 0) K.solid = so == 0;
                if (K.solid) {
                    static const char *const sb_names[] = { "All", "1M", "4M", "16M", "64M", "256M", "1G", "4G", "By ext" };
                    int sbp = chips("arc_cz_sb", "Solid block", sb_names, 9, K.solid_block, NULL);
                    if (sbp >= 0) K.solid_block = sbp;
                }
            }
            static const char *const vols[] = { "None", "5 MB", "10 MB", "25 MB", "50 MB", "100 MB", "700 MB", "1 GB", "4 GB", "4.7 GB", "Other" ELLIPSIS };
            const char *vol_why = can_split ? NULL : "This format doesn't support split volumes here. Choose ZIP, 7z, or tar.";
            int vo = chips("arc_cz_vol", "Split volumes", vols, (int)countof(vols), can_split ? K.vol : 0, vol_why);
            if (vo >= 0) K.vol = vo;
            if (can_split && K.vol == VOL_OTHER) {
                bare_row(.width = BARE_GROW, .gap = 12, .align = BARE_CENTER) {
                    option_label("Volume size");
                    BareBox box = field_box(K.error_title && !strcmp(K.error_title, "Option not available"));
                    bare_input(K.vol_text, sizeof K.vol_text, .id = BARE_ID("arc_cz_volsize"), .style = &box, .width = 160,
                               .caret = L.accent, .label = "Volume size", .help = "Enter a size such as 20 MB or 1.5 GB.");
                    note("Example: 20 MB, 1.5 GB, 700 KB.", L.muted);
                }
            }
            static const char *const encs[] = { "None", "AES-256", "AES-192", "AES-128", "ZipCrypto" };
            const char *enc_why = can_enc ? NULL : "This format doesn't support encryption. Choose ZIP or 7z.";
            int cur_e = !K.encrypt || !can_enc ? 0 : seven ? 1 : (K.enc_mode + 1);
            int en = chips("arc_cz_enc", "Encryption", encs, seven ? 2 : 5, cur_e, enc_why);
            if (en >= 0) {
                K.encrypt = en > 0;
                if (en > 0) K.enc_mode = en - 1;
            }
            if (K.encrypt && can_enc) {
                bool pw_bad = K.error_title && (!strcmp(K.error_title, "Password required") || !strcmp(K.error_title, "Passwords don't match"));
                bare_row(.width = BARE_GROW, .gap = 12, .align = BARE_CENTER) {
                    option_label("Password");
                    BareBox box = field_box(pw_bad);
                    bare_input(K.pw, sizeof K.pw, .id = BARE_ID("arc_cz_pw"), .style = &box, .width = BARE_GROW,
                               .caret = L.accent, .password = true, .label = "Password");
                }
                bare_row(.width = BARE_GROW, .gap = 12, .align = BARE_CENTER) {
                    option_label("Confirm password");
                    BareBox box = field_box(pw_bad);
                    bare_input(K.pw2, sizeof K.pw2, .id = BARE_ID("arc_cz_pw2"), .style = &box, .width = BARE_GROW,
                               .caret = L.accent, .password = true, .label = "Confirm password");
                }
                if (seven) {
                    static const char *const off_on[] = { "Off", "On" };
                    int hn = chips("arc_cz_hide", "Encrypt names", off_on, 2, K.hide_names ? 1 : 0, NULL);
                    if (hn >= 0) K.hide_names = hn == 1;
                } else if (zip) {
                    note(K.enc_mode == 3
                         ? "Warning: ZipCrypto is weak. Use AES-256 or 7z unless an old app needs ZipCrypto."
                         : "AES-encrypted ZIP files need 7-Zip, WinRAR, or WinZip. Choose 7z to encrypt file names too.",
                         K.enc_mode == 3 ? L.danger : L.muted);
                }
            }
            static const char *const pmodes[] = { "Relative paths", "No paths (flatten)" };
            int pm = chips("arc_cz_pmode", "Paths", pmodes, 2, K.path_mode, NULL);
            if (pm >= 0) K.path_mode = pm;
            bare_row(.width = BARE_GROW, .gap = 12, .align = BARE_CENTER) {
                option_label("Include mask");
                BareBox fb = field_box(false);
                bare_input(K.inc_mask, sizeof K.inc_mask, .id = BARE_ID("arc_cz_inc"), .style = &fb, .width = BARE_GROW,
                           .caret = L.accent, .label = "Include mask", .help = "Optional wildcard list, such as *.c;*.h");
            }
            bare_row(.width = BARE_GROW, .gap = 12, .align = BARE_CENTER) {
                option_label("Exclude mask");
                BareBox fb = field_box(false);
                bare_input(K.exc_mask, sizeof K.exc_mask, .id = BARE_ID("arc_cz_exc"), .style = &fb, .width = BARE_GROW,
                           .caret = L.accent, .label = "Exclude mask", .help = "Optional wildcard list, such as *.tmp;node_modules;.git");
            }
            if (zip && K.vol == 0) {
                bare_row(.width = BARE_GROW, .gap = 12, .align = BARE_CENTER) {
                    option_label("ZIP comment");
                    BareBox fb = field_box(false);
                    bare_input(K.comment, sizeof K.comment, .id = BARE_ID("arc_cz_cmt"), .style = &fb, .width = BARE_GROW,
                               .caret = L.accent, .label = "Archive comment");
                }
            }
            bare_row(.width = BARE_GROW, .gap = 16, .align = BARE_CENTER) {
                toggle_row("arc_cz_del", "Recycle sources on success", &K.delete_after);
                if (K.count > 1) toggle_row("arc_cz_sep", "Separate archive per item", &K.separate);
                toggle_row("arc_cz_tc", "Store created time", &K.keep_ctime);
                toggle_row("arc_cz_ta", "Store accessed time", &K.keep_atime);
            }
        }
        char dest_line[ADDR_MAX * 3];
        snprintf(dest_line, sizeof dest_line, "%s", K.dest);
        bare_column(.width = BARE_GROW, .padding = 12, .gap = 5, .radius = L.liquid ? 12.0f : 4.0f, .color = L.field,
                    .border = 1, .border_color = L.hairline) {
            info_row("Destination", dest_line);
            info_row("Output name", K.separate && K.count > 1 ? "(one archive per item)" : out8);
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
    int lines = 1 + (int)(bare_text_width(TIP.text, &(BareTextStyle){ .font = app.font, .size = 12.5f }) / (w - 40));
    float h = 22 + 17.0f * (float)lines;
    if (y + h > app.win.y - 6 && TIP.r.y - 6 - h > 6) y = TIP.r.y - 6 - h;   /* no room below: above the control */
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
    else if (IN.open) info_sheet();
    else if (CM.open) comment_sheet();
    else if (RP.open) repair_sheet();
    else if (CV.open) convert_sheet();
    else if (MK.open) mkdir_sheet();
    else if (SP.open) split_sheet();
    else if (CB.open) combine_sheet();
    else if (PW.open) vault_sheet();
    else if (BM.open) bench_sheet();
    tip_overlay();   /* last: over the sheets, whose options have tooltips too */
}

/* ---- the transfer panel ---------------------------------------------------------------------------------------- */

bool ui_arc_panel_wanted(void) {
    for (int i = 0; i < MAX_JOBS; i++)
        if (jobs[i].used && jobs[i].kind != J_PREVIEW && (jobs[i].ended || now_ms() - jobs[i].started > 400 || jobs[i].cancelling)) return true;
    return false;
}

bool ui_arc_busy(void) {
    for (int i = 0; i < MAX_JOBS; i++) if (jobs[i].used && !jobs[i].ended && jobs[i].kind != J_PREVIEW) return true;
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
            snprintf(text, (size_t)cap, "\"%s\" changed after it was opened, so nothing was updated. Try again.", j->name);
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
    if (j->kind == J_CONVERT && r->status == ARC_PARTIAL) {
        *title = "Conversion not complete";
        snprintf(text, (size_t)cap, "Some entries in \"%s\" couldn't be converted, so no new archive was made. The original "
                                    "was kept. Review the transfer panel.", j->name);
        return;
    }
    if ((j->kind == J_CONVERT || j->kind == J_COMBINE) && r->status == ARC_EXISTS) {
        *title = "Name already in use";
        snprintf(text, (size_t)cap, "\"%s\" is there now. Choose another name, then try again.", j->dest_u8);
        return;
    }
    if (j->kind == J_COMBINE && r->status == ARC_BROKEN) {
        *title = "A part is missing";
        snprintf(text, (size_t)cap, "Part %03u of \"%s\" is missing. No file was saved. Copy or download that part again, "
                                    "then try again.", r->done + 1, j->name);
        return;
    }
    switch (r->status) {
    case ARC_OK:
        *problem = false;
        if (j->kind == J_CONVERT) { *title = "Archive converted"; snprintf(text, (size_t)cap, "Saved the converted archive to %s.", j->dest_u8); }
        else if (j->kind == J_REPAIR) { *title = "Archive repaired"; snprintf(text, (size_t)cap, "Recovered %u %s into %s.", r->done, plural((int)r->done, "entry", "entries"), j->dest_u8); }
        else if (j->kind == J_SPLIT) { *title = "File split"; snprintf(text, (size_t)cap, "Split \"%s\" into %u %s.", j->name, r->done, plural((int)r->done, "part", "parts")); }
        else if (j->kind == J_COMBINE) { *title = "Files combined"; snprintf(text, (size_t)cap, "Combined %u %s into %s.", r->done, plural((int)r->done, "part", "parts"), j->dest_u8); }
        else if (create) { *title = "Archive created"; snprintf(text, (size_t)cap, "Created \"%s\" in %s.", j->name, j->dest_u8); }
        else if (j->kind == J_TEST) { *title = "Archive is intact"; snprintf(text, (size_t)cap, "No errors found."); }
        else {
            *title = "Extraction complete";
            if (j->count == 1 && j->first[0]) snprintf(text, (size_t)cap, "Extracted \"%s\" to %s.", j->first, j->dest_u8);
            else snprintf(text, (size_t)cap, "Extracted %u %s to %s.", r->done, plural((int)r->done, "entry", "entries"),
                          j->dest_u8);
        }
        return;
    case ARC_PARTIAL:
        if (j->kind == J_REPAIR) {
            *title = "Archive partially repaired";
            snprintf(text, (size_t)cap, "Recovered %u %s and skipped %u damaged %s into %s.",
                     r->done, plural((int)r->done, "entry", "entries"),
                     r->skipped, plural((int)r->skipped, "entry", "entries"), j->dest_u8);
        } else if (j->kind == J_TEST) {
            *title = "This archive has problems";
            snprintf(text, (size_t)cap, "%u %s failed the integrity test. Review the transfer panel before extracting.",
                     r->failed + r->refused, plural((int)(r->failed + r->refused), "entry", "entries"));
        } else if (create) {
            uint32_t left = r->failed + r->refused;
            *title = update ? "Archive updated with problems" : "Archive created with problems";
            snprintf(text, (size_t)cap, "%u %s couldn't be added to \"%s\" in %s. Review the transfer panel.", left,
                     plural((int)left, "item", "items"), j->name, j->dest_u8);
        } else if (r->done == 0 && r->failed == 0 && r->refused) {
            *title = "No entries were extracted";
            snprintf(text, (size_t)cap, "Every entry in \"%s\" was skipped because it could write outside %s or uses a "
                                        "name " W_OS " doesn't allow.", j->name, j->dest_u8);
        } else if (r->failed == 0 && r->refused) {
            *title = r->refused == 1 ? "One entry was skipped" : "Some entries were skipped";
            if (r->refused == 1)
                snprintf(text, (size_t)cap, "One entry in \"%s\" could write outside %s or uses a name " W_OS " doesn't "
                                            "allow. It was skipped. Review the transfer panel.", j->name, j->dest_u8);
            else
                snprintf(text, (size_t)cap, "%u entries in \"%s\" could write outside %s or use names " W_OS " doesn't "
                                            "allow. They were skipped and the others were extracted. Review the transfer "
                                            "panel.", r->refused, j->name, j->dest_u8);
        } else {
            *title = "Extraction finished with problems";
            snprintf(text, (size_t)cap, "%u %s extracted, %u failed and %u skipped. Review the transfer panel "
                                        "before using the extracted files.", r->done, plural((int)r->done, "entry", "entries"),
                     r->failed, r->refused + r->skipped);
        }
        return;
    case ARC_CANCELLED: case ARC_NO_PASSWORD:
        *problem = false;
        if (update) { *title = "Update canceled"; snprintf(text, (size_t)cap, "The original archive was not changed."); }
        else if (create) { *title = "Compression canceled"; snprintf(text, (size_t)cap, "The incomplete archive was removed."); }
        else if (j->kind == J_TEST) { *title = "Test canceled"; snprintf(text, (size_t)cap, "The archive was not changed."); }
        else {
            *title = "Extraction canceled";
            snprintf(text, (size_t)cap, "%u %s extracted before you canceled. Review the transfer panel.", r->done,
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
        snprintf(text, (size_t)cap, "7-Zip is missing from this copy of Conqueror. Install Conqueror again.");
        return;
    case ARC_EXISTS:
        *title = "Archive already exists";
        snprintf(text, (size_t)cap, "%s already has \"%s\". Choose another name, then try again.", j->dest_u8, j->name);
        return;
    case ARC_REFUSED:
        if (!create && r->refusal == ARC_REFUSE_CHANGED) {
            *title = "The archive changed";
            snprintf(text, (size_t)cap, "\"%s\" changed after it was opened, so nothing was extracted. Try again.", j->name);
            return;
        }
        *title = "Choose another destination";
        snprintf(text, (size_t)cap, "%s isn't available or you can't write there. Choose another folder, then try again.",
                 j->dest_u8);
        return;
    default:
        *title = create ? "Couldn't save the archive" : "Extraction stopped";
        if (create)
            snprintf(text, (size_t)cap, "The original archive was kept and the temporary file was removed. Check free "
                                        "space and permissions in %s, then try again.", j->dest_u8);
        else
            snprintf(text, (size_t)cap, "Check the destination, then try again (" W_ERR_TEXT ").", W_ERR_ARG(r->error));
        return;
    }
}

static void running_row(AJob *j, int i) {
    ArcProgress p;
    arc_progress(j->job, &p);
    char title[NAME_MAX_U8 + 64], sub[200], a[32], b[32], el[32];
    bool writes = j->kind == J_CREATE || j->kind == J_UPDATE || j->kind == J_CONVERT;
    const char *verb;
    if (j->kind == J_TEST) verb = "Testing";
    else if (j->kind == J_CREATE) verb = "Compressing";
    else if (j->kind == J_UPDATE) verb = "Updating";
    else if (j->kind == J_CONVERT) verb = "Converting";
    else if (j->kind == J_REPAIR) verb = "Repairing";
    else if (j->kind == J_SPLIT) verb = "Splitting";
    else if (j->kind == J_COMBINE) verb = "Combining";
    else if (j->kind == J_COMMENT) verb = "Saving comment";
    else if (j->kind == J_BENCHMARK) verb = "Benchmarking";
    else verb = "Extracting";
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
                if (clip_put_files(&one, 1, false, plat_ui_owner())) app_toast("Copied \"%s\".", j->name);
            }
        }
        if (can_open && ui_button(BARE_IDI("arc_job_open", (uint32_t)i), 0, "Open destination", true, false).clicked) {
            app_new_tab(LOC_DIR, j->dest, true);
            if (j->kind == J_CREATE) { Tab *t = active_tab(); if (t) tab_select_soon(t, j->name); }
        }
        if (ui_button(BARE_IDI("arc_job_dismiss", (uint32_t)i), 0, "Dismiss", true, !can_open).clicked) job_drop(j);
    }
}

/* ---- the Extract Bar (shown above the file list in Normal, Liquid and Nexus when inside an archive) -------- */

/* Two panes can show an archive, each with this bar. */
static BareId bar_id(const char *name) { return bare_id_index(name, ui_pane); }

static void bar_badge(const char *id, uint32_t glyph, const char *text, BareColor fg, BareColor bg, bool *clicked) {
    bare_row(.id = bar_id(id), .height = 22, .pad = { 0, 8, 0, 8 }, .gap = 4, .align = BARE_CENTER,
             .radius = L.liquid ? 11.0f : 4.0f, .color = bg, .border = 1,
             .border_color = BARE_RGBA(fg.r, fg.g, fg.b, 85),
             .hover = { .color = clicked ? BARE_RGBA(fg.r, fg.g, fg.b, 42) : bg }) {
        if (clicked && bare_this().clicked) *clicked = true;
        if (glyph) ui_icon(glyph, 11, fg);
        bare_text(text, .font = app.font, .size = 11.5f, .weight = BARE_SEMIBOLD, .color = fg, .nowrap = true);
    }
}

void ui_arc_bar(Tab *t) {
    wchar_t archive[ADDR_MAX], inner[ADDR_MAX];
    ArcView *v = view_of(t, archive, ADDR_MAX, inner, ADDR_MAX);
    if (!v) return;
    char aname[NAME_MAX_U8];
    u8_from_w(aname, sizeof aname, path_leaf(archive), -1);
    const ArcFormatCaps *caps = arc_caps_for_name(archive);
    const char *fmt_lbl = v->has_info && v->info.format_name[0] ? NULL : (caps ? caps->label : "Archive");
    char fmt_buf[40];
    if (!fmt_lbl) u8_from_w(fmt_buf, sizeof fmt_buf, v->info.format_name, -1);
    else snprintf(fmt_buf, sizeof fmt_buf, "%s", fmt_lbl);

    AvStats st;
    arcview_stats(v, inner, &st);
    char stats_buf[128] = "";
    if (v->state == AV_READY) {
        char us[32], ps[32];
        fmt_size(us, sizeof us, st.total_size);
        if (st.pack_size && st.total_size) {
            fmt_size(ps, sizeof ps, st.pack_size);
            double pct = 100.0 * (double)st.pack_size / (double)st.total_size;
            snprintf(stats_buf, sizeof stats_buf, "%d %s  \xC2\xB7  %s \xE2\x86\x92 %s (%.0f%%)",
                     st.files, plural(st.files, "file", "files"), us, ps, pct);
        } else {
            snprintf(stats_buf, sizeof stats_buf, "%d %s  \xC2\xB7  %s",
                     st.files, plural(st.files, "file", "files"), us);
        }
    } else if (v->state == AV_LISTING) {
        snprintf(stats_buf, sizeof stats_buf, "Reading archive" ELLIPSIS);
    } else if (v->state == AV_LOCKED) {
        snprintf(stats_buf, sizeof stats_buf, "Password required");
    }

    bool ready = v->state == AV_READY;
    bool can_chg = ui_arc_can_change(t);
    bool is_zip = arc_is_zip_ext(archive);
    int sel_n = selected_rows(t);
    bool has_cmt = v->has_info && v->info.comment && v->info.comment[0];
    if (v->state == AV_LISTING) bare_wake_in(0.05f);

    bare_row(.width = BARE_GROW, .pad = L.liquid ? (BareEdges){ 4, 10, 4, 10 } : (BareEdges){ 0 }) {
        bare_row(.id = bar_id("arc_bar"), .width = BARE_GROW, .height = L.liquid ? 48.0f : 44.0f,
                 .pad = { 0, 10, 0, 12 }, .gap = 10, .align = BARE_CENTER,
                 .color = L.liquid ? BARE_RGBA(L.accent.r, L.accent.g, L.accent.b, L.dark ? 26 : 18) : L.field,
                 .border = L.liquid ? 1.0f : 0, .border_color = L.hairline,
                 .radius = L.liquid ? 14.0f : 0) {
            bare_row(.id = bar_id("arc_bar_info_grp"), .width = BARE_GROW, .gap = 7, .align = BARE_CENTER, .clip = true) {
                ui_icon(IC_ZIP, 16, L.accent);
                bar_badge("arc_bar_fmt", 0, fmt_buf, L.accent, L.accent_soft, NULL);
                bare_text(aname, .font = app.font, .size = 13, .weight = BARE_SEMIBOLD, .color = L.text, .nowrap = true,
                          .ellipsis = true, .shadow = L.text_shadow);
                if (stats_buf[0])
                    bare_text(stats_buf, .font = app.font, .size = 12, .color = L.muted, .nowrap = true,
                              .ellipsis = true, .shadow = L.text_shadow);
                if (ready && (v->any_encrypted || v->names_hidden))
                    bar_badge("arc_bar_enc", IC_LOCK, v->names_hidden ? "Encrypted" : "Locked", L.accent, L.accent_soft, NULL);
                if (ready && v->has_info && v->info.solid)
                    bar_badge("arc_bar_solid", 0, "Solid", L.muted, BARE_RGBA(L.muted.r, L.muted.g, L.muted.b, 28), NULL);
                if (ready && v->has_info && (v->info.split || v->info.volumes > 1)) {
                    char vb[32];
                    if (v->info.volumes > 1) snprintf(vb, sizeof vb, "Split (%u)", v->info.volumes);
                    else snprintf(vb, sizeof vb, "Split");
                    bar_badge("arc_bar_split", 0, vb, L.muted, BARE_RGBA(L.muted.r, L.muted.g, L.muted.b, 28), NULL);
                }
                if (ready && !can_chg && change_refusal(v))
                    bar_badge("arc_bar_ro", 0, "Read-only", L.muted, BARE_RGBA(L.muted.r, L.muted.g, L.muted.b, 24), NULL);
                if (ready && has_cmt) {
                    bool open_cmt = false;
                    bar_badge("arc_bar_cmt", IC_DOC, "Comment", L.accent, L.accent_soft, &open_cmt);
                    if (open_cmt) { ui_arc_info_open(archive); IN.tab = 2; }
                }
                if (ready && v->unsafe > 0) {
                    char ub[48];
                    bool open_safe = false;
                    snprintf(ub, sizeof ub, "%d unsafe", v->unsafe);
                    bar_badge("arc_bar_unsafe", IC_WARN, ub, L.danger, BARE_RGBA(L.danger.r, L.danger.g, L.danger.b, 30), &open_safe);
                    if (open_safe) { ui_arc_info_open(archive); IN.tab = 3; }
                }
            }
            bare_box(.width = 1, .height = 22, .color = L.hairline);
            bare_row(.id = bar_id("arc_bar_acts"), .gap = 4, .align = BARE_CENTER) {
                if (ui_button(bar_id("arc_bar_all"), IC_DOWNLOAD, "Extract all" ELLIPSIS, ready && free_slot() >= 0, true).clicked)
                    ui_arc_extract(t, false);
                if (ui_button(bar_id("arc_bar_here"), 0, "Here", ready && free_slot() >= 0, false).clicked)
                    ui_arc_extract_here(t);
                if (sel_n > 0 && ui_button(bar_id("arc_bar_sel"), IC_OPEN, "Selected" ELLIPSIS, ready && free_slot() >= 0, false).clicked)
                    ui_arc_extract(t, true);
                if (ui_icon_button(bar_id("arc_bar_test"), IC_CHECK, ready && free_slot() >= 0, "Test integrity").clicked)
                    ui_arc_test(t);
                if (ui_icon_button(bar_id("arc_bar_add"), IC_ADD, can_chg, "Add files to archive").clicked)
                    ui_arc_add_files(t);
                if (ui_icon_button(bar_id("arc_bar_mkdir"), IC_FOLDER, can_chg, "New folder in archive").clicked)
                    ui_arc_mkdir(t);
                if (is_zip &&
                    ui_icon_button(bar_id("arc_bar_cmt_btn"), IC_DOC, ready, "Add or edit ZIP comment").clicked)
                    ui_arc_comment_open(archive);
                if (ui_icon_button(bar_id("arc_bar_conv"), IC_ZIP, ready, "Convert archive").clicked)
                    ui_arc_convert_open(archive);
                if (ui_icon_button(bar_id("arc_bar_info"), IC_INFO, ready, "Archive info").clicked)
                    ui_arc_info_open(archive);
            }
        }
    }
    if (!L.liquid) bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline);
}

/* ---- one-click & batch extraction actions ------------------------------------------------------------------ */

void ui_arc_extract_here(Tab *t) {
    wchar_t archive[ADDR_MAX], inner[ADDR_MAX], parent[ADDR_MAX];
    if (!view_of(t, archive, ADDR_MAX, inner, ADDR_MAX) || !path_parent(archive, parent, ADDR_MAX)) return;
    extract_to(t, false, parent);
}

void ui_arc_extract_to_stem(Tab *t) {
    wchar_t archive[ADDR_MAX], inner[ADDR_MAX], parent[ADDR_MAX], stem[NAME_MAX_U8], dest[ADDR_MAX];
    if (!view_of(t, archive, ADDR_MAX, inner, ADDR_MAX) || !path_parent(archive, parent, ADDR_MAX)) return;
    arc_stem_of(path_leaf(archive), stem, countof(stem));
    if (!stem[0]) wcscpy(stem, L"Extracted");
    if (!path_join(dest, ADDR_MAX, parent, stem)) return;
    extract_to(t, false, dest);
}

void ui_arc_extract_smart(Tab *t) {
    wchar_t archive[ADDR_MAX], inner[ADDR_MAX];
    ArcView *v = view_of(t, archive, ADDR_MAX, inner, ADDR_MAX);
    if (!v || v->state != AV_READY) return;
    if (arcview_smart_needs_dir(v)) ui_arc_extract_to_stem(t);
    else ui_arc_extract_here(t);
}

void ui_arc_extract_sel_here(Tab *t) {
    wchar_t archive[ADDR_MAX], inner[ADDR_MAX], parent[ADDR_MAX];
    if (!view_of(t, archive, ADDR_MAX, inner, ADDR_MAX) || !path_parent(archive, parent, ADDR_MAX)) return;
    extract_to(t, true, parent);
}

void ui_arc_extract_paths_here(const wchar_t *const *paths, int n) {
    int started = 0;
    for (int i = 0; i < n; i++) {
        if (free_slot() < 0) { app_toast("Started %d extractions. The queue is full.", started); break; }
        wchar_t parent[ADDR_MAX];
        if (!paths[i] || !path_parent(paths[i], parent, ADDR_MAX)) continue;
        extract_start_path(paths[i], parent, ARC_RULE_ASK, ARC_PATH_RELATIVE, NULL, NULL, NULL, false, false, false);
        started++;
    }
}

void ui_arc_extract_paths_to(const wchar_t *const *paths, int n) {
    int started = 0;
    for (int i = 0; i < n; i++) {
        if (free_slot() < 0) { app_toast("Started %d extractions. The queue is full.", started); break; }
        wchar_t parent[ADDR_MAX], stem[NAME_MAX_U8], dest[ADDR_MAX];
        if (!paths[i] || !path_parent(paths[i], parent, ADDR_MAX)) continue;
        arc_stem_of(path_leaf(paths[i]), stem, countof(stem));
        if (!stem[0]) wcscpy(stem, L"Extracted");
        if (!path_join(dest, ADDR_MAX, parent, stem)) continue;
        extract_start_path(paths[i], dest, ARC_RULE_ASK, ARC_PATH_RELATIVE, NULL, NULL, NULL, false, false, false);
        started++;
    }
}

void ui_arc_extract_paths_dialog(const wchar_t *const *paths, int n) {
    if (!paths || n <= 0) return;
    extract_close();
    memset(&E, 0, sizeof E);
    E.paths = calloc((size_t)n, sizeof *E.paths);
    if (!E.paths) return;
    for (int i = 0; i < n; i++)
        if (paths[i] && (E.paths[E.path_count] = w_dup(paths[i]))) E.path_count++;
    if (!E.path_count) { extract_close(); return; }
    E.open = E.focus = E.from_paths = true;
    E.dest_mode = 1;   /* default: into "<stem>\" subfolder */
    wchar_t parent[ADDR_MAX];
    if (path_parent(E.paths[0], parent, ADDR_MAX)) u8_from_w(E.dest, sizeof E.dest, parent, -1);
}

void ui_arc_test_paths(const wchar_t *const *paths, int n) {
    int started = 0;
    for (int i = 0; i < n; i++) {
        if (free_slot() < 0) { app_toast("Started %d tests. The queue is full.", started); break; }
        if (!paths[i]) continue;
        AJob *j = new_job(J_TEST, paths[i]);
        if (!j) break;
        ArcRequest r;
        memset(&r, 0, sizeof r);
        r.op = ARC_OP_TEST;
        r.archive = paths[i];
        start_job(j, &r);
        started++;
    }
}

/* ---- Archive Info / Properties sheet ----------------------------------------------------------------------- */

void ui_arc_info_open(const wchar_t *archive) {
    if (!archive || !archive[0]) return;
    memset(&IN, 0, sizeof IN);
    IN.open = true;
    IN.tab = 0;
    wcsncpy(IN.archive, archive, ADDR_MAX - 1);
    arcview_find(archive, true);   /* ensure list + info load */
}

void ui_arc_info_tab(Tab *t) {
    wchar_t archive[ADDR_MAX], inner[ADDR_MAX];
    if (view_of(t, archive, ADDR_MAX, inner, ADDR_MAX)) ui_arc_info_open(archive);
}

static const char *unsafe_reason_text(int check) {
    switch ((ArcPath)check) {
    case ARC_PATH_TRAVERSAL: return "Path leaves the folder";
    case ARC_PATH_ABSOLUTE:  return "Absolute or drive path";
    case ARC_PATH_BAD_NAME:  return "Reserved or invalid " W_OS " name";
    case ARC_PATH_TOO_LONG:  return "Path too long";
    case ARC_PATH_EMPTY:     return "Empty path";
    default:                 return "Unsafe entry path";
    }
}

static void info_sheet(void) {
    if (escape) { IN.open = false; return; }
    ArcView *v = arcview_find(IN.archive, false);
    const ArcFormatCaps *caps = arc_caps_for_name(IN.archive);
    char aname[NAME_MAX_U8], apath[ADDR_MAX * 3];
    u8_from_w(aname, sizeof aname, path_leaf(IN.archive), -1);
    u8_from_w(apath, sizeof apath, IN.archive, -1);
    bool is_zip = arc_is_zip_ext(IN.archive);

    if (v && v->state == AV_READY && !IN.comment_loaded) {
        IN.comment_loaded = true;
        if (v->has_info && v->info.comment) u8_from_w(IN.comment_edit, sizeof IN.comment_edit, v->info.comment, -1);
        else IN.comment_edit[0] = 0;
    }

    SHEET("arc_info", "Archive info", 620) {
        title_row(IC_INFO, aname, L.accent);
        static const char *const tabs[] = { "Overview", "Details", "Comment", "Safety" };
        bare_row(.gap = 6) {
            for (int ti = 0; ti < 4; ti++) {
                bool on = IN.tab == ti;
                char lbl[40];
                if (ti == 3 && v && v->unsafe > 0) snprintf(lbl, sizeof lbl, "Safety (%d)", v->unsafe);
                else snprintf(lbl, sizeof lbl, "%s", tabs[ti]);
                if (ui_button(BARE_IDI("arc_in_t", (uint32_t)ti), 0, lbl, true, on).clicked) IN.tab = ti;
            }
        }
        bare_column(.width = BARE_GROW, .padding = 12, .gap = 7, .max_height = 340, .scroll = BARE_SCROLL_Y,
                    .radius = L.liquid ? 12.0f : 4.0f, .color = L.field, .border = 1, .border_color = L.hairline) {
            if (!v || v->state == AV_LISTING) {
                note("Reading archive details" ELLIPSIS, L.muted);
            } else if (v->state != AV_READY) {
                note("Unlock or reopen the archive to see its details.", L.danger);
            } else if (IN.tab == 0) {
                AvStats st;
                arcview_stats(v, L"", &st);
                char fmt_b[64] = "", fsz[32], psz[32], usz[32], hsz[32], ratio[48], counts[64];
                if (v->has_info && v->info.format_name[0]) u8_from_w(fmt_b, sizeof fmt_b, v->info.format_name, -1);
                else snprintf(fmt_b, sizeof fmt_b, "%s", caps ? caps->label : "Unknown");
                fmt_size(fsz, sizeof fsz, v->size);
                fmt_size(usz, sizeof usz, st.total_size);
                fmt_size(psz, sizeof psz, st.pack_size ? st.pack_size : v->size);
                fmt_size(hsz, sizeof hsz, v->has_info ? v->info.headers_size : 0);
                double pct = st.total_size ? 100.0 * (double)(st.pack_size ? st.pack_size : v->size) / (double)st.total_size : 0.0;
                snprintf(ratio, sizeof ratio, "%.1f%%", pct);
                snprintf(counts, sizeof counts, "%d %s, %d %s (%d encrypted)", st.files, plural(st.files, "file", "files"), st.dirs,
                         plural(st.dirs, "folder", "folders"), st.encrypted);
                info_row("Format", fmt_b);
                info_row("File size", fsz);
                info_row("Unpacked size", usz);
                info_row("Packed size", psz);
                info_row("Ratio", ratio);
                if (v->has_info && v->info.headers_size) info_row("Header size", hsz);
                info_row("Contents", counts);
                if (v->has_info && v->info.method[0]) {
                    char mb[128];
                    u8_from_w(mb, sizeof mb, v->info.method, -1);
                    info_row("Method", mb);
                }
                info_row("Solid", v->has_info && v->info.solid ? "Yes" : "No");
                info_row("Encrypted headers", v->names_hidden || (v->has_info && v->info.encrypted_headers) ? "Yes" : "No");
                info_row("Multi-volume", v->has_info && (v->info.split || v->info.volumes > 1) ? "Yes" : "No");
                if (st.total_size > 0) {
                    float f = (float)(pct / 100.0);
                    if (f > 1.0f) f = 1.0f;
                    bare_box(.height = 4);
                    bare_row(.width = BARE_GROW, .height = 6, .radius = 3, .color = L.hairline) {
                        bare_box(.width = 500.0f * f, .height = 6, .radius = 3, .color = L.accent);
                    }
                }
            } else if (IN.tab == 1) {
                info_row("Path", apath);
                if (caps) {
                    info_row("Can create", caps->can_write ? "Yes" : "No (read-only)");
                    info_row("Can edit in place", caps->can_edit ? "Yes" : "No");
                    info_row("Encryption", caps->can_encrypt ? "Yes" : "No");
                    info_row("Encrypt names", caps->can_encrypt_headers ? "Yes (7z)" : "No");
                    info_row("Solid mode", caps->can_solid ? "Yes" : "No");
                    info_row("Split volumes", caps->can_split ? "Yes" : "No");
                    info_row("ZIP comment", caps->can_comment ? "Yes" : "No");
                    info_row("ZIP repair", caps->can_repair ? "Yes" : "No");
                }
                if (v->has_info && v->info.error_flags) {
                    char eb[32];
                    snprintf(eb, sizeof eb, "0x%08X", v->info.error_flags);
                    info_row("Error flags", eb);
                }
                if (v->has_info && v->info.warning_flags) {
                    char wb[32];
                    snprintf(wb, sizeof wb, "0x%08X", v->info.warning_flags);
                    info_row("Warning flags", wb);
                }
            } else if (IN.tab == 2) {
                if (is_zip) {
                    note("ZIP archive comment", L.muted);
                    BareBox fb = field_box(false);
                    bare_input(IN.comment_edit, sizeof IN.comment_edit, .id = BARE_ID("arc_in_cmt"), .style = &fb,
                               .width = BARE_GROW, .caret = L.accent, .label = "Archive comment");
                    if (ui_button(BARE_ID("arc_in_cmt_save"), IC_CHECK, "Save comment", free_slot() >= 0, true).clicked) {
                        AJob *j = new_job(J_COMMENT, IN.archive);
                        if (j) {
                            wchar_t cw[4096];
                            w_from_u8(cw, countof(cw), IN.comment_edit, -1);
                            ArcRequest r;
                            memset(&r, 0, sizeof r);
                            r.op = ARC_OP_SET_COMMENT;
                            r.archive = IN.archive;
                            r.comment = cw;
                            start_job(j, &r);
                            IN.open = false;
                        }
                    }
                } else {
                    note(IN.comment_edit[0] ? IN.comment_edit : "This archive has no comment.", L.text);
                }
            } else {
                if (v->unsafe == 0) {
                    note("No unsafe entries were found in this archive.", L.good);
                } else {
                    char hdr[96];
                    snprintf(hdr, sizeof hdr, "%d %s hidden for safety:", v->unsafe, plural(v->unsafe, "entry", "entries"));
                    bare_text(hdr, .font = app.font, .size = 12.5f, .weight = BARE_SEMIBOLD, .color = L.danger);
                    for (int i = 0; i < v->unsafe && i < v->unsafe_cap; i++) {
                        char raw[NAME_MAX_U8], line[NAME_MAX_U8 + 80];
                        u8_from_w(raw, sizeof raw, v->unsafe_list[i].path ? v->unsafe_list[i].path : L"", -1);
                        snprintf(line, sizeof line, "%s  \xC2\xB7  %s", raw, unsafe_reason_text(v->unsafe_list[i].check));
                        note(line, L.text);
                    }
                }
            }
        }
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
            if (ui_button(BARE_ID("arc_in_hash"), IC_CHECK, "Hashes", true, false).clicked) {
                const wchar_t *one[1] = { IN.archive };
                IN.open = false;
                ui_cmd_on(UC_HASH, active_tab(), one, 1);
            }
            if (ui_button(BARE_ID("arc_in_conv"), IC_ZIP, "Convert" ELLIPSIS, true, false).clicked) {
                wchar_t tmp[ADDR_MAX];
                wcsncpy(tmp, IN.archive, ADDR_MAX - 1);
                tmp[ADDR_MAX - 1] = 0;
                IN.open = false;
                ui_arc_convert_open(tmp);
            }
            if (ui_button(BARE_ID("arc_in_close"), 0, "Close", true, true).clicked) IN.open = false;
        }
    }
}

/* ---- Direct ZIP Comment sheet ------------------------------------------------------------------------------ */

void ui_arc_comment_open(const wchar_t *archive) {
    if (!archive || !arc_is_zip_ext(archive)) { app_toast("You can only add comments to ZIP archives."); return; }
    memset(&CM, 0, sizeof CM);
    CM.open = CM.focus = true;
    wcsncpy(CM.archive, archive, ADDR_MAX - 1);
    wchar_t *existing = NULL;
    if (arc_zip_read_comment(archive, &existing, NULL) && existing) {
        u8_from_w(CM.text, sizeof CM.text, existing, -1);
        free(existing);
    }
}

static void comment_sheet(void) {
    if (escape) { CM.open = false; return; }
    char name[NAME_MAX_U8], line[NAME_MAX_U8 + 64];
    u8_from_w(name, sizeof name, path_leaf(CM.archive), -1);
    snprintf(line, sizeof line, "Add or edit the ZIP comment stored in \"%s\".", name);
    SHEET("arc_cmt", "Archive comment", 520) {
        title_row(IC_DOC, "Archive comment", L.accent);
        body(line, L.muted);
        if (CM.focus) { CM.focus = false; bare_focus(BARE_ID("arc_cmt_field")); }
        BareBox fb = field_box(CM.error[0] != 0);
        BareState f = bare_input(CM.text, sizeof CM.text, .id = BARE_ID("arc_cmt_field"), .style = &fb,
                                 .width = BARE_GROW, .caret = L.accent, .label = "Comment");
        note("Clear the box to remove the comment.", L.muted);
        if (CM.error[0]) note(CM.error, L.danger);
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
            if (ui_button(BARE_ID("arc_cmt_cancel"), 0, "Cancel", true, false).clicked) CM.open = false;
            if (ui_button(BARE_ID("arc_cmt_ok"), IC_CHECK, "Save comment", free_slot() >= 0, true).clicked || f.submitted) {
                AJob *j = new_job(J_COMMENT, CM.archive);
                if (j) {
                    wchar_t cw[4096];
                    w_from_u8(cw, countof(cw), CM.text, -1);
                    ArcRequest r;
                    memset(&r, 0, sizeof r);
                    r.op = ARC_OP_SET_COMMENT;
                    r.archive = CM.archive;
                    r.comment = cw;
                    start_job(j, &r);
                    CM.open = false;
                }
            }
        }
    }
}

/* Whether the output path is taken. The first call writes the question into error and keeps the text of the field in
 * replace_for, so that the next click replaces the file. A folder is never replaced. */
static bool output_taken(const wchar_t *path, const char *field, char *replace_for, int rcap, char *error, int ecap) {
    wchar_t api[32768];
    path_for_api(api, countof(api), path);
    uint32_t a = plat_attrs(api);
    if (a == PLAT_ATTR_INVALID) return false;
    if (a & PLAT_ATTR_DIRECTORY) {
        replace_for[0] = 0;
        snprintf(error, (size_t)ecap, "A folder with this name is there. Choose another name.");
        return true;
    }
    if (replace_for[0] && !strcmp(replace_for, field)) return false;   /* the answer is Replace */
    snprintf(replace_for, (size_t)rcap, "%s", field);
    snprintf(error, (size_t)ecap, "A file with this name is there. Click Replace to replace it.");
    return true;
}

/* After an edit of the field, the question about the old name goes. */
static void output_edited(const char *field, char *replace_for, char *error) {
    if (replace_for[0] && strcmp(replace_for, field)) replace_for[0] = error[0] = 0;
}

/* ---- Repair ZIP sheet -------------------------------------------------------------------------------------- */

void ui_arc_repair_open(const wchar_t *archive) {
    if (!archive || !arc_is_zip_ext(archive)) { app_toast("Only ZIP archives can be repaired."); return; }
    memset(&RP, 0, sizeof RP);
    RP.open = RP.focus = true;
    wcsncpy(RP.archive, archive, ADDR_MAX - 1);
    wchar_t parent[ADDR_MAX], stem[NAME_MAX_U8], out_name[NAME_MAX_U8], out_path[ADDR_MAX];
    if (path_parent(archive, parent, ADDR_MAX)) {
        arc_stem_of(path_leaf(archive), stem, countof(stem));
        _snwprintf(out_name, countof(out_name), L"%ls-repaired.zip", stem[0] ? stem : L"archive");
        out_name[countof(out_name) - 1] = 0;
        if (path_join(out_path, ADDR_MAX, parent, out_name)) u8_from_w(RP.dest, sizeof RP.dest, out_path, -1);
    }
}

static void repair_sheet(void) {
    if (escape) { RP.open = false; return; }
    char name[NAME_MAX_U8], line[NAME_MAX_U8 + 120];
    u8_from_w(name, sizeof name, path_leaf(RP.archive), -1);
    snprintf(line, sizeof line, "Rebuild the file list of \"%s\" in a new file. The original is never changed.", name);
    SHEET("arc_rp", "Repair ZIP archive", 540) {
        title_row(IC_WARN, "Repair ZIP archive", L.accent);
        body(line, L.muted);
        note("Output file", L.muted);
        if (RP.focus) { RP.focus = false; bare_focus(BARE_ID("arc_rp_dest")); }
        BareBox fb = field_box(RP.error[0] != 0);
        BareState f = bare_input(RP.dest, sizeof RP.dest, .id = BARE_ID("arc_rp_dest"), .style = &fb,
                                 .width = BARE_GROW, .caret = L.accent, .label = "Output file");
        output_edited(RP.dest, RP.replace_for, RP.error);
        if (RP.error[0]) note(RP.error, L.danger);
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
            if (ui_button(BARE_ID("arc_rp_cancel"), 0, "Cancel", true, false).clicked) RP.open = false;
            bool replace = RP.replace_for[0] && !strcmp(RP.replace_for, RP.dest);
            if (ui_button(BARE_ID("arc_rp_ok"), IC_CHECK, replace ? "Replace" : "Repair", RP.dest[0] != 0 && free_slot() >= 0, true).clicked ||
                (f.submitted && RP.dest[0])) {
                wchar_t raw[ADDR_MAX], dest_w[ADDR_MAX];
                w_from_u8(raw, ADDR_MAX, RP.dest, -1);
                if (!plat_is_abs(raw) || !path_normalize(dest_w, ADDR_MAX, raw)) {
                    snprintf(RP.error, sizeof RP.error, "Enter the full path of the output file.");
                } else if (!plat_path_cmp(dest_w, RP.archive)) {
                    snprintf(RP.error, sizeof RP.error,
                             "Choose a different name. The new file can't replace the original archive.");
                } else if (!output_taken(dest_w, RP.dest, RP.replace_for, sizeof RP.replace_for, RP.error, sizeof RP.error)) {
                    AJob *j = new_job(J_REPAIR, RP.archive);
                    if (j) {
                        wcsncpy(j->dest, dest_w, ADDR_MAX - 1);
                        u8_from_w(j->dest_u8, sizeof j->dest_u8, dest_w, -1);
                        ArcRequest r;
                        memset(&r, 0, sizeof r);
                        r.op = ARC_OP_REPAIR_ZIP;
                        r.archive = RP.archive;
                        r.dest = dest_w;
                        start_job(j, &r);
                        RP.open = false;
                    }
                }
            }
        }
    }
}

/* ---- Convert Archive sheet --------------------------------------------------------------------------------- */

/* The output next to the source, with the extension of the target format. It is never the source itself. */
static void convert_default_dest(void) {
    wchar_t parent[ADDR_MAX], stem[NAME_MAX_U8], out_name[NAME_MAX_U8], out_path[ADDR_MAX];
    if (!path_parent(CV.archive, parent, ADDR_MAX)) return;
    arc_stem_of(path_leaf(CV.archive), stem, countof(stem));
    for (int i = 1; i < 100; i++) {
        if (i == 1) _snwprintf(out_name, countof(out_name), L"%ls%ls", stem[0] ? stem : L"converted", ext_of_kind(CV.kind));
        else _snwprintf(out_name, countof(out_name), L"%ls (%d)%ls", stem[0] ? stem : L"converted", i, ext_of_kind(CV.kind));
        out_name[countof(out_name) - 1] = 0;
        if (!path_join(out_path, ADDR_MAX, parent, out_name)) return;
        if (i == 1 ? plat_path_cmp(out_path, CV.archive) != 0 : plat_attrs(out_path) == PLAT_ATTR_INVALID) break;
    }
    u8_from_w(CV.dest, sizeof CV.dest, out_path, -1);
}

void ui_arc_convert_open(const wchar_t *archive) {
    if (!archive || !archive[0]) return;
    convert_close();
    memset(&CV, 0, sizeof CV);
    CV.open = CV.focus = true;
    wcsncpy(CV.archive, archive, ADDR_MAX - 1);
    CV.kind = arc_is_zip_ext(archive) ? ARC_KIND_7Z : ARC_KIND_ZIP;
    CV.preset = 3;
    CV.solid = CV.kind == ARC_KIND_7Z;
    convert_default_dest();
}

static void convert_sheet(void) {
    if (escape) { convert_close(); return; }
    char name[NAME_MAX_U8], line[NAME_MAX_U8 + 100];
    u8_from_w(name, sizeof name, path_leaf(CV.archive), -1);
    snprintf(line, sizeof line, "Convert \"%s\" to another format.", name);
    bool can_enc = CV.kind == ARC_KIND_ZIP || CV.kind == ARC_KIND_7Z;
    SHEET("arc_cv", "Convert archive", 600) {
        title_row(IC_ZIP, "Convert archive", L.accent);
        body(line, L.muted);
        static const char *const formats[] = { "ZIP", "7z", "tar.gz", "tar.bz2", "tar.xz", "tar" };
        static const ArcKind fkinds[] = { ARC_KIND_ZIP, ARC_KIND_7Z, ARC_KIND_TGZ, ARC_KIND_TBZ2, ARC_KIND_TXZ, ARC_KIND_TAR };
        int cur_f = 0;
        for (int i = 0; i < (int)countof(fkinds); i++) if (fkinds[i] == CV.kind) cur_f = i;
        int f = chips("arc_cv_fmt", "Target format", formats, (int)countof(formats), cur_f, NULL);
        if (f >= 0 && fkinds[f] != CV.kind) {
            CV.kind = fkinds[f];
            CV.solid = CV.kind == ARC_KIND_7Z;
            convert_default_dest();
        }
        static const char *const presets[] = { "Store", "Fastest", "Fast", "Normal", "Max", "Ultra" };
        int p = chips("arc_cv_pre", "Level", presets, 6, CV.preset, NULL);
        if (p >= 0) CV.preset = p;
        if (CV.kind == ARC_KIND_7Z) {
            static const char *const on_off[] = { "On", "Off" };
            int s = chips("arc_cv_sol", "Solid mode", on_off, 2, CV.solid ? 0 : 1, NULL);
            if (s >= 0) CV.solid = s == 0;
        }
        note("Output archive", L.muted);
        BareBox fb = field_box(CV.error[0] != 0);
        bare_input(CV.dest, sizeof CV.dest, .id = BARE_ID("arc_cv_dest"), .style = &fb,
                   .width = BARE_GROW, .caret = L.accent, .label = "Output archive");
        output_edited(CV.dest, CV.replace_for, CV.error);
        if (can_enc) {
            toggle_row("arc_cv_enc", "Encrypt output (AES-256)", &CV.encrypt);
            if (CV.encrypt) {
                bare_input(CV.pw, sizeof CV.pw, .id = BARE_ID("arc_cv_pw"), .style = &fb, .width = BARE_GROW,
                           .caret = L.accent, .password = true, .label = "Password");
            }
        }
        toggle_row("arc_cv_del", "Recycle original archive on success", &CV.delete_after);
        if (CV.error[0]) note(CV.error, L.danger);
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
            if (ui_button(BARE_ID("arc_cv_cancel"), 0, "Cancel", true, false).clicked) convert_close();
            bool replace = CV.replace_for[0] && !strcmp(CV.replace_for, CV.dest);
            if (ui_button(BARE_ID("arc_cv_ok"), IC_ZIP, replace ? "Replace" : "Convert",
                          CV.dest[0] != 0 && free_slot() >= 0, true).clicked) {
                wchar_t raw[ADDR_MAX], dest_w[ADDR_MAX], pw_w[256] = L"";
                w_from_u8(raw, ADDR_MAX, CV.dest, -1);
                if (CV.encrypt && can_enc && !CV.pw[0]) {
                    snprintf(CV.error, sizeof CV.error, "Enter a password or turn off encryption.");
                } else if (!plat_is_abs(raw) || !path_normalize(dest_w, ADDR_MAX, raw)) {
                    snprintf(CV.error, sizeof CV.error, "Enter the full path of the output archive.");
                } else if (!plat_path_cmp(dest_w, CV.archive)) {
                    snprintf(CV.error, sizeof CV.error, "The output is the source archive. Choose another name.");
                } else if (!output_taken(dest_w, CV.dest, CV.replace_for, sizeof CV.replace_for, CV.error, sizeof CV.error)) {
                    static const int levels[6] = { 0, 1, 3, 5, 7, 9 };
                    AJob *j = new_job(J_CONVERT, CV.archive);
                    if (j) {
                        wcsncpy(j->dest, dest_w, ADDR_MAX - 1);
                        u8_from_w(j->dest_u8, sizeof j->dest_u8, dest_w, -1);
                        /* j->trying stays empty: it is for the password of the source */
                        if (CV.encrypt && can_enc) w_from_u8(pw_w, countof(pw_w), CV.pw, -1);
                        if (CV.delete_after) { const wchar_t *one[1] = { CV.archive }; copy_recycle_list(j, one, 1); }
                        ArcRequest r;
                        memset(&r, 0, sizeof r);
                        r.op = ARC_OP_CONVERT;
                        r.archive = CV.archive;
                        r.dest = dest_w;
                        r.kind = CV.kind;
                        r.level = levels[CV.preset];
                        r.solid = CV.kind == ARC_KIND_7Z && CV.solid;
                        r.password = CV.encrypt && can_enc;
                        r.rule = replace ? ARC_RULE_REPLACE : ARC_RULE_ASK;
                        r.new_password = pw_w[0] ? pw_w : NULL;
                        r.journal_dir = journal_dir[0] ? journal_dir : NULL;
                        r.job_id = next_job_id++;
                        start_job(j, &r);
                        plat_secure_zero(pw_w, sizeof pw_w);
                        convert_close();
                    }
                }
            }
        }
    }
}

/* ---- New Folder in Archive sheet --------------------------------------------------------------------------- */

void ui_arc_mkdir(Tab *t) {
    if (!ui_arc_can_change(t)) return;
    memset(&MK, 0, sizeof MK);
    MK.open = MK.focus = true;
    wcsncpy(MK.path, t->path, ADDR_MAX - 1);
    snprintf(MK.name, sizeof MK.name, "New folder");
}

static void mkdir_sheet(void) {
    wchar_t archive[ADDR_MAX], inner[ADDR_MAX];
    if (escape || !arcview_split(MK.path, archive, ADDR_MAX, inner, ADDR_MAX)) { MK.open = false; return; }
    SHEET("arc_mk", "New folder in archive", 460) {
        title_row(IC_FOLDER, "New folder in archive", L.accent);
        if (MK.focus) { MK.focus = false; bare_focus(BARE_ID("arc_mk_field")); bare_edit(BARE_ID("arc_mk_field"), BARE_EDIT_SELECT_ALL); }
        BareBox fb = field_box(MK.error[0] != 0);
        BareState f = bare_input(MK.name, sizeof MK.name, .id = BARE_ID("arc_mk_field"), .style = &fb,
                                 .width = BARE_GROW, .caret = L.accent, .label = "Folder name");
        if (MK.error[0]) note(MK.error, L.danger);
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
            if (ui_button(BARE_ID("arc_mk_cancel"), 0, "Cancel", true, false).clicked) MK.open = false;
            if (ui_button(BARE_ID("arc_mk_ok"), IC_ADD, "Create", MK.name[0] != 0, true).clicked || (f.submitted && MK.name[0])) {
                wchar_t wn[NAME_MAX_U8], full[ADDR_MAX];
                w_from_u8(wn, countof(wn), MK.name, -1);
                char buf[240];
                const char *prob = name_problem(ops_check_name(wn), MK.name, buf, sizeof buf);
                if (prob) snprintf(MK.error, sizeof MK.error, "%s", prob);
                else if (!inner_join(full, ADDR_MAX, inner, wn)) snprintf(MK.error, sizeof MK.error, "That path is too long.");
                else {
                    ArcView *v = arcview_find(archive, false);
                    if (v && v->state == AV_READY) {
                        ArcUpdateOp op = { ARC_EDIT_MKDIR, full, NULL, NULL };
                        start_update(v, &op, 1, MK.path, MK.name);
                    }
                    MK.open = false;
                }
            }
        }
    }
}

/* ---- Split File & Combine Files sheets --------------------------------------------------------------------- */

static const uint64_t split_presets[] = { 10000000, 25000000, 50000000, 100000000, 700000000ull, 1000000000ull, 4000000000ull };

void ui_arc_split_open(const wchar_t *path) {
    if (!path || !path[0]) return;
    memset(&SP, 0, sizeof SP);
    SP.open = SP.focus = true;
    wcsncpy(SP.src, path, ADDR_MAX - 1);
    SP.preset = 3;   /* 100 MB */
    wchar_t parent[ADDR_MAX];
    if (path_parent(path, parent, ADDR_MAX)) u8_from_w(SP.out_dir, sizeof SP.out_dir, parent, -1);
}

static void split_sheet(void) {
    if (escape) { SP.open = false; return; }
    char name[NAME_MAX_U8], line[NAME_MAX_U8 + 80];
    u8_from_w(name, sizeof name, path_leaf(SP.src), -1);
    snprintf(line, sizeof line, "Split \"%s\" into parts named .001, .002 and so on.", name);
    SHEET("arc_sp", "Split file", 560) {
        title_row(IC_ZIP, "Split file", L.accent);
        body(line, L.muted);
        static const char *const sizes[] = { "10 MB", "25 MB", "50 MB", "100 MB", "700 MB", "1 GB", "4 GB", "Other" ELLIPSIS };
        int p = chips("arc_sp_sz", "Part size", sizes, 8, SP.preset, NULL);
        if (p >= 0) SP.preset = p;
        if (SP.preset == 7) {
            BareBox fb = field_box(SP.error[0] != 0);
            bare_input(SP.size_text, sizeof SP.size_text, .id = BARE_ID("arc_sp_cust"), .style = &fb,
                       .width = 180, .caret = L.accent, .label = "Custom size");
        }
        note("Destination folder", L.muted);
        BareBox fb = field_box(false);
        bare_input(SP.out_dir, sizeof SP.out_dir, .id = BARE_ID("arc_sp_dir"), .style = &fb,
                   .width = BARE_GROW, .caret = L.accent, .label = "Destination folder");
        char now[sizeof SP.out_dir + sizeof SP.size_text + 16];
        snprintf(now, sizeof now, "%d|%s|%s", SP.preset, SP.size_text, SP.out_dir);
        output_edited(now, SP.replace_for, SP.error);
        if (SP.error[0]) note(SP.error, L.danger);
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
            if (ui_button(BARE_ID("arc_sp_cancel"), 0, "Cancel", true, false).clicked) SP.open = false;
            bool replace = SP.replace_for[0] != 0;
            if (ui_button(BARE_ID("arc_sp_ok"), IC_ZIP, replace ? "Replace" : "Split", free_slot() >= 0, true).clicked) {
                uint64_t sz = SP.preset == 7 ? parse_size(SP.size_text) : split_presets[SP.preset];
                if (sz < 65536) snprintf(SP.error, sizeof SP.error, "Enter a part size of 64 KB or more (for example 20 MB).");
                else {
                    wchar_t raw[ADDR_MAX], dir[ADDR_MAX], prefix[ADDR_MAX], api[32768];
                    PlatStat st;
                    w_from_u8(raw, ADDR_MAX, SP.out_dir, -1);
                    path_for_api(api, countof(api), SP.src);
                    uint64_t total = plat_stat(api, &st) ? st.size : 0;
                    if (!plat_is_abs(raw) || !path_normalize(dir, ADDR_MAX, raw)) {
                        snprintf(SP.error, sizeof SP.error, "Enter the full path of the destination folder.");
                    } else if (!path_join(prefix, ADDR_MAX, dir, path_leaf(SP.src))) {
                        snprintf(SP.error, sizeof SP.error, "That path is too long.");
                    } else if (total / sz >= 9999) {
                        snprintf(SP.error, sizeof SP.error, "This size gives too many parts. Enter a larger size.");
                    } else if (path_for_api(api, countof(api), prefix), !replace && arc_split_taken(api, total, sz)) {
                        snprintf(SP.replace_for, sizeof SP.replace_for, "%s", now);
                        snprintf(SP.error, sizeof SP.error, "Parts with this name are there. Click Replace to replace them.");
                    } else {
                        AJob *j = new_job(J_SPLIT, SP.src);
                        if (j) {
                            wcsncpy(j->dest, dir, ADDR_MAX - 1);
                            u8_from_w(j->dest_u8, sizeof j->dest_u8, dir, -1);
                            ArcRequest r;
                            memset(&r, 0, sizeof r);
                            r.op = ARC_OP_SPLIT;
                            r.archive = SP.src;
                            r.dest = prefix;
                            r.volume_size = sz;
                            r.rule = replace ? ARC_RULE_REPLACE : ARC_RULE_ASK;
                            start_job(j, &r);
                            SP.open = false;
                        }
                    }
                }
            }
        }
    }
}

void ui_arc_combine_open(const wchar_t *first_part) {
    if (!first_part || !arc_is_split_first(first_part)) { app_toast("Select the .001 file to combine."); return; }
    memset(&CB, 0, sizeof CB);
    CB.open = CB.focus = true;
    wcsncpy(CB.first, first_part, ADDR_MAX - 1);
    size_t len = wcslen(first_part);
    wchar_t out[ADDR_MAX];
    wcsncpy(out, first_part, len > 4 ? len - 4 : len);
    out[len > 4 ? len - 4 : len] = 0;
    u8_from_w(CB.out_path, sizeof CB.out_path, out, -1);
}

static void combine_sheet(void) {
    if (escape) { CB.open = false; return; }
    char name[NAME_MAX_U8], line[NAME_MAX_U8 + 80];
    u8_from_w(name, sizeof name, path_leaf(CB.first), -1);
    snprintf(line, sizeof line, "Combine \"%s\" and the parts after it into one file.", name);
    SHEET("arc_cb", "Combine split files", 540) {
        title_row(IC_ZIP, "Combine split files", L.accent);
        body(line, L.muted);
        note("Output file", L.muted);
        BareBox fb = field_box(CB.error[0] != 0);
        bare_input(CB.out_path, sizeof CB.out_path, .id = BARE_ID("arc_cb_out"), .style = &fb,
                   .width = BARE_GROW, .caret = L.accent, .label = "Output file");
        output_edited(CB.out_path, CB.replace_for, CB.error);
        if (CB.error[0]) note(CB.error, L.danger);
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
            if (ui_button(BARE_ID("arc_cb_cancel"), 0, "Cancel", true, false).clicked) CB.open = false;
            bool replace = CB.replace_for[0] && !strcmp(CB.replace_for, CB.out_path);
            if (ui_button(BARE_ID("arc_cb_ok"), IC_CHECK, replace ? "Replace" : "Combine",
                          CB.out_path[0] != 0 && free_slot() >= 0, true).clicked) {
                wchar_t raw[ADDR_MAX], out_w[ADDR_MAX];
                w_from_u8(raw, ADDR_MAX, CB.out_path, -1);
                bool ask = !plat_is_abs(raw) || !path_normalize(out_w, ADDR_MAX, raw);
                if (ask) snprintf(CB.error, sizeof CB.error, "Enter the full path of the output file.");
                else ask = output_taken(out_w, CB.out_path, CB.replace_for, sizeof CB.replace_for, CB.error, sizeof CB.error);
                AJob *j = ask ? NULL : new_job(J_COMBINE, CB.first);
                if (j) {
                    wcsncpy(j->dest, out_w, ADDR_MAX - 1);
                    u8_from_w(j->dest_u8, sizeof j->dest_u8, path_leaf(out_w), -1);
                    ArcRequest r;
                    memset(&r, 0, sizeof r);
                    r.op = ARC_OP_COMBINE;
                    r.archive = CB.first;
                    r.dest = out_w;
                    r.rule = replace ? ARC_RULE_REPLACE : ARC_RULE_ASK;
                    start_job(j, &r);
                    CB.open = false;
                }
            }
        }
    }
}

/* ---- Session Password Keyring sheet ------------------------------------------------------------------------ */

void ui_arc_passwords_open(void) {
    memset(&PW, 0, sizeof PW);
    PW.open = PW.focus = true;
}

static void vault_sheet(void) {
    if (escape) { plat_secure_zero(PW.add_pw, sizeof PW.add_pw); PW.open = false; return; }
    SHEET("arc_vault", "Session passwords", 480) {
        title_row(IC_LOCK, "Session passwords", L.accent);
        body("Passwords stay in memory until Conqueror closes. Each one is tried on encrypted archives.", L.muted);
        int cnt = arc_vault_count();
        if (cnt == 0) note("No passwords saved in this session.", L.muted);
        else {
            bare_column(.width = BARE_GROW, .padding = 8, .gap = 4, .radius = 8, .color = L.field,
                        .border = 1, .border_color = L.hairline) {
                for (int i = 0; i < cnt; i++) {
                    char lbl[64];
                    arc_vault_label(i, lbl, sizeof lbl);
                    bare_row(.width = BARE_GROW, .align = BARE_CENTER, .gap = 8) {
                        bare_row(.width = BARE_GROW) {
                            bare_text(lbl, .font = app.font, .size = 12.5f, .color = L.text, .nowrap = true);
                        }
                        if (ui_icon_button(BARE_IDI("arc_v_rm", (uint32_t)i), IC_DELETE, true, "Remove").clicked) {
                            arc_vault_remove(i);
                            break;
                        }
                    }
                }
            }
        }
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
            BareBox fb = field_box(false);
            BareState f = bare_input(PW.add_pw, sizeof PW.add_pw, .id = BARE_ID("arc_v_add"), .style = &fb,
                                     .width = BARE_GROW, .caret = L.accent, .password = true, .label = "Add password");
            if (ui_button(BARE_ID("arc_v_add_b"), IC_ADD, "Add", PW.add_pw[0] != 0, false).clicked ||
                (f.submitted && PW.add_pw[0])) {
                wchar_t w[256];
                w_from_u8(w, countof(w), PW.add_pw, -1);
                arc_vault_add(w);
                plat_secure_zero(w, sizeof w);
                plat_secure_zero(PW.add_pw, sizeof PW.add_pw);
            }
        }
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
            if (cnt > 0 && ui_button(BARE_ID("arc_v_clr"), IC_DELETE, "Clear all", true, false).clicked) arc_vault_clear();
            if (ui_button(BARE_ID("arc_v_close"), 0, "Done", true, true).clicked) {
                plat_secure_zero(PW.add_pw, sizeof PW.add_pw);
                PW.open = false;
            }
        }
    }
}

/* ---- Archive Benchmark sheet ------------------------------------------------------------------------------- */

void ui_arc_benchmark_open(void) {
    BM.open = true;
    BM.error[0] = 0;
}

static void bench_sheet(void) {
    if (escape) { BM.open = false; return; }
    int cpus = plat_cpu_count();
    SHEET("arc_bm", "Archive benchmark", 480) {
        title_row(IC_INFO, "7-Zip LZMA2 benchmark", L.accent);
        body("Measures compression and decompression speed on a 4 MiB sample.", L.muted);
        const char *thread_names[7] = { "Auto" };
        static const char *const counts[] = { "1", "2", "4", "8", "16", "32" };
        static const int count_v[] = { 1, 2, 4, 8, 16, 32 };
        int nt = 1, cur_t = 0;
        for (int i = 0; i < 6 && count_v[i] <= cpus; i++) {
            if (BM.threads == count_v[i]) cur_t = nt;
            thread_names[nt++] = counts[i];
        }
        int th = chips("arc_bm_thr", "Threads", thread_names, nt, cur_t, NULL);
        if (th >= 0) BM.threads = th == 0 ? 0 : atoi(thread_names[th]);
        if (BM.running) note("Running benchmark" ELLIPSIS, L.accent);
        else if (BM.done) {
            char c[48], d[48];
            snprintf(c, sizeof c, "%.1f MB/s", (double)BM.comp_bps / 1048576.0);
            snprintf(d, sizeof d, "%.1f MB/s", (double)BM.decomp_bps / 1048576.0);
            bare_column(.width = BARE_GROW, .padding = 12, .gap = 6, .radius = 8, .color = L.field,
                        .border = 1, .border_color = L.hairline) {
                info_row("Compression", c);
                info_row("Decompression", d);
            }
        }
        if (BM.error[0]) note(BM.error, L.danger);
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
            if (ui_button(BARE_ID("arc_bm_close"), 0, "Close", true, false).clicked) BM.open = false;
            if (ui_button(BARE_ID("arc_bm_run"), IC_PLAY, BM.running ? "Running" ELLIPSIS : "Run benchmark",
                          !BM.running && free_slot() >= 0, true).clicked) {
                AJob *j = new_job(J_BENCHMARK, L"benchmark.7z");
                if (j) {
                    BM.job = (int)(j - jobs);
                    BM.running = true;
                    BM.done = false;
                    BM.error[0] = 0;
                    ArcRequest r;
                    memset(&r, 0, sizeof r);
                    r.op = ARC_OP_BENCHMARK;
                    r.threads = BM.threads;
                    start_job(j, &r);
                }
            }
        }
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
                    .border = 1, .border_color = L.edge, .shadow = L.float_shadow, .animate = L.ui) {
            if (j->ended) ended_row(j, i);
            else running_row(j, i);
        }
    }
}
