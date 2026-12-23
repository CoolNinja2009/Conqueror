/* persona_scan.c: the worker that reads the disk for the "What you are" classifier (see persona_scan.h). */
#include "persona_scan.h"
#include "git.h"
#include "util.h"
#include "watch.h"
#include "plat/plat.h"
#include "plat/plat_paths.h"
#ifndef _WIN32
#include "plat/plat_apps.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define PATH_CAP 2048            /* a longer path is not read */
#define MAX_DEPTH 40
#define MAX_FILES 6000000        /* the scan stops there: the picture does not change after that many */
#define MAX_REPOS 60             /* the repositories whose commits are read */
#define COMMITS_PER_REPO 300
#define FT_PER_DAY 864000000000.0

struct PersonaScan {
    PersonaScanOpts opts;
    wchar_t **roots;             /* a copy of opts.roots */
    PlatThread *th;
    PlatAtomic state, cancel, phase;
    PlatAtomic64 files;
    PersonaRaw *raw;
    uint64_t now;                /* the start of the scan, as a file time */
    wchar_t *known[6];           /* Desktop, Downloads, Documents, Pictures, Music, Videos (NULL when none) */
    wchar_t *profile;            /* the profile folder of the user, NULL with opts.roots */
    wchar_t *repos[MAX_REPOS];
    int n_repos;
    wchar_t path[PATH_CAP], api[PATH_CAP + 16];
};

typedef struct Ent { uint32_t name; uint32_t attrs; uint64_t size, written; } Ent;
typedef struct Level { char *names; size_t used, cap; Ent *ents; int n, room; } Level;

static bool stopped(PersonaScan *s) {
    return plat_atomic_get(&s->cancel) || plat_atomic_get64(&s->files) >= MAX_FILES;
}

static bool level_add(Level *l, const wchar_t *name, const PlatDirEntry *e) {
    char u8[780];
    int len = u8_from_w(u8, sizeof u8, name, -1);
    if (len <= 0) return true;   /* a name that has no UTF-8 form: not counted */
    if (l->used + (size_t)len + 1 > l->cap) {
        size_t cap = l->cap ? l->cap * 2 : 4096;
        while (cap < l->used + (size_t)len + 1) cap *= 2;
        char *names = realloc(l->names, cap);
        if (!names) return false;
        l->names = names;
        l->cap = cap;
    }
    if (l->n == l->room) {
        int room = l->room ? l->room * 2 : 64;
        Ent *ents = realloc(l->ents, sizeof(Ent) * (size_t)room);
        if (!ents) return false;
        l->ents = ents;
        l->room = room;
    }
    memcpy(l->names + l->used, u8, (size_t)len + 1);
    l->ents[l->n++] = (Ent){ (uint32_t)l->used, e->attrs, e->size, e->written };
    l->used += (size_t)len + 1;
    return true;
}

static PlatDir *open_dir(PersonaScan *s) {
    path_for_api(s->api, countof(s->api), s->path);
    return plat_dir_open(s->api, PLAT_DIR_LARGE_FETCH);
}

static bool is_dots(const wchar_t *n) { return n[0] == L'.' && (!n[1] || (n[1] == L'.' && !n[2])); }

/* Appends \name to s->path (len: its length now). Returns the new length, 0 when the path is too long. */
static int push(PersonaScan *s, int len, const char *name) {
    wchar_t w[400];
    int n = w_from_u8(w, countof(w), name, -1);
    if (n <= 0 || len + n + 2 >= PATH_CAP) return 0;
    if (len && !plat_is_sep(s->path[len - 1])) s->path[len++] = PLAT_SEP;
    memcpy(s->path + len, w, sizeof(wchar_t) * (size_t)(n + 1));
    return len + n;
}

static bool is_known(PersonaScan *s) {
    for (int i = 0; i < 6; i++)
        if (s->known[i] && !plat_path_cmp(s->known[i], s->path)) return true;
    return false;
}

/* The subfolders of s->path, each as one game. */
static void count_games(PersonaScan *s) {
    PlatDir *d = open_dir(s);
    if (!d) return;
    PlatDirEntry e;
    while (plat_dir_next(d, &e))
        if ((e.attrs & PLAT_ATTR_DIRECTORY) && !is_dots(e.name)) persona_add_game(s->raw);
    plat_dir_close(d);
}

