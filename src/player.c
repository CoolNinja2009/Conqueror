/* player.c: mpv or the VLC helper, followed over mpv's JSON IPC (player.h). One thread per player: it connects to the pipe, asks mpv to
 * observe the properties it needs, then reads newline-separated JSON messages with overlapped I/O, waiting on the
 * quit event too so player_quit never hangs on a quiet player. */
#include <windows.h>
#include <bcrypt.h>
#include <shlwapi.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "db.h"
#include "player.h"
#include "util.h"
#include "watch.h"

#define CONNECT_MS 10000       /* mpv has this long to open its pipe */
#define LINE_MAX_BYTES (1 << 20)

typedef struct Player {
    HANDLE process;            /* NULL in tests */
    const char *name;          /* "mpv" or "vlc", for watch history */
    wchar_t pipe[96];
    wchar_t file[WATCH_PATH];
    HANDLE thread;
    struct Player *next;
} Player;

static struct {
    SRWLOCK lock;
    Player *list;
    HANDLE quit;               /* manual reset; set by player_quit */
    void (*wake)(void);
} P = { .lock = SRWLOCK_INIT };

/* player_available's reminder: a changed choice is looked up again at once. */
static uint64_t avail_at[2];
static bool avail_have[2];

void player_set_wake(void (*wake)(void)) { P.wake = wake; }

/* ---- finding mpv ---- */

