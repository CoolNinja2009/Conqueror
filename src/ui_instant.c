/* ui_instant.c: instant files in the window (instant.h does the work, docs/plans/m22-instant-files.md is the design).
 *
 * - ui_transfer.c offers each copy without a conflict (ui_instant_offer). A worker thread looks through the sources. The
 *   copy then becomes an instant job, or it goes back to ui_transfer.c as an ordinary copy.
 * - The rows of the running jobs in the transfer panel, their end, and their Undo.
 * - The answers for other parts: which items must stay (the originals, the drive), and which files get no cloud mark.
 *
 * A job goes on when Conqueror closes. The next Conqueror shows it again. */
#include "app.h"
#include "ui_seeds.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "db.h"
#include "instant.h"
#include "ops.h"
#include "picker.h"
#include "plat/plat_file.h"
#include "plat/plat_proc.h"
#include "plat/plat_time.h"
#include "util.h"

#ifdef _WIN32
#define HELPER L"ConquerorInstant.exe"
#else
#define HELPER L"ConquerorInstant"
#endif
#define SHOWN 3                         /* the jobs that the panel shows */
#define MAX_JOBS 32

typedef struct Job {
    uint64_t id;
    InstantStatus st;
    InstantItems items;
    char title[NAME_MAX_U8], dest[NAME_MAX_U8], place[NAME_MAX_U8];   /* place: the drive or share of the sources */
    bool slow;                          /* place can go away: a card, a stick, a share */
    bool ours;                          /* this window started it */
    bool ready, stopping, undo;
    uint32_t tab, undo_mark;
    double started, asked, over;        /* over: when another window's job ended */
} Job;

static struct {
    Job job[MAX_JOBS];
    int n;
    wchar_t state[ADDR_MAX], exe[ADDR_MAX];
    int on;                             /* 0: not read yet, 1: on, -1: off */
    double next;
    bool attached, test;                /* test: CONQUEROR_INSTANT_LIMIT makes each source a slow one (instant_helper.c) */
} I;

/* The look through the sources of one copy. */
static struct {
    PlatThread *thread;
    PlatAtomic done, cancel;
    wchar_t **paths, *dest;
    int n;
    bool ok;
    uint64_t id;
    uint32_t tab;
} S;

/* ---- on or off ------------------------------------------------------------------------------------------------------ */

static bool ready(void) {
    if (!I.state[0]) {
        db_state_dir(I.state, ADDR_MAX);
        wchar_t limit[16];
        I.test = plat_env_get(L"CONQUEROR_INSTANT_LIMIT", limit, 16) > 0;
        wchar_t me[ADDR_MAX], dir[ADDR_MAX];
        if (!plat_exe_path(me, ADDR_MAX) || !path_parent(me, dir, ADDR_MAX) || !path_join(I.exe, ADDR_MAX, dir, HELPER) ||
            plat_attrs(I.exe) == PLAT_ATTR_INVALID) I.exe[0] = 0;
    }
    return I.state[0] && I.exe[0] && !picker_active();
}

bool ui_instant_enabled(void) {
    if (!I.on) I.on = db_get_bool("instant.enabled", true) ? 1 : -1;
    return I.on > 0;
}
void ui_instant_set_enabled(bool on) {
    I.on = on ? 1 : -1;
    db_set_bool("instant.enabled", on);
}

/* ---- the offer ------------------------------------------------------------------------------------------------------- */

static unsigned scan(void *arg) {
    (void)arg;
    InstantPlan *p = instant_scan((const wchar_t *const *)S.paths, S.n, S.dest, &S.cancel, NULL);
    if (p) {
        InstantTotals t = instant_totals(p);
        t.slow_source |= I.test;
        S.ok = instant_worth(&t) && !plat_atomic_get(&S.cancel) && instant_submit(p, I.state, &S.id);
        instant_plan_free(p);
    }
    plat_atomic_set(&S.done, 1);
    app_wake();
    return 0;
}

static void scan_free(void) {
    if (S.thread) { plat_thread_join(S.thread, PLAT_FOREVER); plat_thread_free(S.thread); }
    for (int i = 0; i < S.n; i++) free(S.paths[i]);
    free(S.paths);
    free(S.dest);
    memset(&S, 0, sizeof S);
}

