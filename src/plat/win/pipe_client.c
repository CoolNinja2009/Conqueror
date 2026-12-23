/* pipe_client.c: a named pipe client with overlapped I/O and an owner check, and the service manager
 * (plat_pipe_client.h). */
#include "win.h"
#include <aclapi.h>
#include <sddl.h>
#include <stdlib.h>

#include "../plat_pipe_client.h"

struct PlatPipeClient {
    HANDLE pipe;
    HANDLE io_event, write_event, cancel;   /* reads and writes have their own events: one thread may read while
                                               another writes */
};

bool plat_pipe_name(const PlatChar *leaf, PlatChar *out, int cap) {
    return _snwprintf_s(out, (size_t)cap, _TRUNCATE, L"\\\\.\\pipe\\%ls", leaf) > 0;
}

bool plat_service_installed(const PlatChar *name) {
    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    if (!scm) return false;
    SC_HANDLE svc = OpenServiceW(scm, name, SERVICE_QUERY_STATUS);
    if (svc) CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    return svc != NULL;
}

/* ---- the owner check ------------------------------------------------------------------------------------- */

static bool sid_is(PSID sid, WELL_KNOWN_SID_TYPE type) {
    BYTE buf[SECURITY_MAX_SID_SIZE];
    DWORD n = sizeof buf;
    return CreateWellKnownSid(type, NULL, buf, &n) && EqualSid(sid, buf);
}

static bool sid_is_me(PSID sid) {
    HANDLE tok;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return false;
    BYTE buf[256];
    DWORD n = 0;
    bool same = GetTokenInformation(tok, TokenUser, buf, sizeof buf, &n) && EqualSid(sid, ((TOKEN_USER *)buf)->User.Sid);
    CloseHandle(tok);
    return same;
}

/* SYSTEM or Administrators own the service's pipe; anything else may be squatting on the name. Fails closed. */
static bool trusted_owner(HANDLE pipe, bool allow_me) {
    PSID owner = NULL;
    PSECURITY_DESCRIPTOR sd = NULL;
    if (GetSecurityInfo(pipe, SE_KERNEL_OBJECT, OWNER_SECURITY_INFORMATION, &owner, NULL, NULL, NULL, &sd) !=
        ERROR_SUCCESS)
        return false;
    bool ok = owner && (sid_is(owner, WinLocalSystemSid) || sid_is(owner, WinBuiltinAdministratorsSid) ||
                        (allow_me && sid_is_me(owner)));
    LocalFree(sd);
    return ok;
}

/* ---- connecting ------------------------------------------------------------------------------------------ */

void plat_pipe_client_close(PlatPipeClient *c) {
    if (!c) return;
    if (c->pipe != INVALID_HANDLE_VALUE) CloseHandle(c->pipe);
    if (c->io_event) CloseHandle(c->io_event);
    if (c->write_event) CloseHandle(c->write_event);
    if (c->cancel) CloseHandle(c->cancel);
    free(c);
}

PlatPipeClient *plat_pipe_client_open(const PlatChar *name, uint32_t wait_ms, bool allow_me, uint32_t *err) {
    *err = 0;
    HANDLE h = INVALID_HANDLE_VALUE;
    for (int tries = 0; tries < 2; tries++) {
        /* anonymous impersonation: a server that isn't the service learns nothing about us */
        h = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING,
                        FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_ANONYMOUS, NULL);
        if (h != INVALID_HANDLE_VALUE || GetLastError() != ERROR_PIPE_BUSY) break;
        if (!WaitNamedPipeW(name, wait_ms)) break;
    }
    if (h == INVALID_HANDLE_VALUE) { *err = GetLastError(); return NULL; }
    if (!trusted_owner(h, allow_me)) { CloseHandle(h); *err = ERROR_ACCESS_DENIED; return NULL; }
    DWORD mode = PIPE_READMODE_BYTE;
    SetNamedPipeHandleState(h, &mode, NULL, NULL);
    PlatPipeClient *c = calloc(1, sizeof *c);
    if (!c) { CloseHandle(h); *err = ERROR_NOT_ENOUGH_MEMORY; return NULL; }
    c->pipe = h;
    c->io_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    c->write_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    c->cancel = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!c->io_event || !c->write_event || !c->cancel) { plat_pipe_client_close(c); *err = ERROR_NOT_ENOUGH_MEMORY; return NULL; }
    return c;
}

