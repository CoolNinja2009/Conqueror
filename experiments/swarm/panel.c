/* panel.c: see panel.h.
 *
 * Files in the folder: settings.txt (what is set now), presets/<name>.txt, and shapes/ (shapes_own.h). A change of settings.txt in an editor shows at once.
 * All files are text in the form that settings.h describes, with lines `star = <shape>` and `group_off = <group>`. */
#include "panel.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <SDL3/SDL.h>

#include "shapes.h"
#include "shapes_own.h"
#include "swarm.h"

enum { STARS = 1024, NAME = 80, PRESETS = 200, UNDO = 40, PATH = USER_PATH, TEXT = USER_TEXT, WIDTH = 344 };
static const float WAIT = 0.7f;                  /* seconds without a change before it goes to the file */

Settings SET;
static struct {
    char folder[PATH], message[240];
    float message_for, quiet, look;
    Settings kept, undo[UNDO];                   /* kept: what the file has */
    int nundo;
    SDL_Time written;
    char star[STARS][NAME];
    int nstar;
    bool off[64];                                /* groups; 0: the nine first forms */
    bool marks_changed;
    unsigned version;
    char preset[PRESETS][NAME];
    int npreset;
    Uint64 seen;                                 /* what the folder of shapes had */
    bool again;                                  /* read the shapes again */
    bool frozen;                                 /* user_start_copy: no file changes, and none is read again */
    unsigned luck;
} U;
static struct {
    bool open, held, hovered, guest, section[SETTING_GROUPS + 2];      /* held: a mouse button is down on the panel */
    char find[64], name[NAME], words[100], sure[NAME];
    const char *tip;
} P = { .section = { true } };

/* ---- files --------------------------------------------------------------------------------------------------------- */

static void say(const char *text) { snprintf(U.message, sizeof U.message, "%s", text), U.message_for = 4; }
const char *user_message(void) { return U.message_for > 0 ? U.message : NULL; }
static const char *path_of(const char *kind, const char *name, const char *end) {
    static char p[PATH + 400];
    snprintf(p, sizeof p, "%s%s%s%s", U.folder, kind, name, end);
    return p;
}

static void note_more(void *user, const char *name, const char *value) {
    (void)user;
    if (!strcmp(name, "star")) { if (U.nstar < STARS && !user_star(value)) snprintf(U.star[U.nstar++], NAME, "%s", value); }
    else if (!strcmp(name, "group_off"))
        for (int g = -1, a, n; g < shapes_groups(); g++) if (!strcmp(value, g < 0 ? "Swarm" : shapes_group(g, &a, &n))) U.off[g + 1] = true;
}
static char *all_text(void) {
    char *text = malloc(TEXT);
    if (!text) return NULL;
    int n = settings_write(&SET, text, TEXT);
    n += snprintf(text + n, (size_t)(TEXT - n), "\n# Shapes with a star, and groups of shapes that the song does not use\n");
    for (int i = 0; i < U.nstar && n < TEXT - 200; i++) n += snprintf(text + n, (size_t)(TEXT - n), "star = %s\n", U.star[i]);
    for (int g = -1, a, b; g < shapes_groups() && n < TEXT - 200; g++) if (U.off[g + 1]) n += snprintf(text + n, (size_t)(TEXT - n), "group_off = %s\n", g < 0 ? "Swarm" : shapes_group(g, &a, &b));
    return text;
}
static bool write_text(const char *path, const char *text) {      /* a new file takes the place of the old one: never half of it */
    char part[PATH + 420];
    snprintf(part, sizeof part, "%s.new", path);
    return SDL_SaveFile(part, text, strlen(text)) && SDL_RenamePath(part, path);
}
static SDL_Time time_of(const char *path) { SDL_PathInfo i; return SDL_GetPathInfo(path, &i) ? i.modify_time : 0; }

