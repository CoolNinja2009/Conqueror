/* disks.c: the disks of the PC (plat_disks.h) from UDisks2, or from /sys/block when UDisks2 is not there. Only reads.
 *
 * One GetManagedObjects call gives all disks, partitions and file systems. The kernel gives what UDisks2 does not know: which devices the
 * running system needs, the sector size and the disk that a device number means. The changes are in disks_session.c. */
#include "disks_lx.h"

#include <dirent.h>
#include <stdarg.h>
#include <sys/inotify.h>
#include <poll.h>
#include <sys/statvfs.h>
#include <sys/sysmacros.h>

const char *lx_disks_root = "";

/* ---- text ---- */

void lx_put(LxText *t, const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    int k = vsnprintf(NULL, 0, fmt, a);
    va_end(a);
    if (k < 0 || t->failed) return;
    if (t->n + (size_t)k + 1 > t->cap) {
        size_t cap = (t->n + (size_t)k + 1) * 2 + 256;
        char *more = realloc(t->s, cap);
        if (!more) { t->failed = true; return; }
        t->s = more;
        t->cap = cap;
    }
    va_start(a, fmt);
    vsnprintf(t->s + t->n, t->cap - t->n, fmt, a);
    va_end(a);
    t->n += (size_t)k;
}

/* The bytes of one valid UTF-8 character, 0 when it is not valid. */
static int utf8(const unsigned char *s) {
    int n = s[0] < 0x80 ? 1 : s[0] >= 0xc2 && s[0] < 0xe0 ? 2 : s[0] >= 0xe0 && s[0] < 0xf0 ? 3 : s[0] >= 0xf0 && s[0] < 0xf5 ? 4 : 0;
    for (int i = 1; i < n; i++) if ((s[i] & 0xc0) != 0x80) return 0;
    if (n == 3 && ((s[0] == 0xe0 && s[1] < 0xa0) || (s[0] == 0xed && s[1] >= 0xa0))) return 0;
    if (n == 4 && ((s[0] == 0xf0 && s[1] < 0x90) || (s[0] == 0xf4 && s[1] >= 0x90))) return 0;
    return n;
}
void lx_put_json(LxText *t, const char *s) {
    if (!s) { lx_put(t, "null"); return; }
    lx_put(t, "\"");
    while (*s) {
        unsigned char c = (unsigned char)*s;
        int n = utf8((const unsigned char *)s);
        if (c == '"' || c == '\\') lx_put(t, "\\%c", c);
        else if (c < 0x20 || c == 0x7f) lx_put(t, "\\u%04x", c);
        else if (!n) lx_put(t, "?");
        else lx_put(t, "%.*s", n, s);
        s += n ? n : 1;
    }
    lx_put(t, "\"");
}

static void copy_text(char *out, size_t cap, const char *s) {
    size_t n = strlen(s);
    if (n >= cap) {
        n = cap - 1;
        while (n && ((unsigned char)s[n] & 0xc0) == 0x80) n--;       /* not in the middle of a character */
    }
    memmove(out, s, n);
    out[n] = 0;
}
#define COPY(to, from) copy_text(to, sizeof (to), from)
static void trim(char *s) {
    size_t n = strlen(s), i = 0;
    while (n && (unsigned char)s[n - 1] <= ' ') s[--n] = 0;
    while (s[i] && (unsigned char)s[i] <= ' ') i++;
    memmove(s, s + i, n - i + 1);
}
static void lower(char *s) { for (; *s; s++) if (*s >= 'A' && *s <= 'Z') *s = (char)(*s + 32); }

/* ---- the kernel ---- */

static bool read_text(const char *path, char *out, size_t cap) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    ssize_t n = fd < 0 ? -1 : read(fd, out, cap - 1);
    if (fd >= 0) close(fd);
    out[n > 0 ? n : 0] = 0;
    return n >= 0;
}
static bool read_line(const char *path, char *out, size_t cap) {
    bool ok = read_text(path, out, cap);
    out[strcspn(out, "\n")] = 0;
    trim(out);
    return ok;
}
bool lx_sys_dir(dev_t dev, char *out, size_t cap) {
    char link[PATH_MAX], real[PATH_MAX];
    snprintf(link, sizeof link, "%s/sys/dev/block/%u:%u", lx_disks_root, major(dev), minor(dev));
    out[0] = 0;
    if (!realpath(link, real) || strlen(real) >= cap) return false;
    strcpy(out, real);
    return true;
}
bool lx_sys_text(dev_t dev, const char *file, char *out, size_t cap) {
    char dir[PATH_MAX], path[PATH_MAX + 64];
    out[0] = 0;
    if (!lx_sys_dir(dev, dir, sizeof dir)) return false;
    snprintf(path, sizeof path, "%s/%s", dir, file);
    return read_line(path, out, cap);
}
static uint64_t dir_number(const char *dir, const char *file, uint64_t def) {
    char path[PATH_MAX + 300], b[64];
    snprintf(path, sizeof path, "%s/%s", dir, file);
    return read_line(path, b, sizeof b) && b[0] ? strtoull(b, NULL, 10) : def;
}
static bool dir_dev(const char *dir, dev_t *out) {
    char path[PATH_MAX + 300], b[64];
    unsigned ma, mi;
    snprintf(path, sizeof path, "%s/dev", dir);
    if (!read_line(path, b, sizeof b) || sscanf(b, "%u:%u", &ma, &mi) != 2) return false;
    *out = makedev(ma, mi);
    return true;
}

/* The udev database of a device: lines "E:KEY=value". All users can read it. */
typedef struct Udev { char *text; } Udev;
static Udev udev_read(dev_t dev) {
    char path[PATH_MAX];
    Udev u = { malloc(16384) };
    snprintf(path, sizeof path, "%s/run/udev/data/b%u:%u", lx_disks_root, major(dev), minor(dev));
    if (u.text) read_text(path, u.text, 16384);
    return u;
}
static bool udev_get(const Udev *u, const char *key, char *out, size_t cap) {
    size_t k = strlen(key);
    out[0] = 0;
    for (const char *s = u->text; s && *s; ) {
        const char *end = strchrnul(s, '\n');
        if (!strncmp(s, "E:", 2) && !strncmp(s + 2, key, k) && s[2 + k] == '=') {
            const char *v = s + 3 + k;
            size_t n = (size_t)(end - v);
            if (n >= cap) return false;
            memcpy(out, v, n);
            out[n] = 0;
            return true;
        }
        s = *end ? end + 1 : end;
    }
    return false;
}
/* udev writes special characters as "\x20". */
static void udev_plain(char *s) {
    char *o = s;
    unsigned c;
    while (*s) {
        if (s[0] == '\\' && s[1] == 'x' && sscanf(s + 2, "%2x", &c) == 1) { *o++ = (char)c; s += 4; }
        else *o++ = *s++;
    }
    *o = 0;
}

static void devs_add(LxDevs *s, dev_t d) {
    if (lx_devs_has(s, d)) return;
    if (s->n < (int)(sizeof s->d / sizeof *s->d)) s->d[s->n++] = d;
    else s->unknown = true;
}
bool lx_devs_has(const LxDevs *s, dev_t d) {
    for (int i = 0; i < s->n; i++) if (s->d[i] == d) return true;
    return false;
}

