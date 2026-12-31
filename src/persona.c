/* persona.c: the pure part of the "What you are" classifier (see persona.h): the counts of names and commits, the
 * inputs of the network, the forward pass, the reasons for a title and the saved form of a profile.
 *
 * persona_features must give the same values as features() in tools/persona/dataset.py: the network learned from
 * those. tests/test_persona.c compares the two with profiles from tests/persona_vectors.h. */
#include "persona.h"
#include "persona_table.h"
#include "persona_weights.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define countof(a) ((int)(sizeof(a) / sizeof((a)[0])))

enum {
    N_TITLES = countof(pt_titles),
    N_WORDS = countof(pt_words),
    N_CWORDS = countof(pt_cwords),
    N_APPS = countof(pt_apps),
    N_INPUTS = 5 * PG_COUNT + N_WORDS + N_CWORDS + N_APPS + PS_COUNT,
};

/* The weights must be for these tables. */
typedef char persona_w1_size[sizeof persona_w1 == (size_t)PERSONA_H1 * N_INPUTS ? 1 : -1];
typedef char persona_w3_size[sizeof persona_w3 == (size_t)2 * N_TITLES * PERSONA_H2 ? 1 : -1];

int persona_titles(void) { return N_TITLES; }
int persona_groups(void) { return PG_COUNT; }
int persona_words(void) { return N_WORDS; }
int persona_cwords(void) { return N_CWORDS; }
int persona_apps(void) { return N_APPS; }
int persona_scalars(void) { return PS_COUNT; }
int persona_inputs(void) { return N_INPUTS; }

static bool title_ok(int t) { return t >= 0 && t < N_TITLES; }
const char *persona_title_id(int t) { return title_ok(t) ? pt_titles[t].id : ""; }
const char *persona_title_name(int t) { return title_ok(t) ? pt_titles[t].name : ""; }
const char *persona_title_blurb(int t) { return title_ok(t) ? pt_titles[t].blurb : ""; }
const char *persona_title_category(int t) { return title_ok(t) ? pt_categories[pt_titles[t].category] : ""; }
bool persona_title_rude(int t) { return title_ok(t) && pt_titles[t].rude; }

int persona_title_find(const char *id) {
    for (int t = 0; id && t < N_TITLES; t++)
        if (!strcmp(pt_titles[t].id, id)) return t;
    return -1;
}

const char *persona_group_label(int g) { return g >= 0 && g < PG_COUNT ? pt_group_labels[g] : ""; }

int persona_group_find(const char *label) {
    for (int g = 0; label && g < PG_COUNT; g++)
        if (!strcmp(pt_group_labels[g], label)) return g;
    return -1;
}

static const char *const scalar_ids[PS_COUNT] = {
    "files", "bytes", "dirs", "depth", "desktop", "downloads", "flat", "old", "recent", "dated", "repos", "commits", "own",
    "ai", "conv", "merge", "lazy", "subjlen", "night", "weekend", "watched", "watchdone", "games", "apps", "videomb",
    "drives", "tests", "projects", "codedays", "commitdays",
};
/* The order above is the order of SCALARS in spec.py: these fail the build when a scalar moves. */
typedef char persona_scalar_first[PS_files == 0 && PS_repos == 10 && PS_watched == 20 ? 1 : -1];
typedef char persona_scalar_last[PS_commitdays == PS_COUNT - 1 && PS_apps == 23 && PS_tests == 26 ? 1 : -1];

int persona_scalar_find(const char *id) {
    for (int i = 0; id && i < PS_COUNT; i++)
        if (!strcmp(scalar_ids[i], id)) return i;
    return -1;
}

enum { YEAR = 365 };
struct PersonaDays {
    unsigned char changed[PG_COUNT][YEAR], opened[PG_COUNT][YEAR];   /* 1: a file of the group on that day before the scan */
    unsigned char hand[PG_COUNT][YEAR];                              /* the same from the list of recent files */
    unsigned char code[YEAR], commit[YEAR];
    double touched[YEAR];                                            /* the openings of all files on that day */
    double app_age[N_APPS];                                          /* days since the last start, -1: none */
};

/* The day of an age, -1 when it is not in the last year. */
static int day_of(double age) { return age >= 0 && age < YEAR ? (int)age : -1; }

PersonaRaw *persona_raw_new(void) {
    PersonaRaw *r = calloc(1, sizeof *r);
    if (!r) return NULL;
    r->gc = calloc(PG_COUNT, sizeof(double));
    r->gb = calloc(PG_COUNT, sizeof(double));
    r->nw = calloc(N_WORDS, sizeof(double));
    r->cw = calloc(N_CWORDS, sizeof(double));
    r->ap = calloc(N_APPS, sizeof(double));
    r->sc = calloc(PS_COUNT, sizeof(double));
    r->ed = calloc(PG_COUNT, sizeof(double));
    r->od = calloc(PG_COUNT, sizeof(double));
    r->days = calloc(1, sizeof *r->days);
    if (!r->gc || !r->gb || !r->nw || !r->cw || !r->ap || !r->sc || !r->ed || !r->od || !r->days) { persona_raw_free(r); return NULL; }
    for (int i = 0; i < N_APPS; i++) r->days->app_age[i] = -1;
    return r;
}

