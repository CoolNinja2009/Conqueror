/* disk_found.c: see disk_found.h. */
#include "disk_found.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "disk_images.h"
#include "query.h"
#include "util.h"
#include "plat/plat_text.h"

void found_free(Found *f) {
    free(f->file);
    free(f->text);
    free(f->view);
    memset(f, 0, sizeof *f);
}

const char *found_str(const Found *f, uint32_t at) { return f->text && at < f->len ? f->text + at : ""; }

static bool put(Found *f, const char *s, uint32_t *at) {
    size_t n = strlen(s) + 1;
    if (f->len + n > 0xF0000000u) return false;
    if (f->len + n > f->room) {
        size_t room = f->room ? f->room * 2 : 1u << 16;
        while (room < f->len + n) room *= 2;
        char *t = realloc(f->text, room);
        if (!t) return false;
        f->text = t;
        f->room = room;
    }
    memcpy(f->text + f->len, s, n);
    *at = (uint32_t)f->len;
    f->len += n;
    return true;
}

FoundKind found_kind(const char *name) {
    static const char *const ext[FOUND_OTHER] = {
        " jpg jpeg jpe png gif webp heic heif avif bmp tif tiff psd dng cr2 cr3 nef arw orf rw2 raf svg ",
        " mp4 m4v mov mkv avi webm wmv mts m2ts mpg mpeg 3gp flv ts vob ",
        " mp3 flac wav m4a aac ogg opus wma aiff aif mid ",
        " pdf doc docx xls xlsx ppt pptx odt ods odp rtf txt md csv epub pages numbers key html htm tex one msg eml ",
        " zip 7z rar tar gz xz zst bz2 iso cab dmg img tgz ",
    };
    const char *dot = strrchr(name, '.');
    char e[16] = " ";
    size_t n = dot ? strlen(dot + 1) : 0;
    if (!n || n > 10) return FOUND_OTHER;
    for (size_t i = 0; i < n; i++) { char c = dot[1 + i]; e[1 + i] = c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }
    e[n + 1] = ' ';
    e[n + 2] = 0;
    for (int k = 0; k < FOUND_OTHER; k++) if (strstr(ext[k], e)) return (FoundKind)k;
    return FOUND_OTHER;
}

bool found_row(Found *f, const JsonNode *row) {
    const JsonNode *all = json_get(row, "files");
    if (!all || all->type != JSON_ARRAY) return false;
    for (const JsonNode *x = all->child; x; x = x->next) {
        const char *id = json_get_str(x, "id"), *path = json_get_str(x, "path"), *name = json_get_str(x, "name"), *state = json_get_str(x, "state");
        const JsonNode *m = json_get(x, "modified"), *lost = json_get(x, "lost");
        double size = json_get_num(x, "size", 0);
        if (!id || !name || !name[0]) continue;
        if (f->n == FOUND_MAX) { f->full = true; return true; }
        if (f->n == f->cap) {
            int cap = f->cap ? f->cap * 2 : 1024;
            FoundFile *v = realloc(f->file, (size_t)cap * sizeof *v);
            if (!v) { f->full = true; return true; }
            f->file = v;
            f->cap = cap;
        }
        FoundFile *y = &f->file[f->n];
        memset(y, 0, sizeof *y);
        if (!put(f, id, &y->id) || !put(f, path ? path : "", &y->path) || !put(f, name, &y->name)) { f->full = true; return true; }
        y->size = size > 0 ? (uint64_t)size : 0;
        y->modified = m && m->type == JSON_NUMBER ? (int64_t)m->number : INT64_MIN;
        y->state = (uint8_t)(!state ? FOUND_UNKNOWN : !strcmp(state, "complete") ? FOUND_COMPLETE : !strcmp(state, "partly") ? FOUND_PARTLY : !strcmp(state, "gone") ? FOUND_GONE : FOUND_UNKNOWN);
        y->kind = (uint8_t)found_kind(name);
        y->lost = lost && lost->type == JSON_TRUE;
        f->n++;
    }
    return true;
}

/* ---- the view ------------------------------------------------------------------------------------------------------------------------ */

typedef struct Key { uint64_t a; const FoundFile *f; const char *s; int at; } Key;
static bool g_down;                /* qsort has no parameter. Only the UI thread sorts */

