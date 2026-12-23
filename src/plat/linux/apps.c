/* apps.c: applications for a type, and the owner and permissions of items (plat_apps.h). */
#include "desktop.h"

#include "../plat_apps.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

bool plat_item_type(const PlatChar *path, char *mime, int mime_cap, char *text, int text_cap) {
    PxPath p;
    struct stat st;
    if (!px_path(&p, path)) return false;
    bool ok = stat(p.s, &st) == 0;
    if (!ok) px_errno();
    else {
        const char *leaf = strrchr(p.s, '/');
        snprintf(mime, (size_t)mime_cap, "%s", lx_mime(leaf ? leaf + 1 : p.s, p.s, S_ISDIR(st.st_mode)));
        text[0] = 0;
        lx_mime_text(mime, text, (size_t)text_cap);
    }
    px_path_free(&p);
    return ok;
}

static int add(PlatApp *o, int n, const LxApp *a, int k) {
    for (int i = 0; i < k; i++) {
        bool have = false;
        for (int j = 0; j < n && !have; j++) have = !strcmp(o[j].id, a[i].id);
        if (have) continue;
        snprintf(o[n].id, sizeof o[n].id, "%s", a[i].id);
        snprintf(o[n].name, sizeof o[n].name, "%s", a[i].name);
        n++;
    }
    return n;
}

int plat_apps_for(const char *mime, bool all, PlatApp **out, int *main_count) {
    LxApp *a = NULL, *b = NULL;
    int na = lx_apps_for(mime, &a), nb = all ? lx_apps_all(&b) : 0, n = 0;
    *out = na + nb ? calloc((size_t)(na + nb), sizeof **out) : NULL;
    if (*out) n = add(*out, 0, a, na);
    if (main_count) *main_count = n;
    if (*out) n = add(*out, n, b, nb);
    free(a);
    free(b);
    return n;
}

bool plat_app_open(const char *id, const PlatChar *const *paths, int count) {
    LxApp a;
    if (!lx_app_read(id, &a)) return px_fail(PLAT_ERR_FILE_NOT_FOUND);
    char **v = calloc((size_t)count + 1, sizeof *v);
    bool ok = v != NULL;
    for (int i = 0; i < count && ok; i++) ok = (v[i] = px_u8(paths[i])) != NULL;
    if (!ok) px_fail(PLAT_ERR_NOT_ENOUGH_MEMORY);
    /* an application that takes one file starts once for each file */
    bool many = strstr(a.exec, "%F") || strstr(a.exec, "%U");
    for (int i = 0; ok && i < (many ? 1 : count); i++) ok = lx_app_start(&a, (const char *const *)v + i, many ? count : 1, NULL);
    PlatErr e = plat_last_error();
    for (int i = 0; v && i < count; i++) free(v[i]);
    free(v);
    plat_set_last_error(e);
    return ok;
}

void plat_apps_names(void (*each)(void *user, const char *name), void *user) {
    LxApp *a;
    int n = lx_apps_menu(&a);
    for (int i = 0; i < n; i++) each(user, a[i].name);
    free(a);
}
bool plat_app_set_default(const char *mime, const char *id) { return lx_app_set_default(mime, id); }

bool plat_perms_get(const PlatChar *path, PlatPerms *out) {
    PxPath p;
    struct stat st, to;
    PxStat s;
    char b[4096];
    memset(out, 0, sizeof *out);
    if (!px_path(&p, path)) return false;
    bool ok = lstat(p.s, &st) == 0 && px_stat_at(AT_FDCWD, p.s, false, &s);
    if (!ok) px_errno();
    else {
        out->link = S_ISLNK(st.st_mode);
        if (!out->link || stat(p.s, &to)) to = st;
        out->folder = S_ISDIR(to.st_mode);
        out->mode = to.st_mode & 0777;
        out->own = geteuid() == 0 || to.st_uid == geteuid();
        out->created = s.created == s.written && !s.created ? 0 : s.created;
        out->accessed = s.accessed;
        out->modified = s.written;
        out->on_disk = (uint64_t)st.st_blocks * 512;
        struct passwd pw, *pr = NULL;
        struct group gr, *gp = NULL;
        if (!getpwuid_r(st.st_uid, &pw, b, sizeof b, &pr) && pr) snprintf(out->owner, sizeof out->owner, "%s", pr->pw_name);
        else snprintf(out->owner, sizeof out->owner, "%u", (unsigned)st.st_uid);
        if (!getgrgid_r(st.st_gid, &gr, b, sizeof b, &gp) && gp) snprintf(out->group, sizeof out->group, "%s", gp->gr_name);
        else snprintf(out->group, sizeof out->group, "%u", (unsigned)st.st_gid);
    }
    px_path_free(&p);
    return ok;
}

/* One item of an open folder (or a path with AT_FDCWD). top: the item that the user selected. 0 or an errno value. */
static int set_one(int at, const char *name, mode_t mode, mode_t mask, bool deep, bool top) {
    struct stat st;
    int first = 0;
    if (fstatat(at, name, &st, top ? 0 : AT_SYMLINK_NOFOLLOW)) return errno;
    if (S_ISLNK(st.st_mode)) return 0;
    mode_t want = (st.st_mode & 07777 & ~mask) | (mode & mask);
    if (!top && S_ISREG(st.st_mode) && !(st.st_mode & 0111)) want = (want & ~(mode_t)0111) | (st.st_mode & 0111);
    bool dir = S_ISDIR(st.st_mode);
    /* the new permissions can close the folder, so they come last then */
    bool before = !dir || !deep || (want & 0500) == 0500;
    if (before && want != (st.st_mode & 07777) && fchmodat(at, name, want, 0)) first = errno;
    if (dir && deep) {
        int fd = openat(at, name, O_RDONLY | O_DIRECTORY | O_CLOEXEC | (top ? 0 : O_NOFOLLOW));
        DIR *d = fd >= 0 ? fdopendir(fd) : NULL;
        if (!d) {
            if (!first) first = errno;
            if (fd >= 0) close(fd);
        } else {
            for (struct dirent *e; (e = readdir(d)) != NULL; ) {
                if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
                int r = set_one(dirfd(d), e->d_name, mode, mask, true, false);
                if (r && !first) first = r;
            }
            closedir(d);
        }
    }
    if (!before && want != (st.st_mode & 07777) && fchmodat(at, name, want, 0) && !first) first = errno;
    return first;
}

bool plat_perms_set(const PlatChar *path, uint32_t mode, uint32_t mask, bool deep) {
    PxPath p;
    if (!px_path(&p, path)) return false;
    int e = px_protected(p.s) && deep ? EPERM : set_one(AT_FDCWD, p.s, mode & 0777, mask & 0777, deep, true);
    px_path_free(&p);
    return e ? px_fail(px_err_of(e)) : true;
}