/* Reads the folder s->path[0..len). depth: folders below the scan root. name: its own name ("" at a root). */
static void walk(PersonaScan *s, int len, int depth, const char *name, bool at_profile, bool at_drive) {
    if (stopped(s) || depth > MAX_DEPTH) return;
    s->path[len] = 0;
    PlatDir *d = open_dir(s);
    if (!d) return;
    Level l = { 0 };
    PlatDirEntry e;
    int exes = 0, dlls = 0;
    bool repo = false, ok = true;
    while (ok && plat_dir_next(d, &e)) {
        if (is_dots(e.name)) continue;
        if (!_wcsicmp(e.name, L".git")) { repo = true; continue; }
        if (e.attrs & PLAT_ATTR_REPARSE_POINT) continue;                       /* a link: its target has its own place */
        if ((e.attrs & PLAT_ATTR_HIDDEN) && (e.attrs & PLAT_ATTR_SYSTEM)) continue;
        ok = level_add(&l, e.name, &e);
    }
    plat_dir_close(d);
    for (int i = 0; i < l.n; i++) {
        if (l.ents[i].attrs & PLAT_ATTR_DIRECTORY) continue;
        const char *n = l.names + l.ents[i].name;
        if (persona_is_exe(n)) exes++;
        else if (persona_is_dll(n)) dlls++;
    }
    if (depth > 0 && exes >= 1 && dlls >= 3) {
        /* a program with its libraries: it tells what is installed, and its files tell nothing about the user */
        persona_add_program_dir(s->raw);
        persona_add_app(s->raw, name, false);
        free(l.names);
        free(l.ents);
        return;
    }
    if (repo) {
        persona_add_repo(s->raw);
        if (s->n_repos < MAX_REPOS) s->repos[s->n_repos++] = w_dup(s->path);
    }
    bool flat = is_known(s);
    for (int i = 0; i < l.n && !stopped(s); i++) {
        const Ent *en = &l.ents[i];
        const char *n = l.names + en->name;
        if (!(en->attrs & PLAT_ATTR_DIRECTORY)) {
            double age = en->written && s->now > en->written ? (double)(s->now - en->written) / FT_PER_DAY : -1;
            persona_add_file(s->raw, n, en->size, age, depth, flat);
            plat_atomic_set64(&s->files, plat_atomic_get64(&s->files) + 1);
            continue;
        }
        PersonaDirKind kind = persona_dir_kind(n, name);
        if (kind == PERSONA_DIR_SKIP) continue;
        if (kind == PERSONA_DIR_COUNTED) { persona_add_dir(s->raw, n); continue; }
        /* tool folders in the profile (.cargo, .docker, ...): caches, not the work of the user */
        if (at_profile && n[0] == '.') continue;
        /* at the root of a drive: the profiles of all users. The profile of this user is its own root. */
        if (at_drive && !_stricmp(n, "users")) continue;
        int child = push(s, len, n);
        if (!child) continue;
        if (s->profile && !plat_path_cmp(s->profile, s->path)) continue;
        if (kind == PERSONA_DIR_GAMES) { count_games(s); continue; }
        persona_add_dir(s->raw, n);
        walk(s, child, depth + 1, n, false, false);
    }
    free(l.names);
    free(l.ents);
}

/* ---- programs --------------------------------------------------------------------------------------------------- */

#ifdef _WIN32
/* The shortcuts below s->path, each as one program. */
static void walk_shortcuts(PersonaScan *s, int len, int depth) {
    if (plat_atomic_get(&s->cancel) || depth > 6) return;
    s->path[len] = 0;
    PlatDir *d = open_dir(s);
    if (!d) return;
    Level l = { 0 };
    PlatDirEntry e;
    bool ok = true;
    while (ok && plat_dir_next(d, &e))
        if (!is_dots(e.name)) ok = level_add(&l, e.name, &e);
    plat_dir_close(d);
    for (int i = 0; i < l.n; i++) {
        char *n = l.names + l.ents[i].name;
        if (l.ents[i].attrs & PLAT_ATTR_DIRECTORY) {
            int child = push(s, len, n);
            if (child) walk_shortcuts(s, child, depth + 1);
            continue;
        }
        size_t nl = strlen(n);
        if (nl < 5 || _stricmp(n + nl - 4, ".lnk")) continue;
        n[nl - 4] = 0;
        if (u8_contains_ci(n, (int)nl - 4, "uninstall", 9)) continue;
        persona_add_app(s->raw, n, true);
    }
    free(l.names);
    free(l.ents);
}

/* The folders directly in s->path, each as one program. */
static void program_dirs(PersonaScan *s) {
    PlatDir *d = open_dir(s);
    if (!d) return;
    PlatDirEntry e;
    while (plat_dir_next(d, &e)) {
        char u8[780];
        if (!(e.attrs & PLAT_ATTR_DIRECTORY) || is_dots(e.name)) continue;
        if (u8_from_w(u8, sizeof u8, e.name, -1) > 0) persona_add_app(s->raw, u8, false);
    }
    plat_dir_close(d);
}

#endif

