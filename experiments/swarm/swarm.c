/* swarm.c: the window, the song and the keys of Swarm (README.md).
 *
 *     Swarm [song] [key=value ...]
 *
 * For the checks (on Bare's clock, without sound): silent=yes, at=<seconds>, form=<1 to 439, or a name with _ for a space>, build=<1 to 8>, skin=<1 to 7>, count=<1 to 4>, size=<w>x<h>, stats=yes.
 * silent=yes uses no files of the user, unless folder=<path> gives a folder for them. panel=yes opens the settings, and set=<name>:<value> changes one.
 * volume=<0 to 100> is the volume at the start. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <SDL3/SDL.h>

#include "bare.h"
#include "panel.h"
#include "shapes.h"
#include "shapes_own.h"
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
    song_map_free(&s->map);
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
            if (A.stream) SDL_SetAudioStreamGain(A.stream, SET.volume), SDL_ResumeAudioStreamDevice(A.stream);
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

/* The plan is ready before the song starts: a list of pieces of about 12 seconds. Each piece has a form, and the forms next to each other are of different
 * kinds. No form comes two times. Parts that sound alike have the same colours. The same song gets the same plan; the key R makes a new one. */
enum { PIECES = 4096 };
typedef struct Piece { double at; int form, skin; } Piece;
static struct { Piece piece[PIECES]; int n; unsigned seed; } Show;

static int form_count(void) { return SWARM_FORMS + shapes_count(); }
static const char *const FORM_NAMES[SWARM_FORMS] = { "Star", "Galaxy", "Ocean", "Knot", "Helix", "Flower", "Being", "Cover", "Name" };
static const char *form_name(int form) { return form < SWARM_FORMS ? FORM_NAMES[form] : shapes_name(form - SWARM_FORMS); }

