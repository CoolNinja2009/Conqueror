/* project.c: an edit as a file (docs/notes/video-editor.md, section "Project files").
 *
 * The file is UTF-8 text. The first line is "conqueror-video-edit 1". Each other line is a word and "name=value" pairs with
 * one space between them. A value has %XX for each byte that is a space, "%", "=" or a control character. A reader ignores
 * the words and the names that it does not know. The videos stay where they are: the file has their paths, and also the path
 * from the folder of the project when the video is in it, so that the folder can move.
 *
 * A project file never replaces another kind of file: the save looks at the first line of the file that is there. */
#include "vedit_in.h"

#define MAGIC "conqueror-video-edit "
enum { VERSION = 1, FILE_MAX = 16 << 20 };
#define COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))

static void set_err(char *err, int cap, const char *t) { if (err && cap > 0) snprintf(err, (size_t)cap, "%s", t); }

bool vedit_is_project(const wchar_t *path) {
    size_t n = path ? wcslen(path) : 0, e = wcslen(VEDIT_PROJECT_EXT);
    return n > e && !_wcsicmp(path + n - e, VEDIT_PROJECT_EXT);
}

/* ---- write --------------------------------------------------------------------------------------------------------- */

static void put_text(Buf *b, const char *key, const char *v) {
    b_add(b, " "); b_add(b, key); b_add(b, "=");
    char t[4] = { 0 };
    for (const unsigned char *c = (const unsigned char *)v; *c; c++) {
        if (*c <= ' ' || *c == '%' || *c == '=' || *c == 127) snprintf(t, sizeof t, "%%%02X", *c);
        else { t[0] = (char)*c; t[1] = 0; }
        b_add(b, t);
    }
}
static void put_wide(Buf *b, const char *key, const wchar_t *v) {
    char *u = malloc(VEDIT_PATH * 3);
    if (!u) { b->bad = true; return; }
    u8_from_w(u, VEDIT_PATH * 3, v, -1);
    put_text(b, key, u);
    free(u);
}
static void put_int(Buf *b, const char *key, long long v) { b_fmt(b, " %s=%lld", key, v); }
static void put_num(Buf *b, const char *key, double v, double def) { if (v != def) b_fmt(b, " %s=%.9g", key, v); }
static void put_flag(Buf *b, const char *key, int v) { if (v) b_fmt(b, " %s=%d", key, v); }

/* The part of path after the folder of the project, or NULL when the file is in another folder. */
static const wchar_t *relative(const wchar_t *path, const wchar_t *project) {
    wchar_t dir[VEDIT_PATH];
    if (!project || !project[0] || !path_parent(project, dir, VEDIT_PATH)) return NULL;
    size_t n = wcslen(dir);
    if (!n || wcslen(path) <= n || _wcsnicmp(path, dir, n) != 0) return NULL;
    if (plat_is_sep(dir[n - 1])) return path + n;
    return plat_is_sep(path[n]) ? path + n + 1 : NULL;
}

static void put_file(Buf *b, const wchar_t *path, const wchar_t *project) {
    put_wide(b, "path", path);
    const wchar_t *r = relative(path, project);
    if (r) {   /* with "/" on each system */
        wchar_t t[VEDIT_PATH];
        wcscpy(t, r);
        for (wchar_t *c = t; *c; c++) if (plat_is_sep(*c)) *c = L'/';
        put_wide(b, "rel", t);
    }
}

