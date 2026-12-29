/* plat_base.h: the base of Conqueror's platform layer (src/plat/).
 *
 * All Win32, COM and Shell calls of Conqueror are in src/plat/. Code outside src/plat/ includes only these
 * headers, never <windows.h> or another Windows SDK header (tools/check_plat.cmake checks this in each build).
 * Windows uses src/plat/win/. Linux uses src/plat/posix/ (the parts that macOS can share) and src/plat/linux/. The
 * macOS preview implements a subset in src/plat/mac/.
 *
 * Paths: a PlatChar is wchar_t on Windows (UTF-16) and on Linux (UTF-32), and char (UTF-8) in the macOS preview.
 * Conqueror's own code keeps wchar_t paths below the UI, and they pass to these functions as they are. On Linux the
 * layer changes a path to UTF-8 at the system call. A byte of a name that is not valid UTF-8 (0x80 to 0xFF) is
 * U+DC80 to U+DCFF in the wide text, so each name goes there and back with no loss. PL("x") makes a PlatChar literal.
 *
 * Handles: each kind of object is an opaque pointer (PlatFile, PlatEvent, PlatThread, PlatProc). NULL is "no
 * object". A function that fails returns NULL or false and sets the last error (plat_last_error). */
#ifndef CONQUEROR_PLAT_BASE_H
#define CONQUEROR_PLAT_BASE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <wchar.h>

#if defined(__APPLE__)
typedef char PlatChar;
#define PL_(s) s
#else
typedef wchar_t PlatChar;
#define PL_(s) L##s
#endif
#define PL(s) PL_(s)

#ifdef _WIN32
#define PLAT_PATH_MAX 260           /* a short path buffer (Windows MAX_PATH) */
#else
#define PLAT_PATH_MAX 1024          /* a path of Linux can have 4,096 bytes; longer paths use PLAT_LONG_PATH_MAX */
#endif
#define PLAT_LONG_PATH_MAX 32768    /* the longest path the system accepts */
#define PLAT_FOREVER 0xFFFFFFFFu    /* a wait with no time limit */

/* ---- separators and roots -------------------------------------------------------------------------------------- */

/* The separator between the parts of a path: as a wide character, as a char, and as string literals that a longer
 * literal can hold (L"%ls" PLAT_SEPW L"%ls"). tools/check_plat.cmake stops a fixed L'\\' in new code. */
#ifdef _WIN32
#define PLAT_SEP  L'\\'
#define PLAT_SEPC '\\'
#define PLAT_SEPW L"\\"
#define PLAT_SEPS "\\"
#define PLAT_EXE L".exe"           /* the end of the name of a program */
#define PLAT_PATH_LIST L";"         /* between the folders of PATH */
#define PLAT_ROOT_LEN 3             /* "C:\": a path that is not longer keeps its separator at the end */
#define PLAT_NAME_BAD  "\\/:*?\"<>|"          /* the characters that no name can have */
#else
#ifdef __APPLE__
#define PLAT_SEP '/'
#else
#define PLAT_SEP  L'/'
#endif
#define PLAT_SEPC '/'
#define PLAT_SEPW L"/"
#define PLAT_SEPS "/"
#define PLAT_EXE L""
#define PLAT_PATH_LIST L":"
#define PLAT_ROOT_LEN 1             /* "/" */
#define PLAT_NAME_BAD  "/"          /* the characters that no name can have */
#endif

/* True for a character that separates the parts of a path. Windows takes both slashes. On other systems a backslash
 * is a usual character of a name. */
static inline bool plat_is_sep(wchar_t c) {
#ifdef _WIN32
    return c == L'\\' || c == L'/';
#else
    return c == L'/';
#endif
}

/* True when a path starts at a root and does not depend on the current folder: "C:\x" or "\\server\x" on Windows,
 * "/x" on other systems. The form for UTF-8 text is plat_is_abs8. */
