/* ui_coder_recover.c: crash recovery of the code editor (ed/edrecover.h, docs/notes/code-editor.md).
 *
 * Each document with changes has a copy in the folder "recover" of the state folder. The copy is at most a second
 * older than the text (some seconds for a large text). It goes when the document has no changes: after a save, after
 * Undo, and after "Don't save". The first frame of the next start opens the copies that a crash left, each as a
 * document with changes. The editor never writes them to the files: only a save of the user does that. */
#include "ui_coder.h"
#include "db.h"
#include "picker.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WRITE_GAP 1.0               /* seconds from a change to its copy */
#define WRITE_GAP_LARGE 5.0         /* the same for a text of more than 1 MB */

typedef struct Slot {
    uint32_t uid;
    bool live;                      /* the document was there in this frame */
    bool copied;                    /* a copy of it is on the disk, or on its way */
    bool again;                        /* the last write failed */
    uint32_t written;               /* CoderDoc.changes of that copy */
    double since;                   /* when the first change without a copy came (0: none) */
    wchar_t *file;                  /* the file of an earlier run that the next copy replaces (heap) */
} Slot;

static struct {
    EdRecover *store;
    Slot *slots;
    int count, cap;
    bool looked;                    /* the copies of earlier runs were read */
} R;

void coder_recover_init(void) {
    if (R.store || picker_active()) return;   /* the file dialog is not the editor of the user */
    wchar_t state[ADDR_MAX], dir[ADDR_MAX];
    db_state_dir(state, ADDR_MAX);
    if (!state[0] || !path_join(dir, ADDR_MAX, state, L"recover")) return;
    R.store = edrecover_start(dir);
}

static Slot *slot_of(uint32_t uid) {
    for (int i = 0; i < R.count; i++) if (R.slots[i].uid == uid) return &R.slots[i];
    if (R.count == R.cap) {
        int cap = R.cap ? R.cap * 2 : 32;
        Slot *p = realloc(R.slots, sizeof *p * (size_t)cap);
        if (!p) return NULL;
        R.slots = p;
        R.cap = cap;
    }
    R.slots[R.count] = (Slot){ .uid = uid };
    return &R.slots[R.count++];
}

static void put(Slot *s, const CoderDoc *d) {
    int len = 0;
    const char *text = bare_doc_text(d->doc, &len);
    EdRecord *r = calloc(1, sizeof *r);
    if (!r || len < 0) { free(r); return; }
    r->path = w_dup(d->path);
    r->text = malloc((size_t)len + 1);
    if (!r->path || !r->text) { edrecord_free(r); return; }   /* the next frame tries again */
    memcpy(r->text, text, (size_t)len);
    r->text[len] = 0;
    r->len = (size_t)len;
    snprintf(r->name, sizeof r->name, "%s", d->name);
    r->info = d->info;
    BareTextPos c = bare_doc_caret(d->doc);
    r->line = c.line;
    r->col = c.col;
    r->time = plat_time_now();
    r->file = s->file;
    s->file = NULL;
    edrecover_put(R.store, s->uid, r);
    s->copied = true;
    s->written = d->changes;
    s->again = false;
    s->since = 0;
}

/* The document has no changes, or it is closed: its copy goes. */
static void drop(Slot *s) {
    if (s->file) {
        EdRecord r = { .file = s->file };
        edrecover_forget(R.store, &r);
        free(s->file);
        s->file = NULL;
    }
    if (s->copied) edrecover_drop(R.store, s->uid);
    s->copied = false;
    s->since = 0;
}

void coder_recover_restored(uint32_t uid, EdRecord *r) {
    Slot *s = R.store ? slot_of(uid) : NULL;
    if (s) {
        free(s->file);
        s->file = r->file;          /* the first copy of this run replaces it, or the document has no changes and it goes */
        r->file = NULL;
        s->since = 1e-9;            /* write at once */
    }
    edrecord_free(r);
}

static void look(void) {
    EdRecord **r = NULL;
    int n = edrecover_take(R.store, &r);
    if (!n) return;
    int room = ED_DOCS_MAX - coder_count(), open = n < room ? n : room;
    for (int i = n - 1; i >= 0; i--) {   /* the newest last, so that it is the document on the screen */
        if (i < open) coder_restore(r[i]);
        else edrecord_free(r[i]);        /* no room: its file stays for the next start */
    }
    free(r);
    if (open > 0)
        app_toast(open == 1 ? "Unsaved text of 1 document is back in the editor."
                            : "Unsaved text of %d documents is back in the editor.", open);
}

void coder_recover_frame(void) {
    if (!R.store) return;
    if (!R.looked) {
        R.looked = true;
        look();
    }
    double now = bare_time(), wait = -1;
    if (edrecover_failed(R.store))      /* for example a full disk: all copies again in 10 seconds */
        for (int i = 0; i < R.count; i++) { R.slots[i].again = true; R.slots[i].since = now + 10; }
    for (int i = 0; i < R.count; i++) R.slots[i].live = false;
    for (int i = 0, n = coder_count(); i < n; i++) {
        CoderDoc d;
        if (!coder_at(i, &d)) continue;
        if (!d.loaded) {   /* the text of the file is on its way: keep what the slot has */
            for (int k = 0; k < R.count; k++) if (R.slots[k].uid == d.uid) R.slots[k].live = true;
            continue;
        }
        if (!d.modified) continue;
        Slot *s = slot_of(d.uid);
        if (!s) continue;
        s->live = true;
        if (s->copied && s->written == d.changes && !s->again) continue;
        if (s->since <= 0) s->since = now;
        int lines = bare_doc_lines(d.doc);
        double gap = lines > 20000 || d.info.disk.size > (1u << 20) ? WRITE_GAP_LARGE : WRITE_GAP;
        double left = s->since + gap - now;
        if (left <= 0) put(s, &d);
        else if (wait < 0 || left < wait) wait = left;
    }
    for (int i = 0; i < R.count; i++) {
        if (R.slots[i].live) continue;
        drop(&R.slots[i]);
        R.slots[i--] = R.slots[--R.count];
    }
    if (wait >= 0) bare_wake_in((float)wait + 0.01f);
}

void coder_recover_quit(bool discard) {
    if (!R.store) return;
    bool keep = false;
    for (int i = 0, n = coder_count(); i < n && !discard; i++) {   /* the window closed without a question (a sign-out) */
        CoderDoc d;
        Slot *s;
        if (!coder_at(i, &d) || !d.loaded || !d.modified || (s = slot_of(d.uid)) == NULL) continue;
        keep = true;
        if (!s->copied || s->again || s->written != d.changes) put(s, &d);
    }
    for (int i = 0; i < R.count && !keep; i++) drop(&R.slots[i]);
    edrecover_stop(R.store, keep);
    for (int i = 0; i < R.count; i++) free(R.slots[i].file);
    free(R.slots);
    memset(&R, 0, sizeof R);
}
