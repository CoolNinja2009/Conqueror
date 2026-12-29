/* ui_download.c: the download manager in the UI (docs/plans/m12-downloads.md, section 6). ConquerorRemote.exe runs
 * the downloads (remote.h); this file shows them.
 *
 * - The Downloads tab (a workspace, as the video editor is): the list, the detail pane (General, Files, Peers,
 *   Trackers, Log), the speed graph, and the actions of the selected download.
 * - The add sheet, the sheet that selects the links of a page, the limits sheet, and the install of aria2 and
 *   yt-dlp with winget.
 * - The end of a download: the rules (rules_on_download_finished) and the send to a paired computer.
 *
 * Two threads talk to the process: the watch thread reads the events, and the worker thread runs the requests one
 * after the other. The UI thread never waits for the pipe. */
#include "plat/plat_launch.h"
#include "app.h"
#include "db.h"
#include "remote.h"
#include "rules_engine.h"
#include "ui_commands.h"
#include "ui_net.h"
#include "util.h"
#include "vedit/vedit.h"
#include "plat/plat_paths.h"
#include "plat/plat_ui.h"
#include "plat/plat_text.h"
#include "plat/plat_clip.h"
#include "plat/plat_shell.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define HISTORY 90          /* seconds of the speed graph */
#define DETAIL_MS 1500      /* the detail pane asks again after this time */

/* ---- wording ---------------------------------------------------------------------------------------------------- */

static const char *const T_TAB = "Downloads";

/* ---- the model ---------------------------------------------------------------------------------------------- */

typedef enum JobKind { J_ADD, J_CTRL, J_DETAIL, J_SET, J_CHOOSE } JobKind;

typedef struct Job {
    struct Job *next;
    JobKind kind;
    uint32_t id;
    int op;
    uint64_t a, b, c;
    uint32_t flags;
    char *s1, *s2, *s3, *s4;          /* add: link, folder, send to, referrer */
    char **urls;                      /* choose */
    int count;
    bool show_choose;                 /* add: open the choose sheet when the page is checked */
} Job;

typedef struct Done {
    struct Done *next;
    JobKind kind;
    int rc;
    uint32_t id;
    int what;
    bool show_choose;
    char msg[512];
    char *text;                       /* detail */
} Done;

static struct {
    bool init, started, quit;
    PlatLock lock;                    /* the queues below */
    PlatCond cond;
    PlatThread *watcher, *worker;
    RemoteDlEvent *events;            /* from the watch thread, in order */
    int event_count, event_cap;
    Job *jobs, *jobs_tail;
    Done *done, *done_tail;
} Q;

static struct {
    RemoteDlEvent *rows;              /* the list, in the order of the process (position) */
    int count, cap;
    RemoteDlEvent all;                /* id 0: speeds, limits, tools */
    bool have_all;
    bool shown, tab;                  /* the workspace shows; the tab is in the strip */
    uint32_t sel, menu_id;
    BareVec2 menu_at;
    int filter, menu_hot;
    char query[128];
    int detail_tab;                   /* 0 General, 1 Files, 2 Peers, 3 Trackers, 4 Log */
    char *detail;                     /* the text of the detail tab (lines, fields separated by tabs) */
    uint32_t detail_id;
    int detail_what;
    uint64_t detail_at;               /* plat_ticks_ms of the last request */
    bool detail_busy;
    float down[HISTORY], up[HISTORY]; /* bytes/s, the newest at the end */
    uint64_t sample_at;
    uint64_t start_at;                /* the start after a restart: when (plat_ticks_ms), 0 none */
    uint32_t choose_next;             /* open the choose sheet when this download is a page */
    /* the install of aria2 or yt-dlp */
    PlatProc *install;
    PlatAtomic install_done;
    const char *install_name;
} D;

typedef enum Sheet { SH_NONE, SH_ADD, SH_CHOOSE, SH_LIMITS, SH_SCHEDULE, SH_REMOVE } Sheet;

static struct {
    Sheet open;
    bool focus;
    char url[2048];
    char folder[1024];
    char start[16];                   /* "HH:MM" or "" */
    char limit[16];                   /* KB/s or "" */
    char peer[160];
    bool audio, paused;
    char error[256];
    /* choose */
    uint32_t id;
    char *links;                      /* the text of WHAT_LINKS (owned) */
    char **url_of, **kind_of, **name_of;
    bool *pick;
    int link_count;
    /* limits */
    char down[16], up[16], active[8];
} S;

/* ---- the threads ---------------------------------------------------------------------------------------------- */

static bool on_event(const RemoteDlEvent *e, void *user) {
    (void)user;
    plat_lock(&Q.lock);
    if (Q.event_count == Q.event_cap) {
        int cap = Q.event_cap ? Q.event_cap * 2 : 64;
        RemoteDlEvent *n = realloc(Q.events, (size_t)cap * sizeof *n);
        if (n) { Q.events = n; Q.event_cap = cap; }
    }
    if (Q.event_count < Q.event_cap) Q.events[Q.event_count++] = *e;
    bool go = !Q.quit;
    plat_unlock(&Q.lock);
    app_wake();
    return go;
}

static unsigned watch_main(void *arg) {
    (void)arg;
    for (;;) {
        RemoteError err;
        remote_dl_watch(on_event, NULL, &err);
        plat_lock(&Q.lock);
        /* The process ended (or did not start): wait, then watch again (that starts it again). */
        if (!Q.quit) plat_cond_wait(&Q.cond, &Q.lock, 2000);
        bool quit = Q.quit;
        plat_unlock(&Q.lock);
        if (quit) break;
    }
    return 0;
}

static void job_free(Job *j) {
    free(j->s1);
    free(j->s2);
    free(j->s3);
    free(j->s4);
    for (int i = 0; i < j->count; i++) free(j->urls[i]);
    free(j->urls);
    free(j);
}

static void post_done(Done *d) {
    plat_lock(&Q.lock);
    if (Q.done_tail) Q.done_tail->next = d;
    else Q.done = d;
    Q.done_tail = d;
    plat_unlock(&Q.lock);
    app_wake();
}

/* The folder of the ffmpeg of the video editor, for yt-dlp (it joins video and sound). */
static void ffmpeg_folder(char *out, int cap) {
    out[0] = 0;
    wchar_t ffmpeg[PLAT_PATH_MAX], ffprobe[PLAT_PATH_MAX];
    vedit_tools(ffmpeg, ffprobe, PLAT_PATH_MAX);
    if (!ffmpeg[0]) return;
    wchar_t *slash = wcsrchr(ffmpeg, PLAT_SEP);
    if (slash) *slash = 0;
    u8_from_w(out, cap, ffmpeg, -1);
}

static void run_job(Job *j) {
    Done *d = calloc(1, sizeof *d);
    if (!d) return;
    d->kind = j->kind;
    d->id = j->id;
    d->what = j->op;
    d->show_choose = j->show_choose;
    RemoteError err = { 0 };
    switch (j->kind) {
    case J_ADD:
        d->rc = remote_dl_add(j->s1, j->s2, j->s3, j->flags, j->a, j->b, j->s4, &d->id, &err);
        break;
    case J_CTRL: d->rc = remote_dl_ctrl(j->id, j->op, j->a, &err); break;
    case J_DETAIL: d->rc = remote_dl_detail(j->id, j->op, &d->text, &err); break;
    case J_SET: {
        char ff[PLAT_PATH_MAX * 3];
        ffmpeg_folder(ff, sizeof ff);
        d->rc = remote_dl_set(j->a, j->b, (uint32_t)j->c, ff, &err);
        break;
    }
    case J_CHOOSE: d->rc = remote_dl_choose(j->id, (const char *const *)j->urls, j->count, &err); break;
    }
    if (d->rc != REMOTE_OK)
        snprintf(d->msg, sizeof d->msg, "%s", err.message[0] ? err.message : remote_error_text(d->rc));
    post_done(d);
}

static unsigned work_main(void *arg) {
    (void)arg;
    for (;;) {
        plat_lock(&Q.lock);
        while (!Q.jobs && !Q.quit) plat_cond_wait(&Q.cond, &Q.lock, PLAT_FOREVER);
        if (Q.quit) { plat_unlock(&Q.lock); break; }
        Job *j = Q.jobs;
        Q.jobs = j->next;
        if (!Q.jobs) Q.jobs_tail = NULL;
        plat_unlock(&Q.lock);
        run_job(j);
        job_free(j);
    }
    return 0;
}

static void start(void) {
    if (Q.started || Q.quit) return;
    Q.started = true;
    Q.watcher = plat_thread_start(watch_main, NULL);
    Q.worker = plat_thread_start(work_main, NULL);
}

static void push(Job *j) {
    start();
    plat_lock(&Q.lock);
    if (Q.jobs_tail) Q.jobs_tail->next = j;
    else Q.jobs = j;
    Q.jobs_tail = j;
    plat_cond_wake_all(&Q.cond);
    plat_unlock(&Q.lock);
}

static char *dup(const char *s) { return _strdup(s ? s : ""); }

static void ctrl(uint32_t id, int op, uint64_t value) {
    Job *j = calloc(1, sizeof *j);
    if (!j) return;
    j->kind = J_CTRL;
    j->id = id;
    j->op = op;
    j->a = value;
    push(j);
}

static void send_settings(void) {
    Job *j = calloc(1, sizeof *j);
    if (!j) return;
    j->kind = J_SET;
    j->a = (uint64_t)db_get_int("download.down", 0);
    j->b = (uint64_t)db_get_int("download.up", 0);
    j->c = (uint64_t)db_get_int("download.active", 3);
    push(j);
}

/* ---- helpers ------------------------------------------------------------------------------------------------- */

static void dl_size(uint64_t n, char *out, int cap) {
    if (n < 1024) snprintf(out, (size_t)cap, "%llu B", (unsigned long long)n);
    else if (n < (1ull << 20)) snprintf(out, (size_t)cap, "%.1f KB", n / 1024.0);
    else if (n < (1ull << 30)) snprintf(out, (size_t)cap, "%.1f MB", n / 1048576.0);
    else if (n < (1ull << 40)) snprintf(out, (size_t)cap, "%.2f GB", n / 1073741824.0);
    else snprintf(out, (size_t)cap, "%.2f TB", n / 1099511627776.0);
}

static void fmt_speed(uint64_t n, char *out, int cap) {
    if (!n) { snprintf(out, (size_t)cap, "\xE2\x80\x94"); return; }   /* an em dash */
    char s[32];
    dl_size(n, s, sizeof s);
    snprintf(out, (size_t)cap, "%s/s", s);
}

