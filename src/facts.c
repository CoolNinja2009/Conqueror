/* facts.c: see facts.h. */
#include "facts.h"
#include "addr.h"
#include "cardfacts.h"
#include "doc_preview.h"
#include "media.h"
#include "pics.h"
#include "quick.h"
#include "util.h"
#include "plat/plat.h"
#include "plat/plat_quick.h"
#include "plat/plat_sync.h"
#include "plat/plat_time.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DOT "  \xC2\xB7  "
#define TIMES "\xC3\x97"
#define TEXT_READ_MAX (16u << 20)      /* a larger text has no count of lines */
#define READ_TIMEOUT_MS 10000

/* ---- rows ---- */

static void add(Facts *f, const char *label, const char *value, const char *brief) {
    if (f->n == FACTS_MAX || !value || !value[0]) return;
    Fact *r = &f->row[f->n++];
    r->label = label;
    snprintf(r->value, sizeof r->value, "%s", value);
    size_t n = brief ? strlen(brief) : 0;
    if (n && n < sizeof r->brief) memcpy(r->brief, brief, n + 1);   /* a brief form that does not fit stays out */
    else r->brief[0] = 0;
}

static void number(char *out, size_t cap, uint64_t v) {
    char d[24];
    int k = snprintf(d, sizeof d, "%llu", (unsigned long long)v);
    size_t o = 0;
    for (int i = 0; i < k && o + 2 < cap; i++) {
        if (i && (k - i) % 3 == 0) out[o++] = ',';
        out[o++] = d[i];
    }
    out[o] = 0;
}

static void add_count(Facts *f, const char *label, uint64_t v, const char *one, const char *many) {
    char num[32], brief[64];
    if (!v) return;
    number(num, sizeof num, v);
    snprintf(brief, sizeof brief, "%s %s", num, v == 1 ? one : many);
    add(f, label, num, brief);
}

void facts_line(const Facts *f, char *out, int cap) {
    int k = 0;
    out[0] = 0;
    for (int i = 0; f && i < f->n; i++) {
        if (!f->row[i].brief[0]) continue;
        int need = (int)strlen(f->row[i].brief) + (k ? (int)sizeof DOT - 1 : 0);
        if (k + need >= cap) return;
        k += snprintf(out + k, (size_t)(cap - k), "%s%s", k ? DOT : "", f->row[i].brief);
    }
}

/* ---- documents ---- */

static bool near_to(float a, float b) { return fabsf(a - b) <= 2.5f; }

static void add_paper(Facts *f, float w, float h) {
    static const struct { const char *name; float w, h; bool inch; } known[] = {
        { "A3", 841.9f, 1190.6f, false }, { "A4", 595.3f, 841.9f, false }, { "A5", 419.5f, 595.3f, false },
        { "Letter", 612, 792, true }, { "Legal", 612, 1008, true }, { "Tabloid", 792, 1224, true } };
    if (!(w > 0 && h > 0 && w < 1000000 && h < 1000000)) return;
    const char *name = "", *turn = "";
    bool inch = false;
    for (size_t i = 0; i < sizeof known / sizeof *known; i++) {
        bool up = near_to(w, known[i].w) && near_to(h, known[i].h), side = near_to(h, known[i].w) && near_to(w, known[i].h);
        if (up || side) { name = known[i].name; inch = known[i].inch; turn = side ? " landscape" : ""; break; }
    }
    char v[96];
    if (inch) snprintf(v, sizeof v, "%s%s, %.3g " TIMES " %.3g in", name, turn, w / 72, h / 72);
    else snprintf(v, sizeof v, "%s%s%s%.0f " TIMES " %.0f mm", name, turn, name[0] ? ", " : "", w * 25.4f / 72, h * 25.4f / 72);
    add(f, "Page size", v, NULL);
}

void facts_of_doc(const DocFacts *d, Facts *out) {
    memset(out, 0, sizeof *out);
    if (d->secret) add(out, "Password", "Needed to open this document", "Password needed");
    add_count(out, "Pages", d->pages, "page", "pages");
    add_count(out, "Slides", d->slides, "slide", "slides");
    add_count(out, "Sheets", d->sheets, "sheet", "sheets");
    add_count(out, "Words", d->words, "word", "words");
    add_paper(out, d->width, d->height);
    add(out, "Title", d->title, NULL);
    add(out, "Author", d->author, NULL);
}

/* ---- properties ---- */

