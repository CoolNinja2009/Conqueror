/* ui_term.c: the terminal pane (see ui_term.h).
 *
 * A reader thread takes the output of the pseudo console into a byte queue. The UI thread feeds the queue to the
 * model (term.c) once a frame, so only the UI thread touches the model. The input is a hidden text field: it
 * takes the typed text (all keyboard layouts, dead keys and IME). While it has the focus, the edit keys of the
 * text fields (arrows, Backspace, Enter, Ctrl+C, ...) are unbound, so they come to this file as keys, which it
 * sends to the shell as VT sequences. They are bound again when the focus goes. */
#include "ui_term.h"
#include "term.h"
#include "ui_commands.h"
#include "db.h"
#include "plat/plat.h"
#include "plat/plat_pty.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FONT_SIZE 13.0f
#define PAD 8.0f
#define SCROLLBACK 5000
#define MIN_H 120.0f
#define DEFAULT_H 260.0f
#define FEED_MAX (1 << 20)     /* bytes fed to the model in one frame */
#define QUEUE_MAX (16 << 20)   /* the queue drops the oldest output past this */

static struct {
    bool open;
    Term *term;
    PlatPty *pty;
    PlatThread *reader;
    PlatLock lock;             /* q, qn, qcap, ended */
    char *q;
    int qn, qcap;
    bool ended;                /* the reader thread ended: the console closed */
    bool exited;               /* the shell ended */
    double ended_at;           /* bare_time() when the console closed before the shell gave its code; 0: it did not */
    uint32_t code;
    bool powershell;
    char shell_name[64];
    char err[256];
    float height;              /* the height of the pane (0: not read yet) */
    bool follow;               /* a move of the tab to another folder sends cd */
    int follow_read;
    wchar_t cwd[ADDR_MAX];     /* the folder the shell is in, as Conqueror knows it */
    int scroll;                /* lines above the end of the output (0: the end) */
    bool dragging;             /* a selection is being made */
    bool has_sel;
    int sx0, sy0, sx1, sy1;    /* the selection, in the coordinates of term_line */
    char typed[512];           /* the hidden field */
    char alt_letter;           /* Alt+letter of this frame, sent only when the key typed no text; 0: none */
    float cell_w, cell_h;
    int want_cols, want_rows;
    uint64_t seen_pushed;      /* term_pushed at the last frame */
    float wheel_rest;          /* the part of a wheel step that did not make a full line or notch */
    bool unbound;              /* the edit keys of the text fields are unbound now */
    bool focus_next;
    bool had_focus, esc_prev;  /* the input had the focus, and Escape was down, in the last frame */
    BareId drag_id;            /* the edge or the bar that is being dragged, or 0 */
    float drag_from, drag_h;
} T;

#define INPUT_ID BARE_ID("term_input")

/* The Escape key for a shell, before a text. ConPTY reads "ESC S" as Alt+S, so the plain character would remove nothing
 * from the line. These two are the key down and up in the form of the Windows console. */
#define ESC_KEY "\x1b[27;1;27;1;0;1_\x1b[27;1;27;0;0;1_"

/* ---- the shell ------------------------------------------------------------------------------------------------- */

static unsigned reader_main(void *arg) {
    PlatPty *p = arg;
    char buf[16384];
    for (;;) {
        int n = plat_pty_read(p, buf, (int)sizeof buf);
        if (n <= 0) break;
        plat_lock(&T.lock);
        if (T.qn + n > T.qcap && T.qcap < QUEUE_MAX) {
            int cap = T.qcap ? T.qcap : 65536;
            while (cap < T.qn + n && cap < QUEUE_MAX) cap *= 2;
            char *q = realloc(T.q, (size_t)cap);
            if (q) { T.q = q; T.qcap = cap; }
        }
        if (T.qn + n > T.qcap) {   /* too much output waits: the oldest goes */
            int drop = T.qn + n - T.qcap;
            if (drop > T.qn) drop = T.qn;
            memmove(T.q, T.q + drop, (size_t)(T.qn - drop));
            T.qn -= drop;
        }
        if (T.qn + n <= T.qcap) { memcpy(T.q + T.qn, buf, (size_t)n); T.qn += n; }
        plat_unlock(&T.lock);
        app_wake();
    }
    plat_lock(&T.lock);
    T.ended = true;
    plat_unlock(&T.lock);
    app_wake();
    return 0;
}

static void shell_cmdline(wchar_t *out, int cap) {
    wchar_t v[2048];
    T.powershell = false;
    if (plat_env_get(PL("CONQUEROR_TERM_SHELL"), v, countof(v)) > 0) {
        wcsncpy(out, v, (size_t)cap - 1);
        out[cap - 1] = 0;
        wchar_t low[2048];
        int i = 0;
        for (; v[i] && i < countof(low) - 1; i++) low[i] = (wchar_t)towlower(v[i]);
        low[i] = 0;
        T.powershell = wcsstr(low, L"powershell") || wcsstr(low, L"pwsh");
        snprintf(T.shell_name, sizeof T.shell_name, "%s", T.powershell ? "PowerShell" : "Shell");
        return;
    }
#ifndef _WIN32
    int k = 0;
    out[0] = 0;
    if (plat_env_get(PL("SHELL"), v, countof(v)) <= 0 || plat_attrs(v) == PLAT_ATTR_INVALID) wcscpy(v, L"/bin/sh");
    win_arg_append(out, cap, &k, v);
    u8_from_w(T.shell_name, sizeof T.shell_name, path_leaf(v), -1);
#else
    wchar_t sys[ADDR_MAX], ps[ADDR_MAX];
    if (plat_system_dir(sys, ADDR_MAX) && path_join(ps, ADDR_MAX, sys, L"WindowsPowerShell" PLAT_SEPW L"v1.0" PLAT_SEPW L"powershell.exe") &&
        plat_attrs(ps) != PLAT_ATTR_INVALID) {
        int n = 0;
        out[0] = 0;
        win_arg_append(out, cap, &n, ps);
        win_arg_append(out, cap, &n, L"-NoLogo");
        T.powershell = true;
        snprintf(T.shell_name, sizeof T.shell_name, "PowerShell");
        return;
    }
    int n = 0;
    out[0] = 0;
    if (plat_env_get(PL("ComSpec"), v, countof(v)) > 0) win_arg_append(out, cap, &n, v);
    else wcscpy(out, L"cmd.exe");
    snprintf(T.shell_name, sizeof T.shell_name, "Command Prompt");
#endif
}

