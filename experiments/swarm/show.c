/* show.c: see show.h. The song and its map, the plan of the forms, the shape list, and what the swarm does in each frame. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <SDL3/SDL.h>

#include "show.h"
#include "panel.h"
#include "shapes.h"
#include "shapes_own.h"
#include "swarm.h"
#include "../../src/plat/plat.h"
#include "../../src/play/vis_dsp.h"
#include "../../src/play/vis_feed.h"
#include "../../src/runout.h"

enum { MAX_BYTES = 900 * 1024 * 1024,             /* about 85 minutes */
       GUEST_BYTES = 30 * 60 * VIS_RATE * 2 };    /* 30 minutes: a longer file in the player has no map, and only reacts to the sound */

typedef struct Wish { PlatChar *path; int stream; char title[SHOW_NAME]; } Wish;

static struct {
    bool alone, video;            /* video: show_start_copy. Nobody is at the mouse */
    void (*changed)(const Song *s);
    Song *song, *loaded;
    PlatThread *loader;
    PlatAtomic loading, stop;
    Wish *next;
    char title[SHOW_NAME];        /* of the song that plays, also before its map is ready */
    BareImage cover;
    bool own_cover;
    int cover_id;
    float cover_colours[4][3];
    bool have_colours;
    float (*words)[4];
    int nwords;
    bool send_words;
    char message[200];
    float message_for;            /* seconds */

    /* the state of the picture */
    VisAnalyser an;
    VisAudio audio;
    VisOpts opt;
    float samples[VIS_FFT_N];
    Song *playing;
    SongRules rules;
    float planned[5];
    unsigned planned_shapes;
    double moved, last_t;
    float yaw, pitch, far, loud, pull, hint, named;
    int form, plan_form, plan_skin, next_form;
    bool help, again, was_pressed, moved_far, look_again, escape;
    BareVec2 mouse_was, pressed_at;
    char want_shape[100];
    int drew, skin;
    bool picture;
} S = { .far = 1, .loud = 0.5f, .hint = 12, .form = -1, .plan_form = FORM_STAR, .plan_skin = 1, .next_form = FORM_STAR, .rules = { -1, 0 } };

/* ---- the song ------------------------------------------------------------------------------------------------- */

/* The plan of the forms (see below). */
enum { PIECES = 4096 };
typedef struct Piece { double at; int form, skin; } Piece;
static struct { Piece piece[PIECES]; int n; unsigned seed; } Show;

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

static bool stopped(void *ctx) { (void)ctx; return plat_atomic_get(&S.stop) != 0; }