void persona_raw_free(PersonaRaw *r) {
    if (!r) return;
    free(r->gc); free(r->gb); free(r->nw); free(r->cw); free(r->ap); free(r->sc);
    free(r->ed); free(r->od); free(r->days);
    free(r);
}

/* ---- names ----------------------------------------------------------------------------------------------------- */

/* s in lower case (ASCII letters only) in out. Returns the length. */
static int lower(char *out, int cap, const char *s) {
    int n = 0;
    for (; s && *s && n + 1 < cap; s++) out[n++] = (*s >= 'A' && *s <= 'Z') ? (char)(*s + 32) : *s;
    out[n] = 0;
    return n;
}

static bool is_digit(char c) { return c >= '0' && c <= '9'; }
static bool is_word(char c) { return (c >= 'a' && c <= 'z') || is_digit(c); }
static bool starts(const char *s, const char *prefix) { return !strncmp(s, prefix, strlen(prefix)); }

static int find_string(const char *const *list, int n, const char *s) {
    int lo = 0, hi = n - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2, c = strcmp(s, list[mid]);
        if (!c) return mid;
        if (c < 0) hi = mid - 1; else lo = mid + 1;
    }
    return -1;
}

#define FIND_GROUP(table, s, out) do { \
    int lo_ = 0, hi_ = countof(table) - 1; \
    (out) = -1; \
    while (lo_ <= hi_) { \
        int mid_ = (lo_ + hi_) / 2, c_ = strcmp((s), table[mid_].name); \
        if (!c_) { (out) = table[mid_].group; break; } \
        if (c_ < 0) hi_ = mid_ - 1; else lo_ = mid_ + 1; \
    } } while (0)

/* "s01e05": a season and an episode. */
static bool is_episode(const char *tok, int len) {
    if (len < 4 || tok[0] != 's' || !is_digit(tok[1])) return false;
    int i = 1;
    while (i < len && is_digit(tok[i])) i++;
    if (i > 3 || i >= len || tok[i] != 'e') return false;
    int digits = 0;
    for (i++; i < len; i++, digits++)
        if (!is_digit(tok[i])) return false;
    return digits >= 1 && digits <= 4;
}

/* Counts the words of a name in counts (a list of n sorted words). Returns true when a token is an episode. */
static bool count_words(const char *low, int len, const char *const *list, int n, double *counts) {
    bool episode = false;
    for (int i = 0; i < len;) {
        while (i < len && !is_word(low[i])) i++;
        int a = i;
        while (i < len && is_word(low[i])) i++;
        int tl = i - a;
        if (tl < 2 || tl > 23) continue;
        char tok[24];
        memcpy(tok, low + a, (size_t)tl);
        tok[tl] = 0;
        if (is_episode(tok, tl)) {
            episode = true;
            *strchr(tok, 'e') = 0;   /* "s01e05" counts as "s01" */
        }
        int w = find_string(list, n, tok);
        if (w >= 0) counts[w] += 1;
    }
    return episode;
}

bool persona_is_code(int g) {
    switch (g) {
    case PG_c_cpp: case PG_csharp: case PG_java: case PG_python: case PG_js_ts: case PG_web: case PG_rust: case PG_go:
    case PG_shell: case PG_sql: case PG_lua: case PG_php_ruby: case PG_mobile: case PG_lowlevel: case PG_shader:
    case PG_notebook:
        return true;
    default:
        return false;
    }
}

/* "report (2)", "report - copy", "copy of report" */
static bool is_dup(const char *stem, int len) {
    if (starts(stem, "copy of ")) return true;
    if (len > 7 && !strcmp(stem + len - 7, " - copy")) return true;
    if (len > 4 && stem[len - 1] == ')') {
        int i = len - 2;
        while (i > 0 && is_digit(stem[i])) i--;
        if (i < len - 2 && i >= 1 && stem[i] == '(' && stem[i - 1] == ' ') return true;
    }
    return false;
}

/* "IMG_1234", "DSC_0042", "PXL_2024...", "20240131_101500": the names that cameras and phones give. */
static bool is_camera(const char *low, int len) {
    static const char *const pre[] = { "img_", "img-", "dsc_", "dscn", "dscf", "pxl_", "mvi_", "vid_", "gopr", "dji_", "wp_",
                                       "whatsapp image", "whatsapp video" };
    for (int i = 0; i < countof(pre); i++)
        if (starts(low, pre[i])) return true;
    if (len >= 15 && (low[8] == '_' || low[8] == '-')) {
        for (int i = 0; i < 15; i++)
            if (i != 8 && !is_digit(low[i])) return false;
        return low[0] == '1' || low[0] == '2';
    }
    return false;
}

