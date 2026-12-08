/* vlc_helper.c: BareSplorerVLC.exe, the VLC playback helper (PRODUCT_SPEC "Video thumbnails and playback").
 *
 * A small player window around LibVLC 3.0. BareSplorer starts it the way it starts mpv:
 *
 *     BareSplorerVLC.exe --vlc-dir=DIR --input-ipc-server=\\.\pipe\NAME [--start=SECONDS] -- FILE
 *
 * DIR holds libvlc.dll, libvlccore.dll and plugins\ (the copy shipped next to BareSplorer, or an installed VLC).
 * The helper creates the named pipe itself (one instance, first instance only, so nothing can have taken the name
 * first) and writes the same newline-separated JSON events mpv's IPC does, so player.c follows both the same way:
 * property-change for path, time-pos, duration and pause; file-loaded, seek, playback-restart, end-file with a
 * reason (eof, error, quit) and shutdown. Whatever the client writes is read and ignored. Events wait in a queue
 * until the client connects.
 *
 * LibVLC is loaded at run time (no import library, no SDK at build time). The types, event numbers and
 * prototypes below are LibVLC 3.0's ABI, copied from include/vlc/ at the 3.0.24 tag; the helper refuses another
 * major version. LibVLC calls its event callbacks on its own threads, which only post a message to the window.
 *
 * Keys: Space or K play/pause, Left/Right 5 s (Ctrl: 30 s), J/L 10 s, Home the start, Up/Down or the wheel
 * volume, M mute, A next audio track, S or V next subtitle track, F, Enter or a double-click fullscreen, Esc
 * leaves fullscreen, Q closes. Right-click: the same, with the audio and subtitle track lists. */
#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>

#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define countof(a) (sizeof(a) / sizeof((a)[0]))

/* ---- LibVLC 3.0 ABI (include/vlc/libvlc*.h, tag 3.0.24) ---- */

typedef struct libvlc_instance_t libvlc_instance_t;
typedef struct libvlc_media_t libvlc_media_t;
typedef struct libvlc_media_player_t libvlc_media_player_t;
typedef struct libvlc_event_manager_t libvlc_event_manager_t;
typedef int64_t libvlc_time_t;

typedef struct libvlc_track_description_t {
    int i_id;
    char *psz_name;
    struct libvlc_track_description_t *p_next;
} libvlc_track_description_t;

typedef struct libvlc_event_t {
    int type;
    void *p_obj;
    union {
        struct { libvlc_time_t new_time; } media_player_time_changed;
        struct { libvlc_time_t new_length; } media_player_length_changed;
        char pad[32];
    } u;
} libvlc_event_t;

typedef void (*libvlc_callback_t)(const libvlc_event_t *ev, void *data);

enum {   /* enum libvlc_event_e */
    EV_PLAYING = 0x104,
    EV_PAUSED = 0x105,
    EV_STOPPED = 0x106,
    EV_END_REACHED = 0x109,
    EV_ERROR = 0x10A,
    EV_TIME_CHANGED = 0x10B,
    EV_LENGTH_CHANGED = 0x111,
    EV_ES_ADDED = 0x114,
    EV_ES_DELETED = 0x115,
};

#define VLC_FUNCS(X) \
    X(const char *, libvlc_get_version, (void)) \
    X(const char *, libvlc_errmsg, (void)) \
    X(libvlc_instance_t *, libvlc_new, (int, const char *const *)) \
    X(void, libvlc_release, (libvlc_instance_t *)) \
    X(libvlc_media_t *, libvlc_media_new_path, (libvlc_instance_t *, const char *)) \
    X(void, libvlc_media_add_option, (libvlc_media_t *, const char *)) \
    X(void, libvlc_media_release, (libvlc_media_t *)) \
    X(libvlc_media_player_t *, libvlc_media_player_new, (libvlc_instance_t *)) \
    X(void, libvlc_media_player_set_media, (libvlc_media_player_t *, libvlc_media_t *)) \
    X(void, libvlc_media_player_release, (libvlc_media_player_t *)) \
    X(libvlc_event_manager_t *, libvlc_media_player_event_manager, (libvlc_media_player_t *)) \
    X(int, libvlc_event_attach, (libvlc_event_manager_t *, int, libvlc_callback_t, void *)) \
    X(void, libvlc_media_player_set_hwnd, (libvlc_media_player_t *, void *)) \
    X(int, libvlc_media_player_play, (libvlc_media_player_t *)) \
    X(void, libvlc_media_player_set_pause, (libvlc_media_player_t *, int)) \
    X(void, libvlc_media_player_stop, (libvlc_media_player_t *)) \
    X(libvlc_time_t, libvlc_media_player_get_time, (libvlc_media_player_t *)) \
    X(void, libvlc_media_player_set_time, (libvlc_media_player_t *, libvlc_time_t)) \
    X(libvlc_time_t, libvlc_media_player_get_length, (libvlc_media_player_t *)) \
    X(void, libvlc_video_set_mouse_input, (libvlc_media_player_t *, unsigned)) \
    X(void, libvlc_video_set_key_input, (libvlc_media_player_t *, unsigned)) \
    X(libvlc_track_description_t *, libvlc_audio_get_track_description, (libvlc_media_player_t *)) \
    X(int, libvlc_audio_get_track, (libvlc_media_player_t *)) \
    X(int, libvlc_audio_set_track, (libvlc_media_player_t *, int)) \
    X(libvlc_track_description_t *, libvlc_video_get_spu_description, (libvlc_media_player_t *)) \
    X(int, libvlc_video_get_spu, (libvlc_media_player_t *)) \
    X(int, libvlc_video_set_spu, (libvlc_media_player_t *, int)) \
    X(void, libvlc_track_description_list_release, (libvlc_track_description_t *)) \
    X(int, libvlc_audio_get_volume, (libvlc_media_player_t *)) \
    X(int, libvlc_audio_set_volume, (libvlc_media_player_t *, int)) \
    X(int, libvlc_audio_get_mute, (libvlc_media_player_t *)) \
    X(void, libvlc_audio_set_mute, (libvlc_media_player_t *, int))

