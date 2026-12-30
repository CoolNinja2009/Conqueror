/* clip.c: the clipboard with SDL3 (plat_clip.h). Files use the formats of GNOME (x-special/gnome-copied-files) and KDE
 * (application/x-kde-cutselection) next to text/uri-list, so Files, Dolphin and Nemo see Cut and Copy. */
#include "sdl.h"

#include "../linux/image.h"

#define GNOME "x-special/gnome-copied-files"
#define KDE   "application/x-kde-cutselection"
#define URIS  "text/uri-list"

/* ---- data ---- */

PlatClipData *sd_data(void) {
    PlatClipData *d = calloc(1, sizeof *d);
    if (d) d->refs = 1;
    return d;
}
bool sd_add_file(PlatClipData *d, const char *path) {
    char **m = realloc(d->file, sizeof *m * (size_t)(d->count + 1));
    if (!m) return false;
    d->file = m;
    if (!(m[d->count] = strdup(path))) return false;
    d->count++;
    return true;
}
void plat_clip_data_release(PlatClipData *d) {
    if (!d || --d->refs) return;
    if (d->end) d->end(d->ctx);
    for (int i = 0; i < d->count; i++) free(d->file[i]);
    free(d->file);
    free(d->text);
    free(d->title);
    free(d);
}
bool sd_make_lazy(PlatClipData *d) {
    if (!d->lazy || d->count) return d->count > 0;
    const PlatChar *const *paths = NULL;
    int n = d->lazy(d->ctx, &paths);
    for (int i = 0; i < n; i++) {
        char *p = px_u8(paths[i]);
        if (p) sd_add_file(d, p);
        free(p);
    }
    return d->count > 0;
}

static int hex(int c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }

/* The length of the scheme when a URI names a remote location that Conqueror opens (rpath.c), else 0. A link to a web page is
 * not a file. */
static size_t remote_scheme(const char *p, size_t n) {
    static const char *const names[] = { "sftp", "ftp", "ftps", "dav", "davs", "s3", "s3+http", "smb", "peer", "adb", "mtp", "test" };
    for (size_t i = 0; i < sizeof names / sizeof *names; i++) {
        size_t k = strlen(names[i]);
        if (n > k + 3 && !strncmp(p, names[i], k) && !strncmp(p + k, "://", 3)) return k;
    }
    return 0;
}

int sd_read_uris(PlatClipData *d, const char *text, size_t n) {
    const char *p = text, *end = text + n;
    int before = d->count;
    char path[PATH_MAX];
    while (p < end && *p) {
        size_t k = 0;
        while (p + k < end && p[k] && p[k] != '\n' && p[k] != '\r') k++;
        if (k == 4 && !strncmp(p, "copy", 4)) d->effect = PLAT_CLIP_EFFECT_COPY;
        else if (k == 3 && !strncmp(p, "cut", 3)) d->effect = PLAT_CLIP_EFFECT_MOVE;
        else if ((k > 7 && !strncmp(p, "file:", 5)) || remote_scheme(p, k)) {
            bool remote = remote_scheme(p, k) > 0;
            const char *s = remote ? p : p + 5, *e = p + k;
            if (!remote && e - s > 2 && s[0] == '/' && s[1] == '/') { s += 2; while (s < e && *s != '/') s++; }   /* the host */
            size_t o = 0;
            for (; s < e && o + 1 < sizeof path; s++) {
                int a, b;
                if (*s == '%' && s + 2 < e && (a = hex(s[1])) >= 0 && (b = hex(s[2])) >= 0 && (a || b)) { path[o++] = (char)(a << 4 | b); s += 2; }
                else path[o++] = *s;
            }
            path[o] = 0;
            if (remote || path[0] == '/') sd_add_file(d, path);
        } else if (k && p[0] == '/') { snprintf(path, sizeof path, "%.*s", (int)k, p); sd_add_file(d, path); }
        p += k;
        while (p < end && (*p == '\n' || *p == '\r')) p++;
    }
    return d->count - before;
}

char *sd_uris(const PlatClipData *d, const char *eol, const char *first, size_t *n) {
    size_t cap = (first ? strlen(first) : 0) + 1;
    for (int i = 0; i < d->count; i++) cap += strlen(d->file[i]) * 3 + 12;
    char *b = malloc(cap), *o = b;
    if (!b) return NULL;
    if (first) o += sprintf(o, "%s", first);
    for (int i = 0; i < d->count; i++) {
        if (d->file[i][0] == '/') o += sprintf(o, "file://");      /* a remote path is a URI: only its odd signs change */
        for (const unsigned char *p = (const unsigned char *)d->file[i]; *p; p++) {
            if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || strchr("/-_.~!$&'()*+,;=:@", *p)) *o++ = (char)*p;
            else o += sprintf(o, "%%%02X", *p);
        }
        if (eol[0] == '\r' || i + 1 < d->count) o += sprintf(o, "%s", eol);
    }
    *o = 0;
    *n = (size_t)(o - b);
    return b;
}