char *vedit_project_text(const VeditList *l, const VeditProject *x, const wchar_t *project) {
    Buf b = { 0 };
    b_fmt(&b, MAGIC "%d\n", VERSION);
    b_add(&b, "edit");
    put_int(&b, "playhead", x ? x->playhead_us : 0);
    put_int(&b, "keyframes", l->on_keys);
    if (x && x->saved_as[0]) put_wide(&b, "saved_as", x->saved_as);
    b_add(&b, "\n");
    for (int i = 0; i < l->nsources; i++) {
        b_add(&b, "video"); put_file(&b, l->sources[i].path, project);
        put_flag(&b, "square", l->sources[i].coded_w > 0);   /* the crops of its clips count square pixels */
        b_add(&b, "\n");
    }
    for (int i = 0; i < l->nassets; i++) {
        b_add(&b, l->assets[i].kind == VEDIT_ASSET_SOUND ? "sound" : "picture"); put_file(&b, l->assets[i].path, project); b_add(&b, "\n");
    }
    for (int i = 0; i < l->nclips; i++) {
        const VeditClip *c = &l->clips[i];
        const VeditFilters *f = &c->fx;
        b_add(&b, "clip");
        put_int(&b, "video", c->source); put_int(&b, "in", c->in_us); put_int(&b, "out", c->out_us);
        if (c->trans) { put_int(&b, "transition", c->trans); put_int(&b, "transition_us", c->trans_us); }
        if (f->crop_w > 0) { put_int(&b, "crop_w", f->crop_w); put_int(&b, "crop_h", f->crop_h); put_int(&b, "crop_x", f->crop_x); put_int(&b, "crop_y", f->crop_y); }
        put_flag(&b, "rotate", f->rotate); put_flag(&b, "flip_h", f->flip_h); put_flag(&b, "flip_v", f->flip_v);
        put_flag(&b, "mute", f->mute); put_flag(&b, "reverse", f->reverse); put_flag(&b, "steady", f->steady);
        put_num(&b, "speed", f->speed, 1); put_num(&b, "brightness", f->brightness, 0); put_num(&b, "contrast", f->contrast, 1);
        put_num(&b, "saturation", f->saturation, 1); put_num(&b, "gain", f->gain_db, 0); put_num(&b, "fade_in", f->fade_in_s, 0);
        put_num(&b, "fade_out", f->fade_out_s, 0); put_num(&b, "loudness", f->loud_db, 0);
        b_add(&b, "\n");
    }
    for (int i = 0; i < l->novers; i++) {
        const VeditOver *o = &l->overs[i];
        b_add(&b, o->kind == VEDIT_OVER_TITLE ? "title" : "logo");
        put_int(&b, "from", o->start_us); put_int(&b, "to", o->end_us);
        b_fmt(&b, " x=%.6g y=%.6g size=%.6g opacity=%.6g", o->x, o->y, o->size, o->opacity);
        if (o->kind == VEDIT_OVER_PICTURE) put_int(&b, "file", o->asset);
        else {
            b_fmt(&b, " color=%06X", (unsigned)(o->color & 0xFFFFFF));
            put_flag(&b, "box", o->box); put_flag(&b, "font", o->font); put_flag(&b, "fade", o->fade);
            put_text(&b, "text", o->text);
        }
        b_add(&b, "\n");
    }
    if (l->music.on) {
        const VeditMusic *m = &l->music;
        b_add(&b, "music");
        put_int(&b, "file", m->asset); put_int(&b, "at", m->at_us); put_int(&b, "in", m->in_us);
        put_flag(&b, "duck", m->duck); put_flag(&b, "loop", m->loop);
        put_num(&b, "gain", m->gain_db, 0); put_num(&b, "fade_in", m->fade_in_s, 0); put_num(&b, "fade_out", m->fade_out_s, 0);
        b_add(&b, "\n");
    }
    for (int i = 0; i < l->nmarkers; i++) { b_add(&b, "marker"); put_int(&b, "at", l->markers[i]); b_add(&b, "\n"); }
    if (b.bad) { free(b.p); return NULL; }
    return b.p;
}

/* 1: the file is a project, 0: another file, -1: no file. */
static int kind_of_file(const wchar_t *api) {
    PlatFile *f = plat_file_open(api, PLAT_OPEN_READ | PLAT_SHARE_ALL);
    if (!f) return plat_attrs(api) == PLAT_ATTR_INVALID ? -1 : 0;
    char t[sizeof MAGIC] = { 0 };
    uint32_t got = 0;
    bool ok = plat_file_read(f, t, (uint32_t)strlen(MAGIC), &got) && got == strlen(MAGIC) && !memcmp(t, MAGIC, got);
    plat_file_close(f);
    return ok ? 1 : 0;
}