static void fmt_eta(const RemoteDlEvent *e, char *out, int cap) {
    out[0] = 0;
    if (e->state != REMOTE_DL_ACTIVE || !e->down || !e->total || e->done >= e->total) return;
    uint64_t s = (e->total - e->done) / e->down;
    if (s < 60) snprintf(out, (size_t)cap, "%llu s", (unsigned long long)s);
    else if (s < 3600) snprintf(out, (size_t)cap, "%llu min", (unsigned long long)(s / 60));
    else if (s < 86400) snprintf(out, (size_t)cap, "%llu h %llu min", (unsigned long long)(s / 3600), (unsigned long long)(s / 60 % 60));
    else snprintf(out, (size_t)cap, s / 86400 == 1 ? "%llu day" : "%llu days", (unsigned long long)(s / 86400));
}

static void fmt_clock(uint64_t unix_ms, char *out, int cap) {
    time_t t = (time_t)(unix_ms / 1000);
    struct tm tm;
    if (localtime_s(&tm, &t)) { out[0] = 0; return; }
    strftime(out, (size_t)cap, "%Y-%m-%d %H:%M", &tm);
}

static const char *state_text(const RemoteDlEvent *e) {
    switch (e->state) {
    case REMOTE_DL_CHECKING: return "Checking the link";
    case REMOTE_DL_QUEUED:
        if (D.have_all && (e->kind == REMOTE_DLK_FILE || e->kind == REMOTE_DLK_TORRENT) && !(D.all.flags & REMOTE_DLT_ARIA2))
            return "Waiting for aria2";
        if (D.have_all && e->kind == REMOTE_DLK_VIDEO && !(D.all.flags & REMOTE_DLT_YTDLP)) return "Waiting for yt-dlp";
        return "Waiting";
    case REMOTE_DL_ACTIVE:
        if (e->kind == REMOTE_DLK_TORRENT && !e->total) return "Getting the torrent data";
        return "Downloading";
    case REMOTE_DL_PAUSED: return "Paused";
    case REMOTE_DL_SEEDING: return "Seeding";
    case REMOTE_DL_FINISHED: return "Finished";
    case REMOTE_DL_FAILED: return "Failed";
    case REMOTE_DL_SCHEDULED: return "Scheduled";
    case REMOTE_DL_CHOOSE: return "Select links";
    default: return "";
    }
}

static const char *kind_text(uint8_t k) {
    switch (k) {
    case REMOTE_DLK_FILE: return "File";
    case REMOTE_DLK_TORRENT: return "Torrent";
    case REMOTE_DLK_VIDEO: return "Video page";
    case REMOTE_DLK_PAGE: return "Page";
    default: return "Link";
    }
}

static uint32_t kind_icon(uint8_t k) {
    switch (k) {
    case REMOTE_DLK_TORRENT: return IC_NETWORK;
    case REMOTE_DLK_VIDEO: return IC_VIDEO;
    case REMOTE_DLK_PAGE: return IC_LIST;
    default: return IC_DOWNLOAD;
    }
}

static RemoteDlEvent *row(uint32_t id) {
    for (int i = 0; i < D.count; i++)
        if (D.rows[i].id == id) return &D.rows[i];
    return NULL;
}

/* Bytes/s from "500", "500K", "2M", "1.5 MB" (no unit: KB/s). 0 for "" or "0". -1 when it is not a speed. */
static int64_t parse_speed(const char *s) {
    while (*s == ' ') s++;
    if (!*s) return 0;
    char *end;
    double v = strtod(s, &end);
    if (end == s || v < 0) return -1;
    while (*end == ' ') end++;
    double mul = 1024;
    if (*end == 'k' || *end == 'K') { mul = 1024; end++; }
    else if (*end == 'm' || *end == 'M') { mul = 1048576; end++; }
    else if (*end == 'g' || *end == 'G') { mul = 1073741824.0; end++; }
    else if (*end == 'b' || *end == 'B') { mul = 1; end++; }
    if (*end == 'B' || *end == 'b') end++;
    if (!_stricmp(end, "/s")) end += 2;
    while (*end == ' ') end++;
    if (*end) return -1;
    return (int64_t)(v * mul);
}

/* Unix ms of the next "HH:MM" (today, or tomorrow when it is past). 0 for "". -1 when it is not a time. */
static int64_t parse_clock(const char *s) {
    while (*s == ' ') s++;
    if (!*s) return 0;
    int h, m;
    char tail;
    if (sscanf(s, "%d:%d%c", &h, &m, &tail) != 2 || h < 0 || h > 23 || m < 0 || m > 59) return -1;
    time_t now = time(NULL);
    struct tm tm;
    if (localtime_s(&tm, &now)) return -1;
    tm.tm_hour = h;
    tm.tm_min = m;
    tm.tm_sec = 0;
    time_t at = mktime(&tm);
    if (at <= now) at += 86400;
    return (int64_t)at * 1000;
}

static void default_folder(char *out, int cap) {
    if (db_get_text("download.folder", out, (size_t)cap) && out[0]) return;
    wchar_t *w = plat_known_folder(PLAT_FOLDER_DOWNLOADS, 0);
    if (w) { u8_from_w(out, cap, w, -1); free(w); }
    else out[0] = 0;
}

/* ---- the hooks at the end of a download ------------------------------------------------------------------------ */

static void finished(const RemoteDlEvent *e) {
    wchar_t path[PLAT_PATH_MAX];
    if (!e->path[0] || w_from_u8(path, PLAT_PATH_MAX, e->path, -1) <= 0) return;
    rules_on_download_finished(path, e->url);
    if (e->send_to[0]) {
        const wchar_t *p = path;
        ui_net_send(e->send_to, &p, 1);
    } else if (!D.shown) {
        app_toast("Downloaded \"%s\".%s", e->name, (e->flags & REMOTE_DLF_NO_MARK) ? " Couldn't mark this file as downloaded from the internet." : "");
    }
}

/* ---- the frame ---------------------------------------------------------------------------------------------------- */

static void apply(const RemoteDlEvent *e) {
    if (e->id == 0) {
        D.all = *e;
        D.have_all = true;
        return;
    }
    RemoteDlEvent *r = row(e->id);
    if (e->state == REMOTE_DL_REMOVED) {
        if (r) {
            int i = (int)(r - D.rows);
            memmove(&D.rows[i], &D.rows[i + 1], (size_t)(D.count - i - 1) * sizeof *D.rows);
            D.count--;
        }
        if (D.sel == e->id) D.sel = 0;
        return;
    }
    if (!r) {
        if (D.count == D.cap) {
            int cap = D.cap ? D.cap * 2 : 32;
            RemoteDlEvent *n = realloc(D.rows, (size_t)cap * sizeof *n);
            if (!n) return;
            D.rows = n;
            D.cap = cap;
        }
        r = &D.rows[D.count++];
    }
    *r = *e;
    if (e->flags & REMOTE_DLF_JUST_FINISHED) finished(e);
    if (e->state == REMOTE_DL_CHOOSE && D.choose_next == e->id) {
        D.choose_next = 0;
        ui_download_choose(e->id);
    }
}

static int by_position(const void *a, const void *b) {
    const RemoteDlEvent *x = a, *y = b;
    return x->position < y->position ? -1 : x->position > y->position;
}

static void sheet_close(void);

void ui_download_frame(void) {
    if (!Q.init) return;
    /* Downloads that wait after a restart: start the process a moment after the window shows. */
    if (D.start_at && plat_ticks_ms() >= D.start_at) {
        D.start_at = 0;
        start();
        send_settings();
    }
    if (D.shown && (ui_coder_shown() || ui_vedit_shown())) D.shown = false;
    if (!Q.started) return;
    plat_lock(&Q.lock);
    int n = Q.event_count;
    RemoteDlEvent *ev = NULL;
    if (n) {
        ev = Q.events;
        Q.events = NULL;
        Q.event_count = Q.event_cap = 0;
    }
    Done *done = Q.done;
    Q.done = Q.done_tail = NULL;
    plat_unlock(&Q.lock);
    for (int i = 0; i < n; i++) apply(&ev[i]);
    free(ev);
    if (n > 1) qsort(D.rows, (size_t)D.count, sizeof *D.rows, by_position);
    while (done) {
        Done *d = done;
        done = d->next;
        switch (d->kind) {
        case J_ADD:
            if (d->rc != REMOTE_OK) app_toast("Couldn't add the download. %s", d->msg);
            else {
                if (d->show_choose) D.choose_next = d->id;
                if (!D.shown) app_toast("Download queued. Enter :download ui show to see progress.");
                D.sel = d->id;
            }
            break;
        case J_DETAIL:
            if (d->id == D.detail_id && d->what == D.detail_what) {
                free(D.detail);
                D.detail = d->text;
                d->text = NULL;
            }
            if (d->what == REMOTE_DLD_LINKS && S.open == SH_CHOOSE && S.id == d->id && !S.links && d->text) {
                S.links = d->text;   /* the choose sheet asked for the links */
                d->text = NULL;
            }
            D.detail_busy = false;
            break;
        default:
            if (d->rc != REMOTE_OK) app_toast("%s", d->msg);
            break;
        }
        free(d->text);
        free(d);
    }
    /* The speed graph: one sample each second. */
    uint64_t now = plat_ticks_ms();
    if (now - D.sample_at >= 1000) {
        D.sample_at = now;
        memmove(D.down, D.down + 1, (HISTORY - 1) * sizeof *D.down);
        memmove(D.up, D.up + 1, (HISTORY - 1) * sizeof *D.up);
        D.down[HISTORY - 1] = D.have_all ? (float)D.all.down : 0;
        D.up[HISTORY - 1] = D.have_all ? (float)D.all.up : 0;
    }
    /* The install of a tool ended: the process finds it in 5 s at most. */
    if (D.install && plat_atomic_get(&D.install_done)) {
        uint32_t code = 0;
        plat_proc_exit_code(D.install, &code);
        plat_proc_free(D.install);
        D.install = NULL;
        if (code) app_toast(W_INSTALLER " stopped before it installed %s (code %lu).", D.install_name, (unsigned long)code);
        else app_toast("%s is installed. Downloads waiting for it start in a few seconds.", D.install_name);
    }
}

/* ---- public ---------------------------------------------------------------------------------------------------- */

void ui_download_init(void) {
    plat_lock_init(&Q.lock);
    plat_cond_init(&Q.cond);
    Q.init = true;
    D.detail_tab = 0;
    if (remote_dl_pending()) D.start_at = plat_ticks_ms() + 1500;
}

void ui_download_stop(void) {
    if (!Q.init) return;
    plat_lock(&Q.lock);
    Q.quit = true;
    plat_cond_wake_all(&Q.cond);
    plat_unlock(&Q.lock);
}

void ui_download_quit(void) {
    if (!Q.init) return;
    ui_download_stop();
    /* remote_quit stopped the process: the calls that wait end now. A join before remote_quit waits the full time. */
    if (Q.watcher) { plat_thread_join(Q.watcher, 3000); plat_thread_free(Q.watcher); }
    if (Q.worker) { plat_thread_join(Q.worker, 3000); plat_thread_free(Q.worker); }
    Q.watcher = Q.worker = NULL;
}