static bool is_screenshot(const char *low) {
    return starts(low, "screenshot") || starts(low, "screen shot") || starts(low, "screen_shot") || starts(low, "capture") ||
           starts(low, "snip");
}

static const char *ext_of(const char *low, int len) {
    for (int i = len - 1; i > 0; i--) {
        if (low[i] == '.') return low + i + 1;
        if (low[i] == ' ' || len - i > 12) break;
    }
    return "";
}

bool persona_is_exe(const char *name) {
    char low[512];
    int len = lower(low, sizeof low, name);
    return !strcmp(ext_of(low, len), "exe");
}

bool persona_is_dll(const char *name) {
    char low[512];
    int len = lower(low, sizeof low, name);
    return !strcmp(ext_of(low, len), "dll");
}

/* The group of a file from its name in lower case. */
static int group_of(const char *low, const char *ext) {
    int g;
    FIND_GROUP(pt_files, low, g);
    if (g < 0 && *ext) FIND_GROUP(pt_exts, ext, g);
    return g;
}

int persona_add_file(PersonaRaw *r, const char *name, uint64_t bytes, double age_days, int depth, bool flat) {
    char low[512];
    int len = lower(low, sizeof low, name);
    if (!len) return -1;
    const char *ext = ext_of(low, len);
    int stem_len = *ext ? (int)(ext - low) - 1 : len;
    int g = group_of(low, ext);
    double mb = (double)bytes / 1048576.0;
    r->files += 1;
    r->mb += mb;
    r->depth_sum += depth;
    if (flat) r->flat += 1;
    if (age_days > 1826) r->old += 1;
    else if (age_days >= 0 && age_days < 30) r->recent += 1;
    if (g >= 0) { r->gc[g] += 1; r->gb[g] += mb; }
    if (persona_is_code(g)) {
        r->code += 1;
        if (strstr(low, "test") || strstr(low, "spec")) r->tests += 1;
    }
    bool picture = g == PG_photo || g == PG_png || g == PG_rawphoto || g == PG_memeimg;
    int special = -1;
    if (is_screenshot(low) && (picture || g == PG_video)) special = PG_screenshot;
    else if ((picture || g == PG_video) && is_camera(low, len)) special = PG_camera;
    char stem[512];
    memcpy(stem, low, (size_t)stem_len);
    stem[stem_len] = 0;
    bool episode = count_words(stem, stem_len, pt_words, N_WORDS, r->nw);
    if (special < 0 && episode && (g == PG_video || g == PG_subtitle)) special = PG_episode;
    if (special >= 0) { r->gc[special] += 1; r->gb[special] += mb; }
    if (is_dup(stem, stem_len)) { r->gc[PG_dup] += 1; r->gb[PG_dup] += mb; }
    return g;
}

void persona_add_use(PersonaRaw *r, int group, double changed_days, double opened_days) {
    bool known = group >= 0 && group < PG_COUNT;
    int c = day_of(changed_days), o = day_of(opened_days);
    if (c >= 0 && known) {
        r->days->changed[group][c] = 1;
        if (persona_is_code(group)) r->days->code[c] = 1;
    }
    if (o >= 0) {
        r->days->touched[o] += 1;
        if (known) r->days->opened[group][o] = 1;
    }
}

void persona_add_open(PersonaRaw *r, const char *name, double age_days) {
    char low[512];
    int len = lower(low, sizeof low, name), d = day_of(age_days);
    int g = len ? group_of(low, ext_of(low, len)) : -1;
    if (g >= 0 && d >= 0) r->days->hand[g][d] = 1;
}

bool persona_is_project_file(const char *name) {
    char low[512];
    int len = lower(low, sizeof low, name);
    const char *ext = ext_of(low, len);
    int g = group_of(low, ext);
    if (!strcmp(low, ".gitignore")) return false;      /* also in folders of notes and settings */
    return g == PG_build_meta || g == PG_ai_agent || !strcmp(ext, "sln") || !strcmp(ext, "csproj");
}

