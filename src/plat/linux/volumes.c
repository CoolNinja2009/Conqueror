/* volumes.c: the mounted disks from /proc/self/mountinfo (plat_file.h, plat_fsinfo.h). */
#include "linux.h"

#include <dirent.h>
#include <sys/statvfs.h>
#include <sys/sysmacros.h>

/* A field of mountinfo: spaces and other signs are octal (\040). */
static void unescape(char *s) {
    char *o = s;
    for (; *s; s++) {
        if (s[0] == '\\' && s[1] >= '0' && s[1] <= '3' && s[2] >= '0' && s[2] <= '7' && s[3] >= '0' && s[3] <= '7') {
            *o++ = (char)((s[1] - '0') << 6 | (s[2] - '0') << 3 | (s[3] - '0'));
            s += 3;
        } else *o++ = *s;
    }
    *o = 0;
}

int lx_mounts(LxMount **out) { return lx_mounts_of("/proc/self/mountinfo", out); }
int lx_mounts_of(const char *file, LxMount **out) {
    *out = NULL;
    FILE *f = fopen(file, "re");
    if (!f) return 0;
    LxMount *m = NULL;
    int n = 0, cap = 0;
    char *line = NULL;
    size_t room = 0;
    while (getline(&line, &room, f) > 0) {
        unsigned major, minor;
        char *save, *parts[64];
        int k = 0;
        for (char *t = strtok_r(line, " \n", &save); t && k < 64; t = strtok_r(NULL, " \n", &save)) parts[k++] = t;
        int dash = 6;
        while (dash < k && strcmp(parts[dash], "-")) dash++;
        if (dash + 3 >= k + 0 && dash + 2 >= k) continue;
        if (sscanf(parts[2], "%u:%u", &major, &minor) != 2) continue;
        if (n == cap) {
            LxMount *more = realloc(m, sizeof *m * (size_t)(cap = cap ? cap * 2 : 64));
            if (!more) break;
            m = more;
        }
        LxMount *x = &m[n++];
        memset(x, 0, sizeof *x);
        x->dev = makedev(major, minor);
        unescape(parts[3]);
        unescape(parts[4]);
        unescape(parts[dash + 2]);
        snprintf(x->root, sizeof x->root, "%s", parts[3]);
        snprintf(x->path, sizeof x->path, "%s", parts[4]);
        snprintf(x->type, sizeof x->type, "%s", parts[dash + 1]);
        snprintf(x->source, sizeof x->source, "%s", parts[dash + 2]);
        x->read_only = !strncmp(parts[5], "ro", 2);
    }
    free(line);
    fclose(f);
    *out = m;
    return n;
}

bool lx_is_network(const char *type) {
    static const char *const T[] = { "nfs", "nfs4", "cifs", "smb3", "smbfs", "sshfs", "fuse.sshfs", "fuse.rclone", "fuse.s3fs", "davfs",
                                     "fuse.davfs2", "9p", "afs", "ceph", "glusterfs", "fuse.glusterfs", "ncpfs", "fuse.gvfsd-fuse", "vboxsf", "prl_fs" };
    for (size_t i = 0; i < sizeof T / sizeof T[0]; i++) if (!strcmp(type, T[i])) return true;
    return false;
}

/* The mounts of the system itself: they are not places of the user. */
static bool system_type(const char *t) {
    static const char *const T[] = { "proc", "sysfs", "devtmpfs", "devpts", "tmpfs", "ramfs", "cgroup", "cgroup2", "pstore", "bpf", "debugfs",
                                     "tracefs", "securityfs", "configfs", "fusectl", "mqueue", "hugetlbfs", "autofs", "binfmt_misc",
                                     "efivarfs", "rpc_pipefs", "nsfs", "squashfs", "overlay", "selinuxfs", "fuse.portal",
                                     "fuse.gvfsd-fuse", "fuse.conqueror", "fuse.snapfuse", "fuse.lxcfs", "rootfs", "nfsd", "dmaengine" };
    for (size_t i = 0; i < sizeof T / sizeof T[0]; i++) if (!strcmp(t, T[i])) return true;
    return false;
}
static bool below(const char *path, const char *dir) {
    size_t n = strlen(dir);
    return !strncmp(path, dir, n) && (path[n] == '/' || !path[n]);
}
static bool system_place(const char *p) {
    static const char *const D[] = { "/boot", "/efi", "/proc", "/sys", "/dev", "/snap", "/var/snap", "/var/lib", "/usr", "/etc", "/nix/store", "/sysroot", "/ostree" };
    for (size_t i = 0; i < sizeof D / sizeof D[0]; i++) if (below(p, D[i])) return true;
    if (strstr(p, "/.")) return true;                         /* below a hidden folder: a program uses it, not the user */
    return below(p, "/run") && !below(p, "/run/media");
}