bool ui_download_shown(void) { return D.shown; }
bool ui_download_tab_wanted(void) { return D.tab; }
void ui_download_tab_add(void) { D.tab = true; }

void ui_download_show(bool on) {
    if (on) {
        ui_coder_show(false);
        ui_vedit_show(false);
        if (!D.shown) {
            D.shown = true;
            D.tab = true;
            app.menu = MENU_NONE;
            app_end_edit();
        }
        start();
        if (!D.have_all) send_settings();
    } else {
        D.menu_id = 0;
        D.shown = false;
    }
}

void ui_download_close_tab(void) {
    D.menu_id = 0;
    D.shown = false;
    D.tab = false;
}

/* A real folder wins over the remembered Add destination. Never enqueue a truncated path. */
static bool destination(Tab *t, char *out, int cap) {
    if (t && t->kind == LOC_DIR && !t->arc && !t->remote && t->path && t->path[0]) {
        if (plat_utf16_to_utf8(t->path, -1, out, cap) > 0) return true;
        out[0] = 0;
        app_toast("The folder path is too long. Choose a shorter path.");
        return false;
    }
    default_folder(out, cap);
    return true;
}

/* Adds a download. folder NULL: the download folder of the settings. */
static bool add(const char *url, const char *folder, uint32_t flags, uint64_t at, uint64_t limit, const char *peer,
                const char *referrer, bool show_choose) {
    char dir[1024];
    if (folder && folder[0]) snprintf(dir, sizeof dir, "%s", folder);
    else default_folder(dir, sizeof dir);
    if (!dir[0]) { app_toast("Couldn't find your Downloads folder. Enter a folder."); return false; }
    Job *j = calloc(1, sizeof *j);
    if (!j) return false;
    j->kind = J_ADD;
    j->s1 = dup(url);
    j->s2 = dup(dir);
    j->s3 = dup(peer);
    j->s4 = dup(referrer);
    j->flags = flags;
    j->a = at;
    j->b = limit;
    j->show_choose = show_choose;
    if (!j->s1 || !j->s2 || !j->s3 || !j->s4) { job_free(j); return false; }
    if (!D.have_all) send_settings();
    push(j);
    return true;
}

static void sheet_close(void) {
    if (S.open == SH_CHOOSE) {
        free(S.links);
        free(S.url_of);
        free(S.kind_of);
        free(S.name_of);
        free(S.pick);
        S.links = NULL;
        S.url_of = S.kind_of = S.name_of = NULL;
        S.pick = NULL;
        S.link_count = 0;
    }
    S.open = SH_NONE;
}

void ui_download_add_sheet(const char *url) {
    sheet_close();
    memset(S.url, 0, sizeof S.url);
    if (url) snprintf(S.url, sizeof S.url, "%s", url);
    destination(active_tab(), S.folder, sizeof S.folder);
    S.start[0] = S.limit[0] = S.peer[0] = S.error[0] = 0;
    S.audio = S.paused = false;
    S.open = SH_ADD;
    S.focus = true;
}

void ui_download_choose(uint32_t id) {
    sheet_close();
    S.open = SH_CHOOSE;
    S.id = id;
    Job *j = calloc(1, sizeof *j);
    if (!j) return;
    j->kind = J_DETAIL;
    j->id = id;
    j->op = REMOTE_DLD_LINKS;
    push(j);
}

static unsigned wait_install(void *arg) {
    plat_wait((PlatProc *)arg, PLAT_FOREVER);
    plat_atomic_set(&D.install_done, 1);
    app_wake();
    return 0;
}

static void install(const char *name, PlatTool tool) {
    if (D.install) { app_toast(W_INSTALLER " is installing %s. Wait until it finishes.", D.install_name); return; }
    wchar_t cmd[256];
    PlatProcSpec spec = { .cmdline = cmd, .flags = PLAT_PROC_NEW_CONSOLE };
    PlatProc *p = plat_launch_install_command(tool, cmd, 256) ? plat_proc_start(&spec) : NULL;
    if (!p) {
        plat_ui_shell_open(L"open", tool == PLAT_TOOL_ARIA2 ? L"https://aria2.github.io/" : L"https://github.com/yt-dlp/yt-dlp#installation",
                           NULL, NULL, false);
        return;
    }
    D.install = p;
    D.install_name = name;
    plat_atomic_set(&D.install_done, 0);
    plat_thread_detach(wait_install, p);
    app_toast(W_INSTALLER " is installing %s in its own window. Answer any questions there.", name);
}

/* ---- commands ------------------------------------------------------------------------------------------------- */

static bool queue_action(int id);

bool ui_download_run(int id, Tab *t, const char *const *argv, int argc) {
    if (id >= UC_DL_OPEN && id <= UC_DL_PASTE) return queue_action(id);
    switch (id) {
    case UC_DOWNLOAD: {
        if (!argc) { ui_download_show(true); ui_download_add_sheet(NULL); return true; }
        char here[sizeof S.folder];
        const char *folder = argc > 1 ? argv[1] : NULL;
        if (folder && (!*folder || strlen(folder) >= sizeof here)) {
            app_toast("Choose a folder with a valid, shorter path.");
            return false;
        }
        if (!folder && !ui_cmd_unattended(NULL)) {
            if (!destination(t, here, sizeof here)) return false;
            folder = here;
        }
        if (folder) {
            wchar_t w[PLAT_PATH_MAX];
            if (w_from_u8(w, PLAT_PATH_MAX, folder, -1) <= 0 || !(plat_attrs(w) != PLAT_ATTR_INVALID && (plat_attrs(w) & PLAT_ATTR_DIRECTORY))) {
                app_toast("The folder \"%s\" doesn't exist.", folder);
                return false;
            }
        }
        return add(argv[0], folder, 0, 0, 0, NULL, NULL, true);
    }
    case UC_DOWNLOAD_UI:
        if (argc && !_stricmp(argv[0], "hide")) ui_download_show(false);
        else ui_download_show(true);
        return true;
    case UC_DOWNLOAD_PAUSE: ctrl(0, REMOTE_DLO_PAUSE, 0); return true;
    case UC_DOWNLOAD_RESUME: ctrl(0, REMOTE_DLO_RESUME, 0); return true;
    case UC_DOWNLOAD_LIMIT: {
        int64_t v = argc ? parse_speed(argv[0]) : 0;
        if (v < 0) { app_toast("Enter a speed, such as 500K or 2M. Enter 0 to remove the limit."); return false; }
        db_set_int("download.down", v);
        send_settings();
        if (v) {
            char s[32];
            fmt_speed((uint64_t)v, s, sizeof s);
            app_toast("Downloads use %s at most.", s);
        } else app_toast("Downloads have no speed limit.");
        return true;
    }
    default: return false;
    }
}

/* ---- the workspace ---------------------------------------------------------------------------------------------- */

#define IC_PAUSE 0xE769
#define IC_ARROW_UP 0xE74A
#define IC_ARROW_DOWN 0xE74B
#define IC_CLOCK 0xE823
#define IC_SPEED 0xEC4A

static void text(const char *s, BareColor c, float w) {
    if (w > 0) {
        bare_row(.width = w, .clip = true) {
            bare_text(s, .font = app.font, .size = L.font, .color = c, .nowrap = true, .ellipsis = true, .shadow = L.text_shadow);
        }
    } else {
        bare_text(s, .font = app.font, .size = L.font, .color = c, .nowrap = true, .ellipsis = true, .shadow = L.text_shadow);
    }
}

static void small(const char *s, BareColor c) {
    bare_text(s, .font = app.font, .size = 12.0f, .color = c, .nowrap = true, .ellipsis = true, .shadow = L.text_shadow);
}

static bool any_waits_for(uint32_t tool) {
    for (int i = 0; i < D.count; i++) {
        const RemoteDlEvent *e = &D.rows[i];
        bool open = e->state == REMOTE_DL_QUEUED || e->state == REMOTE_DL_ACTIVE || e->state == REMOTE_DL_CHECKING;
        if (!open) continue;
        if (tool == REMOTE_DLT_ARIA2 && (e->kind == REMOTE_DLK_FILE || e->kind == REMOTE_DLK_TORRENT)) return true;
        if (tool == REMOTE_DLT_YTDLP && e->kind == REMOTE_DLK_VIDEO) return true;
    }
    return false;
}

static void banner(const char *msg, BareId id, const char *button, const char *name, PlatTool pkg) {
    bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER, .pad = { 8, 12, 8, 12 }, .radius = L.liquid ? 12.0f : 4.0f,
             .color = L.accent_soft, .a11y = { .role = BARE_ROLE_TEXT, .label = msg }) {
        ui_icon(IC_INFO, 16, L.accent);
        bare_row(.width = BARE_GROW, .clip = true) {
            bare_text(msg, .font = app.font, .size = L.font, .color = L.text, .shadow = L.text_shadow);
        }
        if (ui_button(id, IC_DOWNLOAD, button, D.install == NULL, true).clicked) install(name, pkg);
    }
}

static void open_limits(void) {
    sheet_close();
    int64_t dn = db_get_int("download.down", 0), up = db_get_int("download.up", 0);
    S.down[0] = S.up[0] = 0;
    if (dn) snprintf(S.down, sizeof S.down, "%lld", (long long)(dn / 1024));
    if (up) snprintf(S.up, sizeof S.up, "%lld", (long long)(up / 1024));
    snprintf(S.active, sizeof S.active, "%lld", (long long)db_get_int("download.active", 3));
    S.error[0] = 0;
    S.open = SH_LIMITS;
    S.focus = true;
}

