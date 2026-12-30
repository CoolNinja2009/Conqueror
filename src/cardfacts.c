/* cardfacts.c: see cardfacts.h. */
#include "cardfacts.h"
#include "plat/plat.h"
#include "plat/plat_fsinfo.h"
#include "plat/plat_media.h"
#include "util.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SLOTS 128
#define ZIP_DIR_MAX (4 * 1024 * 1024)

CardKind card_kind(const char *ext) {
    static const char *const sound[] = { "wav", "mp3", "flac", "m4a", "aac", "wma", "ogg", "opus", "aif", "aiff" };
    static const char *const archive[] = { "zip", "tar", "jar", "apk", "cbz", "epub" };
    for (size_t i = 0; i < sizeof sound / sizeof *sound; i++) if (!_stricmp(ext, sound[i])) return CARD_SOUND;
    for (size_t i = 0; i < sizeof archive / sizeof *archive; i++) if (!_stricmp(ext, archive[i])) return CARD_ARCHIVE;
    return CARD_NOTHING;
}

/* ---- archives ---- */

static uint32_t le32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint32_t le16(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8; }

/* Counts an entry and keeps the first names of the top level: "src/a.c" gives "src". */
static void add_name(CardFacts *f, const char *name, size_t len) {
    f->count++;
    while (len && (plat_is_sep(name[0]) || (name[0] == '.' && len > 1 && plat_is_sep(name[1])))) name++, len--;   /* "./src/a.c" too */
    size_t n = 0;
    while (n < len && !plat_is_sep(name[n])) n++;
    if (!n || (n == 1 && name[0] == '.')) return;
    if (n > sizeof f->name[0] - 1) {
        n = sizeof f->name[0] - 1;
        while (n && ((unsigned char)name[n] & 0xC0) == 0x80) n--;      /* not in the middle of a character */
    }
    for (int i = 0; i < f->names; i++) if (!strncmp(f->name[i], name, n) && !f->name[i][n]) return;
    if (f->names == CARD_NAMES) return;
    for (size_t i = 0; i < n; i++) f->name[f->names][i] = (unsigned char)name[i] < 32 ? '?' : name[i];
    f->name[f->names++][n] = 0;
}

static bool read_zip(PlatFile *file, uint64_t size, CardFacts *f) {
    uint8_t *tail = malloc(65536 + 22);
    size_t n = size < 65536 + 22 ? (size_t)size : 65536 + 22;
    bool ok = false;
    if (tail && n >= 22 && plat_file_seek(file, (int64_t)(size - n), PLAT_SEEK_SET, NULL) && plat_file_read_all(file, tail, n)) {
        size_t at = n - 22;
        while (at && le32(tail + at) != 0x06054B50) at--;
        uint32_t bytes = le32(tail + at + 12), from = le32(tail + at + 16);
        if (le32(tail + at) == 0x06054B50 && bytes && bytes <= ZIP_DIR_MAX && (uint64_t)from + bytes <= size) {
            uint8_t *dir = malloc(bytes);
            if (dir && plat_file_seek(file, from, PLAT_SEEK_SET, NULL) && plat_file_read_all(file, dir, bytes)) {
                size_t p = 0;
                f->sized = true;
                while (p + 46 <= bytes && le32(dir + p) == 0x02014B50) {
                    size_t name = le16(dir + p + 28), skip = 46 + name + le16(dir + p + 30) + le16(dir + p + 32);
                    if (p + 46 + name > bytes) break;
                    add_name(f, (const char *)dir + p + 46, name);
                    uint32_t len = le32(dir + p + 24);
                    if (!name || dir[p + 45 + name] != '/') f->files++;
                    if (len == 0xFFFFFFFF) f->sized = false;       /* ZIP64 has the size in a different place */
                    f->bytes += len;
                    p += skip;
                }
                ok = f->count > 0;
            }
            free(dir);
        }
    }
    free(tail);
    return ok;
}

