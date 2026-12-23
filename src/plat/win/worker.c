/* worker.c: a helper process with two private pipe ends on Windows (plat_worker.h). Only the two child ends are
 * inheritable, and PROC_THREAD_ATTRIBUTE_HANDLE_LIST gives the child only those two. The child starts suspended,
 * goes into a job object with KILL_ON_JOB_CLOSE and DIE_ON_UNHANDLED_EXCEPTION, and then runs. */
#include "win.h"

#include <stdlib.h>
#include <string.h>

#include "../plat_worker.h"

uint64_t plat_worker_pipe_id(PlatFile *child_end) {
    return child_end ? (uint64_t)(uintptr_t)child_end->h : 0;
}

PlatFile *plat_worker_pipe_open(uint64_t id) { return win_file((HANDLE)(uintptr_t)id); }

PlatProc *plat_worker_start(const PlatChar *exe, PlatChar *cmdline, PlatFile *child_in, PlatFile *child_out) {
    if (!child_in || !child_out) { SetLastError(ERROR_INVALID_HANDLE); return NULL; }
    PlatProc *p = calloc(1, sizeof *p);
    if (!p) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return NULL; }
    bool ok = SetHandleInformation(child_in->h, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT) &&
              SetHandleInformation(child_out->h, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    HANDLE list[2] = { child_in->h, child_out->h };
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(NULL, 1, 0, &size);
    LPPROC_THREAD_ATTRIBUTE_LIST attrs = ok ? malloc(size) : NULL;
    ok = attrs && InitializeProcThreadAttributeList(attrs, 1, 0, &size) &&
         UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, list, sizeof list, NULL, NULL);
    p->job = ok ? CreateJobObjectW(NULL, NULL) : NULL;
    if (p->job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION li;
        memset(&li, 0, sizeof li);
        li.BasicLimitInformation.LimitFlags =
            JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION;
        ok = SetInformationJobObject(p->job, JobObjectExtendedLimitInformation, &li, sizeof li) != 0;
    } else ok = false;
    if (ok) {
        STARTUPINFOEXW si;
        memset(&si, 0, sizeof si);
        si.StartupInfo.cb = sizeof si;
        si.lpAttributeList = attrs;
        PROCESS_INFORMATION pi;
        ok = CreateProcessW(exe, cmdline, NULL, NULL, TRUE,
                            EXTENDED_STARTUPINFO_PRESENT | CREATE_SUSPENDED | CREATE_NO_WINDOW, NULL, NULL,
                            &si.StartupInfo, &pi) != 0;
        if (ok) {
            if (!AssignProcessToJobObject(p->job, pi.hProcess)) {
                TerminateProcess(pi.hProcess, 1);
                ok = false;
            } else ResumeThread(pi.hThread);
            CloseHandle(pi.hThread);
            if (ok) {
                p->h = pi.hProcess;
                p->pid = pi.dwProcessId;
            } else CloseHandle(pi.hProcess);
        }
    }
    DWORD err = GetLastError();
    if (attrs) {
        DeleteProcThreadAttributeList(attrs);
        free(attrs);
    }
    if (!ok) {
        if (p->job) CloseHandle(p->job);
        free(p);
        SetLastError(err ? err : ERROR_GEN_FAILURE);
        return NULL;
    }
    return p;
}

bool plat_worker_limit(uint64_t memory) {
    HANDLE job = CreateJobObjectW(NULL, NULL);   /* inside the job of the host. The handle stays open */
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION li;
    memset(&li, 0, sizeof li);
    li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_PROCESS_MEMORY | JOB_OBJECT_LIMIT_ACTIVE_PROCESS;
    li.BasicLimitInformation.ActiveProcessLimit = 1;
    li.ProcessMemoryLimit = (SIZE_T)memory;
    if (job && SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof li) &&
        AssignProcessToJobObject(job, GetCurrentProcess())) return true;
    if (job) CloseHandle(job);
    return false;
}
