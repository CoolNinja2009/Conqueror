/* proc.c: processes, pipes, libraries, the environment and the registry on Windows (plat_proc.h). */
#include "win.h"

#include <shellapi.h>
#include <stddef.h>
#include <tlhelp32.h>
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
    /* the wait, not the code: Windows sets the code at the start of the end of a process, and the last flush of its output can come after that */
    if (!p || WaitForSingleObject(p->h, 0) != WAIT_OBJECT_0 || !GetExitCodeProcess(p->h, &c)) return false;
    if (code) *code = c;
    return true;
}

bool plat_proc_shell(const PlatChar *exe, const PlatChar *args, const PlatChar *cwd) {
    SHELLEXECUTEINFOW sei = { sizeof sei };
    sei.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    sei.lpFile = exe;
    sei.lpParameters = args && args[0] ? args : NULL;
    sei.lpDirectory = cwd;
    sei.nShow = SW_SHOWNORMAL;
    return ShellExecuteExW(&sei) || GetLastError() == ERROR_CANCELLED;
}

void plat_proc_kill(PlatProc *p, uint32_t code) {
    if (!p) return;
    if (p->job) TerminateJobObject(p->job, code);
    else TerminateProcess(p->h, code);
}

/* A process of the tree: its id, its creation time and an open handle. The handle keeps the id from reuse while the
 * walk runs. */
typedef struct TreeNode { DWORD pid; uint64_t created; HANDLE h; } TreeNode;

static uint64_t created_of(HANDLE h) {
    FILETIME c, e, k, u;
    return GetProcessTimes(h, &c, &e, &k, &u) ? win_ft(c) : 0;
}

static int tree_find(const TreeNode *n, int count, DWORD pid) {
    for (int i = 0; i < count; i++)
        if (n[i].pid == pid) return i;
    return -1;
}

/* Ends root (pid) and its descendants. Each round reads a snapshot of all processes, adds each process whose parent
 * is in the tree, and kills the new ones, the deepest first. A process must not be older than its parent: the
 * creation time has the resolution of the system clock, so the same time is accepted. The next round finds the
 * processes that started during the kill. */
static void kill_tree(HANDLE root, DWORD pid, UINT code) {
    DWORD self = GetCurrentProcessId();
    int cap = 64, count = 1;
    TreeNode *n = malloc(cap * sizeof *n);
    uint64_t root_created = created_of(root);
    if (!n || !root_created) {
        free(n);
        TerminateProcess(root, code);
        return;
    }
    n[0] = (TreeNode){ pid, root_created, NULL };
    for (int round = 0; round < 8; round++) {
        int first = count;
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap != INVALID_HANDLE_VALUE) {
            /* more than one pass: a child can come before its parent in the snapshot */
            for (bool grew = true; grew;) {
                grew = false;
                PROCESSENTRY32W e = { sizeof e };
                for (BOOL ok = Process32FirstW(snap, &e); ok; ok = Process32NextW(snap, &e)) {
                    DWORD id = e.th32ProcessID;
                    if (!id || id == self || tree_find(n, count, id) >= 0) continue;
                    int parent = tree_find(n, count, e.th32ParentProcessID);
                    if (parent < 0) continue;
                    HANDLE h = OpenProcess(PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, id);
                    if (!h) continue;
                    uint64_t c = created_of(h);
                    if (!c || c < n[parent].created) { CloseHandle(h); continue; }   /* a reused id */
                    if (count == cap) {
                        TreeNode *more = realloc(n, (size_t)cap * 2 * sizeof *n);
                        if (!more) { CloseHandle(h); continue; }
                        n = more;
                        cap *= 2;
                    }
                    n[count++] = (TreeNode){ id, c, h };
                    grew = true;
                }
            }
            CloseHandle(snap);
        }
        /* the nodes are in the order of the walk, so the deepest come last */
        for (int i = count - 1; i >= first; i--) TerminateProcess(n[i].h, code);
        if (round == 0) TerminateProcess(root, code);
        else if (count == first) break;
    }
    for (int i = 1; i < count; i++) CloseHandle(n[i].h);
    free(n);
}

void plat_proc_kill_tree(PlatProc *p, uint32_t code) {
    if (!p) return;
    if (p->job) TerminateJobObject(p->job, code);
    kill_tree(p->h, p->pid, code);
}