/* Ends the shell and the reader. The output that the reader took stays in the queue. */
static void pty_end(void) {
    if (!T.pty) return;
    plat_pty_close(T.pty);
    if (!plat_thread_join(T.reader, 3000)) {   /* the read did not end: stop it */
        plat_thread_cancel_io(T.reader);
        plat_thread_join(T.reader, PLAT_FOREVER);
    }
    plat_thread_free(T.reader);
    T.reader = NULL;
    plat_pty_free(T.pty);
    T.pty = NULL;
    plat_lock(&T.lock);
    T.ended = false;
    plat_unlock(&T.lock);
}

/* The same, without the output that waits; the model stays (its text shows until a restart). */
static void pty_stop(void) {
    if (!T.pty) return;
    pty_end();
    T.qn = 0;
}

static void start_folder(wchar_t *out, int cap, bool home) {
    out[0] = 0;
    Tab *t = active_tab();
    if (!home && t && t->kind == LOC_DIR && t->path && !t->arc && !t->remote && plat_attrs(t->path) != PLAT_ATTR_INVALID)
        wcsncpy(out, t->path, (size_t)cap - 1);
    else if (plat_env_expand(PL("%USERPROFILE%"), out, cap) <= 0 || out[0] == L'%')
        out[0] = 0;
    out[cap - 1] = 0;
}

static bool pty_start(void) {
    T.err[0] = 0;
    T.exited = false;
    T.ended_at = 0;
    if (!plat_pty_supported()) {
        snprintf(T.err, sizeof T.err, W_NO_PTY);
        return false;
    }
    int cols = T.want_cols > 0 ? T.want_cols : 100, rows = T.want_rows > 0 ? T.want_rows : 20;
    if (!T.term) T.term = term_new(cols, rows, SCROLLBACK);
    else {   /* a new shell: the modes of the program that ended do not stay */
        static const char modes[] = "\x1b[?1049l\x1b[?1000l\x1b[?1006l\x1b[?1007h\x1b[?2004l\x1b[?1l\x1b[?25h\x1b[r\x1b[999B\x1b[0m";
        if (term_alt_screen(T.term) || term_mouse(T.term)) term_feed(T.term, modes, (int)sizeof modes - 1);
        else term_feed(T.term, "\x1b[?2004l\x1b[!p", 12);   /* a hidden cursor and a scroll region too; the cursor stays */
        term_resize(T.term, cols, rows);
    }
    if (!T.term) { snprintf(T.err, sizeof T.err, "There isn't enough memory for the terminal."); return false; }
    wchar_t *cmd = malloc(sizeof(wchar_t) * 4096);
    if (!cmd) return false;
    shell_cmdline(cmd, 4096);
    start_folder(T.cwd, ADDR_MAX, false);
    T.pty = plat_pty_start(cmd, T.cwd[0] ? T.cwd : NULL, cols, rows);
    if (!T.pty && T.cwd[0]) {   /* a folder that no program can start in (no permission, a long path): the home folder */
        start_folder(T.cwd, ADDR_MAX, true);
        T.pty = plat_pty_start(cmd, T.cwd[0] ? T.cwd : NULL, cols, rows);
    }
    free(cmd);
    if (!T.pty) {
        snprintf(T.err, sizeof T.err, "%s didn't start (error %lu).", T.shell_name, (unsigned long)plat_last_error());
        return false;
    }
    T.reader = plat_thread_start(reader_main, T.pty);
    if (!T.reader) { plat_pty_close(T.pty); plat_pty_free(T.pty); T.pty = NULL; return false; }
    T.scroll = 0;
    T.wheel_rest = 0;
    T.seen_pushed = term_pushed(T.term);
    return true;
}

static void send(const char *s, int n) {
    if (T.pty && !T.exited && n > 0) plat_pty_write(T.pty, s, n);
}
static void send_str(const char *s) { send(s, (int)strlen(s)); }

/* ---- edit keys of the fields ------------------------------------------------------------------------------------ */

/* The default bindings that a terminal needs as keys (Bare's edit.c, Windows), so they can be bound again. Up and Down are
 * not here: ui_coder_frame (ui_coder.c) is the one place that binds them. */
static const struct { int key, mods, action; } edit_keys[] = {
    { BARE_KEY_LEFT, 0, BARE_EDIT_LEFT }, { BARE_KEY_RIGHT, 0, BARE_EDIT_RIGHT },
    { BARE_KEY_PAGE_UP, 0, BARE_EDIT_PAGE_UP }, { BARE_KEY_PAGE_DOWN, 0, BARE_EDIT_PAGE_DOWN },
    { BARE_KEY_HOME, 0, BARE_EDIT_LINE_START }, { BARE_KEY_END, 0, BARE_EDIT_LINE_END },
    { BARE_KEY_A, BARE_MOD_SHORTCUT, BARE_EDIT_SELECT_ALL },
    { BARE_KEY_BACKSPACE, 0, BARE_EDIT_BACKSPACE }, { BARE_KEY_BACKSPACE, BARE_MOD_SHIFT, BARE_EDIT_BACKSPACE },
    { BARE_KEY_DELETE, 0, BARE_EDIT_DELETE },
    { BARE_KEY_X, BARE_MOD_SHORTCUT, BARE_EDIT_CUT }, { BARE_KEY_C, BARE_MOD_SHORTCUT, BARE_EDIT_COPY },
    { BARE_KEY_V, BARE_MOD_SHORTCUT, BARE_EDIT_PASTE },
    { BARE_KEY_Z, BARE_MOD_SHORTCUT, BARE_EDIT_UNDO }, { BARE_KEY_Z, BARE_MOD_SHORTCUT | BARE_MOD_SHIFT, BARE_EDIT_REDO },
    { BARE_KEY_ENTER, 0, BARE_EDIT_ENTER }, { BARE_KEY_ENTER, BARE_MOD_SHIFT, BARE_EDIT_NEWLINE },
    { BARE_KEY_ESCAPE, 0, BARE_EDIT_BLUR },
    { BARE_KEY_LEFT, BARE_MOD_SHORTCUT, BARE_EDIT_WORD_LEFT }, { BARE_KEY_RIGHT, BARE_MOD_SHORTCUT, BARE_EDIT_WORD_RIGHT },
    { BARE_KEY_HOME, BARE_MOD_SHORTCUT, BARE_EDIT_TEXT_START }, { BARE_KEY_END, BARE_MOD_SHORTCUT, BARE_EDIT_TEXT_END },
    { BARE_KEY_BACKSPACE, BARE_MOD_SHORTCUT, BARE_EDIT_DELETE_WORD_LEFT },
    { BARE_KEY_DELETE, BARE_MOD_SHORTCUT, BARE_EDIT_DELETE_WORD_RIGHT },
    { BARE_KEY_DELETE, BARE_MOD_SHIFT, BARE_EDIT_CUT }, { BARE_KEY_INSERT, BARE_MOD_SHORTCUT, BARE_EDIT_COPY },
    { BARE_KEY_INSERT, BARE_MOD_SHIFT, BARE_EDIT_PASTE }, { BARE_KEY_Y, BARE_MOD_SHORTCUT, BARE_EDIT_REDO },
    { BARE_KEY_INSERT, 0, BARE_EDIT_OVERWRITE },
};