/* look_only: a preset does not change the program (particles, volume). */
static bool take_text(const char *text, bool look_only) {
    Settings s = SET;
    bool marks = strstr(text, "\nstar =") || strstr(text, "\ngroup_off =") || strstr(text, "# Shapes with a star");
    int had = U.nstar;
    bool off[64];
    memcpy(off, U.off, sizeof off);
    if (marks) U.nstar = 0, memset(U.off, 0, sizeof U.off);
    if (!settings_read(&s, text, note_more, NULL)) { U.nstar = had, memcpy(U.off, off, sizeof off); return false; }
    if (look_only) for (int i = 0; i < SETTING_COUNT; i++) if (SETTING[i].group == G_PROGRAM) *setting_at(&s, i) = *setting_at(&SET, i);
    SET = s, U.version++;
    return true;
}
/* The change is complete: it goes to the list of Undo and to the file. */
static void settle(bool remember) {
    if (U.frozen) return;
    if (!memcmp(&SET, &U.kept, sizeof SET) && !U.marks_changed) return;
    if (remember && memcmp(&SET, &U.kept, sizeof SET)) {
        if (U.nundo == UNDO) memmove(U.undo, U.undo + 1, sizeof U.undo - sizeof U.undo[0]), U.nundo--;
        U.undo[U.nundo++] = U.kept;
    }
    U.kept = SET, U.marks_changed = false, U.quiet = 0;
    if (!U.folder[0]) return;
    char *text = all_text();
    const char *path = path_of("settings", ".txt", "");
    if (text && !write_text(path, text)) say("Swarm can't save the settings.");
    U.written = time_of(path);
    free(text);
}
void user_undo(void) {
    settle(true);
    if (!U.nundo) { say("There is nothing to undo."); return; }
    SET = U.undo[--U.nundo];
    settle(false);
}

static int by_name(const void *a, const void *b) { return SDL_strcasecmp(a, b); }
static void find_presets(void) {
    U.npreset = 0;
    if (!U.folder[0]) return;
    int n = 0;
    char **f = SDL_GlobDirectory(path_of("presets", "", ""), "*.txt", SDL_GLOB_CASEINSENSITIVE, &n);
    for (int i = 0; f && i < n && U.npreset < PRESETS; i++) {
        size_t len = strlen(f[i]);
        if (len < 5 || len - 4 >= NAME || strpbrk(f[i], "/\\")) continue;
        snprintf(U.preset[U.npreset++], NAME, "%.*s", (int)(len - 4), f[i]);
    }
    SDL_free(f);
    qsort(U.preset, (size_t)U.npreset, NAME, by_name);
}
static void save_preset(const char *want) {
    static const char *const NO[] = { "con", "prn", "aux", "nul", "com1", "com2", "com3", "com4", "lpt1", "lpt2", "lpt3" };
    char name[NAME];
    size_t n = 0;
    while (*want == ' ') want++;
    for (; *want && n < NAME - 5; want++) name[n++] = (unsigned char)*want < 32 || strchr("<>:\"/\\|?*.", *want) ? '-' : *want;
    while (n && (((unsigned char)name[n - 1] & 0xC0) == 0x80 || (unsigned char)name[n - 1] >= 0xC0) && *want) n--;        /* not half of a letter */
    while (n && name[n - 1] == ' ') n--;
    name[n] = 0;
    for (size_t i = 0; i < sizeof NO / sizeof NO[0]; i++) if (!SDL_strcasecmp(name, NO[i])) n = 0;
    if (!n || !U.folder[0]) { say("Enter another name."); return; }
    SDL_CreateDirectory(path_of("presets", "", ""));
    char *text = all_text();
    say(text && write_text(path_of("presets/", name, ".txt"), text) ? "The preset is saved." : "Swarm can't save the preset.");
    free(text);
    find_presets();
}
static void use_preset(const char *name) {
    settle(true);
    char *text = SDL_LoadFile(path_of("presets/", name, ".txt"), NULL);
    if (!text || !take_text(text, true)) say("Swarm can't read this preset.");
    SDL_free(text);
    U.marks_changed = true;
    settle(true);
}

/* ---- own shapes ---------------------------------------------------------------------------------------------------- */

