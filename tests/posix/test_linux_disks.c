/* test_linux_disks.c: the disk manager of Linux (src/plat/linux/disks*.c).
 *
 * Without arguments: the tests. They start a private dbus-daemon, put a small UDisks2 of their own on it (CONQUEROR_DISKS_BUS), and give
 * the code a folder with its own /sys, /proc and /run. No real disk is read or written. Exit code 77: dbus-daemon is missing.
 *
 * "test_linux_disks tool list", "tool health <device>" and "test_linux_disks tool run <device> <partition or 0> <op> <args as JSON> [stop after ms]" use the real
 * UDisks2 for tools/linux/test_disks.sh. "run" refuses each device that is not a loop device with its file in $DISKS_ONLY_BELOW. */
#include "disks_lx.h"
#include "disks.h"
#include "json.h"
#include "disks_doc.h"
#include "plat/plat_crypt.h"
#include "test.h"

#include <dlfcn.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <unistd.h>

#include "plat/plat_sync.h"
#include "plat/plat_time.h"

/* ---- the state of the small UDisks2 ---- */

enum { MAXP = 12, MAXD = 14 };
typedef struct FPart {
    int num;
    uint64_t start, len;
    char type[40], uuid[40], name[40], id[24], usage[16], fsid[40], label[64], mount[80];
    uint64_t fs_size;
    bool box, inside, luks, open, conf;        /* box: the extended partition, inside: a logical one; open: LUKS with its text open */
    char in_id[24], in_usage[16], in_fsid[40], in_label[64];     /* the open text of LUKS */
    char pass[64];                             /* of an encrypted partition */
} FPart;
typedef struct FDisk {
    char name[16], style[8], guid[40], serial[40], model[40], bus[8], file[80];
    int major, minor, seq;
    uint64_t size;
    char id[24], usage[16], fsid[40], mount[80];      /* a file system on the full disk */
    bool ro, loop, removable, no_media;
    int smart;                                 /* 1: ATA, 2: NVMe */
    bool failing;
    int bad;
    FPart p[MAXP];
    int n;
} FDisk;
static FDisk F[MAXD];
static int nF;
static pthread_mutex_t F_lock = PTHREAD_MUTEX_INITIALIZER;
static char F_log[8000];                       /* the calls that change something, one in each line */
static int F_writes;
static const char *F_mounts, *F_swaps;         /* extra lines of mountinfo and swaps */

/* what goes wrong */
static char F_error[80];                       /* the D-Bus error of the calls of this method */
static char F_error_method[40];
static bool F_fs_lies;                         /* Filesystem.Resize says yes and does nothing */
static bool F_slow_erase;                      /* a format with "erase" waits for a Cancel */
static bool F_repair_says_no;
static void (*F_after)(const char *method);    /* runs after a call, with the lock */
static char F_given[64];                       /* the password of the last format with encryption */
#define RIGHT "open sesame"

static char root[300];                         /* the folder of /sys, /proc, /run */

static void make_above(char *path) {
    for (char *s = path + strlen(root) + 1; (s = strchr(s, '/')) != NULL; s++) { *s = 0; mkdir(path, 0755); *s = '/'; }
}
static void put_file(const char *rel, const char *text) {
    char p[600];
    snprintf(p, sizeof p, "%s/%s", root, rel);
    make_above(p);
    FILE *f = fopen(p, "we");
    if (f) { fputs(text, f); fclose(f); }
}
static void put_num(const char *dir, const char *file, uint64_t v) {
    char rel[300], b[32];
    snprintf(rel, sizeof rel, "%s/%s", dir, file);
    snprintf(b, sizeof b, "%llu\n", (unsigned long long)v);
    put_file(rel, b);
}
static void put_link(const char *rel, const char *to) {
    char p[600];
    snprintf(p, sizeof p, "%s/%s", root, rel);
    make_above(p);
    unlink(p);
    if (symlink(to, p)) printf("  no link %s\n", p);
}
static void node(const char *dir, const char *name, int ma, int mi, uint64_t size) {
    char rel[300], to[600], b[200];
    snprintf(b, sizeof b, "%d:%d\n", ma, mi);
    snprintf(rel, sizeof rel, "%s/dev", dir);
    put_file(rel, b);
    put_num(dir, "size", size / 512);
    snprintf(rel, sizeof rel, "sys/dev/block/%d:%d", ma, mi);
    snprintf(to, sizeof to, "%s/%s", root, dir);
    put_link(rel, to);
    snprintf(rel, sizeof rel, "sys/class/block/%s", name);
    put_link(rel, to);
}
static void part_name(const FDisk *d, int num, char *out, size_t cap) {
    snprintf(out, cap, "%s%s%d", d->name, d->name[strlen(d->name) - 1] <= '9' ? "p" : "", num);
}
/* Writes the /sys, /proc and /run of the state. */
static void write_sys(void) {
    char cmd[1000], dir[200], rel[300], b[1200], name[32];
    static char mounts[6000];
    snprintf(cmd, sizeof cmd, "rm -rf '%s/sys' '%s/run' '%s/proc'", root, root, root);
    if (system(cmd)) printf("  rm failed\n");
    int m = snprintf(mounts, sizeof mounts, "%s", F_mounts ? F_mounts : "");
    for (int i = 0; i < nF; i++) {
        const FDisk *d = &F[i];
        snprintf(dir, sizeof dir, "sys/devices/%s", d->name);
        node(dir, d->name, d->major, d->minor, d->size);
        put_num(dir, "diskseq", (uint64_t)d->seq);
        put_num(dir, "ro", d->ro);
        put_num(dir, "removable", d->removable);
        put_num(dir, "queue/logical_block_size", 512);
        put_num(dir, "queue/physical_block_size", 4096);
        snprintf(rel, sizeof rel, "%s/device/model", dir);
        put_file(rel, d->model);
        snprintf(rel, sizeof rel, "%s/device/serial", dir);
        put_file(rel, d->serial);
        if (d->loop) { snprintf(rel, sizeof rel, "%s/loop/backing_file", dir); put_file(rel, d->file); }
        snprintf(rel, sizeof rel, "sys/block/%s", d->name);
        snprintf(b, sizeof b, "%s/%s", root, dir);
        put_link(rel, b);
        snprintf(rel, sizeof rel, "run/udev/data/b%d:%d", d->major, d->minor);
        snprintf(b, sizeof b, "S:x\nE:ID_BUS=%s\nE:ID_SERIAL_SHORT=%s\n%s%s%s%s%s%s", d->bus, d->serial, d->style[0] ? "E:ID_PART_TABLE_TYPE=" : "", d->style, d->style[0] ? "\n" : "",
                 d->guid[0] ? "E:ID_PART_TABLE_UUID=" : "", d->guid, d->guid[0] ? "\n" : "");
        if (d->id[0]) snprintf(b + strlen(b), sizeof b - strlen(b), "E:ID_FS_TYPE=%s\nE:ID_FS_USAGE=%s\n", d->id, d->usage);
        put_file(rel, b);
        for (int k = 0; k < d->n; k++) {
            const FPart *p = &d->p[k];
            part_name(d, p->num, name, sizeof name);
            snprintf(rel, sizeof rel, "%s/%s", dir, name);
            node(rel, name, d->major, d->minor + p->num, p->box ? 1024 : p->len);
            put_num(rel, "start", p->start / 512);
            put_num(rel, "partition", (uint64_t)p->num);
            snprintf(rel, sizeof rel, "run/udev/data/b%d:%d", d->major, d->minor + p->num);
            snprintf(b, sizeof b, "E:ID_FS_TYPE=%s\nE:ID_FS_USAGE=%s\nE:ID_FS_LABEL_ENC=%s\nE:ID_PART_ENTRY_TYPE=%s\nE:ID_PART_ENTRY_UUID=%s\nE:ID_PART_ENTRY_NAME=a\\x20b\n", p->id, p->usage,
                     p->label, p->type, p->uuid);
            put_file(rel, b);
            if (p->open) {
                char slave[300], dm[100], to[600];
                snprintf(name, sizeof name, "dm-%d", i * 10 + k);
                snprintf(dm, sizeof dm, "sys/devices/%s", name);
                node(dm, name, 253, i * 10 + k, p->len);
                part_name(d, p->num, name, sizeof name);
                snprintf(slave, sizeof slave, "%s/slaves/%s", dm, name);
                snprintf(to, sizeof to, "%s/sys/devices/%s/%s", root, d->name, name);
                put_link(slave, to);
                snprintf(slave, sizeof slave, "sys/devices/%s/%s/holders/dm-%d", d->name, name, i * 10 + k);
                snprintf(to, sizeof to, "%s/%s", root, dm);
                put_link(slave, to);
            }
            if (p->mount[0])
                m += snprintf(mounts + m, sizeof mounts - (size_t)m, "50 1 %d:%d / %s rw - %s /dev/%s rw\n", p->open ? 253 : d->major, p->open ? i * 10 + k : d->minor + p->num, p->mount,
                              p->open ? p->in_id : p->id, name);
        }
        if (d->mount[0]) m += snprintf(mounts + m, sizeof mounts - (size_t)m, "51 1 %d:%d / %s rw - %s /dev/%s rw\n", d->major, d->minor, d->mount, d->id, d->name);
    }
    put_file("proc/self/mountinfo", mounts);
    snprintf(b, sizeof b, "Filename\t\t\t\tType\t\tSize\t\tUsed\t\tPriority\n%s", F_swaps ? F_swaps : "");
    put_file("proc/swaps", b);
}

static FDisk *add_disk(const char *name, int ma, int mi, uint64_t size, const char *style, const char *serial, const char *bus) {
    FDisk *d = &F[nF++];
    memset(d, 0, sizeof *d);
    snprintf(d->name, sizeof d->name, "%s", name);
    snprintf(d->style, sizeof d->style, "%s", style);
    snprintf(d->serial, sizeof d->serial, "%s", serial);
    snprintf(d->model, sizeof d->model, "Disk %s", name);
    snprintf(d->bus, sizeof d->bus, "%s", bus);
    if (!strcmp(style, "gpt")) snprintf(d->guid, sizeof d->guid, "aaaaaaaa-0000-0000-0000-0000%04x%04x", (unsigned)ma, (unsigned)mi);
    d->major = ma;
    d->minor = mi;
    d->seq = 10 + nF;
    d->size = size;
    return d;
}
#define LINUX_TYPE "0fc63daf-8483-4772-8e79-3d69d8477de4"
static FPart *add_part(FDisk *d, int num, uint64_t start, uint64_t len, const char *type, const char *id, const char *label, const char *mount) {
    FPart *p = &d->p[d->n++];
    memset(p, 0, sizeof *p);
    p->num = num;
    p->start = start;
    p->len = len;
    snprintf(p->type, sizeof p->type, "%s", type);
    if (!strcmp(d->style, "gpt")) snprintf(p->uuid, sizeof p->uuid, "bbbbbbbb-0000-0000-%04x-0000%04x%04x", (unsigned)d->major, (unsigned)d->minor, (unsigned)num);
    snprintf(p->id, sizeof p->id, "%s", id);
    snprintf(p->usage, sizeof p->usage, "%s", !id[0] ? "" : !strcmp(id, "swap") ? "other" : strstr(id, "member") ? "raid" : !strcmp(id, "crypto_LUKS") || !strcmp(id, "BitLocker") ? "crypto" : "filesystem");
    if (id[0]) snprintf(p->fsid, sizeof p->fsid, "fs-%d-%d-%d", d->major, d->minor, num);
    snprintf(p->label, sizeof p->label, "%s", label);
    snprintf(p->mount, sizeof p->mount, "%s", mount);
    p->fs_size = !strncmp(id, "ext", 3) || !strcmp(id, "xfs") ? len : 0;
    p->luks = !strcmp(id, "crypto_LUKS") || !strcmp(id, "BitLocker");
    if (p->luks) {
        snprintf(p->pass, sizeof p->pass, "%s", RIGHT);
        snprintf(p->in_id, sizeof p->in_id, "%s", !strcmp(id, "BitLocker") ? "ntfs" : "ext4");
        snprintf(p->in_usage, sizeof p->in_usage, "filesystem");
        snprintf(p->in_fsid, sizeof p->in_fsid, "inner-%d-%d-%d", d->major, d->minor, num);
    }
    return p;
}
#define G (1024ull * MIB)

/* The PC of the tests: the system on sda (EFI, an open LUKS with "/"), and disks of each type. */
static void fresh(void) {
    pthread_mutex_lock(&F_lock);
    nF = 0;
    F_log[0] = F_error[0] = F_error_method[0] = 0;
    F_writes = 0;
    F_fs_lies = F_slow_erase = F_repair_says_no = false;
    F_given[0] = 0;
    F_after = NULL;
    F_mounts = F_swaps = NULL;
    FDisk *d = add_disk("sda", 8, 0, 100 * G, "gpt", "SYS0001", "ata");
    add_part(d, 1, MIB, 512 * MIB, "c12a7328-f81f-11d2-ba4b-00a0c93ec93b", "vfat", "", "/boot/efi");
    FPart *p = add_part(d, 2, 513 * MIB, 60 * G, LINUX_TYPE, "crypto_LUKS", "", "/");
    p->open = true;
    snprintf(p->in_id, sizeof p->in_id, "ext4");
    snprintf(p->in_usage, sizeof p->in_usage, "filesystem");
    snprintf(p->in_fsid, sizeof p->in_fsid, "root-uuid");
    add_part(d, 3, 70 * G, 10 * G, LINUX_TYPE, "ext4", "spare", "");
    d->smart = 1;
    d = add_disk("sdb", 8, 16, 64 * G, "gpt", "DATA0001", "usb");
    d->removable = true;
    add_part(d, 1, MIB, 10 * G, LINUX_TYPE, "ext4", "photos", "/run/media/me/photos");
    add_part(d, 2, 20 * G, 10 * G, "ebd0a0a2-b9e5-4433-87c0-68b6b72699c7", "ntfs", "games", "");
    add_part(d, 3, 40 * G, 5 * G, LINUX_TYPE, "crypto_LUKS", "", "");
    d = add_disk("sdc", 8, 32, 16 * G, "dos", "STICK001", "usb");
    add_part(d, 1, MIB, 4 * G, "0x0c", "vfat", "STICK", "");
    add_part(d, 2, 8 * G, 8 * G, "0x05", "", "", "")->box = true;
    add_part(d, 5, 8 * G + MIB, 2 * G, "0x83", "ext4", "log", "")->inside = true;
    add_part(d, 6, 11 * G, 2 * G, "0x83", "ext4", "log2", "")->inside = true;
    d = add_disk("sdd", 8, 48, 8 * G, "", "WHOLE001", "usb");
    snprintf(d->id, sizeof d->id, "vfat");
    snprintf(d->usage, sizeof d->usage, "filesystem");
    snprintf(d->fsid, sizeof d->fsid, "WHOLE-FS");
    add_disk("sde", 8, 64, 32 * G, "", "", "usb");                       /* blank, no serial number */
    d = add_disk("sdf", 8, 80, 32 * G, "gpt", "RAID0001", "ata");
    add_part(d, 1, MIB, 10 * G, LINUX_TYPE, "LVM2_member", "", "");
    add_part(d, 2, 11 * G, 10 * G, LINUX_TYPE, "linux_raid_member", "", "");
    snprintf(add_part(d, 3, 22 * G, 5 * G, LINUX_TYPE, "btrfs", "pool", "")->fsid, 40, "pool-uuid");
    d = add_disk("sdg", 8, 96, 32 * G, "gpt", "POOL0002", "ata");
    snprintf(add_part(d, 1, MIB, 5 * G, LINUX_TYPE, "btrfs", "pool", "")->fsid, 40, "pool-uuid");
    add_part(d, 2, 6 * G, 5 * G, LINUX_TYPE, "btrfs", "alone", "");
    add_part(d, 3, 12 * G, 1 * G, DISK_GUID_MOVING, "", "", "");
    d = add_disk("nvme0n1", 259, 0, 200 * G, "gpt", "NVME0001", "");
    d->smart = 2;
    d->bad = 3;
    d = add_disk("loop0", 7, 0, 100 * MIB, "", "", "");
    d->loop = d->ro = true;
    snprintf(d->file, sizeof d->file, "/var/lib/snapd/snaps/x.snap");
    add_disk("sr0", 11, 0, 4 * G, "", "", "ata");
    d = add_disk("sdh", 8, 112, 0, "", "READER01", "usb");
    d->no_media = true;
    write_sys();
    pthread_mutex_unlock(&F_lock);
}

