/* measure.c: what the timeline and the preview show of the files: waveforms, small pictures, titles and loudness. Each
 * function runs ffmpeg one time and waits for it, so call it on a worker thread. */
#include "vedit_in.h"
#include "plat_sync.h"

#define COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))

/* ---- waveforms --------------------------------------------------------------------------------------------------- */

enum { PEAK_RATE = 8000, PEAK_SAMPLES = PEAK_RATE / VEDIT_PEAKS_PER_S };

typedef struct Peaks {
    uint8_t *out;
    int      n, at, count, top;
    unsigned char odd;
    bool     have_odd;
    volatile long *ready;
    void   (*wake)(void);
} Peaks;

static void peak_bytes(void *user, const char *bytes, int n) {
    Peaks *p = user;
    const unsigned char *b = (const unsigned char *)bytes;
    int i = 0;
    while (i < n) {
        int v;
        if (p->have_odd) { v = (int16_t)(p->odd | b[i++] << 8); p->have_odd = false; }
        else if (i + 1 < n) { v = (int16_t)(b[i] | b[i + 1] << 8); i += 2; }
        else { p->odd = b[i++]; p->have_odd = true; break; }
        if (v < 0) v = -v;
        if (v > p->top) p->top = v;
        if (++p->count == PEAK_SAMPLES) {
            if (p->at < p->n) p->out[p->at++] = (uint8_t)(p->top >> 7 > 255 ? 255 : p->top >> 7);
            p->count = p->top = 0;
        }
    }
    if (p->ready) plat_atomic_set(p->ready, p->at);
    if (p->wake) p->wake();
}

bool vedit_measure_peaks(const wchar_t *ffmpeg, const wchar_t *path, uint8_t *peaks, int n, volatile long *ready, void (*wake)(void),
                         volatile long *stop) {
    wchar_t api[VEDIT_PATH + 8];
    path_for_api(api, COUNT(api), path);
    const wchar_t *argv[] = {
        L"-nostdin", L"-v", L"error", L"-protocol_whitelist", L"file", L"-i", api, L"-map", L"0:a:0", L"-vn", L"-sn", L"-dn",
        L"-af", L"aresample=8000:first_pts=0", L"-ac", L"1", L"-ar", L"8000", L"-f", L"s16le", L"pipe:1"
    };
    Peaks p = { .out = peaks, .n = n, .ready = ready, .wake = wake };
    return vedit_run_ex(ffmpeg, argv, COUNT(argv), NULL, VEDIT_RUN_LOW_PRIORITY, peak_bytes, &p, stop, NULL, 0) == 0 && p.at > 0;
}

/* ---- loudness ----------------------------------------------------------------------------------------------------- */

bool vedit_measure_loudness(const wchar_t *ffmpeg, const VeditSource *s, int64_t in_us, int64_t out_us, double *lufs, volatile long *stop) {
    Args a = { 0 };
    a_str(&a, "-hide_banner"); a_str(&a, "-nostdin"); a_str(&a, "-nostats"); a_str(&a, "-v"); a_str(&a, "info");
    vedit_input(&a, s, in_us, out_us - in_us, false);
    a_str(&a, "-map"); a_str(&a, "0:a:0"); a_str(&a, "-vn"); a_str(&a, "-sn"); a_str(&a, "-dn");
    a_str(&a, "-af"); a_str(&a, "aformat=channel_layouts=stereo,ebur128=framelog=quiet"); a_str(&a, "-f"); a_str(&a, "null"); a_str(&a, "-");
    char tail[2048];
    bool ok = !a.bad && vedit_run_ex(ffmpeg, (const wchar_t *const *)a.v, a.n, NULL, VEDIT_RUN_LOW_PRIORITY, NULL, NULL, stop, tail,
                                     (int)sizeof tail) == 0;
    a_free(&a);
    /* "  Integrated loudness:\n    I:         -23.0 LUFS" */
    const char *p = ok ? strstr(tail, "Integrated loudness:") : NULL;
    p = p ? strstr(p, "I:") : NULL;
    double v;
    if (!p || sscanf(p + 2, "%lf", &v) != 1 || !(v > -200 && v < 50)) return false;
    *lufs = v;
    return true;
}

double vedit_loud_gain(double lufs) {
    if (!(lufs > -60)) return 0;
    double g = VEDIT_LOUD_TARGET - lufs;
    g = g < -20 ? -20 : g > 20 ? 20 : g;
    return round(g * 10) / 10;
}

/* ---- pictures ----------------------------------------------------------------------------------------------------- */

typedef struct Pixels { uint8_t *p; size_t n, cap; } Pixels;

static void pixel_bytes(void *user, const char *b, int n) {
    Pixels *p = user;
    size_t k = (size_t)n < p->cap - p->n ? (size_t)n : p->cap - p->n;
    memcpy(p->p + p->n, b, k);
    p->n += k;
}

