/* ui_disks.c: the Disks view (`:disks`) and its sheets (docs/plans/m23-disk-manager.md, docs/notes/m23-disks-wording.md).
 *
 * The view shows in place of the folder of one tab, as Games does (ui_tools.c calls it). One bar shows one disk. A part with files is a
 * tank: its fill is the used space. The bar itself is the disk, so space that no partition uses is the empty bar.
 *
 * Reads: a worker calls plat_disks_read, again when plat_disks_revision changes. The UI thread owns the list that it takes.
 * Changes: a command opens one sheet, and the sheet has the steps Choose, Plan, Confirm and Run. Only the button of Confirm starts a
 * change. It is not the default button, and it does nothing before each key that opened the sheet is up (armed). The engine does the
 * work (disks_job.c). There is one sheet and one job. */
#include "app.h"
#include "db.h"
#include "disks.h"
#include "disks_release.h"
#include "disks_hist.h"
#include "icons.h"
#include "picker.h"
#include "ui_commands.h"
#include "ui_disks_int.h"
#include "ui_disks_sample.h"
#include "ui_library.h"
#include "ui_safety.h"
#include "ui_seeds.h"
#include "ui_vedit.h"
#include "util.h"
#include "words.h"
#include "plat/plat_sync.h"
#include "plat/plat_ui.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SEG_GAP 4.0f
#define SMALL_BAR 40.0f
#define SLIDER_H 62.0f
#define GB_ 1000000000ull
#ifdef _WIN32
#define T_SYSTEM_DISK "Windows disk"
#define T_ONLY_LEVEL "Windows reports only the status of this disk."
#define T_PLAN_NOTE "Nothing changes yet. Windows can ask for permission."
#define T_CANCELLED "Windows needs your permission to change a disk. Nothing changed."
#else
#define T_SYSTEM_DISK "System disk"
#define T_ONLY_LEVEL "The system reports only the status of this disk."
#define T_PLAN_NOTE "Nothing changes yet. The system can ask for your password."
#define T_CANCELLED "The system needs your permission to change a disk. Nothing changed."
#endif

#define disk_name(...) disk_title(__VA_ARGS__)
#define part_name(...) disk_part_title(__VA_ARGS__)
#define bus_name(...) disk_bus_name(__VA_ARGS__)
#define level_name(...) disk_level_name(__VA_ARGS__)
#define alpha(...) dk_alpha(__VA_ARGS__)
#define text(...) dk_text(__VA_ARGS__)
#define para(...) dk_para(__VA_ARGS__)
#define label(...) dk_label(__VA_ARGS__)
#define join(...) dk_join(__VA_ARGS__)
#define level_color(...) dk_level_color(__VA_ARGS__)
#define chip(...) dk_chip(__VA_ARGS__)
#define choice(...) dk_choice(__VA_ARGS__)
#define field_box(...) dk_field_box(__VA_ARGS__)
#define sample(...) dk_sample(__VA_ARGS__)

typedef enum Step { STEP_CHOOSE, STEP_PLAN, STEP_CONFIRM, STEP_RUN, STEP_END } Step;

/* The reader. */
static struct {
    PlatLock lock;
    PlatThread *thread;
    bool ready;                /* the worker has a result (below), and the UI thread did not take it */
    DiskList *list;
    uint32_t err;
    bool left_on, can;
    DiskLeft left;
    char missing[64];
} R;

typedef struct Row { DiskSeg *seg; int n; float w; } Row;   /* the segments of one bar, at this width */

static struct {
    bool open;
    DkPage page;
    uint32_t tab, nav;         /* the tab of the view; it closes when the tab goes or navigates */
    DiskList *list;            /* the newest list, NULL before the first read ends or after an error */
    Row *row;                  /* one for each disk of the list */
    uint32_t err, revision, serial;
    bool read, again;          /* read: a result came. again: read one more time */
    double read_at;
    bool left_on, can;         /* an unfinished job; the engine is there */
    DiskLeft left;
    char missing[64];
    int d, s;                  /* the selected disk and segment */
    int show;                  /* not 0: scroll to the selected disk */
    float list_h, scroll;
    BareRect sel_rect;
    char want_file[ADDR_MAX * 3];   /* and the file of `:disks where` */
    char want[260];            /* a drive to select when the list comes: the argument of a command */
    int want_cmd;              /* and the command for it, 0: none */
    bool menu, menu_disk;      /* the menu of a segment, or of the full disk */
    float menu_x, menu_y;
    int menu_at;               /* the row of the keyboard, -1 */
    uint64_t frame, menu_frame;
    bool told_left;
} U;

/* The sheet of one change, and its job. */
static struct {
    bool open, hidden;         /* hidden: the job goes on, and the view shows a strip */
    Step step;
    DiskOp op;
    DiskInfo *disk, *target, *after;
    int part;                  /* index in disk->parts, -1 for the full disk or unallocated space */
    uint64_t start, length;    /* the segment */
    char fs[24], label[128], letter[8], style[8], word[160], size_text[48], file[1024];
    uint64_t size, lo, hi;
    bool full, grow, mount;
    bool encrypt;              /* format on Linux: with a password */
    char pass[256], again[256];
    uint32_t cluster;          /* bytes, 0: automatic */
    char stage[1024];          /* the folder that holds the files meanwhile */
    char folders[DISK_FOLDERS][256]; int n_folders;      /* split */
    bool accept_loss;
    uint64_t to;               /* move: the new start */
    int from;                  /* index in disk->parts: the partition that gives the space */
    DisksJob *job;
    DiskJobView v;
    int64_t log;                   /* the row of this job in the log */
    uint32_t rev;
    bool details, checks, up, focus;   /* up: the keys that opened this step are up */
    double at;                 /* the start of the step */
    char error[260], end[260];
    bool good, ask, quit_after, quit_stop;
    int seeds;                 /* seeds on other drives that lose their last source */
    wchar_t **root;            /* the drives of the disks when the job starts, for the seeds; the first `erased` ones lose their files */
    int n_root, erased;
} S;

/* ---- small helpers -------------------------------------------------------------------------------------------- */

BareColor dk_alpha(BareColor c, int a) { c.a = (uint8_t)a; return c; }

void dk_text(const char *s, float size, BareColor c, bool strong) {
    char b[1024];
    bare_text(name_for_view(s, b, sizeof b), .font = app.font, .size = size, .weight = strong ? BARE_SEMIBOLD : BARE_REGULAR, .color = c,
              .nowrap = true, .ellipsis = true, .shadow = L.text_shadow);
}

void dk_para(const char *s, BareColor c) {
    char b[1024];
    bare_text(name_for_view(s, b, sizeof b), .font = app.font, .size = L.font, .color = c, .shadow = L.text_shadow);
}

static void size_text(uint64_t bytes, char *out, int cap) { disk_size_text(bytes, out, cap); }

bool dk_sample(void) {
#ifdef CONQUEROR_DEV_TOOLS
    return disks_sample_on();
#else
    return false;
#endif
}

const DiskList *dk_list(void) { return U.list; }
uint32_t dk_list_serial(void) { return U.serial; }
bool dk_reading(void) { return R.thread != NULL; }
static const DiskInfo *disk_now(void) { return U.list && U.d >= 0 && U.d < U.list->count ? &U.list->disks[U.d] : NULL; }
static const DiskSeg *seg_now(void) {
    if (!disk_now() || !U.row || U.s < 0 || U.s >= U.row[U.d].n) return NULL;
    return &U.row[U.d].seg[U.s];
}

const DiskInfo *dk_disk(void) { return disk_now(); }
const DiskPartInfo *dk_part(void) { return disk_now() && seg_now() ? seg_now()->part : NULL; }
void dk_pick(int disk, uint64_t start) {
    if (!U.row || !U.list || disk < 0 || disk >= U.list->count) return;
    U.d = disk;
    U.s = 0;
    for (int k = 0; k < U.row[disk].n; k++) if (U.row[disk].seg[k].start == start) U.s = k;
    U.show = 1;
}
bool dk_change_open(void) { return S.open; }
bool dk_rights(void) { return sample() ? !disks_sample_has("ask") : disks_have_rights(); }
bool dk_write_rights(void) { return sample() ? !disks_sample_has("ask") : disks_can_write_now(); }
DiskRead *dk_read(const char *op, const DiskInfo *d, const DiskPartInfo *p, const char *args, bool admin) {
#ifdef CONQUEROR_DEV_TOOLS
    if (sample()) return disks_sample_read(op, d, p, args, app_wake);
#endif
    return disk_read_start(op, d, p, args, admin, plat_ui_owner(), app_wake);
}

BareColor dk_level_color(DiskLevel l) {
    return l == DISK_HEALTH_GOOD ? L.good : l == DISK_HEALTH_WATCH ? L.warn : l == DISK_HEALTH_FAILING ? L.danger : L.faint;
}

static const DiskPartInfo *part_of(int i) { return S.disk && i >= 0 && i < S.disk->n_parts ? &S.disk->parts[i] : NULL; }

/* Joins two values with the middle dot. */
void dk_join(char *line, size_t cap, const char *more) {
    size_t n = strlen(line);
    if (more[0] && n < cap) snprintf(line + n, cap - n, "%s%s", n ? DOT : "", more);
}

/* ---- the reader ------------------------------------------------------------------------------------------------ */

static void list_free(DiskList *l) {
    if (!l) return;
#ifdef CONQUEROR_DEV_TOOLS
    if (sample()) { disks_sample_free(l); return; }
#endif
    plat_disks_free(l);
}

static uint32_t read_worker(void *arg) {
    (void)arg;
    uint32_t err = 0;
    DiskList *l;
    DiskLeft left;
    bool on, can;
    char missing[64] = "";
#ifdef CONQUEROR_DEV_TOOLS
    if (sample()) {
        l = disks_sample_list(&err);
        on = disks_sample_left(&left);
        can = !disks_sample_has("noengine");
    } else
#endif
    {
        l = plat_disks_read(&err);
        on = disks_left(&left);
        can = plat_disks_can_change(missing, (int)sizeof missing);
    }
    plat_lock(&R.lock);
    R.list = l;
    R.err = l ? 0 : err ? err : PLAT_ERR_GEN_FAILURE;
    R.left_on = on;
    R.left = left;
    R.can = can;
    snprintf(R.missing, sizeof R.missing, "%s", missing);
    R.ready = true;
    plat_unlock(&R.lock);
    app_wake();
    return 0;
}

static void read_start(void) {
    if (R.thread) { U.again = true; return; }
    U.again = false;
    U.read_at = bare_time();
    if (!sample()) U.revision = plat_disks_revision();
    R.thread = plat_thread_start(read_worker, NULL);
    if (!R.thread) { U.read = true; U.err = PLAT_ERR_OUTOFMEMORY; }
}

static void rows_free(void) {
    for (int i = 0; U.row && U.list && i < U.list->count; i++) free(U.row[i].seg);
    free(U.row);
    U.row = NULL;
}

static void want_apply(void);

/* The disk with planned changes shows as it is after the last of them, on the page Disks only. All other pages work with the real disk. */
static struct { DiskInfo was, *copy; int at; bool on; } O;

static void row_again(int i) {
    if (!U.row) return;
    free(U.row[i].seg);
    U.row[i].w = 0;
    U.row[i].seg = disk_segments(&U.list->disks[i], 1000, 10, SEG_GAP, &U.row[i].n);
}
static void overlay(bool on) {
    const DiskSeg *g = seg_now();
    uint64_t start = g ? g->start : 0;
    int at = O.on ? O.at : -1;
    if (O.on) {
        U.list->disks[O.at] = O.was;
        disk_info_free(O.copy);
        O.copy = NULL;
        O.on = false;
    }
    for (int i = 0; on && U.list && U.page == DK_DISKS && dk_planned()->n && !dk_planned_runs() && i < U.list->count; i++) {
        if (!disk_queue_is(dk_planned(), &U.list->disks[i]) || !(O.copy = disk_info_copy(disk_queue_last(dk_planned())))) continue;
        O.was = U.list->disks[i];
        O.copy->health = O.was.health;
        U.list->disks[i] = *O.copy;
        O.at = at = i;
        O.on = true;
        break;
    }
    if (at < 0) return;
    row_again(at);
    if (at == U.d && U.row) { U.s = 0; for (int k = 0; k < U.row[at].n; k++) if (U.row[at].seg[k].start <= start) U.s = k; }
}
void dk_planned_changed(void) { overlay(true); }
static bool planned(const DiskInfo *d) { return d && disk_queue_is(dk_planned(), d); }

/* Takes the result of the worker. The selection stays on the same partition. */
static void read_take(void) {
    if (!R.thread) return;
    plat_lock(&R.lock);
    bool ready = R.ready;
    R.ready = false;
    plat_unlock(&R.lock);
    if (!ready) return;
#ifdef CONQUEROR_DEV_TOOLS
    if (sample() && disks_sample_has("loading")) { plat_lock(&R.lock); R.ready = true; plat_unlock(&R.lock); return; }
#endif
    plat_thread_join(R.thread, PLAT_FOREVER);
    plat_thread_free(R.thread);
    R.thread = NULL;
    const DiskInfo *old = disk_now();
    const DiskSeg *g = seg_now();
    uint64_t start = g ? g->start : 0;
    int d = old ? disk_find(R.list, old) : -1;
    overlay(false);
    rows_free();
    list_free(U.list);
    U.list = R.list;
    U.serial++;
    R.list = NULL;
    U.err = R.err;
    U.left_on = R.left_on;
    U.left = R.left;
    U.can = R.can;
    snprintf(U.missing, sizeof U.missing, "%s", R.missing);
    U.read = true;
    if (U.list && !sample()) dk_watch_list(U.list);
    U.row = U.list && U.list->count ? calloc((size_t)U.list->count, sizeof *U.row) : NULL;
    U.d = d >= 0 ? d : 0;
    U.s = 0;
    for (int i = 0; U.row && i < U.list->count; i++) U.row[i].seg = disk_segments(&U.list->disks[i], 1000, 10, SEG_GAP, &U.row[i].n);
    if (U.row && d >= 0) { for (int i = 0; i < U.row[d].n; i++) if (U.row[d].seg[i].start <= start) U.s = i; }
    else if (U.row) for (int i = 1; i < U.row[0].n; i++) {   /* at the start: the largest part of the first disk */
        if (U.row[0].seg[i].length > U.row[0].seg[U.s].length) U.s = i;
    }
    dk_planned_check(U.list);
    overlay(true);
    if (U.menu) U.menu = false;
    want_apply();
}

/* The segments of a bar at the width of now. */
static void row_fit(int i, float w, float min_w) {
    Row *r = &U.row[i];
    if (w < 40 || r->w == w) return;
    int n;
    DiskSeg *v = disk_segments(&U.list->disks[i], w, min_w, SEG_GAP, &n);
    if (!v && n) return;
    free(r->seg);
    r->seg = v;
    r->n = n;
    r->w = w;
}

/* ---- what the user can do --------------------------------------------------------------------------------------- */

/* The unfinished job is on a disk that nobody knows. The number alone is not sure, because it can change with each start of the PC. */
static bool left_unknown(void) { return U.left_on && (U.left.disk < 0 || !U.left.disk_guid[0]); }
static bool is_left(const DiskInfo *d) { return U.left_on && !left_unknown() && !strcmp(U.left.disk_guid, d->guid); }
static const DiskInfo *left_disk(void) {
    for (int i = 0; U.list && i < U.list->count; i++) if (is_left(&U.list->disks[i])) return &U.list->disks[i];
    return NULL;
}
/* "3 of 8 steps" or "96 GB of 420 GB": a move counts bytes, the other jobs count steps. */
static void left_amount(char *out, size_t cap) {
    char a[32], b[32];
    out[0] = 0;
    if (U.left.unreadable || !U.left.total) return;
    if (disk_op_counts_steps(U.left.op)) { snprintf(out, cap, "%d of %d steps", (int)U.left.done, (int)U.left.total); return; }
    size_text(U.left.done, a, sizeof a);
    size_text(U.left.total, b, sizeof b);
    snprintf(out, cap, "%s of %s", a, b);
}

static bool job_runs(void) { return S.open && S.step == STEP_RUN; }

/* "D:\\" for the mount of a partition. */
static bool root_of(const char *mount, wchar_t *out) {
    int n = w_from_u8(out, 296, mount, -1);
    if (n < 1) return false;
    if (out[n - 1] != PLAT_SEPC) { out[n] = PLAT_SEPC; out[n + 1] = 0; }
    return true;
}

/* Work of Conqueror that uses the disk. Copies, archives and exports count for each disk: their folders can be on any of them. */
static bool in_use(const DiskInfo *d, char *why, size_t cap) {
    if (ui_xfer_busy()) { snprintf(why, cap, "Files are being copied. Wait until the copy finishes."); return true; }
    if (ui_ops_busy()) { snprintf(why, cap, "Files are being deleted. Wait until it finishes."); return true; }
    if (ui_arc_busy()) { snprintf(why, cap, "An archive job is running. Wait until it finishes."); return true; }
    if (ui_vedit_exporting()) { snprintf(why, cap, "A video is being exported. Wait until the export finishes."); return true; }
    if (d && dk_rescue_uses(d)) { snprintf(why, cap, "A rescue uses this disk. Wait until it finishes, or stop it."); return true; }
    for (int i = 0; d && i < d->n_parts; i++) {
        wchar_t root[300];
        if (!root_of(d->parts[i].mount, root)) continue;
        const char *name = ui_instant_uses_drive(root);
        if (name) { snprintf(why, cap, "%s is still being copied. Wait until the copy finishes.", name); return true; }
    }
    return false;
}

/* The text for an action that is not possible. p NULL: the full disk or unallocated space. */
static void why_text(DiskWhyNot w, const DiskInfo *d, const DiskPartInfo *p, DiskOp op, char *out, size_t cap) {
    const char *s = "This isn't available on this system.";
    switch (w) {
    case DISK_CAN: s = ""; break;
    case DISK_NOT_SYSTEM: s = "This PC runs from this disk, so it stays as it is."; break;
    case DISK_NOT_BOOT: s = "This PC needs this partition to start, so it stays as it is."; break;
    case DISK_NOT_LOCKED: s = p ? "This drive is locked. Unlock it first." : "A drive on this disk is locked. Unlock it first."; break;
    case DISK_NOT_STYLE:
        s = d->style == DISK_BLANK ? "Set up this disk first." : d->style == DISK_MBR ? "This works only on disks with the GPT layout. This disk has MBR." :
            "The system manages this disk, so Conqueror can't change it.";
        break;
    case DISK_NOT_FS:
        if (p && p->fs[0]) { snprintf(out, cap, "This doesn't work with %s.", p->fs); return; }
        s = "This partition has no file system.";
        break;
    case DISK_NOT_KIND: s = "The system needs this partition, so it stays as it is."; break;
    case DISK_NOT_ROOM:
        s = op == DISK_OP_ALLOCATE ? "No other partition on this disk has space to give." :
            op == DISK_OP_MOVE ? "There's no free space next to this partition." :
            op == DISK_OP_SPLIT ? "This partition doesn't have enough free space for a second one, or the disk can't have more partitions." :
            op == DISK_OP_MERGE ? "The next partition must use NTFS, and its files must fit on this one." :
            op == DISK_OP_CONVERT ? (d->style == DISK_GPT ? "MBR can have only 4 partitions and 2 TB." : "The partitions leave no room for the larger GPT table.") :
            "There isn't enough space for this.";
        break;
    case DISK_NOT_READONLY: s = d->offline ? "This disk is offline." : "This disk is read-only."; break;
    case DISK_NOT_ENCRYPTED: s = op == DISK_OP_MERGE && p && !p->encrypted ? "BitLocker encrypts the next drive. Turn off BitLocker first." : "BitLocker encrypts this drive. Turn off BitLocker first."; break;
    case DISK_NOT_HEALTH: s = "This disk is failing, and each change can be its last work. Copy your files, or save an image."; break;
    case DISK_NOT_IDENTITY: s = "This disk has no serial number, so a mix-up is possible. You can only set it up."; break;
    case DISK_NOT_MOVING: s = "A job on this disk didn't finish. Continue it first."; break;
    case DISK_NOT_RELEASED: s = DISKS_LOOK_TEXT; break;
    case DISK_NOT_ENGINE: if (d->error || !d->size) s = "Conqueror can't read this disk, so it can't change it."; break;
    case DISK_NOT_HERE: s = op == DISK_OP_CREATE ? "Select unallocated space first." : op == DISK_OP_RESTORE ? "Select a partition or unallocated space first." : "Select a partition first."; break;
    default: break;
    }
    snprintf(out, cap, "%s", s);
}
static void no_engine_text(char *out, size_t cap) {
    if (U.missing[0]) snprintf(out, cap, "Install %s to do this.", U.missing);
    else snprintf(out, cap, "A part of Conqueror is missing. Install Conqueror again.");
}

bool dk_root_of(const char *mount, wchar_t *out) { return root_of(mount, out); }
bool dk_can_write(const DiskInfo *d, char *why, size_t cap) {
    why[0] = 0;
    if (left_unknown()) snprintf(why, cap, "A disk job didn't finish, and its disk isn't known. So no disk can change now.");
    else if (is_left(d)) snprintf(why, cap, "A job on this disk didn't finish. Continue it first.");
    else if (S.open || dk_clone_runs() || dk_planned_runs()) snprintf(why, cap, "Another disk job is running. Wait until it finishes.");
    else return !in_use(d, why, cap);
    return false;
}

/* True when the action is possible for this segment (NULL: the full disk) now. */
static bool can(const DiskInfo *d, const DiskSeg *g, DiskOp op, char *why, size_t cap) {
    why[0] = 0;
    if (!d) { snprintf(why, cap, "Select a disk first."); return false; }
    if (d->error) { snprintf(why, cap, "Couldn't read this disk (" W_ERR_TEXT ").", W_ERR_ARG(d->error)); return false; }
    DiskWhyNot w = disk_can(d, op == DISK_OP_SETUP || op == DISK_OP_CLONE || op == DISK_OP_CONVERT ? NULL : g, op);
    if (left_unknown()) { snprintf(why, cap, "A disk job didn't finish, and its disk isn't known. So no disk can change now."); return false; }
    if (is_left(d)) w = DISK_NOT_MOVING;
    if (w == DISK_CAN && !U.can) { no_engine_text(why, cap); return false; }
    why_text(w, d, g ? g->part : NULL, op, why, cap);
    if (w != DISK_CAN) return false;
    if (S.open || dk_clone_runs() || dk_planned_runs()) { snprintf(why, cap, "Another disk job is running. Wait until it finishes."); return false; }
    if (planned(d) && !disk_queue_takes(op)) { snprintf(why, cap, "This disk has planned changes. Run them or clear the list first."); return false; }
    return !in_use(d, why, cap);
}

