/* launch.c: open items and start helper programs on Windows (plat_launch.h). */
#include "win.h"
#include "../plat_launch.h"

#include <shellapi.h>
#include <stdlib.h>

bool plat_launch_open(const PlatChar *path, const PlatChar *dir) {
    SHELLEXECUTEINFOW sei = { sizeof sei };
    sei.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    sei.lpFile = path;
    sei.lpDirectory = dir;
    sei.nShow = SW_SHOWNORMAL;
    return ShellExecuteExW(&sei) != 0;
}

bool plat_launch_edit(const PlatChar *path) {
    if (plat_launch_open(path, NULL)) return true;
    WCHAR args[PLAT_PATH_MAX + 2];
    if (_snwprintf_s(args, PLAT_PATH_MAX + 2, _TRUNCATE, L"\"%ls\"", path) < 0) return false;
    SHELLEXECUTEINFOW sei = { .cbSize = sizeof sei, .fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI, .lpFile = L"notepad.exe", .lpParameters = args,
                              .nShow = SW_SHOWNORMAL };
    return ShellExecuteExW(&sei) != 0;
}

bool plat_power_off(void) {
    HANDLE t;
    TOKEN_PRIVILEGES p = { .PrivilegeCount = 1 };
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &t)) return false;
    p.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    if (LookupPrivilegeValueW(NULL, L"SeShutdownPrivilege", &p.Privileges[0].Luid)) AdjustTokenPrivileges(t, FALSE, &p, 0, NULL, NULL);
    CloseHandle(t);
    return ExitWindowsEx(EWX_POWEROFF, SHTDN_REASON_MAJOR_APPLICATION | SHTDN_REASON_FLAG_PLANNED) != 0;
}

bool plat_launch_in_terminal(const PlatChar *program) { (void)program; return false; }

PlatProc *plat_launch_helper(const PlatProcSpec *spec, bool *create_failed) {
    *create_failed = false;
    PlatProc *p = calloc(1, sizeof *p);
    if (!p) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return NULL; }
    DWORD flags = EXTENDED_STARTUPINFO_PRESENT;
    if (spec->flags & PLAT_PROC_NO_WINDOW) flags |= CREATE_NO_WINDOW;
    if (spec->flags & PLAT_PROC_NEW_CONSOLE) flags |= CREATE_NEW_CONSOLE;
    if (spec->flags & PLAT_PROC_LOW_PRIORITY) flags |= BELOW_NORMAL_PRIORITY_CLASS;
    if (spec->flags & PLAT_PROC_UNICODE_ENV) flags |= CREATE_UNICODE_ENVIRONMENT;
    bool kill = (spec->flags & PLAT_PROC_KILL_ON_CLOSE) != 0;
    bool suspend = kill || (spec->flags & PLAT_PROC_SUSPENDED);   /* into the job before it runs */
    if (suspend) flags |= CREATE_SUSPENDED;

    /* Only the std handles and spec->keep reach the child. */
    HANDLE std[3] = { spec->std_in ? spec->std_in->h : NULL, spec->std_out ? spec->std_out->h : NULL,
                      spec->std_err ? spec->std_err->h : NULL };
    HANDLE inherit[4];
    int count = 0;
    for (int i = 0; i < 3; i++) {
        if (!std[i] || (i == 2 && std[2] == std[1])) continue;   /* the list must not have a handle twice */
        SetHandleInformation(std[i], HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
        inherit[count++] = std[i];
    }
    if (spec->keep) {
        SetHandleInformation(spec->keep->h, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
        inherit[count++] = spec->keep->h;
    }
    LPPROC_THREAD_ATTRIBUTE_LIST attrs = NULL;
    SIZE_T asz = 0;
    InitializeProcThreadAttributeList(NULL, 1, 0, &asz);
    attrs = malloc(asz);
    bool ok = attrs && InitializeProcThreadAttributeList(attrs, 1, 0, &asz);
    bool listed = ok;
    ok = ok && count && UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit,
                                                    sizeof(HANDLE) * (size_t)count, NULL, NULL);
    if (ok && kill) {
        p->job = CreateJobObjectW(NULL, NULL);
        if (p->job) {
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION li = { 0 };
            li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            SetInformationJobObject(p->job, JobObjectExtendedLimitInformation, &li, sizeof li);
        }
        ok = p->job != NULL;
    }
    PROCESS_INFORMATION pi = { 0 };
    if (ok) {
        STARTUPINFOEXW si = { 0 };
        si.StartupInfo.cb = sizeof si;
        si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        si.StartupInfo.hStdInput = std[0];
        si.StartupInfo.hStdOutput = std[1];
        si.StartupInfo.hStdError = std[2];
        si.lpAttributeList = attrs;
        ok = CreateProcessW(spec->exe, spec->cmdline, NULL, NULL, TRUE, flags, (void *)spec->env, spec->cwd,
                            &si.StartupInfo, &pi) != 0;
        *create_failed = !ok;
    } else if (!attrs) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
    }
    DWORD err = GetLastError();
    if (listed) DeleteProcThreadAttributeList(attrs);
    free(attrs);
    if (!ok) {
        if (p->job) CloseHandle(p->job);
        free(p);
        SetLastError(err);
        return NULL;
    }
    p->h = pi.hProcess;
    p->thread = pi.hThread;
    p->pid = pi.dwProcessId;
    if (kill && !AssignProcessToJobObject(p->job, p->h)) {   /* Conqueror's own job may forbid it: plat_proc_kill
                                                                 still ends the process */
        CloseHandle(p->job);
        p->job = NULL;
    }
    if (suspend && !(spec->flags & PLAT_PROC_SUSPENDED)) ResumeThread(p->thread);
    return p;
}

static bool winget(const wchar_t *verb, PlatTool tool, PlatChar *out, int cap) {
    static const wchar_t *const id[] = { L"shinchiro.mpv", L"VideoLAN.VLC", L"aria2.aria2", L"yt-dlp.yt-dlp" };
    int n = _snwprintf(out, (size_t)cap, L"winget.exe %ls --exact --id %ls --source winget", verb, id[tool]);
    return n > 0 && n < cap;
}

bool plat_launch_install_command(PlatTool tool, PlatChar *out, int cap) { return winget(L"install", tool, out, cap); }
bool plat_launch_update_command(PlatTool tool, PlatChar *out, int cap) { return winget(L"upgrade", tool, out, cap); }
