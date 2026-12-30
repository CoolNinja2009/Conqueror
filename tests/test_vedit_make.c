/* Real exports of the complete editor with the ffmpeg that the test finds: filters of one clip, transitions, titles, a
 * picture on top, music, reverse, sound files, GIF, one frame, chapters and subtitles, and project files. ffprobe and the
 * pixels of the output tell if the result is correct. The videos are made up, in a fixture folder under %TEMP%.
 *
 * test_vedit_make <part>: one part, so that ctest can run the parts at the same time. It returns 77 with no ffmpeg. */
#include "test.h"
#include "vedit.h"

#include <math.h>
#include <stdlib.h>

#define SEC 1000000ll

static wchar_t ffmpeg[VEDIT_PATH], ffprobe[VEDIT_PATH], journal[MAX_PATH * 2], outdir[MAX_PATH * 2];
static VeditCaps caps;

static void text_add(void *user, const char *b, int n) { strncat(user, b, (size_t)n); }

static bool tool(const wchar_t **args) {
    char tail[600];
    int n = 0;
    while (args[n]) n++;
    int rc = vedit_run(ffmpeg, args, n, NULL, NULL, NULL, NULL, tail, (int)sizeof tail);
    if (rc) printf("  ffmpeg: %d %s\n", rc, tail);
    return rc == 0;
}

/* A video from two lavfi sources. sound NULL: no sound. */
static void make(const wchar_t *name, const wchar_t *video, const wchar_t *sound, const wchar_t *len, wchar_t *path) {
    fx_path(path, name);
    const wchar_t *with[] = { L"-v", L"error", L"-y", L"-f", L"lavfi", L"-t", len, L"-i", video, L"-f", L"lavfi", L"-t", len, L"-i", sound,
                              L"-c:v", L"mpeg4", L"-q:v", L"2", L"-g", L"15", L"-c:a", L"aac", L"-b:a", L"128k", path, NULL };
    const wchar_t *none[] = { L"-v", L"error", L"-y", L"-f", L"lavfi", L"-t", len, L"-i", video, L"-c:v", L"mpeg4", L"-q:v", L"2", L"-g", L"15", path, NULL };
    CHECK(tool(sound ? with : none));
}

static void add(VeditList *l, const wchar_t *path) {
    VeditSource s;
    char err[256];
    bool ok = vedit_probe_source(ffprobe, path, &s, NULL, err, (int)sizeof err);
    CHECK(ok);
    if (ok) CHECK(vedit_add_source(l, &s) >= 0);
    l->on_keys = false;
}

/* Builds and runs the export. out gets the path. */
static bool export(const VeditList *l, VeditOptions o, wchar_t *out) {
    char err[400] = "";
    out[0] = 0;
    o.folder = outdir;
    if (o.encode) o.force = caps.libopenh264 ? VEDIT_ENC_OPENH264 : VEDIT_ENC_X264;
    VeditPlan *p = vedit_plan_new();
    bool ok = vedit_plan_build(l, &o, &caps, ffmpeg, p, err, (int)sizeof err);
    if (!ok) printf("  plan: %s\n", err);
    if (ok) {
        static VeditResult r;
        VeditExportOptions e = { 0 };
        e.ffprobe = ffprobe;
        e.journal_dir = journal;
        ok = vedit_export_run(p, &e, NULL, NULL, NULL, &r) == VEDIT_EXPORT_DONE;
        if (ok) wcscpy(out, r.done_path);
        else {
            printf("  export: %s\n", r.err);
            for (int i = 0; i < p->nsteps; i++) { printf("  step %d:", i); for (int k = 0; k < p->steps[i].argc; k++) printf(" %ls", p->steps[i].argv[k]); printf("\n"); }
            for (int i = 0; i < p->ntexts; i++) printf("  text: %s\n", p->texts[i].text);
        }
    }
    vedit_plan_free(p);
    free(p);
    /* no temporary folder stays, and no journal */
    wchar_t pat[MAX_PATH * 2];
    WIN32_FIND_DATAW fd;
    _snwprintf(pat, MAX_PATH * 2, L"%ls\\.conqueror-edit-*", outdir);
    CHECK(FindFirstFileW(pat, &fd) == INVALID_HANDLE_VALUE);
    return ok;
}

static VeditOptions enc(void) { VeditOptions o = { .encode = true, .preset = VEDIT_HIGH }; return o; }

/* ffprobe -count_packets: the number of the frames of the video. */
static int frames(const wchar_t *path) {
    char t[4096] = "";
    const wchar_t *a[] = { L"-v", L"error", L"-select_streams", L"v:0", L"-count_packets", L"-show_entries", L"stream=nb_read_packets", L"-of", L"csv=p=0", path };
    vedit_run(ffprobe, a, 10, NULL, text_add, t, NULL, NULL, 0);
    return atoi(t);
}

/* The middle of an area of the frame at a time, as 0xRRGGBB. fx, fy: parts of the picture. */
static unsigned color_at(const wchar_t *path, int64_t at, double fx, double fy) {
    static uint8_t px[320 * 240 * 4];
    VeditSource s;
    char err[200];
    if (wcsstr(path, L".png")) { if (!vedit_picture_pixels(ffmpeg, path, 320, 240, px, NULL)) return 0xFFFFFFFF; }
    else if (!vedit_probe_source(ffprobe, path, &s, NULL, err, (int)sizeof err)) return 0xFFFFFFFF;
    else if (!vedit_frame_pixels(ffmpeg, &s, s.start_us + at, 320, 240, px, NULL)) return 0xFFFFFFFF;
    long sum[3] = { 0 };
    int cx = (int)(fx * 319), cy = (int)(fy * 239), n = 0;
    for (int y = cy - 3; y <= cy + 3; y++)
        for (int x = cx - 3; x <= cx + 3; x++) {
            if (x < 0 || y < 0 || x > 319 || y > 239) continue;
            for (int k = 0; k < 3; k++) sum[k] += px[(y * 320 + x) * 4 + k];
            n++;
        }
    return (unsigned)(sum[0] / n) << 16 | (unsigned)(sum[1] / n) << 8 | (unsigned)(sum[2] / n);
}

