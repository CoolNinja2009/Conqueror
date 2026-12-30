/* artjob.c: see artjob.h. */
#include "artjob.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "bare.h"
#include "covers.h"
#include "../plat/plat_file.h"
#include "../plat/plat_sync.h"
#include "../plat/plat_text.h"

typedef struct Ask { wchar_t *path; uint64_t size, written; CoverSong song; struct Ask *next; } Ask;

static struct {
    PlatLock lock;
    PlatCond wake;
    PlatThread *thread;
    Ask *first;
    int left, found;
    PlatAtomic news, quit;
} A;

static bool quitting(void *ctx) { (void)ctx; return plat_atomic_get(&A.quit) != 0; }

static void drop(Ask *a) { free(a->path); free(a); }

static unsigned run(void *arg) {
    (void)arg;
    plat_thread_priority(NULL, PLAT_PRIORITY_LOW);
    plat_lock(&A.lock);
    for (;;) {
        while (!A.first && !quitting(NULL)) plat_cond_wait(&A.wake, &A.lock, PLAT_FOREVER);
        if (quitting(NULL)) break;
        Ask *a = A.first;
        A.first = a->next;
        plat_unlock(&A.lock);
        CoversState st = covers_find(a->path, a->size, a->written, &a->song, quitting, NULL, NULL, 0);
        drop(a);
        plat_lock(&A.lock);
        if (A.left > 0) A.left--;
        if (st == COVERS_FOUND) { A.found++; plat_atomic_set(&A.news, 1); }
        plat_unlock(&A.lock);
        bare_wake();
        plat_lock(&A.lock);
    }
    plat_unlock(&A.lock);
    return 0;
}

void artjob_add(const PlistItem *it, bool front) {
    Ask *a = calloc(1, sizeof *a);
    size_t cap = strlen(it->path) + 1;
    if (!a || (a->path = malloc(cap * sizeof *a->path)) == NULL || plat_utf8_to_utf16(it->path, -1, a->path, (int)cap) <= 0) { if (a) drop(a); return; }
    a->size = it->size;
    a->written = it->written;
    a->song.duration = it->length;
    snprintf(a->song.artist, sizeof a->song.artist, "%s", it->artist);
    snprintf(a->song.title, sizeof a->song.title, "%s", it->title);
    snprintf(a->song.album, sizeof a->song.album, "%s", it->album);
    plat_lock(&A.lock);
    if (!A.thread && !quitting(NULL)) A.thread = plat_thread_start(run, NULL);
    if (!A.thread) drop(a);
    else {
        Ask **at = &A.first;
        while (!front && *at) at = &(*at)->next;
        a->next = *at;
        *at = a;
        A.left++;
        plat_cond_wake(&A.wake);
    }
    plat_unlock(&A.lock);
}

int artjob_left(void) { plat_lock(&A.lock); int n = A.left; plat_unlock(&A.lock); return n; }
int artjob_found(void) { plat_lock(&A.lock); int n = A.found; plat_unlock(&A.lock); return n; }
void artjob_reset(void) { plat_lock(&A.lock); A.found = 0; plat_unlock(&A.lock); }
bool artjob_news(void) { return plat_atomic_set(&A.news, 0) != 0; }

void artjob_cancel(void) {
    plat_lock(&A.lock);
    while (A.first) { Ask *a = A.first; A.first = a->next; drop(a); A.left--; }
    plat_unlock(&A.lock);
}

void artjob_stop(void) {
    plat_atomic_set(&A.quit, 1);
    artjob_cancel();
    plat_lock(&A.lock);
    plat_cond_wake(&A.wake);
    PlatThread *t = A.thread;
    A.thread = NULL;
    plat_unlock(&A.lock);
    if (t) { plat_thread_join(t, 200); plat_thread_free(t); }   /* a request that runs ends with the process */
}
