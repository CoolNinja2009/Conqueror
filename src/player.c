/* player.c: mpv or the VLC helper, followed over mpv's JSON IPC (player.h). One thread per player: it connects to the pipe, asks mpv to
 * observe the properties it needs, then reads newline-separated JSON messages with overlapped I/O, waiting on the
 * quit event too so player_quit never hangs on a quiet player. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "db.h"
#include "player.h"
#include "util.h"
#include "watch.h"
#include "plat/plat.h"
#include "plat/plat_pipe_client.h"
#include "plat/plat_player_ipc.h"

#define CONNECT_MS 10000       /* mpv has this long to open its pipe */
#define LINE_MAX_BYTES (1 << 20)

typedef struct Player {
    PlatProc *process;         /* NULL in tests */
    const char *name;          /* "mpv" or "vlc", for watch history */
    wchar_t pipe[PLAT_PIPE_MAX];
    wchar_t file[WATCH_PATH], from[WATCH_PATH];   /* from: the copy that it reads, or "" */
    PlatThread *thread;
    struct Player *next;
} Player;

static struct {
    PlatLock lock;
    Player *list;
    PlatEvent *quit;           /* manual reset; set by player_quit */
    void (*wake)(void);
} P = { .lock = PLAT_LOCK_INIT };

/* player_available's reminder: a changed choice is looked up again at once. */
static uint64_t avail_at[2];
static bool avail_have[2];

void player_set_wake(void (*wake)(void)) { P.wake = wake; }

/* ---- finding mpv ---- */

static bool is_file(const wchar_t *p) {
    uint32_t a = plat_attrs(p);
    return a != PLAT_ATTR_INVALID && !(a & PLAT_ATTR_DIRECTORY);
}

bool player_find_mpv(wchar_t *out, int cap) {
    char set[WATCH_PATH * 3];
    if (db_get_text("player.mpv", set, sizeof set) && set[0]) {
        w_from_u8(out, cap, set, -1);
        if (is_file(out)) return true;
    }
    if (plat_env_get(L"CONQUEROR_MPV", out, cap) > 0 && is_file(out)) return true;
    wchar_t exe[PLAT_PATH_MAX * 2], dir[PLAT_PATH_MAX * 2];
    if (plat_exe_path(exe, countof(exe)) > 0 && path_parent(exe, dir, countof(dir))) {
        /* our own player (libmpv in a Conqueror window), when it was installed with its libmpv */
#ifndef _WIN32
        /* the packages of the system bring libmpv */
        if (path_join(out, cap, dir, L"ConquerorPlayer") && is_file(out) && plat_lib_present(L"libmpv.so.2")) return true;
#endif
        wchar_t dll[PLAT_PATH_MAX * 2];
        if (path_join(out, cap, dir, L"ConquerorPlayer" PLAT_EXE) && is_file(out) &&
            ((path_join(dll, countof(dll), dir, L"libmpv-2.dll") && is_file(dll)) ||
             (path_join(dll, countof(dll), dir, L"mpv" PLAT_SEPW L"libmpv-2.dll") && is_file(dll))))
            return true;
        static const wchar_t *const beside[] = { L"mpv" PLAT_EXE, L"mpv" PLAT_SEPW L"mpv" PLAT_EXE };
        for (int i = 0; i < countof(beside); i++)
            if (path_join(out, cap, dir, beside[i]) && is_file(out)) return true;
    }
    if (plat_search_path(NULL, L"mpv" PLAT_EXE, NULL, out, cap) > 0 && is_file(out)) return true;
    /* winget installs mpv as a portable app with a link in its Links folder, which joins PATH only for programs
     * started after it */
    static const wchar_t *const links[] = { L"%LOCALAPPDATA%\\Microsoft\\WinGet\\Links\\mpv.exe",
                                            L"%ProgramFiles%\\WinGet\\Links\\mpv.exe" };
    for (int i = 0; i < countof(links); i++) {
        if (plat_env_expand(links[i], out, cap) > 0 && is_file(out)) return true;
    }
    /* mpv's installer registers it under App Paths (what Run and ShellExecute use) without touching PATH */
    static const PlatRegRoot roots[] = { PLAT_REG_USER, PLAT_REG_MACHINE };
    for (int i = 0; i < countof(roots); i++) {
        wchar_t v[WATCH_PATH];
        if (!plat_reg_string(roots[i], L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\App Paths\\mpv.exe", NULL, true,
                             v, WATCH_PATH))
            continue;
        wchar_t *p = v;
        size_t vlen = wcslen(p);
        if (vlen >= 2 && p[0] == L'"' && p[vlen - 1] == L'"') { p[vlen - 1] = 0; p++; }
        if (plat_env_expand(p, out, cap) > 0 && is_file(out)) return true;
    }
    return false;
}