static bool near_color(unsigned got, unsigned want, int tol) {
    if (got == 0xFFFFFFFF) return false;
    for (int k = 0; k < 24; k += 8) if (abs((int)(got >> k & 255) - (int)(want >> k & 255)) > tol) { printf("    color %06X, wanted %06X\n", got, want); return false; }
    return true;
}

static int64_t length(const wchar_t *path) {
    VeditAsset a;
    char err[200];
    return vedit_probe_asset(ffprobe, path, VEDIT_ASSET_SOUND, &a, NULL, err, (int)sizeof err) ? a.duration_us
         : vedit_probe_asset(ffprobe, path, VEDIT_ASSET_PICTURE, &a, NULL, err, (int)sizeof err) ? a.duration_us : -1;
}
static bool about(int64_t got, int64_t want, int64_t tol) {
    if (llabs(got - want) <= tol) return true;
    printf("    got %lld, wanted %lld\n", (long long)got, (long long)want);
    return false;
}

/* The loudest value of the sound between two times, 0 to 255. */
static int peak(const wchar_t *path, double from, double to) {
    static uint8_t v[VEDIT_PEAKS_PER_S * 60];
    volatile long n = 0;
    if (!vedit_measure_peaks(ffmpeg, path, v, (int)sizeof v, &n, NULL, NULL)) return -1;
    int top = 0;
    for (int i = (int)(from * VEDIT_PEAKS_PER_S); i < (int)(to * VEDIT_PEAKS_PER_S) && i < n; i++) if (v[i] > top) top = v[i];
    return top;
}

static wchar_t red[MAX_PATH * 2], blue[MAX_PATH * 2], quiet[MAX_PATH * 2], bars[MAX_PATH * 2];

static void sources(void) {
    make(L"red.mp4", L"color=c=red:s=320x240:r=30", L"sine=f=440:r=48000,volume=4", L"4", red);
    make(L"it's blue.mp4", L"color=c=blue:s=640x360:r=25", L"sine=f=880:r=44100,volume=4", L"3", blue);
    make(L"green.mp4", L"color=c=lime:s=240x320:r=24", NULL, L"3", quiet);
    /* left half red, right half blue; the picture gets brighter from 0 to 4 s in its lower part */
    make(L"bars.mp4", L"color=c=red:s=160x240:r=30[a];color=c=blue:s=160x240:r=30[b];[a][b]hstack", L"sine=f=440:r=48000,volume=4", L"4", bars);
}

static VeditFilters reset(void) { VeditFilters f; vedit_filters_reset(&f); return f; }

TEST(p_filters) {
    wchar_t out[VEDIT_PATH];
    /* two clips, each with its own filters: a flip and double speed, then a mute and a rotation */
    VeditList *l = vedit_list_new();
    add(l, bars);
    CHECK(vedit_split(l, 2 * SEC));
    VeditFilters f = reset();
    f.flip_h = 1; f.speed = 2;
    vedit_mark(l, 0, 0, true);
    CHECK(vedit_apply_filters(l, &f, VEDIT_FX_ALL, false));
    f = reset();
    f.mute = 1; f.rotate = 90;
    vedit_mark(l, 1, 1, true);
    CHECK(vedit_apply_filters(l, &f, VEDIT_FX_ALL, false));
    CHECK(vedit_length(l) == 3 * SEC && vedit_copy_check(l) == VEDIT_COPY_FILTERS);
    CHECK(export(l, enc(), out));
    CHECK(about(frames(out), 90, 0) && about(length(out), 3 * SEC, 60000));
    CHECK(near_color(color_at(out, SEC / 2, 0.2, 0.5), 0x0000FF, 24) && near_color(color_at(out, SEC / 2, 0.8, 0.5), 0xFF0000, 24));   /* flipped */
    CHECK(near_color(color_at(out, 2 * SEC, 0.5, 0.2), 0xFF0000, 24) && near_color(color_at(out, 2 * SEC, 0.5, 0.8), 0x0000FF, 24));   /* turned */
    CHECK(near_color(color_at(out, 2 * SEC, 0.05, 0.5), 0x000000, 12));   /* the bars at its sides */
    CHECK(peak(out, 0.2, 0.8) > 60 && peak(out, 1.3, 2.8) <= 2);
    vedit_list_free(l);

    /* one clip: crop, steady, color, volume and fades */
    l = vedit_list_new();
    add(l, bars);
    f = reset();
    f.crop_w = 100; f.crop_h = 120; f.crop_x = 200; f.crop_y = 60; f.steady = 1; f.fade_in_s = 1; f.fade_out_s = 1; f.gain_db = -20; f.saturation = 0;
    CHECK(vedit_apply_filters(l, &f, VEDIT_FX_ALL, true) && export(l, enc(), out));
    VeditSource s;
    char err[200];
    CHECK(vedit_probe_source(ffprobe, out, &s, NULL, err, (int)sizeof err) && s.width == 100 && s.height == 120);
    unsigned mid = color_at(out, 2 * SEC, 0.5, 0.5), start = color_at(out, 0, 0.5, 0.5);
    CHECK(abs((int)(mid >> 16) - (int)(mid & 255)) < 8 && near_color(start, 0, 12));
    CHECK(peak(out, 1.5, 2.5) > 2 && peak(out, 1.5, 2.5) < 40);
    vedit_list_free(l);

    /* no filters: a stream copy also after a move of a clip */
    l = vedit_list_new();
    add(l, bars);
    VeditScan *scan = vedit_probe_keys_start(ffprobe, &l->sources[0], NULL, NULL);
    while (vedit_probe_keys_state(scan) == VEDIT_SCAN_RUNNING) Sleep(10);
    vedit_probe_keys_stop(scan);
    CHECK(vedit_split(l, 2 * SEC));
    vedit_mark(l, 0, 0, true);
    CHECK(vedit_move_marked(l, 2) && l->clips[0].in_us == 2 * SEC && vedit_copy_check(l) == VEDIT_COPY_OK);
    VeditOptions c = { 0 };
    CHECK(export(l, c, out) && about(frames(out), 120, 0) && about(length(out), 4 * SEC, 80000));
    vedit_list_free(l);
}