/* ---- the service ---- */

static LxMsg *(*new_signal)(const char *, const char *, const char *);
static LxBus *S_bus;
static volatile bool S_end;
static LxMsg *S_waits;                         /* the format that waits for a Cancel */

static void face_open(LxIter *obj, const char *name, LxIter *e, LxIter *props) {
    char n[96];
    const char *q = n;
    snprintf(n, sizeof n, UD_NAME ".%s", name);
    lx_dbus.message_iter_open_container(obj, 'e', NULL, e);
    lx_dbus.message_iter_append_basic(e, 's', &q);
    lx_dbus.message_iter_open_container(e, 'a', "{sv}", props);
}
static void face_close(LxIter *obj, LxIter *e, LxIter *props) {
    lx_dbus.message_iter_close_container(e, props);
    lx_dbus.message_iter_close_container(obj, e);
}
static void t_s(LxIter *p, const char *k, const char *v) { lx_opt(p, k, 's', &v); }
static void t_o(LxIter *p, const char *k, const char *v) { lx_opt(p, k, 'o', &v); }
static void t_t(LxIter *p, const char *k, uint64_t v) { lx_opt(p, k, 't', &v); }
static void t_b(LxIter *p, const char *k, bool v) { unsigned b = v; lx_opt(p, k, 'b', &b); }
static void bytes_in(LxIter *in, const char *v) {
    LxIter a;
    lx_dbus.message_iter_open_container(in, 'a', "y", &a);
    for (const char *s = v; ; s++) { unsigned char c = (unsigned char)*s; lx_dbus.message_iter_append_basic(&a, 'y', &c); if (!c) break; }
    lx_dbus.message_iter_close_container(in, &a);
}
static void t_ay(LxIter *p, const char *k, const char *v, bool list) {       /* list: aay with one text or none */
    LxIter e, x, l;
    lx_dbus.message_iter_open_container(p, 'e', NULL, &e);
    lx_dbus.message_iter_append_basic(&e, 's', &k);
    lx_dbus.message_iter_open_container(&e, 'v', list ? "aay" : "ay", &x);
    if (list) {
        lx_dbus.message_iter_open_container(&x, 'a', "ay", &l);
        if (v[0]) bytes_in(&l, v);
        lx_dbus.message_iter_close_container(&x, &l);
    } else bytes_in(&x, v);
    lx_dbus.message_iter_close_container(&e, &x);
    lx_dbus.message_iter_close_container(p, &e);
}
static void t_list(LxIter *p, const char *k, int type, const char *const *v, int n) {
    LxIter e, x, l;
    char sig[3] = { 'a', (char)type, 0 };
    lx_dbus.message_iter_open_container(p, 'e', NULL, &e);
    lx_dbus.message_iter_append_basic(&e, 's', &k);
    lx_dbus.message_iter_open_container(&e, 'v', sig, &x);
    lx_dbus.message_iter_open_container(&x, 'a', sig + 1, &l);
    for (int i = 0; i < n; i++) lx_dbus.message_iter_append_basic(&l, type, &v[i]);
    lx_dbus.message_iter_close_container(&x, &l);
    lx_dbus.message_iter_close_container(&e, &x);
    lx_dbus.message_iter_close_container(p, &e);
}
static void t_conf(LxIter *p, bool any) {
    LxIter e, x, l, s, d;
    const char *k = "Configuration", *f = "fstab";
    lx_dbus.message_iter_open_container(p, 'e', NULL, &e);
    lx_dbus.message_iter_append_basic(&e, 's', &k);
    lx_dbus.message_iter_open_container(&e, 'v', "a(sa{sv})", &x);
    lx_dbus.message_iter_open_container(&x, 'a', "(sa{sv})", &l);
    if (any) {
        lx_dbus.message_iter_open_container(&l, 'r', NULL, &s);
        lx_dbus.message_iter_append_basic(&s, 's', &f);
        lx_dbus.message_iter_open_container(&s, 'a', "{sv}", &d);
        lx_dbus.message_iter_close_container(&s, &d);
        lx_dbus.message_iter_close_container(&l, &s);
    }
    lx_dbus.message_iter_close_container(&x, &l);
    lx_dbus.message_iter_close_container(&e, &x);
    lx_dbus.message_iter_close_container(p, &e);
}

#define BD UD_PATH "/block_devices/"
static void obj_open(LxIter *all, const char *path, LxIter *e, LxIter *obj) {
    lx_dbus.message_iter_open_container(all, 'e', NULL, e);
    lx_dbus.message_iter_append_basic(e, 'o', &path);
    lx_dbus.message_iter_open_container(e, 'a', "{sa{sv}}", obj);
}
static void obj_close(LxIter *all, LxIter *e, LxIter *obj) {
    lx_dbus.message_iter_close_container(e, obj);
    lx_dbus.message_iter_close_container(all, e);
}
static void block_face(LxIter *obj, const char *dev, int ma, int mi, uint64_t size, const char *drive, const char *id, const char *usage, const char *fsid, const char *label, const char *backing,
                       bool ro, bool conf) {
    LxIter e, p;
    char d[40];
    snprintf(d, sizeof d, "/dev/%s", dev);
    face_open(obj, "Block", &e, &p);
    t_ay(&p, "Device", d, false);
    t_t(&p, "DeviceNumber", makedev((unsigned)ma, (unsigned)mi));
    t_t(&p, "Size", size);
    t_b(&p, "ReadOnly", ro);
    t_o(&p, "Drive", drive);
    t_o(&p, "MDRaidMember", "/");
    t_s(&p, "IdType", id);
    t_s(&p, "IdUsage", usage);
    t_s(&p, "IdVersion", !strcmp(id, "vfat") ? "FAT32" : "");
    t_s(&p, "IdUUID", fsid);
    t_s(&p, "IdLabel", label);
    t_o(&p, "CryptoBackingDevice", backing);
    t_conf(&p, conf);
    face_close(obj, &e, &p);
}
static void fs_face(LxIter *obj, const char *mount, uint64_t size) {
    LxIter e, p;
    face_open(obj, "Filesystem", &e, &p);
    t_ay(&p, "MountPoints", mount, true);
    t_t(&p, "Size", size);
    face_close(obj, &e, &p);
}
static void managed(LxMsg *reply) {
    LxIter it, all, e, obj, f, p;
    lx_dbus.message_iter_init_append(reply, &it);
    lx_dbus.message_iter_open_container(&it, 'a', "{oa{sa{sv}}}", &all);
    obj_open(&all, UD_PATH "/Manager", &e, &obj);
    face_open(&obj, "Manager", &f, &p);
    t_s(&p, "Version", "2.99-fake");
    face_close(&obj, &f, &p);
    obj_close(&all, &e, &obj);
    for (int i = 0; i < nF; i++) {
        const FDisk *d = &F[i];
        char path[120], drive[120], table[120];
        snprintf(table, sizeof table, BD "%s", d->name);
        snprintf(drive, sizeof drive, UD_PATH "/drives/D%d", i);
        if (!d->loop) {
            obj_open(&all, drive, &e, &obj);
            face_open(&obj, "Drive", &f, &p);
            t_s(&p, "Vendor", "");
            t_s(&p, "Model", d->model);
            t_s(&p, "Serial", d->serial);
            t_s(&p, "ConnectionBus", !strcmp(d->bus, "usb") ? "usb" : "");
            t_b(&p, "Removable", d->removable);
            t_b(&p, "MediaAvailable", !d->no_media);
            face_close(&obj, &f, &p);
            if (!strcmp(d->bus, "ata")) {
                double kelvin = 313.15;
                face_open(&obj, "Drive.Ata", &f, &p);
                t_b(&p, "SmartSupported", d->smart == 1);
                t_b(&p, "SmartEnabled", d->smart == 1);
                t_t(&p, "SmartUpdated", d->smart == 1 ? 1000 : 0);
                t_b(&p, "SmartFailing", d->failing);
                t_t(&p, "SmartPowerOnSeconds", 7200 * 3600ull);
                lx_opt(&p, "SmartTemperature", 'd', &kelvin);
                t_t(&p, "SmartNumBadSectors", (uint64_t)d->bad);
                t_s(&p, "SmartSelftestStatus", "success");
                face_close(&obj, &f, &p);
            }
            if (d->smart == 2) {
                static const char *const W[] = { "temperature" };
                uint16_t kelvin = 318;
                face_open(&obj, "NVMe.Controller", &f, &p);
                t_t(&p, "SmartUpdated", 1000);
                t_t(&p, "SmartPowerOnHours", 1234);
                lx_opt(&p, "SmartTemperature", 'q', &kelvin);
                t_list(&p, "SmartCriticalWarning", 's', W, d->failing ? 1 : 0);
                face_close(&obj, &f, &p);
            }
            obj_close(&all, &e, &obj);
        }
        obj_open(&all, table, &e, &obj);
        block_face(&obj, d->name, d->major, d->minor, d->size, d->loop ? "/" : drive, d->id, d->usage, d->fsid, "", "/", d->ro, false);
        if (d->style[0]) { face_open(&obj, "PartitionTable", &f, &p); t_s(&p, "Type", d->style); face_close(&obj, &f, &p); }
        if (d->id[0] && !strcmp(d->usage, "filesystem")) fs_face(&obj, d->mount, 0);
        if (d->loop) { face_open(&obj, "Loop", &f, &p); t_ay(&p, "BackingFile", d->file, false); face_close(&obj, &f, &p); }
        obj_close(&all, &e, &obj);
        for (int k = 0; k < d->n; k++) {
            const FPart *q = &d->p[k];
            char name[32];
            part_name(d, q->num, name, sizeof name);
            snprintf(path, sizeof path, BD "%s", name);
            obj_open(&all, path, &e, &obj);
            block_face(&obj, name, d->major, d->minor + q->num, q->len, d->loop ? "/" : drive, q->id, q->usage, q->fsid, q->label, "/", d->ro, q->conf);
            face_open(&obj, "Partition", &f, &p);
            uint32_t num = (uint32_t)q->num;
            lx_opt(&p, "Number", 'u', &num);
            t_s(&p, "Type", q->type);
            t_t(&p, "Offset", q->start);
            t_t(&p, "Size", q->len);
            t_s(&p, "Name", q->name);
            t_s(&p, "UUID", q->uuid);
            t_o(&p, "Table", table);
            t_b(&p, "IsContainer", q->box);
            t_b(&p, "IsContained", q->inside);
            face_close(&obj, &f, &p);
            if (q->luks) {
                char clear[120] = "/";
                if (q->open) snprintf(clear, sizeof clear, BD "dm_2d%d", i * 10 + k);
                face_open(&obj, "Encrypted", &f, &p);
                t_s(&p, "HintEncryptionType", "luks2");
                t_o(&p, "CleartextDevice", clear);
                face_close(&obj, &f, &p);
            }
            else if (!strcmp(q->usage, "filesystem")) fs_face(&obj, q->mount, q->fs_size);
            obj_close(&all, &e, &obj);
            if (q->open) {
                char clear[120], dm[24];
                snprintf(dm, sizeof dm, "dm-%d", i * 10 + k);
                snprintf(clear, sizeof clear, BD "dm_2d%d", i * 10 + k);
                obj_open(&all, clear, &e, &obj);
                block_face(&obj, dm, 253, i * 10 + k, q->len - 16 * MIB, "/", q->in_id, q->in_usage, q->in_fsid, q->in_label, path, false, false);
                fs_face(&obj, q->mount, 0);
                obj_close(&all, &e, &obj);
            }
        }
    }
    lx_dbus.message_iter_close_container(&it, &all);
}

/* Finds the disk and the partition of an object path. *part NULL: the disk itself. */
static FDisk *of_path(const char *path, FPart **part) {
    *part = NULL;
    for (int i = 0; i < nF; i++) {
        char p[120], name[32];
        snprintf(p, sizeof p, BD "%s", F[i].name);
        if (!strcmp(p, path)) return &F[i];
        for (int k = 0; k < F[i].n; k++) {
            part_name(&F[i], F[i].p[k].num, name, sizeof name);
            snprintf(p, sizeof p, BD "%s", name);
            if (!strcmp(p, path)) { *part = &F[i].p[k]; return &F[i]; }
            snprintf(p, sizeof p, BD "dm_2d%d", i * 10 + k);
            if (F[i].p[k].open && !strcmp(p, path)) { *part = &F[i].p[k]; return &F[i]; }
        }
    }
    return NULL;
}
static void signal_job(const char *path, double progress, bool add) {
    const char *job = UD_PATH "/jobs/7", *manager = UD_PATH, *iface = UD_NAME ".Job";
    LxIter it, all, e, p;
    LxMsg *m = add ? new_signal(manager, "org.freedesktop.DBus.ObjectManager", "InterfacesAdded") : new_signal(job, "org.freedesktop.DBus.Properties", "PropertiesChanged");
    uint32_t uid = getuid();
    lx_dbus.message_iter_init_append(m, &it);
    if (add) {
        lx_dbus.message_iter_append_basic(&it, 'o', &job);
        lx_dbus.message_iter_open_container(&it, 'a', "{sa{sv}}", &all);
        face_open(&all, "Job", &e, &p);
        t_s(&p, "Operation", "format-erase");
        lx_opt(&p, "StartedByUID", 'u', &uid);
        t_list(&p, "Objects", 'o', &path, 1);
    } else {
        lx_dbus.message_iter_append_basic(&it, 's', &iface);
        lx_dbus.message_iter_open_container(&it, 'a', "{sv}", &p);
    }
    lx_opt(&p, "Progress", 'd', &progress);
    if (add) { face_close(&all, &e, &p); lx_dbus.message_iter_close_container(&it, &all); }
    else {
        lx_dbus.message_iter_close_container(&it, &p);
        lx_dbus.message_iter_open_container(&it, 'a', "s", &p);
        lx_dbus.message_iter_close_container(&it, &p);
    }
    lx_dbus.connection_send(S_bus, m, NULL);
    lx_dbus.message_unref(m);
}
static void set_fs(FDisk *d, FPart *p, const char *fs, const char *label) {
    static int made;
    snprintf(p ? p->id : d->id, 24, "%s", fs);
    snprintf(p ? p->usage : d->usage, 16, "%s", !strcmp(fs, "swap") ? "other" : fs[0] ? "filesystem" : "");
    snprintf(p ? p->fsid : d->fsid, 40, "made-%d", ++made);
    if (!p) return;
    snprintf(p->label, sizeof p->label, "%s", label);
    p->luks = p->open = false;
    p->fs_size = !strncmp(fs, "ext", 3) ? p->len : 0;
    if (d->style[0] == 'd') snprintf(p->type, sizeof p->type, "%s", !strcmp(fs, "vfat") ? "0x0c" : !strcmp(fs, "ext4") ? "0x83" : "0x07");
}