#define DECLARE(r, n, a) r (*n) a;
static struct { VLC_FUNCS(DECLARE) } V;

static bool load_vlc(const wchar_t *dir) {
    wchar_t dll[MAX_PATH + 32];
    if (swprintf(dll, countof(dll), L"%ls\\libvlc.dll", dir) < 0) return false;
    /* libvlccore.dll is found next to libvlc.dll; LibVLC finds plugins\ next to libvlccore.dll */
    HMODULE lib = LoadLibraryExW(dll, NULL, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (!lib) return false;
#define LOAD(r, n, a) if (!(V.n = (r (*) a)(void (*)(void))GetProcAddress(lib, #n))) return false;
    VLC_FUNCS(LOAD)
#undef LOAD
    const char *v = V.libvlc_get_version();
    return v && v[0] == '3' && v[1] == '.';   /* the ABI above is 3.0's */
}

/* ---- the pipe: events out, queued until BareSplorer connects ---- */

static struct {
    SRWLOCK lock;
    char *buf;
    size_t len, cap;
    HANDLE pipe, wake, thread;
    volatile LONG closing;
} Q = { .lock = SRWLOCK_INIT };

static void emit(const char *fmt, ...) {
    if (!Q.pipe) return;
    char line[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof line - 1, fmt, ap);
    va_end(ap);
    if (n < 0 || n >= (int)sizeof line - 1) return;
    line[n++] = '\n';
    AcquireSRWLockExclusive(&Q.lock);
    if (Q.len + (size_t)n > Q.cap) {
        size_t cap = Q.cap ? Q.cap * 2 : 4096;
        while (cap < Q.len + (size_t)n) cap *= 2;
        char *b = realloc(Q.buf, cap);
        if (b) { Q.buf = b; Q.cap = cap; }
    }
    if (Q.len + (size_t)n <= Q.cap) {
        memcpy(Q.buf + Q.len, line, (size_t)n);
        Q.len += (size_t)n;
    }
    ReleaseSRWLockExclusive(&Q.lock);
    SetEvent(Q.wake);
}

/* Emits a JSON string property; s is UTF-8. */
static void emit_string(const char *name, const char *s) {
    char esc[900];
    size_t n = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p && n + 8 < sizeof esc; p++) {
        if (*p == '"' || *p == '\\') { esc[n++] = '\\'; esc[n++] = (char)*p; }
        else if (*p < 0x20) n += (size_t)snprintf(esc + n, sizeof esc - n, "\\u%04x", *p);
        else esc[n++] = (char)*p;
    }
    esc[n] = 0;
    emit("{\"event\":\"property-change\",\"name\":\"%s\",\"data\":\"%s\"}", name, esc);
}

static bool wait_io(HANDLE pipe, OVERLAPPED *ov, DWORD ms) {
    DWORD got;
    if (WaitForSingleObject(ov->hEvent, ms) != WAIT_OBJECT_0) {
        CancelIoEx(pipe, ov);
        GetOverlappedResult(pipe, ov, &got, TRUE);
        return false;
    }
    return GetOverlappedResult(pipe, ov, &got, FALSE) != 0;
}

static DWORD WINAPI pipe_thread(void *arg) {
    (void)arg;
    HANDLE io = CreateEventW(NULL, TRUE, FALSE, NULL), rd = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!io || !rd) return 0;
    OVERLAPPED ov = { .hEvent = io };
    if (!ConnectNamedPipe(Q.pipe, &ov)) {
        DWORD err = GetLastError();
        if (err == ERROR_IO_PENDING) {
            HANDLE w[2] = { io, Q.wake };
            for (;;) {
                DWORD r = WaitForMultipleObjects(2, w, FALSE, INFINITE);
                if (r == WAIT_OBJECT_0) break;
                if (Q.closing) { CancelIoEx(Q.pipe, &ov); return 0; }   /* nobody came */
            }
            DWORD got;
            if (!GetOverlappedResult(Q.pipe, &ov, &got, FALSE)) return 0;
        } else if (err != ERROR_PIPE_CONNECTED) return 0;
    }
    /* drain whatever the client writes (mpv commands we don't need) so its writes never block */
    char sink[512];
    OVERLAPPED rov = { .hEvent = rd };
    bool reading = false;
    for (;;) {
        if (!reading) {
            ResetEvent(rd);
            if (!ReadFile(Q.pipe, sink, sizeof sink, NULL, &rov) && GetLastError() != ERROR_IO_PENDING) break;
            reading = true;
        }
        AcquireSRWLockExclusive(&Q.lock);
        char *out = Q.buf;
        size_t len = Q.len;
        Q.buf = NULL;
        Q.len = Q.cap = 0;
        ReleaseSRWLockExclusive(&Q.lock);
        if (len) {
            ResetEvent(io);
            OVERLAPPED wov = { .hEvent = io };
            bool ok = WriteFile(Q.pipe, out, (DWORD)len, NULL, &wov) || GetLastError() == ERROR_IO_PENDING;
            ok = ok && wait_io(Q.pipe, &wov, 5000);
            free(out);
            if (!ok) break;
            continue;
        }
        free(out);
        if (Q.closing) break;
        HANDLE w[2] = { Q.wake, rd };
        DWORD r = WaitForMultipleObjects(2, w, FALSE, INFINITE);
        if (r == WAIT_OBJECT_0 + 1) {
            DWORD got;
            if (!GetOverlappedResult(Q.pipe, &rov, &got, FALSE)) break;   /* the client went away */
            reading = false;
        }
    }
    if (reading) CancelIoEx(Q.pipe, &rov);
    FlushFileBuffers(Q.pipe);   /* let the client read the last events before the pipe closes */
    return 0;
}

