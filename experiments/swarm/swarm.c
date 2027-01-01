/* swarm.c: the window, the song and the keys of Swarm (README.md).
 *
 *     Swarm [song] [key=value ...]
 *
 * For the checks (on Bare's clock, without sound): silent=yes, at=<seconds>, form=<1 to 9>, skin=<1 to 7>, count=<1 to 4>, size=<w>x<h>, stats=yes.
 * volume=<0 to 100> is the volume at the start. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <SDL3/SDL.h>

#include "bare.h"
#include "song.h"
#include "swarm.h"
#include "../../src/plat/plat.h"
#include "../../src/play/vis_dsp.h"
#include "../../src/play/vis_feed.h"
#include "../../src/runout.h"

enum { NAME = 400, MAX_BYTES = 900 * 1024 * 1024 };   /* about 85 minutes */

typedef struct Song {
    int16_t *pcm;                 /* stereo at VIS_RATE */
    float *mono;
    int n;
    SongMap map;
    char title[NAME], error[200];
    void *cover;
    int cover_size;
} Song;

static struct {
    Song *song;
    PlatThread *loader;
    PlatAtomic loading;
    Song *loaded;
    PlatChar *next;
    SDL_AudioStream *stream;
    SDL_Mutex *lock;
    int cursor;                   /* the next sample for the sound card */
    bool paused, silent;
    float volume;
    BareImage cover;
    float cover_colours[4][3];
    bool have_colours;
    float (*words)[4];
    int nwords;
    bool send_words;
    char message[200];
    float message_for;            /* seconds */
} A;

/* ---- the song ------------------------------------------------------------------------------------------------- */

static void song_free(Song *s) {
    if (!s) return;
    free(s->pcm);
    free(s->mono);
    free(s->cover);
    free(s);
}

/* The name of the file without the folder, the extension and the ID of a video. */
static void title_of(const PlatChar *path, char *out, int cap) {
    const PlatChar *base = path;
    for (const PlatChar *p = path; *p; p++) if (plat_is_sep(*p)) base = p + 1;
    char all[1024];
    if (plat_utf16_to_utf8(base, -1, all, sizeof all) <= 0) all[0] = 0;
    char *dot = strrchr(all, '.'), *id = strrchr(all, '[');
    if (dot) *dot = 0;
    if (id && id > all && strlen(id) == 13) *id = 0;
    char *note = strchr(all, '(');              /* (Official video), (Lyrics) */
    if (note && note > all + 2) *note = 0;
    for (size_t n = strlen(all); n && all[n - 1] == ' '; n--) all[n - 1] = 0;
    snprintf(out, (size_t)cap, "%s", all);
}

static unsigned load_song(void *arg) {
    PlatChar *path = arg;
    Song *s = calloc(1, sizeof *s);
    static wchar_t exe[4096];
    if (s && !vis_find_ffmpeg(exe, 4096)) snprintf(s->error, sizeof s->error, "ffmpeg isn't here. Put ffmpeg.exe next to Swarm.");
    else if (s) {
        title_of(path, s->title, sizeof s->title);
        RunOut out = { 0 }, pic = { 0 };
        const wchar_t *args[] = { exe, L"-v", L"error", L"-nostdin", L"-i", path, L"-map", L"0:a:0", L"-ac", L"2", L"-ar", L"44100", L"-f", L"s16le", L"-" };
        if (run_output(args, (int)(sizeof args / sizeof args[0]), MAX_BYTES, 120000, NULL, NULL, &out) != RUN_ENDED || out.size < 4 * VIS_RATE) {
            snprintf(s->error, sizeof s->error, "This file has no sound that Swarm can read.");
            free(out.text);
        } else {
            s->pcm = (int16_t *)out.text;
            s->n = (int)(out.size / 4);
            s->mono = malloc(sizeof(float) * (size_t)s->n);
            if (!s->mono) snprintf(s->error, sizeof s->error, "There isn't enough memory for this song.");
            else {
                for (int i = 0; i < s->n; i++) s->mono[i] = ((float)s->pcm[i * 2] + (float)s->pcm[i * 2 + 1]) / 65536.0f;
                if (!song_map(s->mono, s->n, VIS_RATE, &s->map)) snprintf(s->error, sizeof s->error, "There isn't enough memory for this song.");
            }
            const wchar_t *cover[] = { exe, L"-v", L"error", L"-nostdin", L"-i", path, L"-map", L"0:v:0", L"-frames:v", L"1", L"-vf",
                                       L"crop='min(iw,ih)':'min(iw,ih)',scale=1024:1024", L"-f", L"image2pipe", L"-c:v", L"png", L"-" };
            if (run_output(cover, (int)(sizeof cover / sizeof cover[0]), 64 * 1024 * 1024, 20000, NULL, NULL, &pic) == RUN_ENDED && !pic.code && pic.size > 64)
                s->cover = pic.text, s->cover_size = (int)pic.size;
            else free(pic.text);
        }
    }
    free(path);
    A.loaded = s;
    plat_atomic_set(&A.loading, 2);
    bare_wake();
    return 0;
}