typedef struct ActDef { int cmd; int op; uint32_t glyph; const char *label, *menu; bool line; } ActDef;
enum { OP_OPEN = -1, OP_HEALTH = -2, OP_FACTS = -3, OP_CLONE_PART = -4, OP_COMPARE = -5, OP_MORE = -6, OP_UNLOCK = -7, OP_FILES = -8 };
/* In the order of the menu. */
static const ActDef acts[] = {
    { UC_NONE, OP_OPEN, IC_OPEN, "Open", "Open", false },
    { UC_DISKS_FILES, OP_FILES, IC_FOLDER, "Files", "Files", false },
    { UC_DISKS_BITLOCKER, OP_UNLOCK, IC_LOCK, "Unlock", "Unlock" ELL, false },
    { UC_DISKS_NEW, DISK_OP_CREATE, IC_ADD, "New partition", "New partition" ELL, false },
    { UC_DISKS_FORMAT, DISK_OP_FORMAT, 0xEA99 /* Broom */, "Format", "Format" ELL, true },
    { UC_DISKS_RESIZE, DISK_OP_RESIZE, 0xE799 /* AspectRatio */, "Resize", "Resize" ELL, false },
    { UC_DISKS_SPACE, DISK_OP_ALLOCATE, IC_TILES, "More space", "More space" ELL, false },
#ifdef _WIN32
    { UC_DISKS_LETTER, DISK_OP_LETTER, IC_TAG, "Change letter", "Change letter" ELL, false },
#else
    { UC_DISKS_LETTER, DISK_OP_LETTER, IC_LINK, "Mount", "Mount" ELL, false },
#endif
    { UC_DISKS_RENAME, DISK_OP_LABEL, IC_RENAME, "Rename", "Rename" ELL, false },
    { UC_DISKS_IMAGE, DISK_OP_BACKUP, 0xE74E /* Save */, "Save image", "Save image" ELL, true },
    { UC_DISKS_RESTORE, DISK_OP_RESTORE, IC_HISTORY, "Restore image", "Restore image" ELL, false },
    { UC_DISKS_DELETE, DISK_OP_DELETE, IC_DELETE, "Delete", "Delete" ELL, true },
    { UC_DISKS_CLONE, DISK_OP_CLONE, IC_COPY, "Clone disk", "Clone disk" ELL, true },
    { UC_DISKS_CLONE_PART, OP_CLONE_PART, IC_COPY, "Clone partition", "Clone partition" ELL, false },
    { UC_DISKS_COMPARE, OP_COMPARE, IC_SEARCH, "Compare", "Compare with another disk" ELL, false },
    { UC_DISKS_SETUP, DISK_OP_SETUP, IC_SETTINGS, "Set up disk", "Set up disk" ELL, false },
    { UC_DISKS_TOOLS, OP_MORE, IC_TILES, "More changes", "More changes" ELL, false },
    { UC_DISKS_FACTS, OP_FACTS, IC_INFO, "Facts", "Facts" ELL, true },
    { UC_DISKS_HEALTH, OP_HEALTH, 0xEB51 /* Heart */, "Health", "Health", false },
};

/* The actions that belong to this segment. An action that belongs here but is not possible now shows disabled. */
/* The changes on the page Tools. They keep the files, and they do not go into the list. */
static const struct { int cmd; DiskOp op; uint32_t glyph; const char *name, *line; } more_acts[] = {
    { UC_DISKS_MOVE, DISK_OP_MOVE, IC_TILES, "Move", "To the free space next to it" },
    { UC_DISKS_SPLIT, DISK_OP_SPLIT, IC_ADD, "Split", "Folders get their own partition" },
    { UC_DISKS_MERGE, DISK_OP_MERGE, IC_LINK, "Merge", "With the next partition" },
    { UC_DISKS_REPAIR, DISK_OP_REPAIR, IC_CHECK, "Repair", "The file system of a drive" },
    { UC_DISKS_CLUSTER, DISK_OP_CLUSTER, IC_SETTINGS, "Cluster size", "For large or small files" },
    { UC_DISKS_CONVERT_FS, DISK_OP_CONVERT_FS, IC_REFRESH, "Change the file system", "FAT32 to NTFS, or back" },
    { UC_DISKS_CONVERT, DISK_OP_CONVERT, IC_REFRESH, "GPT or MBR", "The disk keeps its files" },
};
static int more_act(int n) {      /* the row of tile n. Linux has only some of them */
    int i = 0;
    while (i < countof(more_acts) && (!ui_cmd_here(more_acts[i].cmd) || n-- > 0)) i++;
    return i;
}
void dk_more_tile_run(int i, float w) {
    const DiskInfo *d = disk_now();
    char why[300];
    i = more_act(i);
    can(d, seg_now(), more_acts[i].op, why, sizeof why);
    if (!why[0] && planned(d)) snprintf(why, sizeof why, "This disk has planned changes. Run them or clear the list first.");
    if (dk_tile(BARE_IDI("dk_mtile", (uint32_t)i), more_acts[i].glyph, more_acts[i].name, more_acts[i].line, why, !dk_write_rights(), w)) ui_cmd(more_acts[i].cmd, active_tab());
}
int dk_more_tiles(void) { int n = 0; for (int i = 0; i < countof(more_acts); i++) n += ui_cmd_here(more_acts[i].cmd); return n; }

static bool belongs(const ActDef *a, const DiskInfo *d, const DiskSeg *g, bool whole) {
    const DiskPartInfo *p = g ? g->part : NULL;
    if (a->op == OP_HEALTH || a->op == OP_FACTS || a->op == OP_MORE || a->op == DISK_OP_SETUP) return true;
    if (a->op == DISK_OP_CLONE || a->op == OP_COMPARE) return d->style != DISK_BLANK;
    if (a->op == OP_CLONE_PART) return p && !whole;
    if (whole || !g || d->style == DISK_BLANK) return false;
    if (a->op == OP_FILES) return p && p->kind == DISK_PART_DATA && !p->mount[0] && !p->locked && !p->encrypted;
    if (a->op == OP_UNLOCK) return p && p->locked && !dk_bl_why(dk_disk(), p);
    if (a->op == OP_OPEN) return p && p->mount[0] && !p->locked;
    if (!p) return a->op == DISK_OP_CREATE || a->op == DISK_OP_RESTORE;
    if (a->op == DISK_OP_CREATE) return false;
    if (p->kind != DISK_PART_DATA) return a->op == DISK_OP_FORMAT || a->op == DISK_OP_DELETE;
    return true;
}
static bool act_can(const ActDef *a, const DiskInfo *d, const DiskSeg *g, char *why, size_t cap) {
    why[0] = 0;
    if (a->op == OP_OPEN) { if (g && g->part && g->part->locked) snprintf(why, cap, "This drive is locked. Unlock it first."); return !why[0]; }
    if (a->op == OP_HEALTH || a->op == OP_FACTS || a->op == OP_MORE) return true;
    if (a->op == OP_UNLOCK || a->op == OP_FILES) return true;
    if (a->op == OP_COMPARE || a->op == OP_CLONE_PART) {
        if (S.open || dk_clone_runs() || dk_planned_runs()) snprintf(why, cap, "Another disk job is running. Wait until it finishes.");
        else if (planned(d)) snprintf(why, cap, "This disk has planned changes. Run them or clear the list first.");
        else if (d->error) snprintf(why, cap, "Couldn't read this disk (" W_ERR_TEXT ").", W_ERR_ARG(d->error));
        return !why[0];
    }
    return can(d, g, (DiskOp)a->op, why, cap);
}

static void open_drive(const DiskPartInfo *p) {
    wchar_t w[300];
    int n = w_from_u8(w, 296, p->mount, -1);
    if (n < 1) return;
    if (w[n - 1] != PLAT_SEPC) { w[n] = PLAT_SEPC; w[n + 1] = 0; }
    app_new_tab(LOC_DIR, w, true);   /* a new tab: the Disks view stays in its tab */
}

static void act_do(const ActDef *a) {
    if (a->op == OP_OPEN) { const DiskSeg *g = seg_now(); if (g && g->part) open_drive(g->part); }
    else ui_cmd(a->cmd, active_tab());
}

/* ---- the tank: one segment of a bar ------------------------------------------------------------------------------ */

static UiVessel *tank(uint64_t key) {
    static struct { uint64_t key, frame; UiVessel v; } t[96];
    int old = 0;
    for (int i = 0; i < countof(t); i++) {
        if (t[i].key == key) { t[i].frame = U.frame; return &t[i].v; }
        if (t[i].frame < t[old].frame) old = i;
    }
    memset(&t[old], 0, sizeof t[old]);
    t[old].key = key;
    t[old].frame = U.frame;
    t[old].v = (UiVessel){ .rgb = { (float)L.accent.r, (float)L.accent.g, (float)L.accent.b }, .at = bare_time(), .set = true };   /* it fills from empty */
    return &t[old].v;
}
static uint64_t tank_key(const DiskInfo *d, uint64_t start, uint32_t salt) {
    uint64_t h = 1469598103934665603ull;
    for (const char *c = d->serial[0] ? d->serial : d->path; *c; c++) h = (h ^ (uint8_t)*c) * 1099511628211ull;
    return (h ^ start ^ ((uint64_t)salt << 56)) | 1;
}

typedef enum Tone { TONE_PLAIN, TONE_ERASE, TONE_NEW, TONE_QUIET } Tone;

static BareColor fill_color(const DiskPartInfo *p, Tone tone) {
    if (tone == TONE_ERASE) return L.danger;
    if (tone == TONE_QUIET || p->kind != DISK_PART_DATA) return L.muted;
    return ui_fill_color(p->length ? (float)((double)p->used / (double)p->length) : 0);
}

/* The picture of the used space in a box of this size, without its text. Liquid fills from below, the other looks from the left. */
static BareGlass tank_glass(uint64_t key, float used, BareColor c, bool push, bool quiet) {
    BareGlass g = L.glass_side;
    g.depth = 9;
    g.shine = 0.45f;
    g.blur = 8;
    if (used > 0 && used < 0.05f) used = 0.05f;
    ui_vessel(tank(key), &g, used, c, 0.2f, push);
    g.liquid = alpha(g.liquid, quiet ? 46 : L.dark ? 104 : 96);   /* the liquid is the value here, so it is stronger than in the sidebar */
    return g;
}
static void flat_fill(float w, float h, float used, BareColor c, float in) {   /* in: the line stays inside a border of this width */
    float fw = w * used;
    if (used > 0 && fw < 3) fw = 3;
    if (!app.high_contrast) bare_box(.position = BARE_ABSOLUTE, .width = fw, .height = h, .color = alpha(c, L.dark ? 52 : 44), .passthrough = true, .animate = L.ui);
    bare_box(.position = BARE_ABSOLUTE, .y = h - 4 - in, .width = w, .height = 4, .color = L.track, .passthrough = true);
    bare_box(.position = BARE_ABSOLUTE, .y = h - 4 - in, .width = fw, .height = 4, .color = c, .passthrough = true, .animate = L.ui);
}

static uint32_t part_glyph(const DiskPartInfo *p) {
    if (p->locked) return IC_LOCK;
    switch (p->kind) {
    case DISK_PART_EFI: return IC_PC;
    case DISK_PART_RECOVERY: return IC_HISTORY;
    case DISK_PART_MOVING: return IC_WARN;
    case DISK_PART_MSR: case DISK_PART_SWAP: return IC_SETTINGS;
    default: return IC_DRIVE;
    }
}

/* What a screen reader says: "Data (D:), NTFS, 162 GB, 40 GB free". */
static void seg_label(const DiskInfo *d, const DiskSeg *g, char *out, size_t cap) {
    char name[400], size[32], fr[32];
    size_text(g->length, size, sizeof size);
    if (!g->part) { snprintf(out, cap, "%s, %s", d->style == DISK_BLANK ? "Not set up" : "Unallocated", size); return; }
    part_name(g->part, name, sizeof name);
    int n = snprintf(out, cap, "%s%s%s, %s", name, g->part->fs[0] ? ", " : "", g->part->fs, size);
    if (n < 0 || (size_t)n >= cap) return;
    if (g->part->locked) snprintf(out + n, cap - (size_t)n, ", locked");
    else if (g->part->has_space) { size_text(g->part->free, fr, sizeof fr); snprintf(out + n, cap - (size_t)n, ", %s free", fr); }
}

/* The bed of a bar: the space that no partition uses. */
static BareColor well(void) { return L.liquid || app.high_contrast ? L.track : alpha(L.text, L.dark ? 22 : 17); }

/* One segment, `in` from the edges of its bar. id 0: a picture in a sheet, not a control. */
static BareState segment(const DiskInfo *d, const DiskSeg *g, float in, BareId id, float h, bool sel, Tone tone, int index, int count, uint32_t salt) {
    const DiskPartInfo *p = g->part;
    char label[512], line[96] = "", a[32], b[32];
    seg_label(d, g, label, sizeof label);
    float used = p && p->has_space && p->length ? (float)((double)p->used / (double)p->length) : 0, r = L.liquid ? (h > 50 ? 13.0f : 9.0f) : 4.0f;
    bool big = h > 50, glass = p && p->has_space && L.glassy && !app.high_contrast, push = sel && id && U.show == -1;
    BareColor c = p ? fill_color(p, tone) : L.muted;
    BareColor back = !p ? BARE_CLEAR : glass ? BARE_CLEAR : tone == TONE_ERASE ? alpha(L.danger, 40) : L.liquid ? L.card : app.high_contrast ? L.window : L.card;
    BareColor edge = sel ? L.accent : tone == TONE_ERASE ? L.danger : tone == TONE_NEW ? L.accent : !p || glass ? BARE_CLEAR : L.card_border;
    BareState st = { 0 };
    bare_stack(.id = id, .position = BARE_ABSOLUTE, .x = g->x + in, .y = in, .width = g->w, .height = h, .radius = r, .clip = true,
               .glass = glass ? tank_glass(tank_key(d, g->start, salt), used, c, push, tone == TONE_QUIET || (tone == TONE_PLAIN && p->kind != DISK_PART_DATA)) : (BareGlass){ 0 }, .color = back,
               .border = sel || tone == TONE_ERASE || tone == TONE_NEW ? 2.0f : 1.0f, .border_color = edge,
               .hover = { .color = id ? (p ? L.card_hover : L.hover) : back }, .passthrough = !id, .animate = L.fast,
               .a11y = { .role = id ? BARE_ROLE_LIST_ITEM : BARE_ROLE_NONE, .label = label, .selected = sel, .focused = sel, .index = index, .count = count }) {
        st = bare_this();
        if (p && p->has_space && !glass) flat_fill(g->w, h, used, c, sel || tone == TONE_ERASE || tone == TONE_NEW ? 2.0f : 0);
        if (p && !p->has_space && !L.liquid && !app.high_contrast) bare_box(.position = BARE_ABSOLUTE, .width = g->w, .height = h, .color = alpha(L.muted, 18), .passthrough = true);
        float pad = big ? 12.0f : 8.0f, room = g->w - 2 * pad;
        char name[400];
        if (p) part_name(p, name, sizeof name);
        else snprintf(name, sizeof name, "%s", d->style == DISK_BLANK ? "Not set up" : "Unallocated");
        if (room < 46 && p && p->mount[0] && strlen(p->mount) < 4) snprintf(name, sizeof name, "%s", p->mount);
        if (!p && room >= 46 && bare_text_width(name, &(BareTextStyle){ .font = app.font, .size = L.font }) > room) name[0] = 0;   /* only the size */
        bool fits = room >= 46 || (room >= 14 && p && p->mount[0] && strlen(p->mount) < 4);
        if (!fits) {
            if (p && g->w >= 18) bare_stack(.width = g->w, .height = h, .align = BARE_CENTER, .justify = BARE_CENTER, .passthrough = true)
                if (p->mount[0] && strlen(p->mount) < 4 && g->w >= 24) text(p->mount, big ? 12.0f : 11.0f, L.text, true);
                else ui_icon(part_glyph(p), big ? 13.0f : 11.0f, L.muted);
        } else {
            size_text(g->length, a, sizeof a);
            if (p && p->locked) snprintf(line, sizeof line, "Locked");
            else if (p && p->has_space && room > 128) { size_text(p->free, b, sizeof b); snprintf(line, sizeof line, "%s free of %s", b, a); }
            else snprintf(line, sizeof line, "%s", a);
            bare_column(.width = g->w, .height = h, .pad = { big ? 11.0f : 0, pad, 0, pad }, .gap = 3, .justify = big ? BARE_START : BARE_CENTER, .passthrough = true) {
                if (name[0]) bare_row(.width = BARE_GROW, .gap = 6, .align = BARE_CENTER, .clip = true) {
                    text(name, big ? L.font + 0.5f : 11.5f, p ? L.text : L.muted, p != NULL);
                    if (p && p->system && big && room > 120) ui_icon(IC_LOCK, 11, L.muted);
                }
                if (big && room >= 46) text(line, 11.5f, L.muted, false);
            }
        }
    }
    return st;
}

/* One bar with all segments. For a picture (pic) the tone of each segment comes from `pic`. */
typedef struct Pic { const DiskInfo *d; uint64_t start; Tone tone; bool all; uint32_t salt; } Pic;

BareState dk_segment(const DiskInfo *d, const DiskSeg *g, BareId id, float h, bool sel, int tone, int index, int count, uint32_t salt) {
    return segment(d, g, 4, id, h, sel, (Tone)tone, index, count, salt);
}
BareColor dk_well(void) { return well(); }

static void small_bar(const Pic *p, uint32_t key);
void dk_bar(const DiskInfo *d, uint64_t start, int tone, bool all, uint32_t key) {
    Pic p = { d, start, (Tone)tone, all, key + 1 };
    small_bar(&p, key);
}

static void small_bar(const Pic *p, uint32_t key) {
    static float seen[2];    /* the width of the last frame */
    float w = seen[key & 1];
    char label[1200] = "";
    int n = 0;
    if (w < 40) w = 380;
    DiskSeg *v = disk_segments(p->d, w - 6, 16, 3, &n);
    for (int i = 0; i < n; i++) {
        char one[512];
        seg_label(p->d, &v[i], one, sizeof one);
        join(label, sizeof label, one);
    }
    bare_stack(.id = BARE_IDI("dk_small", key), .width = BARE_GROW, .height = SMALL_BAR + 6, .padding = 3, .radius = L.liquid ? 12.0f : 5.0f, .color = well(),
               .clip = true, .a11y = { .role = BARE_ROLE_IMAGE, .label = label }) {
        float now = bare_this().rect.w;
        if (now > 40 && fabsf(now - seen[key & 1]) > 0.5f) { seen[key & 1] = now; bare_wake(); }
        for (int i = 0; i < n; i++) {
            bool hit = p->all ? v[i].part != NULL : v[i].start == p->start;
            segment(p->d, &v[i], 3, 0, SMALL_BAR, false, hit ? p->tone : TONE_QUIET, i + 1, n, p->salt);
        }
    }
    free(v);
}

void dk_refresh(void) { read_start(); }

/* ---- the sheet of a change: open, plan, start, end ----------------------------------------------------------------- */

static bool j_plan(const DiskRequest *r) {
#ifdef CONQUEROR_DEV_TOOLS
    if (sample()) { disks_sample_plan(r, bare_time()); return true; }
#endif
    if (!S.job) S.job = disks_job_new(app_wake);
    return S.job && disks_job_plan(S.job, r, plat_ui_owner());
}
static bool j_apply(void) {
#ifdef CONQUEROR_DEV_TOOLS
    if (sample()) { disks_sample_apply(bare_time()); return true; }
#endif
    return S.job && disks_job_apply(S.job);
}
static void j_stop(void) {
#ifdef CONQUEROR_DEV_TOOLS
    if (sample()) { disks_sample_stop(bare_time()); return; }
#endif
    if (S.job) disks_job_stop(S.job);
}
static uint32_t j_revision(void) {
#ifdef CONQUEROR_DEV_TOOLS
    if (sample()) { bare_wake_in(0.1f); return disks_sample_revision(bare_time()); }
#endif
    return S.job ? disks_job_revision(S.job) : 0;
}
static void j_view(DiskJobView *v) {
#ifdef CONQUEROR_DEV_TOOLS
    if (sample()) { disks_sample_view(v, bare_time()); return; }
#endif
    if (S.job) disks_job_view(S.job, v);
}

static void set_step(Step s) {
    S.step = s;
    S.up = false;    /* the key that brought this step must come up before a button of it starts a change */
    S.at = bare_time();
    S.focus = true;
    S.details = S.checks = false;
}

static void roots_free(void) {
    for (int i = 0; i < S.n_root; i++) free(S.root[i]);
    free(S.root);
    S.root = NULL;
    S.n_root = S.erased = 0;
}

static void pass_wipe(void) {
    for (volatile char *v = S.pass; v < S.pass + sizeof S.pass; v++) *v = 0;
    for (volatile char *v = S.again; v < S.again + sizeof S.again; v++) *v = 0;
}

static bool encrypt_next;      /* the sheet Encryption opens Format: the next one starts with encryption on */
static bool sheet_open(DiskOp op);

static void sheet_close(void) {
    pass_wipe();
    roots_free();
    if (S.job) disks_job_free(S.job, 0);
#ifdef CONQUEROR_DEV_TOOLS
    if (sample()) disks_sample_end();
#endif
    disk_view_free(&S.v);
    disk_info_free(S.disk);
    disk_info_free(S.target);
    disk_info_free(S.after);
    memset(&S, 0, sizeof S);
}