bool vedit_project_write(const char *text, const wchar_t *path, char *err, int cap) {
    wchar_t api[VEDIT_PATH + 8], tmp[VEDIT_PATH + 64], tapi[VEDIT_PATH + 72], guid[39];
    set_err(err, cap, "");
    if (!text || !path || !path[0] || wcslen(path) >= VEDIT_PATH || !plat_guid_text(guid)) { set_err(err, cap, "Couldn't save the project."); return false; }
    path_for_api(api, COUNT(api), path);
    int there = kind_of_file(api);
    if (there == 0) { set_err(err, cap, "A file with this name is there, and it isn't a video project. Choose another name."); return false; }
    /* A short name of its own: the name of the project can have the full 255 characters. */
    wchar_t dir[VEDIT_PATH], leaf[40];
    _snwprintf(leaf, COUNT(leaf) - 1, L".conqueror-%.8ls.tmp", guid + 1);
    leaf[COUNT(leaf) - 1] = 0;
    if (!path_parent(path, dir, VEDIT_PATH) || !path_join(tmp, COUNT(tmp), dir, leaf)) { set_err(err, cap, "Couldn't save the project."); return false; }
    path_for_api(tapi, COUNT(tapi), tmp);
    PlatFile *f = plat_file_open(tapi, PLAT_OPEN_WRITE | PLAT_CREATE_NEW);
    bool ok = f && plat_file_write_all(f, text, strlen(text)) && plat_file_flush(f);
    PlatErr e = ok ? PLAT_ERR_SUCCESS : plat_last_error();
    if (f) plat_file_close(f);
    if (ok) {
        if (there == 1) {
            e = plat_replace_file(api, tapi);
            if (e == PLAT_ERR_INVALID_FUNCTION || e == PLAT_ERR_NOT_SUPPORTED) e = plat_move(tapi, api, PLAT_MOVE_REPLACE) ? PLAT_ERR_SUCCESS : plat_last_error();
        } else e = plat_move(tapi, api, 0) ? PLAT_ERR_SUCCESS : plat_last_error();
        ok = e == PLAT_ERR_SUCCESS;
    }
    if (ok) return true;
    if (f) plat_delete_file(tapi);
    set_err(err, cap, e == PLAT_ERR_DISK_FULL || e == PLAT_ERR_HANDLE_DISK_FULL ? "Couldn't save the project. The disk is full."
                      : e == PLAT_ERR_ACCESS_DENIED || e == PLAT_ERR_WRITE_PROTECT ? "Couldn't save the project. Conqueror can't write to this folder."
                      : "Couldn't save the project.");
    return false;
}

bool vedit_project_save(const VeditList *l, const VeditProject *x, const wchar_t *path, char *err, int cap) {
    char *t = vedit_project_text(l, x, path);
    bool ok = vedit_project_write(t, path, err, cap);
    free(t);
    return ok;
}

/* ---- read ---------------------------------------------------------------------------------------------------------- */

typedef struct Pair { char *key, *val; } Pair;
typedef struct Line { char *word; Pair p[40]; int n; } Line;

static int hex(int c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; }

static void split_line(char *s, Line *out) {
    out->n = 0;
    out->word = s;
    s = strchr(s, ' ');
    while (s) {
        *s++ = 0;
        char *next = strchr(s, ' ');
        if (next) *next = 0;
        char *eq = strchr(s, '=');
        if (eq && out->n < COUNT(out->p)) {
            *eq = 0;
            char *w = eq + 1;
            out->p[out->n].key = s;
            out->p[out->n++].val = w;
            for (const char *r = w; *r; r++) {
                if (*r == '%' && hex(r[1]) >= 0 && hex(r[2]) >= 0) { *w++ = (char)(hex(r[1]) * 16 + hex(r[2])); r += 2; }
                else *w++ = *r;
            }
            *w = 0;
        }
        if (next) *next = ' ';
        s = next;
    }
}
static const char *get(const Line *l, const char *key) {
    for (int i = 0; i < l->n; i++) if (!strcmp(l->p[i].key, key)) return l->p[i].val;
    return NULL;
}
static int64_t get_int(const Line *l, const char *key, int64_t def) { const char *v = get(l, key); return v ? strtoll(v, NULL, 10) : def; }
static double get_num(const Line *l, const char *key, double def, double lo, double hi) {
    const char *v = get(l, key);
    double d = v ? strtod(v, NULL) : def;
    if (!(d >= lo)) return v && d < lo ? lo : def;   /* also not a number */
    return d > hi ? hi : d;
}
static int get_flag(const Line *l, const char *key) { return get_int(l, key, 0) != 0; }