bool player_set_mpv(const wchar_t *path) {
    if (!path || !path[0] || wcslen(path) >= WATCH_PATH || !is_file(path)) return false;
    if (!plat_player_is_program(path)) return false;
    char u8[WATCH_PATH * 3];
    u8_from_w(u8, sizeof u8, path, -1);
    db_set_text("player.mpv", u8);
    avail_at[0] = 0;
    return true;
}

static bool app_dir(wchar_t *dir, int cap) {
    wchar_t exe[PLAT_PATH_MAX * 2];
    return plat_exe_path(exe, countof(exe)) > 0 && path_parent(exe, dir, cap);
}

static bool has_libvlc(const wchar_t *dir) {
    wchar_t dll[WATCH_PATH];
    return dir[0] && path_join(dll, WATCH_PATH, dir, L"libvlc.dll") && is_file(dll);
}

bool player_has_vlc(void) {
#ifdef _WIN32
    return true;
#else
    wchar_t dir[WATCH_PATH], helper[WATCH_PATH];
    return plat_env_get(L"CONQUEROR_VLC_HELPER", helper, WATCH_PATH) > 0 ||
           (app_dir(dir, WATCH_PATH) && path_join(helper, WATCH_PATH, dir, L"ConquerorVLC") && is_file(helper));
#endif
}

bool player_find_vlc(wchar_t *helper, int hcap, wchar_t *vlc_dir, int dcap) {
    wchar_t dir[WATCH_PATH];
    if (!app_dir(dir, WATCH_PATH)) return false;
    if (!(plat_env_get(L"CONQUEROR_VLC_HELPER", helper, hcap) > 0 && is_file(helper)) &&
        !(path_join(helper, hcap, dir, L"ConquerorVLC" PLAT_EXE) && is_file(helper)))
        return false;
    /* LibVLC: the copy shipped in our vlc folder, CONQUEROR_VLC_DIR, then an installed VLC */
    if (path_join(vlc_dir, dcap, dir, L"vlc") && has_libvlc(vlc_dir)) return true;
    if (plat_env_get(L"CONQUEROR_VLC_DIR", vlc_dir, dcap) > 0 && has_libvlc(vlc_dir)) return true;
    static const PlatRegRoot roots[] = { PLAT_REG_MACHINE, PLAT_REG_USER };
    for (int i = 0; i < countof(roots); i++) {
        if (plat_reg_string(roots[i], L"SOFTWARE\\VideoLAN\\VLC", L"InstallDir", true, vlc_dir, dcap) &&
            has_libvlc(vlc_dir))
            return true;
    }
    return false;
}

PlayerKind player_preferred(void) {
    char v[16];
    return db_get_text("player", v, sizeof v) && !strcmp(v, "vlc") ? PLAYER_VLC : PLAYER_MPV;
}

PlayerKind player_default_app(const wchar_t *path) {
    const wchar_t *ext = path ? wcsrchr(path, L'.') : NULL;
    if (!ext || wcschr(ext, PLAT_SEP)) return PLAYER_PREFERRED;
    wchar_t exe[PLAT_PATH_MAX];
    if (!plat_player_open_with(ext, exe, PLAT_PATH_MAX)) return PLAYER_PREFERRED;
    const wchar_t *leaf = wcsrchr(exe, PLAT_SEP);
    leaf = leaf ? leaf + 1 : exe;
    if (!_wcsicmp(leaf, L"vlc" PLAT_EXE) || !_wcsicmp(leaf, L"ConquerorVLC" PLAT_EXE)) return PLAYER_VLC;
    if (!_wcsicmp(leaf, L"mpv" PLAT_EXE) || !_wcsicmp(leaf, L"mpv.com") || !_wcsicmp(leaf, L"ConquerorPlayer" PLAT_EXE)) return PLAYER_MPV;
    return PLAYER_PREFERRED;
}