static bool text_of(FactsProp get, void *ctx, const char *name, char *out, int cap) {
    out[0] = 0;
    get(ctx, name, out, cap);              /* false with a value: only the start of a long text fits */
    for (char *p = out; *p; p++) if ((unsigned char)*p < 32) *p = ' ';
    size_t n = strlen(out), s = strspn(out, " ");
    while (n > s && out[n - 1] == ' ') n--;
    memmove(out, out + s, n - s);
    out[n - s] = 0;
    return out[0] != 0;
}

static double number_of(FactsProp get, void *ctx, const char *name) {
    char v[64];
    if (!text_of(get, ctx, name, v, sizeof v)) return 0;
    for (char *p = v; *p; p++) if (*p == ',') *p = '.';     /* the decimal sign of some systems */
    double d = strtod(v, NULL);
    return isfinite(d) && d > 0 ? d : 0;
}

static void add_text(Facts *f, const char *label, FactsProp get, void *ctx, const char *name) {
    char v[256];
    if (text_of(get, ctx, name, v, sizeof v)) add(f, label, v, NULL);
}

static void add_size(Facts *f, int w, int h) {
    char v[96], brief[64];
    if (w <= 0 || h <= 0) return;
    snprintf(brief, sizeof brief, "%d " TIMES " %d", w, h);
    double mp = (double)w * h / 1e6;
    if (mp >= 1) snprintf(v, sizeof v, "%s, %.*f megapixels", brief, mp < 10 ? 1 : 0, mp);
    else snprintf(v, sizeof v, "%s", brief);
    add(f, "Dimensions", v, brief);
}

void facts_of_image(Facts *f, int w, int h, FactsProp get, void *ctx) {
    char v[256], make[96], model[96];
    add_size(f, w, h);
    PlatDate d = { 0 };
    uint64_t ft;
    if (text_of(get, ctx, "System.Photo.DateTaken", v, sizeof v) &&
        sscanf(v, "%d-%d-%d %d:%d:%d", &d.year, &d.month, &d.day, &d.hour, &d.minute, &d.second) == 6 &&
        plat_time_from_local(&d, &ft)) {
        fmt_time(v, sizeof v, ft);
        add(f, "Date taken", v, NULL);
    }
    text_of(get, ctx, "System.Photo.CameraManufacturer", make, sizeof make);
    if (text_of(get, ctx, "System.Photo.CameraModel", model, sizeof model)) {
        size_t first = strcspn(make, " ");       /* "NIKON CORPORATION" and "NIKON D750" */
        if (make[0] && _strnicmp(make, model, first)) snprintf(v, sizeof v, "%s %s", make, model);
        else snprintf(v, sizeof v, "%s", model);
        add(f, "Camera", v, v);
    }
    add_text(f, "Lens", get, ctx, "System.Photo.LensModel");
    double s = number_of(get, ctx, "System.Photo.ExposureTime"), stop = number_of(get, ctx, "System.Photo.FNumber");
    double iso = number_of(get, ctx, "System.Photo.ISOSpeed"), mm = number_of(get, ctx, "System.Photo.FocalLength");
    char part[4][32] = { "", "", "", "" };
    if (s >= 0.3) snprintf(part[0], sizeof part[0], "%.3g s", s);
    else if (s > 0) snprintf(part[0], sizeof part[0], "1/%.0f s", 1 / s);
    if (stop > 0) snprintf(part[1], sizeof part[1], "f/%.2g", stop);
    if (iso > 0) snprintf(part[2], sizeof part[2], "ISO %.0f", iso);
    if (mm > 0) snprintf(part[3], sizeof part[3], "%.0f mm", mm);
    v[0] = 0;
    for (int i = 0, k = 0; i < 4; i++)
        if (part[i][0]) k += snprintf(v + k, sizeof v - (size_t)k, "%s%s", k ? ", " : "", part[i]);
    add(f, "Exposure", v, NULL);
}

static void add_length(Facts *f, int64_t ms, FactsProp get, void *ctx) {
    double ticks = number_of(get, ctx, "System.Media.Duration");       /* in 100 ns */
    if (ticks > 0) ms = (int64_t)(ticks / 10000);
    if (ms <= 0) return;
    char v[32];
    int64_t s = (ms + 500) / 1000;
    if (s >= 3600) snprintf(v, sizeof v, "%lld:%02d:%02d", (long long)(s / 3600), (int)(s / 60 % 60), (int)(s % 60));
    else snprintf(v, sizeof v, "%d:%02d", (int)(s / 60), (int)(s % 60));
    add(f, "Length", v, v);
}