/* The server of "\\server\share\...", for a path that Windows opens over the network. */
bool vedit_server_of(const wchar_t *path, wchar_t *out, int cap) {
    out[0] = 0;
    if (PLAT_ROOT_LEN == 1 || !path || path[0] != PLAT_SEP || path[1] != PLAT_SEP) return false;
    size_t n = 0;
    while (path[2 + n] && path[2 + n] != PLAT_SEP && path[2 + n] != L'/') n++;
    if (!n || (int)n >= cap || wcschr(L"?.", path[2]) || wmemchr(path + 2, L'|', n)) return false;
    wmemcpy(out, path + 2, n);
    out[n] = 0;
    return true;
}

bool vedit_server_known(const wchar_t *list, const wchar_t *server) {
    size_t n = wcslen(server);
    for (const wchar_t *s = list; s && *s; s = wcschr(s, L'|')) {
        while (*s == L'|') s++;
        if (n && !_wcsnicmp(s, server, n) && s[n] == L'|') return true;
        if (!*s) break;
    }
    return false;
}

/* A project can come from another person. Its paths may name a file on a drive, or on a server that the user knows: the one
 * of the project itself, or one of the list. Another server would get a sign-in of Windows. */
static bool path_ok(const wchar_t *p, const wchar_t *project, const wchar_t *servers) {
#ifndef _WIN32
    (void)project; (void)servers;
    return p[0] == L'/';
#else
    if (((p[0] | 32) >= L'a' && (p[0] | 32) <= L'z') && p[1] == L':' && p[2] == PLAT_SEP) return true;
    wchar_t a[256], b[256];
    if (!vedit_server_of(p, a, 256)) return false;
    return vedit_server_known(servers, a) || (vedit_server_of(project, b, 256) && !_wcsicmp(a, b));
#endif
}

/* True for a path with a ".." part. A name such as "my..clip.mp4" is a good name. */
static bool goes_up(const wchar_t *rel) {
    for (const wchar_t *c = rel; *c; c++) {
        if (c != rel && !plat_is_sep(c[-1])) continue;
        if (c[0] == L'.' && c[1] == L'.' && (!c[2] || plat_is_sep(c[2]))) return true;
    }
    return false;
}

/* The path of a "video", "sound" or "picture" line: the path, else the one from the folder of the project, else a file with
 * the same name in this folder. */
static void read_path(const Line *l, const wchar_t *project, const wchar_t *servers, wchar_t *out) {
    wchar_t dir[VEDIT_PATH], t[VEDIT_PATH], api[VEDIT_PATH + 8];
    out[0] = 0;
    const char *p = get(l, "path"), *r = get(l, "rel");
    if (p) w_from_u8(out, VEDIT_PATH, p, -1);
    if (!project || !project[0] || !path_parent(project, dir, VEDIT_PATH)) return;
    bool safe = path_ok(out, project, servers);
    path_for_api(api, COUNT(api), out);
    if (safe && plat_attrs(api) != PLAT_ATTR_INVALID) return;
    for (int i = 0; i < 2; i++) {
        wchar_t rel[VEDIT_PATH];
        if (i == 0) { if (!r) continue; w_from_u8(rel, VEDIT_PATH, r, -1); if (goes_up(rel)) continue; for (wchar_t *c = rel; *c; c++) if (*c == L'/') *c = PLAT_SEP; }
        else wcscpy(rel, path_leaf(out));
        if (!rel[0] || !path_join(t, VEDIT_PATH, dir, rel)) continue;
        path_for_api(api, COUNT(api), t);
        if (plat_attrs(api) != PLAT_ATTR_INVALID) { wcscpy(out, t); return; }
    }
    if (!safe && path_join(t, VEDIT_PATH, dir, path_leaf(out))) wcscpy(out, t);   /* the message names it, and nothing opens the first path */
    else if (!safe) out[0] = 0;
}