static void add_picture(const char *file, const void *data, size_t size) {
    int w = 0, h = 0;
    unsigned char *px = bare_image_decode(data, (int)size, &w, &h);
    if (!px) return;
    int step = 1;
    while ((w / step) * (long long)(h / step) > 1000000) step++;
    int sw = w / step, sh = h / step;
    unsigned char *c = sw > 0 && sh > 0 ? malloc((size_t)sw * (size_t)sh) : NULL;
    if (c) {
        long long edge = 0, n = 0;
        for (int y = 0; y < sh; y++)
            for (int x = 0; x < sw; x++) {
                const unsigned char *p = px + ((size_t)y * (size_t)step * (size_t)w + (size_t)x * (size_t)step) * 4;
                int v = (p[0] * 77 + p[1] * 150 + p[2] * 29) / 256 * p[3] / 255;
                c[y * sw + x] = (unsigned char)v;
                if (!x || !y || x == sw - 1 || y == sh - 1) edge += v, n++;
            }
        if (edge / n > 150) for (int i = 0; i < sw * sh; i++) c[i] = (unsigned char)(255 - c[i]);       /* a dark drawing on white */
        own_add_pixels(file, c, sw, sh, 0.30f);
    }
    free(c);
    bare_free(px);
}
static void add_words(char *text) {
    for (char *line = text, *next; line && *line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        size_t n = strlen(line);
        while (n && (line[n - 1] == '\r' || line[n - 1] == ' ')) line[--n] = 0;
        if (!n || n > 200) continue;
        int w, h;
        unsigned char *mask = bare_text_pixels(line, 0, 150, &w, &h, NULL, NULL, NULL);
        if (mask) own_add_pixels(line, mask, w, h, 0.05f);
        bare_free(mask);
    }
}
static Uint64 folder_state(char ***files, int *n) {
    Uint64 h = 1469598103934665603u;
    *files = SDL_GlobDirectory(path_of("shapes", "", ""), NULL, 0, n);
    for (int i = 0; *files && i < *n; i++) {
        SDL_PathInfo f;
        if (own_kind((*files)[i]) == OWN_NONE || !SDL_GetPathInfo(path_of("shapes/", (*files)[i], ""), &f)) continue;
        for (const char *c = (*files)[i]; *c; c++) h = (h ^ (unsigned char)*c) * 1099511628211u;
        h = (h ^ (Uint64)f.size) * 1099511628211u, h = (h ^ (Uint64)f.modify_time) * 1099511628211u;
    }
    return h;
}
static bool find_shapes(void) {
    char **f;
    int n = 0;
    Uint64 now = folder_state(&f, &n);
    bool change = now != U.seen || U.again;
    if (change) {
        swarm_gpu_forget_own();
        own_clear();
        U.seen = now, U.again = false, U.version++;
        for (int i = 0; f && i < n; i++) {
            OwnKind kind = own_kind(f[i]);
            SDL_PathInfo info;
            const char *path = path_of("shapes/", f[i], "");
            if (kind == OWN_NONE || strpbrk(f[i], "/\\") || !SDL_GetPathInfo(path, &info) || info.type != SDL_PATHTYPE_FILE || info.size > 200u * 1024 * 1024) continue;
            size_t size = 0;
            char *data = SDL_LoadFile(path, &size);                /* with a 0 at its end */
            if (!data) continue;
            if (kind == OWN_WORDS) add_words(data);
            else if (kind == OWN_PICTURE) add_picture(f[i], data, size);
            else if (!own_add(f[i], data, size)) say(bare_fmt("Swarm can't read %s.", f[i]));
            SDL_free(data);
        }
    }
    SDL_free(f);
    return change;
}
const char *user_add_file(const char *path) {
    static char name[300];
    const char *base = path;
    for (const char *c = path; *c; c++) if (*c == '/' || *c == '\\') base = c + 1;
    if (own_kind(base) == OWN_NONE || own_kind(base) == OWN_WORDS) return NULL;
    if (!U.folder[0] || strlen(base) > 200) { say("Swarm can't add this shape."); return ""; }
    const char *dot = strrchr(base, '.');
    SDL_PathInfo i;
    snprintf(name, sizeof name, "%s", base);
    for (int k = 2; k < 100 && SDL_GetPathInfo(path_of("shapes/", name, ""), &i); k++) snprintf(name, sizeof name, "%.*s %d%s", (int)(dot - base), base, k, dot);
    SDL_CreateDirectory(path_of("shapes", "", ""));
    if (SDL_GetPathInfo(path_of("shapes/", name, ""), &i) || !SDL_CopyFile(path, path_of("shapes/", name, ""))) { say("Swarm can't add this shape."); return ""; }
    name[strrchr(name, '.') - name] = 0;
    U.look = 0;
    return name;
}
static void add_line(const char *words) {
    const char *path = path_of("shapes/", "words.txt", "");
    SDL_CreateDirectory(path_of("shapes", "", ""));
    path = path_of("shapes/", "words.txt", "");
    size_t size = 0;
    char *old = SDL_LoadFile(path, &size), *all = malloc(size + strlen(words) + 4);
    if (all) {
        snprintf(all, size + strlen(words) + 4, "%s%s%s\n", old ? old : "", size && old[size - 1] != '\n' ? "\n" : "", words);
        say(U.folder[0] && write_text(path, all) ? "The words are a shape now. They are in the list of shapes." : "Swarm can't save the words.");
    }
    SDL_free(old);
    free(all);
    U.look = 0;
}