static bool asks_only(const char *method) {
    return !strcmp(method, "GetManagedObjects") || !strncmp(method, "Can", 3) || !strcmp(method, "SmartGetAttributes") || !strcmp(method, "SmartUpdate") || !strcmp(method, "Cancel");
}
/* Answers one call. It takes the message. */
static void answer(LxMsg *m) {
    const char *path = lx_dbus.message_get_path(m), *method = lx_dbus.message_get_member(m), *iface = lx_dbus.message_get_interface(m);
    LxVal *a = lx_val_read(m);
    LxMsg *r = NULL;
    const char *error = NULL, *error_text = "The fake says no.";
    LxIter it, st;
    FPart *p;
    if (!iface) iface = UD_NAME ".none";
    pthread_mutex_lock(&F_lock);
    FDisk *d = of_path(path, &p);
    bool asks = asks_only(method), secret = !strcmp(method, "Unlock") || !strcmp(method, "ChangePassphrase");
    if (!asks) {
        const char *leaf = strrchr(path, '/') + 1;
        F_writes++;
        snprintf(F_log + strlen(F_log), sizeof F_log - strlen(F_log), "%s.%s %s %s %llu\n", strrchr(iface, '.') + 1, method, leaf, !secret && lx_at(a, 0) && lx_at(a, 0)->type == 's' ? lx_at(a, 0)->s : "",
                 (unsigned long long)(lx_at(a, 0) && lx_at(a, 0)->type == 'n' ? lx_at(a, 0)->u : 0));
    }
    if (F_error[0] && !strcmp(F_error_method, method)) error = F_error;
    else if (!strcmp(method, "GetManagedObjects")) { r = lx_dbus.message_new_method_return(m); managed(r); }
    else if (!strncmp(method, "Can", 3) && strcmp(method, "Cancel")) {
        const char *fs = lx_at(a, 0)->s;
        unsigned yes = strcmp(fs, "f2fs") != 0;
        const char *missing = yes ? "" : "mkfs.f2fs";
        uint64_t mode = !strcmp(fs, "btrfs") ? 24 : !strcmp(fs, "ext4") ? 22 : !strcmp(fs, "xfs") ? 20 : 6;
        if (!strcmp(method, "CanResize") && !strcmp(fs, "exfat")) error = UD_NAME ".Error.NotSupported";
        else {
            r = lx_dbus.message_new_method_return(m);
            lx_dbus.message_iter_init_append(r, &it);
            lx_dbus.message_iter_open_container(&it, 'r', NULL, &st);
            lx_dbus.message_iter_append_basic(&st, 'b', &yes);
            if (!strcmp(method, "CanResize")) lx_dbus.message_iter_append_basic(&st, 't', &mode);
            lx_dbus.message_iter_append_basic(&st, 's', &missing);
            lx_dbus.message_iter_close_container(&it, &st);
        }
    } else if (!strcmp(method, "SmartGetAttributes")) {
        LxIter o;
        unsigned char used = 95;
        r = lx_dbus.message_new_method_return(m);
        lx_dbus.message_iter_init_append(r, &it);
        if (strstr(iface, "NVMe")) {
            lx_dbus.message_iter_open_container(&it, 'a', "{sv}", &o);
            lx_opt(&o, "percent_used", 'y', &used);
            t_t(&o, "media_errors", 3);
            t_t(&o, "unsafe_shutdowns", 9);
            t_t(&o, "total_data_written", 5000000000000ull);
        } else lx_dbus.message_iter_open_container(&it, 'a', "(ysqiiixia{sv})", &o);
        lx_dbus.message_iter_close_container(&it, &o);
    } else if (!strcmp(method, "Cancel")) {
        if (S_waits) {
            LxMsg *c = lx_dbus.message_new_error(S_waits, UD_NAME ".Error.Cancelled", "Operation was cancelled");
            lx_dbus.connection_send(S_bus, c, NULL);
            lx_dbus.message_unref(c);
            lx_dbus.message_unref(S_waits);
            S_waits = NULL;
        }
    } else if (!strcmp(method, "SmartUpdate")) { if (F[0].smart == 1) F[0].bad++; }
    else if (!d) error = "org.freedesktop.DBus.Error.UnknownObject";
    else if (!strcmp(method, "Unmount")) { char *mt = p ? p->mount : d->mount; if (mt[0]) mt[0] = 0; else error = UD_NAME ".Error.NotMounted"; }
    else if (!strcmp(method, "Lock")) p->open = false;
    else if (!strcmp(method, "Unlock")) {
        if (strcmp(lx_at(a, 0)->s, p->pass)) {
            error = UD_NAME ".Error.Failed";
            error_text = "Error unlocking: Failed to activate device: Operation not permitted";
        } else {
            char full[120];
            const char *q = full;
            p->open = true;
            snprintf(full, sizeof full, BD "dm_2d%d", (int)(d - F) * 10 + (int)(p - d->p));
            r = lx_dbus.message_new_method_return(m);
            lx_dbus.message_iter_init_append(r, &it);
            lx_dbus.message_iter_append_basic(&it, 'o', &q);
        }
    } else if (!strcmp(method, "ChangePassphrase")) {
        if (strcmp(lx_at(a, 0)->s, p->pass)) {
            error = UD_NAME ".Error.Failed";
            error_text = "Error changing passphrase: No key available with this passphrase.";
        } else snprintf(p->pass, sizeof p->pass, "%s", lx_at(a, 1)->s);
    } else if (!strcmp(method, "Mount")) {
        char *mt = p ? p->mount : d->mount;
        const char *q = mt;
        snprintf(mt, 80, "/run/media/me/%s", p && p->label[0] ? p->label : "disk");
        r = lx_dbus.message_new_method_return(m);
        lx_dbus.message_iter_init_append(r, &it);
        lx_dbus.message_iter_append_basic(&it, 's', &q);
    } else if (!strcmp(method, "SetLabel")) snprintf(p->label, sizeof p->label, "%s", lx_at(a, 0)->s);
    else if (!strcmp(method, "Repair") || !strcmp(method, "Check")) {
        unsigned yes = !F_repair_says_no;
        r = lx_dbus.message_new_method_return(m);
        lx_dbus.message_iter_init_append(r, &it);
        lx_dbus.message_iter_append_basic(&it, 'b', &yes);
    } else if (!strcmp(method, "Format")) {
        const char *type = lx_at(a, 0)->s;
        const LxVal *o = lx_at(a, 1);
        if (lx_get(o, "erase") && F_slow_erase) {
            signal_job(path, 0.0, true);
            S_waits = m;                       /* no answer now: Cancel gives it */
            pthread_mutex_unlock(&F_lock);
            lx_val_free(a);
            return;
        }
        if (!strcmp(type, "gpt") || !strcmp(type, "dos")) {
            snprintf(d->style, sizeof d->style, "%s", type);
            d->n = 0;
            d->id[0] = d->usage[0] = d->fsid[0] = d->guid[0] = 0;
            if (type[0] == 'g') snprintf(d->guid, sizeof d->guid, "cccccccc-0000-0000-0000-%012d", F_writes);
        } else if (p && lx_get(o, "encrypt.passphrase")) {
            char label[64];
            snprintf(label, sizeof label, "%s", lx_text(o, "label"));
            snprintf(F_given, sizeof F_given, "%s", lx_text(o, "encrypt.passphrase"));
            if (strcmp(lx_text(o, "encrypt.type"), "luks2")) error = UD_NAME ".Error.Failed";
            else {
                set_fs(d, p, "crypto_LUKS", "");
                snprintf(p->usage, sizeof p->usage, "crypto");
                p->luks = p->open = true;
                snprintf(p->pass, sizeof p->pass, "%s", F_given);
                snprintf(p->in_id, sizeof p->in_id, "%s", type);
                snprintf(p->in_usage, sizeof p->in_usage, "filesystem");
                snprintf(p->in_fsid, sizeof p->in_fsid, "new-inner-%d", F_writes);
                snprintf(p->in_label, sizeof p->in_label, "%s", label);
            }
        } else set_fs(d, p, type, lx_text(o, "label"));
    } else if (!strncmp(method, "CreatePartition", 15)) {
        uint64_t start = lx_at(a, 0)->u, len = lx_at(a, 1)->u;
        int num = 1;
        const char *kind = lx_text(lx_at(a, 4), "partition-type");
        if (!strcmp(kind, "logical")) { num = 5; start += MIB; len -= MIB; }
        for (int k = 0; k < d->n; k++) if (d->p[k].num == num) { num++; k = -1; }
        FPart *n = add_part(d, num, start, len, lx_at(a, 2)->s, "", "", "");
        n->inside = !strcmp(kind, "logical");
        if (n->uuid[0]) snprintf(n->uuid, sizeof n->uuid, "dddddddd-0000-0000-0000-%012d", F_writes);
        if (strlen(method) > 15) set_fs(d, n, lx_at(a, 5)->s, lx_text(lx_at(a, 6), "label"));
        char name[32], full[120];
        const char *q = full;
        part_name(d, num, name, sizeof name);
        snprintf(full, sizeof full, BD "%s", name);
        r = lx_dbus.message_new_method_return(m);
        lx_dbus.message_iter_init_append(r, &it);
        lx_dbus.message_iter_append_basic(&it, 'o', &q);
    } else if (!strcmp(method, "Delete")) {
        int k = (int)(p - d->p), num = p->num;
        memmove(p, p + 1, sizeof *p * (size_t)(d->n - k - 1));
        d->n--;
        if (num > 4 && d->style[0] == 'd') for (int i = 0; i < d->n; i++) if (d->p[i].num > num) d->p[i].num--;     /* logical partitions move up */
    } else if (!strcmp(method, "Resize") && strstr(iface, "Partition")) p->len = lx_at(a, 0)->u;
    else if (!strcmp(method, "Resize")) { if (!F_fs_lies && p->fs_size) p->fs_size = lx_at(a, 0)->u ? lx_at(a, 0)->u : p->len; }
    else if (strcmp(method, "Rescan")) error = "org.freedesktop.DBus.Error.UnknownMethod";
    if (!asks && F_after) F_after(method);
    if (!asks) write_sys();
    if (error) r = lx_dbus.message_new_error(m, error, error_text);
    else if (!r) r = lx_dbus.message_new_method_return(m);
    lx_dbus.connection_send(S_bus, r, NULL);
    lx_dbus.message_unref(r);
    lx_dbus.message_unref(m);
    pthread_mutex_unlock(&F_lock);
    lx_val_free(a);
}
static void *serve(void *arg) {
    (void)arg;
    while (!S_end && lx_dbus.connection_read_write(S_bus, 20)) {
        for (LxMsg *m; (m = lx_dbus.connection_pop_message(S_bus)) != NULL; )
            if (lx_dbus.message_get_type(m) == 1) answer(m);
            else lx_dbus.message_unref(m);
        if (S_waits) signal_job(lx_dbus.message_get_path(S_waits), 0.25, false);
    }
    return NULL;
}

/* ---- the client of the tests ---- */

typedef struct Talk { PlatDiskSession *s; int id; JsonNode *last; char all[20000]; } Talk;   /* all: the events of the last request, one in each line */

static const char *text_of(const JsonNode *o, const char *key) { const char *s = json_get_str(o, key); return s ? s : ""; }
static bool talk_open(Talk *t) {
    uint32_t err;
    char b[4000];
    memset(t, 0, sizeof *t);
    t->s = plat_disks_session(NULL, &err);
    if (!t->s || plat_disks_receive(t->s, b, sizeof b, 5000) != 1) return false;
    JsonNode *j = json_parse(b, strlen(b));
    const JsonNode *ops = json_get(j, "ops");
    bool ok = !strcmp(text_of(j, "event"), "ready") && json_get_num(j, "v", 0) == 1 && !json_get(j, "id") && ops && ops->type == JSON_ARRAY && ops->count == 11;
    json_free(j);
    return ok;
}
static void talk_close(Talk *t) { plat_disks_close(t->s); json_free(t->last); t->last = NULL; t->s = NULL; }
static bool is_last(const char *ev) { return !strcmp(ev, "plan") || !strcmp(ev, "error") || !strcmp(ev, "done") || !strcmp(ev, "stopped") || !strcmp(ev, "status") || !strcmp(ev, "health"); }
/* Reads to the last event of the request. on_line can be NULL. */
static const char *talk_wait(Talk *t, void (*on_line)(Talk *, const JsonNode *), int seconds) {
    static char b[70000];
    t->all[0] = 0;
    for (uint64_t end = plat_ticks_ms() + (uint64_t)seconds * 1000; plat_ticks_ms() < end; ) {
        int r = plat_disks_receive(t->s, b, sizeof b, 500);
        if (r < 0) return "ended";
        if (!r) continue;
        if (strlen(t->all) + strlen(b) + 2 < sizeof t->all) { strcat(t->all, b); strcat(t->all, "\n"); }
        JsonNode *j = json_parse(b, strlen(b));
        const char *ev = json_get_str(j, "event");
        if (!ev) { printf("  not JSON: %s\n", b); json_free(j); return "broken"; }
        if (on_line) on_line(t, j);
        if (is_last(ev) && (int)json_get_num(j, "id", -1) == t->id) { json_free(t->last); t->last = j; return json_get_str(t->last, "event"); }
        json_free(j);
    }
    return "timeout";
}
static void disk_json(char *out, size_t cap, const DiskInfo *d) {
    static const char *const W[] = { "blank", "mbr", "gpt", "other" };
    snprintf(out, cap, "{\"path\":\"%s\",\"serial\":\"%s\",\"model\":\"%s\",\"size\":%llu,\"guid\":%s%s%s,\"style\":\"%s\"}", d->path, d->serial, d->model, (unsigned long long)d->size,
             d->guid[0] ? "\"" : "", d->guid[0] ? d->guid : "null", d->guid[0] ? "\"" : "", W[d->style]);
}
static void part_json(char *out, size_t cap, const DiskPartInfo *p) {
    snprintf(out, cap, "{\"number\":%d,\"start\":%llu,\"length\":%llu,\"guid\":%s%s%s}", p->number, (unsigned long long)p->start, (unsigned long long)p->length, p->guid[0] ? "\"" : "",
             p->guid[0] ? p->guid : "null", p->guid[0] ? "\"" : "");
}
static const DiskInfo *disk_named(const DiskList *l, const char *path) {
    for (int i = 0; l && i < l->count; i++) if (!strcmp(l->disks[i].path, path)) return &l->disks[i];
    return NULL;
}
static const DiskPartInfo *part_no(const DiskInfo *d, int n) {
    for (int i = 0; d && i < d->n_parts; i++) if (d->parts[i].number == n) return &d->parts[i];
    return NULL;
}
/* Sends a plan for a disk as the list shows it now. number 0: no partition. */
static const char *plan(Talk *t, const char *path, int number, const char *op, const char *args) {
    static char line[9000];
    char dj[600], pj[300] = "";
    uint32_t err;
    DiskList *l = plat_disks_read(&err);
    const DiskInfo *d = disk_named(l, path);
    const DiskPartInfo *p = part_no(d, number);
    if (!d || (number && !p)) { printf("  no disk %s %d\n", path, number); plat_disks_free(l); return "none"; }
    disk_json(dj, sizeof dj, d);
    if (p) { strcpy(pj, ",\"part\":"); part_json(pj + 8, sizeof pj - 8, p); }
    snprintf(line, sizeof line, "{\"v\":1,\"id\":%d,\"req\":\"plan\",\"op\":\"%s\",\"disk\":%s%s,\"args\":%s}", ++t->id, op, dj, pj, args);
    plat_disks_free(l);
    plat_disks_send(t->s, line);
    return talk_wait(t, NULL, 30);
}
static const char *check_of(const Talk *t, const char *id) {
    const JsonNode *c = json_get(t->last, "checks");
    const char *found = "";
    for (const JsonNode *n = c ? c->child : NULL; n; n = n->next)
        if (!strcmp(text_of(n, "id"), id)) { found = text_of(n, "status"); if (!strcmp(found, "fail")) break; }
    return found;
}
static bool yes(const Talk *t, const char *key) { const JsonNode *n = json_get(t->last, key); return n && n->type == JSON_TRUE; }
static bool can_apply(const Talk *t) { return yes(t, "can_apply"); }
static void send_apply(Talk *t, int number) {
    char b[100];
    snprintf(b, sizeof b, "{\"v\":1,\"id\":%d,\"req\":\"apply\",\"plan\":%d}", ++t->id, number);
    plat_disks_send(t->s, b);
}
static int plan_number(const Talk *t) { return (int)json_get_num(t->last, "plan", 0); }
static const char *apply(Talk *t) { send_apply(t, plan_number(t)); return talk_wait(t, NULL, 60); }
static const char *code(const Talk *t) { return text_of(t->last, "code"); }