static unsigned dice(unsigned *h) { *h ^= *h << 13, *h ^= *h >> 17, *h ^= *h << 5; return *h >> 3; }
static unsigned song_hash(const Song *s) {
    unsigned h = 2166136261u + Show.seed * 977u;
    for (const char *c = s ? s->title : "Swarm"; *c; c++) h = (h ^ (unsigned char)*c) * 16777619u;
    return h ? h : 1;
}
/* If the song may use a form: its group is on and, when the user wants that, it has a star. */
static int group_of(int form) {
    for (int g = 0, first, n; form >= SWARM_FORMS && g < shapes_groups(); g++) {
        shapes_group(g, &first, &n);
        if (form - SWARM_FORMS >= first && form - SWARM_FORMS < first + n) return g;
    }
    return -1;
}
static bool allowed(int form, bool cover) {
    if (form == FORM_NAME || (form == FORM_COVER && !cover)) return false;
    if (SET.shape_stars > 0.5f && user_any_star()) return user_star(form_name(form));
    return user_group_on(group_of(form));
}
/* A form that the song did not have yet, from a group that is not `last`. */
static int draw_form(unsigned *h, int *last, unsigned char *had, bool cover) {
    int groups = shapes_groups(), form = FORM_STAR, all = form_count();
    bool in_order = SET.shape_order > 0.5f;
    for (int tries = 0; tries < 60 && !in_order; tries++) {
        int g = (int)(dice(h) % (unsigned)(groups + 2)), first = 0, n = 0;      /* two parts of the forms that are not from the library */
        if (g > groups) g = groups;
        if (g == *last) continue;
        if (g == groups) form = (int)(dice(h) % (cover ? 8u : 7u));
        else {
            shapes_group(g, &first, &n);
            if (!n) continue;
            form = SWARM_FORMS + first + (int)(dice(h) % (unsigned)n);
        }
        if (had[form] || !allowed(form, cover)) continue;
        *last = g, had[form] = 1;
        return form;
    }
    /* Few forms are left, or the list gives the order: the next one that the song did not have. Then all of them again. */
    static int before;
    int from = in_order ? before + 1 : (int)(dice(h) % (unsigned)all);
    for (int again = 0; again < 2; again++) {
        for (int i = 0; i < all; i++) {
            form = (from + i) % all;
            if (!had[form] && allowed(form, cover)) { had[form] = 1, *last = group_of(form), before = form; return form; }
        }
        memset(had, 0, (size_t)all);
    }
    return FORM_GALAXY;
}
static int by_start(const void *a, const void *b) { double d = ((const Piece *)a)->at - ((const Piece *)b)->at; return d < 0 ? -1 : d > 0; }
/* The explosion that is nearest to a time, when it is near: a new form comes out of it. */
static double at_blast(const SongMap *m, double t, double after, double before) {
    double at = t, room = fmin(4, SET.shape_time * 0.35), nearest = room;
    if (SET.shape_blast < 0.5f) return t;
    for (int i = 0; i < m->nblasts; i++) {
        double b = m->blast[i].at;
        if (fabs(b - t) < nearest && b > after + room && b < before - room) nearest = fabs(b - t), at = b;
    }
    return at;
}
static void plan_show(const Song *s) {
    unsigned h = song_hash(s), colours = h / 7;
    static unsigned char had[2048];
    memset(had, 0, sizeof had);
    Show.n = 0;
    int last = -1;
    if (!s) {                                       /* no song: one after the other */
        for (int i = 0; i < 300; i++) Show.piece[Show.n++] = (Piece){ i * (double)SET.shape_time, draw_form(&h, &last, had, false), i % 6 };
        return;
    }
    double border[PIECES];
    int nb = 0;
    border[nb++] = 0;
    for (int i = 0; i < s->map.ndrops && SET.shape_drop > 0.5f; i++) border[nb++] = s->map.drop[i].at;    /* each drop changes the form */
    int drops = nb;
    for (int i = 1; i < s->map.nparts; i++) {
        bool near = false;
        for (int k = 0; k < drops; k++) near = near || fabs(border[k] - s->map.part[i].start) < 5;
        if (!near) border[nb++] = s->map.part[i].start;
    }
    for (int i = 0; i < nb; i++) Show.piece[i].at = border[i];
    qsort(Show.piece, (size_t)nb, sizeof Show.piece[0], by_start);
    for (int i = 0; i < nb; i++) border[i] = Show.piece[i].at;
    for (int i = 0; i < nb; i++) {
        double end = i + 1 < nb ? border[i + 1] : s->map.duration, from = border[i];
        int kind = s->map.part[song_part_at(&s->map, from + 0.1)].kind, pieces = (int)((end - from) / (double)SET.shape_time + 0.5);
        if (pieces < 1) pieces = 1;
        double start = from;
        for (int k = 0; k < pieces && Show.n < PIECES; k++) {
            if (k) start = at_blast(&s->map, from + (end - from) * k / pieces, start, end);
            int form = draw_form(&h, &last, had, A.cover != 0);
            Show.piece[Show.n++] = (Piece){ start, form, (int)(((unsigned)kind + colours) % 6) };
        }
    }
}
static Piece piece_at(const Song *s, double t) {
    if (!Show.n) plan_show(s);
    if (!s) t = fmod(t, Show.n * (double)SET.shape_time);
    Piece p = Show.piece[0];
    for (int i = 1; i < Show.n && Show.piece[i].at <= t; i++) p = Show.piece[i];
    if (s && t < SET.shape_title) {                             /* the name comes first, if no drop is there */
        const SongDrop *first = song_next_drop(&s->map, 0);
        if (!(first && first->at < SET.shape_title && t >= first->at)) p.form = FORM_NAME;
    }
    return p;
}

/* ---- the list of all shapes ------------------------------------------------------------------------------------- */

static struct { bool open, focus; char find[64]; } L;