/* ---- the life of the settings -------------------------------------------------------------------------------------- */

void user_start(const char *folder) {
    settings_start(&SET);
    U.luck = (unsigned)SDL_GetPerformanceCounter();
    if (folder && *folder) {
        size_t n = strlen(folder);
        snprintf(U.folder, sizeof U.folder, "%s%s", folder, folder[n - 1] == '/' || folder[n - 1] == '\\' ? "" : "/");
        SDL_CreateDirectory(path_of("shapes", "", ""));
        SDL_CreateDirectory(path_of("presets", "", ""));
        const char *path = path_of("settings", ".txt", "");
        char *text = SDL_LoadFile(path, NULL);
        if (text) take_text(text, false);
        SDL_free(text);
        U.written = time_of(path);
        find_presets();
    }
    U.kept = SET;
    U.marks_changed = U.folder[0] && !U.written;                   /* the first start makes the file */
}
bool user_frame(float dt) {
    if (U.frozen) return false;
    U.message_for -= dt, U.look -= dt;
    if (memcmp(&SET, &U.kept, sizeof SET) || U.marks_changed) {
        static Settings last;
        U.quiet = memcmp(&last, &SET, sizeof SET) ? 0 : U.quiet + dt;
        last = SET;
        if (U.quiet > WAIT && !P.held) settle(true);
    }
    if (!U.folder[0] || U.look > 0) return false;
    U.look = 1;
    const char *path = path_of("settings", ".txt", "");
    SDL_Time now = time_of(path);
    if (now && now != U.written) {
        char *text = SDL_LoadFile(path, NULL);
        U.written = now;
        if (text && take_text(text, false)) {
            if (memcmp(&SET, &U.kept, sizeof SET) && U.nundo < UNDO) U.undo[U.nundo++] = U.kept;
            U.kept = SET, U.marks_changed = false;
            say("The settings come from the changed file.");
        }
        SDL_free(text);
    }
    return find_shapes();
}
bool user_copy(char *text, char *folder) {
    char *all = all_text();
    bool ok = all && strlen(all) < USER_TEXT - 1;
    if (ok) snprintf(text, USER_TEXT, "%s", all), snprintf(folder, USER_PATH, "%s", U.folder);
    free(all);
    return ok;
}
void user_start_copy(const char *text, const char *folder) {
    settings_start(&SET);
    take_text(text, false);
    snprintf(U.folder, sizeof U.folder, "%s", folder);
    if (U.folder[0]) find_shapes();
    U.kept = SET, U.frozen = true;
}
void user_end(void) { settle(false), own_clear(); }

bool user_group_on(int g) { return !U.off[g + 1]; }
bool user_star(const char *name) { for (int i = 0; i < U.nstar; i++) if (!strcmp(U.star[i], name)) return true; return false; }
bool user_any_star(void) { return U.nstar > 0; }
unsigned user_shapes_version(void) { return U.version; }
void user_set_star(const char *name, bool on) {
    for (int i = 0; i < U.nstar; i++) if (!strcmp(U.star[i], name)) { memmove(U.star[i], U.star[i + 1], (size_t)(--U.nstar - i) * NAME); i--; }
    if (on && U.nstar < STARS && !strpbrk(name, "#\n")) snprintf(U.star[U.nstar++], NAME, "%s", name);
    U.marks_changed = true, U.version++;
}

/* ---- the panel ------------------------------------------------------------------------------------------------------ */

#define DIM BARE_RGBA(255, 255, 255, 140)
#define LIT BARE_RGBA(255, 255, 255, 235)

void panel_show(bool open) { P.open = open; if (!open) bare_focus(0); }
bool panel_open(void) { return P.open; }
bool panel_has_text(void) { BareId f = bare_focused(); return P.open && f && (f == BARE_ID("swarm_set_find") || f == BARE_ID("swarm_preset_name") || f == BARE_ID("swarm_own_words")); }
bool panel_has_keys(void) { return P.open && bare_focused() != 0; }