#define CHECK_STR(a, b) do { const char *x_ = (a), *y_ = (b); test_checks++; if (strcmp(x_, y_)) { test_failures++; printf("  FAIL %s:%d: \"%s\" != \"%s\"\n", __FILE__, __LINE__, x_, y_); } } while (0)
static bool logged(const char *text) { return strstr(F_log, text) != NULL; }
static void clear_log(void) { pthread_mutex_lock(&F_lock); F_log[0] = 0; F_writes = 0; pthread_mutex_unlock(&F_lock); }
static FDisk *fake(const char *name) { for (int i = 0; i < nF; i++) if (!strcmp(F[i].name, name)) return &F[i]; return NULL; }
static FPart *fake_part(const char *name, int num) { FDisk *d = fake(name); for (int k = 0; d && k < d->n; k++) if (d->p[k].num == num) return &d->p[k]; return NULL; }
static void say_no(const char *method, const char *error) { snprintf(F_error_method, sizeof F_error_method, "%s", method); snprintf(F_error, sizeof F_error, "%s", error); }

/* ---- the list ---- */

TEST(list_all) {
    uint32_t err = 1;
    fresh();
    DiskList *l = plat_disks_read(&err);
    CHECK(l && !err && l->count == 8);           /* not: the snap, the DVD drive, the empty card reader */
    if (!l || l->count != 8) { for (int i = 0; l && i < l->count; i++) printf("  %s\n", l->disks[i].path); plat_disks_free(l); return; }
    const DiskInfo *d = disk_named(l, "/dev/sda");
    CHECK(d->system && d->style == DISK_GPT && d->bus == DISK_BUS_SATA && d->n_parts == 3 && d->sector == 512 && d->physical_sector == 4096);
    CHECK_STR(d->guid, "aaaaaaaa-0000-0000-0000-000000080000");
    CHECK_STR(d->serial, "SYS0001");
    CHECK(d->parts[0].kind == DISK_PART_EFI && d->parts[0].system);
    CHECK_STR(d->parts[0].fs, "FAT32");
    CHECK(d->parts[1].encrypted && !d->parts[1].locked && d->parts[1].system);
    CHECK_STR(d->parts[1].fs, "ext4");
    CHECK_STR(d->parts[1].mount, "/");
    CHECK(!d->parts[2].system);
    CHECK_STR(d->parts[2].label, "spare");
    CHECK(d->usable_start == MIB && d->usable_end == 100 * G - MIB);
    d = disk_named(l, "/dev/sdb");
    CHECK(!d->system && d->bus == DISK_BUS_USB && d->removable && d->parts[2].locked && d->parts[2].encrypted);
    CHECK_STR(d->parts[1].fs, "NTFS");
    CHECK_STR(d->parts[0].mount, "/run/media/me/photos");
    d = disk_named(l, "/dev/sdc");
    CHECK(d->style == DISK_MBR && d->n_parts == 3 && d->parts[1].logical && d->parts[1].number == 5 && !d->parts[0].logical && !d->guid[0]);
    CHECK_STR(d->parts[0].type, "0x0c");
    d = disk_named(l, "/dev/sdd");
    CHECK(d->style == DISK_MBR && d->n_parts == 1 && d->parts[0].start == 0 && d->parts[0].length == 8 * G);
    d = disk_named(l, "/dev/sde");
    CHECK(d->style == DISK_BLANK && !d->n_parts && !d->serial[0]);
    d = disk_named(l, "/dev/sdg");
    CHECK(d->parts[2].kind == DISK_PART_MOVING);
    plat_disks_free(l);
}

TEST(health) {
    uint32_t err;
    fresh();
    DiskList *l = plat_disks_read(&err);
    const DiskHealth *h = &disk_named(l, "/dev/sda")->health;
    CHECK(h->level == DISK_HEALTH_GOOD && h->detailed && h->celsius == 40 && h->hours == 7200 && h->bad_sectors == 0 && h->wear_percent == -1);
    h = &disk_named(l, "/dev/nvme0n1")->health;
    CHECK(h->level == DISK_HEALTH_WATCH && h->celsius == 45 && h->hours == 1234 && h->wear_percent == 95 && h->media_errors == 3 && h->unsafe_stops == 9 && h->bytes_written == 5000000000000);
    h = &disk_named(l, "/dev/sdb")->health;
    CHECK(h->level == DISK_HEALTH_NONE && !h->detailed && h->celsius == -1);
    plat_disks_free(l);
    pthread_mutex_lock(&F_lock);
    F[0].failing = true;
    pthread_mutex_unlock(&F_lock);
    Talk t;
    CHECK(talk_open(&t));
    CHECK_STR(plan(&t, "/dev/sdb", 2, "format", "{\"fs\":\"ext4\"}"), "plan");
    int number = plan_number(&t);
    l = plat_disks_read(&err);
    CHECK(disk_named(l, "/dev/sda")->health.level == DISK_HEALTH_FAILING);
    char *line = disk_health_json(disk_named(l, "/dev/sda"), ++t.id);      /* the line of the app */
    plat_disks_free(l);
    CHECK(line && plat_disks_send(t.s, line));
    free(line);
    CHECK_STR(talk_wait(&t, NULL, 10), "health");
    CHECK_STR(text_of(t.last, "level"), "failing");
    CHECK(json_get_num(t.last, "bad_sectors", -1) == 1);       /* SmartUpdate of the fake adds one */
    CHECK(!strstr(t.all, "progress"));
    send_apply(&t, number);                        /* the plan before it is still valid, with its steps */
    CHECK_STR(talk_wait(&t, NULL, 30), "done");
    CHECK(strstr(t.all, "\"steps\":1") != NULL);
    talk_close(&t);
}

static bool system_has(int ma, int mi) { LxDevs s; lx_system_devs(&s); return lx_devs_has(&s, makedev((unsigned)ma, (unsigned)mi)); }
TEST(system_disks) {
    LxDevs s;
    fresh();
    CHECK(system_has(8, 0) && system_has(8, 1) && system_has(8, 2) && !system_has(8, 3) && !system_has(8, 16));
    /* swap on a partition, and in a file on another disk that is mounted at a place of the user */
    F_swaps = "/dev/sdb2                               partition\t100\t0\t-2\n";
    write_sys();
    CHECK(system_has(8, 16) && system_has(8, 18) && !system_has(8, 17));
    F_swaps = "/run/media/me/photos/swapfile           file\t100\t0\t-2\n";
    write_sys();
    CHECK(system_has(8, 16) && system_has(8, 17));
    F_swaps = "/dev/zram0                              partition\t100\t0\t100\n";
    write_sys();
    lx_system_devs(&s);
    CHECK(!s.unknown && !system_has(8, 16));
    /* /home on btrfs with two disks: the mount has no device number */
    F_swaps = NULL;
    F_mounts = "60 1 0:44 /@home /home rw - btrfs /dev/sdf3 rw\n";
    write_sys();
    char b[600];
    put_file("sys/fs/btrfs/pool-uuid/label", "pool\n");
    snprintf(b, sizeof b, "%s/sys/devices/sdf/sdf3", root);
    put_link("sys/fs/btrfs/pool-uuid/devices/sdf3", b);
    snprintf(b, sizeof b, "%s/sys/devices/sdg/sdg1", root);
    put_link("sys/fs/btrfs/pool-uuid/devices/sdg1", b);
    lx_system_devs(&s);
    CHECK(!s.unknown && lx_devs_has(&s, makedev(8, 80)) && lx_devs_has(&s, makedev(8, 96)) && lx_devs_has(&s, makedev(8, 97)) && !lx_devs_has(&s, makedev(8, 98)));
    /* a system in memory: each disk that is mounted outside the places of the user counts */
    pthread_mutex_lock(&F_lock);
    fake_part("sda", 2)->mount[0] = 0;
    fake_part("sda", 1)->mount[0] = 0;
    snprintf(fake_part("sdb", 2)->mount, 80, "/strange");
    F_mounts = "1 0 0:20 / / rw - overlay overlay rw\n";
    write_sys();
    pthread_mutex_unlock(&F_lock);
    lx_system_devs(&s);
    CHECK(s.unknown && lx_devs_has(&s, makedev(8, 16)) && !lx_devs_has(&s, makedev(8, 17)) && lx_devs_has(&s, makedev(8, 18)) && !lx_devs_has(&s, makedev(8, 0)));
    /* no mount table: nothing is free */
    put_file("proc/self/mountinfo", "");
    uint32_t err;
    DiskList *l = plat_disks_read(&err);
    for (int i = 0; l && i < l->count; i++) CHECK(l->disks[i].system);
    plat_disks_free(l);
}

TEST(only_read) {
    uint32_t err;
    LxDisks d;
    fresh();
    LxBus *c = lx_dbus_system();
    CHECK(c && lx_disks_read(c, &d, false, &err));
    lx_dbus_close(c);
    for (int i = 0; i < d.list->count; i++) {
        const char *p = d.list->disks[i].path;
        if (!strcmp(p, "/dev/sdf")) CHECK(d.x[i].parts[0].why[0] && d.x[i].parts[1].why[0] && d.x[i].parts[2].why[0]);
        if (!strcmp(p, "/dev/sdg")) CHECK(d.x[i].parts[0].why[0] && !d.x[i].parts[1].why[0]);
        if (!strcmp(p, "/dev/sdc")) CHECK(d.x[i].ext_start == 8 * G && d.x[i].ext_end == 16 * G);
    }
    lx_disks_free(&d);
    Talk t;
    CHECK(talk_open(&t));
    for (int k = 1; k <= 3; k++) {
        CHECK_STR(plan(&t, "/dev/sdf", k, "format", "{\"fs\":\"ext4\"}"), "plan");
        CHECK(!can_apply(&t));
        CHECK_STR(check_of(&t, "raid"), "fail");
        CHECK_STR(plan(&t, "/dev/sdf", k, "delete", "{}"), "plan");
        CHECK(!can_apply(&t));
    }
    CHECK_STR(plan(&t, "/dev/sdf", 0, "setup", "{\"style\":\"gpt\",\"fs\":\"ext4\"}"), "plan");
    CHECK(!can_apply(&t));
    CHECK_STR(plan(&t, "/dev/sdb", 3, "format", "{\"fs\":\"ext4\"}"), "plan");        /* locked LUKS */
    CHECK(!can_apply(&t));
    CHECK_STR(check_of(&t, "bitlocker"), "fail");
    CHECK_STR(plan(&t, "/dev/sdg", 3, "delete", "{}"), "plan");
    CHECK_STR(check_of(&t, "moving"), "fail");
    CHECK(!can_apply(&t));
    /* an apply of a plan with a failed check writes nothing */
    CHECK_STR(apply(&t), "error");
    CHECK_STR(code(&t), "check");
    CHECK(!F_writes);
    talk_close(&t);
}

TEST(from_sys_block) {
    uint32_t err;
    LxDisks d;
    fresh();
    CHECK(lx_disks_sys(&d, &err));
    const DiskInfo *a = disk_named(d.list, "/dev/sda"), *b = disk_named(d.list, "/dev/sdc"), *w = disk_named(d.list, "/dev/sdd");
    CHECK(a && a->system && a->n_parts == 3 && a->style == DISK_GPT && a->parts[1].encrypted && !a->parts[1].locked && a->parts[0].kind == DISK_PART_EFI);
    if (a && a->n_parts == 3) {
        CHECK_STR(a->parts[2].name, "a b");
        CHECK_STR(a->parts[2].label, "spare");
    }
    CHECK(b && b->n_parts == 3 && b->style == DISK_MBR && b->parts[2].logical);
    CHECK(w && w->n_parts == 1 && w->parts[0].length == 8 * G);
    CHECK(disk_named(d.list, "/dev/sde") && disk_named(d.list, "/dev/sde")->style == DISK_BLANK && !disk_named(d.list, "/dev/loop0") && !disk_named(d.list, "/dev/sr0"));
    lx_disks_free(&d);
}

/* ---- the changes ---- */

