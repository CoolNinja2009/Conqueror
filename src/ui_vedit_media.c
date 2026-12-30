/* ui_vedit_media.c: what the video editor reads with ffmpeg while the user works: the frames of the timeline, the
 * waveforms, the titles and pictures of the preview, and the loudness of a clip (src/vedit/measure.c does the work).
 *
 * The drawing code asks for a picture in each frame. The first request puts it in a table, and a thread makes it. A
 * picture that nobody asked for in the last frame waits behind the others, and the oldest ones go when the table is
 * full. Two threads make pictures. A third thread reads the sound, because a long file takes longer.
 *
 * A thread copies the request out of the table, works without the lock, and gives the pixels back. Only the UI thread
 * makes and frees a BareImage. vm_release stops the work on one file, so Replace can move that file. */
#include "ui_vedit.h"
#include "db.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PICTURES 480          /* about 30 MB with frames of 160 x 90 */
#define SOUNDS   (VEDIT_MAX_SOURCES + VEDIT_MAX_ASSETS)
#define LOUD_MAX VEDIT_MAX_CLIPS
#define FRAME_H  90

enum { K_NONE, K_FRAME, K_TITLE, K_PICTURE };
enum { S_WAIT, S_BUSY, S_PIXELS, S_READY, S_FAILED };

typedef struct Picture {
    int      kind, state;
    uint64_t key, file;         /* the hash of the request, and of its file */
    int64_t  at_us;
    int      w, h;
    uint64_t asked;             /* the last frame that asked for it */
    void    *data;              /* a VeditSource, a VeditOver or a path */
    uint8_t *px;
    BareImage image;
} Picture;

typedef struct Sound {
    bool     used;
    int      state;
    wchar_t  path[VEDIT_PATH];
    uint8_t *peaks;
    int      n;
    volatile long ready;
} Sound;

typedef struct Loud {
    int     state;              /* S_WAIT, S_BUSY, S_READY, S_FAILED */
    VeditSource *src;
    int64_t in_us, out_us;
    double  lufs;
} Loud;

typedef struct Worker {
    PlatThread *thread;
    volatile long stop;         /* stops the program that runs now */
    uint64_t file;              /* the file that it reads now, 0: none */
} Worker;

static struct {
    PlatLock lock;
    PlatCond cv, idle;
    bool     quit;
    Worker   work[3];           /* the last one reads the sound */
    Picture  pic[PICTURES];
    Sound    snd[SOUNDS];
    Loud     loud[LOUD_MAX];
    int      nloud;
    uint64_t frame;
    wchar_t  ffmpeg[VEDIT_PATH];
} W = { .lock = PLAT_LOCK_INIT, .cv = PLAT_COND_INIT, .idle = PLAT_COND_INIT, .frame = 1 };

static uint64_t hash(uint64_t h, const void *data, size_t n) {
    const unsigned char *b = data;
    if (!h) h = 14695981039346656037ull;
    for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 1099511628211ull;
    return h ? h : 1;
}
static uint64_t hash_path(const wchar_t *p) { return hash(0, p, wcslen(p) * sizeof *p); }

/* ---- the threads ------------------------------------------------------------------------------------------------- */

/* With the lock: the picture to make next: the one that was asked for last. */
static Picture *next_picture(void) {
    Picture *best = NULL;
    for (int i = 0; i < PICTURES; i++) {
        Picture *p = &W.pic[i];
        if (p->kind == K_NONE || p->state != S_WAIT) continue;
        if (!best || p->asked > best->asked || (p->asked == best->asked && p->kind > best->kind)) best = p;
    }
    return best;
}

static bool make_picture(const Picture *r, const void *data, uint8_t *px, volatile long *stop) {
    if (r->kind == K_FRAME) return vedit_frame_pixels(W.ffmpeg, data, r->at_us, r->w, r->h, px, stop);
    if (r->kind == K_PICTURE) return vedit_picture_pixels(W.ffmpeg, data, r->w, r->h, px, stop);
    wchar_t folder[VEDIT_PATH];
    db_state_dir(folder, VEDIT_PATH);
    return folder[0] && vedit_title_pixels(W.ffmpeg, data, folder, r->w, r->h, px, stop);
}