static bool has(const char *text, const char *find) {
    size_t n = strlen(find);
    for (; *text; text++) if (!SDL_strncasecmp(text, find, n)) return true;
    return !n;
}
static bool matches(int i) { return !(P.guest && setting_at(&SET, i) == &SET.volume) && (has(SETTING[i].label, P.find) || has(SETTING[i].help, P.find) || has(SETTING[i].name, P.find) || (has("colour color hue", P.find) && (SETTING[i].group == G_COLORS || SETTING[i].group == G_OWN_COLORS)) || has(SETTING_GROUP_NAMES[SETTING[i].group], P.find)); }

/* Ranges that are much wider above the start value get more room for small values. */
static float bend_of(const SettingInfo *d) { return d->lo >= 0 && d->start > d->lo && (d->start - d->lo) / (d->hi - d->lo) < 0.18f ? 2.4f : 1; }

static void setting_row(int i) {
    const SettingInfo *d = &SETTING[i];
    float *v = setting_at(&SET, i);
    char text[64];
    bool changed = fabsf(*v - d->start) > 0.0005f * (d->hi - d->lo);
    setting_text(i, *v, text, sizeof text);
    bare_column(.id = BARE_IDI("swarm_row", i), .width = BARE_GROW, .pad = { 5, 6, 5, 6 }, .gap = 2, .radius = 8, .hover = { .color = BARE_RGBA(255, 255, 255, 12) }) {
        BareState row = bare_this();
        if (row.hovered && d->kind != K_CHOICE && d->help[0]) P.tip = d->help;
        if (d->kind == K_SWITCH) {
            bool on = *v > 0.5f;
            if (bare_checkbox(d->label, &on, .id = BARE_IDI("swarm_switch", i))) *v = on ? 1.0f : 0.0f;
        } else {
            bare_row(.width = BARE_GROW, .height = 20, .gap = 8, .align = BARE_CENTER) {
                bare_text(d->label, .size = 13.5f, .color = LIT, .nowrap = true);
                bare_box(.width = BARE_GROW, .height = 1);
                if (changed) bare_row(.id = BARE_IDI("swarm_reset", i), .pad = { 2, 6, 2, 6 }, .radius = 6, .cursor = BARE_CURSOR_HAND, .hover = { .color = BARE_RGBA(255, 255, 255, 30) }) {
                    if (bare_this().clicked) *v = d->start;
                    bare_text("Reset", .size = 11.5f, .color = DIM);
                }
                bare_text(text, .size = 13, .color = changed ? LIT : DIM, .nowrap = true);
            }
            if (d->kind == K_CHOICE) {
                char one[64];
                for (int c = 0; setting_choice(i, c, one, sizeof one); ) {
                    bare_row(.width = BARE_GROW, .gap = 4) {
                        for (float used = 0; setting_choice(i, c, one, sizeof one); c++) {        /* as many in a line as fit */
                            float w = bare_text_width(one, &(BareTextStyle){ .size = 12.5f }) + 18;
                            if (used > 0 && used + w > WIDTH - 50) break;
                            used += w + 4;
                            bool is = (int)(*v + 0.5f) == c;
                            bare_row(.id = BARE_IDI("swarm_choice", i * 16 + c), .height = 25, .pad = { 0, 9, 0, 9 }, .align = BARE_CENTER, .radius = 8, .cursor = BARE_CURSOR_HAND, .focusable = true, .label = one,
                                     .color = is ? BARE_RGBA(255, 255, 255, 225) : BARE_RGBA(255, 255, 255, 22), .hover = { .color = is ? BARE_RGBA(255, 255, 255, 240) : BARE_RGBA(255, 255, 255, 46) },
                                     .focus = { .border_color = BARE_RGBA(255, 255, 255, 200) }, .border = 1) {
                                BareState s = bare_this();
                                if (s.clicked || (s.focused && (bare_key_pressed(BARE_KEY_SPACE) || bare_key_pressed(BARE_KEY_ENTER)))) *v = (float)c;
                                bare_text(one, .size = 12.5f, .color = is ? BARE_RGBA(10, 10, 14, 255) : LIT, .nowrap = true);
                            }
                        }
                    }
                }
            } else {
                float bend = bend_of(d), range = d->hi - d->lo, at = powf((*v - d->lo) / range, 1 / bend), home = powf((d->start - d->lo) / range, 1 / bend);
                if (bare_slider(&at, 0, 1, .id = BARE_IDI("swarm_slider", i), .label = d->label, .width = BARE_GROW)) {
                    if (fabsf(at - home) < 0.012f && P.held) at = home;
                    *v = d->lo + range * powf(at, bend);
                }
            }
        }
    }
}
static bool head(int s, const char *name, bool open, int changed) {
    bare_row(.id = BARE_IDI("swarm_section", s), .width = BARE_GROW, .height = 34, .pad = { 0, 8, 0, 8 }, .gap = 8, .align = BARE_CENTER, .radius = 8, .cursor = BARE_CURSOR_HAND, .focusable = true, .label = name,
             .hover = { .color = BARE_RGBA(255, 255, 255, 16) }, .focus = { .border_color = BARE_RGBA(255, 255, 255, 160) }, .border = 1) {
        BareState st = bare_this();
        if (st.clicked || (st.focused && (bare_key_pressed(BARE_KEY_SPACE) || bare_key_pressed(BARE_KEY_ENTER)))) P.section[s] = !P.section[s];
        bare_text(open ? "\xE2\x88\x92" : "+", .size = 15, .color = DIM);
        bare_text(name, .size = 14.5f, .color = LIT, .nowrap = true);
        bare_box(.width = BARE_GROW, .height = 1);
        if (changed) bare_text(bare_fmt("%d changed", changed), .size = 11.5f, .color = DIM);
    }
    return open;
}
static bool wide_button(const char *label, bool on) {
    return bare_button(label, .id = BARE_ID(label), .style = on ? &bare_theme()->primary : NULL, .width = BARE_GROW, .height = 32).clicked;
}

