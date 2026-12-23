/* disks_admin.c: "ConquerorAdmin disks <socket>", the copy of partitions as root for the session in disks_session.c.
 *
 * One line of the socket has one job, and for an image also the open file (SCM_RIGHTS), so root never opens a path that the user gave. The
 * helper trusts nothing in the job: it opens each disk, compares the size, the serial number, the diskseq, the partition table and all
 * partitions of the OPEN device with the job, refuses a disk of the running system and a device that is in use, and only then starts
 * partclone. It keeps the disk open until the end, so its name and its number cannot go to another disk.
 *
 * Answers: {"event":"step","total":n}, {"event":"progress","percent":x}, then done, stopped or error with a code of the protocol. */
#include "disks_lx.h"

#include <ctype.h>
#include <dirent.h>
#include <linux/fs.h>
#include <poll.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>

#include "../../json.h"
#include "../plat_safety.h"

/* ---- names ---- */

const char *lx_partclone_for(const char *id, bool image) {
    static const char *const T[][2] = { { "ext2", "partclone.ext2" }, { "ext3", "partclone.ext3" }, { "ext4", "partclone.ext4" }, { "ntfs", "partclone.ntfs" }, { "vfat", "partclone.vfat" },
                                        { "exfat", "partclone.exfat" }, { "btrfs", "partclone.btrfs" }, { "xfs", "partclone.xfs" }, { "f2fs", "partclone.f2fs" } };
    for (size_t i = 0; i < sizeof T / sizeof *T; i++) if (!strcmp(id, T[i][0])) return T[i][1];
    return image ? "partclone.imager" : "partclone.dd";
}
bool lx_tool(const char *name, char *out, size_t cap) {
    static const char *const D[] = { "/usr/bin", "/usr/sbin", "/bin", "/sbin", "/usr/local/bin", "/usr/local/sbin" };
    for (size_t i = 0; i < sizeof D / sizeof *D; i++) {
        snprintf(out, cap, "%s/%s", D[i], name);
        if (access(out, X_OK) == 0) return true;
    }
    out[0] = 0;
    return false;
}
double lx_partclone_percent(const char *text) {
    double last = -1;
    for (const char *s = text; (s = strstr(s, "Completed:")) != NULL; ) {
        char *end;
        s += 10;
        double v = strtod(s, &end);
        if (end != s && *end == '%' && v >= 0 && v <= 100) last = v;
    }
    return last;
}

static uint64_t le(const unsigned char *b, int n) { uint64_t v = 0; while (n--) v = v << 8 | b[n]; return v; }
bool lx_image_head(int fd, LxImage *out) {
    /* image_head of version 0002: magic[16], version of partclone[14], version of the image[4], order[2]; then file_system_info: fs[16],
     * device_size, totalblock, superBlockUsedBlocks, usedblocks (8 each), block_size (4). All packed. */
    unsigned char b[36 + 16 + 4 * 8 + 4];
    memset(out, 0, sizeof *out);
    if (pread(fd, b, sizeof b, 0) != (ssize_t)sizeof b || memcmp(b, "partclone-image", 15) || memcmp(b + 30, "0002", 4) || le(b + 34, 2) != 0xc0de) return false;
    memcpy(out->fs, b + 36, 16);
    out->device_size = le(b + 52, 8);
    out->blocks = le(b + 60, 8);
    out->used_blocks = le(b + 76, 8);
    out->block = (uint32_t)le(b + 84, 4);
    return out->block >= 512 && out->block <= 64 * MIB && !(out->block & (out->block - 1)) && out->device_size >= out->block && out->blocks <= out->device_size / out->block
        && out->used_blocks <= out->blocks;
}

/* ---- the job as a line ---- */

