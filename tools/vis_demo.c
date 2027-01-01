/* vis_demo.c: the visualiser of Conqueror Player for one file, in a Bare window, with no mpv
 * (docs/plans/m4-audio-visualiser.md, step 2).
 *
 *     vis_demo <file> [key=value ...]
 *
 * The keys are the keys of player-visualiser.conf (style=ascii, ascii-layout=ring, ...), and also:
 *     at=<seconds>       the time of the file at the first frame (default 0)
 *     size=<w>x<h>       the window (default 960x540)
 *     demo-idle=yes      the idle animation (as on pause)
 *     cover=<rrggbb>,<rrggbb>   the two cover colours (for the colour "Cover art")
 *     title=<text>, artist=<text>   the names for the style Phonk
 *     script=<file.cqvis>       a visualiser of the user (vis_script.h); set:<id>=<value> changes one of its settings
 *     cover-image=<file>        a picture for the disc of the style Particles (PNG, JPEG, ...)
 *
 * The clock is Bare's: the time of the file is at + bare_time(). Each frame waits (vis_feed_wait) until the samples
 * of that time are in the ring, so that BARE_CAPTURE, BARE_FIXED_DT and BARE_RECORD give the same picture on each
 * run. A tool for the checks: not built by default, not installed. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bare.h"
#include "vis_custom.h"
#include "vis_draw.h"
#include "vis_face.h"
#include "vis_dsp.h"
#include "vis_feed.h"
#include "vis_opts.h"
#include "../src/plat/plat.h"

static bool hex_colour(const char *s, uint8_t out[3]) {
    unsigned v;
    if (strlen(s) < 6 || sscanf(s, "%6x", &v) != 1) return false;
    out[0] = (uint8_t)(v >> 16), out[1] = (uint8_t)(v >> 8), out[2] = (uint8_t)v;
    return true;
}

int main(int argc, char **argv) {
    int wargc = 0;
    PlatChar **wargv = plat_args(&wargc);
    if (argc < 2 || !wargv || wargc < 2) {
        fprintf(stderr, "usage: vis_demo <file> [key=value ...]\n");
        return 2;
    }
    VisOpts opt;
    vis_opts_defaults(&opt);
    double at = 0;
    int width = 960, height = 540;
    bool idle = false;
    VisCoverColours cover = { 0 };
    const char *cover_file = NULL, *face_file = NULL, *script_file = NULL, *title = "Night Drive", *artist = "Dark Phonk";
    char values[VIS_SCRIPT_VALUES] = "";
    for (int i = 2; i < argc; i++) {
        char key[64];
        const char *eq = strchr(argv[i], '=');
        if (!eq || eq - argv[i] >= (int)sizeof key) { fprintf(stderr, "vis_demo: not key=value: %s\n", argv[i]); continue; }
        snprintf(key, sizeof key, "%.*s", (int)(eq - argv[i]), argv[i]);
        const char *value = eq + 1;
        if (!strcmp(key, "at")) at = atof(value);
        else if (!strcmp(key, "size")) sscanf(value, "%dx%d", &width, &height);
        else if (!strcmp(key, "demo-idle")) idle = !strcmp(value, "yes");
        else if (!strcmp(key, "cover")) {
            const char *comma = strchr(value, ',');
            cover.found = hex_colour(value, cover.primary) && comma && hex_colour(comma + 1, cover.secondary);
        } else if (!strcmp(key, "cover-image")) cover_file = value;
        else if (!strcmp(key, "face")) face_file = value;
        else if (!strcmp(key, "script")) script_file = value, opt.style = VIS_STYLE_CUSTOM;
        else if (!strncmp(key, "set:", 4)) snprintf(values + strlen(values), sizeof values - strlen(values), "%s\n", argv[i] + 4);
        else if (!strcmp(key, "title")) title = value;
        else if (!strcmp(key, "artist")) artist = value;
        else if (!vis_opts_set(&opt, key, value)) fprintf(stderr, "vis_demo: unknown option: %s\n", argv[i]);
    }

    if (!bare_window_with(.width = width, .height = height, .title = "vis_demo")) return 1;
    bare_background(BARE_RGBA(0, 0, 0, 255));
    BareImage cover_image = cover_file ? bare_image_load(cover_file) : 0;
    VisFeed *feed = vis_feed_new(VIS_RATE);
    VisSource src;
    if (!feed || !vis_ffmpeg_source(wargv[1], -1, VIS_RATE, &src)) {
        fprintf(stderr, "vis_demo: no ffmpeg, or no memory\n");
        bare_quit();
        return 1;
    }
    plat_args_free(wargv);
    vis_feed_set_time(feed, at);
    vis_feed_open(feed, src);

    VisScript *script = NULL;
    if (script_file) {
        static char text[VIS_SCRIPT_MAX + 1], why[512];
        FILE *in = fopen(script_file, "rb");
        size_t n = in ? fread(text, 1, sizeof text, in) : 0;
        if (in) fclose(in);
        script = vis_script_new(text, n, script_file, why, sizeof why);
        if (!script) { fprintf(stderr, "vis_demo: %s\n", why); bare_quit(); return 1; }
        vis_script_set_values(script, values);
    }
    static VisAnalyser an;
    static VisAudio audio;
    static float samples[VIS_FFT_N], wide[VIS_WIDE_N];
    vis_analyser_reset(&an);
    while (bare_frame()) {
        double t = at + bare_time();
        float dt = bare_dt();
        BareVec2 size = bare_window_size();
        vis_feed_set_time(feed, t);
        vis_feed_wait(feed, t, 5000);
        int real = vis_feed_window(feed, t, samples, VIS_FFT_N);
        vis_analyse(&an, real > 0 ? samples : NULL, VIS_RATE, script ? vis_script_bands(script) : vis_draw_bands(&opt, size), dt, &opt, !idle, &audio);
        bare_stack(.width = BARE_GROW, .height = BARE_GROW, .a11y = { .role = BARE_ROLE_IMAGE, .label = "Visualizer" }) {
            VisFrame f = { .audio = &audio, .opt = &opt, .size = size, .scale = bare_pixel_scale(), .time = t, .dt = dt,
                           .idle = idle, .cover = &cover, .cover_image = cover_image, .animations = true };
            f.wide = !idle && vis_feed_window(feed, t, wide, VIS_WIDE_N) > 0 ? wide : NULL;
            if (face_file) f.face = vis_face_load(face_file, size.y * f.scale * vis_phonk_zoom(&opt), &f.face_wait);
            f.title = title, f.artist = artist, f.position = t;
            f.samples = real > 0 ? samples : NULL, f.script = script, f.duration = 200;
            if (opt.style == VIS_STYLE_CUSTOM) {
                if (!vis_custom_draw(&f)) { fprintf(stderr, "vis_demo: %s\n", script ? vis_script_error(script) : "no script"); break; }
            } else if (opt.style == VIS_STYLE_PARTICLES) vis_particles_draw(&f);
            else if (opt.style == VIS_STYLE_PHONK) vis_phonk_draw(&f);
            else vis_ascii_draw(&f);
        }
        bare_continuous(true);
    }
    vis_feed_free(feed);
    if (cover_image) bare_image_free(cover_image);
    vis_script_free(script);
    vis_draw_free();
    bare_quit();
    return 0;
}