PersonaDirKind persona_dir_kind(const char *name, const char *parent) {
    static const char *const skip[] = {
        "$recycle.bin", "$windows.~bt", "$windows.~ws", "__macosx", "_deps", "appdata", "cache", "caches", "clang64", "clangarm64",
        "cmakefiles", "config.msi", "mingw32", "mingw64", "msocache", "msys64", "perflogs", "program files", "program files (x86)",
        "programdata", "recovery", "system volume information", "temp", "tmp", "ucrt64", "windows", "windows.old", "windowsapps",
    };
    static const char *const dots[] = { ".config", ".github", ".obsidian", ".vim" };   /* the folders with a dot that a person fills */
    static const char *const games[] = { "epic games", "gog games", "riot games", "xboxgames" };
    char low[512], up[64];
    lower(low, sizeof low, name);
    lower(up, sizeof up, parent);
    int g;
    FIND_GROUP(pt_dirs, low, g);
    if (g >= 0) return PERSONA_DIR_COUNTED;
    if (!strcmp(up, "steamapps")) {
        if (!strcmp(low, "common")) return PERSONA_DIR_GAMES;
        return !strcmp(low, "workshop") ? PERSONA_DIR_READ : PERSONA_DIR_SKIP;   /* workshop has the mods */
    }
    if (find_string(games, countof(games), low) >= 0) return PERSONA_DIR_GAMES;
    if (find_string(skip, countof(skip), low) >= 0) return PERSONA_DIR_SKIP;
    if (low[0] == '.' && find_string(dots, countof(dots), low) < 0) return PERSONA_DIR_SKIP;
    return PERSONA_DIR_READ;
}

void persona_add_dir(PersonaRaw *r, const char *name) {
    char low[512];
    int len = lower(low, sizeof low, name);
    int g;
    FIND_GROUP(pt_dirs, low, g);
    if (g >= 0) { r->gc[g] += 1; return; }
    r->dirs += 1;
    count_words(low, len, pt_words, N_WORDS, r->nw);
    /* "2024", "2024-03", "2024 Italy": a folder with a year at the start */
    if (len >= 4 && (starts(low, "19") || starts(low, "20")) && is_digit(low[2]) && is_digit(low[3]) &&
        (len == 4 || !(low[4] >= 'a' && low[4] <= 'z')))
        r->dated += 1;
}

void persona_add_program_dir(PersonaRaw *r) { r->gc[PG_app_install] += 1; }
void persona_add_game(PersonaRaw *r) { r->gc[PG_game_install] += 1; }
void persona_add_repo(PersonaRaw *r) { r->sc[PS_repos] += 1; }
void persona_add_project(PersonaRaw *r) { r->sc[PS_projects] += 1; }

/* " visual studio code " : lower case, one space between the words, a space at each end. Returns the length, 0 for no word. */
static int app_words(char *norm, int cap, const char *name) {
    int n = 0;
    norm[n++] = ' ';
    for (const char *s = name; s && *s && n + 2 < cap; s++) {
        char c = (*s >= 'A' && *s <= 'Z') ? (char)(*s + 32) : *s;
        bool keep = is_word(c) || c == '.' || c == '+' || c == '-';
        if (keep) norm[n++] = c;
        else if (norm[n - 1] != ' ') norm[n++] = ' ';
    }
    if (norm[n - 1] != ' ') norm[n++] = ' ';
    norm[n] = 0;
    return n < 3 ? 0 : n;
}

/* Only the letters and digits of s: "Microsoft.VisualStudioCode" is "microsoftvisualstudiocode". Returns the length. */
static int squeeze(char *out, int cap, const char *s) {
    int n = 0;
    for (; *s && n + 1 < cap; s++) {
        char c = (*s >= 'A' && *s <= 'Z') ? (char)(*s + 32) : *s;
        if (is_word(c)) out[n++] = c;
    }
    out[n] = 0;
    return n;
}

void persona_use_app(PersonaRaw *r, const char *name, double age_days) {
    static const char *const not_use[] = { "install", "setup", "unins", "keygen", "patch", "update" };
    char norm[300], tight[300], file[300];
    if (!name || age_days < 0) return;
    lower(file, sizeof file, name);
    for (int i = 0; i < countof(not_use); i++)
        if (strstr(file, not_use[i])) return;
    size_t len = strlen(file);
    if (len > 4 && !strcmp(file + len - 4, ".exe")) file[len - 4] = 0;
    if (!app_words(norm, sizeof norm, file)) return;
    squeeze(tight, sizeof tight, file);
    r->uses += 1;
    for (int i = 0; i < N_APPS; i++) {
        char pat[80], one[80];
        snprintf(pat, sizeof pat, " %s ", pt_apps[i]);
        bool same = strstr(norm, pat) != NULL;
        /* an app ID has no spaces. A short name ("ida", "git") would be a part of other words */
        if (!same && squeeze(one, sizeof one, pt_apps[i]) >= 7) same = strstr(tight, one) != NULL;
        double *age = &r->days->app_age[i];
        if (same && (*age < 0 || age_days < *age)) *age = age_days;
    }
}

void persona_add_app(PersonaRaw *r, const char *name, bool shortcut) {
    char norm[300];
    if (!app_words(norm, sizeof norm, name)) return;
    if (shortcut) r->sc[PS_apps] += 1;
    for (int i = 0; i < N_APPS; i++) {
        if (r->ap[i]) continue;
        char pat[80];
        snprintf(pat, sizeof pat, " %s ", pt_apps[i]);
        if (strstr(norm, pat)) r->ap[i] = 1;
    }
}

/* ---- commits ---------------------------------------------------------------------------------------------------- */

