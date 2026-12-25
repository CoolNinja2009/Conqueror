/* disks_read.c: the sessions of the Disks view and its reads (disks_read.h). One worker thread for each session. It opens the session,
 * sends the lines in their order, and gives each answer to its read or channel by the `id`. */
#include "disks_read.h"

#include "disks_release.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "db.h"
#include "disks_sess.h"
#include "plat/plat_file.h"
#include "plat/plat_paths.h"
#include "plat/plat_proc.h"
#include "plat/plat_safety.h"
#include "plat/plat_sync.h"
#include "plat/plat_time.h"
#include "util.h"

enum { READY_WAIT_MS = 60000, CHANNEL_IDS = 100000, FIRST_READ = 1000000000, ROWS_MOST = 20000, COPY_LINE = 4 << 20 };

typedef struct Text { struct Text *next; int id; char s[1]; } Text;
typedef struct Texts { Text *first, *last; int n; } Texts;
typedef struct Row { struct Row *next; JsonNode *json; } Row;

typedef struct Hub {
    const bool admin, copy, image, write;
    PlatLock lock;
    PlatCond cond;
    PlatThread *thread;
    void *owner;
    bool want, opening, open, ready, quit, drop;
    uint32_t tries;              /* the number of ended opens, */
    uint32_t err;                /* and the error of the last one, 0: it worked */
    char ready_line[1024];
    Texts out;
    DiskChannel *channels;
    DiskRead *reads;
} Hub;

struct DiskChannel {
    Hub *h;
    DiskChannel *next;
    int ids;
    Texts in;
    bool ended;
};

struct DiskRead {
    Hub *h;                      /* NULL: canned */
    DiskRead *next;
    int id;
    DiskReadInfo i;
    Row *first, *last;
    int n_rows;
    JsonNode *result;
    void (*wake)(void);
    /* canned */
    char **line;                /* a copy */
    int lines, at;
    uint32_t each;
    uint64_t from;
};

static char *request(const char *op, const DiskInfo *d, const DiskPartInfo *p, const char *args, int id, size_t most);
/* The last one is for Linux: on Windows, the session with rights has the disk writer too (disks_writer.c). */
static Hub hubs[5] = { { .admin = false }, { .admin = true }, { .copy = true }, { .image = true }, { .admin = true, .write = true } };
static PlatAtomic keep, hold, seq, read_ids;       /* keep: the Disks view. hold: a drive in a tab */

/* ---- texts ------------------------------------------------------------------------------------------------------- */

static bool push(Texts *t, const char *s, int id) {
    size_t n = strlen(s);
    Text *x = malloc(sizeof *x + n);
    if (!x) return false;
    x->next = NULL;
    x->id = id;
    memcpy(x->s, s, n + 1);
    if (t->last) t->last->next = x; else t->first = x;
    t->last = x;
    t->n++;
    return true;
}
static Text *pop(Texts *t) {
    Text *x = t->first;
    if (!x) return NULL;
    t->first = x->next;
    if (!t->first) t->last = NULL;
    t->n--;
    return x;
}
/* A line can have a password or a recovery key, so it doesn't stay in the free memory. */
static void text_free(Text *x) {
    plat_secure_zero(x->s, strlen(x->s));
    free(x);
}
static void drop_texts(Texts *t) {
    for (Text *x; (x = pop(t)) != NULL;) text_free(x);
}

/* ---- one read ---------------------------------------------------------------------------------------------------- */

