/* disk_found.c: see disk_found.h. */
#include "disk_found.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "disk_images.h"
#include "disks.h"
#include "disks_doc.h"
#include "query.h"
#include "util.h"
#include "plat/plat_fsinfo.h"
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
            for (int c = 0; c < nr; c++) if (r[c] == '/') r[c] = PLAT_SEP;      /* a query has the separators of the system */
            if (nr) r[nr++] = PLAT_SEP;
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

bool found_types(unsigned kinds, char *out, size_t cap) {
    static const char *const name[FOUND_OTHER] = { "pictures", "videos", "sounds", "documents", "archives" };
    static const struct { const char *end; unsigned kinds; } t[] = {
        { "jpg", 1u << FOUND_PICTURES }, { "png", 1u << FOUND_PICTURES }, { "gif", 1u << FOUND_PICTURES }, { "webp", 1u << FOUND_PICTURES },
        { "mp4", 1u << FOUND_PICTURES | 1u << FOUND_VIDEOS | 1u << FOUND_SOUNDS }, { "avi", 1u << FOUND_VIDEOS }, { "mkv", 1u << FOUND_VIDEOS },
        { "mp3", 1u << FOUND_SOUNDS }, { "flac", 1u << FOUND_SOUNDS }, { "ogg", 1u << FOUND_SOUNDS }, { "wav", 1u << FOUND_SOUNDS },
        { "pdf", 1u << FOUND_DOCUMENTS }, { "ole", 1u << FOUND_DOCUMENTS }, { "zip", 1u << FOUND_DOCUMENTS | 1u << FOUND_ARCHIVES }, { "7z", 1u << FOUND_ARCHIVES }, { "rar", 1u << FOUND_ARCHIVES },
    };
    int n = snprintf(out, cap, "\"types\":["), some = 0;
    for (int i = 0; i < countof(t); i++) if (t[i].kinds & kinds) n += snprintf(out + n, cap - (size_t)n, "%s\"%s\"", some++ ? "," : "", t[i].end);
    if (!some) return false;
    n += snprintf(out + n, cap - (size_t)n, "],\"filter\":{\"kinds\":[");
    some = 0;
    for (int i = 0; i < FOUND_OTHER; i++) if (kinds >> i & 1) n += snprintf(out + n, cap - (size_t)n, "%s\"%s\"", some++ ? "," : "", name[i]);
    return snprintf(out + n, cap - (size_t)n, "]}") + n < (int)cap;
}

