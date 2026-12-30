/* parse.c: parsers for the text of ffprobe and ffmpeg (docs/plans/m13-video-edit.md, section 2.3). All are pure. */
#include "vedit.h"
#include <math.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- times ----------------------------------------------------------------------------------------------------- */

bool vedit_parse_time_us(const char *text, int64_t *us) {
    if (!text) return false;
    while (*text == ' ' || *text == '\t') text++;
    bool neg = false;
    if (*text == '-') { neg = true; text++; }
    else if (*text == '+') text++;
    if (*text < '0' || *text > '9') {
        if (*text != '.') return false;
    }
    int64_t whole = 0;
    int nd = 0;
    while (*text >= '0' && *text <= '9') {
        if (++nd > 12) return false;
        whole = whole * 10 + (*text - '0');
        text++;
    }
    int64_t frac = 0;
    int digits = 0;
    bool round_up = false;
    if (*text == '.') {
        text++;
        if (!(*text >= '0' && *text <= '9') && nd == 0) return false;
        while (*text >= '0' && *text <= '9') {
            if (digits < 6) { frac = frac * 10 + (*text - '0'); digits++; }
            else if (digits == 6) { round_up = (*text >= '5'); digits++; }
            text++;
        }
        if (digits > 6) digits = 6;
        for (int i = digits; i < 6; i++) frac *= 10;
    }
    while (*text == ' ' || *text == '\t' || *text == '\r' || *text == '\n') text++;
    if (*text) return false;
    int64_t v = whole * 1000000 + frac + (round_up ? 1 : 0);
    *us = neg ? -v : v;
    return true;
}

/* ---- ffprobe -of flat ------------------------------------------------------------------------------------------ */

typedef struct Stream {
    bool valid;
    char type[16], codec[32], pix[32], tb[24];
    int  width, height, num, den, rate, channels, rotation;
    int  sar_num, sar_den;   /* the shape of a pixel; 0: not known */
    int64_t dur_us;   /* the duration of the stream, when it has one */
    bool have_dur;
} Stream;

#define MAX_STREAMS 32

static void copy_text(char *dst, size_t cap, const char *s) {
    size_t n = strlen(s);
    if (n >= cap) {   /* no cut in a UTF-8 character */
        n = cap - 1;
        while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80) n--;
    }
    memcpy(dst, s, n);
    dst[n] = 0;
}

static void apply_stream_field(Stream *st, const char *field, const char *val) {
    if (!strcmp(field, "codec_type")) copy_text(st->type, sizeof st->type, val);
    else if (!strcmp(field, "codec_name")) copy_text(st->codec, sizeof st->codec, val);
    else if (!strcmp(field, "pix_fmt")) copy_text(st->pix, sizeof st->pix, val);
    else if (!strcmp(field, "time_base")) copy_text(st->tb, sizeof st->tb, val);
    else if (!strcmp(field, "duration")) {
        int64_t v;
        if (vedit_parse_time_us(val, &v)) { st->dur_us = v; st->have_dur = true; }
    } else if (!strcmp(field, "width")) st->width = atoi(val);
    else if (!strcmp(field, "height")) st->height = atoi(val);
    else if (!strcmp(field, "sample_aspect_ratio")) {
        int n = 0, d = 0;
        if (sscanf(val, "%d:%d", &n, &d) == 2 && n > 0 && d > 0) { st->sar_num = n; st->sar_den = d; }
    } else if (!strcmp(field, "sample_rate")) st->rate = atoi(val);
    else if (!strcmp(field, "channels")) st->channels = atoi(val);
    else if (!strcmp(field, "r_frame_rate")) {
        int n = 0, d = 0;
        if (sscanf(val, "%d/%d", &n, &d) == 2 && n > 0 && d > 0) { st->num = n; st->den = d; }
    } else if (!strncmp(field, "side_data_list.side_data.", 25)) {
        const char *dot = strchr(field + 25, '.');
        if (dot && !strcmp(dot + 1, "rotation")) {
            int r = atoi(val) % 360;
            st->rotation = r < 0 ? r + 360 : r;
        }
    }
}

typedef struct Media {
    Stream streams[MAX_STREAMS];
    char   format[32];
    int64_t start, duration;
    bool   have_duration;
    VeditChapter *chapters;
    int    nchapters, cap_chapters;
} Media;

/* The value of a line of -of flat without its quotes and escapes ("\"", "\\", "\n", "\$", "\`"). */
static char *flat_value(char *val) {
    size_t vl = strlen(val);
    if (vl < 2 || val[0] != '"' || val[vl - 1] != '"') return val;
    val[vl - 1] = 0;
    val++;
    char *w = val;
    for (const char *r = val; *r; r++) {
        if (*r == '\\' && r[1]) { r++; *w++ = *r == 'n' ? '\n' : *r == 'r' ? '\r' : *r; }
        else *w++ = *r;
    }
    *w = 0;
    return val;
}