static bool pipe_open(const wchar_t *name) {
    Q.wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!Q.wake) return false;
    HANDLE h = CreateNamedPipeW(name, PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1,
                                64 * 1024, 4096, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    Q.pipe = h;
    Q.thread = CreateThread(NULL, 0, pipe_thread, NULL, 0, NULL);
    return Q.thread != NULL;
}

static void pipe_close(void) {
    if (!Q.pipe) return;
    InterlockedExchange(&Q.closing, 1);
    SetEvent(Q.wake);
    if (Q.thread) {
        if (WaitForSingleObject(Q.thread, 3000) != WAIT_OBJECT_0) CancelSynchronousIo(Q.thread);
        WaitForSingleObject(Q.thread, 1000);
    }
    CloseHandle(Q.pipe);
}

/* ---- the player ---- */

#define WM_VLC (WM_APP + 1)
#define TIMER_HIDE 1
#define TIMER_STATUS 2
#define HIDE_MS 2500
#define ID_PAUSE 100
#define ID_FULLSCREEN 101
#define ID_CLOSE 102
#define ID_AUDIO 1000
#define ID_SUBS 2000
#define MAX_TRACKS 64

static struct {
    HWND win, video, overlay;
    libvlc_instance_t *vlc;
    libvlc_media_player_t *mp;
    char path[MAX_PATH * 4];
    wchar_t name[MAX_PATH];
    int64_t start_ms, time_ms, length_ms;
    uint64_t playing_at, sent_at;
    bool ready, seeking, paused, ended, failed, closing;
    bool fullscreen, overlay_on;
    WINDOWPLACEMENT placement;
    bool dragging;
    int64_t drag_ms;
    wchar_t status[160];
    int track_ids[2][MAX_TRACKS], track_n[2];
} S;

static int dpi_px(int px) { return MulDiv(px, (int)GetDpiForWindow(S.win), 96); }
static int panel_h(void) { return dpi_px(44); }

static void on_vlc(const libvlc_event_t *ev, void *data) {
    (void)data;
    LPARAM v = 0;
    if (ev->type == EV_TIME_CHANGED) v = (LPARAM)ev->u.media_player_time_changed.new_time;
    else if (ev->type == EV_LENGTH_CHANGED) v = (LPARAM)ev->u.media_player_length_changed.new_length;
    PostMessageW(S.win, WM_VLC, (WPARAM)ev->type, v);
}

static void fmt_time(wchar_t *out, size_t cap, int64_t ms) {
    if (ms < 0) ms = 0;
    long long s = ms / 1000, h = s / 3600, m = s / 60 % 60;
    if (h) swprintf(out, cap, L"%lld:%02lld:%02lld", h, m, s % 60);
    else swprintf(out, cap, L"%lld:%02lld", m, s % 60);
}

static void set_status(const wchar_t *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vswprintf(S.status, countof(S.status), fmt, ap);
    va_end(ap);
    SetTimer(S.win, TIMER_STATUS, 2500, NULL);
    InvalidateRect(S.win, NULL, FALSE);
    if (S.overlay) InvalidateRect(S.overlay, NULL, FALSE);
}

/* Starts (or restarts) the file at start_ms, as a new load for BareSplorer. */
static bool open_at(int64_t start_ms) {
    libvlc_media_t *m = V.libvlc_media_new_path(S.vlc, S.path);
    if (!m) return false;
    if (start_ms > 0) {
        char opt[64];
        snprintf(opt, sizeof opt, ":start-time=%lld.%03lld", (long long)(start_ms / 1000), (long long)(start_ms % 1000));
        V.libvlc_media_add_option(m, opt);
    }
    V.libvlc_media_player_set_media(S.mp, m);
    V.libvlc_media_release(m);
    S.start_ms = start_ms;
    S.time_ms = start_ms;
    S.ready = S.seeking = S.ended = S.failed = false;
    S.playing_at = 0;
    emit("{\"event\":\"file-loaded\"}");
    return V.libvlc_media_player_play(S.mp) == 0;
}

static void seek_to(int64_t ms) {
    if (S.length_ms > 0 && ms > S.length_ms - 500) ms = S.length_ms - 500;
    if (ms < 0) ms = 0;
    if (S.ended || S.failed) { open_at(ms); return; }
    if (!S.ready) return;
    V.libvlc_media_player_set_time(S.mp, ms);
    S.time_ms = ms;
    S.seeking = true;
    emit("{\"event\":\"seek\"}");
    InvalidateRect(S.win, NULL, FALSE);
    if (S.overlay) InvalidateRect(S.overlay, NULL, FALSE);
}