TEST(protocol_errors) {
#define PLAN_OF "{\"v\":1,\"id\":%d,\"req\":\"plan\",\"op\":"
    static const char *const BAD[] = {
        "{", "[]", "{\"v\":1,\"id\":%d}", "{\"v\":2,\"id\":%d,\"req\":\"plan\"}", "{\"v\":1,\"id\":%d,\"req\":\"dance\"}", PLAN_OF "\"wipe\"}",
        PLAN_OF "\"format\",\"part\":{},\"args\":{\"fs\":\"ext4\",\"force\":true}}", PLAN_OF "\"format\",\"part\":{},\"args\":{\"fs\":4}}",
        PLAN_OF "\"format\",\"part\":{},\"args\":{\"fs\":\"zfs\"}}", PLAN_OF "\"format\",\"args\":{\"fs\":\"ext4\"}}",
        PLAN_OF "\"create\",\"args\":{\"offset\":-1,\"size\":5}}", PLAN_OF "\"create\",\"args\":{\"offset\":1.5,\"size\":5}}",
        PLAN_OF "\"letter\",\"part\":{},\"args\":{\"letter\":\"E\"}}", PLAN_OF "\"backup\",\"part\":{},\"args\":{\"file\":\"a.img\"}}",
        PLAN_OF "\"setup\",\"args\":{\"style\":\"apm\"}}", "{\"v\":1,\"id\":%d,\"req\":\"stop\"}", "{\"v\":1,\"id\":%d,\"req\":\"apply\",\"plan\":1}" };
    Talk t;
    fresh();
    CHECK(talk_open(&t));
    for (size_t i = 0; i < sizeof BAD / sizeof *BAD; i++) {
        char b[400];
        const char *at = strstr(BAD[i], "%d");
        t.id = at ? (int)i : 0;
        if (at) snprintf(b, sizeof b, "%.*s%d%s", (int)(at - BAD[i]), BAD[i], t.id, at + 2);
        else snprintf(b, sizeof b, "%s", BAD[i]);
        plat_disks_send(t.s, b);
        CHECK_STR(talk_wait(&t, NULL, 10), "error");
        CHECK_STR(code(&t), "protocol");
    }
    CHECK(!plat_disks_send(t.s, "two\nlines"));
    static const char *const NO[] = { "{\"v\":1,\"id\":90,\"req\":\"plan\",\"op\":\"allocate\"}", "{\"v\":1,\"id\":90,\"req\":\"plan\",\"op\":\"resume\"}", "{\"v\":1,\"id\":90,\"req\":\"resume\",\"plan\":1}",
#define NEW_OP(op) "{\"v\":1,\"id\":90,\"req\":\"plan\",\"op\":\"" op "\"}"
        NEW_OP("move"), NEW_OP("split"), NEW_OP("merge"), NEW_OP("cluster"), NEW_OP("convert"), NEW_OP("convert_fs"),
        "{\"v\":1,\"id\":90,\"req\":\"plan\",\"op\":\"format\",\"args\":{\"fs\":\"ext4\",\"label\":\"\",\"full\":false,\"cluster\":4096}}" };
    for (size_t i = 0; i < sizeof NO / sizeof *NO; i++) {
        plat_disks_send(t.s, NO[i]);
        t.id = 90;
        CHECK_STR(talk_wait(&t, NULL, 10), "error");
        CHECK_STR(code(&t), "unsupported");
    }
    plat_disks_send(t.s, "{\"v\":1,\"id\":91,\"req\":\"status\"}");
    t.id = 91;
    CHECK_STR(talk_wait(&t, NULL, 10), "status");
    CHECK(!F_writes);
    plat_disks_send(t.s, "{\"v\":1,\"id\":92,\"req\":\"close\"}");
    char b[100];
    int r;
    while ((r = plat_disks_receive(t.s, b, sizeof b, 2000)) > 0) { }
    CHECK(r == -1);
    talk_close(&t);
}

/* The lines that the app makes (src/disks.c): the session reads each of them. */
TEST(requests_of_the_app) {
    uint32_t err;
    Talk t;
    fresh();
    CHECK(talk_open(&t));
    DiskList *l = plat_disks_read(&err);
    const DiskInfo *b = disk_named(l, "/dev/sdb"), *n = disk_named(l, "/dev/nvme0n1"), *c = disk_named(l, "/dev/sdc");
    const DiskPartInfo *one = part_no(b, 1), *two = part_no(b, 2);
    DiskRequest R[] = {
        { .op = DISK_OP_FORMAT, .disk = b, .part = two, .fs = "NTFS", .label = "x \"1\"", .full = true }, { .op = DISK_OP_FORMAT, .disk = b, .part = two, .fs = "exFAT" },
        { .op = DISK_OP_FORMAT, .disk = b, .part = two, .fs = "FAT32" }, { .op = DISK_OP_FORMAT, .disk = b, .part = two, .fs = "btrfs" }, { .op = DISK_OP_FORMAT, .disk = b, .part = two, .fs = "xfs" },
        { .op = DISK_OP_LABEL, .disk = b, .part = one, .label = "new" }, { .op = DISK_OP_LETTER, .disk = b, .part = two, .mount = true }, { .op = DISK_OP_LETTER, .disk = b, .part = one },
        { .op = DISK_OP_CREATE, .disk = b, .offset = 50 * G, .size = 2 * G, .fs = "ext4", .label = "n", .letter = "auto" }, { .op = DISK_OP_DELETE, .disk = b, .part = two },
        { .op = DISK_OP_RESIZE, .disk = b, .part = one, .size = 5 * G }, { .op = DISK_OP_RESIZE, .disk = b, .part = one },
        { .op = DISK_OP_SETUP, .disk = n, .style = "gpt", .fs = "ext4", .label = "n" }, { .op = DISK_OP_CLONE, .disk = c, .target = n, .grow = true },
        { .op = DISK_OP_BACKUP, .disk = b, .part = one, .file = "/tmp/no-such-folder/a.img" }, { .op = DISK_OP_RESTORE, .disk = b, .part = two, .file = "/tmp/no-such.img" } };
    for (size_t i = 0; i < sizeof R / sizeof *R; i++) {
        char *line = disk_request_json(&R[i], ++t.id);
        CHECK(line != NULL);
        if (!line) { printf("  request %d has no line\n", (int)i); continue; }
        CHECK(plat_disks_send(t.s, line));
        CHECK_STR(talk_wait(&t, NULL, 30), "plan");
        if (strcmp(text_of(t.last, "event"), "plan")) printf("  %s\n  %s", line, t.all);
        CHECK_STR(text_of(t.last, "op"), disk_op_word(R[i].op));
        if (R[i].op != DISK_OP_CLONE && R[i].op != DISK_OP_BACKUP && R[i].op != DISK_OP_RESTORE && !(R[i].op == DISK_OP_RESIZE && !R[i].size) && !can_apply(&t))
            { CHECK(!"the plan can start"); printf("  %s", t.all); }
        free(line);
    }
    CHECK(!F_writes);
    /* the job of the app with this session, to its end */
    DisksJob *j = disks_job_new(NULL);
    DiskJobView v = { 0 };
    CHECK(disks_job_plan(j, &R[0], NULL));
    for (int i = 0; i < 500 && (disks_job_view(j, &v), v.state != DISK_JOB_PLANNED && v.state != DISK_JOB_FAILED); i++) { disk_view_free(&v); plat_sleep(20); }
    CHECK(v.state == DISK_JOB_PLANNED && v.can_apply && v.loses_data);
    disk_view_free(&v);
    CHECK(disks_job_apply(j));
    for (int i = 0; i < 500 && (disks_job_view(j, &v), v.state != DISK_JOB_DONE && v.state != DISK_JOB_FAILED); i++) { disk_view_free(&v); plat_sleep(20); }
    CHECK(v.state == DISK_JOB_DONE);
    if (v.state != DISK_JOB_DONE) printf("  %s %s\n", v.code, v.message ? v.message : "");
    disk_view_free(&v);
    disks_job_free(j, 5000);
    CHECK(fake_part("sdb", 2) && !strcmp(fake_part("sdb", 2)->label, "x \"1\""));
    plat_disks_free(l);
    talk_close(&t);
}

TEST(format) {
    Talk t;
    fresh();
    CHECK(talk_open(&t));
    CHECK_STR(plan(&t, "/dev/sdb", 1, "format", "{\"fs\":\"NTFS\",\"label\":\"new\",\"full\":false}"), "plan");
    CHECK(can_apply(&t) && yes(&t, "loses_data") && json_get(t.last, "steps")->count == 3);
    CHECK(!F_writes);                              /* a plan writes nothing */
    int old = plan_number(&t);
    CHECK_STR(plan(&t, "/dev/sdb", 1, "format", "{\"fs\":\"exFAT\",\"label\":\"new\",\"full\":false}"), "plan");
    int now = plan_number(&t);
    send_apply(&t, old);                           /* only the newest plan works */
    CHECK_STR(talk_wait(&t, NULL, 10), "error");
    CHECK(!F_writes);
    send_apply(&t, now);
    CHECK_STR(talk_wait(&t, NULL, 30), "done");
    CHECK_STR(F_log, "Filesystem.Unmount sdb1  0\nBlock.Format sdb1 exfat 0\nFilesystem.Mount sdb1  0\n");
    CHECK(fake_part("sdb", 1) && !strcmp(fake_part("sdb", 1)->id, "exfat"));
    CHECK(fake_part("sdb", 1) && !strcmp(fake_part("sdb", 1)->label, "new"));
    clear_log();
    send_apply(&t, now);                           /* one time only */
    CHECK_STR(talk_wait(&t, NULL, 10), "error");
    CHECK_STR(code(&t), "protocol");
    CHECK(!F_writes);
    /* a file system on the full disk */
    CHECK_STR(plan(&t, "/dev/sdd", 1, "format", "{\"fs\":\"ext4\",\"label\":\"\"}"), "plan");
    CHECK(can_apply(&t));
    CHECK_STR(apply(&t), "done");
    CHECK_STR(F_log, "Block.Format sdd ext4 0\n");
    /* rules */
    CHECK_STR(plan(&t, "/dev/sdb", 2, "format", "{\"fs\":\"FAT32\",\"label\":\"much too long a label\"}"), "plan");
    CHECK_STR(check_of(&t, "label"), "fail");
    CHECK_STR(plan(&t, "/dev/sdb", 2, "format", "{\"fs\":\"f2fs\"}"), "plan");
    CHECK_STR(check_of(&t, "tool"), "fail");
    CHECK(strstr(t.all, "mkfs.f2fs") != NULL);
    talk_close(&t);
}

TEST(swap_and_f2fs) {
    Talk t;
    fresh();
    CHECK(talk_open(&t));
    /* the mounted partition becomes a swap partition: no mount after it */
    CHECK_STR(plan(&t, "/dev/sdb", 1, "format", "{\"fs\":\"swap\",\"label\":\"s1\"}"), "plan");
    CHECK(can_apply(&t) && json_get(t.last, "steps")->count == 2);
    CHECK_STR(apply(&t), "done");
    CHECK_STR(F_log, "Filesystem.Unmount sdb1  0\nBlock.Format sdb1 swap 0\n");
    clear_log();
    CHECK_STR(plan(&t, "/dev/sdb", 1, "format", "{\"fs\":\"ext4\",\"label\":\"\"}"), "plan");      /* and back */
    CHECK_STR(apply(&t), "done");
    CHECK_STR(F_log, "Block.Format sdb1 ext4 0\n");
    CHECK_STR(plan(&t, "/dev/sdb", 1, "format", "{\"fs\":\"swap\",\"label\":\"1234567890123456\"}"), "plan");
    CHECK_STR(check_of(&t, "label"), "fail");
    CHECK_STR(plan(&t, "/dev/sdb", 0, "setup", "{\"style\":\"gpt\",\"fs\":\"swap\"}"), "error");
    CHECK_STR(code(&t), "protocol");
    talk_close(&t);
}

TEST(repair) {
    Talk t;
    fresh();
    CHECK(talk_open(&t));
    CHECK_STR(plan(&t, "/dev/sdb", 1, "repair", "{}"), "plan");
    CHECK(can_apply(&t) && !yes(&t, "loses_data") && json_get(t.last, "steps")->count == 3 && !F_writes);
    CHECK_STR(apply(&t), "done");
    CHECK_STR(F_log, "Filesystem.Unmount sdb1  0\nFilesystem.Repair sdb1  0\nFilesystem.Mount sdb1  0\n");
    /* errors stay, or the program fails: the partition is mounted again */
    clear_log();
    F_repair_says_no = true;
    CHECK_STR(plan(&t, "/dev/sdb", 1, "repair", "{}"), "plan");
    CHECK_STR(apply(&t), "error");
    CHECK_STR(code(&t), "engine");
    CHECK(logged("Filesystem.Mount sdb1"));
    F_repair_says_no = false;
    clear_log();
    say_no("Repair", UD_NAME ".Error.NotAuthorized");
    CHECK_STR(plan(&t, "/dev/sdb", 1, "repair", "{}"), "plan");
    CHECK_STR(apply(&t), "error");
    CHECK_STR(code(&t), "denied");
    CHECK(logged("Filesystem.Mount sdb1"));
    say_no("", "");
    /* NTFS, the running system, no partition, a new value */
    clear_log();
    CHECK_STR(plan(&t, "/dev/sdb", 2, "repair", "{}"), "plan");
    CHECK_STR(check_of(&t, "fs"), "fail");
    CHECK_STR(plan(&t, "/dev/sda", 3, "repair", "{}"), "plan");
    CHECK_STR(check_of(&t, "windows"), "fail");
    CHECK_STR(apply(&t), "error");
    CHECK_STR(plan(&t, "/dev/sdb", 0, "repair", "{}"), "error");
    CHECK_STR(plan(&t, "/dev/sdb", 1, "repair", "{\"full\":true}"), "error");
    CHECK(!F_writes);
    talk_close(&t);
}

TEST(system_is_locked) {
    static const struct { int part; const char *op, *args, *check; } R[] = {
        { 1, "format", "{\"fs\":\"FAT32\"}", "boot_esp" }, { 1, "delete", "{}", "boot_esp" }, { 2, "format", "{\"fs\":\"ext4\"}", "windows" }, { 2, "delete", "{}", "windows" },
        { 2, "resize", "{\"size\":1073741824}", "windows" }, { 3, "format", "{\"fs\":\"ext4\"}", "windows" }, { 3, "delete", "{}", "windows" }, { 3, "resize", "{\"size\":1073741824}", "windows" },
        { 3, "letter", "{\"mount\":true}", "windows" }, { 0, "setup", "{\"style\":\"gpt\",\"fs\":\"ext4\"}", "windows" }, { 0, "create", "{\"offset\":85899345920,\"size\":1073741824,\"fs\":\"ext4\"}", "windows" } };
    Talk t;
    fresh();
    CHECK(talk_open(&t));
    for (size_t i = 0; i < sizeof R / sizeof *R; i++) {
        CHECK_STR(plan(&t, "/dev/sda", R[i].part, R[i].op, R[i].args), "plan");
        CHECK(!can_apply(&t));
        CHECK_STR(check_of(&t, R[i].check), "fail");
        CHECK_STR(apply(&t), "error");
    }
    CHECK(!F_writes);
    CHECK_STR(plan(&t, "/dev/sda", 3, "label", "{\"label\":\"ok\"}"), "plan");       /* a label is permitted */
    CHECK(can_apply(&t));
    CHECK_STR(apply(&t), "done");
    CHECK_STR(F_log, "Filesystem.SetLabel sda3 ok 0\n");
    talk_close(&t);
}