/* The headers only. A large TAR has its count after 4,000 entries as "at least", so the walk stops there. */
static bool read_tar(PlatFile *file, uint64_t size, CardFacts *f) {
    uint8_t h[512];
    uint64_t at = 0;
    f->sized = true;
    while (at + 512 <= size && f->count < 4000) {
        if (!plat_file_seek(file, (int64_t)at, PLAT_SEEK_SET, NULL) || !plat_file_read_all(file, h, 512)) break;
        if (!h[0]) break;
        uint32_t sum = 0, want = 0;
        for (int i = 0; i < 512; i++) sum += i >= 148 && i < 156 ? ' ' : h[i];
        for (int i = 148; i < 156 && (h[i] == ' ' || (h[i] >= '0' && h[i] < '8')); i++) if (h[i] != ' ') want = want * 8 + (h[i] - '0');
        if (sum != want) return false;
        uint64_t len = 0;
        if (h[124] & 0x80) for (int i = 128; i < 136; i++) len = len << 8 | h[i];   /* 8 GB and more: a binary number */
        else for (int i = 124; i < 136 && (h[i] == ' ' || (h[i] >= '0' && h[i] < '8')); i++) if (h[i] != ' ') len = len * 8 + (h[i] - '0');
        if (h[156] == '0' || h[156] == 0 || h[156] == '5') {
            char name[260];                 /* a long path has its start in the prefix field */
            bool split = !memcmp(h + 257, "ustar", 6) && h[345];
            int k = split ? snprintf(name, sizeof name, "%.155s/%.100s", (const char *)h + 345, (const char *)h) : snprintf(name, sizeof name, "%.100s", (const char *)h);
            add_name(f, name, (size_t)k);
        }
        if (len > size) return false;
        if (h[156] == '0' || h[156] == 0) { f->files++; f->bytes += len; }
        at += 512 + (len + 511) / 512 * 512;
    }
    f->more = f->count >= 4000;
    return f->count > 0;
}

bool card_read_archive(const wchar_t *path, CardFacts *out) {
    memset(out, 0, sizeof *out);
    wchar_t api[4096];
    path_for_api(api, 4096, path);
    PlatFile *f = plat_file_open(api, PLAT_OPEN_READ | PLAT_SHARE_ALL);
    uint64_t size = 0;
    if (f && plat_file_size(f, &size)) {
        out->has = read_zip(f, size, out);
        if (!out->has) { memset(out, 0, sizeof *out); out->has = read_tar(f, size, out); }
    }
    if (f) plat_file_close(f);
    return out->has;
}

/* ---- the worker ---- */

typedef struct Slot {
    wchar_t *path;
    uint64_t mtime, size, used;
    CardKind kind;
    enum { FREE, WAITS, READS, DONE } state;
    CardFacts facts;
} Slot;

static PlatLock lock;                   /* a zeroed lock is ready */
static PlatEvent *work;
static PlatThread *thread;
static bool stop;
static void (*wake)(void);
static Slot slots[SLOTS];
static uint64_t clock_;
static struct { wchar_t root[PLAT_PATH_MAX]; uint64_t wanted; bool ok, first; uint64_t at, rd, wr; float r[DRIVE_POINTS], w[DRIVE_POINTS]; int n; } drive;

void cardfacts_set_wake(void (*fn)(void)) { wake = fn; }

static void sample_drive(void) {        /* the lock is held at the start and at the end */
    uint64_t now = plat_ticks_ms();
    if (!drive.root[0] || now - drive.wanted > 3000 || now - drive.at < 1000) return;
    wchar_t root[PLAT_PATH_MAX];
    wcscpy(root, drive.root);
    plat_unlock(&lock);
    uint64_t rd = 0, wr = 0;
    bool ok = plat_drive_bytes(root, &rd, &wr);
    plat_lock(&lock);
    if (wcscmp(root, drive.root)) return;
    float seconds = (now - drive.at) / 1000.0f;
    drive.ok = ok;
    if (ok && !drive.first && seconds < 5 && rd >= drive.rd && wr >= drive.wr) {
        memmove(drive.r, drive.r + 1, sizeof drive.r - sizeof drive.r[0]);
        memmove(drive.w, drive.w + 1, sizeof drive.w - sizeof drive.w[0]);
        drive.r[DRIVE_POINTS - 1] = (rd - drive.rd) / seconds;
        drive.w[DRIVE_POINTS - 1] = (wr - drive.wr) / seconds;
    }
    drive.first = false;
    drive.rd = rd;
    drive.wr = wr;
    drive.at = now;
    if (wake) wake();
}