TEST(p_join) {
    wchar_t out[VEDIT_PATH];
    /* red -(fade 1 s)- blue (other size and rate) -(black 1 s)- green (no sound, vertical) */
    VeditList *l = vedit_list_new();
    add(l, red); add(l, blue); add(l, quiet);
    CHECK(vedit_set_transition(l, 1, VEDIT_TRANS_FADE, SEC) && vedit_set_transition(l, 2, VEDIT_TRANS_BLACK, SEC));
    CHECK(vedit_length(l) == 8 * SEC && export(l, enc(), out));
    CHECK(about(frames(out), 240, 0) && about(length(out), 8 * SEC, 60000));
    CHECK(near_color(color_at(out, 1 * SEC, 0.5, 0.5), 0xFF0000, 16));
    CHECK(near_color(color_at(out, 3500000, 0.5, 0.5), 0x7F007F, 24));   /* half and half */
    CHECK(near_color(color_at(out, 4500000, 0.5, 0.5), 0x0000FF, 16) && near_color(color_at(out, 4500000, 0.5, 0.02), 0, 12));
    CHECK(near_color(color_at(out, 5500000, 0.5, 0.5), 0x000000, 40));   /* through black */
    CHECK(near_color(color_at(out, 7 * SEC, 0.5, 0.5), 0x00FF00, 24));
    CHECK(peak(out, 1, 2) > 60 && peak(out, 6.2, 7.8) <= 2);
    vedit_list_free(l);

    /* many clips: the rounding of the times must not add up */
    l = vedit_list_new();
    add(l, bars);
    for (int i = 1; i < 30; i++) CHECK(vedit_split(l, i * 133337ll));
    VeditFilters f = reset();
    f.speed = 1.3;
    CHECK(l->nclips == 30 && vedit_apply_filters(l, &f, VEDIT_FX_SPEED, true) && export(l, enc(), out));
    CHECK(about(length(out), vedit_length(l), 60000) && about(frames(out), llround((double)vedit_length(l) / 1e6 * 30), 1));
    vedit_list_free(l);
}

static VeditOver title(int64_t from, int64_t to, const char *text) {
    VeditOver o;
    memset(&o, 0, sizeof o);
    o.kind = VEDIT_OVER_TITLE;
    o.start_us = from; o.end_us = to; o.x = 0.5; o.y = 0.5; o.size = 0.5; o.opacity = 1; o.color = 0xFFFFFF;
    strcpy(o.text, text);
    return o;
}

static int count_like(const uint8_t *px, int n, unsigned want) {
    int c = 0;
    for (int i = 0; i < n; i++)
        if (abs(px[i * 4] - (int)(want >> 16)) < 40 && abs(px[i * 4 + 1] - (int)(want >> 8 & 255)) < 40 && abs(px[i * 4 + 2] - (int)(want & 255)) < 40) c++;
    return c;
}

TEST(p_overs) {
    static uint8_t px[320 * 240 * 4], own[320 * 240 * 4];
    wchar_t out[VEDIT_PATH], logo[MAX_PATH * 2], dir[MAX_PATH * 2];
    char err[200];
    fx_path(logo, L"logo's.png");
    const wchar_t *a[] = { L"-v", L"error", L"-y", L"-f", L"lavfi", L"-i", L"color=c=yellow:s=60x30:d=0.1,format=rgba", L"-frames:v", L"1", logo, NULL };
    CHECK(tool(a));
    VeditList *l = vedit_list_new();
    add(l, red);
    VeditOver t = title(SEC, 3 * SEC, "50% 'X': \\[a]\n\xC3\xA9;,=");
    t.size = 0.2;
    t.box = 1;
    CHECK(vedit_add_over(l, &t) == 0);
    VeditAsset as;
    CHECK(vedit_probe_asset(ffprobe, logo, VEDIT_ASSET_PICTURE, &as, NULL, err, (int)sizeof err) && as.width == 60 && as.height == 30);
    VeditOver o = title(0, 2 * SEC, "");
    o.kind = VEDIT_OVER_PICTURE; o.asset = vedit_add_asset(l, &as); o.x = 0.125; o.y = 0.1; o.size = 0.25; o.opacity = 0.5;
    CHECK(vedit_add_over(l, &o) == 1 && export(l, enc(), out));
    CHECK(about(frames(out), 120, 0));
    CHECK(near_color(color_at(out, SEC, 0.125, 0.1), 0xFF7F00, 24) && near_color(color_at(out, 2500000, 0.125, 0.1), 0xFF0000, 16));
    VeditSource s;
    CHECK(vedit_probe_source(ffprobe, out, &s, NULL, err, (int)sizeof err));
    CHECK(vedit_frame_pixels(ffmpeg, &s, s.start_us + SEC / 2, 320, 240, px, NULL) && count_like(px, 320 * 240, 0xFFFFFF) == 0);
    CHECK(vedit_frame_pixels(ffmpeg, &s, s.start_us + 2200000, 320, 240, px, NULL));
    int in_video = count_like(px, 320 * 240, 0xFFFFFF);
    /* the picture of the title for the preview has about the same letters at the same place */
    fx_path(dir, L"");
    CHECK(vedit_title_pixels(ffmpeg, &l->overs[0], dir, 320, 240, own, NULL));
    int in_own = 0, both = 0, boxed = 0;
    for (int i = 0; i < 320 * 240; i++) {
        bool v = count_like(px + i * 4, 1, 0xFFFFFF) == 1, w = own[i * 4 + 3] > 220 && own[i * 4] > 215;
        in_own += w;
        both += v && w;
        boxed += own[i * 4 + 3] > 100 && own[i * 4] < 20;
    }
    printf("    letters: video %d, preview %d, both %d, box %d\n", in_video, in_own, both, boxed);
    CHECK(in_video > 300 && in_own > 300 && both > in_own * 7 / 10 && boxed > 1000 && own[3] == 0);
    CHECK(vedit_picture_pixels(ffmpeg, logo, 30, 15, own, NULL) && own[0] > 240 && own[1] > 240 && own[2] < 20 && own[3] == 255);
    vedit_list_free(l);
}