static void rate(char *out, size_t cap, double bits) {
    if (bits >= 1e6) snprintf(out, cap, "%.1f Mbps", bits / 1e6);
    else snprintf(out, cap, "%.0f kbps", bits / 1000);
}

/* A FourCC as the name that people use, or its letters. */
static void codec(char *out, size_t cap, uint32_t c) {
    static const struct { const char *code, *name; } known[] = {
        { "h264", "H.264" }, { "avc1", "H.264" }, { "hevc", "H.265" }, { "hvc1", "H.265" }, { "hev1", "H.265" },
        { "av01", "AV1" }, { "vp90", "VP9" }, { "vp09", "VP9" }, { "vp80", "VP8" }, { "mp4v", "MPEG-4" }, { "wmv3", "WMV 9" } };
    char s[5] = { (char)c, (char)(c >> 8), (char)(c >> 16), (char)(c >> 24), 0 };
    out[0] = 0;
    for (int i = 0; i < 4; i++) if (s[i] < 32 || s[i] > 126) return;
    for (size_t i = 0; i < sizeof known / sizeof *known; i++)
        if (!_stricmp(s, known[i].code)) { snprintf(out, cap, "%s", known[i].name); return; }
    snprintf(out, cap, "%s", s);
}

void facts_of_video(Facts *f, int64_t ms, FactsProp get, void *ctx) {
    char v[64];
    add_length(f, ms, get, ctx);
    int w = (int)number_of(get, ctx, "System.Video.FrameWidth"), h = (int)number_of(get, ctx, "System.Video.FrameHeight");
    if (w > 0 && h > 0) {
        snprintf(v, sizeof v, "%d " TIMES " %d", w, h);
        add(f, "Dimensions", v, v);
    }
    double fps = number_of(get, ctx, "System.Video.FrameRate") / 1000;
    if (fps > 0) {
        snprintf(v, sizeof v, "%.4g fps", fps);
        add(f, "Frame rate", v, v);
    }
    codec(v, sizeof v, (uint32_t)number_of(get, ctx, "System.Video.FourCC"));
    add(f, "Video format", v, v);
    double bits = number_of(get, ctx, "System.Video.TotalBitrate");
    if (bits > 0) {
        rate(v, sizeof v, bits);
        add(f, "Bit rate", v, NULL);
    }
}

void facts_of_sound(Facts *f, int64_t ms, FactsProp get, void *ctx) {
    char v[128] = "", brief[32] = "";
    add_text(f, "Title", get, ctx, "System.Title");
    add_text(f, "Artist", get, ctx, "System.Music.Artist");
    add_text(f, "Album", get, ctx, "System.Music.AlbumTitle");
    add_text(f, "Year", get, ctx, "System.Media.Year");
    add_text(f, "Genre", get, ctx, "System.Music.Genre");
    add_length(f, ms, get, ctx);
    double bits = number_of(get, ctx, "System.Audio.EncodingBitrate"), hz = number_of(get, ctx, "System.Audio.SampleRate");
    int ch = (int)number_of(get, ctx, "System.Audio.ChannelCount"), k = 0;
    if (bits > 0) {
        rate(brief, sizeof brief, bits);
        k += snprintf(v, sizeof v, "%s", brief);
    }
    if (hz > 0) k += snprintf(v + k, sizeof v - (size_t)k, "%s%.4g kHz", k ? ", " : "", hz / 1000);
    if (ch == 1 || ch == 2) snprintf(v + k, sizeof v - (size_t)k, "%s%s", k ? ", " : "", ch == 1 ? "mono" : "stereo");
    else if (ch > 2) snprintf(v + k, sizeof v - (size_t)k, "%s%d channels", k ? ", " : "", ch);
    add(f, "Sound", v, brief);
}

/* ---- text ---- */

void facts_count_text(const uint8_t *b, size_t n, uint64_t *lines, uint64_t *words) {
    size_t i = 0, step = 1, low = 0;
    if (n >= 2 && ((b[0] == 0xFF && b[1] == 0xFE) || (b[0] == 0xFE && b[1] == 0xFF))) { low = b[0] == 0xFE; step = i = 2; }
    else if (n >= 3 && b[0] == 0xEF && b[1] == 0xBB && b[2] == 0xBF) i = 3;
    *lines = *words = 0;
    bool word = false, open = false;
    for (; i + step <= n; i += step) {
        unsigned c = step == 1 ? b[i] : b[i + low] | (unsigned)b[i + 1 - low] << 8;
        open = c != '\n';
        if (!open) ++*lines;
        bool space = c <= ' ';
        if (!space && !word) ++*words;
        word = !space;
    }
    if (open) ++*lines;
}

