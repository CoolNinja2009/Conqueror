/* quick.c: the rules of Quick look, of the metadata editor and of the batch image convert (see quick.h). */
#include "plat/plat_text.h"
#include "quick.h"
#include "arcview.h"
#include "pics.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wctype.h>

/* ---- the kind of a file -------------------------------------------------------------------------------------- */

static const wchar_t *ext_of(const wchar_t *name) {
    const wchar_t *leaf = name;
    for (const wchar_t *p = name; *p; p++)
        if (plat_is_sep(*p)) leaf = p + 1;
    const wchar_t *dot = wcsrchr(leaf, L'.');
    return dot && dot != leaf ? dot + 1 : L"";
}

static bool ext_in(const wchar_t *ext, const wchar_t *const *list) {
    for (int i = 0; list[i]; i++)
        if (_wcsicmp(ext, list[i]) == 0) return true;
    return false;
}

static const wchar_t *const image_exts[] = { L"jpg", L"jpeg", L"jpe", L"jfif", L"png", L"gif", L"webp", L"bmp", L"dib",
                                             L"heic", L"heif", L"avif", L"tif", L"tiff", L"ico", L"jxr", L"wdp", NULL };
static const wchar_t *const video_exts[] = { L"mp4", L"m4v", L"mkv", L"mov", L"webm", L"avi", L"wmv", L"mpg", L"mpeg",
                                             L"ts", L"m2ts", L"mts", L"3gp", L"flv", L"ogv", L"vob", L"divx", L"asf", L"rm", L"rmvb", NULL };
static const wchar_t *const audio_exts[] = { L"mp3", L"wav", L"flac", L"m4a", L"aac", L"ogg", L"oga", L"opus", L"wma",
                                             L"aif", L"aiff", NULL };
static const wchar_t *const font_exts[] = { L"ttf", L"otf", NULL };
static const wchar_t *const text_exts[] = { L"txt", L"md", L"markdown", L"log", L"csv", L"tsv", L"json", L"xml",
                                            L"yml", L"yaml", L"ini", L"cfg", L"conf", L"toml", L"c", L"h", L"cpp",
                                            L"hpp", L"cc", L"cs", L"js", L"mjs", L"ts", L"tsx", L"jsx", L"py", L"rb",
                                            L"go", L"rs", L"java", L"kt", L"sh", L"ps1", L"psm1", L"bat", L"cmd",
                                            L"sql", L"css", L"lua", L"srt", L"diff", L"patch", NULL };

QkKind quick_kind(const wchar_t *name, bool is_dir) {
    if (is_dir) return QK_FOLDER;
    if (!name) return QK_OTHER;
    const wchar_t *x = ext_of(name);
    if (_wcsicmp(x, L"pdf") == 0) return QK_PDF;
    char ext[16];
    pics_ext(name, ext, sizeof ext);
    PicClass pic = pics_class(ext);
    if (ext_in(x, image_exts) || pic == PIC_PLAIN || pic == PIC_RAW || pics_is_book(ext)) return QK_IMAGE;
    if (ext_in(x, video_exts)) return QK_VIDEO;   /* before the text list: .ts is a video here, not TypeScript */
    if (ext_in(x, audio_exts)) return QK_AUDIO;
    if (ext_in(x, font_exts)) return QK_FONT;
    if (arcview_is_archive_name(name)) return QK_ARCHIVE;
    if (pic == PIC_MADE) return QK_IMAGE;   /* not only pictures: also the cover of a book, a 3D model, ... */
    if (ext_in(x, text_exts)) return QK_TEXT;
    return QK_OTHER;
}

bool quick_looks_text(const uint8_t *b, size_t n) {
    if (n == 0) return true;
    if (n >= 3 && b[0] == 0xEF && b[1] == 0xBB && b[2] == 0xBF) return true;
    if (n >= 2 && ((b[0] == 0xFF && b[1] == 0xFE) || (b[0] == 0xFE && b[1] == 0xFF))) return true;
    size_t control = 0;
    for (size_t i = 0; i < n; i++) {
        uint8_t c = b[i];
        if (c == 0) return false;
        if (c < 0x20 && c != '\t' && c != '\n' && c != '\r' && c != '\f' && c != 0x1B) control++;
    }
    return control * 50 <= n;   /* at most 2% */
}

/* ---- metadata fields ------------------------------------------------------------------------------------------ */

static const wchar_t *const meta_image_exts[] = { L"jpg", L"jpeg", L"jpe", L"jfif", L"tif", L"tiff", L"heic", L"heif",
                                                  L"jxr", L"wdp", NULL };
static const wchar_t *const meta_audio_exts[] = { L"mp3", L"flac", L"m4a", L"wma", NULL };