static int count_items(PersonaScan *s, const wchar_t *folder) {
    if (!folder) return 0;
    wcsncpy(s->path, folder, PATH_CAP - 1);
    s->path[PATH_CAP - 1] = 0;
    PlatDir *d = open_dir(s);
    if (!d) return 0;
    PlatDirEntry e;
    int n = 0;
    while (plat_dir_next(d, &e))
        if (!is_dots(e.name) && _wcsicmp(e.name, L"desktop.ini")) n++;
    plat_dir_close(d);
    return n;
}

#ifndef _WIN32
static void add_program(void *user, const char *name) { persona_add_app(((PersonaScan *)user)->raw, name, true); }
static void programs(PersonaScan *s) { plat_apps_names(add_program, s); }      /* the applications of the menu */
#else
static void programs(PersonaScan *s) {
    static const wchar_t *const menus[] = { L"%APPDATA%\\Microsoft\\Windows\\Start Menu\\Programs",
                                            L"%ProgramData%\\Microsoft\\Windows\\Start Menu\\Programs" };
    static const wchar_t *const folders[] = { L"%ProgramFiles%", L"%ProgramFiles(x86)%", L"%LOCALAPPDATA%\\Programs" };
    for (int i = 0; i < countof(menus); i++) {
        int n = plat_env_expand(menus[i], s->path, PATH_CAP);
        if (n > 0 && s->path[0] != L'%') walk_shortcuts(s, n, 0);
    }
    for (int i = 0; i < countof(folders); i++) {
        int n = plat_env_expand(folders[i], s->path, PATH_CAP);
        if (n > 0 && s->path[0] != L'%') program_dirs(s);
    }
}
#endif

/* ---- Git ----------------------------------------------------------------------------------------------------------- */

static void trim(char *t) {
    size_t n = strlen(t);
    while (n && (t[n - 1] == '\n' || t[n - 1] == '\r' || t[n - 1] == ' ')) t[--n] = 0;
}

/* The commits of one repository. The format is: \x1e email \x1f "HH u" \x1f subject \x1f body. */
static void repo_commits(PersonaScan *s, const wchar_t *root) {
    char email[200] = "", err[160];
    GitOutput out = { 0 };
    const wchar_t *const who[] = { L"config", L"user.email" };
    if (git_exec(root, who, 2, 8000, 4096, &s->cancel, &out, err, sizeof err)) {
        if (out.code == 0 && out.data) snprintf(email, sizeof email, "%s", out.data);
        git_output_free(&out);
    }
    trim(email);
    wchar_t count[16];
    swprintf(count, countof(count), L"%d", COMMITS_PER_REPO);
    const wchar_t *const log[] = { L"log", L"-n", count, L"--date=format:%H %u", L"--format=%x1e%ae%x1f%ad%x1f%s%x1f%b" };
    memset(&out, 0, sizeof out);
    if (!git_exec(root, log, countof(log), 15000, 4u << 20, &s->cancel, &out, err, sizeof err)) return;
    if (out.code == 0 && out.data) {
        for (char *rec = strchr(out.data, '\x1e'); rec;) {
            char *next = strchr(rec + 1, '\x1e');
            if (next) *next = 0;
            char *f[4] = { rec + 1, NULL, NULL, NULL };
            for (int i = 1; i < 4 && f[i - 1]; i++) {
                f[i] = strchr(f[i - 1], '\x1f');
                if (f[i]) *f[i]++ = 0;
            }
            if (f[2]) {
                int hour = -1, day = 0;
                sscanf(f[1], "%d %d", &hour, &day);
                bool own = !email[0] || !_stricmp(f[0], email);
                persona_add_commit(s->raw, f[2], f[3], hour, day, own);
            }
            rec = next;
        }
    }
    git_output_free(&out);
}

/* ---- the thread --------------------------------------------------------------------------------------------------- */

