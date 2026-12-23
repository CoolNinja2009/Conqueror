/* media.c: the length of a video or a song (plat_media.h). The usual containers are read here, because a process for each file
 * of a folder is slow. ffprobe reads the others. ffmpeg decodes a song for the picture of its wave. */
#include "linux.h"

#include <math.h>

#include "../plat_media.h"

typedef struct In { int fd; int64_t size; } In;
static bool at(const In *f, int64_t pos, void *b, size_t n) { return pos >= 0 && pread(f->fd, b, n, pos) == (ssize_t)n; }
static uint32_t be32(const uint8_t *b) { return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3]; }
static uint32_t le32(const uint8_t *b) { return (uint32_t)b[3] << 24 | (uint32_t)b[2] << 16 | (uint32_t)b[1] << 8 | b[0]; }
static uint64_t be64(const uint8_t *b) { return (uint64_t)be32(b) << 32 | be32(b + 4); }
static int64_t ms_of(double units, double per_second) { return per_second > 0 && units > 0 && units / per_second < 1e7 ? (int64_t)(units / per_second * 1000 + .5) : -1; }

/* MP4, MOV, M4A: moov/mvhd */
static int64_t mp4(const In *f) {
    int64_t pos = 0, end = f->size;
    for (int i = 0; i < 4000 && pos + 8 <= end; i++) {
        uint8_t h[40];
        if (!at(f, pos, h, 8)) return -1;
        int64_t n = be32(h), head = 8;
        if (n == 1) { if (!at(f, pos + 8, h + 8, 8)) return -1; n = (int64_t)be64(h + 8); head = 16; }
        else if (n == 0) n = end - pos;
        if (n < head) return -1;
        if (!memcmp(h + 4, "moov", 4)) { end = pos + n < end ? pos + n : end; pos += head; continue; }
        if (!memcmp(h + 4, "mvhd", 4)) {
            if (!at(f, pos + head, h, 32)) return -1;
            return h[0] == 1 ? ms_of((double)be64(h + 24), be32(h + 20)) : ms_of(be32(h + 16), be32(h + 12));
        }
        pos += n;
    }
    return -1;
}

/* Matroska and WebM: Segment/Info/Duration */
static int vint(const In *f, int64_t pos, bool keep, uint64_t *v) {
    uint8_t b[8];
    if (!at(f, pos, b, 1) || !b[0]) return 0;
    int n = __builtin_clz(b[0]) - 23;
    if (n > 1 && !at(f, pos + 1, b + 1, (size_t)n - 1)) return 0;
    *v = keep ? b[0] : (uint64_t)b[0] & (0xFFu >> n);
    for (int i = 1; i < n; i++) *v = *v << 8 | b[i];
    if (!keep && *v == (1ull << (7 * n)) - 1) *v = UINT64_MAX;      /* the size is not known */
    return n;
}
static int64_t mkv(const In *f) {
    int64_t pos = 0, end = f->size;
    double scale = 1000000, length = -1;
    bool info = false;
    for (int i = 0; i < 20000 && pos < end; i++) {
        uint64_t id, n;
        int a = vint(f, pos, true, &id), b = a ? vint(f, pos + a, false, &n) : 0;
        if (!a || !b) return -1;
        pos += a + b;
        if (id == 0x18538067) continue;                                 /* Segment */
        if (id == 0x1549A966) { info = true; end = pos + (int64_t)n; continue; }
        if (id == 0x1F43B675 && !info) return -1;                       /* a Cluster before the Info */
        if (n == UINT64_MAX || (int64_t)n > f->size - pos) return -1;
        uint8_t v[8];
        if (info && n && n <= 8 && (id == 0x2AD7B1 || id == 0x4489)) {
            if (!at(f, pos, v, (size_t)n)) return -1;
            uint64_t u = 0;
            for (uint64_t k = 0; k < n; k++) u = u << 8 | v[k];
            if (id == 0x2AD7B1) scale = (double)u;
            else if (n == 4) { float x; uint32_t w = (uint32_t)u; memcpy(&x, &w, 4); length = (double)x; }
            else if (n == 8) memcpy(&length, &u, 8);
        }
        pos += (int64_t)n;
    }
    return ms_of(length * scale, 1e9);
}

