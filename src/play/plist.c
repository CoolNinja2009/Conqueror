/* plist.c: see plist.h. */
#include "plist.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "libname.h"
#include "../plat/plat_paths.h"
#include "../plat/plat_text.h"

/* ---- the kinds ---- */

/* the same songs as player_is_audio (player.c), and the videos that mpv can play */
static const char *const song_exts[] = { "mp3", "m4a", "m4b", "aac", "flac", "wav", "ogg", "oga", "opus", "wma", "aif", "aiff", "alac",
                                         "ape", "wv", "mka", "ac3", "dts", "mp2", "amr", "tta", "mpc", "dsf", "dff" };
static const char *const video_exts[] = { "mp4", "m4v", "mkv", "mov", "webm", "avi", "wmv", "mpg", "mpeg", "ts", "m2ts", "mts", "3gp",
                                          "3g2", "flv", "ogv", "vob", "rm", "rmvb", "asf", "divx", "mxf", "f4v" };

static const bool windows_paths = PLAT_SEPC != '/';

static bool is_address(const char *s) { return strstr(s, "://") != NULL; }

static const char *leaf(const char *path) {
    const char *s = path;
    for (const char *p = path; *p; p++)
        if (*p == '/' || (*p == '\\' && windows_paths)) s = p + 1;
    return s;
}

PlistKind plist_kind(const char *path) {
    char ext[12];
    const char *name = leaf(path), *dot = strrchr(name, '.');
    if (!dot) return PLIST_OTHER;
    size_t n = 0;
    for (const char *p = dot + 1; *p && *p != '?' && *p != '#'; p++) {
        if (n + 1 >= sizeof ext) return PLIST_OTHER;
        ext[n++] = (char)tolower((unsigned char)*p);
    }
    ext[n] = 0;
    for (size_t i = 0; i < sizeof song_exts / sizeof *song_exts; i++)
        if (!strcmp(ext, song_exts[i])) return PLIST_SONG;
    for (size_t i = 0; i < sizeof video_exts / sizeof *video_exts; i++)
        if (!strcmp(ext, video_exts[i])) return PLIST_VIDEO;
    return PLIST_OTHER;
}

/* Cuts at a full character. */
static void put(char *out, size_t cap, const char *s, size_t n) {
    if (!cap) return;
    if (n >= cap) {
        n = cap - 1;
        while (n && ((unsigned char)s[n] & 0xC0) == 0x80) n--;
    }
    memcpy(out, s, n);
    out[n] = 0;
}

void plist_name(const char *path, bool ext, char *out, size_t cap) {
    const char *name = leaf(path), *dot = strrchr(name, '.');
    size_t n = strlen(name);
    if (!ext && dot && dot != name && strlen(dot) <= 6) n = (size_t)(dot - name);
    put(out, cap, name, n);
}

PlistMode plist_mode(const PList *l, PlistMode choice) {
    if (choice != PLIST_AUTO) return choice;
    int songs = 0, videos = 0;
    for (int i = 0; i < l->n; i++) {
        if (l->v[i].kind == PLIST_SONG) songs++;
        else if (l->v[i].kind == PLIST_VIDEO) videos++;
    }
    if (songs != videos) return songs > videos ? PLIST_MUSIC : PLIST_VIDEOS;
    return l->at >= 0 && l->at < l->n && l->v[l->at].kind == PLIST_SONG ? PLIST_MUSIC : PLIST_VIDEOS;
}

/* ---- the list ---- */

static char *dup(const char *s) {
    size_t n = strlen(s ? s : "") + 1;
    char *d = malloc(n);
    if (d) memcpy(d, s ? s : "", n);
    return d;
}

static void item_free(PlistItem *it) {
    free(it->path);
    free(it->title);
    free(it->artist);
    free(it->album);
    free(it->album_artist);
    free(it->genre);
}

void plist_free(PList *l) {
    for (int i = 0; i < l->n; i++) item_free(&l->v[i]);
    free(l->v);
    *l = (PList){ .at = -1 };
}

