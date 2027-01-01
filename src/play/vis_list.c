/* vis_list.c: the visualisers of the style Custom (vis_list.h).
 *
 * A visualiser has a file name: "halo" for a built-in one (visualizers/, in the program), and "rings.cqvis" or "Neon/rings.cqvis" for a file in the
 * folder of the user. A name has one folder at most, and it never leads out of the folder of the user (path_of). A file is read again when its time or its size changes. When the new
 * version has an error, the last correct one stays and the message shows. */
#include "vis_list.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kit.h"
#include "opts.h"
#include "vis.h"
#include "vis_custom.h"
#include "visualizers_builtin.h"
#include "../plat/plat.h"
#include "../plat/plat_launch.h"
#include "../plat/plat_shell.h"

#define AMBER BARE_RGBA(255, 196, 60, 255)

enum { BUILT = sizeof builtin_visualizers / sizeof builtin_visualizers[0], FILES = 300, NAME = 400, FOLDER = 128 };
static const char EXT[] = ".cqvis", FIRST[] = "halo", MINE[] = "My visualizers";
static const double LOOK_AGAIN = 0.5, SAVE_AFTER = 0.5;

typedef struct Item {
    char file[NAME];
    char folder[FOLDER];
    char name[64];             /* from the file, or the file name until it is read */
    uint64_t written, size;
    bool own, read, seen;
} Item;

typedef struct Saved { char file[NAME], values[VIS_SCRIPT_VALUES]; } Saved;

static struct {
    bool ready;
    PlatChar folder[PLAT_PATH_MAX];    /* "": there is no state folder */
    PlatChar conf[PLAT_PATH_MAX];
    char use[NAME];                    /* the chosen visualiser */
    char last[16];                     /* the style before the user turned the visualiser off */
    Saved *saved;
    int nsaved;
    double save_at;                    /* a slider moves: save later. 0: nothing to save */

    Item *items;
    int nitems;
    double scan_at;

    VisScript *script;
    char *text;                        /* of the script that runs */
    size_t len;
    char loaded[NAME];                 /* the file of script, also when its new version has an error */
    bool tried;                        /* use is read: written and size are of that version */
    uint64_t written, size;
    double look_at;
    char error[512];                   /* why the last version cannot be used */
} L;

/* ---- the saved choice and the settings --------------------------------------------------------------------------------- */

static Saved *saved_of(const char *file, bool make) {
    for (int i = 0; i < L.nsaved; i++) if (!strcmp(L.saved[i].file, file)) return &L.saved[i];
    if (!make) return NULL;
    Saved *more = realloc(L.saved, sizeof *more * (size_t)(L.nsaved + 1));
    if (!more) return NULL;
    L.saved = more;
    Saved *s = &L.saved[L.nsaved++];
    memset(s, 0, sizeof *s);
    snprintf(s->file, sizeof s->file, "%s", file);
    return s;
}

static void read_conf(void) {
    FILE *f = L.conf[0] ? _wfopen(L.conf, L"rb") : NULL;
    if (!f) return;
    char line[NAME + 16];
    Saved *s = NULL;
    while (fgets(line, sizeof line, f) && L.nsaved < 1000) {
        line[strcspn(line, "\r\n")] = 0;
        size_t n = strlen(line);
        if (line[0] == '[' && line[n - 1] == ']') {
            line[n - 1] = 0;
            s = line[1] ? saved_of(line + 1, true) : NULL;
        } else if (s) {
            size_t at = strlen(s->values);
            if (n && at + n + 2 < sizeof s->values) snprintf(s->values + at, sizeof s->values - at, "%s\n", line);
        } else if (!strncmp(line, "last=", 5)) snprintf(L.last, sizeof L.last, "%s", line + 5);
        else if (!strncmp(line, "use=", 4)) snprintf(L.use, sizeof L.use, "%s", line + 4);
    }
    fclose(f);
}