static void toolbar(void) {
    bool failed = false, clearable = false;
    for (int i = 0; i < D.count; i++) {
        if (D.rows[i].state == REMOTE_DL_FAILED) failed = true;
        if (D.rows[i].state == REMOTE_DL_FINISHED) clearable = true;
    }
    bare_row(.width = BARE_GROW, .gap = 6, .align = BARE_CENTER, .pad = { 8, 10, 6, 10 }) {
        if (ui_button(BARE_ID("dl_add"), IC_ADD, "Add", true, true).clicked) ui_cmd(UC_DOWNLOAD, active_tab());
        if (ui_icon_button(BARE_ID("dl_paste"), IC_LINK, true, "Paste links for review (Ctrl+V)").clicked)
            ui_cmd(UC_DL_PASTE, active_tab());
        if (ui_icon_button(BARE_ID("dl_pause_all"), IC_PAUSE, D.count > 0, "Pause all").clicked) ui_cmd(UC_DOWNLOAD_PAUSE, active_tab());
        if (ui_icon_button(BARE_ID("dl_resume_all"), IC_PLAY, D.count > 0, "Resume all").clicked) ui_cmd(UC_DOWNLOAD_RESUME, active_tab());
        if (ui_icon_button(BARE_ID("dl_retry_all"), IC_REFRESH, failed, "Retry all failed downloads").clicked)
            ui_cmd(UC_DL_RETRY_ALL, active_tab());
        if (ui_icon_button(BARE_ID("dl_clear"), IC_CHECK, clearable || failed, "Remove finished and failed downloads from the list").clicked)
            ui_cmd(UC_DL_CLEAR, active_tab());
        bare_box(.width = BARE_GROW);
        /* Each speed with its limit (event 0: done is the download limit, total the upload limit). */
        for (int k = 0; k < 2; k++) {
            uint64_t v = D.have_all ? (k ? D.all.up : D.all.down) : 0, lim = D.have_all ? (k ? D.all.total : D.all.done) : 0;
            char sp[32], ls[32], line[96];
            fmt_speed(v, sp, sizeof sp);
            snprintf(line, sizeof line, "%s %s", k ? "\xE2\x86\x91" : "\xE2\x86\x93", sp);
            text(line, L.muted, 0);
            if (lim) {
                fmt_speed(lim, ls, sizeof ls);
                snprintf(line, sizeof line, "(limit %s)", ls);
                small(line, L.muted);
            }
            if (!k) bare_box(.width = 8);
        }
        if (ui_icon_button(BARE_ID("dl_limits"), IC_SPEED, true, "Speed limits and downloads at the same time").clicked) ui_cmd(UC_DL_LIMITS, active_tab());
    }
    if (D.have_all && !(D.all.flags & REMOTE_DLT_ARIA2) && any_waits_for(REMOTE_DLT_ARIA2))
        banner("Files, torrents and magnet links need aria2. Install it, and the downloads start.",
               BARE_ID("dl_get_aria2"), "Install aria2", "aria2", PLAT_TOOL_ARIA2);
    else if (D.have_all && !(D.all.flags & REMOTE_DLT_YTDLP) && any_waits_for(REMOTE_DLT_YTDLP))
        banner("Video pages need yt-dlp. Install it, and the downloads start.", BARE_ID("dl_get_ytdlp"),
               "Install yt-dlp", "yt-dlp", PLAT_TOOL_YTDLP);
    else if (D.have_all && D.all.error[0] && any_waits_for(REMOTE_DLT_ARIA2)) {
        bare_row(.width = BARE_GROW, .pad = { 0, 12, 4, 12 }) { text(D.all.error, L.danger, 0); }
    }
}

#define COL_SIZE 86.0f
#define COL_PROG 130.0f
#define COL_STATE 150.0f
#define COL_DOWN 86.0f
#define COL_UP 78.0f
#define COL_ETA 76.0f
#define COL_PEERS 64.0f

static void header(void) {
    bare_row(.width = BARE_GROW, .height = 26, .gap = 10, .align = BARE_CENTER, .pad = { 0, 14, 0, 14 }) {
        bare_row(.width = BARE_GROW) { small("Name", L.muted); }
        bare_row(.width = COL_SIZE) { small("Size", L.muted); }
        bare_row(.width = COL_PROG) { small("Progress", L.muted); }
        bare_row(.width = COL_STATE) { small("Status", L.muted); }
        bare_row(.width = COL_DOWN) { small("Down", L.muted); }
        bare_row(.width = COL_UP) { small("Up", L.muted); }
        bare_row(.width = COL_ETA) { small("Time left", L.muted); }
        bare_row(.width = COL_PEERS) { small("Peers", L.muted); }
    }
    bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline);
}

static void open_item(const RemoteDlEvent *e) {
    if (!e->path[0]) return;
    wchar_t w[PLAT_PATH_MAX];
    if (w_from_u8(w, PLAT_PATH_MAX, e->path, -1) <= 0) return;
    const wchar_t *p = w;
    ui_cmd_on(UC_OPEN, active_tab(), &p, 1);
}

static void locate_item(const RemoteDlEvent *e) {
    wchar_t w[PLAT_PATH_MAX];
    const char *p = e->path[0] ? e->path : e->folder;
    if (w_from_u8(w, PLAT_PATH_MAX, p, -1) <= 0) return;
    ui_download_show(false);
    const wchar_t *pp = w;
    if (e->path[0]) ui_cmd_on(UC_LOCATE, active_tab(), &pp, 1);
    else app_new_tab(LOC_DIR, w, true);
}

static void ask_remove(uint32_t id) {
    sheet_close();
    S.id = id;
    S.audio = false;   /* here: "delete the files too" */
    S.open = SH_REMOVE;
}

static bool complete(const RemoteDlEvent *e) {
    return e->state == REMOTE_DL_FINISHED || e->state == REMOTE_DL_SEEDING;
}

static void show_menu(const RemoteDlEvent *e, BareVec2 at) {
    D.sel = D.menu_id = e->id;
    D.menu_at = at;
    D.menu_hot = -1;
    bare_focus(0);
}

static void activate(const RemoteDlEvent *e) {
    D.sel = e->id;
    ui_cmd(complete(e) ? UC_DL_OPEN : UC_DL_TOGGLE, active_tab());
}

static void list_row(const RemoteDlEvent *e) {
    bool sel = e->id == D.sel;
    bare_row(.id = BARE_IDI("dl_row", e->id), .width = BARE_GROW, .height = 32, .gap = 10, .align = BARE_CENTER,
             .pad = { 0, 14, 0, 10 }, .radius = L.liquid ? 8.0f : 3.0f, .focusable = true,
             .color = sel ? L.accent_soft : BARE_CLEAR, .hover = { .color = sel ? L.accent_soft : L.hover },
             .a11y = { .role = BARE_ROLE_LIST_ITEM, .label = e->name, .selected = sel }, .animate = L.fast) {
        BareState s = bare_this();
        if (s.clicked) D.sel = e->id;
        if (s.right_clicked) show_menu(e, bare_mouse());
        if (s.double_clicked) activate(e);
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER, .clip = true) {
            ui_icon(kind_icon(e->kind), 14, e->state == REMOTE_DL_FAILED ? L.danger : L.muted);
            text(e->name[0] ? e->name : e->url, L.text, 0);
        }
        char s1[32];
        if (e->total) dl_size(e->total, s1, sizeof s1);
        else snprintf(s1, sizeof s1, "\xE2\x80\x94");
        text(s1, L.muted, COL_SIZE);
        bare_row(.width = COL_PROG, .gap = 6, .align = BARE_CENTER) {
            float f = e->total ? (float)((double)e->done / (double)e->total) : 0.0f;
            if (e->state == REMOTE_DL_FINISHED || e->state == REMOTE_DL_SEEDING) f = 1.0f;
            if (f > 1) f = 1;
            bare_row(.width = 80, .height = 6, .radius = 3, .color = L.field) {
                bare_box(.width = 80 * f, .height = 6, .radius = 3,
                         .color = e->state == REMOTE_DL_FAILED ? L.danger : L.accent);
            }
            char pc[16];
            snprintf(pc, sizeof pc, "%d%%", (int)(f * 100));
            small(pc, L.muted);
        }
        char st[96];
        if (e->state == REMOTE_DL_SCHEDULED && e->start_at) {
            char c[32];
            fmt_clock(e->start_at, c, sizeof c);
            snprintf(st, sizeof st, "Starts at %s", strlen(c) > 11 ? c + 11 : c);
        } else snprintf(st, sizeof st, "%s", state_text(e));
        text(st, e->state == REMOTE_DL_FAILED ? L.danger : L.muted, COL_STATE);
        fmt_speed(e->down, s1, sizeof s1);
        text(s1, L.muted, COL_DOWN);
        fmt_speed(e->up, s1, sizeof s1);
        text(s1, L.muted, COL_UP);
        fmt_eta(e, s1, sizeof s1);
        text(s1, L.muted, COL_ETA);
        if (e->kind == REMOTE_DLK_TORRENT) snprintf(s1, sizeof s1, "%u (%u)", e->peers, e->seeds);
        else if (e->kind == REMOTE_DLK_FILE && e->state == REMOTE_DL_ACTIVE) snprintf(s1, sizeof s1, "%u", e->peers);
        else s1[0] = 0;
        text(s1, L.muted, COL_PEERS);
    }
}

static void graph(const char *title, BareId id, const float *v, BareColor c) {
    float most = 1;
    for (int i = 0; i < HISTORY; i++) if (v[i] > most) most = v[i];
    char top[32], line[64];
    fmt_speed((uint64_t)most, top, sizeof top);
    snprintf(line, sizeof line, "%s (top %s)", title, most > 1 ? top : "\xE2\x80\x94");
    small(line, L.muted);
    bare_row(.id = id, .width = HISTORY * 3, .height = 64, .gap = 1, .align = BARE_END, .radius = 4, .color = L.field,
             .a11y = { .role = BARE_ROLE_TEXT, .label = line }) {
        for (int i = 0; i < HISTORY; i++) {
            float h = v[i] > 0 ? 64.0f * v[i] / most : 0.0f;
            if (v[i] > 0 && h < 1) h = 1;
            bare_box(.width = 2, .height = h, .color = c);
        }
    }
}

static void detail_lines(int what) {
    if (!D.detail || !D.detail[0]) {
        const char *empty = what == REMOTE_DLD_PEERS ? "No peers." : what == REMOTE_DLD_TRACKERS ? "No trackers." :
                            what == REMOTE_DLD_LOG ? "No messages." : "No files yet.";
        small(D.detail_busy && !D.detail ? "Reading\xE2\x80\xA6" : empty, L.muted);
        return;
    }
    char *copy = _strdup(D.detail);
    if (!copy) return;
    int n = 0;
    for (char *line = copy, *next; line && *line && n < 400; line = next, n++) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        char *f[8] = { 0 };
        int k = 0;
        for (char *p = line; p && k < 8; k++) {
            f[k] = p;
            p = strchr(p, '\t');
            if (p) *p++ = 0;
        }
        for (int x = 0; x < 8; x++) if (!f[x]) f[x] = "";
        bare_row(.id = BARE_IDI("dl_dl", (uint32_t)n), .width = BARE_GROW, .height = 22, .gap = 10, .align = BARE_CENTER) {
            char a[32], b[32], c[96];
            switch (what) {
            case REMOTE_DLD_FILES: {   /* path, size, done, selected */
                uint64_t size = strtoull(f[1], NULL, 10), done = strtoull(f[2], NULL, 10);
                bare_row(.width = BARE_GROW, .clip = true) { small(f[0], L.text); }
                dl_size(size, a, sizeof a);
                bare_row(.width = 90) { small(a, L.muted); }
                snprintf(c, sizeof c, "%d%%", size ? (int)(done * 100 / size) : 0);
                bare_row(.width = 50) { small(c, L.muted); }
                break;
            }
            case REMOTE_DLD_PEERS:     /* address, client, down, up, percent, seeder */
                bare_row(.width = 170, .clip = true) { small(f[0], L.text); }
                bare_row(.width = BARE_GROW, .clip = true) { small(f[1][0] ? f[1] : "\xE2\x80\x94", L.muted); }
                fmt_speed(strtoull(f[2], NULL, 10), a, sizeof a);
                fmt_speed(strtoull(f[3], NULL, 10), b, sizeof b);
                snprintf(c, sizeof c, "\xE2\x86\x93 %s  \xE2\x86\x91 %s", a, b);
                bare_row(.width = 170) { small(c, L.muted); }
                snprintf(c, sizeof c, "%s%%%s", f[4][0] ? f[4] : "0", f[5][0] == '1' ? " (seed)" : "");
                bare_row(.width = 80) { small(c, L.muted); }
                break;
            case REMOTE_DLD_TRACKERS:
                bare_row(.width = BARE_GROW, .clip = true) { small(f[0], L.text); }
                snprintf(c, sizeof c, "Tier %s", f[1][0] ? f[1] : "1");
                bare_row(.width = 60) { small(c, L.muted); }
                break;
            default:
                bare_row(.width = BARE_GROW, .clip = true) { small(f[0], L.text); }
                break;
            }
        }
    }
    free(copy);
}

