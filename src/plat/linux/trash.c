/* trash.c: the trash of the desktop (freedesktop.org Trash specification 1.0).
 *
 * An item on the volume of the home folder goes to $XDG_DATA_HOME/Trash. An item on another volume goes to the trash folder
 * of that volume (.Trash/<uid> or .Trash-<uid>). When that volume cannot have one, the item is copied to the home trash,
 * and then the source goes. Each item has a record in info/ with its first path and the time. */
#include "linux.h"

#include <dirent.h>
#include <pwd.h>
#include <sys/statvfs.h>
#include <time.h>

#include "../plat_fileop.h"
#include "../plat_safety.h"
#include "../posix/trash.h"

/* The user whose trash it is. The elevated helper (pkexec) works for the user who started it. */
static uid_t trash_user(char *data, size_t cap) {
    const char *u = geteuid() == 0 ? getenv("PKEXEC_UID") : NULL;
    if (u && *u) {
        uid_t id = (uid_t)strtoul(u, NULL, 10);
        struct passwd *p = getpwuid(id);
        if (p && p->pw_dir && p->pw_dir[0] == '/') {
            snprintf(data, cap, "%s/.local/share", p->pw_dir);
            return id;
        }
    }
    px_xdg("XDG_DATA_HOME", ".local/share", data, cap);
    return getuid();
}

static void own(const char *path, uid_t uid) {
    if (geteuid() || !uid) return;
    struct passwd *p = getpwuid(uid);
    if (lchown(path, uid, p ? p->pw_gid : (gid_t)-1)) {}
}

static bool make_trash(const char *trash, uid_t uid) {
    static const char *const sub[] = { "", "/files", "/info" };
    for (int i = 0; i < 3; i++) {
        char p[PATH_MAX];
        struct stat st;
        snprintf(p, sizeof p, "%s%s", trash, sub[i]);
        if (mkdir(p, 0700) == 0) own(p, uid);
        else if (errno != EEXIST) return false;
        if (lstat(p, &st) || !S_ISDIR(st.st_mode) || (st.st_uid != uid && geteuid())) return errno = EACCES, false;
    }
    return true;
}

static bool home_trash(char *out, size_t cap, uid_t *uid) {
    char data[PATH_MAX - 8];
    *uid = trash_user(data, sizeof data);
    int e = px_make_dirs(data, 0700);
    if (e && e != EEXIST) return errno = e, false;
    snprintf(out, cap, "%s/Trash", data);
    return make_trash(out, *uid);
}

/* The trash folder of the volume that is mounted at top. make: make it when it is not there. */
static bool volume_trash(const char *top, uid_t uid, bool make, char *out, size_t cap) {
    char shared[PATH_MAX];
    struct stat st;
    const char *base = strcmp(top, "/") ? top : "";
    snprintf(shared, sizeof shared, "%s/.Trash", base);
    /* the administrator's shared folder is good only with the sticky bit, and never when it is a link */
    if (lstat(shared, &st) == 0 && S_ISDIR(st.st_mode) && (st.st_mode & S_ISVTX)) {
        snprintf(out, cap, "%s/.Trash/%u", base, (unsigned)uid);
        if (make ? make_trash(out, uid) : lstat(out, &st) == 0 && S_ISDIR(st.st_mode)) return true;
    }
    snprintf(out, cap, "%s/.Trash-%u", base, (unsigned)uid);
    return make ? make_trash(out, uid) : lstat(out, &st) == 0 && S_ISDIR(st.st_mode) && st.st_uid == uid;
}

/* ---- the record ---- */

static void encode(const char *path, char *out, size_t cap) {
    size_t n = 0;
    for (; *path && n + 4 < cap; path++) {
        unsigned char c = (unsigned char)*path;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || strchr("/-_.~!$&'()*+,;=:@", c)) out[n++] = (char)c;
        else n += (size_t)sprintf(out + n, "%%%02X", c);
    }
    out[n] = 0;
}
static int hex(int c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }
static void decode(char *s) {
    char *o = s;
    for (; *s; s++) {
        int a, b;
        if (*s == '%' && (a = hex(s[1])) >= 0 && (b = hex(s[2])) >= 0 && (a || b)) { *o++ = (char)(a << 4 | b); s += 2; }
        else *o++ = *s;
    }
    *o = 0;
}