static unsigned picture_thread(void *arg) {
    Worker *w = arg;
    for (;;) {
        plat_lock(&W.lock);
        Picture *p = NULL;
        while (!W.quit && !(p = next_picture())) plat_cond_wait(&W.cv, &W.lock, PLAT_FOREVER);
        if (W.quit) { plat_unlock(&W.lock); return 0; }
        Picture r = *p;
        void *data = p->data;   /* the thread owns it now */
        p->data = NULL;
        p->state = S_BUSY;
        w->file = r.file;
        plat_atomic_set(&w->stop, 0);
        plat_unlock(&W.lock);
        uint8_t *px = malloc((size_t)r.w * (size_t)r.h * 4);
        bool ok = px && data && make_picture(&r, data, px, &w->stop);
        free(data);
        plat_lock(&W.lock);
        w->file = 0;
        if (p->kind == r.kind && p->key == r.key && p->state == S_BUSY) {   /* else vm_release removed the request */
            p->state = ok ? S_PIXELS : S_FAILED;
            if (ok) { p->px = px; px = NULL; }
        }
        plat_cond_wake_all(&W.idle);
        plat_unlock(&W.lock);
        free(px);
        bare_wake();
    }
}

static unsigned sound_thread(void *arg) {
    Worker *w = arg;
    for (;;) {
        plat_lock(&W.lock);
        Sound *s = NULL;
        Loud *l = NULL;
        while (!W.quit) {   /* a measurement first: the user waits for it */
            for (int i = 0; i < W.nloud && !l; i++) if (W.loud[i].state == S_WAIT) l = &W.loud[i];
            for (int i = 0; i < SOUNDS && !l && !s; i++) if (W.snd[i].used && W.snd[i].state == S_WAIT) s = &W.snd[i];
            if (l || s) break;
            plat_cond_wait(&W.cv, &W.lock, PLAT_FOREVER);
        }
        if (W.quit) { plat_unlock(&W.lock); return 0; }
        plat_atomic_set(&w->stop, 0);
        VeditSource *src = NULL;
        int64_t a = 0, b = 0;
        double lufs = 0;
        if (l) {
            l->state = S_BUSY;
            src = l->src;
            l->src = NULL;
            a = l->in_us;
            b = l->out_us;
        } else s->state = S_BUSY;
        w->file = l ? (src ? hash_path(src->path) : 1) : hash_path(s->path);
        plat_unlock(&W.lock);
        bool ok = l ? src && vedit_measure_loudness(W.ffmpeg, src, a, b, &lufs, &w->stop)
                    : vedit_measure_peaks(W.ffmpeg, s->path, s->peaks, s->n, &s->ready, bare_wake, &w->stop);
        free(src);
        plat_lock(&W.lock);
        w->file = 0;
        if (l) {
            if (l->state == S_BUSY) { l->state = ok ? S_READY : S_FAILED; l->lufs = lufs; }
        } else s->state = ok ? S_READY : S_FAILED;
        plat_cond_wake_all(&W.idle);
        plat_unlock(&W.lock);
        bare_wake();
    }
}

/* With the lock. */
static void start(void) {
    if (!W.ffmpeg[0]) wcscpy(W.ffmpeg, V.ffmpeg);
    for (int i = 0; i < 3; i++)
        if (!W.work[i].thread) W.work[i].thread = plat_thread_start(i < 2 ? picture_thread : sound_thread, &W.work[i]);
    plat_cond_wake_all(&W.cv);
}

/* ---- pictures ---------------------------------------------------------------------------------------------------- */

/* On the UI thread, with the lock. A busy one stays: the thread sees that the kind changed. */
static void picture_clear(Picture *p) {
    if (p->image) bare_image_free(p->image);
    free(p->px);
    free(p->data);
    memset(p, 0, sizeof *p);
}

static BareImage picture(int kind, uint64_t key, uint64_t file, int64_t at_us, int w, int h, const void *data, size_t size) {
    if (w < 2 || h < 2 || w > 4096 || h > 4096) return 0;
    plat_lock(&W.lock);
    Picture *free_one = NULL, *old = NULL, *hit = NULL;
    for (int i = 0; i < PICTURES && !hit; i++) {
        Picture *p = &W.pic[i];
        if (p->kind == kind && p->key == key) hit = p;
        else if (p->kind == K_NONE) { if (!free_one) free_one = p; }
        else if (p->state != S_BUSY && p->asked < W.frame && (!old || p->asked < old->asked)) old = p;
    }
    if (!hit && (free_one || old)) {
        hit = free_one ? free_one : old;
        picture_clear(hit);
        hit->data = malloc(size);
        if (hit->data) {
            memcpy(hit->data, data, size);
            hit->kind = kind;
            hit->state = S_WAIT;
            hit->key = key;
            hit->file = file;
            hit->at_us = at_us;
            hit->w = w;
            hit->h = h;
            start();
        } else hit = NULL;
    }
    BareImage img = 0;
    if (hit) {
        hit->asked = W.frame;
        if (hit->state == S_PIXELS) {
            hit->image = bare_image_from_pixels(hit->w, hit->h, hit->px);
            free(hit->px);
            hit->px = NULL;
            hit->state = S_READY;
        }
        img = hit->image;
    }
    if (!img && kind == K_FRAME) {   /* the nearest frame of the same file that is there */
        int64_t best = INT64_MAX;
        for (int i = 0; i < PICTURES; i++) {
            Picture *p = &W.pic[i];
            int64_t d = p->at_us > at_us ? p->at_us - at_us : at_us - p->at_us;
            if (p->kind == K_FRAME && p->file == file && p->image && d < best) { best = d; img = p->image; }
        }
    }
    plat_unlock(&W.lock);
    return img;
}