/* Each part of the identity: a change after the plan ends the job before a write. */
static int change_no;
static void change_disk(void) {
    FDisk *d = fake("sdb");
    pthread_mutex_lock(&F_lock);
    switch (change_no) {
    case 0: snprintf(d->serial, sizeof d->serial, "OTHER001"); break;
    case 1: d->size += 512; break;
    case 2: d->guid[0] = 'f'; break;
    case 3: d->p[1].len -= MIB; break;
    case 4: d->p[1].uuid[0] = 'e'; break;
    case 5: d->p[1].start += MIB; break;
    case 6: add_part(d, 4, 50 * G, G, LINUX_TYPE, "", "", ""); break;
    case 7: d->n--; break;
    case 8: d->seq++; break;                       /* the same disk was removed and connected again, or a copy of it */
    case 9: snprintf(d->model, sizeof d->model, "Another"); break;
    case 10: snprintf(d->style, sizeof d->style, "dos"); break;
    case 11: d->minor += 128; break;
    case 12: snprintf(d->p[1].fsid, sizeof d->p[1].fsid, "another-fs"); break;
    case 13: snprintf(d->p[1].id, sizeof d->p[1].id, "ext4"); break;
    case 14: snprintf(d->name, sizeof d->name, "sdz"); break;
    default: break;
    }
    write_sys();
    pthread_mutex_unlock(&F_lock);
}
enum { CHANGES = 15 };
TEST(identity) {
    static const struct { int part; const char *op, *args; } R[] = { { 2, "format", "{\"fs\":\"ext4\"}" }, { 2, "delete", "{}" }, { 2, "label", "{\"label\":\"x\"}" }, { 2, "resize", "{\"size\":5368709120}" },
        { 0, "create", "{\"offset\":53687091200,\"size\":1073741824,\"fs\":\"ext4\"}" }, { 2, "letter", "{\"mount\":true}" }, { 0, "setup", "{\"style\":\"gpt\",\"fs\":\"ext4\"}" } };
    Talk t;
    for (size_t k = 0; k < sizeof R / sizeof *R; k++)
        for (change_no = 0; change_no < CHANGES; change_no++) {
            if (R[k].part == 0 && (change_no == 12 || change_no == 13)) continue;     /* no partition in the plan */
            fresh();
            if (k == 6) {                          /* setup refuses a locked LUKS */
                pthread_mutex_lock(&F_lock);
                FPart *p = fake_part("sdb", 3);
                p->luks = false;
                snprintf(p->id, sizeof p->id, "ext4");
                snprintf(p->usage, sizeof p->usage, "filesystem");
                fake_part("sdb", 1)->mount[0] = 0;
                write_sys();
                pthread_mutex_unlock(&F_lock);
            }
            CHECK(talk_open(&t));
            CHECK_STR(plan(&t, "/dev/sdb", R[k].part, R[k].op, R[k].args), "plan");
            CHECK(can_apply(&t));
            change_disk();
            const char *end = apply(&t);
            if (strcmp(end, "error") || strcmp(code(&t), "identity") || F_writes) printf("  op %s, change %d: %s %s, %d writes\n", R[k].op, change_no, end, code(&t), F_writes);
            CHECK_STR(end, "error");
            CHECK_STR(code(&t), "identity");
            CHECK(!F_writes);
            talk_close(&t);
        }
    /* the request itself has another disk or another partition */
    static const char *const WRONG[] = {
        "\"disk\":{\"path\":\"/dev/sdb\",\"serial\":\"WRONG\",\"size\":68719476736,\"guid\":\"aaaaaaaa-0000-0000-0000-000000080010\",\"style\":\"gpt\"}",
        "\"disk\":{\"path\":\"/dev/sdb\",\"serial\":\"DATA0001\",\"size\":1,\"guid\":\"aaaaaaaa-0000-0000-0000-000000080010\",\"style\":\"gpt\"}",
        "\"disk\":{\"path\":\"/dev/sdb\",\"serial\":\"DATA0001\",\"size\":68719476736,\"guid\":null,\"style\":\"gpt\"}",
        "\"disk\":{\"path\":\"/dev/sdb\",\"serial\":\"DATA0001\",\"size\":68719476736,\"guid\":\"aaaaaaaa-0000-0000-0000-000000080010\",\"style\":\"mbr\"}",
        "\"disk\":{\"path\":\"/dev/sdb\",\"serial\":\"DATA0001\",\"model\":\"X\",\"size\":68719476736,\"guid\":\"aaaaaaaa-0000-0000-0000-000000080010\",\"style\":\"gpt\"}",
        "\"disk\":{\"path\":\"/dev/sdc\",\"serial\":\"DATA0001\",\"size\":68719476736,\"guid\":\"aaaaaaaa-0000-0000-0000-000000080010\",\"style\":\"gpt\"}",
        "\"disk\":{\"path\":\"/dev/sdy\",\"serial\":\"\",\"size\":5,\"guid\":null,\"style\":\"blank\"}" };
    fresh();
    CHECK(talk_open(&t));
    for (size_t i = 0; i < sizeof WRONG / sizeof *WRONG; i++) {
        char b[700];
        snprintf(b, sizeof b, "{\"v\":1,\"id\":5,\"req\":\"plan\",\"op\":\"setup\",%s,\"args\":{\"style\":\"gpt\"}}", WRONG[i]);
        plat_disks_send(t.s, b);
        t.id = 5;
        CHECK_STR(talk_wait(&t, NULL, 10), "error");
        CHECK_STR(code(&t), "identity");
    }
    talk_close(&t);
}

/* The disk changes between two calls of one job. */
static void swap_after_unmount(const char *method) { if (!strcmp(method, "Unmount")) snprintf(fake("sdb")->serial, 40, "SWAPPED1"); }
static void other_part_after(const char *method) { if (!strcmp(method, "Delete")) fake_part("sdb", 1)->len -= MIB; }
static void system_after_unmount(const char *method) { if (!strcmp(method, "Unmount")) snprintf(fake_part("sdb", 2)->mount, 80, "/home"); }
TEST(identity_in_a_job) {
    Talk t;
    fresh();
    F_after = swap_after_unmount;
    CHECK(talk_open(&t));
    CHECK_STR(plan(&t, "/dev/sdb", 1, "format", "{\"fs\":\"ext4\"}"), "plan");
    CHECK_STR(apply(&t), "error");
    CHECK_STR(code(&t), "identity");
    CHECK(!logged("Format"));
    fresh();
    F_after = system_after_unmount;
    CHECK_STR(plan(&t, "/dev/sdb", 1, "format", "{\"fs\":\"ext4\"}"), "plan");
    CHECK_STR(apply(&t), "error");
    CHECK_STR(code(&t), "locked");
    CHECK(!logged("Format"));
    fresh();
    F_after = other_part_after;
    CHECK_STR(plan(&t, "/dev/sdb", 2, "delete", "{}"), "plan");
    CHECK_STR(apply(&t), "error");                 /* the damage is told, not hidden */
    CHECK_STR(code(&t), "engine");
    talk_close(&t);
}

TEST(no_identity) {
    Talk t;
    fresh();
    CHECK(talk_open(&t));
    /* a blank disk without a serial number: only setup */
    CHECK_STR(plan(&t, "/dev/sde", 0, "setup", "{\"style\":\"mbr\",\"fs\":\"FAT32\",\"label\":\"USB\"}"), "plan");
    CHECK(can_apply(&t));
    CHECK_STR(apply(&t), "done");
    CHECK_STR(F_log, "Block.Format sde dos 0\nPartitionTable.CreatePartitionAndFormat sde  1048576\nFilesystem.Mount sde1  0\n");
    clear_log();
    /* now it is MBR, still without a serial number and a GUID */
    CHECK_STR(plan(&t, "/dev/sde", 1, "format", "{\"fs\":\"ext4\"}"), "plan");
    CHECK(!can_apply(&t));
    CHECK_STR(check_of(&t, "identity"), "fail");
    CHECK_STR(plan(&t, "/dev/sde", 1, "delete", "{}"), "plan");
    CHECK(!can_apply(&t) && !F_writes);
    talk_close(&t);
}

TEST(label_and_mount) {
    Talk t;
    fresh();
    CHECK(talk_open(&t));
    CHECK_STR(plan(&t, "/dev/sdb", 1, "label", "{\"label\":\"family\"}"), "plan");
    CHECK_STR(apply(&t), "done");
    CHECK_STR(F_log, "Filesystem.SetLabel sdb1 family 0\n");         /* ext4 can stay mounted */
    clear_log();
    CHECK_STR(plan(&t, "/dev/sdb", 2, "letter", "{\"mount\":true}"), "plan");
    CHECK_STR(apply(&t), "done");
    CHECK_STR(F_log, "Filesystem.Mount sdb2  0\n");
    clear_log();
    CHECK_STR(plan(&t, "/dev/sdb", 2, "label", "{\"label\":\"g\"}"), "plan");      /* NTFS cannot */
    CHECK_STR(apply(&t), "done");
    CHECK_STR(F_log, "Filesystem.Unmount sdb2  0\nFilesystem.SetLabel sdb2 g 0\nFilesystem.Mount sdb2  0\n");
    clear_log();
    CHECK_STR(plan(&t, "/dev/sdb", 2, "letter", "{\"mount\":false}"), "plan");
    CHECK_STR(apply(&t), "done");
    CHECK_STR(F_log, "Filesystem.Unmount sdb2  0\n");
    CHECK_STR(plan(&t, "/dev/sdb", 1, "label", "{\"label\":\"longer than 16 bytes\"}"), "plan");
    CHECK(!can_apply(&t));
    /* a label that fails: the partition is mounted again */
    clear_log();
    pthread_mutex_lock(&F_lock);
    snprintf(fake_part("sdb", 2)->mount, 80, "/run/media/me/g");
    write_sys();
    pthread_mutex_unlock(&F_lock);
    say_no("SetLabel", UD_NAME ".Error.Failed");
    CHECK_STR(plan(&t, "/dev/sdb", 2, "label", "{\"label\":\"h\"}"), "plan");
    CHECK_STR(apply(&t), "error");
    CHECK_STR(code(&t), "engine");
    CHECK(logged("Filesystem.Mount sdb2"));
    talk_close(&t);
}

TEST(create_and_delete) {
    Talk t;
    fresh();
    CHECK(talk_open(&t));
    CHECK_STR(plan(&t, "/dev/sdb", 0, "create", "{\"offset\":53687091200,\"size\":2147483648,\"fs\":\"ext4\",\"label\":\"n\",\"letter\":\"auto\"}"), "plan");
    CHECK(can_apply(&t));
    CHECK_STR(apply(&t), "done");
    CHECK_STR(F_log, "PartitionTable.CreatePartitionAndFormat sdb  53687091200\nFilesystem.Mount sdb4  0\n");
    CHECK(fake_part("sdb", 4) && !strcmp(fake_part("sdb", 4)->type, LINUX_TYPE));
    CHECK_STR(plan(&t, "/dev/sdb", 0, "create", "{\"offset\":10737418240,\"size\":21474836480,\"fs\":\"ext4\"}"), "plan");
    CHECK_STR(check_of(&t, "fit"), "fail");        /* over the next partition */
    CHECK_STR(plan(&t, "/dev/sdb", 0, "create", "{\"offset\":68182605824,\"size\":1073741824,\"fs\":\"ext4\"}"), "plan");
    CHECK_STR(check_of(&t, "fit"), "fail");        /* over the end */
    clear_log();
    CHECK_STR(plan(&t, "/dev/sdb", 1, "delete", "{}"), "plan");
    CHECK_STR(apply(&t), "done");
    CHECK_STR(F_log, "Filesystem.Unmount sdb1  0\nPartition.Delete sdb1  0\n");
    CHECK(!fake_part("sdb", 1) && fake_part("sdb", 2) && fake_part("sdb", 3));
    /* MBR: a logical partition in the extended one, and the numbers that change after a delete */
    clear_log();
    CHECK_STR(plan(&t, "/dev/sdc", 5, "delete", "{}"), "plan");
    CHECK_STR(apply(&t), "done");
    CHECK(fake_part("sdc", 5) && fake_part("sdc", 5)->start == 11 * G && !fake_part("sdc", 6));
    CHECK_STR(plan(&t, "/dev/sdc", 0, "create", "{\"offset\":13958643712,\"size\":1073741824,\"fs\":\"NTFS\"}"), "plan");
    CHECK(can_apply(&t));
    CHECK_STR(apply(&t), "done");
    CHECK(fake_part("sdc", 6) && fake_part("sdc", 6)->inside);
    /* five primary partitions do not exist */
    pthread_mutex_lock(&F_lock);
    add_part(fake("sdc"), 3, 5 * G, MIB, "0x83", "", "", "");
    add_part(fake("sdc"), 4, 6 * G, MIB, "0x83", "", "", "");
    write_sys();
    pthread_mutex_unlock(&F_lock);
    CHECK_STR(plan(&t, "/dev/sdc", 0, "create", "{\"offset\":7516192768,\"size\":104857600,\"fs\":\"ext4\"}"), "plan");
    CHECK_STR(check_of(&t, "slot"), "fail");
    /* a disk without a table */
    CHECK_STR(plan(&t, "/dev/sdd", 1, "delete", "{}"), "plan");
    CHECK(!can_apply(&t));
    talk_close(&t);
}

TEST(resize) {
    Talk t;
    fresh();
    CHECK(talk_open(&t));
    CHECK_STR(plan(&t, "/dev/sdb", 1, "resize", "{}"), "plan");                    /* only the range */
    CHECK(!can_apply(&t) && json_get_num(t.last, "max", 0) == (double)(20 * G - MIB));
    CHECK_STR(plan(&t, "/dev/sdb", 1, "resize", "{\"size\":5368709120}"), "plan"); /* shrink: the file system first */
    CHECK(can_apply(&t));
    CHECK_STR(apply(&t), "done");
    CHECK_STR(F_log, "Filesystem.Unmount sdb1  0\nFilesystem.Repair sdb1  0\nFilesystem.Resize sdb1  5368709120\nPartition.Resize sdb1  5368709120\nFilesystem.Mount sdb1  0\n");
    CHECK(fake_part("sdb", 1)->len == 5 * G && fake_part("sdb", 1)->fs_size == 5 * G);
    clear_log();
    CHECK_STR(plan(&t, "/dev/sdb", 1, "resize", "{\"size\":10737418240}"), "plan"); /* extend: the partition first, and mounted */
    CHECK_STR(apply(&t), "done");
    CHECK_STR(F_log, "Partition.Resize sdb1  10737418240\nFilesystem.Resize sdb1  0\n");
    clear_log();
    CHECK_STR(plan(&t, "/dev/sdb", 1, "resize", "{\"size\":21474836480}"), "plan");
    CHECK_STR(check_of(&t, "room"), "fail");
    CHECK_STR(plan(&t, "/dev/sdb", 1, "resize", "{\"size\":10737418240}"), "plan");
    CHECK_STR(check_of(&t, "size"), "fail");
    CHECK_STR(plan(&t, "/dev/sdb", 1, "resize", "{\"size\":5368709121}"), "plan");
    CHECK_STR(check_of(&t, "size"), "fail");
    CHECK(!F_writes);
    /* the file system says yes and keeps its size: the partition must not be cut */
    F_fs_lies = true;
    CHECK_STR(plan(&t, "/dev/sdb", 1, "resize", "{\"size\":5368709120}"), "plan");
    CHECK_STR(apply(&t), "error");
    CHECK(!logged("Partition.Resize") && fake_part("sdb", 1)->len == 10 * G && fake_part("sdb", 1)->mount[0]);
    F_fs_lies = false;
    clear_log();
    /* errors in the file system: nothing changes */
    F_repair_says_no = true;
    CHECK_STR(plan(&t, "/dev/sdb", 1, "resize", "{\"size\":5368709120}"), "plan");
    CHECK_STR(apply(&t), "error");
    CHECK(!logged("Resize"));
    F_repair_says_no = false;
    clear_log();
    /* btrfs changes its size only when it is mounted */
    CHECK_STR(plan(&t, "/dev/sdg", 2, "resize", "{\"size\":1073741824}"), "plan");
    CHECK(can_apply(&t));
    CHECK_STR(apply(&t), "done");
    CHECK_STR(F_log, "Filesystem.Mount sdg2  0\nFilesystem.Resize sdg2  1073741824\nPartition.Resize sdg2  1073741824\nFilesystem.Unmount sdg2  0\n");
    /* the partition is larger than its file system after an interrupted job: a new plan completes it */
    clear_log();
    pthread_mutex_lock(&F_lock);
    fake_part("sdb", 1)->fs_size = 4 * G;
    pthread_mutex_unlock(&F_lock);
    CHECK_STR(plan(&t, "/dev/sdb", 1, "resize", "{\"size\":10737418240}"), "plan");
    CHECK(can_apply(&t));
    CHECK_STR(apply(&t), "done");
    CHECK_STR(F_log, "Filesystem.Resize sdb1  0\n");
    CHECK(fake_part("sdb", 1)->fs_size == 10 * G);
    talk_close(&t);
}