/* The volume of a trash folder: "/media/usb" for "/media/usb/.Trash-1000". False for the home trash. */
static bool top_of(const char *trash, char *out, size_t cap) {
    snprintf(out, cap, "%s", trash);
    char *leaf = strrchr(out, '/');
    if (!leaf) return false;
    if (strncmp(leaf, "/.Trash-", 8)) {
        *leaf = 0;
        leaf = strrchr(out, '/');
        if (!leaf || strcmp(leaf, "/.Trash")) return false;
    }
    *leaf = 0;
    return true;
}

static bool read_record(const char *trash, const char *name, char *original, size_t cap, uint64_t *deleted) {
    char p[PATH_MAX], line[PATH_MAX * 3 + 16];
    snprintf(p, sizeof p, "%s/info/%s.trashinfo", trash, name);
    FILE *f = fopen(p, "re");
    if (!f) return false;
    bool path = false, in = false;
    *deleted = 0;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (line[0] == '[') { in = !strcmp(line, "[Trash Info]"); continue; }
        if (!in) continue;
        if (!path && !strncmp(line, "Path=", 5)) {
            decode(line + 5);
            char top[PATH_MAX];
            if (line[5] == '/') snprintf(original, cap, "%s", line + 5);
            else if (top_of(trash, top, sizeof top)) snprintf(original, cap, "%s/%s", top, line + 5);
            else continue;
            path = true;
        } else if (!*deleted && !strncmp(line, "DeletionDate=", 13)) {
            struct tm t = { .tm_isdst = -1 };
            if (sscanf(line + 13, "%d-%d-%dT%d:%d:%d", &t.tm_year, &t.tm_mon, &t.tm_mday, &t.tm_hour, &t.tm_min, &t.tm_sec) == 6) {
                t.tm_year -= 1900;
                t.tm_mon--;
                time_t s = mktime(&t);
                if (s != (time_t)-1) *deleted = px_filetime(s, 0);
            }
        }
    }
    fclose(f);
    return path;
}

/* ---- to the trash ---- */

