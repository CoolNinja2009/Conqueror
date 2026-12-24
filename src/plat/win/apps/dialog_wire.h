/* dialog_wire.h: what ConquerorDialog.dll (dialog_shim.c) and the background helper (dialog_catch.c) share: the JSON writer, the
 * start of the picker with its pipe (docs/notes/dialog-protocol.md), and the list of the apps that keep the Windows dialogs.
 * The DLL has the static CRT and no other library of Conqueror, so this is a header with static functions. */
#ifndef CONQUEROR_DIALOG_WIRE_H
#define CONQUEROR_DIALOG_WIRE_H

#include <windows.h>
#include <objbase.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

static wchar_t *dup_w(const wchar_t *s) {
    if (!s) return NULL;
    size_t n = wcslen(s) + 1;
    wchar_t *d = malloc(n * sizeof *d);
    if (d) memcpy(d, s, n * sizeof *d);
    return d;
}

static wchar_t *from_u8(const char *s) {
    if (!s) return NULL;
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    wchar_t *w = n > 0 ? malloc((size_t)n * sizeof *w) : NULL;
    if (w) MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n);
    return w;
}

/* A text that grows, for the JSON messages. */
typedef struct Buf { char *p; size_t n, cap; bool bad; } Buf;

static void put(Buf *b, const char *s, size_t n) {
    if (b->bad) return;
    if (b->n + n + 1 > b->cap) {
        size_t cap = (b->cap ? b->cap * 2 : 1024) + n;
        char *p = realloc(b->p, cap);
        if (!p) { b->bad = true; return; }
        b->p = p;
        b->cap = cap;
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = 0;
}
static void puts_(Buf *b, const char *s) { put(b, s, strlen(s)); }
static void put_num(Buf *b, const char *key, long long v) {
    char t[96];
    put(b, t, (size_t)snprintf(t, sizeof t, ",\"%s\":%lld", key, v));
}
static void put_text(Buf *b, const wchar_t *w) {
    puts_(b, "\"");
    int n = w ? WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL) : 0;
    char *u = n > 0 ? malloc((size_t)n) : NULL;
    if (u) {
        WideCharToMultiByte(CP_UTF8, 0, w, -1, u, n, NULL, NULL);
        for (const char *s = u; *s; s++) {
            char t[8];
            if (*s == '"' || *s == '\\') { t[0] = '\\'; t[1] = *s; put(b, t, 2); }
            else if ((unsigned char)*s < 32) put(b, t, (size_t)snprintf(t, sizeof t, "\\u%04x", (unsigned)(unsigned char)*s));
            else put(b, s, 1);
        }
        free(u);
    } else if (n > 0) b->bad = true;
    puts_(b, "\"");
}
static void put_str(Buf *b, const char *key, const wchar_t *w) {
    if (!w) return;
    puts_(b, ",\"");
    puts_(b, key);
    puts_(b, "\":");
    put_text(b, w);
}

/* Writes one message: the length (4 bytes) and the text. */
static bool send_buf(HANDLE pipe, Buf *b) {
    bool ok = !b->bad && b->n;
    if (ok) {
        uint32_t len = (uint32_t)b->n;
        char *all = malloc(b->n + 4);
        ok = all != NULL;
        if (ok) {
            memcpy(all, &len, 4);
            memcpy(all + 4, b->p, b->n);
            OVERLAPPED ov = { 0 };
            ov.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
            DWORD done = 0;
            ok = ov.hEvent && (WriteFile(pipe, all, len + 4, NULL, &ov) || GetLastError() == ERROR_IO_PENDING);
            if (ok && WaitForSingleObject(ov.hEvent, 5000) != WAIT_OBJECT_0) CancelIoEx(pipe, &ov);
            if (ok) ok = GetOverlappedResult(pipe, &ov, &done, TRUE) && done == len + 4;
            if (ov.hEvent) CloseHandle(ov.hEvent);
            free(all);
        }
    }
    free(b->p);
    memset(b, 0, sizeof *b);
    return ok;
}

/* ---- the picker ---- */

typedef struct PickerProc { PROCESS_INFORMATION pi; wchar_t name[120]; } PickerProc;