/* The extension of path (no dot) in lower-case ASCII, or "" if it has none or it is too long. */
static void ext_of(const wchar_t *path, char *out, int cap) {
    out[0] = 0;
    const wchar_t *ext = path ? wcsrchr(path, L'.') : NULL;
    if (!ext || wcschr(ext, PLAT_SEP) || wcschr(ext, L'/')) return;
    int n = 0;
    for (const wchar_t *p = ext + 1; *p; p++) {
        if (n + 1 >= cap || *p > 127) { out[0] = 0; return; }
        out[n++] = (char)(*p >= L'A' && *p <= L'Z' ? *p + 32 : *p);
    }
    out[n] = 0;
}

bool player_is_audio(const wchar_t *path) {
    static const char *const exts[] = { "mp3", "m4a", "aac", "flac", "wav", "ogg", "oga", "opus", "wma", "aif",
                                        "aiff", "alac", "ape", "wv", "mka", "ac3", "dts", "mp2", "amr" };
    char e[8];
    ext_of(path, e, sizeof e);
    for (size_t i = 0; e[0] && i < countof(exts); i++)
        if (!strcmp(e, exts[i])) return true;
    return false;
}

void player_set_preferred(PlayerKind k) { db_set_text("player", k == PLAYER_VLC ? "vlc" : "mpv"); }

bool player_available(PlayerKind k) {
    /* asked while menus draw: look again at most every 2 s */
    int i = k == PLAYER_VLC;
    uint64_t now = plat_ticks_ms();
    if (!avail_at[i] || now - avail_at[i] > 2000) {
        wchar_t a[WATCH_PATH], b[WATCH_PATH];
        avail_have[i] = i ? player_find_vlc(a, WATCH_PATH, b, WATCH_PATH) : player_find_mpv(a, WATCH_PATH);
        avail_at[i] = now;
    }
    return avail_have[i];
}

/* ---- JSON: just enough to read mpv's messages (one object per line) ---- */

static const char *ws(const char *p) {
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    return p;
}

static const char *skip_string(const char *p) {   /* p at the opening quote */
    for (p++; *p && *p != '"'; p++)
        if (*p == '\\' && p[1]) p++;
    return *p ? p + 1 : p;
}

static const char *skip_value(const char *p) {
    p = ws(p);
    if (*p == '"') return skip_string(p);
    if (*p == '{' || *p == '[') {
        int depth = 0;
        while (*p) {
            if (*p == '"') { p = skip_string(p); continue; }
            if (*p == '{' || *p == '[') depth++;
            else if ((*p == '}' || *p == ']') && --depth == 0) return p + 1;
            p++;
        }
        return p;
    }
    while (*p && *p != ',' && *p != '}' && *p != ']') p++;
    return p;
}

/* The value of a top-level key of the object in s, or NULL. */
static const char *jget(const char *s, const char *key) {
    const char *p = ws(s);
    if (*p != '{') return NULL;
    p++;
    size_t klen = strlen(key);
    for (;;) {
        p = ws(p);
        if (*p != '"') return NULL;
        const char *k = p + 1, *after = skip_string(p);
        bool match = (size_t)(after - 1 - k) == klen && !memcmp(k, key, klen);
        p = ws(after);
        if (*p != ':') return NULL;
        p = ws(p + 1);
        if (match) return p;
        p = ws(skip_value(p));
        if (*p != ',') return NULL;
        p++;
    }
}

static int hex4(const char *p) {
    int v = 0;
    for (int i = 0; i < 4; i++) {
        char c = p[i];
        int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0) return -1;
        v = v * 16 + d;
    }
    return v;
}

/* A string value as UTF-16. False if v isn't a string. */
static bool jwstr(const char *v, wchar_t *out, int cap) {
    if (!v || *v != '"') return false;
    int n = 0;
    for (const char *p = v + 1; *p && *p != '"' && n < cap - 1;) {
        if (*p == '\\') {
            char c = p[1];
            if (c == 'u') {
                int u = hex4(p + 2);
                if (u < 0) return false;
                out[n++] = (wchar_t)u;
                p += 6;
                continue;
            }
            out[n++] = c == 'n' ? L'\n' : c == 't' ? L'\t' : c == 'r' ? L'\r' : c == 'b' ? L'\b' : c == 'f' ? L'\f' : (wchar_t)c;
            p += 2;
            continue;
        }
        /* UTF-8 run up to the next escape or quote */
        const char *q = p;
        while (*q && *q != '"' && *q != '\\') q++;
        n += plat_utf8_to_utf16(p, (int)(q - p), out + n, cap - 1 - n);
        p = q;
    }
    out[n] = 0;
    return true;
}