static void read_fail(DiskRead *r, const char *code, const char *text) {
    if (r->i.state > DISK_READ_RUNNING) return;
    r->i.state = DISK_READ_FAILED;
    snprintf(r->i.code, sizeof r->i.code, "%s", code);
    snprintf(r->i.message, sizeof r->i.message, "%s", text ? text : "");
}
static uint64_t whole(const JsonNode *o, const char *k) {
    double v = json_get_num(o, k, 0);
    return v > 0 && v < 1.8e19 ? (uint64_t)v : 0;
}
/* One event. It takes the node. */
static void read_event(DiskRead *r, JsonNode *o) {
    const char *e = json_get_str(o, "event");
    if (r->i.state > DISK_READ_RUNNING || !e) { json_free(o); return; }
    r->i.state = DISK_READ_RUNNING;
    if (!strcmp(e, "row")) {
        Row *w = r->n_rows < ROWS_MOST ? calloc(1, sizeof *w) : NULL;
        if (!w) { json_free(o); read_fail(r, "engine", "Not enough memory."); return; }
        w->json = o;
        if (r->last) r->last->next = w; else r->first = w;
        r->last = w;
        r->n_rows++;
        return;
    }
    if (!strcmp(e, "progress")) {
        const char *p = json_get_str(o, "phase");
        snprintf(r->i.phase, sizeof r->i.phase, "%s", p ? p : "");
        r->i.done = whole(o, "done");
        r->i.total = whole(o, "total");
        r->i.rate = whole(o, "rate");
        r->i.left_ms = whole(o, "left_ms");
        r->i.files = whole(o, "files");
        r->i.rescued = whole(o, "rescued");
        r->i.bad = whole(o, "bad");
        r->i.failed = whole(o, "failed");
        r->i.untried = whole(o, "untried");
        r->i.errors = whole(o, "errors");
        p = json_get_str(o, "file");
        if (p) snprintf(r->i.file, sizeof r->i.file, "%s", p);
    } else if (!strcmp(e, "done")) {
        r->i.state = DISK_READ_DONE;
        r->result = o;
        return;
    } else if (!strcmp(e, "stopped")) r->i.state = DISK_READ_STOPPED;
    else if (!strcmp(e, "error")) {
        const char *c = json_get_str(o, "code"), *m = json_get_str(o, "message"), *k = json_get_str(o, "check");
        read_fail(r, c && *c ? c : "engine", m);
        snprintf(r->i.check, sizeof r->i.check, "%s", k ? k : "");
    }
    json_free(o);
}

/* ---- the worker of a session --------------------------------------------------------------------------------------- */

static bool program(bool write, wchar_t *out, int cap) {
#ifdef CONQUEROR_DEV_TOOLS
    int set = plat_env_get(write ? PL("CONQUEROR_DISKS_WRITER") : PL("CONQUEROR_DISKS_READER"), out, cap);      /* a test runs from another folder */
    if (set > 0 && set < cap) return true;
#endif
    int n = plat_exe_path(out, cap);
    wchar_t *slash = n > 0 && n < cap ? wcsrchr(out, PLAT_SEP) : NULL;
#ifdef _WIN32
    const wchar_t *name = write ? L"ConquerorDiskWrite.exe" : L"ConquerorDisk.exe";
#else
    const wchar_t *name = write ? L"ConquerorDiskWrite" : L"ConquerorDisk";
#endif
    if (!slash || (slash - out) + (int)wcslen(name) + 2 > cap) return false;
    wcscpy(slash + 1, name);
    return plat_attrs(out) != PLAT_ATTR_INVALID;
}

/* Blocks while the question of the system is on the screen (Windows). */
static DiskSess *hub_open(Hub *h, void *owner, uint32_t *err) {
#ifdef _WIN32
    if (h->admin) return disk_sess_plat(owner, err);
#endif
    (void)owner;
    wchar_t exe[1024];
    if (!program(h->write, exe, countof(exe))) { *err = PLAT_ERR_FILE_NOT_FOUND; return NULL; }
#ifdef CONQUEROR_DEV_TOOLS
    wchar_t images[8];
    bool files = plat_env_get(PL("CONQUEROR_DISKS_IMAGES"), images, countof(images)) == 1;      /* a test: files in the place of disks, no rights */
    if (h->write && files) return disk_sess_program(exe, PL("session"), err);
#endif
    if (h->image) return disk_sess_program(exe, PL("image"), err);
    if (h->copy) {
        wchar_t dir[1024], args[1100];
        db_state_dir(dir, countof(dir));
        swprintf(args, countof(args), L"copy --jobs \"%ls%lccopies\"", dir, (wint_t)PLAT_SEP);
        return disk_sess_program(exe, args, err);
    }
#ifndef _WIN32
    if (h->admin && !plat_is_elevated()) {   /* pkexec asks, and the program then has our pipes */
        wchar_t tool[1024], args[1200];
        if (!plat_search_path(NULL, L"pkexec", NULL, tool, countof(tool))) { *err = PLAT_ERR_NOT_SUPPORTED; return NULL; }
        swprintf(args, countof(args), L"\"%ls\" %ls", exe, h->write ? L"session" : L"serve");
        return disk_sess_program(tool, args, err);
    }
    if (h->write) return disk_sess_program(exe, L"session", err);
#endif
#ifdef CONQUEROR_DEV_TOOLS
    if (files) return disk_sess_program(exe, PL("serve --images"), err);
#endif
    return disk_sess_program(exe, PL("serve"), err);
}