TEST(errors_of_udisks) {
    static const struct { const char *error, *code; } R[] = { { UD_NAME ".Error.NotAuthorizedDismissed", "denied" }, { UD_NAME ".Error.NotAuthorized", "denied" }, { UD_NAME ".Error.DeviceBusy", "busy" },
        { UD_NAME ".Error.NotSupported", "unsupported" }, { UD_NAME ".Error.Failed", "engine" }, { "org.freedesktop.DBus.Error.UnknownObject", "io" } };
    Talk t;
    for (size_t i = 0; i < sizeof R / sizeof *R; i++) {
        fresh();
        CHECK(talk_open(&t));
        say_no("Unmount", R[i].error);
        CHECK_STR(plan(&t, "/dev/sdb", 1, "format", "{\"fs\":\"ext4\"}"), "plan");
        CHECK_STR(apply(&t), "error");
        CHECK_STR(code(&t), R[i].code);
        CHECK(!logged("Format"));
        talk_close(&t);
    }
}

/* A stop at the first progress of a step. */
static const char *stop_at;
static bool stop_sent;
static void stopper(Talk *t, const JsonNode *j) {
    char b[80];
    const char *ph = json_get_str(j, "phase");
    if (stop_sent || !ph || strcmp(ph, stop_at) || (!strcmp(stop_at, "format") && json_get_num(j, "done", 0) == 0)) return;
    stop_sent = true;
    snprintf(b, sizeof b, "{\"v\":1,\"id\":%d,\"req\":\"stop\"}", t->id);
    plat_disks_send(t->s, b);
}
TEST(stop) {
    Talk t;
    fresh();
    F_slow_erase = true;
    CHECK(talk_open(&t));
    /* the zeros of a full format: the job of UDisks2 gets a Cancel */
    CHECK_STR(plan(&t, "/dev/sdb", 2, "format", "{\"fs\":\"ext4\",\"full\":true}"), "plan");
    stop_at = "format";
    stop_sent = false;
    send_apply(&t, plan_number(&t));
    CHECK_STR(talk_wait(&t, stopper, 20), "stopped");
    CHECK(strstr(t.all, "\"done\":2684354560") != NULL);           /* 25% of 10 GB */
    CHECK(fake_part("sdb", 2) && !strcmp(fake_part("sdb", 2)->id, "ntfs"));
    /* a stop in a shrink: the partition is not cut below its file system, and it is mounted again */
    fresh();
    CHECK_STR(plan(&t, "/dev/sdb", 1, "resize", "{\"size\":5368709120}"), "plan");
    stop_at = "unmount";
    stop_sent = false;
    send_apply(&t, plan_number(&t));
    CHECK_STR(talk_wait(&t, stopper, 20), "stopped");
    CHECK(!logged("Partition.Resize") && fake_part("sdb", 1)->len == 10 * G && fake_part("sdb", 1)->mount[0]);
    /* the session ends during a job: the state of the disk stays safe */
    fresh();
    CHECK_STR(plan(&t, "/dev/sdb", 1, "resize", "{\"size\":5368709120}"), "plan");
    send_apply(&t, plan_number(&t));
    talk_close(&t);
    plat_sleep(1500);
    pthread_mutex_lock(&F_lock);
    CHECK(fake_part("sdb", 1)->fs_size <= fake_part("sdb", 1)->len);
    pthread_mutex_unlock(&F_lock);
}

TEST(setup) {
    Talk t;
    fresh();
    CHECK(talk_open(&t));
    CHECK_STR(plan(&t, "/dev/sdc", 0, "setup", "{\"style\":\"gpt\",\"fs\":\"exFAT\",\"label\":\"A\"}"), "plan");
    CHECK(can_apply(&t) && yes(&t, "loses_data"));
    CHECK_STR(apply(&t), "done");
    CHECK_STR(F_log, "Block.Format sdc gpt 0\nPartitionTable.CreatePartitionAndFormat sdc  1048576\nFilesystem.Mount sdc1  0\n");
    CHECK(fake("sdc")->n == 1 && fake("sdc")->p[0].len == 16 * G - 2 * MIB);
    CHECK_STR(plan(&t, "/dev/nvme0n1", 0, "setup", "{\"style\":\"mbr\",\"fs\":\"FAT32\",\"label\":\"A\"}"), "plan");
    CHECK(can_apply(&t));
    CHECK_STR(plan(&t, "/dev/sdb", 0, "setup", "{\"style\":\"gpt\",\"fs\":\"ext4\"}"), "plan");
    CHECK_STR(check_of(&t, "bitlocker"), "fail");
    talk_close(&t);
}

TEST(revision) {
    fresh();
    plat_disks_revision();
    plat_sleep(300);
    uint32_t a = 0;
    bool same = false;
    for (int i = 0; i < 10 && !same; i++) {        /* a job is not a change of the disks, but a mount of another test at this moment is one */
        a = plat_disks_revision();
        signal_job(BD "sdb", 0.5, true);
        lx_dbus.connection_flush(S_bus);
        plat_sleep(300);
        same = plat_disks_revision() == a;
    }
    CHECK(same);
    const char *path = BD "sdz";
    LxIter it, l;
    LxMsg *m = new_signal(UD_PATH, "org.freedesktop.DBus.ObjectManager", "InterfacesRemoved");
    lx_dbus.message_iter_init_append(m, &it);
    lx_dbus.message_iter_append_basic(&it, 'o', &path);
    lx_dbus.message_iter_open_container(&it, 'a', "s", &l);
    lx_dbus.message_iter_close_container(&it, &l);
    lx_dbus.connection_send(S_bus, m, NULL);
    lx_dbus.message_unref(m);
    lx_dbus.connection_flush(S_bus);
    for (int i = 0; i < 100 && plat_disks_revision() == a; i++) plat_sleep(20);
    CHECK(plat_disks_revision() != a);
    char missing[64];
    CHECK(plat_disks_can_change(missing, sizeof missing) && !missing[0]);
}

/* ---- the copy as root: only what needs no root ---- */