typedef struct Mounts { LxMount *m; int n; } Mounts;
static Mounts mounts_read(void) {
    char path[PATH_MAX];
    Mounts t;
    snprintf(path, sizeof path, "%s/proc/self/mountinfo", lx_disks_root);
    t.n = lx_mounts_of(path, &t.m);
    return t;
}

static void need_path(LxDevs *s, const Mounts *t, const char *path, int depth);
/* A device, the disk that it is a part of, and all that is below it (LUKS, LVM, RAID, the file of a loop). */
static void need_dev(LxDevs *s, const Mounts *t, dev_t dev, int depth) {
    char dir[PATH_MAX], path[PATH_MAX + 300], file[PATH_MAX];
    if (depth > 16) { s->unknown = true; return; }
    if (lx_devs_has(s, dev)) return;
    devs_add(s, dev);
    if (!lx_sys_dir(dev, dir, sizeof dir)) { s->unknown = true; return; }
    snprintf(path, sizeof path, "%s/slaves", dir);
    DIR *d = opendir(path);
    for (struct dirent *e; d && (e = readdir(d)) != NULL; ) {
        dev_t below;
        if (e->d_name[0] == '.') continue;
        snprintf(path, sizeof path, "%s/slaves/%s", dir, e->d_name);
        if (dir_dev(path, &below)) need_dev(s, t, below, depth + 1);
        else s->unknown = true;
    }
    if (d) closedir(d);
    snprintf(path, sizeof path, "%s/loop/backing_file", dir);
    if (read_line(path, file, sizeof file) && file[0] == '/') need_path(s, t, file, depth + 1);
    snprintf(path, sizeof path, "%s/partition", dir);
    if (access(path, F_OK) == 0) {
        dev_t disk;
        char *slash = strrchr(dir, '/');
        if (slash) *slash = 0;
        if (dir_dev(dir, &disk)) need_dev(s, t, disk, depth + 1);
        else s->unknown = true;
    }
}
/* The device number of "/dev/sda2" or "/dev/mapper/root". */
static bool dev_of(const char *source, dev_t *out) {
    char real[PATH_MAX], dir[PATH_MAX + 64];
    struct stat st;
    if (source[0] != '/') return false;
    if (!lx_disks_root[0]) {
        if (stat(source, &st) || !S_ISBLK(st.st_mode)) return false;
        *out = st.st_rdev;
        return true;
    }
    snprintf(real, sizeof real, "%s", source);
    snprintf(dir, sizeof dir, "%s/sys/class/block/%s", lx_disks_root, strrchr(real, '/') + 1);
    return dir_dev(dir, out);
}
/* The number of devices of the mounted btrfs that uses dev, 0: none. s not NULL: the system needs all of them. */
static int btrfs_devices(dev_t dev, LxDevs *s, const Mounts *t, int depth) {
    char root[PATH_MAX], path[PATH_MAX + 600], name[300], dir[PATH_MAX];
    int found = 0;
    if (!lx_sys_dir(dev, dir, sizeof dir)) return 0;
    snprintf(name, sizeof name, "%.255s", strrchr(dir, '/') ? strrchr(dir, '/') + 1 : "");
    snprintf(root, sizeof root, "%s/sys/fs/btrfs", lx_disks_root);
    DIR *all = opendir(root);
    for (struct dirent *u; all && !found && (u = readdir(all)) != NULL; ) {
        if (u->d_name[0] == '.') continue;
        snprintf(path, sizeof path, "%.3000s/%.255s/devices/%.255s", root, u->d_name, name);
        if (access(path, F_OK)) continue;
        snprintf(path, sizeof path, "%.3000s/%.255s/devices", root, u->d_name);
        DIR *d = opendir(path);
        for (struct dirent *e; d && (e = readdir(d)) != NULL; ) {
            dev_t other;
            if (e->d_name[0] == '.') continue;
            found++;
            if (!s) continue;
            snprintf(path, sizeof path, "%.3000s/%.255s/devices/%.255s", root, u->d_name, e->d_name);
            if (dir_dev(path, &other)) need_dev(s, t, other, depth + 1);
            else s->unknown = true;
        }
        if (d) closedir(d);
    }
    if (all) closedir(all);
    return found;
}
static void need_mount(LxDevs *s, const Mounts *t, const LxMount *m, int depth) {
    dev_t dev = m->dev;
    if (lx_is_network(m->type)) return;
    if (major(dev)) { need_dev(s, t, dev, depth); return; }
    char list[sizeof m->source], *save = NULL;
    bool any = false;
    snprintf(list, sizeof list, "%s", m->source);
    for (char *p = strtok_r(list, ":", &save); p; p = strtok_r(NULL, ":", &save)) {     /* bcachefs: "/dev/sda:/dev/sdb" */
        if (!dev_of(p, &dev)) { any = false; break; }
        need_dev(s, t, dev, depth);
        if (!strcmp(m->type, "btrfs")) btrfs_devices(dev, s, t, depth);
        any = true;
    }
    if (!any) s->unknown = true;                       /* overlay, ZFS, a system in memory */
}
static void need_path(LxDevs *s, const Mounts *t, const char *path, int depth) {
    const LxMount *m = depth > 16 ? NULL : lx_mount_of(t->m, t->n, path);
    if (m) need_mount(s, t, m, depth);
    else s->unknown = true;
}
static bool under(const char *path, const char *dir) {
    size_t n = strlen(dir);
    return !strncmp(path, dir, n) && (!path[n] || path[n] == '/');
}
/* Where the desktop puts the disks of the user. */
static bool user_place(const char *path) { return under(path, "/run/media") || under(path, "/media") || under(path, "/mnt"); }

void lx_system_devs(LxDevs *s) {
    static const char *const D[] = { "/boot", "/boot/efi", "/efi", "/usr", "/home", "/var", "/etc", "/opt", "/root", "/srv", "/nix", "/sysroot", "/gnu",
                                     "/run/archiso/bootmnt", "/run/live/medium", "/run/initramfs/live", "/cdrom", "/lib/live/mount/medium" };
    Mounts t = mounts_read();
    char path[PATH_MAX], *line = NULL;
    size_t room = 0;
    memset(s, 0, sizeof *s);
    need_path(s, &t, "/", 0);
    for (int i = 0; i < t.n; i++)
        for (size_t k = 0; k < sizeof D / sizeof *D; k++)
            /* autofs, tmpfs and overlay hide or cover a folder, but they have no disk */
            if (!strcmp(t.m[i].path, D[k]) && (major(t.m[i].dev) || t.m[i].source[0] == '/' || !strcmp(t.m[i].type, "zfs"))) need_mount(s, &t, &t.m[i], 0);
    snprintf(path, sizeof path, "%s/proc/swaps", lx_disks_root);
    FILE *f = fopen(path, "re");
    while (f && getline(&line, &room, f) > 0) {
        char *end = strchr(line, ' ');
        dev_t dev;
        if (line[0] != '/') continue;
        if (end) *end = 0;
        line[strcspn(line, "\t\n")] = 0;
        udev_plain(line);
        if (strstr(line, "/zram")) continue;
        if (!strncmp(line, "/dev/", 5) && dev_of(line, &dev)) need_dev(s, &t, dev, 0);
        else need_path(s, &t, line, 0);
    }
    free(line);
    if (f) fclose(f);
    if (s->unknown || !t.n) {
        /* The disk of "/" is not known, so each disk that is mounted in a place of the system counts. */
        s->unknown = true;
        for (int i = 0; i < t.n; i++) {
            dev_t dev = t.m[i].dev;
            if (!user_place(t.m[i].path) && (major(dev) || dev_of(t.m[i].source, &dev))) need_dev(s, &t, dev, 0);
        }
        s->unknown = true;
    }
    free(t.m);
}