static void save_conf(void) {
    L.save_at = 0;
    PlatChar part[PLAT_PATH_MAX];
    if (!L.conf[0] || swprintf(part, PLAT_PATH_MAX, L"%ls.new", L.conf) < 0) return;
    FILE *f = _wfopen(part, L"wb");
    if (!f) return;
    bool ok = fprintf(f, "use=%s\nlast=%s\n", L.use, L.last) > 0;
    for (int i = 0; i < L.nsaved; i++)
        if (L.saved[i].values[0]) ok = fprintf(f, "[%s]\n%s", L.saved[i].file, L.saved[i].values) > 0 && ok;
    ok = fclose(f) == 0 && ok;
    if (!ok || !plat_move(part, L.conf, PLAT_MOVE_REPLACE)) plat_delete_file(part);
}

/* A setting changed. */
static void keep_values(void) {
    Saved *s = L.script ? saved_of(L.loaded, true) : NULL;
    if (s) vis_script_values(L.script, s->values, sizeof s->values);
    if (!L.save_at) L.save_at = bare_time() + SAVE_AFTER;
    bare_wake_in((float)SAVE_AFTER + 0.02f);
}

static void start(void) {
    if (L.ready) return;
    L.ready = true;
    snprintf(L.use, sizeof L.use, "%s", FIRST);
    if (!opts_state_file(L"player-visualizers.conf", L.conf)) L.conf[0] = 0;
    if (!opts_state_file(L"visualizers", L.folder)) L.folder[0] = 0;
    read_conf();
}

/* ---- files ------------------------------------------------------------------------------------------------------------- */

static int built_in(const char *file) {
    for (int i = 0; i < BUILT; i++) if (!strcmp(builtin_visualizers[i].id, file)) return i;
    return -1;
}

static bool is_visualizer(const char *name) {
    size_t n = strlen(name), e = sizeof EXT - 1;
    return n > e && !_stricmp(name + n - e, EXT);
}

static bool path_of(const char *file, PlatChar *out) {
    PlatChar name[NAME];
    const char *slash = strchr(file, '/');
    if (!L.folder[0] || strpbrk(file, "\\:") || (slash && (slash == file || strchr(slash + 1, '/') || !strncmp(file, "./", 2) || !strncmp(file, "../", 3))) ||
        plat_utf8_to_utf16(file, -1, name, NAME) <= 0) return false;
    for (PlatChar *p = name; *p; p++) if (*p == '/') *p = PLAT_SEP;
    int n = swprintf(out, PLAT_PATH_MAX, L"%ls" PLAT_SEPW L"%ls", L.folder, name);
    return n > 0 && n < PLAT_PATH_MAX;
}

/* "Neon/rings.cqvis" gives "rings.cqvis". */
static const char *leaf_of(const char *file) {
    const char *slash = strrchr(file, '/');
    return slash ? slash + 1 : file;
}

static void folder_of(const char *file, char out[FOLDER]) {
    int b = built_in(file);
    const char *slash = strchr(file, '/');
    if (b >= 0) snprintf(out, FOLDER, "%s", builtin_visualizers[b].folder);
    else if (slash) snprintf(out, FOLDER, "%.*s", (int)(slash - file), file);
    else snprintf(out, FOLDER, "%s", MINE);
}

/* The text of a file, for free. NULL: it cannot be read now, or (big) it is too large. */
static char *read_text(const PlatChar *path, size_t *len, bool *big) {
    *big = false;
    PlatFile *f = plat_file_open(path, PLAT_OPEN_READ | PLAT_SHARE_ALL);
    uint64_t size = 0;
    char *text = NULL;
    if (f && plat_file_size(f, &size)) {
        *big = size > VIS_SCRIPT_MAX;
        text = *big ? NULL : malloc((size_t)size + 1);
        if (text && !plat_file_read_all(f, text, (size_t)size)) { free(text); text = NULL; }
        if (text) text[size] = 0;
    }
    plat_file_close(f);
    *len = (size_t)size;
    return text;
}