/* Why the session did not open, for the user. */
static void why_text(const Hub *h, uint32_t err, char *out, size_t cap) {
    (void)h;
#ifndef _WIN32
    if (h->admin && err == PLAT_ERR_NOT_SUPPORTED) { snprintf(out, cap, "The program pkexec isn't installed. The system needs it to ask for your password."); return; }
#endif
    if (err == PLAT_ERR_FILE_NOT_FOUND) { snprintf(out, cap, "A part of Conqueror is missing. Install Conqueror again."); return; }
    plat_error_text(err, out, (int)cap);
}

/* With the lock held: the session is not there any more. */
static void hub_lost(Hub *h, const char *code, const char *text) {
    for (DiskChannel *c = h->channels; c; c = c->next) c->ended = true;
    for (DiskRead *r = h->reads; r; r = r->next) read_fail(r, code, text);
    drop_texts(&h->out);
}

static void hub_line(Hub *h, const char *line) {
    JsonNode *o = json_parse(line, strlen(line));
    const char *e = o ? json_get_str(o, "event") : NULL;
    int id = (int)json_get_num(o, "id", 0);
    if (e && !strcmp(e, "ready")) {
        if (!h->ready) {
            h->ready = true;
            snprintf(h->ready_line, sizeof h->ready_line, "%s", line);
            for (DiskChannel *c = h->channels; c; c = c->next) push(&c->in, line, 0);
            plat_cond_wake_all(&h->cond);
        }
    } else if (h->write && !h->ready && e && !strcmp(e, "error")) {       /* the writer refused to start */
        const char *code = json_get_str(o, "code"), *text = json_get_str(o, "message");
        hub_lost(h, code ? code : "engine", text);
    } else if (id >= FIRST_READ) {
        for (DiskRead *r = h->reads; r; r = r->next)
            if (r->id == id) { read_event(r, o); o = NULL; break; }
    } else {
        /* an error without an id, and a line that is not JSON, belong to all channels: each one decides */
        for (DiskChannel *c = h->channels; c; c = c->next)
            if (id <= 0 || (id >= c->ids && id < c->ids + CHANNEL_IDS)) push(&c->in, line, id);
        plat_cond_wake_all(&h->cond);
    }
    json_free(o);
}

static bool hub_users(const Hub *h) {
    if (h->channels) return true;
    for (const DiskRead *r = h->reads; r; r = r->next) if (r->i.state <= DISK_READ_RUNNING) return true;
    return false;
}