VeditList *vedit_project_parse(const char *text, const wchar_t *project, const wchar_t *servers, VeditProject *x, char *err, int cap) {
    set_err(err, cap, "");
    memset(x, 0, sizeof *x);
    if (!text || strncmp(text, MAGIC, strlen(MAGIC)) != 0) { set_err(err, cap, "This file isn't a video project."); return NULL; }
    if (atoi(text + strlen(MAGIC)) > VERSION) { set_err(err, cap, "This project is from a newer version of Conqueror."); return NULL; }
    char *copy = _strdup(text);
    VeditList *l = vedit_list_new();
    VeditClip *clips = calloc(VEDIT_MAX_CLIPS, sizeof *clips);
    if (!copy || !l || !clips) { free(copy); vedit_list_free(l); free(clips); set_err(err, cap, "There isn't enough memory."); return NULL; }
    l->clips = clips;
    l->cap = VEDIT_MAX_CLIPS;
    bool bad = false;
    for (char *p = strchr(copy, '\n'); p && !bad;) {
        char *s = ++p;
        p = strchr(s, '\n');
        if (p) *p = 0;
        size_t n = strlen(s);
        if (n && s[n - 1] == '\r') s[n - 1] = 0;
        if (!*s) continue;
        Line q;
        split_line(s, &q);
        if (!strcmp(q.word, "edit")) {
            x->playhead_us = get_int(&q, "playhead", 0);
            l->on_keys = get_int(&q, "keyframes", 1) != 0;
            const char *as = get(&q, "saved_as");
            if (as) w_from_u8(x->saved_as, VEDIT_PATH, as, -1);
        } else if (!strcmp(q.word, "video")) {
            if (l->nsources >= VEDIT_MAX_SOURCES) { bad = true; break; }
            l->sources[l->nsources].square_crop = get_flag(&q, "square") != 0;
            read_path(&q, project, servers, l->sources[l->nsources++].path);
        } else if (!strcmp(q.word, "sound") || !strcmp(q.word, "picture")) {
            if (l->nassets >= VEDIT_MAX_ASSETS) { bad = true; break; }
            VeditAsset *a = &l->assets[l->nassets++];
            a->kind = q.word[0] == 's' ? VEDIT_ASSET_SOUND : VEDIT_ASSET_PICTURE;
            read_path(&q, project, servers, a->path);
        } else if (!strcmp(q.word, "clip")) {
            int64_t src = get_int(&q, "video", -1), in = get_int(&q, "in", 0), end = get_int(&q, "out", 0);
            if (l->nclips >= VEDIT_MAX_CLIPS || src < 0 || src >= l->nsources || end <= in) { bad = true; break; }
            VeditClip *c = &l->clips[l->nclips++];
            VeditFilters *f = &c->fx;
            vedit_filters_reset(f);
            c->source = (int)src;
            c->in_us = in;
            c->out_us = end;
            c->trans = (int)get_num(&q, "transition", 0, 0, VEDIT_TRANS_COUNT - 1);
            c->trans_us = c->trans ? (int64_t)get_num(&q, "transition_us", 1e6, 1e5, 5e6) : 0;
            f->crop_w = (int)get_num(&q, "crop_w", 0, 0, 1 << 20); f->crop_h = (int)get_num(&q, "crop_h", 0, 0, 1 << 20);
            f->crop_x = (int)get_num(&q, "crop_x", 0, 0, 1 << 20); f->crop_y = (int)get_num(&q, "crop_y", 0, 0, 1 << 20);
            f->rotate = ((int)get_num(&q, "rotate", 0, 0, 270)) / 90 * 90;
            f->flip_h = get_flag(&q, "flip_h"); f->flip_v = get_flag(&q, "flip_v"); f->mute = get_flag(&q, "mute");
            f->reverse = get_flag(&q, "reverse"); f->steady = get_flag(&q, "steady");
            f->speed = get_num(&q, "speed", 1, 0.25, 4); f->brightness = get_num(&q, "brightness", 0, -1, 1);
            f->contrast = get_num(&q, "contrast", 1, 0.5, 2); f->saturation = get_num(&q, "saturation", 1, 0, 3);
            f->gain_db = get_num(&q, "gain", 0, -30, 30); f->fade_in_s = get_num(&q, "fade_in", 0, 0, 10);
            f->fade_out_s = get_num(&q, "fade_out", 0, 0, 10); f->loud_db = get_num(&q, "loudness", 0, -20, 20);
        } else if (!strcmp(q.word, "title") || !strcmp(q.word, "logo")) {
            if (l->novers >= VEDIT_MAX_OVERS) { bad = true; break; }
            VeditOver o;
            memset(&o, 0, sizeof o);
            o.kind = q.word[0] == 't' ? VEDIT_OVER_TITLE : VEDIT_OVER_PICTURE;
            o.start_us = get_int(&q, "from", 0);
            o.end_us = get_int(&q, "to", 0);
            o.x = get_num(&q, "x", 0.5, -1, 2); o.y = get_num(&q, "y", 0.5, -1, 2);
            o.size = get_num(&q, "size", 0.1, 0.01, 2); o.opacity = get_num(&q, "opacity", 1, 0, 1);
            o.asset = (int)get_int(&q, "file", 0);
            if (o.kind == VEDIT_OVER_TITLE) o.color = (uint32_t)strtoul(get(&q, "color") ? get(&q, "color") : "FFFFFF", NULL, 16) & 0xFFFFFF;
            o.box = get_flag(&q, "box"); o.fade = get_flag(&q, "fade");
            o.font = (int)get_num(&q, "font", 0, 0, VEDIT_FONTS - 1);
            snprintf(o.text, sizeof o.text, "%s", get(&q, "text") ? get(&q, "text") : "");
            if (o.start_us < 0 || o.end_us <= o.start_us || (o.kind == VEDIT_OVER_PICTURE && (o.asset < 0 || o.asset >= l->nassets || l->assets[o.asset].kind != VEDIT_ASSET_PICTURE))) { bad = true; break; }
            l->overs[l->novers++] = o;
        } else if (!strcmp(q.word, "music")) {
            VeditMusic *m = &l->music;
            m->on = 1;
            m->asset = (int)get_int(&q, "file", -1);
            m->at_us = get_int(&q, "at", 0); m->in_us = get_int(&q, "in", 0);
            m->duck = get_flag(&q, "duck"); m->loop = get_flag(&q, "loop");
            m->gain_db = get_num(&q, "gain", 0, -40, 30); m->fade_in_s = get_num(&q, "fade_in", 0, 0, 30); m->fade_out_s = get_num(&q, "fade_out", 0, 0, 30);
            if (m->asset < 0 || m->asset >= l->nassets || l->assets[m->asset].kind != VEDIT_ASSET_SOUND || m->at_us < 0 || m->in_us < 0) bad = true;
        } else if (!strcmp(q.word, "marker")) {
            int64_t at = get_int(&q, "at", -1);
            if (at >= 0 && l->nmarkers < VEDIT_MAX_MARKERS && (!l->nmarkers || at > l->markers[l->nmarkers - 1])) l->markers[l->nmarkers++] = at;
        }
    }
    free(copy);
    if (l->nclips) l->clips[0].trans = VEDIT_TRANS_NONE, l->clips[0].trans_us = 0;
    if (bad || !l->nsources) { vedit_list_free(l); set_err(err, cap, "The project is damaged."); return NULL; }
    return l;
}