/* "chapters.chapter.3.start_time": the chapters come in order from 0. */
static void chapter_field(Media *m, char *num, const char *val) {
    char *dot = strchr(num, '.');
    if (!dot) return;
    *dot = 0;
    int i = atoi(num);
    if (i < 0 || i > m->nchapters || i >= 2000) return;
    if (i == m->nchapters) {
        if (m->nchapters == m->cap_chapters) {
            int nc = m->cap_chapters ? m->cap_chapters * 2 : 16;
            VeditChapter *c = realloc(m->chapters, (size_t)nc * sizeof *c);
            if (!c) return;
            m->chapters = c;
            m->cap_chapters = nc;
        }
        memset(&m->chapters[m->nchapters++], 0, sizeof *m->chapters);
    }
    VeditChapter *c = &m->chapters[i];
    int64_t v;
    if (!strcmp(dot + 1, "start_time")) { if (vedit_parse_time_us(val, &v)) c->start_us = v; }
    else if (!strcmp(dot + 1, "end_time")) { if (vedit_parse_time_us(val, &v)) c->end_us = v; }
    else if (!strcmp(dot + 1, "tags.title")) copy_text(c->title, sizeof c->title, val);
}

static void read_media(const char *text, Media *m) {
    memset(m, 0, sizeof *m);
    const char *p = text;
    while (p && *p) {
        const char *e = strchr(p, '\n');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        char line[1024];
        if (len < sizeof line) {
            memcpy(line, p, len);
            line[len] = 0;
            if (len && line[len - 1] == '\r') line[--len] = 0;
            char *eq = strchr(line, '=');
            if (eq) {
                *eq = 0;
                char *val = flat_value(eq + 1);
                int64_t v;
                if (!strncmp(line, "streams.stream.", 15)) {
                    char *num = line + 15;
                    char *dot = strchr(num, '.');
                    if (dot) {
                        *dot = 0;
                        int idx = atoi(num);
                        if (idx >= 0 && idx < MAX_STREAMS) {
                            m->streams[idx].valid = true;
                            apply_stream_field(&m->streams[idx], dot + 1, val);
                        }
                    }
                } else if (!strncmp(line, "chapters.chapter.", 17)) chapter_field(m, line + 17, val);
                else if (!strcmp(line, "format.format_name")) copy_text(m->format, sizeof m->format, val);
                else if (!strcmp(line, "format.start_time")) { if (vedit_parse_time_us(val, &v)) m->start = v; }
                else if (!strcmp(line, "format.duration")) {
                    if (vedit_parse_time_us(val, &v)) { m->duration = v; m->have_duration = true; }
                }
            }
        }
        p = e ? e + 1 : NULL;
    }
}

/* An audio stream that ffmpeg can decode. A phone can write a second sound with no codec name. ffmpeg has a name but no
 * decoder for some others (television, for example). One such stream would stop the whole encode. */
static bool can_decode(const Stream *s) {
    static const char *const no[] = { "", "unknown", "none", "ac4", "mpegh_3d_audio", "4gv", "celt", "smv" };
    for (size_t i = 0; i < sizeof no / sizeof no[0]; i++) if (!strcmp(s->codec, no[i])) return false;
    return s->channels > 0 && s->rate > 0;
}

/* The width of the picture with square pixels, even. A shape that no camera makes counts as square. */
static int square_width(const Stream *v) {
    if (v->sar_num <= 0 || v->sar_den <= 0 || v->width <= 0) return v->width;
    double k = (double)v->sar_num / v->sar_den, w = v->width * k;
    if (k < 0.1 || k > 10 || w < 2 || w > 16384 || fabs(w - v->width) < 1.5) return v->width;
    return (int)lround(w / 2) * 2;
}