static void put_disk(LxText *t, const LxAdminDisk *d) {
    lx_put(t, "{\"path\":");
    lx_put_json(t, d->path);
    lx_put(t, ",\"serial\":");
    lx_put_json(t, d->serial);
    lx_put(t, ",\"guid\":");
    lx_put_json(t, d->guid);
    lx_put(t, ",\"style\":\"%s\",\"size\":%llu,\"seq\":%llu,\"parts\":[", d->style, (unsigned long long)d->size, (unsigned long long)d->seq);
    for (int i = 0; i < d->n; i++) {
        const LxAdminPart *p = &d->parts[i];
        lx_put(t, "%s{\"number\":%d,\"start\":%llu,\"length\":%llu,\"guid\":", i ? "," : "", p->number, (unsigned long long)p->start, (unsigned long long)p->length);
        lx_put_json(t, p->guid);
        lx_put(t, ",\"fs\":");
        lx_put_json(t, p->fs);
        lx_put(t, ",\"swap\":%s}", p->swap ? "true" : "false");
    }
    lx_put(t, "]}");
}
char *lx_admin_job_write(const LxAdminJob *j) {
    LxText t = { 0 };
    lx_put(&t, "{\"v\":1,\"op\":\"%s\",\"part\":%d,\"disk\":", j->op, j->part);
    put_disk(&t, &j->disk);
    if (j->target.path[0]) { lx_put(&t, ",\"target\":"); put_disk(&t, &j->target); }
    lx_put(&t, "}\n");
    if (t.failed) { free(t.s); return NULL; }
    return t.s;
}
static bool take_text(const JsonNode *o, const char *key, char *out, size_t cap) {
    const JsonNode *n = json_get(o, key);
    if (!n || n->type != JSON_STRING || n->length >= cap || strlen(n->string) != n->length) return false;
    strcpy(out, n->string);
    return true;
}
static bool take_number(const JsonNode *o, const char *key, uint64_t most, uint64_t *out) {
    const JsonNode *n = json_get(o, key);
    if (!n || n->type != JSON_NUMBER || n->number < 0 || n->number > (double)most) return false;
    *out = (uint64_t)n->number;
    return (double)*out == n->number;
}
static bool read_disk(const JsonNode *o, LxAdminDisk *d) {
    const JsonNode *parts = json_get(o, "parts");
    const uint64_t most = 1ull << 53;
    if (!o || o->type != JSON_OBJECT || !take_text(o, "path", d->path, sizeof d->path) || !take_text(o, "serial", d->serial, sizeof d->serial) || !take_text(o, "guid", d->guid, sizeof d->guid)
        || !take_text(o, "style", d->style, sizeof d->style) || !take_number(o, "size", most, &d->size) || !take_number(o, "seq", most, &d->seq)) return false;
    if (strncmp(d->path, "/dev/", 5) || !d->path[5] || strchr(d->path + 5, '/') || d->path[5] == '.') return false;
    if (strcmp(d->style, "gpt") && strcmp(d->style, "mbr") && strcmp(d->style, "blank")) return false;
    if (!parts || parts->type != JSON_ARRAY || parts->count > 256) return false;
    d->parts = calloc((size_t)parts->count + 1, sizeof *d->parts);
    if (!d->parts) return false;
    for (const JsonNode *n = parts->child; n; n = n->next) {
        LxAdminPart *p = &d->parts[d->n];
        const JsonNode *swap = json_get(n, "swap");
        uint64_t number;
        if (!take_number(n, "number", 256, &number) || !number || !take_number(n, "start", most, &p->start) || !take_number(n, "length", most, &p->length)
            || !take_text(n, "guid", p->guid, sizeof p->guid) || !take_text(n, "fs", p->fs, sizeof p->fs) || !swap || (swap->type != JSON_TRUE && swap->type != JSON_FALSE)
            || !p->length || p->start % 512 || p->length % 512 || p->start + p->length > d->size) return false;
        p->number = (int)number;
        p->swap = swap->type == JSON_TRUE;
        d->n++;
    }
    return true;
}
bool lx_admin_job_read(const char *line, LxAdminJob *j) {
    memset(j, 0, sizeof *j);
    JsonNode *o = json_parse(line, strlen(line));
    uint64_t part = 0;
    bool ok = o && o->type == JSON_OBJECT && json_get_num(o, "v", 0) == 1 && take_text(o, "op", j->op, sizeof j->op) && take_number(o, "part", 256, &part) && read_disk(json_get(o, "disk"), &j->disk);
    j->part = (int)part;
    if (ok) {
        bool clone = !strcmp(j->op, "clone"), found = false;
        ok = clone || !strcmp(j->op, "backup") || !strcmp(j->op, "restore");
        for (int i = 0; i < j->disk.n; i++) if (j->disk.parts[i].number == j->part) found = true;
        if (clone) ok = !part && read_disk(json_get(o, "target"), &j->target) && strcmp(j->disk.path, j->target.path) && (!strcmp(j->disk.style, "gpt") || !strcmp(j->disk.style, "mbr"));
        else ok = ok && !json_get(o, "target") && (found || (j->disk.n == 0 && part == 0));
    }
    json_free(o);
    if (!ok) lx_admin_job_free(j);
    return ok;
}
void lx_admin_job_free(LxAdminJob *j) {
    free(j->disk.parts);
    free(j->target.parts);
    memset(j, 0, sizeof *j);
}
bool lx_admin_disk_of(LxAdminDisk *out, const DiskInfo *d, const LxDisk *x) {
    memset(out, 0, sizeof *out);
    snprintf(out->path, sizeof out->path, "%s", d->path);
    snprintf(out->serial, sizeof out->serial, "%s", d->serial);
    snprintf(out->guid, sizeof out->guid, "%s", d->guid);
    snprintf(out->style, sizeof out->style, "%s", x->whole ? "blank" : d->style == DISK_GPT ? "gpt" : d->style == DISK_MBR ? "mbr" : d->style == DISK_BLANK ? "blank" : "other");
    out->size = d->size;
    out->seq = x->seq;
    out->parts = calloc((size_t)d->n_parts + 1, sizeof *out->parts);
    if (!out->parts) return false;
    for (int i = 0; i < d->n_parts && !x->whole; i++) {
        LxAdminPart *p = &out->parts[out->n++];
        p->number = d->parts[i].number;
        p->start = d->parts[i].start;
        p->length = d->parts[i].length;
        p->swap = !strcmp(x->parts[i].id, "swap");
        snprintf(p->guid, sizeof p->guid, "%s", d->parts[i].guid);
        snprintf(p->fs, sizeof p->fs, "%s", d->parts[i].encrypted ? "" : x->parts[i].id);
    }
    return true;
}