static void missing(char *err, int cap, const wchar_t *path) {
    char name[600];
    u8_from_w(name, (int)sizeof name, path_leaf(path), -1);
    if (err && cap > 0) snprintf(err, (size_t)cap, "Couldn't find %s. Put it into the folder of the project, then open the project again.", name[0] ? name : "a video");
}

static bool exists(const wchar_t *path) {
    wchar_t api[VEDIT_PATH + 8];
    path_for_api(api, COUNT(api), path);
    uint32_t a = path[0] ? plat_attrs(api) : PLAT_ATTR_INVALID;
    return a != PLAT_ATTR_INVALID && !(a & PLAT_ATTR_DIRECTORY);
}

/* Removes the files that the edit does not use now (their clips were deleted): a project does not fail because of them. */
static void drop_unused(VeditList *l) {
    int at[VEDIT_MAX_SOURCES > VEDIT_MAX_ASSETS ? VEDIT_MAX_SOURCES : VEDIT_MAX_ASSETS], n = 0;
    for (int i = 0; l->nclips && i < l->nsources; i++) {
        bool used = false;
        for (int k = 0; k < l->nclips; k++) used = used || l->clips[k].source == i;
        at[i] = n;
        if (used && n++ != i) l->sources[n - 1] = l->sources[i];
    }
    if (l->nclips) l->nsources = n;
    for (int k = 0; k < l->nclips; k++) l->clips[k].source = at[l->clips[k].source];
    n = 0;
    for (int i = 0; i < l->nassets; i++) {
        bool used = l->music.on && l->music.asset == i;
        for (int k = 0; k < l->novers; k++) used = used || (l->overs[k].kind == VEDIT_OVER_PICTURE && l->overs[k].asset == i);
        at[i] = n;
        if (used && n++ != i) l->assets[n - 1] = l->assets[i];
    }
    l->nassets = n;
    if (l->music.on) l->music.asset = at[l->music.asset];
    for (int k = 0; k < l->novers; k++) if (l->overs[k].kind == VEDIT_OVER_PICTURE) l->overs[k].asset = at[l->overs[k].asset];
}