static bool jis(const char *v, const char *s) {   /* v is the string s */
    size_t n = strlen(s);
    return v && *v == '"' && !strncmp(v + 1, s, n) && v[1 + n] == '"';
}

static bool jnum(const char *v, double *out) {
    if (!v || !((*v >= '0' && *v <= '9') || *v == '-')) return false;
    *out = strtod(v, NULL);
    return true;
}

/* ---- following one player ---- */

typedef struct Track {
    const char *name;          /* the player */
    WatchKey key;              /* the file playing */
    bool have_key;
    int64_t session;           /* 0: private or unknown file */
    double pos, dur;           /* seconds; -1 unknown */
    bool paused, ready, seeking;
    uint64_t saved_at;
    const wchar_t *from, *file;   /* the player reads from in place of file, or NULL */
} Track;

static void save(Track *t, WatchEvent ev) {
    if (!t->have_key || !t->session || !t->ready || t->pos < 0) return;
    watch_checkpoint(t->session, &t->key, (int64_t)(t->pos * 1000.0 + 0.5), t->dur > 0 ? (int64_t)(t->dur * 1000.0 + 0.5) : -1, ev);
    t->saved_at = plat_ticks_ms();
    if (P.wake) P.wake();
}

static void begin(Track *t, const wchar_t *path) {
    const char *name = t->name;
    memset(t, 0, sizeof *t);
    t->name = name;
    t->pos = t->dur = -1;
    t->have_key = watch_identify(path, &t->key);
    char e[8];
    ext_of(path, e, sizeof e);
    /* only a video gets a session: a song must not go in Continue watching */
    t->session = t->have_key && watch_is_video(e, (int)strlen(e)) ? watch_begin(&t->key, name) : 0;
}

static bool same_path(const Track *t, const wchar_t *p) {
    return t->have_key && plat_path_equal(t->key.path, -1, p, -1);
}

/* One message from mpv. False: stop following. */
static bool handle(Track *t, const char *msg, const wchar_t *dir) {
    const char *ev = jget(msg, "event");
    if (!ev) return true;   /* a reply to one of our commands */
    if (jis(ev, "property-change")) {
        const char *name = jget(msg, "name"), *data = jget(msg, "data");
        double d;
        if (jis(name, "path")) {
            wchar_t p[WATCH_PATH], full[WATCH_PATH];
            if (!jwstr(data, p, WATCH_PATH)) return true;
            /* mpv gives the path as it was opened; a relative one is against its working folder */
            if (!plat_has_root(p) && dir[0]) {
                wchar_t joined[WATCH_PATH];
                if (path_join(joined, WATCH_PATH, dir, p)) wcscpy(p, joined);
            }
            if (!path_normalize(full, WATCH_PATH, p)) return true;
            if (t->from && plat_path_equal(t->from, -1, full, -1)) wcscpy(full, t->file);   /* the copy of a seed */
            if (!same_path(t, full)) {
                save(t, WATCH_PROGRESS);
                begin(t, full);
            }
        } else if (jis(name, "time-pos")) {
            if (jnum(data, &d)) {
                t->pos = d;
                if (t->ready && !t->paused && plat_ticks_ms() - t->saved_at >= PLAYER_SAVE_MS) save(t, WATCH_PROGRESS);
            }
        } else if (jis(name, "duration")) {
            if (jnum(data, &d)) t->dur = d;
        } else if (jis(name, "pause")) {
            t->paused = data && !strncmp(data, "true", 4);
            if (t->paused) save(t, WATCH_PROGRESS);
        } else if (jis(name, "eof-reached")) {
            if (data && !strncmp(data, "true", 4)) {   /* keep-open: the end without an end-file */
                save(t, WATCH_ENDED);
                t->ready = false;
            }
        }
    } else if (jis(ev, "file-loaded")) {
        t->ready = false;      /* until mpv has gone to the start position */
    } else if (jis(ev, "seek")) {
        t->seeking = true;
    } else if (jis(ev, "playback-restart")) {
        if (!t->ready) t->ready = true;
        else if (t->seeking) save(t, WATCH_PROGRESS);
        t->seeking = false;
    } else if (jis(ev, "end-file")) {
        save(t, jis(jget(msg, "reason"), "eof") ? WATCH_ENDED : WATCH_PROGRESS);
        t->ready = false;
    } else if (jis(ev, "shutdown")) {
        save(t, WATCH_PROGRESS);
        return false;
    }
    return true;
}

