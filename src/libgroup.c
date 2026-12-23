/* libgroup.c: see libgroup.h. */
#include "libgroup.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util.h"
#include "plat/plat_text.h"

/* ---- items ---- */

static const char *put(char **at, const char *s) {
    size_t n = strlen(s) + 1;
    char *to = *at;
    memcpy(to, s, n);
    *at += n;
    return to;
}

LibItem *lib_item_new(const wchar_t *path, int root, bool song, uint64_t size, uint64_t mtime, uint32_t attrs,
                      const LibTags *tags, int64_t length_ms, bool read) {
    size_t n = wcslen(path);
    if (root < 0 || (size_t)root >= n || n > 4096) return NULL;
    const wchar_t *below = path + root + (plat_is_sep(path[root]) ? 1 : 0);
    char *rel = u8_dup_w(below);
    if (!rel) return NULL;
    LibVideoName v = { 0 };
    LibSongName s = { 0 };
    LibTags t = { 0 };
    int tagged = 0;
    if (song) {
        libname_song(rel, &s);
        if (tags) t = *tags;
        tagged = (t.title[0] ? LIB_T_TITLE : 0) | (t.artist[0] ? LIB_T_ARTIST : 0) | (t.album_artist[0] ? LIB_T_ALBUM_ARTIST : 0) |
                 (t.album[0] ? LIB_T_ALBUM : 0) | (t.year ? LIB_T_YEAR : 0) | (t.disc ? LIB_T_DISC : 0) | (t.track ? LIB_T_TRACK : 0);
        if (!t.title[0]) memcpy(t.title, s.title, sizeof t.title);
        /* a file with some tags and no artist: the folder can still tell it */
        if (!t.artist[0] && !t.album_artist[0]) memcpy(t.artist, s.artist, sizeof t.artist);
        if (!t.album[0]) memcpy(t.album, s.album, sizeof t.album);
        if (!t.disc) t.disc = s.disc;
        if (!t.track) t.track = s.track;
    } else if (!libname_video(rel, &v)) {
        free(rel);
        return NULL;
    }
    free(rel);
    const char *title = song ? t.title : v.title;
    size_t text = strlen(title) + strlen(v.part) + strlen(t.artist) + strlen(t.album_artist) + strlen(t.album) + 5;
    LibItem *it = calloc(1, sizeof *it + (n + 1) * sizeof(wchar_t) + text);
    if (!it) return NULL;
    it->refs = 1;
    it->song = song, it->read = read, it->tagged = (uint8_t)tagged, it->kind = (uint8_t)v.kind;
    it->attrs = attrs, it->size = size, it->mtime = mtime, it->length_ms = length_ms;
    it->year = song ? t.year : v.year;
    it->season = v.season, it->episode = v.episode, it->episode_to = v.episode_to;
    it->disc = t.disc, it->track = t.track;
    it->root = root;
    memcpy(it->path, path, (n + 1) * sizeof(wchar_t));
    char *at = (char *)(it->path + n + 1);
    it->title = put(&at, title);
    it->part = put(&at, v.part);
    it->artist = put(&at, t.artist);
    it->album_artist = put(&at, t.album_artist);
    it->album = put(&at, t.album);
    return it;
}

LibItem *lib_item_keep(LibItem *it) { if (it) plat_atomic_inc(&it->refs); return it; }
void lib_item_drop(LibItem *it) { if (it && plat_atomic_dec(&it->refs) == 0) free(it); }

void lib_item_tags(const LibItem *it, LibTags *out) {
    memset(out, 0, sizeof *out);
    if (it->tagged & LIB_T_TITLE) snprintf(out->title, sizeof out->title, "%s", it->title);
    if (it->tagged & LIB_T_ARTIST) snprintf(out->artist, sizeof out->artist, "%s", it->artist);
    if (it->tagged & LIB_T_ALBUM_ARTIST) snprintf(out->album_artist, sizeof out->album_artist, "%s", it->album_artist);
    if (it->tagged & LIB_T_ALBUM) snprintf(out->album, sizeof out->album, "%s", it->album);
    if (it->tagged & LIB_T_YEAR) out->year = it->year;
    if (it->tagged & LIB_T_DISC) out->disc = it->disc;
    if (it->tagged & LIB_T_TRACK) out->track = it->track;
}