char *found_ask(const Found *f, int *next, int most, const char *head) {
    size_t cap = strlen(head) + 64, len;
    int n = 0, i = *next;
    char *s = malloc(cap);
    if (!s) return NULL;
    len = (size_t)snprintf(s, cap, "{%s%s\"items\":[", head, head[0] ? "," : "");
    for (; i < f->n && n < most && len < 48000; i++) {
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

/* ---- lost partitions ------------------------------------------------------------------------------------------------------------------ */

bool lost_part_read(LostPart *p, const JsonNode *row) {
    memset(p, 0, sizeof *p);
    double start = json_get_num(row, "start", -1), length = json_get_num(row, "length", 0);
    if (start < 0 || length < 1) return false;
    p->start = (uint64_t)start;
    p->length = (uint64_t)length;
    p->score = (int)json_get_num(row, "score", 0);
    const char *fs = json_get_str(row, "fs"), *label = json_get_str(row, "label");
    snprintf(p->fs, sizeof p->fs, "%s", fs ? fs : "");
    snprintf(p->label, sizeof p->label, "%s", label ? label : "");
    const JsonNode *o = json_get(row, "overlaps"), *w = json_get(row, "why");
    p->in_table = o && o->type == JSON_ARRAY && o->count > 0;
    size_t n = 0;
    for (const JsonNode *x = w && w->type == JSON_ARRAY ? w->child : NULL; x && n + 4 < sizeof p->why; x = x->next)
        if (json_str(x)) n += (size_t)snprintf(p->why + n, sizeof p->why - n, "%s%s", n ? " " : "", json_str(x));
    return true;
}

/* ---- the rescue ------------------------------------------------------------------------------------------------------------------------ */

bool rescue_first(RescueAsk *a, const char *text) {
    a->n_first = 0;
    while (*text) {
        size_t n = strcspn(text, ";");
        const char *s = text, *end = text + n;
        text = end + (*end == ';');
        while (s < end && (*s == ' ' || *s == '"')) s++;
        while (end > s && (end[-1] == ' ' || end[-1] == '"')) end--;
        if (end - s >= 2 && s[1] == ':') s += 2;                 /* the letter of the drive isn't a part of the place on the disk */
        while (s < end && (*s == '/' || *s == 0x5C)) s++;
        while (end > s && (end[-1] == '/' || end[-1] == 0x5C)) end--;
        if (s == end) continue;
        if (a->n_first == 3 || end - s > 1022) return false;
        char *o = a->first[a->n_first++];
        *o++ = '/';
        for (; s < end; s++) *o++ = *s == 0x5C ? '/' : *s;
        *o = 0;
    }
    return true;
}

char *rescue_args(const RescueAsk *a) {
    char *t = image_quote(a->target), *q[3] = { 0 };
    size_t n = 300 + (t ? strlen(t) : 0);
    bool ok = t != NULL;
    for (int i = 0; i < a->n_first && i < 3; i++) { q[i] = image_quote(a->first[i]); ok = ok && q[i]; if (q[i]) n += strlen(q[i]) + 2; }
    char *s = ok ? malloc(n) : NULL;
    if (s) {
        size_t k = (size_t)snprintf(s, n, "{\"target\":%s,\"phases\":\"%s\",\"retries\":%d,\"%s\":%s,\"cells\":600", t, a->depth == RESCUE_QUICK ? "quick" : a->depth == RESCUE_CAREFUL ? "trim" : "all", a->depth == RESCUE_ALL ? 3 : 0,
                                    a->only_used ? "only_used" : "first", a->only_used ? "true" : "\"used\"");
        if (a->reverse) k += (size_t)snprintf(s + k, n - k, ",\"reverse\":true");
        if (a->cool) k += (size_t)snprintf(s + k, n - k, ",\"max_temp\":55,\"slow_ms\":2000,\"rest_s\":60");
        for (int i = 0; i < a->n_first && i < 3; i++) k += (size_t)snprintf(s + k, n - k, "%s%s", i ? "," : ",\"files\":[", q[i]);
        snprintf(s + k, n - k, "%s}", a->n_first ? "]" : "");
    }
    free(t);
    for (int i = 0; i < 3; i++) free(q[i]);
    return s;
}

void rescue_end_read(RescueEnd *e, const JsonNode *done) {
    memset(e, 0, sizeof *e);
    const char *w = json_get_str(done, "ended");
    snprintf(e->ended, sizeof e->ended, "%s", w ? w : "");
    e->size = (uint64_t)json_get_num(done, "size", 0);
    e->rescued = (uint64_t)json_get_num(done, "rescued", 0);
    e->bad = (uint64_t)json_get_num(done, "bad", 0);
    e->failed = (uint64_t)json_get_num(done, "failed", 0);
    e->untried = (uint64_t)json_get_num(done, "untried", 0);
}
bool rescue_end_good(const RescueEnd *e) { return e->size && e->rescued == e->size && !e->bad && !e->failed && !e->untried; }
void rescue_end_text(const RescueEnd *e, char *out, size_t cap) {
    char a[32], b[32];
    disk_size_text(e->bad + e->failed, a, sizeof a);
    disk_size_text(e->untried, b, sizeof b);
    if (!strcmp(e->ended, "gone")) { snprintf(out, cap, "The disk doesn't answer anymore. What is read is safe in the image. Turn the disk off and on, then continue."); return; }
    if (rescue_end_good(e)) { snprintf(out, cap, "All of the disk is in the image."); return; }
    if (e->bad + e->failed && e->untried) snprintf(out, cap, "%s couldn't be read, and %s isn't tried yet.", a, b);
    else if (e->bad + e->failed) snprintf(out, cap, "%s couldn't be read. All the rest is in the image.", a);
    else snprintf(out, cap, "What was asked is in the image. %s isn't tried yet.", b);
}

const char *recover_fail_text(const char *code, const char *message) {
    static const struct { const char *code, *text; } t[] = {
        { "cancelled", "You didn't give permission. Nothing was read." },
        { "same_disk", "This folder is on the damaged disk. Choose a folder on another disk, or the lost files can be overwritten." },
        { "exists", "A file with this name is already there. Choose another name." },
        { "identity", "This image is from another disk. Choose another name." },
        { "damaged", "The image or its map is damaged, so Conqueror can't continue it." },
        { "locked", "Another rescue writes this image." },
        { "no_space", "The drive of the image is full. Free up space, then continue." },
        { "too_large", "FAT32 can't hold a file this large. Choose a drive with NTFS or exFAT." },
        { "denied", "The system didn't permit it. Choose another folder." },
        { "io", "A disk stopped answering. Check the cable, then continue." },
        { "read", "This part of the disk can't be read. Rescue the disk first, then recover files from the image." },
        { "unsupported", "Conqueror doesn't know this file system. Look for files by their type." },
        { "busy", "Another disk job uses this disk. Wait until it finishes." },
        { "engine", "The disk reader didn't start. Install Conqueror again." },
    };
    for (int i = 0; code && i < (int)(sizeof t / sizeof *t); i++) if (!strcmp(code, t[i].code)) return t[i].text;
    return message && message[0] ? message : "Something went wrong. Nothing on the disk changed.";
}

/* The path is this folder, or it is below it. */
static bool below(const char *folder, const char *path) {
    size_t n = strlen(folder), k = 0;
    for (; k < n && path[k]; k++) {
        char a = folder[k], b = path[k];
        if (a >= 'A' && a <= 'Z') a += 32;
        if (b >= 'A' && b <= 'Z') b += 32;
        if (a != b && !((a == '/' || a == 0x5C) && (b == '/' || b == 0x5C))) return false;
    }
    return n && k == n && (path[k] == 0 || path[k] == '/' || path[k] == 0x5C || folder[n - 1] == '/' || folder[n - 1] == 0x5C);
}

static bool volume_of(const wchar_t *folder, uint32_t *serial) {
    wchar_t *p = malloc(sizeof(wchar_t) * 4096);
    PlatFileIndex i = { 0 };
    PlatFile *f = NULL;
    if (p) {
        path_for_api(p, 4096, folder);
        size_t n = wcslen(p);
        if (n && n < 4090 && p[n - 1] == L':') { p[n] = 0x5C; p[n + 1] = 0; }      /* "D:" alone is the current folder of the drive */
        f = plat_file_open(p, PLAT_OPEN_ATTRS | PLAT_SHARE_ALL | PLAT_OPEN_DIR);
    }
    bool ok = f && plat_file_index(f, &i) && i.volume;
    if (f) plat_file_close(f);
    free(p);
    *serial = i.volume;
    return ok;
}

bool disk_same_drive(const char *mount, const wchar_t *folder) {
    if (!mount || !mount[0] || !folder) return false;
    char *path = u8_dup_w(folder);
    wchar_t *m = w_dup_u8(mount);
    uint32_t a = 0, b = 0;
    /* the serials decide, because another drive can be open in a folder of this one. Without them, the paths */
    bool same = !path || !m || (volume_of(m, &a) && volume_of(folder, &b) ? a == b : below(mount, path));
    free(path);
    free(m);
    return same;
}

bool disk_holds(const DiskInfo *d, const char *path) {
    for (int i = 0; d && i < d->n_parts; i++) {
        const char *m = d->parts[i].mount;
        if (strlen(m) >= 2 && below(m, path)) return true;      /* "/" holds the other disks too: the engine decides */
    }
    return false;
}

void rescue_report_row(DiskDoc *d, const JsonNode *o) {
    const char *area = json_get_str(o, "area"), *path = json_get_str(o, "path"), *t = json_get_str(o, "text");
    char size[32], gone[32];
    if (area && !strcmp(area, "warning")) {
        int part = (int)json_get_num(o, "part", 0);
        if (t && part) doc_note(d, DOC_WATCH, "Partition %d: %s", part, t); else if (t) doc_note(d, DOC_WATCH, "%s", t);
        return;
    }
    if (!area || strcmp(area, "file") || !path) return;
    uint64_t all = (uint64_t)json_get_num(o, "size", 0), missing = (uint64_t)json_get_num(o, "missing", 0);
    bool head = false;
    for (int i = d->n - 1; i >= 0 && !head; i--) head = d->line[i].kind == DOC_ROW;
    if (!head) doc_cols(d, 3, "File", "Size", "Missing");
    disk_size_text(all, size, sizeof size);
    disk_size_text(missing, gone, sizeof gone);
    doc_row(d, missing >= all ? DOC_BAD : DOC_PLAIN, 3, path, size, missing >= all ? "All of it" : gone);
}
void rescue_report_end(const JsonNode *done, char *out, size_t cap) {
    char z[32], n[32];
    uint64_t files = (uint64_t)json_get_num(done, "files", 0), unread = (uint64_t)json_get_num(done, "unread", 0);
    disk_number_text(n, sizeof n, files);
    disk_size_text(unread, z, sizeof z);
    if (files) snprintf(out, cap, "%s %s a part that the disk couldn't read. The others are complete, except for files whose names couldn't be read either.", n, files == 1 ? "file has" : "files have");
    else snprintf(out, cap, "No file that Conqueror can see has a missing part. The %s that couldn't be read can be free space, or files whose names couldn't be read either.", z);
}
