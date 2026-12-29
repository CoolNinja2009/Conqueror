/* tagwrite.c: see tagwrite.h. */
#include "tagwrite.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "libname.h"
#include "plat/plat_file.h"
#include "plat/plat_quick.h"
#include "plat/plat_sync.h"
#include "plat/plat_text.h"
#include "plat/plat_time.h"

#define VALUE 4096

static const char *const props[TAG_FIELDS] = {
    "System.Title", "System.Music.Artist", "System.Music.AlbumTitle", "System.Music.AlbumArtist", "System.Media.Year", "System.Music.TrackNumber", "System.Music.Genre",
};

static void get(PlatProps *p, const char *name, char *out, size_t cap) {
    if (!plat_props_get(p, name, out, (int)cap)) out[0] = 0;
}

bool tagwrite_read(const wchar_t *path, TagSet *t) {
    char v[64];
    memset(t, 0, sizeof *t);
    PlatProps *p = plat_props_open(path, false);
    if (!p) return false;
    get(p, props[0], t->title, sizeof t->title);
    get(p, props[1], t->artist, sizeof t->artist);
    get(p, props[2], t->album, sizeof t->album);
    get(p, props[3], t->album_artist, sizeof t->album_artist);
    get(p, props[6], t->genre, sizeof t->genre);
    get(p, props[4], v, sizeof v);
    t->year = libname_number(v);
    get(p, props[5], v, sizeof v);
    t->track = libname_number(v);
    plat_props_close(p);
    return true;
}

/* ---- the journal ---- */

static bool put(char *out, size_t cap, size_t *n, const char *s) {   /* with \t, \n and \\ as two characters */
    for (; *s; s++) {
        char c = *s == '\t' ? 't' : *s == '\n' ? 'n' : *s == '\r' ? 'r' : *s == '\\' ? '\\' : 0;
        if (*n + 3 > cap) return false;
        if (c) out[(*n)++] = '\\';
        out[(*n)++] = c ? c : *s;
    }
    out[*n] = 0;
    return true;
}

static void unescape(char *s) {
    char *o = s;
    for (; *s; s++) {
        if (*s != '\\' || !s[1]) { *o++ = *s; continue; }
        s++;
        *o++ = *s == 't' ? '\t' : *s == 'n' ? '\n' : *s == 'r' ? '\r' : *s;
    }
    *o = 0;
}

bool tagwrite_begin(const wchar_t *journal) {
    PlatFile *f = plat_file_open(journal, PLAT_OPEN_WRITE | PLAT_CREATE_ALWAYS);
    if (!f) return false;
    plat_file_close(f);
    return true;
}

static bool append(const wchar_t *journal, const char *text, size_t n) {
    PlatFile *f = plat_file_open(journal, PLAT_OPEN_WRITE | PLAT_OPEN_ALWAYS);
    if (!f) return false;
    bool ok = plat_file_seek(f, 0, PLAT_SEEK_END, NULL) && plat_file_write_all(f, text, n) && plat_file_flush(f);
    plat_file_close(f);
    return ok;
}

static bool online_only(uint32_t a) { return (a & (PLAT_ATTR_OFFLINE | PLAT_ATTR_RECALL_ON_OPEN | PLAT_ATTR_RECALL_ON_DATA_ACCESS)) != 0; }

/* Another program (a thumbnail, this player) can hold the file for a moment, so a failed write runs again. */
static TagWrite commit(const wchar_t *path, const char *const *names, const char *const *values, int n) {
    TagWrite r = TAGW_FAILED;
    for (int k = 0; k < 6 && r == TAGW_FAILED; k++) {
        if (k) plat_sleep(60);
        PlatProps *p = plat_props_open(path, true);
        if (!p) continue;
        bool ok = true;
        for (int i = 0; i < n && ok; i++)
            if (!plat_props_writable(p, names[i])) { r = TAGW_NO_FIELD; ok = false; }
        for (int i = 0; i < n && ok; i++) ok = plat_props_set(p, names[i], values[i]);
        if (ok && plat_props_commit(p)) r = TAGW_OK;
        plat_props_close(p);
    }
    return r;
}