BareImage vm_frame(const VeditSource *s, int64_t at_us) {
    if (s->width <= 0 || s->height <= 0) return 0;
    bool turned = s->rotation % 180 != 0;
    double aspect = turned ? (double)s->height / s->width : (double)s->width / s->height;
    int w = (int)(FRAME_H * aspect + 0.5);
    w = w < 24 ? 24 : w > 320 ? 320 : w;
    uint64_t file = hash_path(s->path), key = hash(file, &at_us, sizeof at_us);
    VeditSource c = *s;
    c.keys = NULL;
    c.chapters = NULL;
    c.nchapters = 0;
    return picture(K_FRAME, key, file, at_us, w, FRAME_H, &c, sizeof c);
}

BareImage vm_title(int slot, const VeditOver *o, int w, int h) {
    VeditOver c;
    memset(&c, 0, sizeof c);
    c.size = o->size;
    c.color = o->color;
    c.box = o->box;
    c.font = o->font;
    snprintf(c.text, sizeof c.text, "%s", o->text);
    c.x = c.y = 0.5;
    c.opacity = 1;
    c.end_us = 1000000;
    if (!c.text[0]) return 0;
    uint64_t key = hash(hash(hash(0, &c, sizeof c), &w, sizeof w), &h, sizeof h);
    static uint64_t last[VEDIT_MAX_OVERS];
    BareImage img = picture(K_TITLE, key, 0, 0, w, h, &c, sizeof c);
    if (slot < 0 || slot >= VEDIT_MAX_OVERS) return img;
    if (img) { last[slot] = key; return img; }
    for (int i = 0; i < PICTURES; i++)
        if (W.pic[i].kind == K_TITLE && W.pic[i].key == last[slot]) { W.pic[i].asked = W.frame; return W.pic[i].image; }
    return 0;
}

BareImage vm_picture(const wchar_t *path, int w, int h) {
    uint64_t file = hash_path(path), key = hash(hash(file, &w, sizeof w), &h, sizeof h);
    return picture(K_PICTURE, key, file, 0, w, h, path, (wcslen(path) + 1) * sizeof *path);
}

void vm_frame_end(void) {
    plat_lock(&W.lock);
    for (int i = 0; i < PICTURES; i++) {   /* a request that did not start and that is out of view goes */
        Picture *p = &W.pic[i];
        if (p->kind == K_FRAME && p->state == S_WAIT && p->asked + 3 < W.frame) picture_clear(p);
    }
    W.frame++;
    bool waits = false;
    for (int i = 0; i < PICTURES; i++) waits = waits || W.pic[i].state == S_WAIT || W.pic[i].state == S_BUSY;
    plat_unlock(&W.lock);
    if (waits && plat_test_run()) plat_sleep(10);   /* the clock of a hidden test does not wait for a thread: its pictures get the frames too */
}

/* ---- sound ------------------------------------------------------------------------------------------------------- */

const uint8_t *vm_peaks(const wchar_t *path, int64_t duration_us, int *n) {
    *n = 0;
    if (duration_us <= 0) return NULL;
    Sound *s = NULL;
    plat_lock(&W.lock);
    for (int i = 0; i < SOUNDS && !s; i++) if (W.snd[i].used && !wcscmp(W.snd[i].path, path)) s = &W.snd[i];
    for (int i = 0; i < SOUNDS && !s; i++) {
        if (W.snd[i].used) continue;
        int64_t count = duration_us * VEDIT_PEAKS_PER_S / 1000000 + VEDIT_PEAKS_PER_S;
        if (count > 24 * 3600 * VEDIT_PEAKS_PER_S) count = 24 * 3600 * VEDIT_PEAKS_PER_S;
        s = &W.snd[i];
        memset(s, 0, sizeof *s);
        s->peaks = calloc((size_t)count, 1);
        if (!s->peaks) { s = NULL; break; }
        s->n = (int)count;
        wcsncpy(s->path, path, VEDIT_PATH - 1);
        s->used = true;
        s->state = S_WAIT;
        start();
    }
    const uint8_t *peaks = s && s->state != S_FAILED ? s->peaks : NULL;
    if (peaks) *n = (int)plat_atomic_get(&s->ready);
    plat_unlock(&W.lock);
    return peaks;   /* the memory stays until vm_release or vm_quit, on this thread */
}