static int64_t wav(const In *f) {
    uint8_t h[16];
    uint32_t rate = 0;
    for (int64_t pos = 12; at(f, pos, h, 8); ) {
        uint32_t n = le32(h + 4);
        if (!memcmp(h, "fmt ", 4)) { uint8_t t[12]; if (!at(f, pos + 8, t, 12)) return -1; rate = le32(t + 8); }
        if (!memcmp(h, "data", 4)) return ms_of((double)(n < f->size - pos ? (int64_t)n : f->size - pos - 8), rate);
        pos += 8 + (int64_t)n + (n & 1);
    }
    return -1;
}
static int64_t flac(const In *f, int64_t pos) {
    uint8_t h[26];
    if (!at(f, pos, h, 26) || (h[4] & 127)) return -1;
    const uint8_t *s = h + 18;
    uint32_t rate = (uint32_t)s[0] << 12 | (uint32_t)s[1] << 4 | s[2] >> 4;
    return ms_of((double)((uint64_t)(s[3] & 15) << 32 | be32(s + 4)), rate);
}
/* Ogg: the position of the last page. */
static int64_t ogg(const In *f) {
    uint8_t h[64], *b;
    double rate = 0;
    if (!at(f, 0, h, 64)) return -1;
    const uint8_t *p = h + 27 + h[26];
    if (h[26] > 8) return -1;
    if (!memcmp(p, "\1vorbis", 7)) rate = le32(p + 12);
    else if (!memcmp(p, "OpusHead", 8)) rate = 48000;
    else return -1;
    size_t n = f->size < 131072 ? (size_t)f->size : 131072;
    int64_t r = -1;
    if (!(b = malloc(n))) return -1;
    if (at(f, f->size - (int64_t)n, b, n))
        for (size_t i = n - 14; i-- > 0; )
            if (!memcmp(b + i, "OggS", 4) && le32(b + i + 6) != UINT32_MAX) { r = ms_of((double)le32(b + i + 6) + (double)le32(b + i + 10) * 4294967296.0, rate); break; }
    free(b);
    return r;
}
static int64_t mp3(const In *f, int64_t pos) {
    static const short rates[2][16] = { { 0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0 }, { 0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0 } };
    static const int hz[3] = { 44100, 48000, 32000 };
    uint8_t h[4], x[16];
    for (int64_t stop = pos + 65536; pos < stop && at(f, pos, h, 4); pos++) {
        if (h[0] != 0xFF || (h[1] & 0xE0) != 0xE0) continue;
        int v = h[1] >> 3 & 3, layer = h[1] >> 1 & 3, br = h[2] >> 4, sr = h[2] >> 2 & 3;       /* v: 3 MPEG 1, 2 MPEG 2, 0 MPEG 2.5 */
        if (v == 1 || layer != 1 || br == 0 || br == 15 || sr == 3) continue;
        int rate = hz[sr] >> (v == 3 ? 0 : v == 2 ? 1 : 2), kbit = rates[v != 3][br], samples = v == 3 ? 1152 : 576;
        bool mono = h[3] >> 6 == 3;
        uint8_t next[2];
        int64_t len = (int64_t)samples / 8 * kbit * 1000 / rate + (h[2] >> 1 & 1);
        if (!at(f, pos + len, next, 2) || next[0] != 0xFF || (next[1] & 0xE0) != 0xE0) continue;
        int64_t side = pos + 4 + (v == 3 ? (mono ? 17 : 32) : (mono ? 9 : 17));
        if (at(f, side, x, 12) && (!memcmp(x, "Xing", 4) || !memcmp(x, "Info", 4)) && (x[7] & 1)) return ms_of((double)be32(x + 8) * samples, rate);
        if (at(f, pos + 36, x, 4) && !memcmp(x, "VBRI", 4) && at(f, pos + 50, x, 4)) return ms_of((double)be32(x) * samples, rate);
        return ms_of((double)(f->size - pos) * 8, kbit * 1000.0);
    }
    return -1;
}