static bool run_pixels(const wchar_t *ffmpeg, Args *a, const wchar_t *cwd, int w, int h, uint8_t *rgba, volatile long *stop) {
    a_str(a, "-frames:v"); a_str(a, "1"); a_str(a, "-f"); a_str(a, "rawvideo"); a_str(a, "-pix_fmt"); a_str(a, "rgba"); a_str(a, "pipe:1");
    Pixels p = { rgba, 0, (size_t)w * (size_t)h * 4 };
    bool ok = !a->bad && vedit_run_ex(ffmpeg, (const wchar_t *const *)a->v, a->n, cwd, VEDIT_RUN_LOW_PRIORITY, pixel_bytes, &p, stop, NULL,
                                      0) == 0 && p.n == p.cap;
    a_free(a);
    return ok;
}

bool vedit_frame_pixels(const wchar_t *ffmpeg, const VeditSource *s, int64_t at_us, int w, int h, uint8_t *rgba, volatile long *stop) {
    Args a = { 0 };
    int64_t last = s->start_us + s->duration_us - 2 * vedit_min_clip_us(s);
    if (at_us > last) at_us = last;
    if (at_us < s->start_us) at_us = s->start_us;
    a_str(&a, "-nostdin"); a_str(&a, "-v"); a_str(&a, "error");
    vedit_input(&a, s, at_us, 2000000, false);
    a_str(&a, "-map"); a_str(&a, "0:v:0"); a_str(&a, "-vf");
    char sq[64];
    int n = vedit_square_filter(s, sq, (int)sizeof sq);
    a_fmt(&a, "%s%sscale=%d:%d:force_original_aspect_ratio=decrease,pad=%d:%d:(ow-iw)/2:(oh-ih)/2", sq, n ? "," : "", w, h, w, h);
    return run_pixels(ffmpeg, &a, NULL, w, h, rgba, stop);
}

bool vedit_title_pixels(const wchar_t *ffmpeg, const VeditOver *o, const wchar_t *folder, int w, int h, uint8_t *rgba, volatile long *stop) {
    wchar_t guid[39], leaf[64], full[VEDIT_PATH], api[VEDIT_PATH + 8];
    if (!plat_guid_text(guid)) return false;
    _snwprintf(leaf, COUNT(leaf) - 1, L"title-%.8ls.txt", guid + 1);
    leaf[COUNT(leaf) - 1] = 0;
    if (!path_join(full, VEDIT_PATH, folder, leaf)) return false;
    path_for_api(api, COUNT(api), full);
    PlatFile *f = plat_file_open(api, PLAT_OPEN_WRITE | PLAT_CREATE_NEW);
    if (!f) return false;
    bool ok = plat_file_write_all(f, o->text, strlen(o->text));
    plat_file_close(f);
    char fx[1200], name[80];
    VeditOver solid = *o;
    solid.opacity = 1;   /* the preview draws the picture with the opacity and the fade */
    u8_from_w(name, (int)sizeof name, leaf, -1);
    vedit_title_filter(&solid, h, name, false, fx, (int)sizeof fx);
    /* The title on black and on white: the difference of the two gives the opacity of each pixel, and then its color. */
    uint8_t *two = ok ? malloc((size_t)w * (size_t)h * 8) : NULL;
    ok = two != NULL;
    if (ok) {
        Args a = { 0 };
        a_str(&a, "-nostdin"); a_str(&a, "-v"); a_str(&a, "error"); a_str(&a, "-filter_complex");
        a_fmt(&a, "color=c=black:s=%dx%d:r=1:d=1,format=rgb24,%s[b];color=c=white:s=%dx%d:r=1:d=1,format=rgb24,%s[w];[b][w]vstack[v]", w, h, fx, w, h, fx);
        a_str(&a, "-map"); a_str(&a, "[v]");
        ok = run_pixels(ffmpeg, &a, folder, w, h * 2, two, stop);
    }
    for (int i = 0; ok && i < w * h; i++) {
        const uint8_t *k = two + i * 4, *wh = two + (w * h + i) * 4;
        int clear = 0;
        for (int c = 0; c < 3; c++) clear += wh[c] - k[c];
        int al = 255 - clear / 3;
        al = al < 0 ? 0 : al > 255 ? 255 : al;
        for (int c = 0; c < 3; c++) {
            int v = al ? k[c] * 255 / al : 0;
            rgba[i * 4 + c] = (uint8_t)(v > 255 ? 255 : v);
        }
        rgba[i * 4 + 3] = (uint8_t)al;
    }
    free(two);
    plat_delete_file(api);
    return ok;
}

bool vedit_picture_pixels(const wchar_t *ffmpeg, const wchar_t *path, int w, int h, uint8_t *rgba, volatile long *stop) {
    Args a = { 0 };
    a_str(&a, "-nostdin"); a_str(&a, "-v"); a_str(&a, "error"); a_str(&a, "-protocol_whitelist"); a_str(&a, "file");
    a_str(&a, "-i"); a_path(&a, path);
    a_str(&a, "-map"); a_str(&a, "0:v:0"); a_str(&a, "-vf"); a_fmt(&a, "scale=%d:%d", w, h);
    return run_pixels(ffmpeg, &a, NULL, w, h, rgba, stop);
}