TEST(p_music) {
    wchar_t out[VEDIT_PATH], song[MAX_PATH * 2];
    char err[200];
    fx_path(song, L"song.mp3");
    const wchar_t *a[] = { L"-v", L"error", L"-y", L"-f", L"lavfi", L"-i", L"sine=f=200:r=44100:d=1.5,volume=3", L"-c:a", L"libmp3lame", song, NULL };
    CHECK(tool(a));
    VeditList *l = vedit_list_new();
    add(l, red); add(l, quiet);   /* 4 s with sound, 3 s with none */
    vedit_mark(l, 0, 0, true);
    VeditAsset as;
    CHECK(vedit_probe_asset(ffprobe, song, VEDIT_ASSET_SOUND, &as, NULL, err, (int)sizeof err) && about(as.duration_us, 1500000, 60000));
    VeditMusic m;
    memset(&m, 0, sizeof m);
    m.on = 1; m.asset = vedit_add_asset(l, &as); m.loop = 1; m.fade_out_s = 1;
    CHECK(vedit_set_music(l, &m) && export(l, enc(), out) && about(length(out), 7 * SEC, 60000));
    int loud = peak(out, 5, 5.8);
    CHECK(loud > 30 && peak(out, 6.94, 7) < loud / 2);   /* the loop fills the end, with the fade */
    vedit_list_free(l);
    /* ducking: the key is the sound of the video; a filter tells the music from the tone of the clip */
    for (int duck = 0; duck < 2; duck++) {
        static int level[2];
        l = vedit_list_new();
        add(l, red); add(l, quiet);
        m.asset = vedit_add_asset(l, &as); m.duck = duck; m.fade_out_s = 0; m.at_us = SEC / 2;
        CHECK(vedit_set_music(l, &m));
        VeditOptions o = { .what = VEDIT_OUT_SOUND, .sound = VEDIT_WAV };
        CHECK(export(l, o, out));
        wchar_t low[MAX_PATH * 2];
        fx_path(low, duck ? L"low1.wav" : L"low0.wav");
        const wchar_t *lp[] = { L"-v", L"error", L"-y", L"-i", out, L"-af", L"lowpass=f=210:p=2,lowpass=f=210:p=2,lowpass=f=210:p=2", low, NULL };
        CHECK(tool(lp));
        level[duck] = peak(low, 2, 3.5);
        int none = peak(low, 0.1, 0.35), after = peak(low, 5.5, 6.5);
        printf("    before the music %d, after the sound %d\n", none, after);
        CHECK(after > 20 && none < after / 2);
        if (duck) { printf("    music under the sound: %d, with ducking %d\n", level[0], level[1]); CHECK(level[1] < level[0] * 2 / 3); }
        vedit_list_free(l);
    }
}

TEST(p_outputs) {
    wchar_t out[VEDIT_PATH];
    char err[200];
    VeditList *l = vedit_list_new();
    add(l, red); add(l, blue);
    CHECK(vedit_set_transition(l, 1, VEDIT_TRANS_FADE, SEC));
    for (int i = 0; i < VEDIT_SOUNDS; i++) {
        VeditOptions o = { .what = VEDIT_OUT_SOUND, .sound = (VeditSound)i };
        VeditSource s;
        CHECK(export(l, o, out) && about(length(out), 6 * SEC, 80000) && peak(out, 1, 2) > 60);
        CHECK(!vedit_probe_source(ffprobe, out, &s, NULL, err, (int)sizeof err));   /* no picture */
    }
    VeditOptions g = { .what = VEDIT_OUT_GIF, .height = 120 };
    CHECK(export(l, g, out) && about(length(out), 6 * SEC, 100000) && about(frames(out), 90, 1));
    CHECK(near_color(color_at(out, SEC, 0.5, 0.5), 0xFF0000, 24) && near_color(color_at(out, 5 * SEC, 0.5, 0.5), 0x0000FF, 24));
    /* one frame: in a clip, in the transition, at the end */
    static const struct { int64_t at; unsigned color; } fr[] = { { 0, 0xFF0000 }, { 2 * SEC, 0xFF0000 }, { 3500000, 0x7F007F }, { 6 * SEC, 0x0000FF } };
    for (int i = 0; i < 4; i++) {
        VeditOptions o = { .what = VEDIT_OUT_FRAME, .at_us = fr[i].at };
        CHECK(export(l, o, out) && wcsstr(out, L".png") && near_color(color_at(out, 0, 0.5, 0.5), fr[i].color, 24));
    }
    /* a size and a frame rate */
    VeditOptions o = enc();
    o.height = 120; o.fps_num = 12; o.fps_den = 1;
    VeditSource s;
    CHECK(export(l, o, out) && vedit_probe_source(ffprobe, out, &s, NULL, err, (int)sizeof err) && s.width == 160 && s.height == 120 && s.fps_num == 12 &&
          about(frames(out), 72, 0));
    vedit_list_free(l);
    /* the exact frame: each frame of this video has its number as its brightness */
    wchar_t count[MAX_PATH * 2];
    make(L"count.mkv", L"color=c=black:s=160x120:r=25,format=gray,geq=lum='N*2',format=yuv420p", NULL, L"4", count);
    l = vedit_list_new();
    add(l, count);
    int last = -1, good = 0;
    for (int f = 40; f < 48; f++) {
        VeditOptions one = { .what = VEDIT_OUT_FRAME, .at_us = f * 40000ll };
        CHECK(export(l, one, out));
        int v = (int)(color_at(out, 0, 0.5, 0.5) & 255);
        good += v > last;
        printf("    frame %d: %d\n", f, v);
        last = v;
    }
    CHECK(good == 8);
    vedit_list_free(l);
}

