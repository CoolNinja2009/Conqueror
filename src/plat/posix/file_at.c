/* file_at.c: a read at a place of a file that does not move its position (plat_file.h). */
#include "posix.h"

#include "../plat_file.h"

bool plat_file_read_at(PlatFile *f, uint64_t offset, void *buf, uint32_t n, uint32_t *got) {
    if (got) *got = 0;
    if (!f) return px_fail(PLAT_ERR_INVALID_HANDLE);
    ssize_t k;
    do k = pread(f->fd, buf, n, (off_t)offset); while (k < 0 && errno == EINTR);
    if (k < 0) return px_errno();
    if (got) *got = (uint32_t)k;
    return true;
}