/* ---- the answers ---- */

typedef struct Host { int fd; bool stop, failed; } Host;       /* the session at the other end */

static void say(Host *h, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void say(Host *h, const char *fmt, ...) {
    char b[1024];
    va_list a;
    va_start(a, fmt);
    int n = vsnprintf(b, sizeof b - 1, fmt, a);
    va_end(a);
    if (n < 0) return;
    if (n > (int)sizeof b - 2) n = (int)sizeof b - 2;
    b[n++] = '\n';
    if (send(h->fd, b, (size_t)n, MSG_NOSIGNAL) != n) h->stop = true;
}
static bool bad(Host *h, const char *code, const char *message) {
    if (!h->failed) {
        LxText t = { 0 };
        lx_put_json(&t, message);
        say(h, "{\"event\":\"error\",\"code\":\"%s\",\"message\":%.800s}", code, t.s ? t.s : "\"\"");
        free(t.s);
    }
    h->failed = true;
    return false;
}
/* A stop, or the end of the session. */
static void listen_host(Host *h) {
    struct pollfd p = { h->fd, POLLIN, 0 };
    char b[64];
    if (poll(&p, 1, 0) > 0) {
        ssize_t n = recv(h->fd, b, sizeof b, MSG_DONTWAIT);
        if (n > 0 || n == 0 || (errno != EAGAIN && errno != EINTR)) h->stop = true;     /* "stop" is the only word that a session sends now */
    }
}

/* ---- the open disk ---- */

static void guid_text(const unsigned char *g, char out[40]) {
    snprintf(out, 40, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x", g[3], g[2], g[1], g[0], g[5], g[4], g[7], g[6], g[8], g[9], g[10], g[11], g[12], g[13],
             g[14], g[15]);
}
static uint64_t number_in(const char *dir, const char *file) {
    char path[PATH_MAX + 300], b[64] = "";
    snprintf(path, sizeof path, "%s/%s", dir, file);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    ssize_t n = fd < 0 ? -1 : read(fd, b, sizeof b - 1);
    if (fd >= 0) close(fd);
    return n > 0 ? strtoull(b, NULL, 10) : UINT64_MAX;
}
/* The GUIDs on the open disk against the job. */
static bool same_gpt(int fd, uint32_t sector, const LxAdminDisk *d) {
    unsigned char h[512], *e = NULL;
    char g[40];
    if (pread(fd, h, sizeof h, sector) != (ssize_t)sizeof h || memcmp(h, "EFI PART", 8)) return false;
    guid_text(h + 56, g);
    uint64_t lba = le(h + 72, 8), count = le(h + 80, 4), size = le(h + 84, 4);
    if (strcasecmp(g, d->guid) || count > 1024 || size < 128 || size > 4096 || lba > d->size / sector) return false;
    e = malloc((size_t)(count * size));
    bool ok = e && pread(fd, e, (size_t)(count * size), (off_t)(lba * sector)) == (ssize_t)(count * size);
    int used = 0;
    for (uint64_t i = 0; ok && i < count; i++) {
        const unsigned char *x = e + i * size;
        static const unsigned char zero[16];
        if (!memcmp(x, zero, 16)) continue;
        used++;
        guid_text(x + 16, g);
        bool found = false;
        for (int k = 0; k < d->n; k++)
            if (d->parts[k].number == (int)i + 1)
                found = !strcasecmp(g, d->parts[k].guid) && le(x + 32, 8) * sector == d->parts[k].start && (le(x + 40, 8) - le(x + 32, 8) + 1) * sector == d->parts[k].length;
        ok = found;
    }
    free(e);
    return ok && used == d->n;
}
/* The partitions that the kernel shows. dir: the /sys folder of the disk. name gets the device of partition want. */
static bool same_kernel_parts(const char *dir, const LxAdminDisk *d, int want, char *name, size_t cap) {
    DIR *f = opendir(dir);
    int found = 0;
    bool ok = f != NULL;
    for (struct dirent *e; ok && (e = readdir(f)) != NULL; ) {
        char sub[PATH_MAX + 300];
        if (e->d_name[0] == '.') continue;
        snprintf(sub, sizeof sub, "%s/%.255s", dir, e->d_name);
        uint64_t n = number_in(sub, "partition");
        if (n == UINT64_MAX) continue;
        uint64_t start = number_in(sub, "start") * 512, length = number_in(sub, "size") * 512;
        bool known = false;
        for (int k = 0; k < d->n; k++)
            if ((uint64_t)d->parts[k].number == n && d->parts[k].start == start && d->parts[k].length == length) known = true;
        if (known) {
            found++;
            if ((int)n == want) snprintf(name, cap, "%.60s", e->d_name);
        } else ok = !strcmp(d->style, "mbr") && n <= 4 && length <= 1024;       /* the extended partition: the kernel shows 1 KB */
    }
    if (f) closedir(f);
    return ok && found == d->n;
}
/* Opens a disk of the job and compares it. -1: the error is sent. dir gets its /sys folder. */
static int open_disk(Host *h, const LxAdminDisk *d, bool write, char *dir, size_t cap) {
    struct stat st;
    uint64_t size = 0;
    int sector = 512, fd = open(d->path, (write ? O_RDWR : O_RDONLY) | O_CLOEXEC | O_NOFOLLOW);
    char b[8];
    if (fd < 0) { bad(h, errno == EACCES || errno == EPERM ? "denied" : errno == EBUSY ? "busy" : "identity", "The disk cannot be opened."); return -1; }
    bool ok = fstat(fd, &st) == 0 && S_ISBLK(st.st_mode) && lx_sys_dir(st.st_rdev, dir, cap) && !lx_sys_text(st.st_rdev, "partition", b, sizeof b);
    ok = ok && !ioctl(fd, BLKGETSIZE64, &size) && !ioctl(fd, BLKSSZGET, &sector) && size == d->size && number_in(dir, "size") * 512 == d->size;
    ok = ok && lx_sys_serial_is(st.st_rdev, d->serial) && (!d->seq || number_in(dir, "diskseq") == d->seq);
    ok = ok && (d->serial[0] || d->guid[0]) && same_kernel_parts(dir, d, 0, NULL, 0);
    if (ok && !strcmp(d->style, "gpt")) ok = same_gpt(fd, (uint32_t)sector, d);
    if (!ok) { bad(h, "identity", "The disk is not the disk of the plan."); close(fd); return -1; }
    if (write) {
        LxDevs sys;
        lx_system_devs(&sys);
        ok = !lx_devs_has(&sys, st.st_rdev) && !(sys.unknown && !sys.n);
        if (!ok) { bad(h, "locked", "The running system uses this disk."); close(fd); return -1; }
    }
    return fd;
}
/* The device of one partition of an open disk, "/dev/sdb1". It must be free: nobody has it mounted or in use. */
static bool part_path(Host *h, const char *dir, const LxAdminDisk *d, int number, bool write, char *out, size_t cap) {
    char name[64] = "", sub[PATH_MAX + 80], b[32];
    struct stat st;
    if (d->n == 0 && number == 0) snprintf(out, cap, "%s", d->path);            /* a file system on the full disk */
    else {
        if (!same_kernel_parts(dir, d, number, name, sizeof name) || !name[0]) return bad(h, "identity", "The partition is not the partition of the plan.");
        snprintf(out, cap, "/dev/%s", name);
    }
    int fd = open(out, (write ? O_RDWR : O_RDONLY) | O_EXCL | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return bad(h, errno == EBUSY ? "busy" : "io", errno == EBUSY ? "The partition is in use." : "The partition cannot be opened.");
    bool ok = fstat(fd, &st) == 0 && S_ISBLK(st.st_mode);
    close(fd);
    if (ok && name[0]) {
        unsigned ma = 0, mi = 0;
        snprintf(sub, sizeof sub, "%s/%s/dev", dir, name);
        int s = open(sub, O_RDONLY | O_CLOEXEC);
        ssize_t n = s < 0 ? -1 : read(s, b, sizeof b - 1);
        if (s >= 0) close(s);
        b[n > 0 ? n : 0] = 0;
        ok = sscanf(b, "%u:%u", &ma, &mi) == 2 && st.st_rdev == makedev(ma, mi);
    }
    return ok || bad(h, "identity", "The device of the partition is another one.");
}

/* ---- programs ---- */

static char *const clean_env[] = { "PATH=/usr/sbin:/usr/bin:/sbin:/bin", "LC_ALL=C", "TERM=dumb", "HOME=/", NULL };

/* Runs partclone to its end. in and out: -1 for nothing. A stop ends it with SIGTERM. */
static bool run_partclone(Host *h, char *const *argv, int in, int out) {
    char tool[PATH_MAX], text[8192] = "", tail[400] = "";
    int e[2], st = 0;
    size_t have = 0;
    if (!lx_tool(argv[0], tool, sizeof tool)) return bad(h, "unsupported", "partclone is missing.");
    if (pipe2(e, O_CLOEXEC)) return bad(h, "engine", "There are not sufficient resources.");
    PxSpawn s = { .exe = tool, .argv = argv, .envp = clean_env, .in = in, .out = out, .err = e[1], .keep = { -1, -1, -1, -1 }, .with_us = true, .tty = -1 };
    pid_t pid = px_spawn(&s);
    close(e[1]);
    if (pid < 0) { close(e[0]); return bad(h, "engine", "partclone did not start."); }
    bool asked = false, open_end = true;
    double last = -1;
    while (open_end) {
        struct pollfd p[2] = { { e[0], POLLIN, 0 }, { h->fd, POLLIN, 0 } };
        poll(p, h->stop ? 1 : 2, 200);
        listen_host(h);
        if (h->stop && !asked) { kill(pid, SIGTERM); asked = true; }
        if (!(p[0].revents & (POLLIN | POLLHUP))) continue;
        ssize_t n = read(e[0], text + have, sizeof text - 1 - have);
        if (n <= 0) { open_end = false; continue; }
        have += (size_t)n;
        text[have] = 0;
        double v = lx_partclone_percent(text);
        if (v > last) { say(h, "{\"event\":\"progress\",\"percent\":%.2f}", v); last = v; }
        size_t keep = have > sizeof tail - 1 ? sizeof tail - 1 : have;         /* the end of the text has the error, and a line that is not complete */
        memcpy(tail, text + have - keep, keep);
        tail[keep] = 0;
        if (have > sizeof text / 2) { memcpy(text, tail, keep + 1); have = keep; }
    }
    close(e[0]);
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) { }
    if (h->stop) return false;
    if (WIFEXITED(st) && WEXITSTATUS(st) == 0) return true;
    char m[600];
    for (char *c = tail; *c; c++) if ((unsigned char)*c < ' ') *c = ' ';
    snprintf(m, sizeof m, "%s failed: %s", argv[0], tail);
    return bad(h, "engine", m);
}

static bool write_all(int fd, const void *b, size_t n, off_t at) {
    const char *p = b;
    while (n) {
        ssize_t k = pwrite(fd, p, n, at);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) return false;
        p += k;
        at += k;
        n -= (size_t)k;
    }
    return true;
}
static bool copy_bytes(int from, int to, uint64_t at, uint64_t n) {
    char *b = malloc(65536);
    bool ok = b != NULL;
    while (ok && n) {
        size_t k = n > 65536 ? 65536 : (size_t)n;
        ok = pread(from, b, k, (off_t)at) == (ssize_t)k && write_all(to, b, k, (off_t)at);
        at += k;
        n -= k;
    }
    free(b);
    return ok;
}

