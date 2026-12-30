/* quick.c: sound and metadata for Quick look (plat_quick.h). libmpv plays the sound. ffprobe and ffmpeg read and write the tags
 * of songs. The EXIF values of a JPEG are read and written here. */
#include "linux.h"

#include <ctype.h>
#include <dlfcn.h>
#include <strings.h>

#include "../plat_quick.h"

/* ---- preview handlers: Linux has none. Conqueror's own previews show the file. ---- */

bool plat_qprev_available(const PlatChar *path) { (void)path; return false; }
bool plat_qprev_open(const PlatChar *path, int x, int y, int w, int h) { (void)path; (void)x; (void)y; (void)w; (void)h; return false; }
void plat_qprev_place(int x, int y, int w, int h, bool shown) { (void)x; (void)y; (void)w; (void)h; (void)shown; }
bool plat_qprev_escape(void) { return false; }
void plat_qprev_close(void) {}

/* ---- the sound player ---- */

typedef struct Mpv Mpv;
enum { MPV_FLAG = 3, MPV_DOUBLE = 5 };
typedef struct MpvEvent { int id, error; uint64_t reply; void *data; } MpvEvent;
static struct {
    void *lib;
    Mpv *(*create)(void);
    int (*init)(Mpv *), (*option)(Mpv *, const char *, const char *), (*command)(Mpv *, const char **), (*set)(Mpv *, const char *, const char *);
    int (*get)(Mpv *, const char *, int, void *);
    void (*end)(Mpv *);
    MpvEvent *(*event)(Mpv *, double);
    Mpv *m;
    bool loaded, failed, ended;
} A;

static bool mpv_ready(void) {
    if (A.lib) return true;
    void *l = dlopen("libmpv.so.2", RTLD_NOW | RTLD_LOCAL);
    if (!l) return false;
#define GET(f, name) (*(void **)&A.f = dlsym(l, name)) != NULL
    if (GET(create, "mpv_create") && GET(init, "mpv_initialize") && GET(option, "mpv_set_option_string") && GET(command, "mpv_command") && GET(set, "mpv_set_property_string") &&
        GET(get, "mpv_get_property") && GET(end, "mpv_terminate_destroy") && GET(event, "mpv_wait_event")) A.lib = l;
    else dlclose(l);
    return A.lib != NULL;
}
void plat_audio_close(void) {
    if (A.m) A.end(A.m);
    A.m = NULL;
    A.loaded = A.failed = A.ended = false;
}
bool plat_audio_open(const PlatChar *path, bool play) {
    plat_audio_close();
    char *p = mpv_ready() ? px_u8(path) : NULL;
    if (!p || !(A.m = A.create())) { free(p); return false; }
    static const char *const o[][2] = { { "config", "no" }, { "vid", "no" }, { "audio-display", "no" }, { "terminal", "no" }, { "keep-open", "yes" }, { "ytdl", "no" }, { "load-scripts", "no" }, { "audio-client-name", "Conqueror" } };
    for (size_t i = 0; i < sizeof o / sizeof o[0]; i++) A.option(A.m, o[i][0], o[i][1]);
    const char *ao = getenv("CONQUEROR_AO");                  /* the tests: "null" */
    if (ao) A.option(A.m, "ao", ao);
    A.option(A.m, "pause", play ? "no" : "yes");
    const char *load[] = { "loadfile", p, NULL };
    bool ok = A.init(A.m) >= 0 && A.command(A.m, load) >= 0;
    free(p);
    if (!ok) plat_audio_close();
    return ok;
}
static void events(void) {
    if (!A.m) return;
    for (MpvEvent *e = A.event(A.m, 0); e && e->id; e = A.event(A.m, 0)) {
        if (e->id == 8) A.loaded = true;                      /* MPV_EVENT_FILE_LOADED */
        if (e->id == 7 && !A.loaded) A.failed = true;         /* MPV_EVENT_END_FILE */
    }
    int end = 0;
    A.ended = A.get(A.m, "eof-reached", MPV_FLAG, &end) >= 0 && end;
}
void plat_audio_play(bool play) {
    if (!A.m) return;
    events();
    if (play && A.ended) plat_audio_seek(0);
    A.set(A.m, "pause", play ? "no" : "yes");
}
void plat_audio_seek(int64_t ms) {
    if (!A.m) return;
    char t[40];
    snprintf(t, sizeof t, "%lld.%03d", (long long)(ms / 1000), (int)(ms % 1000));
    const char *v[] = { "seek", t, "absolute", NULL };
    A.command(A.m, v);
}
PlatAudioState plat_audio_state(void) {
    PlatAudioState s = { 0 };
    if (!A.m) { s.failed = true; return s; }
    events();
    double pos = 0, len = 0;
    int pause = 1;
    A.get(A.m, "time-pos", MPV_DOUBLE, &pos);
    A.get(A.m, "duration", MPV_DOUBLE, &len);
    A.get(A.m, "pause", MPV_FLAG, &pause);
    s.loaded = A.loaded;
    s.failed = A.failed;
    s.playing = A.loaded && !pause && !A.ended;
    s.pos_ms = (int64_t)(pos * 1000);
    s.len_ms = (int64_t)(len * 1000);
    return s;
}