static void presets(void) {
    bare_row(.width = BARE_GROW, .gap = 6, .pad = { 4, 6, 4, 6 }) {
        BareState f = bare_input(P.name, sizeof P.name, .id = BARE_ID("swarm_preset_name"), .placeholder = "Name of a new preset", .width = BARE_GROW);
        if ((bare_button("Save", .id = BARE_ID("swarm_preset_save")).clicked || f.submitted) && P.name[0]) save_preset(P.name), P.name[0] = 0, bare_focus(0);
    }
    for (int i = 0; i < U.npreset; i++)
        bare_row(.id = BARE_IDI("swarm_preset_row", i), .width = BARE_GROW, .gap = 6, .pad = { 0, 6, 0, 6 }, .align = BARE_CENTER) {
            if (bare_list_item(U.preset[i], false, .id = BARE_IDI("swarm_preset", i), .height = 30, .width = BARE_GROW).clicked) use_preset(U.preset[i]);
            bool sure = !strcmp(P.sure, U.preset[i]);
            if (bare_button(sure ? "Delete it?" : "Delete", .id = BARE_IDI("swarm_preset_delete", i), .height = 26).clicked) {
                if (!sure) snprintf(P.sure, sizeof P.sure, "%s", U.preset[i]);
                else { SDL_RemovePath(path_of("presets/", U.preset[i], ".txt")), P.sure[0] = 0; find_presets(); break; }
            }
        }
    bare_row(.width = BARE_GROW, .gap = 6, .pad = { 4, 6, 4, 6 }) {
        if (wide_button("Copy as text", false)) {
            char *text = all_text();
            if (text) bare_set_clipboard(text), say("The settings are on the clipboard. Send them to a friend.");
            free(text);
        }
        if (wide_button("Paste", false)) {
            const char *c = bare_clipboard();
            settle(true);
            if (!c || !take_text(c, true)) say("The clipboard has no settings of Swarm.");
            else U.marks_changed = true, settle(true);
        }
    }
}
static void own_shapes(void) {
    bare_row(.width = BARE_GROW, .gap = 6, .pad = { 4, 6, 4, 6 }) {
        BareState f = bare_input(P.words, sizeof P.words, .id = BARE_ID("swarm_own_words"), .placeholder = "Words that become a shape", .width = BARE_GROW);
        if ((bare_button("Add", .id = BARE_ID("swarm_words_add")).clicked || f.submitted) && P.words[0]) add_line(P.words), P.words[0] = 0, bare_focus(0);
    }
    bare_column(.width = BARE_GROW, .pad = { 2, 6, 6, 6 }, .gap = 6) {
        bare_text("Drop a 3D model (OBJ, STL), a picture (PNG, JPG) or points (XYZ, CSV) on the window.", .size = 12.5f, .color = DIM);
        bare_row(.width = BARE_GROW) {
            if (wide_button("Open the folder", false) && U.folder[0]) {
                char url[PATH + 40];
                snprintf(url, sizeof url, "file:///%s", U.folder);
                for (char *c = url; *c; c++) if (*c == '\\') *c = '/';
                SDL_OpenURL(url);
            }
        }
        bare_text("Groups that the song uses", .size = 12.5f, .color = DIM);
        for (int g = -1, a, n; g < shapes_groups(); g++) {
            bool on = !U.off[g + 1];
            if (bare_checkbox(g < 0 ? "Swarm" : shapes_group(g, &a, &n), &on, .id = BARE_IDI("swarm_use_group", g + 1))) U.off[g + 1] = !on, U.marks_changed = true, U.version++;
        }
    }
}