/* ---- the serial number ---- */

bool lx_loop_serial(dev_t dev, char *out, size_t cap) {
    char file[PATH_MAX];
    struct stat st;
    out[0] = 0;
    if (!lx_sys_text(dev, "loop/backing_file", file, sizeof file) || file[0] != '/' || stat(file, &st) || !S_ISREG(st.st_mode)) return false;
    snprintf(out, cap, "%llx-%llx", (unsigned long long)st.st_dev, (unsigned long long)st.st_ino);
    return true;
}
/* Page 0x80 of a SCSI or SATA disk: 4 bytes, then the text. */
static bool page80(const char *dir, char *out, size_t cap) {
    char path[PATH_MAX + 32];
    unsigned char b[260];
    snprintf(path, sizeof path, "%s/device/vpd_pg80", dir);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    ssize_t n = fd < 0 ? -1 : read(fd, b, sizeof b);
    if (fd >= 0) close(fd);
    if (n <= 4) return false;
    size_t k = (size_t)(b[2] << 8 | b[3]);
    if (k > (size_t)n - 4) k = (size_t)n - 4;
    if (k >= cap) k = cap - 1;
    memcpy(out, b + 4, k);
    out[k] = 0;
    trim(out);
    return out[0] != 0;
}
bool lx_sys_serial_is(dev_t dev, const char *want) {
    char dir[PATH_MAX], path[PATH_MAX + 32], b[300];
    bool any = false;
    if (!lx_sys_dir(dev, dir, sizeof dir)) return false;
    if (lx_loop_serial(dev, b, sizeof b)) return !strcmp(b, want);
    static const char *const F[] = { "serial", "device/serial" };      /* virtio, then NVMe, MMC and newer SCSI */
    for (int i = 0; i < 2; i++) {
        snprintf(path, sizeof path, "%s/%s", dir, F[i]);
        if (!read_line(path, b, sizeof b) || !b[0]) continue;
        if (!strcmp(b, want)) return true;
        any = true;
    }
    if (page80(dir, b, sizeof b)) {
        if (!strcmp(b, want)) return true;
        any = true;
    }
    /* USB: the folder of the device is above the one of the disk. Its first "serial" is the one that UDisks2 shows. */
    if (strstr(dir, "/usb")) {
        char up[PATH_MAX];
        snprintf(up, sizeof up, "%s", dir);
        for (char *slash; (slash = strrchr(up, '/')) != NULL && slash != up && strstr(up, "/usb"); ) {
            *slash = 0;
            snprintf(path, sizeof path, "%s/serial", up);
            if (!read_line(path, b, sizeof b) || !b[0]) continue;
            if (!strcmp(b, want)) return true;
            any = true;
            break;
        }
    }
    /* A bridge or a driver with another text: the database of udev has what UDisks2 shows. */
    Udev u = udev_read(dev);
    static const char *const E[] = { "ID_SCSI_SERIAL", "ID_SERIAL_SHORT", "ID_SERIAL" };
    bool found = false;
    for (int i = 0; i < 3 && !found; i++)
        if (udev_get(&u, E[i], b, sizeof b) && b[0]) {
            trim(b);
            if (!strcmp(b, want)) found = true;
            else any = true;
        }
    free(u.text);
    return found || (!want[0] && !any);
}

/* ---- names and kinds ---- */

static const char *fs_name(const char *id, const char *version) {
    static const char *const N[][2] = { { "ntfs", "NTFS" }, { "ntfs3", "NTFS" }, { "exfat", "exFAT" }, { "crypto_LUKS", "LUKS" }, { "LVM2_member", "LVM" },
                                        { "linux_raid_member", "RAID" }, { "zfs_member", "ZFS" }, { "hfsplus", "HFS+" }, { "apfs", "APFS" }, { "iso9660", "ISO 9660" } };
    if (!strcmp(id, "vfat")) return !strcmp(version, "FAT12") ? "FAT12" : !strcmp(version, "FAT16") ? "FAT16" : "FAT32";
    for (size_t i = 0; i < sizeof N / sizeof *N; i++) if (!strcmp(id, N[i][0])) return N[i][1];
    return id;
}
static DiskPartKind kind_of(const char *type, const char *id) {
    static const struct { const char *t; DiskPartKind k; } K[] = {
        { "c12a7328-f81f-11d2-ba4b-00a0c93ec93b", DISK_PART_EFI }, { "0xef", DISK_PART_EFI },
        { "e3c9e316-0b5c-4db8-817d-f92df00215ae", DISK_PART_MSR },
        { "de94bba4-06d1-4d40-a16a-bfd50179d6ac", DISK_PART_RECOVERY }, { "0x27", DISK_PART_RECOVERY },
        { "0657fd6d-a4ab-43c4-84e5-0933c84b4f4f", DISK_PART_SWAP },
        { DISK_GUID_MOVING, DISK_PART_MOVING },
        { "21686148-6449-6e6f-744e-656564454649", DISK_PART_OTHER },       /* BIOS boot */
    };
    for (size_t i = 0; i < sizeof K / sizeof *K; i++) if (!strcmp(type, K[i].t)) return K[i].k;
    return !strcmp(id, "swap") ? DISK_PART_SWAP : DISK_PART_DATA;
}
/* Why Conqueror only reads this partition. id and usage are the words of blkid. */
static const char *only_read(const char *id, const char *usage) {
    if (!strcmp(id, "LVM2_member")) return "It is a part of LVM.";
    if (!strcmp(id, "zfs_member") || !strcmp(id, "bcachefs") || !strcmp(id, "bcache")) return "It is a part of a storage pool.";
    if (!strcmp(usage, "raid")) return "It is a part of a RAID.";
    return NULL;
}
static bool is_disk_name(const char *n) {
    static const char *const NO[] = { "dm-", "md", "zram", "ram", "zd", "sr", "fd", "nbd", "drbd", "bcache" };
    for (size_t i = 0; i < sizeof NO / sizeof *NO; i++) if (!strncmp(n, NO[i], strlen(NO[i])) && n[strlen(NO[i])] >= '0' && n[strlen(NO[i])] <= '9') return false;
    return !(strncmp(n, "mmcblk", 6) == 0 && (strstr(n, "boot") || strstr(n, "rpmb") || strstr(n, "gp")));
}
/* "sdb" before "sdaa", "nvme2n1" before "nvme10n1" */
static int natural(const char *a, const char *b) {
    size_t la = strcspn(a, "0123456789"), lb = strcspn(b, "0123456789");
    if (la != lb && !strncmp(a, b, 2)) return la < lb ? -1 : 1;
    return strverscmp(a, b);
}

typedef struct Pair { DiskInfo d; LxDisk x; } Pair;
static int by_path(const void *a, const void *b) { return natural(((const Pair *)a)->d.path + 5, ((const Pair *)b)->d.path + 5); }
typedef struct PartPair { DiskPartInfo p; LxPart x; } PartPair;
static int by_start(const void *a, const void *b) {
    const DiskPartInfo *x = &((const PartPair *)a)->p, *y = &((const PartPair *)b)->p;
    return x->start < y->start ? -1 : x->start > y->start ? 1 : x->number - y->number;
}
static bool join(Pair *d, PartPair *p, int n) {
    if (n) qsort(p, (size_t)n, sizeof *p, by_start);
    d->d.parts = calloc((size_t)n + 1, sizeof *d->d.parts);
    d->x.parts = calloc((size_t)n + 1, sizeof *d->x.parts);
    if (!d->d.parts || !d->x.parts) return false;
    for (int i = 0; i < n; i++) { d->d.parts[i] = p[i].p; d->x.parts[i] = p[i].x; }
    d->d.n_parts = n;
    return true;
}