static bool write_all(PlatFile *h, PlatEvent *io, const char *s) {
    return plat_player_pipe_write(h, io, s, (uint32_t)strlen(s));
}

static PlatFile *connect_pipe(const Player *pl) {
    uint64_t until = plat_ticks_ms() + CONNECT_MS;
    for (;;) {
        PlatFile *h = plat_file_open(pl->pipe, PLAT_OPEN_READ | PLAT_OPEN_WRITE | PLAT_OPEN_ASYNC);
        if (h) {
            if (!pl->process) return h;
            uint32_t server = 0;   /* the pipe must be the mpv we started, not something that took its name */
            if (plat_player_pipe_server(h, &server) && server == plat_proc_id(pl->process)) return h;
            plat_file_close(h);
            return NULL;
        }
        PlatErr err = plat_last_error();
        if (err == PLAT_ERR_PIPE_BUSY) plat_player_pipe_wait(pl->pipe, 200);
        else if (err != PLAT_ERR_FILE_NOT_FOUND) return NULL;
        if (plat_ticks_ms() > until) return NULL;
        if (pl->process && plat_wait(pl->process, 0)) return NULL;
        if (plat_wait(P.quit, 50)) return NULL;
    }
}

static unsigned follow(void *arg) {
    Player *pl = arg;
    wchar_t dir[WATCH_PATH] = L"";
    path_parent(pl->from[0] ? pl->from : pl->file, dir, WATCH_PATH);
    PlatFile *h = connect_pipe(pl);
    PlatEvent *io = plat_event_new(true, false);
    char *buf = malloc(LINE_MAX_BYTES + 1);
    Track *t = calloc(1, sizeof *t);
    if (!h || !io || !buf || !t) goto done;
    t->name = pl->name;
    t->from = pl->from[0] ? pl->from : NULL;
    t->file = pl->file;
    begin(t, pl->file);
    static const char *const observe =
        "{\"command\":[\"observe_property\",1,\"path\"]}\n"
        "{\"command\":[\"observe_property\",2,\"time-pos\"]}\n"
        "{\"command\":[\"observe_property\",3,\"duration\"]}\n"
        "{\"command\":[\"observe_property\",4,\"pause\"]}\n"
        "{\"command\":[\"observe_property\",5,\"eof-reached\"]}\n";
    if (!write_all(h, io, observe)) goto done;
    size_t len = 0;
    for (;;) {
        if (len >= LINE_MAX_BYTES) len = 0;   /* an absurd line: drop it */
        /* 0: mpv went away (quit or crashed), -1: player_quit; either way keep where it was */
        int got = plat_player_pipe_read(h, io, P.quit, buf + len, (uint32_t)(LINE_MAX_BYTES - len));
        if (got <= 0) {
            save(t, WATCH_PROGRESS);
            break;
        }
        len += (size_t)got;
        buf[len] = 0;
        bool go = true;
        char *start = buf, *nl;
        while (go && (nl = memchr(start, '\n', len - (size_t)(start - buf))) != NULL) {
            *nl = 0;
            go = handle(t, start, dir);
            start = nl + 1;
        }
        if (!go) break;
        len -= (size_t)(start - buf);
        memmove(buf, start, len);
    }
done:
    plat_file_close(h);
    plat_event_free(io);
    free(buf);
    free(t);
    return 0;
}

/* ---- starting ---- */

static bool start_following(Player *pl) {
    plat_lock(&P.lock);
    if (!P.quit) P.quit = plat_event_new(true, false);
    else plat_event_reset(P.quit);
    /* forget finished players */
    for (Player **q = &P.list; *q;) {
        Player *x = *q;
        if (x->thread && plat_wait(x->thread, 0)) {
            *q = x->next;
            plat_thread_free(x->thread);
            plat_proc_free(x->process);
            free(x);
        } else q = &x->next;
    }
    pl->thread = P.quit ? plat_thread_start(follow, pl) : NULL;
    if (pl->thread) {
        pl->next = P.list;
        P.list = pl;
    }
    plat_unlock(&P.lock);
    return pl->thread != NULL;
}