static void unbind_edit_keys(bool unbind) {
    if (unbind == T.unbound) return;
    T.unbound = unbind;
    for (int i = 0; i < countof(edit_keys); i++)
        bare_edit_bind(edit_keys[i].key, edit_keys[i].mods, unbind ? BARE_EDIT_NONE : (BareEditAction)edit_keys[i].action);
}

/* ---- the commands ------------------------------------------------------------------------------------------------ */

static void load_settings(void) {
    if (T.follow_read) return;
    T.follow_read = 1;
    T.follow = db_get_bool("terminal.follow", false);
    double h = db_get_float("terminal.height", DEFAULT_H);
    T.height = h >= MIN_H && h <= 2000 ? (float)h : DEFAULT_H;
    plat_lock_init(&T.lock);
}

static void open_pane(void) {
    load_settings();
    T.open = true;
    T.focus_next = true;
    if (!T.pty && !pty_start()) app_toast("%s", T.err[0] ? T.err : "The terminal didn't start.");
}

static void close_pane(void) {
    T.open = false;
    pty_stop();
    term_free(T.term);
    T.term = NULL;
    T.has_sel = T.dragging = false;
    if (bare_focused() == INPUT_ID) bare_focus(0);
    unbind_edit_keys(false);
}

bool ui_term_run(int id, Tab *t, const char *const *argv, int argc) {
    (void)id;
    (void)t;
    bool on = !T.open;
    if (argc > 0 && !_stricmp(argv[0], "open")) on = true;
    else if (argc > 0 && !_stricmp(argv[0], "close")) on = false;
    if (on) open_pane();
    else if (T.open) close_pane();
    return true;
}

/* One word for the shell. */
static bool quote(const char *s, char *out, int cap) {
    int k = 0;
    for (const char *c = s; *c; c++) if ((unsigned char)*c < 32 || *c == 127) return false;   /* the terminal acts on them */
#ifdef _WIN32
    if (!T.powershell) {                /* cmd.exe has no way to write these in quotes */
        if (strpbrk(s, "\"%!")) return false;
        k = snprintf(out, (size_t)cap, "\"%s\"", s);
        return k > 0 && k < cap;
    }
    if (cap < 4) return false;
    out[k++] = '\'';
    if (!term_ps_quote(s, out + k, cap - k - 2)) return false;
    k += (int)strlen(out + k);
#else
    if (cap < 4) return false;
    out[k++] = '\'';
    for (const char *c = s; *c; c++) {
        if (k > cap - 8) return false;
        if (*c == '\'') { memcpy(out + k, "'\\''", 4); k += 4; }
        else out[k++] = *c;
    }
#endif
    out[k++] = '\'';
    out[k] = 0;
    return true;
}

bool ui_term_type(const wchar_t *folder, const char *const *argv, int argc) {
    enum { CAP = 32768 };
    if (T.open && T.term && T.pty && !T.exited && term_alt_screen(T.term)) {
        app_toast("The terminal is busy. Close the program in it first.");
        return false;
    }
    bool was = T.open;
    if (!T.open) open_pane();
    else if (T.exited || !T.pty) { pty_stop(); if (!pty_start()) app_toast("%s", T.err[0] ? T.err : "The terminal didn't start."); }
    if (!was) T.focus_next = false;     /* the focus stays in the text */
    if (!T.pty) return false;
    char *cmd = malloc(CAP), *dir8 = malloc(ADDR_MAX * 3);
    bool ok = cmd && dir8;
    int k = 0;
    if (ok) {
        u8_from_w(dir8, ADDR_MAX * 3, folder, -1);
        /* always with the folder: the user can go to a different one in the shell, and no one tells the pane */
#ifdef _WIN32
        /* Escape removes what is typed. */
        k = snprintf(cmd, CAP, T.powershell ? ESC_KEY "Push-Location -LiteralPath " : ESC_KEY "pushd ");
#else
        k = snprintf(cmd, CAP, "\x15 (cd -- ");
#endif
        ok = quote(dir8, cmd + k, CAP - k); k += ok ? (int)strlen(cmd + k) : 0;
#ifdef _WIN32
        if (ok) k += snprintf(cmd + k, (size_t)(CAP - k), "%s%s", T.powershell ? "; " : " && ", T.powershell ? "& " : "");
#else
        if (ok) k += snprintf(cmd + k, (size_t)(CAP - k), "%s", " && ");
#endif
        for (int i = 0; ok && i < argc && k < CAP - 64; i++) {
            if (i) cmd[k++] = ' ';
            ok = quote(argv[i], cmd + k, CAP - k - 40);
            k += ok ? (int)strlen(cmd + k) : 0;
        }
#ifdef _WIN32
        if (ok) k += snprintf(cmd + k, (size_t)(CAP - k), "%s\r", T.powershell ? "; Pop-Location" : " & popd");
#else
        if (ok) k += snprintf(cmd + k, (size_t)(CAP - k), "%s\r", ")");
#endif
        if (ok) { T.scroll = 0; send(cmd, k); }
        else app_toast("The terminal can't take this name.");
    }
    free(cmd);
    free(dir8);
    return ok;
}

bool ui_term_shown(void) { return T.open; }
float ui_term_height(void) { return T.open ? T.height : 0.0f; }
bool ui_term_focused(void) { return T.open && bare_focused() == INPUT_ID; }

void ui_term_quit(void) {
    if (T.open || T.pty) close_pane();
    free(T.q);
    T.q = NULL;
    T.qcap = 0;
}

/* ---- copy and paste ----------------------------------------------------------------------------------------------- */

static bool copy_selection(void) {
    if (!T.has_sel || !T.term) return false;
    char *s = term_text(T.term, T.sx0, T.sy0, T.sx1, T.sy1);
    if (!s) return false;
    bare_set_clipboard(s);
    free(s);
    T.has_sel = false;
    return true;
}