TEST(admin_job) {
    static LxAdminPart P[2] = { { 1, MIB, G, "bbbbbbbb-0000-0000-0000-000000000001", "ext4", false }, { 2, 2 * G, G, "", "swap", true } };
    LxAdminJob j = { .op = "backup", .part = 1, .disk = { "/dev/sdb", "S\"1", "g", "gpt", 64 * G, 7, P, 2 } }, r;
    char *s = lx_admin_job_write(&j);
    CHECK(s && s[strlen(s) - 1] == '\n' && lx_admin_job_read(s, &r));
    CHECK(r.part == 1 && r.disk.n == 2 && r.disk.size == 64 * G && r.disk.seq == 7 && r.disk.parts[1].swap && !r.disk.parts[0].swap);
    CHECK_STR(r.disk.serial, "S\"1");
    lx_admin_job_free(&r);
    /* each cut and each changed character gives a refusal or a job that is still valid. It never crashes */
    size_t n = strlen(s);
    for (size_t i = 0; i < n; i++) {
        char *c = strdup(s);
        c[i] = 0;
        if (i + 1 < n) CHECK(!lx_admin_job_read(c, &r));
        memcpy(c, s, n + 1);
        c[i] = (char)(c[i] ^ 1);
        if (lx_admin_job_read(c, &r)) lx_admin_job_free(&r);
        free(c);
    }
    free(s);
    static const char *const PATHS[] = { "/dev/../etc/passwd", "/etc/passwd", "/dev/", "sdb", "/dev/mapper/x", "/dev/." };
    for (size_t i = 0; i < sizeof PATHS / sizeof *PATHS; i++) {
        snprintf(j.disk.path, sizeof j.disk.path, "%s", PATHS[i]);
        s = lx_admin_job_write(&j);
        CHECK(!lx_admin_job_read(s, &r));
        free(s);
    }
    snprintf(j.disk.path, sizeof j.disk.path, "/dev/sdb");
    snprintf(j.op, sizeof j.op, "clone");
    j.part = 0;
    j.target = j.disk;
    s = lx_admin_job_write(&j);
    CHECK(!lx_admin_job_read(s, &r));              /* the same disk two times */
    free(s);
}
TEST(partclone_text) {
    CHECK(lx_partclone_percent("\rElapsed: 00:00:01, Remaining: 00:00:03, Completed:  25.50%, 1.00GB/min,\rElapsed: 00:00:02, Completed: 60.00%,") == 60);
    CHECK(lx_partclone_percent("Partclone v0.3") == -1);
    CHECK(lx_partclone_percent("Completed: 12.") == -1);
    CHECK_STR(lx_partclone_for("ext4", true), "partclone.ext4");
    CHECK_STR(lx_partclone_for("reiserfs", true), "partclone.imager");
    CHECK_STR(lx_partclone_for("", false), "partclone.dd");
    char p[400];
    unsigned char b[200] = "partclone-image";
    snprintf(p, sizeof p, "%s/image", root);
    memcpy(b + 30, "0002", 4);
    b[34] = 0xde;
    b[35] = 0xc0;
    memcpy(b + 36, "EXTFS", 5);
    b[52 + 3] = 1;                                 /* 16 MB */
    b[60 + 1] = 16;                                /* 4096 blocks */
    b[76] = 100;
    b[84 + 1] = 16;                                /* of 4096 bytes */
    LxImage im;
    for (int turn = 0; turn < 4; turn++) {
        if (turn == 1) b[85] = 17;
        if (turn == 2) { b[85] = 16; b[62] = 1; }
        if (turn == 3) { b[62] = 0; b[33] = '9'; }
        int f = open(p, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        CHECK(write(f, b, sizeof b) == (ssize_t)sizeof b);
        bool ok = lx_image_head(f, &im);
        close(f);
        CHECK(ok == (turn == 0));
        if (!turn) { CHECK(im.device_size == 16 * MIB && im.blocks == 4096 && im.used_blocks == 100 && im.block == 4096); CHECK_STR(im.fs, "EXTFS"); }
    }
}
TEST(image_plans) {
    Talk t;
    char args[900];
    fresh();
    CHECK(talk_open(&t));
    snprintf(args, sizeof args, "{\"file\":\"%s/none.img\"}", root);
    CHECK_STR(plan(&t, "/dev/sda", 2, "backup", args), "plan");                    /* permitted, but "/" cannot be taken off */
    CHECK(!can_apply(&t));
    CHECK_STR(plan(&t, "/dev/sdb", 2, "restore", args), "plan");
    CHECK_STR(check_of(&t, "image"), "fail");
    CHECK(!can_apply(&t));
    uint32_t err;
    DiskList *l = plat_disks_read(&err);
    char dj[600];
    disk_json(dj, sizeof dj, disk_named(l, "/dev/sda"));
    snprintf(args, sizeof args, "{\"target\":%s,\"grow\":false}", dj);
    plat_disks_free(l);
    CHECK_STR(plan(&t, "/dev/sdb", 0, "clone", args), "plan");                     /* the system disk as the target */
    CHECK_STR(check_of(&t, "windows"), "fail");
    CHECK(!can_apply(&t) && !F_writes);
    talk_close(&t);
}

/* ---- the tool for test_disks.sh ---- */

static bool may_change(const char *path) {
    const char *below = getenv("DISKS_ONLY_BELOW");
    char sys[200], file[1000] = "", real[PATH_MAX];
    struct stat st;
    if (!below || below[0] != '/' || strlen(below) < 5 || strncmp(path, "/dev/loop", 9) || stat(path, &st) || !S_ISBLK(st.st_mode) || major(st.st_rdev) != 7) return false;
    snprintf(sys, sizeof sys, "/sys/dev/block/%u:%u/loop/backing_file", major(st.st_rdev), minor(st.st_rdev));
    FILE *f = fopen(sys, "re");
    if (f && fgets(file, sizeof file, f)) file[strcspn(file, "\n")] = 0;
    if (f) fclose(f);
    return realpath(below, real) && !strncmp(file, real, strlen(real)) && file[strlen(real)] == '/';
}
static int tool(int argc, char **argv) {
    uint32_t err = 0;
    if (argc >= 1 && !strcmp(argv[0], "list")) {
        static const char *const S1[] = { "blank", "mbr", "gpt", "other" }, *const H[] = { "none", "good", "watch", "failing" };
        DiskList *l = plat_disks_read(&err);
        if (!l) { printf("error %u\n", err); return 1; }
        for (int i = 0; i < l->count; i++) {
            const DiskInfo *d = &l->disks[i];
            printf("disk %s style=%s size=%llu serial=%s guid=%s bus=%d system=%d health=%s celsius=%d hours=%lld wear=%d model=%s\n", d->path, S1[d->style], (unsigned long long)d->size, d->serial,
                   d->guid, (int)d->bus, d->system, H[d->health.level], d->health.celsius, (long long)d->health.hours, d->health.wear_percent, d->model);
            for (int k = 0; k < d->n_parts; k++) {
                const DiskPartInfo *p = &d->parts[k];
                printf("part %s %d start=%llu length=%llu fs=%s label=%s used=%lld system=%d encrypted=%d locked=%d logical=%d guid=%s mount=%s\n", d->path, p->number, (unsigned long long)p->start,
                       (unsigned long long)p->length, p->fs, p->label, (long long)p->used, p->system, p->encrypted, p->locked, p->logical, p->guid, p->mount);
            }
        }
        plat_disks_free(l);
        return 0;
    }
    if (argc == 2 && !strcmp(argv[0], "health")) {     /* only reads */
        Talk h;
        DiskList *l = plat_disks_read(&err);
        const DiskInfo *d = disk_named(l, argv[1]);
        char *line = d && talk_open(&h) ? disk_health_json(d, ++h.id) : NULL;
        if (!line) return 1;
        plat_disks_send(h.s, line);
        talk_wait(&h, NULL, 60);
        printf("%s", h.all);
        free(line);
        plat_disks_free(l);
        talk_close(&h);
        return 0;
    }
    if (argc < 5 || strcmp(argv[0], "run")) return 64;
    if (!may_change(argv[1])) { printf("refused: %s is not a loop device of this test\n", argv[1]); return 65; }
    Talk t;
    if (!talk_open(&t)) { printf("no session\n"); return 1; }
    char args[3000];
    const char *at = strstr(argv[4], "@TARGET:");      /* "@TARGET:/dev/loop1@" becomes the disk object */
    snprintf(args, sizeof args, "%s", argv[4]);
    if (at) {
        char dev[40] = "", dj[600];
        const char *end = strchr(at + 8, '@');
        if (sscanf(at + 8, "%39[^@]", dev) != 1 || !end) return 64;
        if (!may_change(dev)) { printf("refused: %s\n", dev); return 65; }
        DiskList *l = plat_disks_read(&err);
        if (!disk_named(l, dev)) return 1;
        disk_json(dj, sizeof dj, disk_named(l, dev));
        snprintf(args, sizeof args, "%.*s%s%s", (int)(at - argv[4]), argv[4], dj, end + 1);
        plat_disks_free(l);
    }
    const char *e = plan(&t, argv[1], atoi(argv[2]), argv[3], args);
    printf("%s", t.all);
    int r = 3;
    if (!strcmp(e, "plan") && !can_apply(&t)) r = 2;
    else if (!strcmp(e, "plan")) {
        const char *hook = getenv("DISKS_BEFORE_APPLY");       /* a command of the script between the plan and the apply */
        if (hook && system(hook)) printf("the hook failed\n");
        send_apply(&t, plan_number(&t));
        if (argc > 5) {
            char b[80];
            plat_sleep((uint32_t)atoi(argv[5]));
            snprintf(b, sizeof b, "{\"v\":1,\"id\":%d,\"req\":\"stop\"}", t.id);
            plat_disks_send(t.s, b);
        }
        e = talk_wait(&t, NULL, 1200);
        printf("%s", t.all);
        r = !strcmp(e, "done") ? 0 : !strcmp(e, "stopped") ? 4 : 3;
    }
    talk_close(&t);
    return r;
}

/* ---- the start ---- */

static pid_t start_bus(char *address, size_t cap) {
    int p[2];
    if (pipe(p)) return -1;
    pid_t pid = fork();
    if (!pid) {
        dup2(p[1], 1);
        close(p[0]);
        execlp("dbus-daemon", "dbus-daemon", "--session", "--nofork", "--nopidfile", "--print-address=1", (char *)NULL);
        _exit(77);
    }
    close(p[1]);
    size_t n = 0;
    while (n + 1 < cap && read(p[0], address + n, 1) == 1 && address[n] != '\n') n++;
    address[n] = 0;
    close(p[0]);
    if (n) return pid;
    waitpid(pid, NULL, 0);
    return -1;
}

/* ---- encryption ---- */

/* A BitLocker partition on sdc's free end does not fit an MBR with an extended partition, so it is the third one of a fresh sdg. */
static void add_bitlocker(void) {
    pthread_mutex_lock(&F_lock);
    add_part(fake("sdg"), 4, 14 * G, 4 * G, "ebd0a0a2-b9e5-4433-87c0-68b6b72699c7", "BitLocker", "", "");
    write_sys();
    pthread_mutex_unlock(&F_lock);
}
static char crypt_message[300];
/* Runs one job on the partition of the list as it is now. change: what happens between the list and the job. */
static const char *crypt(const char *path, int number, PlatCryptStep step, const char *pass, const char *new_pass, void (*change)(void)) {
    static char code_[24];
    uint32_t err;
    DiskList *l = plat_disks_read(&err);
    const DiskInfo *d = disk_named(l, path);
    const DiskPartInfo *p = part_no(d, number);
    if (!p) { plat_disks_free(l); return "no part"; }
    if (change) { pthread_mutex_lock(&F_lock); change(); pthread_mutex_unlock(&F_lock); }
    PlatCrypt *c = plat_crypt_start(d, (int)(p - d->parts), step, pass, new_pass, NULL);
    plat_disks_free(l);
    if (!c) return "no job";
    const char *k = "", *m = "";
    for (int i = 0; i < 2000 && !plat_crypt_done(c, &k, &m); i++) plat_sleep(10);
    if (!plat_crypt_done(c, &k, &m)) return "no end";
    snprintf(code_, sizeof code_, "%s", k);
    snprintf(crypt_message, sizeof crypt_message, "%s", m);
    plat_crypt_free(c);
    return code_;
}
static void other_serial(void) { snprintf(fake("sdb")->serial, 40, "OTHER001"); write_sys(); }
static void unlocked_meanwhile(void) { fake_part("sdb", 3)->open = true; }

TEST(encrypted_list) {
    uint32_t err;
    fresh();
    add_bitlocker();
    DiskList *l = plat_disks_read(&err);
    const DiskPartInfo *p = part_no(disk_named(l, "/dev/sdb"), 3), *b = part_no(disk_named(l, "/dev/sdg"), 4);
    CHECK(p && p->encrypted && p->locked && !p->mount[0]);
    CHECK(b && b->encrypted && b->locked);
    if (p && b) { CHECK_STR(p->fs, "LUKS"); CHECK_STR(p->crypt, "LUKS"); CHECK_STR(b->fs, "BitLocker"); CHECK_STR(b->crypt, "BitLocker"); }
    plat_disks_free(l);
    pthread_mutex_lock(&F_lock);
    FPart *q = fake_part("sdg", 4);
    q->open = true;
    snprintf(q->mount, sizeof q->mount, "/run/media/me/win");
    snprintf(q->in_label, sizeof q->in_label, "Work");
    pthread_mutex_unlock(&F_lock);
    l = plat_disks_read(&err);
    b = part_no(disk_named(l, "/dev/sdg"), 4);
    CHECK(b && b->encrypted && !b->locked);
    if (b) { CHECK_STR(b->fs, "NTFS"); CHECK_STR(b->crypt, "BitLocker"); CHECK_STR(b->label, "Work"); CHECK_STR(b->mount, "/run/media/me/win"); CHECK_STR(disk_pool_name(b), "BitLocker"); }
    plat_disks_free(l);
}

TEST(unlock) {
    fresh();
    add_bitlocker();
    CHECK_STR(crypt("/dev/sdb", 3, PLAT_CRYPT_UNLOCK, "not this one", NULL, NULL), "password");
    CHECK(!strstr(crypt_message, "not this one") && !fake_part("sdb", 3)->open);
    clear_log();
    CHECK_STR(crypt("/dev/sdb", 3, PLAT_CRYPT_UNLOCK, RIGHT, NULL, NULL), "");
    CHECK(fake_part("sdb", 3)->open && fake_part("sdb", 3)->mount[0]);
    CHECK(logged("Encrypted.Unlock sdb3") && logged("Filesystem.Mount") && !logged(RIGHT));
    /* BitLocker, with its recovery key or password */
    CHECK_STR(crypt("/dev/sdg", 4, PLAT_CRYPT_UNLOCK, RIGHT, NULL, NULL), "");
    CHECK(fake_part("sdg", 4)->open && fake_part("sdg", 4)->mount[0]);
    /* a job that does not fit the state of the drive */
    clear_log();
    CHECK_STR(crypt("/dev/sdb", 1, PLAT_CRYPT_UNLOCK, RIGHT, NULL, NULL), "identity");
    CHECK(!F_writes);
}

TEST(unlock_errors) {
    fresh();
    say_no("Unlock", UD_NAME ".Error.NotAuthorizedDismissed");
    CHECK_STR(crypt("/dev/sdb", 3, PLAT_CRYPT_UNLOCK, RIGHT, NULL, NULL), "cancelled");
    say_no("Mount", UD_NAME ".Error.Failed");
    CHECK_STR(crypt("/dev/sdb", 3, PLAT_CRYPT_UNLOCK, RIGHT, NULL, NULL), "mount");
    CHECK(fake_part("sdb", 3)->open);
}

TEST(lock) {
    fresh();
    pthread_mutex_lock(&F_lock);
    FPart *p = fake_part("sdb", 3);
    p->open = true;
    snprintf(p->mount, sizeof p->mount, "/run/media/me/secret");
    write_sys();
    pthread_mutex_unlock(&F_lock);
    /* a file in use: the unmount fails, and nothing changes */
    say_no("Unmount", UD_NAME ".Error.DeviceBusy");
    CHECK_STR(crypt("/dev/sdb", 3, PLAT_CRYPT_LOCK, NULL, NULL, NULL), "in_use");
    CHECK(p->open && p->mount[0] && !logged("Encrypted.Lock"));
    /* the lock itself fails: the drive is mounted again */
    say_no("Lock", UD_NAME ".Error.DeviceBusy");
    clear_log();
    CHECK_STR(crypt("/dev/sdb", 3, PLAT_CRYPT_LOCK, NULL, NULL, NULL), "in_use");
    CHECK(p->open && p->mount[0]);
    say_no("", "");
    clear_log();
    CHECK_STR(crypt("/dev/sdb", 3, PLAT_CRYPT_LOCK, NULL, NULL, NULL), "");
    CHECK(!p->open && !p->mount[0]);
    CHECK_STR(F_log, "Filesystem.Unmount dm_2d12  0\nFilesystem.Unmount dm_2d12  0\nEncrypted.Lock sdb3  0\n");   /* until NotMounted */
    /* the drive of the system stays open */
    clear_log();
    CHECK_STR(crypt("/dev/sda", 2, PLAT_CRYPT_LOCK, NULL, NULL, NULL), "locked");
    CHECK(!F_writes);
}

TEST(change_password) {
    fresh();
    add_bitlocker();
    CHECK_STR(crypt("/dev/sdb", 3, PLAT_CRYPT_PASSWORD, "wrong password", "another password", NULL), "password");
    CHECK_STR(fake_part("sdb", 3)->pass, RIGHT);
    CHECK_STR(crypt("/dev/sdb", 3, PLAT_CRYPT_PASSWORD, RIGHT, "short", NULL), "weak");
    CHECK_STR(crypt("/dev/sdb", 3, PLAT_CRYPT_PASSWORD, RIGHT, "another password", NULL), "");
    CHECK_STR(fake_part("sdb", 3)->pass, "another password");
    CHECK_STR(crypt("/dev/sdg", 4, PLAT_CRYPT_PASSWORD, RIGHT, "another password", NULL), "unsupported");
}

TEST(crypt_identity) {
    fresh();
    clear_log();
    CHECK_STR(crypt("/dev/sdb", 3, PLAT_CRYPT_UNLOCK, RIGHT, NULL, other_serial), "identity");
    CHECK(!F_writes);
    fresh();
    CHECK_STR(crypt("/dev/sdb", 3, PLAT_CRYPT_UNLOCK, RIGHT, NULL, unlocked_meanwhile), "identity");
    CHECK(!F_writes);
}

TEST(format_encrypted) {
    Talk t;
    fresh();
    CHECK(talk_open(&t));
    CHECK_STR(plan(&t, "/dev/sdb", 1, "format", "{\"fs\":\"ext4\",\"label\":\"safe\",\"password\":\"short\"}"), "error");
    CHECK_STR(code(&t), "protocol");
    CHECK_STR(plan(&t, "/dev/sdb", 1, "format", "{\"fs\":\"swap\",\"password\":\"long enough\"}"), "error");
    CHECK_STR(plan(&t, "/dev/sdb", 1, "label", "{\"label\":\"x\",\"password\":\"long enough\"}"), "error");
    CHECK(!F_writes);
    CHECK_STR(plan(&t, "/dev/sdb", 1, "format", "{\"fs\":\"ext4\",\"label\":\"safe\",\"password\":\"long enough\"}"), "plan");
    CHECK(can_apply(&t) && yes(&t, "loses_data") && !strstr(t.all, "long enough"));
    CHECK_STR(check_of(&t, "encrypt"), "warn");
    CHECK(!F_writes);
    CHECK_STR(apply(&t), "done");
    CHECK_STR(F_given, "long enough");
    CHECK(!strstr(t.all, "long enough") && !logged("long enough"));
    CHECK(fake_part("sdb", 1)->luks && fake_part("sdb", 1)->open && fake_part("sdb", 1)->mount[0]);
    CHECK_STR(fake_part("sdb", 1)->in_label, "safe");
    /* the disk is another one since the plan: no write */
    fresh();
    CHECK_STR(plan(&t, "/dev/sdb", 1, "format", "{\"fs\":\"ext4\",\"label\":\"\",\"password\":\"long enough\"}"), "plan");
    pthread_mutex_lock(&F_lock);
    other_serial();
    pthread_mutex_unlock(&F_lock);
    clear_log();
    CHECK_STR(apply(&t), "error");
    CHECK_STR(code(&t), "identity");
    CHECK(!F_writes && !F_given[0]);
    talk_close(&t);
}

TEST(encrypt_request) {
    uint32_t err;
    fresh();
    DiskList *l = plat_disks_read(&err);
    const DiskInfo *d = disk_named(l, "/dev/sdb");
    DiskRequest r = { .op = DISK_OP_FORMAT, .disk = d, .part = part_no(d, 1), .fs = "ext4", .encrypt = true, .password = "long enough" };
    char *j = disk_request_json(&r, 1);
    CHECK(j && strstr(j, "\"password\":\"long enough\""));
    free(j);
    DiskInfo *after = disk_after(&r);
    CHECK(after && after->parts[0].encrypted && !after->parts[0].locked);
    disk_info_free(after);
    r.password = "1234567";
    CHECK(!disk_request_json(&r, 1));
    r.password = "";
    CHECK(!disk_request_json(&r, 1));              /* never a format without the encryption that the user chose */
    r.password = NULL;
    CHECK(!disk_request_json(&r, 1));
    r.password = "long enough";
    snprintf(r.fs, sizeof r.fs, "swap");
    CHECK(!disk_request_json(&r, 1));
    snprintf(r.fs, sizeof r.fs, "ext4");
    r.encrypt = false;
    j = disk_request_json(&r, 1);
    CHECK(j && !strstr(j, "password"));
    free(j);
    plat_disks_free(l);
}

int main(int argc, char **argv) {
    (void)fx_begin; (void)fx_end; (void)fx_dir; (void)fx_file;
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc > 1 && !strcmp(argv[1], "tool")) return tool(argc - 2, argv + 2);
    char address[600];
    pid_t bus = start_bus(address, sizeof address);
    if (bus < 0) { printf("dbus-daemon is missing: skipped\n"); return 77; }
    snprintf(root, sizeof root, "/tmp/conqueror-disks-test-%d", (int)getpid());
    mkdir(root, 0700);
    lx_disks_root = root;
    setenv("CONQUEROR_DISKS_BUS", address, 1);
    unsetenv("CONQUEROR_DISKS_STUB");

    /* no UDisks2 on this bus yet */
    char missing[64] = "";
    fresh();
    CHECK(!plat_disks_can_change(missing, sizeof missing));
    CHECK_STR(missing, "udisks2");
    uint32_t err = 0;
    CHECK(!plat_disks_session(NULL, &err) && err);
    DiskList *l = plat_disks_read(&err);
    CHECK(l && l->count == 8);                     /* the map of /sys/block */
    plat_disks_free(l);

    void *so = dlopen("libdbus-1.so.3", RTLD_NOW);
    void *f = so ? dlsym(so, "dbus_message_new_signal") : NULL;
    memcpy(&new_signal, &f, sizeof f);
    S_bus = lx_dbus_system();
    LxBusError e;
    pthread_t th;
    if (S_bus) lx_dbus.error_init(&e);
    if (!S_bus || !f || lx_dbus.bus_request_name(S_bus, UD_NAME, 0, &e) != 1 || pthread_create(&th, NULL, serve, NULL)) { printf("the service did not start\n"); kill(bus, SIGTERM); return 1; }

    RUN(list_all);
    RUN(health);
    RUN(system_disks);
    RUN(only_read);
    RUN(from_sys_block);
    RUN(protocol_errors);
    RUN(requests_of_the_app);
    RUN(format);
    RUN(system_is_locked);
    RUN(identity);
    RUN(identity_in_a_job);
    RUN(no_identity);
    RUN(label_and_mount);
    RUN(swap_and_f2fs);
    RUN(repair);
    RUN(create_and_delete);
    RUN(resize);
    RUN(errors_of_udisks);
    RUN(stop);
    RUN(setup);
    RUN(revision);
    RUN(admin_job);
    RUN(partclone_text);
    RUN(image_plans);
    RUN(encrypted_list);
    RUN(unlock);
    RUN(unlock_errors);
    RUN(lock);
    RUN(change_password);
    RUN(crypt_identity);
    RUN(format_encrypted);
    RUN(encrypt_request);

    S_end = true;
    pthread_join(th, NULL);
    kill(bus, SIGTERM);
    waitpid(bus, NULL, 0);
    char cmd[400];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", root);
    if (system(cmd)) printf("  the folder %s stays\n", root);
    return TEST_EXIT();
}
