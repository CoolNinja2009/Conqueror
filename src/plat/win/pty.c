/* pty.c: a program in a pseudo console on Windows (plat_pty.h). The ConPTY functions are loaded from kernel32 at
 * run time, so Conqueror still starts on a Windows without them (plat_pty_supported is then false). */
#include "win.h"
#include "../plat_pty.h"

#include <stdlib.h>

#ifndef PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE
#define PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE 0x00020016
#endif

typedef HRESULT (WINAPI *CreatePcFn)(COORD size, HANDLE input, HANDLE output, DWORD flags, void **pc);
typedef HRESULT (WINAPI *ResizePcFn)(void *pc, COORD size);
typedef void (WINAPI *ClosePcFn)(void *pc);

static CreatePcFn create_pc;
static ResizePcFn resize_pc;
static ClosePcFn close_pc;

struct PlatPty {
    void *pc;
    HANDLE in_write;      /* the input of the program: we write */
    HANDLE out_read;      /* the output of the console: we read */
    HANDLE process, job;
    DWORD pid;
    volatile LONG closed;
};

static bool load(void) {
    static volatile LONG done;
    if (!InterlockedCompareExchange(&done, 1, 0)) {
        HMODULE k = GetModuleHandleW(L"kernel32.dll");
        if (k) {
            create_pc = (CreatePcFn)(void (*)(void))GetProcAddress(k, "CreatePseudoConsole");
            resize_pc = (ResizePcFn)(void (*)(void))GetProcAddress(k, "ResizePseudoConsole");
            close_pc = (ClosePcFn)(void (*)(void))GetProcAddress(k, "ClosePseudoConsole");
        }
    }
    return create_pc && resize_pc && close_pc;
}

bool plat_pty_supported(void) { return load(); }

static COORD size_of(int cols, int rows) {
    COORD c;
    c.X = (SHORT)(cols < 1 ? 1 : cols > 32767 ? 32767 : cols);
    c.Y = (SHORT)(rows < 1 ? 1 : rows > 32767 ? 32767 : rows);
    return c;
}

PlatPty *plat_pty_start(const PlatChar *cmdline, const PlatChar *cwd, int cols, int rows) {
    if (!load()) { SetLastError(ERROR_CALL_NOT_IMPLEMENTED); return NULL; }
    PlatPty *p = calloc(1, sizeof *p);
    size_t len = wcslen(cmdline);
    wchar_t *cmd = malloc((len + 1) * sizeof *cmd);
    HANDLE in_read = NULL, out_write = NULL;
    LPPROC_THREAD_ATTRIBUTE_LIST attrs = NULL;
    DWORD err = ERROR_OUTOFMEMORY;
    if (!p || !cmd) goto fail;
    memcpy(cmd, cmdline, (len + 1) * sizeof *cmd);
    if (!CreatePipe(&in_read, &p->in_write, NULL, 0) || !CreatePipe(&p->out_read, &out_write, NULL, 0)) {
        err = GetLastError();
        goto fail;
    }
    HRESULT hr = create_pc(size_of(cols, rows), in_read, out_write, 0, &p->pc);
    /* the console keeps its own copies of these two ends */
    CloseHandle(in_read);
    CloseHandle(out_write);
    in_read = out_write = NULL;
    if (FAILED(hr)) { p->pc = NULL; err = (DWORD)hr; goto fail; }

    SIZE_T bytes = 0;
    InitializeProcThreadAttributeList(NULL, 1, 0, &bytes);
    attrs = malloc(bytes);
    if (!attrs || !InitializeProcThreadAttributeList(attrs, 1, 0, &bytes)) { err = GetLastError(); free(attrs); attrs = NULL; goto fail; }
    if (!UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE, p->pc, sizeof p->pc, NULL, NULL)) {
        err = GetLastError();
        goto fail;
    }
    /* A job ends the program and everything it starts when the pane closes (and when Conqueror ends). */
    p->job = CreateJobObjectW(NULL, NULL);
    if (p->job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION li = { 0 };
        li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(p->job, JobObjectExtendedLimitInformation, &li, sizeof li);
    }
    STARTUPINFOEXW si;
    ZeroMemory(&si, sizeof si);
    si.StartupInfo.cb = sizeof si;
    /* No standard handles of this process: the program gets the pseudo console's. */
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.lpAttributeList = attrs;
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(NULL, cmd, NULL, NULL, FALSE,
                        EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT | CREATE_SUSPENDED, NULL,
                        cwd && cwd[0] ? cwd : NULL, &si.StartupInfo, &pi)) {
        err = GetLastError();
        goto fail;
    }
    if (p->job) AssignProcessToJobObject(p->job, pi.hProcess);
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    p->process = pi.hProcess;
    p->pid = pi.dwProcessId;
    DeleteProcThreadAttributeList(attrs);
    free(attrs);
    free(cmd);
    return p;

fail:
    if (attrs) { DeleteProcThreadAttributeList(attrs); free(attrs); }
    if (in_read) CloseHandle(in_read);
    if (out_write) CloseHandle(out_write);
    if (p) {
        if (p->pc) close_pc(p->pc);
        if (p->in_write) CloseHandle(p->in_write);
        if (p->out_read) CloseHandle(p->out_read);
        if (p->job) CloseHandle(p->job);
        free(p);
    }
    free(cmd);
    SetLastError(err);
    return NULL;
}

int plat_pty_read(PlatPty *p, void *buf, int cap) {
    DWORD got = 0;
    if (!p || cap <= 0) return -1;
    if (!ReadFile(p->out_read, buf, (DWORD)cap, &got, NULL)) {
        DWORD e = GetLastError();
        return e == ERROR_BROKEN_PIPE || e == ERROR_NO_DATA || e == ERROR_OPERATION_ABORTED ? 0 : -1;
    }
    return (int)got;
}

bool plat_pty_write(PlatPty *p, const void *data, int n) {
    if (!p || InterlockedCompareExchange(&p->closed, 0, 0)) return false;
    const char *s = data;
    while (n > 0) {
        DWORD put = 0;
        if (!WriteFile(p->in_write, s, (DWORD)n, &put, NULL)) return false;
        s += put;
        n -= (int)put;
    }
    return true;
}

bool plat_pty_resize(PlatPty *p, int cols, int rows) {
    if (!p || InterlockedCompareExchange(&p->closed, 0, 0)) return false;
    return SUCCEEDED(resize_pc(p->pc, size_of(cols, rows)));
}

bool plat_pty_exited(PlatPty *p, uint32_t *code) {
    if (!p || WaitForSingleObject(p->process, 0) != WAIT_OBJECT_0) return false;
    DWORD c = 0;
    GetExitCodeProcess(p->process, &c);
    if (code) *code = c;
    return true;
}

uint32_t plat_pty_pid(PlatPty *p) { return p ? p->pid : 0; }

void plat_pty_close(PlatPty *p) {
    if (!p || InterlockedExchange(&p->closed, 1)) return;
    if (p->job) TerminateJobObject(p->job, 1);
    else TerminateProcess(p->process, 1);
    /* The console ends, and the output pipe breaks: the reading thread gets 0. On older Windows this waits until
     * the reading thread took the last output. */
    close_pc(p->pc);
    p->pc = NULL;
    CloseHandle(p->in_write);
    p->in_write = NULL;
}

void plat_pty_free(PlatPty *p) {
    if (!p) return;
    plat_pty_close(p);
    if (p->out_read) CloseHandle(p->out_read);
    if (p->process) CloseHandle(p->process);
    if (p->job) CloseHandle(p->job);
    free(p);
}