/* The command `:disks format` with the choice "Encrypt with a password" on. */
void dk_format_encrypted(void) {
    encrypt_next = true;
    sheet_open(DISK_OP_FORMAT);
    encrypt_next = false;
}

/* "E" for a mount "E:", else "". */
static void letter_of(const DiskPartInfo *p, char *out, size_t cap) {
    if (isalpha((unsigned char)p->mount[0]) && p->mount[1] == ':' && !p->mount[2]) snprintf(out, cap, "%c", toupper((unsigned char)p->mount[0]));
    else out[0] = 0;
}

static uint64_t mib_down(uint64_t v) { return v & ~(uint64_t)0xFFFFF; }
static uint64_t mib_up(uint64_t v) { return mib_down(v + 0xFFFFF); }

static uint64_t unit(int power) { uint64_t b = fmt_size_is_binary() ? 1024 : 1000, v = b; while (--power > 0) v *= b; return v; }

static void size_to_text(void) {   /* the size field: always in GB, so the number and the unit do not jump */
    double v = (double)S.size / (double)unit(3);
    snprintf(S.size_text, sizeof S.size_text, v < 10 ? "%.2f" : v < 1000 ? "%.1f" : "%.0f", v);
}
static void size_set(uint64_t v) {
    if (v + (S.hi - S.lo) / 200 >= S.hi) v = S.hi;   /* near the end: exactly the end */
    if (v < S.lo) v = S.lo;
    if (v > S.hi) v = S.hi;
    S.size = v == S.hi || v == S.lo ? v : mib_down(v);
    if (S.size < S.lo) S.size = S.lo;
}
static bool size_from_text(void) {
    char b[48];
    snprintf(b, sizeof b, "%s", S.size_text);
    for (char *c = b; *c; c++) if (*c == ',') *c = '.';
    char *end;
    double v = strtod(b, &end);
    while (*end == ' ') end++;
    int p = 3;
    switch (tolower((unsigned char)*end)) { case 'm': p = 2; break; case 't': p = 4; break; case 'g': case 0: break; default: return false; }
    double bytes = v * (double)unit(p), slack = (double)unit(3) * 0.05;   /* the field shows one decimal place */
    if (end == b || !(bytes >= (double)S.lo - slack) || bytes > (double)S.hi + slack) return false;
    size_set((uint64_t)(bytes < 0 ? 0 : bytes));
    return true;
}

/* The bounds that the view knows. For a resize the engine gives better ones with its plan. */
static void size_bounds(void) {
    const DiskPartInfo *p = part_of(S.part);
    S.lo = S.hi = 0;
    if (S.op == DISK_OP_CREATE) {
        uint64_t a = mib_up(S.start), e = mib_down(S.start + S.length);
        S.start = a;
        S.length = S.hi = e > a ? e - a : 0;
        S.lo = S.hi < 64 * 1048576ull ? S.hi : 64 * 1048576ull;
        S.size = S.hi;
    } else if (S.op == DISK_OP_RESIZE && p) {
        uint64_t end = S.disk->usable_end, need = mib_up(p->used + p->used / 50 + 256 * 1048576ull);
        for (int i = 0; i < S.disk->n_parts; i++)
            if (S.disk->parts[i].start > p->start && S.disk->parts[i].start < end) end = S.disk->parts[i].start;
        S.lo = need < p->length ? need : p->length;
        S.hi = mib_down(end - p->start);
        if (S.hi < p->length) S.hi = p->length;
        S.size = p->length;
    } else if (S.op == DISK_OP_ALLOCATE) {
        const DiskPartInfo *g = part_of(S.from);
        S.hi = g ? mib_down(g->free - g->free / 10) : 0;
        S.lo = S.hi < 1073741824ull ? S.hi : 1073741824ull;
        S.size = mib_down(S.hi / 2) > S.lo ? mib_down(S.hi / 2) : S.lo;
    }
    size_to_text();
}

static bool gives(const DiskPartInfo *g) {   /* a partition that can give space */
    return g->kind == DISK_PART_DATA && g->has_space && !g->locked && !strcmp(g->fs, "NTFS") && g->free > 2 * GB_;
}

/* The new start of a move. 0: the start of the free space before it, 1: the end of the free space after it, 2: the next start at a full MiB.
 * 0: not possible. */
static uint64_t move_to(int where) {
    const DiskPartInfo *p = part_of(S.part);
    if (!p) return 0;
    uint64_t lo = S.disk->usable_start, hi = S.disk->usable_end, mib = 1048576, at[2] = { 0 };
    for (int i = 0; i < S.disk->n_parts; i++) {
        const DiskPartInfo *q = &S.disk->parts[i];
        if (q->start < p->start && q->start + q->length > lo) lo = q->start + q->length;
        if (q->start > p->start && q->start < hi) hi = q->start;
    }
    if (hi < p->start + p->length) return 0;
    if (where == 0) at[0] = mib_up(lo);
    else if (where == 1) at[0] = mib_down(hi - p->length);
    else if (p->start % mib) { at[0] = mib_down(p->start); at[1] = mib_up(p->start); }
    for (int i = 0; i < 2; i++) {
        uint64_t far = at[i] > p->start ? at[i] - p->start : p->start - at[i];
        if (at[i] >= lo && at[i] + p->length <= hi && far >= (where == 2 ? 16384 : mib) && (where != 0 || at[i] < p->start) && (where != 1 || at[i] > p->start)) return at[i];
    }
    return 0;
}

static bool sheet_open(DiskOp op) {
    char why[260];
    const DiskInfo *d = disk_now();
    const DiskSeg *g = seg_now();
    if (S.open) { S.hidden = false; return true; }
    if (op == DISK_OP_RESUME) {
        int at = -1;
        for (int i = 0; U.list && i < U.list->count; i++) if (is_left(&U.list->disks[i])) at = i;
        if (at < 0 || U.left.unreadable) {
            app_toast(!U.left_on ? "No disk job is unfinished." : U.left.unreadable ? "The record of the job can't be read." : "Connect the disk of the unfinished job first.");
            return false;
        }
        d = &U.list->disks[at];
        U.d = at;
        U.s = 0;
        U.show = 1;
        g = NULL;
        if (!U.can) { no_engine_text(why, sizeof why); app_toast("%s", why); return false; }
        if (dk_clone_runs() || dk_planned_runs()) { app_toast("Another disk job is running. Wait until it finishes."); return false; }
        if (in_use(d, why, sizeof why)) { app_toast("%s", why); return false; }
    } else if (!can(d, g, op, why, sizeof why)) { app_toast("%s", why); return false; }
    memset(&S, 0, sizeof S);
    S.disk = disk_info_copy(d);
    if (!S.disk) return false;
    S.open = true;
    S.op = op;
    S.part = S.from = -1;
    bool whole = op == DISK_OP_SETUP || op == DISK_OP_CLONE || op == DISK_OP_RESUME || op == DISK_OP_CONVERT;
    if (g && !whole) {
        S.start = g->start;
        S.length = g->length;
        for (int i = 0; g->part && i < S.disk->n_parts; i++) if (S.disk->parts[i].start == g->part->start) S.part = i;
    }
    const DiskPartInfo *p = part_of(S.part);
    const char *fs[8];
    int n = disk_filesystems(fs, 8);
    snprintf(S.fs, sizeof S.fs, "%s", n ? fs[0] : "");
    for (int i = 0; i < n; i++)
        if (p && op == DISK_OP_FORMAT && !strcmp(p->fs, fs[i])) snprintf(S.fs, sizeof S.fs, "%s", fs[i]);
        else if (d->removable && !strcmp(fs[i], "exFAT") && op != DISK_OP_FORMAT) snprintf(S.fs, sizeof S.fs, "exFAT");
    snprintf(S.style, sizeof S.style, "gpt");
    snprintf(S.letter, sizeof S.letter, "auto");
    if (p && (op == DISK_OP_FORMAT || op == DISK_OP_LABEL)) snprintf(S.label, sizeof S.label, "%s", p->label);
    if (p && op == DISK_OP_LETTER) {
        letter_of(p, S.letter, sizeof S.letter);
        if (!S.letter[0]) snprintf(S.letter, sizeof S.letter, "none");
        S.mount = !p->mount[0];
    }
    S.grow = true;
    S.encrypt = encrypt_next && op == DISK_OP_FORMAT;
    if (op == DISK_OP_ALLOCATE) {   /* first the partition next to it, then the one with the most space */
        uint64_t most = 0;
        for (int i = 0; i < S.disk->n_parts; i++) {
            const DiskPartInfo *o = &S.disk->parts[i];
            if (i != S.part && gives(o) && o->free > most) { most = o->free; S.from = i; }
        }
    }
    if (op == DISK_OP_MERGE) for (int i = 0; p && i < S.disk->n_parts; i++)          /* the next one */
        if (S.disk->parts[i].start > p->start && (S.from < 0 || S.disk->parts[i].start < S.disk->parts[S.from].start)) S.from = i;
    if (op == DISK_OP_CONVERT) snprintf(S.style, sizeof S.style, S.disk->style == DISK_MBR ? "gpt" : "mbr");
    if (op == DISK_OP_CONVERT_FS && p) snprintf(S.fs, sizeof S.fs, "%s", strcmp(p->fs, "NTFS") ? "NTFS" : "FAT32");
    if (op == DISK_OP_CLUSTER) S.cluster = 65536;
    if (op == DISK_OP_MOVE && p) S.to = move_to(0) ? move_to(0) : move_to(1);
    size_bounds();
    set_step(STEP_CHOOSE);
    U.menu = false;
    app_end_edit();
    return true;
}

static void request(DiskRequest *r) {
    memset(r, 0, sizeof *r);
    r->op = S.op;
    r->disk = S.disk;
    r->part = part_of(S.part);
    r->target = S.target;
    snprintf(r->fs, sizeof r->fs, "%s", S.fs);
    snprintf(r->label, sizeof r->label, "%s", S.label);
    snprintf(r->letter, sizeof r->letter, "%s", S.letter);
    snprintf(r->style, sizeof r->style, "%s", S.style);
    snprintf(r->file, sizeof r->file, "%s", S.file);
    r->offset = S.op == DISK_OP_MOVE ? S.to : mib_up(S.start);
    r->cluster = S.cluster;
    r->accept_loss = S.accept_loss;
    snprintf(r->stage, sizeof r->stage, "%s", S.stage);
    memcpy(r->folders, S.folders, sizeof r->folders);
    r->n_folders = S.n_folders;
    r->size = S.size;
    r->from = part_of(S.from) ? part_of(S.from)->number : 0;
    r->full = S.full;
    r->encrypt = S.op == DISK_OP_FORMAT && S.encrypt && strcmp(S.fs, "swap");
    r->password = r->encrypt ? S.pass : NULL;
    r->grow = S.grow;
    r->mount = S.mount;
}

static void end_with(bool good, const char *line) {
    disks_hist_job_end(S.log, good ? "done" : S.v.state == DISK_JOB_STOPPED ? "stopped" : "failed", line);
    S.log = 0;
    S.good = good;
    pass_wipe();
    snprintf(S.end, sizeof S.end, "%s", line);
    set_step(STEP_END);
    S.hidden = false;
    bare_announce(line, false);
}

static void plan_start(void) {
    DiskRequest r;
    request(&r);
    disk_info_free(S.after);
    S.after = disk_after(&r);
    S.error[0] = S.word[0] = 0;
    set_step(STEP_PLAN);
    if (!j_plan(&r)) end_with(false, "Couldn't check the disk. Nothing changed.");
    else S.rev = j_revision() - 1;
}

/* The disk that goes away in a clone is the target. In all other changes it is the disk of the sheet. */
static const DiskInfo *loss_disk(void) { return S.op == DISK_OP_CLONE && S.target ? S.target : S.disk; }

/* Seeds (ui_seeds.h) keep their content in files on other drives. The sheet tells when the erased drives have the last source of a seed,
 * and the helper of the seeds closes its files on the disks before a job. */
static void roots_find(void) {
    const DiskInfo *lose = loss_disk(), *all[2] = { S.disk, S.target };
    bool whole = S.op == DISK_OP_CLONE || S.op == DISK_OP_SETUP;
    wchar_t w[300];
    roots_free();
    S.seeds = 0;
    if (!S.disk) return;
    S.root = calloc((size_t)(S.disk->n_parts + (S.target ? S.target->n_parts : 0)) + 1, sizeof *S.root);
    for (int pass = S.v.loses_data ? 0 : 1; S.root && pass < 2; pass++) {          /* the erased ones first */
        for (int k = 0; k < 2; k++) for (int i = 0; all[k] && i < all[k]->n_parts; i++) {
            bool erased = S.v.loses_data && all[k] == lose && (whole || i == S.part);
            if (erased != (pass == 0) || !root_of(all[k]->parts[i].mount, w)) continue;
            if ((S.root[S.n_root] = w_dup(w)) != NULL) { S.n_root++; S.erased += erased; }
        }
    }
    if (S.erased && !sample()) S.seeds = ui_seeds_lost((const wchar_t *const *)S.root, S.erased);
#ifdef CONQUEROR_DEV_TOOLS
    if (S.erased && disks_sample_has("seeds")) S.seeds = 12;
#endif
}

/* After a job: the seeds learn that their sources are gone, or that the drive has a new letter. */
static void roots_done(bool changed) {
    if (sample() || !S.n_root) return;
    if (S.erased) ui_seeds_changed((const wchar_t *const *)S.root, S.erased, true);
    const DiskPartInfo *p = part_of(S.part);
    wchar_t was[300], now[300];
    char m[16];
    snprintf(m, sizeof m, "%s:", S.letter);
    if (changed && S.op == DISK_OP_LETTER && p && root_of(p->mount, was) && isalpha((unsigned char)S.letter[0]) && !S.letter[1] && root_of(m, now)) {
        if (!p->mount[2]) icons_moved(was, now);       /* a folder keeps the icon it was given. A drive in a folder keeps that place too */
        ui_seeds_moved(was, now);
    }
}

static void step_text(const DiskStep *s, char *out, size_t cap);
static void plain_step(char *out, size_t cap);
static void loss_text(char *out, size_t cap) {
    char name[400] = "";
    if (S.op != DISK_OP_CONVERT_FS) { dk_loss_text(loss_disk(), S.op == DISK_OP_CLONE || S.op == DISK_OP_SETUP ? NULL : part_of(S.part), out, cap); return; }
    if (part_of(S.part)) part_name(part_of(S.part), name, sizeof name);
    snprintf(out, cap, "What FAT32 can't keep on %s will be deleted: links, encrypted files, and files and folders with a name that FAT32 doesn't permit. There is no undo.", name);
}

static const char *op_glyph_title(char *out, size_t cap, uint32_t *glyph);

/* The row of the log before the first change, with the steps of the plan. */
static void log_begin(void) {
    char title[600], disk[400], line[700];
    uint32_t glyph;
    S.log = 0;
    if (sample()) return;
    op_glyph_title(title, sizeof title, &glyph);
    disk_name(S.disk, disk, sizeof disk);
    if (S.target) { size_t n = strlen(disk); snprintf(disk + n, sizeof disk - n, " to "); n += 4; if (n < sizeof disk) disk_name(S.target, disk + n, sizeof disk - n); }
    char saved[1300];
    dk_table_write(saved, sizeof saved);
    size_t cap = (size_t)(S.v.n_steps + 1) * sizeof line + sizeof saved, n = 0;
    char *all = malloc(cap);
    if (!all) return;
    all[0] = 0;
    for (int i = 0; i < (S.v.n_steps ? S.v.n_steps : 1); i++) {
        if (S.v.n_steps) step_text(&S.v.steps[i], line, sizeof line); else plain_step(line, sizeof line);
        n += (size_t)snprintf(all + n, cap - n, "%s%s", i ? "\n" : "", line);
    }
    snprintf(all + n, cap - n, "%s", saved);
    S.log = disks_hist_job_begin(disk, title, all);
    free(all);
}

static void apply(void) {
    char why[260];
    if (S.step != STEP_CONFIRM || !S.v.can_apply || !S.up || (S.v.loses_data && !disk_confirm_ok(loss_disk(), S.word))) return;
    if (in_use(S.disk, why, sizeof why) || (S.target && in_use(S.target, why, sizeof why))) { snprintf(S.error, sizeof S.error, "%s", why); return; }
    int at = U.list ? disk_find(U.list, S.disk) : -1;
    if (at < 0 || !disk_same(&U.list->disks[at], S.disk)) {
        end_with(false, "This isn't the disk that you chose. It changed or was replaced, so nothing was written. Refresh, then try again.");
        return;
    }
    set_step(STEP_RUN);
    log_begin();
    if (!sample() && S.op != DISK_OP_LABEL) ui_seeds_let_go((const wchar_t *const *)S.root, S.n_root);
    if (!j_apply()) { read_start(); end_with(false, "The disk job didn't start. Nothing changed."); }
}

static void done_text(char *out, size_t cap) {
    const DiskPartInfo *p = part_of(S.part);
    char part[400] = "", disk[160];
    if (p) part_name(p, part, sizeof part);
    disk_name(S.disk, disk, sizeof disk);
    switch (S.op) {
    case DISK_OP_FORMAT: snprintf(out, cap, "%s is formatted.", part); break;
    case DISK_OP_LABEL: snprintf(out, cap, S.label[0] ? "Renamed to \"%s\"." : "The name is gone.", S.label); break;
    case DISK_OP_LETTER:
#ifdef _WIN32
        if (!strcmp(S.letter, "none")) snprintf(out, cap, "The letter is gone.");
        else snprintf(out, cap, "The drive is now %s:.", S.letter);
#else
        snprintf(out, cap, S.mount ? "%s is mounted." : "%s is unmounted.", part);
#endif
        break;
    case DISK_OP_CREATE: snprintf(out, cap, "The partition is ready."); break;
    case DISK_OP_DELETE: snprintf(out, cap, "The partition is gone."); break;
    case DISK_OP_RESIZE: snprintf(out, cap, "%s has its new size.", part); break;
    case DISK_OP_SETUP: snprintf(out, cap, "%s is ready to use.", disk); break;
    case DISK_OP_ALLOCATE: snprintf(out, cap, "%s has more space.", part); break;
    case DISK_OP_CLONE: snprintf(out, cap, "The clone is ready."); break;
    case DISK_OP_RESTORE: snprintf(out, cap, "The image is restored."); break;
    case DISK_OP_MOVE: snprintf(out, cap, "%s is at its new place.", part); break;
    case DISK_OP_SPLIT: snprintf(out, cap, "The folders are on their own partition."); break;
    case DISK_OP_MERGE: snprintf(out, cap, "%s has the files and the space of both.", part); break;
    case DISK_OP_CLUSTER: snprintf(out, cap, "%s has its new cluster size.", part); break;
    case DISK_OP_CONVERT: snprintf(out, cap, "%s uses %s.", disk, !strcmp(S.style, "gpt") ? "GPT" : "MBR"); break;
    case DISK_OP_CONVERT_FS: snprintf(out, cap, "%s uses %s.", part, S.fs); break;
    case DISK_OP_REPAIR: snprintf(out, cap, "The file system of %s has no errors.", part); break;
    default: snprintf(out, cap, "The disk job is finished."); break;
    }
}

/* running: the job wrote already, so a text must not promise that nothing changed. The target of a clone is empty from its start on. */
static const char *known_check(const char *id);
const char *dk_code_text(const char *code, const char *check, bool running) {
    if (known_check(check)) {                       /* refused before the first change, also when the job ran already */
        static char out[sizeof S.end];
        snprintf(out, sizeof out, "%s Nothing changed.", known_check(check));
        return out;
    }
    static const struct { const char *code, *text; } late[] = {
        { "protocol", "Conqueror lost the connection to the disk job, so the result isn't known. Look at the disk before you use it." },
        { "identity", "The disk changed or was replaced, so the job stopped. Look at the disk before you use it." },
        { "check", "A check failed, so the job stopped. Look at the disk before you use it." },
        { "busy", "Another app used the disk, so the job stopped. Look at the disk before you use it." },
        { "locked", "A program uses the drive, or the drive is locked, so the job stopped. Look at the disk before you use it." },
        { "denied", "The system didn't allow a change, so the job stopped. Look at the disk before you use it." },
        { "unsupported", "The disk didn't accept a change, so the job stopped. Look at the disk before you use it." },
        { "io", "The disk couldn't read or write some data, so the job stopped. It may be failing, so copy your files from it." },
    };
    if (running) {
        static char out[sizeof S.end];
        const char *text = "The disk job failed. Look at the disk before you use it.";
        for (int i = 0; i < countof(late); i++) if (!strcmp(late[i].code, code)) text = late[i].text;
        snprintf(out, sizeof out, "%s%s", text, S.op == DISK_OP_CLONE ? " The disk that you cloned to can be empty now." : "");
        return out;
    }
    static const struct { const char *code, *text; } t[] = {
        { "cancelled", T_CANCELLED },
        { "identity", "This isn't the disk that you chose. It changed or was replaced, so nothing was written. Refresh, then try again." },
        { "busy", "Another app is using this disk. Close its files, then try again." },
        { "locked", "A program uses this drive, or the drive is locked. Close its files or unlock it, then try again." },
        { "check", "A check failed, so nothing changed." },
        { "denied", "The system didn't allow the change." },
        { "unsupported", "This disk can't do that." },
        { "io", "The disk couldn't read or write some data. It may be failing, so copy your files from it." },
    };
    for (int i = 0; i < countof(t); i++) if (!strcmp(t[i].code, code)) return t[i].text;
    return "Couldn't check the disk. Nothing changed.";
}