static void open_song(const PlatChar *path) {
    size_t n = wcslen(path) + 1;
    PlatChar *copy = malloc(n * sizeof *copy);
    if (!copy) return;
    memcpy(copy, path, n * sizeof *copy);
    if (plat_atomic_get(&A.loading)) { free(A.next); A.next = copy; return; }   /* after the one that loads now */
    plat_atomic_set(&A.loading, 1);
    A.loader = plat_thread_start(load_song, copy);
    if (!A.loader) { free(copy); plat_atomic_set(&A.loading, 0); }
}

/* Four colours of the cover from dark to light: the strongest colour of each step of light, made into light. */
static void colours_of(const uint8_t *px, int w, int h) {
    float sum[4][4] = { { 0 } };
    for (int i = 0; i < w * h; i += 7) {
        float r = px[i * 4] / 255.0f, g = px[i * 4 + 1] / 255.0f, b = px[i * 4 + 2] / 255.0f, top = fmaxf(r, fmaxf(g, b)), low = fminf(r, fminf(g, b));
        int k = top < 0.25f ? 0 : top < 0.5f ? 1 : top < 0.78f ? 2 : 3;
        float weight = 0.01f + (top - low) * (top - low);
        sum[k][0] += r * weight, sum[k][1] += g * weight, sum[k][2] += b * weight, sum[k][3] += weight;
    }
    float last[3] = { 0.8f, 0.8f, 0.9f };
    for (int k = 3; k >= 0; k--) {
        float c[3];
        for (int i = 0; i < 3; i++) c[i] = sum[k][3] > 0.5f ? sum[k][i] / sum[k][3] : last[i];
        memcpy(last, c, sizeof c);
        float top = fmaxf(c[0], fmaxf(c[1], fmaxf(c[2], 0.02f)));
        for (int i = 0; i < 3; i++) A.cover_colours[k][i] = powf(c[i] / top, 2.2f) * (0.75f + 0.08f * (float)k);
    }
    A.have_colours = true;
}