/* What the kernel adds to a disk that is complete: sector sizes, the usable range, the GUID, the parts of the system. */
static void finish(Pair *k, const LxDevs *sys) {
    DiskInfo *d = &k->d;
    char dir[PATH_MAX], b[64];
    d->sector = d->physical_sector = 512;
    if (lx_sys_dir(k->x.dev, dir, sizeof dir)) {
        d->sector = (uint32_t)dir_number(dir, "queue/logical_block_size", 512);
        d->physical_sector = (uint32_t)dir_number(dir, "queue/physical_block_size", d->sector);
        k->x.seq = dir_number(dir, "diskseq", 0);
    }
    if (d->style == DISK_GPT) {
        Udev u = udev_read(k->x.dev);
        if (udev_get(&u, "ID_PART_TABLE_UUID", b, sizeof b) && strlen(b) == 36) { COPY(d->guid, b); lower(d->guid); }
        free(u.text);
    }
    uint64_t end = d->size;
    if (d->style == DISK_GPT || d->style == DISK_BLANK) end = end > 33ull * d->sector ? end - 33ull * d->sector : 0;     /* the second table */
    if (d->style == DISK_MBR && !k->x.whole && end > 0xffffffffull * d->sector) end = 0xffffffffull * d->sector;
    d->usable_start = MIB;
    d->usable_end = end / MIB * MIB;
    d->system = lx_devs_has(sys, k->x.dev) || (sys->unknown && !sys->n);        /* nothing is known: no disk is free for a change */
    for (int i = 0; i < d->n_parts; i++) {
        DiskPartInfo *p = &d->parts[i];
        LxPart *x = &k->x.parts[i];
        if (p->start < d->usable_start) d->usable_start = p->start;
        if (p->start + p->length > d->usable_end && p->start + p->length <= d->size) d->usable_end = p->start + p->length;
        p->system = lx_devs_has(sys, x->dev) || (x->fs_dev && lx_devs_has(sys, x->fs_dev));
        /* a pool of ZFS can hold "/", and the kernel does not tell */
        if (sys->unknown && !strcmp(p->fs, "ZFS")) p->system = true;
        if (p->system) d->system = true;
        if (p->mount[0]) {
            struct statvfs v;
            if (!lx_disks_root[0] && statvfs(p->mount, &v) == 0 && v.f_blocks) {
                p->has_space = true;
                p->free = (uint64_t)v.f_bavail * v.f_frsize;
                p->used = (uint64_t)(v.f_blocks - v.f_bfree) * v.f_frsize;
            }
        }
        if (!strcmp(x->id, "btrfs") && !x->why[0]) {
            /* more than one device: the kernel knows it for a mounted one, udev when a device is missing */
            dev_t dev = x->fs_dev ? x->fs_dev : x->dev;
            Udev u = udev_read(dev);
            bool more = udev_get(&u, "ID_BTRFS_READY", b, sizeof b) && !strcmp(b, "0");
            free(u.text);
            if (more || btrfs_devices(dev, NULL, NULL, 0) > 1) COPY(x->why, "Its btrfs uses more than one device.");
        }
    }
}

static bool deliver(LxDisks *out, Pair *k, int n) {
    if (n) qsort(k, (size_t)n, sizeof *k, by_path);
    DiskList *l = calloc(1, sizeof *l);
    out->x = calloc((size_t)n + 1, sizeof *out->x);
    if (l) l->disks = calloc((size_t)n + 1, sizeof *l->disks);
    if (!l || !l->disks || !out->x) { free(l ? l->disks : NULL); free(l); free(out->x); out->x = NULL; return false; }
    for (int i = 0; i < n; i++) { l->disks[i] = k[i].d; l->disks[i].number = i; out->x[i] = k[i].x; }
    l->count = n;
    out->list = l;
    return true;
}
static void pairs_free(Pair *k, int n) {
    for (int i = 0; i < n; i++) { free(k[i].d.parts); free(k[i].x.parts); }
    free(k);
}

/* ---- UDisks2 ---- */

static const LxVal *face(const LxVal *object, const char *name) {
    char n[96];
    snprintf(n, sizeof n, UD_NAME ".%s", name);
    return lx_get(object, n);
}
static bool has_conf(const LxVal *block) {
    const LxVal *c = lx_get(block, "Configuration");
    return c && c->type == 'a' && c->n > 0;
}
static const char *leaf(const char *path) { const char *s = strrchr(path, '/'); return s ? s + 1 : path; }

/* The object with the open text of a LUKS or BitLocker partition. NULL: it is locked. */
static const LxVal *opened(const LxVal *all, const char *obj) {
    for (const LxVal *o = all->child; o; o = o->next) if (!strcmp(lx_text(face(o, "Block"), "CryptoBackingDevice"), obj)) return o;
    return NULL;
}

static void volume_of(const LxVal *all, const LxVal *o, DiskPartInfo *p, LxPart *x) {
    const LxVal *b = face(o, "Block"), *v = o;
    COPY(x->obj, o->key);
    x->dev = (dev_t)lx_num(b, "DeviceNumber", 0);
    x->fstab = has_conf(b);
    if (!strcmp(lx_text(b, "IdUsage"), "crypto") || face(o, "Encrypted")) {
        p->encrypted = true;
        COPY(p->fs, fs_name(lx_text(b, "IdType"), ""));
        COPY(x->id, lx_text(b, "IdType"));
        COPY(x->uuid, lx_text(b, "IdUUID"));
        COPY(p->crypt, !strcmp(x->id, "crypto_LUKS") ? "LUKS" : !strcmp(x->id, "BitLocker") ? "BitLocker" : "");
        const char *clear = lx_text(face(o, "Encrypted"), "CleartextDevice");       /* "/": locked */
        v = clear[0] ? clear[1] ? lx_get(all, clear) : NULL : opened(all, o->key);  /* "": an older UDisks2 */
        if (!v) { p->locked = true; return; }
        b = face(v, "Block");
        x->fstab = x->fstab || has_conf(b);
        x->fs_dev = (dev_t)lx_num(b, "DeviceNumber", 0);
    } else x->fs_dev = x->dev;
    COPY(x->fs_obj, v->key);
    const char *id = lx_text(b, "IdType"), *why = only_read(id, lx_text(b, "IdUsage"));
    if (id[0]) {
        COPY(x->id, id);
        COPY(p->fs, fs_name(id, lx_text(b, "IdVersion")));
    } else if (p->encrypted) x->id[0] = 0;
    COPY(p->label, lx_text(b, "IdLabel"));
    COPY(x->uuid, lx_text(b, "IdUUID"));
    if (why) COPY(x->why, why);
    const char *raid = lx_text(b, "MDRaidMember");
    if (raid[0] == '/' && raid[1]) COPY(x->why, "It is a part of a RAID.");
    const LxVal *f = face(v, "Filesystem");
    if (f) {
        const LxVal *m = lx_at(lx_get(f, "MountPoints"), 0);
        x->has_fs = true;
        x->fs_size = lx_num(f, "Size", 0);
        if (m) COPY(p->mount, m->s);
    }
    if (!strcmp(id, "btrfs") && x->uuid[0]) {
        int n = 0;
        for (const LxVal *q = all->child; q; q = q->next) n += !strcmp(lx_text(face(q, "Block"), "IdUUID"), x->uuid) && !strcmp(lx_text(face(q, "Block"), "IdType"), "btrfs");
        if (n > 1) COPY(x->why, "Its btrfs uses more than one device.");
    }
}