static PlatClipData *from_paths(const PlatChar *const *paths, int count) {
    PlatClipData *d = count > 0 && paths ? sd_data() : NULL;
    for (int i = 0; d && i < count; i++) {
        char *p = px_u8(paths[i]);
        bool ok = p && sd_add_file(d, p);
        free(p);
        if (!ok) { plat_clip_data_release(d); d = NULL; }
    }
    return d;
}
PlatClipData *plat_clip_shell_data(const PlatChar *const *paths, int count) { return from_paths(paths, count); }
bool plat_clip_data_effect(PlatClipData *d, const PlatChar *format, uint32_t effect) {
    if (!d) return false;
    if (!wcscmp(format, PLAT_CLIP_PREFERRED_EFFECT)) d->effect = effect;
    return true;
}

/* A hand-off is one more reference: the data has no thread. */
struct PlatClipHandoff { PlatClipData *d; };
PlatClipHandoff *plat_clip_handoff(PlatClipData *d) {
    PlatClipHandoff *h = d ? malloc(sizeof *h) : NULL;
    if (h) { h->d = d; d->refs++; }
    return h;
}
PlatResult plat_clip_handoff_take(PlatClipHandoff *h, PlatClipData **out) {
    *out = h->d;
    free(h);
    return 0;
}
void plat_clip_handoff_free(PlatClipHandoff *h) { if (h) { plat_clip_data_release(h->d); free(h); } }

/* ---- what Conqueror puts on the clipboard ---- */

static PlatAtomic seq = 1;
/* A hidden test (plat_test_run) has no display, and so no clipboard of SDL. Its files are here, and the clipboard of the user stays as it is. */
static PlatClipData *test_files;
static void test_put(PlatClipData *d) {
    plat_clip_data_release(test_files);
    test_files = d;
    plat_atomic_inc(&seq);
}
static bool SDLCALL seen(void *user, SDL_Event *e) {
    (void)user;
    if (e->type == SDL_EVENT_CLIPBOARD_UPDATE) plat_atomic_inc(&seq);
    return true;
}
static void watch(void) {
    static bool on;
    if (!on) on = SDL_AddEventWatch(seen, NULL);
}

typedef struct Offer { char *uris, *gnome, *text; size_t uris_n, gnome_n; bool cut; } Offer;
static const void *SDLCALL give(void *user, const char *mime, size_t *size) {
    Offer *o = user;
    if (!strcmp(mime, URIS)) { *size = o->uris_n; return o->uris; }
    if (!strcmp(mime, GNOME)) { *size = o->gnome_n; return o->gnome; }
    if (!strcmp(mime, KDE)) { *size = 1; return o->cut ? "1" : "0"; }
    *size = o->text ? strlen(o->text) : 0;
    return o->text;
}
static void SDLCALL drop(void *user) {
    Offer *o = user;
    free(o->uris);
    free(o->gnome);
    free(o->text);
    free(o);
}

bool plat_clip_put_files(const PlatChar *const *paths, int count, bool cut, void *owner) {
    static const char *mimes[] = { GNOME, KDE, URIS, "text/plain;charset=utf-8", "text/plain" };
    (void)owner;
    PlatClipData *d = from_paths(paths, count);
    if (d && plat_test_run()) {
        d->effect = cut ? PLAT_CLIP_EFFECT_MOVE : PLAT_CLIP_EFFECT_COPY;
        test_put(d);
        return true;
    }
    Offer *o = d ? calloc(1, sizeof *o) : NULL;
    if (!o) { plat_clip_data_release(d); return px_fail(PLAT_ERR_NOT_ENOUGH_MEMORY); }
    o->cut = cut;
    o->uris = sd_uris(d, "\r\n", NULL, &o->uris_n);
    o->gnome = sd_uris(d, "\n", cut ? "cut\n" : "copy\n", &o->gnome_n);
    size_t n = 1;
    for (int i = 0; i < d->count; i++) n += strlen(d->file[i]) + 1;
    if ((o->text = malloc(n)) != NULL) {
        char *p = o->text;
        for (int i = 0; i < d->count; i++) p += sprintf(p, "%s%s", i ? "\n" : "", d->file[i]);
    }
    plat_clip_data_release(d);
    if (!o->uris || !o->gnome || !o->text) { drop(o); return px_fail(PLAT_ERR_NOT_ENOUGH_MEMORY); }
    watch();
    plat_atomic_inc(&seq);
    return SDL_SetClipboardData(give, drop, o, mimes, 5) || px_fail(PLAT_ERR_GEN_FAILURE);
}

