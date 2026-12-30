/* pickpipe.c: the picker for another app (docs/notes/dialog-protocol.md). ConquerorDialog.dll in the app starts
 * "Conqueror.exe --picker --pipe <name>" and sends its request. A thread reads the pipe. Each frame handles the messages
 * and sends the events. The app answers the events, because it can stop a folder change or refuse a result. */
#include "picker.h"
#include "db.h"
#include "plat/plat_pipe_client.h"
#include "plat/plat_window.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { WAIT_NONE, WAIT_ACCEPT, WAIT_OVERWRITE };

typedef struct Msg { struct Msg *next; uint32_t len; char text[1]; } Msg;

static struct {
    PlatPipeClient *link;
    PlatThread *thread;
    PlatLock lock;
    Msg *first, *last;             /* under the lock */
    bool broken, write_broken;     /* the flags of the read and of the write side */
    int64_t next_id, wait_id, folder_id;
    int wait;
    bool ready, folder_first, accepted;
    unsigned nav;                  /* the navigation and the selection that the app knows */
    int sel_count;
    uint64_t sel_sum;
    int name_rev, type_rev, folder_rev;
    char memory[600];              /* the setting with the last folder of this app */
} P;

static bool send_out(PickOut *o) {
    size_t len;
    char *text = pickmsg_end(o, &len);
    uint32_t n = (uint32_t)len;
    char *all = text ? malloc(len + 4) : NULL;
    bool ok = all != NULL;
    if (ok) {
        memcpy(all, &n, 4);
        memcpy(all + 4, text, len);
        ok = plat_pipe_client_io(P.link, all, n + 4, true, &P.write_broken);
    }
    free(all);
    free(text);
    return ok;
}

static Msg *read_msg(void) {
    uint32_t len;
    if (!plat_pipe_client_io(P.link, &len, 4, false, &P.broken)) return NULL;
    if (len > 64u << 20) { P.broken = true; return NULL; }
    Msg *m = malloc(sizeof *m + len);
    if (!m) { P.broken = true; return NULL; }
    m->next = NULL;
    m->len = len;
    if (len && !plat_pipe_client_io(P.link, m->text, len, false, &P.broken)) { free(m); return NULL; }
    m->text[len] = 0;
    return m;
}

static unsigned reader(void *arg) {
    (void)arg;
    for (Msg *m; (m = read_msg()) != NULL;) {
        plat_lock(&P.lock);
        if (P.last) P.last->next = m; else P.first = m;
        P.last = m;
        plat_unlock(&P.lock);
        app_wake();
    }
    app_wake();
    return 0;
}

static void from_request(bool first) {
    Picker *p = &picker;
    PickRequest *r = &p->req;
    p->options = r->options;
    bool many = (r->options & PO_MANY) != 0;
    p->mode = r->options & PO_FOLDERS ? PICK_FOLDER : r->save ? PICK_SAVE : many ? PICK_MANY : PICK_OPEN;
    snprintf(p->title, sizeof p->title, "%s", r->title && r->title[0] ? r->title : p->mode == PICK_SAVE ? "Save As" :
             p->mode == PICK_FOLDER ? "Select folder" : "Open");
    if (r->name_rev != P.name_rev || first) {
        P.name_rev = r->name_rev;
        snprintf(p->name, sizeof p->name, "%s", r->name ? r->name : "");
        p->edited = p->name[0] != 0;
    }
    if (r->type_rev != P.type_rev || first) {
        P.type_rev = r->type_rev;
        char keep[sizeof p->name];
        snprintf(keep, sizeof keep, "%s", p->name);
        picker_set_type(app.tab_count ? active_tab() : NULL, r->index);
        if (first) snprintf(p->name, sizeof p->name, "%s", keep);   /* the name of the app stays as it is */
    }
}

