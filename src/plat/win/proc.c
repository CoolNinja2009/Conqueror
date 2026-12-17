/* proc.c: processes, pipes, libraries, the environment and the registry on Windows (plat_proc.h). */
#include "win.h"

#include <shellapi.h>
#include <stdlib.h>
#include <string.h>

/* ---- processes ----------------------------------------------------------------------------------------------- */

PlatProc *plat_proc_start(const PlatProcSpec *spec) {
    PlatProc *p = calloc(1, sizeof *p);
    if (!p) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return NULL; }
    DWORD flags = 0;
    if (spec->flags & PLAT_PROC_NO_WINDOW) flags |= CREATE_NO_WINDOW;
    if (spec->flags & PLAT_PROC_NEW_CONSOLE) flags |= CREATE_NEW_CONSOLE;
    if (spec->flags & PLAT_PROC_LOW_PRIORITY) flags |= BELOW_NORMAL_PRIORITY_CLASS;
    if (spec->flags & PLAT_PROC_UNICODE_ENV) flags |= CREATE_UNICODE_ENVIRONMENT;
    bool kill = (spec->flags & PLAT_PROC_KILL_ON_CLOSE) != 0;
    bool suspend = kill || (spec->flags & PLAT_PROC_SUSPENDED);   /* into the job before it runs */
    if (suspend) flags |= CREATE_SUSPENDED;

    if (kill) {
        p->job = CreateJobObjectW(NULL, NULL);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION lim = {0};
        lim.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!p->job || !SetInformationJobObject(p->job, JobObjectExtendedLimitInformation, &lim, sizeof lim)) {
            DWORD err = GetLastError();
            if (p->job) CloseHandle(p->job);
            free(p);
            SetLastError(err);
            return NULL;
        }
    }

    STARTUPINFOW si = { sizeof si };
    BOOL inherit = FALSE;
    if (spec->flags & PLAT_PROC_INHERIT) {
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = spec->std_in ? spec->std_in->h : NULL;
        si.hStdOutput = spec->std_out ? spec->std_out->h : NULL;
        si.hStdError = spec->std_err ? spec->std_err->h : NULL;
        if (si.hStdInput) SetHandleInformation(si.hStdInput, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
        if (si.hStdOutput) SetHandleInformation(si.hStdOutput, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
        if (si.hStdError) SetHandleInformation(si.hStdError, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
        inherit = TRUE;
    }
    PROCESS_INFORMATION pi = {0};
    if (!CreateProcessW(spec->exe, spec->cmdline, NULL, NULL, inherit, flags, (void *)spec->env, spec->cwd, &si, &pi)) {
        DWORD err = GetLastError();
        if (p->job) CloseHandle(p->job);
        free(p);
        SetLastError(err);
        return NULL;
    }
    p->h = pi.hProcess;
    p->thread = pi.hThread;
    p->pid = pi.dwProcessId;
    if (kill) {
        if (!AssignProcessToJobObject(p->job, p->h)) {   /* Conqueror's own job may forbid it: still end it on free */
            CloseHandle(p->job);
            p->job = NULL;
        }
    }
    if (suspend && !(spec->flags & PLAT_PROC_SUSPENDED)) ResumeThread(p->thread);
    return p;
}

void plat_proc_resume(PlatProc *p) { if (p && p->thread) ResumeThread(p->thread); }

bool plat_proc_exit_code(PlatProc *p, uint32_t *code) {
    DWORD c = 0;
    if (!p || !GetExitCodeProcess(p->h, &c) || c == STILL_ACTIVE) return false;
    if (code) *code = c;
    return true;
}

void plat_proc_kill(PlatProc *p, uint32_t code) {
    if (!p) return;
    if (p->job) TerminateJobObject(p->job, code);
    else TerminateProcess(p->h, code);
}

uint32_t plat_proc_id(PlatProc *p) { return p ? p->pid : 0; }

void plat_proc_free(PlatProc *p) {
    if (!p) return;
    if (p->job) CloseHandle(p->job);   /* kill on close: this ends the process */
    if (p->thread) CloseHandle(p->thread);
    CloseHandle(p->h);
    free(p);
}

void plat_proc_allow_foreground(uint32_t pid) { AllowSetForegroundWindow(pid); }

bool plat_pipe(PlatFile **read_end, PlatFile **write_end, uint32_t size, bool inherit_read, bool inherit_write) {
    /* both ends start not inheritable: a process that another thread starts must not get a host end */
    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, FALSE };
    HANDLE r, w;
    *read_end = *write_end = NULL;
    if (!CreatePipe(&r, &w, &sa, size)) return false;
    if (inherit_read) SetHandleInformation(r, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    if (inherit_write) SetHandleInformation(w, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    *read_end = win_file(r);
    *write_end = win_file(w);
    if (!*read_end || !*write_end) {
        plat_file_close(*read_end);
        plat_file_close(*write_end);
        *read_end = *write_end = NULL;
        return false;
    }
    return true;
}

bool plat_pipe_available(PlatFile *read_end, uint32_t *bytes) {
    DWORD n = 0;
    if (!read_end || !PeekNamedPipe(read_end->h, NULL, 0, NULL, &n, NULL)) return false;
    *bytes = n;
    return true;
}

bool plat_file_set_inherit(PlatFile *f, bool inherit) {
    return f && SetHandleInformation(f->h, HANDLE_FLAG_INHERIT, inherit ? HANDLE_FLAG_INHERIT : 0);
}

/* ---- loaded libraries ---------------------------------------------------------------------------------------- */

PlatLib *plat_lib_open(const PlatChar *path, uint32_t flags) {
    DWORD f = 0;
    if (flags & PLAT_LIB_DLL_DIR) f |= LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR;
    if (flags & PLAT_LIB_DEFAULT) f |= LOAD_LIBRARY_SEARCH_DEFAULT_DIRS;
    if (flags & PLAT_LIB_SYSTEM) f |= LOAD_LIBRARY_SEARCH_SYSTEM32;
    return (PlatLib *)LoadLibraryExW(path, NULL, f);
}

void *plat_lib_symbol(PlatLib *lib, const char *name) {
    return lib ? (void *)GetProcAddress((HMODULE)lib, name) : NULL;
}

void plat_lib_close(PlatLib *lib) { if (lib) FreeLibrary((HMODULE)lib); }
void plat_lib_safe_search(void) { SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32); }

/* ---- the program and its environment ------------------------------------------------------------------------- */

static int fit(DWORD n, PlatChar *out, int cap) {
    if (!n || n >= (DWORD)cap) { if (cap > 0) out[0] = 0; return 0; }
    return (int)n;
}

int plat_exe_path(PlatChar *out, int cap) { return fit(GetModuleFileNameW(NULL, out, (DWORD)cap), out, cap); }
int plat_temp_dir(PlatChar *out, int cap) { return fit(GetTempPathW((DWORD)cap, out), out, cap); }
int plat_system_dir(PlatChar *out, int cap) { return fit(GetSystemDirectoryW(out, (UINT)cap), out, cap); }
int plat_os_dir(PlatChar *out, int cap) { return fit(GetWindowsDirectoryW(out, (UINT)cap), out, cap); }
int plat_env_get(const PlatChar *name, PlatChar *out, int cap) {
    return fit(GetEnvironmentVariableW(name, out, (DWORD)cap), out, cap);
}
bool plat_env_set(const PlatChar *name, const PlatChar *value) { return SetEnvironmentVariableW(name, value) != 0; }

int plat_env_expand(const PlatChar *text, PlatChar *out, int cap) {
    DWORD n = ExpandEnvironmentStringsW(text, out, (DWORD)cap);   /* counts the NUL */
    if (!n || n > (DWORD)cap) { if (cap > 0) out[0] = 0; return 0; }
    return (int)n - 1;
}

PlatChar *plat_env_block(void) { return GetEnvironmentStringsW(); }
void plat_env_block_free(PlatChar *block) { if (block) FreeEnvironmentStringsW(block); }

int plat_search_path(const PlatChar *dir, const PlatChar *name, const PlatChar *ext, PlatChar *out, int cap) {
    return fit(SearchPathW(dir, name, ext, (DWORD)cap, out, NULL), out, cap);
}

int plat_cpu_count(void) {
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    return si.dwNumberOfProcessors ? (int)si.dwNumberOfProcessors : 1;
}

PlatChar **plat_args(int *argc) {
    *argc = 0;
    return CommandLineToArgvW(GetCommandLineW(), argc);
}
void plat_args_free(PlatChar **argv) { if (argv) LocalFree(argv); }

/* ---- the registry -------------------------------------------------------------------------------------------- */

static HKEY root_key(PlatRegRoot r) {
    return r == PLAT_REG_MACHINE ? HKEY_LOCAL_MACHINE : r == PLAT_REG_CLASSES ? HKEY_CLASSES_ROOT : HKEY_CURRENT_USER;
}

bool plat_reg_string(PlatRegRoot root, const PlatChar *key, const PlatChar *value, bool expand, PlatChar *out, int cap) {
    if (cap <= 0) return false;
    DWORD size = (DWORD)cap * sizeof(wchar_t);
    DWORD flags = RRF_RT_REG_SZ | (expand ? RRF_RT_REG_EXPAND_SZ : RRF_RT_REG_EXPAND_SZ | RRF_NOEXPAND);
    if (RegGetValueW(root_key(root), key, value, flags, NULL, out, &size) != ERROR_SUCCESS) { out[0] = 0; return false; }
    out[cap - 1] = 0;
    return true;
}

bool plat_reg_dword(PlatRegRoot root, const PlatChar *key, const PlatChar *value, uint32_t *out) {
    DWORD v = 0, size = sizeof v;
    if (RegGetValueW(root_key(root), key, value, RRF_RT_REG_DWORD, NULL, &v, &size) != ERROR_SUCCESS) return false;
    *out = v;
    return true;
}

bool plat_reg_key_exists(PlatRegRoot root, const PlatChar *key) {
    HKEY k;
    if (RegOpenKeyExW(root_key(root), key, 0, KEY_READ, &k) != ERROR_SUCCESS) return false;
    RegCloseKey(k);
    return true;
}

bool plat_reg_subkeys(PlatRegRoot root, const PlatChar *key, PlatRegKeyFn fn, void *user) {
    HKEY k;
    if (RegOpenKeyExW(root_key(root), key, 0, KEY_READ, &k) != ERROR_SUCCESS) return false;
    wchar_t name[256];
    for (DWORD i = 0;; i++) {
        DWORD nl = 256;
        if (RegEnumKeyExW(k, i, name, &nl, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
        if (!fn(name, user)) break;
    }
    RegCloseKey(k);
    return true;
}

bool plat_reg_values(PlatRegRoot root, const PlatChar *key, PlatRegValueFn fn, void *user) {
    HKEY k;
    if (RegOpenKeyExW(root_key(root), key, 0, KEY_READ, &k) != ERROR_SUCCESS) return false;
    wchar_t name[256], data[1024];
    for (DWORD i = 0;; i++) {
        DWORD nl = 256, dl = sizeof data - sizeof(wchar_t), type = 0;
        LSTATUS r = RegEnumValueW(k, i, name, &nl, NULL, &type, (BYTE *)data, &dl);
        if (r == ERROR_MORE_DATA) continue;
        if (r != ERROR_SUCCESS) break;
        if (type != REG_SZ && type != REG_EXPAND_SZ) continue;
        data[dl / sizeof(wchar_t)] = 0;
        if (!fn(name, data, user)) break;
    }
    RegCloseKey(k);
    return true;
}