/* The name as points in space: one or more lines of letters. */
static void make_words(const char *title) {
    char line[4][120] = { "" };
    int lines = 0;
    const char *p = title;
    size_t want = strlen(title) > 54 ? strlen(title) / 3 + 4 : strlen(title) > 15 ? strlen(title) / 2 + 2 : 60;
    while (*p && lines < 4) {
        const char *end = strchr(p, ' ');
        size_t n = end ? (size_t)(end - p) : strlen(p), have = strlen(line[lines]);
        if (n == 1 && *p == '-' && have && lines < 3) { lines++, p += 2; continue; }   /* artist - name */
        if (have && have + n + 1 > want && lines < 3) { lines++; continue; }
        if (have + n + 2 < sizeof line[0]) snprintf(line[lines] + have, sizeof line[0] - have, "%s%.*s", have ? " " : "", (int)n, p);
        p += n;
        while (*p == ' ') p++;
    }
    lines++;
    if (!A.words) A.words = malloc(sizeof *A.words * SWARM_WORDS);
    A.nwords = 0;
    A.send_words = true;
    if (!A.words) return;
    unsigned char *mask[4] = { 0 };
    int w[4] = { 0 }, h[4] = { 0 }, x[4] = { 0 }, y[4] = { 0 }, widest = 1;
    long total = 0;
    for (int i = 0; i < lines; i++) {
        mask[i] = bare_text_pixels(line[i], 0, 150, &w[i], &h[i], &x[i], &y[i], NULL);
        if (!mask[i]) continue;
        if (w[i] > widest) widest = w[i];
        for (int k = 0; k < w[i] * h[i]; k++) total += mask[i][k] > 127;
    }
    float unit = fminf(5.3f / (float)widest, 2.6f / (float)(lines * 170));
    long step = total / SWARM_WORDS + 1, at = 0;
    for (int i = 0; i < lines; i++) {
        if (!mask[i]) continue;
        for (int yy = 0; yy < h[i]; yy++)
            for (int xx = 0; xx < w[i]; xx++)
                if (mask[i][yy * w[i] + xx] > 127 && at++ % step == 0 && A.nwords < SWARM_WORDS) {
                    float *o = A.words[A.nwords++];
                    o[0] = ((float)xx - (float)w[i] * 0.5f) * unit;
                    o[1] = ((float)(lines - 1) * 0.5f - (float)i) * 170 * unit - ((float)(y[i] + yy) + 54) * unit;
                    o[2] = unit * sqrtf((float)step), o[3] = 0;
                }
        bare_free(mask[i]);
    }
}

static void SDLCALL give_sound(void *user, SDL_AudioStream *stream, int more, int total) {
    (void)user, (void)total;
    int16_t buf[2048];
    SDL_LockMutex(A.lock);
    const Song *s = A.song;
    while (more > 0) {
        int want = more / 4 + 1, n = want < 1024 ? want : 1024;
        if (!s || A.paused || A.cursor >= s->n) memset(buf, 0, (size_t)n * 4);
        else {
            if (n > s->n - A.cursor) n = s->n - A.cursor;
            memcpy(buf, s->pcm + A.cursor * 2, (size_t)n * 4);
            A.cursor += n;
        }
        SDL_PutAudioStreamData(stream, buf, n * 4);
        more -= n * 4;
    }
    SDL_UnlockMutex(A.lock);
}

static void take_song(void) {
    if (plat_atomic_get(&A.loading) != 2) return;
    plat_thread_join(A.loader, 5000);
    plat_thread_free(A.loader);
    Song *s = A.loaded, *old = A.song;
    A.loader = NULL, A.loaded = NULL;
    plat_atomic_set(&A.loading, 0);
    if (!s) return;
    if (!s->mono || s->error[0]) {        /* keep the song that plays */
        snprintf(A.message, sizeof A.message, "%s", s->error[0] ? s->error : "There isn't enough memory for this song.");
        A.message_for = 6;
        song_free(s);
    } else {
        SDL_LockMutex(A.lock);
        A.song = s, A.cursor = 0, A.paused = false;
        SDL_UnlockMutex(A.lock);
        song_free(old);
        if (A.cover) bare_image_free(A.cover);
        A.cover = 0, A.have_colours = false;
        int w = 0, h = 0;
        unsigned char *px = s->cover ? bare_image_decode(s->cover, s->cover_size, &w, &h) : NULL;
        if (px) {
            A.cover = bare_image_from_pixels(w, h, px);
            colours_of(px, w, h);
            bare_free(px);
        }
        make_words(s->title);
        bare_title(s->title);
        if (!A.silent && !A.stream) {
            SDL_AudioSpec spec = { SDL_AUDIO_S16, 2, VIS_RATE };
            if (SDL_InitSubSystem(SDL_INIT_AUDIO)) A.stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, give_sound, NULL);
            if (A.stream) SDL_SetAudioStreamGain(A.stream, A.volume), SDL_ResumeAudioStreamDevice(A.stream);
        }
    }
    if (A.next) {
        PlatChar *n = A.next;
        A.next = NULL;
        open_song(n);
        free(n);
    }
}