/* The state of the job, once in each frame. */
static void job_frame(void) {
    if (!S.open || (S.step != STEP_PLAN && S.step != STEP_RUN)) return;
    uint32_t rev = j_revision();
    if (rev == S.rev) return;
    S.rev = rev;
    disk_view_free(&S.v);
    j_view(&S.v);
    char line[260];
    DiskJobState st = S.v.state;
    if (st == DISK_JOB_FAILED) {
        read_start();
        S.quit_after = S.ask = false;
        if (S.step == STEP_RUN) roots_done(false);
        end_with(false, dk_code_text(S.v.code, S.v.check, S.step == STEP_RUN));
    } else if (S.step == STEP_PLAN && st == DISK_JOB_PLANNED) {
        if (S.op == DISK_OP_RESIZE && S.v.max) {   /* the engine knows the limits better */
            S.lo = S.v.min;
            S.hi = S.v.max;
        }
        roots_find();
        dk_table_forget();
        if (S.op != DISK_OP_LABEL && S.op != DISK_OP_LETTER && S.op != DISK_OP_REPAIR) { dk_table_read(S.disk); dk_table_read(S.target); }
        set_step(STEP_CONFIRM);
        bare_announce(S.v.can_apply ? "Check the plan, then confirm." : "This can't start.", false);
    } else if (S.step == STEP_PLAN && st == DISK_JOB_STOPPED) set_step(STEP_CHOOSE);
    else if (S.step == STEP_RUN && (st == DISK_JOB_DONE || st == DISK_JOB_STOPPED)) {
        bool quit = S.quit_after;
        read_start();
        shell_refresh_drives();
        roots_done(st == DISK_JOB_DONE);
        if (st == DISK_JOB_DONE) done_text(line, sizeof line);
        else snprintf(line, sizeof line, S.v.resumable ? "The job stopped. Continue it later in Disks." : "The job stopped before it was complete.");
        S.ask = S.quit_after = false;
        end_with(st == DISK_JOB_DONE, line);
        if (quit) { sheet_close(); ui_vedit_window_close(); }   /* the close of the window that waited for this */
        else if (st == DISK_JOB_DONE && !ui_disks_shown()) { app_toast("%s", line); sheet_close(); }
    }
}

/* ---- the parts of a sheet ------------------------------------------------------------------------------------------- */

BareBox dk_field_box(void) {
    return (BareBox){ .padding = 8, .radius = L.liquid ? 12.0f : 4.0f, .color = L.field, .border = 1, .border_color = L.field_border };
}
void dk_label(const char *s) { text(s, 12, L.muted, false); }

bool dk_chip(BareId id, const char *s, const char *name, bool on, bool enabled, float w) {
    BareState st = { 0 };
    bare_stack(.id = id, .width = w, .height = L.compact ? 26.0f : 30.0f, .pad = { 0, w > 0 ? 0.0f : 14.0f, 0, w > 0 ? 0.0f : 14.0f }, .align = BARE_CENTER, .justify = BARE_CENTER,
               .radius = L.liquid ? 10.0f : 4.0f, .color = on ? L.accent_soft : L.field, .border = 1, .border_color = on ? L.accent : BARE_CLEAR,
               .hover = { .color = on || !enabled ? on ? L.accent_soft : L.field : L.hover }, .focus = { .border_color = L.accent }, .focusable = enabled,
               .cursor = enabled ? BARE_CURSOR_DEFAULT : BARE_CURSOR_NOT_ALLOWED, .animate = L.fast,
               .a11y = { .role = BARE_ROLE_RADIO, .label = name, .checked = on, .disabled = !enabled }) {
        st = bare_this();
        text(s, L.font, enabled ? L.text : L.faint, on);
    }
    return enabled && (st.clicked || (st.focused && (bare_key_pressed(BARE_KEY_ENTER) || bare_key_pressed(BARE_KEY_SPACE))));
}

void dk_check(BareId id, const char *s, bool *on) {
    bare_row(.id = id, .width = BARE_GROW, .pad = { 5, 6, 5, 4 }, .gap = 10, .align = BARE_CENTER, .radius = L.liquid ? 9.0f : 4.0f, .hover = { .color = L.hover },
             .focus = { .border_color = L.accent }, .border = 1, .border_color = BARE_CLEAR, .focusable = true,
             .a11y = { .role = BARE_ROLE_CHECKBOX, .label = s, .checked = *on }) {
        BareState st = bare_this();
        if (st.clicked || (st.focused && bare_key_pressed(BARE_KEY_SPACE))) *on = !*on;
        bare_stack(.width = 17, .height = 17, .radius = 4, .align = BARE_CENTER, .justify = BARE_CENTER, .color = *on ? L.accent : BARE_CLEAR, .border = 1,
                   .border_color = *on ? L.accent : L.muted, .animate = L.fast) if (*on) ui_icon(IC_CHECK, 11, L.on_accent);
        text(s, L.font, L.text, false);
    }
}

/* A row of a list with one choice: a disk or a partition. */
bool dk_choice(BareId id, uint32_t glyph, const char *name, const char *note, bool on, bool enabled) {
    BareState st = { 0 };
    char all[700];
    snprintf(all, sizeof all, "%s, %s", name, note);
    bare_row(.id = id, .width = BARE_GROW, .height = 36, .pad = { 0, 12, 0, 12 }, .gap = 10, .align = BARE_CENTER, .radius = L.liquid ? 10.0f : 4.0f,
             .color = on ? L.accent_soft : L.field, .border = 1, .border_color = on ? L.accent : BARE_CLEAR, .hover = { .color = on ? L.accent_soft : enabled ? L.hover : L.field },
             .focus = { .border_color = L.accent }, .focusable = enabled, .cursor = enabled ? BARE_CURSOR_DEFAULT : BARE_CURSOR_NOT_ALLOWED,
             .a11y = { .role = BARE_ROLE_RADIO, .label = all, .checked = on, .disabled = !enabled }) {
        st = bare_this();
        ui_icon(glyph, 14, enabled ? on ? L.accent : L.text : L.faint);
        bare_row(.width = BARE_GROW, .clip = true) text(name, L.font, enabled ? L.text : L.faint, on);
        text(note, 12, enabled ? L.muted : L.faint, false);
    }
    return enabled && (st.clicked || (st.focused && (bare_key_pressed(BARE_KEY_ENTER) || bare_key_pressed(BARE_KEY_SPACE))));
}

/* The start button: it is red when data goes away, and it never looks like the default button. */
bool dk_start_button(BareId id, const char *s, bool danger, bool enabled) {
    BareColor c = danger ? L.danger : L.accent;
    BareState st = { 0 };
    bare_row(.id = id, .height = L.compact ? 26.0f : L.liquid ? 34.0f : 32.0f, .pad = { 0, 16, 0, 16 }, .align = BARE_CENTER,
             .radius = L.liquid ? 17.0f : 4.0f, .color = enabled ? alpha(c, L.dark ? 48 : 30) : L.field, .border = 1, .border_color = enabled ? c : BARE_CLEAR,
             .hover = { .color = enabled ? alpha(c, L.dark ? 84 : 58) : L.field }, .press = { .scale = enabled && L.liquid ? 0.96f : 0 }, .focusable = enabled,
             .focus = { .border_color = L.text }, .cursor = enabled ? BARE_CURSOR_DEFAULT : BARE_CURSOR_NOT_ALLOWED, .animate = L.fast,
             .a11y = { .role = BARE_ROLE_BUTTON, .label = s, .disabled = !enabled }) {
        st = bare_this();
        text(s, L.font, enabled ? L.text : L.faint, true);
    }
    return enabled && (st.clicked || (st.focused && bare_key_pressed(BARE_KEY_ENTER)));
}

/* The size on a bar: two neighbours with one edge between them. The user drags the edge. */
static void size_slider(void) {
    static bool drag;
    static float w = 480, grab;
    const DiskPartInfo *p = part_of(S.part), *g = part_of(S.from);
    bool space = S.op == DISK_OP_ALLOCATE;
    uint64_t base = space && p ? p->length : 0, total = space ? base + (g ? g->length : 0) : S.op == DISK_OP_CREATE ? S.length : S.hi;
    if (total < 1) return;
    char size[32], rest[32], value[96], name[400];
    size_text(S.size, size, sizeof size);
    uint64_t left = base + S.size, right = total > left ? total - left : 0;
    size_text(right, rest, sizeof rest);
    snprintf(value, sizeof value, "%s", size);
    float h = SLIDER_H, x = (float)((double)left / (double)total) * w;
    BareState st = { 0 };
    bare_stack(.id = BARE_ID("dk_slider"), .width = BARE_GROW, .height = h + 10, .radius = L.liquid ? 15.0f : 6.0f, .color = well(), .focusable = true,
               .border = 1, .border_color = BARE_CLEAR, .focus = { .border_color = L.accent }, .cursor = BARE_CURSOR_RESIZE_EW,
               .a11y = { .role = BARE_ROLE_SLIDER, .label = space ? "Space to add" : "Size", .value = value, .now = (float)((double)S.size / 1e9),
                         .min = (float)((double)S.lo / 1e9), .max = (float)((double)S.hi / 1e9), .help = "Left and Right change the size." }) {
        st = bare_this();
        if (st.rect.w > 60 && fabsf(st.rect.w - 10 - w) > 0.5f) { w = st.rect.w - 10; bare_wake(); }
        float lw = x - 3 < 4 ? 4 : x - 3, rw = w - x - 3;
        bare_stack(.position = BARE_ABSOLUTE, .x = 5, .y = 5, .width = lw, .height = h, .radius = L.liquid ? 12.0f : 4.0f, .clip = true, .color = space ? L.card : L.accent_soft,
                   .border = 1, .border_color = L.card_border, .passthrough = true) {
            uint64_t used = p && p->has_space ? p->used : 0;
            if (used) flat_fill(lw, h, (float)((double)used / (double)left), ui_fill_color((float)((double)used / (double)left)), 0);
            if (space) {   /* what the partition gets */
                float bx = (float)((double)base / (double)left) * lw;
                bare_box(.position = BARE_ABSOLUTE, .x = bx, .width = lw - bx, .height = h, .color = alpha(L.accent, 90), .passthrough = true);
            }
            if (S.op == DISK_OP_CREATE) snprintf(name, sizeof name, "New partition");
            else if (p) part_name(p, name, sizeof name);
            char all[32];
            size_text(left, all, sizeof all);
            if (lw > 70) bare_column(.width = lw, .height = h, .pad = { 0, 10, 4, 12 }, .gap = 2, .justify = BARE_CENTER, .clip = true, .passthrough = true) {
                text(name, 12.5f, L.text, true);
                text(all, 11.5f, L.muted, false);
            }
        }
        if (rw > 2) bare_column(.position = BARE_ABSOLUTE, .x = x + 8, .y = 5, .width = rw, .height = h, .radius = L.liquid ? 12.0f : 4.0f, .clip = true, .color = space ? L.card : BARE_CLEAR,
                    .border = 1, .border_color = space ? L.card_border : BARE_CLEAR, .pad = { 0, 10, 4, 12 }, .gap = 2, .justify = BARE_CENTER, .passthrough = true) {
            if (space && g) part_name(g, name, sizeof name); else snprintf(name, sizeof name, "Unallocated");
            if (rw > 70) { text(name, 12.5f, space ? L.text : L.muted, space); text(rest, 11.5f, L.muted, false); }
        }
        float gx = x - 3 < 0 ? 0 : x > w - 3 ? w - 6 : x - 3;
        bare_box(.position = BARE_ABSOLUTE, .x = gx + 5, .y = 11, .width = 6, .height = h - 12, .radius = 3, .color = L.accent, .passthrough = true);
    }
    uint64_t was = S.size, step = S.hi - S.lo > 200 * GB_ ? GB_ : (S.hi - S.lo) / 200;
    if (step < 1048576) step = 1048576;
    if (!st.pressed) drag = false;
    else {
        float m = bare_mouse().x - st.rect.x - 5;
        if (!drag) { drag = true; grab = fabsf(m - x) < 14 ? m - x : 0; }
        double at = (double)(m - grab) / (double)w * (double)total - (double)base;
        size_set(at < 0 ? 0 : (uint64_t)at);
    }
    if (st.focused) {
        if (bare_key_pressed(BARE_KEY_RIGHT) || bare_key_pressed(BARE_KEY_UP)) S.size = S.size + step > S.hi ? S.hi : S.size + step;
        if (bare_key_pressed(BARE_KEY_LEFT) || bare_key_pressed(BARE_KEY_DOWN)) S.size = S.size < S.lo + step ? S.lo : S.size - step;
        if (bare_key_pressed(BARE_KEY_PAGE_UP)) S.size = S.size + step * 10 > S.hi ? S.hi : S.size + step * 10;
        if (bare_key_pressed(BARE_KEY_PAGE_DOWN)) S.size = S.size < S.lo + step * 10 ? S.lo : S.size - step * 10;
        if (bare_key_pressed(BARE_KEY_HOME)) S.size = S.lo;
        if (bare_key_pressed(BARE_KEY_END)) S.size = S.hi;
    }
    float to;
    if (bare_a11y_value(BARE_ID("dk_slider"), &to)) size_set(to < 0 ? 0 : (uint64_t)((double)to * 1e9));
    if (S.size != was) { size_to_text(); S.error[0] = 0; }
}

/* True when Enter was pressed in the field. */
static bool size_field(void) {
    BareBox box = field_box();
    char lo[32], hi[32], line[120];
    bool enter = false;
    size_text(S.lo, lo, sizeof lo);
    size_text(S.hi, hi, sizeof hi);
    size_slider();
    bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER) {
        text(S.op == DISK_OP_ALLOCATE ? "Add" : "Size", L.font, L.text, false);
        BareState f = bare_input(S.size_text, sizeof S.size_text, .id = BARE_ID("dk_size"), .style = &box, .width = 96, .caret = L.accent, .label = "Size in GB");
        text("GB", L.font, L.text, false);
        if (f.changed) {
            S.error[0] = 0;
            if (!size_from_text()) snprintf(S.error, sizeof S.error, "Enter a size from %s to %s.", lo, hi);
        }
        enter = f.submitted;
        snprintf(line, sizeof line, "From %s to %s", lo, hi);
        text(line, 12, L.muted, false);
    }
    return enter;
}

static void fs_chips(uint64_t size) {
    const char *fs[8];
    int n = disk_filesystems(fs, 8);
    label("File system");
    bare_row(.gap = 8, .a11y = { .role = BARE_ROLE_GROUP, .label = "File system" })
        for (int i = 0; i < n; i++) {
            if (S.op == DISK_OP_SETUP && !strcmp(fs[i], "swap")) continue;
            bool fits = disk_fs_fits(fs[i], size);
            if (!fits && !strcmp(S.fs, fs[i])) snprintf(S.fs, sizeof S.fs, "%s", fs[0]);
            if (chip(BARE_IDI("dk_fs", (uint32_t)i), fs[i], fs[i], !strcmp(S.fs, fs[i]), fits, 0)) snprintf(S.fs, sizeof S.fs, "%s", fs[i]);
        }
    static const struct { const char *fs, *note; } notes[] = {
        { "NTFS", "For disks that stay with Windows." }, { "exFAT", "Works with Windows, macOS, Linux, cameras and TVs." },
        { "FAT32", "For old devices. Files can't be larger than 4 GB." }, { "ext4", "For disks that stay with Linux." },
        { "btrfs", "For disks that stay with Linux." }, { "xfs", "For disks that stay with Linux." },
        { "f2fs", "For memory cards and SSDs that stay with Linux." }, { "swap", "Linux moves memory there when it is full. It holds no files." } };
    for (int i = 0; i < countof(notes); i++) if (!strcmp(S.fs, notes[i].fs)) label(notes[i].note);
}

static bool name_field(void) {
    BareBox box = field_box();
    label("Name");
    if (S.focus) { S.focus = false; bare_focus(BARE_ID("dk_name")); bare_edit(BARE_ID("dk_name"), BARE_EDIT_SELECT_ALL); }
    BareState f = bare_input(S.label, sizeof S.label, .id = BARE_ID("dk_name"), .style = &box, .width = BARE_GROW, .caret = L.accent, .placeholder = "No name", .label = "Name");
    if (f.changed) S.error[0] = 0;
    return f.submitted;
}

static uint32_t letters_used(void) {
    uint32_t m = plat_drive_mask() | 3;    /* A: and B: are for old disks */
    if (sample()) m = 3;
    for (int i = 0; U.list && i < U.list->count; i++)
        for (int k = 0; k < U.list->disks[i].n_parts; k++) {
            char c[8];
            letter_of(&U.list->disks[i].parts[k], c, sizeof c);
            if (c[0]) m |= 1u << (c[0] - 'A');
        }
    return m;
}

static void letter_grid(bool automatic) {
#ifdef _WIN32
    char own[8] = "";
    if (part_of(S.part)) letter_of(part_of(S.part), own, sizeof own);
    uint32_t used = letters_used();
    label("Letter");
    bare_row(.gap = 8) {
        if (automatic && chip(BARE_ID("dk_auto"), "Choose for me", "Choose the letter for me", !strcmp(S.letter, "auto"), true, 0)) snprintf(S.letter, sizeof S.letter, "auto");
        if (chip(BARE_ID("dk_none"), "No letter", "No letter", !strcmp(S.letter, "none"), true, 0)) snprintf(S.letter, sizeof S.letter, "none");
    }
    char row = 'C';
    while (row <= 'Z') bare_row(.gap = 6) {
        for (int k = 0; k < 12 && row <= 'Z'; k++, row++) {
            char s[3] = { row, ':', 0 };
            bool on = S.letter[0] == row && !S.letter[1], mine = own[0] == row && S.op != DISK_OP_SPLIT;
            if (chip(BARE_IDI("dk_letter", (uint32_t)row), s, s, on, mine || !(used & (1u << (row - 'A'))), 38)) { S.letter[0] = row; S.letter[1] = 0; }
        }
    }
    if (!strcmp(S.letter, "none")) label("Without a letter, the drive doesn't show in " W_PC ".");
#else
    (void)automatic; (void)letters_used;
    dk_check(BARE_ID("dk_mount"), "Mount it, so it shows in the sidebar", &S.mount);
#endif
}

/* The cluster sizes for this file system. automatic: with the choice of Windows. */
static void cluster_chips(const DiskPartInfo *p, bool automatic) {
    static const uint32_t size[] = { 0, 4096, 8192, 16384, 32768, 65536 };
    static const char *const names[] = { "Automatic", "4 KB", "8 KB", "16 KB", "32 KB", "64 KB" };
    const char *fs = automatic ? S.fs : "NTFS";
    if (automatic && !disk_cluster_ok(fs, p ? p->length : 0, S.disk->sector, S.cluster)) S.cluster = 0;
    bare_column(.width = BARE_GROW, .gap = 6) {
        label("Cluster size");
        bare_row(.gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = "Cluster size" })
            for (int i = automatic ? 0 : 1; i < countof(size); i++)
                if (chip(BARE_IDI("dk_cl", (uint32_t)i), names[i], names[i], S.cluster == size[i], p && disk_cluster_ok(fs, p->length, S.disk->sector, size[i]), 0)) S.cluster = size[i];
    }
}
/* The empty folder on another drive that holds the files while the partition gets a new file system. */
static void stage_field(void) {
    label("Folder for the files meanwhile");
    bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER) {
        bare_row(.width = BARE_GROW, .clip = true) text(S.stage[0] ? S.stage : "No folder yet", L.font, S.stage[0] ? L.text : L.faint, false);
        if (ui_button(BARE_ID("dk_stage"), IC_FOLDER, "Choose folder" ELL, true, !S.stage[0]).clicked) {
            wchar_t w[ADDR_MAX];
            if (sample()) snprintf(S.stage, sizeof S.stage, "D:%cStage", PLAT_SEPC);
            else if (shell_pick_folder(NULL, w, ADDR_MAX)) u8_from_w(S.stage, sizeof S.stage, w, -1);
            S.error[0] = 0;
        }
    }
    para("An empty folder on another drive, with space for all files. Conqueror removes it at the end.", L.muted);
}
/* A folder in the root of the drive. */
static void folder_add(const DiskPartInfo *p) {
    wchar_t w[ADDR_MAX];
    char path[1200];
    if (sample()) snprintf(path, sizeof path, "%c:%c%s", p->mount[0], PLAT_SEPC, S.n_folders ? "Old projects" : "Photos");
    else if (!shell_pick_folder(NULL, w, ADDR_MAX)) return;
    else u8_from_w(path, sizeof path, w, -1);
    char own[sizeof S.folders[0]];
    S.error[0] = 0;
    if (!p || !disk_root_folder(p->mount, path, own, sizeof own)) {
        snprintf(S.error, sizeof S.error, "Choose a folder directly on this drive, not inside another folder.");
        return;
    }
    for (int i = 0; i < S.n_folders; i++) if (!strcmp(S.folders[i], own)) return;
    snprintf(S.folders[S.n_folders++], sizeof S.folders[0], "%s", own);
}

#ifndef _WIN32
static bool pass_field(const char *id, const char *name, char *buf, size_t cap) {
    BareBox box = field_box();
    label(name);
    BareState f = bare_input(buf, cap, .id = bare_id(id), .style = &box, .width = BARE_GROW, .caret = L.accent, .label = name, .password = true);
    if (f.changed) S.error[0] = 0;
    return f.submitted;
}
/* The choice "Encrypt with a password" of the Format sheet, with its two fields. true: Enter in a field. */
static bool encrypt_fields(void) {
    bool enter = false;
    dk_check(BARE_ID("dk_crypt"), "Encrypt with a password", &S.encrypt);
    if (S.encrypt) {
        enter |= pass_field("dk_pass", "Password", S.pass, sizeof S.pass);
        enter |= pass_field("dk_again", "Again", S.again, sizeof S.again);
        para("Windows can't open this drive. A lost password can't be replaced, so nobody can open the drive again.", L.warn);
    }
    return enter;
}
#endif