bool player_follow_pipe(const wchar_t *pipe, const wchar_t *file) {
    Player *pl = calloc(1, sizeof *pl);
    if (!pl) return false;
    pl->name = "mpv";
    wcsncpy(pl->pipe, pipe, countof(pl->pipe) - 1);
    wcsncpy(pl->file, file, WATCH_PATH - 1);
    if (start_following(pl)) return true;
    free(pl);
    return false;
}

/* Appends one argument, quoted for CommandLineToArgvW. */
static void arg_put(wchar_t *cmd, size_t cap, const wchar_t *a) {
    size_t n = wcslen(cmd);
    if (n + 2 >= cap) return;
    if (n) cmd[n++] = L' ';
    cmd[n++] = L'"';
    for (const wchar_t *p = a; *p && n + 4 < cap; p++) {
        size_t slashes = 0;
        while (*p == L'\\') { slashes++; p++; }
        size_t times = !*p ? slashes * 2 : *p == L'"' ? slashes * 2 + 1 : slashes;
        for (size_t i = 0; i < times && n + 4 < cap; i++) cmd[n++] = L'\\';
        if (!*p) break;
        cmd[n++] = *p;
    }
    cmd[n++] = L'"';
    cmd[n] = 0;
}

PlayerResult player_play(const wchar_t *path, int64_t start_ms, PlayerKind kind) { return player_play_from(path, path, start_ms, kind); }

#define LISTS 8
static bool details_next;   /* for the next start (player_play_list) */

PlayerResult player_play_from(const wchar_t *path, const wchar_t *from, int64_t start_ms, PlayerKind kind) {
    wchar_t exe[WATCH_PATH], vlc_dir[WATCH_PATH];
    if (kind == PLAYER_PREFERRED) {
        kind = player_preferred();
        bool vlc = kind == PLAYER_VLC;   /* the other one, if the chosen one isn't there */
        if (!(vlc ? player_find_vlc(exe, WATCH_PATH, vlc_dir, WATCH_PATH) : player_find_mpv(exe, WATCH_PATH)))
            kind = vlc ? PLAYER_MPV : PLAYER_VLC;
    }
    bool vlc = kind == PLAYER_VLC;
    if (!(vlc ? player_find_vlc(exe, WATCH_PATH, vlc_dir, WATCH_PATH) : player_find_mpv(exe, WATCH_PATH)))
        return PLAYER_MISSING;
    Player *pl = calloc(1, sizeof *pl);
    if (!pl) return PLAYER_FAILED;
    pl->name = vlc ? "vlc" : "mpv";
    uint8_t r[16];
    if (!plat_random(r, sizeof r)) { free(pl); return PLAYER_FAILED; }
    wchar_t leaf[64];
    int n = swprintf(leaf, countof(leaf), L"conqueror-%hs-", pl->name);
    for (int i = 0; i < 16; i++) n += swprintf(leaf + n, countof(leaf) - (size_t)n, L"%02x", r[i]);
    if (!plat_pipe_name(leaf, pl->pipe, countof(pl->pipe))) { free(pl); return PLAYER_FAILED; }
    wcsncpy(pl->file, path, WATCH_PATH - 1);
    if (from != path && !path_normalize(pl->from, WATCH_PATH, from)) pl->from[0] = 0;

    size_t cap = WATCH_PATH * 3 + 512;
    wchar_t *cmd = calloc(cap, sizeof *cmd), a[WATCH_PATH + 32];
    if (!cmd) { free(pl); return PLAYER_FAILED; }
    arg_put(cmd, cap, exe);
    if (vlc) {
        swprintf(a, countof(a), L"--vlc-dir=%ls", vlc_dir);
        arg_put(cmd, cap, a);
    }
    swprintf(a, countof(a), L"--input-ipc-server=%ls", pl->pipe);
    arg_put(cmd, cap, a);
    if (!vlc) {
        arg_put(cmd, cap, L"--force-window=immediate");
        arg_put(cmd, cap, L"--resume-playback=no");
        const wchar_t *name = wcsrchr(exe, PLAT_SEP);
        if (watch_private() && name && !_wcsicmp(name + 1, L"ConquerorPlayer" PLAT_EXE))
            arg_put(cmd, cap, L"--conqueror-private");   /* no queue and no history on the disk */
        if (details_next && name && !_wcsicmp(name + 1, L"ConquerorPlayer" PLAT_EXE)) arg_put(cmd, cap, L"--conqueror-details");
    }
    if (start_ms > 0) {
        swprintf(a, countof(a), L"--start=%lld.%03lld", (long long)(start_ms / 1000), (long long)(start_ms % 1000));
        arg_put(cmd, cap, a);
    }
    arg_put(cmd, cap, L"--");
    arg_put(cmd, cap, from);

    wchar_t dir[WATCH_PATH] = L"";
    path_parent(from, dir, WATCH_PATH);
    PlatProcSpec spec = { .exe = exe, .cmdline = cmd, .cwd = dir[0] ? dir : NULL, .flags = vlc ? 0 : PLAT_PROC_NO_WINDOW };
    PlatProc *proc = plat_proc_start(&spec);
    free(cmd);
    if (!proc) { free(pl); return PLAYER_FAILED; }
    pl->process = proc;
    /* our window is in front, so Windows lets us hand the foreground to the player */
    plat_proc_allow_foreground(plat_proc_id(proc));
    if (!start_following(pl)) {   /* it plays, just untracked */
        plat_proc_free(pl->process);
        free(pl);
    }
    return PLAYER_STARTED;
}

