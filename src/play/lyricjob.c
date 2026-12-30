/* lyricjob.c: see lyricjob.h. One worker, which always has the newest request only. */
#include "lyricjob.h"

#include <stdlib.h>
#include <string.h>

#include "bare.h"
#include "covers.h"
#include "opts.h"
#include "store.h"
#include "../plat/plat.h"
#include "../plat/plat_sync.h"

typedef LyricAnswer Answer;

static struct {
    PlatLock lock;
    PlatCond wake;
    PlatThread *thread;
    LyricAsk *next;
    unsigned gen, running;     /* of the newest request, and of the one that runs */
    bool fresh;                /* answer is new */
    Answer answer;
    PlatAtomic quit;
    Answer now;                /* of the window */
} J;

LyricAsk *lyricjob_new(const PlistItem *it) {
    LyricAsk *a = calloc(1, sizeof *a);
    if (!a) return NULL;
    a->path = _strdup(it->path);
    a->artist = _strdup(it->artist);
    a->title = _strdup(it->title);
    a->album = _strdup(it->album);
    a->length = it->length;
    if (a->path && a->artist && a->title && a->album) return a;
    lyricjob_drop(a);
    return NULL;
}

void lyricjob_drop(LyricAsk *a) {
    if (!a) return;
    free(a->path);
    free(a->artist);
    free(a->title);
    free(a->album);
    free(a->tag);
    free(a);
}

const wchar_t *lyricjob_folder(void) {
    static wchar_t dir[PLAT_PATH_MAX];
    if (store_is_private()) return NULL;
    return dir[0] || opts_state_file(L"lyrics", dir) ? dir : NULL;
}

static bool old(void *ctx) {
    (void)ctx;
    if (plat_atomic_get(&J.quit) || !covers_enabled()) return true;
    plat_lock(&J.lock);
    bool o = J.running != J.gen;
    plat_unlock(&J.lock);
    return o;
}

static unsigned run(void *arg) {
    (void)arg;
    plat_lock(&J.lock);
    while (!plat_atomic_get(&J.quit)) {
        LyricAsk *a = J.next;
        if (!a) { plat_cond_wait(&J.wake, &J.lock, PLAT_FOREVER); continue; }
        J.next = NULL;
        J.running = J.gen;
        plat_unlock(&J.lock);
        Answer r = lyricfind(a, old, NULL);
        lyricjob_drop(a);
        plat_lock(&J.lock);
        if (J.running == J.gen) {
            if (J.fresh) lyricfind_free(&J.answer);
            J.answer = r;
            J.fresh = true;
            bare_wake();
        } else lyricfind_free(&r);
    }
    plat_unlock(&J.lock);
    return 0;
}

void lyricjob_ask(const PlistItem *it, const char *tag, bool again) {
    LyricAsk *a = lyricjob_new(it);
    if (!a) return;
    a->tag = tag && tag[0] ? _strdup(tag) : NULL;
    a->online = covers_enabled() && !store_is_private();
    a->youtube = covers_youtube_enabled();
    a->folder = lyricjob_folder();
    a->again = again;
    lyricfind_free(&J.now);
    J.now.state = LYRIC_LOOKS;
    plat_lock(&J.lock);
    lyricjob_drop(J.next);
    J.next = a;
    J.gen++;
    if (J.fresh) { lyricfind_free(&J.answer); J.fresh = false; }
    if (!J.thread) J.thread = plat_thread_start(run, NULL);
    plat_cond_wake(&J.wake);
    plat_unlock(&J.lock);
}

LyricState lyricjob_poll(const Lyrics **l, LyricFrom *from) {
    plat_lock(&J.lock);
    if (J.fresh) {
        lyricfind_free(&J.now);
        J.now = J.answer;
        J.answer = (Answer){ 0 };
        J.fresh = false;
    }
    plat_unlock(&J.lock);
    *l = &J.now.l;
    *from = J.now.from;
    return J.now.state;
}

void lyricjob_stop(void) {
    plat_atomic_set(&J.quit, 1);
    plat_lock(&J.lock);
    plat_cond_wake(&J.wake);
    PlatThread *t = J.thread;
    J.thread = NULL;
    plat_unlock(&J.lock);
    if (t) { plat_thread_join(t, 200); plat_thread_free(t); }
}
