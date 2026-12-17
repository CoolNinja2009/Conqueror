/* plat_base.h: the base of Conqueror's platform layer (src/plat/).
 *
 * All Win32, COM and Shell calls of Conqueror are in src/plat/. Code outside src/plat/ includes only these
 * headers, never <windows.h> or another Windows SDK header (tools/check_plat.cmake checks this in each build).
 * Windows (src/plat/win/) is the only implementation now; macOS gets a second one in milestone 16.
 *
 * Paths: a PlatChar is wchar_t (UTF-16) on Windows and char (UTF-8) on other systems. Conqueror's own code keeps
 * wchar_t paths below the UI on Windows, and they pass to these functions as they are. PL("x") makes a PlatChar
 * literal.
 *
 * Handles: each kind of object is an opaque pointer (PlatFile, PlatEvent, PlatThread, PlatProc). NULL is "no
 * object". A function that fails returns NULL or false and sets the last error (plat_last_error). */
#ifndef CONQUEROR_PLAT_BASE_H
#define CONQUEROR_PLAT_BASE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <wchar.h>

#ifdef _WIN32
typedef wchar_t PlatChar;
#define PL_(s) L##s
#define PLAT_SEP L'\\'
#else
typedef char PlatChar;
#define PL_(s) s
#define PLAT_SEP '/'
#endif
#define PL(s) PL_(s)

#define PLAT_PATH_MAX 260           /* a short path buffer (Windows MAX_PATH) */
#define PLAT_LONG_PATH_MAX 32768    /* the longest path the system accepts */
#define PLAT_FOREVER 0xFFFFFFFFu    /* a wait with no time limit */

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