TEST(p_reverse) {
    wchar_t up[MAX_PATH * 2], out[VEDIT_PATH];
    /* the picture gets brighter and the sound gets louder */
    make(L"up.mp4", L"color=c=black:s=160x120:r=30,format=gray,geq=lum='16+N*0.6',format=yuv420p", L"sine=f=440:r=48000,volume='0.3+t*0.35':eval=frame", L"12", up);
    VeditList *l = vedit_list_new();
    add(l, up);
    VeditFilters f = reset();
    f.reverse = 1;
    CHECK(vedit_split(l, 1 * SEC));
    vedit_mark(l, 1, 1, true);
    CHECK(vedit_apply_filters(l, &f, VEDIT_FX_ALL, false) && vedit_set_transition(l, 1, VEDIT_TRANS_FADE, SEC / 2) && export(l, enc(), out));
    CHECK(about(length(out), 11500000, 60000) && about(frames(out), 345, 0));
    int before = (int)(color_at(out, 1200000, 0.5, 0.5) & 255), ok = 1;
    for (int i = 2; i <= 11; i++) {   /* over the joint of the pieces of 10 s too */
        int v = (int)(color_at(out, i * SEC, 0.5, 0.5) & 255);
        if (v >= before) { ok = 0; printf("    %d s: %d after %d\n", i, v, before); }
        before = v;
    }
    CHECK(ok && peak(out, 1.5, 2.5) > peak(out, 10, 11) * 3 / 2);
    vedit_list_free(l);
}

static void metadata(void);
static void deep_folder(void);

TEST(p_keep) {   /* subtitles and chapters */
    metadata();
#ifdef _WIN32
    deep_folder();
#endif
    wchar_t mkv[MAX_PATH * 2], srt[MAX_PATH * 2], meta[MAX_PATH * 2], out[VEDIT_PATH];
    char err[200];
    fx_file(L"s.srt", "1\n00:00:00,500 --> 00:00:01,500\nHello\n\n2\n00:00:02,500 --> 00:00:03,500\nWorld\n\n");
    fx_file(L"m.txt", ";FFMETADATA1\n[CHAPTER]\nTIMEBASE=1/1000\nSTART=0\nEND=2000\ntitle=First\n[CHAPTER]\nTIMEBASE=1/1000\nSTART=2000\nEND=4000\ntitle=Second; \\= 2\n");
    fx_path(srt, L"s.srt");
    fx_path(meta, L"m.txt");
    fx_path(mkv, L"subs.mkv");
    const wchar_t *a[] = { L"-v", L"error", L"-y", L"-i", bars, L"-i", srt, L"-i", meta, L"-map", L"0", L"-map", L"1", L"-map_chapters", L"2", L"-c", L"copy", mkv, NULL };
    CHECK(tool(a));
    for (int parts = 0; parts < 2; parts++) {
        VeditList *l = vedit_list_new();
        add(l, mkv);
        CHECK(l->sources[0].nsubs == 1 && l->sources[0].nchapters == 2);
        VeditScan *scan = vedit_probe_keys_start(ffprobe, &l->sources[0], NULL, NULL);
        while (vedit_probe_keys_state(scan) == VEDIT_SCAN_RUNNING) Sleep(10);
        vedit_probe_keys_stop(scan);
        l->on_keys = true;   /* the times of an MKV file are not exact */
        CHECK(vedit_trim_edge(l, 0, VEDIT_EDGE_START, 1 * SEC));
        if (parts) { CHECK(vedit_split(l, 1 * SEC)); vedit_mark(l, 0, 0, true); CHECK(vedit_move_marked(l, 2)); }
        VeditOptions c = { 0 };
        VeditSource s;
        if (vedit_copy_check(l) != VEDIT_COPY_OK) printf("    no copy: %s\n", vedit_copy_check_text(vedit_copy_check(l)));
        CHECK(vedit_copy_check(l) == VEDIT_COPY_OK && export(l, c, out) && wcsstr(out, L".mkv"));
        CHECK(vedit_probe_source(ffprobe, out, &s, NULL, err, (int)sizeof err));
        printf("    %d subtitles, %d chapters\n", s.nsubs, s.nchapters);
        CHECK(s.nsubs == 1 && s.nchapters == 2);
        if (s.nchapters == 2) {
            printf("    %s %lld to %lld, %s\n", s.chapters[0].title, (long long)s.chapters[0].start_us, (long long)s.chapters[0].end_us, s.chapters[1].title);
            CHECK(!strcmp(s.chapters[0].title, parts ? "Second; = 2" : "First") && about(s.chapters[0].end_us, parts ? 2 * SEC : 1 * SEC, 60000));
        }
        /* an encode keeps the chapters */
        if (!parts) {
            VeditSource e;
            CHECK(export(l, enc(), out) && vedit_probe_source(ffprobe, out, &e, NULL, err, (int)sizeof err) && e.nchapters == 2);
        }
        vedit_list_free(l);
    }
}