/* Starts the picker. It makes its pipe while the caller gets the request ready. */
static bool picker_spawn(const wchar_t *exe, PickerProc *p) {
    wchar_t cmd[MAX_PATH * 2 + 160], dir[MAX_PATH];
    DWORD session = 0;
    GUID g;
    memset(p, 0, sizeof *p);
    if (FAILED(CoCreateGuid(&g))) return false;
    ProcessIdToSessionId(GetCurrentProcessId(), &session);
    swprintf(p->name, 120, L"\\\\.\\pipe\\ConquerorDialog-%lu-%08lx%04x%04x%02x%02x%02x%02x", session, g.Data1, g.Data2, g.Data3,
             g.Data4[4], g.Data4[5], g.Data4[6], g.Data4[7]);
    swprintf(cmd, MAX_PATH * 2 + 160, L"\"%ls\" --picker --pipe %ls", exe, p->name);
    STARTUPINFOW si = { sizeof si };
    if (!GetSystemDirectoryW(dir, MAX_PATH)) return false;   /* the picker must not hold the folder of the app */
    if (!CreateProcessW(exe, cmd, NULL, NULL, FALSE, 0, NULL, dir, &si, &p->pi)) return false;
    AllowSetForegroundWindow(p->pi.dwProcessId);
    return true;
}

/* Opens the pipe of the picker. NULL when it does not answer in time. */
static HANDLE picker_connect(const PickerProc *p) {
    ULONGLONG until = GetTickCount64() + 6000;
    for (;;) {
        HANDLE h = CreateFileW(p->name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING,
                               FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, NULL);
        if (h != INVALID_HANDLE_VALUE) {
            ULONG server = 0;
            if (GetNamedPipeServerProcessId(h, &server) && server == p->pi.dwProcessId) return h;
            CloseHandle(h);   /* another process has the name */
            return NULL;
        }
        if (GetTickCount64() > until || WaitForSingleObject(p->pi.hProcess, 8) != WAIT_TIMEOUT) return NULL;
    }
}

/* True when the picker ended and its last message had time to arrive. The end of the pipe is not enough: Windows can need more than
 * 9 seconds to remove an ended process that used the graphics card, and the pipe stays open for that time. *since starts at 0. */
static bool picker_ended(const PickerProc *p, ULONGLONG *since) {
    DWORD code = STILL_ACTIVE;
    if (!GetExitCodeProcess(p->pi.hProcess, &code) || code == STILL_ACTIVE) return false;
    if (!*since) *since = GetTickCount64();
    return GetTickCount64() - *since > 300;
}

/* ---- the registry: apps that failed or that the user excluded ---- */

#define APPS_KEY L"Software\\Conqueror\\Dialogs\\Apps"
#define APP_EXCLUDED 0x80000000u   /* the user put it on the list */
#define APP_FAILURES 2

/* True when the app with this program keeps the Windows dialogs. */
static bool app_keeps(const wchar_t *exe) {
    DWORD v = 0, n = sizeof v;
    if (RegGetValueW(HKEY_CURRENT_USER, APPS_KEY, exe, RRF_RT_REG_DWORD, NULL, &v, &n) != ERROR_SUCCESS) return false;
    return (v & APP_EXCLUDED) || v >= APP_FAILURES;
}

/* Counts a failure of the picker in the app. A dialog that works sets the count to zero. */
static void app_result(const wchar_t *exe, bool failed) {
    DWORD v = 0, n = sizeof v;
    if (RegGetValueW(HKEY_CURRENT_USER, APPS_KEY, exe, RRF_RT_REG_DWORD, NULL, &v, &n) != ERROR_SUCCESS) v = 0;
    if ((!failed && !v) || (v & APP_EXCLUDED)) return;
    HKEY h;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, APPS_KEY, 0, NULL, 0, KEY_SET_VALUE, NULL, &h, NULL) != ERROR_SUCCESS) return;
    v++;
    if (failed) RegSetValueExW(h, exe, 0, REG_DWORD, (const BYTE *)&v, sizeof v);
    else RegDeleteValueW(h, exe);
    RegCloseKey(h);
}

/* The DLL holds an event with this name while it shows the Windows dialog on purpose, so the helper does not catch it. thread: the
 * thread of the dialog. */
static void leave_name(wchar_t *out, int cap, DWORD thread) { swprintf(out, (size_t)cap, L"Local\\ConquerorDialogWindows-%lu", thread); }

#endif