/* The project is from before the square pixels: its crop counts the stored pixels. */
static void square_crop(const VeditSource *s, VeditFilters *f) {
    bool turned = s->rotation == 90 || s->rotation == 270;
    double k = (double)s->width / s->coded_w;
    int *at = turned ? &f->crop_y : &f->crop_x, *size = turned ? &f->crop_h : &f->crop_w;
    if (f->crop_w <= 0 || f->crop_h <= 0) return;
    *at = (int)lround(*at * k / 2) * 2;
    *size = (int)lround(*size * k / 2) * 2;
    if (*size < 2) *size = 2;
}

VeditList *vedit_project_open(const wchar_t *path, const wchar_t *ffprobe, const wchar_t *servers, VeditProject *x, volatile long *stop, char *err, int cap) {
    wchar_t api[VEDIT_PATH + 8];
    path_for_api(api, COUNT(api), path);
    PlatFile *f = plat_file_open(api, PLAT_OPEN_READ | PLAT_SHARE_ALL);
    uint64_t size = 0;
    char *text = NULL;
    bool ok = f && plat_file_size(f, &size) && size < FILE_MAX && (text = malloc((size_t)size + 1)) != NULL && plat_file_read_all(f, text, (size_t)size);
    if (f) plat_file_close(f);
    if (!ok) { free(text); set_err(err, cap, "Couldn't read the project."); return NULL; }
    text[size] = 0;
    VeditList *l = vedit_project_parse(text, path, servers, x, err, cap);
    free(text);
    if (!l) return NULL;
    drop_unused(l);
    for (int i = 0; i < l->nsources + l->nassets; i++) {
        wchar_t p[VEDIT_PATH];
        wcscpy(p, i < l->nsources ? l->sources[i].path : l->assets[i - l->nsources].path);
        if (stop && *stop) goto fail;
        if (!exists(p)) { missing(err, cap, p); goto fail; }
        if (i < l->nsources) {
            VeditSource *s = &l->sources[i];
            bool square = s->square_crop;
            if (!vedit_probe_source(ffprobe, p, s, stop, err, cap)) { s->keys = NULL; goto fail; }
            if (!square && s->coded_w > 0)
                for (int k = 0; k < l->nclips; k++) if (l->clips[k].source == i) square_crop(s, &l->clips[k].fx);
            s->keys = vedit_keys_new();
            if (!s->keys) { set_err(err, cap, "There isn't enough memory."); goto fail; }
        } else {
            VeditAsset *a = &l->assets[i - l->nsources];
            if (!vedit_probe_asset(ffprobe, p, a->kind, a, stop, err, cap)) goto fail;
        }
    }
    /* A video that became shorter: its clips end earlier, or go. */
    int n = 0;
    for (int i = 0; i < l->nclips; i++) {
        VeditClip c = l->clips[i];
        const VeditSource *s = &l->sources[c.source];
        int64_t end = s->start_us + s->duration_us;
        if (c.in_us < s->start_us) c.in_us = s->start_us;
        if (c.out_us > end) c.out_us = end;
        if (l->clips[i].out_us - c.out_us > vedit_min_clip_us(s) || c.in_us - l->clips[i].in_us > vedit_min_clip_us(s)) x->lost++;
        if (c.out_us - c.in_us < vedit_min_clip_us(s)) continue;
        vedit_fit_crop(s, &c.fx);
        l->clips[n++] = c;
    }
    l->nclips = n;
    if (n) l->clips[0].trans = VEDIT_TRANS_NONE, l->clips[0].trans_us = 0;
    if (l->music.on && l->music.in_us >= l->assets[l->music.asset].duration_us) l->music.in_us = 0;
    return l;
fail:
    vedit_list_free(l);
    return NULL;
}