const LxMount *lx_mount_of(const LxMount *m, int n, const char *path) {
    const LxMount *best = NULL;
    size_t len = 0;
    for (int i = 0; i < n; i++) {
        size_t k = strlen(m[i].path);
        bool in = k == 1 ? path[0] == '/' : below(path, m[i].path);
        if (in && k >= len) { best = &m[i]; len = k; }         /* a later mount hides an earlier one */
    }
    return best;
}

/* The places that the list of drives shows. A mount of a folder of another mount (bind, btrfs) is a part of a disk that is
 * there already. */
static bool shown(const LxMount *m, int n, int i) {
    const LxMount *x = &m[i];
    if (!strcmp(x->path, "/")) return lx_mount_of(m, n, "/") == x;
    if (system_type(x->type) || system_place(x->path)) return false;
    if (lx_mount_of(m, n, x->path) != x) return false;
    for (int k = 0; k < n; k++) {
        if (k == i || m[k].dev != x->dev || !strcmp(m[k].path, x->path)) continue;
        if (!strcmp(m[k].path, "/")) return false;             /* /home on the disk of "/" */
        if (k < i && !strcmp(m[k].root, "/") && !system_place(m[k].path)) return false;
    }
    return true;
}

/* A mount whose server or program is gone does not answer: a call for it can wait for hours, and it must not stop the list of
 * the other drives. So a thread asks each mount, and the list waits one second at most. A mount that did not answer is not in
 * the list until its thread comes back. */
typedef struct Probe { char path[PATH_MAX]; dev_t dev; bool done, late; int waits; } Probe;      /* late: it did not answer in time */
static pthread_mutex_t probe_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t probe_done = PTHREAD_COND_INITIALIZER;
static Probe *probes[32];

static void *probe_run(void *arg) {
    Probe *p = arg;
    struct statvfs v;
    struct stat st;
    int r = statvfs(p->path, &v) | stat(p->path, &st);
    (void)r;
    pthread_mutex_lock(&probe_lock);
    p->done = true;
    pthread_cond_broadcast(&probe_done);
    pthread_mutex_unlock(&probe_lock);
    return NULL;
}

static bool answers(const LxMount *m) {
    int slot = -1;
    Probe *p = NULL;
    struct timespec end;
    clock_gettime(CLOCK_REALTIME, &end);
    end.tv_sec += 1;
    pthread_mutex_lock(&probe_lock);
    for (int i = 0; i < 32; i++) {
        if (probes[i] && probes[i]->done && !probes[i]->waits) { free(probes[i]); probes[i] = NULL; }
        if (!probes[i]) slot = i;
        else if (probes[i]->dev == m->dev) p = probes[i];      /* another list asks it now */
    }
    pthread_t t;
    pthread_attr_t a;
    if (!p && slot >= 0 && (p = calloc(1, sizeof *p)) != NULL) {
        snprintf(p->path, sizeof p->path, "%s", m->path);
        p->dev = m->dev;
        pthread_attr_init(&a);
        pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
        pthread_attr_setstacksize(&a, 128 << 10);
        if (pthread_create(&t, &a, probe_run, p)) { free(p); p = NULL; }
        else probes[slot] = p;
        pthread_attr_destroy(&a);
    }
    if (p && !p->late) {
        p->waits++;
        while (!p->done && pthread_cond_timedwait(&probe_done, &probe_lock, &end) == 0) {}
        p->waits--;
        if (!p->done) p->late = true;
    }
    const bool ok = p && p->done;
    pthread_mutex_unlock(&probe_lock);
    return ok;
}

int plat_drive_roots(PlatChar *out, int cap, int max) {
    LxMount *m;
    int n = lx_mounts(&m), r = 0;
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < n && r < max; i++) {
            bool root = !strcmp(m[i].path, "/");
            if (root != (pass == 0) || !shown(m, n, i) || (!root && !answers(&m[i]))) continue;
            if (px_wide_into(out + (size_t)r * (size_t)cap, cap, m[i].path)) r++;
        }
    if (!r && max > 0 && cap > 1) { out[0] = L'/'; out[1] = 0; r = 1; }
    free(m);
    return r;
}

/* The mount table for the callers that ask for many paths. It is read again when it is older than a second. */
static PlatLock lock = PLAT_LOCK_INIT;
static LxMount *table;
static int table_n;
static uint64_t table_until;

static bool with_mount(const char *path, LxMount *out) {
    plat_lock(&lock);
    if (plat_ticks_ms() >= table_until) {
        free(table);
        table_n = lx_mounts(&table);
        table_until = plat_ticks_ms() + 1000;
    }
    const LxMount *x = lx_mount_of(table, table_n, path);
    if (x) *out = *x;
    plat_unlock(&lock);
    return x != NULL;
}
bool lx_mount_at(const char *path, LxMount *out) { return with_mount(path, out); }