static void paste(void) {
    const char *c = bare_clipboard();
    if (!c || !c[0]) return;
    size_t n = strlen(c);
    char *s = malloc(n + 16);
    if (!s) return;
    size_t k = 0;
    bool br = term_bracketed_paste(T.term);
    if (br) { memcpy(s, "\x1b[200~", 6); k = 6; }
    for (size_t i = 0; i < n; i++) {   /* line breaks go as CR, as a terminal sends Enter */
        if (c[i] == '\r' && c[i + 1] == '\n') continue;
        /* a control character in the text would act as a key: ESC [ 201 ~ ends the paste, and the rest runs */
        if (((unsigned char)c[i] < 32 && c[i] != '\t' && c[i] != '\r' && c[i] != '\n') || c[i] == 127) continue;
        s[k++] = c[i] == '\n' ? '\r' : c[i];
    }
    if (br) { memcpy(s + k, "\x1b[201~", 6); k += 6; }
    send(s, (int)k);
    free(s);
    T.scroll = 0;
}

/* ---- keys -------------------------------------------------------------------------------------------------------- */

static bool ctrl(void) { return bare_key_down(BARE_KEY_CTRL); }
static bool shift(void) { return bare_key_down(BARE_KEY_SHIFT); }
static bool alt(void) { return bare_key_down(BARE_KEY_ALT); }

static void clamp_scroll(void) {
    int most = term_scrollback(T.term);
    if (T.scroll > most) T.scroll = most;
    if (T.scroll < 0) T.scroll = 0;
}

/* A key with modifiers as xterm sends it: ESC [ 1 ; m X, or ESC [ n ; m ~. */
static void send_key(const char *plain, char final, int tilde) {
    int m = 1 + (shift() ? 1 : 0) + (alt() ? 2 : 0) + (ctrl() ? 4 : 0);
    char b[32];
    if (m == 1) {
        send_str(plain);
        return;
    }
    if (tilde) snprintf(b, sizeof b, "\x1b[%d;%d~", tilde, m);
    else snprintf(b, sizeof b, "\x1b[1;%d%c", m, final);
    send_str(b);
}

bool ui_term_keys(void) {
    if (ctrl() && !shift() && bare_key_pressed(BARE_KEY_GRAVE)) {   /* Ctrl+`: open or close */
        ui_cmd(UC_TERM_PANE, active_tab());
        return true;
    }
    bool had = T.had_focus;
    T.had_focus = false;   /* ui_term_pane sets it again, in each frame that shows the pane */
    if (T.open && T.term && had && !ui_term_focused() && !T.exited && shift() && bare_key_down(BARE_KEY_TAB)) {
        /* Bare moved the focus back at Shift+Tab: it stays here, and the program gets the key */
        bare_focus(INPUT_ID);
        send_str("\x1b[Z");
        T.scroll = 0;
        return true;
    }
    if (!ui_term_focused() || !T.term) return false;
    bool esc = bare_key_down(BARE_KEY_ESCAPE) && !T.esc_prev;   /* Bare takes the press of Escape for the field */
    bool c = ctrl(), s = shift();
    if (c && s && bare_key_pressed(BARE_KEY_C)) { copy_selection(); return true; }
    if ((c && bare_key_pressed(BARE_KEY_V)) || (s && bare_key_pressed(BARE_KEY_INSERT))) { paste(); return true; }
    if (c && !s && bare_key_pressed(BARE_KEY_C) && T.has_sel) { copy_selection(); return true; }
    if (T.exited && bare_key_pressed(BARE_KEY_ENTER)) {   /* the shell ended: Enter starts it again */
        pty_stop();
        if (T.term) term_feed(T.term, "\r\n", 2);
        if (!pty_start()) app_toast("%s", T.err);
        return true;
    }
    bool app_keys = term_app_cursor(T.term);
    bool any = true;
    int view = 0;   /* a key for the program puts the view back at the end */
    if (bare_key_pressed(BARE_KEY_ENTER)) send_str(alt() ? "\x1b\r" : "\r");
    else if (bare_key_pressed(BARE_KEY_BACKSPACE)) send_str(c ? "\x17" : alt() ? "\x1b\x7f" : "\x7f");
    else if (bare_key_pressed(BARE_KEY_TAB)) send_str(s ? "\x1b[Z" : "\t");   /* Ctrl+Shift+Tab comes here */
    else if (esc || bare_key_pressed(BARE_KEY_ESCAPE)) send_str("\x1b");
    else if (bare_key_pressed(BARE_KEY_UP)) send_key(app_keys ? "\x1bOA" : "\x1b[A", 'A', 0);
    else if (bare_key_pressed(BARE_KEY_DOWN)) send_key(app_keys ? "\x1bOB" : "\x1b[B", 'B', 0);
    else if (bare_key_pressed(BARE_KEY_RIGHT)) send_key(app_keys ? "\x1bOC" : "\x1b[C", 'C', 0);
    else if (bare_key_pressed(BARE_KEY_LEFT)) send_key(app_keys ? "\x1bOD" : "\x1b[D", 'D', 0);
    else if (bare_key_pressed(BARE_KEY_HOME)) send_key(app_keys ? "\x1bOH" : "\x1b[H", 'H', 0);
    else if (bare_key_pressed(BARE_KEY_END)) send_key(app_keys ? "\x1bOF" : "\x1b[F", 'F', 0);
    else if (bare_key_pressed(BARE_KEY_INSERT)) send_key("\x1b[2~", 0, 2);
    else if (bare_key_pressed(BARE_KEY_DELETE)) send_key("\x1b[3~", 0, 3);
    else if (bare_key_pressed(BARE_KEY_PAGE_UP)) {
        if (s) view = T.scroll + term_rows(T.term) - 1;   /* Shift+Page Up: the scrollback */
        else send_key("\x1b[5~", 0, 5);
    } else if (bare_key_pressed(BARE_KEY_PAGE_DOWN)) {
        if (s) view = T.scroll - term_rows(T.term) + 1;
        else send_key("\x1b[6~", 0, 6);
    } else any = false;
    if (!any) {
        static const char *const fkeys[12] = { "\x1bOP", "\x1bOQ", "\x1bOR", "\x1bOS", "\x1b[15~", "\x1b[17~",
                                               "\x1b[18~", "\x1b[19~", "\x1b[20~", "\x1b[21~", "\x1b[23~", "\x1b[24~" };
        for (int k = 0; k < 12; k++)
            if (bare_key_pressed((BareKey)(BARE_KEY_F1 + k))) { send_str(fkeys[k]); any = true; break; }
    }
    if (!any && c) {   /* Ctrl+letter: the control character (Ctrl+C is 3) */
        for (int k = 0; k < 26; k++)
            if (bare_key_pressed((BareKey)(BARE_KEY_A + k))) {
                char b[2] = { (char)(k + 1), 0 };
                send(b, 1);
                any = true;
                break;
            }
        if (!any && bare_key_pressed(BARE_KEY_LEFT_BRACKET)) { send_str("\x1b"); any = true; }
        if (!any && bare_key_pressed(BARE_KEY_BACKSLASH)) { send_str("\x1c"); any = true; }
        if (!any && bare_key_pressed(BARE_KEY_RIGHT_BRACKET)) { send_str("\x1d"); any = true; }
        if (!any && bare_key_pressed(BARE_KEY_SPACE)) { send("\0", 1); any = true; }
    }
    /* Alt+letter: ESC and the letter. AltGr arrives as Alt too and types a character (Polish AltGr+C), so the letter
     * waits for ui_term_pane to see if the key typed text. */
    T.alt_letter = 0;
    if (!any && alt() && !c) {
        for (int k = 0; k < 26; k++)
            if (bare_key_pressed((BareKey)(BARE_KEY_A + k))) {
                T.alt_letter = (char)((s ? 'A' : 'a') + k);
                any = true;
                break;
            }
    }
    if (any) T.scroll = view;
    clamp_scroll();
    return true;   /* all other keys belong to the terminal too: none goes to the file list */
}