static bool choose_body(void) {   /* true: Enter in a field, as Continue */
    const DiskPartInfo *p = part_of(S.part);
    char name[400] = "", disk[160], line[700], a[80];
    bool enter = false;
    if (p) part_name(p, name, sizeof name);
    disk_name(S.disk, disk, sizeof disk);
    switch (S.op) {
    case DISK_OP_FORMAT:
        fs_chips(p ? p->length : 0);
        enter = name_field();
#ifdef _WIN32
        cluster_chips(p, true);
#endif
        dk_check(BARE_ID("dk_full"), "Check the whole disk for bad sectors (slower)", &S.full);
#ifndef _WIN32
        if (strcmp(S.fs, "swap")) enter |= encrypt_fields();
#endif
        break;
    case DISK_OP_LABEL: enter = name_field(); break;
    case DISK_OP_LETTER:
#ifdef _WIN32
        letter_grid(false);
#else
        para(S.mount ? "Makes the files of this partition available." : "The files aren't available until you mount it again.", L.text);
#endif
        break;
    case DISK_OP_CREATE:
        enter = size_field();
        fs_chips(S.size);
        enter |= name_field();
        letter_grid(true);
        break;
    case DISK_OP_DELETE: para("Deletes the partition and erases everything on it. Its space becomes unallocated.", L.text); break;
    case DISK_OP_RESIZE:
        enter = size_field();
        if (p && S.hi <= p->length) label("It has no space after it to grow into.");
        else label("The rest becomes unallocated space.");
        if (p && (S.disk->bus == DISK_BUS_NVME || S.disk->health.wear_percent >= 0)) {      /* space that the SSD can use for itself (feature 152) */
            uint64_t keep = S.disk->size / 10, now = S.hi > S.size ? S.hi - S.size : 0;
            bool fits = S.hi > keep && S.hi - keep >= S.lo;
            if (chip(BARE_ID("dk_spare"), "Leave 10% for the SSD", "Leave 10% for the SSD", fits && now >= keep && now < keep + keep / 10, fits, 0)) { size_set(S.hi - keep); size_to_text(); S.error[0] = 0; }
            label(fits ? "Free space helps an SSD stay fast and last longer when the drive is almost full." : "The drive has too many files to leave 10% free.");
        }
        break;
    case DISK_OP_SETUP:
        para("Makes one empty partition on the whole disk.", L.text);
        label("Layout");
        bare_row(.gap = 8, .a11y = { .role = BARE_ROLE_GROUP, .label = "Layout" }) {
            if (chip(BARE_ID("dk_gpt"), "GPT", "GPT", !strcmp(S.style, "gpt"), true, 0)) snprintf(S.style, sizeof S.style, "gpt");
            if (chip(BARE_ID("dk_mbr"), "MBR", "MBR", !strcmp(S.style, "mbr"), S.disk->size <= 2199023255552ull, 0)) snprintf(S.style, sizeof S.style, "mbr");
        }
        label(!strcmp(S.style, "gpt") ? "For PCs of the last ten years." : "For older PCs and devices, up to 2 TB.");
        fs_chips(S.disk->size);
        enter = name_field();
        break;
    case DISK_OP_ALLOCATE:
        label("Take the space from");
        for (int i = 0; i < S.disk->n_parts; i++) {
            const DiskPartInfo *g = &S.disk->parts[i];
            if (i == S.part || g->kind != DISK_PART_DATA) continue;
            part_name(g, name, sizeof name);
            size_text(g->free, a, sizeof a);
            snprintf(line, sizeof line, gives(g) ? "%s free" : "No space to give", a);
            if (choice(BARE_IDI("dk_from", (uint32_t)i), IC_DRIVE, name, line, i == S.from, gives(g))) { S.from = i; size_bounds(); }
        }
        if (part_of(S.from)) enter = size_field();
        label("Only empty space moves. Your files stay, but some of them move to a new place on the disk.");
        break;
    case DISK_OP_MOVE: {
        static const struct { const char *name, *line; } t[] = { { "To the front", "The free space goes behind it" }, { "To the end", "The free space goes in front of it" }, { "To a clean start", "Faster on many SSDs" } };
        label("Move the partition");
        for (int i = 0; i < countof(t); i++) {
            uint64_t to = move_to(i);
            if (i == 2 && !to) continue;
            if (choice(BARE_IDI("dk_move", (uint32_t)i), IC_DRIVE, t[i].name, to ? t[i].line : "No free space there", to && S.to == to, to != 0)) S.to = to;
        }
        para("All its files move with it. For a large partition this takes hours.", L.muted);
        break;
    }
    case DISK_OP_SPLIT:
        para("The folders that you choose move to a new partition behind this one.", L.text);
        label("Folders");
        for (int i = 0; i < S.n_folders; i++) bare_row(.width = BARE_GROW, .gap = 9, .align = BARE_CENTER) {
            ui_icon(IC_FOLDER, 15, L.accent);
            bare_row(.width = BARE_GROW, .clip = true) text(S.folders[i], L.font, L.text, false);
            snprintf(line, sizeof line, "Remove %s", S.folders[i]);
            if (ui_button(BARE_IDI("dk_unfold", (uint32_t)i), IC_CLOSE, "Remove", true, false).clicked) {
                memmove(S.folders[i], S.folders[i + 1], sizeof S.folders[0] * (size_t)(S.n_folders - i - 1));
                S.n_folders--;
            }
        }
        bare_row(.width = BARE_GROW) if (ui_button(BARE_ID("dk_fold"), IC_ADD, "Add folder" ELL, S.n_folders < DISK_FOLDERS, !S.n_folders).clicked) folder_add(p);
        enter = name_field();
        letter_grid(true);
        break;
    case DISK_OP_MERGE: {
        char from[400] = "";
        if (part_of(S.from)) part_name(part_of(S.from), from, sizeof from);
        snprintf(line, sizeof line, "%s gets the files and the space of %s.", name, from);
        para(line, L.text);
        snprintf(line, sizeof line, "The files of %s go into a new folder. Its letter goes away.", from);
        para(line, L.muted);
        break;
    }
    case DISK_OP_CLUSTER:
        cluster_chips(p, false);
        para("Large clusters suit large files. Small clusters waste less space with many small files.", L.muted);
        stage_field();
        break;
    case DISK_OP_CONVERT:
        if (!strcmp(S.style, "gpt")) para(S.disk->system ? "Changes the disk of Windows from MBR to GPT. Then set the firmware of the PC to UEFI, or Windows doesn't start." :
                                          "Changes the disk from MBR to GPT. All partitions and files stay.", L.text);
        else para("Changes the disk from GPT to MBR. All partitions and files stay. A PC can't start from it in UEFI mode.", L.text);
        break;
    case DISK_OP_CONVERT_FS:
        snprintf(line, sizeof line, "Changes %s from %s to %s and keeps the files.", name, p ? p->fs : "", S.fs);
        para(line, L.text);
        if (!strcmp(S.fs, "FAT32")) {
            stage_field();
            dk_check(BARE_ID("dk_lose"), "Leave out what FAT32 can't keep", &S.accept_loss);
            para("This deletes links, encrypted files, and files and folders with a name that FAT32 doesn't permit. It also removes permissions and hidden streams.", L.muted);
            para("A file of 4 GB or more stops the change.", L.muted);
        } else label("Windows does this. It can't go back without another drive.");
        break;
    case DISK_OP_REPAIR:
        snprintf(line, sizeof line, W_OS " looks for errors in the file system of %s and corrects them.", name);
        para(line, L.text);
#ifdef _WIN32
        para("The drive isn't available meanwhile. Damaged files can end up in a folder with the name found.000.", L.muted);
#else
        /* the programs for FAT and exFAT have no such folder */
        para(p && (!strncmp(p->fs, "ext", 3) || !strcmp(p->fs, "xfs")) ? "The drive isn't available meanwhile. Damaged files can end up in a folder with the name lost+found."
                                                                       : "The drive isn't available meanwhile. Damaged files can get new names.", L.muted);
#endif
        break;
    case DISK_OP_CLONE: {
        label("Clone to");
        int others = 0;
        for (int i = 0; U.list && i < U.list->count; i++) {
            const DiskInfo *o = &U.list->disks[i];
            if (disk_find(U.list, S.disk) == i) continue;
            others++;
            char on[160], why[260] = "";
            disk_name(o, on, sizeof on);
            size_text(o->size, a, sizeof a);
            DiskWhyNot w = o->error ? DISK_NOT_STYLE : disk_can(o, NULL, DISK_OP_SETUP);
            if (o->error) snprintf(why, sizeof why, "Couldn't read this disk");
            else if (o->system) snprintf(why, sizeof why, "This PC runs from it");
            else if (o->size < S.disk->size && !S.disk->n_parts) snprintf(why, sizeof why, "Too small");
            else if (o->read_only) snprintf(why, sizeof why, "Read-only");
            else if (is_left(o)) snprintf(why, sizeof why, "A job on it didn't finish");
            else if (planned(o)) snprintf(why, sizeof why, "It has planned changes");      /* the list shows it as it will be */
            else if (w != DISK_CAN) snprintf(why, sizeof why, "Can't be a clone");
            else {   /* the last partition must fit */
                const DiskPartInfo *last = S.disk->n_parts ? &S.disk->parts[S.disk->n_parts - 1] : NULL;
                if (last && last->start + last->length > o->usable_end) snprintf(why, sizeof why, "Too small");
            }
            snprintf(line, sizeof line, "%s%s%s", a, why[0] ? DOT : "", why);
            bool sel = S.target && !strcmp(S.target->serial, o->serial) && S.target->number == o->number;
            if (choice(BARE_IDI("dk_to", (uint32_t)i), o->bus == DISK_BUS_USB ? IC_USB : IC_DRIVE, on, line, sel, !why[0])) {
                disk_info_free(S.target);
                S.target = disk_info_copy(o);
                S.error[0] = 0;
            }
        }
        if (!others) para("Connect a second disk to clone to.", L.text);
        dk_check(BARE_ID("dk_grow"), "Use all the space of the new disk", &S.grow);
        break;
    }
    case DISK_OP_RESTORE: {
        if (p) snprintf(line, sizeof line, "Puts the content of an image on %s and erases what is there now.", name);
        else snprintf(line, sizeof line, "Makes a partition from an image in the unallocated space.");
        para(line, L.text);
        label("Image");
        bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER) {
            bare_row(.width = BARE_GROW, .clip = true) text(S.file[0] ? S.file : "No image yet", L.font, S.file[0] ? L.text : L.faint, false);
            if (ui_button(BARE_ID("dk_file"), IC_FOLDER, S.file[0] ? "Change" : "Choose an image", true, false).clicked) {
                static const PlatFileType types[] = { { L"Disk image", L"*.pmimg" }, { L"All files", L"*.*" } };
                wchar_t w[ADDR_MAX];
                if (picker_one(NULL, false, L"Choose an image", types, 2, w, ADDR_MAX)) { u8_from_w(S.file, sizeof S.file, w, -1); S.error[0] = 0; }
            }
        }
        break;
    }
    default:
        para("The last job stopped before it finished. It continues from the place where it stopped, and your files stay.", L.text);
        left_amount(a, sizeof a);
        if (a[0]) { snprintf(line, sizeof line, "Finished before it stopped: %s", a); label(line); }
        break;
    }
    return enter;
}

/* Continue of the step Choose. */
static void choose_next(bool later) {      /* later: into the list of planned changes */
    const char *e = NULL;
    char b[260];
    const DiskPartInfo *p = part_of(S.part);
    bool named = S.op == DISK_OP_FORMAT || S.op == DISK_OP_LABEL || S.op == DISK_OP_CREATE || S.op == DISK_OP_SETUP;
    if (named && !disk_label_ok(S.op == DISK_OP_LABEL && p ? p->fs : S.fs, S.label)) {
        snprintf(b, sizeof b, "The name is too long, or it has a character that %s doesn't permit.", S.op == DISK_OP_LABEL && p ? p->fs : S.fs);
        e = b;
    }
    if (S.op == DISK_OP_CREATE || S.op == DISK_OP_RESIZE || S.op == DISK_OP_ALLOCATE) {
        if (!size_from_text()) {
            char lo[32], hi[32];
            size_text(S.lo, lo, sizeof lo);
            size_text(S.hi, hi, sizeof hi);
            snprintf(b, sizeof b, "Enter a size from %s to %s.", lo, hi);
            e = b;
        }
    }
    if (S.op == DISK_OP_FORMAT && S.encrypt && strcmp(S.fs, "swap")) {
        if (strcmp(S.pass, S.again)) e = "The passwords are different.";
        else if (!disk_password_ok(S.pass)) e = "Use a password of at least 8 characters.";
        else if (later) e = "A format with a password can't wait in the list. Run or clear the list first.";
    }
    if (S.op == DISK_OP_CLONE && !S.target) e = "Choose the disk to clone to.";
    if (S.op == DISK_OP_RESTORE && !S.file[0]) e = "Choose an image.";
    if (S.op == DISK_OP_SPLIT && !disk_label_ok("NTFS", S.label)) e = "The name is too long, or it has a character that NTFS doesn't permit.";
    if (S.stage[0] && p && (S.stage[0] | 32) == (p->mount[0] | 32)) e = "Choose a folder on another drive.";
    else if (S.stage[0] && strlen(S.stage) < 4) e = "Choose a folder, not a full drive.";
    if (!e && S.op > DISK_OP_RESUME) {
        DiskRequest r;
        request(&r);
        DiskInfo *after = disk_after(&r);
        if (!after) e = "This change isn't possible here.";
        disk_info_free(after);
    }
    if (e) { snprintf(S.error, sizeof S.error, "%s", e); return; }
    if (later) {
        DiskRequest r;
        request(&r);
        if (dk_planned()->n >= DISK_QUEUE_MAX) snprintf(S.error, sizeof S.error, "The list is full. Run it first.");
        else if (!dk_planned_add(&r)) snprintf(S.error, sizeof S.error, "This change isn't possible here.");
        else sheet_close();
        return;
    }
    plan_start();
}
static bool choose_ready(void) {
    if (S.error[0]) return false;
    if (S.op == DISK_OP_CLONE) return S.target != NULL;
    if (S.op == DISK_OP_RESTORE) return S.file[0] != 0;
    if (S.op == DISK_OP_RESIZE) return part_of(S.part) && S.size != part_of(S.part)->length;
    if (S.op == DISK_OP_ALLOCATE) return S.size > 0;
    if (S.op == DISK_OP_MOVE) return S.to != 0;
    if (S.op == DISK_OP_SPLIT) return S.n_folders > 0;
    if (S.op == DISK_OP_CLUSTER || (S.op == DISK_OP_CONVERT_FS && !strcmp(S.fs, "FAT32"))) return S.stage[0] != 0;
    if (S.op == DISK_OP_LETTER) {
        char own[8] = "";
        if (part_of(S.part)) letter_of(part_of(S.part), own, sizeof own);
        return !own[0] ? strcmp(S.letter, "none") != 0 || PLAT_SEPC == '/' : strcmp(own, S.letter) != 0;
    }
    return true;
}

/* ---- the texts of a plan ---- */

static const struct { const char *id, *text; } check_texts[] = {
    { "size", "The size isn't possible here." },
    { "fit", "There isn't enough space for this." }, { "room", "There isn't enough space for this." }, { "position", "There isn't enough space for this." },
    { "slot", "The disk has no place for one more partition." },
    { "part", "This partition can't change in this way." }, { "parts", "This partition can't change in this way." }, { "type", "This partition can't change in this way." },
#ifdef _WIN32
    { "fs", "This works only with NTFS." },
#endif
    { "donor_fs", "This works only with NTFS." }, { "target_fs", "This works only with NTFS." },
    { "label", "The name isn't possible." }, { "letter", "Another drive uses this letter." },
#ifdef _WIN32
    { "bitlocker", "BitLocker protects this drive. Unlock it or turn BitLocker off first." },
#endif
    { "system", "Windows runs from this partition." }, { "windows", "Windows runs from this partition." },
    { "boot_esp", "This PC starts from this partition." }, { "esp", "This PC starts from this partition." },
    { "msr", "Windows needs this partition." }, { "recovery", "Windows needs this partition." },
    { "winre", "Windows recovery is on this partition. It's off during the move." },
    { "moving", "A job on this partition didn't finish. Continue it first." },
    { "pagefile", "Windows keeps its page file on this drive. Move it to another drive in the Windows settings, then restart." },
    { "pagefile_sys", "Windows keeps its page file on this drive. Move it to another drive in the Windows settings, then restart." },
    { "swapfile", "Windows keeps its page file on this drive. Move it to another drive in the Windows settings, then restart." },
    { "blocker_pagefile", "Windows keeps its page file on this drive. Move it to another drive in the Windows settings, then restart." },
    { "hibernation", "The hibernation file is in the way. Turn off hibernation, then try again." },
    { "blocker_hibernation", "The hibernation file is in the way. Turn off hibernation, then try again." },
    { "preos_hibernation", "The hibernation file is in the way. Turn off hibernation, then try again." },
    { "blocker_shadow", "Restore points are in the way. Delete them in System Protection, then try again." },
    { "blocker_other", "A file that can't move is in the way, so the partition can't get smaller." },
    { "shrink_offline", "A file that can't move is in the way, so the partition can't get smaller." },
    { "shrink", "The partition can't get that small." }, { "donor_room", "The partition can't get that small." },
    { "extend", "The partition can't get that large." }, { "grow", "The partition can't get that large." },
    { "volume", "The drive isn't ready. Close the files that are open on it." },
    { "flags", "Windows can't read the details of this partition." },
    { "same_disk", "Choose a different disk." }, { "sector_size", "The two disks have different sector sizes." },
    { "source", "The source can't be read." }, { "commit", "The new partition shows up only after the copy is complete." },
    { "out_on_source", "The image can't be on the partition that it copies." }, { "dest_space", "There isn't enough space for the image." },
    { "base", "Parts of this image are missing or damaged." }, { "chain", "Parts of this image are missing or damaged." },
    { "guid", "A copy of this disk is already connected." }, { "style", "The layout of the disk doesn't permit this." },
    { "contents", "The disk is part of a group that the system manages." },
    { "battery", "The battery is low. Connect the charger first." }, { "power", "The battery is low. Connect the charger first." },
    { "full", "Windows can't check this type of disk for bad sectors. Turn off that option." },
    { "mounted", "Another app is using this drive. Close its files first." }, { "busy", "Another app is using this drive. Close its files first." },
    { "unreadable", "The disk has an area that can't be read." },
    { "in_use", "A file is open on a partition that must move. Close the apps that use it." },
    { "move_fs", "A partition between these two can't move, because it doesn't use NTFS." },
    { "length", "A partition has an uneven size. Make it a little smaller or larger first." },
    { "errors", "The file system has errors. The repair corrects them." }, { "cleanup", "The file system has small leftovers. The repair removes them." },
    { "identity", "The disk doesn't have a clear identity." }, { "serial", "The disk doesn't have a clear identity." },
};

static const char *known_check(const char *id) {
    for (int i = 0; i < countof(check_texts); i++) if (!strcmp(check_texts[i].id, id)) return check_texts[i].text;
    return NULL;
}

/* The text of a check. false: an id that the view does not know, so *out has the text of the engine. */
bool dk_check_text(const DiskCheck *c, const char **out) {
    *out = known_check(c->id);
    if (*out) return true;
    *out = c->detail && c->detail[0] ? c->detail : c->id;
    return false;
}

static void step_text(const DiskStep *s, char *out, size_t cap) {
    char name[400] = "the partition", a[32], b[32];
    for (int i = 0; i < S.disk->n_parts; i++) if (S.disk->parts[i].number == s->partition) part_name(&S.disk->parts[i], name, sizeof name);
    size_text(s->from, a, sizeof a);
    size_text(s->to, b, sizeof b);
    const char *k = s->kind;
    if (!strcmp(k, "shrink") || !strcmp(k, "extend") || !strcmp(k, "resize")) {
        bool less = s->to < s->from;
        if (s->from && s->to) snprintf(out, cap, "Make %s %s, from %s to %s", name, less ? "smaller" : "larger", a, b);
        else snprintf(out, cap, "Make %s %s", name, !strcmp(k, "shrink") ? "smaller" : !strcmp(k, "extend") ? "larger" : "a different size");
    } else if (!strcmp(k, "move")) {
        size_text(s->to > s->from ? s->to - s->from : s->from - s->to, a, sizeof a);
        snprintf(out, cap, "Move %s by %s, with its files", name, a);
    } else if (!strcmp(k, "winre_disable")) snprintf(out, cap, "Turn off Windows recovery for the move");
    else if (!strcmp(k, "winre_enable")) snprintf(out, cap, "Turn on Windows recovery again");
    else if (!strcmp(k, "create")) { size_text(s->length ? s->length : S.size, a, sizeof a); snprintf(out, cap, "Make a partition of %s", a); }
    else if (!strcmp(k, "delete")) snprintf(out, cap, "Delete %s", name);
    else if (!strcmp(k, "format")) snprintf(out, cap, "Format %s", name);
    else if (!strcmp(k, "table")) snprintf(out, cap, "Make a new partition table");
    else if (!strcmp(k, "copy")) { size_text(s->length, a, sizeof a); snprintf(out, cap, s->length ? "Copy %s" : "Copy the files", a); }
    else if (!strcmp(k, "verify")) snprintf(out, cap, "Check the copy");
    else if (!strcmp(k, "files")) { size_text(s->length, a, sizeof a); snprintf(out, cap, s->length ? "Move %s of files, and check each one" : "Move the files, and check each one", a); }
    else if (!strcmp(k, "stage")) snprintf(out, cap, "Copy the files to the other drive, and check each one");
    else if (!strcmp(k, "restore")) snprintf(out, cap, "Copy the files back, and check each one");
    else if (!strcmp(k, "convert")) snprintf(out, cap, S.op == DISK_OP_CONVERT ? "Change the partition table to %s" : "Change the file system to %s", S.op == DISK_OP_CONVERT ? !strcmp(S.style, "gpt") ? "GPT" : "MBR" : S.fs);
    else if (!strcmp(k, "label")) snprintf(out, cap, "Change the name");
    else if (!strcmp(k, "letter")) snprintf(out, cap, "Change the letter");
    else snprintf(out, cap, "%s", k);
}