static bool write_text(const PlatChar *path, const char *text, size_t n) {
    PlatFile *f = plat_file_open(path, PLAT_OPEN_WRITE | PLAT_CREATE_NEW);
    if (!f) return false;
    bool ok = plat_file_write_all(f, text, n);
    plat_file_close(f);
    if (!ok) plat_delete_file(path);
    return ok;
}

static int by_name(const void *a, const void *b) {
    const Item *x = a, *y = b;
    if (x->own != y->own) return x->own ? 1 : -1;
    int folder = _stricmp(x->folder, y->folder);
    return folder ? folder : _stricmp(x->file, y->file);
}

static Item *item_of(const char *file) {
    for (int i = 0; i < L.nitems; i++) if (!strcmp(L.items[i].file, file)) return &L.items[i];
    return NULL;
}

static void add_item(const char *file, uint64_t written, uint64_t size) {
    Item *it = item_of(file);
    if (!it) {
        if (L.nitems >= FILES) return;
        it = &L.items[L.nitems++];
        memset(it, 0, sizeof *it);
        snprintf(it->file, sizeof it->file, "%s", file);
        it->own = built_in(file) < 0;
        folder_of(file, it->folder);
        const char *leaf = leaf_of(file);
        snprintf(it->name, sizeof it->name, "%.*s", (int)(strlen(leaf) - (it->own ? sizeof EXT - 1 : 0)), leaf);
    }
    if (it->written != written || it->size != size) it->read = false;
    it->written = written;
    it->size = size;
    it->seen = true;
}

/* The files of the folder of the user, or of one folder in it (inside: its name). */
static void scan_folder(const PlatChar *path, const char *inside) {
    PlatDir *d = plat_dir_open(path, 0);
    PlatDirEntry e;
    while (d && plat_dir_next(d, &e)) {
        char name[NAME], file[NAME];
        if (plat_utf16_to_utf8(e.name, -1, name, NAME) <= 0) continue;
        if (!(e.attrs & PLAT_ATTR_DIRECTORY)) {
            int n = inside ? snprintf(file, NAME, "%s/%s", inside, name) : snprintf(file, NAME, "%s", name);
            if (n < NAME && is_visualizer(name)) add_item(file, e.written, e.size);
        } else if (!inside && name[0] != '.' && !(e.attrs & PLAT_ATTR_REPARSE_POINT) && strlen(name) < FOLDER) {
            PlatChar sub[PLAT_PATH_MAX];
            if (path_of(name, sub)) scan_folder(sub, name);
        }
    }
    if (d) plat_dir_close(d);
}

static void scan(void) {
    L.scan_at = bare_time() + 1;
    if (!L.items && !(L.items = calloc(FILES, sizeof *L.items))) return;
    for (int i = 0; i < L.nitems; i++) L.items[i].seen = false;
    for (int i = 0; i < BUILT; i++) add_item(builtin_visualizers[i].id, 0, builtin_visualizers[i].len);
    if (L.folder[0]) scan_folder(L.folder, NULL);
    int n = 0;
    for (int i = 0; i < L.nitems; i++) if (L.items[i].seen) L.items[n++] = L.items[i];
    L.nitems = n;
    qsort(L.items, (size_t)n, sizeof *L.items, by_name);
}

/* The name in one file of the list. One file in each frame, so that a full folder does not stop the window. */
static void read_one_name(void) {
    for (int i = 0; i < L.nitems; i++) {
        Item *it = &L.items[i];
        if (it->read) continue;
        it->read = true;
        int b = built_in(it->file);
        PlatChar path[PLAT_PATH_MAX];
        size_t n = b >= 0 ? builtin_visualizers[b].len : 0;
        bool big;
        char *own = b < 0 && path_of(it->file, path) ? read_text(path, &n, &big) : NULL;
        const char *text = b >= 0 ? builtin_visualizers[b].text : own;
        char why[256];
        VisScript *s = text ? vis_script_new(text, n, leaf_of(it->file), why, sizeof why) : NULL;
        if (s) snprintf(it->name, sizeof it->name, "%s", vis_script_name(s));
        vis_script_free(s);
        free(own);
        bare_wake();
        if (b < 0) return;
    }
}