/* The title of the video stays in an encode, also with chapters. The chapters of the music do not come in. */
static void metadata(void) {
    wchar_t meta[MAX_PATH * 2], vid[MAX_PATH * 2], book[MAX_PATH * 2], out[VEDIT_PATH];
    char err[200], t[512] = "";
    fx_file(L"md.txt", ";FFMETADATA1\ntitle=My trip\n[CHAPTER]\nTIMEBASE=1/1000\nSTART=0\nEND=2000\ntitle=One\n[CHAPTER]\nTIMEBASE=1/1000\nSTART=2000\nEND=4000\ntitle=Two\n");
    fx_path(meta, L"md.txt");
    fx_path(vid, L"meta.mp4");
    fx_path(book, L"book.m4a");
    const wchar_t *a[] = { L"-v", L"error", L"-y", L"-i", bars, L"-i", meta, L"-map", L"0", L"-map_metadata", L"1", L"-map_chapters", L"1", L"-c", L"copy", vid, NULL };
    const wchar_t *b[] = { L"-v", L"error", L"-y", L"-i", red, L"-i", meta, L"-map", L"0:a", L"-map_chapters", L"1", L"-c", L"copy", book, NULL };
    CHECK(tool(a) && tool(b));
    VeditList *l = vedit_list_new();
    add(l, vid);
    CHECK(export(l, enc(), out));
    const wchar_t *q[] = { L"-v", L"error", L"-show_entries", L"format_tags=title", L"-of", L"csv=p=0", out };
    vedit_run(ffprobe, q, 7, NULL, text_add, t, NULL, NULL, 0);
    CHECK(strstr(t, "My trip") != NULL);
    vedit_list_free(l);
    l = vedit_list_new();
    add(l, red);
    VeditAsset as;
    CHECK(vedit_probe_asset(ffprobe, book, VEDIT_ASSET_SOUND, &as, NULL, err, (int)sizeof err));
    VeditMusic m;
    memset(&m, 0, sizeof m);
    m.on = 1;
    m.asset = vedit_add_asset(l, &as);
    VeditSource s;
    CHECK(vedit_set_music(l, &m) && export(l, enc(), out) && vedit_probe_source(ffprobe, out, &s, NULL, err, (int)sizeof err) && s.nchapters == 0);
    vedit_list_free(l);
}

#ifdef _WIN32
/* An export into a folder with a long path: Windows starts no program in the temporary folder. */
static void deep_folder(void) {
    wchar_t keep[MAX_PATH * 2], api[VEDIT_PATH + 8], out[VEDIT_PATH];
    wcscpy(keep, outdir);
    while (wcslen(outdir) < 225) {
        wcscat(outdir, L"\\deep folder name");
        _snwprintf(api, VEDIT_PATH, L"\\\\?\\%ls", outdir);
        CHECK(CreateDirectoryW(api, NULL));
    }
    VeditList *l = vedit_list_new();
    add(l, red);
    CHECK(export(l, enc(), out) && wcslen(out) > 225);
    vedit_list_free(l);
    _snwprintf(api, VEDIT_PATH, L"\\\\?\\%ls", out);
    CHECK(DeleteFileW(api));
    while (wcslen(outdir) > wcslen(keep)) {
        _snwprintf(api, VEDIT_PATH, L"\\\\?\\%ls", outdir);
        CHECK(RemoveDirectoryW(api));
        *wcsrchr(outdir, L'\\') = 0;
    }
}
#endif

/* ffprobe: one line for each stream. */
static void streams_of(const wchar_t *path, const wchar_t *what, char *t) {
    t[0] = 0;
    const wchar_t *q[] = { L"-v", L"error", L"-show_entries", what, L"-of", L"csv=p=0", path };
    vedit_run(ffprobe, q, 7, NULL, text_add, t, NULL, NULL, 0);
}

/* The width and height of the white box in the frame at a time, in pixels of a picture of w x h. */
static void box_of(const wchar_t *path, int64_t at, int w, int h, int *bw, int *bh) {
    *bw = *bh = 0;
    uint8_t *px = malloc((size_t)w * h * 4);
    VeditSource s;
    char err[200];
    if (px && vedit_probe_source(ffprobe, path, &s, NULL, err, (int)sizeof err) && vedit_frame_pixels(ffmpeg, &s, s.start_us + at, w, h, px, NULL)) {
        for (int x = 0; x < w; x++) *bw += px[((h / 2) * w + x) * 4] > 128;
        for (int y = 0; y < h; y++) *bh += px[(y * w + w / 2) * 4] > 128;
    }
    free(px);
}

/* The output has this size, square pixels, this number of audio streams, and the box is still a square. */
static bool shape_ok(const wchar_t *out, int w, int h, int sounds) {
    char v[2000];
    int gw = 0, gh = 0, n = 0, bw, bh;
    streams_of(out, L"stream=codec_type,width,height,sample_aspect_ratio", v);
    char *at = strstr(v, "video,");
    if (at) sscanf(at, "video,%d,%d", &gw, &gh);
    for (const char *c = v; (c = strstr(c, "audio")) != NULL; c++) n++;
    box_of(out, 300000, w, h, &bw, &bh);
    bool ok = at && gw == w && gh == h && strstr(at, ",1:1") && n == sounds && bw > 100 && abs(bw - bh) <= 6;
    if (!ok) printf("    %d x %d, box %d x %d, %d sounds: %s\n", gw, gh, bw, bh, n, v);
    return ok;
}

/* The highest sound of audio stream k of a video. */
static int peak_of(const wchar_t *path, int k, double from, double to) {
    wchar_t wav[MAX_PATH * 2], map[16];
    fx_path(wav, L"one.wav");
    _snwprintf(map, 16, L"0:a:%d", k);
    const wchar_t *a[] = { L"-v", L"error", L"-y", L"-i", path, L"-map", map, wav, NULL };
    return tool(a) ? peak(wav, from, to) : -1;
}