static void toggle_pause(void) {
    if (S.ended || S.failed) { open_at(0); return; }
    V.libvlc_media_player_set_pause(S.mp, S.paused ? 0 : 1);
}

static void set_volume(int delta) {
    int v = V.libvlc_audio_get_volume(S.mp);
    if (v < 0) return;
    v += delta;
    if (v < 0) v = 0;
    if (v > 150) v = 150;
    V.libvlc_audio_set_volume(S.mp, v);
    set_status(L"Volume %d%%", v);
}

/* Fills ids/names for kind 0 (audio) or 1 (subtitles); returns the current track's index. */
static int tracks(int kind, libvlc_track_description_t **list) {
    *list = kind ? V.libvlc_video_get_spu_description(S.mp) : V.libvlc_audio_get_track_description(S.mp);
    int cur = kind ? V.libvlc_video_get_spu(S.mp) : V.libvlc_audio_get_track(S.mp), at = -1, n = 0;
    for (libvlc_track_description_t *t = *list; t && n < MAX_TRACKS; t = t->p_next, n++) {
        S.track_ids[kind][n] = t->i_id;
        if (t->i_id == cur) at = n;
    }
    S.track_n[kind] = n;
    return at;
}

static void track_name(const libvlc_track_description_t *t, wchar_t *out, int cap) {
    if (!t->psz_name || !MultiByteToWideChar(CP_UTF8, 0, t->psz_name, -1, out, cap)) swprintf(out, (size_t)cap, L"Track %d", t->i_id);
}

static void choose_track(int kind, int index) {
    libvlc_track_description_t *list;
    tracks(kind, &list);
    if (index >= 0 && index < S.track_n[kind]) {
        if (kind) V.libvlc_video_set_spu(S.mp, S.track_ids[kind][index]);
        else V.libvlc_audio_set_track(S.mp, S.track_ids[kind][index]);
        int i = 0;
        for (libvlc_track_description_t *t = list; t; t = t->p_next, i++)
            if (i == index) {
                wchar_t nm[128];
                track_name(t, nm, countof(nm));
                set_status(L"%ls: %ls", kind ? L"Subtitles" : L"Audio", nm);
                break;
            }
    }
    if (list) V.libvlc_track_description_list_release(list);
}

static void next_track(int kind) {
    libvlc_track_description_t *list;
    int at = tracks(kind, &list), n = S.track_n[kind];
    if (list) V.libvlc_track_description_list_release(list);
    if (n <= 1) { set_status(kind ? L"No subtitles" : L"Only one audio track"); return; }
    choose_track(kind, (at + 1) % n);
}

/* ---- window: fullscreen, overlay controls in fullscreen, the control strip ---- */

static void layout(void) {
    RECT r;
    GetClientRect(S.win, &r);
    int h = S.fullscreen ? 0 : panel_h();
    MoveWindow(S.video, 0, 0, r.right, r.bottom - h > 0 ? r.bottom - h : 0, TRUE);
    InvalidateRect(S.win, NULL, FALSE);
}