/* ---- metadata ---- */

typedef struct Name { const char *prop, *tag; unsigned exif, xp; } Name;     /* tag: ffmpeg; exif, xp: tags of a JPEG */
static const Name names[] = {
    { "System.Title", "title", 0x010E, 0x9C9B }, { "System.Music.Artist", "artist", 0, 0 }, { "System.Music.AlbumTitle", "album", 0, 0 }, { "System.Music.AlbumArtist", "album_artist", 0, 0 },
    { "System.Media.Year", "date", 0, 0 }, { "System.Music.TrackNumber", "track", 0, 0 }, { "System.Music.Genre", "genre", 0, 0 }, { "System.Keywords", NULL, 0, 0x9C9E },
    { "System.Author", NULL, 0x013B, 0x9C9D }, { "System.Copyright", "copyright", 0x8298, 0 }, { "System.Rating", NULL, 0x4746, 0 }, { "System.Photo.DateTaken", NULL, 0x9003, 0 },
    { "System.Comment", "comment", 0, 0x9C9C }, { "System.Music.Lyrics", "lyrics", 0, 0 } };
enum { NAMES = sizeof names / sizeof names[0], TEXT = 1024 };
struct PlatProps { char *path; bool write, jpeg, song; char value[NAMES][TEXT]; bool changed[NAMES]; };

static int name_of(const char *n) {
    for (int i = 0; i < NAMES; i++) if (!strcmp(names[i].prop, n)) return i;
    return -1;
}

typedef struct Tiff { uint8_t *b; size_t n; bool big; } Tiff;       /* the TIFF block in the APP1 segment */
static unsigned g16(const Tiff *t, size_t o) { return o + 2 > t->n ? 0 : t->big ? (unsigned)(t->b[o] << 8 | t->b[o + 1]) : (unsigned)(t->b[o + 1] << 8 | t->b[o]); }
static uint32_t g32(const Tiff *t, size_t o) { return t->big ? (uint32_t)g16(t, o) << 16 | g16(t, o + 2) : (uint32_t)g16(t, o + 2) << 16 | g16(t, o); }
static void p16(const Tiff *t, uint8_t *o, unsigned v) { o[t->big ? 0 : 1] = (uint8_t)(v >> 8); o[t->big ? 1 : 0] = (uint8_t)v; }
static void p32(const Tiff *t, uint8_t *o, uint32_t v) { p16(t, o + (t->big ? 0 : 2), v >> 16); p16(t, o + (t->big ? 2 : 0), v & 0xFFFF); }

static size_t entry(const Tiff *t, size_t ifd, unsigned tag) {
    unsigned n = ifd ? g16(t, ifd) : 0;
    for (unsigned i = 0; i < n && ifd + 14 + i * 12 <= t->n; i++) if (g16(t, ifd + 2 + i * 12) == tag) return ifd + 2 + i * 12;
    return 0;
}
static const uint8_t *data_of(const Tiff *t, size_t e, size_t *n) {
    static const uint8_t unit[] = { 0, 1, 1, 2, 4, 8, 1, 1, 2, 4, 8, 4, 8 };
    unsigned type = g16(t, e + 2);
    size_t k = (size_t)g32(t, e + 4) * (type < sizeof unit ? unit[type] : 0), o = k <= 4 ? e + 8 : g32(t, e + 8);
    if (!k || k > t->n || o + k > t->n) return NULL;
    *n = k;
    return t->b + o;
}

