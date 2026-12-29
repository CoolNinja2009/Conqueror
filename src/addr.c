/* addr.c: address bar rules (see addr.h). */
#include "addr.h"
#include "rpath.h"
#include "fs.h"
#include "util.h"
#include "plat/plat.h"
#include "plat/plat_launch.h"

#include <stdio.h>
#include <string.h>
#include <wctype.h>

static const wchar_t *skip_space(const wchar_t *s) {
    while (*s == L' ' || *s == L'\t') s++;
    return s;
}

static void trim_copy(wchar_t *out, int cap, const wchar_t *s) {
    s = skip_space(s);
    int n = (int)wcslen(s);
    while (n > 0 && (s[n - 1] == L' ' || s[n - 1] == L'\t' || s[n - 1] == L'\r' || s[n - 1] == L'\n')) n--;
    if (n >= cap) n = cap - 1;
    memcpy(out, s, (size_t)n * sizeof(wchar_t));
    out[n] = 0;
}

static bool is_absolute(const wchar_t *p) {
    return plat_has_root(p);
}

/* Has the shape of a path rather than a command name. */
static bool path_shaped(const wchar_t *p) {
    if (is_absolute(p)) return true;
    if (wcschr(p, PLAT_SEP) || wcschr(p, L'/')) return true;
#ifndef _WIN32
    if (!wcscmp(p, L"~") || (p[0] == L'$' && p[1])) return true;
#endif
    return wcscmp(p, L".") == 0 || wcscmp(p, L"..") == 0 || (p[0] == L'%' && wcschr(p + 1, L'%'));
}

/* Expands %VARS% and makes p absolute against cwd. False if it can't be a path. */
static bool resolve_path(const wchar_t *p, const wchar_t *cwd, wchar_t *out, int cap) {
    wchar_t expanded[ADDR_MAX];
    /* 0 is a failure, or an empty result: only "" gives an empty result here */
    if (!plat_env_expand(p, expanded, countof(expanded)) && p[0]) return false;
    if (wcschr(expanded, L'%') && wcschr(wcschr(expanded, L'%') + 1, L'%')) return false;   /* unknown variable */
    if (PLAT_ROOT_LEN > 1 && wcspbrk(expanded, L"<>|\"?*")) return false;   /* on Linux a name can have them */
    wchar_t joined[ADDR_MAX];
    if (is_absolute(expanded)) {
        wcsncpy(joined, expanded, countof(joined) - 1);
        joined[countof(joined) - 1] = 0;
    } else if (expanded[0] == PLAT_SEP && cwd && plat_has_root(cwd)) {   /* an absolute path on Linux: not here */
        _snwprintf(joined, countof(joined), L"%c:%ls", cwd[0], expanded);   /* "\Windows": the drive's root */
        joined[countof(joined) - 1] = 0;
    } else if (cwd) {
        if (!path_join(joined, countof(joined), cwd, expanded)) return false;
    } else {
        return false;
    }
    return path_normalize(out, cap, joined);
}

/* First token (quotes group, as cmd and CreateProcess do), unquoted into tok;
 * returns where the rest starts (after the token, spaces kept). */
static const wchar_t *first_token(const wchar_t *s, wchar_t *tok, int cap) {
    int n = 0;
    bool q = false;
    while (*s && (q || (*s != L' ' && *s != L'\t'))) {
        if (*s == L'"') q = !q;
        else if (n < cap - 1) tok[n++] = *s;
        s++;
    }
    tok[n] = 0;
    return s;
}

#ifdef _WIN32
static bool has_ext(const wchar_t *name) {
    const wchar_t *dot = wcsrchr(name, L'.');
    return dot && dot != name && !wcschr(dot, PLAT_SEP);
}

static bool executable_ext(const wchar_t *name) {
    const wchar_t *dot = wcsrchr(name, L'.');
    if (!dot) return false;
    wchar_t pathext[512];
    if (!plat_env_get(L"PATHEXT", pathext, countof(pathext))) wcscpy(pathext, L".COM;.EXE;.BAT;.CMD");
    for (wchar_t *ctx = NULL, *e = wcstok_s(pathext, L";", &ctx); e; e = wcstok_s(NULL, L";", &ctx))
        if (_wcsicmp(e, dot) == 0) return true;
    return false;
}