static void read_text(Facts *f, const wchar_t *path, uint64_t size, bool prose) {
    if (!size || size > TEXT_READ_MAX) return;
    PlatFile *file = plat_file_open(path, PLAT_OPEN_READ | PLAT_SHARE_ALL | PLAT_OPEN_SEQUENTIAL);
    uint8_t *b = file ? malloc((size_t)size) : NULL;
    uint32_t n = 0, got;
    while (b && n < size && plat_file_read(file, b + n, (uint32_t)size - n, &got) && got) n += got;
    if (file) plat_file_close(file);
    if (b && n && quick_looks_text(b, n)) {
        uint64_t lines, words;
        facts_count_text(b, n, &lines, &words);
        add_count(f, "Lines", lines, "line", "lines");
        char v[32];
        number(v, sizeof v, words);
        if (prose && words) add(f, "Words", v, NULL);
    }
    free(b);
}

/* ---- one file ---- */

static bool is_one(const wchar_t *ext, const wchar_t *const *list) {
    for (; *list; list++) if (!_wcsicmp(ext, *list)) return true;
    return false;
}

static bool from_props(void *ctx, const char *name, char *out, int cap) { return ctx && plat_props_get(ctx, name, out, cap); }

void facts_read(const wchar_t *path, uint64_t size, uint32_t attrs, Facts *out) {
    static const wchar_t *const programs[] = { L"exe", L"dll", L"sys", L"ocx", L"scr", NULL };
    static const wchar_t *const office[] = { L"doc", L"dot", L"xls", L"xlt", L"ppt", L"pps", NULL };   /* the old formats */
    static const wchar_t *const prose[] = { L"txt", L"md", L"markdown", NULL };
    memset(out, 0, sizeof *out);
    PlatFileInfo fi;
    if (plat_path_info(path, false, &fi)) out->created = fi.created;
    if (attrs & (PLAT_ATTR_DIRECTORY | PLAT_ATTR_OFFLINE | PLAT_ATTR_RECALL_ON_OPEN | PLAT_ATTR_RECALL_ON_DATA_ACCESS)) return;
    const wchar_t *leaf = path_leaf(path), *ext = wcsrchr(leaf, L'.');
    ext = ext ? ext + 1 : L"";
    QkKind kind = quick_kind(path, false);
    if (kind == QK_TEXT) { read_text(out, path, size, is_one(ext, prose)); return; }
    char ext8[16];
    u8_from_w(ext8, sizeof ext8, ext, -1);
    if (card_kind(ext8) == CARD_ARCHIVE && _stricmp(ext8, "epub")) {
        CardFacts c;
        char v[64], brief[64];
        if (!card_read_archive(path, &c) || c.more) return;
        add_count(out, "Files", (uint64_t)c.files, "file", "files");
        if (!c.sized) return;
        fmt_size(v, sizeof v, c.bytes);
        snprintf(brief, sizeof brief, "%s extracted", v);
        add(out, "Size when extracted", v, brief);
        return;
    }
    bool program = is_one(ext, programs), old = is_one(ext, office), link = !_wcsicmp(ext, L"lnk");
    if (kind != QK_IMAGE && kind != QK_VIDEO && kind != QK_AUDIO && kind != QK_FONT && !program && !old && !link) return;
    PlatProps *p = plat_props_open(path, false);
    if (kind == QK_IMAGE) {
        int w = 0, h = 0;
        if (!plat_image_size(path, &w, &h)) {
            uint8_t head[32];
            uint32_t got = 0;
            PlatFile *file = plat_file_open(path, PLAT_OPEN_READ | PLAT_SHARE_ALL);
            if (!file || !plat_file_read(file, head, sizeof head, &got) || !pics_header_size(head, (int)got, &w, &h)) w = h = 0;
            if (file) plat_file_close(file);
        }
        facts_of_image(out, w, h, from_props, p);
    } else if (kind == QK_VIDEO || kind == QK_AUDIO) {
        char v[64];
        int64_t ms = p && plat_props_get(p, "System.Media.Duration", v, sizeof v) && v[0] ? 0 : media_read_duration(path, false);
        (kind == QK_VIDEO ? facts_of_video : facts_of_sound)(out, ms, from_props, p);
    } else if (kind == QK_FONT) {
        add_text(out, "Font name", from_props, p, "System.Title");
    } else if (program) {
        char v[96], brief[64];
        add_text(out, "Description", from_props, p, "System.FileDescription");
        if (text_of(from_props, p, "System.FileVersion", v, sizeof v)) {
            snprintf(brief, sizeof brief, "Version %.50s", v);
            add(out, "Version", v, brief);
        }
        add_text(out, "Company", from_props, p, "System.Company");
    } else if (link) {
        add_text(out, "Target", from_props, p, "System.Link.TargetParsingPath");
    } else {
        DocFacts d = { 0 };
        uint64_t created = out->created;
        d.pages = (uint32_t)number_of(from_props, p, "System.Document.PageCount");
        d.slides = (uint32_t)number_of(from_props, p, "System.Document.SlideCount");
        d.words = (uint32_t)number_of(from_props, p, "System.Document.WordCount");
        text_of(from_props, p, "System.Title", d.title, sizeof d.title);
        text_of(from_props, p, "System.Author", d.author, sizeof d.author);
        facts_of_doc(&d, out);
        out->created = created;
    }
    if (p) plat_props_close(p);
}