/* The place of the Exif segment in a JPEG: *at the marker, *len the bytes with the marker. False with *at after the start marker
 * (and after a JFIF segment) when there is none. */
static bool exif_segment(const uint8_t *b, size_t n, size_t *where, size_t *len) {
    *where = 2;
    for (size_t i = 2; i + 4 <= n && b[i] == 0xFF; ) {
        size_t k = ((size_t)b[i + 2] << 8 | b[i + 3]) + 2;
        if (b[i + 1] == 0xDA || k < 4 || i + k > n) break;
        if (b[i + 1] == 0xE1 && k > 18 && !memcmp(b + i + 4, "Exif\0\0", 6)) { *where = i; *len = k; return true; }
        if (b[i + 1] == 0xE0) *where = i + k;
        i += k;
    }
    return false;
}
static uint8_t *slurp(const char *path, size_t *n) {
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    struct stat st;
    uint8_t *b = NULL;
    if (fd < 0) { px_errno(); return NULL; }
    if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 4 && st.st_size < 1 << 30 && (b = malloc((size_t)st.st_size)) != NULL) {
        size_t k = 0;
        for (ssize_t r; k < (size_t)st.st_size && (r = read(fd, b + k, (size_t)st.st_size - k)) > 0; ) k += (size_t)r;
        *n = k;
    }
    close(fd);
    return b;
}

static void trim(char *s) {
    size_t n = strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\n' || s[n - 1] == '\r')) s[--n] = 0;
}
static void read_exif(PlatProps *p, const Tiff *t) {
    size_t ifd = g32(t, 4), e = entry(t, ifd, 0x8769), sub = e ? g32(t, e + 8) : 0, n;
    for (int i = 0; i < NAMES; i++) {
        const uint8_t *d;
        char *out = p->value[i];
        if (names[i].xp && (e = entry(t, ifd, names[i].xp)) && (d = data_of(t, e, &n))) {          /* UTF-16LE with a NUL */
            size_t o = 0;
            for (size_t k = 0; k + 1 < n && o + 5 < TEXT; k += 2) {
                uint32_t c = d[k] | (uint32_t)d[k + 1] << 8;
                if (!c) break;
                if (c >= 0xD800 && c < 0xDC00 && k + 3 < n) { c = 0x10000 + ((c - 0xD800) << 10) + ((d[k + 2] | (uint32_t)d[k + 3] << 8) - 0xDC00); k += 2; }
                wchar_t w[2] = { (wchar_t)c, 0 };
                char *u = px_u8(w);
                if (u) o += (size_t)snprintf(out + o, TEXT - o, "%s", u);
                free(u);
            }
        } else if (names[i].exif && (e = entry(t, names[i].exif == 0x9003 ? sub : ifd, names[i].exif)) && (d = data_of(t, e, &n))) {
            if (names[i].exif == 0x4746) {
                static const int stars[] = { 0, 1, 25, 50, 75, 99 };
                unsigned v = g16(t, e + 8);
                if (v && v < 6) snprintf(out, TEXT, "%d", stars[v]);
            } else snprintf(out, TEXT, "%.*s", (int)(n < TEXT ? n : TEXT - 1), (const char *)d);
            trim(out);
            if (names[i].exif == 0x9003 && strlen(out) == 19) out[4] = out[7] = '-';              /* "2026:12:22 10:00:00" */
        }
        for (char *c = out; (names[i].xp == 0x9C9E || names[i].xp == 0x9C9D) && (c = strchr(c, ';')) != NULL; c++)
            if (c[1] && c[1] != ' ' && strlen(out) + 2 < TEXT) memmove(c + 2, c + 1, strlen(c)), c[1] = ' ';
    }
}

/* ffprobe writes the language of the words of an MP3 after their name: "lyrics-eng". */
static bool same_tag(const char *tag, const char *name) {
    return !strcasecmp(tag, name) || (!strcmp(tag, "lyrics") && !strncasecmp(name, "lyrics-", 7));
}