static bool disk_of(const LxVal *all, const LxVal *o, Pair *k) {
    const LxVal *b = face(o, "Block"), *table = face(o, "PartitionTable"), *loop = face(o, "Loop");
    const char *dev = lx_text(b, "Device"), *drive_path = lx_text(b, "Drive");
    const LxVal *drive = drive_path[0] == '/' && drive_path[1] ? lx_get(all, drive_path) : NULL;
    const LxVal *dr = face(drive, "Drive");
    memset(k, 0, sizeof *k);
    if (!b || face(o, "Partition") || strncmp(dev, "/dev/", 5) || strlen(dev) >= sizeof k->d.path || !is_disk_name(dev + 5)) return false;
    if (strlen(lx_text(b, "CryptoBackingDevice")) > 1) return false;
    uint64_t size = lx_num(b, "Size", 0);
    bool ro = lx_num(b, "ReadOnly", 0) != 0;
    if (loop && (!lx_text(loop, "BackingFile")[0] || ro)) return false;            /* free loops, snaps and mounted ISO images */
    if (!size && (!dr || !lx_num(dr, "MediaAvailable", 1))) return false;          /* an empty card reader */
    COPY(k->d.path, dev);
    COPY(k->x.obj, o->key);
    if (drive) COPY(k->x.drive, drive->key);
    k->x.dev = (dev_t)lx_num(b, "DeviceNumber", 0);
    k->x.loop = loop != NULL;
    k->d.size = size;
    k->d.read_only = ro;
    k->d.error = size ? 0 : PLAT_ERR_NOT_READY;
    char model[300];
    snprintf(model, sizeof model, "%s %s", lx_text(dr, "Vendor"), lx_text(dr, "Model"));
    if (loop) snprintf(model, sizeof model, "%s", leaf(lx_text(loop, "BackingFile")));
    trim(model);
    COPY(k->d.model, model);
    COPY(k->d.serial, lx_text(dr, "Serial"));
    trim(k->d.serial);
    if (loop) lx_loop_serial(k->x.dev, k->d.serial, sizeof k->d.serial);
    const char *bus = lx_text(dr, "ConnectionBus");
    k->d.bus = loop || !strncmp(dev + 5, "vd", 2) || !strncmp(dev + 5, "xvd", 3) ? DISK_BUS_VIRTUAL : !strncmp(dev + 5, "nvme", 4) ? DISK_BUS_NVME
             : !strcmp(bus, "usb") ? DISK_BUS_USB : !strcmp(bus, "sdio") || !strncmp(dev + 5, "mmcblk", 6) ? DISK_BUS_SD : face(drive, "Drive.Ata") ? DISK_BUS_SATA : DISK_BUS_OTHER;
    k->d.removable = lx_num(dr, "Removable", 0) || lx_num(dr, "MediaRemovable", 0);
    k->d.health.celsius = k->d.health.wear_percent = -1;
    k->d.health.hours = k->d.health.bad_sectors = k->d.health.media_errors = k->d.health.unsafe_stops = k->d.health.bytes_written = -1;

    PartPair *p = NULL;
    int n = 0, cap = 0;
    bool ok = true;
    if (table) {
        const char *type = lx_text(table, "Type");
        k->d.style = !strcmp(type, "gpt") ? DISK_GPT : !strcmp(type, "dos") ? DISK_MBR : DISK_OTHER;
        for (const LxVal *q = all->child; q && ok; q = q->next) {
            const LxVal *part = face(q, "Partition");
            if (!part || strcmp(lx_text(part, "Table"), o->key)) continue;
            uint64_t start = lx_num(part, "Offset", 0), length = lx_num(part, "Size", 0);
            if (lx_num(part, "IsContainer", 0)) { k->x.ext_start = start; k->x.ext_end = start + length; continue; }
            if (n == cap) {
                PartPair *more = realloc(p, sizeof *p * (size_t)(cap = cap ? cap * 2 : 16));
                if (!more) { ok = false; break; }
                p = more;
            }
            PartPair *e = &p[n++];
            memset(e, 0, sizeof *e);
            e->p.number = (int)lx_num(part, "Number", 0);
            e->p.start = start;
            e->p.length = length;
            COPY(e->p.type, lx_text(part, "Type"));
            lower(e->p.type);
            if (k->d.style == DISK_GPT) { COPY(e->p.guid, lx_text(part, "UUID")); lower(e->p.guid); COPY(e->p.name, lx_text(part, "Name")); }
            e->p.logical = lx_num(part, "IsContained", 0) != 0;
            volume_of(all, q, &e->p, &e->x);
            e->p.kind = kind_of(e->p.type, e->x.id);
        }
    } else if (lx_text(b, "IdUsage")[0] || lx_text(b, "IdType")[0]) {
        /* A file system on the full disk, as on many USB sticks. Windows shows such a disk as MBR with one partition, and so does Conqueror. */
        p = calloc(1, sizeof *p);
        ok = p != NULL;
        if (p) {
            n = 1;
            p->p.number = 1;
            p->p.length = size;
            volume_of(all, o, &p->p, &p->x);
            p->p.kind = kind_of("", p->x.id);
            k->x.whole = true;
            k->d.style = p->x.why[0] || p->p.encrypted ? DISK_OTHER : DISK_MBR;
            COPY(k->x.why, p->x.why);
        }
    } else {
        const char *raid = lx_text(b, "MDRaidMember");
        k->d.style = DISK_BLANK;
        if (raid[0] == '/' && raid[1]) { k->d.style = DISK_OTHER; COPY(k->x.why, "It is a part of a RAID."); }
    }
    ok = ok && join(k, p, n);
    free(p);
    if (!ok) { free(k->d.parts); free(k->x.parts); k->d.parts = NULL; k->x.parts = NULL; }
    return ok;
}

bool lx_disks_of(const LxVal *all, LxDisks *out) {
    memset(out, 0, sizeof *out);
    if (!all || (all->type != '{' && all->n)) return false;
    Pair *k = NULL;
    int n = 0, cap = 0;
    LxDevs sys;
    lx_system_devs(&sys);
    for (const LxVal *o = all->child; o; o = o->next) {
        Pair one;
        if (!disk_of(all, o, &one)) continue;
        if (n == cap) {
            Pair *more = realloc(k, sizeof *k * (size_t)(cap = cap ? cap * 2 : 16));
            if (!more) { free(one.d.parts); free(one.x.parts); break; }
            k = more;
        }
        finish(&one, &sys);
        k[n++] = one;
    }
    bool ok = deliver(out, k, n);
    if (ok) free(k);
    else pairs_free(k, n);
    return ok;
}