static bool has_ci(const char *s, const char *needle) {
    size_t n = strlen(needle);
    for (; s && *s; s++) {
        size_t i = 0;
        while (i < n && s[i] && ((s[i] >= 'A' && s[i] <= 'Z') ? s[i] + 32 : s[i]) == needle[i]) i++;
        if (i == n) return true;
    }
    return false;
}

/* A line that names a coding tool as the author or co-author of the commit. */
static bool ai_made(const char *subject, const char *body) {
    static const char *const marks[] = {
        "co-authored-by: claude", "co-authored-by: copilot", "co-authored-by: cursor", "co-authored-by: codex",
        "co-authored-by: aider", "co-authored-by: devin", "co-authored-by: gemini", "co-authored-by: openhands",
        "co-authored-by: windsurf", "co-authored-by: chatgpt", "noreply@anthropic.com", "generated with claude",
        "generated with [claude code]", "generated by copilot", "aider: ",
    };
    for (int i = 0; i < countof(marks); i++)
        if (has_ci(body, marks[i]) || has_ci(subject, marks[i])) return true;
    return false;
}

/* "feat(ui): add the chip", "fix: a crash" */
static bool is_conventional(const char *low) {
    static const char *const types[] = { "build", "chore", "ci", "docs", "feat", "fix", "perf", "refactor", "revert", "style",
                                         "test" };
    char type[12];
    int n = 0;
    while (low[n] >= 'a' && low[n] <= 'z' && n < 11) { type[n] = low[n]; n++; }
    type[n] = 0;
    if (find_string(types, countof(types), type) < 0) return false;
    const char *p = low + n;
    if (*p == '(') {
        while (*p && *p != ')') p++;
        if (*p != ')') return false;
        p++;
    }
    if (*p == '!') p++;
    return *p == ':';
}

void persona_add_commit(PersonaRaw *r, const char *subject, const char *body, int hour, int weekday, bool own, double age_days) {
    if (!subject) return;
    r->commits_all += 1;
    if (!own) return;
    char low[400];
    int len = lower(low, sizeof low, subject);
    r->commits += 1;
    if (day_of(age_days) >= 0) r->days->commit[day_of(age_days)] = 1;
    r->subj_chars += len;
    if (starts(low, "merge ")) r->merge += 1;
    if (ai_made(subject, body)) r->ai += 1;
    if (is_conventional(low)) r->conv += 1;
    int words = 0;
    for (int i = 0; i < len;) {
        while (i < len && low[i] == ' ') i++;
        if (i < len) words++;
        while (i < len && low[i] != ' ') i++;
    }
    if (words <= 2) r->lazy += 1;
    if (hour >= 0 && hour < 5) r->night += 1;
    if (weekday == 6 || weekday == 7) r->weekend += 1;
    count_words(low, len, pt_cwords, N_CWORDS, r->cw);
}

void persona_set(PersonaRaw *r, const char *scalar, double value) {
    int i = persona_scalar_find(scalar);
    if (i >= 0) r->sc[i] = value;
}

void persona_finish(PersonaRaw *r) {
    /* A backup or an indexer opens a large part of the disk on one day. */
    const struct PersonaDays *d = r->days;
    double many = r->files * 0.01 > 500 ? r->files * 0.01 : 500;
    r->sc[PS_codedays] = r->sc[PS_commitdays] = 0;
    for (int i = 0; i < YEAR; i++) {
        r->sc[PS_codedays] += d->code[i];
        r->sc[PS_commitdays] += d->commit[i];
    }
    for (int g = 0; g < PG_COUNT; g++) {
        r->ed[g] = r->od[g] = 0;
        for (int i = 0; i < YEAR; i++) {
            r->ed[g] += d->changed[g][i];
            r->od[g] += d->hand[g][i] || (d->opened[g][i] && d->touched[i] <= many);
        }
    }
    for (int i = 0; i < N_APPS && r->uses > 0; i++) {
        double age = d->app_age[i];
        if (age >= 0 && age < YEAR) r->ap[i] = age <= 60 ? 1 : 0.6;
        else if (r->ap[i]) r->ap[i] = 0.25;
    }
    double files = r->files > 0 ? r->files : 1, commits = r->commits > 0 ? r->commits : 1;
    r->sc[PS_files] = r->files;
    r->sc[PS_bytes] = r->mb;
    r->sc[PS_dirs] = r->dirs;
    r->sc[PS_depth] = r->depth_sum / files;
    r->sc[PS_flat] = r->flat / files;
    r->sc[PS_old] = r->old / files;
    r->sc[PS_recent] = r->recent / files;
    r->sc[PS_dated] = r->dirs > 0 ? r->dated / r->dirs : 0;
    r->sc[PS_commits] = r->commits;
    r->sc[PS_own] = r->commits_all > 0 ? r->commits / r->commits_all : 0;
    r->sc[PS_ai] = r->ai / commits;
    r->sc[PS_conv] = r->conv / commits;
    r->sc[PS_merge] = r->merge / commits;
    r->sc[PS_lazy] = r->lazy / commits;
    r->sc[PS_subjlen] = r->subj_chars / commits;
    r->sc[PS_night] = r->night / commits;
    r->sc[PS_weekend] = r->weekend / commits;
    r->sc[PS_games] = r->gc[PG_game_install];
    r->sc[PS_videomb] = r->gc[PG_video] > 0 ? r->gb[PG_video] / r->gc[PG_video] : 0;
    r->sc[PS_tests] = r->code > 20 ? (r->tests / r->code > 1 ? 1 : r->tests / r->code) : 0;
}