bool vedit_parse_source(const char *text, VeditSource *out) {
    Media *m = malloc(sizeof *m);
    if (!m) return false;
    read_media(text, m);
    const Stream *v = NULL, *a = NULL;
    int nsubs = 0, naudio = 0;
    uint32_t tracks = 0;
    for (int i = 0; i < MAX_STREAMS; i++) {
        if (!m->streams[i].valid) continue;
        const Stream *st = &m->streams[i];
        if (!strcmp(st->type, "audio")) {
            if (can_decode(st)) tracks |= 1u << naudio;
            naudio++;
        }
        if (!v && !strcmp(m->streams[i].type, "video")) v = &m->streams[i];
        else if (!a && !strcmp(m->streams[i].type, "audio")) a = &m->streams[i];
        else if (!strcmp(m->streams[i].type, "subtitle")) nsubs++;
    }
    if (!v) { free(m->chapters); free(m); return false; }

    memset(out, 0, sizeof *out);
    copy_text(out->container, sizeof out->container, m->format);
    out->start_us = m->start;
    /* A file from a browser recorder has no duration for the format ("N/A"): use the one of the video stream. */
    out->duration_us = m->have_duration ? m->duration : (v->have_dur ? v->dur_us : 0);
    out->width = square_width(v);
    if (out->width != v->width) out->coded_w = v->width;
    out->height = v->height;
    out->rotation = v->rotation;
    out->fps_num = v->num;
    out->fps_den = v->den;
    copy_text(out->vcodec, sizeof out->vcodec, v->codec);
    copy_text(out->pix_fmt, sizeof out->pix_fmt, v->pix);
    copy_text(out->v_time_base, sizeof out->v_time_base, v->tb);
    if (a) {
        out->has_audio = true;
        copy_text(out->acodec, sizeof out->acodec, a->codec);
        out->sample_rate = a->rate;
        out->channels = a->channels;
    }
    out->audio_tracks = tracks;
    out->nsubs = nsubs;
    out->chapters = m->chapters;
    out->nchapters = m->nchapters;
    free(m);
    return true;
}

bool vedit_parse_asset(const char *text, VeditAssetKind kind, VeditAsset *out) {
    Media *m = malloc(sizeof *m);
    if (!m) return false;
    read_media(text, m);
    const Stream *found = NULL;
    for (int i = 0; i < MAX_STREAMS && !found; i++)
        if (m->streams[i].valid && !strcmp(m->streams[i].type, kind == VEDIT_ASSET_SOUND ? "audio" : "video")) found = &m->streams[i];
    bool ok = found != NULL;
    if (ok) {
        out->kind = kind;
        out->duration_us = m->have_duration ? m->duration : found->have_dur ? found->dur_us : 0;
        out->width = found->width;
        out->height = found->height;
        ok = kind == VEDIT_ASSET_SOUND ? out->duration_us > 0 : out->width > 0 && out->height > 0;
    }
    free(m->chapters);
    free(m);
    return ok;
}

unsigned vedit_parse_filters(const char *text) {
    static const struct { const char *name; unsigned bit; } need[] = {
        { "drawtext", VEDIT_NO_TITLE }, { "xfade", VEDIT_NO_TRANS }, { "acrossfade", VEDIT_NO_TRANS },
        { "sidechaincompress", VEDIT_NO_DUCK }, { "deshake", VEDIT_NO_STEADY }, { "reverse", VEDIT_NO_REVERSE },
        { "areverse", VEDIT_NO_REVERSE }, { "palettegen", VEDIT_NO_GIF }, { "paletteuse", VEDIT_NO_GIF },
        { "ebur128", VEDIT_NO_LOUD },
    };
    unsigned found = 0, no = 0;
    int lines = 0;
    for (const char *p = text; p && *p;) {
        const char *e = strchr(p, '\n');
        /* " TS. xfade             VV->V      Cross fade ..." */
        char flags[8], name[40], io[16];
        if (sscanf(p, " %7s %39s %15s", flags, name, io) == 3 && strstr(io, "->")) {
            lines++;
            for (int i = 0; i < (int)(sizeof need / sizeof need[0]); i++)
                if (!strcmp(name, need[i].name)) found |= 1u << i;
        }
        p = e ? e + 1 : NULL;
    }
    if (!lines) return 0;
    for (int i = 0; i < (int)(sizeof need / sizeof need[0]); i++)
        if (!(found & (1u << i))) no |= need[i].bit;
    return no;
}

/* ---- ffmpeg -encoders ------------------------------------------------------------------------------------------ */

void vedit_parse_encoders(const char *text, VeditCaps *out) {
    memset(out, 0, sizeof *out);
    out->d3d12_adapter = -1;
    bool mp3 = false;
    const char *p = text;
    while (p && *p) {
        const char *e = strchr(p, '\n');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        const char *s = p;
        const char *end = p + len;
        while (s < end && *s == ' ') s++;
        const char *flags = s;
        while (s < end && *s != ' ') s++;
        if (s - flags == 6 && (flags[0] == 'V' || flags[0] == 'A')) {   /* a line of the list, not of the legend */
            while (s < end && *s == ' ') s++;
            const char *name = s;
            while (s < end && *s != ' ' && *s != '\r') s++;
            size_t nl = (size_t)(s - name);
            if (nl == 7 && !strncmp(name, "libx264", 7)) out->libx264 = true;
            else if (nl == 11 && !strncmp(name, "libopenh264", 11)) out->libopenh264 = true;
            else if (nl == 7 && !strncmp(name, "h264_mf", 7)) out->h264_mf = true;
            else if (nl == 5 && !strncmp(name, "mpeg4", 5)) out->mpeg4 = true;
            else if (nl == 3 && !strncmp(name, "aac", 3)) out->aac = true;
            else if (nl == 10 && !strncmp(name, "libmp3lame", 10)) mp3 = true;
            /* Each encoder of the table with this name (h264_mf is a hardware and a software row). */
            for (int k = VEDIT_ENC_NONE + 1; k < VEDIT_ENC_COUNT; k++) {
                const VeditEncInfo *i = vedit_enc_info((VeditEnc)k);
                if (i && strlen(i->name) == nl && !strncmp(name, i->name, nl)) out->listed[k] = true;
            }
        }
        p = e ? e + 1 : NULL;
    }
    out->no_mp3 = !mp3;
}