QkKind quick_meta_kind(const wchar_t *name) {
    const wchar_t *x = ext_of(name ? name : L"");
    if (ext_in(x, meta_image_exts)) return QK_IMAGE;
    if (ext_in(x, meta_audio_exts)) return QK_AUDIO;
    return QK_OTHER;
}

static const QkField fields[] = {
    { "title", "Title", "System.Title", QK_T_TEXT, true, true },
    { "artist", "Artist", "System.Music.Artist", QK_T_LIST, false, true },
    { "album", "Album", "System.Music.AlbumTitle", QK_T_TEXT, false, true },
    { "album-artist", "Album artist", "System.Music.AlbumArtist", QK_T_TEXT, false, true },
    { "year", "Year", "System.Media.Year", QK_T_YEAR, false, true },
    { "track", "Track", "System.Music.TrackNumber", QK_T_NUMBER, false, true },
    { "genre", "Genre", "System.Music.Genre", QK_T_LIST, false, true },
    { "keywords", "Keywords", "System.Keywords", QK_T_LIST, true, false },
    { "authors", "Authors", "System.Author", QK_T_LIST, true, false },
    { "copyright", "Copyright", "System.Copyright", QK_T_TEXT, true, false },
    { "rating", "Rating (0 to 5 stars)", "System.Rating", QK_T_RATING, true, true },
    { "date-taken", "Date taken", "System.Photo.DateTaken", QK_T_DATE, true, false },
    { "comment", "Comment", "System.Comment", QK_T_TEXT, true, true },
};
#define NFIELDS ((int)(sizeof fields / sizeof fields[0]))

static bool field_of(const QkField *f, QkKind kind) {
    return kind == QK_OTHER || (kind == QK_IMAGE && f->image) || (kind == QK_AUDIO && f->audio);
}

int quick_fields(QkKind kind, const QkField **out, int cap) {
    int n = 0;
    for (int i = 0; i < NFIELDS; i++)
        if (field_of(&fields[i], kind) && kind != QK_OTHER) {
            if (n < cap && out) out[n] = &fields[i];
            n++;
        }
    return n;
}

const QkField *quick_field_find(const char *name, QkKind kind) {
    if (!name) return NULL;
    for (int i = 0; i < NFIELDS; i++)
        if (_stricmp(fields[i].name, name) == 0 && field_of(&fields[i], kind)) return &fields[i];
    return NULL;
}

const char *const quick_field_words[] = { "title", "artist", "album", "album-artist", "year", "track", "genre",
                                         "keywords", "authors", "copyright", "rating", "date-taken", "comment", NULL };

/* the text without spaces at the start and the end */
static void trimmed(const char *in, char *out, int cap) {
    while (*in == ' ' || *in == '\t') in++;
    int n = (int)strlen(in);
    while (n > 0 && (in[n - 1] == ' ' || in[n - 1] == '\t' || in[n - 1] == '\r' || in[n - 1] == '\n')) n--;
    if (n >= cap) n = cap - 1;
    memcpy(out, in, (size_t)n);
    out[n] = 0;
}

static bool all_digits(const char *s, int n) {
    if (n <= 0) return false;
    for (int i = 0; i < n; i++)
        if (!isdigit((unsigned char)s[i])) return false;
    return true;
}

static int days_in(int y, int m) {
    static const int d[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if (m == 2 && ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0)) return 29;
    return d[m - 1];
}

/* "YYYY-MM-DD", "YYYY:MM:DD" (as in EXIF), with " HH:MM" or " HH:MM:SS" or "THH:MM:SS" */
static bool parse_date(const char *s, char *out, int cap) {
    int n = (int)strlen(s);
    if (n != 10 && n != 16 && n != 19) return false;
    if (!all_digits(s, 4) || (s[4] != '-' && s[4] != ':') || !all_digits(s + 5, 2) || s[7] != s[4] ||
        !all_digits(s + 8, 2))
        return false;
    int y = atoi(s), mo = atoi(s + 5), d = atoi(s + 8), h = 0, mi = 0, sec = 0;
    if (n >= 16) {
        if ((s[10] != ' ' && s[10] != 'T') || !all_digits(s + 11, 2) || s[13] != ':' || !all_digits(s + 14, 2))
            return false;
        h = atoi(s + 11);
        mi = atoi(s + 14);
    }
    if (n == 19) {
        if (s[16] != ':' || !all_digits(s + 17, 2)) return false;
        sec = atoi(s + 17);
    }
    if (y < 1601 || y > 9999 || mo < 1 || mo > 12 || d < 1 || d > days_in(y, mo) || h > 23 || mi > 59 || sec > 59)
        return false;
    snprintf(out, (size_t)cap, "%04d-%02d-%02d %02d:%02d:%02d", y, mo, d, h, mi, sec);
    return true;
}