static void kv(const char *k, const char *v, BareColor c) {
    bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER) {
        bare_row(.width = 110) { small(k, L.muted); }
        bare_row(.width = BARE_GROW, .clip = true) { small(v, c); }
    }
}

static void general(const RemoteDlEvent *e) {
    char a[64], b[64], line[256];
    kv("Link", e->url, L.text);
    kv("Folder", e->folder, L.text);
    if (e->path[0]) kv("Saved as", e->path, L.text);
    snprintf(line, sizeof line, "%s%s", kind_text(e->kind), (e->flags & REMOTE_DLF_AUDIO) ? ", sound only" : "");
    kv("Kind", line, L.text);
    dl_size(e->done, a, sizeof a);
    dl_size(e->total, b, sizeof b);
    snprintf(line, sizeof line, "%s of %s", a, e->total ? b : "an unknown size");
    kv("Done", line, L.text);
    fmt_clock(e->added, a, sizeof a);
    kv("Added", a, L.text);
    if (e->start_at && e->state == REMOTE_DL_SCHEDULED) { fmt_clock(e->start_at, a, sizeof a); kv("Starts at", a, L.text); }
    if (e->limit) { fmt_speed(e->limit, a, sizeof a); kv("Speed limit", a, L.text); }
    if (e->send_to[0]) kv("Send to", ui_net_peer_name(e->send_to), L.text);
    if (e->state == REMOTE_DL_FINISHED || e->state == REMOTE_DL_SEEDING)
        kv("Mark", (e->flags & REMOTE_DLF_NO_MARK) ? "Couldn't mark this file as downloaded from the internet." :
                   PLAT_ROOT_LEN == 1 ? "The files are marked as downloaded from the internet." :
                   "Windows marked the files as downloaded from the internet and asks before it runs them.", L.text);
    if (e->error[0]) kv("Error", e->error, L.danger);
}

static void open_schedule(const RemoteDlEvent *e) {
    sheet_close();
    S.id = e->id;
    S.start[0] = 0;
    if (e->state == REMOTE_DL_SCHEDULED && e->start_at) {
        char c[32];
        fmt_clock(e->start_at, c, sizeof c);
        snprintf(S.start, sizeof S.start, "%s", strlen(c) > 11 ? c + 11 : c);
    }
    S.limit[0] = 0;
    if (e->limit) snprintf(S.limit, sizeof S.limit, "%llu", (unsigned long long)(e->limit / 1024));
    S.error[0] = 0;
    S.open = SH_SCHEDULE;
    S.focus = true;
}

static const char *toggle_label(const RemoteDlEvent *e) {
    switch (e->state) {
    case REMOTE_DL_PAUSED: return "Resume";
    case REMOTE_DL_FAILED: return "Retry";
    case REMOTE_DL_CHOOSE: return "Select links";
    case REMOTE_DL_SEEDING: return "Pause seeding";
    case REMOTE_DL_ACTIVE: case REMOTE_DL_QUEUED: case REMOTE_DL_SCHEDULED: return "Pause";
    default: return NULL;
    }
}

static bool available(int id, const RemoteDlEvent *e) {
    switch (id) {
    case UC_DL_OPEN: return e->path[0] != 0;   /* set at the end; a paused seed has it too */
    case UC_DL_LOCATE: return e->path[0] || e->folder[0];
    case UC_DL_FOLDER: case UC_DL_DIR: return e->folder[0] != 0;
    case UC_DL_TOGGLE: return toggle_label(e) != NULL;
    case UC_DL_NOW: return e->state == REMOTE_DL_SCHEDULED;
    case UC_DL_OPTIONS: return !complete(e) && e->state != REMOTE_DL_CHOOSE && e->state != REMOTE_DL_CHECKING;
    case UC_DL_AGAIN: case UC_DL_LINK: return e->url[0] != 0;
    case UC_DL_PATH: return e->path[0] != 0;
    case UC_DL_NAME: return e->name[0] != 0;
    case UC_DL_ERROR: return e->error[0] != 0;
    case UC_DL_TOP: case UC_DL_UP: return e != D.rows;
    case UC_DL_DOWN: case UC_DL_BOTTOM: return e != &D.rows[D.count - 1];
    case UC_DL_REMOVE: return true;
    default: return false;
    }
}

static bool queue_action(int id) {
    if (id == UC_DL_LIMITS) { open_limits(); return true; }
    if (id == UC_DL_RETRY_ALL) { ctrl(0, REMOTE_DLO_RETRY, 0); return true; }
    if (id == UC_DL_PASTE) {
        wchar_t *links = plat_clip_text(NULL);
        if (!links) { app_toast("Copy one or more links first."); return false; }
        char urls[sizeof S.url];
        int len = plat_utf16_to_utf8(links, -1, urls, sizeof urls);
        free(links);
        if (len <= 0) { app_toast("Paste fewer links at a time."); return false; }
        for (int i = 0; i < len; i++)
            if (urls[i] == '\r' || urls[i] == '\n' || urls[i] == '\t') urls[i] = ' ';
        ui_download_show(true);
        ui_download_add_sheet(urls);
        return true;
    }
    if (id == UC_DL_CLEAR) { ctrl(0, REMOTE_DLO_CLEAR, 0); return true; }
    RemoteDlEvent *e = row(D.sel);
    if (!D.shown || !e || !available(id, e)) {
        app_toast("Select a download that supports this action in Downloads.");
        return false;
    }
    const char *copy = NULL;
    switch (id) {
    case UC_DL_OPEN: open_item(e); break;
    case UC_DL_LOCATE: locate_item(e); break;
    case UC_DL_FOLDER: {
        wchar_t w[PLAT_PATH_MAX];
        if (w_from_u8(w, PLAT_PATH_MAX, e->folder, -1) <= 0) return false;
        ui_download_show(false);
        app_new_tab(LOC_DIR, w, true);
        break;
    }
    case UC_DL_TOGGLE:
        if (e->state == REMOTE_DL_CHOOSE) ui_download_choose(e->id);
        else ctrl(e->id, e->state == REMOTE_DL_PAUSED ? REMOTE_DLO_RESUME :
                  e->state == REMOTE_DL_FAILED ? REMOTE_DLO_RETRY : REMOTE_DLO_PAUSE, 0);
        break;
    case UC_DL_NOW: ctrl(e->id, REMOTE_DLO_START_NOW, 0); break;
    case UC_DL_OPTIONS: open_schedule(e); break;
    case UC_DL_AGAIN:
        ui_download_add_sheet(e->url);
        if (e->folder[0]) snprintf(S.folder, sizeof S.folder, "%s", e->folder);
        break;
    case UC_DL_LINK: copy = e->url; break;
    case UC_DL_PATH: copy = e->path; break;
    case UC_DL_DIR: copy = e->folder; break;
    case UC_DL_NAME: copy = e->name; break;
    case UC_DL_ERROR: copy = e->error; break;
    case UC_DL_TOP: ctrl(e->id, REMOTE_DLO_TOP, 0); break;
    case UC_DL_UP: ctrl(e->id, REMOTE_DLO_UP, 0); break;
    case UC_DL_DOWN: ctrl(e->id, REMOTE_DLO_DOWN, 0); break;
    case UC_DL_BOTTOM: ctrl(e->id, REMOTE_DLO_BOTTOM, 0); break;
    case UC_DL_REMOVE: ask_remove(e->id); break;
    default: return false;
    }
    if (copy) {
        wchar_t w[2048];
        if (w_from_u8(w, 2048, copy, -1) <= 0 || !plat_shell_clip_text(w)) {
            app_toast("Couldn't copy. Try again.");
            return false;
        }
        app_toast("Copied to the clipboard.");
    }
    return true;
}

static void actions(const RemoteDlEvent *e) {
    bare_row(.width = BARE_GROW, .gap = 6, .align = BARE_CENTER, .pad = { 6, 0, 6, 0 }) {
        Tab *t = active_tab();
        if (complete(e) && ui_button(BARE_ID("dl_open"), IC_OPEN, "Open", available(UC_DL_OPEN, e), true).clicked)
            ui_cmd(UC_DL_OPEN, t);
        if (toggle_label(e)) {
            bool pause = e->state == REMOTE_DL_ACTIVE || e->state == REMOTE_DL_QUEUED ||
                         e->state == REMOTE_DL_SCHEDULED || e->state == REMOTE_DL_SEEDING;
            if (ui_button(BARE_ID("dl_toggle"), pause ? IC_PAUSE : IC_PLAY, toggle_label(e), true, !pause).clicked)
                ui_cmd(UC_DL_TOGGLE, t);
        }
        if (available(UC_DL_NOW, e) && ui_button(BARE_ID("dl_now"), IC_PLAY, "Start now", true, false).clicked)
            ui_cmd(UC_DL_NOW, t);
        if (ui_icon_button(BARE_ID("dl_locate"), IC_FOLDER, available(UC_DL_LOCATE, e), "Show in folder").clicked)
            ui_cmd(UC_DL_LOCATE, t);
        if (ui_icon_button(BARE_ID("dl_copy"), IC_LINK, available(UC_DL_LINK, e), "Copy link").clicked)
            ui_cmd(UC_DL_LINK, t);
        if (ui_icon_button(BARE_ID("dl_up"), IC_ARROW_UP, available(UC_DL_UP, e), "Move up").clicked) ui_cmd(UC_DL_UP, t);
        if (ui_icon_button(BARE_ID("dl_down"), IC_ARROW_DOWN, available(UC_DL_DOWN, e), "Move down").clicked) ui_cmd(UC_DL_DOWN, t);
        if (available(UC_DL_OPTIONS, e) && ui_icon_button(BARE_ID("dl_opts"), IC_CLOCK, true, "Start time and speed limit").clicked)
            ui_cmd(UC_DL_OPTIONS, t);
        if (ui_button(BARE_ID("dl_more"), IC_LIST, "More", true, false).clicked) show_menu(e, bare_mouse());
        bare_box(.width = BARE_GROW);
        if (ui_button(BARE_ID("dl_remove"), IC_DELETE, "Remove", true, false).clicked) ui_cmd(UC_DL_REMOVE, t);
    }
}