/* App Paths, as the Run dialog and Explorer's address bar use them. */
static bool app_path(const wchar_t *name, wchar_t *out, int cap) {
    wchar_t key[600], exe[300];
    _snwprintf(exe, countof(exe), has_ext(name) && executable_ext(name) ? L"%ls" : L"%ls.exe", name);
    exe[countof(exe) - 1] = 0;
    _snwprintf(key, countof(key), L"Software\\Microsoft\\Windows\\CurrentVersion\\App Paths\\%ls", exe);
    key[countof(key) - 1] = 0;
    PlatRegRoot roots[2] = { PLAT_REG_USER, PLAT_REG_MACHINE };
    for (int i = 0; i < 2; i++) {
        wchar_t raw[ADDR_MAX];
        if (!plat_reg_string(roots[i], key, NULL, false, raw, countof(raw))) continue;
        wchar_t exp[ADDR_MAX], clean[ADDR_MAX];
        plat_env_expand(raw, exp, countof(exp));
        trim_copy(clean, countof(clean), exp);
        int n = (int)wcslen(clean);
        if (n >= 2 && clean[0] == L'"' && clean[n - 1] == L'"') { clean[n - 1] = 0; memmove(clean, clean + 1, (size_t)n * sizeof(wchar_t)); }
        if (fs_kind(clean, NULL) == FS_KIND_FILE) {
            wcsncpy(out, clean, (size_t)cap - 1);
            out[cap - 1] = 0;
            return true;
        }
    }
    return false;
}

/* A bare program name on PATH (never the browsed folder: a misspelled path or
 * a file someone left in a download folder must not run by being typed). As cmd does, the first folder of PATH that has the
 * name with one of the extensions wins. */
static bool find_program(const wchar_t *name, wchar_t *out, int cap) {
    if (app_path(name, out, cap)) return true;
    wchar_t path[32767];
    if (!plat_env_get(L"PATH", path, countof(path))) return false;
    bool exact = has_ext(name) && executable_ext(name);   /* "python3.11" is not: its ".11" is part of the name */
    wchar_t pathext[512];
    if (!plat_env_get(L"PATHEXT", pathext, countof(pathext))) wcscpy(pathext, L".COM;.EXE;.BAT;.CMD");
    for (const wchar_t *p = path; *p; ) {
        wchar_t dir[ADDR_MAX];
        int n = 0;
        for (bool quoted = false; *p && (quoted || *p != L';'); p++) {
            if (*p == L'"') quoted = !quoted;
            else if (n < countof(dir) - 1) dir[n++] = *p;
        }
        dir[n] = 0;
        if (*p) p++;
        if (!n) continue;
        if (exact) {
            if (plat_search_path(dir, name, NULL, out, cap) > 0) return true;
            continue;
        }
        wchar_t exts[512];
        wcscpy(exts, pathext);
        for (wchar_t *ctx = NULL, *e = wcstok_s(exts, L";", &ctx); e; e = wcstok_s(NULL, L";", &ctx)) {
            wchar_t file[ADDR_MAX];
            _snwprintf(file, countof(file), L"%ls%ls", name, e);
            file[countof(file) - 1] = 0;
            /* no extension argument: SearchPathW ignores it when the name has a dot */
            if (plat_search_path(dir, file, NULL, out, cap) > 0) return true;
        }
    }
    return false;
}

static bool is_script(const wchar_t *p) {
    const wchar_t *dot = wcsrchr(p, L'.');
    return dot && (_wcsicmp(dot, L".bat") == 0 || _wcsicmp(dot, L".cmd") == 0);
}

static bool shell_word(const wchar_t *tok, const wchar_t *tail) {
    (void)tail;
    return _wcsicmp(tok, L"cmd") == 0 || _wcsicmp(tok, L"cmd.exe") == 0;
}
#else
static bool executable_ext(const wchar_t *path) {   /* the permission says it, not the name */
    wchar_t found[ADDR_MAX];
    return plat_search_path(NULL, path, NULL, found, countof(found)) > 0;
}
static bool find_program(const wchar_t *name, wchar_t *out, int cap) {
    return plat_search_path(NULL, name, NULL, out, cap) > 0;
}
static bool is_script(const wchar_t *p) { (void)p; return false; }

/* The word that opens a terminal here: "terminal", "cmd", or a shell with no arguments. */
static bool shell_word(const wchar_t *tok, const wchar_t *tail) {
    static const wchar_t *const S[] = { L"terminal", L"cmd", L"sh", L"bash", L"zsh", L"fish", L"dash" };
    for (int i = 0; !*tail && i < countof(S); i++) if (!wcscmp(tok, S[i])) return true;
    return false;
}
#endif