static int by_text(const char *a, const char *b) {
    for (;; a++, b++) {            /* numbers in a name sort by their value */
        if (*a >= '0' && *a <= '9' && *b >= '0' && *b <= '9') {
            while (*a == '0') a++;
            while (*b == '0') b++;
            size_t n = strspn(a, "0123456789"), m = strspn(b, "0123456789");
            if (n != m) return n < m ? -1 : 1;
            int c = strncmp(a, b, n);
            if (c) return c;
            a += n;
            b += m;
        }
        unsigned char x = (unsigned char)*a, y = (unsigned char)*b;
        if (x >= 'A' && x <= 'Z') x += 32;
        if (y >= 'A' && y <= 'Z') y += 32;
        if (x != y) return x < y ? -1 : 1;
        if (!x) return 0;
    }
}
static int cmp(const void *va, const void *vb) {
    const Key *x = va, *y = vb;
    int c = x->a != y->a ? x->a < y->a ? -1 : 1 : x->s ? by_text(x->s, y->s) : 0;
    if (c) return g_down ? -c : c;
    return x->at < y->at ? -1 : x->at > y->at;
}

void found_view(Found *f, uint64_t now) {
    char err[160] = "";
    Query *q = f->query[strspn(f->query, " ")] ? query_parse(f->query, now, err, sizeof err) : NULL;
    memcpy(f->wrong, err, sizeof f->wrong);
    free(f->view);
    f->view = NULL;
    f->n_view = 0;
    f->marked = 0;
    f->marked_bytes = 0;
    Key *k = f->n ? malloc((size_t)f->n * sizeof *k) : NULL;
    int n = 0;
    for (int i = 0; i < f->n; i++) {
        const FoundFile *y = &f->file[i];
        if (y->on) { f->marked++; f->marked_bytes += y->size; }
        if (!k || (f->kinds && !(f->kinds >> y->kind & 1)) || (f->states && !(f->states >> y->state & 1))) continue;
        const char *name = found_str(f, y->name), *path = found_str(f, y->path);
        if (q) {
            wchar_t w[1200], r[2400];
            int nw = w_from_u8(w, countof(w), name, -1), nr = path[0] ? w_from_u8(r, 1100, path, -1) : 0;
            if (nw < 0) continue;
            if (nr < 0) nr = 0;
            for (int c = 0; c < nr; c++) if (r[c] == '/') r[c] = 0x5C;      /* a query has paths as Windows writes them */
            if (nr) r[nr++] = 0x5C;
            memcpy(r + nr, w, ((size_t)nw + 1) * sizeof *w);
            QueryItem it = { .name = w, .name_len = nw, .rel = r, .rel_len = nr + nw, .size = y->size, .stars = QUERY_STARS_UNKNOWN };
            if (y->modified > -11644473600000ll) it.mtime = (uint64_t)(y->modified + 11644473600000ll) * 10000u;
            int rank;
            if (!query_match(q, &it, &rank)) continue;
        }
        k[n++] = (Key){ f->sort == FOUND_BY_SIZE ? y->size : f->sort == FOUND_BY_DATE ? (uint64_t)y->modified ^ 1ull << 63 : f->sort == FOUND_BY_STATE ? y->state : 0, y,
                        f->sort == FOUND_BY_FOLDER ? path : name, i };
    }
    query_free(q);
    g_down = f->down;
    if (n) qsort(k, (size_t)n, sizeof *k, cmp);
    if (n && (f->view = malloc((size_t)n * sizeof *f->view)) != NULL) {
        for (int i = 0; i < n; i++) f->view[i] = k[i].at;
        f->n_view = n;
    }
    free(k);
}

void found_mark(Found *f, int i, bool on) {
    if (i < 0 || i >= f->n || f->file[i].on == on) return;
    f->file[i].on = on;
    f->marked += on ? 1 : -1;
    if (on) f->marked_bytes += f->file[i].size; else f->marked_bytes -= f->file[i].size;
}
void found_mark_view(Found *f, bool on) { for (int i = 0; i < f->n_view; i++) found_mark(f, f->view[i], on); }
bool found_view_marked(const Found *f) {
    for (int i = 0; i < f->n_view; i++) if (!f->file[f->view[i]].on) return false;
    return f->n_view > 0;
}

char *found_ask(const Found *f, int *next, int most, const char *head) {
    size_t cap = strlen(head) + 64, len;
    int n = 0, i = *next;
    char *s = malloc(cap);
    if (!s) return NULL;
    len = (size_t)snprintf(s, cap, "{%s%s\"items\":[", head, head[0] ? "," : "");
    for (; i < f->n && n < most; i++) {
        if (!f->file[i].on) continue;
        char *q = image_quote(found_str(f, f->file[i].id));
        size_t m = q ? strlen(q) : 0;
        if (q && len + m + 8 > cap) {
            char *t = realloc(s, cap = (len + m + 8) * 2);
            if (!t) { free(q); q = NULL; } else s = t;
        }
        if (!q) { free(s); return NULL; }
        len += (size_t)snprintf(s + len, cap - len, "%s%s", n++ ? "," : "", q);
        free(q);
    }
    *next = i;
    if (!n) { free(s); return NULL; }
    snprintf(s + len, cap - len, "]}");
    return s;
}