/* One sentence for a change without steps from the engine. */
static void plain_step(char *out, size_t cap) {
    char name[400] = "", a[32];
    if (part_of(S.part)) part_name(part_of(S.part), name, sizeof name);
    size_text(S.size, a, sizeof a);
    switch (S.op) {
    case DISK_OP_FORMAT: snprintf(out, cap, "Format %s as %s%s%s", name, S.fs, S.encrypt && strcmp(S.fs, "swap") ? " with a password" : "", S.full ? ", and check the whole disk" : ""); break;
    case DISK_OP_LABEL: snprintf(out, cap, S.label[0] ? "Change the name to \"%s\"" : "Remove the name", S.label); break;
    case DISK_OP_LETTER:
#ifdef _WIN32
        if (!strcmp(S.letter, "none")) snprintf(out, cap, "Remove the letter. Apps can't find files on this drive after that.");
        else snprintf(out, cap, "Change the letter to %s:. Shortcuts and apps that use the old letter can't find it.", S.letter);
#else
        snprintf(out, cap, S.mount ? "Mount %s" : "Unmount %s", name);
#endif
        break;
    case DISK_OP_CREATE: snprintf(out, cap, "Make a partition of %s and format it as %s", a, S.fs); break;
    case DISK_OP_DELETE: snprintf(out, cap, "Delete %s", name); break;
    case DISK_OP_RESIZE: snprintf(out, cap, "Make %s %s, to %s", name, part_of(S.part) && S.size < part_of(S.part)->length ? "smaller" : "larger", a); break;
    case DISK_OP_SETUP: snprintf(out, cap, "Make a new partition table and one partition with %s", S.fs); break;
    case DISK_OP_RESTORE: snprintf(out, cap, "Copy the content of the image to the partition"); break;
    case DISK_OP_CLONE: snprintf(out, cap, "Copy all partitions to the new disk"); break;
    case DISK_OP_ALLOCATE: snprintf(out, cap, "Move %s of empty space", a); break;
    case DISK_OP_MOVE: snprintf(out, cap, "Move %s, with its files", name); break;
    case DISK_OP_SPLIT: snprintf(out, cap, "Make a partition, and move the folders to it"); break;
    case DISK_OP_MERGE: snprintf(out, cap, "Move the files, then make %s larger", name); break;
    case DISK_OP_CLUSTER: snprintf(out, cap, "Copy the files away, format %s, and copy them back", name); break;
    case DISK_OP_CONVERT: snprintf(out, cap, "Change the partition table to %s", !strcmp(S.style, "gpt") ? "GPT" : "MBR"); break;
    case DISK_OP_CONVERT_FS: snprintf(out, cap, "Change the file system to %s", S.fs); break;
    case DISK_OP_REPAIR: snprintf(out, cap, "Correct the file system of %s", name); break;
    default: snprintf(out, cap, "Continue the move"); break;
    }
}

void dk_loss_text(const DiskInfo *d, const DiskPartInfo *p, char *out, size_t cap) {      /* p NULL: the full disk */
    char disk[160], name[400], size[32], used[32], list[400] = "";
    disk_name(d, disk, sizeof disk);
    if (p) {
        part_name(p, name, sizeof name);
        size_text(p->length, size, sizeof size);
        size_text(p->used, used, sizeof used);
        if (p->has_space) snprintf(out, cap, "Everything on %s will be erased. It is %s on %s, with %s of files. There is no undo.", name, size, disk, used);
        else snprintf(out, cap, "Everything on %s will be erased. It is %s on %s. There is no undo.", name, size, disk);
        return;
    }
    size_text(d->size, size, sizeof size);
    int more = 0;
    for (int i = 0; i < d->n_parts; i++) {
        if (d->parts[i].kind != DISK_PART_DATA) continue;
        part_name(&d->parts[i], name, sizeof name);
        size_t n = strlen(list);
        if (n > 160) { more++; continue; }
        snprintf(list + n, sizeof list - n, "%s%s", n ? ", " : "", name);
    }
    if (more) { size_t n = strlen(list); snprintf(list + n, sizeof list - n, " and %d more", more); }
    if (list[0]) snprintf(out, cap, "Everything on %s (%s) will be erased, with all its partitions: %s. There is no undo.", disk, size, list);
    else if (d->style == DISK_BLANK)
        snprintf(out, cap, "Everything on %s (%s) will be erased. It shows no partitions, but an encrypted disk can look the same. There is no undo.", disk, size);
    else snprintf(out, cap, "Everything on %s (%s) will be erased. There is no undo.", disk, size);
}

static const char *op_glyph_title(char *out, size_t cap, uint32_t *glyph) {
    char part[400] = "", disk[160];
    if (part_of(S.part)) part_name(part_of(S.part), part, sizeof part);
    disk_name(S.disk, disk, sizeof disk);
    *glyph = IC_DRIVE;
    for (int i = 0; i < countof(acts); i++) if (acts[i].op == (int)S.op) *glyph = acts[i].glyph;
    for (int i = 0; i < countof(more_acts); i++) if (more_acts[i].op == S.op) *glyph = more_acts[i].glyph;
    switch (S.op) {
    case DISK_OP_FORMAT: snprintf(out, cap, "Format %s", part); break;
    case DISK_OP_LABEL: snprintf(out, cap, "Rename %s", part); break;
#ifdef _WIN32
    case DISK_OP_LETTER: snprintf(out, cap, "Change the letter of %s", part); break;
#else
    case DISK_OP_LETTER: snprintf(out, cap, S.mount ? "Mount %s" : "Unmount %s", part); break;
#endif
    case DISK_OP_CREATE: snprintf(out, cap, "New partition"); break;
    case DISK_OP_DELETE: snprintf(out, cap, "Delete %s", part); break;
    case DISK_OP_RESIZE: snprintf(out, cap, "Resize %s", part); break;
    case DISK_OP_SETUP: snprintf(out, cap, "Set up %s", disk); break;
    case DISK_OP_ALLOCATE: snprintf(out, cap, "Give %s more space", part); break;
    case DISK_OP_CLONE: snprintf(out, cap, "Clone %s", disk); break;
    case DISK_OP_RESTORE: snprintf(out, cap, "Restore an image"); break;
    case DISK_OP_MOVE: snprintf(out, cap, "Move %s", part); break;
    case DISK_OP_SPLIT: snprintf(out, cap, "Split %s", part); break;
    case DISK_OP_MERGE: snprintf(out, cap, "Merge %s with the next partition", part); break;
    case DISK_OP_CLUSTER: snprintf(out, cap, "Cluster size of %s", part); break;
    case DISK_OP_CONVERT: snprintf(out, cap, "Change %s to %s", disk, !strcmp(S.style, "gpt") ? "GPT" : "MBR"); break;
    case DISK_OP_CONVERT_FS: snprintf(out, cap, "Change %s to %s", part, S.fs); break;
    case DISK_OP_REPAIR: snprintf(out, cap, "Repair %s", part); break;
    default: snprintf(out, cap, "Continue the disk job"); *glyph = IC_REFRESH; break;
    }
    return out;
}
static const char *start_word(void) {
    bool lose = S.v.loses_data;
    switch (S.op) {
    case DISK_OP_FORMAT: return "Erase and format";
    case DISK_OP_LABEL: return "Rename";
#ifdef _WIN32
    case DISK_OP_LETTER: return "Change letter";
#else
    case DISK_OP_LETTER: return S.mount ? "Mount" : "Unmount";
#endif
    case DISK_OP_CREATE: return "Create";
    case DISK_OP_DELETE: return "Erase and delete";
    case DISK_OP_RESIZE: return "Resize";
    case DISK_OP_SETUP: return lose ? "Erase and set up" : "Set up";
    case DISK_OP_ALLOCATE: return "Move the space";
    case DISK_OP_CLONE: return "Erase and clone";
    case DISK_OP_RESTORE: return lose ? "Erase and restore" : "Restore";
    case DISK_OP_MOVE: return "Move";
    case DISK_OP_SPLIT: return "Split";
    case DISK_OP_MERGE: return "Merge";
    case DISK_OP_CLUSTER: case DISK_OP_CONVERT: case DISK_OP_CONVERT_FS: return "Change";
    case DISK_OP_REPAIR: return "Repair";
    default: return "Continue";
    }
}
static bool experimental(DiskOp op) {
    return op == DISK_OP_ALLOCATE || op == DISK_OP_CLONE || op == DISK_OP_RESTORE || op == DISK_OP_RESUME || (op > DISK_OP_RESUME && op != DISK_OP_REPAIR);
}
static bool by_windows(void) { return S.op == DISK_OP_REPAIR || S.op == DISK_OP_CONVERT || (S.op == DISK_OP_CONVERT_FS && !strcmp(S.fs, "NTFS")); }
static bool can_stop(void) { return experimental(S.op) && !by_windows(); }   /* the other changes are one write, or a program of Windows does them */
static const char *stop_text(void) {
    bool stage = S.op == DISK_OP_CLUSTER || S.op == DISK_OP_CONVERT_FS;
    if (S.v.resumable || (disk_op_continues(S.op) && !stage)) return "Stop waits for a safe place. You can continue later.";
    if (stage) return can_stop() ? "Keep the folder with the files until the end. You can continue later." : "This can take a while and can't stop halfway.";
    if (S.op == DISK_OP_REPAIR) return "This can take a while and can't stop halfway.";
    if (S.op == DISK_OP_CLONE) return "If you stop, the new disk isn't complete.";
    if (S.op == DISK_OP_RESTORE) return "If you stop, the partition isn't complete.";
    return "This takes a moment and can't stop halfway.";
}
static const char *phase_text(void) {
    const char *p = S.v.phase;
    if (S.v.state == DISK_JOB_STOPPING) return "Stopping at a safe place" ELL;
    if (!strcmp(p, "examine")) return "Checking the disk";
    if (!strcmp(p, "format")) return "Formatting";
    if (!strcmp(p, "copy")) return S.op == DISK_OP_ALLOCATE || S.op == DISK_OP_RESUME ? "Moving" : "Copying";
    if (!strcmp(p, "move")) return "Moving";
    if (!strcmp(p, "verify")) return "Checking the copy";
    if (!strcmp(p, "vss")) return "Making a snapshot";
    if (!strcmp(p, "shrink") || !strcmp(p, "extend") || !strcmp(p, "table") || !strcmp(p, "resize")) return "Changing the layout";
    return "Working";
}

static float progress(void) {
    float f = S.v.total ? (float)((double)S.v.done / (double)S.v.total) : 0;
    return f < 0 ? 0 : f > 1 ? 1 : f;
}
/* "96 GB of 420 GB · 212 MB/s · About 12 min left" */
static void progress_text(char *out, size_t cap) {
    char a[32], b[32];
    out[0] = 0;
    if (S.v.total > 1000) {
        size_text(S.v.done, a, sizeof a);
        size_text(S.v.total, b, sizeof b);
        snprintf(out, cap, "%s of %s", a, b);
    }
    if (!S.v.rate) return;
    char line[96];
    size_text(S.v.rate, a, sizeof a);
    snprintf(line, sizeof line, "%s/s", a);
    join(out, cap, line);
    uint64_t left = (S.v.total > S.v.done ? S.v.total - S.v.done : 0) / S.v.rate;
    if (left < 60) snprintf(line, sizeof line, "Less than a minute left");
    else if (left < 90 * 60) snprintf(line, sizeof line, "About %u min left", (unsigned)((left + 30) / 60));
    else snprintf(line, sizeof line, "About %u h left", (unsigned)((left + 1800) / 3600));
    join(out, cap, line);
}

static void details_text(void) {
    if (S.v.message && S.v.message[0]) para(S.v.message, L.muted);
    if (S.v.warnings && S.v.warnings[0]) para(S.v.warnings, L.muted);
    for (int i = 0; i < S.v.n_checks; i++) {
        const DiskCheck *c = &S.v.checks[i];
        char line[700];
        if (c->status == DISK_CHECK_OK) continue;
        snprintf(line, sizeof line, "%s: %s%s%s", c->id, c->detail ? c->detail : "", c->fix && c->fix[0] ? ". " : "", c->fix ? c->fix : "");
        para(line, L.muted);
    }
}

static void confirm_body(void) {
    char line[900];
    const DiskInfo *before = S.op == DISK_OP_CLONE && S.target ? S.target : S.disk;
    Pic now = { before, S.start, S.v.loses_data ? TONE_ERASE : TONE_PLAIN, S.op == DISK_OP_SETUP || S.op == DISK_OP_CLONE || S.op == DISK_OP_CONVERT, 1 };
    Pic then = { S.after, S.op == DISK_OP_CREATE ? mib_up(S.start) : S.start, S.op == DISK_OP_DELETE ? TONE_PLAIN : TONE_NEW, S.op == DISK_OP_SETUP || S.op == DISK_OP_CLONE || S.op == DISK_OP_CONVERT, 2 };
    if (S.op == DISK_OP_MOVE) then.start = S.to;
    if (S.op == DISK_OP_ALLOCATE && S.after) for (int i = 0; i < S.after->n_parts; i++) if (S.after->parts[i].number == part_of(S.part)->number) then.start = S.after->parts[i].start;
    bare_column(.width = BARE_GROW, .gap = 6) {
        bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER) { bare_row(.width = 36) label("Now"); small_bar(&now, 0); }
        if (S.after) bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER) { bare_row(.width = 36) label("After"); small_bar(&then, 1); }
    }
    if (S.v.can_apply) {
        label("What happens");
        bare_column(.width = BARE_GROW, .gap = 5, .a11y = { .role = BARE_ROLE_LIST, .label = "What happens" }) {
            int n = S.v.n_steps ? S.v.n_steps : 1;
            for (int i = 0; i < n; i++) {
                char num[16];
                if (S.v.n_steps) step_text(&S.v.steps[i], line, sizeof line); else plain_step(line, sizeof line);
                snprintf(num, sizeof num, "%d.", i + 1);
                bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_START) {
                    if (n > 1) bare_row(.width = 16) text(num, L.font, L.muted, false);
                    bare_row(.width = BARE_GROW) para(line, L.text);
                }
            }
        }
    }
    int passed = 0;
    for (int i = 0; i < S.v.n_checks; i++) passed += S.v.checks[i].status == DISK_CHECK_OK;
    if (!S.v.can_apply) para("This can't start. Correct what is below, then check again.", L.text);
    for (int i = 0; i < S.v.n_checks; i++) {
        const DiskCheck *c = &S.v.checks[i];
        const char *s;
        if (c->status == DISK_CHECK_OK) continue;
        dk_check_text(c, &s);
        bare_row(.width = BARE_GROW, .gap = 9, .align = BARE_START) {
            bare_row(.pad = { 3, 0, 0, 0 }) ui_icon(IC_WARN, 13, c->status == DISK_CHECK_FAIL ? L.danger : L.warn);
            bare_row(.width = BARE_GROW) para(s, L.text);
        }
    }
    if (passed) {
        snprintf(line, sizeof line, passed == 1 ? "1 check passed" : "%d checks passed", passed);
        bare_row(.gap = 8, .align = BARE_CENTER) { ui_icon(IC_CHECK, 12, L.good); label(line); }
    }
    if (S.details) details_text();
    if (!S.v.can_apply) return;
    if (!S.v.loses_data) { if (S.op != DISK_OP_LETTER) label("Your files stay."); return; }
}

/* What goes away. This and the word are below the part that scrolls, so they are always in view. */
static void loss_box(void) {
    char line[900], more[400] = "";
    loss_text(line, sizeof line);
    if (S.seeds == 1) snprintf(more, sizeof more, "A seed on another drive needs a file here. Its content will be lost too. Bring the seed back first to keep it.");
    else if (S.seeds) snprintf(more, sizeof more, "%d seeds on other drives need files here. Their content will be lost too. Bring the seeds back first to keep them.", S.seeds);
    dk_loss_box(line, more);
}
void dk_loss_box(const char *line, const char *more) {
    bare_column(.width = BARE_GROW, .padding = 12, .gap = 6, .radius = L.liquid ? 14.0f : 4.0f, .color = alpha(L.danger, L.dark ? 40 : 26), .border = app.high_contrast ? 1.0f : 0,
                .border_color = L.danger, .a11y = { .role = BARE_ROLE_GROUP, .label = line }) {
        bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_START) {
            bare_row(.pad = { 2, 0, 0, 0 }) ui_icon(IC_WARN, 15, L.danger);
            bare_column(.width = BARE_GROW, .gap = 4) {
                char b[1024];
                bare_text(name_for_view(line, b, sizeof b), .font = app.font, .size = L.font, .weight = BARE_SEMIBOLD, .color = L.text, .shadow = L.text_shadow);
                para("Copy the files that you want to keep to another disk first.", L.text);
                if (more[0]) para(more, L.text);
            }
        }
    }
}

/* The word that the user enters before data goes away. */
BareState dk_word_field(BareId id, const DiskInfo *d, char *typed, size_t cap) {
    char word[160], disk[160], line[400];
    disk_confirm_word(d, word, sizeof word);
    disk_name(d, disk, sizeof disk);
    if (d->serial[0]) snprintf(line, sizeof line, "Enter %s to confirm. It's the end of the serial number of %s.", word, disk);
    else snprintf(line, sizeof line, "Enter %s to confirm. It's the model of the disk.", word);
    para(line, L.text);
    BareBox box = field_box();
    if (disk_confirm_ok(d, typed)) box.border_color = L.good;
    return bare_input(typed, cap, .id = id, .style = &box, .width = 220, .caret = L.accent, .label = line);
}
static void word_field(void) {
    if (S.focus) { S.focus = false; bare_focus(BARE_ID("dk_word")); }
    BareState f = dk_word_field(BARE_ID("dk_word"), loss_disk(), S.word, sizeof S.word);
    bool ok = disk_confirm_ok(loss_disk(), S.word);
    if (f.changed) S.error[0] = 0;
    if (f.submitted && ok && S.up) { bare_focus(BARE_ID("dk_start")); S.up = false; }   /* Enter goes to the button. It must come up before it can press it */
}

/* The work of a job as a tank that fills. */
static void run_tank(void) {
    char line[160], left[96] = "";
    progress_text(line, sizeof line);
    if (S.v.n_steps > 1 && S.v.step > 0) snprintf(left, sizeof left, "Step %d of %d", S.v.step, S.v.n_steps);
    dk_tank(progress(), phase_text(), line, left);
    if (S.v.rate) bare_wake_in(0.25f);
}
void dk_tank(float f, const char *title, const char *line, const char *left) {
    static float w = 480;
    float h = 74;
    char pct[16];
    snprintf(pct, sizeof pct, "%d%%", (int)(f * 100));
    bare_stack(.id = BARE_ID("dk_run"), .width = BARE_GROW, .height = h + 8, .padding = 4, .radius = L.liquid ? 18.0f : 6.0f, .color = well(),
               .a11y = { .role = BARE_ROLE_PROGRESS, .label = title, .now = f, .min = 0, .max = 1, .value = pct }) {
        float r = bare_this().rect.w;
        if (r > 60 && fabsf(r - 8 - w) > 0.5f) { w = r - 8; bare_wake(); }
        bool glass = L.glassy && !app.high_contrast;
        bare_stack(.width = w, .height = h, .radius = L.liquid ? 14.0f : 4.0f, .clip = true, .color = glass ? BARE_CLEAR : L.card,
                   .glass = glass ? tank_glass(3, f, L.accent, false, false) : (BareGlass){ 0 }) {
            if (!glass) flat_fill(w, h, f, L.accent, 0);
            bare_row(.width = w, .height = h, .pad = { 0, 18, 0, 18 }, .gap = 14, .align = BARE_CENTER, .passthrough = true) {
                text(pct, 26, L.text, true);
                bare_column(.width = BARE_GROW, .gap = 3, .clip = true) {
                    text(title, L.font, L.text, true);
                    if (line[0]) text(line, 12, L.text, false);
                }
                if (left[0]) text(left, 12, L.muted, false);
            }
        }
    }
}

/* The question when the window closes during a job. */
static void ask_sheet(void) {
    bool stop = can_stop(), resume = S.v.resumable || (stop && disk_op_continues(S.op));
    SHEET("dk_ask", "A disk job is running", 480) {
        text("A disk job is running", 17, L.text, true);
        para(resume ? "Conqueror can stop it at a safe place and continue later." : stop ? stop_text() : "It can't stop halfway. Conqueror closes when it finishes.", L.text);
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
            bare_box(.width = BARE_GROW);
            if (ui_button(BARE_ID("dk_ask_stop"), 0, resume ? "Stop and continue later" : stop ? "Stop" : "Close when it finishes", true, false).clicked) {
                S.quit_after = true;
                S.ask = false;
                if (stop) j_stop();
            }
            if (ui_button(BARE_ID("dk_ask_keep"), 0, "Keep working", true, true).clicked) S.ask = false;
        }
    }
}