void plist_set(char **field, const char *text) {
    char *d = dup(text);
    if (!d) return;
    free(*field);
    *field = d;
}

PlistItem *plist_insert(PList *l, int index, const char *path) {
    if (l->n == l->cap) {
        int cap = l->cap ? l->cap * 2 : 64;
        PlistItem *v = realloc(l->v, sizeof *v * (size_t)cap);
        if (!v) return NULL;
        l->v = v;
        l->cap = cap;
    }
    PlistItem it = { .path = dup(path), .title = dup(""), .artist = dup(""), .album = dup(""), .album_artist = dup(""), .genre = dup("") };
    if (!it.path || !it.title || !it.artist || !it.album || !it.album_artist || !it.genre) { item_free(&it); return NULL; }
    if (index < 0 || index > l->n) index = l->n;
    it.kind = plist_kind(path);
    /* the place without shuffle: between the item before it and the next one of that order */
    if (index == l->n || index == 0) {
        double edge = index ? -INFINITY : INFINITY;
        for (int i = 0; i < l->n; i++) edge = index ? fmax(edge, l->v[i].order) : fmin(edge, l->v[i].order);
        it.order = !l->n ? 0 : index ? floor(edge) + 1 : ceil(edge) - 1;
    } else {
        double before = l->v[index - 1].order, after = INFINITY;
        for (int i = 0; i < l->n; i++)
            if (l->v[i].order > before && l->v[i].order < after) after = l->v[i].order;
        it.order = isinf(after) ? before + 1 : (before + after) / 2;
    }
    memmove(l->v + index + 1, l->v + index, sizeof *l->v * (size_t)(l->n - index));
    l->v[index] = it;
    l->n++;
    if (l->at >= index) l->at++;
    return &l->v[index];
}

void plist_remove(PList *l, int index) {
    if (index < 0 || index >= l->n) return;
    item_free(&l->v[index]);
    l->n--;
    memmove(l->v + index, l->v + index + 1, sizeof *l->v * (size_t)(l->n - index));
    if (l->at == index) l->at = -1;
    else if (l->at > index) l->at--;
}

int plist_undouble(PList *l, int index) {
    int again = 0;
    if (l->n > 4000) return index;   /* each file is compared with all before it */
    for (int i = 0; i < l->n; i++) {
        int before = 0;
        for (int k = 0; k < i; k++) before += !strcmp(l->v[k].path, l->v[i].path);
        if (before > 1) return index;
        again += before;
    }
    int once = l->n - again;
    if (once < 5 || again * 10 < (once - 1) * 9) return index;
    for (int i = l->n - 1; i > 0; i--)
        for (int k = 0; k < i; k++)
            if (!strcmp(l->v[k].path, l->v[i].path)) {
                plist_remove(l, i);
                if (index == i) index = k;
                else if (index > i) index--;
                break;
            }
    return index;
}

void plist_move(PList *l, int from, int to) {
    if (from < 0 || from >= l->n || to < 0 || to >= l->n || from == to) return;
    PlistItem it = l->v[from];
    if (from < to) memmove(l->v + from, l->v + from + 1, sizeof it * (size_t)(to - from));
    else memmove(l->v + to + 1, l->v + to, sizeof it * (size_t)(from - to));
    l->v[to] = it;
    if (l->at == from) l->at = to;
    else if (from < l->at && to >= l->at) l->at--;
    else if (from > l->at && to <= l->at) l->at++;
}

int plist_next_place(const PList *l) {
    int i = l->at + 1;
    while (i < l->n && l->v[i].next) i++;
    return i;
}

typedef struct Key { double order; int index; } Key;

static int by_order(const void *a, const void *b) {
    const Key *x = a, *y = b;
    return x->order < y->order ? -1 : x->order > y->order ? 1 : x->index - y->index;
}