/* ---- the chosen visualiser --------------------------------------------------------------------------------------------- */

static void drop_script(void) {
    vis_script_free(L.script);
    free(L.text);
    L.script = NULL;
    L.text = NULL;
    L.len = 0;
    L.loaded[0] = 0;
}

/* Takes text (from malloc). The script that runs stays when the new one has an error and is the same file. */
static void use_text(char *text, size_t n) {
    VisScript *s = vis_script_new(text, n, leaf_of(L.use), L.error, sizeof L.error);
    if (!s) {
        free(text);
        if (strcmp(L.loaded, L.use)) drop_script();
        return;
    }
    L.error[0] = 0;
    drop_script();
    L.script = s;
    L.text = text;
    L.len = n;
    snprintf(L.loaded, sizeof L.loaded, "%s", L.use);
    Saved *v = saved_of(L.use, false);
    if (v) vis_script_set_values(s, v->values);
    vis_custom_restart();
}

static void load(void) {
    int b = built_in(L.use);
    if (b >= 0) {
        if (L.tried) return;
        L.tried = true;
        char *text = malloc(builtin_visualizers[b].len + 1);
        if (!text) return;
        memcpy(text, builtin_visualizers[b].text, builtin_visualizers[b].len + 1);
        use_text(text, builtin_visualizers[b].len);
        return;
    }
    PlatChar path[PLAT_PATH_MAX];
    PlatStat st;
    if (!path_of(L.use, path) || !plat_stat(path, &st)) {   /* an editor can remove a file for a moment while it saves: the script stays */
        if (strcmp(L.loaded, L.use)) {
            drop_script();
            snprintf(L.error, sizeof L.error, "%s isn't in the folder of your visualizers.", L.use);
        }
        L.tried = false;
        return;
    }
    if (L.tried && st.written == L.written && st.size == L.size) return;
    size_t n;
    bool big;
    char *text = read_text(path, &n, &big);
    if (!text && !big) return;                              /* the editor writes it now: the next look reads it */
    L.tried = true;
    L.written = st.written;
    L.size = st.size;
    if (text) use_text(text, n);
    else {
        if (strcmp(L.loaded, L.use)) drop_script();
        snprintf(L.error, sizeof L.error, "%s is too large. A visualizer has 256 KB at most.", L.use);
    }
    bare_wake();
}

static void choose(const char *file) {
    snprintf(L.use, sizeof L.use, "%s", file);
    L.tried = false;
    L.look_at = 0;
    L.error[0] = 0;
    save_conf();
    load();
    vis_set_option("style", "custom");
    bare_wake();
}

void vis_list_step(void) {
    start();
    double t = bare_time();
    if (L.save_at && t >= L.save_at) save_conf();
    bool own = built_in(L.use) < 0;
    if (!L.tried || (own && t >= L.look_at)) {
        load();
        L.look_at = t + LOOK_AGAIN;
    }
    if (own) bare_wake_in((float)LOOK_AGAIN);
}

VisScript  *vis_list_script(void) { return L.script; }
const char *vis_list_name(void) { return L.script ? vis_script_name(L.script) : ""; }
const char *vis_list_error(void) { return L.error[0] ? L.error : L.script ? vis_script_error(L.script) : ""; }

size_t vis_list_copy(char *text, char *file, size_t cap, char *values) {
    if (!L.script || vis_script_error(L.script)[0]) return 0;
    memcpy(text, L.text, L.len);
    text[L.len] = 0;
    snprintf(file, cap, "%s", leaf_of(L.loaded));
    vis_script_values(L.script, values, VIS_SCRIPT_VALUES);
    return L.len;
}

void vis_list_remember(const char *style) {
    start();
    snprintf(L.last, sizeof L.last, "%s", style);
    save_conf();
}
const char *vis_list_last(void) { start(); return L.last; }