static void op_sheet(bool esc) {
    char title[460];
    uint32_t glyph;
    op_glyph_title(title, sizeof title, &glyph);
    if (!bare_key_down(BARE_KEY_ENTER) && !bare_key_down(BARE_KEY_SPACE)) S.up = true;
    bool armed = S.up && bare_time() - S.at > 0.45;
    if (!armed) bare_wake_in(0.1f);
    if (esc) {
        if (S.step == STEP_RUN) S.hidden = true;
        else { sheet_close(); return; }
        return;
    }
    bool next = false, later = false, back = false, cancel = false, start = false, again = false;
    bool only = planned(S.disk), list = disk_queue_takes(S.op) && !S.encrypt && (only || !dk_planned()->n);      /* one list, for one disk */
    SHEET("dk_sheet", title, 600) {
        bare_row(.width = BARE_GROW, .gap = 11, .align = BARE_CENTER) {
            ui_icon(glyph, 18, S.op == DISK_OP_DELETE ? L.danger : L.accent);
            bare_row(.width = BARE_GROW, .clip = true) text(title, 17, L.text, true);
            if (experimental(S.op))
                bare_row(.pad = { 4, 10, 4, 10 }, .radius = L.liquid ? 11.0f : 4.0f, .color = alpha(L.warn, L.dark ? 40 : 50), .border = app.high_contrast ? 1.0f : 0, .border_color = L.warn)
                    text("Experimental", 11.5f, L.text, true);
        }
        bool ask = S.step == STEP_CONFIRM && S.v.can_apply && S.v.loses_data;
        float most = app.win.y - (L.compact ? 150 : 178) - (ask ? 178 : 0) - (S.error[0] ? 40 : 0);
        bare_column(.id = BARE_ID("dk_body"), .width = BARE_GROW, .max_height = most < 70 ? 70 : most, .pad = { 3, 3, 4, 3 }, .gap = 10, .scroll = BARE_SCROLL_Y) {
            switch (S.step) {
            case STEP_CHOOSE:
                if (experimental(S.op)) para("Back up your files first.", L.muted);
                next = choose_body();
                break;
            case STEP_PLAN:
                bare_row(.gap = 12, .align = BARE_CENTER, .pad = { 10, 0, 10, 0 }) {
                    ui_icon(IC_REFRESH, 16, L.accent);
                    bare_column(.gap = 4) { text("Checking the disk" ELL, L.font, L.text, true); label(T_PLAN_NOTE); }
                }
                break;
            case STEP_CONFIRM: confirm_body(); break;
            case STEP_RUN:
                run_tank();
                if (S.v.state != DISK_JOB_STOPPING) label(stop_text());
                if (can_stop()) label("Keep this PC on and the disk connected.");
                break;
            default:
                bare_row(.width = BARE_GROW, .gap = 12, .align = BARE_START, .pad = { 6, 0, 6, 0 }) {
                    ui_icon(S.good ? IC_CHECK : IC_WARN, 18, S.good ? L.good : S.v.state == DISK_JOB_STOPPED ? L.warn : L.danger);
                    bare_row(.width = BARE_GROW) para(S.end, L.text);
                }
                if (S.details) details_text();
                break;
            }
        }
        if (ask) bare_column(.width = BARE_GROW, .pad = { 3, 3, 4, 3 }, .gap = 9, .clip = true) {   /* clip: the focus ring of the field shows outside its box */
            loss_box();
            word_field();
        }
        if (S.error[0]) para(S.error, L.danger);
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
            bool more = S.step == STEP_CONFIRM ? !S.v.can_apply && S.v.n_checks : S.step == STEP_END && !S.good && ((S.v.message && S.v.message[0]) || S.v.n_checks);
            if (S.step == STEP_CONFIRM && ui_button(BARE_ID("dk_back"), 0, "Back", true, false).clicked) back = true;
            if (more && ui_button(BARE_ID("dk_more"), 0, S.details ? "Less details" : "More details", true, false).clicked) S.details = !S.details;
            bare_box(.width = BARE_GROW);
            switch (S.step) {
            case STEP_CHOOSE: {
                if (ui_button(BARE_ID("dk_cancel"), 0, "Cancel", true, false).clicked) cancel = true;
                if (list && ui_button(BARE_ID("dk_later"), 0, "Add to list", choose_ready(), only).clicked && armed) next = later = true;
                if (!only && ui_button(BARE_ID("dk_next"), 0, "Continue", choose_ready(), true).clicked && armed) next = true;
                break;
            }
            case STEP_PLAN: if (ui_button(BARE_ID("dk_cancel"), 0, "Cancel", true, false).clicked) cancel = true; break;
            case STEP_CONFIRM:
                if (ui_button(BARE_ID("dk_cancel"), 0, "Cancel", true, false).clicked) cancel = true;
                if (!S.v.can_apply) again = ui_button(BARE_ID("dk_again"), IC_REFRESH, "Check again", true, true).clicked && armed;
                else start = dk_start_button(BARE_ID("dk_start"), start_word(), S.v.loses_data, armed && !dk_table_waits() && (!S.v.loses_data || disk_confirm_ok(loss_disk(), S.word)));
                break;
            case STEP_RUN:
                if (can_stop() && ui_button(BARE_ID("dk_stop"), 0, "Stop", S.v.state == DISK_JOB_RUNNING, false).clicked) j_stop();
                if (ui_button(BARE_ID("dk_hide"), 0, "Hide", true, false).clicked) S.hidden = true;
                break;
            default:
                if (ui_button(BARE_ID("dk_done"), 0, "Done", true, true).clicked || (bare_key_pressed(BARE_KEY_ENTER) && armed)) cancel = true;
                break;
            }
        }
    }
    if (cancel) sheet_close();
    else if (back) set_step(STEP_CHOOSE);
    else if (again) plan_start();
    else if (start) apply();
    else if (next && S.step == STEP_CHOOSE && armed && choose_ready()) choose_next(later || only);
}

/* ---- the menu ---------------------------------------------------------------------------------------------------------- */

static void menu_open(float x, float y, bool whole) {
    if (!disk_now()) return;
    U.menu = true;
    U.menu_disk = whole;
    U.menu_x = x;
    U.menu_y = y;
    U.menu_at = -1;
    U.menu_frame = U.frame;
}

static void menu_sheet(bool esc) {
    const DiskInfo *d = disk_now();
    const DiskSeg *g = seg_now();
    if (esc || !d) { U.menu = false; return; }
    if (U.frame != U.menu_frame) {
        BareState c = bare_box(.id = BARE_ID("dk_menu_catcher"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW);
        if (c.clicked || c.right_clicked) { U.menu = false; return; }
    }
    char why[countof(acts)][260], name[400];
    int idx[countof(acts)], n = 0;
    bool ok[countof(acts)];
    float h = 12, w = 268;
    for (int i = 0; i < countof(acts); i++) {
        if (!belongs(&acts[i], d, g, U.menu_disk)) continue;
        ok[n] = act_can(&acts[i], d, g, why[n], sizeof why[n]);
        h += 30 + (acts[i].line && n ? 9.0f : 0);
        idx[n++] = i;
    }
    if (U.frame != U.menu_frame && n) {
        if (bare_key_pressed(BARE_KEY_DOWN)) U.menu_at = (U.menu_at + 1) % n;
        if (bare_key_pressed(BARE_KEY_UP)) U.menu_at = U.menu_at <= 0 ? n - 1 : U.menu_at - 1;
        if (bare_key_pressed(BARE_KEY_HOME)) U.menu_at = 0;
        if (bare_key_pressed(BARE_KEY_END)) U.menu_at = n - 1;
    }
    float x = U.menu_x, y = U.menu_y;
    if (x > app.win.x - 8 - w) x = app.win.x - 8 - w;
    if (y > app.win.y - 8 - h) y = app.win.y - 8 - h;
    if (x < 8) x = 8;
    if (y < 8) y = 8;
    if (!U.menu_disk && g && g->part) part_name(g->part, name, sizeof name); else disk_name(d, name, sizeof name);
    const ActDef *pick = NULL;
    bare_column(.id = BARE_ID("dk_menu"), .position = BARE_ABSOLUTE, .x = x, .y = y, .width = w, .padding = 6, .radius = L.liquid ? 18.0f : 8.0f,
                .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 }, .color = L.liquid ? BARE_CLEAR : L.bar, .border = 1, .border_color = L.edge,
                .shadow = L.float_shadow, .a11y = { .role = BARE_ROLE_MENU, .label = name }, .scroll = h > app.win.y - 16 ? BARE_SCROLL_Y : 0, .max_height = app.win.y - 16) {
        for (int k = 0; k < n; k++) {
            const ActDef *a = &acts[idx[k]];
            if (a->line && k) bare_box(.width = BARE_GROW, .height = 9, .pad = { 4, 8, 4, 8 }) ;
            BareId id = BARE_IDI("dk_menu_row", (uint32_t)idx[k]);
            bool hot = k == U.menu_at;
            bare_row(.id = id, .width = BARE_GROW, .height = 30, .pad = { 0, 14, 0, 12 }, .gap = 11, .align = BARE_CENTER, .radius = L.liquid ? 10.0f : 4.0f,
                     .color = hot ? L.hover : BARE_CLEAR, .hover = { .color = L.hover }, .cursor = ok[k] ? BARE_CURSOR_DEFAULT : BARE_CURSOR_NOT_ALLOWED, .animate = L.fast,
                     .a11y = { .role = BARE_ROLE_MENU_ITEM, .label = a->menu, .disabled = !ok[k], .focused = hot, .help = why[k][0] ? why[k] : NULL }) {
                BareState s = bare_this();
                if (ok[k] && (s.clicked || (hot && bare_key_pressed(BARE_KEY_ENTER)))) pick = a;
                if (!ok[k]) { BareState t = s; if (hot) t.hovered = true; ui_arc_tip(id, t, why[k]); }
                ui_icon(a->glyph, 13, !ok[k] ? L.faint : a->op == DISK_OP_DELETE ? L.danger : L.muted);
                text(a->menu, L.font, !ok[k] ? L.faint : a->op == DISK_OP_DELETE ? L.danger : L.text, false);
            }
        }
    }
    if (!pick) return;
    U.menu = false;
    act_do(pick);
}

/* All that lies over the window: the menu and the sheets. */
void ui_disks_sheet(void) {
    static bool was_down;
    bool down = bare_key_down(BARE_KEY_ESCAPE), esc = down && !was_down;
    was_down = down;
    if (S.open && S.ask) { if (esc) S.ask = false; else ask_sheet(); return; }
    if (S.open && !S.hidden) { op_sheet(esc); return; }
    if (dk_tool_open()) { dk_tool_sheet(esc); return; }
    if (dk_off_open()) { dk_off_sheet(esc); return; }
    if (dk_trial_open()) { dk_trial_sheet(esc); return; }
    if (dk_remote_open()) { dk_remote_sheet(esc); return; }
    if (dk_clone_open()) { dk_clone_sheet(esc); return; }
    if (dk_planned_open()) { dk_planned_sheet(esc); return; }
    if (dk_start_open()) { dk_start_sheet(esc); return; }
    if (dk_netboot_open()) { dk_netboot_sheet(esc); return; }
    if (dk_pools_open()) { dk_pools_sheet(esc); return; }
    if (dk_rmenu_open()) { dk_rmenu_sheet(esc); return; }
    if (dk_pool_open()) { dk_pool_sheet(esc); return; }
    if (dk_net_open()) { dk_net_sheet(esc); return; }
    if (dk_wipe_open()) { dk_wipe_sheet(esc); return; }
    if (dk_recover_asks()) { dk_recover_ask_sheet(esc); return; }
    if (dk_rescue_open()) { dk_rescue_sheet(esc); return; }
    if (dk_recover_shown()) { dk_recover_sheet(esc); return; }
    if (dk_care_open()) { dk_care_sheet(esc); return; }
    if (dk_bl_open()) { dk_bl_sheet(esc); return; }
    if (dk_guide_open()) { dk_guide_sheet(esc); return; }
    if (dk_image_open()) { dk_image_sheet(esc); return; }
    if (dk_copy_open()) { dk_copy_sheet(esc); return; }
    if (dk_backup_open()) { dk_backup_sheet(esc); return; }
    if (U.menu) { if (ui_disks_shown()) menu_sheet(esc); else U.menu = false; }
}
bool ui_disks_sheet_open(void) { return U.menu || dk_rmenu_open() || dk_pool_open() || dk_net_open() || dk_pools_open() || dk_tool_open() || dk_start_open() || dk_netboot_open() || dk_wipe_open() || dk_recover_asks() || dk_rescue_open() || dk_recover_shown() || dk_care_open() || dk_bl_open() || dk_copy_open() || dk_backup_open() || dk_image_open() || dk_clone_open() || dk_guide_open() || dk_planned_open() || (S.open && (!S.hidden || S.ask)) || dk_off_open() || dk_trial_open() || dk_remote_open(); }

/* ---- the view ------------------------------------------------------------------------------------------------------------ */

static void close_view(void) {
    U.open = U.menu = false;
    dk_health_free();
    disks_session_keep(false);
}
/* A build that only looks at disks has no images and no backups. */
static bool page_here(DkPage page) { return !disks_look_only() || (page != DK_IMAGES && page != DK_BACKUP); }
void dk_page(DkPage page) {
    if (!page_here(page)) page = DK_DISKS;
    U.page = page;
    U.menu = false;
    overlay(true);
}

DkPage dk_page_now(void) { return U.page; }

static void title_bar(void) {
    char sum[64] = "";
    int n = U.list ? U.list->count : 0;
    if (n) snprintf(sum, sizeof sum, n == 1 ? "%d disk" : "%d disks", n);
    bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER, .pad = { 8, 10, 4, 14 }) {
        ui_icon(IC_DRIVE, 18, L.accent);
        text("Disks", 16, L.text, true);
        if (app.win.x > 900) text(sum, 12.5f, L.muted, false);
        bare_row(.gap = 4, .pad = { 0, 0, 0, 8 }, .a11y = { .role = BARE_ROLE_TAB_LIST, .label = "Pages" }) {
            static const char *const pages[DK_PAGES] = { "Disks", "Copy", "Images", "Backup", "Health", "Tools" };
            for (int i = 0; i < DK_PAGES; i++) if (page_here((DkPage)i) && chip(BARE_IDI("dk_page", (uint32_t)i), pages[i], pages[i], (int)U.page == i, true, 0)) dk_page((DkPage)i);
        }
        bare_box(.width = BARE_GROW);
        if (ui_icon_button(BARE_ID("dk_refresh"), IC_REFRESH, !R.thread, "Refresh (F5)").clicked) read_start();
        if (ui_icon_button(BARE_ID("dk_close"), IC_CLOSE, true, "Close (Esc)").clicked) close_view();
    }
}

static void empty_text(uint32_t glyph, const char *title, const char *line) {
    bare_column(.width = BARE_GROW, .pad = { 64, 20, 0, 20 }, .gap = 8, .align = BARE_CENTER) {
        ui_icon(glyph, 34, L.faint);
        text(title, 15, L.text, true);
        if (line) text(line, L.font, L.muted, false);
    }
}

bool dk_notice(BareId id, uint32_t glyph, BareColor c, const char *s, const char *button) {
    bool hit = false;
    bare_row(.pad = { 4, 10, 6, 10 }, .width = BARE_GROW)
        bare_row(.id = id, .width = BARE_GROW, .pad = { 8, 8, 8, 14 }, .gap = 11, .align = BARE_CENTER, .radius = L.liquid ? 14.0f : 4.0f, .color = alpha(c, L.dark ? 36 : 40),
                 .border = app.high_contrast ? 1.0f : 0, .border_color = c, .a11y = { .role = BARE_ROLE_GROUP, .label = s }) {
            ui_icon(glyph, 15, c);
            bare_row(.width = BARE_GROW) para(s, L.text);
            hit = button && ui_button(bare_id_index("dk_notice_go", (uint32_t)id), 0, button, true, false).clicked;
        }
    return hit;
}
static void notice(BareId id, uint32_t glyph, BareColor c, const char *s, const char *button, int cmd) {
    if (!dk_notice(id, glyph, c, s, button)) return;
    if (cmd) ui_cmd(cmd, active_tab()); else S.hidden = false;
}

static float bar_height(void) { return L.compact ? 56.0f : 78.0f; }

static void tag(uint32_t glyph, const char *s) {
    bare_row(.pad = { 3, 9, 3, 8 }, .gap = 5, .align = BARE_CENTER, .radius = L.liquid ? 10.0f : 4.0f, .color = L.field) {
        if (glyph) ui_icon(glyph, 10.5f, L.muted);
        text(s, 11.5f, L.muted, false);
    }
}

static void disk_block(int i, float w) {
    const DiskInfo *d = &U.list->disks[i];
    char name[160], line[120] = "", size[32], all[400];
    bool here = i == U.d;
    disk_name(d, name, sizeof name);
    size_text(d->size, size, sizeof size);
    join(line, sizeof line, size);
    join(line, sizeof line, bus_name(d->bus));
    snprintf(all, sizeof all, "%s, %s, %s", name, size, d->error ? "can't be read" : level_name(d->health.level));
    bare_column(.id = BARE_IDI("dk_disk", (uint32_t)i), .width = BARE_GROW, .gap = L.compact ? 4.0f : 7.0f, .pad = { L.compact ? 5.0f : 9.0f, 0, L.compact ? 6.0f : 11.0f, 0 },
                .a11y = { .role = BARE_ROLE_LIST, .label = all, .index = i + 1, .count = U.list->count }) {
        bare_row(.width = BARE_GROW, .height = 26, .gap = 9, .align = BARE_CENTER, .pad = { 0, 0, 0, 4 }) {
            ui_icon(d->bus == DISK_BUS_USB || d->bus == DISK_BUS_SD ? IC_USB : IC_DRIVE, 15, here ? L.accent : L.muted);
            text(name, L.font + 0.5f, L.text, true);
            text(line, 12, L.muted, false);
            if (d->system && w > 560) tag(0, T_SYSTEM_DISK);
            if (d->read_only) tag(IC_LOCK, "Read-only");
            if (d->offline) tag(0, "Offline");
            bare_box(.width = BARE_GROW);
            if (d->health.celsius >= 0 && w > 460) { snprintf(line, sizeof line, "%d \xC2\xB0" "C", d->health.celsius); text(line, 12, L.muted, false); }
            char tip[200];
            snprintf(tip, sizeof tip, "Show the health of this disk");
            if (d->health.level != DISK_HEALTH_NONE)
                bare_row(.id = BARE_IDI("dk_level", (uint32_t)i), .height = 24, .pad = { 0, 10, 0, 9 }, .gap = 7, .align = BARE_CENTER, .radius = L.liquid ? 12.0f : 4.0f,
                         .hover = { .color = L.hover }, .focus = { .border_color = L.accent }, .border = 1, .border_color = BARE_CLEAR, .focusable = true, .animate = L.fast,
                         .a11y = { .role = BARE_ROLE_BUTTON, .label = level_name(d->health.level), .help = tip }) {
                    BareState s = bare_this();
                    ui_arc_tip(BARE_IDI("dk_level", (uint32_t)i), s, tip);
                    if (d->health.level == DISK_HEALTH_GOOD) bare_box(.width = 8, .height = 8, .radius = 4, .color = L.good);
                    else ui_icon(IC_WARN, 12, level_color(d->health.level));
                    text(level_name(d->health.level), 12, d->health.level == DISK_HEALTH_GOOD ? L.muted : L.text, false);
                    if (s.clicked || (s.focused && bare_key_pressed(BARE_KEY_ENTER))) { U.d = i; if (U.s >= U.row[i].n) U.s = 0; ui_cmd(UC_DISKS_HEALTH, active_tab()); }
                }
            BareState m = ui_icon_button_help(BARE_IDI("dk_dots", (uint32_t)i), IC_MORE, true, "More", name);
            if (m.clicked) { if (U.d != i) { U.d = i; U.s = 0; } menu_open(m.rect.x, m.rect.y + m.rect.h + 4, true); }
        }
        float h = bar_height();
        if (d->error) {
            snprintf(line, sizeof line, "Couldn't read this disk (" W_ERR_TEXT ").", W_ERR_ARG(d->error));
            bare_row(.id = BARE_IDI("dk_bad", (uint32_t)i), .width = BARE_GROW, .height = h + 8, .pad = { 0, 18, 0, 18 }, .gap = 13, .align = BARE_CENTER, .radius = L.liquid ? 17.0f : 5.0f,
                     .color = well(), .border = 2, .border_color = here ? L.accent : BARE_CLEAR, .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = line, .selected = here }) {
                if (bare_this().clicked) { U.d = i; U.s = 0; bare_focus(0); }
                if (here) U.sel_rect = bare_this().rect;
                ui_icon(IC_WARN, 17, L.warn);
                bare_column(.width = BARE_GROW, .gap = 3, .clip = true) {
                    text(line, L.font, L.text, true);
                    text("It may be failing, or another app may be using it.", 12, L.muted, false);
                }
            }
        } else bare_stack(.id = BARE_IDI("dk_bar", (uint32_t)i), .width = BARE_GROW, .height = h + 8, .padding = 4, .radius = L.liquid ? 17.0f : 5.0f, .color = well()) {
            row_fit(i, w - 8, L.compact ? 22.0f : 27.0f);
            const Row *r = &U.row[i];
            for (int k = 0; k < r->n; k++) {
                BareId id = BARE_IDI("dk_seg", (uint32_t)(i * 256 + k));
                bool sel = here && k == U.s;
                BareState s = segment(d, &r->seg[k], 4, id, h, sel, TONE_PLAIN, k + 1, r->n, 0);
                if (sel) U.sel_rect = s.rect;
                if (s.hovered && r->seg[k].w < 130) { char t[512]; seg_label(d, &r->seg[k], t, sizeof t); ui_arc_tip(id, s, t); }
                if (s.clicked || s.right_clicked) { U.d = i; U.s = k; U.show = -1; bare_focus(0); }
                if (s.double_clicked && r->seg[k].part && r->seg[k].part->mount[0]) open_drive(r->seg[k].part);
                if (s.right_clicked) { BareVec2 m = bare_mouse(); menu_open(m.x, m.y, false); }
            }
        }
    }
}