bool ui_instant_offer(const wchar_t *const *paths, int n, const wchar_t *dest, uint32_t tab) {
    if (S.thread || n < 1 || I.n >= MAX_JOBS || !ui_instant_enabled() || !ready()) return false;
    if (ui_seeds_near(dest)) return false;   /* one folder has one owner: a folder with seeds gets an ordinary copy */
    /* A few small files need no thread and no wait. */
    InstantTotals t = { 0 };
    wchar_t root[ADDR_MAX];
    for (int i = 0; i < n; i++) {
        PlatStat st;
        if (!plat_stat(paths[i], &st)) return false;
        if (st.attrs & PLAT_ATTR_DIRECTORY) { t.bytes = UINT64_MAX; break; }
        t.bytes += st.size;
        t.files++;
    }
    PlatDriveType kind = plat_volume_root(paths[0], root, ADDR_MAX) ? plat_drive_type(root) : PLAT_DRIVE_UNKNOWN;
    t.slow_source = I.test || kind == PLAT_DRIVE_REMOVABLE || kind == PLAT_DRIVE_REMOTE || kind == PLAT_DRIVE_CDROM;
    if (!instant_worth(&t)) return false;
    S.paths = calloc((size_t)n, sizeof *S.paths);
    S.dest = w_dup(dest);
    for (int i = 0; S.paths && i < n; i++) if ((S.paths[S.n] = w_dup(paths[i])) != NULL) S.n++;
    S.tab = tab;
    if (!S.paths || !S.dest || S.n != n || !(S.thread = plat_thread_start(scan, NULL))) { scan_free(); return false; }
    return true;
}

static Job *job_add(uint64_t id) {
    if (I.n >= MAX_JOBS) return NULL;
    Job *j = &I.job[I.n];
    memset(j, 0, sizeof *j);
    if (!instant_items(I.state, id, &j->items) || !j->items.n) { instant_items_free(&j->items); return NULL; }
    j->id = id;
    j->started = bare_time();
    if (j->items.n == 1) {
        char name[NAME_MAX_U8];
        u8_from_w(name, sizeof name, path_leaf(j->items.to[0]), -1);
        snprintf(j->title, sizeof j->title, "\"%.*s\"", (int)sizeof j->title - 4, name);
    } else snprintf(j->title, sizeof j->title, "%d items", j->items.n);
    u8_from_w(j->dest, sizeof j->dest, path_leaf(j->items.dest), -1);
    wchar_t root[ADDR_MAX];
    if (plat_volume_root(j->items.from[0], root, ADDR_MAX)) {
        PlatDriveType kind = plat_drive_type(root);
        j->slow = kind == PLAT_DRIVE_REMOVABLE || kind == PLAT_DRIVE_REMOTE || kind == PLAT_DRIVE_CDROM;
        u8_from_w(j->place, sizeof j->place, path_leaf(root), -1);
    }
    I.n++;
    return j;
}

static void job_remove(Job *j) {
    instant_items_free(&j->items);
    int k = (int)(j - I.job);
    memmove(j, j + 1, sizeof *j * (size_t)(I.n - k - 1));
    I.n--;
}

static void launch(Job *j) {
    j->asked = bare_time();
    instant_launch(I.exe, I.state);
}

/* 0: the look is not complete. 1: the copy is an instant job now. -1: make an ordinary copy. */
int ui_instant_answer(void) {
    if (!S.thread) return -1;
    if (!plat_atomic_get(&S.done)) return 0;
    bool ok = S.ok;
    if (ok) {
        Job *j = job_add(S.id);
        if (j) {
            j->ours = true;
            j->tab = S.tab;
            j->undo_mark = ui_undo_mark();
            launch(j);
        } else instant_launch(I.exe, I.state);
        I.next = 0;
    }
    scan_free();
    return ok ? 1 : -1;
}

static bool same(const wchar_t *a, const wchar_t *b, size_t n) {
#ifdef _WIN32
    return !_wcsnicmp(a, b, n);
#else
    return !wcsncmp(a, b, n);
#endif
}

/* ---- the jobs, each frame ----------------------------------------------------------------------------------------------- */

static void select_first(const Job *j) {
    Tab *t = NULL;
    for (int i = 0; i < app.tab_count; i++) if (app.tabs[i]->uid == j->tab) t = app.tabs[i];
    if (app.pane2 && app.pane2->uid == j->tab) t = app.pane2;
    if (!t || t->kind != LOC_DIR || !t->path || tab_searching(t) || !same(t->path, j->items.dest, SIZE_MAX / sizeof *t->path)) return;
    char name[NAME_MAX_U8];
    u8_from_w(name, sizeof name, path_leaf(j->items.to[0]), -1);
    tab_select_soon(t, name);
}