bool player_is_own(void) {
    wchar_t exe[WATCH_PATH], vlc[WATCH_PATH];
    if (!player_find_mpv(exe, WATCH_PATH)) return false;
    if (player_preferred() == PLAYER_VLC && player_find_vlc(vlc, WATCH_PATH, exe, WATCH_PATH)) return false;
    if (!player_find_mpv(exe, WATCH_PATH)) return false;
    const wchar_t *name = wcsrchr(exe, PLAT_SEP);
    return !_wcsicmp(name ? name + 1 : exe, L"ConquerorPlayer" PLAT_EXE);
}

PlayerResult player_play_list(const wchar_t *const *paths, int n, int index, bool details) {
    static unsigned turn;   /* a new name each time: the player before can still read its list */
    if (n <= 0) return PLAYER_FAILED;
    if (index < 0 || index >= n) index = 0;
    if (!player_is_own()) return player_play_from(paths[index], paths[index], 0, PLAYER_PREFERRED);   /* others don't know our list */
    wchar_t leaf[32];
    swprintf(leaf, countof(leaf), L"library-play-%u.m3u8", turn++ % LISTS);
    wchar_t dir[WATCH_PATH], file[WATCH_PATH + 32];
    size_t cap = (size_t)n * WATCH_PATH * 3 + 256, len = 0;
    db_state_dir(dir, WATCH_PATH);
    char *text = n > 1 && !watch_private() && dir[0] && path_join(file, WATCH_PATH + 32, dir, leaf) ? malloc(cap) : NULL;
    bool ok = text != NULL;
    if (ok) {
        len = (size_t)snprintf(text, cap, "#EXTM3U\n#CONQUEROR: index=%d pos=0 mode=1 repeat=0 shuffle=0\n", index);
        for (int i = 0; i < n; i++) {
            int k = plat_utf16_to_utf8(paths[i], -1, text + len, WATCH_PATH * 3);
            if (k <= 0) continue;
            len += strlen(text + len);
            text[len++] = '\n';
        }
        PlatFile *f = plat_file_open(file, PLAT_OPEN_WRITE | PLAT_CREATE_ALWAYS);
        ok = f && plat_file_write_all(f, text, len);
        if (f) plat_file_close(f);
    }
    free(text);
    details_next = details;
    PlayerResult r = player_play_from(paths[index], ok ? file : paths[index], 0, PLAYER_PREFERRED);
    details_next = false;
    return r;
}

int player_running(void) {
    plat_lock_shared(&P.lock);
    int n = 0;
    for (Player *x = P.list; x; x = x->next)
        if (x->thread && plat_wait_any((void *const *)&x->thread, 1, 0) == PLAT_WAIT_TIMEOUT) n++;
    plat_unlock_shared(&P.lock);
    return n;
}