static void read_song(PlatProps *p) {
    char prog[PATH_MAX], *o = NULL, *save = NULL;
    char *v[] = { prog, (char *)"-v", (char *)"error", (char *)"-show_entries", (char *)"format_tags:stream_tags", (char *)"-of", (char *)"default=nw=1", (char *)"-i", p->path, NULL };
    if (!px_find_program("ffprobe", prog, sizeof prog) || px_run(v, &o, 15000) || !o) { free(o); return; }
    int last = -1;
    for (char *l = strtok_r(o, "\n", &save); l; l = strtok_r(NULL, "\n", &save)) {
        char *eq = strchr(l, '=');
        if (strncmp(l, "TAG:", 4) || !eq) {                                        /* one more line of a comment */
            if (last >= 0) snprintf(p->value[last] + strlen(p->value[last]), TEXT - strlen(p->value[last]), "\n%s", l);
            continue;
        }
        *eq = 0;
        last = -1;
        for (int i = 0; i < NAMES; i++) if (names[i].tag && same_tag(names[i].tag, l + 4) && !p->value[i][0]) { snprintf(p->value[i], TEXT, "%s", eq + 1); last = i; }
    }
    free(o);
    char *y = p->value[name_of("System.Media.Year")], *t = p->value[name_of("System.Music.TrackNumber")];
    if (strlen(y) > 4) y[4] = 0;                    /* "2026-01-02" */
    t[strspn(t, "0123456789")] = 0;                 /* "3/12" */
}

PlatProps *plat_props_open(const PlatChar *path, bool write) {
    PlatProps *p = calloc(1, sizeof *p);
    if (!p || !(p->path = px_u8(path))) { free(p); return NULL; }
    p->write = write;
    int fd = open(p->path, (write ? O_RDWR : O_RDONLY) | O_CLOEXEC | O_NONBLOCK);
    uint8_t h[12] = { 0 };
    if (fd < 0) { px_errno(); plat_props_close(p); return NULL; }
    ssize_t n = pread(fd, h, 12, 0);
    close(fd);
    if (n >= 3 && h[0] == 0xFF && h[1] == 0xD8 && h[2] == 0xFF) {
        size_t size, where, len;
        uint8_t *b = slurp(p->path, &size);
        p->jpeg = b != NULL;
        if (b && exif_segment(b, size, &where, &len)) {
            Tiff t = { b + where + 10, len - 10, b[where + 10] == 'M' };
            read_exif(p, &t);
        }
        free(b);
        return p;
    }
    static const char *const songs[] = { ".mp3", ".flac", ".m4a", ".m4b", ".ogg", ".oga", ".opus", ".wav", ".wma", ".aac", ".aiff", ".aif", ".mp4", ".m4v", ".mov", ".mkv", ".mka", ".webm", ".avi", ".wmv", ".ape", ".wv" };
    const char *dot = strrchr(p->path, '.');
    for (size_t i = 0; dot && i < sizeof songs / sizeof songs[0]; i++) if (!strcasecmp(dot, songs[i])) p->song = true;
    if (p->song) read_song(p);
    return p;
}
void plat_props_close(PlatProps *p) { if (p) { free(p->path); free(p); } }

bool plat_props_get(PlatProps *p, const char *name, char *out, int cap) {
    int i = name_of(name);
    if (cap > 0) out[0] = 0;
    if (i < 0) return false;
    const int n = snprintf(out, (size_t)cap, "%s", p->value[i]);
    if (n >= cap && cap > 0) {                      /* the cut is not in the middle of a character */
        int k = cap - 1;
        while (k > 0 && ((unsigned char)p->value[i][k] & 0xC0) == 0x80) k--;
        out[k] = 0;
    }
    return n < cap && n < TEXT - 5;                 /* false too when the read cut the value: read_exif stops up to 5 bytes before the end */
}
bool plat_props_writable(PlatProps *p, const char *name) {
    int i = name_of(name);
    char prog[PATH_MAX];
    if (i < 0) return false;
    if (p->jpeg) return names[i].exif || names[i].xp;
    return p->song && names[i].tag && px_find_program("ffmpeg", prog, sizeof prog);
}
bool plat_props_set(PlatProps *p, const char *name, const char *value) {
    int i = name_of(name);
    if (i < 0 || !p->write || !plat_props_writable(p, name) || strlen(value) >= TEXT) return px_fail(PLAT_ERR_NOT_SUPPORTED);
    if (strcmp(p->value[i], value)) { strcpy(p->value[i], value); p->changed[i] = true; }
    return true;
}