static bool has_words(const char *name, const char *find) {
    for (; *name; name++) {
        int i = 0;
        while (find[i] && name[i] && SDL_tolower(name[i]) == SDL_tolower(find[i])) i++;
        if (!find[i]) return true;
    }
    return !find[0];
}
/* Gives the form that the user selects, or -1. */
static int shape_list(float height, int now) {
    static int row[1024];                           /* a form, or -1 - a group */
    int n = 0, groups = shapes_groups(), chosen = -1, first_hit = -1;
    for (int g = -1; g < groups; g++) {
        int first = 0, count = SWARM_FORMS, head = n;
        const char *name = g < 0 ? "Swarm" : shapes_group(g, &first, &count);
        bool all = L.find[0] && has_words(name, L.find);
        row[n++] = -1 - (g + 1);
        for (int i = 0; i < count && n < 1000; i++) {
            int form = g < 0 ? i : SWARM_FORMS + first + i;
            if (all || has_words(form_name(form), L.find)) { row[n++] = form; if (first_hit < 0) first_hit = form; }
        }
        if (n == head + 1) n = head;
    }
    bare_column(.id = BARE_ID("shapes"), .position = BARE_ABSOLUTE, .x = 16, .y = 16, .width = 290, .height = height - 32, .pad = { 12, 12, 12, 12 }, .gap = 10, .radius = 14,
                .color = BARE_RGBA(12, 12, 16, 225)) {
        if (L.focus) bare_focus(BARE_ID("find")), L.focus = false;      /* before the field: Bare drops a focus that comes after it */
        BareState f = bare_input(L.find, sizeof L.find, .id = BARE_ID("find"), .placeholder = bare_fmt("Search %d shapes", form_count()), .width = BARE_GROW);
        if (f.changed) bare_scroll_to(BARE_ID("list"), -1, 0, true);
        if (f.submitted) chosen = first_hit;
        bare_column(.id = BARE_ID("list"), .width = BARE_GROW, .height = BARE_GROW, .scroll = BARE_SCROLL_Y) {
            bare_visible(i, n, 30) {
                if (row[i] < 0) {
                    int first, count, g = -row[i] - 2;
                    bare_row(.id = BARE_IDI("group", i), .width = BARE_GROW, .height = 30, .pad = { 8, 8, 0, 8 }) { bare_text(g < 0 ? "Swarm" : shapes_group(g, &first, &count), .size = 12.5f, .color = BARE_RGBA(255, 255, 255, 130)); }
                } else bare_row(.id = BARE_IDI("shape-row", i), .width = BARE_GROW, .height = 30, .align = BARE_CENTER) {
                    const char *name = form_name(row[i]);
                    bool star = user_star(name);
                    if (bare_list_item(name, row[i] == now, .id = BARE_IDI("shape", row[i]), .height = 30, .width = BARE_GROW).clicked) chosen = row[i];
                    bare_row(.id = BARE_IDI("star", row[i]), .width = 32, .height = 30, .align = BARE_CENTER, .justify = BARE_CENTER, .radius = 8, .cursor = BARE_CURSOR_HAND, .label = bare_fmt("Star: %s", name),
                             .hover = { .color = BARE_RGBA(255, 255, 255, 26) }) {
                        if (bare_this().clicked) user_set_star(name, !star);
                        bare_text(star ? "\xE2\x98\x85" : "\xE2\x98\x86", .size = 15, .color = star ? BARE_RGBA(255, 205, 90, 255) : BARE_RGBA(255, 255, 255, 90));
                    }
                }
            }
            if (!n) bare_text("No shape has this name.", .size = 14, .color = BARE_RGBA(255, 255, 255, 150));
        }
    }
    return chosen;
}

static float ease(float x) { x = x < 0 ? 0 : x > 1 ? 1 : x; return x * x * (3 - 2 * x); }

static const char *const SKIN_NAMES[SWARM_SKINS] = { "Ember", "Deep sea", "Orchid", "Aurora", "Blood and ice", "Bone", "Cover", "My colors" };
static const int SIDES[4][2] = { { 512, 512 }, { 1024, 1024 }, { 2048, 1024 }, { 2048, 2048 } };
static const char *const COUNTS[4] = { "260,000 particles", "1 million particles", "2 million particles", "4 million particles" };

static void label(const char *words, float size, float alpha) {
    bare_text(words, .size = size, .color = BARE_RGBA(255, 255, 255, (int)(alpha * 255)), .align = BARE_CENTER);
}