void vis_list_free(void) {
    if (L.save_at) save_conf();
    drop_script();
    free(L.items);
    free(L.saved);
    memset(&L, 0, sizeof L);
}

int vis_list_check(const wchar_t *path) {
    char name[NAME], out[1024];
    const wchar_t *leaf = path;
    for (const wchar_t *p = path; *p; p++) if (plat_is_sep(*p)) leaf = p + 1;
    if (plat_utf16_to_utf8(leaf, -1, name, NAME) <= 0) snprintf(name, sizeof name, "visualizer");
    size_t n;
    bool big;
    char *text = read_text(path, &n, &big);
    if (!text) {
        snprintf(out, sizeof out, big ? "%s is too large. A visualizer has 256 KB at most." : "Couldn't read %s.", name);
        plat_shell_result(out);
        return big ? 1 : 2;
    }
    bool ok = vis_script_check(text, n, name, out, sizeof out);
    free(text);
    plat_shell_result(out);
    return ok ? 0 : 1;
}

/* ---- new files --------------------------------------------------------------------------------------------------------- */

/* Writes a new file "<stem>.cqvis" or "<stem> 2.cqvis" and chooses it. It never replaces a file. */
static bool new_file(const char *stem, const char *text, size_t n) {
    if (!L.folder[0]) return false;
    plat_make_dirs(L.folder);
    for (int i = 1; i < 1000; i++) {
        char file[NAME];
        PlatChar path[PLAT_PATH_MAX];
        if (i == 1) snprintf(file, sizeof file, "%s%s", stem, EXT);
        else snprintf(file, sizeof file, "%s %d%s", stem, i, EXT);
        if (!path_of(file, path)) return false;
        if (plat_attrs(path) != PLAT_ATTR_INVALID) {
            size_t was;
            bool big;
            char *old = read_text(path, &was, &big);
            bool same = old && was == n && !memcmp(old, text, n);
            free(old);
            if (!same) continue;
        } else if (!write_text(path, text, n)) return false;
        choose(file);
        scan();
        return true;
    }
    return false;
}

/* A file of the user from a built-in visualiser, with a name of its own: name = "Halo" becomes name = "My Halo". */
static void copy_built_in(void) {
    int b = built_in(L.use);
    if (b < 0 || !L.script) return;
    const char *text = builtin_visualizers[b].text, *name = vis_script_name(L.script);
    size_t n = builtin_visualizers[b].len;
    char find[96], stem[80];
    snprintf(find, sizeof find, "name = \"%s\"", name);
    snprintf(stem, sizeof stem, "My %s", name);
    const char *at = strstr(text, find);
    char *own = malloc(n + 4);
    if (!own) return;
    size_t head = at ? (size_t)(at - text) + strlen("name = \"") : n;
    memcpy(own, text, head);
    if (at) {
        memcpy(own + head, "My ", 3);
        memcpy(own + head + 3, text + head, n - head);
        n += 3;
    }
    kit_say(new_file(stem, own, n) ? "Copied. Choose Edit to change it." : "Couldn't write to the folder of your visualizers.");
    free(own);
}

/* A file that the user got from a different person goes into the folder. */
static void add_file(const char *from) {
    PlatChar path[PLAT_PATH_MAX];
    size_t n = 0;
    bool big = false;
    char *text = plat_utf8_to_utf16(from, -1, path, PLAT_PATH_MAX) > 0 ? read_text(path, &n, &big) : NULL;
    char why[512] = "", stem[NAME];
    snprintf(stem, sizeof stem, "%s", kit_base_name(from));
    if (is_visualizer(stem)) stem[strlen(stem) - (sizeof EXT - 1)] = 0;
    VisScript *s = text ? vis_script_new(text, n, kit_base_name(from), why, sizeof why) : NULL;
    if (!text) kit_say(big ? "This file is too large. A visualizer has 256 KB at most." : "Couldn't read this file.");
    else if (!s) kit_say(bare_fmt("Couldn't use this file. %s", why));
    else if (!new_file(stem, text, n)) kit_say("Couldn't write to the folder of your visualizers.");
    vis_script_free(s);
    free(text);
}