bool quick_field_value(const QkField *f, const char *in, char *out, int cap, const char **why) {
    static const char *no_why = "";
    if (!why) why = &no_why;
    *why = NULL;
    if (!f || !out || cap < 2) { *why = "The value is too long."; return false; }
    char t[1025];
    trimmed(in ? in : "", t, (int)sizeof t);
    out[0] = 0;
    if (strlen(t) >= 1024) { *why = "The value is too long."; return false; }   /* never write only the start */
    if (!t[0]) return true;   /* empty: clear the field */
    switch (f->type) {
    case QK_T_TEXT:
        if ((int)strlen(t) >= cap) { *why = "The value is too long."; return false; }
        memcpy(out, t, strlen(t) + 1);
        return true;
    case QK_T_LIST: {
        int o = 0;
        const char *p = t;
        while (*p) {
            const char *e = p;
            while (*e && *e != ';' && *e != ',') e++;
            char word[1024];
            int wn = (int)(e - p);
            if (wn >= (int)sizeof word) wn = (int)sizeof word - 1;
            memcpy(word, p, (size_t)wn);
            word[wn] = 0;
            char w[1024];
            trimmed(word, w, (int)sizeof w);
            if (w[0]) {
                int need = (int)strlen(w) + (o ? 2 : 0);
                if (o + need >= cap) { *why = "The value is too long."; return false; }
                if (o) { out[o++] = ';'; out[o++] = ' '; }
                memcpy(out + o, w, strlen(w));
                o += (int)strlen(w);
                out[o] = 0;
            }
            p = *e ? e + 1 : e;
        }
        return true;
    }
    case QK_T_YEAR: {
        int n = (int)strlen(t);
        if (n != 4 || !all_digits(t, 4) || atoi(t) < 1000) { *why = "Enter a year with four digits, for example 1999."; return false; }
        snprintf(out, (size_t)cap, "%d", atoi(t));
        return true;
    }
    case QK_T_NUMBER: {
        int n = 0;
        while (isdigit((unsigned char)t[n])) n++;
        bool tail = t[n] == 0 || (t[n] == '/' && all_digits(t + n + 1, (int)strlen(t + n + 1)));
        int v = n > 0 && n <= 4 ? atoi(t) : 0;
        if (!tail || v < 1) { *why = "Enter a number from 1 to 9999, for example 3 or 3/12."; return false; }
        snprintf(out, (size_t)cap, "%d", v);
        return true;
    }
    case QK_T_RATING: {
        static const int raw[] = { 0, 1, 25, 50, 75, 99 };
        if (strlen(t) != 1 || t[0] < '0' || t[0] > '5') { *why = "Enter a rating from 0 to 5 stars."; return false; }
        int stars = t[0] - '0';
        if (stars) snprintf(out, (size_t)cap, "%d", raw[stars]);   /* 0 stars: no rating (empty) */
        return true;
    }
    case QK_T_DATE:
        if (!parse_date(t, out, cap)) {
            out[0] = 0;
            *why = "Enter a date as YYYY-MM-DD, or YYYY-MM-DD HH:MM.";
            return false;
        }
        return true;
    }
    return false;
}

void quick_field_show(const QkField *f, const char *raw, char *out, int cap) {
    if (!out || cap < 1) return;
    out[0] = 0;
    if (!f || !raw || !raw[0]) return;
    if (f->type == QK_T_RATING) {
        int v = atoi(raw);
        int stars = v <= 0 ? 0 : v <= 12 ? 1 : v <= 37 ? 2 : v <= 62 ? 3 : v <= 87 ? 4 : 5;
        if (stars) snprintf(out, (size_t)cap, "%d", stars);
        return;
    }
    snprintf(out, (size_t)cap, "%s", raw);
}

/* ---- the batch image convert ---------------------------------------------------------------------------------- */

const char *const quick_format_words[] = { "jpg", "png", "bmp", "tiff", "gif", NULL };

QkFormat quick_format_parse(const char *w) {
    if (!w) return QK_FMT_KEEP;
    if (_stricmp(w, "jpg") == 0 || _stricmp(w, "jpeg") == 0) return QK_FMT_JPEG;
    if (_stricmp(w, "png") == 0) return QK_FMT_PNG;
    if (_stricmp(w, "bmp") == 0) return QK_FMT_BMP;
    if (_stricmp(w, "tif") == 0 || _stricmp(w, "tiff") == 0) return QK_FMT_TIFF;
    if (_stricmp(w, "gif") == 0) return QK_FMT_GIF;
    return QK_FMT_KEEP;
}

