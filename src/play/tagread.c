/* tagread.c: see tagread.h. */
#include "tagread.h"

#include <stdlib.h>
#include <string.h>

#include "bare.h"
#include "libname.h"
#include "../plat/plat_file.h"
#include "../plat/plat_media.h"
#include "../plat/plat_paths.h"
#include "../plat/plat_quick.h"
#include "../plat/plat_sync.h"
#include "../plat/plat_text.h"

typedef struct Job { int64_t id; PlistKind kind; struct Job *next; char path[1]; } Job;
typedef struct Answer { TagInfo info; struct Answer *next; } Answer;

static struct {
    PlatLock lock;
    PlatCond more;
    PlatThread *thread;
    Job *first, **last;
    Answer *done, **done_last;
    int left;
    unsigned turn;             /* a clear makes the answer of the file in work void */
    bool stop;
} T = { .lock = PLAT_LOCK_INIT, .more = PLAT_COND_INIT };

static void text(PlatProps *p, const char *name, char *out, int cap) {
    char v[1024] = "";
    plat_props_get(p, name, v, sizeof v);   /* false also for a value that was cut: its start is good here */
    size_t a = strspn(v, " \t\r\n"), n = strlen(v);
    while (n > a && strchr(" \t\r\n", v[n - 1])) n--;
    if (n - a >= (size_t)cap) {
        n = a + (size_t)cap - 1;
        while (n > a && ((unsigned char)v[n] & 0xC0) == 0x80) n--;
    }
    memcpy(out, v + a, n - a);
    out[n - a] = 0;
}

static int number(PlatProps *p, const char *name) {
    char v[64];
    return plat_props_get(p, name, v, sizeof v) ? libname_number(v) : 0;
}

void tagread_file(const wchar_t *path, PlistKind kind, TagInfo *t) {
    PlatStat st;
    if (!plat_stat(path, &st)) return;
    t->size = st.size;
    t->written = st.written;
    bool online = (st.attrs & (PLAT_ATTR_OFFLINE | PLAT_ATTR_RECALL_ON_OPEN | PLAT_ATTR_RECALL_ON_DATA_ACCESS)) != 0;
    int64_t ms = plat_media_duration_ms(path, online);
    if (ms > 0) t->length = (double)ms / 1000;
    PlatProps *p = kind == PLIST_SONG && !online ? plat_props_open(path, false) : NULL;
    if (!p) return;
    text(p, "System.Title", t->title, sizeof t->title);
    text(p, "System.Music.Artist", t->artist, sizeof t->artist);
    text(p, "System.Music.AlbumTitle", t->album, sizeof t->album);
    text(p, "System.Music.AlbumArtist", t->album_artist, sizeof t->album_artist);
    text(p, "System.Music.Genre", t->genre, sizeof t->genre);
    t->year = number(p, "System.Media.Year");
    t->disc = number(p, "System.Music.PartOfSet");
    t->track = number(p, "System.Music.TrackNumber");
    t->rating = number(p, "System.Rating");
    t->bpm = number(p, "System.Music.BeatsPerMinute");
    plat_props_close(p);
}

static unsigned run(void *arg) {
    (void)arg;
    plat_quiet_errors_begin();
    bool os = plat_thread_os_begin(PLAT_APARTMENT_MULTI);
    plat_thread_priority(NULL, PLAT_PRIORITY_LOW);
    wchar_t *path = malloc(sizeof *path * PLAT_LONG_PATH_MAX);
    plat_lock(&T.lock);
    while (path) {
        while (!T.first && !T.stop) plat_cond_wait(&T.more, &T.lock, PLAT_FOREVER);
        if (T.stop) break;
        Job *j = T.first;
        T.first = j->next;
        if (!T.first) T.last = &T.first;
        unsigned turn = T.turn;
        plat_unlock(&T.lock);
        Answer *a = calloc(1, sizeof *a);
        if (a) {
            a->info.id = j->id;
            if (plat_utf8_to_utf16(j->path, -1, path, PLAT_LONG_PATH_MAX) > 0) tagread_file(path, j->kind, &a->info);
        }
        free(j);
        plat_lock(&T.lock);
        if (turn != T.turn) { free(a); continue; }
        T.left--;
        if (a) {
            if (!T.done) T.done_last = &T.done;
            *T.done_last = a;
            T.done_last = &a->next;
        }
        if (!(T.left & 7)) bare_wake();
    }
    plat_unlock(&T.lock);
    free(path);
    if (os) plat_thread_os_end();
    return 0;
}

void tagread_add(int64_t id, const char *path, PlistKind kind) {
    size_t n = strlen(path);
    Job *j = malloc(sizeof *j + n);
    if (!j) return;
    *j = (Job){ .id = id, .kind = kind };
    memcpy(j->path, path, n + 1);
    plat_lock(&T.lock);
    if (!T.first) T.last = &T.first;
    *T.last = j;
    T.last = &j->next;
    T.left++;
    if (!T.thread) T.thread = plat_thread_start(run, NULL);
    plat_cond_wake(&T.more);
    plat_unlock(&T.lock);
}

bool tagread_poll(TagInfo *out) {
    plat_lock(&T.lock);
    Answer *a = T.done;
    if (a) T.done = a->next;
    plat_unlock(&T.lock);
    if (!a) return false;
    *out = a->info;
    free(a);
    return true;
}

int tagread_left(void) {
    plat_lock_shared(&T.lock);
    int n = T.left;
    plat_unlock_shared(&T.lock);
    return n;
}

void tagread_clear(void) {
    plat_lock(&T.lock);
    for (Job *j = T.first, *next; j; j = next) { next = j->next; free(j); }
    for (Answer *a = T.done, *next; a; a = next) { next = a->next; free(a); }
    T.first = NULL;
    T.done = NULL;
    T.left = 0;
    T.turn++;
    plat_unlock(&T.lock);
}

void tagread_stop(void) {
    tagread_clear();
    plat_lock(&T.lock);
    T.stop = true;
    PlatThread *t = T.thread;
    T.thread = NULL;
    plat_cond_wake_all(&T.more);
    plat_unlock(&T.lock);
    if (t) {
        plat_thread_join(t, 1500);   /* a slow drive must not hold the end of the program */
        plat_thread_free(t);
    }
}