LxMsg *lx_ud_msg(const char *path, const char *iface, const char *method) {
    char n[96];
    snprintf(n, sizeof n, UD_NAME ".%s", iface);
    return lx_dbus.message_new_method_call(UD_NAME, path, !strncmp(iface, "org.", 4) ? iface : n, method);
}
LxVal *lx_ud_call(LxBus *c, LxMsg *m, int ms, char *name, size_t name_cap, char *text, size_t text_cap) {
    LxBusError e;
    LxVal *v = NULL;
    if (name) name[0] = 0;
    if (text) text[0] = 0;
    if (!m) return NULL;
    lx_dbus.error_init(&e);
    LxMsg *r = lx_dbus.connection_send_with_reply_and_block(c, m, ms < 0 ? 0x7fffffff : ms, &e);
    if (r) { v = lx_val_read(r); lx_dbus.message_unref(r); }
    if (!v) {
        if (name) copy_text(name, name_cap, e.name ? e.name : UD_NAME ".Error.Failed");
        if (text) copy_text(text, text_cap, e.message ? e.message : "");
    }
    lx_dbus.error_free(&e);
    lx_dbus.message_unref(m);
    return v;
}
LxVal *lx_ud_objects(LxBus *c, uint32_t *err) {
    char name[128];
    LxVal *v = lx_ud_call(c, lx_ud_msg(UD_PATH, "org.freedesktop.DBus.ObjectManager", "GetManagedObjects"), 60000, name, sizeof name, NULL, 0);
    if (!v) *err = strstr(name, "NoReply") || strstr(name, "Timeout") ? PLAT_ERR_TIMEOUT : strstr(name, "Access") ? PLAT_ERR_ACCESS_DENIED : PLAT_ERR_NOT_SUPPORTED;
    return v;
}

/* ---- health ---- */

static void level(DiskHealth *h, DiskLevel l, const char *why) {
    if (l <= h->level) return;
    h->level = l;
    COPY(h->reason, why);
}
static LxVal *smart(LxBus *c, const char *drive, const char *iface) {
    LxMsg *m = lx_ud_msg(drive, iface, "SmartGetAttributes");
    LxIter it, d;
    if (!m) return NULL;
    lx_dbus.message_iter_init_append(m, &it);
    lx_dbus.message_iter_open_container(&it, 'a', "{sv}", &d);
    if (iface[0] == 'D') lx_opt(&d, "nowakeup", 'b', &(unsigned){ 1 });
    lx_dbus.message_iter_close_container(&it, &d);
    return lx_ud_call(c, m, 5000, NULL, 0, NULL, 0);
}
void lx_disk_health(LxBus *c, const LxVal *all, const char *drive, DiskHealth *h) {
    memset(h, 0, sizeof *h);
    h->celsius = h->wear_percent = -1;
    h->hours = h->bad_sectors = h->media_errors = h->unsafe_stops = h->bytes_written = -1;
    const LxVal *o = drive[0] ? lx_get(all, drive) : NULL, *ata = face(o, "Drive.Ata"), *nvme = face(o, "NVMe.Controller");
    if (ata && lx_num(ata, "SmartSupported", 0) && lx_num(ata, "SmartEnabled", 0) && lx_num(ata, "SmartUpdated", 0)) {
        double kelvin = lx_real(ata, "SmartTemperature", 0);
        int64_t s = (int64_t)lx_num(ata, "SmartPowerOnSeconds", 0), bad = (int64_t)lx_num(ata, "SmartNumBadSectors", (uint64_t)-1);
        int now = (int)lx_num(ata, "SmartNumAttributesFailing", 0), past = (int)lx_num(ata, "SmartNumAttributesFailedInThePast", 0);
        const char *test = lx_text(ata, "SmartSelftestStatus");
        h->level = DISK_HEALTH_GOOD;
        h->detailed = true;
        if (kelvin > 0) h->celsius = (int)(kelvin - 273.15 + 0.5);
        if (s > 0) h->hours = s / 3600;
        if (bad >= 0) h->bad_sectors = bad;
        if (lx_num(ata, "SmartFailing", 0)) level(h, DISK_HEALTH_FAILING, "The disk reports that it will fail soon.");
        if (now > 0) level(h, DISK_HEALTH_FAILING, "A SMART value is below its limit now.");
        if (bad > 0) level(h, DISK_HEALTH_WATCH, "The disk has bad sectors.");
        if (past > 0) level(h, DISK_HEALTH_WATCH, "A SMART value was below its limit in the past.");
        if (!strcmp(test, "fatal") || !strncmp(test, "error_", 6)) level(h, DISK_HEALTH_WATCH, "The last self-test of the disk failed.");
        LxVal *r = c ? smart(c, drive, "Drive.Ata") : NULL;
        for (const LxVal *a = lx_at(r, 0) ? lx_at(r, 0)->child : NULL; a; a = a->next) {
            const char *name = lx_at(a, 1) ? lx_at(a, 1)->s : "";
            int64_t value = lx_at(a, 3) ? (int64_t)lx_at(a, 3)->u : -1, pretty = lx_at(a, 6) ? (int64_t)lx_at(a, 6)->u : -1;
            bool known = lx_at(a, 7) && lx_at(a, 7)->u;
            if ((!strcmp(name, "wear-leveling-count") || !strcmp(name, "media-wearout-indicator") || !strcmp(name, "ssd-life-left") || !strcmp(name, "percent-lifetime-remaining"))
                && value >= 0 && value <= 100) h->wear_percent = 100 - (int)value;
            if (known && !strcmp(name, "total-lbas-written") && pretty >= 0) h->bytes_written = pretty * 512;
            if (known && !strcmp(name, "power-off-retract-count") && pretty >= 0) h->unsafe_stops = pretty;
        }
        lx_val_free(r);
    } else if (nvme && lx_num(nvme, "SmartUpdated", 0)) {
        uint64_t kelvin = lx_num(nvme, "SmartTemperature", 0), hours = lx_num(nvme, "SmartPowerOnHours", 0);
        const LxVal *w = lx_get(nvme, "SmartCriticalWarning");
        h->level = DISK_HEALTH_GOOD;
        h->detailed = true;
        if (kelvin) h->celsius = (int)kelvin - 273;
        h->hours = (int64_t)hours;
        for (const LxVal *v = w ? w->child : NULL; v; v = v->next) {
            if (!strcmp(v->s, "temperature")) level(h, DISK_HEALTH_WATCH, "The temperature of the disk is outside its limits.");
            else if (!strcmp(v->s, "spare")) level(h, DISK_HEALTH_FAILING, "The disk has almost no spare blocks.");
            else if (!strcmp(v->s, "readonly")) level(h, DISK_HEALTH_FAILING, "The disk permits only reads now.");
            else level(h, DISK_HEALTH_FAILING, "The disk reports that it is not reliable.");
        }
        LxVal *r = c ? smart(c, drive, "NVMe.Controller") : NULL;
        const LxVal *a = lx_at(r, 0);
        if (a && a->type == '{') {
            h->wear_percent = (int)lx_num(a, "percent_used", (uint64_t)-1);
            h->media_errors = (int64_t)lx_num(a, "media_errors", (uint64_t)-1);
            h->unsafe_stops = (int64_t)lx_num(a, "unsafe_shutdowns", (uint64_t)-1);
            h->bytes_written = (int64_t)lx_num(a, "total_data_written", (uint64_t)-1);
            if (h->media_errors > 0) level(h, DISK_HEALTH_WATCH, "The disk had data errors.");
        }
        lx_val_free(r);
    }
    if (h->wear_percent >= 90) level(h, DISK_HEALTH_WATCH, "The disk is near the end of its planned life.");
}