bool panel_hovered(void) { return P.open && P.hovered; }

void panel(BareVec2 w, float top, bool alone) {
    bool was = P.held;
    P.tip = NULL, P.held = P.hovered = false, P.guest = !alone;
    if (!P.open) return;
    bare_column(.id = BARE_ID("swarm_settings"), .position = BARE_ABSOLUTE, .x = w.x - WIDTH - 16, .y = 16 + top, .width = WIDTH, .height = w.y - 32, .pad = { 12, 10, 10, 10 }, .gap = 8, .radius = 14,
                .color = BARE_RGBA(12, 12, 16, 228)) {
        P.held = bare_this().pressed, P.hovered = bare_this().hovered;
        int mode = settings_mode_of(&SET);
        bare_row(.width = BARE_GROW, .gap = 6) {
            if (wide_button("Mild", mode == MODE_MILD)) settings_mode(&SET, MODE_MILD);
            if (wide_button("Intense", mode == MODE_INTENSE)) settings_mode(&SET, MODE_INTENSE);
        }
        bare_row(.width = BARE_GROW, .gap = 6) {
            if (wide_button("Surprise me", false)) settle(true), settings_surprise(&SET, ++U.luck), settle(true);
            if (wide_button("Undo", false)) user_undo();
            if (wide_button("Reset all", false)) {
                settle(true);
                for (int i = 0; i < SETTING_COUNT; i++) if (SETTING[i].group != G_PROGRAM) *setting_at(&SET, i) = SETTING[i].start;
                settle(true);
            }
        }
        if (bare_input(P.find, sizeof P.find, .id = BARE_ID("swarm_set_find"), .placeholder = bare_fmt("Search %d settings", SETTING_COUNT), .width = BARE_GROW).changed) bare_scroll_to(BARE_ID("swarm_set_list"), -1, 0, true);
        bare_column(.id = BARE_ID("swarm_set_list"), .width = BARE_GROW, .height = BARE_GROW, .scroll = BARE_SCROLL_Y, .gap = 2, .pad = { 0, 8, 0, 0 }) {
            int shown = 0;
            if (!P.find[0]) {
                if (head(SETTING_GROUPS, "Presets", P.section[SETTING_GROUPS], 0)) presets();
                if (head(SETTING_GROUPS + 1, "My shapes", P.section[SETTING_GROUPS + 1], 0)) own_shapes();
            }
            for (int g = 0; g < SETTING_GROUPS; g++) {
                int hits = 0, changed = 0;
                for (int i = 0; i < SETTING_COUNT; i++) if ((int)SETTING[i].group == g) hits += matches(i), changed += fabsf(*setting_at(&SET, i) - SETTING[i].start) > 0.0005f * (SETTING[i].hi - SETTING[i].lo);
                if (!hits) continue;
                if (!head(g, SETTING_GROUP_NAMES[g], P.section[g] || P.find[0], changed)) continue;
                for (int i = 0; i < SETTING_COUNT; i++) if ((int)SETTING[i].group == g && matches(i)) setting_row(i), shown++;
            }
            if (P.find[0] && !shown) bare_text("No setting has this name.", .size = 14, .color = DIM);
        }
        bare_row(.width = BARE_GROW, .height = 18, .pad = { 0, 6, 0, 6 }, .align = BARE_CENTER) { bare_text(P.tip ? P.tip : alone ? "S closes this panel. Ctrl+Z goes back." : "Alt+S closes this panel. Alt+Z goes back.", .size = 12, .color = DIM, .nowrap = true); }
    }
    /* A click does not keep the keyboard: the keys of Swarm go on. */
    if (was && !P.held && !panel_has_text()) bare_focus(0);
}