static inline bool plat_is_abs(const wchar_t *p) {
#ifdef _WIN32
    if (((p[0] >= L'A' && p[0] <= L'Z') || (p[0] >= L'a' && p[0] <= L'z')) && p[1] == L':' && plat_is_sep(p[2])) return true;
    return p[0] == L'\\' && p[1] == L'\\';
#else
    return p[0] == L'/';
#endif
}
static inline bool plat_is_abs8(const char *p) {
#ifdef _WIN32
    if (((p[0] >= 'A' && p[0] <= 'Z') || (p[0] >= 'a' && p[0] <= 'z')) && p[1] == ':' && (p[2] == '\\' || p[2] == '/')) return true;
    return p[0] == '\\' && p[1] == '\\';
#else
    return p[0] == '/';
#endif
}
/* As plat_is_abs, and also true for a drive without a separator after it ("C:", "C:x"). */
static inline bool plat_has_root(const wchar_t *p) {
#ifdef _WIN32
    if (((p[0] >= L'A' && p[0] <= L'Z') || (p[0] >= L'a' && p[0] <= L'z')) && p[1] == L':') return true;
#endif
    return plat_is_abs(p);
}

/* ---- errors ---------------------------------------------------------------------------------------------------- */

/* An error code. On Windows the values are the Win32 error codes (src/plat/win/base.c checks this when it
 * compiles), so a code from the system and a code from Conqueror compare directly. */
typedef uint32_t PlatErr;

#define PLAT_ERR_SUCCESS                 0u
#define PLAT_ERR_INVALID_FUNCTION        1u
#define PLAT_ERR_FILE_NOT_FOUND          2u
#define PLAT_ERR_PATH_NOT_FOUND          3u
#define PLAT_ERR_TOO_MANY_OPEN_FILES     4u
#define PLAT_ERR_ACCESS_DENIED           5u
#define PLAT_ERR_INVALID_HANDLE          6u
#define PLAT_ERR_NOT_ENOUGH_MEMORY       8u
#define PLAT_ERR_BAD_FORMAT              11u
#define PLAT_ERR_INVALID_DATA            13u
#define PLAT_ERR_OUTOFMEMORY             14u
#define PLAT_ERR_INVALID_DRIVE           15u
#define PLAT_ERR_NO_MORE_FILES           18u
#define PLAT_ERR_WRITE_PROTECT           19u
#define PLAT_ERR_NOT_READY               21u
#define PLAT_ERR_WRITE_FAULT             29u
#define PLAT_ERR_GEN_FAILURE             31u
#define PLAT_ERR_SHARING_VIOLATION       32u
#define PLAT_ERR_LOCK_VIOLATION          33u
#define PLAT_ERR_HANDLE_EOF              38u
#define PLAT_ERR_HANDLE_DISK_FULL        39u
#define PLAT_ERR_NOT_SUPPORTED           50u
#define PLAT_ERR_BAD_NETPATH             53u
#define PLAT_ERR_UNEXP_NET_ERR           59u
#define PLAT_ERR_NETNAME_DELETED         64u
#define PLAT_ERR_BAD_NET_NAME            67u
#define PLAT_ERR_FILE_EXISTS             80u
#define PLAT_ERR_INVALID_PASSWORD        86u
#define PLAT_ERR_INVALID_PARAMETER       87u
#define PLAT_ERR_BROKEN_PIPE             109u
#define PLAT_ERR_DISK_FULL               112u
#define PLAT_ERR_INSUFFICIENT_BUFFER     122u
#define PLAT_ERR_INVALID_NAME            123u
#define PLAT_ERR_INVALID_LEVEL           124u
#define PLAT_ERR_MOD_NOT_FOUND           126u
#define PLAT_ERR_PROC_NOT_FOUND          127u
#define PLAT_ERR_NEGATIVE_SEEK           131u
#define PLAT_ERR_DIR_NOT_EMPTY           145u
#define PLAT_ERR_BAD_PATHNAME            161u
#define PLAT_ERR_BUSY                    170u
#define PLAT_ERR_ALREADY_EXISTS          183u
#define PLAT_ERR_FILENAME_EXCED_RANGE    206u
#define PLAT_ERR_BAD_PIPE                230u
#define PLAT_ERR_PIPE_BUSY               231u
#define PLAT_ERR_NO_DATA                 232u
#define PLAT_ERR_MORE_DATA               234u
#define PLAT_ERR_WAIT_TIMEOUT            258u
#define PLAT_ERR_DIRECTORY               267u
#define PLAT_ERR_PIPE_CONNECTED          535u
#define PLAT_ERR_OPERATION_ABORTED       995u
#define PLAT_ERR_IO_INCOMPLETE           996u
#define PLAT_ERR_IO_PENDING              997u
#define PLAT_ERR_UNRECOGNIZED_VOLUME     1005u
#define PLAT_ERR_NOTIFY_ENUM_DIR         1022u
#define PLAT_ERR_CIRCULAR_DEPENDENCY     1059u
#define PLAT_ERR_PROCESS_ABORTED         1067u
#define PLAT_ERR_NO_MEDIA_IN_DRIVE       1112u
#define PLAT_ERR_DEVICE_NOT_CONNECTED    1167u
#define PLAT_ERR_NOT_FOUND               1168u
#define PLAT_ERR_UNABLE_TO_MOVE_REPLACEMENT 1176u   /* ReplaceFileW: the target went away, the replacement kept its name */
#define PLAT_ERR_NO_NET_OR_BAD_PATH      1203u
#define PLAT_ERR_CANCELLED               1223u
#define PLAT_ERR_NETWORK_UNREACHABLE     1231u
#define PLAT_ERR_PRIVILEGE_NOT_HELD      1314u
#define PLAT_ERR_FILE_CORRUPT            1392u
#define PLAT_ERR_INVALID_WINDOW_HANDLE   1400u
#define PLAT_ERR_HOTKEY_ALREADY_REGISTERED 1409u   /* another program has the hotkey */
#define PLAT_ERR_TIMEOUT                 1460u