/* ---- what the swarm does in this moment ------------------------------------------------------------------------- */

typedef struct Plan { int form, skin; } Plan;

/* A part of the song always gets the same form and the same colours. */
static Plan plan_at(const Song *s, double t) {
    static const int POOL[] = { FORM_STAR, FORM_BEING, FORM_GALAXY, FORM_KNOT, FORM_FLOWER, FORM_OCEAN, FORM_HELIX, FORM_COVER };
    static const int SKINS[] = { 0, 1, 2, 3, 4, 5 };
    unsigned h = 2166136261u;
    for (const char *c = s->title; *c; c++) h = (h ^ (unsigned char)*c) * 16777619u;
    const SongDrop *first = song_next_drop(&s->map, 0);
    if (t < 6.5 && !(first && first->at < 6.5 && t >= first->at)) return (Plan){ FORM_NAME, (int)(h % 6) };
    int p = song_part_at(&s->map, t), kind = s->map.part[p].kind, n = A.cover ? 8 : 7;
    double start = s->map.part[p].start, end = p + 1 < s->map.nparts ? s->map.part[p + 1].start : s->map.duration;
    int pieces = (int)((end - start) / 26) + 1, piece = (int)((t - start) / ((end - start) / pieces));   /* a long part has more than one form */
    return (Plan){ POOL[((unsigned)kind + h % 97 + (unsigned)piece * 3) % (unsigned)n], SKINS[((unsigned)kind + h / 7) % 6] };
}

static float ease(float x) { x = x < 0 ? 0 : x > 1 ? 1 : x; return x * x * (3 - 2 * x); }

static const char *const FORM_NAMES[SWARM_FORMS] = { "Star", "Galaxy", "Ocean", "Knot", "Helix", "Flower", "Being", "Cover", "Name" };
static const char *const SKIN_NAMES[SWARM_SKINS] = { "Ember", "Deep sea", "Orchid", "Aurora", "Blood and ice", "Bone", "Cover" };
static const int SIDES[4][2] = { { 512, 512 }, { 1024, 1024 }, { 2048, 1024 }, { 2048, 2048 } };
static const char *const COUNTS[4] = { "260,000 particles", "1 million particles", "2 million particles", "4 million particles" };

static void label(const char *words, float size, float alpha) {
    bare_text(words, .size = size, .color = BARE_RGBA(255, 255, 255, (int)(alpha * 255)), .align = BARE_CENTER);
}