/* A video of a camera: 720 x 576 with pixels of 64:45 (1024 x 576 on the screen), a white square, and two audio streams. */
static void camera(void) {
    wchar_t cam[MAX_PATH * 2], turned[MAX_PATH * 2], prj[MAX_PATH * 2], out[VEDIT_PATH];
    char t[2000], err[300];
    fx_path(cam, L"cam.mp4");
    fx_path(turned, L"cam turned.mp4");
    fx_path(prj, L"cam.cqedit");
    const wchar_t *a[] = { L"-v", L"error", L"-y", L"-f", L"lavfi", L"-t", L"6", L"-i",
        L"color=c=black:s=720x576:r=25,drawbox=x=290:y=188:w=140:h=200:c=white:t=fill,setsar=64/45", L"-f", L"lavfi", L"-t", L"6", L"-i", L"sine=f=440:r=48000,volume=4",
        L"-f", L"lavfi", L"-t", L"6", L"-i", L"sine=f=900:r=48000,volume='if(lt(t,2),0,2)':eval=frame", L"-map", L"0", L"-map", L"1", L"-map", L"2", L"-metadata:s:a:0", L"language=eng",
        L"-metadata:s:a:1", L"language=fra", L"-c:v", L"mpeg4", L"-q:v", L"2", L"-g", L"25", L"-c:a", L"aac", cam, NULL };
    const wchar_t *b[] = { L"-v", L"error", L"-y", L"-display_rotation", L"90", L"-i", cam, L"-map", L"0", L"-c", L"copy", turned, NULL };
    CHECK(tool(a) && tool(b));

    /* One clip: a cut, a higher speed and less gain go to both streams. The second one has no sound before 2 s. */
    VeditList *l = vedit_list_new();
    add(l, cam);
    CHECK(l->sources[0].width == 1024 && l->sources[0].coded_w == 720 && l->sources[0].audio_tracks == 3);
    CHECK(vedit_trim_edge(l, 0, VEDIT_EDGE_START, SEC));
    VeditFilters f;
    vedit_filters_reset(&f);
    f.speed = 2;
    f.gain_db = -3;
    CHECK(vedit_set_filters(l, &f) && export(l, enc(), out) && shape_ok(out, 1024, 576, 2) && about(length(out), 2500000, 100000));
    streams_of(out, L"stream_tags=language", t);
    CHECK(strstr(t, "eng") && strstr(t, "fra") && strstr(t, "eng") < strstr(t, "fra"));
    CHECK(peak_of(out, 0, 0.1, 0.4) > 30 && peak_of(out, 1, 0.1, 0.4) < 5 && peak_of(out, 1, 0.7, 2.3) > 15);
    vedit_list_free(l);

    /* A part in the middle goes: both streams get the cut. */
    l = vedit_list_new();
    add(l, cam);
    CHECK(vedit_split(l, SEC) && vedit_split(l, 3 * SEC));
    vedit_mark(l, 1, 1, true);
    CHECK(vedit_delete_marked(l) && l->nclips == 2 && export(l, enc(), out) && shape_ok(out, 1024, 576, 2) && about(length(out), 4 * SEC, 100000));
    CHECK(peak_of(out, 1, 0.1, 0.9) < 5 && peak_of(out, 1, 1.2, 3.8) > 15);
    /* The same cut without an encode: nothing changes in the streams. */
    VeditOptions copy = { 0 };
    VeditScan *scan = vedit_probe_keys_start(ffprobe, &l->sources[0], NULL, NULL);
    while (vedit_probe_keys_state(scan) == VEDIT_SCAN_RUNNING) Sleep(10);
    vedit_probe_keys_stop(scan);
    CHECK(export(l, copy, out));
    streams_of(out, L"stream=codec_type,width,sample_aspect_ratio", t);
    CHECK(strstr(t, "video,720,64:45") && strstr(t, "audio") && strstr(strstr(t, "audio") + 1, "audio"));
    /* A transition needs a mix: one sound, and the same shape. */
    CHECK(vedit_set_transition(l, 1, VEDIT_TRANS_FADE, 500000) && export(l, enc(), out) && shape_ok(out, 1024, 576, 1));
    vedit_list_free(l);

    /* A clip in reverse, and a join with a different video. */
    l = vedit_list_new();
    add(l, cam);
    vedit_filters_reset(&f);
    f.reverse = 1;
    CHECK(vedit_trim_edge(l, 0, VEDIT_EDGE_END, 2 * SEC) && vedit_set_filters(l, &f) && export(l, enc(), out) && shape_ok(out, 1024, 576, 1));
    f.reverse = 0;
    CHECK(vedit_set_filters(l, &f));
    add(l, red);
    CHECK(export(l, enc(), out) && shape_ok(out, 1024, 576, 1));
    vedit_list_free(l);

    /* A video that the camera turned. */
    l = vedit_list_new();
    add(l, turned);
    CHECK(export(l, enc(), out) && shape_ok(out, 576, 1024, 2));
    vedit_list_free(l);

    /* A crop counts square pixels. A project from before counts the stored pixels: 406 of 720 is 576 of 1024. */
    l = vedit_list_new();
    add(l, cam);
    f.crop_w = f.crop_h = 576;
    f.crop_x = 224;
    CHECK(vedit_set_filters(l, &f) && export(l, enc(), out) && shape_ok(out, 576, 576, 2));
    VeditProject x = { 0 }, y;
    CHECK(vedit_project_save(l, &x, prj, err, (int)sizeof err));
    vedit_list_free(l);
    l = vedit_project_open(prj, ffprobe, NULL, &y, NULL, err, (int)sizeof err);
    CHECK(l && l->clips[0].fx.crop_w == 576 && l->clips[0].fx.crop_x == 224);
    vedit_list_free(l);
    fx_file(L"old.cqedit", "conqueror-video-edit 1\nvideo path=x rel=cam.mp4\nclip video=0 in=0 out=4000000 crop_w=406 crop_h=576 crop_x=158 crop_y=0\n");
    fx_path(prj, L"old.cqedit");
    l = vedit_project_open(prj, ffprobe, NULL, &y, NULL, err, (int)sizeof err);
    CHECK(l && l->nclips == 1 && abs(l->clips[0].fx.crop_w - 576) <= 2 && l->clips[0].fx.crop_h == 576 && abs(l->clips[0].fx.crop_x - 224) <= 2);
    if (!l) printf("    %s\n", err);
    vedit_list_free(l);
}