/* The end of a job. True when the job can go from the list. */
static bool job_ended(Job *j) {
    if (!j->ours && !j->over) { j->over = bare_time(); return false; }
    if (!j->ours && bare_time() - j->over < 2.0) return false;       /* the window that started it tells the end */
    InstantStatus st = j->st;
    if (st.state == INSTANT_REFUSED) {
        if (ui_xfer_busy() || ui_ops_busy()) return false;
        if (!instant_forget(I.state, j->id)) return true;
        if (j->ours && !j->stopping) ui_xfer_plain_copy((const wchar_t *const *)j->items.from, j->items.n, j->items.dest, j->tab);
        else if (!j->ours) app_toast("Couldn't start the copy to %s. Paste it again.", j->dest);
        return true;
    }
    if (!instant_forget(I.state, j->id)) return true;                /* another window was first */
    ui_sizes_after_ops();
    bool undo = ui_undo_copies((const wchar_t *const *)j->items.to, j->items.n, j->title);
    if (st.state == INSTANT_STOPPED) {
        if (j->undo && undo) ui_undo();
        else if (j->undo) app_toast("Undid the copy.");
        else if (!undo) app_toast("Stopped. Nothing was copied.");
        else app_toast(st.files_total == 1 ? "Stopped. %u of %u file was copied." : "Stopped. %u of %u files were copied.",
                       st.files, st.files_total);
        if (undo && !j->undo) ui_undo_toast();
        return true;
    }
    if (!undo) return true;                                          /* the user deleted the result in the meantime */
    char failed[NAME_MAX_U8];
    u8_from_w(failed, sizeof failed, st.failed_name, -1);
    if (st.failed == 1) app_toast("Copied %s to %s, but couldn't read \"%s\".", j->title, j->dest, failed);
    else if (st.failed) app_toast("Copied %s to %s, but couldn't read %u files, such as \"%s\".", j->title, j->dest, st.failed, failed);
    else if (j->slow) app_toast("Copied %s to %s. You can remove %s.", j->title, j->dest, j->place);
    else app_toast("Copied %s to %s", j->title, j->dest);
    ui_undo_toast();
    return true;
}

void ui_instant_update(void) {
    if (!I.attached) {
        I.attached = true;
        if (!ready()) return;
        uint64_t ids[MAX_JOBS];
        int n = instant_jobs(I.state, ids, MAX_JOBS);
        for (int i = 0; i < n; i++) job_add(ids[i]);
    }
    if (!I.n) return;
    if (bare_time() < I.next) { bare_wake_in((float)(I.next - bare_time())); return; }
    I.next = bare_time() + 0.1;
    bare_wake_in(0.1f);
    for (int i = 0; i < I.n; i++) {
        Job *j = &I.job[i];
        InstantStatus st;
        bool have = instant_status(I.state, j->id, &st);
        if (have) j->st = st;
        double wait = bare_time() - (j->asked ? j->asked : j->started);
        /* The helper writes its state all the time. When it is silent, start it again: a second one ends at once. */
        bool silent = have ? plat_time_now() > j->st.when + 5 * PLAT_FILETIME_PER_SECOND : bare_time() - j->started > 1.5;
        if (!(have && instant_ended(j->st.state)) && silent && (!j->asked || wait > 5.0)) {
            uint64_t one;
            if (!have && !instant_jobs(I.state, &one, 1)) { job_remove(j); i--; continue; }
            launch(j);
        }
        if (!have) continue;
        if (!j->ready && j->st.state >= INSTANT_COPYING && !instant_ended(j->st.state)) {
            j->ready = true;
            if (j->ours) select_first(j);
        }
        if (instant_ended(j->st.state) && job_ended(j)) { job_remove(j); i--; }
    }
}

void ui_instant_quit(void) {
    if (S.thread) {
        plat_atomic_set(&S.cancel, 1);
        /* a job that was written goes on without this window */
        plat_thread_join(S.thread, PLAT_FOREVER);
        if (S.ok) instant_launch(I.exe, I.state);
    }
    scan_free();
    while (I.n) job_remove(&I.job[0]);
}

/* Ctrl+Z when the last thing that the user did is a copy that still runs. */
bool ui_instant_undo(void) {
    for (int i = I.n - 1; i >= 0; i--) {
        Job *j = &I.job[i];
        if (!j->ours || j->undo || j->undo_mark != ui_undo_mark() || instant_ended(j->st.state)) continue;
        j->undo = j->stopping = true;
        instant_stop(I.state, j->id);
        return true;
    }
    return false;
}

/* ---- questions of other parts ---------------------------------------------------------------------------------------------- */

static bool below(const wchar_t *path, const wchar_t *dir) {      /* path is dir, or an item in it */
    size_t n = wcslen(dir);
    return same(path, dir, n) && (!path[n] || path[n] == PLAT_SEP || (n && dir[n - 1] == PLAT_SEP));
}

bool ui_instant_needs(const wchar_t *const *paths, int n) {
    for (int i = 0; i < I.n; i++) {
        Job *j = &I.job[i];
        if (instant_ended(j->st.state)) continue;
        for (int k = 0; k < n; k++)
            for (int m = 0; paths[k] && m < j->items.n; m++) {
                if (!below(paths[k], j->items.from[m]) && !below(j->items.from[m], paths[k]) && !below(paths[k], j->items.to[m]) &&
                    !below(j->items.to[m], paths[k])) continue;
                app_toast("%s is still being copied. Stop the copy or wait until it finishes.", j->title);
                return true;
            }
    }
    return false;
}