TagWrite tagwrite_file(const wchar_t *journal, const wchar_t *path, unsigned fields, const TagSet *t) {
    uint32_t a = plat_attrs(path);
    if (a == PLAT_ATTR_INVALID || (a & (PLAT_ATTR_READONLY | PLAT_ATTR_DIRECTORY))) return TAGW_FAILED;
    if (online_only(a)) return TAGW_CLOUD;
    PlatProps *p = plat_props_open(path, false);
    if (!p) {
        PlatFile *f = plat_file_open(path, PLAT_OPEN_READ | PLAT_SHARE_ALL);
        if (f) plat_file_close(f);
        return f ? TAGW_NO_FIELD : TAGW_FAILED;   /* no tags in this type, or another program has the file */
    }
    const char *names[TAG_FIELDS], *values[TAG_FIELDS];
    char numbers[TAG_FIELDS][16];
    size_t cap = 256 * 1024, len = 0;
    char *old = malloc(VALUE), *lines = malloc(cap), *u8 = malloc(PLAT_LONG_PATH_MAX * 3);
    int n = 0;
    bool ok = old && lines && u8 && plat_utf16_to_utf8(path, -1, u8, PLAT_LONG_PATH_MAX * 3) > 0;
    for (int i = 0; i < TAG_FIELDS && ok; i++) {
        if (!(fields & (1u << i))) continue;
        values[n] = tagfind_text(t, 1u << i, numbers[i]);
        names[n] = props[i];
        ok = plat_props_get(p, props[i], old, VALUE);   /* an old value that does not fit can't come back: no write */
        ok = ok && put(lines, cap, &len, u8) && len + 2 < cap;
        const char *part[3] = { names[n], old, values[n] };
        for (int k = 0; k < 3 && ok; k++) {
            lines[len++] = '\t';
            ok = put(lines, cap, &len, part[k]) && len + 2 < cap;
        }
        if (ok) lines[len++] = '\n';
        n++;
    }
    plat_props_close(p);
    TagWrite r = !ok ? TAGW_FAILED : !n ? TAGW_OK : append(journal, lines, len) ? commit(path, names, values, n) : TAGW_FAILED;
    free(old);
    free(lines);
    free(u8);
    return r;
}

/* ---- the undo ---- */

typedef struct Line { char *path, *prop, *old, *now; } Line;

static char *load(const wchar_t *path) {
    PlatFile *f = plat_file_open(path, PLAT_OPEN_READ | PLAT_SHARE_ALL);
    uint64_t size = 0;
    if (!f) return NULL;
    char *s = plat_file_seek(f, 0, PLAT_SEEK_END, &size) && size < (64u << 20) && plat_file_seek(f, 0, PLAT_SEEK_SET, NULL) ? malloc((size_t)size + 1) : NULL;
    size_t n = 0;
    uint32_t got = 0;
    while (s && n < size && plat_file_read(f, s + n, (uint32_t)(size - n), &got) && got) n += got;
    if (s) s[n] = 0;
    plat_file_close(f);
    return s;
}

/* The next complete line. */
static bool next_line(char **at, Line *l) {
    while (*at && **at) {
        char *s = *at, *end = strchr(s, '\n');
        if (!end) return false;   /* the program ended during the write of this line, so the song did not change */
        *end = 0;
        *at = end + 1;
        char *part[4] = { s };
        int n = 1;
        for (char *c = s; *c && n < 5; c++)
            if (*c == '\t') { *c = 0; if (n < 4) part[n] = c + 1; n++; }
        if (n != 4) continue;
        for (int i = 0; i < 4; i++) unescape(part[i]);
        *l = (Line){ part[0], part[1], part[2], part[3] };
        return true;
    }
    return false;
}

int tagwrite_undo_count(const wchar_t *journal) {
    char *text = load(journal), *at = text;
    const char *last = "";
    int n = 0;
    Line l;
    while (next_line(&at, &l)) {
        if (strcmp(l.path, last)) n++;
        last = l.path;
    }
    free(text);
    return n;
}

static bool same_value(const char *a, const char *b) { return !strcmp(a, b) || (libname_number(a) && libname_number(a) == libname_number(b) && strlen(a) < 6); }

int tagwrite_undo(const wchar_t *journal, int *failed, void (*done)(void *ctx, const wchar_t *path), void *ctx) {
    char *text = load(journal), *at = text;
    int changed = 0, bad = 0;
    wchar_t *path = malloc(sizeof *path * PLAT_LONG_PATH_MAX);
    char *now = malloc(VALUE);
    Line l = { 0 };
    bool more = path && now && next_line(&at, &l);
    while (more) {
        const char *file = l.path, *names[TAG_FIELDS], *values[TAG_FIELDS];
        int n = 0;
        PlatProps *p = plat_utf8_to_utf16(file, -1, path, PLAT_LONG_PATH_MAX) > 0 ? plat_props_open(path, false) : NULL;
        bool here = p != NULL;
        do {
            if (p && n < TAG_FIELDS && plat_props_get(p, l.prop, now, VALUE) && same_value(now, l.now)) {
                names[n] = l.prop;
                values[n++] = l.old;
            }
            more = next_line(&at, &l);
        } while (more && !strcmp(l.path, file));
        if (p) plat_props_close(p);
        if (!here) bad++;
        else if (n) {
            if (commit(path, names, values, n) == TAGW_OK) {
                changed++;
                if (done) done(ctx, path);
            } else bad++;
        }
    }
    free(path);
    free(now);
    free(text);
    if (!bad) plat_delete_file(journal);
    if (failed) *failed = bad;
    return changed;
}