/* ---- the network ------------------------------------------------------------------------------------------------ */

static float unit(double v) { return v < 0 ? 0.0f : v > 1 ? 1.0f : (float)v; }

void persona_features(const PersonaRaw *r, float *x) {
    double files = r->sc[PS_files] > 1 ? r->sc[PS_files] : 1;
    double mb = r->sc[PS_bytes] > 1e-6 ? r->sc[PS_bytes] : 1e-6;
    double commits = r->sc[PS_commits] > 1 ? r->sc[PS_commits] : 1;
    int o = 0;
    for (int g = 0; g < PG_COUNT; g++) x[o++] = unit(log1p(r->gc[g]) / 12.0);
    for (int g = 0; g < PG_COUNT; g++) x[o++] = (float)sqrt(unit(r->gc[g] / files));
    for (int g = 0; g < PG_COUNT; g++) x[o++] = (float)sqrt(unit(r->gb[g] / mb));
    for (int g = 0; g < PG_COUNT; g++) x[o++] = unit(log1p(r->ed[g]) / 5.9);
    for (int g = 0; g < PG_COUNT; g++) x[o++] = unit(log1p(r->od[g]) / 5.9);
    for (int w = 0; w < N_WORDS; w++) x[o++] = unit(log1p(r->nw[w]) / 9.0);
    for (int w = 0; w < N_CWORDS; w++) x[o++] = (float)sqrt(unit(r->cw[w] / commits));
    for (int a = 0; a < N_APPS; a++) x[o++] = unit(r->ap[a]);
    float *s = x + o;
    const double *sc = r->sc;
    for (int i = 0; i < PS_COUNT; i++) s[i] = unit(sc[i]);   /* the ratios: flat, old, recent, dated, own, ai, ... */
    s[PS_files] = unit(log10(1.0 + sc[PS_files]) / 7.0);
    s[PS_bytes] = unit(log10(1.0 + sc[PS_bytes]) / 8.0);
    s[PS_dirs] = (float)sqrt(unit(sc[PS_dirs] / files));
    s[PS_depth] = unit(sc[PS_depth] / 12.0);
    s[PS_desktop] = unit(log1p(sc[PS_desktop]) / 7.0);
    s[PS_downloads] = unit(log1p(sc[PS_downloads]) / 10.0);
    s[PS_repos] = unit(log1p(sc[PS_repos]) / 5.0);
    s[PS_commits] = unit(log1p(sc[PS_commits]) / 10.0);
    s[PS_subjlen] = unit(sc[PS_subjlen] / 100.0);
    s[PS_watched] = unit(log1p(sc[PS_watched]) / 7.0);
    s[PS_games] = unit(log1p(sc[PS_games]) / 6.0);
    s[PS_apps] = unit(log1p(sc[PS_apps]) / 7.0);
    s[PS_videomb] = unit(log10(1.0 + sc[PS_videomb]) / 4.0);
    s[PS_drives] = unit(sc[PS_drives] / 8.0);
    s[PS_projects] = unit(log1p(sc[PS_projects]) / 5.0);
    s[PS_codedays] = unit(log1p(sc[PS_codedays]) / 5.9);
    s[PS_commitdays] = unit(log1p(sc[PS_commitdays]) / 5.9);
}

/* out = w * in * scale + bias, then ReLU when relu. w has rows of n_in weights. */
static void layer(const signed char *w, const float *bias, float scale, const float *in, int n_in, float *out, int n_out,
                  bool relu) {
    for (int j = 0; j < n_out; j++) {
        const signed char *row = w + (size_t)j * (size_t)n_in;
        float sum = 0;
        for (int i = 0; i < n_in; i++) sum += (float)row[i] * in[i];
        sum = sum * scale + bias[j];
        out[j] = relu && sum < 0 ? 0 : sum;
    }
}

void persona_classify(const PersonaRaw *r, float *shares, bool rude) { persona_classify_all(r, shares, NULL, rude); }