static void queue_menu(void) {
    RemoteDlEvent *e = row(D.menu_id);
    if (!D.shown || !e || S.open != SH_NONE || D.sel != D.menu_id) { D.menu_id = 0; return; }
    int items[UC_DL_REMOVE - UC_DL_OPEN + 1], count = 0;
    for (int id = UC_DL_OPEN; id <= UC_DL_REMOVE; id++)
        if (available(id, e)) items[count++] = id;
    float w = 252, h = 12 + count * 30.0f;
    if (h > app.win.y - 16) h = app.win.y - 16;
    float x = D.menu_at.x, y = D.menu_at.y;
    if (x + w > app.win.x - 8) x = app.win.x - w - 8;
    if (y + h > app.win.y - 8) y = app.win.y - h - 8;
    BareState outside = bare_box(.id = BARE_ID("dl_outside"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW);
    if (outside.clicked || outside.right_clicked) { D.menu_id = 0; return; }
    int chosen = 0;
    if (D.menu_hot >= count) D.menu_hot = -1;
    if (bare_key_pressed(BARE_KEY_DOWN) || bare_key_pressed(BARE_KEY_UP)) {
        if (bare_key_pressed(BARE_KEY_DOWN)) D.menu_hot = (D.menu_hot + 1) % count;
        else D.menu_hot = D.menu_hot <= 0 ? count - 1 : D.menu_hot - 1;
        bare_scroll_to(BARE_ID("dl_menu"), -1, 30.0f * D.menu_hot, true);
    }
    if (D.menu_hot >= 0 && bare_key_pressed(BARE_KEY_ENTER)) chosen = items[D.menu_hot];
    bare_column(.id = BARE_ID("dl_menu"), .position = BARE_ABSOLUTE, .x = x, .y = y, .width = w, .height = h,
                .padding = 5, .radius = 10, .color = L.bar, .border = 1, .border_color = L.hairline,
                .scroll = BARE_SCROLL_Y, .shadow = L.float_shadow, .a11y = { .role = BARE_ROLE_MENU, .label = "Download actions" }) {
        for (int i = 0; i < count; i++) {
            int id = items[i];
            const char *label = id == UC_DL_TOGGLE ? toggle_label(e) : cmd_by_id(id)->label;
            bare_row(.id = BARE_IDI("dl_action", id), .width = BARE_GROW, .height = 30, .align = BARE_CENTER,
                     .pad = { 0, 10, 0, 10 }, .radius = 5, .hover = { .color = L.hover },
                     .color = i == D.menu_hot ? L.accent_soft : BARE_CLEAR,
                     .a11y = { .role = BARE_ROLE_MENU_ITEM, .label = label }) {
                if (bare_this().clicked) chosen = id;
                text(label, id == UC_DL_REMOVE ? L.danger : L.text, 0);
            }
        }
    }
    if (chosen) { D.menu_id = 0; ui_cmd(chosen, active_tab()); }
}

static const char *const detail_names[] = { "General", "Files", "Peers", "Trackers", "Log" };
static const int detail_whats[] = { 0, REMOTE_DLD_FILES, REMOTE_DLD_PEERS, REMOTE_DLD_TRACKERS, REMOTE_DLD_LOG };

static void detail_request(const RemoteDlEvent *e) {
    int what = detail_whats[D.detail_tab];
    if (!what || D.detail_busy) return;
    bool other = D.detail_id != e->id || D.detail_what != what;
    if (!other && plat_ticks_ms() - D.detail_at < DETAIL_MS) return;
    if (other) { free(D.detail); D.detail = NULL; }
    Job *j = calloc(1, sizeof *j);
    if (!j) return;
    D.detail_id = e->id;
    D.detail_what = what;
    D.detail_at = plat_ticks_ms();
    D.detail_busy = true;
    j->kind = J_DETAIL;
    j->id = e->id;
    j->op = what;
    push(j);
}

static void detail_pane(void) {
    RemoteDlEvent *e = row(D.sel);
    bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline);
    bare_row(.id = BARE_ID("dl_detail"), .width = BARE_GROW, .height = 260, .gap = 18, .pad = { 4, 14, 10, 14 }) {
        bare_column(.width = BARE_GROW, .height = BARE_GROW, .gap = 2) {
            if (!e) {
                small(D.count ? "Select a download to see its details." :
                      "No downloads. Select Add, or enter :download and a link in the address bar.", L.muted);
            } else {
                actions(e);
                if ((D.detail_tab == 2 || D.detail_tab == 3) && e->kind != REMOTE_DLK_TORRENT) D.detail_tab = 0;
                bare_row(.gap = 4, .align = BARE_CENTER, .a11y = { .role = BARE_ROLE_TAB_LIST, .label = "Details" }) {
                    for (int i = 0; i < 5; i++) {
                        if ((i == 2 || i == 3) && e->kind != REMOTE_DLK_TORRENT) continue;
                        bool on = D.detail_tab == i;
                        bare_row(.id = BARE_IDI("dl_tab", (uint32_t)i), .pad = { 4, 10, 4, 10 }, .radius = L.liquid ? 10.0f : 3.0f,
                                 .color = on ? L.accent_soft : BARE_CLEAR, .hover = { .color = L.hover }, .focusable = true,
                                 .a11y = { .role = BARE_ROLE_TAB, .label = detail_names[i], .selected = on }) {
                            if (bare_this().clicked && !on) { D.detail_tab = i; D.detail_at = 0; }
                            small(detail_names[i], on ? L.text : L.muted);
                        }
                    }
                }
                bare_column(.id = BARE_ID("dl_detail_body"), .width = BARE_GROW, .height = BARE_GROW, .scroll = BARE_SCROLL_Y,
                            .gap = 2, .pad = { 6, 2, 2, 2 }) {
                    if (D.detail_tab == 0) general(e);
                    else detail_lines(detail_whats[D.detail_tab]);
                }
                detail_request(e);
            }
        }
        bare_column(.width = HISTORY * 3, .gap = 4) {
            graph("Download", BARE_ID("dl_graph_down"), D.down, L.accent);
            graph("Upload", BARE_ID("dl_graph_up"), D.up, L.muted);
        }
    }
}

static BareState field(BareId id, char *buf, int cap, const char *lbl, const char *hint, bool error);

static int category(const RemoteDlEvent *e) {
    switch (e->state) {
    case REMOTE_DL_PAUSED: return 2;
    case REMOTE_DL_SCHEDULED: return 3;
    case REMOTE_DL_FINISHED: return 4;
    case REMOTE_DL_FAILED: case REMOTE_DL_CHOOSE: return 5;
    default: return 1;
    }
}

static bool matches(const RemoteDlEvent *e) {
    if (D.filter && category(e) != D.filter) return false;
    if (!D.query[0]) return true;
    int n = (int)strlen(D.query);
    return u8_contains_ci(e->name, (int)strlen(e->name), D.query, n) ||
           u8_contains_ci(e->url, (int)strlen(e->url), D.query, n) ||
           u8_contains_ci(e->folder, (int)strlen(e->folder), D.query, n);
}

static void filters(void) {
    static const char *const names[] = { "All", "In progress", "Paused", "Scheduled", "Finished", "Needs attention" };
    int counts[6] = { D.count };
    for (int i = 0; i < D.count; i++) counts[category(&D.rows[i])]++;
    bare_row(.width = BARE_GROW, .align = BARE_CENTER, .gap = 4, .pad = { 0, 10, 6, 10 }) {
        for (int i = 0; i < 6; i++) {
            if (i && !counts[i] && D.filter != i) continue;
            char label[64];
            snprintf(label, sizeof label, "%s  %d", names[i], counts[i]);
            bare_row(.id = BARE_IDI("dl_filter", i), .height = 28, .align = BARE_CENTER, .pad = { 0, 9, 0, 9 },
                     .radius = 5, .color = D.filter == i ? L.accent_soft : BARE_CLEAR, .hover = { .color = L.hover },
                     .a11y = { .role = BARE_ROLE_BUTTON, .label = names[i] }) {
                if (bare_this().clicked) {
                    D.filter = i;
                    bare_scroll_to(BARE_ID("dl_list"), -1, 0, true);
                }
                small(label, D.filter == i ? L.text : L.muted);
            }
        }
        field(BARE_ID("dl_query"), D.query, sizeof D.query, "Search downloads", "Search name, link or folder", false);
        if (D.query[0] && ui_icon_button(BARE_ID("dl_reset"), IC_CLOSE, true, "Clear search").clicked) D.query[0] = 0;
    }
}

static void workspace_body(void) {
    toolbar();
    filters();
    header();
    bare_column(.id = BARE_ID("dl_list"), .width = BARE_GROW, .height = BARE_GROW, .scroll = BARE_SCROLL_Y, .gap = 1,
                .pad = { 2, 4, 2, 4 }, .a11y = { .role = BARE_ROLE_LIST, .label = T_TAB }) {
        RemoteDlEvent *selected = row(D.sel);
        if (selected && !matches(selected)) D.sel = 0;
        int visible = 0;
        for (int i = 0; i < D.count; i++) {
            if (!matches(&D.rows[i])) continue;
            if (!D.sel) D.sel = D.rows[i].id;
            list_row(&D.rows[i]);
            visible++;
        }
        if (!visible && D.count) text("No matching downloads. Try another filter or search.", L.muted, 0);
        if (!D.count) {
            bare_column(.width = BARE_GROW, .pad = { 40, 20, 20, 20 }, .gap = 8, .align = BARE_CENTER) {
                ui_icon(IC_DOWNLOAD, 32, L.muted);
                text(Q.started && !D.have_all ? "Starting\xE2\x80\xA6" : "No downloads", L.muted, 0);
                small("Add links to files, torrents, magnets or video pages. For a web page, you can choose from its links.", L.muted);
            }
        }
    }
    detail_pane();
}

void ui_download_workspace(void) {
    if (!L.liquid) {
        bare_column(.id = BARE_ID("dl_ws"), .width = BARE_GROW, .height = BARE_GROW, .color = L.panel,
                    .a11y = { .role = BARE_ROLE_PANE, .label = T_TAB }) {
            workspace_body();
        }
        return;
    }
    bare_column(.id = BARE_ID("dl_ws"), .width = BARE_GROW, .height = BARE_GROW, .radius = L.radius, .clip = true,
                .glass = L.glass_panel, .color = L.panel, .border = 1, .border_color = L.panel_edge,
                .shadow = L.panel_shadow, .animate = L.panel_anim, .pad = { 6, 4, 4, 4 },
                .a11y = { .role = BARE_ROLE_PANE, .label = T_TAB }) {
        workspace_body();
    }
}