void addr_classify(const wchar_t *text, const wchar_t *cwd, AddrResult *r) {
    memset(r, 0, sizeof *r);
    wchar_t t[ADDR_MAX];
    trim_copy(t, countof(t), text);
    if (!t[0]) { r->kind = ADDR_EMPTY; return; }

    /* ":name": a Conqueror command. It comes first, so no file, folder or program can take it. */
    if (t[0] == L':') {
        trim_copy(r->args, countof(r->args), t + 1);
        r->kind = ADDR_COMMAND;
        return;
    }

    if (t[0] == L'>') {
        trim_copy(r->args, countof(r->args), t + 1);
        r->kind = r->args[0] ? ADDR_CMD_PREFIX : ADDR_CMD;
        r->needs_folder = !cwd;
        return;
    }

    /* A remote location (sftp://, ftp://, dav://, s3://, smb://...) opens in the tab, as a folder. Nothing is
       checked here: the tab connects when it shows the folder. */
    if (rpath_is_remote(t)) {
        if (rpath_normalize(t, r->path, countof(r->path))) r->kind = ADDR_FOLDER;
        else { r->kind = ADDR_UNRESOLVED; r->looks_like_path = true; }
        return;
    }

    /* 1. An existing path wins over any command name. */
    wchar_t cand[ADDR_MAX];
    wcscpy(cand, t);
    int n = (int)wcslen(cand);
    if (n >= 2 && cand[0] == L'"' && wcschr(cand + 1, L'"') == cand + n - 1) {   /* one quoted path */
        cand[n - 1] = 0;
        memmove(cand, cand + 1, (size_t)n * sizeof(wchar_t));
    }
    if (cand[0] != L'"') {
        wchar_t full[ADDR_MAX];
        FsKind asis = FS_KIND_NONE;
        bool one_root = PLAT_ROOT_LEN == 1;
        /* a name with "$" or "%" on the disk wins over a variable ("report%20final%20v2") */
        if (one_root ? wcspbrk(cand, L"$%") != NULL : wcschr(cand, L'%') && !wcspbrk(cand, L"<>|\"?*")) {
            if (is_absolute(cand)) wcscpy(full, cand);
            else if (!one_root && cand[0] == PLAT_SEP && cwd && plat_has_root(cwd))
                _snwprintf(full, countof(full), L"%c:%ls", cwd[0], cand);   /* "\name": the drive's root */
            else if (!cwd || !path_join(full, countof(full), cwd, cand)) full[0] = 0;
            full[countof(full) - 1] = 0;
            if (full[0] && path_normalize(full, countof(full), full)) asis = fs_kind(full, NULL);
        }
        if (asis != FS_KIND_NONE || resolve_path(cand, cwd, full, countof(full))) {
            FsKind k = asis != FS_KIND_NONE ? asis : fs_kind(full, NULL);
            if (k != FS_KIND_NONE) {
                r->kind = k == FS_KIND_DIR ? ADDR_FOLDER : ADDR_FILE;
                wcscpy(r->path, full);
                path_disk_case(r->path, countof(r->path));   /* typed "c:\USERS": shown and kept as "C:\Users" */
                return;
            }
        }
        if (path_shaped(cand) && !wcschr(cand, L' ') && !wcsstr(cand, L"://")) {   /* a URL is not a path */
            r->kind = ADDR_UNRESOLVED;
            r->looks_like_path = true;
            return;
        }
    }

    /* 2. A protocol or shell target ("ms-settings:display", "shell:Downloads", "https://..."): the
     * scheme is two or more characters, so "C:" stays a drive. */
    {
        int k = 0;
        while (iswalnum(t[k]) || t[k] == L'+' || t[k] == L'-' || t[k] == L'.') k++;
        if (k >= 2 && t[k] == L':' && iswalpha(t[0]) && !wcschr(t, 10) && !wcschr(t, 13)) {
            r->kind = ADDR_SHELL;
            wcsncpy(r->path, t, countof(r->path) - 1);
            return;
        }
    }

    /* 3. Commands. */
    wchar_t tok[ADDR_MAX];
    const wchar_t *rest = first_token(t, tok, countof(tok));
    const wchar_t *tail = skip_space(rest);
    if (shell_word(tok, tail)) {
        r->needs_folder = !cwd;
        if (!*tail) { r->kind = ADDR_CMD; return; }
        r->kind = ADDR_CMD_TAIL;
        wcsncpy(r->args, tail, countof(r->args) - 1);
        r->keep_open = !(tail[0] == L'/' && (tail[1] == L'c' || tail[1] == L'C'));
        return;
    }
    wchar_t prog[ADDR_MAX];
    bool found = false;
    if (path_shaped(tok)) {
        wchar_t full[ADDR_MAX];   /* an explicit path to a program, with arguments after it */
        found = resolve_path(tok, cwd, full, countof(full)) && fs_kind(full, NULL) == FS_KIND_FILE &&
                executable_ext(full);
        if (found) wcscpy(prog, full);
        else if (*tail == 0 || fs_kind(tok, NULL) == FS_KIND_NONE) {
            r->kind = ADDR_UNRESOLVED;
            r->looks_like_path = true;
            return;
        }
    } else {
        found = find_program(tok, prog, countof(prog));
    }
    if (found) {
        r->kind = ADDR_EXEC;
        wcscpy(r->path, prog);
        path_disk_case(r->path, countof(r->path));   /* "git.EXE" from PATHEXT: shown as the file is named */
        wcsncpy(r->args, tail, countof(r->args) - 1);
        r->script = is_script(prog);
        r->needs_folder = !cwd;
        return;
    }
    r->kind = ADDR_UNRESOLVED;
}