int vm_loudness_start(const VeditSource *src, int64_t in_us, int64_t out_us) {
    VeditSource *c = malloc(sizeof *c);
    if (!c) return -1;
    *c = *src;
    c->keys = NULL;
    c->chapters = NULL;
    c->nchapters = 0;
    plat_lock(&W.lock);
    int i = W.nloud < LOUD_MAX ? W.nloud++ : -1;
    if (i >= 0) W.loud[i] = (Loud){ .state = S_WAIT, .src = c, .in_us = in_us, .out_us = out_us };
    else free(c);
    start();
    plat_unlock(&W.lock);
    return i;
}

int vm_loudness_state(int job, double *lufs) {
    plat_lock_shared(&W.lock);
    int s = job >= 0 && job < W.nloud ? W.loud[job].state : S_FAILED;
    if (s == S_READY) *lufs = W.loud[job].lufs;
    plat_unlock_shared(&W.lock);
    return s == S_READY ? VM_DONE : s == S_FAILED ? VM_FAILED : VM_RUNS;
}

/* Waits until a worker does not work on the file. With the lock. */
static void wait_off(Worker *w, uint64_t file) {
    while (w->thread && w->file && (!file || w->file == file)) {
        plat_atomic_set(&w->stop, 1);   /* vedit_run kills ffmpeg within 30 ms */
        if (!plat_cond_wait(&W.idle, &W.lock, 3000)) break;
    }
}

void vm_loudness_clear(void) {
    plat_lock(&W.lock);
    bool busy = false;
    for (int i = 0; i < W.nloud; i++) {
        busy = busy || W.loud[i].state == S_BUSY;
        if (W.loud[i].state == S_WAIT) W.loud[i].state = S_FAILED;
        free(W.loud[i].src);
        W.loud[i].src = NULL;
    }
    if (busy) wait_off(&W.work[2], 0);
    W.nloud = 0;
    plat_unlock(&W.lock);
}

void vm_release(const wchar_t *path) {
    uint64_t file = hash_path(path);
    plat_lock(&W.lock);
    for (int i = 0; i < PICTURES; i++)
        if (W.pic[i].kind != K_NONE && W.pic[i].file == file) picture_clear(&W.pic[i]);
    for (int i = 0; i < SOUNDS; i++)   /* the threads take no new work on the file */
        if (W.snd[i].used && !wcscmp(W.snd[i].path, path) && W.snd[i].state == S_WAIT) W.snd[i].state = S_FAILED;
    for (int i = 0; i < 3; i++) wait_off(&W.work[i], file);
    for (int i = 0; i < SOUNDS; i++)
        if (W.snd[i].used && !wcscmp(W.snd[i].path, path) && W.snd[i].state != S_BUSY) {
            free(W.snd[i].peaks);
            memset(&W.snd[i], 0, sizeof W.snd[i]);
        }
    plat_unlock(&W.lock);
}

void vm_quit(void) {
    plat_lock(&W.lock);
    W.quit = true;
    for (int i = 0; i < 3; i++) plat_atomic_set(&W.work[i].stop, 1);
    plat_cond_wake_all(&W.cv);
    plat_unlock(&W.lock);
    for (int i = 0; i < 3; i++)
        if (W.work[i].thread) {
            /* a thread sets stop to 0 only with the lock and before quit, so one word is enough */
            plat_thread_join(W.work[i].thread, PLAT_FOREVER);
            plat_thread_free(W.work[i].thread);
            W.work[i].thread = NULL;
        }
    for (int i = 0; i < PICTURES; i++) picture_clear(&W.pic[i]);
    for (int i = 0; i < SOUNDS; i++) free(W.snd[i].peaks);
    for (int i = 0; i < W.nloud; i++) free(W.loud[i].src);
    memset(W.snd, 0, sizeof W.snd);
    W.nloud = 0;
    W.quit = false;
}