static unsigned hub_worker(void *arg) {
    Hub *h = arg;
    DiskSess *s = NULL;
    uint64_t ready_until = 0;
    char *line = malloc(DISK_LINE_CAP + 1);
    plat_lock(&h->lock);
    while (line) {
        if (!s) {
            if (h->quit) break;
            if (!h->want) { plat_cond_wait(&h->cond, &h->lock, PLAT_FOREVER); continue; }
            h->want = false;
            h->opening = true;
            void *owner = h->owner;
            plat_unlock(&h->lock);
            uint32_t err = 0;
            s = hub_open(h, owner, &err);
            plat_lock(&h->lock);
            h->opening = false;
            h->open = s != NULL;
            h->drop = false;
            h->err = s ? 0 : err ? err : PLAT_ERR_GEN_FAILURE;
            h->tries++;
            h->ready = false;
#ifdef _WIN32
            ready_until = plat_ticks_ms() + READY_WAIT_MS;
#else
            ready_until = h->admin ? UINT64_MAX : plat_ticks_ms() + READY_WAIT_MS;   /* the user types the password now */
#endif
            if (!s) {
                char why[256] = "";
                if (err != PLAT_ERR_CANCELLED) why_text(h, h->err, why, sizeof why);
                hub_lost(h, err == PLAT_ERR_CANCELLED ? "cancelled" : h->write ? "unsupported" : "engine", why);      /* "unsupported" shows the text */
            }
        } else if (h->quit || h->drop || (!hub_users(h) && !h->out.first && !plat_atomic_get(&keep) && !(h == &hubs[1] && plat_atomic_get(&hold)))) {
            h->open = h->ready = false;
            hub_lost(h, "engine", "The session ended.");
            DiskSess *old = s;
            s = NULL;
            plat_unlock(&h->lock);
            disk_sess_close(old);
            plat_lock(&h->lock);
        } else if (h->ready && h->out.first) {
            Text *t = pop(&h->out);
            for (DiskRead *r = h->reads; r; r = r->next) if (t->id && r->id == t->id && r->i.state == DISK_READ_ASKING) r->i.state = DISK_READ_RUNNING;
            plat_unlock(&h->lock);
            bool ok = disk_sess_send(s, t->s);
            text_free(t);
            plat_lock(&h->lock);
            if (!ok) h->drop = true;
            continue;
        } else {
            uint32_t ms = !hub_users(h) ? 100 : plat_atomic_get(&hold) ? 2 : 20;     /* a drive in a tab: a copy of small files has many short reads */
            plat_unlock(&h->lock);
            int got = disk_sess_receive(s, line, ms);
            uint32_t code = got == RECV_END ? disk_sess_exit(s) : 0;
            plat_lock(&h->lock);
            if (got == RECV_LINE || got == RECV_BROKEN) {
                hub_line(h, got == RECV_LINE ? line : "broken");
                plat_secure_zero(line, got == RECV_LINE ? strlen(line) : DISK_LINE_CAP);
            }
            else if (got == RECV_END) {
                /* pkexec: 126 the user said no, 127 no agent asked or the password was not correct */
                if (h->admin && code == 126) hub_lost(h, "cancelled", "");
                else if (h->write && !h->ready && code == 127) hub_lost(h, "denied", "The system gave no administrator rights.");
                h->drop = true;
            } else {
                if (!h->ready && plat_ticks_ms() > ready_until) h->drop = true;
                continue;
            }
        }
        plat_cond_wake_all(&h->cond);
        void (*wake)(void) = NULL;
        for (DiskRead *r = h->reads; r && !wake; r = r->next) wake = r->wake;
        if (wake && !h->quit) {
            plat_unlock(&h->lock);
            wake();
            plat_lock(&h->lock);
        }
    }
    h->open = h->ready = false;
    h->quit = true;
    hub_lost(h, "engine", "The session ended.");
    plat_cond_wake_all(&h->cond);
    plat_unlock(&h->lock);
    free(line);
    return 0;
}

/* With the lock held. The session opens when it is not open. */
static bool hub_want(Hub *h, void *owner) {
    if (h->quit) return false;
    if (!h->thread) h->thread = plat_thread_start(hub_worker, h);
    if (!h->thread) return false;
    h->owner = owner;
    if (!h->open && !h->opening) h->want = true;
    plat_cond_wake_all(&h->cond);
    return true;
}

/* ---- channels: disks_job.c ------------------------------------------------------------------------------------------ */

bool disk_shared(void) {
#ifdef _WIN32
    return plat_atomic_get(&keep) != 0;
#else
    return false;                /* a change needs no session with rights: the system asks for each one (UDisks2) */
#endif
}
int disk_shared_ids(void) { return (int)(plat_atomic_inc(&seq) % (FIRST_READ / CHANNEL_IDS - 1)) * CHANNEL_IDS; }