int main(int argc, char **argv) {
    (void)argv;
    int wargc = 0, width = 1280, height = 720, form = -1;
    PlatChar **wargv = plat_args(&wargc);
    double at = 0;
    bool stats = false;
    const PlatChar *file = NULL;
    static char folder[1024], want_form[100];
    for (int i = 1; i < argc && wargv && i < wargc; i++) {        /* before the other words: they change the saved settings */
        char arg[1024];
        if (plat_utf16_to_utf8(wargv[i], -1, arg, sizeof arg) > 0) {
            if (!strncmp(arg, "folder=", 7)) snprintf(folder, sizeof folder, "%s", arg + 7);
            if (!strncmp(arg, "silent=", 7)) A.silent = true;
        }
    }
    if (!folder[0] && !A.silent) {
        char *home = SDL_GetPrefPath("Conqueror", "Swarm");
        if (home) snprintf(folder, sizeof folder, "%s", home);
        SDL_free(home);
    }
    user_start(folder[0] ? folder : NULL);
    for (int i = 1; i < argc && wargv && i < wargc; i++) {
        char key[64] = "", arg[256];
        if (plat_utf16_to_utf8(wargv[i], -1, arg, sizeof arg) <= 0) { file = wargv[i]; continue; }
        int value = 0;
        if (sscanf(arg, "%15[a-z]=%n", key, &value) != 1 || !value || strlen(key) < 2) { file = wargv[i]; continue; }
        if (!strcmp(key, "at")) at = atof(arg + value);
        else if (!strcmp(key, "silent") || !strcmp(key, "folder")) continue;
        else if (!strcmp(key, "panel")) panel_show(true);
        else if (!strcmp(key, "set")) { for (char *c = arg + value; *c; c++) if (*c == ':') *c = '='; settings_read(&SET, arg + value, NULL, NULL); }
        else if (!strcmp(key, "stats")) stats = true;
        else if (!strcmp(key, "volume")) SET.volume = (float)atoi(arg + value) / 100;
        else if (!strcmp(key, "build")) SET.build_kind = (float)atoi(arg + value);
        else if (!strcmp(key, "form")) {
            form = arg[value + strspn(arg + value, "0123456789")] ? -1 : atoi(arg + value) - 1;
            for (char *c = arg + value; *c; c++) if (*c == '_') *c = ' ';
            if (form < 0) snprintf(want_form, sizeof want_form, "%s", arg + value);
        }
        else if (!strcmp(key, "skin")) SET.color_theme = (float)atoi(arg + value);
        else if (!strcmp(key, "count")) SET.particles = (float)(atoi(arg + value) - 1);
        else if (!strcmp(key, "size")) sscanf(arg + value, "%dx%d", &width, &height);
        else file = wargv[i];
    }
    if (form >= form_count()) form = -1;
    settings_clean(&SET);
    if (!bare_window_with(.width = width, .height = height, .title = "Swarm")) return 1;
    bare_background(BARE_RGB(0, 0, 0));
    static const char *const MORE[] = { "seguisym.ttf", "msyh.ttc", "malgun.ttf", "YuGothM.ttc" };      /* the stars, and names of songs in other scripts */
    const char *windows = SDL_getenv("WINDIR");
    for (int i = 0; i < 4; i++) bare_font_add_fallback(bare_font_later(bare_fmt("%s/Fonts/%s", windows ? windows : "C:/Windows", MORE[i])));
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
    float yaw = 0, pitch = 0, far = 1, loud = 0.5f, pull = 0, hint = 12, named = 0;
    int nslow = 0, plan_form = FORM_STAR, plan_skin = 1, next_form = FORM_STAR;
    bool help = false, full = false, turn_full = false, was_pressed = false;
    BareVec2 mouse_was = { 0, 0 };
    Song *playing = NULL;
    SongRules rules = { -1, 0 };
    float planned[5] = { 0 };
    unsigned planned_shapes = 0;
    const char *want_shape = want_form[0] ? want_form : NULL;      /* a shape that shows when it is in the list */
    bool look_again = want_shape != NULL;
    while (bare_frame()) {
        float dt = bare_dt();
        if (dt < 0) dt = 0;
        take_song();
        const char *dropped = bare_file_dropped(), *shape = dropped ? user_add_file(dropped) : NULL;
        if (shape) want_shape = *shape ? shape : NULL;
        else if (dropped) {
            static PlatChar wide[4096];
            if (plat_utf8_to_utf16(dropped, -1, wide, 4096) > 0) open_song(wide);
        }
        if (user_frame(dt)) {
            Show.n = 0;
            if (form >= form_count()) form = -1;
            look_again = true;
        }
        if (look_again) {
            look_again = false;
            for (int i = form_count() - 1; want_shape && i >= 0; i--) if (!SDL_strcasecmp(form_name(i), want_shape)) form = i, named = 2.5f, want_shape = NULL;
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
            plan_form = FORM_NAME, Show.n = 0, rules.on = -1;
        }
        const SongRules now_rules = { (int)SET.explode_on, SET.explode_ease, SET.explode_gap, SET.drop_rest, SET.build_kind > 8.5f ? 0 : SET.build_time, SET.build_least, SET.explode_small, SET.explode_large, SET.drop_size };
        if (memcmp(&rules, &now_rules, sizeof rules)) {
            rules = now_rules, Show.n = 0;
            if (s) song_blasts(&s->map, &rules);
        }
        const float now_plan[5] = { SET.shape_time, SET.shape_drop, SET.shape_blast, SET.shape_order, SET.shape_stars };
        if (memcmp(planned, now_plan, sizeof planned) || planned_shapes != user_shapes_version()) memcpy(planned, now_plan, sizeof planned), planned_shapes = user_shapes_version(), Show.n = 0;

        /* The keys. */
        double jump = 0;
        bool typing = (L.open && (L.focus || bare_focused() == BARE_ID("find"))) || panel_has_text(), busy = panel_has_keys();   /* the keys go to a field or to a control */
        int first_form = form;
        if (L.open && bare_key_pressed(BARE_KEY_ESCAPE)) L.open = false, bare_focus(0);
        else if (panel_open() && bare_key_pressed(BARE_KEY_ESCAPE)) panel_show(false);
        else if (full && bare_key_pressed(BARE_KEY_ESCAPE)) turn_full = true;
        if (!typing) {
        bool ctrl = bare_key_down(BARE_KEY_CTRL);
        if (ctrl && bare_key_pressed(BARE_KEY_Z)) user_undo();
        if (!busy && bare_key_pressed(BARE_KEY_SPACE)) A.paused = !A.paused;
        if (!busy && bare_key_pressed(BARE_KEY_LEFT)) jump = -5;
        if (!busy && bare_key_pressed(BARE_KEY_RIGHT)) jump = 5;
        if (bare_key_pressed(BARE_KEY_H)) help = !help;
        if (!ctrl && bare_key_pressed(BARE_KEY_S)) panel_show(!panel_open());
        if (bare_key_pressed(BARE_KEY_M)) {
            SettingMode m = settings_mode_of(&SET) == MODE_INTENSE ? MODE_MILD : MODE_INTENSE;
            settings_mode(&SET, m);
            snprintf(A.message, sizeof A.message, "%s", m == MODE_MILD ? "Mild" : "Intense"), A.message_for = 2;
        }
        if (bare_key_pressed(BARE_KEY_A)) form = -1, SET.color_theme = 0, yaw = pitch = 0, far = 1;
        if (!ctrl && bare_key_pressed(BARE_KEY_C)) {
            int next = SET.color_theme < 0.5f ? plan_skin + 2 : (int)SET.color_theme + 1;
            SET.color_theme = (float)(next == SWARM_SKINS - 1 && !A.have_colours ? next + 1 : next > SWARM_SKINS ? 1 : next);
        }
        if (bare_key_pressed(BARE_KEY_N)) form = ((form < 0 ? swarm_gpu_form() : form) + 1) % form_count();
        if (bare_key_pressed(BARE_KEY_B)) form = ((form < 0 ? swarm_gpu_form() : form) + form_count() - 1) % form_count();
        if (bare_key_pressed(BARE_KEY_R)) Show.seed++, Show.n = 0, form = -1, named = 2.5f;
        if (bare_key_pressed(BARE_KEY_L)) L.open = !L.open, L.focus = L.open, L.find[0] = 0;
        if (bare_key_pressed(BARE_KEY_P)) SET.particles = (float)(((int)SET.particles + 1) % 4);
        for (int i = 0; i < SWARM_FORMS; i++) if (bare_key_pressed((BareKey)(BARE_KEY_1 + i))) form = i;
        if (!busy && (bare_key_pressed(BARE_KEY_UP) || bare_key_pressed(BARE_KEY_DOWN))) SET.volume += bare_key_down(BARE_KEY_UP) ? 0.05f : -0.05f, settings_clean(&SET);
        if (bare_key_pressed(BARE_KEY_F)) turn_full = true;
        }
        static float gain = -1;
        if (A.stream && gain != SET.volume) gain = SET.volume, SDL_SetAudioStreamGain(A.stream, gain);
        if (form != first_form) named = 2.5f;
        if (turn_full || bare_key_pressed(BARE_KEY_F11)) {
            turn_full = false;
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
        speed_dt = dt * SET.move_speed * (A.paused ? SET.pause_speed : 1);                       /* the swarm floats on, slowly */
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
        float hole = 0, since = 100, force = 0, punch = 0, room = 10;
        double early = t + (double)SET.explode_early;             /* explosions can start before the beat */
        int builds = 0, burst = 0;
        if (s) {
            Piece p = piece_at(s, SET.shape_blast > 0.5f ? early : t);
            plan_form = p.form, plan_skin = p.skin, next_form = piece_at(s, t + 4).form;
            const SongDrop *next = song_next_drop(&s->map, early);
            const SongBlast *last = song_last_blast(&s->map, early);
            if (next && next->force > SET.build_least && on && SET.build_kind < 8.5f) hole = ease(1 - (float)(next->at - early) / SET.build_time);
            if (last) since = (float)(early - last->at), force = last->force, punch = last->punch, room = last + 1 < s->map.blast + s->map.nblasts ? (float)(last[1].at - last->at) : 10;
            /* What comes before a drop, and how each explosion goes: the next one is different. */
            unsigned h = song_hash(s);
            if (next) builds = (int)((h / 11 + (unsigned)(next - s->map.drop) * (3 + h % 2 * 2)) % BUILD_KINDS);
            if (last) burst = (int)((h / 5 + (unsigned)(last - s->map.blast) * 2) % 5);
            if (SET.build_kind > 0.5f) builds = ((int)SET.build_kind - 1) % BUILD_KINDS;
            if (SET.explode_kind > 0.5f) burst = (int)SET.explode_kind - 1;
            if (since > 20) force = 0;
        } else {
            Piece p = piece_at(NULL, bare_time());
            plan_form = p.form, plan_skin = p.skin, next_form = piece_at(NULL, bare_time() + 4).form;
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
            int skin_now = SET.color_theme > 0.5f ? (int)SET.color_theme - 1 : plan_skin, count = (int)SET.particles;
            SwarmIn in = {
                .w = (int)(size.x * scale + 0.5f), .h = (int)(size.y * scale + 0.5f), .side_x = SIDES[count][0], .side_y = SIDES[count][1],
                .dt = speed_dt, .time = moved, .level = audio.level, .peak = audio.peak, .bass = audio.bass, .kick = audio.kick, .beat = audio.beat,
                .loud = loud, .treble = treble, .form = form >= 0 ? form : plan_form, .next = form >= 0 ? (form + 1) % form_count() : next_form, .wait = A.silent, .quick = named > 0, .build = builds, .burst = burst, .punch = punch, .room = room, .fast = since < 1.5f && force > 0.3f, .again = again,
                .seed = s ? (float)(strlen(s->title) % 17) : 3, .hole = hole, .since = since, .force = force, .yaw = yaw, .pitch = pitch, .far = far,
                .mouse_x = m.x / fmaxf(size.x, 1) * 2 - 1, .mouse_y = 1 - m.y / fmaxf(size.y, 1) * 2, .pull = pull, .skin = skin_now, .set = &SET,
                .cover_colours = A.have_colours ? (const float (*)[3])A.cover_colours : NULL, .cover = A.cover,
                .words = A.send_words ? (const float (*)[4])A.words : NULL, .nwords = A.nwords };
            A.send_words = false;
            BareImage picture = in.w > 3 && in.h > 3 ? swarm_gpu_frame(&in) : 0;
            if (picture) bare_box(.position = BARE_ABSOLUTE, .x = 0, .y = 0, .width = size.x, .height = size.y, .image = picture, .passthrough = true);
            if (L.open) {
                int pick = shape_list(size.y, in.form);
                if (pick >= 0) form = pick, named = 2.5f;
            }
            panel(size);
            hint -= dt, A.message_for -= dt, named -= dt;
            float shown = ease(hint), low = size.y - 90;
            bool loading = plat_atomic_get(&A.loading) != 0;
            const char *said = A.message_for > 0 ? A.message : user_message();
            bool name_it = named > 0 && SET.show_names > 0.5f;
            if (!picture || !s || loading || bare_files_over() || help || said || name_it || (shown > 0.01f && !A.silent && SET.show_hint > 0.5f))
                bare_column(.position = BARE_ABSOLUTE, .x = 0, .y = help ? size.y * 0.5f - 158 : low, .width = size.x, .align = BARE_CENTER, .passthrough = true)
                bare_column(.align = BARE_CENTER, .gap = 6, .pad = { 14, 22, 14, 22 }, .radius = 14, .color = BARE_RGBA(8, 8, 12, help ? 190 : 0), .passthrough = true) {
                    if (!picture) label("Swarm needs a graphics card with compute shaders.", 18, 0.9f);
                    else if (said) label(said, 18, 0.9f);
                    else if (loading) label("Swarm listens to the whole song first...", 18, 0.85f);
                    else if (help) {
                        label(bare_fmt("%s, %s, %s", form_name(in.form), SKIN_NAMES[in.skin], COUNTS[count]), 20, 0.95f);
                        label("Drag: turn    Wheel: zoom    Right drag: pull the particles (Shift: push)", 15, 0.8f);
                        label(bare_fmt("N and B: next and previous of %d shapes    L: list of shapes    1 to 9: the first shapes", form_count()), 15, 0.8f);
                        label("A: the song selects the shapes    R: new shapes for this song    C: colors    P: number of particles", 15, 0.8f);
                        label("S: settings    M: Mild or Intense    Ctrl+Z: undo a change of the settings", 15, 0.8f);
                        label("Space: pause    Left and Right: 5 seconds    Up and Down: volume    F: full screen", 15, 0.8f);
                        if (s) label(bare_fmt("%.0f of %.0f seconds    %d parts    %d drops    %d explosions", t, s->map.duration, s->map.nparts, s->map.ndrops, s->map.nblasts), 15, 0.6f);
                        label(bare_fmt("%.0f frames a second", dt > 0 ? 1 / (double)dt : 0), 15, 0.6f);
                    } else if (name_it) label(form_name(form >= 0 ? form : in.form), 22, 0.95f * ease(named * 2));
                    else if (!s) label("Drop a song here. H shows the keys.", 18, 0.85f);
                    else label("S opens the settings. L lists the shapes. H shows the keys. Hold the right mouse button to pull the particles.", 15, 0.7f * shown);
                }
        }
        slow += dt, nslow++;
        if (dt > slowest) slowest = dt;
        if (stats && slow >= 1) {
            static const Song *told;
            if (s && told != s) {
                told = s;
                for (int i = 0; i < s->map.nparts; i++) printf("part %.1f kind %d\n", (double)s->map.part[i].start, s->map.part[i].kind);
                for (int i = 0; i < s->map.ndrops; i++) printf("drop %.2f force %.2f punch %.2f\n", (double)s->map.drop[i].at, (double)s->map.drop[i].force, (double)s->map.drop[i].punch);
                for (int i = 0; i < s->map.nblasts; i++) printf("blast %.2f punch %.2f\n", s->map.blast[i].at, (double)s->map.blast[i].punch);
                for (int i = 0; i < Show.n; i++) printf("piece %.1f %s\n", Show.piece[i].at, form_name(Show.piece[i].form));
            }
            printf("t=%.2f fps=%.0f slowest_ms=%.1f form=%s hole=%.2f parts=%d drops=%d\n", t, nslow / slow, slowest * 1000, form_name(swarm_gpu_form()), (double)hole,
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
    user_end();
    SDL_DestroyMutex(A.lock);
    plat_args_free(wargv);
    bare_quit();
    return 0;
}