/* The folder of a request: a path, or a shell name such as This PC. */
static bool folder_of(const char *text, LocKind *kind, wchar_t *path) {
    if (!text || !text[0]) return false;
    wchar_t *w = w_dup_u8(text);
    bool ok = false;
    path[0] = 0;
    if (w && !wcsncmp(w, L"::", 2)) {
        *kind = u8_contains_ci(text, (int)strlen(text), "20D04FE0-3AEA-1069-A2D8-08002B30309D", 36) ? LOC_THISPC : LOC_HOME;
        ok = true;
    } else if (w && path_normalize(path, ADDR_MAX, w)) {
        uint32_t a = plat_attrs(path);
        *kind = LOC_DIR;
        ok = a != PLAT_ATTR_INVALID && (a & PLAT_ATTR_DIRECTORY);
    }
    free(w);
    return ok;
}

bool picker_pipe_begin(const wchar_t *name) {
    plat_lock_init(&P.lock);
    P.link = plat_pipe_server_new(name);
    if (!P.link || !plat_pipe_server_accept(P.link, 15000)) return false;
    Msg *m = read_msg();
    int64_t id;
    int answer;
    bool ok = m && pickmsg_read(m->text, m->len, &picker.req, &id, &answer) == PM_OPEN;
    free(m);
    if (!ok) { plat_pipe_client_close(P.link); P.link = NULL; return false; }
    picker.pipe = true;
    P.folder_first = true;
    P.folder_rev = picker.req.folder_rev;
    from_request(true);
    P.thread = plat_thread_start(reader, NULL);
    return P.thread != NULL;
}

void picker_pipe_window(void) {
    PickRequest *r = &picker.req;
    if (r->options & PO_SHOW_HIDDEN) app.show_hidden = true;
    if (r->options & PO_PREVIEW) app.preview = true;
    plat_window_own(r->owner);
    /* the last folder of this app: by its own number for the dialog, or by its program */
    snprintf(P.memory, sizeof P.memory, "dialog.dir|%s", r->client && r->client[0] ? r->client : r->app ? r->app : "");
    if (r->forget) db_unset(P.memory);
    char last[ADDR_MAX * 3] = "";
    db_get_text(P.memory, last, sizeof last);
    LocKind kind = LOC_HOME;
    wchar_t path[ADDR_MAX] = L"";
    if (!folder_of(r->folder, &kind, path) && !folder_of(last, &kind, path) && !folder_of(r->default_folder, &kind, path)) {
        kind = LOC_HOME;
        path[0] = 0;
        for (int i = 0; i < app.place_count; i++)
            if (!strcmp(app.places[i].key, "documents")) { kind = LOC_DIR; wcscpy(path, app.places[i].path); }
    }
    app_new_tab(kind, kind == LOC_DIR ? path : NULL, true);
}

/* ---- events --------------------------------------------------------------------------------------------------------- */

static int64_t begin(PickOut *o, const char *type) {
    pickmsg_begin(o, type, ++P.next_id);
    return P.next_id;
}

static void text_event(void) {
    PickOut o;
    Tab *t = active_tab();
    begin(&o, "text");
    /* several items: the field has only their count, which is no name */
    pickmsg_str(&o, "name", picker.edited || picker.mode == PICK_SAVE || (t && t->sel.count == 1) ? picker.name : "");
    pickmsg_controls(&o, &picker.req);
    send_out(&o);
}
void picker_pipe_text(void) { if (picker.pipe) text_event(); }

#define SEL_MAX 1000   /* a selection event has at most this many paths; the result has all of them */