static unsigned load_song(void *arg) {
    Wish *want = arg;
    PlatChar *path = want->path;
    Song *s = calloc(1, sizeof *s);
    wchar_t map[16];
    swprintf(map, 16, want->stream >= 0 ? L"0:%d" : L"0:a:0", want->stream);
    static wchar_t exe[4096];
    if (s && !vis_find_ffmpeg(exe, 4096)) snprintf(s->error, sizeof s->error, "ffmpeg isn't here. Put ffmpeg.exe next to Swarm.");
    else if (s) {
        if (want->title[0]) snprintf(s->title, sizeof s->title, "%s", want->title);
        else title_of(path, s->title, sizeof s->title);
        RunOut out = { 0 }, pic = { 0 };
        const wchar_t *args[] = { exe, L"-v", L"error", L"-nostdin", L"-i", path, L"-map", map, L"-ac", S.alone ? L"2" : L"1", L"-ar", L"44100", L"-f", L"s16le", L"-" };
        if (run_output_soon(args, (int)(sizeof args / sizeof args[0]), S.alone ? MAX_BYTES : GUEST_BYTES, 120000, stopped, NULL, &out) != RUN_ENDED || out.size < 4 * VIS_RATE) {
            snprintf(s->error, sizeof s->error, "This file has no sound that Swarm can read.");
            free(out.text);
        } else {
            s->pcm = (int16_t *)out.text;
            s->n = (int)(out.size / (S.alone ? 4 : 2));
            s->mono = malloc(sizeof(float) * (size_t)s->n);
            if (!s->mono) snprintf(s->error, sizeof s->error, "There isn't enough memory for this song.");
            else {
                for (int i = 0; i < s->n; i++) s->mono[i] = S.alone ? ((float)s->pcm[i * 2] + (float)s->pcm[i * 2 + 1]) / 65536.0f : (float)s->pcm[i] / 32768.0f;
                if (!song_map(s->mono, s->n, VIS_RATE, &s->map)) snprintf(s->error, sizeof s->error, "There isn't enough memory for this song.");
            }
            const wchar_t *cover[] = { exe, L"-v", L"error", L"-nostdin", L"-i", path, L"-map", L"0:v:0", L"-frames:v", L"1", L"-vf",
                                       L"crop='min(iw,ih)':'min(iw,ih)',scale=1024:1024", L"-f", L"image2pipe", L"-c:v", L"png", L"-" };
            if (!S.alone) {                       /* the player has the sound and the cover: the map of the song is enough */
                free(s->pcm), free(s->mono);
                s->pcm = NULL, s->mono = NULL;
            } else if (run_output(cover, (int)(sizeof cover / sizeof cover[0]), 64 * 1024 * 1024, 20000, NULL, NULL, &pic) == RUN_ENDED && !pic.code && pic.size > 64)
                s->cover = pic.text, s->cover_size = (int)pic.size;
            else free(pic.text);
        }
    }
    free(path);
    free(want);
    S.loaded = s;
    plat_atomic_set(&S.loading, 2);
    bare_wake();
    return 0;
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
        for (int i = 0; i < 3; i++) S.cover_colours[k][i] = powf(c[i] / top, 2.2f) * (0.75f + 0.08f * (float)k);
    }
    S.have_colours = true;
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
    if (!S.words) S.words = malloc(sizeof *S.words * SWARM_WORDS);
    S.nwords = 0;
    S.send_words = true;
    if (!S.words) return;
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
                if (mask[i][yy * w[i] + xx] > 127 && at++ % step == 0 && S.nwords < SWARM_WORDS) {
                    float *o = S.words[S.nwords++];
                    o[0] = ((float)xx - (float)w[i] * 0.5f) * unit;
                    o[1] = ((float)(lines - 1) * 0.5f - (float)i) * 170 * unit - ((float)(y[i] + yy) + 54) * unit;
                    o[2] = unit * sqrtf((float)step), o[3] = 0;
                }
        bare_free(mask[i]);
    }
}

static void wish_free(Wish *w) { if (w) free(w->path), free(w); }
static void start_load(Wish *w) {
    plat_atomic_set(&S.stop, 0);
    plat_atomic_set(&S.loading, 1);
    S.loader = plat_thread_start(load_song, w);
    if (!S.loader) { wish_free(w); plat_atomic_set(&S.loading, 0); }
}
static void use_song(Song *s) {               /* the sound card stops with the old one first */
    Song *old = S.song;
    S.song = s;
    if (S.changed) S.changed(s);
    song_free(old);
}
void show_open(const PlatChar *path, int stream, const char *title) {
    snprintf(S.title, sizeof S.title, "%s", title ? title : "");
    if (!S.alone) use_song(NULL), Show.n = 0;                  /* its map does not fit the new song */
    wish_free(S.next);
    S.next = NULL;
    if (!path) { plat_atomic_set(&S.stop, 1); return; }        /* no file: the sound alone */
    size_t n = wcslen(path) + 1;
    Wish *w = calloc(1, sizeof *w);
    PlatChar *copy = malloc(n * sizeof *copy);
    if (!w || !copy) { free(w), free(copy); return; }
    memcpy(copy, path, n * sizeof *copy);
    w->path = copy, w->stream = stream;
    snprintf(w->title, sizeof w->title, "%s", S.title);
    if (plat_atomic_get(&S.loading)) { S.next = w; if (!S.alone) plat_atomic_set(&S.stop, 1); return; }   /* after the one that loads now */
    start_load(w);
}

