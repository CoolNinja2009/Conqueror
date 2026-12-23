/* base.c: errors and small helpers on POSIX systems (plat_base.h). */
#include "posix.h"

#ifdef __linux__
#include <sys/random.h>
#endif

#include "../plat_hash.h"

static _Thread_local PlatErr last;

PlatErr plat_last_error(void) { return last; }
void plat_set_last_error(PlatErr err) { last = err; }

PlatErr px_err_of(int e) {
    switch (e) {
    case 0: return PLAT_ERR_SUCCESS;
    case ENOENT: return PLAT_ERR_FILE_NOT_FOUND;
    case ENOTDIR: return PLAT_ERR_PATH_NOT_FOUND;
    case EMFILE: case ENFILE: return PLAT_ERR_TOO_MANY_OPEN_FILES;
    case EACCES: case EPERM: return PLAT_ERR_ACCESS_DENIED;
    case EISDIR: return PLAT_ERR_ACCESS_DENIED;
    case EBADF: return PLAT_ERR_INVALID_HANDLE;
    case ENOMEM: return PLAT_ERR_NOT_ENOUGH_MEMORY;
    case EROFS: return PLAT_ERR_WRITE_PROTECT;
    case EBUSY: case ETXTBSY: case EWOULDBLOCK: return PLAT_ERR_SHARING_VIOLATION;
    case EIO: return PLAT_ERR_GEN_FAILURE;
    case ENOSPC: case EDQUOT: return PLAT_ERR_DISK_FULL;
    case EEXIST: return PLAT_ERR_ALREADY_EXISTS;
    case ENOTEMPTY: return PLAT_ERR_DIR_NOT_EMPTY;
    case ENAMETOOLONG: return PLAT_ERR_FILENAME_EXCED_RANGE;
    case EINVAL: return PLAT_ERR_INVALID_PARAMETER;
    case ELOOP: return PLAT_ERR_BAD_PATHNAME;
    case EPIPE: case ECONNRESET: return PLAT_ERR_BROKEN_PIPE;
    case ENOTSUP: case ENOSYS: return PLAT_ERR_NOT_SUPPORTED;
    case ENODEV: case ENXIO: return PLAT_ERR_NOT_READY;
    case EHOSTDOWN: case EHOSTUNREACH: case ENETDOWN: case ESTALE: return PLAT_ERR_BAD_NETPATH;
    case ENETUNREACH: return PLAT_ERR_NETWORK_UNREACHABLE;
    case ETIMEDOUT: return PLAT_ERR_TIMEOUT;
    case ECANCELED: return PLAT_ERR_CANCELLED;
    case EINTR: return PLAT_ERR_OPERATION_ABORTED;
    case ENOEXEC: return PLAT_ERR_BAD_FORMAT;
    case ECHILD: case ESRCH: return PLAT_ERR_NOT_FOUND;
    case EFBIG: return PLAT_ERR_NOT_SUPPORTED;
    default: return PLAT_ERR_GEN_FAILURE;
    }
}

bool px_errno(void) { last = px_err_of(errno); return false; }
bool px_fail(PlatErr e) { last = e; return false; }