/* A new copy of a folder of tags at the end of the block, with one tag changed or removed. The offsets of all other values
 * stay correct, because nothing moves. Returns its place. */
static size_t put_tag(Tiff *t, size_t ifd, unsigned tag, unsigned type, uint32_t count, const void *data, size_t bytes) {
    unsigned n = ifd ? g16(t, ifd) : 0, k = 0;
    if (ifd && ifd + 2 + n * 12 + 4 > t->n) return 0;
    uint8_t *b = realloc(t->b, t->n + bytes + (size_t)(n + 1) * 12 + 16);
    if (!b) return 0;
    t->b = b;
    uint32_t value = 0, next = ifd ? g32(t, ifd + 2 + n * 12) : 0;
    if (t->n & 1) b[t->n++] = 0;
    if (bytes > 4) { value = (uint32_t)t->n; memcpy(b + t->n, data, bytes); t->n += bytes; if (t->n & 1) b[t->n++] = 0; }
    size_t to = t->n;
    uint8_t *o = b + to + 2;
    bool done = !data;
    for (unsigned i = 0; i <= n; i++) {
        size_t e = ifd + 2 + i * 12;
        unsigned g = i < n ? g16(t, e) : 0x10000;
        if (!done && g >= tag) {
            p16(t, o, tag);
            p16(t, o + 2, type);
            p32(t, o + 4, count);
            memset(o + 8, 0, 4);
            if (bytes > 4) p32(t, o + 8, value);
            else memcpy(o + 8, data, bytes);
            o += 12;
            k++;
            done = true;
        }
        if (i < n && g != tag) { memcpy(o, b + e, 12); o += 12; k++; }
    }
    p16(t, b + to, k);
    p32(t, o, next);
    t->n = (size_t)(o + 4 - b);
    return to;
}

static bool set_exif(PlatProps *p, Tiff *t) {
    size_t ifd = g32(t, 4), e = entry(t, ifd, 0x8769), sub = e ? g32(t, e + 8) : 0;
    for (int i = 0; i < NAMES; i++) {
        if (!p->changed[i]) continue;
        const char *v = p->value[i];
        if (names[i].exif == 0x4746) {
            int r = atoi(v), s = r <= 0 ? 0 : r < 13 ? 1 : r < 38 ? 2 : r < 63 ? 3 : r < 88 ? 4 : 5;
            uint8_t two[2];
            p16(t, two, (unsigned)s);
            if (!(ifd = put_tag(t, ifd, 0x4746, 3, 1, s ? two : NULL, s ? 2 : 0))) return false;
        } else if (names[i].exif == 0x9003) {
            char d[TEXT];
            uint8_t at4[4];
            snprintf(d, sizeof d, "%s", v);
            if (strlen(d) == 19) d[4] = d[7] = ':';
            if (!(sub = put_tag(t, sub, 0x9003, 2, (uint32_t)strlen(d) + 1, d[0] ? d : NULL, d[0] ? strlen(d) + 1 : 0))) return false;
            p32(t, at4, (uint32_t)sub);
            if (!(ifd = put_tag(t, ifd, 0x8769, 4, 1, at4, 4))) return false;
        } else {
            if (names[i].exif && !(ifd = put_tag(t, ifd, names[i].exif, 2, (uint32_t)strlen(v) + 1, v[0] ? v : NULL, v[0] ? strlen(v) + 1 : 0))) return false;
            if (names[i].xp) {
                uint8_t u[TEXT * 2 + 4];
                size_t n = 0;
                wchar_t *w = px_wide(v);
                for (const wchar_t *c = w; c && *c; c++) {
                    uint32_t x = (uint32_t)*c, hi = 0;
                    if (x > 0xFFFF) { hi = 0xD800 + ((x - 0x10000) >> 10); x = 0xDC00 + ((x - 0x10000) & 0x3FF); }
                    if (hi) { u[n++] = (uint8_t)hi; u[n++] = (uint8_t)(hi >> 8); }
                    u[n++] = (uint8_t)x;
                    u[n++] = (uint8_t)(x >> 8);
                }
                free(w);
                u[n++] = 0;
                u[n++] = 0;
                if (!(ifd = put_tag(t, ifd, names[i].xp, 1, (uint32_t)n, v[0] ? u : NULL, v[0] ? n : 0))) return false;
            }
        }
        p32(t, t->b + 4, (uint32_t)ifd);
    }
    return true;
}