/* The keys of the workspace when no field has the focus. True when one was used. */
bool ui_download_keys(void) {
    if (!D.shown || S.open != SH_NONE) return false;
    bool ctrl_key = bare_key_down(BARE_KEY_CTRL);
    if (ctrl_key && bare_key_pressed(BARE_KEY_V)) {
        ui_cmd(UC_DL_PASTE, active_tab());
        return true;
    }
    if (ctrl_key && bare_key_pressed(BARE_KEY_C))
        return ui_cmd(bare_key_down(BARE_KEY_SHIFT) ? UC_DL_PATH : UC_DL_LINK, active_tab());
    bool up = bare_key_pressed(BARE_KEY_UP), down = bare_key_pressed(BARE_KEY_DOWN);
    bool home = bare_key_pressed(BARE_KEY_HOME), end = bare_key_pressed(BARE_KEY_END);
    if (ctrl_key && (up || down)) {
        ui_cmd(up ? UC_DL_UP : UC_DL_DOWN, active_tab());
        return true;
    }
    if (up || down || home || end) {
        int step = up || end ? -1 : 1;
        bool take = home || end || !D.sel;
        for (int i = step > 0 ? 0 : D.count - 1; i >= 0 && i < D.count; i += step) {
            if (!matches(&D.rows[i])) continue;
            if (take) {
                D.sel = D.rows[i].id;
                int index = 0;
                for (int j = 0; j < i; j++) if (matches(&D.rows[j])) index++;
                bare_scroll_to(BARE_ID("dl_list"), -1, (float)(index > 2 ? index - 2 : 0) * 33, true);
                break;
            }
            take = D.rows[i].id == D.sel;
        }
        return true;
    }
    RemoteDlEvent *e = row(D.sel);
    if (!e || !matches(e)) return false;
    if (ui_menu_key() || (bare_key_down(BARE_KEY_SHIFT) && bare_key_pressed(BARE_KEY_F10))) {
        show_menu(e, bare_mouse());
        return true;
    }
    if (bare_key_pressed(BARE_KEY_SPACE)) { if (toggle_label(e)) ui_cmd(UC_DL_TOGGLE, active_tab()); return true; }
    if (bare_key_pressed(BARE_KEY_ENTER)) {
        if (ctrl_key) ui_cmd(UC_DL_LOCATE, active_tab());
        else activate(e);
        return true;
    }
    if (bare_key_pressed(BARE_KEY_DELETE)) return ui_cmd(UC_DL_REMOVE, active_tab());
    return false;
}

/* ---- the sheets ---------------------------------------------------------------------------------------------- */

static bool escape;

#define SHEET(idv, lbl, w)                                                                                          \
    bare_stack(.id = BARE_ID(idv "_scrim"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW,       \
               .a11y = { .role = BARE_ROLE_DIALOG, .label = (lbl) }, .align = BARE_CENTER,                          \
               .color = BARE_RGBA(0, 0, 0, L.liquid ? 60 : 110))                                                     \
        bare_column(.id = BARE_ID(idv), .width = (w), .padding = 22, .gap = 10, .radius = L.liquid ? 26.0f : 8.0f,   \
                    .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 },                                            \
                    .color = L.liquid ? BARE_RGBA(0, 0, 0, 0) : L.bar, .border = 1, .border_color = L.edge,      \
                    .shadow = L.float_shadow, .animate = L.ui)

static void title_row(uint32_t glyph, const char *t) {
    bare_row(.gap = 10, .align = BARE_CENTER) {
        ui_icon(glyph, 18, L.accent);
        bare_text(t, .font = app.font, .size = 17, .weight = BARE_SEMIBOLD, .color = L.text, .shadow = L.text_shadow);
    }
}

static void label(const char *t) {
    bare_text(t, .font = app.font, .size = 12.5f, .color = L.muted, .shadow = L.text_shadow);
}

static void para(const char *t, BareColor c) {
    bare_text(t, .font = app.font, .size = L.font, .color = c, .shadow = L.text_shadow);
}

static BareBox field_box(bool error) {
    return (BareBox){ .padding = 9, .radius = L.liquid ? 12.0f : 4.0f, .color = L.field, .border = 1,
                      .border_color = error ? L.danger : L.accent };
}

static void check_box(bool on) {
    bare_stack(.width = 16, .height = 16, .radius = 4, .align = BARE_CENTER, .border = 1,
               .border_color = on ? L.accent : L.hairline, .color = on ? L.accent : BARE_CLEAR, .animate = L.fast) {
        if (on) ui_icon(IC_CHECK, 10, BARE_RGBA(255, 255, 255, 255));
    }
}

static void check_row(BareId id, const char *t, bool *on) {
    bare_row(.id = id, .gap = 8, .align = BARE_CENTER, .focusable = true, .radius = L.liquid ? 8.0f : 3.0f,
             .pad = { 3, 6, 3, 2 }, .hover = { .color = L.hover },
             .a11y = { .role = BARE_ROLE_CHECKBOX, .label = t, .checked = *on }, .animate = L.fast) {
        if (bare_this().clicked) *on = !*on;
        check_box(*on);
        bare_text(t, .font = app.font, .size = L.font, .color = L.text, .shadow = L.text_shadow);
    }
}

static BareState field(BareId id, char *buf, int cap, const char *lbl, const char *hint, bool error) {
    BareBox b = field_box(error);
    return bare_input(buf, (size_t)cap, .id = id, .style = &b, .width = BARE_GROW, .caret = L.accent, .label = lbl,
                      .placeholder = hint);
}

static bool submit_add(void) {
    int64_t at = parse_clock(S.start), lim = parse_speed(S.limit);
    if (at < 0) { snprintf(S.error, sizeof S.error, "Enter the start time as HH:MM, for example 23:30."); return false; }
    if (lim < 0) { snprintf(S.error, sizeof S.error, "Enter the speed limit in KB/s, such as 500, or 2M."); return false; }
    char dev[40] = "";
    if (S.peer[0]) {
        const char *d = ui_net_peer_device(S.peer);
        if (!d) { snprintf(S.error, sizeof S.error, "No paired computer has the name \"%s\".", S.peer); return false; }
        snprintf(dev, sizeof dev, "%s", d);
    }
    wchar_t w[PLAT_PATH_MAX];
    uint32_t a = 0;
    if (w_from_u8(w, PLAT_PATH_MAX, S.folder, -1) <= 0 || (a = plat_attrs(w)) == PLAT_ATTR_INVALID || !(a & PLAT_ATTR_DIRECTORY)) {
        snprintf(S.error, sizeof S.error, "That folder doesn't exist.");
        return false;
    }
    /* Links separated by spaces or line ends: each one is a download. A part in quotes is one link, and so is a
     * field that is the path of one .torrent file, also with spaces. */
    int added = 0;
    char *copy = _strdup(S.url);
    if (!copy) return false;
    char *s = copy;
    while (*s && strchr(" \t\r\n", *s)) s++;
    size_t len = strlen(s);
    while (len && strchr(" \t\r\n", s[len - 1])) s[--len] = 0;
    if (len >= 2 && s[0] == '"' && s[len - 1] == '"' && strchr(s + 1, '"') == s + len - 1) { s[--len] = 0; s++; len--; }
    bool one = len > 8 && !_stricmp(s + len - 8, ".torrent") && plat_is_abs8(s) &&
               w_from_u8(w, PLAT_PATH_MAX, s, -1) > 0 && plat_attrs(w) != PLAT_ATTR_INVALID;
    while (*s) {
        char *tok = s, *end;
        if (one) end = s + len;
        else if (*s == '"' && (end = strchr(s + 1, '"')) != NULL) tok++;
        else end = s + strcspn(s, " \t\r\n");
        s = *end ? end + 1 : end;
        *end = 0;
        if (*tok && add(tok, S.folder, (S.audio ? REMOTE_DLF_AUDIO : 0) | (S.paused ? REMOTE_DLF_PAUSED : 0), (uint64_t)at,
                        (uint64_t)lim, dev, NULL, true))
            added++;
        while (*s && strchr(" \t\r\n", *s)) s++;
    }
    free(copy);
    if (!added) { snprintf(S.error, sizeof S.error, "Enter a link."); return false; }
    db_set_text("download.folder", S.folder);
    return true;
}

static void add_sheet(void) {
    if (escape) { sheet_close(); return; }
    SHEET("dl_add_sheet", "Add a download", 560) {
        title_row(IC_DOWNLOAD, "Add a download");
        label("http, https, ftp, magnet, .torrent or video page links, separated by spaces");
        if (S.focus) { S.focus = false; bare_focus(BARE_ID("dl_add_url")); }
        BareState fu = field(BARE_ID("dl_add_url"), S.url, sizeof S.url, "Links", "https://example.com/file.zip", S.error[0] != 0);
        if (fu.changed) S.error[0] = 0;
        label("Folder");
        field(BARE_ID("dl_add_folder"), S.folder, sizeof S.folder, "Folder", "", false);
        bare_row(.width = BARE_GROW, .gap = 10) {
            bare_column(.width = BARE_GROW, .gap = 4) {
                label("Start time in HH:MM (empty to start right away)");
                field(BARE_ID("dl_add_start"), S.start, sizeof S.start, "Start at", "now", false);
            }
            bare_column(.width = BARE_GROW, .gap = 4) {
                label("Speed limit in KB/s (empty for none)");
                field(BARE_ID("dl_add_limit"), S.limit, sizeof S.limit, "Speed limit", "none", false);
            }
        }
        label("Send to a paired computer when done (enter its name, or leave empty)");
        field(BARE_ID("dl_add_peer"), S.peer, sizeof S.peer, "Send to", "", false);
        check_row(BARE_ID("dl_add_audio"), "For video pages, keep only the sound", &S.audio);
        check_row(BARE_ID("dl_add_paused"), "Add paused", &S.paused);
        if (S.error[0]) para(S.error, L.danger);
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
            bool cancel = ui_button(BARE_ID("dl_add_cancel"), 0, "Cancel", true, false).clicked;
            bool ok = ui_button(BARE_ID("dl_add_ok"), IC_DOWNLOAD, "Download", S.url[0] != 0, true).clicked ||
                      (fu.submitted && S.url[0]);
            if (cancel) sheet_close();
            else if (ok && submit_add()) sheet_close();
        }
    }
}