static void drop_cover(void) {
    if (S.cover && S.own_cover) bare_image_free(S.cover);
    S.cover = 0, S.have_colours = false, S.own_cover = false;
}
static void take_song(void) {
    if (plat_atomic_get(&S.loading) != 2) return;
    plat_thread_join(S.loader, 5000);
    plat_thread_free(S.loader);
    Song *s = S.loaded;
    S.loader = NULL, S.loaded = NULL;
    plat_atomic_set(&S.loading, 0);
    bool old = plat_atomic_get(&S.stop) != 0;       /* the song changed while this one loaded */
    if (s && (old || s->error[0] || !s->map.duration)) {        /* keep the song that plays */
        if (S.alone && !old) snprintf(S.message, sizeof S.message, "%s", s->error[0] ? s->error : "There isn't enough memory for this song."), S.message_for = 6;
        song_free(s);
    } else if (s) {
        if (S.alone) {
            drop_cover();
            int w = 0, h = 0;
            unsigned char *px = s->cover ? bare_image_decode(s->cover, s->cover_size, &w, &h) : NULL;
            if (px) {
                S.cover = bare_image_from_pixels(w, h, px), S.own_cover = true;
                colours_of(px, w, h);
                bare_free(px);
            }
        }
        make_words(s->title);
        use_song(s);
    }
    if (S.next) {
        Wish *n = S.next;
        S.next = NULL;
        start_load(n);
    }
}
bool show_loading(void) { return plat_atomic_get(&S.loading) != 0; }
bool show_ready(void) { return plat_atomic_get(&S.loading) == 2; }
void show_cover(BareImage image, const uint8_t *rgba, int w, int h, int id) {
    if (S.cover == image && S.cover_id == id) return;
    bool had = S.cover != 0;
    S.cover = image, S.cover_id = id, S.own_cover = false, S.have_colours = false;
    if (image && rgba) colours_of(rgba, w, h);
    if (had != (image != 0)) Show.n = 0;                       /* the form Cover needs one */
}

/* ---- what the swarm does in this moment ------------------------------------------------------------------------- */

/* The plan is ready before the song starts: a list of pieces of about 12 seconds. Each piece has a form, and the forms next to each other are of different
 * kinds. No form comes two times. Parts that sound alike have the same colours. The same song gets the same plan; the key R makes a new one. */

static int form_count(void) { return SWARM_FORMS + shapes_count(); }
static const char *const FORM_NAMES[SWARM_FORMS] = { "Star", "Galaxy", "Ocean", "Knot", "Helix", "Flower", "Being", "Cover", "Name" };
static const char *form_name(int form) { return form < SWARM_FORMS ? FORM_NAMES[form] : shapes_name(form - SWARM_FORMS); }