void plist_unshuffled(const PList *l, int *out) {
    Key *k = malloc(sizeof *k * (size_t)(l->n ? l->n : 1));
    for (int i = 0; i < l->n; i++) {
        out[i] = i;
        if (k) k[i] = (Key){ l->v[i].order, i };
    }
    if (!k) return;
    qsort(k, (size_t)l->n, sizeof *k, by_order);
    for (int i = 0; i < l->n; i++) out[i] = k[i].index;
    free(k);
}

void plist_number(PList *l) {
    for (int i = 0; i < l->n; i++) l->v[i].order = i;
}

int plist_steps(const int *want, int n, PlistStep *steps) {
    /* now: the items in their order while the moves run. An item that is before its place has moved, so a search starts at i. */
    int *now = malloc(sizeof *now * (size_t)(n ? n : 1)), count = 0;
    if (!now) return -1;
    for (int i = 0; i < n; i++) now[i] = i;
    for (int i = 0; i < n; i++) {
        if (now[i] == want[i]) continue;
        int j = i + 1;
        while (j < n && now[j] != want[i]) j++;
        if (j == n) break;   /* want is not an order of 0..n-1 */
        memmove(now + i + 1, now + i, sizeof *now * (size_t)(j - i));
        now[i] = want[i];
        steps[count++] = (PlistStep){ j, i };
    }
    free(now);
    return count;
}

/* ---- episodes ---- */

static bool episode(const char *path, LibVideoName *v) {
    if (is_address(path) || !libname_video(path, v)) return false;
    return v->kind == LIB_EPISODE && v->episode > 0;
}

int plist_episode(const PList *l, int from, int dir) {
    if (from < 0 || from >= l->n || !dir) return -1;
    int near = from + (dir > 0 ? 1 : -1);
    if (near < 0 || near >= l->n) near = -1;
    LibVideoName a, b;
    if (!episode(l->v[from].path, &a)) return near;
    char key[LIBNAME_MAX * 2], other[LIBNAME_MAX * 2];
    libname_key(a.title, key, sizeof key);
    int best = -1, best_rank = 0, rank = a.season * 10000 + (dir > 0 && a.episode_to > a.episode ? a.episode_to : a.episode);
    bool series = false;
    for (int i = 0; i < l->n; i++) {
        if (i == from || !episode(l->v[i].path, &b)) continue;
        libname_key(b.title, other, sizeof other);
        if (strcmp(key, other)) continue;
        series = true;
        int r = b.season * 10000 + b.episode;
        if (dir > 0 ? r <= rank : r >= rank) continue;
        if (best < 0 || (dir > 0 ? r < best_rank : r > best_rank)) { best = i; best_rank = r; }
    }
    return series ? best : near;   /* the last episode of a series has no next one in the list */
}

void plist_episode_label(const PlistItem *it, char *out, size_t cap) {
    LibVideoName v;
    out[0] = 0;
    if (it->kind == PLIST_SONG || !episode(it->path, &v)) return;
    int n = v.episode_to > v.episode ? snprintf(out, cap, "S%d E%d\xE2\x80\x93%d", v.season, v.episode, v.episode_to)
                                     : snprintf(out, cap, "S%d E%d", v.season, v.episode);
    if (v.part[0] && n > 0 && (size_t)n < cap) snprintf(out + n, cap - (size_t)n, "  \xC2\xB7  %s", v.part);
}

/* ---- M3U8: the read ---- */

/* Windows-1252 0x80 to 0x9F */
static const unsigned short cp1252[32] = {
    0x20AC, 0x81, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x8D, 0x017D, 0x8F,
    0x90, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x9D, 0x017E, 0x0178 };

static bool is_utf8(const char *s, size_t n) {
    for (size_t i = 0; i < n;) {
        unsigned char c = (unsigned char)s[i];
        int k = c < 0x80 ? 1 : (c >> 5) == 6 && c >= 0xC2 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 && c <= 0xF4 ? 4 : 0;
        if (!k || i + (size_t)k > n) return false;
        for (int j = 1; j < k; j++)
            if (((unsigned char)s[i + (size_t)j] & 0xC0) != 0x80) return false;
        i += (size_t)k;
    }
    return true;
}