static void edit(void) {
    PlatChar path[PLAT_PATH_MAX];
    if (path_of(L.use, path) && !plat_launch_edit(path) && !plat_launch_open(L.folder, NULL)) kit_say("Couldn't open this file.");
}

static void open_folder(void) {
    if (L.folder[0]) plat_make_dirs(L.folder);
    if (!L.folder[0] || !plat_launch_open(L.folder, NULL)) kit_say("Couldn't open the folder of your visualizers.");
}

/* ---- the rows ---------------------------------------------------------------------------------------------------------- */

static void number_row(int i, const VisSetting *s) {
    float v = (float)s->value, lo = (float)s->min, hi = (float)s->max, step = (float)s->step;
    char value[32];
    int places = s->step >= 1 && s->step == floor(s->step) ? 0 : s->step >= 0.1 ? 1 : 2;
    snprintf(value, sizeof value, "%.*f", places, s->value);
    bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER) {
        if (bare_slider(&v, lo, hi, .id = BARE_IDI("vis_set_number", i), .width = BARE_GROW, .a11y = { .label = s->label })) {
            bool key = bare_key_pressed(BARE_KEY_LEFT) || bare_key_pressed(BARE_KEY_RIGHT) || bare_key_pressed(BARE_KEY_UP) || bare_key_pressed(BARE_KEY_DOWN);
            double to = s->min + round((v - s->min) / step) * s->step;
            if (key && fabs(to - s->value) < s->step * 0.5) to = s->value + (v > s->value ? s->step : -s->step);   /* a key moves less than one step */
            vis_script_set(L.script, i, to);
            keep_values();
        }
        bare_row(.width = 44, .justify = BARE_END) bare_text(value, .size = 12, .color = BARE_WHITE, .nowrap = true);
    }
}

static void choice_row(int i, const VisSetting *s) {
    enum { LINE_WIDTH = 400 };
    for (int c = 0; c < s->nchoices;) {
        bare_row(.width = BARE_GROW, .gap = 6) {
            int used = 0;
            do {
                bool on = (int)s->value == c;
                if (opts_chip(BARE_IDI("vis_set_choice", i * 16 + c), s->choices[c], on, BARE_ROLE_RADIO) && !on) {
                    vis_script_set(L.script, i, c);
                    keep_values();
                }
                used += 26 + (int)strlen(s->choices[c]) * 7;
                c++;
            } while (c < s->nchoices && used + 26 + (int)strlen(s->choices[c]) * 7 <= LINE_WIDTH);
        }
    }
}

static BareColor colour(uint32_t c) { return BARE_RGBA(c >> 24, c >> 16 & 255, c >> 8 & 255, 255); }

static void colour_row(int i, const VisSetting *s) {
    bare_row(.width = BARE_GROW, .gap = 4, .align = BARE_CENTER) {
        for (int c = 0; vis_colour_name(c); c++) {
            bool on = (int)s->value == c;
            bare_row(.id = BARE_IDI("vis_set_colour", i * 32 + c), .width = 26, .height = 26, .radius = 13, .border = 2, .border_color = on ? BARE_WHITE : BARE_CLEAR,
                     .align = BARE_CENTER, .justify = BARE_CENTER, .hover = { .color = HOVER }, .cursor = BARE_CURSOR_HAND, .focusable = true,
                     .a11y = { .role = BARE_ROLE_RADIO, .label = vis_colour_name(c), .checked = on }) {
                if ((bare_this().clicked || kit_key_pressed(bare_this())) && !on) {
                    vis_script_set(L.script, i, c);
                    keep_values();
                }
                if (c == 1) kit_icon(IC_AUDIO, 13, BARE_WHITE);
                else bare_box(.width = 16, .height = 16, .radius = 8, .color = colour(c ? vis_colour_value(c) : s->colour));
            }
        }
        bare_row(.pad = { 0, 0, 0, 6 }) bare_text(vis_colour_name((int)s->value), .size = 12, .color = DIM, .nowrap = true);
    }
}