DiskChannel *disk_channel_open(void *owner, int ids, uint32_t *err) {
    Hub *h = &hubs[1];
    DiskChannel *c = calloc(1, sizeof *c);
    if (!c) { *err = PLAT_ERR_NOT_ENOUGH_MEMORY; return NULL; }
    c->h = h;
    c->ids = ids;
    plat_lock(&h->lock);
    while (h->open && h->drop) plat_cond_wait(&h->cond, &h->lock, 50);      /* a session that ends now is not for a new user */
    uint32_t tries = h->tries;
    c->next = h->channels;
    h->channels = c;
    bool ok = hub_want(h, owner);
    while (ok && !h->open && h->tries == tries && !h->quit) plat_cond_wait(&h->cond, &h->lock, PLAT_FOREVER);
    ok = ok && h->open && !h->quit;
    if (ok) {
        c->ended = false;
        if (h->ready) push(&c->in, h->ready_line, 0);
        plat_unlock(&h->lock);
        return c;
    }
    *err = h->err ? h->err : PLAT_ERR_GEN_FAILURE;
    plat_unlock(&h->lock);
    disk_channel_close(c);
    return NULL;
}

bool disk_channel_send(DiskChannel *c, const char *line) {
    JsonNode *o = json_parse(line, strlen(line));
    const char *req = json_get_str(o, "req");
    bool close = req && !strcmp(req, "close");      /* the session stays for the other users */
    json_free(o);
    if (close) return true;
    plat_lock(&c->h->lock);
    bool ok = !c->ended && !c->h->drop && c->h->open && push(&c->h->out, line, 0);
    plat_unlock(&c->h->lock);
    return ok;
}

int disk_channel_receive(DiskChannel *c, char *line, uint32_t ms) {
    Hub *h = c->h;
    uint64_t until = plat_ticks_ms() + ms;
    plat_lock(&h->lock);
    while (!c->in.first && !c->ended) {
        uint64_t now = plat_ticks_ms();
        if (now >= until) break;
        plat_cond_wait(&h->cond, &h->lock, (uint32_t)(until - now));
    }
    Text *t = pop(&c->in);
    int got = t ? RECV_LINE : c->ended ? RECV_END : RECV_NONE;
    plat_unlock(&h->lock);
    if (t) {
        snprintf(line, DISK_LINE_CAP + 1, "%s", t->s);
        free(t);
    }
    return got;
}

void disk_channel_close(DiskChannel *c) {
    if (!c) return;
    Hub *h = c->h;
    plat_lock(&h->lock);
    for (DiskChannel **p = &h->channels; *p; p = &(*p)->next) if (*p == c) { *p = c->next; break; }
    plat_cond_wake_all(&h->cond);
    plat_unlock(&h->lock);
    drop_texts(&c->in);
    free(c);
}

/* ---- reads: the UI thread ------------------------------------------------------------------------------------------- */

static DiskRead *start(Hub *h, const char *op, const DiskInfo *d, const DiskPartInfo *p, const char *args, void *owner, void (*wake)(void)) {
    DiskRead *r = calloc(1, sizeof *r);
    if (!r) return NULL;
    r->h = h;
    r->wake = wake;
    r->id = FIRST_READ + (int)(plat_atomic_inc(&read_ids) % 1000000000u);
    bool refused = disks_look_only() && !h->copy && !h->image && !disks_look_op(op);
    char *line = refused ? NULL : request(op, d, p, args, r->id, h->copy || h->image ? COPY_LINE : DISK_ASK_CAP);
    plat_lock(&h->lock);
    r->i.state = h->open && h->ready ? DISK_READ_RUNNING : DISK_READ_ASKING;
    while (h->open && h->drop) plat_cond_wait(&h->cond, &h->lock, 50);
    if (refused) read_fail(r, "unsupported", DISKS_LOOK_TEXT);
    else if (!line) read_fail(r, "protocol", "The request isn't valid.");
    else if (!hub_want(h, owner) || !push(&h->out, line, r->id)) read_fail(r, "engine", "The session didn't start.");
    r->next = h->reads;
    h->reads = r;
    plat_unlock(&h->lock);
    if (line) plat_secure_zero(line, strlen(line));
    free(line);
    return r;
}
DiskRead *disk_read_start(const char *op, const DiskInfo *d, const DiskPartInfo *p, const char *args, bool admin, void *owner, void (*wake)(void)) {
#ifndef _WIN32
    if (admin && op && (!strncmp(op, "pool_", 5) || !strcmp(op, "iscsi") || !strcmp(op, "write_plan") || !strcmp(op, "write_apply") || !strcmp(op, "care"))) return start(&hubs[4], op, d, p, args, owner, wake);
#endif
    return start(&hubs[admin], op, d, p, args, owner, wake);
}
DiskRead *disk_image_start(const char *op, const char *args, void (*wake)(void)) { return start(&hubs[3], op, NULL, NULL, args, NULL, wake); }
DiskRead *disk_copy_start(const char *op, const char *args, void (*wake)(void)) { return start(&hubs[2], op, NULL, NULL, args, NULL, wake); }