/* The partition table of the source on the target, with sfdisk, and the code for the start of a PC with BIOS. */
static bool copy_table(Host *h, int from, int to, const LxAdminJob *j, char *target_dir) {
    char tool[PATH_MAX], *text = NULL, src[PATH_MAX], dst[PATH_MAX];
    snprintf(src, sizeof src, "%s", j->disk.path);
    snprintf(dst, sizeof dst, "%s", j->target.path);
    if (!lx_tool("sfdisk", tool, sizeof tool)) return bad(h, "unsupported", "sfdisk is missing.");
    char *dump[] = { tool, "--dump", src, NULL };
    if (px_run(dump, &text, 60000) || !text) { free(text); return bad(h, "engine", "sfdisk cannot read the partition table."); }
    LxText script = { 0 };
    for (char *save, *line = strtok_r(text, "\n", &save); line; line = strtok_r(NULL, "\n", &save))
        if (strncmp(line, "last-lba:", 9) && strncmp(line, "device:", 7)) lx_put(&script, "%s\n", line);      /* the target has another end */
    free(text);
    int in[2];
    if (script.failed || !script.s || pipe2(in, O_CLOEXEC)) { free(script.s); return bad(h, "engine", "There are not sufficient resources."); }
    char *argv[] = { tool, "--quiet", "--wipe", "always", "--wipe-partitions", "always", dst, NULL };
    PxSpawn s = { .exe = tool, .argv = argv, .envp = clean_env, .in = in[0], .out = -1, .err = -1, .keep = { -1, -1, -1, -1 }, .with_us = true, .tty = -1 };
    int st = -1;
    pid_t pid = px_spawn(&s);
    close(in[0]);
    if (pid > 0) {
        size_t at = 0;
        signal(SIGPIPE, SIG_IGN);
        while (at < script.n) { ssize_t k = write(in[1], script.s + at, script.n - at); if (k <= 0) break; at += (size_t)k; }
    }
    close(in[1]);
    free(script.s);
    if (pid > 0) while (waitpid(pid, &st, 0) < 0 && errno == EINTR) { }
    if (pid <= 0 || !WIFEXITED(st) || WEXITSTATUS(st)) return bad(h, "engine", "sfdisk cannot write the partition table.");
    /* the new partitions must be exactly those of the source */
    LxAdminDisk want = j->disk;
    uint64_t first = want.size;
    want.size = j->target.size;
    for (int i = 0; ; i++) {
        if (same_kernel_parts(target_dir, &want, 0, NULL, 0)) break;
        if (i > 100) return bad(h, "engine", "The kernel does not show the new partitions.");
        plat_sleep(100);
    }
    int sector = 512;
    ioctl(to, BLKSSZGET, &sector);
    if (!strcmp(want.style, "gpt") && !same_gpt(to, (uint32_t)sector, &want)) return bad(h, "engine", "The new partition table is not correct.");
    for (int i = 0; i < want.n; i++) if (want.parts[i].start < first) first = want.parts[i].start;
    if (first > MIB) first = MIB;
    bool ok = copy_bytes(from, to, 0, 440) && (strcmp(want.style, "mbr") || first <= 512 || copy_bytes(from, to, 512, first - 512));
    return ok || bad(h, "io", "The start of the target cannot be written.");
}