#ifdef _WIN32
static void system_cmd(wchar_t *out, int cap) {
    wchar_t sys[PLAT_PATH_MAX];
    if (!plat_system_dir(sys, countof(sys))) wcscpy(sys, L"C:" PLAT_SEPW L"Windows" PLAT_SEPW L"System32");
    _snwprintf(out, (size_t)cap, L"%ls" PLAT_SEPW L"cmd.exe", sys);
    out[cap - 1] = 0;
}

/* pushd maps the share to a drive letter for the session; if it can't, say so
 * and stop (exit outside a batch file closes this cmd, so nothing else runs). */
static int unc_prefix(wchar_t *out, int cap, const wchar_t *unc) {
    int n = _snwprintf(out, (size_t)cap,
                       L"pushd \"%ls\" || (echo. & echo Couldn't map \"%ls\" for Command Prompt. & pause & exit)",
                       unc, unc);
    return n < 0 ? 0 : n;
}

/* The arguments of a program that starts without cmd, with %VARS% expanded as the Run dialog does. An unknown name stays. */
static const wchar_t *program_args(const AddrResult *r, wchar_t *out, int cap) {
    return r->args[0] && plat_env_expand(r->args, out, cap) ? out : r->args;
}

/* Windows starts these itself. Another file of PATHEXT (.msc, .vbs) needs the shell. */
static bool is_image(const wchar_t *p) {
    const wchar_t *dot = wcsrchr(p, L'.');
    return dot && (_wcsicmp(dot, L".exe") == 0 || _wcsicmp(dot, L".com") == 0);
}