/* Splits the links text into the arrays of the choose sheet (once, when it arrives). */
static void choose_parse(void) {
    if (S.url_of || !S.links) return;
    int n = 1;
    for (const char *p = S.links; *p; p++) if (*p == '\n') n++;
    S.url_of = calloc((size_t)n, sizeof *S.url_of);
    S.kind_of = calloc((size_t)n, sizeof *S.kind_of);
    S.name_of = calloc((size_t)n, sizeof *S.name_of);
    S.pick = calloc((size_t)n, sizeof *S.pick);
    if (!S.url_of || !S.kind_of || !S.name_of || !S.pick) { S.link_count = 0; return; }
    int k = 0;
    for (char *line = S.links, *next; line && *line && k < n; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        char *t1 = strchr(line, '\t');
        if (!t1) continue;
        *t1++ = 0;
        char *t2 = strchr(t1, '\t');
        if (t2) *t2++ = 0;
        S.url_of[k] = line;
        S.kind_of[k] = t1;
        S.name_of[k] = t2 && *t2 ? t2 : line;
        S.pick[k] = !strcmp(t1, "found");   /* the video that yt-dlp found is selected first */
        k++;
    }
    S.link_count = k;
}

static void choose_ok(int picked) {
    Job *j = calloc(1, sizeof *j);
    if (!j) return;
    j->kind = J_CHOOSE;
    j->id = S.id;
    j->urls = calloc((size_t)picked, sizeof *j->urls);
    for (int i = 0; i < S.link_count && j->urls && j->count < picked; i++)
        if (S.pick[i]) j->urls[j->count++] = dup(S.url_of[i]);
    if (j->urls && j->count) push(j);
    else job_free(j);
}

static void choose_sheet(void) {
    if (escape) { sheet_close(); return; }
    choose_parse();
    RemoteDlEvent *e = row(S.id);
    SHEET("dl_choose_sheet", "Select links", 660) {
        title_row(IC_LIST, "Select links");
        char line[2300];
        bool video = false;   /* yt-dlp found one */
        for (int i = 0; i < S.link_count; i++) video |= !strcmp(S.kind_of[i], "found");
        snprintf(line, sizeof line, video ? "Found a video on %s. Select what to download." :
                 "No video found on %s. Select the links to download.", e ? e->url : "the page");
        para(line, L.muted);
        int picked = 0;
        for (int i = 0; i < S.link_count; i++) picked += S.pick[i];
        if (!S.links) para("Reading the links\xE2\x80\xA6", L.muted);
        else {
            bare_row(.gap = 8) {
                if (ui_button(BARE_ID("dl_ch_media"), 0, "Select media", true, false).clicked)
                    for (int i = 0; i < S.link_count; i++)
                        S.pick[i] = !strcmp(S.kind_of[i], "video") || !strcmp(S.kind_of[i], "audio") || !strcmp(S.kind_of[i], "found");
                if (ui_button(BARE_ID("dl_ch_all"), 0, "Select all", true, false).clicked)
                    for (int i = 0; i < S.link_count; i++) S.pick[i] = true;
                if (ui_button(BARE_ID("dl_ch_none"), 0, "Clear", true, false).clicked)
                    for (int i = 0; i < S.link_count; i++) S.pick[i] = false;
            }
            bare_column(.id = BARE_ID("dl_ch_list"), .width = BARE_GROW, .height = 320, .scroll = BARE_SCROLL_Y, .gap = 1) {
                for (int i = 0; i < S.link_count; i++) {
                    bool on = S.pick[i];
                    bare_row(.id = BARE_IDI("dl_ch", (uint32_t)i), .width = BARE_GROW, .gap = 8, .align = BARE_CENTER,
                             .pad = { 3, 6, 3, 4 }, .radius = 4, .hover = { .color = L.hover }, .focusable = true,
                             .a11y = { .role = BARE_ROLE_CHECKBOX, .label = S.name_of[i], .checked = on }) {
                        if (bare_this().clicked) S.pick[i] = !S.pick[i];
                        check_box(on);
                        bare_row(.width = 70) { small(!strcmp(S.kind_of[i], "found") ? "video" : S.kind_of[i], L.accent); }
                        bare_column(.width = BARE_GROW, .clip = true) {
                            small(S.name_of[i], L.text);
                            const char *u = S.url_of[i];
                            small(!strncmp(u, "ytdlp:", 6) ? u + 6 : u, L.muted);   /* the page of the found video */
                        }
                    }
                }
            }
        }
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
            bool cancel = ui_button(BARE_ID("dl_ch_cancel"), 0, "Cancel", true, false).clicked;
            char lbl[48];
            if (picked) snprintf(lbl, sizeof lbl, "Download %d", picked);
            else snprintf(lbl, sizeof lbl, "Download");
            bool ok = ui_button(BARE_ID("dl_ch_ok"), IC_DOWNLOAD, lbl, picked > 0, true).clicked;
            if (cancel) sheet_close();
            else if (ok) { choose_ok(picked); sheet_close(); }
        }
    }
}

static void limits_sheet(void) {
    if (escape) { sheet_close(); return; }
    SHEET("dl_limits_sheet", "Speed limits", 440) {
        title_row(IC_SPEED, "Speed limits");
        label("Download limit for all downloads, in KB/s (empty for none)");
        if (S.focus) { S.focus = false; bare_focus(BARE_ID("dl_lim_down")); }
        field(BARE_ID("dl_lim_down"), S.down, sizeof S.down, "Download limit", "none", false);
        label("Upload limit for all downloads, in KB/s (empty for none)");
        field(BARE_ID("dl_lim_up"), S.up, sizeof S.up, "Upload limit", "none", false);
        label("Downloads at the same time (1 to 20)");
        field(BARE_ID("dl_lim_active"), S.active, sizeof S.active, "Downloads at the same time", "3", false);
        if (S.error[0]) para(S.error, L.danger);
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
            bool cancel = ui_button(BARE_ID("dl_lim_cancel"), 0, "Cancel", true, false).clicked;
            bool ok = ui_button(BARE_ID("dl_lim_ok"), 0, "Save", true, true).clicked;
            if (cancel) sheet_close();
            else if (ok) {
                int64_t dn = parse_speed(S.down), up = parse_speed(S.up);
                int act = atoi(S.active);
                if (dn < 0 || up < 0) snprintf(S.error, sizeof S.error, "Enter a speed in KB/s, such as 500, or 2M.");
                else if (act < 1 || act > 20) snprintf(S.error, sizeof S.error, "Enter a number from 1 to 20.");
                else {
                    db_set_int("download.down", dn);
                    db_set_int("download.up", up);
                    db_set_int("download.active", act);
                    send_settings();
                    sheet_close();
                }
            }
        }
    }
}

static void schedule_sheet(void) {
    if (escape) { sheet_close(); return; }
    RemoteDlEvent *e = row(S.id);
    if (!e) { sheet_close(); return; }
    SHEET("dl_sched_sheet", "Start time and speed limit", 440) {
        title_row(IC_CLOCK, "Start time and speed limit");
        small(e->name, L.muted);
        label("Start time in HH:MM (empty for no change)");
        if (S.focus) { S.focus = false; bare_focus(BARE_ID("dl_sch_start")); }
        field(BARE_ID("dl_sch_start"), S.start, sizeof S.start, "Start at", "", false);
        label("Speed limit for this download, in KB/s (empty for none)");
        field(BARE_ID("dl_sch_limit"), S.limit, sizeof S.limit, "Speed limit", "none", false);
        if (S.error[0]) para(S.error, L.danger);
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
            bool cancel = ui_button(BARE_ID("dl_sch_cancel"), 0, "Cancel", true, false).clicked;
            bool ok = ui_button(BARE_ID("dl_sch_ok"), 0, "Save", true, true).clicked;
            if (cancel) sheet_close();
            else if (ok) {
                int64_t at = parse_clock(S.start), lim = parse_speed(S.limit);
                if (at < 0) snprintf(S.error, sizeof S.error, "Enter the start time as HH:MM, for example 23:30.");
                else if (lim < 0) snprintf(S.error, sizeof S.error, "Enter a speed in KB/s, such as 500, or 2M.");
                else {
                    if ((uint64_t)lim != e->limit) ctrl(e->id, REMOTE_DLO_LIMIT, (uint64_t)lim);
                    if (at > 0) ctrl(e->id, REMOTE_DLO_SCHEDULE, (uint64_t)at);
                    sheet_close();
                }
            }
        }
    }
}

static void remove_sheet(void) {
    if (escape) { sheet_close(); return; }
    RemoteDlEvent *e = row(S.id);
    if (!e) { sheet_close(); return; }
    /* Several files with no folder of their own have the download folder as path (Open uses it). Never delete that
     * folder: it can have other files of the user. */
    size_t np = strlen(e->path), nf = strlen(e->folder);
    while (np && plat_is_sep((wchar_t)(unsigned char)e->path[np - 1])) np--;
    while (nf && plat_is_sep((wchar_t)(unsigned char)e->folder[nf - 1])) nf--;
    bool shared = np == nf && !_strnicmp(e->path, e->folder, np);
    bool finished = e->state == REMOTE_DL_FINISHED && e->path[0];
    bool can_delete = finished && !shared;
    SHEET("dl_rm_sheet", "Remove the download", 460) {
        title_row(IC_DELETE, "Remove the download");
        char line[800];
        snprintf(line, sizeof line, "Remove \"%s\" from the list?%s", e->name[0] ? e->name : e->url,
                 e->state == REMOTE_DL_FINISHED ? "" : " The download stops, and the part already on disk stays.");
        para(line, L.muted);
        if (can_delete) check_row(BARE_ID("dl_rm_files"), "Also put the downloaded files in the " W_BIN, &S.audio);
        else if (finished) para("The files stay on the disk, because this download has no folder of its own.", L.muted);
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
            bool cancel = ui_button(BARE_ID("dl_rm_cancel"), 0, "Cancel", true, false).clicked;
            bool ok = ui_button(BARE_ID("dl_rm_ok"), IC_DELETE, "Remove", true, true).clicked;
            if (cancel) sheet_close();
            else if (ok) {
                wchar_t w[PLAT_PATH_MAX];
                bool files = can_delete && S.audio && w_from_u8(w, PLAT_PATH_MAX, e->path, -1) > 0;
                ctrl(e->id, REMOTE_DLO_REMOVE, 0);
                sheet_close();
                if (files) {
                    const wchar_t *p = w;
                    ui_cmd_on(UC_DELETE, active_tab(), &p, 1);   /* the Recycle Bin, with Undo */
                }
            }
        }
    }
}

bool ui_download_sheet_open(void) { return D.menu_id || S.open != SH_NONE; }

void ui_download_sheet(void) {
    static bool was_down;
    bool down = bare_key_down(BARE_KEY_ESCAPE);
    escape = down && !was_down;
    was_down = down;
    if (escape) D.menu_id = 0;
    if (D.menu_id) { queue_menu(); return; }
    switch (S.open) {
    case SH_ADD: add_sheet(); break;
    case SH_CHOOSE: choose_sheet(); break;
    case SH_LIMITS: limits_sheet(); break;
    case SH_SCHEDULE: schedule_sheet(); break;
    case SH_REMOVE: remove_sheet(); break;
    default: break;
    }
}