static void settings(void) {
    int n = vis_script_setting_count(L.script);
    bool changed = false;
    for (int i = 0; i < n; i++) {
        const VisSetting *s = vis_script_setting(L.script, i);
        changed = changed || s->value != s->def;
        if (s->kind == VIS_SET_SWITCH) {
            bare_row(.width = BARE_GROW, .pad = { 0, 10, 0, 0 })
                if (kit_switch(BARE_IDI("vis_set_switch", i), s->label, NULL, s->value != 0)) {
                    vis_script_set(L.script, i, s->value == 0);
                    keep_values();
                }
            continue;
        }
        bare_column(.width = BARE_GROW, .gap = 4, .pad = { 2, 14, 4, 2 }, .a11y = { .role = BARE_ROLE_GROUP, .label = s->label }) {
            bare_text(s->label, .size = 12, .color = DIM);
            if (s->kind == VIS_SET_NUMBER) number_row(i, s);
            else if (s->kind == VIS_SET_CHOICE) choice_row(i, s);
            else colour_row(i, s);
        }
    }
    if (changed) {
        bare_row(.pad = { 2, 0, 2, 2 }) {
            if (opts_chip(BARE_ID("vis_set_reset"), "Reset this visualizer", false, BARE_ROLE_BUTTON)) {
                vis_script_reset(L.script);
                keep_values();
            }
        }
    }
}

void vis_list_refresh(void) {
    start();
    const char *added = bare_file_chosen(BARE_ID("vis_add"));
    if (added && added[0]) add_file(added);
    if (!L.items || bare_time() >= L.scan_at) scan();
    bare_wake_in(1);
    read_one_name();
}

int vis_list_count(void) { return L.nitems; }

VisListItem vis_list_item(int i) {
    const Item *it = &L.items[i];
    return (VisListItem){ it->name, it->folder, it->file, it->own, vis_options()->style == VIS_STYLE_CUSTOM && !strcmp(it->file, L.use) };
}

void vis_list_choose(int i) {
    char file[NAME];
    snprintf(file, sizeof file, "%s", L.items[i].file);
    choose(file);
}

const char *vis_list_folder(void) {
    static char folder[FOLDER];
    start();
    folder_of(L.use, folder);
    return folder;
}

void vis_list_add_row(void) {
    bare_row(.gap = 6) {
        if (opts_chip(BARE_ID("vis_add_file"), "Add a file\xE2\x80\xA6", false, BARE_ROLE_BUTTON))
            bare_file_dialog(BARE_ID("vis_add"), BARE_FILE_OPEN, "Visualizers:cqvis", NULL);
        if (opts_chip(BARE_ID("vis_folder"), "Open folder", false, BARE_ROLE_BUTTON)) open_folder();
    }
}

void vis_list_rows(void) {
    vis_list_step();
    bool own = built_in(L.use) < 0;
    bare_column(.width = BARE_GROW, .gap = 8, .pad = { 0, 14, 4, 2 }) {
        const char *error = vis_list_error();
        if (error[0]) bare_text(error, .size = 12, .color = AMBER);
        if (L.error[0] && L.script) bare_text("The last correct version shows until you correct the file.", .size = 11, .color = DIM);
        bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER) {
            if (!own && opts_chip(BARE_ID("vis_copy"), "Make a copy to change", false, BARE_ROLE_BUTTON)) copy_built_in();
            if (own && opts_chip(BARE_ID("vis_edit"), "Edit", false, BARE_ROLE_BUTTON)) edit();
            if (L.script && vis_script_author(L.script)[0])
                bare_text(bare_fmt("Made by %s", vis_script_author(L.script)), .size = 12, .color = DIM, .nowrap = true, .ellipsis = true, .max_lines = 1);
        }
        if (own) bare_text("Save the file and the player shows the change at once. To share it, send the file.", .size = 11, .color = DIM);
    }
    if (L.script && !vis_script_error(L.script)[0]) settings();
}