/* Tells the app about a new folder and a new selection, in this order. */
static void sync_state(Tab *t) {
    if (P.nav != t->nav || P.folder_first) {
        P.folder_first = false;
        P.nav = t->nav;
        P.sel_count = 0;
        P.sel_sum = 0;
        char *u = t->kind == LOC_DIR && t->path && !t->remote && !t->arc ? u8_dup_w(t->path) : NULL;
        if (u) {
            PickOut o;
            P.folder_id = begin(&o, "folder");
            pickmsg_str(&o, "path", u);
            send_out(&o);
        }
        free(u);
    }
    uint64_t sum = 0;
    int n = t->sel.count;
    if (!n && !P.sel_count) return;
    if (n == 1 && t->focus && tab_selected(t, t->focus)) sum = t->focus;
    else if (n) for (int i = 0; i < tab_count(t); i++) { const FsEntry *e = tab_at(t, i); if (tab_selected(t, e->id)) sum += e->id * 31 + 7; }
    if (n == P.sel_count && sum == P.sel_sum) return;
    P.sel_count = n;
    P.sel_sum = sum;
    char **v = n ? calloc((size_t)(n < SEL_MAX ? n : SEL_MAX), sizeof *v) : NULL;
    int k = 0;
    for (int i = 0; v && i < tab_count(t) && k < n && k < SEL_MAX; i++) {
        const FsEntry *e = tab_at(t, i);
        wchar_t path[ADDR_MAX];
        if (!tab_selected(t, e->id)) continue;
        tab_entry_path(t, e, path, ADDR_MAX);
        if (path[0] && (v[k] = u8_dup_w(path)) != NULL) k++;
    }
    PickOut o;
    begin(&o, "selection");
    pickmsg_list(&o, "paths", v, k);
    if (n == 1) pickmsg_str(&o, "name", picker.name);
    send_out(&o);
    for (int i = 0; i < k; i++) free(v[i]);
    free(v);
}

void picker_pipe_type(void) {
    PickOut o;
    begin(&o, "type");
    pickmsg_num(&o, "index", picker.req.index);
    send_out(&o);
}

void picker_pipe_control(const char *event, uint32_t ctl, int64_t item, bool on) {
    PickOut o;
    text_event();   /* first the values, so that the app can read them in the event */
    begin(&o, event);
    pickmsg_num(&o, "ctl", ctl);
    pickmsg_num(&o, "item", item);
    pickmsg_num(&o, "on", on);
    pickmsg_controls(&o, &picker.req);
    send_out(&o);
}

/* "a.txt" "b.txt", the text of the name box in the Windows dialog for several files. */
static char *quoted_names(wchar_t *const *paths, int n) {
    size_t len = 1, k = 0;
    for (int i = 0; i < n; i++) len += wcslen(path_leaf(paths[i])) * 3 + 3;
    char *all = malloc(len);
    if (!all) return NULL;
    all[0] = 0;
    for (int i = 0; i < n; i++) {
        char *leaf = u8_dup_w(path_leaf(paths[i]));
        if (leaf) k += (size_t)snprintf(all + k, len - k, "%s\"%s\"", k ? " " : "", leaf);
        free(leaf);
    }
    return all;
}

static void decide(Tab *t, const char *type, int wait, wchar_t *const *paths, int n) {
    sync_state(t);
    char **v = calloc((size_t)n + 1, sizeof *v);
    int k = 0;
    for (int i = 0; v && i < n; i++) if ((v[k] = u8_dup_w(paths[i])) != NULL) k++;
    if (k == n) {
        char *leaf = n == 1 ? u8_dup_w(path_leaf(paths[0])) : picker.edited ? NULL : quoted_names(paths, n);
        PickOut o;
        P.wait_id = begin(&o, type);
        P.wait = wait;
        picker.waiting = true;
        pickmsg_list(&o, "paths", v, k);
        pickmsg_str(&o, "name", leaf ? leaf : picker.name);
        pickmsg_num(&o, "index", picker.req.index);
        pickmsg_controls(&o, &picker.req);
        send_out(&o);
        free(leaf);
    }
    for (int i = 0; i < k; i++) free(v[i]);
    free(v);
}
void picker_pipe_accept(Tab *t, wchar_t *const *paths, int n) { decide(t, "accept", WAIT_ACCEPT, paths, n); }
void picker_pipe_overwrite(Tab *t, const wchar_t *path) {
    wchar_t *p = picker.replace;
    wcscpy(p, path);
    decide(t, "overwrite", WAIT_OVERWRITE, &p, 1);
}