PlatErr plat_last_error(void);
void    plat_set_last_error(PlatErr err);
/* The system's text for an error, in UTF-8, without a full stop or line break at the end. Returns its length, 0
 * when the system has no text. */
int     plat_error_text(PlatErr err, char *out, int cap);

/* A result code of a COM-style call (HRESULT on Windows): negative is a failure. */
typedef int32_t PlatResult;
#define PLAT_SUCCEEDED(r) ((PlatResult)(r) >= 0)
#define PLAT_FAILED(r) ((PlatResult)(r) < 0)
#define PLAT_RESULT_FROM_ERR(e) ((PlatResult)(e) <= 0 ? (PlatResult)(e) : (PlatResult)(((e) & 0x0000FFFFu) | 0x80070000u))
#define PLAT_RESULT_CANCELLED PLAT_RESULT_FROM_ERR(PLAT_ERR_CANCELLED)

/* ---- a hidden test ---------------------------------------------------------------------------------------------- */

/* True when "bare test" or "bare tree" started this program (docs/notes/testing.md). Such a run has its own state folder and its own
 * clipboard, its drags follow the mouse of the script, and it never ends the session. */
static inline bool plat_test_run(void) {
    const char *script = getenv("BARE_TEST");
    return script && script[0];
}

/* ---- small helpers --------------------------------------------------------------------------------------------- */

/* Fills memory with zeros in a way the compiler does not remove (passwords, keys). */
void plat_secure_zero(void *p, size_t n);
/* n bytes from the system's secure random source. */
bool plat_random(void *out, size_t n);
/* The SHA-256 of n bytes of data into out. False when the system cannot make the hash. */
bool plat_sha256(const void *data, size_t n, uint8_t out[32]);
/* A new GUID as text in braces: "{8C5C...}" (38 characters and the NUL). */
bool plat_guid_text(PlatChar out[39]);
/* Checks that text is a GUID in braces, and writes it again in the standard form. */
bool plat_guid_normalize(const PlatChar *text, PlatChar out[39]);

#endif