int plat_error_text(PlatErr err, char *out, int cap) {
    static const struct { PlatErr e; const char *text; } T[] = {
        { PLAT_ERR_FILE_NOT_FOUND, "The file was not found" },
        { PLAT_ERR_PATH_NOT_FOUND, "The folder was not found" },
        { PLAT_ERR_TOO_MANY_OPEN_FILES, "Too many files are open" },
        { PLAT_ERR_ACCESS_DENIED, "You do not have permission" },
        { PLAT_ERR_INVALID_HANDLE, "The file is not open" },
        { PLAT_ERR_NOT_ENOUGH_MEMORY, "There is not enough memory" },
        { PLAT_ERR_OUTOFMEMORY, "There is not enough memory" },
        { PLAT_ERR_BAD_FORMAT, "This is not a program for this computer" },
        { PLAT_ERR_INVALID_DATA, "The data is not valid" },
        { PLAT_ERR_WRITE_PROTECT, "The disk is read-only" },
        { PLAT_ERR_NOT_READY, "The device is not ready" },
        { PLAT_ERR_GEN_FAILURE, "The device does not work correctly" },
        { PLAT_ERR_SHARING_VIOLATION, "Another program uses the file" },
        { PLAT_ERR_HANDLE_EOF, "The file ended too early" },
        { PLAT_ERR_DISK_FULL, "The disk is full" },
        { PLAT_ERR_NOT_SUPPORTED, "The file system cannot do this" },
        { PLAT_ERR_BAD_NETPATH, "The network location does not answer" },
        { PLAT_ERR_NETWORK_UNREACHABLE, "The network is not available" },
        { PLAT_ERR_FILE_EXISTS, "The file exists already" },
        { PLAT_ERR_ALREADY_EXISTS, "An item with this name exists already" },
        { PLAT_ERR_INVALID_PARAMETER, "The value is not valid" },
        { PLAT_ERR_INVALID_NAME, "The name is not valid" },
        { PLAT_ERR_BROKEN_PIPE, "The other program closed the connection" },
        { PLAT_ERR_DIR_NOT_EMPTY, "The folder is not empty" },
        { PLAT_ERR_BAD_PATHNAME, "The link points to itself" },
        { PLAT_ERR_FILENAME_EXCED_RANGE, "The name is too long" },
        { PLAT_ERR_CANCELLED, "The operation was cancelled" },
        { PLAT_ERR_OPERATION_ABORTED, "The operation was cancelled" },
        { PLAT_ERR_TIMEOUT, "The time limit ended" },
        { PLAT_ERR_NOT_FOUND, "The item was not found" },
        { PLAT_ERR_DIRECTORY, "This is not a folder" },
        { PLAT_ERR_MOD_NOT_FOUND, "The library was not found" },
        { PLAT_ERR_PRIVILEGE_NOT_HELD, "You do not have permission" },
    };
    if (cap <= 0) return 0;
    out[0] = 0;
    for (size_t i = 0; i < sizeof T / sizeof T[0]; i++) {
        if (T[i].e != err) continue;
        int n = snprintf(out, (size_t)cap, "%s", T[i].text);
        return n < cap ? n : cap - 1;
    }
    return 0;
}

void plat_secure_zero(void *p, size_t n) {
    volatile unsigned char *b = p;
    while (n--) *b++ = 0;
}

bool plat_random(void *out, size_t n) {
    uint8_t *p = out;
#ifdef __linux__
    while (n) {
        ssize_t k = getrandom(p, n, 0);
        if (k < 0) { if (errno == EINTR) continue; return px_errno(); }
        p += k;
        n -= (size_t)k;
    }
#else
    arc4random_buf(p, n);
#endif
    return true;
}

bool plat_sha256(const void *data, size_t n, uint8_t out[32]) {
    PlatHash *h = plat_hash_new(PLAT_HASH_SHA256);
    bool ok = h && plat_hash_add(h, data, n) && plat_hash_finish(h, out, 32) == 32;
    plat_hash_free(h);
    return ok;
}

bool plat_guid_text(PlatChar out[39]) {
    uint8_t b[16];
    if (!plat_random(b, sizeof b)) return false;
    b[6] = (uint8_t)((b[6] & 0x0F) | 0x40);
    b[8] = (uint8_t)((b[8] & 0x3F) | 0x80);
    swprintf(out, 39, L"{%02X%02X%02X%02X-%02X%02X-%02X%02X-%02X%02X-%02X%02X%02X%02X%02X%02X}", b[0], b[1], b[2], b[3], b[4],
             b[5], b[6], b[7], b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
    return true;
}

bool plat_guid_normalize(const PlatChar *text, PlatChar out[39]) {
    if (!text || wcslen(text) != 38 || text[0] != L'{' || text[37] != L'}') return false;
    for (int i = 1; i < 37; i++) {
        wchar_t c = text[i];
        bool dash = i == 9 || i == 14 || i == 19 || i == 24;
        bool hex = (c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f') || (c >= L'A' && c <= L'F');
        if (dash ? c != L'-' : !hex) return false;
        out[i] = c >= L'a' && c <= L'f' ? (wchar_t)(c - L'a' + L'A') : c;
    }
    out[0] = L'{';
    out[37] = L'}';
    out[38] = 0;
    return true;
}