static int64_t by_ffprobe(const char *path) {
    char prog[PATH_MAX], *o = NULL;
    char *v[] = { prog, (char *)"-v", (char *)"error", (char *)"-show_entries", (char *)"format=duration", (char *)"-of", (char *)"csv=p=0", (char *)"-i", (char *)(uintptr_t)path, NULL };
    int64_t r = -1;
    if (px_find_program("ffprobe", prog, sizeof prog) && px_run(v, &o, 15000) == 0 && o) r = ms_of(strtod(o, NULL), 1);
    free(o);
    return r;
}

int64_t plat_media_duration_ms(const PlatChar *path, bool fast_only) {
    char *p = px_u8(path);
    struct stat st;
    int64_t r = -1;
    In f = { p && !fast_only ? open(p, O_RDONLY | O_CLOEXEC | O_NONBLOCK) : -1, 0 };
    if (f.fd >= 0 && fstat(f.fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 64) {
        uint8_t h[16];
        int64_t skip = 0;
        f.size = st.st_size;
        if (at(&f, 0, h, 16) && !memcmp(h, "ID3", 3)) {
            skip = 10 + ((h[6] & 127) << 21 | (h[7] & 127) << 14 | (h[8] & 127) << 7 | (h[9] & 127));
            if (!at(&f, skip, h, 16)) memset(h, 0, sizeof h);
        }
        if (!memcmp(h + 4, "ftyp", 4) || !memcmp(h + 4, "moov", 4) || !memcmp(h + 4, "mdat", 4) || !memcmp(h + 4, "wide", 4)) r = mp4(&f);
        else if (be32(h) == 0x1A45DFA3) r = mkv(&f);
        else if (!memcmp(h, "RIFF", 4) && !memcmp(h + 8, "WAVE", 4)) r = wav(&f);
        else if (!memcmp(h, "fLaC", 4)) r = flac(&f, skip);
        else if (!memcmp(h, "OggS", 4)) r = ogg(&f);
        else if (skip || (h[0] == 0xFF && (h[1] & 0xE6) == 0xE2)) r = mp3(&f, skip);
        if (r < 0) r = by_ffprobe(p);
    }
    if (f.fd >= 0) close(f.fd);
    free(p);
    return r;
}

/* The first 30 minutes in mono at 4000 samples each second. */
bool plat_media_loudness(const PlatChar *path, uint8_t *out, int n) {
    char prog[PATH_MAX], *p = px_u8(path);
    if (!p || n <= 0 || n > 256 || !px_find_program("ffmpeg", prog, sizeof prog)) { free(p); return false; }
    char *v[] = { prog, (char *)"-v", (char *)"error", (char *)"-nostdin", (char *)"-t", (char *)"1800", (char *)"-i", p, (char *)"-map", (char *)"0:a:0", (char *)"-ac", (char *)"1", (char *)"-ar", (char *)"4000", (char *)"-f", (char *)"s16le", (char *)"-", NULL };
    int o[2];
    size_t used = 0, cap = 1 << 20;
    char *b = malloc(cap);
    double level[256], top = 0;
    if (!b || pipe2(o, O_CLOEXEC)) { free(b); free(p); return false; }
    PxSpawn s = { .argv = v, .in = -1, .out = o[1], .err = -1, .keep = { -1, -1, -1, -1 }, .low_priority = true, .with_us = true, .tty = -1 };
    pid_t pid = px_spawn(&s);
    close(o[1]);
    while (pid > 0) {
        if (used == cap) { char *m = realloc(b, cap * 2); if (!m) break; b = m; cap *= 2; }
        ssize_t r = read(o[0], b + used, cap - used);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        used += (size_t)r;
    }
    close(o[0]);
    if (pid > 0) px_forget(pid);
    free(p);
    size_t count = used / 2, each = count / (size_t)n;
    const int16_t *x = (const int16_t *)(const void *)b;
    for (int i = 0; each && i < n; i++) {
        double sum = 0;
        for (size_t k = 0; k < each; k++) { double y = x[(size_t)i * each + k]; sum += y * y; }
        level[i] = sqrt(sum / (double)each);
        if (level[i] > top) top = level[i];
    }
    for (int i = 0; each && i < n; i++) out[i] = top > 0 ? (uint8_t)(100 * level[i] / top + .5) : 0;
    free(b);
    return each > 0;
}