int main(int argc, char **argv) {
    (void)argv;
    int wargc = 0, width = 1280, height = 720, count = 1, form = -1, skin = -1;
    PlatChar **wargv = plat_args(&wargc);
    double at = 0;
    bool stats = false;
    const PlatChar *file = NULL;
    A.volume = 0.8f;
    for (int i = 1; i < argc && wargv && i < wargc; i++) {
        char key[64] = "", arg[256];
        if (plat_utf16_to_utf8(wargv[i], -1, arg, sizeof arg) <= 0) { file = wargv[i]; continue; }
        int value = 0;
        if (sscanf(arg, "%15[a-z]=%n", key, &value) != 1 || !value || strlen(key) < 2) { file = wargv[i]; continue; }
        if (!strcmp(key, "at")) at = atof(arg + value);
        else if (!strcmp(key, "silent")) A.silent = true;
        else if (!strcmp(key, "stats")) stats = true;
        else if (!strcmp(key, "volume")) A.volume = (float)atoi(arg + value) / 100, A.volume = A.volume < 0 ? 0 : A.volume > 1 ? 1 : A.volume;
        else if (!strcmp(key, "form")) form = atoi(arg + value) - 1;
        else if (!strcmp(key, "skin")) skin = atoi(arg + value) - 1;
        else if (!strcmp(key, "count")) count = atoi(arg + value) - 1;
        else if (!strcmp(key, "size")) sscanf(arg + value, "%dx%d", &width, &height);
        else file = wargv[i];
    }
    if (form >= SWARM_FORMS) form = -1;
    if (skin >= SWARM_SKINS) skin = -1;
    if (count < 0 || count > 3) count = 1;
    if (!bare_window_with(.width = width, .height = height, .title = "Swarm")) return 1;
    bare_background(BARE_RGB(0, 0, 0));
    A.lock = SDL_CreateMutex();
    if (file) open_song(file);
    if (A.silent && file)                              /* the checks start with the whole song */
        while (plat_atomic_get(&A.loading) == 1) plat_sleep(5);

    static VisAnalyser an;
    static VisAudio audio;
    static float samples[VIS_FFT_N];
    vis_analyser_reset(&an);
    VisOpts opt;
    vis_opts_defaults(&opt);
    VisClock clock = { 0 };
    double moved = 0, began = -1, last_t = 0, still = 0, slow = 0, slowest = 0;
    float yaw = 0, pitch = 0, far = 1, loud = 0.5f, pull = 0, hint = 12;
    int nslow = 0, plan_form = FORM_STAR, plan_skin = 1;
    bool help = false, full = false, was_pressed = false;
    BareVec2 mouse_was = { 0, 0 };
    Song *playing = NULL;
    while (bare_frame()) {
        float dt = bare_dt();
        if (dt < 0) dt = 0;
        take_song();
        const char *dropped = bare_file_dropped();
        if (dropped) {
            static PlatChar wide[4096];
            if (plat_utf8_to_utf16(dropped, -1, wide, 4096) > 0) open_song(wide);
        }
        Song *s = A.song;
        bool again = false;
        if (s != playing) {
            playing = s, began = bare_time(), last_t = at, again = true;
            vis_analyser_reset(&an);
            SDL_LockMutex(A.lock);
            A.cursor = (int)(at * VIS_RATE);
            SDL_UnlockMutex(A.lock);
            vis_clock_jump(&clock, at);
            plan_form = FORM_NAME;
        }

        /* The keys. */
        double jump = 0;
        if (bare_key_pressed(BARE_KEY_SPACE)) A.paused = !A.paused;
        if (bare_key_pressed(BARE_KEY_LEFT)) jump = -5;
        if (bare_key_pressed(BARE_KEY_RIGHT)) jump = 5;
        if (bare_key_pressed(BARE_KEY_H)) help = !help;
        if (bare_key_pressed(BARE_KEY_A)) form = -1, skin = -1, yaw = pitch = 0, far = 1;
        if (bare_key_pressed(BARE_KEY_C)) skin = (skin < 0 ? plan_skin : skin) + 1, skin = skin >= SWARM_SKINS - !A.have_colours ? 0 : skin;
        if (bare_key_pressed(BARE_KEY_P)) count = (count + 1) % 4;
        for (int i = 0; i < SWARM_FORMS; i++) if (bare_key_pressed((BareKey)(BARE_KEY_1 + i))) form = i;
        if (bare_key_pressed(BARE_KEY_UP) || bare_key_pressed(BARE_KEY_DOWN)) {
            A.volume += bare_key_down(BARE_KEY_UP) ? 0.05f : -0.05f;
            A.volume = A.volume < 0 ? 0 : A.volume > 1 ? 1 : A.volume;
            if (A.stream) SDL_SetAudioStreamGain(A.stream, A.volume);
        }
        if (bare_key_pressed(BARE_KEY_F) || bare_key_pressed(BARE_KEY_F11) || (full && bare_key_pressed(BARE_KEY_ESCAPE))) {
            int n = 0;
            SDL_Window **all = SDL_GetWindows(&n);
            full = !full;
            if (n > 0) SDL_SetWindowFullscreen(all[0], full);
            SDL_free(all);
        }

        /* The time in the song. */
        double t = 0;
        float speed_dt = dt;
        if (s && A.silent) {
            static double off;
            off += jump;
            t = at + bare_time() - began + off;
        } else if (s) {
            SDL_LockMutex(A.lock);
            if (jump != 0) {
                double to = (double)A.cursor / VIS_RATE + jump;
                A.cursor = (int)((to < 0 ? 0 : to > s->map.duration - 1 ? s->map.duration - 1 : to) * VIS_RATE);
            }
            double read = (double)A.cursor / VIS_RATE - 0.030;       /* what the sound card still has */
            SDL_UnlockMutex(A.lock);
            if (jump != 0) vis_clock_jump(&clock, read);
            t = A.stream ? vis_clock_step(&clock, read, A.paused, 1, dt) : bare_time() - began;
            if (t < 0) t = 0;
        }
        if (s && fabs(t - last_t) > 0.5) vis_analyser_reset(&an);
        last_t = t;
        still = A.paused ? still + dt : 0;
        if (A.paused) speed_dt = dt * 0.22f;                       /* the swarm floats on, slowly */
        moved += speed_dt;

        /* The sound now. */
        bool on = s && !A.paused && t < s->map.duration;
        if (on) {
            int first = (int)(t * VIS_RATE) - VIS_FFT_N / 2;
            for (int i = 0; i < VIS_FFT_N; i++) samples[i] = first + i >= 0 && first + i < s->n ? s->mono[first + i] : 0;
        }
        vis_analyse(&an, on ? samples : NULL, VIS_RATE, 64, dt, &opt, on, &audio);
        float treble = 0;
        for (int i = 42; i < 64; i++) treble += audio.level[i] / 22;
        float power = s ? s->map.part[song_part_at(&s->map, t)].power : 0.3f;
        loud += ((on ? 0.25f + 0.75f * power : 0.1f) - loud) * (1 - expf(-dt * 1.5f));

        /* The plan of the song. */
        float hole = 0, since = 100, force = 0;
        if (s) {
            Plan p = plan_at(s, t);
            plan_form = p.form, plan_skin = p.skin;
            const SongDrop *next = song_next_drop(&s->map, t), *last = song_last_drop(&s->map, t);
            if (next && next->force > 0.3f && on) hole = ease(1 - (float)(next->at - t) / 1.9f);
            if (last) since = (float)(t - last->at), force = last->force;
            if (since > 20) force = 0;
        } else {
            static const int SHOW[] = { FORM_STAR, FORM_BEING, FORM_GALAXY, FORM_FLOWER, FORM_KNOT };
            plan_form = SHOW[(int)(bare_time() / 14) % 5], plan_skin = 1 + (int)(bare_time() / 14) % 4;
        }

        bare_stack(.width = BARE_GROW, .height = BARE_GROW) {
            BareVec2 size = bare_window_size(), m = bare_mouse();
            float scale = bare_pixel_scale();
            BareState view = bare_box(.id = BARE_ID("view"), .position = BARE_ABSOLUTE, .x = 0, .y = 0, .width = size.x, .height = size.y);
            if (view.pressed && was_pressed) yaw -= (m.x - mouse_was.x) * 0.006f, pitch += (m.y - mouse_was.y) * 0.005f;
            was_pressed = view.pressed, mouse_was = m;
            pitch = pitch > 1.4f ? 1.4f : pitch < -1.4f ? -1.4f : pitch;
            if (view.hovered) far *= expf(bare_wheel().y * 0.0012f);
            far = far < 0.35f ? 0.35f : far > 2.2f ? 2.2f : far;
            float want = view.right_pressed ? bare_key_down(BARE_KEY_SHIFT) ? -1.6f : 1.0f : 0;
            pull += (want - pull) * (1 - expf(-dt * 9));
            if (fabsf(pull) < 0.01f && want == 0) pull = 0;
            int skin_now = skin >= 0 ? skin : plan_skin;
            SwarmIn in = {
                .w = (int)(size.x * scale + 0.5f), .h = (int)(size.y * scale + 0.5f), .side_x = SIDES[count][0], .side_y = SIDES[count][1],
                .dt = speed_dt, .time = moved, .level = audio.level, .peak = audio.peak, .bass = audio.bass, .kick = audio.kick, .beat = audio.beat,
                .loud = loud, .treble = treble, .form = form >= 0 ? form : plan_form, .fast = since < 1.5f && force > 0.3f, .again = again,
                .seed = s ? (float)(strlen(s->title) % 17) : 3, .hole = hole, .since = since, .force = force, .yaw = yaw, .pitch = pitch, .far = far,
                .mouse_x = m.x / fmaxf(size.x, 1) * 2 - 1, .mouse_y = 1 - m.y / fmaxf(size.y, 1) * 2, .pull = pull, .skin = skin_now,
                .cover_colours = A.have_colours ? (const float (*)[3])A.cover_colours : NULL, .cover = A.cover,
                .words = A.send_words ? (const float (*)[4])A.words : NULL, .nwords = A.nwords };
            A.send_words = false;
            BareImage picture = in.w > 3 && in.h > 3 ? swarm_gpu_frame(&in) : 0;
            if (picture) bare_box(.position = BARE_ABSOLUTE, .x = 0, .y = 0, .width = size.x, .height = size.y, .image = picture, .passthrough = true);
            hint -= dt, A.message_for -= dt;
            float shown = ease(hint), low = size.y - 76;
            bool loading = plat_atomic_get(&A.loading) != 0;
            if (!picture || !s || loading || bare_files_over() || help || A.message_for > 0 || (shown > 0.01f && !A.silent))
                bare_column(.position = BARE_ABSOLUTE, .x = 0, .y = help ? size.y * 0.5f - 130 : low, .width = size.x, .align = BARE_CENTER, .gap = 6, .passthrough = true) {
                    if (!picture) label("Swarm needs a graphics card with compute shaders.", 18, 0.9f);
                    else if (A.message_for > 0) label(A.message, 18, 0.9f);
                    else if (loading) label("Swarm listens to the whole song first...", 18, 0.85f);
                    else if (help) {
                        label(bare_fmt("%s, %s, %s", FORM_NAMES[in.form], SKIN_NAMES[in.skin], COUNTS[count]), 20, 0.95f);
                        label("Drag: turn    Wheel: zoom    Right drag: pull the particles (Shift: push)", 15, 0.8f);
                        label("1 to 9: form    C: colors    A: the song decides again    P: number of particles", 15, 0.8f);
                        label("Space: pause    Left and Right: 5 seconds    Up and Down: volume    F: full screen", 15, 0.8f);
                        if (s) label(bare_fmt("%.0f of %.0f seconds    %d parts    %d drops", t, s->map.duration, s->map.nparts, s->map.ndrops), 15, 0.6f);
                        label(bare_fmt("%.0f frames a second", dt > 0 ? 1 / (double)dt : 0), 15, 0.6f);
                    } else if (!s) label("Drop a song here. H shows the keys.", 18, 0.85f);
                    else label("H shows the keys. Hold the right mouse button to pull the particles.", 15, 0.7f * shown);
                }
        }
        slow += dt, nslow++;
        if (dt > slowest) slowest = dt;
        if (stats && slow >= 1) {
            static const Song *told;
            if (s && told != s) {
                told = s;
                for (int i = 0; i < s->map.nparts; i++) printf("part %.1f kind %d\n", (double)s->map.part[i].start, s->map.part[i].kind);
                for (int i = 0; i < s->map.ndrops; i++) printf("drop %.2f\n", (double)s->map.drop[i].at);
            }
            printf("t=%.2f fps=%.0f slowest_ms=%.1f form=%s hole=%.2f parts=%d drops=%d\n", t, nslow / slow, slowest * 1000, FORM_NAMES[form >= 0 ? form : plan_form], (double)hole,
                   s ? s->map.nparts : 0, s ? s->map.ndrops : 0);
            fflush(stdout);
            slow = slowest = 0, nslow = 0;
        }
        bare_continuous(still < 600);
    }
    if (A.stream) SDL_DestroyAudioStream(A.stream);
    if (A.loader) { plat_thread_join(A.loader, 120000); plat_thread_free(A.loader); song_free(A.loaded); }
    song_free(A.song);
    free(A.words);
    free(A.next);
    swarm_gpu_free();
    SDL_DestroyMutex(A.lock);
    plat_args_free(wargv);
    bare_quit();
    return 0;
}