void player_kill(void) {
    plat_lock_shared(&P.lock);
    for (Player *x = P.list; x; x = x->next)
        if (x->process) plat_proc_kill(x->process, 1);
    plat_unlock_shared(&P.lock);
}

void player_close(void) {
    plat_lock_shared(&P.lock);
    for (Player *x = P.list; x; x = x->next)
        if (x->process) plat_player_close_windows(plat_proc_id(x->process));
    plat_unlock_shared(&P.lock);
}

bool player_wait(int ms) {
    uint64_t until = plat_ticks_ms() + (uint64_t)ms;
    for (;;) {
        if (!player_running()) return true;
        if (plat_ticks_ms() > until) return false;
        plat_sleep(10);
    }
}

void player_quit(void) {
    plat_lock(&P.lock);
    if (P.quit) plat_event_set(P.quit);
    Player *list = P.list;
    P.list = NULL;
    plat_unlock(&P.lock);
    while (list) {
        Player *x = list;
        list = x->next;
        bool done = !x->thread || plat_wait(x->thread, 2000);
        if (!done) continue;   /* still inside a call: it keeps x (a leak at exit, not a crash) */
        plat_thread_free(x->thread);
        plat_proc_free(x->process);
        free(x);
    }
}

static bool kept_file(const wchar_t *name, wchar_t *out) {
    wchar_t dir[WATCH_PATH] = L"";
    db_state_dir(dir, WATCH_PATH);
    return dir[0] && path_join(out, WATCH_PATH, dir, name);
}

bool player_sound_connected(void) {
    wchar_t path[WATCH_PATH];
    return kept_file(L"acoustid.key", path) && plat_attrs(path) != PLAT_ATTR_INVALID;
}
void player_sound_disconnect(void) {
    wchar_t path[WATCH_PATH];
    if (kept_file(L"acoustid.key", path)) plat_delete_file(path);
}

int player_kept_count(void) {
    wchar_t path[WATCH_PATH];
    PlatFile *f = kept_file(L"player-plays.txt", path) ? plat_file_open(path, PLAT_OPEN_READ | PLAT_SHARE_ALL) : NULL;
    char buf[4096];
    uint32_t got = 0;
    int lines = 0;
    while (f && plat_file_read(f, buf, sizeof buf, &got) && got)
        for (uint32_t i = 0; i < got; i++) lines += buf[i] == '\n';
    if (f) plat_file_close(f);
    return lines;
}

/* The words of the songs that played: "<hash>.lrc", and a file of subtitles that a stop left ("words-<hash>.<pid>.<language>.vtt"), in the folder "lyrics" of the state folder. */
static void clear_lyrics(void) {
    wchar_t dir[WATCH_PATH], path[WATCH_PATH];
    PlatDir *d = kept_file(L"lyrics", dir) ? plat_dir_open(dir, 0) : NULL;
    PlatDirEntry e;
    while (d && plat_dir_next(d, &e)) {
        size_t n = wcslen(e.name);
        if (!(e.attrs & PLAT_ATTR_DIRECTORY) && n > 4 && (!wcscmp(e.name + n - 4, L".lrc") || !wcscmp(e.name + n - 4, L".vtt")) && path_join(path, WATCH_PATH, dir, e.name)) plat_delete_file(path);
    }
    if (d) plat_dir_close(d);
}

void player_kept_clear(void) {
    static const wchar_t *const names[] = { L"player-plays.txt", L"player-log.txt", L"player-queue.m3u8", L"player-queue-last.m3u8" };
    wchar_t path[WATCH_PATH], leaf[32];
    PlatFile *f = kept_file(L"player-cleared", path) ? plat_file_open(path, PLAT_OPEN_WRITE | PLAT_CREATE_ALWAYS) : NULL;   /* a player that runs now sees the time */
    if (f) { plat_file_write_all(f, "1", 1); plat_file_close(f); }
    for (unsigned i = 0; i < LISTS; i++) {
        swprintf(leaf, countof(leaf), L"library-play-%u.m3u8", i);
        if (kept_file(leaf, path)) plat_delete_file(path);
    }
    clear_lyrics();
    for (int i = 0; i < (int)(sizeof names / sizeof *names); i++)
        if (kept_file(names[i], path)) plat_delete_file(path);
}