/* ---- the frame ------------------------------------------------------------------------------------------------------ */

/* The output that came, the answers, and the end of the shell. */
static void pump(void) {
    if (!T.term) return;
    char *chunk = NULL;
    int n = 0;
    bool ended = false;
    plat_lock(&T.lock);
    if (T.qn) {
        n = T.qn > FEED_MAX ? FEED_MAX : T.qn;
        chunk = malloc((size_t)n);
        if (chunk) {
            memcpy(chunk, T.q, (size_t)n);
            memmove(T.q, T.q + n, (size_t)(T.qn - n));
            T.qn -= n;
        } else {
            n = 0;
        }
    }
    bool more = T.qn > 0;
    ended = T.ended;
    plat_unlock(&T.lock);
    if (n) {
        term_feed(T.term, chunk, n);
        free(chunk);
        char reply[256];
        int r;
        while ((r = term_take_reply(T.term, reply, (int)sizeof reply)) > 0) send(reply, r);
    }
    if (more) app_wake();
    uint32_t code = 0;
    bool gone = T.pty && !T.exited && plat_pty_exited(T.pty, &code);
    if (ended && !gone && T.pty && !T.exited) {   /* the console closed first: the code comes a moment later */
        if (T.ended_at <= 0) T.ended_at = bare_time();
        gone = bare_time() - T.ended_at > 1;
        bare_wake_in(0.02f);
    }
    if (gone) {
        T.exited = true;
        T.code = code;
        char note[160];
        snprintf(note, sizeof note, "\r\n\x1b[0;90m[%s ended with code %lu. Press Enter to start it again.]\x1b[0m\r\n",
                 T.shell_name, (unsigned long)code);
        pty_end();
        if (T.qn) term_feed(T.term, T.q, T.qn);   /* the last output of the shell; the reader ended */
        T.qn = 0;
        term_feed(T.term, note, (int)strlen(note));
    }
    /* New lines move the text up. A view that is not at the end stays on its lines, and so does the selection. */
    int moved = (int)(term_pushed(T.term) - T.seen_pushed);
    T.seen_pushed += (uint64_t)moved;
    if (T.scroll > 0) T.scroll += moved;
    T.sy0 -= moved;
    T.sy1 -= moved;
    clamp_scroll();
    if (T.pty && !T.exited) bare_wake_in(0.5f);   /* the end of the shell shows within half a second */
}

/* Follow folder: a move of the active tab to another folder on disk changes the shell's folder. */
void ui_term_set_follow(bool on) {
    load_settings();
    T.follow = on;
    db_set_bool("terminal.follow", on);
}

static void follow_tab(void) {
    if (!T.follow || !T.pty || T.exited || term_alt_screen(T.term)) return;
    Tab *t = active_tab();
    if (!t || t->kind != LOC_DIR || !t->path || t->arc || t->remote || !plat_path_cmp(t->path, T.cwd)) return;
    wcsncpy(T.cwd, t->path, ADDR_MAX - 1);
    char p[ADDR_MAX * 3], cmd[ADDR_MAX * 6 + 64];
    u8_from_w(p, sizeof p, t->path, -1);
    int k = 0;
#ifndef _WIN32
    /* Ctrl+U removes what is typed. Single quotes, and each quote in the path outside them. The terminal acts on control
     * characters, so the shell does not follow to a path that has one. */
    for (const char *c = p; *c; c++) if ((unsigned char)*c < 32 || *c == 127) return;
    k = snprintf(cmd, sizeof cmd, "\x15 cd -- '");
    for (const char *c = p; *c && k < (int)sizeof cmd - 8; c++) {
        if (*c == '\'') k += snprintf(cmd + k, sizeof cmd - (size_t)k, "'\\''");
        else cmd[k++] = *c;
    }
    k += snprintf(cmd + k, sizeof cmd - (size_t)k, "'\r");
#else
    if (T.powershell) {   /* single quotes, with each quote doubled */
        k = snprintf(cmd, sizeof cmd, ESC_KEY "Set-Location -LiteralPath '");
        if (!term_ps_quote(p, cmd + k, (int)sizeof cmd - k - 8)) return;
        k += (int)strlen(cmd + k);
        k += snprintf(cmd + k, sizeof cmd - (size_t)k, "'\r");
    } else {
        k = snprintf(cmd, sizeof cmd, ESC_KEY "cd /d \"%s\"\r", p);
    }
#endif
    send(cmd, k);
}