static bool replace(PlatProps *p, const char *temp) {
    wchar_t *a = px_wide(p->path), *b = px_wide(temp);
    PlatErr e = a && b ? plat_replace_file(a, b) : PLAT_ERR_NOT_ENOUGH_MEMORY;
    free(a);
    free(b);
    if (e) unlink(temp);
    return e ? px_fail(e) : true;
}
static bool commit_jpeg(PlatProps *p, const char *temp) {
    size_t n, where, len = 0;
    uint8_t *b = slurp(p->path, &n);
    if (!b) return false;
    bool has = exif_segment(b, n, &where, &len), ok = false;
    Tiff t = { malloc(has ? len - 10 : 16), 0, false };
    if (t.b && has) { memcpy(t.b, b + where + 10, len - 10); t.n = len - 10; t.big = t.b[0] == 'M'; }
    else if (t.b) { memcpy(t.b, "II*\0\0\0\0\0", 8); t.n = 8; len = 0; }
    if (!t.b || !set_exif(p, &t)) px_fail(PLAT_ERR_NOT_ENOUGH_MEMORY);
    else if (t.n + 8 > 65535) px_fail(PLAT_ERR_INVALID_DATA);                 /* a segment has 64 KB at most */
    else {
        FILE *f = fopen(temp, "wxe");
        uint8_t h[10] = { 0xFF, 0xE1, (uint8_t)((t.n + 8) >> 8), (uint8_t)(t.n + 8), 'E', 'x', 'i', 'f', 0, 0 };
        if (!f) px_errno();
        else {
            ok = fwrite(b, 1, where, f) == where && fwrite(h, 1, 10, f) == 10 && fwrite(t.b, 1, t.n, f) == t.n && fwrite(b + where + len, 1, n - where - len, f) == n - where - len;
            if (!ok) px_errno();
            if (fclose(f) && ok) ok = px_errno();
            if (ok) ok = replace(p, temp);
            else unlink(temp);
        }
    }
    free(t.b);
    free(b);
    return ok;
}
bool plat_props_commit(PlatProps *p) {
    char temp[PATH_MAX];
    const char *slash = strrchr(p->path, '/'), *dot = strrchr(p->path, '.');
    bool any = false;
    for (int i = 0; i < NAMES; i++) any |= p->changed[i];
    if (!any) return true;
    if (!slash || snprintf(temp, sizeof temp, "%.*s/.conqueror-%d%s", (int)(slash - p->path), p->path, (int)getpid(), dot && dot > slash ? dot : "") >= (int)sizeof temp) return px_fail(PLAT_ERR_INVALID_PARAMETER);
    if (p->jpeg) return commit_jpeg(p, temp);
    char prog[PATH_MAX], tag[NAMES][TEXT + 32], *v[NAMES * 2 + 24];
    int k = 0;
    if (!px_find_program("ffmpeg", prog, sizeof prog)) return px_fail(PLAT_ERR_NOT_SUPPORTED);
    static const char *const head[] = { "-v", "error", "-nostdin", "-n", "-i" }, *const mid[] = { "-map", "0", "-c", "copy", "-map_metadata", "0", "-id3v2_version", "3" };
    bool ogg = dot && (!strcasecmp(dot, ".ogg") || !strcasecmp(dot, ".oga") || !strcasecmp(dot, ".opus"));        /* its tags are in the stream */
    v[k++] = prog;
    for (int i = 0; i < 5; i++) v[k++] = (char *)(uintptr_t)head[i];
    v[k++] = p->path;
    for (int i = 0; i < 8; i++) v[k++] = (char *)(uintptr_t)mid[i];
    for (int i = 0; i < NAMES; i++) {
        if (!p->changed[i] || !names[i].tag) continue;
        snprintf(tag[i], sizeof tag[i], "%s=%s", names[i].tag, p->value[i]);
        v[k++] = (char *)(uintptr_t)(ogg ? "-metadata:s:a:0" : "-metadata");
        v[k++] = tag[i];
    }
    v[k++] = temp;
    v[k] = NULL;
    if (px_run(v, NULL, 300000)) { unlink(temp); return px_fail(PLAT_ERR_WRITE_FAULT); }
    return replace(p, temp);
}