static char *to_utf8(const char *s, size_t n) {
    char *d = malloc(n * 3 + 1);
    size_t o = 0;
    if (!d) return NULL;
    for (size_t i = 0; i < n; i++) {
        unsigned c = (unsigned char)s[i];
        if (c >= 0x80 && c < 0xA0) c = cp1252[c - 0x80];
        if (c < 0x80) d[o++] = (char)c;
        else if (c < 0x800) { d[o++] = (char)(0xC0 | c >> 6); d[o++] = (char)(0x80 | (c & 63)); }
        else { d[o++] = (char)(0xE0 | c >> 12); d[o++] = (char)(0x80 | (c >> 6 & 63)); d[o++] = (char)(0x80 | (c & 63)); }
    }
    d[o] = 0;
    return d;
}

bool plist_m3u_is_stream(const char *text, size_t len) {
    static const char mark[] = "#EXT-X-";
    for (size_t i = 0; i + sizeof mark - 1 <= len; i++)
        if ((i == 0 || text[i - 1] == '\n') && !memcmp(text + i, mark, sizeof mark - 1)) return true;
    return false;
}

static int hex(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }

static bool starts(const char *s, const char *with) {   /* ASCII, in any case */
    for (; *with; s++, with++)
        if (tolower((unsigned char)*s) != *with) return false;
    return true;
}

static bool local_absolute(const char *s) {
    if (s[0] == '/' && !windows_paths) return true;
    if ((s[0] == '\\' || s[0] == '/') && s[1] == s[0]) return true;   /* \\server\share */
    return isalpha((unsigned char)s[0]) && s[1] == ':';
}

/* The path of a line of the file, for free(). NULL: not taken. */
static char *entry_path(const char *line, const char *folder) {
    if (starts(line, "http://") || starts(line, "https://")) return dup(line);
    char *s = NULL;
    if (starts(line, "file://")) {   /* file:///C:/Music/a%20b.mp3, file:///home/x, file://server/share */
        const char *p = line + 7;
        bool host = *p != '/';
        s = malloc(strlen(p) + 4);
        if (!s) return NULL;
        size_t o = 0;
        if (host) { s[o++] = '/'; s[o++] = '/'; }
        else if (isalpha((unsigned char)p[1]) && (p[2] == ':' || p[2] == '|')) p++;
        for (; *p; p++) {
            int a = *p == '%' ? hex(p[1]) : -1, b = a >= 0 ? hex(p[2]) : -1;
            if (b >= 0 && a * 16 + b) { s[o++] = (char)(a * 16 + b); p += 2; }
            else s[o++] = *p;
        }
        s[o] = 0;
        if (!is_utf8(s, o)) { free(s); return NULL; }
    } else {
        if (is_address(line)) return NULL;   /* another protocol of mpv (edl://, av://): not from a file */
        s = dup(line);
        if (!s) return NULL;
    }
    if (windows_paths) {
        for (char *p = s; *p; p++)
            if (*p == '/') *p = '\\';
    } else if (!strchr(s, '/')) {   /* a playlist from Windows with relative paths */
        for (char *p = s; *p; p++)
            if (*p == '\\') *p = '/';
    }
    if (local_absolute(s) || !folder || !folder[0]) return s;
    const char *rel = s;
    while (rel[0] == '.' && rel[1] == PLAT_SEPC) rel += 2;
    size_t fn = strlen(folder), rn = strlen(rel);
    if (rel[0] == PLAT_SEPC && isalpha((unsigned char)folder[0]) && folder[1] == ':') fn = 2;   /* \Music\a.mp3: the drive of the file */
    char *full = malloc(fn + rn + 2);
    if (full) {
        memcpy(full, folder, fn);
        size_t o = fn;
        if (rel[0] != PLAT_SEPC && fn && full[fn - 1] != PLAT_SEPC) full[o++] = PLAT_SEPC;
        memcpy(full + o, rel, rn + 1);
    }
    free(s);
    return full;
}