static BareColor color_of(uint32_t c, bool fg, uint8_t attr) {
    if (c == TERM_DEFAULT) return fg ? BARE_RGB(204, 204, 204) : BARE_RGB(12, 12, 14);
    uint32_t rgb;
    if ((c & 0xFF000000u) == TERM_RGB) rgb = c & 0xFFFFFFu;
    else {
        int i = (int)(c & 0xFF);
        if (fg && (attr & TERM_BOLD) && i < 8) i += 8;   /* bold makes the eight colors bright, as the console does */
        rgb = term_palette(i);
    }
    return BARE_RGB((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255);
}

static bool in_sel(int x, int y) {
    if (!T.has_sel) return false;
    int x0 = T.sx0, y0 = T.sy0, x1 = T.sx1, y1 = T.sy1;
    if (y1 < y0 || (y1 == y0 && x1 < x0)) { int a = x0, b = y0; x0 = x1; y0 = y1; x1 = a; y1 = b; }
    if (y < y0 || y > y1) return false;
    if (y == y0 && x < x0) return false;
    if (y == y1 && x > x1) return false;
    return true;
}

static int put_utf8(char *o, uint32_t c) {
    if (c < 0x80) { o[0] = (char)c; return 1; }
    if (c < 0x800) { o[0] = (char)(0xC0 | (c >> 6)); o[1] = (char)(0x80 | (c & 0x3F)); return 2; }
    if (c < 0x10000) {
        o[0] = (char)(0xE0 | (c >> 12)); o[1] = (char)(0x80 | ((c >> 6) & 0x3F)); o[2] = (char)(0x80 | (c & 0x3F));
        return 3;
    }
    o[0] = (char)(0xF0 | (c >> 18)); o[1] = (char)(0x80 | ((c >> 12) & 0x3F));
    o[2] = (char)(0x80 | ((c >> 6) & 0x3F)); o[3] = (char)(0x80 | (c & 0x3F));
    return 4;
}

/* The width that the font gives to a character. A symbol from a fallback font is often wider or smaller than its cells. */
static float char_w(uint32_t ch) {
    static struct { uint32_t ch; float w; } cache[512];
    unsigned h = (ch * 2654435761u) >> 23;
    if (cache[h].ch != ch) {
        char s[5];
        s[put_utf8(s, ch)] = 0;
        cache[h].w = bare_text_width(s, &(BareTextStyle){ .font = BARE_MONO, .size = FONT_SIZE });
        cache[h].ch = ch;
    }
    return cache[h].w;
}

/* A character that does not fill its cells exactly. It is drawn alone, so the text after it stays in its columns. */
static bool odd_width(const TermCell *c, int x, int cols) {
    uint32_t ch = c[x].ch;
    if (ch < 0x80 || ch == 0xFFFFFFFFu) return false;
    float want = x + 1 < cols && c[x + 1].ch == 0xFFFFFFFFu ? 2 * T.cell_w : T.cell_w, d = char_w(ch) - want;
    return d > 0.01f || d < -0.01f;
}

/* One line of the model at row r of the body: runs of cells with the same look. */
static void draw_line(int r, int y, bool cursor_here, int cursor_x) {
    const TermCell *cells = term_line(T.term, y);
    int cols = term_cols(T.term);
    if (!cells) return;
    float top = PAD + (float)r * T.cell_h;
    int x = 0;
    while (x < cols) {
        uint32_t fg = cells[x].fg, bg = cells[x].bg;
        uint8_t attr = cells[x].attr;
        bool sel = in_sel(x, y), cur = cursor_here && x == cursor_x;
        int end = x + 1;
        bool odd = odd_width(cells, x, cols);
        if (odd) { if (end < cols && cells[end].ch == 0xFFFFFFFFu) end++; }
        else while (end < cols && !odd_width(cells, end, cols) && cells[end].fg == fg && cells[end].bg == bg && cells[end].attr == attr &&
               in_sel(end, y) == sel && !(cursor_here && end == cursor_x) && !cur)
            end++;
        BareColor f = color_of(fg, true, attr), b = color_of(bg, false, 0);
        if (attr & TERM_INVERSE) { BareColor k = f; f = b; b = k; }
        if (cur) { BareColor k = f; f = b; b = BARE_RGB(204, 204, 204); (void)k; }
        if (sel) b = BARE_RGBA(L.accent.r, L.accent.g, L.accent.b, 150);
        bool plain_bg = bg == TERM_DEFAULT && !(attr & TERM_INVERSE) && !sel && !cur;
        if (!plain_bg)
            bare_box(.position = BARE_ABSOLUTE, .x = PAD + (float)x * T.cell_w, .y = top,
                     .width = (float)(end - x) * T.cell_w + 0.5f, .height = T.cell_h, .color = b, .passthrough = true);
        char text[4096];
        int k = 0;
        bool blank = true;
        for (int i = x; i < end && k < (int)sizeof text - 5; i++) {
            uint32_t ch = cells[i].ch;
            if (ch == 0xFFFFFFFFu) continue;   /* the right half of a wide character */
            if (ch && ch != ' ') blank = false;
            k += put_utf8(text + k, ch ? ch : ' ');
        }
        text[k] = 0;
        float size = FONT_SIZE, dx = 0;
        if (odd) {   /* too wide: smaller, so it stays in its cells. In the middle of them. */
            float room = (float)(end - x) * T.cell_w, w = char_w(cells[x].ch);
            if (w > room) { size *= room / w; w = room; }
            dx = (room - w) / 2;
        }
        if (!blank)
            bare_text(text, .font = BARE_MONO, .size = size, .color = (attr & TERM_FAINT) ? BARE_RGBA(f.r, f.g, f.b, 150) : f,
                      .weight = (attr & TERM_BOLD) ? BARE_BOLD : BARE_REGULAR, .italic = (attr & TERM_ITALIC) != 0,
                      .underline = (attr & TERM_UNDERLINE) != 0, .strike = (attr & TERM_STRIKE) != 0, .nowrap = true,
                      .line_height = T.cell_h / size, .position = BARE_ABSOLUTE,
                      .x = PAD + (float)x * T.cell_w + dx, .y = top);
        x = end;
    }
}

static void measure(void) {
    if (T.cell_w > 0) return;
    float adv = 0;
    unsigned char *px = bare_text_pixels("0", BARE_MONO, FONT_SIZE, NULL, NULL, NULL, NULL, &adv);
    free(px);
    T.cell_w = adv > 1 ? adv : FONT_SIZE * 0.6f;
    T.cell_h = (float)(int)(FONT_SIZE * 1.3f + 0.5f);
}

/* The cell under the mouse, in the coordinates of term_line. */
static void cell_at(BareRect body, int *x, int *y) {
    BareVec2 m = bare_mouse();
    int cx = (int)((m.x - body.x - PAD) / T.cell_w), cy = (int)((m.y - body.y - PAD) / T.cell_h);
    int cols = term_cols(T.term), rows = term_rows(T.term);
    *x = cx < 0 ? 0 : cx >= cols ? cols - 1 : cx;
    cy = cy < 0 ? 0 : cy >= rows ? rows - 1 : cy;
    *y = cy - T.scroll;
}

/* The wheel, as other terminals do it: to a program that wants the mouse, as arrow keys on the second screen, else through the
 * scrollback. dy: 100 for a notch, + is down. A touchpad sends small steps, so the rest waits for the next one. */
static void wheel(BareRect body, float dy) {
    bool mouse = T.pty && term_mouse(T.term);
    T.wheel_rest += dy / 100.0f * (mouse ? 1.0f : 3.0f);
    int n = (int)T.wheel_rest;
    T.wheel_rest -= (float)n;
    int count = n < 0 ? -n : n;
    if (mouse) {
        int x, y;
        cell_at(body, &x, &y);
        y += T.scroll;
        int b = (n < 0 ? 64 : 65) + (shift() ? 4 : 0) + (alt() ? 8 : 0) + (ctrl() ? 16 : 0);
        char s[32];
        int k;
        if (term_mouse_sgr(T.term)) k = snprintf(s, sizeof s, "\x1b[<%d;%d;%dM", b, x + 1, y + 1);
        else {   /* the old form has one byte for each value */
            if (x > 94 || y > 94) return;
            k = snprintf(s, sizeof s, "\x1b[M%c%c%c", b + 32, x + 33, y + 33);
        }
        for (int i = 0; i < count; i++) send(s, k);
    } else if (term_alt_screen(T.term)) {
        if (!term_alt_scroll(T.term)) return;
        bool app_keys = term_app_cursor(T.term);
        for (int i = 0; i < count; i++) send_str(n < 0 ? (app_keys ? "\x1bOA" : "\x1b[A") : (app_keys ? "\x1bOB" : "\x1b[B"));
    } else {
        T.scroll -= n;
        clamp_scroll();
    }
}

static void bar_button(BareId id, uint32_t icon, const char *tip, bool enabled, void (*fn)(void)) {
    if (ui_icon_button(id, icon, enabled, tip).clicked && fn) fn();
}

static void do_copy(void) { if (!copy_selection()) app_toast("Select text in the terminal first."); }
static void do_paste(void) { paste(); T.focus_next = true; }
static void do_clear(void) {
    if (!T.term) return;
    term_clear(T.term);
    send_str(PLAT_SEPC == '/' ? "\x0c" : T.powershell ? ESC_KEY "Clear-Host\r" : ESC_KEY "cls\r");   /* Ctrl+L in a Linux shell */
    T.has_sel = false;
    T.focus_next = true;
}
static void do_restart(void) {
    pty_stop();
    if (T.term) term_feed(T.term, "\r\n", 2);
    if (!pty_start()) app_toast("%s", T.err);
    T.focus_next = true;
}
static void do_close(void) { ui_cmd_run(UC_TERM_PANE, active_tab(), (const char *const[]){ "close" }, 1, NULL, 0); }

static float max_height(void) {
    float h = app.win.y > 0 ? app.win.y - 220.0f : 900.0f;
    return h < MIN_H ? MIN_H : h;
}

/* A drag of the top edge or the bar changes the height. A double-click makes the pane as high as possible, or gives it the
 * default height again. */
static void drag_height(BareState s) {
    BareId id = s.id;
    if (s.pressed) {
        if (T.drag_id != id) { T.drag_id = id; T.drag_from = bare_mouse().y; T.drag_h = T.height; }
        if (bare_mouse().y != T.drag_from) {
            float h = T.drag_h + (T.drag_from - bare_mouse().y), most = max_height();
            T.height = h < MIN_H ? MIN_H : h > most ? most : h;
        }
    } else if (T.drag_id == id) {
        T.drag_id = 0;
        T.drag_from = 0;
        if (T.height != T.drag_h) db_set_float("terminal.height", T.height);
    }
    if (s.double_clicked) {
        T.height = T.height < max_height() - 1 ? max_height() : DEFAULT_H;
        T.drag_h = T.height;
        db_set_float("terminal.height", T.height);
    }
}

void ui_term_pane(void) {
    T.esc_prev = bare_key_down(BARE_KEY_ESCAPE);
    if (!T.open) { T.had_focus = false; unbind_edit_keys(false); return; }
    measure();
    pump();
    follow_tab();
    bool focused = bare_focused() == INPUT_ID;
    unbind_edit_keys(focused);
    float h = T.height;
    if (!L.liquid) bare_box(.width = BARE_GROW, .height = 1, .color = L.hairline);
    bare_column(.id = BARE_ID("term_pane"), .width = BARE_GROW, .height = h, .clip = true,
                .pad = L.liquid ? (BareEdges){ 0, 10, 10, 10 } : (BareEdges){ 0 },
                .a11y = { .role = BARE_ROLE_PANE, .label = "Terminal" }) {
        /* the top edge with its handle: a drag changes the height. The empty part of the bar does the same. */
        bare_stack(.id = BARE_ID("term_grip"), .width = BARE_GROW, .height = 8, .align = BARE_CENTER,
                   .cursor = BARE_CURSOR_RESIZE_NS, .hover = { .color = L.hover }, .animate = L.fast) {
            BareState g = bare_this();
            bool lit = g.hovered || T.drag_from > 0;
            bare_box(.width = 44, .height = 3, .radius = 1.5f, .color = lit ? L.accent : L.faint, .opacity = lit ? 1.0f : 0.55f,
                     .passthrough = true, .animate = L.fast);
            drag_height(g);
        }
        /* the bar */
        char title[400];
        const char *tt = T.term ? term_title(T.term) : "";
        size_t tl = strlen(tt);
        if (tl > 4 && !_stricmp(tt + tl - 4, ".exe")) tt = "";   /* the console's own title is the path of the shell */
        snprintf(title, sizeof title, "%s%s%s", T.shell_name, tt[0] ? " \xE2\x80\x94 " : "", tt);
        bare_row(.width = BARE_GROW, .height = 30, .pad = { 0, 6, 0, 10 }, .gap = 4, .align = BARE_CENTER) {
            bare_row(.id = BARE_ID("term_bar"), .width = BARE_GROW, .height = BARE_GROW, .gap = 4, .align = BARE_CENTER,
                     .cursor = BARE_CURSOR_RESIZE_NS) {
                drag_height(bare_this());
                ui_icon(IC_CMD, 13, focused ? L.accent : L.muted);
                bare_box(.width = 4);
                bare_text(title, .font = app.font, .size = L.font - 0.5f, .weight = BARE_SEMIBOLD, .color = L.text,
                          .nowrap = true, .ellipsis = true, .shadow = L.text_shadow);
                if (T.exited) bare_text("  ended", .font = app.font, .size = 11.5f, .color = L.muted, .nowrap = true);
            }
            /* Follow folder: a toggle */
            bare_row(.id = BARE_ID("term_follow"), .height = 24, .pad = { 0, 9, 0, 9 }, .gap = 6, .align = BARE_CENTER,
                     .radius = 12, .color = T.follow ? L.accent_soft : BARE_CLEAR, .border = 1,
                     .border_color = T.follow ? L.accent : L.hairline, .hover = { .color = L.hover }, .animate = L.fast,
                     .a11y = { .role = BARE_ROLE_CHECKBOX, .label = "Follow folder", .checked = T.follow,
                               .help = "When the tab goes to another folder, the shell goes there too." }) {
                if (bare_this().clicked) {
                    T.follow = !T.follow;
                    db_set_bool("terminal.follow", T.follow);
                    if (T.follow) { T.cwd[0] = 0; follow_tab(); }
                }
                bare_text("Follow folder", .font = app.font, .size = 11.5f, .color = T.follow ? L.text : L.muted,
                          .nowrap = true);
            }
            bare_box(.width = 4);
            bar_button(BARE_ID("term_copy"), IC_COPY, "Copy (Ctrl+Shift+C)", T.has_sel, do_copy);
            bar_button(BARE_ID("term_paste"), IC_PASTE, "Paste (Ctrl+V)", T.pty && !T.exited, do_paste);
            bar_button(BARE_ID("term_clear"), IC_DELETE, "Clear", T.term != NULL, do_clear);
            bar_button(BARE_ID("term_restart"), IC_REFRESH, "Restart the shell", true, do_restart);
            bar_button(BARE_ID("term_close"), IC_CLOSE, "Close the terminal (Ctrl+`)", true, do_close);
        }
        /* the text */
        bare_stack(.id = BARE_ID("term_body"), .width = BARE_GROW, .height = BARE_GROW, .clip = true,
                   .radius = L.liquid ? 10.0f : 0, .color = BARE_RGB(12, 12, 14), .cursor = BARE_CURSOR_TEXT,
                   .border = focused ? 1.0f : 0, .border_color = BARE_RGBA(L.accent.r, L.accent.g, L.accent.b, 160)) {
            BareState b = bare_this();
            BareRect body = b.rect;
            if (body.w > 0 && body.h > 0) {
                int cols = (int)((body.w - 2 * PAD) / T.cell_w), rows = (int)((body.h - 2 * PAD) / T.cell_h);
                if (cols < 10) cols = 10;
                if (rows < 2) rows = 2;
                T.want_cols = cols;
                T.want_rows = rows;
                if (T.term && !T.dragging && (cols != term_cols(T.term) || rows != term_rows(T.term))) {
                    term_resize(T.term, cols, rows);
                    if (T.pty) plat_pty_resize(T.pty, cols, rows);
                    T.has_sel = false;
                }
            }
            if (T.term) {
                if (b.hovered && bare_wheel().y != 0) wheel(body, bare_wheel().y);
                /* a drag selects; a click puts the focus here; a right-click copies or pastes */
                if (b.pressed) {
                    int x, y;
                    cell_at(body, &x, &y);
                    if (!T.dragging) { T.dragging = true; T.has_sel = false; T.sx0 = x; T.sy0 = y; }
                    T.sx1 = x;
                    T.sy1 = y;
                    if (T.sx1 != T.sx0 || T.sy1 != T.sy0) T.has_sel = true;
                } else if (T.dragging) {
                    T.dragging = false;
                    T.focus_next = true;
                }
                if (b.right_clicked) {
                    if (!copy_selection()) paste();
                    T.focus_next = true;
                }
                int cx, cy;
                bool vis;
                term_cursor(T.term, &cx, &cy, &vis);
                int rows = term_rows(T.term);
                for (int r = 0; r < rows; r++) {
                    int y = r - T.scroll;
                    draw_line(r, y, vis && focused && !T.exited && y == cy, cx);
                }
                /* Bare keeps the focus only on a field that is declared after bare_focus in the frame */
                if (T.focus_next) {
                    T.focus_next = false;
                    bare_focus(INPUT_ID);
                }
                /* the hidden field, at the cursor (so an IME window opens there) */
                bare_input(T.typed, sizeof T.typed, .id = INPUT_ID, .label = "Terminal input", .keep_tab = true,
                           .width = 2, .height = T.cell_h, .size = FONT_SIZE,
                           .style = &(BareBox){ .position = BARE_ABSOLUTE, .x = PAD + (float)cx * T.cell_w,
                                                .y = PAD + (float)(cy + T.scroll) * T.cell_h, .color = BARE_CLEAR,
                                                .border = 0, .opacity = 0.01f },
                           .color = BARE_RGBA(0, 0, 0, 1), .caret = BARE_RGBA(0, 0, 0, 1),
                           .selection = BARE_RGBA(0, 0, 0, 1));
                if (T.alt_letter) {
                    char esc[3] = { '\x1b', T.alt_letter, 0 };
                    if (!T.typed[0]) send_str(esc);
                    T.alt_letter = 0;
                }
                if (T.typed[0]) {   /* typed text goes to the shell, and the field is empty again */
                    send_str(T.typed);
                    T.typed[0] = 0;
                    T.scroll = 0;
                    T.has_sel = false;
                }
                if (T.scroll > 0) {
                    char at[64];
                    snprintf(at, sizeof at, T.scroll == 1 ? "%d line up" : "%d lines up", T.scroll);
                    bare_row(.position = BARE_ABSOLUTE, .anchor = BARE_TOP_RIGHT, .x = -10, .y = 8, .height = 20,
                             .pad = { 0, 8, 0, 8 }, .radius = 10, .align = BARE_CENTER, .color = BARE_RGBA(60, 60, 70, 220),
                             .passthrough = true) {
                        bare_text(at, .font = app.font, .size = 11, .color = BARE_RGB(220, 220, 220), .nowrap = true);
                    }
                }
            } else if (T.err[0]) {
                bare_column(.width = BARE_GROW, .height = BARE_GROW, .align = BARE_CENTER, .justify = BARE_CENTER, .gap = 8) {
                    ui_icon(IC_WARN, 20, L.warn);
                    bare_text(T.err, .font = app.font, .size = L.font, .color = BARE_RGB(220, 220, 220), .align = BARE_CENTER);
                }
            }
        }
    }
    T.had_focus = bare_focused() == INPUT_ID;
}