bool plat_proc_kill_tree_id(uint32_t pid, uint32_t code) {
    if (!pid || pid == GetCurrentProcessId()) return false;
    HANDLE h = OpenProcess(PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return false;
    kill_tree(h, pid, code);
    CloseHandle(h);
    return true;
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

bool plat_proc_runs_in(const PlatChar *dir) {
    size_t k = wcslen(dir);
    while (k && dir[k - 1] == L'\\') k--;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (!k || snap == INVALID_HANDLE_VALUE) return false;
    bool found = false;
    wchar_t *path = malloc(32768 * sizeof *path);
    PROCESSENTRY32W e = { sizeof e };
    for (BOOL ok = path && Process32FirstW(snap, &e); ok && !found; ok = Process32NextW(snap, &e)) {
        HANDLE h = e.th32ProcessID ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, e.th32ProcessID) : NULL;
        if (!h) continue;
        DWORD n = 32768;
        found = QueryFullProcessImageNameW(h, 0, path, &n) && n > k && path[k] == L'\\' && !_wcsnicmp(path, dir, k);
        CloseHandle(h);
    }
    free(path);
    CloseHandle(snap);
    return found;
}

bool plat_proc_runs(const PlatChar *exe) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    bool found = false;
    wchar_t *path = malloc(32768 * sizeof *path);
    PROCESSENTRY32W e = { sizeof e };
    for (BOOL ok = path && Process32FirstW(snap, &e); ok && !found; ok = Process32NextW(snap, &e)) {
        HANDLE h = e.th32ProcessID ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, e.th32ProcessID) : NULL;
        if (!h) continue;
        DWORD n = 32768;
        found = QueryFullProcessImageNameW(h, 0, path, &n) && !_wcsicmp(path, exe);
        CloseHandle(h);
    }
    free(path);
    CloseHandle(snap);
    return found;
}

/* The waiting spare (win/spare.c) has a window of this class. */
static bool is_spare(DWORD pid) {
    for (HWND w = NULL; (w = FindWindowExW(NULL, w, L"ConquerorSpare", NULL)) != NULL;) {
        DWORD p = 0;
        GetWindowThreadProcessId(w, &p);
        if (p == pid) return true;
    }
    return false;
}

bool plat_proc_other_runs(const PlatChar *exe) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    bool found = false;
    wchar_t *path = malloc(32768 * sizeof *path);
    PROCESSENTRY32W e = { sizeof e };
    for (BOOL ok = path && Process32FirstW(snap, &e); ok && !found; ok = Process32NextW(snap, &e)) {
        DWORD pid = e.th32ProcessID;
        HANDLE h = pid && pid != GetCurrentProcessId() ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : NULL;
        if (!h) continue;
        DWORD n = 32768;
        found = QueryFullProcessImageNameW(h, 0, path, &n) && !_wcsicmp(path, exe) && !is_spare(pid);
        CloseHandle(h);
    }
    free(path);
    CloseHandle(snap);
    return found;
}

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

bool plat_exe_is_console(const PlatChar *path) {
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return false;
    IMAGE_DOS_HEADER dos;
    DWORD got = 0;
    bool console = false;
    if (ReadFile(f, &dos, sizeof dos, &got, NULL) && got == sizeof dos && dos.e_magic == IMAGE_DOS_SIGNATURE &&
        dos.e_lfanew > 0 && dos.e_lfanew < (1 << 20)) {
        /* the signature, the file header, then the optional header: its Subsystem is at the same place in PE32
         * and PE32+ */
        BYTE nt[4 + sizeof(IMAGE_FILE_HEADER) + offsetof(IMAGE_OPTIONAL_HEADER32, Subsystem) + sizeof(WORD)];
        LARGE_INTEGER at = { .QuadPart = dos.e_lfanew };
        if (SetFilePointerEx(f, at, NULL, FILE_BEGIN) && ReadFile(f, nt, sizeof nt, &got, NULL) && got == sizeof nt &&
            !memcmp(nt, "PE\0\0", 4)) {
            WORD sub;
            memcpy(&sub, nt + sizeof nt - sizeof(WORD), sizeof sub);
            console = sub == IMAGE_SUBSYSTEM_WINDOWS_CUI;
        }
    }
    CloseHandle(f);
    return console;
}

int plat_cpu_count(void) {
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    return si.dwNumberOfProcessors ? (int)si.dwNumberOfProcessors : 1;
}

static const wchar_t *args_line;    /* plat_args_set */
PlatChar **plat_args(int *argc) {
    *argc = 0;
    return CommandLineToArgvW(args_line ? args_line : GetCommandLineW(), argc);
}
void plat_args_set(const PlatChar *line) { args_line = line; }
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