/* ---- keys ----
 * A row is an item with the keys that sort it. a and b are libname_key texts (the series; the artist and the album), and sort is
 * the key of the title in the order of the user ("2" before "10"). All are in one block of text. */

typedef struct Row {
    const LibItem *it;
    const char *a, *b, *name;           /* name: the artist as the user reads it */
    const uint8_t *sort;
    int nsort, year;
} Row;

typedef struct Text { char *mem; size_t n, cap; struct Text *next; } Text;   /* blocks that never move */

static void *text_take(Text **t, size_t n) {
    if (!*t || (*t)->n + n > (*t)->cap) {
        size_t cap = n > 1u << 18 ? n : 1u << 18;
        Text *b = malloc(sizeof *b);
        if (!b) return NULL;
        *b = (Text){ malloc(cap), 0, cap, *t };
        if (!b->mem) { free(b); return NULL; }
        *t = b;
    }
    void *p = (*t)->mem + (*t)->n;
    (*t)->n += n;
    return p;
}

static void text_free(Text *t) {
    while (t) { Text *next = t->next; free(t->mem); free(t); t = next; }
}

static const char *key_of(Text **t, const char *name) {
    char k[LIBNAME_MAX * 2];
    libname_key(name, k, sizeof k);
    size_t n = strlen(k) + 1;
    char *p = text_take(t, n);
    return p ? memcpy(p, k, n) : "";
}

/* The order of the user for a title without its first "the". */
static void sort_of(Text **t, Row *r, const char *name) {
    char k[LIBNAME_MAX * 2];
    wchar_t w[LIBNAME_MAX * 2];
    uint8_t s[LIBNAME_MAX * 8];
    libname_key(name, k, sizeof k);
    int n = w_from_u8(w, countof(w), k, -1);
    r->nsort = n > 0 ? plat_sort_key(w, (int)wcslen(w), s, sizeof s) : 0;
    uint8_t *p = text_take(t, (size_t)r->nsort + 1);
    if (!p) { r->nsort = 0; r->sort = (const uint8_t *)""; return; }
    memcpy(p, s, (size_t)r->nsort);
    r->sort = p;
}

static int by_sort(const Row *x, const Row *y) {
    int n = x->nsort < y->nsort ? x->nsort : y->nsort, c = memcmp(x->sort, y->sort, (size_t)n);
    return c ? c : x->nsort - y->nsort;
}
static int num(int64_t x, int64_t y) { return x < y ? -1 : x > y; }
/* 0 (not known) comes last. */
static int num0(int x, int y) { return x == y ? 0 : !x ? 1 : !y ? -1 : num(x, y); }
static int by_path(const Row *x, const Row *y) { return wcscmp(x->it->path, y->it->path); }

static int cmp_title(const void *a, const void *b) {
    const Row *x = a, *y = b;
    int c = by_sort(x, y);
    if (!c) c = num(x->it->year, y->it->year);
    return c ? c : by_path(x, y);
}

/* ---- series ---- */

static int cmp_series_year(const void *a, const void *b) {
    const Row *x = a, *y = b;
    int c = strcmp(x->a, y->a);
    return c ? c : num(x->year, y->year);
}

static int cmp_episode(const void *a, const void *b) {
    const Row *x = a, *y = b;
    int c = by_sort(x, y);
    if (!c) c = strcmp(x->a, y->a);
    if (!c) c = num(x->year, y->year);
    if (!c) c = num0(x->it->season, y->it->season);    /* Specials (0) come after the seasons */
    if (!c) c = num0(x->it->episode, y->it->episode);
    return c ? c : by_path(x, y);
}

/* Two series can have one name and different years. A file without a year goes with the only year of its name. */
static void settle_years(Row *r, int n) {
    qsort(r, (size_t)n, sizeof *r, cmp_series_year);
    for (int i = 0, j; i < n; i = j) {
        int year = 0;
        bool many = false;
        for (j = i; j < n && !strcmp(r[i].a, r[j].a); j++) {
            if (r[j].year && year && r[j].year != year) many = true;
            if (r[j].year) year = r[j].year;
        }
        if (!many) for (int k = i; k < j; k++) r[k].year = year;
    }
}