void disk_read_say(DiskRead *r, const char *word, uint64_t value) {
    if (!r || !r->h) return;
    char line[160];
    snprintf(line, sizeof line, "{\"v\":1,\"id\":%d,\"req\":\"read_say\",\"word\":\"%.20s\",\"value\":%llu}", r->id, word, (unsigned long long)value);
    plat_lock(&r->h->lock);
    if (r->i.state <= DISK_READ_RUNNING) push(&r->h->out, line, 0);
    plat_cond_wake_all(&r->h->cond);
    plat_unlock(&r->h->lock);
}

DiskRead *disk_read_canned(const char *const *lines, int n, uint32_t ms, void (*wake)(void)) {
    DiskRead *r = calloc(1, sizeof *r);
    if (!r) return NULL;
    r->line = calloc(n > 0 ? (size_t)n : 1, sizeof *r->line);
    if (!r->line) { free(r); return NULL; }
    for (int i = 0; i < n; i++) {
        size_t k = strlen(lines[i]) + 1;
        r->line[i] = malloc(k);
        if (!r->line[i]) { n = i; break; }      /* the read then ends with an error */
        memcpy(r->line[i], lines[i], k);
    }
    r->lines = n;
    r->each = ms;
    r->wake = wake;
    r->from = plat_ticks_ms();
    r->i.state = DISK_READ_RUNNING;
    return r;
}
static void canned_go_on(DiskRead *r) {
    while (r->at < r->lines && (!r->each || (plat_ticks_ms() - r->from) / r->each >= (uint64_t)r->at)) {
        const char *s = r->line[r->at++];
        read_event(r, json_parse(s, strlen(s)));
    }
    if (r->at >= r->lines && r->i.state <= DISK_READ_RUNNING) read_fail(r, "engine", "The sample has no end.");
}

JsonNode *disk_read_row(DiskRead *r) {
    if (!r) return NULL;
    if (r->h) plat_lock(&r->h->lock); else canned_go_on(r);
    Row *w = r->first;
    JsonNode *o = NULL;
    if (w) {
        r->first = w->next;
        if (!r->first) r->last = NULL;
        r->n_rows--;
        o = w->json;
        free(w);
    }
    if (r->h) plat_unlock(&r->h->lock);
    return o;
}

void disk_read_info(DiskRead *r, DiskReadInfo *out) {
    memset(out, 0, sizeof *out);
    if (!r) { out->state = DISK_READ_FAILED; return; }
    if (r->h) plat_lock(&r->h->lock); else canned_go_on(r);
    *out = r->i;
    if (r->h) plat_unlock(&r->h->lock);
}

const JsonNode *disk_read_result(DiskRead *r) {
    if (!r) return NULL;
    if (!r->h) return r->result;
    plat_lock(&r->h->lock);
    const JsonNode *o = r->result;
    plat_unlock(&r->h->lock);
    return o;
}

void disk_read_stop(DiskRead *r) {
    if (!r) return;
    if (!r->h) { if (r->i.state <= DISK_READ_RUNNING) r->i.state = DISK_READ_STOPPED; return; }
    Hub *h = r->h;
    plat_lock(&h->lock);
    if (r->i.state <= DISK_READ_RUNNING) {
        bool waits = false;      /* its line did not go out: it goes away */
        Texts left = { 0 };
        for (Text *t; (t = pop(&h->out)) != NULL;) {
            if (t->id == r->id) waits = true; else push(&left, t->s, t->id);
            text_free(t);
        }
        h->out = left;
        if (waits) r->i.state = DISK_READ_STOPPED;
        else {
            char line[96];
            snprintf(line, sizeof line, "{\"v\":1,\"id\":%d,\"req\":\"read_stop\"}", r->id);
            push(&h->out, line, 0);
        }
    }
    plat_unlock(&h->lock);
}