TEST(p_odd) {   /* files with a changing frame rate: a recording of a screen has long times without a new frame */
    wchar_t vfr[MAX_PATH * 2], fast[MAX_PATH * 2], file[MAX_PATH * 2], out[VEDIT_PATH];
    char err[300];
    camera();
    fx_path(vfr, L"vfr.mkv"); fx_path(fast, L"fast.mkv"); fx_path(file, L"short.cqedit");
    const wchar_t *a[] = { L"-v", L"error", L"-y", L"-f", L"lavfi", L"-i", L"testsrc2=s=160x120:r=25:d=13", L"-vf", L"select='lt(t,1)+gte(t,3)'",
                           L"-fps_mode", L"passthrough", L"-c:v", L"mpeg4", L"-g", L"1", vfr, NULL };
    CHECK(tool(a));
    VeditList *l = vedit_list_new();
    l->on_keys = false;
    add(l, vfr);
    l->clips[0].in_us = 2 * SEC; l->clips[0].out_us = 125 * SEC / 10;   /* its last piece is 2.0 to 2.5 s, and has no frame */
    VeditFilters f = reset();
    f.reverse = 1;
    CHECK(vedit_apply_filters(l, &f, VEDIT_FX_REVERSE, true) && export(l, enc(), out));
    printf("    %d frames in reverse\n", frames(out));
    CHECK(abs(frames(out) - 262) <= 2);
    vedit_list_free(l);
    /* a frame rate of 1000, as the recorder of a browser writes it, with a picture each 40 ms */
    const wchar_t *b[] = { L"-v", L"error", L"-y", L"-f", L"lavfi", L"-i", L"testsrc2=s=160x120:r=25:d=3", L"-c:v", L"mpeg4", fast, NULL };
    CHECK(tool(b));
    l = vedit_list_new();
    add(l, fast);
    l->sources[0].fps_num = 1000; l->sources[0].fps_den = 1;
    VeditOptions o = { .what = VEDIT_OUT_FRAME, .at_us = 1990000 };
    CHECK(export(l, o, out));
    /* a project whose video is shorter now tells it */
    l->sources[0].fps_num = 25;
    l->clips[0].out_us = 9 * SEC;
    VeditProject x = { 0 }, y;
    CHECK(vedit_project_save(l, &x, file, err, (int)sizeof err));
    VeditList *r = vedit_project_open(file, ffprobe, NULL, &y, NULL, err, (int)sizeof err);
    CHECK(r && y.lost == 1 && r->nclips == 1 && r->clips[0].out_us <= 3100000);
    vedit_list_free(r);
    vedit_list_free(l);
}

TEST(p_project) {
    wchar_t file[MAX_PATH * 2], out[VEDIT_PATH], out2[VEDIT_PATH];
    char err[300];
    VeditList *l = vedit_list_new();
    add(l, red); add(l, blue);
    VeditOver t = title(SEC, 2 * SEC, "Saved");
    CHECK(vedit_add_over(l, &t) == 0 && vedit_set_transition(l, 1, VEDIT_TRANS_FADE, SEC));
    fx_path(file, L"my edit.cqedit");
    VeditProject x = { .playhead_us = 5 }, y;
    CHECK(vedit_project_save(l, &x, file, err, (int)sizeof err));
    VeditList *r = vedit_project_open(file, ffprobe, NULL, &y, NULL, err, (int)sizeof err);
    CHECK(r != NULL && y.playhead_us == 5);
    if (r) {
        r->on_keys = false;
        CHECK(vedit_length(r) == vedit_length(l) && r->sources[1].width == 640 && r->sources[0].keys != NULL);
        CHECK(export(l, enc(), out) && export(r, enc(), out2) && frames(out) == frames(out2));
    }
    vedit_list_free(r);
    /* A video that no clip uses can be away. */
    wchar_t file2[MAX_PATH * 2];
    fx_path(file2, L"one.cqedit");
    VeditList *u = vedit_list_new();
    add(u, blue); add(u, red);
    vedit_mark(u, 0, 0, true);
    CHECK(vedit_delete_marked(u) && vedit_project_save(u, &x, file2, err, (int)sizeof err));
    vedit_list_free(u);
    CHECK(DeleteFileW(blue));
    r = vedit_project_open(file2, ffprobe, NULL, &y, NULL, err, (int)sizeof err);
    CHECK(r && r->nsources == 1 && r->nclips == 1 && r->clips[0].source == 0 && r->sources[0].width == 320);
    vedit_list_free(r);
    r = vedit_project_open(file, ffprobe, NULL, &y, NULL, err, (int)sizeof err);
    CHECK(!r && strstr(err, "it's blue.mp4"));
    vedit_list_free(l);
    /* loudness */
    l = vedit_list_new();
    add(l, red);
    double before = 0, after = 0;
    CHECK(vedit_measure_loudness(ffmpeg, &l->sources[0], 0, 4 * SEC, &before, NULL));
    VeditFilters f = reset();
    f.loud_db = vedit_loud_gain(before);
    CHECK(vedit_apply_filters(l, &f, VEDIT_FX_LOUD, true) && export(l, enc(), out));
    VeditSource s;
    CHECK(vedit_probe_source(ffprobe, out, &s, NULL, err, (int)sizeof err) && vedit_measure_loudness(ffmpeg, &s, 0, 4 * SEC, &after, NULL));
    printf("    loudness %.1f, gain %.1f, then %.1f\n", before, f.loud_db, after);
    CHECK(fabs(after - VEDIT_LOUD_TARGET) < 1.0);
    vedit_list_free(l);
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    static const struct { const char *name; void (*run)(void); } parts[] = {
        { "filters", p_filters }, { "join", p_join }, { "overs", p_overs }, { "music", p_music }, { "odd", p_odd }, { "outputs", p_outputs },
        { "reverse", p_reverse }, { "keep", p_keep }, { "project", p_project } };
    if (!vedit_tools(ffmpeg, ffprobe, VEDIT_PATH)) { printf("skipped: no ffmpeg\n"); return 77; }
    CHECK(vedit_caps(ffmpeg, &caps) && caps.no_filter == 0 && !caps.no_mp3);
    if (!caps.libopenh264 && !caps.libx264) { printf("skipped: no H.264 encoder\n"); return 77; }
    wchar_t name[60];
    _snwprintf(name, 60, L"vedit_make_%hs", argc > 1 ? argv[1] : "all");
    fx_begin(name);
    fx_dir(L"out");
    fx_dir(L"journal");
    fx_path(outdir, L"out");
    fx_path(journal, L"journal");
    sources();
    for (int i = 0; i < (int)(sizeof parts / sizeof parts[0]); i++)
        if (argc < 2 || !strcmp(argv[1], parts[i].name)) { printf("%s\n", parts[i].name); parts[i].run(); }
    fx_end();
    return TEST_EXIT();
}