/* The spelling that most files use: "Night Desk" and "night.desk" are one series. */
static const char *best_name(const Row *r, int n, const char *(*of)(const Row *)) {
    const char *best = of(r);
    int most = 0;
    for (int i = 0; i < n && i < 64; i++) {
        int same = 0;
        for (int k = 0; k < n && k < 64; k++) same += !strcmp(of(&r[i]), of(&r[k]));
        if (same > most) most = same, best = of(&r[i]);
    }
    return best;
}
static const char *series_name(const Row *r) { return r->it->title; }
static const char *album_name(const Row *r) { return r->it->album; }
static const char *artist_name(const Row *r) { return r->name; }

static bool make_series(LibSnap *s, Row *r, int n) {
    settle_years(r, n);
    qsort(r, (size_t)n, sizeof *r, cmp_episode);
    s->series = calloc((size_t)n + 1, sizeof *s->series);
    s->seasons = calloc((size_t)n + 1, sizeof *s->seasons);
    if (!s->series || !s->seasons) return false;
    for (int i = 0; i < n; i++) {
        const LibItem *it = r[i].it;
        bool first = !i || strcmp(r[i].a, r[i - 1].a) || r[i].year != r[i - 1].year;
        if (first) s->series[s->series_count++] = (LibSeries){ .year = r[i].year, .first_season = s->season_count, .first = i };
        LibSeries *g = &s->series[s->series_count - 1];
        if (first || it->season != r[i - 1].it->season) {
            s->seasons[s->season_count++] = (LibSeason){ it->season, i, 0 };
            g->seasons++;
        }
        s->seasons[s->season_count - 1].count++;
        g->count++;
        if (it->mtime > g->newest) g->newest = it->mtime;
        s->episodes[i] = it;
    }
    s->episode_count = n;
    for (int i = 0; i < s->series_count; i++) s->series[i].title = best_name(r + s->series[i].first, s->series[i].count, series_name);
    return true;
}

/* ---- music ---- */

/* The first artist: "Ines Falk; Marrow Lane" and "Ines Falk feat. Marrow Lane" are songs of Ines Falk. */
static const char *lead_artist(Text **t, const char *artist) {
    static const char *const cuts[] = { "; ", " feat. ", " feat ", " ft. ", " ft ", " featuring ", " (feat" };
    int len = (int)strlen(artist), cut = len;
    for (int i = 1; i < len; i++)
        for (int k = 0; k < countof(cuts); k++)
            if (i < cut && (artist[i] == ' ' || artist[i] == ';') && u8_starts_with_ci(artist + i, cuts[k])) cut = i;
    if (cut == len) return artist;
    char *p = text_take(t, (size_t)cut + 1);
    if (!p) return artist;
    memcpy(p, artist, (size_t)cut);
    p[cut] = 0;
    return p;
}

/* The folder of an album: the parent folder, or the folder above it when the parent is "CD 2" or "Disc 1". */
static int album_folder(const wchar_t *path) {
    int n = (int)wcslen(path);
    for (int turn = 0; turn < 2; turn++) {
        while (n > 0 && !plat_is_sep(path[n - 1])) n--;
        if (n > 0) n--;
        int from = n;
        while (from > 0 && !plat_is_sep(path[from - 1])) from--;
        const wchar_t *f = path + from;
        int k = !_wcsnicmp(f, L"cd", 2) ? 2 : !_wcsnicmp(f, L"disc", 4) || !_wcsnicmp(f, L"disk", 4) ? 4 : 0;
        while (k && (f[k] == L' ' || f[k] == L'-' || f[k] == L'_')) k++;
        if (!k || f[k] < L'0' || f[k] > L'9' || from + k + 3 < n) break;
    }
    return n;
}

static int cmp_folder(const LibItem *x, const LibItem *y) {
    int a = album_folder(x->path), b = album_folder(y->path);
    int c = wcsncmp(x->path, y->path, (size_t)(a < b ? a : b));
    return c ? c : num(a, b);
}

/* Songs of one album without an album artist, together. */
static int cmp_loose(const void *a, const void *b) {
    const Row *x = a, *y = b;
    int c = strcmp(x->b, y->b);
    if (!c) c = num(x->it->album_artist[0] != 0, y->it->album_artist[0] != 0);
    if (!c) c = cmp_folder(x->it, y->it);
    return c;
}

static int cmp_song(const void *a, const void *b) {
    const Row *x = a, *y = b;
    int c = strcmp(x->a, y->a);
    if (!c) c = strcmp(x->b, y->b);
    if (!c) c = num(x->it->disc, y->it->disc);
    if (!c) c = num0(x->it->track, y->it->track);
    if (!c) c = by_sort(x, y);
    return c ? c : by_path(x, y);
}