/* ---- the server end -------------------------------------------------------------------------------------- */

PlatPipeClient *plat_pipe_server_new(const PlatChar *name) {
    HANDLE tok;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return NULL;
    BYTE buf[256];
    DWORD n = 0;
    LPWSTR sid = NULL;
    bool ok = GetTokenInformation(tok, TokenUser, buf, sizeof buf, &n) && ConvertSidToStringSidW(((TOKEN_USER *)buf)->User.Sid, &sid);
    CloseHandle(tok);
    if (!ok) return NULL;
    wchar_t sddl[300];
    swprintf(sddl, 300, L"D:P(A;;GA;;;%ls)", sid);   /* this user, and no one else */
    LocalFree(sid);
    SECURITY_ATTRIBUTES sa = { sizeof sa };
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &sa.lpSecurityDescriptor, NULL)) return NULL;
    HANDLE h = CreateNamedPipeW(name, PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 65536, 65536, 0, &sa);
    LocalFree(sa.lpSecurityDescriptor);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    PlatPipeClient *c = calloc(1, sizeof *c);
    if (!c) { CloseHandle(h); return NULL; }
    c->pipe = h;
    c->io_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    c->write_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    c->cancel = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!c->io_event || !c->write_event || !c->cancel) { plat_pipe_client_close(c); return NULL; }
    return c;
}

bool plat_pipe_server_accept(PlatPipeClient *c, uint32_t ms) {
    OVERLAPPED ov = { 0 };
    ov.hEvent = c->io_event;
    DWORD got = 0;
    if (ConnectNamedPipe(c->pipe, &ov)) return true;
    DWORD e = GetLastError();
    if (e == ERROR_PIPE_CONNECTED) return true;
    if (e != ERROR_IO_PENDING) return false;
    HANDLE wait[2] = { c->io_event, c->cancel };
    if (WaitForMultipleObjects(2, wait, FALSE, ms ? ms : INFINITE) == WAIT_OBJECT_0 && GetOverlappedResult(c->pipe, &ov, &got, FALSE))
        return true;
    CancelIoEx(c->pipe, &ov);
    return GetOverlappedResult(c->pipe, &ov, &got, TRUE) != FALSE;
}

/* ---- I/O ------------------------------------------------------------------------------------------------- */

bool plat_pipe_client_io(PlatPipeClient *c, void *data, uint32_t n, bool write, bool *broken) {
    uint8_t *p = data;
    HANDLE event = write ? c->write_event : c->io_event;
    while (n && !*broken) {
        OVERLAPPED ov = { 0 };
        ov.hEvent = event;
        DWORD got = 0;
        BOOL ok = write ? WriteFile(c->pipe, p, n, NULL, &ov) : ReadFile(c->pipe, p, n, NULL, &ov);
        if (!ok && GetLastError() != ERROR_IO_PENDING && GetLastError() != ERROR_MORE_DATA) { *broken = true; break; }
        HANDLE wait[2] = { event, c->cancel };
        if (WaitForMultipleObjects(2, wait, FALSE, INFINITE) != WAIT_OBJECT_0) {
            CancelIoEx(c->pipe, &ov);
            GetOverlappedResult(c->pipe, &ov, &got, TRUE);
            *broken = true;
            break;
        }
        if (!GetOverlappedResult(c->pipe, &ov, &got, FALSE) && GetLastError() != ERROR_MORE_DATA) {
            *broken = true;
            break;
        }
        if (!got) { *broken = true; break; }
        p += got;
        n -= got;
    }
    return !*broken;
}

void plat_pipe_client_cancel(PlatPipeClient *c) {
    if (c) SetEvent(c->cancel);
}

bool plat_pipe_client_cancelled(PlatPipeClient *c) { return WaitForSingleObject(c->cancel, 0) == WAIT_OBJECT_0; }

bool plat_pipe_client_idle(PlatPipeClient *c) {
    DWORD avail = 0;
    return PeekNamedPipe(c->pipe, NULL, 0, NULL, &avail, NULL) && !avail;
}

bool plat_pipe_client_server_pid(PlatPipeClient *c, uint32_t *pid) {
    ULONG id = 0;
    if (!GetNamedPipeServerProcessId(c->pipe, &id)) return false;
    *pid = id;
    return true;
}