bool addr_build(const AddrResult *r, const wchar_t *cwd, AddrLaunch *o) {
    memset(o, 0, sizeof *o);
    if (!cwd || r->needs_folder) return false;
    bool unc = path_is_unc(cwd);
    wchar_t cmd[1024];
    system_cmd(cmd, countof(cmd));
    wcsncpy(o->workdir, cwd, countof(o->workdir) - 1);
    if (unc) {   /* cmd.exe refuses a UNC working folder: start it in the system folder and pushd */
        wchar_t sys[countof(o->workdir)];
        if (plat_system_dir(sys, countof(sys))) wcscpy(o->workdir, sys);
    }
    wchar_t pre[ADDR_MAX * 2 + 200] = L"";
    if (unc) unc_prefix(pre, countof(pre), cwd);
    int cap = countof(o->cmdline);
    switch (r->kind) {
    case ADDR_CMD:
        wcscpy(o->app, cmd);
        if (unc) _snwprintf(o->cmdline, (size_t)cap, L"\"%ls\" /k %ls", cmd, pre);
        else _snwprintf(o->cmdline, (size_t)cap, L"\"%ls\"", cmd);
        break;
    case ADDR_CMD_TAIL:
        wcscpy(o->app, cmd);
        if (!unc) {
            _snwprintf(o->cmdline, (size_t)cap, L"\"%ls\" %ls", cmd, r->args);   /* exactly as typed */
        } else {
            /* "/k dir /a" -> /s /k "pushd ... & dir /a": /s strips just the outer quotes, so the
             * user's own quotes and operators reach cmd unchanged. */
            const wchar_t *t = r->args;
            if (t[0] == L'/' && (t[1] == L'c' || t[1] == L'C' || t[1] == L'k' || t[1] == L'K') &&
                (t[2] == L' ' || t[2] == 0)) {
                _snwprintf(o->cmdline, (size_t)cap, L"\"%ls\" /s /%lc \"%ls & %ls\"", cmd, (wint_t)towlower(t[1]), pre,
                           skip_space(t + 2));
            } else {
                _snwprintf(o->cmdline, (size_t)cap, L"\"%ls\" /k %ls & \"%ls\" %ls", cmd, pre, cmd, t);
            }
        }
        break;
    case ADDR_CMD_PREFIX:
        wcscpy(o->app, cmd);
        if (unc) _snwprintf(o->cmdline, (size_t)cap, L"\"%ls\" /s /k \"%ls & %ls\"", cmd, pre, r->args);
        else _snwprintf(o->cmdline, (size_t)cap, L"\"%ls\" /s /k \"%ls\"", cmd, r->args);
        break;
    case ADDR_EXEC:
        if (r->script) {
            wcscpy(o->app, cmd);
            if (unc) _snwprintf(o->cmdline, (size_t)cap, L"\"%ls\" /s /k \"%ls & \"%ls\" %ls\"", cmd, pre, r->path, r->args);
            else _snwprintf(o->cmdline, (size_t)cap, L"\"%ls\" /s /k \"\"%ls\" %ls\"", cmd, r->path, r->args);
        } else {
            wcsncpy(o->app, r->path, countof(o->app) - 1);
            wcsncpy(o->workdir, cwd, countof(o->workdir) - 1);   /* programs take UNC working folders */
            wchar_t args[ADDR_MAX];
            const wchar_t *a = program_args(r, args, countof(args));
            if (a[0]) _snwprintf(o->cmdline, (size_t)cap, L"\"%ls\" %ls", r->path, a);
            else _snwprintf(o->cmdline, (size_t)cap, L"\"%ls\"", r->path);
        }
        break;
    default:
        return false;
    }
    o->cmdline[cap - 1] = 0;
    o->console = _wcsicmp(path_leaf(o->app), L"cmd.exe") == 0;
    return true;
}
#else
/* The user's shell in a terminal window. A program in it leaves the shell open, so its output stays on the screen. */
bool addr_build(const AddrResult *r, const wchar_t *cwd, AddrLaunch *o) {
    memset(o, 0, sizeof *o);
    if (!cwd || r->needs_folder) return false;
    wcsncpy(o->workdir, cwd, countof(o->workdir) - 1);
    wchar_t shell[1024];
    if (!plat_env_get(L"SHELL", shell, countof(shell)) || shell[0] != L'/') wcscpy(shell, L"/bin/sh");
    int cap = countof(o->cmdline), n = 0;
    wchar_t text[ADDR_MAX * 2 + 600];
    switch (r->kind) {
    case ADDR_CMD:
        wcscpy(o->app, shell);
        o->console = true;
        return win_arg_append(o->cmdline, cap, &n, shell);
    case ADDR_CMD_PREFIX:
        _snwprintf(text, countof(text), L"%ls\nexec %ls", r->args, shell);
        break;
    case ADDR_EXEC:
        o->console = plat_launch_in_terminal(r->path);
        if (!o->console) {
            wcsncpy(o->app, r->path, countof(o->app) - 1);
            _snwprintf(o->cmdline, (size_t)cap, r->args[0] ? L"\"%ls\" %ls" : L"\"%ls\"", r->path, r->args);
            o->cmdline[cap - 1] = 0;
            return true;
        } else {   /* the arguments go to the shell as typed, so its quotes, "*" and "$NAME" work */
            wchar_t quoted[ADDR_MAX];
            int q = 0;
            quoted[q++] = L'\'';
            for (const wchar_t *p = r->path; *p && q < countof(quoted) - 6; p++)
                if (*p == L'\'') q += _snwprintf(quoted + q, 5, L"'\\''"); else quoted[q++] = *p;
            quoted[q++] = L'\'';
            quoted[q] = 0;
            _snwprintf(text, countof(text), L"%ls %ls\nexec %ls", quoted, r->args, shell);
        }
        break;
    default:
        return false;
    }
    text[countof(text) - 1] = 0;
    wcscpy(o->app, shell);
    o->console = true;
    return win_arg_append(o->cmdline, cap, &n, shell) && win_arg_append(o->cmdline, cap, &n, L"-c") && win_arg_append(o->cmdline, cap, &n, text);
}
#endif