typedef struct AlbumRow { LibAlbum al; Row *first; Row artist, title; } AlbumRow;

static int cmp_album(const void *a, const void *b) {
    const AlbumRow *x = a, *y = b;
    int c = num(!x->artist.name[0], !y->artist.name[0]);   /* "Unknown artist" comes last */
    if (!c) c = by_sort(&x->artist, &y->artist);
    if (!c) c = strcmp(x->artist.a, y->artist.a);
    if (!c) c = num(!x->al.title[0], !y->al.title[0]);     /* songs without an album come last */
    if (!c) c = num0(x->al.year, y->al.year);
    return c ? c : by_sort(&x->title, &y->title);
}

static bool make_music(LibSnap *s, Row *r, int n, Text **t) {
    for (int i = 0; i < n; i++) {
        const LibItem *it = r[i].it;
        r[i].name = it->album_artist[0] ? it->album_artist : lead_artist(t, it->artist);
        r[i].a = key_of(t, r[i].name);
        r[i].b = key_of(t, it->album);
        sort_of(t, &r[i], it->title);
    }
    /* An album in one folder with songs of different artists, and no album artist, belongs to all of them. */
    qsort(r, (size_t)n, sizeof *r, cmp_loose);
    for (int i = 0, j; i < n; i = j) {
        bool many = false;
        for (j = i; j < n && (j == i || !cmp_loose(&r[i], &r[j])); j++) many |= strcmp(r[i].a, r[j].a) != 0;
        if (!many || r[i].it->album_artist[0] || !r[i].b[0]) continue;
        for (int k = i; k < j; k++) r[k].name = "Various artists", r[k].a = "various artists";
    }
    qsort(r, (size_t)n, sizeof *r, cmp_song);
    for (int i = 0, j; i < n; i = j) {                  /* one spelling for each artist */
        for (j = i + 1; j < n && !strcmp(r[i].a, r[j].a); j++) {}
        const char *name = best_name(r + i, j - i, artist_name);
        for (int k = i; k < j; k++) r[k].name = name;
    }
    AlbumRow *al = calloc((size_t)n + 1, sizeof *al);
    s->albums = calloc((size_t)n + 1, sizeof *s->albums);
    s->artists = calloc((size_t)n + 1, sizeof *s->artists);
    bool ok = al && s->albums && s->artists;
    int na = 0;
    for (int i = 0; ok && i < n; i++) {
        if (!i || strcmp(r[i].a, r[i - 1].a) || strcmp(r[i].b, r[i - 1].b)) al[na++].first = &r[i];
        LibAlbum *g = &al[na - 1].al;
        const LibItem *it = r[i].it;
        g->count++;
        if (it->length_ms > 0) g->length_ms += it->length_ms;
        if (it->year && (!g->year || it->year < g->year)) g->year = it->year;
        if (it->mtime > g->newest) g->newest = it->mtime;
    }
    for (int i = 0; ok && i < na; i++) {
        al[i].al.title = best_name(al[i].first, al[i].al.count, album_name);
        al[i].artist.name = al[i].first->name;
        al[i].artist.a = al[i].first->a;
        sort_of(t, &al[i].artist, al[i].artist.name);
        sort_of(t, &al[i].title, al[i].al.title);
    }
    if (ok) qsort(al, (size_t)na, sizeof *al, cmp_album);
    for (int i = 0; ok && i < na; i++) {
        LibAlbum *g = &s->albums[i];
        *g = al[i].al;
        g->first = s->song_count;
        for (int k = 0; k < g->count; k++) s->songs[s->song_count++] = al[i].first[k].it;
        if (!i || strcmp(al[i].artist.a, al[i - 1].artist.a)) {
            size_t len = strlen(al[i].artist.name) + 1;     /* the name can be in the temporary text */
            char *name = malloc(len);
            if (!name) { ok = false; break; }
            s->artists[s->artist_count++] = (LibArtist){ .name = memcpy(name, al[i].artist.name, len), .first_album = i };
        }
        LibArtist *ar = &s->artists[s->artist_count - 1];
        g->artist = ar->name;
        ar->albums++;
        ar->songs += g->count;
        if (g->newest > ar->newest) ar->newest = g->newest;
    }
    s->album_count = ok ? na : 0;
    free(al);
    return ok;
}