const char *ui_instant_uses_drive(const wchar_t *root) {
    for (int i = 0; i < I.n; i++) {
        Job *j = &I.job[i];
        if (instant_ended(j->st.state)) continue;
        for (int m = 0; m < j->items.n; m++)
            if (below(j->items.from[m], root) || below(j->items.to[m], root)) return j->title;
    }
    return NULL;
}

bool ui_instant_covers(const wchar_t *dir) {
    for (int i = 0; dir && i < I.n; i++) {
        const Job *j = &I.job[i];
        for (int m = 0; m < j->items.n; m++)
            if (below(dir, j->items.to[m])) return true;
        if (same(dir, j->items.dest, SIZE_MAX / sizeof *dir)) return true;
    }
    return false;
}

/* ---- the panel ----------------------------------------------------------------------------------------------------------------- */

bool ui_instant_panel_wanted(void) {
    for (int i = 0; i < I.n; i++)
        if (!instant_ended(I.job[i].st.state) && (I.job[i].ready || bare_time() - I.job[i].started > 0.6)) return true;
    return false;
}

static void card(Job *j, int k) {
    char title[NAME_MAX_U8 + 64], sub[NAME_MAX_U8 + 160], done[32], total[32], pct[16];
    const InstantStatus *s = &j->st;
    float part = s->total ? (float)((double)s->bytes / (double)s->total) : 0;
    fmt_size(done, sizeof done, s->bytes);
    fmt_size(total, sizeof total, s->total);
    const char *place = j->place[0] ? j->place : "the drive";
    snprintf(title, sizeof title, j->ready ? j->items.n == 1 ? "%s is ready to use" : "%s are ready to use" : "Preparing %s", j->title);
    bool warn = false;
    if (j->stopping) snprintf(sub, sizeof sub, "Stopping");
    else if (s->state == INSTANT_NO_SOURCE) { warn = true; snprintf(sub, sizeof sub, "Connect %s again to finish the copy.", place); }
    else if (s->state == INSTANT_NO_TARGET) { warn = true; snprintf(sub, sizeof sub, "Connect the drive of %s again to finish the copy.", j->dest); }
    else if (s->state == INSTANT_DISK_FULL) { warn = true; snprintf(sub, sizeof sub, "The drive of %s is full. Free up space to finish the copy.", j->dest); }
    else if (s->state == INSTANT_FINISHING) snprintf(sub, sizeof sub, "Finishing");
    else if (!j->ready) snprintf(sub, sizeof sub, "To %s", j->dest);
    else if (j->slow) snprintf(sub, sizeof sub, "%s of %s copied. Keep %s connected.", done, total, place);
    else snprintf(sub, sizeof sub, "%s of %s copied. Keep the originals.", done, total);
    bare_column(.id = BARE_IDI("instant_card", k), .width = 380, .padding = 16, .gap = 9, .radius = L.liquid ? 20.0f : 8.0f,
                .a11y = { .role = BARE_ROLE_GROUP, .label = title },
                .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 }, .color = L.liquid ? BARE_RGBA(0, 0, 0, 0) : L.bar,
                .border = 1, .border_color = L.hairline, .shadow = L.float_shadow, .animate = L.ui) {
        bare_text(title, .font = app.font, .size = L.font, .weight = BARE_SEMIBOLD, .color = L.text, .nowrap = true, .ellipsis = true,
                  .shadow = L.text_shadow);
        bare_text(sub, .font = app.font, .size = 12.5f, .color = warn ? L.danger : L.muted, .shadow = L.text_shadow);
        snprintf(pct, sizeof pct, "%d%%", (int)(part * 100));
        bare_row(.width = BARE_GROW, .height = 4, .radius = 2, .color = L.hairline,
                 .a11y = { .role = BARE_ROLE_PROGRESS, .label = title, .value = pct, .now = part * 100, .max = 100 }) {
            bare_box(.width = 348.0f * part, .height = 4, .radius = 2, .color = L.accent, .animate = L.fast);
        }
        bare_row(.width = BARE_GROW, .justify = BARE_END) {
            if (ui_button(BARE_IDI("instant_stop", k), 0, j->stopping ? "Stopping" : "Stop", !j->stopping, false).clicked) {
                j->stopping = true;
                instant_stop(I.state, j->id);
            }
        }
    }
}

void ui_instant_panel(void) {
    int shown = 0;
    for (int i = 0; i < I.n && shown < SHOWN; i++) {
        Job *j = &I.job[i];
        if (instant_ended(j->st.state) || (!j->ready && bare_time() - j->started <= 0.6)) continue;
        card(j, shown++);
    }
}