static void show_overlay(bool on) {
    if (!S.fullscreen) on = false;
    if (on) {
        RECT r;
        GetWindowRect(S.win, &r);
        int h = panel_h();
        SetWindowPos(S.overlay, HWND_TOP, r.left, r.bottom - h, r.right - r.left, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
        SetTimer(S.win, TIMER_HIDE, HIDE_MS, NULL);
    } else if (S.overlay_on) {
        ShowWindow(S.overlay, SW_HIDE);
    }
    if (S.fullscreen && !on) while (ShowCursor(FALSE) >= 0) {}
    else while (ShowCursor(TRUE) < 0) {}
    S.overlay_on = on;
}

static void set_fullscreen(bool on) {
    if (on == S.fullscreen) return;
    DWORD style = (DWORD)GetWindowLongW(S.win, GWL_STYLE);
    if (on) {
        MONITORINFO mi = { sizeof mi };
        S.placement.length = sizeof S.placement;
        GetWindowPlacement(S.win, &S.placement);
        GetMonitorInfoW(MonitorFromWindow(S.win, MONITOR_DEFAULTTONEAREST), &mi);
        S.fullscreen = true;
        SetWindowLongW(S.win, GWL_STYLE, (LONG)(style & ~WS_OVERLAPPEDWINDOW));
        SetWindowPos(S.win, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                     mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        show_overlay(false);
    } else {
        S.fullscreen = false;
        show_overlay(false);
        SetWindowLongW(S.win, GWL_STYLE, (LONG)(style | WS_OVERLAPPEDWINDOW));
        SetWindowPlacement(S.win, &S.placement);
        SetWindowPos(S.win, NULL, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    }
    layout();
}

typedef struct Strip { RECT play, bar, all; } Strip;

static Strip strip_in(RECT all) {
    Strip s = { .all = all };
    int h = all.bottom - all.top, pad = dpi_px(12), tw = dpi_px(150), vw = dpi_px(150);
    s.play = (RECT){ all.left, all.top, all.left + h, all.bottom };
    s.bar = (RECT){ s.play.right + tw, all.top + h / 2 - dpi_px(10), all.right - vw - pad, all.top + h / 2 + dpi_px(10) };
    if (s.bar.right < s.bar.left) s.bar.right = s.bar.left;
    return s;
}

static Strip strip_of(HWND w) {
    RECT r;
    GetClientRect(w, &r);
    if (w == S.win) r.top = r.bottom - panel_h();
    return strip_in(r);
}

static int64_t shown_ms(void) { return S.dragging ? S.drag_ms : S.ended ? S.length_ms : S.time_ms; }

static void paint_strip(HWND w, HDC dc) {
    Strip s = strip_of(w);
    int width = s.all.right - s.all.left, height = s.all.bottom - s.all.top;
    if (width <= 0 || height <= 0) return;
    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bmp = CreateCompatibleBitmap(dc, width, height), old = SelectObject(mem, bmp);
    SetViewportOrgEx(mem, -s.all.left, -s.all.top, NULL);
    HBRUSH bg = CreateSolidBrush(RGB(24, 24, 26));
    FillRect(mem, &s.all, bg);
    DeleteObject(bg);

    /* play or pause */
    HBRUSH white = CreateSolidBrush(RGB(240, 240, 240));
    HGDIOBJ oldb = SelectObject(mem, white), oldp = SelectObject(mem, GetStockObject(NULL_PEN));
    int cx = (s.play.left + s.play.right) / 2, cy = (s.play.top + s.play.bottom) / 2, g = dpi_px(7);
    if (S.paused || S.ended || S.failed) {
        POINT tri[3] = { { cx - g + dpi_px(2), cy - g }, { cx - g + dpi_px(2), cy + g }, { cx + g, cy } };
        Polygon(mem, tri, 3);
    } else {
        RECT a = { cx - g, cy - g, cx - g / 3, cy + g }, b = { cx + g / 3, cy - g, cx + g, cy + g };
        FillRect(mem, &a, white);
        FillRect(mem, &b, white);
    }
    SelectObject(mem, oldb);
    SelectObject(mem, oldp);
    DeleteObject(white);

    /* time */
    HFONT font = CreateFontW(-dpi_px(13), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    HGDIOBJ oldf = SelectObject(mem, font);
    SetBkMode(mem, TRANSPARENT);
    SetTextColor(mem, RGB(230, 230, 230));
    wchar_t a[32], b[32], text[80];
    fmt_time(a, countof(a), shown_ms());
    fmt_time(b, countof(b), S.length_ms);
    swprintf(text, countof(text), S.length_ms > 0 ? L"%ls / %ls" : L"%ls", a, b);
    RECT tr = { s.play.right, s.all.top, s.bar.left - dpi_px(8), s.all.bottom };
    DrawTextW(mem, text, -1, &tr, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_NOPREFIX);

    /* the bar */
    int mid = (s.bar.top + s.bar.bottom) / 2, th = dpi_px(4);
    RECT track = { s.bar.left, mid - th / 2, s.bar.right, mid - th / 2 + th };
    HBRUSH tb = CreateSolidBrush(RGB(80, 80, 84)), fb = CreateSolidBrush(RGB(64, 156, 255));
    FillRect(mem, &track, tb);
    if (S.length_ms > 0) {
        int64_t at = shown_ms();
        if (at > S.length_ms) at = S.length_ms;
        RECT fill = track;
        fill.right = track.left + (int)((track.right - track.left) * at / S.length_ms);
        FillRect(mem, &fill, fb);
    }
    DeleteObject(tb);
    DeleteObject(fb);

    /* status, or the volume */
    RECT sr = { s.bar.right + dpi_px(12), s.all.top, s.all.right - dpi_px(12), s.all.bottom };
    const wchar_t *st = S.failed ? L"Can't play this file" : S.status[0] ? S.status : S.ended ? L"Ended" : L"";
    DrawTextW(mem, st, -1, &sr, DT_SINGLELINE | DT_VCENTER | DT_RIGHT | DT_NOPREFIX | DT_END_ELLIPSIS);
    SelectObject(mem, oldf);
    DeleteObject(font);

    SetViewportOrgEx(mem, 0, 0, NULL);
    BitBlt(dc, s.all.left, s.all.top, width, height, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
}

static void track_menu(HMENU parent, int kind, const wchar_t *label) {
    HMENU sub = CreatePopupMenu();
    libvlc_track_description_t *list;
    int at = tracks(kind, &list), i = 0;
    for (libvlc_track_description_t *t = list; t && i < S.track_n[kind]; t = t->p_next, i++) {
        wchar_t nm[128];
        track_name(t, nm, countof(nm));
        AppendMenuW(sub, MF_STRING | (i == at ? MF_CHECKED : 0), (UINT_PTR)((kind ? ID_SUBS : ID_AUDIO) + i), nm);
    }
    if (list) V.libvlc_track_description_list_release(list);
    if (!i) AppendMenuW(sub, MF_STRING | MF_GRAYED, 0, L"None");
    AppendMenuW(parent, MF_POPUP, (UINT_PTR)sub, label);
}

static void context_menu(int x, int y) {
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, ID_PAUSE, S.paused || S.ended ? L"Play\tSpace" : L"Pause\tSpace");
    AppendMenuW(m, MF_STRING | (S.fullscreen ? MF_CHECKED : 0), ID_FULLSCREEN, L"Fullscreen\tF");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    track_menu(m, 0, L"Audio");
    track_menu(m, 1, L"Subtitles");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, ID_CLOSE, L"Close\tQ");
    if (S.fullscreen) {
        show_overlay(true);
        KillTimer(S.win, TIMER_HIDE);
    }
    int id = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, x, y, 0, S.win, NULL);
    DestroyMenu(m);
    if (S.fullscreen) SetTimer(S.win, TIMER_HIDE, HIDE_MS, NULL);
    if (id == ID_PAUSE) toggle_pause();
    else if (id == ID_FULLSCREEN) set_fullscreen(!S.fullscreen);
    else if (id == ID_CLOSE) PostMessageW(S.win, WM_CLOSE, 0, 0);
    else if (id >= ID_SUBS) choose_track(1, id - ID_SUBS);
    else if (id >= ID_AUDIO) choose_track(0, id - ID_AUDIO);
}

static int64_t bar_ms(const Strip *s, int x) {
    int w = s->bar.right - s->bar.left;
    if (w <= 0 || S.length_ms <= 0) return 0;
    if (x < s->bar.left) x = s->bar.left;
    if (x > s->bar.right) x = s->bar.right;
    return S.length_ms * (x - s->bar.left) / w;
}

/* Mouse on the strip (main window or overlay); true if it was the strip's. */
static bool strip_mouse(HWND w, UINT msg, int x, int y) {
    Strip s = strip_of(w);
    POINT p = { x, y };
    if (msg == WM_LBUTTONDOWN && PtInRect(&s.all, p)) {
        if (PtInRect(&s.play, p)) toggle_pause();
        else if (x >= s.bar.left - dpi_px(6) && x <= s.bar.right + dpi_px(6) && S.length_ms > 0) {
            S.dragging = true;
            S.drag_ms = bar_ms(&s, x);
            SetCapture(w);
            InvalidateRect(w, NULL, FALSE);
        }
        return true;
    }
    if (msg == WM_MOUSEMOVE && S.dragging) {
        S.drag_ms = bar_ms(&s, x);
        InvalidateRect(w, NULL, FALSE);
        return true;
    }
    if (msg == WM_LBUTTONUP && S.dragging) {
        S.dragging = false;
        ReleaseCapture();
        seek_to(bar_ms(&s, x));
        return true;
    }
    return PtInRect(&s.all, p) != 0;
}

/* ---- LibVLC events, on the window thread ---- */

static void emit_time(bool force) {
    uint64_t now = GetTickCount64();
    if (!force && now - S.sent_at < 250) return;
    emit("{\"event\":\"property-change\",\"name\":\"time-pos\",\"data\":%.3f}", (double)S.time_ms / 1000.0);
    S.sent_at = now;
}

static void on_event(int type, int64_t v) {
    switch (type) {
    case EV_PLAYING:
        if (!S.playing_at) S.playing_at = GetTickCount64();
        S.paused = false;
        emit("{\"event\":\"property-change\",\"name\":\"pause\",\"data\":false}");
        break;
    case EV_PAUSED:
        S.paused = true;
        S.time_ms = V.libvlc_media_player_get_time(S.mp);
        emit_time(true);
        emit("{\"event\":\"property-change\",\"name\":\"pause\",\"data\":true}");
        break;
    case EV_TIME_CHANGED: {
        int64_t prev = S.time_ms;
        S.time_ms = v;
        if (!S.ready) {
            /* the start position applies at open; until the clock is near it, or 3 s of playing, don't count it */
            bool there = S.start_ms <= 0 || v >= S.start_ms - 1500 ||
                         (S.playing_at && GetTickCount64() - S.playing_at > 3000);
            emit_time(true);
            if (there) {
                S.ready = true;
                emit("{\"event\":\"playback-restart\"}");
            }
        } else if (S.seeking) {
            S.seeking = false;
            emit_time(true);
            emit("{\"event\":\"playback-restart\"}");
        } else {
            emit_time(false);
        }
        if (prev / 1000 != v / 1000) {
            InvalidateRect(S.win, NULL, FALSE);
            if (S.overlay_on) InvalidateRect(S.overlay, NULL, FALSE);
        }
        break;
    }
    case EV_LENGTH_CHANGED:
        if (v > 0) {
            S.length_ms = v;
            emit("{\"event\":\"property-change\",\"name\":\"duration\",\"data\":%.3f}", (double)v / 1000.0);
        }
        break;
    case EV_END_REACHED:
        S.ended = true;
        S.paused = true;
        S.time_ms = S.length_ms;
        emit("{\"event\":\"end-file\",\"reason\":\"eof\"}");
        InvalidateRect(S.win, NULL, FALSE);
        break;
    case EV_ERROR:
        S.failed = true;
        S.paused = true;
        emit("{\"event\":\"end-file\",\"reason\":\"error\"}");
        InvalidateRect(S.win, NULL, FALSE);
        break;
    default:
        break;
    }
}

/* Stopping LibVLC joins its threads, and its video window is a child of ours: do it off this thread while this
 * one keeps answering messages, so a message from VLC's window can't wait on us forever. */
static DWORD WINAPI stop_thread(void *arg) {
    (void)arg;
    V.libvlc_media_player_stop(S.mp);
    V.libvlc_media_player_release(S.mp);
    V.libvlc_release(S.vlc);
    return 0;
}

static void shut_down(void) {
    if (S.closing) return;
    S.closing = true;
    if (!S.ended && !S.failed) {
        if (S.ready) {
            int64_t t = V.libvlc_media_player_get_time(S.mp);
            if (t >= 0) S.time_ms = t;
            emit_time(true);
        }
        emit("{\"event\":\"end-file\",\"reason\":\"quit\"}");
    }
    ShowWindow(S.win, SW_HIDE);
    HANDLE th = CreateThread(NULL, 0, stop_thread, NULL, 0, NULL);
    if (th) {
        uint64_t until = GetTickCount64() + 5000;
        while (GetTickCount64() < until) {
            DWORD r = MsgWaitForMultipleObjects(1, &th, FALSE, 100, QS_ALLINPUT);
            if (r == WAIT_OBJECT_0) break;
            MSG m;
            while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) {
                if (m.message == WM_QUIT) { PostQuitMessage((int)m.wParam); break; }
                if (m.message != WM_VLC) DispatchMessageW(&m);
            }
        }
        CloseHandle(th);
    }
    emit("{\"event\":\"shutdown\"}");
    DestroyWindow(S.win);
}

static bool on_key(WPARAM vk) {
    bool ctrl = GetKeyState(VK_CONTROL) < 0;
    switch (vk) {
    case VK_SPACE: case 'K': toggle_pause(); return true;
    case VK_LEFT: seek_to(S.time_ms - (ctrl ? 30000 : 5000)); return true;
    case VK_RIGHT: seek_to(S.time_ms + (ctrl ? 30000 : 5000)); return true;
    case 'J': seek_to(S.time_ms - 10000); return true;
    case 'L': seek_to(S.time_ms + 10000); return true;
    case VK_HOME: seek_to(0); return true;
    case VK_UP: set_volume(5); return true;
    case VK_DOWN: set_volume(-5); return true;
    case 'M': {
        int m = !V.libvlc_audio_get_mute(S.mp);
        V.libvlc_audio_set_mute(S.mp, m);
        set_status(m ? L"Muted" : L"Sound on");
        return true;
    }
    case 'A': next_track(0); return true;
    case 'S': case 'V': next_track(1); return true;
    case 'F': case VK_RETURN: set_fullscreen(!S.fullscreen); return true;
    case VK_ESCAPE: set_fullscreen(false); return true;
    case 'Q': PostMessageW(S.win, WM_CLOSE, 0, 0); return true;
    case 'W': if (ctrl) { PostMessageW(S.win, WM_CLOSE, 0, 0); return true; } return false;
    }
    return false;
}

static LRESULT CALLBACK overlay_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_MOUSEMOVE:
        SetTimer(S.win, TIMER_HIDE, HIDE_MS, NULL);
        strip_mouse(w, msg, GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(w, &ps);
        paint_strip(w, dc);
        EndPaint(w, &ps);
        return 0;
    }
    }
    return DefWindowProcW(w, msg, wp, lp);
}