static double value_of(const char *line, const char *key, double def) {
    char k[24];
    snprintf(k, sizeof k, " %s=", key);
    const char *p = strstr(line, k);
    return p ? strtod(p + strlen(k), NULL) : def;
}

int plist_read(PList *l, const char *text, size_t len, const char *folder, PlistFile *extra) {
    PlistFile none, *x = extra ? extra : &none;
    *x = (PlistFile){ .index = -1 };
    if (len >= 3 && !memcmp(text, "\xEF\xBB\xBF", 3)) text += 3, len -= 3;
    const char *nul = memchr(text, 0, len);
    if (nul) len = (size_t)(nul - text);
    char *all = is_utf8(text, len) ? malloc(len + 1) : to_utf8(text, len);
    if (!all) return 0;
    if (is_utf8(text, len)) { memcpy(all, text, len); all[len] = 0; }

    int count = 0;
    char *title = NULL, *artist = NULL, *album = NULL, *genre = NULL;
    double length = 0, order = -1;
    int start = l->n;
    bool orders = false;
    for (char *line = all, *next; line; line = next) {
        next = strpbrk(line, "\r\n");
        if (next) *next++ = 0;
        while (*line == ' ' || *line == '\t') line++;
        size_t n = strlen(line);
        while (n && (line[n - 1] == ' ' || line[n - 1] == '\t')) line[--n] = 0;
        if (!n) continue;
        if (*line == '#') {
            if (starts(line, "#extinf:")) {
                length = fmax(strtod(line + 8, NULL), 0);
                /* the title comes after the first comma that is not in quotes ('#EXTINF:12 a="b, c",Title') */
                bool quote = false;
                char *p = line + 8;
                for (; *p && (*p != ',' || quote); p++)
                    if (*p == '"') quote = !quote;
                char *name = *p ? p + 1 : p, *dash = strstr(name, " - ");
                while (*name == ' ') name++;
                plist_set(&artist, "");
                if (dash && dash > name) { *dash = 0; plist_set(&artist, name); name = dash + 3; }
                plist_set(&title, name);
            } else if (starts(line, "#extalb:")) plist_set(&album, line + 8);
            else if (starts(line, "#extgenre:")) plist_set(&genre, line + 10);
            else if (starts(line, "#conqueror-order:")) order = strtod(line + 17, NULL);
            else if (starts(line, "#conqueror:")) {
                line[10] = ' ';
                x->index = (int)value_of(line, "index", -1);
                x->pos = value_of(line, "pos", 0);
                int m = (int)value_of(line, "mode", 0), r = (int)value_of(line, "repeat", 0), s = (int)value_of(line, "shuffle", 0);
                x->mode = m >= 0 && m <= PLIST_VIDEOS ? (PlistMode)m : PLIST_AUTO;
                x->repeat = r >= 0 && r <= PLIST_REPEAT_ONE ? (PlistRepeat)r : PLIST_REPEAT_OFF;
                x->shuffle = s >= 0 && s <= 3 ? s : 0;
            }
            continue;
        }
        char *path = entry_path(line, folder);
        PlistItem *it = path ? plist_insert(l, l->n, path) : NULL;
        if (it) {
            plist_set(&it->title, title);
            plist_set(&it->artist, artist);
            plist_set(&it->album, album);
            plist_set(&it->genre, genre);
            it->length = length;
            if (order >= 0) { it->order = order; orders = true; }
            count++;
        } else if (x->index > count) x->index--;   /* a line that was not taken */
        free(path);
        free(title), free(artist), free(album), free(genre);
        title = artist = album = genre = NULL;
        length = 0, order = -1;
    }
    free(title), free(artist), free(album), free(genre);
    free(all);
    if (!orders)
        for (int i = start; i < l->n; i++) l->v[i].order = i;
    if (x->index >= count) x->index = -1;
    if (!(x->pos > 0) || !isfinite(x->pos)) x->pos = 0;
    return count;
}