/* ---- what is there ---- */

static bool has(const char *mime) { return SDL_HasClipboardData(mime); }

/* The format can have bytes with no NUL at the end: SDL adds one. Free with SDL_free. */
static char *read_format(const char *mime, size_t *n) {
    char *p = has(mime) ? SDL_GetClipboardData(mime, n) : NULL;
    if (p && !*n) { SDL_free(p); p = NULL; }
    return p;
}

PlatClipData *plat_clip_get(void) {
    if (plat_test_run() && test_files) { test_files->refs++; return test_files; }
    PlatClipData *d = sd_data();
    size_t n;
    if (!d) return NULL;
    char *p = read_format(GNOME, &n);
    if (p) { sd_read_uris(d, p, n); SDL_free(p); }
    if (!d->count && (p = read_format(URIS, &n)) != NULL) {
        sd_read_uris(d, p, n);
        SDL_free(p);
        if (d->count && (p = read_format(KDE, &n)) != NULL) { d->effect = p[0] == '1' ? PLAT_CLIP_EFFECT_MOVE : PLAT_CLIP_EFFECT_COPY; SDL_free(p); }
    }
    return d;
}

int plat_clip_get_files(PlatChar ***out, uint32_t *effect, void *owner) {
    (void)owner;
    *out = NULL;
    PlatClipData *d = plat_clip_get();
    int n = d ? plat_dnd_files(d, out) : 0;
    if (n && effect && d->effect) *effect = d->effect;
    plat_clip_data_release(d);
    return n;
}

/* The data of an X11 clipboard ends with its owner. A clipboard manager keeps text; files stay only while Conqueror runs. */
void plat_clip_flush(void) {}
bool plat_clip_has_files(void) { return plat_test_run() ? test_files != NULL : has(GNOME) || has(URIS); }
bool plat_clip_has_text(void) { return SDL_HasClipboardText(); }
bool plat_clip_has_image(void) { return has("image/png") || has("image/bmp") || has("image/jpeg"); }

PlatChar *plat_clip_text(void *owner) {
    (void)owner;
    char *t = SDL_GetClipboardText();
    PlatChar *w = t && *t ? px_wide(t) : NULL;
    SDL_free(t);
    return w;
}
void *plat_clip_png(void *owner, uint32_t *count) {
    static const char *const other[] = { "image/bmp", "image/jpeg" };
    (void)owner;
    size_t n;
    char *p = read_format("image/png", &n);
    void *out = NULL;
    if (p && n > 8 && !memcmp(p, "\211PNG", 4)) {
        if ((out = malloc(n)) != NULL) { memcpy(out, p, n); *count = (uint32_t)n; }
    }
    SDL_free(p);
    for (int i = 0; i < 2 && !out; i++) {
        if (!(p = read_format(other[i], &n))) continue;
        out = lx_to_png(p, n, count);
        SDL_free(p);
    }
    return out;
}
void *plat_clip_encode_png(void *bitmap, uint32_t *count) { (void)bitmap; *count = 0; return NULL; }   /* there is no HBITMAP */
uint32_t plat_clip_seq(void) { watch(); return (uint32_t)plat_atomic_get(&seq); }
void plat_clip_moved(uint32_t s, void *owner) {
    (void)owner;
    if (s != plat_clip_seq()) return;
    if (plat_test_run()) test_put(NULL);
    else SDL_ClearClipboardData();
}

/* The block of files: a count and the strings. */
void *plat_clip_hdrop_make(const PlatChar *const *paths, int count) { return from_paths(paths, count); }
int plat_clip_hdrop_read(void *block, PlatChar ***out) { return plat_dnd_files(block, out); }

/* ---- files without a path: no program on this system offers them in a common format ---- */

bool plat_clip_has_virtual_files(void) { return false; }
bool plat_clip_data_has_virtual_files(PlatClipData *d) { (void)d; return false; }
uint32_t plat_clip_virtual_list(PlatClipData *d, PlatClipVirtual **out, int *count) { (void)d; *out = NULL; *count = 0; return PLAT_ERR_INVALID_DATA; }
uint32_t plat_clip_virtual_save(PlatClipData *d, int i, PlatFile *f, bool known, uint64_t expected, PlatAtomic *cancel, uint64_t *total) {
    (void)d; (void)i; (void)f; (void)known; (void)expected; (void)cancel;
    *total = 0;
    return PLAT_ERR_NOT_SUPPORTED;
}