static void win_error(wchar_t *err, int cap, const wchar_t *what, uint32_t code) {
    char text[512 * 3];
    wchar_t msg[512] = L"";
    if (plat_error_text(code, text, (int)sizeof text) > 0) w_from_u8(msg, countof(msg), text, -1);
    _snwprintf(err, (size_t)cap, L"%ls: %ls", what, msg[0] ? msg : L"failed");
    err[cap - 1] = 0;
}

bool addr_open(const wchar_t *path, wchar_t *err, int err_cap) {
    wchar_t dir[ADDR_MAX];
    bool has_dir = plat_has_root(path);
    if (has_dir) has_dir = path_parent(path, dir, countof(dir));
    if (plat_launch_open(path, has_dir ? dir : NULL)) return true;
    if (err) win_error(err, err_cap, L"Couldn't open", plat_last_error());
    return false;
}

bool addr_run(const AddrResult *r, const wchar_t *cwd, wchar_t *err, int err_cap) {
    if (r->kind == ADDR_FILE || r->kind == ADDR_SHELL) return addr_open(r->path, err, err_cap);
    AddrLaunch l;
    if (!addr_build(r, cwd, &l)) {
        if (err) {
            _snwprintf(err, (size_t)err_cap, L"%ls",
                       r->needs_folder ? L"This location has no working folder. Open a folder first."
                                       : L"Nothing to run");
            err[err_cap - 1] = 0;
        }
        return false;
    }
    PlatProcSpec spec = { .exe = l.app, .cmdline = l.cmdline, .cwd = l.workdir,
                          .flags = PLAT_PROC_UNICODE_ENV | (l.console ? PLAT_PROC_NEW_CONSOLE : 0) };
#ifdef _WIN32
    bool program = r->kind == ADDR_EXEC && !r->script;
    PlatProc *p = program && !is_image(r->path) ? NULL : plat_proc_start(&spec);
    /* 740: ERROR_ELEVATION_REQUIRED. The shell asks for the rights (UAC). */
    if (!p && program && (!is_image(r->path) || plat_last_error() == 740u)) {
        wchar_t args[ADDR_MAX];
        if (plat_proc_shell(r->path, program_args(r, args, countof(args)), l.workdir)) return true;
    }
#else
    PlatProc *p = plat_proc_start(&spec);
#endif
    if (!p) {
        if (err) win_error(err, err_cap, L"Couldn't start", plat_last_error());
        return false;
    }
    plat_proc_free(p);
    return true;
}

int addr_suggest(const wchar_t *text, const wchar_t *cwd, wchar_t out[][ADDR_MAX], int max) {
    wchar_t t[ADDR_MAX];
    trim_copy(t, countof(t), text);
    if (!t[0] || t[0] == L'>' || t[0] == L'"') return 0;
    for (wchar_t *p = t; *p; p++) if (*p == L'/') *p = PLAT_SEP;
    wchar_t *slash = wcsrchr(t, PLAT_SEP);
    if (!slash) return 0;   /* a bare word is a command or a name: no folder list */
    wchar_t prefix[PLAT_PATH_MAX];
    wcsncpy(prefix, slash + 1, countof(prefix) - 1);
    prefix[countof(prefix) - 1] = 0;
    slash[1] = 0;
    wchar_t parent[ADDR_MAX];
    if (!resolve_path(t, cwd, parent, countof(parent))) return 0;
    if (path_is_unc(parent) && path_is_root(parent) && !wcschr(parent + 2, PLAT_SEP)) return 0;   /* "\\server": no shares list */
    wchar_t pattern[ADDR_MAX + PLAT_PATH_MAX], api[ADDR_MAX + 8];
    path_for_api(api, countof(api), parent);
    if (!path_join(pattern, countof(pattern), api, prefix)) return 0;
    wcscat(pattern, L"*");
    PlatDir *f = plat_dir_open(pattern, PLAT_DIR_PATTERN);
    if (!f) return 0;
    int n = 0;
    PlatDirEntry fd;
    for (bool more = plat_dir_next(f, &fd); more; more = n < max && plat_dir_next(f, &fd)) {
        if (!(fd.attrs & PLAT_ATTR_DIRECTORY) || ((fd.attrs & PLAT_ATTR_HIDDEN) && prefix[0] != L'.')) continue;
        if (wcscmp(fd.name, L".") == 0 || wcscmp(fd.name, L"..") == 0) continue;
        if (path_join(out[n], ADDR_MAX, parent, fd.name)) n++;
    }
    plat_dir_close(f);
    return n;
}