/* ---- messages --------------------------------------------------------------------------------------------------------- */

static void remember_folder(const Tab *t) {
    if (t->kind != LOC_DIR || !t->path || t->remote || t->arc) return;
    char *u = u8_dup_w(t->path);
    if (u && P.memory[11]) db_set_text(P.memory, u);
    free(u);
}

static void answered(Tab *t, int64_t id, int r) {
    Picker *p = &picker;
    if (id == P.folder_id && !r) {   /* the app does not want this folder */
        P.folder_id = 0;
        tab_back(t);
        P.nav = t->nav;
        return;
    }
    if (id != P.wait_id || P.wait == WAIT_NONE) return;
    int wait = P.wait;
    P.wait = WAIT_NONE;
    p->waiting = false;
    if (wait == WAIT_ACCEPT) {
        if (r == 1) {
            P.accepted = p->done = true;
            p->result = 0;
            remember_folder(t);
            bare_window_close();
        } else {
            p->replace[0] = 0;
            if (r == 2) p->error = "Another app is using this file. Close it there, or choose a different name.";
        }
    } else if (!p->replace[0]) return;   /* the user chose another name while the app decided */
    else if (r == 1) picker_replace(t);
    else if (r == 2) p->replace[0] = 0;
    else p->error = "This file already exists. Replace it?";
}

void picker_pipe_frame(Tab *t) {
    if (!picker.pipe || picker.done) return;
    plat_lock(&P.lock);
    Msg *m = P.first;
    P.first = P.last = NULL;
    plat_unlock(&P.lock);
    while (m) {
        Msg *next = m->next;
        int64_t id = 0;
        int answer = 0;
        switch (picker.done ? PM_BAD : pickmsg_read(m->text, m->len, &picker.req, &id, &answer)) {
        case PM_ANSWER: answered(t, id, answer); break;
        case PM_STATE: {
            from_request(false);
            if (picker.req.folder_rev != P.folder_rev) {
                LocKind kind;
                wchar_t path[ADDR_MAX];
                P.folder_rev = picker.req.folder_rev;
                if (folder_of(picker.req.folder, &kind, path)) tab_go(t, kind, kind == LOC_DIR ? path : NULL, NULL);
            }
            break;
        }
        case PM_CLOSE: P.accepted = picker.done = true; picker.result = 1; bare_window_close(); break;
        default: break;
        }
        free(m);
        m = next;
    }
    if (P.broken || P.write_broken) {   /* the app ended, or it uses the Windows dialog now */
        plat_window_give_back(picker.req.hidden);   /* the helper can have ended before it did this */
        P.accepted = picker.done = true;
        bare_window_close();
        return;
    }
    if (picker.done) return;
    if (!P.ready) {
        PickOut o;
        P.ready = true;
        begin(&o, "ready");
        send_out(&o);
    }
    if (!picker.waiting) sync_state(t);
}

void picker_pipe_end(void) {
    if (!picker.pipe || !P.link) return;
    if (!P.accepted) {
        PickOut o;
        begin(&o, "cancel");
        send_out(&o);
    }
    char size[32];
    snprintf(size, sizeof size, "%dx%d", (int)app.win.x, (int)app.win.y);
    db_set_text("dialog.size", size);
    /* The app makes its window active again and closes the pipe. Then this window goes, and no other window comes in front. */
    plat_thread_join(P.thread, 600);
    plat_window_hide();
    plat_pipe_client_cancel(P.link);
    if (plat_thread_join(P.thread, 2000)) {
        plat_thread_free(P.thread);
        plat_pipe_client_close(P.link);
        P.link = NULL;
    }
    pickmsg_free(&picker.req);
}