void disk_read_free(DiskRead *r) {
    if (!r) return;
    disk_read_stop(r);
    if (r->h) {
        plat_lock(&r->h->lock);
        for (DiskRead **p = &r->h->reads; *p; p = &(*p)->next) if (*p == r) { *p = r->next; break; }
        plat_cond_wake_all(&r->h->cond);
        plat_unlock(&r->h->lock);
    }
    for (int i = 0; r->line && i < r->lines; i++) free(r->line[i]);
    free(r->line);
    for (Row *w = r->first, *n; w; w = n) { n = w->next; json_free(w->json); free(w); }
    json_free(r->result);
    free(r);
}

/* ---- the sessions --------------------------------------------------------------------------------------------------- */

bool disks_can_read(bool admin) {
    wchar_t exe[1024];
#ifdef _WIN32
    char missing[64];
    if (admin && !plat_disks_can_change(missing, sizeof missing)) return false;
#else
    (void)admin;
#endif
    return program(false, exe, countof(exe));
}

static bool have_rights(Hub *h) {
#ifndef _WIN32
    if (plat_is_elevated()) return true;
#endif
    plat_lock(&h->lock);
    bool ok = h->open && h->ready && !h->drop;
    plat_unlock(&h->lock);
    return ok;
}
bool disks_have_rights(void) { return have_rights(&hubs[1]); }
bool disks_can_write_now(void) {
#ifdef _WIN32
    return have_rights(&hubs[1]);
#else
    return have_rights(&hubs[4]);        /* the writer has its own session and its own question */
#endif
}

static void stay(PlatAtomic *why, bool on) {
    if ((plat_atomic_get(why) != 0) == on) return;
    plat_atomic_set(why, on);
    for (int i = 0; i < countof(hubs); i++) {
        plat_lock(&hubs[i].lock);
        plat_cond_wake_all(&hubs[i].cond);
        plat_unlock(&hubs[i].lock);
    }
}

void disks_session_keep(bool on) { stay(&keep, on); }
void disks_session_hold(bool on) { stay(&hold, on); }

void disks_session_end(uint32_t wait_ms) {
    for (int i = 0; i < countof(hubs); i++) {
        Hub *h = &hubs[i];
        plat_lock(&h->lock);
        PlatThread *t = h->thread;
        h->quit = t != NULL;
        plat_cond_wake_all(&h->cond);
        plat_unlock(&h->lock);
        if (!t || !plat_thread_join(t, wait_ms)) continue;    /* the question of the system can still be on the screen */
        plat_thread_free(t);
        h->thread = NULL;
        h->quit = false;
    }
}

static char *request(const char *op, const DiskInfo *d, const DiskPartInfo *p, const char *args, int id, size_t most) {
    if (!op || id <= 0) return NULL;
    char *disk = d ? disk_ref_json(d) : NULL;
    size_t cap = strlen(op) + (disk ? strlen(disk) : 0) + (args ? strlen(args) : 0) + 300;
    char *s = !d || disk ? malloc(cap) : NULL;
    if (s) {
        int n = snprintf(s, cap, "{\"v\":1,\"id\":%d,\"req\":\"read\",\"op\":\"%s\"", id, op);
        if (disk) n += snprintf(s + n, cap - (size_t)n, ",\"disk\":%s", disk);
        if (p) n += snprintf(s + n, cap - (size_t)n, ",\"part\":{\"number\":%d,\"start\":%llu,\"length\":%llu}", p->number, (unsigned long long)p->start, (unsigned long long)p->length);
        if (args) n += snprintf(s + n, cap - (size_t)n, ",\"args\":%s", args);
        snprintf(s + n, cap - (size_t)n, "}");
        if (strlen(s) >= most - 2) { free(s); s = NULL; }
    }
    free(disk);
    return s;
}
char *disk_read_json(const char *op, const DiskInfo *d, const DiskPartInfo *p, const char *args, int id) { return request(op, d, p, args, id, DISK_ASK_CAP); }
