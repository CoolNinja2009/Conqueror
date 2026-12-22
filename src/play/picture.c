/* picture.c: see picture.h. A thread asks libmpv (the software renderer of mpv/render.h) for each new picture in the size of
 * the window and wakes the UI thread, which gives the pixels to the graphics card. mpv keeps its clock: the thread waits
 * for the time of each picture, and the window does not. */
#include "picture.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "../plat/plat_sync.h"
#include "../../third_party/mpv/render.h"

typedef struct Pixels { uint32_t *px; int w, h; } Pixels;

static struct {
    mpv_render_context *ctx;
    PlatThread *thread;
    PlatEvent *event;          /* mpv has news, or the size changed */
    PlatAtomic quit;
    PlatLock lock;             /* the fields below */
    int w, h;                  /* the size that the window wants */
    Pixels ready;
    bool fresh;                /* ready has a picture that the window did not take */
    /* UI thread */
    BareImage image;
    int iw, ih;
} S;

static void on_update(void *ctx) { plat_event_set(ctx); }

/* mpv does not say what is in the fourth byte. Bare reads it as alpha. */
static void opaque(Pixels *p) {
    for (size_t i = 0, n = (size_t)p->w * (size_t)p->h; i < n; i++) p->px[i] |= 0xFF000000u;
}

static bool draw(Pixels *p, int w, int h) {
    if (p->w != w || p->h != h || !p->px) {
        free(p->px);
        *p = (Pixels){ malloc((size_t)w * (size_t)h * 4), w, h };
        if (!p->px) return false;
    }
    int size[2] = { w, h };
    size_t stride = (size_t)w * 4;
    mpv_render_param v[] = {
        { MPV_RENDER_PARAM_SW_SIZE, size }, { MPV_RENDER_PARAM_SW_FORMAT, "rgb0" }, { MPV_RENDER_PARAM_SW_STRIDE, &stride },
        { MPV_RENDER_PARAM_SW_POINTER, p->px }, { MPV_RENDER_PARAM_INVALID, NULL },
    };
    if (M.mpv_render_context_render(S.ctx, v) < 0) return false;
    opaque(p);
    return true;
}

static unsigned run(void *arg) {
    (void)arg;
    Pixels back = { 0 };
    int w = 0, h = 0;
    while (plat_wait(S.event, PLAT_FOREVER) && !plat_atomic_get(&S.quit)) {
        uint64_t news = M.mpv_render_context_update(S.ctx);
        plat_lock(&S.lock);
        bool size = w != S.w || h != S.h;
        w = S.w;
        h = S.h;
        plat_unlock(&S.lock);
        if (w <= 0 || h <= 0 || !(size || (news & MPV_RENDER_UPDATE_FRAME)) || !draw(&back, w, h)) continue;
        plat_lock(&S.lock);
        Pixels old = S.ready;
        S.ready = back;
        back = old;
        S.fresh = true;
        plat_unlock(&S.lock);
        M.mpv_render_context_report_swap(S.ctx);
        bare_wake();
    }
    free(back.px);
    return 0;
}

bool picture_start(mpv_handle *mpv) {
    if (!M.mpv_render_context_create) return false;
    mpv_render_param v[] = { { MPV_RENDER_PARAM_API_TYPE, MPV_RENDER_API_TYPE_SW }, { MPV_RENDER_PARAM_INVALID, NULL } };
    if (M.mpv_render_context_create(&S.ctx, mpv, v) < 0) return false;
    plat_lock_init(&S.lock);
    S.event = plat_event_new(false, false);
    if (S.event) {
        M.mpv_render_context_set_update_callback(S.ctx, on_update, S.event);
        S.thread = plat_thread_start(run, NULL);
    }
    if (S.thread) return true;
    picture_stop();
    return false;
}

void picture_stop(void) {
    if (S.thread) {
        plat_atomic_set(&S.quit, 1);
        plat_event_set(S.event);
        plat_thread_join(S.thread, PLAT_FOREVER);
        plat_thread_free(S.thread);
    }
    if (S.ctx) M.mpv_render_context_free(S.ctx);
    if (S.event) plat_event_free(S.event);
    if (S.image) bare_image_free(S.image);
    free(S.ready.px);
    memset(&S, 0, sizeof S);
}

BareImage picture_image(int w, int h) {
    if (!S.thread) return 0;
    plat_lock(&S.lock);
    if (w != S.w || h != S.h) {
        S.w = w;
        S.h = h;
        plat_event_set(S.event);
    }
    if (S.fresh) {
        S.fresh = false;
        if (S.image && (S.iw != S.ready.w || S.ih != S.ready.h)) { bare_image_free(S.image); S.image = 0; }
        if (!S.image) S.image = bare_image_from_pixels(S.iw = S.ready.w, S.ih = S.ready.h, S.ready.px);
        else bare_image_update(S.image, S.ready.px);
    }
    plat_unlock(&S.lock);
    return S.image;
}