void persona_classify_all(const PersonaRaw *r, float *shares, float *applies, bool rude) {
    float *x = malloc(sizeof(float) * N_INPUTS);
    float h1[PERSONA_H1], h2[PERSONA_H2], out[2 * N_TITLES];
    memset(shares, 0, sizeof(float) * N_TITLES);
    if (applies) memset(applies, 0, sizeof(float) * N_TITLES);
    if (!x) return;
    persona_features(r, x);
    layer(persona_w1, persona_b1, persona_s1, x, N_INPUTS, h1, PERSONA_H1, true);
    layer(persona_w2, persona_b2, persona_s2, h1, PERSONA_H1, h2, PERSONA_H2, true);
    /* the first half of the output is the share of each title, the second half tells if the title applies */
    layer(persona_w3, persona_b3, persona_s3, h2, PERSONA_H2, out, 2 * N_TITLES, false);
    free(x);
    memcpy(shares, out, sizeof(float) * N_TITLES);
    for (int t = 0; applies && t < N_TITLES; t++)
        applies[t] = !rude && pt_titles[t].rude ? 0 : (float)(1.0 / (1.0 + exp(-(double)out[N_TITLES + t])));
    float top = -1e30f, sum = 0;
    for (int t = 0; t < N_TITLES; t++)
        if ((rude || !pt_titles[t].rude) && shares[t] > top) top = shares[t];
    for (int t = 0; t < N_TITLES; t++) {
        shares[t] = !rude && pt_titles[t].rude ? 0 : (float)exp((double)(shares[t] - top));
        sum += shares[t];
    }
    for (int t = 0; t < N_TITLES; t++) shares[t] /= sum;
}

/* ---- the reasons ------------------------------------------------------------------------------------------------ */

/* "1,204,000" */
static void commas(char *out, int cap, double v) {
    char raw[32];
    int n = snprintf(raw, sizeof raw, "%.0f", v), k = 0;
    for (int i = 0; i < n && k + 2 < cap; i++) {
        out[k++] = raw[i];
        if ((n - i - 1) % 3 == 0 && i + 1 < n) out[k++] = ',';
    }
    out[k] = 0;
}

int persona_evidence(const PersonaRaw *r, int title, char lines[][112], int max) {
    if (!title_ok(title) || max <= 0) return 0;
    const PtTitle *t = &pt_titles[title];
    int n = 0;
    /* the first three file groups of the title that the scan found: the table has the most typical group first */
    for (int i = 0, shown = 0; i < 6 && t->groups[i] >= 0 && shown < 3 && n < max; i++) {
        if (r->gc[t->groups[i]] <= 0) continue;
        char num[32];
        commas(num, sizeof num, r->gc[t->groups[i]]);
        /* the mean size tells the kind: a lossless file of 80 KB is a sound effect, not a song */
        double mb = r->gb[t->groups[i]] / r->gc[t->groups[i]];
        if (r->gc[t->groups[i]] < 2) snprintf(lines[n++], 112, "%s %s", num, pt_group_labels[t->groups[i]]);
        else if (mb >= 100) snprintf(lines[n++], 112, "%s %s, %.0f MB each", num, pt_group_labels[t->groups[i]], mb);
        else if (mb >= 1) snprintf(lines[n++], 112, "%s %s, %.1f MB each", num, pt_group_labels[t->groups[i]], mb);
        else if (mb * 1024 >= 1) snprintf(lines[n++], 112, "%s %s, %.0f KB each", num, pt_group_labels[t->groups[i]], mb * 1024);
        else snprintf(lines[n++], 112, "%s %s", num, pt_group_labels[t->groups[i]]);
        shown++;
    }
    /* how much the user works with these files: the group with the most days, of the three most typical groups */
    if (n < max) {
        int g = -1;
        for (int i = 0; i < 3 && t->groups[i] >= 0; i++)
            if (r->ed[t->groups[i]] >= 1 && (g < 0 || r->ed[t->groups[i]] > r->ed[g])) g = t->groups[i];
        if (g >= 0)
            snprintf(lines[n++], 112, "New or changed %s on %.0f %s of the last year", pt_group_labels[g], r->ed[g],
                     r->ed[g] == 1 ? "day" : "days");
    }
    /* the three words of the title that are in the most names */
    if (n < max) {
        int top[3] = { -1, -1, -1 };
        for (const short *w = t->words; *w >= 0; w++) {
            if (r->nw[*w] < 2) continue;
            int at = *w;
            for (int k = 0; k < 3; k++)
                if (top[k] < 0 || r->nw[at] > r->nw[top[k]]) { int swap = top[k]; top[k] = at; at = swap; if (at < 0) break; }
        }
        if (top[0] >= 0) {
            int k = snprintf(lines[n], 112, "Names with the words: %s", pt_words[top[0]]);
            for (int i = 1; i < 3 && top[i] >= 0; i++) k += snprintf(lines[n] + k, (size_t)(112 - k), ", %s", pt_words[top[i]]);
            n++;
        }
    }
    /* the programs of the title */
    if (n < max) {
        int k = 0, shown = 0;
        for (const short *a = t->apps; *a >= 0 && shown < 4 && k < 80; a++) {
            if (r->ap[*a] < 0.5) continue;          /* installed, but not used in the last year */
            k += snprintf(lines[n] + k, (size_t)(112 - k), "%s%s", shown ? ", " : "Programs: ", pt_app_names[*a]);
            shown++;
        }
        if (shown) n++;
    }
    for (int i = 0; i < 4 && t->scalars[i] >= 0 && n < max; i++) {
        int s = t->scalars[i];
        double v = r->sc[s];
        if (v <= 0 && s != PS_files && s != PS_desktop && s != PS_downloads) continue;
        if (s == PS_ai || s == PS_conv || s == PS_lazy || s == PS_night) {
            if (v < 0.05) continue;
            snprintf(lines[n++], 112, "%d%% %s", (int)(v * 100 + 0.5), pt_scalar_labels[s]);
        } else {
            char num[32];
            commas(num, sizeof num, v);
            snprintf(lines[n++], 112, "%s %s", num, pt_scalar_labels[s]);
        }
    }
    return n;
}