/* ---- newest first ---- */

typedef struct Age { uint64_t t; int i; } Age;
static int cmp_age(const void *a, const void *b) {
    const Age *x = a, *y = b;
    return x->t > y->t ? -1 : x->t < y->t ? 1 : num(x->i, y->i);
}

static int *newest(const Age *age, int n) {
    int *out = malloc(((size_t)n + 1) * sizeof *out);
    if (out) for (int i = 0; i < n; i++) out[i] = age[i].i;
    return out;
}

static bool make_ages(LibSnap *s, int max) {
    Age *age = malloc(((size_t)max + 1) * sizeof *age);
    if (!age) return false;
#define AGES(out, count, time) do { \
        for (int i = 0; i < (count); i++) age[i] = (Age){ (time), i }; \
        qsort(age, (size_t)(count), sizeof *age, cmp_age); \
        (out) = newest(age, (count)); } while (0)
    AGES(s->films_new, s->film_count, s->films[i]->mtime);
    AGES(s->clips_new, s->clip_count, s->clips[i]->mtime);
    AGES(s->series_new, s->series_count, s->series[i].newest);
    AGES(s->artists_new, s->artist_count, s->artists[i].newest);
#undef AGES
    free(age);
    return s->films_new && s->clips_new && s->series_new && s->artists_new;
}

/* ---- the snapshot ---- */

/* A year in the name makes a film. A release tag does too, but not for a clip of some minutes. A plain name needs the length. */
static bool is_film(const LibItem *it) {
    if (it->year) return true;
    return it->kind == LIB_FILM ? it->length_ms <= 0 || it->length_ms >= LIB_FILM_MS : it->length_ms >= LIB_FILM_MS;
}

LibSnap *lib_snap_new(LibItem *const *items, int n) {
    LibSnap *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    s->refs = 1;
    size_t cap = (size_t)n + 1;
    Text *t = NULL;
    Row *r = calloc(cap, sizeof *r);
    s->items = calloc(cap, sizeof *s->items);
    s->films = calloc(cap, sizeof *s->films);
    s->clips = calloc(cap, sizeof *s->clips);
    s->episodes = calloc(cap, sizeof *s->episodes);
    s->songs = calloc(cap, sizeof *s->songs);
    bool ok = r && s->items && s->films && s->clips && s->episodes && s->songs;
    if (ok) {
        for (int i = 0; i < n; i++) s->items[i] = lib_item_keep(items[i]);
        s->count = n;
        int k = 0;
        for (int i = 0; i < n; i++) {
            if (items[i]->song || items[i]->kind == LIB_EPISODE) continue;
            r[k] = (Row){ .it = items[i] };
            sort_of(&t, &r[k++], items[i]->title);
        }
        qsort(r, (size_t)k, sizeof *r, cmp_title);
        for (int i = 0; i < k; i++) {
            if (is_film(r[i].it)) s->films[s->film_count++] = r[i].it;
            else s->clips[s->clip_count++] = r[i].it;
        }
        k = 0;
        for (int i = 0; i < n; i++) {
            if (items[i]->song || items[i]->kind != LIB_EPISODE) continue;
            r[k] = (Row){ .it = items[i], .year = items[i]->year, .a = key_of(&t, items[i]->title) };
            sort_of(&t, &r[k++], items[i]->title);
        }
        ok = make_series(s, r, k);
        k = 0;
        for (int i = 0; i < n; i++)
            if (items[i]->song) r[k++] = (Row){ .it = items[i] };
        ok = ok && make_music(s, r, k, &t) && make_ages(s, n);
    }
    text_free(t);
    free(r);
    if (!ok) { lib_snap_drop(s); return NULL; }
    return s;
}

LibSnap *lib_snap_keep(LibSnap *s) { if (s) plat_atomic_inc(&s->refs); return s; }

void lib_snap_drop(LibSnap *s) {
    if (!s || plat_atomic_dec(&s->refs) != 0) return;
    for (int i = 0; i < s->count; i++) lib_item_drop(s->items[i]);
    for (int i = 0; i < s->artist_count; i++) free((char *)s->artists[i].name);
    free(s->items); free(s->films); free(s->clips); free(s->episodes); free(s->songs);
    free(s->series); free(s->seasons); free(s->albums); free(s->artists);
    free(s->films_new); free(s->clips_new); free(s->series_new); free(s->artists_new);
    free(s);
}