static LRESULT CALLBACK win_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    static POINT last_move;
    switch (msg) {
    case WM_VLC: if (!S.closing) on_event((int)wp, (int64_t)lp); return 0;
    case WM_SIZE: layout(); return 0;
    case WM_DPICHANGED: {
        const RECT *r = (const RECT *)lp;
        SetWindowPos(w, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(w, &ps);
        if (!S.fullscreen) paint_strip(w, dc);
        EndPaint(w, &ps);
        return 0;
    }
    case WM_KEYDOWN: case WM_SYSKEYDOWN:
        if (msg == WM_SYSKEYDOWN && wp == VK_RETURN) { set_fullscreen(!S.fullscreen); return 0; }
        if (msg == WM_KEYDOWN && on_key(wp)) return 0;
        break;
    case WM_MOUSEWHEEL:
        set_volume(GET_WHEEL_DELTA_WPARAM(wp) > 0 ? 5 : -5);
        return 0;
    case WM_LBUTTONDOWN: case WM_LBUTTONUP:
        if (!S.fullscreen) strip_mouse(w, msg, GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        return 0;
    case WM_MOUSEMOVE: {
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        if (!S.fullscreen) strip_mouse(w, msg, p.x, p.y);
        else if (p.x != last_move.x || p.y != last_move.y) show_overlay(true);   /* WM_MOUSEMOVE also comes without a move */
        last_move = p;
        return 0;
    }
    case WM_LBUTTONDBLCLK: {
        Strip s = strip_of(w);
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        if (S.fullscreen || !PtInRect(&s.all, p)) set_fullscreen(!S.fullscreen);
        return 0;
    }
    case WM_CONTEXTMENU: {
        int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        if (x == -1 && y == -1) { RECT r; GetWindowRect(w, &r); x = r.left + 40; y = r.top + 40; }
        context_menu(x, y);
        return 0;
    }
    case WM_TIMER:
        if (wp == TIMER_HIDE) {
            KillTimer(w, TIMER_HIDE);
            POINT p;
            GetCursorPos(&p);
            if (S.overlay_on && WindowFromPoint(p) == S.overlay) SetTimer(w, TIMER_HIDE, HIDE_MS, NULL);
            else show_overlay(false);
        } else if (wp == TIMER_STATUS) {
            KillTimer(w, TIMER_STATUS);
            S.status[0] = 0;
            InvalidateRect(w, NULL, FALSE);
            if (S.overlay_on) InvalidateRect(S.overlay, NULL, FALSE);
        }
        return 0;
    case WM_CLOSE: shut_down(); return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(w, msg, wp, lp);
}

/* ---- start ---- */

static bool vlc_dir_from_registry(wchar_t *out, DWORD cap) {
    static const HKEY roots[] = { HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER };
    for (int i = 0; i < 2; i++) {
        DWORD size = cap * sizeof(wchar_t);
        if (RegGetValueW(roots[i], L"SOFTWARE\\VideoLAN\\VLC", L"InstallDir", RRF_RT_REG_SZ, NULL, out, &size) == ERROR_SUCCESS && out[0])
            return true;
    }
    return false;
}

static void fail(const wchar_t *text) {
    MessageBoxW(NULL, text, L"BareSplorer player", MB_OK | MB_ICONWARNING);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR cmdline, int show) {
    (void)prev;
    (void)cmdline;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    int argc = 0;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    const wchar_t *pipe = NULL, *file = NULL;
    wchar_t dir[MAX_PATH] = L"";
    double start = 0;
    for (int i = 1; argv && i < argc; i++) {
        const wchar_t *a = argv[i];
        if (!wcscmp(a, L"--")) { if (i + 1 < argc) file = argv[i + 1]; break; }
        if (!wcsncmp(a, L"--input-ipc-server=", 19)) pipe = a + 19;
        else if (!wcsncmp(a, L"--vlc-dir=", 10)) wcsncpy(dir, a + 10, MAX_PATH - 1);
        else if (!wcsncmp(a, L"--start=", 8)) start = wcstod(a + 8, NULL);
        else if (wcsncmp(a, L"--", 2)) { file = a; break; }   /* other --options (mpv's) are ignored */
    }
    if (!file) { fail(L"Usage: BareSplorerVLC.exe [--vlc-dir=DIR] [--input-ipc-server=PIPE] [--start=SECONDS] -- FILE"); return 2; }
    if (!dir[0] && !vlc_dir_from_registry(dir, MAX_PATH)) { fail(L"VLC isn't installed."); return 2; }
    if (pipe && !pipe_open(pipe)) { fail(L"Couldn't open the player's pipe."); return 2; }
    if (!load_vlc(dir)) { fail(L"Couldn't load VLC 3 (libvlc.dll)."); pipe_close(); return 2; }

    wchar_t full[MAX_PATH * 2];
    DWORD fn = GetFullPathNameW(file, countof(full), full, NULL);
    if (!fn || fn >= countof(full) ||
        !WideCharToMultiByte(CP_UTF8, 0, full, -1, S.path, (int)sizeof S.path, NULL, NULL)) { pipe_close(); return 2; }
    const wchar_t *base = wcsrchr(full, L'\\');
    wcsncpy(S.name, base ? base + 1 : full, MAX_PATH - 1);

    static const char *const args[] = { "--quiet", "--no-video-title-show", "--no-stats", "--no-snapshot-preview" };
    S.vlc = V.libvlc_new((int)countof(args), args);
    S.mp = S.vlc ? V.libvlc_media_player_new(S.vlc) : NULL;
    if (!S.mp) { fail(L"VLC couldn't start."); pipe_close(); return 2; }

    WNDCLASSEXW wc = { sizeof wc };
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = win_proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hIcon = LoadIconW(NULL, IDI_APPLICATION);
    wc.lpszClassName = L"BareSplorerVLC";
    RegisterClassExW(&wc);
    WNDCLASSEXW vc = { sizeof vc };
    vc.lpfnWndProc = DefWindowProcW;
    vc.hInstance = inst;
    vc.hbrBackground = GetStockObject(BLACK_BRUSH);
    vc.lpszClassName = L"BareSplorerVLCVideo";
    RegisterClassExW(&vc);
    WNDCLASSEXW oc = { sizeof oc };
    oc.lpfnWndProc = overlay_proc;
    oc.hInstance = inst;
    oc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    oc.lpszClassName = L"BareSplorerVLCStrip";
    RegisterClassExW(&oc);

    wchar_t title[MAX_PATH + 32];
    swprintf(title, countof(title), L"%ls - VLC", S.name);
    S.win = CreateWindowExW(0, wc.lpszClassName, title, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT,
                            CW_USEDEFAULT, CW_USEDEFAULT, NULL, NULL, inst, NULL);
    if (!S.win) { pipe_close(); return 2; }
    int w = dpi_px(1024), h = dpi_px(576) + panel_h();
    RECT r = { 0, 0, w, h };
    AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, 0, GetDpiForWindow(S.win));
    SetWindowPos(S.win, NULL, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER);
    /* disabled: mouse input over the picture (and VLC's own window inside it) comes to us */
    S.video = CreateWindowExW(0, vc.lpszClassName, L"", WS_CHILD | WS_VISIBLE | WS_DISABLED | WS_CLIPSIBLINGS, 0, 0, w,
                              dpi_px(576), S.win, NULL, inst, NULL);
    S.overlay = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_NOACTIVATE, oc.lpszClassName, L"",
                                WS_POPUP, 0, 0, 10, 10, S.win, NULL, inst, NULL);
    if (S.overlay) SetLayeredWindowAttributes(S.overlay, 0, 235, LWA_ALPHA);
    layout();

    V.libvlc_video_set_mouse_input(S.mp, 0);
    V.libvlc_video_set_key_input(S.mp, 0);
    V.libvlc_media_player_set_hwnd(S.mp, S.video);
    libvlc_event_manager_t *em = V.libvlc_media_player_event_manager(S.mp);
    static const int events[] = { EV_PLAYING, EV_PAUSED, EV_STOPPED, EV_END_REACHED, EV_ERROR, EV_TIME_CHANGED, EV_LENGTH_CHANGED };
    for (size_t i = 0; i < countof(events); i++) V.libvlc_event_attach(em, events[i], on_vlc, NULL);

    emit_string("path", S.path);
    ShowWindow(S.win, show == SW_HIDE ? SW_SHOWNORMAL : show);
    SetForegroundWindow(S.win);
    if (!open_at((int64_t)(start * 1000.0 + 0.5))) {
        S.failed = true;
        emit("{\"event\":\"end-file\",\"reason\":\"error\"}");
    }

    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    pipe_close();
    LocalFree(argv);
    return 0;
}