bool lx_disks_read(LxBus *c, LxDisks *out, bool health, uint32_t *err) {
    *err = 0;
    memset(out, 0, sizeof *out);
    LxVal *r = lx_ud_objects(c, err);
    if (!r) return false;
    const LxVal *all = lx_at(r, 0);
    bool ok = lx_disks_of(all, out);
    for (int i = 0; ok && health && i < out->list->count; i++)
        if (out->x[i].drive[0]) lx_disk_health(c, all, out->x[i].drive, &out->list->disks[i].health);
    lx_val_free(r);
    if (!ok) *err = PLAT_ERR_NOT_ENOUGH_MEMORY;
    return ok;
}

/* ---- /sys/block, without UDisks2 ---- */

static void sys_volume(const Udev *u, const Mounts *t, dev_t dev, DiskPartInfo *p, LxPart *x) {
    char id[64], usage[32], b[300];
    x->dev = x->fs_dev = dev;
    udev_get(u, "ID_FS_TYPE", id, sizeof id);
    udev_get(u, "ID_FS_USAGE", usage, sizeof usage);
    udev_get(u, "ID_FS_VERSION", b, sizeof b);
    COPY(x->id, id);
    COPY(p->fs, fs_name(id, b));
    if (udev_get(u, "ID_FS_LABEL_ENC", b, sizeof b)) { udev_plain(b); COPY(p->label, b); }
    p->encrypted = !strcmp(usage, "crypto");
    if (only_read(id, usage)) COPY(x->why, only_read(id, usage));
    if (p->encrypted) {
        char dir[PATH_MAX], hold[PATH_MAX + 16];
        p->locked = true;
        if (lx_sys_dir(dev, dir, sizeof dir)) {
            snprintf(hold, sizeof hold, "%s/holders", dir);
            DIR *d = opendir(hold);
            for (struct dirent *e; d && (e = readdir(d)) != NULL; ) if (e->d_name[0] != '.') p->locked = false;
            if (d) closedir(d);
        }
    }
    for (int i = 0; i < t->n; i++) {
        dev_t from = t->m[i].dev;
        if ((major(from) || dev_of(t->m[i].source, &from)) && from == dev) { COPY(p->mount, t->m[i].path); break; }
    }
}
static bool sys_disk(const char *name, const Mounts *t, Pair *k) {
    char dir[PATH_MAX], path[PATH_MAX + 600], b[300];
    memset(k, 0, sizeof *k);
    snprintf(dir, sizeof dir, "%.3000s/sys/block/%.255s", lx_disks_root, name);
    if (!is_disk_name(name) || !dir_dev(dir, &k->x.dev)) return false;
    k->d.size = dir_number(dir, "size", 0) * 512;
    k->d.read_only = dir_number(dir, "ro", 0) != 0;
    k->x.loop = !strncmp(name, "loop", 4);
    if (!k->d.size || (k->x.loop && k->d.read_only)) return false;
    snprintf(k->d.path, sizeof k->d.path, "/dev/%.50s", name);
    k->d.removable = dir_number(dir, "removable", 0) != 0;
    k->d.health.celsius = k->d.health.wear_percent = -1;
    k->d.health.hours = k->d.health.bad_sectors = k->d.health.media_errors = k->d.health.unsafe_stops = k->d.health.bytes_written = -1;
    snprintf(path, sizeof path, "%s/device/model", dir);
    if (k->x.loop) snprintf(path, sizeof path, "%s/loop/backing_file", dir);
    if (read_line(path, b, sizeof b)) COPY(k->d.model, k->x.loop ? leaf(b) : b);
    Udev u = udev_read(k->x.dev);
    if (udev_get(&u, "ID_SCSI_SERIAL", b, sizeof b) || udev_get(&u, "ID_SERIAL_SHORT", b, sizeof b)) COPY(k->d.serial, b);
    if (k->x.loop) lx_loop_serial(k->x.dev, k->d.serial, sizeof k->d.serial);
    udev_get(&u, "ID_BUS", b, sizeof b);
    k->d.bus = k->x.loop || !strncmp(name, "vd", 2) ? DISK_BUS_VIRTUAL : !strncmp(name, "nvme", 4) ? DISK_BUS_NVME : !strncmp(name, "mmcblk", 6) ? DISK_BUS_SD
             : !strcmp(b, "usb") ? DISK_BUS_USB : !strcmp(b, "ata") ? DISK_BUS_SATA : DISK_BUS_OTHER;
    udev_get(&u, "ID_PART_TABLE_TYPE", b, sizeof b);
    k->d.style = !strcmp(b, "gpt") ? DISK_GPT : !strcmp(b, "dos") ? DISK_MBR : b[0] ? DISK_OTHER : DISK_BLANK;
    PartPair *p = calloc(256, sizeof *p);
    int n = 0;
    DIR *d = p ? opendir(dir) : NULL;
    for (struct dirent *e; d && n < 256 && (e = readdir(d)) != NULL; ) {
        dev_t dev;
        snprintf(path, sizeof path, "%s/%.255s", dir, e->d_name);
        int number = strncmp(e->d_name, name, strlen(name)) ? 0 : (int)dir_number(path, "partition", 0);
        if (number <= 0 || !dir_dev(path, &dev)) continue;
        PartPair *q = &p[n];
        q->p.number = number;
        q->p.start = dir_number(path, "start", 0) * 512;
        q->p.length = dir_number(path, "size", 0) * 512;
        Udev v = udev_read(dev);
        unsigned byte;
        udev_get(&v, "ID_PART_ENTRY_TYPE", q->p.type, sizeof q->p.type);
        if (sscanf(q->p.type, "0x%x", &byte) == 1) snprintf(q->p.type, sizeof q->p.type, "0x%02x", byte & 255);
        if (udev_get(&v, "ID_PART_ENTRY_UUID", b, sizeof b) && k->d.style == DISK_GPT) COPY(q->p.guid, b);
        if (udev_get(&v, "ID_PART_ENTRY_NAME", b, sizeof b) && k->d.style == DISK_GPT) { udev_plain(b); COPY(q->p.name, b); }
        q->p.logical = k->d.style == DISK_MBR && number > 4;
        sys_volume(&v, t, dev, &q->p, &q->x);
        free(v.text);
        q->p.kind = kind_of(q->p.type, q->x.id);
        if (k->d.style == DISK_MBR && (!strcmp(q->p.type, "0x05") || !strcmp(q->p.type, "0x0f") || !strcmp(q->p.type, "0x85"))) { memset(q, 0, sizeof *q); continue; }
        n++;
    }
    if (d) closedir(d);
    if (p && k->d.style == DISK_BLANK && !n && udev_get(&u, "ID_FS_USAGE", b, sizeof b) && b[0]) {
        n = 1;
        p->p.number = 1;
        p->p.length = k->d.size;
        sys_volume(&u, t, k->x.dev, &p->p, &p->x);
        k->x.whole = true;
        k->d.style = p->x.why[0] || p->p.encrypted ? DISK_OTHER : DISK_MBR;
    }
    free(u.text);
    bool ok = p && join(k, p, n);
    free(p);
    if (!ok) { free(k->d.parts); free(k->x.parts); }
    return ok;
}
bool lx_disks_sys(LxDisks *out, uint32_t *err) {
    char dir[PATH_MAX];
    memset(out, 0, sizeof *out);
    *err = 0;
    snprintf(dir, sizeof dir, "%s/sys/block", lx_disks_root);
    DIR *d = opendir(dir);
    if (!d) { *err = px_err_of(errno); return false; }
    Pair *k = calloc(128, sizeof *k);
    int n = 0;
    LxDevs sys;
    Mounts t = mounts_read();
    lx_system_devs(&sys);
    for (struct dirent *e; k && n < 128 && (e = readdir(d)) != NULL; )
        if (e->d_name[0] != '.' && sys_disk(e->d_name, &t, &k[n])) { finish(&k[n], &sys); n++; }
    closedir(d);
    free(t.m);
    bool ok = k && deliver(out, k, n);
    if (ok) free(k);
    else if (k) pairs_free(k, n);
    if (!ok) *err = PLAT_ERR_NOT_ENOUGH_MEMORY;
    return ok;
}