QkFormat quick_format_of(const wchar_t *name) {
    const wchar_t *x = ext_of(name ? name : L"");
    char a[8];
    int i = 0;
    for (; x[i] && i < 7; i++) a[i] = x[i] < 128 ? (char)x[i] : '?';
    a[i] = 0;
    if (x[i]) return QK_FMT_KEEP;
    if (_stricmp(a, "jpe") == 0 || _stricmp(a, "jfif") == 0) return QK_FMT_JPEG;
    return quick_format_parse(a);
}

const wchar_t *quick_format_ext(QkFormat f) {
    switch (f) {
    case QK_FMT_JPEG: return L"jpg";
    case QK_FMT_PNG: return L"png";
    case QK_FMT_BMP: return L"bmp";
    case QK_FMT_TIFF: return L"tif";
    case QK_FMT_GIF: return L"gif";
    default: return L"";
    }
}

bool quick_is_image(const wchar_t *name) {
    const wchar_t *x = ext_of(name ? name : L"");
    return ext_in(x, image_exts) && _wcsicmp(x, L"ico") != 0;
}

bool quick_size_parse(const char *s, QkSize *out) {
    QkSize z = { QK_SIZE_NONE, 0, 0 };
    char t[64];
    trimmed(s ? s : "", t, (int)sizeof t);
    if (out) *out = z;
    if (!t[0] || _stricmp(t, "keep") == 0) return true;
    int n = (int)strlen(t);
    if (t[n - 1] == '%') {
        if (!all_digits(t, n - 1) || n - 1 > 3) return false;
        int p = atoi(t);
        if (p < 1 || p > 100) return false;
        z.mode = QK_SIZE_PERCENT;
        z.a = p;
    } else {
        const char *x = NULL;
        for (const char *c = t; *c; c++)
            if (*c == 'x' || *c == 'X' || *c == '*') { x = c; break; }
        int an = x ? (int)(x - t) : n, bn = x ? n - an - 1 : 0;
        if (an > 5 || bn > 5) return false;
        if (an && !all_digits(t, an)) return false;
        if (bn && !all_digits(x + 1, bn)) return false;
        int a = an ? atoi(t) : 0, b = bn ? atoi(x + 1) : 0;
        if ((an && a < 1) || (bn && b < 1)) return false;
        if (!x) { z.mode = QK_SIZE_LONG; z.a = a; }
        else if (an && bn) { z.mode = QK_SIZE_BOX; z.a = a; z.b = b; }
        else if (an) { z.mode = QK_SIZE_WIDTH; z.a = a; }
        else if (bn) { z.mode = QK_SIZE_HEIGHT; z.b = b; }
        else return false;
    }
    if (out) *out = z;
    return true;
}

void quick_size_fit(const QkSize *s, int w, int h, int *ow, int *oh) {
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    double k = 1.0;
    switch (s ? s->mode : QK_SIZE_NONE) {
    case QK_SIZE_PERCENT: k = s->a / 100.0; break;
    case QK_SIZE_BOX: {
        double kx = (double)s->a / w, ky = (double)s->b / h;
        k = kx < ky ? kx : ky;
        break;
    }
    case QK_SIZE_LONG: k = (double)s->a / (w > h ? w : h); break;
    case QK_SIZE_WIDTH: k = (double)s->a / w; break;
    case QK_SIZE_HEIGHT: k = (double)s->b / h; break;
    default: break;
    }
    if (k > 1.0) k = 1.0;
    int a = (int)(w * k + 0.5), b = (int)(h * k + 0.5);
    *ow = a < 1 ? 1 : a;
    *oh = b < 1 ? 1 : b;
}

bool quick_out_path(const wchar_t *src, QkFormat f, bool (*exists)(const wchar_t *path, void *ctx), void *ctx,
                    wchar_t *out, int cap) {
    if (!src || !out || cap < 8) return false;
    const wchar_t *leaf = src;
    for (const wchar_t *p = src; *p; p++)
        if (plat_is_sep(*p)) leaf = p + 1;
    const wchar_t *dot = wcsrchr(leaf, L'.');
    if (dot == leaf) dot = NULL;
    size_t stem = dot ? (size_t)(dot - src) : wcslen(src);
    const wchar_t *ext = f == QK_FMT_KEEP ? (dot ? dot + 1 : L"") : quick_format_ext(f);
    for (int n = 1; n < 10000; n++) {
        wchar_t tail[32];
        if (n == 1) tail[0] = 0;
        else swprintf(tail, 32, L" (%d)", n);
        size_t need = stem + wcslen(tail) + (ext[0] ? 1 + wcslen(ext) : 0) + 1;
        if (need > (size_t)cap) return false;
        wmemcpy(out, src, stem);
        out[stem] = 0;
        wcscat(out, tail);
        if (ext[0]) { wcscat(out, L"."); wcscat(out, ext); }
        if (plat_path_cmp(out, src) == 0) continue;
        if (exists && exists(out, ctx)) continue;
        return true;
    }
    return false;
}