static unsigned run(void *arg) {
    (void)arg;
    bool com = plat_thread_os_begin(PLAT_APARTMENT_MULTI);
    plat_thread_priority(NULL, PLAT_PRIORITY_BACKGROUND_BEGIN);
    plat_lock(&lock);
    while (!stop) {
        sample_drive();
        Slot *s = NULL;
        for (int i = 0; i < SLOTS; i++) if (slots[i].state == WAITS && (!s || slots[i].used > s->used)) s = &slots[i];   /* what is on the screen comes first */
        if (!s) {
            bool ticks = drive.root[0] && plat_ticks_ms() - drive.wanted <= 3000;
            plat_unlock(&lock);
            plat_wait(work, ticks ? 250 : PLAT_FOREVER);
            plat_lock(&lock);
            continue;
        }
        s->state = READS;               /* the UI leaves a slot in this state alone */
        plat_unlock(&lock);
        CardFacts f = { 0 };
        if (s->kind == CARD_ARCHIVE) card_read_archive(s->path, &f);
        else f.has = plat_media_loudness(s->path, f.bar, CARD_BARS);
        plat_lock(&lock);
        s->facts = f;
        s->state = DONE;
        if (wake) wake();
    }
    plat_unlock(&lock);
    if (com) plat_thread_os_end();
    return 0;
}

static bool start(void) {
    if (thread) return true;
    if (!work) work = plat_event_new(false, false);
    thread = work ? plat_thread_start(run, NULL) : NULL;
    return thread != NULL;
}

const CardFacts *cardfacts(const wchar_t *path, uint64_t mtime, uint64_t size, CardKind kind) {
    if (kind == CARD_NOTHING || !size || !start()) return NULL;
    const CardFacts *out = NULL;
    bool added = false;
    plat_lock(&lock);
    Slot *old = NULL, *hit = NULL;
    for (int i = 0; i < SLOTS && !hit; i++) {
        Slot *s = &slots[i];
        if (s->state != FREE && s->mtime == mtime && s->size == size && !wcscmp(s->path, path)) hit = s;
        else if (s->state != READS && (!old || s->used < old->used)) old = s;
    }
    if (hit) {
        hit->used = ++clock_;
        if (hit->state == DONE) out = &hit->facts;
    } else if (old) {
        wchar_t *copy = w_dup(path);
        if (copy) {
            free(old->path);
            *old = (Slot){ .path = copy, .mtime = mtime, .size = size, .kind = kind, .state = WAITS, .used = ++clock_ };
            added = true;
        }
    }
    plat_unlock(&lock);
    if (added) plat_event_set(work);
    return out;                         /* only the UI thread replaces a slot, so the pointer is good for this frame */
}

bool drive_speed(const wchar_t *root, float *rd, float *wr) {
    if (wcslen(root) >= PLAT_PATH_MAX || !start()) return false;
    plat_lock(&lock);
    uint64_t now = plat_ticks_ms();
    bool asleep = now - drive.wanted > 3000;
    if (wcscmp(drive.root, root)) {
        memset(&drive, 0, sizeof drive);
        wcscpy(drive.root, root);
        drive.first = true;
    }
    drive.wanted = now;
    bool ok = drive.ok;
    memcpy(rd, drive.r, sizeof drive.r);
    memcpy(wr, drive.w, sizeof drive.w);
    plat_unlock(&lock);
    if (asleep) plat_event_set(work);
    return ok;
}

void cardfacts_stop(void) {
    if (!thread) return;
    plat_lock(&lock);
    stop = true;
    plat_unlock(&lock);
    plat_event_set(work);
    if (plat_thread_join(thread, 3000)) {
        for (int i = 0; i < SLOTS; i++) { free(slots[i].path); slots[i] = (Slot){ 0 }; }
        plat_event_free(work);
        work = NULL;
    }
    plat_thread_free(thread);
    thread = NULL;
}