/* ---- M3U8: the write ---- */

typedef struct Buf { char *s; size_t n, cap; bool bad; } Buf;

static void add(Buf *b, const char *s, size_t n) {
    if (b->bad) return;
    if (b->n + n + 1 > b->cap) {
        size_t cap = (b->n + n + 1) * 2 + 256;
        char *d = realloc(b->s, cap);
        if (!d) { b->bad = true; return; }
        b->s = d;
        b->cap = cap;
    }
    memcpy(b->s + b->n, s, n);
    b->s[b->n += n] = 0;
}

/* A tag that was cut in the middle of a character must not stay so: the reader takes the whole list for Windows-1252 then. */
static void tag_line(Buf *b, const char *start, const char *text) {
    add(b, start, strlen(start));
    while (*text) {
        size_t k = 1;
        while (k <= 4 && text[k - 1] && !is_utf8(text, k)) k++;
        if (k > 4 || !text[k - 1]) { text++; continue; }
        add(b, *text == '\n' || *text == '\r' ? " " : text, k);
        text += k;
    }
    add(b, "\n", 1);
}

static void line(Buf *b, const char *start, const char *text) {   /* a line break in a tag must not start a new line */
    add(b, start, strlen(start));
    for (const char *p = text; *p; p++) add(b, *p == '\n' || *p == '\r' ? " " : p, 1);
    add(b, "\n", 1);
}

static bool same_start(const char *path, const char *folder, size_t n) {
    for (size_t i = 0; i < n; i++) {
        char a = path[i], b = folder[i];
        if (windows_paths) { a = (char)tolower((unsigned char)a); b = (char)tolower((unsigned char)b); }
        if (!a || a != b) return false;
    }
    return true;
}

char *plist_write(const PList *l, const char *folder, const PlistFile *extra, size_t *len) {
    Buf b = { 0 };
    char head[160];
    add(&b, "#EXTM3U\n", 8);
    if (extra) {
        snprintf(head, sizeof head, "#CONQUEROR: index=%d pos=%.3f mode=%d repeat=%d shuffle=%d\n", extra->index, extra->pos, (int)extra->mode,
                 (int)extra->repeat, extra->shuffle);
        add(&b, head, strlen(head));
    }
    size_t fn = folder ? strlen(folder) : 0;
    while (fn && folder[fn - 1] == PLAT_SEPC) fn--;
    for (int i = 0; i < l->n; i++) {
        const PlistItem *it = &l->v[i];
        if (strpbrk(it->path, "\r\n")) continue;   /* Linux permits it in a name, and a playlist cannot hold it */
        char name[512], text[1200];
        if (it->title[0]) put(name, sizeof name, it->title, strlen(it->title));
        else plist_name(it->path, false, name, sizeof name);
        snprintf(text, sizeof text, "%.512s%s%s", it->artist, it->artist[0] ? " - " : "", name);
        snprintf(head, sizeof head, "#EXTINF:%d,", it->length > 0 ? (int)(it->length + 0.5) : -1);
        tag_line(&b, head, text);
        if (it->album[0]) tag_line(&b, "#EXTALB:", it->album);
        if (it->genre[0]) tag_line(&b, "#EXTGENRE:", it->genre);
        if (extra && extra->shuffle) {
            snprintf(head, sizeof head, "#CONQUEROR-ORDER:%.6f\n", it->order);
            add(&b, head, strlen(head));
        }
        const char *path = it->path;
        if (fn && same_start(path, folder, fn) && path[fn] == PLAT_SEPC) path += fn + 1;
        if (*path == '#' || *path == ' ') add(&b, ".", 1), add(&b, &(char){ PLAT_SEPC }, 1);   /* not a comment */
        line(&b, "", path);
    }
    if (b.bad) { free(b.s); return NULL; }
    if (len) *len = b.n;
    return b.s;
}