static uint64_t part_length(const LxAdminDisk *d, int number) {
    for (int i = 0; i < d->n; i++) if (d->parts[i].number == number) return d->parts[i].length;
    return d->size;
}

static bool do_clone(Host *h, const LxAdminJob *j) {
    char sdir[PATH_MAX], tdir[PATH_MAX], src[80], dst[80];
    int from = open_disk(h, &j->disk, false, sdir, sizeof sdir), to = from < 0 ? -1 : open_disk(h, &j->target, true, tdir, sizeof tdir);
    bool ok = from >= 0 && to >= 0;
    /* all of them must be free before the first write */
    for (int i = 0; ok && i < j->disk.n; i++) ok = part_path(h, sdir, &j->disk, j->disk.parts[i].number, false, src, sizeof src);
    if (ok) {
        int x = open(j->target.path, O_RDWR | O_EXCL | O_CLOEXEC | O_NOFOLLOW);
        ok = x >= 0 || bad(h, "busy", "The target is in use.");
        if (x >= 0) close(x);
    }
    if (ok) {
        say(h, "{\"event\":\"step\",\"total\":1}");
        listen_host(h);
        ok = !h->stop && copy_table(h, from, to, j, tdir);
    }
    LxAdminDisk want = j->disk;
    want.size = j->target.size;
    snprintf(want.path, sizeof want.path, "%s", j->target.path);
    for (int i = 0; ok && i < j->disk.n; i++) {
        const LxAdminPart *p = &j->disk.parts[i];
        listen_host(h);
        ok = !h->stop && part_path(h, sdir, &j->disk, p->number, false, src, sizeof src);
        /* udev makes the device of the new partition a moment after the table */
        for (int t = 0; ok && t < 100; t++) {
            char name[64] = "", path[80];
            if (same_kernel_parts(tdir, &want, p->number, name, sizeof name) && (snprintf(path, sizeof path, "/dev/%s", name), access(path, F_OK) == 0)) break;
            plat_sleep(100);
        }
        ok = ok && part_path(h, tdir, &want, p->number, true, dst, sizeof dst);
        if (!ok) break;
        say(h, "{\"event\":\"step\",\"total\":%llu}", (unsigned long long)p->length);
        if (p->swap) {                                 /* only its head with the UUID: the rest has no meaning after a start */
            int a = open(src, O_RDONLY | O_CLOEXEC), b = open(dst, O_WRONLY | O_CLOEXEC);
            ok = a >= 0 && b >= 0 && copy_bytes(a, b, 0, p->length < 65536 ? p->length : 65536) && !fsync(b);
            if (a >= 0) close(a);
            if (b >= 0) close(b);
            if (!ok) bad(h, "io", "The swap partition cannot be written.");
            continue;
        }
        char tool[32];
        snprintf(tool, sizeof tool, "%s", lx_partclone_for(p->fs, false));
        char *raw[] = { tool, "-s", src, "-o", dst, "-L", "/dev/null", "-F", NULL };
        char *fs[] = { tool, "-b", "-s", src, "-o", dst, "-L", "/dev/null", NULL };
        ok = run_partclone(h, strcmp(tool, "partclone.dd") ? fs : raw, -1, -1);
    }
    if (ok && fsync(to)) ok = bad(h, "io", "The target reports an error.");
    if (from >= 0) close(from);
    if (to >= 0) close(to);
    return ok;
}
static bool do_backup(Host *h, const LxAdminJob *j, int file) {
    char dir[PATH_MAX], src[80], tool[32] = "";
    struct stat st;
    int flags = file < 0 ? -1 : fcntl(file, F_GETFL);
    if (file < 0 || fstat(file, &st) || !S_ISREG(st.st_mode) || (flags & O_ACCMODE) == O_RDONLY) return bad(h, "protocol", "The image file is missing.");
    int fd = open_disk(h, &j->disk, false, dir, sizeof dir);
    bool ok = fd >= 0 && part_path(h, dir, &j->disk, j->part, false, src, sizeof src);
    if (ok) {
        const char *fs = "";
        for (int i = 0; i < j->disk.n; i++) if (j->disk.parts[i].number == j->part) fs = j->disk.parts[i].fs;
        snprintf(tool, sizeof tool, "%s", lx_partclone_for(fs, true));
        say(h, "{\"event\":\"step\",\"total\":%llu}", (unsigned long long)part_length(&j->disk, j->part));
        char *argv[] = { tool, "-c", "-s", src, "-o", "-", "-L", "/dev/null", NULL };
        ok = run_partclone(h, argv, -1, file);
    }
    if (fd >= 0) close(fd);
    return ok;
}
static bool do_restore(Host *h, const LxAdminJob *j, int file) {
    char dir[PATH_MAX], dst[80];
    struct stat st;
    LxImage head;
    if (file < 0 || fstat(file, &st) || !S_ISREG(st.st_mode) || !lx_image_head(file, &head)) return bad(h, "protocol", "The image file is missing.");
    if (head.device_size > part_length(&j->disk, j->part)) return bad(h, "check", "The partition is smaller than the one in the image.");
    int fd = open_disk(h, &j->disk, true, dir, sizeof dir);
    bool ok = fd >= 0 && part_path(h, dir, &j->disk, j->part, true, dst, sizeof dst);
    if (ok) {
        say(h, "{\"event\":\"step\",\"total\":%llu}", (unsigned long long)head.used_blocks * head.block);
        char *argv[] = { "partclone.restore", "-s", "-", "-o", dst, "-L", "/dev/null", NULL };
        ok = run_partclone(h, argv, file, -1);
        if (ok && fsync(fd)) ok = bad(h, "io", "The disk reports an error.");
    }
    if (fd >= 0) close(fd);
    return ok;
}