int px_trash(const char *path, PlatAtomic *cancel, void (*on_bytes)(void *user, uint64_t n), void *user, char **made) {
    char trash[PATH_MAX], top[PATH_MAX], real[PATH_MAX], full[PATH_MAX], text[PATH_MAX * 3], data[PATH_MAX - 8];
    struct stat st, h;
    uid_t uid;
    *made = NULL;
    if (lstat(path, &st)) return errno;
    /* the real path of the folder, and the name as it is: a link goes to the trash, not its target */
    const char *leaf = strrchr(path, '/');
    if (!leaf || !leaf[1]) return EINVAL;
    snprintf(full, sizeof full, "%.*s", leaf == path ? 1 : (int)(leaf - path), path);
    if (!realpath(full, real)) return errno;
    if ((size_t)snprintf(full, sizeof full, "%s%s", strcmp(real, "/") ? real : "", leaf) >= sizeof full) return ENAMETOOLONG;
    if (access(real, W_OK | X_OK)) return errno;       /* no record for an item that cannot move */

    const char *record = full;
    bool copy = false;
    uid = trash_user(data, sizeof data);
    LxMount m;
    bool home = home_trash(trash, sizeof trash, &uid) && stat(trash, &h) == 0;
    if (!home || h.st_dev != st.st_dev) {
        char other[PATH_MAX];
        if (lx_mount_at(real, &m) && volume_trash(m.path, uid, true, other, sizeof other)) {
            struct stat o;
            if (stat(other, &o) == 0 && o.st_dev == st.st_dev) {
                snprintf(trash, sizeof trash, "%s", other);
                snprintf(top, sizeof top, "%s", strcmp(m.path, "/") ? m.path : "");
                size_t n = strlen(top);
                if (!strncmp(full, top, n) && full[n] == '/') record = full + n + 1;
                home = false;
            } else copy = true;
        } else copy = true;
        if (copy && !home) return EACCES;
    }

    /* the record first: its name decides the name of the item */
    char name[NAME_MAX + 1], info[PATH_MAX], file[PATH_MAX];
    const char *dot = S_ISDIR(st.st_mode) ? NULL : strrchr(leaf + 1, '.');
    if (dot == leaf + 1) dot = NULL;
    int fd = -1;
    for (int i = 1; fd < 0; i++) {
        if (i == 1) snprintf(name, sizeof name, "%.*s", NAME_MAX - 10, leaf + 1);
        else {
            int stem = dot ? (int)(dot - leaf - 1) : (int)strlen(leaf + 1), rest = dot ? (int)strlen(dot) : 0;
            if (rest > 60) { rest = 0; stem = (int)strlen(leaf + 1); }
            if (stem > NAME_MAX - 24 - rest) stem = NAME_MAX - 24 - rest;
            snprintf(name, sizeof name, "%.*s.%d%.*s", stem, leaf + 1, i, rest, dot ? dot : "");
        }
        snprintf(info, sizeof info, "%s/info/%s.trashinfo", trash, name);
        snprintf(file, sizeof file, "%s/files/%s", trash, name);
        struct stat t;
        if (lstat(file, &t) == 0) { if (i > 100000) return EEXIST; continue; }
        fd = open(info, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        if (fd < 0 && (errno != EEXIST || i > 100000)) return errno;
    }
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    encode(record, text, sizeof text);
    int e = dprintf(fd, "[Trash Info]\nPath=%s\nDeletionDate=%04d-%02d-%02dT%02d:%02d:%02d\n", text, tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                    tm.tm_hour, tm.tm_min, tm.tm_sec) < 0 ? errno : 0;
    if (close(fd) && !e) e = errno;
    own(info, uid);
    if (!e && !copy) {
        e = px_rename_new(full, file);
        if (e == EACCES && S_ISDIR(st.st_mode) && !(st.st_mode & 0200) && st.st_uid == geteuid()) {   /* a folder that is read-only */
            if (chmod(full, st.st_mode | 0200) == 0) {
                e = px_rename_new(full, file);
                chmod(e ? full : file, st.st_mode & 07777);
            }
        }
        if (e == EXDEV) copy = home;                   /* two mounts of one volume */
    }
    if (copy) {
        e = px_copy_tree(full, file, cancel, on_bytes, user);
        if (!e && (e = px_delete_tree(AT_FDCWD, full)) != 0) {
            /* a part of the source stayed: the copy is the only full one, so it stays too */
            struct stat t;
            if (lstat(full, &t)) e = 0;
        }
        struct stat t;
        if (e && lstat(file, &t) == 0) return e;       /* the record stays with it */
    }
    if (e) { unlink(info); return e; }
    if (geteuid() == 0) own(file, uid);
    *made = strdup(file);
    return 0;
}

/* ---- from the trash ---- */

/* Splits ".../Trash/files/name". False when the path is not an item of a trash folder. */
static bool split(const char *path, char *trash, size_t cap, const char **name) {
    const char *leaf = strrchr(path, '/');
    if (!leaf || !leaf[1] || !strcmp(leaf, "/.") || !strcmp(leaf, "/..") || leaf - path < 7 || strncmp(leaf - 6, "/files", 6)) return false;
    if (strstr(path, "/../") || strstr(path, "/./")) return false;
    snprintf(trash, cap, "%.*s", (int)(leaf - 6 - path), path);
    const char *t = strrchr(trash, '/');
    char top[PATH_MAX], info[PATH_MAX];
    struct stat st;
    if (!t || (strcmp(t, "/Trash") && !top_of(trash, top, sizeof top))) return false;
    snprintf(info, sizeof info, "%s/info", trash);
    if (lstat(info, &st) || !S_ISDIR(st.st_mode)) return false;
    *name = leaf + 1;
    return true;
}

uint32_t plat_recycle_restore(const PlatChar *recycled, const PlatChar *to) {
    PxPath p, t;
    char trash[PATH_MAX], info[PATH_MAX];
    const char *name;
    if (!recycled || !to || !px_path(&p, recycled)) return PLAT_ERR_INVALID_PARAMETER;
    if (!split(p.s, trash, sizeof trash, &name)) { px_path_free(&p); return PLAT_ERR_INVALID_PARAMETER; }
    uint32_t r;
    if (!px_path(&t, to)) r = plat_last_error();
    else {
        snprintf(info, sizeof info, "%s/info/%s.trashinfo", trash, name);
        int e = px_rename_new(p.s, t.s);
        if (e == EXDEV) {                              /* it was copied to the home trash */
            e = px_copy_tree(p.s, t.s, NULL, NULL, NULL);
            if (!e) px_delete_tree(AT_FDCWD, p.s);
        }
        if (!e) unlink(info);
        r = e == EEXIST ? PLAT_ERR_ALREADY_EXISTS : e ? px_err_of(e) : 0;
        px_path_free(&t);
    }
    px_path_free(&p);
    return r;
}

uint32_t plat_recycle_purge(const PlatChar *recycled) {
    PxPath p;
    char trash[PATH_MAX], info[PATH_MAX];
    const char *name;
    if (!recycled || !px_path(&p, recycled)) return PLAT_ERR_INVALID_PARAMETER;
    uint32_t r = PLAT_ERR_INVALID_PARAMETER;
    if (split(p.s, trash, sizeof trash, &name)) {
        snprintf(info, sizeof info, "%s/info/%s.trashinfo", trash, name);
        int e = px_delete_tree(AT_FDCWD, p.s);
        if (e && e != ENOENT) r = px_err_of(e);
        else if (unlink(info) && (errno != ENOENT || e)) r = px_err_of(errno);
        else r = 0;
    }
    px_path_free(&p);
    return r;
}

/* ---- the list ---- */

static void add_bin(PlatChar ***v, int *n, const char *path) {
    PlatChar **m = realloc(*v, sizeof *m * (size_t)(*n + 1));
    if (!m) return;
    *v = m;
    if ((m[*n] = px_wide(path)) != NULL) (*n)++;
}

int plat_recycle_bins(PlatChar ***out) {
    char trash[PATH_MAX], data[PATH_MAX - 8];
    int n = 0;
    *out = NULL;
    uid_t uid = trash_user(data, sizeof data);
    struct stat st;
    snprintf(trash, sizeof trash, "%s/Trash", data);
    if (stat(trash, &st) == 0) add_bin(out, &n, trash);
    LxMount *m;
    int mounts = lx_mounts(&m);
    for (int i = 0; i < mounts; i++) {
        bool seen = lx_is_network(m[i].type) || !strcmp(m[i].type, "proc") || !strcmp(m[i].type, "sysfs") || !strncmp(m[i].type, "cgroup", 6);
        for (int k = 0; k < i && !seen; k++) seen = !strcmp(m[k].path, m[i].path);
        if (!seen && volume_trash(m[i].path, uid, false, trash, sizeof trash)) add_bin(out, &n, trash);
    }
    if (mounts > 0) free(m);
    return n;
}

static uint64_t tree_size(int at, const char *name, int depth) {
    struct stat st;
    if (depth > 256 || fstatat(at, name, &st, AT_SYMLINK_NOFOLLOW)) return 0;
    if (!S_ISDIR(st.st_mode)) return (uint64_t)st.st_size;
    int fd = openat(at, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    DIR *d = fd >= 0 ? fdopendir(fd) : NULL;
    uint64_t n = 0;
    if (!d) { if (fd >= 0) close(fd); return 0; }
    for (struct dirent *e; (e = readdir(d)) != NULL; )
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) n += tree_size(dirfd(d), e->d_name, depth + 1);
    closedir(d);
    return n;
}

int plat_recycle_list(const PlatChar *bin, PlatRecycledFn fn, void *user) {
    PxPath p;
    char dir[PATH_MAX], info[PATH_MAX], *original = malloc(PATH_MAX);
    int n = -1;
    if (!original || !px_path(&p, bin)) { free(original); return -1; }
    snprintf(dir, sizeof dir, "%s/files", p.s);
    snprintf(info, sizeof info, "%s/info", p.s);
    struct stat st;
    DIR *d = stat(info, &st) == 0 ? opendir(dir) : NULL;
    if (d) {
        n = 0;
        for (struct dirent *e; (e = readdir(d)) != NULL; ) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            PlatRecycled r = { 0 };
            if (!read_record(p.s, e->d_name, original, PATH_MAX, &r.deleted)) continue;
            char full[PATH_MAX];
            if ((size_t)snprintf(full, sizeof full, "%s/%s", dir, e->d_name) >= sizeof full || lstat(full, &st)) continue;
            r.dir = S_ISDIR(st.st_mode);
            r.size = tree_size(dirfd(d), e->d_name, 0);
            PlatChar *a = px_wide(full), *b = px_wide(original);
            r.recycled = a;
            r.original = b;
            bool on = a && b && fn(user, &r);
            free(a);
            free(b);
            if (!on) break;
            n++;
        }
        closedir(d);
    }
    free(original);
    px_path_free(&p);
    return n;
}
void plat_recycle_changed(void) {}