bool plat_drive_root(const PlatChar *path, PlatChar *out, int cap) {
    PxPath p;
    LxMount m;
    if (cap > 0) out[0] = 0;
    if (!path || path[0] != L'/' || !px_path(&p, path)) return false;
    bool ok = with_mount(p.s, &m) && px_wide_into(out, cap, m.path);
    px_path_free(&p);
    return ok;
}
bool px_is_mount(const char *path) {
    char real[PATH_MAX];
    LxMount m;
    return realpath(path, real) && with_mount(real, &m) && !strcmp(m.path, real);
}
bool plat_volume_root(const PlatChar *path, PlatChar *out, int cap) {
    PxPath p;
    LxMount m;
    if (!px_path(&p, path)) return false;
    char real[PATH_MAX];
    bool ok = with_mount(realpath(p.s, real) ? real : p.s, &m) && px_wide_into(out, cap, m.path);
    px_path_free(&p);
    return ok || px_fail(PLAT_ERR_PATH_NOT_FOUND);
}

/* A number from a file of /sys. */
static long sys_number(const char *path) {
    char b[32] = "";
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t n = read(fd, b, sizeof b - 1);
    close(fd);
    return n > 0 ? strtol(b, NULL, 10) : -1;
}

/* The /sys folder of the disk that a device is a part of. The device of btrfs has no folder there: its source is used. */
bool lx_disk_dir(const LxMount *m, char *out, size_t cap) {
    struct stat st;
    dev_t dev = m->dev;
    if (!major(dev) && (m->source[0] != '/' || stat(m->source, &st) || !S_ISBLK(st.st_mode))) return false;
    if (!major(dev)) dev = st.st_rdev;
    char link[64], real[PATH_MAX];
    snprintf(link, sizeof link, "/sys/dev/block/%u:%u", major(dev), minor(dev));
    if (!realpath(link, real)) return false;
    char part[PATH_MAX + 16];
    snprintf(part, sizeof part, "%s/partition", real);
    if (access(part, F_OK) == 0) { char *s = strrchr(real, '/'); if (s) *s = 0; }
    snprintf(out, cap, "%s", real);
    return true;
}

PlatDriveType plat_drive_type(const PlatChar *root) {
    PxPath p;
    LxMount m;
    if (!px_path(&p, root)) return PLAT_DRIVE_UNKNOWN;
    bool ok = with_mount(p.s, &m);
    if (!ok || (strcmp(m.path, p.s) && access(p.s, F_OK))) { px_path_free(&p); return PLAT_DRIVE_NONE; }
    px_path_free(&p);
    if (lx_is_network(m.type)) return PLAT_DRIVE_REMOTE;
    if (!strcmp(m.type, "iso9660") || !strcmp(m.type, "udf")) return PLAT_DRIVE_CDROM;
    char disk[PATH_MAX], f[PATH_MAX + 32];
    if (strcmp(m.path, "/") && lx_disk_dir(&m, disk, sizeof disk)) {
        snprintf(f, sizeof f, "%s/removable", disk);
        if (sys_number(f) == 1 || strstr(disk, "/usb")) return PLAT_DRIVE_REMOVABLE;
    }
    return PLAT_DRIVE_FIXED;
}

bool plat_drive_bytes(const PlatChar *root, uint64_t *in, uint64_t *written) {
    PxPath p;
    LxMount m;
    char disk[PATH_MAX], f[PATH_MAX + 32];
    if (!px_path(&p, root)) return false;
    bool ok = with_mount(p.s, &m) && lx_disk_dir(&m, disk, sizeof disk);
    px_path_free(&p);
    if (!ok) return px_fail(PLAT_ERR_NOT_SUPPORTED);
    snprintf(f, sizeof f, "%s/stat", disk);
    FILE *s = fopen(f, "re");
    unsigned long long v[7] = { 0 };
    ok = s && fscanf(s, "%llu %llu %llu %llu %llu %llu %llu", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6]) == 7;
    if (s) fclose(s);
    if (!ok) return px_fail(PLAT_ERR_NOT_SUPPORTED);
    *in = v[2] * 512;                                          /* the unit is always 512 bytes */
    *written = v[6] * 512;
    return true;
}

/* udev makes a link with the label for each volume. A character that a name cannot have is "\x20". */
bool lx_label(const LxMount *m, wchar_t *out, int cap) {
    char dev[PATH_MAX], to[PATH_MAX], link[PATH_MAX], name[256];
    DIR *d = strncmp(m->source, "/dev/", 5) ? NULL : opendir("/dev/disk/by-label");
    bool ok = false;
    if (!d) return false;
    if (realpath(m->source, dev))
        for (struct dirent *e; !ok && (e = readdir(d)) != NULL; ) {
            if (e->d_name[0] == '.') continue;
            snprintf(link, sizeof link, "/dev/disk/by-label/%s", e->d_name);
            if (!realpath(link, to) || strcmp(to, dev)) continue;
            size_t o = 0;
            for (const char *s = e->d_name; *s && o + 1 < sizeof name; s++) {
                unsigned c;
                if (s[0] == '\\' && s[1] == 'x' && sscanf(s + 2, "%2x", &c) == 1) { name[o++] = (char)c; s += 3; }
                else name[o++] = *s;
            }
            name[o] = 0;
            ok = px_wide_into(out, cap, name) > 0;
        }
    closedir(d);
    return ok;
}