/* ---- the worker ---- */

typedef struct Job {
    wchar_t *path;
    uint64_t size, mtime, turn;
    uint32_t attrs;
    Facts facts;
} Job;

static struct {
    PlatLock lock;
    Job *done;                             /* under the lock: a result that the UI thread did not take yet */
    uint64_t turn;                         /* under the lock: the job that counts. A job that took too long has an old turn. */
    void (*wake)(void);
    /* the UI thread */
    Job *busy;                             /* a copy of the key of the job that runs */
    uint64_t started;
    Job *kept[12];
    int next;
} F = { .lock = PLAT_LOCK_INIT };

void facts_set_wake(void (*wake)(void)) { F.wake = wake; }

static void job_free(Job *j) {
    if (j) free(j->path);
    free(j);
}

static Job *job_new(const wchar_t *path, uint64_t size, uint64_t mtime, uint32_t attrs, uint64_t turn) {
    Job *j = calloc(1, sizeof *j);
    if (!j || !(j->path = w_dup(path))) { free(j); return NULL; }
    j->size = size;
    j->mtime = mtime;
    j->attrs = attrs;
    j->turn = turn;
    return j;
}

static unsigned run(void *arg) {
    Job *j = arg;
    bool os = plat_thread_os_begin(PLAT_APARTMENT_SINGLE);
    facts_read(j->path, j->size, j->attrs, &j->facts);
    if (os) plat_thread_os_end();
    plat_lock(&F.lock);
    bool good = j->turn == F.turn;
    if (good) F.done = j;
    plat_unlock(&F.lock);
    if (!good) job_free(j);
    else if (F.wake) F.wake();
    return 0;
}

static void keep(Job *j) {
    job_free(F.kept[F.next]);
    F.kept[F.next] = j;
    F.next = (F.next + 1) % (int)(sizeof F.kept / sizeof *F.kept);
}

const Facts *facts_get(const wchar_t *path, uint64_t size, uint64_t mtime, uint32_t attrs) {
    if (!path || !path[0]) return NULL;
    plat_lock(&F.lock);
    Job *j = F.done;
    F.done = NULL;
    bool late = !j && F.busy && plat_ticks_ms() - F.started > READ_TIMEOUT_MS;
    if (late) F.turn++;
    plat_unlock(&F.lock);
    if (j) {
        keep(j);
        job_free(F.busy);
        F.busy = NULL;
    } else if (late) {                     /* no facts for this file, and a new worker for the next one */
        keep(F.busy);
        F.busy = NULL;
    }
    for (size_t i = 0; i < sizeof F.kept / sizeof *F.kept; i++) {
        const Job *k = F.kept[i];
        if (k && k->size == size && k->mtime == mtime && k->attrs == attrs && !wcscmp(k->path, path)) return &k->facts;
    }
    if (F.busy) return NULL;
    plat_lock(&F.lock);
    uint64_t turn = ++F.turn;
    plat_unlock(&F.lock);
    Job *job = job_new(path, size, mtime, attrs, turn);
    F.busy = job_new(path, size, mtime, attrs, turn);
    F.started = plat_ticks_ms();
    if (!job || !F.busy || !plat_thread_detach(run, job)) {
        job_free(job);
        job_free(F.busy);
        F.busy = NULL;
    }
    return NULL;
}