/* ---- copies and comparison ---- */

void lx_disks_free(LxDisks *d) {
    for (int i = 0; d->list && d->x && i < d->list->count; i++) free(d->x[i].parts);
    free(d->x);
    plat_disks_free(d->list);
    memset(d, 0, sizeof *d);
}
bool lx_disk_copy(DiskInfo *to, const DiskInfo *from) {
    *to = *from;
    to->parts = calloc((size_t)from->n_parts + 1, sizeof *to->parts);
    if (!to->parts) { to->n_parts = 0; return false; }
    if (from->n_parts) memcpy(to->parts, from->parts, sizeof *to->parts * (size_t)from->n_parts);
    return true;
}
void lx_disk_clear(DiskInfo *d) { free(d->parts); memset(d, 0, sizeof *d); }

bool lx_disk_same_head(const DiskInfo *a, const DiskInfo *b, char *why, size_t cap) {
    const char *what = strcmp(a->path, b->path) ? "device" : strcmp(a->serial, b->serial) ? "serial number" : a->size != b->size ? "size" : a->style != b->style ? "partition table"
                     : strcasecmp(a->guid, b->guid) ? "disk GUID" : strcmp(a->model, b->model) ? "model" : NULL;
    if (what) snprintf(why, cap, "The disk is not the disk of the plan: its %s is different.", what);
    return !what;
}
bool lx_disk_same(const DiskInfo *a, const DiskInfo *b, char *why, size_t cap) {
    if (!lx_disk_same_head(a, b, why, cap)) return false;
    bool same = a->n_parts == b->n_parts;
    for (int i = 0; same && i < a->n_parts; i++) {
        const DiskPartInfo *x = &a->parts[i], *y = &b->parts[i];
        same = x->start == y->start && x->length == y->length && !strcasecmp(x->guid, y->guid) && !strcmp(x->type, y->type) && x->logical == y->logical
            && (x->number == y->number || x->logical);
    }
    if (!same) snprintf(why, cap, "The partitions of the disk are not the partitions of the plan.");
    return same;
}

/* ---- the interface ---- */

DiskList *plat_disks_read(uint32_t *err) {
    LxDisks d;
    uint32_t e = 0;
    LxBus *c = lx_dbus_system();
    bool ok = c && lx_disks_read(c, &d, true, &e);
    lx_dbus_close(c);
    if (!ok) ok = lx_disks_sys(&d, &e);
    if (err) *err = ok ? 0 : e;
    if (!ok) return NULL;
    for (int i = 0; i < d.list->count; i++) free(d.x[i].parts);
    free(d.x);
    return d.list;
}
void plat_disks_free(DiskList *l) {
    if (!l) return;
    for (int i = 0; i < l->count; i++) free(l->disks[i].parts);
    free(l->disks);
    free(l);
}

/* One thread hears the signals of UDisks2 and the kernel's changes of the mount table and of /dev. It sleeps while nothing changes. */
static PlatAtomic revision = 1;
static void *listen_run(void *arg) {
    (void)arg;
    LxBus *c = NULL;
    uint64_t next_try = 0;
    int m = open("/proc/self/mountinfo", O_RDONLY | O_CLOEXEC), n = inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
    if (n >= 0) inotify_add_watch(n, "/dev", IN_CREATE | IN_DELETE);
    for (;;) {
        if (!c && plat_ticks_ms() >= next_try) {
            next_try = plat_ticks_ms() + 30000;
            c = lx_dbus_system();
            if (c) {
                LxBusError e;
                lx_dbus.error_init(&e);
                lx_dbus.bus_add_match(c, "type='signal',sender='" UD_NAME "',path_namespace='" UD_PATH "'", &e);
                lx_dbus.error_free(&e);
                plat_atomic_inc(&revision);
            }
        }
        if (c) {
            bool change = false;
            if (!lx_dbus.connection_read_write(c, 0)) { lx_dbus_close(c); c = NULL; }
            for (LxMsg *g; c && (g = lx_dbus.connection_pop_message(c)) != NULL; lx_dbus.message_unref(g)) {
                const char *path = lx_dbus.message_get_path(g), *member = lx_dbus.message_get_member(g);
                if (!path || !member) continue;
                if (!strcmp(member, "PropertiesChanged") && !strncmp(path, UD_PATH "/block_devices/", sizeof UD_PATH "/block_devices/" - 1)) change = true;
                if (!strncmp(member, "Interfaces", 10)) {
                    LxVal *v = lx_val_read(g);
                    const LxVal *o = lx_at(v, 0);
                    if (o && strncmp(o->s, UD_PATH "/jobs/", sizeof UD_PATH "/jobs/" - 1)) change = true;
                    lx_val_free(v);
                }
            }
            if (change) plat_atomic_inc(&revision);
        }
        int bus = -1;
        if (c && !lx_dbus.connection_get_unix_fd(c, &bus)) bus = -1;
        struct pollfd p[3] = { { m, POLLPRI, 0 }, { n, POLLIN, 0 }, { bus, POLLIN, 0 } };
        int r = poll(p, 3, 30000);
        if (r > 0 && (p[0].revents & (POLLPRI | POLLERR))) plat_atomic_inc(&revision);
        if (r > 0 && (p[1].revents & POLLIN)) {
            char b[4096] __attribute__((aligned(8)));
            while (read(n, b, sizeof b) > 0) { }
            plat_atomic_inc(&revision);
        }
    }
    return NULL;
}
static void listen_start(void) {
    pthread_t t;
    if (!pthread_create(&t, NULL, listen_run, NULL)) pthread_detach(t);
}
uint32_t plat_disks_revision(void) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, listen_start);
    return (uint32_t)plat_atomic_get(&revision);
}

bool plat_disks_can_change(char *missing, int cap) {
    bool there = false;
    LxBus *c = lx_dbus_system();
    static const char *const M[] = { "ListNames", "ListActivatableNames" };
    for (int i = 0; c && !there && i < 2; i++) {
        LxMsg *m = lx_dbus.message_new_method_call("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", M[i]);
        LxVal *r = lx_ud_call(c, m, 5000, NULL, 0, NULL, 0);
        for (const LxVal *v = lx_at(r, 0) ? lx_at(r, 0)->child : NULL; v; v = v->next) if (!strcmp(v->s, UD_NAME)) there = true;
        lx_val_free(r);
    }
    lx_dbus_close(c);
    if (missing && cap > 0) copy_text(missing, (size_t)cap, there ? "" : "udisks2");
    return there;
}