/* What is selected, and what the user can do with it. The first reason of a disabled button shows on hover. */
static void details_bar(float w) {
    const DiskInfo *d = disk_now();
    const DiskSeg *g = seg_now();
    if (!d || (!g && !d->error)) return;
    const DiskPartInfo *p = d->error ? NULL : g->part;
    char name[400], line[260] = "", a[64], disk[160], why[260];
    disk_name(d, disk, sizeof disk);
    if (d->error) snprintf(name, sizeof name, "%s", disk);
    else if (p) part_name(p, name, sizeof name);
    else snprintf(name, sizeof name, "%s", d->style == DISK_BLANK ? "Not set up" : "Unallocated");
    if (!d->error) {
        if (p) join(line, sizeof line, p->fs);
        size_text(g->length, a, sizeof a);
        join(line, sizeof line, a);
        if (p && p->has_space) { char b[32]; size_text(p->free, b, sizeof b); snprintf(a, sizeof a, "%s free", b); join(line, sizeof line, a); }
        if (p && p->locked) join(line, sizeof line, "Locked");
        if (p) { snprintf(a, sizeof a, "Partition %d of disk %d", p->number, d->number); join(line, sizeof line, a); }
        else join(line, sizeof line, disk);
    }
    bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline);
    bare_column(.id = BARE_ID("dk_details"), .width = BARE_GROW, .pad = { 9, 14, 11, 14 }, .gap = 8, .a11y = { .role = BARE_ROLE_GROUP, .label = name }) {
        bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER, .clip = true) {
            text(name, L.font + 0.5f, L.text, true);
            bare_row(.width = BARE_GROW, .clip = true) text(line, 12, L.muted, false);
        }
        bare_row(.id = BARE_ID("dk_acts"), .width = BARE_GROW, .gap = 6, .align = BARE_CENTER, .a11y = { .role = BARE_ROLE_TOOLBAR, .label = "Actions" }) {
            const ActDef *run = NULL;
            float room = w - 28 - L.btn - 12;
            BareState m = { 0 };
            for (int i = 0; i < countof(acts); i++) {
                const ActDef *q = &acts[i];
                if (q->op == OP_HEALTH || q->op == OP_FACTS || q->op == DISK_OP_CLONE || q->op == DISK_OP_BACKUP) continue;    /* in More */
                /* also for a disk that has no table and no file system: Set up is all that it permits */
                if (q->op == DISK_OP_SETUP && d->style != DISK_BLANK && !d->error && !(p && !p->start && !p->fs[0])) continue;
                if (q->op == DISK_OP_RESTORE && p) continue;
                if (d->error ? q->op != DISK_OP_SETUP : !belongs(q, d, g, false)) continue;
                if (p && p->kind != DISK_PART_DATA && q->op == OP_OPEN) continue;
                room -= bare_text_width(q->label, &(BareTextStyle){ .font = app.font, .size = L.font }) + 52;
                if (room < 0) continue;
                bool ok = act_can(q, d, g, why, sizeof why);
                BareId id = BARE_IDI("dk_act", (uint32_t)i);
                BareState s = { 0 };
                bare_stack(.a11y = { .role = BARE_ROLE_GROUP, .label = why[0] ? why : NULL })
                    s = ui_button(id, q->glyph, q->label, ok, q->op == OP_OPEN || q->op == OP_UNLOCK || (q->op == DISK_OP_SETUP && ok) || (q->op == DISK_OP_CREATE && ok));
                if (!ok) ui_arc_tip(id, s, why);
                if (s.clicked) run = q;
            }
            bare_box(.width = BARE_GROW);
            m = ui_icon_button(BARE_ID("dk_act_more"), IC_MORE, true, "More");
            if (m.clicked) menu_open(m.rect.x - 230, m.rect.y - 8, false);
            if (run) act_do(run);
        }
    }
}

static void body(void) {
    float w = bare_this().rect.w, side = L.liquid ? 14.0f : 12.0f;
    if (w < 200) w = app.win.x - 300;
    title_bar();
    if (dk_clone_runs()) bare_row(.width = BARE_GROW, .pad = { 4, side, 8, side }) dk_clone_card();
    if (dk_wipe_runs()) bare_row(.width = BARE_GROW, .pad = { 4, side, 8, side }) dk_wipe_card();
    if (dk_rescue_runs()) bare_row(.width = BARE_GROW, .pad = { 4, side, 8, side }) dk_rescue_card();
    if (S.open && S.hidden && S.step == STEP_RUN) {
        char s[300], t[200];
        progress_text(t, sizeof t);
        snprintf(s, sizeof s, "%s" DOT "%d%%", phase_text(), (int)(progress() * 100));
        join(s, sizeof s, t);
        notice(BARE_ID("dk_strip"), IC_REFRESH, L.accent, s, "Show", 0);
    } else if (U.left_on && U.read && !S.open) {
        const DiskInfo *l = left_disk();
        char s[420], n[160], t[80];
        if (l) disk_name(l, n, sizeof n);
        left_amount(t, sizeof t);
        if (left_unknown()) notice(BARE_ID("dk_left"), IC_WARN, L.danger, "A disk job didn't finish, and Conqueror can't tell which disk it changed. Copy the files that you want to keep before you use a disk again.", NULL, 0);
        else if (!l) notice(BARE_ID("dk_left"), IC_WARN, L.warn, "A disk job didn't finish, and its disk isn't connected. Connect it to continue.", NULL, 0);
        else if (U.left.unreadable) {
            snprintf(s, sizeof s, "A disk job on %s didn't finish, and its record can't be read. Copy your files from this disk before you use it again.", n);
            notice(BARE_ID("dk_left"), IC_WARN, L.danger, s, NULL, 0);
        } else {
            snprintf(s, sizeof s, "A disk job on %s didn't finish%s%s%s. Continue it before you change this disk.", n, t[0] ? " (" : "", t, t[0] ? ")" : "");
            notice(BARE_ID("dk_left"), IC_WARN, L.warn, s, "Continue", UC_DISKS_CONTINUE);
        }
    }
    if (dk_planned_runs()) dk_planned_card();
    else if (dk_planned()->n && U.page == DK_DISKS) {
        char s[300], n[160];
        disk_name(dk_planned()->v[0].before, n, sizeof n);
        snprintf(s, sizeof s, dk_planned()->n == 1 ? "%d change is planned for %s." : "%d changes are planned for %s.", dk_planned()->n, n);
        notice(BARE_ID("dk_planned"), IC_LIST, L.accent, s, "Show the list", UC_DISKS_PLANNED);
    }
    if (U.page == DK_IMAGES) { dk_images_page(w); return; }
    if (U.page == DK_BACKUP) { dk_backup_page(w); return; }
    if (U.page == DK_COPY) { dk_copy_page(w); return; }      /* it needs no list of disks */
    if (U.page != DK_DISKS && U.read && U.list && U.list->count) {
        if (U.page == DK_HEALTH) dk_health_page(w); else dk_tools_page(w);
        return;
    }
    bare_column(.id = BARE_ID("dk_list"), .width = BARE_GROW, .height = BARE_GROW, .scroll = BARE_SCROLL_Y, .pad = { 2, side, 10, side }) {
        BareState ls = bare_this();
        U.list_h = ls.rect.h;
        if (!U.read) { if (bare_time() - U.read_at > 0.3) empty_text(IC_DRIVE, "Reading disks" ELL, NULL); else bare_wake_in(0.31f); }
        else if (U.err) {
            char s[160];
            snprintf(s, sizeof s, "Couldn't read the disks (" W_ERR_TEXT ").", W_ERR_ARG(U.err));
            empty_text(IC_WARN, s, NULL);
            bare_row(.width = BARE_GROW, .justify = BARE_CENTER, .pad = { 14, 0, 0, 0 })
                if (ui_button(BARE_ID("dk_try"), IC_REFRESH, "Try again", !R.thread, true).clicked) read_start();
        } else if (!U.list || !U.list->count) empty_text(IC_DRIVE, "No disks found.", "Connect a disk, then refresh.");
        else {
            float one = bar_height() + 8 + 26 + (L.compact ? 15 : 27);
            if (U.show > 0 && U.list_h > one) {
                float y = (float)U.d * one, at = ls.scroll.y;
                if (y < at) bare_scroll_to(BARE_ID("dk_list"), -1, y, false);
                else if (y + one + 12 > at + U.list_h) bare_scroll_to(BARE_ID("dk_list"), -1, y + one + 12 - U.list_h, false);
                U.show = -1;    /* also a push of the liquid in this frame */
            }
            for (int i = 0; i < U.list->count; i++) disk_block(i, w - 2 * side - (L.liquid ? 8 : 0));
            if (U.show < 0) U.show = 0;
        }
    }
    if (U.read && U.list && U.list->count) details_bar(w);
}

void ui_disks_view(void) {
    if (!L.liquid) {
        bare_column(.id = BARE_ID("disks_ws"), .width = BARE_GROW, .height = BARE_GROW, .color = L.panel, .a11y = { .role = BARE_ROLE_PANE, .label = "Disks" }) { body(); }
        return;
    }
    bare_column(.id = BARE_ID("disks_ws"), .width = BARE_GROW, .height = BARE_GROW, .radius = L.radius, .clip = true, .glass = L.glass_panel, .color = L.panel, .border = 1,
                .border_color = L.panel_edge, .shadow = L.panel_shadow, .animate = L.panel_anim, .pad = { 6, 4, 4, 4 }, .a11y = { .role = BARE_ROLE_PANE, .label = "Disks" }) { body(); }
}

/* ---- the keys ---------------------------------------------------------------------------------------------------------- */

static void say_selection(void) {
    char t[512];
    if (!disk_now()) return;
    if (disk_now()->error) { disk_name(disk_now(), t, sizeof t); join(t, sizeof t, "can't be read"); }
    else if (seg_now()) seg_label(disk_now(), seg_now(), t, sizeof t);
    else return;
    bare_announce(t, true);
}

static void go(int disk, int seg) {
    if (!U.row || !U.list->count) return;
    if (disk != U.d) {   /* to the segment above or below: the same place in the width */
        const DiskSeg *g = seg_now();
        float mid = g ? g->x + g->w / 2 : 0;
        U.d = disk < 0 ? 0 : disk >= U.list->count ? U.list->count - 1 : disk;
        seg = 0;
        for (int k = 0; k < U.row[U.d].n; k++) if (U.row[U.d].seg[k].x <= mid) seg = k;
    }
    if (seg >= U.row[U.d].n) seg = U.row[U.d].n - 1;
    U.s = seg < 0 ? 0 : seg;
    U.show = 1;
    bare_focus(0);
    say_selection();
}

bool ui_disks_keys(void) {
    if (!ui_disks_shown() || ui_disks_sheet_open()) return false;
    if (bare_key_pressed(BARE_KEY_ESCAPE)) { close_view(); return true; }
    if (bare_key_pressed(BARE_KEY_F5)) { read_start(); return true; }
    if (!U.row || U.page == DK_COPY || U.page == DK_IMAGES || U.page == DK_BACKUP) return false;
    if (U.page != DK_DISKS) {   /* the disk of the page */
        if (bare_focused()) return false;
        if (bare_key_pressed(BARE_KEY_LEFT)) { go(U.d - 1, 0); return true; }
        if (bare_key_pressed(BARE_KEY_RIGHT)) { go(U.d + 1, 0); return true; }
        return false;
    }
    if (bare_key_pressed(BARE_KEY_LEFT)) { go(U.d, U.s - 1); return true; }
    if (bare_key_pressed(BARE_KEY_RIGHT)) { go(U.d, U.s + 1); return true; }
    if (bare_key_pressed(BARE_KEY_UP)) { if (U.d > 0) go(U.d - 1, 0); return true; }
    if (bare_key_pressed(BARE_KEY_DOWN)) { if (U.d + 1 < U.list->count) go(U.d + 1, 0); return true; }
    if (bare_key_pressed(BARE_KEY_HOME)) { go(U.d, 0); return true; }
    if (bare_key_pressed(BARE_KEY_END)) { go(U.d, 1 << 20); return true; }
    if (bare_key_pressed(BARE_KEY_ENTER) && !bare_focused()) {   /* a button with the focus takes Enter */
        if (seg_now() && seg_now()->part && seg_now()->part->mount[0]) open_drive(seg_now()->part);
        return true;
    }
    if ((bare_key_down(BARE_KEY_SHIFT) && bare_key_pressed(BARE_KEY_F10)) || ui_menu_key()) {
        menu_open(U.sel_rect.x + 20, U.sel_rect.y + U.sel_rect.h - 8, false);
        return true;
    }
    return false;
}

/* ---- the commands ------------------------------------------------------------------------------------------------------- */

static bool same_mount(const char *mount, const char *want) {
    size_t n = strlen(mount), m = strlen(want);
    while (n > 1 && mount[n - 1] == (char)PLAT_SEPC) n--;
    while (m > 1 && (want[m - 1] == (char)PLAT_SEPC || want[m - 1] == '/')) m--;
    if (m == 1 && isalpha((unsigned char)want[0]) && n == 2 && mount[1] == ':') n = 1;   /* "d" for "D:" */
    if (!n || n != m) return false;
    for (size_t i = 0; i < n; i++) if (tolower((unsigned char)mount[i]) != tolower((unsigned char)want[i])) return false;
    return true;
}

static bool cmd_run(int cmd) {
    if (cmd == UC_DISKS) return true;
    if (cmd == UC_DISKS_HEALTH) { dk_page(DK_HEALTH); return true; }
    if (cmd == UC_DISKS_TOOLS) { dk_page(DK_TOOLS); return true; }
    if (cmd == UC_DISKS_COPIES) { dk_page(DK_COPY); return true; }
    if (cmd == UC_DISKS_IMAGES) { dk_page(DK_IMAGES); return true; }
    if (cmd == UC_DISKS_BACKUPS) { dk_page(DK_BACKUP); return true; }
    if (cmd == UC_DISKS_REMOTE_IMAGE) return dk_remote_show(U.want_file[0] ? U.want_file : NULL);
    if (cmd == UC_DISKS_TRIAL) return dk_trial_show(dk_disk() && !dk_disk()->system ? dk_disk() : NULL);
    if (cmd == UC_DISKS_IMAGE) { ui_image_cmd(cmd, NULL); return true; }
    if (dk_rmenu_cmd(cmd) || dk_pools_cmd(cmd) || dk_wipe_cmd(cmd) || dk_start_cmd(cmd) || dk_netboot_cmd(cmd)) return true;
    if (dk_pool_cmd(cmd) || dk_net_cmd(cmd)) return true;
    if (dk_recover_cmd(cmd, U.want_file[0] ? U.want_file : NULL)) return true;
    if (planned(disk_now()) && (cmd == UC_DISKS_CLONE_PART || cmd == UC_DISKS_COMPARE || cmd == UC_DISKS_CLONE || dk_edit_op(cmd) >= 0 || cmd == UC_DISKS_ERASE || cmd == UC_DISKS_BASIC)) { app_toast("This disk has planned changes. Run them or clear the list first."); return true; }
    if (dk_clone_cmd(cmd, U.want_file[0] ? U.want_file : NULL)) return true;
    if (cmd == UC_DISKS_FILES) return dk_part_files(dk_disk(), dk_part());
    if (dk_is_tool(cmd)) return dk_tool_cmd(cmd, U.want_file[0] ? U.want_file : NULL);
    if (dk_is_care(cmd)) return dk_care_cmd(cmd);
    if (cmd == UC_DISKS_PLANNED) { dk_page(DK_DISKS); return dk_planned_show(); }
    if (cmd == UC_DISKS_CONTINUE) return sheet_open(DISK_OP_RESUME);
    if (U.page != DK_DISKS && planned(disk_now())) dk_page(DK_DISKS);      /* only this page has the disk with its planned changes, and the next one starts from there */
    for (int i = 0; i < countof(acts); i++) if (acts[i].cmd == cmd) return sheet_open((DiskOp)acts[i].op);
    for (int i = 0; i < countof(more_acts); i++) if (more_acts[i].cmd == cmd) return sheet_open(more_acts[i].op);
    return false;
}

/* The drive and the action of a command, when there is a list. */
static void want_apply(void) {
    if (!U.list) return;
    int cmd = U.want_cmd;
    bool found = !U.want[0];
    for (int i = 0; !found && U.row && i < U.list->count; i++)
        for (int k = 0; !found && k < U.row[i].n; k++)
            if (U.row[i].seg[k].part && same_mount(U.row[i].seg[k].part->mount, U.want)) { U.d = i; U.s = k; U.show = 1; found = true; }
    if (!found) app_toast("Couldn't find %s in Disks.", U.want);
    U.want[0] = 0;
    U.want_cmd = 0;
    if (found && cmd && ui_disks_shown()) cmd_run(cmd);
}

static bool run_command(int cmd, Tab *t, const char *drive) {
    if (!t) return false;
    if (S.open && S.hidden && cmd != UC_DISKS && cmd != UC_DISKS_HEALTH && cmd != UC_DISKS_TOOLS && cmd != UC_DISKS_COPIES && cmd != UC_DISKS_IMAGES && cmd != UC_DISKS_BACKUPS && !dk_is_tool(cmd)) { S.hidden = false; return true; }
    snprintf(U.want, sizeof U.want, "%s", drive ? drive : "");
    U.want_cmd = cmd == UC_DISKS ? 0 : cmd;
    if (!ui_disks_on(t)) {
        if (t == active_tab()) app_show_files();   /* each other full view would hide this one */
        ui_safety_close(t);
        ui_clean_close(t);
        ui_library_close(t);
        ui_games_close(t);
        U.open = true;
        U.page = DK_DISKS;
        disks_session_keep(true);
        U.tab = t->uid;
        U.nav = t->nav;
        U.menu = false;
        app_end_edit();
        if (app.toast_cmd == UC_DISKS) app.toast_at = 0;   /* the view has a banner for it */
        read_start();
        if (!R.thread) want_apply();
        return true;    /* want_apply runs when the list comes */
    }
    if (U.read && !R.thread) want_apply();
    return true;
}

/* Each command of the group `disks`. It opens the view or a sheet, and it never starts a change. drive: "D:", or NULL for the selection. */
bool ui_disks_run(int cmd, Tab *t, const char *drive) {
    U.want_file[0] = 0;          /* the file of an earlier command does not go into this one */
    return run_command(cmd, t, drive);
}

bool ui_disks_guide(Tab *t, const char *word) {
    if (!ui_disks_run(UC_DISKS_TOOLS, t, NULL)) return false;
    dk_guide_show(word);
    return dk_guide_open();
}

static bool run_file(int cmd, Tab *t, const wchar_t *file) {
    U.want_file[0] = 0;
    if (file) u8_from_w(U.want_file, sizeof U.want_file, file, -1);
    return run_command(cmd, t, NULL);
}
bool ui_disks_remote(Tab *t, const char *what) {
    snprintf(U.want_file, sizeof U.want_file, "%s", what ? what : "");
    return run_command(UC_DISKS_REMOTE_IMAGE, t, NULL);
}
bool ui_disks_where(Tab *t, const wchar_t *file) { return run_file(UC_DISKS_WHERE, t, file); }
bool ui_disks_stick(int cmd, Tab *t, const wchar_t *file) { return run_file(cmd, t, file); }      /* also a stick with several systems, and Windows on a USB disk */
bool ui_disks_recover_file(Tab *t, const wchar_t *file) { return run_file(UC_DISKS_RECOVER, t, file); }

bool ui_disks_on(const Tab *t) { return U.open && t && t->uid == U.tab && t->nav == U.nav; }
void ui_disks_close(const Tab *t) { if (ui_disks_on(t)) close_view(); }
bool ui_disks_shown(void) { return ui_disks_on(active_tab()); }

/* A change is in work: the window must not close, and a drive must not go. */
bool ui_disks_busy(void) { return job_runs() || dk_rescue_runs() || dk_pool_runs() || dk_net_runs() || dk_recover_runs() || dk_wipe_runs() || dk_clone_runs() || dk_planned_runs() || dk_care_writes() || dk_start_runs() || dk_pools_runs() || dk_rmenu_runs(); }
void ui_disks_window_close(void) {
    if (dk_newpc_runs()) app_toast("Conqueror prepares Windows. Close it after that ends.");
    else if (dk_start_runs()) app_toast("Conqueror saves the start entries. Close it after that ends.");
    else if (dk_pools_runs()) app_toast("A change of a volume is in work. Close Conqueror after it ends.");
    else if (dk_rmenu_runs()) app_toast("Conqueror copies the rescue system. Close it after that ends.");
    else if (dk_pool_runs() || dk_net_runs()) app_toast("A change of a disk is in work. Close Conqueror after it ends.");
    else if (dk_care_writes()) app_toast("A format is in work. Close Conqueror after it ends.");
    else if (dk_clone_runs()) dk_clone_ask();
    else if (dk_planned_runs()) dk_planned_ask();
    else if (job_runs()) S.ask = true;
    else if (dk_wipe_runs()) dk_wipe_ask();
    else dk_recover_ask();
}

void ui_disks_frame(void) {
    static bool started;
    ui_copies_frame();
    ui_images_frame();
    dk_backup_frame();
    dk_off_frame();
    dk_trial_frame();
    dk_remote_frame();
    dk_clone_frame();
    dk_recover_frame();
    dk_wipe_frame();
    dk_start_frame();
    dk_pools_frame();
    dk_rmenu_frame();
    dk_pool_frame();
    dk_net_frame();
    U.frame++;
    read_take();
    dk_planned_frame();
    job_frame();
    dk_tool_frame();
    dk_health_frame(ui_disks_shown() && U.page == DK_HEALTH);
    dk_watch_frame();
    if (!started) {   /* once: tell about a disk job that did not finish. It reads one small file */
        started = true;
        DiskLeft left;
#ifdef CONQUEROR_DEV_TOOLS
        bool on = sample() ? disks_sample_left(&left) : disks_left(&left);
#else
        bool on = disks_left(&left);
#endif
        if (on) { app_toast("A disk job didn't finish."); app.toast_cmd = UC_DISKS; app.toast_cmd_label = "Show"; }
    }
    if (U.again && !R.thread && !job_runs() && !dk_clone_runs() && !dk_planned_writes()) read_start();
    if (!U.open) return;
    Tab *t = app_tab_by_uid(U.tab);
    if (!t || t->nav != U.nav) { close_view(); if (S.open && S.step != STEP_RUN) sheet_close(); dk_tool_free(); dk_care_free(); dk_bl_free(); return; }   /* the tab went, or it opened another folder */
    if (!ui_disks_shown()) return;
    if (!sample() && plat_disks_revision() != U.revision && bare_time() - U.read_at > 1.0) U.again = true;   /* a disk came, went or changed */
}

void ui_disks_quit(void) {
    dk_table_forget();
    ui_copies_quit();
    dk_planned_quit();
    dk_wipe_quit();
    dk_start_quit();
    dk_pools_quit();
    dk_rmenu_quit();
    dk_pool_quit();
    dk_net_quit();
    dk_recover_quit();                         /* it saves the map of a rescue */
    dk_clone_quit();                           /* before the snapshots of the images: it stops a clone at a safe place */
    dk_off_quit();
    dk_trial_quit();
    dk_remote_quit();
    dk_backup_quit();
    ui_images_quit();
    if (S.job) disks_job_free(S.job, 30000);   /* a job in work stops at a safe place first */
    S.job = NULL;
    sheet_close();
    dk_tool_free(); dk_care_free(); dk_bl_free(); dk_care_quit();
    dk_health_free();
    dk_watch_quit();
    disks_session_end(5000);
    if (R.thread) {
        bool done = plat_thread_join(R.thread, 2000);   /* a disk that does not answer must not hold the end of the program */
        plat_thread_free(R.thread);
        R.thread = NULL;
        if (!done) return;
        list_free(R.list);
        R.list = NULL;
    }
    overlay(false);
    rows_free();
    list_free(U.list);
    memset(&U, 0, sizeof U);
}