/* ---- ffmpeg -progress ------------------------------------------------------------------------------------------ */

/* One "key=value" line of the progress text. */
static void progress_line(VeditProgressParse *p, char *line) {
    size_t len = strlen(line);
    while (len && (line[len - 1] == '\r' || line[len - 1] == ' ')) line[--len] = 0;
    char *eq = strchr(line, '=');
    if (!eq) return;
    *eq = 0;
    const char *key = line, *val = eq + 1;
    while (*val == ' ') val++;
    if (!strcmp(key, "out_time_us") || !strcmp(key, "out_time_ms")) {
        /* ffmpeg writes both in microseconds. "N/A" and a negative value (before the first frame) keep the last
         * value. */
        if (*val < '0' || *val > '9') return;
        char *end;
        long long v = strtoll(val, &end, 10);
        if (*end || v < 0) return;
        p->out_us = (int64_t)v;
    } else if (!strcmp(key, "speed")) {
        /* "1.25x", or "N/A" */
        if ((*val < '0' || *val > '9') && *val != '.') return;
        char *end;
        double v = strtod(val, &end);
        if (end == val || (*end && strcmp(end, "x") != 0) || !(v >= 0.0)) return;
        p->speed = v;
    } else if (!strcmp(key, "progress")) {
        if (!strcmp(val, "end")) p->end = true;
    }
}

void vedit_progress_feed(VeditProgressParse *p, const char *bytes, size_t n) {
    for (size_t i = 0; i < n; i++) {
        char c = bytes[i];
        if (c == '\n') {
            if (!p->skip) {
                p->line[p->n] = 0;
                progress_line(p, p->line);
            }
            p->n = 0;
            p->skip = false;
        } else if (!p->skip) {
            if (p->n >= (int)sizeof p->line - 1) {
                p->skip = true;   /* too long: this is not a progress line */
                p->n = 0;
            } else {
                p->line[p->n++] = c;
            }
        }
    }
}

/* ---- the words of an ffmpeg error ------------------------------------------------------------------------------ */

/* Lines that tell only that something failed, not why. */
static bool generic_line(const char *l) {
    static const char *const generic[] = {
        "Conversion failed", "Terminating thread with return code", "Task finished with error code",
        "Nothing was written into output file", "Error opening output file", "Error opening output files",
        "Could not open encoder before EOF", "Error sending frames to consumers", "Error while filtering",
        "Error flushing encoder", "Exiting normally", "video encoding failed", "Error selecting an encoder",
    };
    for (size_t i = 0; i < sizeof generic / sizeof generic[0]; i++)
        if (strstr(l, generic[i])) return true;
    return false;
}

void vedit_ffmpeg_reason(const char *tail, char *out, int cap) {
    if (!out || cap <= 0) return;
    out[0] = 0;
    if (!tail) return;
    char t[2048];
    snprintf(t, sizeof t, "%s", tail);
    /* The lines from the last; the first line can be cut (the tail starts in a line). */
    char *lines[64];
    int n = 0;
    for (char *p = t; *p && n < 64;) {
        char *e = strpbrk(p, "\r\n");
        if (e) *e = 0;
        lines[n++] = p;
        if (!e) break;
        p = e + 1;
        while (*p == '\r' || *p == '\n') p++;
    }
    const char *pick = NULL, *last = NULL;
    for (int i = n - 1; i >= 0 && !pick; i--) {
        char *l = lines[i];
        /* "[h264_nvenc @ 000001d2f6a8ab80] text" and "[vost#0:0/h264_nvenc @ ...] [enc:... @ ...] text": the text */
        while (*l == '[') {
            char *close = strchr(l, ']');
            if (!close) break;
            l = close + 1;
            while (*l == ' ') l++;
        }
        size_t len = strlen(l);
        while (len && (l[len - 1] == ' ' || l[len - 1] == '.')) l[--len] = 0;
        if (!len) continue;
        lines[i] = l;
        if (!last) last = l;
        if (!generic_line(l)) pick = l;
    }
    snprintf(out, (size_t)cap, "%s", pick ? pick : last ? last : "");
}