static unsigned dice(unsigned *h) { *h ^= *h << 13, *h ^= *h >> 17, *h ^= *h << 5; return *h >> 3; }
static unsigned song_hash(const Song *s) {
    unsigned h = 2166136261u + Show.seed * 977u;
    for (const char *c = s ? s->title : S.title[0] ? S.title : "Swarm"; *c; c++) h = (h ^ (unsigned char)*c) * 16777619u;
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
            int form = draw_form(&h, &last, had, S.cover != 0);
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

static struct { bool open, focus, hovered; char find[64]; } L;

static bool has_words(const char *name, const char *find) {
    for (; *name; name++) {
        int i = 0;
        while (find[i] && name[i] && SDL_tolower(name[i]) == SDL_tolower(find[i])) i++;
        if (!find[i]) return true;
    }
    return !find[0];
}
/* Gives the form that the user selects, or -1. */
static int shape_list(float top, float height, int now) {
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
    bare_column(.id = BARE_ID("swarm_shapes"), .position = BARE_ABSOLUTE, .x = 16, .y = 16 + top, .width = 290, .height = height - 32, .pad = { 12, 12, 12, 12 }, .gap = 10, .radius = 14,
                .color = BARE_RGBA(12, 12, 16, 225)) {
        L.hovered = bare_this().hovered;
        if (L.focus) bare_focus(BARE_ID("swarm_find")), L.focus = false;      /* before the field: Bare drops a focus that comes after it */
        BareState f = bare_input(L.find, sizeof L.find, .id = BARE_ID("swarm_find"), .placeholder = bare_fmt("Search %d shapes", form_count()), .width = BARE_GROW);
        if (f.changed) bare_scroll_to(BARE_ID("swarm_list"), -1, 0, true);
        if (f.submitted) chosen = first_hit;
        bare_column(.id = BARE_ID("swarm_list"), .width = BARE_GROW, .height = BARE_GROW, .scroll = BARE_SCROLL_Y) {
            bare_visible(i, n, 30) {
                if (row[i] < 0) {
                    int first, count, g = -row[i] - 2;
                    bare_row(.id = BARE_IDI("swarm_group", i), .width = BARE_GROW, .height = 30, .pad = { 8, 8, 0, 8 }) { bare_text(g < 0 ? "Swarm" : shapes_group(g, &first, &count), .size = 12.5f, .color = BARE_RGBA(255, 255, 255, 130)); }
                } else bare_row(.id = BARE_IDI("swarm_shape_row", i), .width = BARE_GROW, .height = 30, .align = BARE_CENTER) {
                    const char *name = form_name(row[i]);
                    bool star = user_star(name);
                    if (bare_list_item(name, row[i] == now, .id = BARE_IDI("swarm_shape", row[i]), .height = 30, .width = BARE_GROW).clicked) chosen = row[i];
                    bare_row(.id = BARE_IDI("swarm_star", row[i]), .width = 32, .height = 30, .align = BARE_CENTER, .justify = BARE_CENTER, .radius = 8, .cursor = BARE_CURSOR_HAND, .label = bare_fmt("Star: %s", name),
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

/* ---- the life of the show --------------------------------------------------------------------------------------- */

void show_start(const PlatChar *folder, bool alone, void (*changed)(const Song *s)) {
    char path[4096];
    S.alone = alone, S.changed = changed;
    user_start(folder && plat_utf16_to_utf8(folder, -1, path, sizeof path) > 0 ? path : NULL);
    vis_analyser_reset(&S.an);
    vis_opts_defaults(&S.opt);
}
bool show_copy(ShowCopy *out) {
    memset(out, 0, sizeof *out);
    if (!user_copy(out->settings, out->folder)) return false;
    snprintf(out->title, sizeof out->title, "%s", S.title);
    if (S.form >= 0) snprintf(out->form, sizeof out->form, "%s", form_name(S.form));
    out->seed = Show.seed, out->yaw = S.yaw, out->pitch = S.pitch, out->far = S.far;
    return true;
}
void show_start_copy(const ShowCopy *in) {
    user_start_copy(in->settings, in->folder);
    vis_analyser_reset(&S.an);
    vis_opts_defaults(&S.opt);
    S.video = true, Show.seed = in->seed, S.yaw = in->yaw, S.pitch = in->pitch, S.far = in->far;
    for (int i = form_count() - 1; in->form[0] && S.form < 0 && i >= 0; i--) if (!strcmp(form_name(i), in->form)) S.form = i;
}
void show_end(void) {
    plat_atomic_set(&S.stop, 1);
    if (S.loader) plat_thread_join(S.loader, 120000), plat_thread_free(S.loader), song_free(S.loaded);
    S.loader = NULL, S.loaded = NULL;
    wish_free(S.next);
    S.next = NULL;
    use_song(NULL);
    drop_cover();
    free(S.words);
    S.words = NULL;
    swarm_gpu_free();
    user_end();
    S.playing = NULL, S.cover_id = 0, S.named = S.message_for = 0, Show.n = 0;
    L.open = L.hovered = false;
    panel_show(false);
}

static void say(const char *text) { snprintf(S.message, sizeof S.message, "%s", text), S.message_for = 2; }
int show_mode(void) { return settings_mode_of(&SET); }
void show_set_mode(int mode) { if (mode == MODE_MILD || mode == MODE_INTENSE) settings_mode(&SET, (SettingMode)mode); }
void show_key(ShowKey key) {
    int count = form_count(), now = S.form < 0 ? swarm_gpu_form() : S.form, was = S.form;
    if (now < 0 || now >= count) now = 0;
    switch (key) {
    case SHOW_HELP: S.help = !S.help; break;
    case SHOW_SETTINGS: panel_show(!panel_open()); break;
    case SHOW_SHAPES: L.open = !L.open, L.focus = L.open, L.find[0] = 0; if (!L.open) bare_focus(0); break;
    case SHOW_MODE: show_set_mode(show_mode() == MODE_INTENSE ? MODE_MILD : MODE_INTENSE), say(show_mode() == MODE_MILD ? "Mild" : "Intense"); break;
    case SHOW_AUTO: S.form = -1, SET.color_theme = 0, S.yaw = S.pitch = 0, S.far = 1; break;
    case SHOW_COLORS: {
        int next = SET.color_theme < 0.5f ? S.plan_skin + 2 : (int)SET.color_theme + 1;
        SET.color_theme = (float)(next == SWARM_SKINS - 1 && !S.have_colours ? next + 1 : next > SWARM_SKINS ? 1 : next);
        say(SKIN_NAMES[(int)SET.color_theme - 1]);
        break;
    }
    case SHOW_NEXT: S.form = (now + 1) % count; break;
    case SHOW_BACK: S.form = (now + count - 1) % count; break;
    case SHOW_NEW: Show.seed++, Show.n = 0, S.form = -1, S.named = 2.5f; break;
    case SHOW_COUNT: SET.particles = (float)(((int)SET.particles + 1) % 4), say(COUNTS[(int)SET.particles]); break;
    case SHOW_UNDO: user_undo(); break;
    default: break;
    }
    if (S.form != was) S.named = 2.5f;
    bare_wake();
}
void show_form(const char *name) {
    if (!name[strspn(name, "0123456789")]) { int f = atoi(name); if (f >= 0 && f < form_count()) S.form = f, S.named = 2.5f; return; }
    snprintf(S.want_shape, sizeof S.want_shape, "%s", name), S.look_again = true;
}
bool show_escape(void) {                        /* a field takes the press of the key for itself, so look at the key */
    bool down = bare_key_down(BARE_KEY_ESCAPE), now = down && !S.escape;
    S.escape = down;
    return now;
}
bool show_close(void) {
    if (L.open) L.open = false;
    else if (panel_open()) panel_show(false);
    else if (S.help) S.help = false;
    else return false;
    bare_focus(0);
    bare_wake();
    return true;
}
bool show_drop(const char *path) {
    const char *shape = user_add_file(path);
    if (shape && *shape) snprintf(S.want_shape, sizeof S.want_shape, "%s", shape);
    return shape != NULL;
}
bool show_dragged(void) { return S.moved_far; }
bool show_hovered(void) { return (L.open && L.hovered) || panel_hovered(); }
bool show_has_panel(void) { return L.open || panel_open(); }
bool show_typing(void) { return (L.open && (L.focus || bare_focused() == BARE_ID("swarm_find"))) || panel_has_text(); }
bool show_has_keys(void) { return panel_has_keys(); }
const char *show_form_now(void) { int f = swarm_gpu_form(); return f >= 0 && f < form_count() ? form_name(f) : ""; }
bool show_moves(const ShowIn *in) { return !in->paused || SET.pause_speed > 0.001f || S.pull != 0 || S.named > 0 || S.message_for > 0; }

/* ---- each frame ------------------------------------------------------------------------------------------------- */

bool show_frame(const ShowIn *in) {
    float dt = in->dt;
    double t = in->t;
    take_song();
    if (user_frame(dt)) {
        Show.n = 0, S.look_again = true;
        if (S.form >= form_count()) S.form = -1;
    }
    if (S.look_again) {
        S.look_again = false;
        for (int i = form_count() - 1; S.want_shape[0] && i >= 0; i--) if (!SDL_strcasecmp(form_name(i), S.want_shape)) S.form = i, S.named = 2.5f, S.want_shape[0] = 0;
    }
    Song *s = S.song;
    bool again = false;
    if (s != S.playing) {
        S.playing = s, S.last_t = t, again = S.alone;
        vis_analyser_reset(&S.an);
        Show.n = 0, S.rules.on = -1;
        if (S.alone) S.plan_form = FORM_NAME;
    }
    const SongRules now_rules = { (int)SET.explode_on, SET.explode_ease, SET.explode_gap, SET.drop_rest, SET.build_kind > 8.5f ? 0 : SET.build_time, SET.build_least, SET.explode_small, SET.explode_large, SET.drop_size };
    if (memcmp(&S.rules, &now_rules, sizeof S.rules)) {
        S.rules = now_rules, Show.n = 0;
        if (s) song_blasts(&s->map, &S.rules);
    }
    const float now_plan[5] = { SET.shape_time, SET.shape_drop, SET.shape_blast, SET.shape_order, SET.shape_stars };
    if (memcmp(S.planned, now_plan, sizeof S.planned) || S.planned_shapes != user_shapes_version()) memcpy(S.planned, now_plan, sizeof S.planned), S.planned_shapes = user_shapes_version(), Show.n = 0;


    if (fabs(t - S.last_t) > 0.5) vis_analyser_reset(&S.an);
    S.last_t = t;
    float speed_dt = dt * SET.move_speed * (in->paused ? SET.pause_speed : 1);                       /* the swarm floats on, slowly */
    S.moved += speed_dt;

    /* The sound now. */
    bool on = !in->paused && (in->samples || (s && s->mono && t < s->map.duration));
    if (on && !in->samples) {
        int first = (int)(t * VIS_RATE) - VIS_FFT_N / 2;
        for (int i = 0; i < VIS_FFT_N; i++) S.samples[i] = first + i >= 0 && first + i < s->n ? s->mono[first + i] : 0;
    }
    vis_analyse(&S.an, !on ? NULL : in->samples ? in->samples : S.samples, VIS_RATE, 64, dt, &S.opt, on, &S.audio);
    float treble = 0;
    for (int i = 42; i < 64; i++) treble += S.audio.level[i] / 22;
    float power = s ? s->map.part[song_part_at(&s->map, t)].power : S.alone ? 0.3f : 0.7f;
    S.loud += ((on ? 0.25f + 0.75f * power : 0.1f) - S.loud) * (1 - expf(-dt * 1.5f));

    /* The plan of the song. */
    float hole = 0, since = 100, force = 0, punch = 0, room = 10;
    double early = t + (double)SET.explode_early;             /* explosions can start before the beat */
    int builds = 0, burst = 0;
    if (s) {
        Piece p = piece_at(s, SET.shape_blast > 0.5f ? early : t);
        S.plan_form = p.form, S.plan_skin = p.skin, S.next_form = piece_at(s, t + 4).form;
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
    } else if (S.alone || !show_loading()) {                  /* in the player, the first form waits for the map */
        double at = S.alone ? bare_time() : t;
        Piece p = piece_at(NULL, at);
        S.plan_form = p.form, S.plan_skin = p.skin, S.next_form = piece_at(NULL, at + 4).form;
    }

    /* The mouse: a drag turns the camera, the right button pulls the particles. */
    BareVec2 m = S.video ? (BareVec2){ in->size.x / 2, in->size.y / 2 } : bare_mouse();
    bool down = in->pressed || in->right;
    if (down && !S.was_pressed) S.pressed_at = m, S.moved_far = false;
    if (down && fabsf(m.x - S.pressed_at.x) + fabsf(m.y - S.pressed_at.y) > 6) S.moved_far = true;
    if (in->pressed && S.was_pressed && (S.alone || S.moved_far)) S.yaw -= (m.x - S.mouse_was.x) * 0.006f, S.pitch += (m.y - S.mouse_was.y) * 0.005f;
    S.was_pressed = down, S.mouse_was = m;
    S.pitch = S.pitch > 1.4f ? 1.4f : S.pitch < -1.4f ? -1.4f : S.pitch;
    if (S.alone && in->hovered) S.far *= expf(bare_wheel().y * 0.0012f);         /* in the player the wheel is the volume */
    S.far = S.far < 0.35f ? 0.35f : S.far > 2.2f ? 2.2f : S.far;
    float want = in->right ? bare_key_down(BARE_KEY_SHIFT) ? -1.6f : 1.0f : 0;
    S.pull += (want - S.pull) * (1 - expf(-dt * 9));
    if (fabsf(S.pull) < 0.01f && want == 0) S.pull = 0;

    float scale = bare_pixel_scale();
    int count = (int)SET.particles, skin = SET.color_theme > 0.5f ? (int)SET.color_theme - 1 : S.plan_skin;
    SwarmIn g = {
        .w = (int)(in->size.x * scale + 0.5f), .h = (int)(in->size.y * scale + 0.5f), .side_x = SIDES[count][0], .side_y = SIDES[count][1],
        .dt = speed_dt, .time = S.moved, .level = S.audio.level, .peak = S.audio.peak, .bass = S.audio.bass, .kick = S.audio.kick, .beat = S.audio.beat,
        .loud = S.loud, .treble = treble, .form = S.form >= 0 ? S.form : S.plan_form, .next = S.form >= 0 ? (S.form + 1) % form_count() : S.next_form, .wait = in->silent, .quick = S.named > 0,
        .build = builds, .burst = burst, .punch = punch, .room = room, .fast = since < 1.5f && force > 0.3f, .again = again,
        .seed = s ? (float)(strlen(s->title) % 17) : 3, .hole = hole, .since = since, .force = force, .yaw = S.yaw, .pitch = S.pitch, .far = S.far,
        .mouse_x = m.x / fmaxf(in->size.x, 1) * 2 - 1, .mouse_y = 1 - m.y / fmaxf(in->size.y, 1) * 2, .pull = S.pull, .skin = skin, .set = &SET,
        .cover_colours = S.have_colours ? (const float (*)[3])S.cover_colours : NULL, .cover = S.cover,
        .words = S.send_words ? (const float (*)[4])S.words : NULL, .nwords = S.nwords };
    S.send_words = false, S.drew = g.form, S.skin = skin;
    if (g.w <= 3 || g.h <= 3) return true;
    BareImage picture = swarm_gpu_frame(&g);
    S.picture = picture != 0;
    if (picture) bare_box(.position = BARE_ABSOLUTE, .x = 0, .y = 0, .width = in->size.x, .height = in->size.y, .image = picture, .passthrough = true);
    return S.picture;
}

void show_panels(const ShowIn *in) {
    BareVec2 size = in->size;
    Song *s = S.song;
    float dt = in->dt;
    if (L.open) {
        int pick = shape_list(in->top, size.y - in->top - in->bottom, S.drew);
        if (pick >= 0) S.form = pick, S.named = 2.5f;
    }
    panel((BareVec2){ size.x - in->side, size.y - in->top - in->bottom }, in->top, S.alone);
    S.hint -= dt, S.message_for -= dt, S.named -= dt;
    float shown = ease(S.hint), low = size.y - 90 - in->bottom;
    const char *said = S.message_for > 0 ? S.message : user_message();
    bool name_it = S.named > 0 && SET.show_names > 0.5f, hint = shown > 0.01f && !in->silent && SET.show_hint > 0.5f, waits = S.alone && (!s || show_loading() || bare_files_over());
    if (S.picture && !waits && !S.help && !said && !name_it && !hint) return;
    bare_column(.position = BARE_ABSOLUTE, .x = 0, .y = S.help ? size.y * 0.5f - 158 : low, .width = size.x, .align = BARE_CENTER, .passthrough = true)
    bare_column(.align = BARE_CENTER, .gap = 6, .pad = { 14, 22, 14, 22 }, .radius = 14, .color = BARE_RGBA(8, 8, 12, S.help ? 190 : 0), .passthrough = true) {
        if (!S.picture) label("Swarm needs a graphics card with compute shaders.", 18, 0.9f);
        else if (said) label(said, 18, 0.9f);
        else if (S.alone && show_loading()) label("Swarm listens to the whole song first...", 18, 0.85f);
        else if (S.help) {
            label(bare_fmt("%s, %s, %s", form_name(S.drew), SKIN_NAMES[S.skin], COUNTS[(int)SET.particles]), 20, 0.95f);
            if (S.alone) {
                label("Drag: turn    Wheel: zoom    Right drag: pull the particles (Shift: push)", 15, 0.8f);
                label(bare_fmt("N and B: next and previous of %d shapes    L: list of shapes    1 to 9: the first shapes", form_count()), 15, 0.8f);
                label("A: the song selects the shapes    R: new shapes for this song    C: colors    P: number of particles", 15, 0.8f);
                label("S: settings    M: Mild or Intense    Ctrl+Z: undo a change of the settings", 15, 0.8f);
                label("Space: pause    Left and Right: 5 seconds    Up and Down: volume    F: full screen", 15, 0.8f);
            } else {
                label("Drag: turn    Right drag: pull the particles (Shift: push)", 15, 0.8f);
                label(bare_fmt("Alt+N and Alt+B: next and previous of %d shapes    Alt+L: list of shapes", form_count()), 15, 0.8f);
                label("Alt+A: the song selects the shapes    Alt+R: new shapes for this song    Alt+C: colors", 15, 0.8f);
                label("Alt+S: settings    Alt+M: Mild or Intense    Alt+Z: undo a change of the settings", 15, 0.8f);
            }
            if (s) label(bare_fmt("%.0f of %.0f seconds    %d parts    %d drops    %d explosions", in->t, s->map.duration, s->map.nparts, s->map.ndrops, s->map.nblasts), 15, 0.6f);
            label(bare_fmt("%.0f frames a second", dt > 0 ? 1 / (double)dt : 0), 15, 0.6f);
        } else if (name_it) label(form_name(S.form >= 0 ? S.form : S.drew), 22, 0.95f * ease(S.named * 2));
        else if (waits) label("Drop a song here. H shows the keys.", 18, 0.85f);
        else label(S.alone ? "S opens the settings. L lists the shapes. H shows the keys. Hold the right mouse button to pull the particles."
                           : "Alt+S opens the settings. Alt+L lists the shapes. Alt+H shows the keys.", 15, 0.7f * shown);
    }
}

void show_stats(void) {
    const Song *s = S.song;
    if (!s) return;
    for (int i = 0; i < s->map.nparts; i++) printf("part %.1f kind %d\n", (double)s->map.part[i].start, s->map.part[i].kind);
    for (int i = 0; i < s->map.ndrops; i++) printf("drop %.2f force %.2f punch %.2f\n", (double)s->map.drop[i].at, (double)s->map.drop[i].force, (double)s->map.drop[i].punch);
    for (int i = 0; i < s->map.nblasts; i++) printf("blast %.2f punch %.2f\n", s->map.blast[i].at, (double)s->map.blast[i].punch);
    for (int i = 0; i < Show.n; i++) printf("piece %.1f %s\n", Show.piece[i].at, form_name(Show.piece[i].form));
}