int lx_disks_admin(const char *socket_path) {
    wchar_t *name = px_wide(socket_path);
    PlatFile *f = name ? plat_admin_pipe_open(name, true) : NULL;
    free(name);
    if (!f) return PLAT_ERR_ACCESS_DENIED;
    Host h = { .fd = f->fd };
    size_t n = 0, cap = 256 * 1024;
    char *line = malloc(cap);
    int file = -1;
    bool whole = false;
    while (line && !whole && n + 1 < cap) {
        union { struct cmsghdr h; char b[CMSG_SPACE(4 * sizeof(int))]; } ctl;
        struct iovec io = { line + n, cap - 1 - n };
        struct msghdr m = { .msg_iov = &io, .msg_iovlen = 1, .msg_control = ctl.b, .msg_controllen = sizeof ctl.b };
        ssize_t k = recvmsg(h.fd, &m, MSG_CMSG_CLOEXEC);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) break;
        for (struct cmsghdr *c = CMSG_FIRSTHDR(&m); c; c = CMSG_NXTHDR(&m, c)) {
            if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS) continue;
            int count = (int)((c->cmsg_len - CMSG_LEN(0)) / sizeof(int));
            for (int i = 0; i < count; i++) {
                int fd;
                memcpy(&fd, CMSG_DATA(c) + (size_t)i * sizeof fd, sizeof fd);
                if (file < 0) file = fd;
                else close(fd);
            }
        }
        n += (size_t)k;
        line[n] = 0;
        char *nl = strchr(line, '\n');
        if (nl) { *nl = 0; whole = true; }
    }
    LxAdminJob j;
    bool ok = false;
    if (!whole || !lx_admin_job_read(line, &j)) bad(&h, "protocol", "The job is not valid.");
    else {
        ok = !strcmp(j.op, "clone") ? do_clone(&h, &j) : !strcmp(j.op, "backup") ? do_backup(&h, &j, file) : do_restore(&h, &j, file);
        lx_admin_job_free(&j);
        if (ok) say(&h, "{\"event\":\"done\"}");
        else if (h.stop && !h.failed) say(&h, "{\"event\":\"stopped\"}");
    }
    free(line);
    if (file >= 0) close(file);
    shutdown(h.fd, SHUT_WR);
    plat_file_close(f);
    return ok ? 0 : PLAT_ERR_GEN_FAILURE;
}