static bool is_file(const wchar_t *p) {
    DWORD a = GetFileAttributesW(p);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

bool player_find_mpv(wchar_t *out, int cap) {
    char set[WATCH_PATH * 3];
    if (db_get_text("player.mpv", set, sizeof set) && set[0]) {
        w_from_u8(out, cap, set, -1);
        if (is_file(out)) return true;
    }
    DWORD n = GetEnvironmentVariableW(L"CONQUEROR_MPV", out, (DWORD)cap);
    if (n > 0 && n < (DWORD)cap && is_file(out)) return true;
    wchar_t exe[MAX_PATH * 2], dir[MAX_PATH * 2];
    DWORD len = GetModuleFileNameW(NULL, exe, countof(exe));
    if (len > 0 && len < countof(exe) && path_parent(exe, dir, countof(dir))) {
        /* our own player (libmpv in a Conqueror window), when it was installed with its libmpv */
        wchar_t dll[MAX_PATH * 2];
        if (path_join(out, cap, dir, L"ConquerorPlayer.exe") && is_file(out) &&
            ((path_join(dll, countof(dll), dir, L"libmpv-2.dll") && is_file(dll)) ||
             (path_join(dll, countof(dll), dir, L"mpv\\libmpv-2.dll") && is_file(dll))))
            return true;
        static const wchar_t *const beside[] = { L"mpv.exe", L"mpv\\mpv.exe" };
        for (int i = 0; i < countof(beside); i++)
            if (path_join(out, cap, dir, beside[i]) && is_file(out)) return true;
    }
    n = SearchPathW(NULL, L"mpv.exe", NULL, (DWORD)cap, out, NULL);
    if (n > 0 && n < (DWORD)cap && is_file(out)) return true;
    /* winget installs mpv as a portable app with a link in its Links folder, which joins PATH only for programs
     * started after it */
    static const wchar_t *const links[] = { L"%LOCALAPPDATA%\\Microsoft\\WinGet\\Links\\mpv.exe",
                                            L"%ProgramFiles%\\WinGet\\Links\\mpv.exe" };
    for (int i = 0; i < countof(links); i++) {
        DWORD m = ExpandEnvironmentStringsW(links[i], out, (DWORD)cap);
        if (m > 0 && m <= (DWORD)cap && is_file(out)) return true;
    }
    /* mpv's installer registers it under App Paths (what Run and ShellExecute use) without touching PATH */
    static const HKEY roots[] = { HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE };
    for (int i = 0; i < countof(roots); i++) {
        wchar_t v[WATCH_PATH];
        DWORD size = sizeof v;
        if (RegGetValueW(roots[i], L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\App Paths\\mpv.exe", NULL,
                         RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ, NULL, v, &size) != ERROR_SUCCESS)
            continue;
        wchar_t *p = v;
        size_t vlen = wcslen(p);
        if (vlen >= 2 && p[0] == L'"' && p[vlen - 1] == L'"') { p[vlen - 1] = 0; p++; }
        if (ExpandEnvironmentStringsW(p, out, (DWORD)cap) - 1 < (DWORD)cap && is_file(out)) return true;
    }
    return false;
}

bool player_set_mpv(const wchar_t *path) {
    if (!path || !path[0] || wcslen(path) >= WATCH_PATH || !is_file(path)) return false;
    DWORD type;
    if (!GetBinaryTypeW(path, &type) || (type != SCS_32BIT_BINARY && type != SCS_64BIT_BINARY)) return false;
    char u8[WATCH_PATH * 3];
    u8_from_w(u8, sizeof u8, path, -1);
    db_set_text("player.mpv", u8);
    avail_at[0] = 0;
    return true;
}

static bool app_dir(wchar_t *dir, int cap) {
    wchar_t exe[MAX_PATH * 2];
    DWORD len = GetModuleFileNameW(NULL, exe, countof(exe));
    return len > 0 && len < countof(exe) && path_parent(exe, dir, cap);
}

static bool has_libvlc(const wchar_t *dir) {
    wchar_t dll[WATCH_PATH];
    return dir[0] && path_join(dll, WATCH_PATH, dir, L"libvlc.dll") && is_file(dll);
}

bool player_find_vlc(wchar_t *helper, int hcap, wchar_t *vlc_dir, int dcap) {
    wchar_t dir[WATCH_PATH];
    if (!app_dir(dir, WATCH_PATH)) return false;
    DWORD n = GetEnvironmentVariableW(L"CONQUEROR_VLC_HELPER", helper, (DWORD)hcap);
    if (!(n > 0 && n < (DWORD)hcap && is_file(helper)) &&
        !(path_join(helper, hcap, dir, L"ConquerorVLC.exe") && is_file(helper)))
        return false;
    /* LibVLC: the copy shipped in our vlc folder, CONQUEROR_VLC_DIR, then an installed VLC */
    if (path_join(vlc_dir, dcap, dir, L"vlc") && has_libvlc(vlc_dir)) return true;
    n = GetEnvironmentVariableW(L"CONQUEROR_VLC_DIR", vlc_dir, (DWORD)dcap);
    if (n > 0 && n < (DWORD)dcap && has_libvlc(vlc_dir)) return true;
    static const HKEY roots[] = { HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER };
    for (int i = 0; i < countof(roots); i++) {
        DWORD size = (DWORD)dcap * sizeof(wchar_t);
        if (RegGetValueW(roots[i], L"SOFTWARE\\VideoLAN\\VLC", L"InstallDir", RRF_RT_REG_SZ, NULL, vlc_dir, &size) == ERROR_SUCCESS &&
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
    if (!ext || wcschr(ext, L'\\')) return PLAYER_PREFERRED;
    wchar_t exe[MAX_PATH];
    DWORD n = MAX_PATH;
    if (FAILED(AssocQueryStringW(ASSOCF_INIT_IGNOREUNKNOWN, ASSOCSTR_EXECUTABLE, ext, L"open", exe, &n))) return PLAYER_PREFERRED;
    const wchar_t *leaf = wcsrchr(exe, L'\\');
    leaf = leaf ? leaf + 1 : exe;
    if (!_wcsicmp(leaf, L"vlc.exe") || !_wcsicmp(leaf, L"ConquerorVLC.exe")) return PLAYER_VLC;
    if (!_wcsicmp(leaf, L"mpv.exe") || !_wcsicmp(leaf, L"mpv.com") || !_wcsicmp(leaf, L"ConquerorPlayer.exe")) return PLAYER_MPV;
    return PLAYER_PREFERRED;
}

void player_set_preferred(PlayerKind k) { db_set_text("player", k == PLAYER_VLC ? "vlc" : "mpv"); }

bool player_available(PlayerKind k) {
    /* asked while menus draw: look again at most every 2 s */
    int i = k == PLAYER_VLC;
    uint64_t now = GetTickCount64();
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
        n += MultiByteToWideChar(CP_UTF8, 0, p, (int)(q - p), out + n, cap - 1 - n);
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
} Track;

static void save(Track *t, WatchEvent ev) {
    if (!t->have_key || !t->session || !t->ready || t->pos < 0) return;
    watch_checkpoint(t->session, &t->key, (int64_t)(t->pos * 1000.0 + 0.5), t->dur > 0 ? (int64_t)(t->dur * 1000.0 + 0.5) : -1, ev);
    t->saved_at = GetTickCount64();
    if (P.wake) P.wake();
}

static void begin(Track *t, const wchar_t *path) {
    const char *name = t->name;
    memset(t, 0, sizeof *t);
    t->name = name;
    t->pos = t->dur = -1;
    t->have_key = watch_identify(path, &t->key);
    t->session = t->have_key ? watch_begin(&t->key, name) : 0;
}

static bool same_path(const Track *t, const wchar_t *p) {
    return t->have_key && CompareStringOrdinal(t->key.path, -1, p, -1, TRUE) == CSTR_EQUAL;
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
            if (!(p[0] && p[1] == L':') && !(p[0] == L'\\' && p[1] == L'\\') && dir[0]) {
                wchar_t joined[WATCH_PATH];
                if (path_join(joined, WATCH_PATH, dir, p)) wcscpy(p, joined);
            }
            if (!path_normalize(full, WATCH_PATH, p)) return true;
            if (!same_path(t, full)) {
                save(t, WATCH_PROGRESS);
                begin(t, full);
            }
        } else if (jis(name, "time-pos")) {
            if (jnum(data, &d)) {
                t->pos = d;
                if (t->ready && !t->paused && GetTickCount64() - t->saved_at >= PLAYER_SAVE_MS) save(t, WATCH_PROGRESS);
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

static bool write_all(HANDLE h, HANDLE io, const char *s) {
    OVERLAPPED ov = { 0 };
    ov.hEvent = io;
    DWORD n = 0, len = (DWORD)strlen(s);
    if (!WriteFile(h, s, len, NULL, &ov) && GetLastError() != ERROR_IO_PENDING) return false;
    return GetOverlappedResult(h, &ov, &n, TRUE) && n == len;
}

static HANDLE connect_pipe(const Player *pl) {
    uint64_t until = GetTickCount64() + CONNECT_MS;
    for (;;) {
        HANDLE h = CreateFileW(pl->pipe, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
        if (h != INVALID_HANDLE_VALUE) {
            if (!pl->process) return h;
            ULONG server = 0;   /* the pipe must be the mpv we started, not something that took its name */
            if (GetNamedPipeServerProcessId(h, &server) && server == GetProcessId(pl->process)) return h;
            CloseHandle(h);
            return INVALID_HANDLE_VALUE;
        }
        DWORD err = GetLastError();
        if (err == ERROR_PIPE_BUSY) WaitNamedPipeW(pl->pipe, 200);
        else if (err != ERROR_FILE_NOT_FOUND) return INVALID_HANDLE_VALUE;
        if (GetTickCount64() > until) return INVALID_HANDLE_VALUE;
        if (pl->process && WaitForSingleObject(pl->process, 0) == WAIT_OBJECT_0) return INVALID_HANDLE_VALUE;
        if (WaitForSingleObject(P.quit, 50) == WAIT_OBJECT_0) return INVALID_HANDLE_VALUE;
    }
}

static DWORD WINAPI follow(void *arg) {
    Player *pl = arg;
    wchar_t dir[WATCH_PATH] = L"";
    path_parent(pl->file, dir, WATCH_PATH);
    HANDLE h = connect_pipe(pl), io = CreateEventW(NULL, TRUE, FALSE, NULL);
    char *buf = malloc(LINE_MAX_BYTES + 1);
    Track *t = calloc(1, sizeof *t);
    if (h == INVALID_HANDLE_VALUE || !io || !buf || !t) goto done;
    t->name = pl->name;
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
        OVERLAPPED ov = { 0 };
        ov.hEvent = io;
        ResetEvent(io);
        DWORD got = 0;
        if (len >= LINE_MAX_BYTES) len = 0;   /* an absurd line: drop it */
        if (!ReadFile(h, buf + len, (DWORD)(LINE_MAX_BYTES - len), NULL, &ov) && GetLastError() != ERROR_IO_PENDING) {
            save(t, WATCH_PROGRESS);   /* mpv went away (quit or crashed): keep where it was */
            break;
        }
        HANDLE waits[2] = { io, P.quit };
        DWORD w = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
        if (w != WAIT_OBJECT_0) {
            CancelIoEx(h, &ov);
            GetOverlappedResult(h, &ov, &got, TRUE);
            save(t, WATCH_PROGRESS);
            break;
        }
        if (!GetOverlappedResult(h, &ov, &got, FALSE) || !got) {
            save(t, WATCH_PROGRESS);
            break;
        }
        len += got;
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
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    if (io) CloseHandle(io);
    free(buf);
    free(t);
    return 0;
}

/* ---- starting ---- */

static bool start_following(Player *pl) {
    AcquireSRWLockExclusive(&P.lock);
    if (!P.quit) P.quit = CreateEventW(NULL, TRUE, FALSE, NULL);
    else ResetEvent(P.quit);
    /* forget finished players */
    for (Player **q = &P.list; *q;) {
        Player *x = *q;
        if (x->thread && WaitForSingleObject(x->thread, 0) == WAIT_OBJECT_0) {
            *q = x->next;
            CloseHandle(x->thread);
            if (x->process) CloseHandle(x->process);
            free(x);
        } else q = &x->next;
    }
    pl->thread = P.quit ? CreateThread(NULL, 0, follow, pl, 0, NULL) : NULL;
    if (pl->thread) {
        pl->next = P.list;
        P.list = pl;
    }
    ReleaseSRWLockExclusive(&P.lock);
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

PlayerResult player_play(const wchar_t *path, int64_t start_ms, PlayerKind kind) {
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
    if (BCryptGenRandom(NULL, r, sizeof r, BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) { free(pl); return PLAYER_FAILED; }
    int n = swprintf(pl->pipe, countof(pl->pipe), L"\\\\.\\pipe\\conqueror-%hs-", pl->name);
    for (int i = 0; i < 16; i++) n += swprintf(pl->pipe + n, countof(pl->pipe) - (size_t)n, L"%02x", r[i]);
    wcsncpy(pl->file, path, WATCH_PATH - 1);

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
    }
    if (start_ms > 0) {
        swprintf(a, countof(a), L"--start=%lld.%03lld", (long long)(start_ms / 1000), (long long)(start_ms % 1000));
        arg_put(cmd, cap, a);
    }
    arg_put(cmd, cap, L"--");
    arg_put(cmd, cap, path);

    STARTUPINFOW si = { sizeof si };
    PROCESS_INFORMATION pi = { 0 };
    wchar_t dir[WATCH_PATH] = L"";
    path_parent(path, dir, WATCH_PATH);
    BOOL ok = CreateProcessW(exe, cmd, NULL, NULL, FALSE, vlc ? 0 : CREATE_NO_WINDOW, NULL, dir[0] ? dir : NULL, &si, &pi);
    free(cmd);
    if (!ok) { free(pl); return PLAYER_FAILED; }
    CloseHandle(pi.hThread);
    pl->process = pi.hProcess;
    /* our window is in front, so Windows lets us hand the foreground to the player */
    AllowSetForegroundWindow(pi.dwProcessId);
    if (!start_following(pl)) {   /* it plays, just untracked */
        CloseHandle(pl->process);
        free(pl);
    }
    return PLAYER_STARTED;
}

int player_running(void) {
    AcquireSRWLockShared(&P.lock);
    int n = 0;
    for (Player *x = P.list; x; x = x->next)
        if (x->thread && WaitForSingleObject(x->thread, 0) == WAIT_TIMEOUT) n++;
    ReleaseSRWLockShared(&P.lock);
    return n;
}

void player_kill(void) {
    AcquireSRWLockShared(&P.lock);
    for (Player *x = P.list; x; x = x->next)
        if (x->process) TerminateProcess(x->process, 1);
    ReleaseSRWLockShared(&P.lock);
}

static BOOL CALLBACK close_window(HWND w, LPARAM pid) {
    DWORD owner = 0;
    GetWindowThreadProcessId(w, &owner);
    if (owner == (DWORD)pid && IsWindowVisible(w) && !GetWindow(w, GW_OWNER)) PostMessageW(w, WM_CLOSE, 0, 0);
    return TRUE;
}

void player_close(void) {
    AcquireSRWLockShared(&P.lock);
    for (Player *x = P.list; x; x = x->next)
        if (x->process) EnumWindows(close_window, (LPARAM)GetProcessId(x->process));
    ReleaseSRWLockShared(&P.lock);
}

bool player_wait(int ms) {
    uint64_t until = GetTickCount64() + (uint64_t)ms;
    for (;;) {
        if (!player_running()) return true;
        if (GetTickCount64() > until) return false;
        Sleep(10);
    }
}

void player_quit(void) {
    AcquireSRWLockExclusive(&P.lock);
    if (P.quit) SetEvent(P.quit);
    Player *list = P.list;
    P.list = NULL;
    ReleaseSRWLockExclusive(&P.lock);
    while (list) {
        Player *x = list;
        list = x->next;
        bool done = !x->thread || WaitForSingleObject(x->thread, 2000) == WAIT_OBJECT_0;
        if (!done) continue;   /* still inside a call: it keeps x (a leak at exit, not a crash) */
        if (x->thread) CloseHandle(x->thread);
        if (x->process) CloseHandle(x->process);
        free(x);
    }
}