static unsigned scan_main(void *arg) {
    PersonaScan *s = arg;
    if (s->opts.quiet) plat_thread_priority(NULL, PLAT_PRIORITY_BACKGROUND_BEGIN);
    uint32_t quiet = plat_quiet_errors_begin();
    s->now = plat_time_now();
    bool system = !s->opts.roots;
    if (system) {
        static const PlatKnownFolder ids[6] = { PLAT_FOLDER_DESKTOP,  PLAT_FOLDER_DOWNLOADS, PLAT_FOLDER_DOCUMENTS,
                                                PLAT_FOLDER_PICTURES, PLAT_FOLDER_MUSIC,     PLAT_FOLDER_VIDEOS };
        for (int i = 0; i < 6; i++) s->known[i] = plat_known_folder(ids[i], 0);
        wchar_t home[PATH_CAP];
        if (plat_env_expand(L"%USERPROFILE%", home, PATH_CAP) > 0 && home[0] != L'%') s->profile = w_dup(home);
        if (s->profile) {
            wcscpy(s->path, s->profile);
            walk(s, (int)wcslen(s->path), 0, "", true, false);
        }
        int drives = 0;
        enum { ROOTS = 26, ROOT_CAP = 512 };
        wchar_t *roots = calloc(ROOTS, ROOT_CAP * sizeof *roots);
        int n = roots ? plat_drive_roots(roots, ROOT_CAP, ROOTS) : 0;
        for (int i = 0; i < n && i < ROOTS; i++) {
            const wchar_t *root = roots + (size_t)i * ROOT_CAP;
            if (plat_drive_type(root) != PLAT_DRIVE_FIXED) continue;
            drives++;
            size_t len = wcslen(root);
#ifndef _WIN32                          /* "/" has the system, and the disk of the home folder was read above */
            if (len == 1 || (s->profile && !plat_path_ncmp(s->profile, root, len))) continue;
#endif
            wcscpy(s->path, root);
            walk(s, (int)len, 0, "", false, true);
        }
        free(roots);
        persona_set(s->raw, "drives", drives);
        persona_set(s->raw, "desktop", count_items(s, s->known[0]));
        persona_set(s->raw, "downloads", count_items(s, s->known[1]));
        plat_atomic_set(&s->phase, PERSONA_PHASE_PROGRAMS);
        programs(s);
        int videos = 0, done = 0;
        watch_stats(&videos, &done);
        persona_set(s->raw, "watched", videos);
        persona_set(s->raw, "watchdone", videos ? (double)done / videos : 0);
    } else {
        for (int i = 0; i < s->opts.n_roots && !stopped(s); i++) {
            wcsncpy(s->path, s->roots[i], PATH_CAP - 1);
            s->path[PATH_CAP - 1] = 0;
            walk(s, (int)wcslen(s->path), 0, "", false, false);
        }
        persona_set(s->raw, "drives", 1);
    }
    plat_atomic_set(&s->phase, PERSONA_PHASE_GIT);
    if (git_available())
        for (int i = 0; i < s->n_repos && !plat_atomic_get(&s->cancel); i++) repo_commits(s, s->repos[i]);
    persona_finish(s->raw);
    plat_quiet_errors_end(quiet);
    if (s->opts.quiet) plat_thread_priority(NULL, PLAT_PRIORITY_BACKGROUND_END);
    plat_atomic_set(&s->state, plat_atomic_get(&s->cancel) ? PERSONA_SCAN_CANCELLED : PERSONA_SCAN_DONE);
    if (s->opts.wake) s->opts.wake();
    return 0;
}

PersonaScan *persona_scan_start(const PersonaScanOpts *opts) {
    PersonaScan *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    if (opts) s->opts = *opts;
    s->raw = persona_raw_new();
    bool ok = s->raw != NULL;
    if (ok && s->opts.roots) {
        s->roots = calloc((size_t)s->opts.n_roots + 1, sizeof *s->roots);
        ok = s->roots != NULL;
        for (int i = 0; ok && i < s->opts.n_roots; i++) ok = (s->roots[i] = w_dup(s->opts.roots[i])) != NULL;
        s->opts.roots = (const wchar_t *const *)s->roots;
    }
    s->state = PERSONA_SCAN_RUNNING;
    if (ok) s->th = plat_thread_start(scan_main, s);
    if (!s->th) {
        persona_scan_free(s);
        return NULL;
    }
    return s;
}

PersonaScanState persona_scan_state(PersonaScan *s, uint64_t *files, PersonaScanPhase *phase) {
    if (files) *files = (uint64_t)plat_atomic_get64(&s->files);
    if (phase) *phase = (PersonaScanPhase)plat_atomic_get(&s->phase);
    return (PersonaScanState)plat_atomic_get(&s->state);
}

const PersonaRaw *persona_scan_raw(PersonaScan *s) {
    return s && plat_atomic_get(&s->state) == PERSONA_SCAN_DONE ? s->raw : NULL;
}

void persona_scan_cancel(PersonaScan *s) { if (s) plat_atomic_set(&s->cancel, 1); }

void persona_scan_free(PersonaScan *s) {
    if (!s) return;
    persona_scan_cancel(s);
    if (s->th) {
        plat_thread_join(s->th, PLAT_FOREVER);
        plat_thread_free(s->th);
    }
    for (int i = 0; i < 6; i++) free(s->known[i]);
    for (int i = 0; i < s->n_repos; i++) free(s->repos[i]);
    for (int i = 0; s->roots && s->roots[i]; i++) free(s->roots[i]);
    free(s->roots);
    free(s->profile);
    persona_raw_free(s->raw);
    free(s);
}
