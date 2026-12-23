/* replace.c: plat_replace_file (plat_file.h). */
#include "posix.h"

#include <sys/xattr.h>

/* The owner, the mode, the ACL and the other extended attributes of the target go to the replacement. */
static bool take_identity(int to, int from, const struct stat *st) {
    struct stat now;
    if (fstat(to, &now)) return px_errno();
    if ((now.st_uid != st->st_uid || now.st_gid != st->st_gid) && fchown(to, st->st_uid, st->st_gid) && fchown(to, (uid_t)-1, st->st_gid)) {}      /* only root can give a file away */
    ssize_t n = flistxattr(from, NULL, 0);
    char *names = n > 0 ? malloc((size_t)n) : NULL, *v = NULL;
    size_t cap = 0;
    if (names && (n = flistxattr(from, names, (size_t)n)) > 0)
        for (char *a = names; a < names + n; a += strlen(a) + 1) {
            ssize_t k = fgetxattr(from, a, NULL, 0);
            if (k < 0) continue;
            if ((size_t)k >= cap) { char *m = realloc(v, cap = (size_t)k + 64); if (!m) break; v = m; }
            k = fgetxattr(from, a, v, cap);
            if (k >= 0) fsetxattr(to, a, v, (size_t)k, 0);     /* "security." needs root: the system sets it again */
        }
    free(v);
    free(names);
    return fchmod(to, st->st_mode & 07777) == 0 || px_errno();
}

/* A symbolic link stays: its target file is replaced. */
PlatErr plat_replace_file(const PlatChar *target, const PlatChar *replacement) {
    PxPath t, r;
    if (!px_path(&t, target)) return plat_last_error();
    if (!px_path(&r, replacement)) { px_path_free(&t); return plat_last_error(); }
    char real[PATH_MAX], *slash;
    struct stat st, rs;
    bool ok = false;
    int from = -1, to = -1;
    if (!realpath(t.s, real) || stat(real, &st) || stat(r.s, &rs)) px_errno();
    else if (!S_ISREG(st.st_mode) || !S_ISREG(rs.st_mode)) px_fail(PLAT_ERR_INVALID_PARAMETER);
    else if (access(real, W_OK)) px_errno();                   /* a rename alone would replace a read-only file */
    else if ((to = open(r.s, O_RDWR | O_CLOEXEC)) < 0) px_errno();
    else {
        from = open(real, O_RDONLY | O_CLOEXEC);
        ok = from < 0 ? fchmod(to, st.st_mode & 07777) == 0 || px_errno() : take_identity(to, from, &st);
        if (ok) ok = fsync(to) == 0 || px_errno();
        if (ok) ok = rename(r.s, real) == 0 || px_errno();
        if (ok && (slash = strrchr(real, '/')) != NULL) {
            slash[slash == real] = 0;
            int d = open(real, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
            if (d >= 0) { fsync(d); close(d); }
        }
    }
    PlatErr e = ok ? PLAT_ERR_SUCCESS : plat_last_error();
    if (from >= 0) close(from);
    if (to >= 0) close(to);
    px_path_free(&t);
    px_path_free(&r);
    return e;
}