/* ---- the saved form --------------------------------------------------------------------------------------------- */

/* A number that changes when the tables change. */
static uint32_t signature(void) {
    uint32_t h = 2166136261u;
#define MIX(s) for (const char *p_ = (s); *p_; p_++) h = (h ^ (uint8_t)*p_) * 16777619u
    for (int i = 0; i < PG_COUNT; i++) MIX(pt_group_labels[i]);
    for (int i = 0; i < N_WORDS; i++) MIX(pt_words[i]);
    for (int i = 0; i < N_CWORDS; i++) MIX(pt_cwords[i]);
    for (int i = 0; i < N_APPS; i++) MIX(pt_apps[i]);
    for (int i = 0; i < PS_COUNT; i++) MIX(scalar_ids[i]);
#undef MIX
    return h;
}

typedef struct Buf { char *s; size_t n, cap; } Buf;

static void put(Buf *b, const char *text) {
    size_t len = strlen(text);
    if (b->n + len + 1 > b->cap) {
        size_t cap = (b->cap ? b->cap * 2 : 4096) + len;
        char *s = realloc(b->s, cap);
        if (!s) return;
        b->s = s;
        b->cap = cap;
    }
    memcpy(b->s + b->n, text, len + 1);
    b->n += len;
}

static void put_array(Buf *b, const char *key, const double *v, int n) {
    put(b, key);
    for (int i = 0; i < n; i++) {
        if (!v[i]) continue;
        char one[48];
        snprintf(one, sizeof one, " %d:%.7g", i, v[i]);
        put(b, one);
    }
    put(b, "\n");
}

char *persona_raw_save(const PersonaRaw *r) {
    Buf b = { 0 };
    char head[48];
    snprintf(head, sizeof head, "persona 1 %08x\n", signature());
    put(&b, head);
    put_array(&b, "gc", r->gc, PG_COUNT);
    put_array(&b, "gb", r->gb, PG_COUNT);
    put_array(&b, "nw", r->nw, N_WORDS);
    put_array(&b, "cw", r->cw, N_CWORDS);
    put_array(&b, "ap", r->ap, N_APPS);
    put_array(&b, "sc", r->sc, PS_COUNT);
    put_array(&b, "ed", r->ed, PG_COUNT);
    put_array(&b, "od", r->od, PG_COUNT);
    return b.s;
}

bool persona_raw_load(PersonaRaw *r, const char *text) {
    unsigned sig = 0;
    int version = 0;
    if (!text || sscanf(text, "persona %d %x", &version, &sig) != 2 || version != 1 || sig != signature()) return false;
    struct { const char *key; double *v; int n; } arrays[] = {
        { "gc", r->gc, PG_COUNT }, { "gb", r->gb, PG_COUNT }, { "nw", r->nw, N_WORDS },
        { "cw", r->cw, N_CWORDS }, { "ap", r->ap, N_APPS },   { "sc", r->sc, PS_COUNT },
        { "ed", r->ed, PG_COUNT }, { "od", r->od, PG_COUNT },
    };
    for (int a = 0; a < countof(arrays); a++) memset(arrays[a].v, 0, sizeof(double) * (size_t)arrays[a].n);
    const char *line = strchr(text, '\n');
    while (line && *++line) {
        int a = 0;
        while (a < countof(arrays) && strncmp(line, arrays[a].key, 2)) a++;
        const char *end = strchr(line, '\n');
        if (a < countof(arrays)) {
            const char *p = line + 2;
            while (*p == ' ') {
                char *q;
                long i = strtol(p + 1, &q, 10);
                if (*q != ':') return false;
                double v = strtod(q + 1, &q);
                if (i < 0 || i >= arrays[a].n) return false;
                arrays[a].v[i] = v;
                p = q;
            }
        }
        line = end;
    }
    return true;
}
