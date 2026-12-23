/* plan.c: the copy check and the plan builder (docs/plans/m13-video-edit.md, sections 2.4, 2.5 and 2.7).
 *
 * The builder makes the list of ffmpeg runs (the argument lists), the text of the concat list and the names of
 * the temporary files. It writes no file. It reads a folder only to find a free output name. */
#include "vedit.h"
#include "util.h"
#include "plat_base.h"
#include "plat_file.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- small helpers --------------------------------------------------------------------------------------------- */

typedef struct Buf { char *p; size_t n, cap; bool bad; } Buf;

static void b_add(Buf *b, const char *s) {
    size_t l = strlen(s);
    if (b->n + l + 1 > b->cap) {
        size_t nc = b->cap ? b->cap * 2 : 256;
        while (nc < b->n + l + 1) nc *= 2;
        char *p = realloc(b->p, nc);
        if (!p) { b->bad = true; return; }
        b->p = p;
        b->cap = nc;
    }
    memcpy(b->p + b->n, s, l + 1);
    b->n += l;
}

static void b_fmt(Buf *b, const char *fmt, ...) {
    char t[2600];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(t, sizeof t, fmt, ap);
    va_end(ap);
    b_add(b, t);
}

/* Seconds with 6 decimals, exact. */
static void fmt_s(char *out, size_t cap, int64_t us) {
    const char *sign = us < 0 ? "-" : "";
    if (us < 0) us = -us;
    snprintf(out, cap, "%s%lld.%06lld", sign, (long long)(us / 1000000), (long long)(us % 1000000));
}

/* A number with at most 4 decimals and no trailing zeros: "2", "0.5", "-0.25". */
static void fmt_num(char *out, size_t cap, double v) {
    char t[64];
    snprintf(t, sizeof t, "%.4f", v);
    size_t n = strlen(t);
    if (strchr(t, '.')) {
        while (n > 0 && t[n - 1] == '0') n--;
        if (n > 0 && t[n - 1] == '.') n--;
    }
    t[n] = 0;
    if (!strcmp(t, "-0")) strcpy(t, "0");
    snprintf(out, cap, "%s", t);
}

typedef struct Args { wchar_t **v; int n, cap; bool bad; } Args;

static void a_wide(Args *a, wchar_t *dup) {
    if (!dup) { a->bad = true; return; }
    if (a->n == a->cap) {
        int nc = a->cap ? a->cap * 2 : 48;
        wchar_t **p = realloc(a->v, (size_t)nc * sizeof *p);
        if (!p) { free(dup); a->bad = true; return; }
        a->v = p;
        a->cap = nc;
    }
    a->v[a->n++] = dup;
}
static void a_str(Args *a, const char *s) { a_wide(a, w_dup_u8(s)); }
static void a_fmt(Args *a, const char *fmt, ...) {
    char t[2600];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(t, sizeof t, fmt, ap);
    va_end(ap);
    a_str(a, t);
}
static void a_path(Args *a, const wchar_t *p) {
    wchar_t t[VEDIT_PATH + 8];
    path_for_api(t, (int)(sizeof t / sizeof t[0]), p);
    a_wide(a, w_dup(t));
}
static void a_free(Args *a) {
    for (int i = 0; i < a->n; i++) free(a->v[i]);
    free(a->v);
    memset(a, 0, sizeof *a);
}
/* The arguments that all runs begin with. */
static void a_common(Args *a) {
    a_str(a, "-nostdin"); a_str(a, "-v"); a_str(a, "error"); a_str(a, "-nostats");
    a_str(a, "-progress"); a_str(a, "pipe:1"); a_str(a, "-n");
}

static void set_err(char *err, int cap, const char *text) {
    if (err && cap > 0) snprintf(err, (size_t)cap, "%s", text);
}

static int64_t half_frame(const VeditSource *s) { return vedit_min_clip_us(s) / 2; }

/* ---- filters --------------------------------------------------------------------------------------------------- */

static void cat(char *out, int cap, const char *sep, const char *s) {
    size_t n = strlen(out);
    if (n && sep) snprintf(out + n, (size_t)cap - n, "%s", sep), n = strlen(out);
    snprintf(out + n, (size_t)cap - n, "%s", s);
}

int vedit_video_filters(const VeditFilters *f, char *out, int cap) {
    char t[160];
    if (cap <= 0) return 0;
    out[0] = 0;
    if (f->crop_w > 0 && f->crop_h > 0) {
        snprintf(t, sizeof t, "crop=%d:%d:%d:%d", f->crop_w, f->crop_h, f->crop_x, f->crop_y);
        cat(out, cap, ",", t);
    }
    if (f->rotate == 90) cat(out, cap, ",", "transpose=1");
    else if (f->rotate == 180) cat(out, cap, ",", "hflip,vflip");
    else if (f->rotate == 270) cat(out, cap, ",", "transpose=2");
    /* The color filters. The bundled LGPL ffmpeg has no `eq` filter (it is GPL only), so lutyuv changes the
     * brightness and the contrast of the luma, and hue changes the saturation. The contrast turns the luma around the
     * middle of the range. The brightness adds a part of the range. "\," is a comma in the filter text. */
    if (f->brightness != 0.0 || f->contrast != 1.0) {
        char lut[160] = "lutyuv=y=clip(", num[32];
        if (f->contrast != 1.0) {
            fmt_num(num, sizeof num, f->contrast);
            strcat(lut, "(val-(minval+maxval)/2)*"); strcat(lut, num); strcat(lut, "+(minval+maxval)/2");
        } else {
            strcat(lut, "val");
        }
        if (f->brightness != 0.0) {
            fmt_num(num, sizeof num, f->brightness < 0 ? -f->brightness : f->brightness);
            strcat(lut, f->brightness < 0 ? "-" : "+"); strcat(lut, num); strcat(lut, "*(maxval-minval)");
        }
        strcat(lut, "\\,minval\\,maxval)");
        cat(out, cap, ",", lut);
    }
    if (f->saturation != 1.0) {
        char num[32];
        fmt_num(num, sizeof num, f->saturation);
        snprintf(t, sizeof t, "hue=s=%s", num);
        cat(out, cap, ",", t);
    }
    return (int)strlen(out);
}

/* ---- the copy check -------------------------------------------------------------------------------------------- */

const char *vedit_copy_check_text(VeditCopyCheck c) {
    switch (c) {
    case VEDIT_COPY_FILTERS: return "Copy isn't available because the filters change the picture or the sound.";
    case VEDIT_COPY_NOT_KEY: return "Copy isn't available because a cut isn't on a keyframe.";
    case VEDIT_COPY_FORMATS: return "Copy isn't available because the clips have different formats.";
    case VEDIT_COPY_SCAN:    return "Copy isn't available because Conqueror is still reading the keyframes.";
    case VEDIT_COPY_EMPTY:   return "The timeline has no clip.";
    default:                 return "";
    }
}

static bool at_source_start(const VeditSource *s, int64_t t) { return t <= s->start_us + half_frame(s); }
static bool at_source_end(const VeditSource *s, int64_t t) {
    return t >= s->start_us + s->duration_us - half_frame(s);
}

static bool same_format(const VeditSource *a, const VeditSource *b) {
    return !strcmp(a->container, b->container) && !strcmp(a->vcodec, b->vcodec) && a->width == b->width &&
           a->height == b->height && !strcmp(a->pix_fmt, b->pix_fmt) && !strcmp(a->v_time_base, b->v_time_base) &&
           !strcmp(a->acodec, b->acodec) && a->sample_rate == b->sample_rate && a->channels == b->channels &&
           a->has_audio == b->has_audio;
}

VeditCopyCheck vedit_copy_check(const VeditList *l) {
    if (l->nclips == 0) return VEDIT_COPY_EMPTY;
    if (vedit_filters_active(&l->filters)) return VEDIT_COPY_FILTERS;
    bool not_key = false, scan = false;
    for (int i = 0; i < l->nclips; i++) {
        const VeditClip *c = &l->clips[i];
        const VeditSource *s = &l->sources[c->source];
        for (int e = 0; e < 2; e++) {
            int64_t t = e ? c->out_us : c->in_us;
            if (e ? at_source_end(s, t) : at_source_start(s, t)) continue;
            VeditKey k;
            if (s->keys && vedit_keys_find(s->keys, t, half_frame(s), &k)) {
                if (!k.has_dts) not_key = true;
            } else if (!s->keys || (!vedit_keys_is_done(s->keys) && t > vedit_keys_covered(s->keys))) scan = true;
            else not_key = true;
        }
    }
    if (not_key) return VEDIT_COPY_NOT_KEY;
    if (scan) return VEDIT_COPY_SCAN;
    const VeditSource *first = &l->sources[l->clips[0].source];
    for (int i = 1; i < l->nclips; i++)
        if (!same_format(first, &l->sources[l->clips[i].source])) return VEDIT_COPY_FORMATS;
    return VEDIT_COPY_OK;
}

/* ---- the replace check ----------------------------------------------------------------------------------------- */

static const wchar_t *file_ext(const wchar_t *leaf);

const char *vedit_replace_check_text(VeditReplaceCheck c) {
    switch (c) {
    case VEDIT_REPLACE_CLIPS:  return "Replace isn't available because the clips come from more than one video.";
    case VEDIT_REPLACE_FORMAT: return "Replace isn't available because Encode again makes an MP4 file, and the original isn't MP4.";
    case VEDIT_REPLACE_EMPTY:  return "The timeline has no clip.";
    default:                   return "";
    }
}

VeditReplaceCheck vedit_replace_check(const VeditList *l, bool encode) {
    if (l->nclips == 0) return VEDIT_REPLACE_EMPTY;
    int s = l->clips[0].source;
    for (int i = 1; i < l->nclips; i++)
        if (l->clips[i].source != s) return VEDIT_REPLACE_CLIPS;
    /* An encode always makes MP4. A copy keeps the container and the extension of the source. */
    if (encode && _wcsicmp(file_ext(path_leaf(l->sources[s].path)), L".mp4") != 0) return VEDIT_REPLACE_FORMAT;
    return VEDIT_REPLACE_OK;
}

/* ---- names ----------------------------------------------------------------------------------------------------- */

/* True for an extension (with its dot) that names a video container. A typed name with such an extension gets the
 * extension of the container of the plan (decision 10). */
static bool known_video_ext(const wchar_t *ext) {
    static const wchar_t *const exts[] = {
        L".mp4", L".m4v", L".mov", L".mkv", L".mk3d", L".webm", L".avi", L".wmv", L".asf", L".mpg", L".mpeg",
        L".m2v", L".ts", L".m2ts", L".mts", L".flv", L".f4v", L".3gp", L".3g2", L".ogv", L".vob", L".divx",
        L".rm", L".rmvb", L".mxf"
    };
    for (int i = 0; i < (int)(sizeof exts / sizeof exts[0]); i++)
        if (!_wcsicmp(ext, exts[i])) return true;
    return false;
}

static bool path_exists(const wchar_t *path) {
    wchar_t api[VEDIT_PATH + 8];
    path_for_api(api, (int)(sizeof api / sizeof api[0]), path);
    return plat_attrs(api) != PLAT_ATTR_INVALID;
}

/* tag "edited": "<stem> (edited)<ext>", "<stem> (edited 2)<ext>". No tag: "<stem><ext>", "<stem> (2)<ext>". */
static bool find_free(const wchar_t *folder, const wchar_t *stem, const wchar_t *ext, const wchar_t *tag,
                      wchar_t *out, int cap) {
    for (int n = 1; n < 10000; n++) {
        wchar_t name[600], mid[96] = L"";
        if (tag && n == 1) _snwprintf(mid, 95, L" (%ls)", tag);
        else if (tag) _snwprintf(mid, 95, L" (%ls %d)", tag, n);
        else if (n > 1) _snwprintf(mid, 95, L" (%d)", n);
        mid[95] = 0;
        _snwprintf(name, 599, L"%ls%ls%ls", stem, mid, ext);
        name[599] = 0;
        if (!path_join(out, cap, folder, name)) return false;
        if (!path_exists(out)) return true;
    }
    return false;
}

bool vedit_free_name(const wchar_t *folder, const wchar_t *stem, const wchar_t *ext, wchar_t *out, int cap) {
    return find_free(folder, stem, ext, L"edited", out, cap);
}

/* ---- the plan -------------------------------------------------------------------------------------------------- */

VeditPlan *vedit_plan_new(void) { return calloc(1, sizeof(VeditPlan)); }

static void step_free(VeditStep *s) {
    for (int j = 0; j < s->argc; j++) free(s->argv[j]);
    free(s->argv);
    s->argv = NULL;
    s->argc = 0;
    VeditStep *alt = s->alt;
    s->alt = NULL;
    while (alt) {   /* the chain of alternatives */
        VeditStep *next = alt->alt;
        for (int j = 0; j < alt->argc; j++) free(alt->argv[j]);
        free(alt->argv);
        free(alt);
        alt = next;
    }
}

void vedit_plan_free(VeditPlan *p) {
    if (!p) return;
    for (int i = 0; i < p->nsteps; i++) step_free(&p->steps[i]);
    free(p->steps);
    for (int i = 0; i < p->ntemp; i++) free(p->temp_files[i]);
    free(p->temp_files);
    free(p->list_text);
    memset(p, 0, sizeof *p);
    p->list_index = -1;
}

static bool add_step(VeditPlan *p, Args *a, int64_t length_us) {
    if (a->bad) { a_free(a); return false; }
    VeditStep *s = &p->steps[p->nsteps++];
    s->argv = a->v;
    s->argc = a->n;
    s->length_us = length_us;
    memset(a, 0, sizeof *a);
    return true;
}

static bool add_temp(VeditPlan *p, const wchar_t *name) {
    wchar_t full[VEDIT_PATH];
    if (!path_join(full, VEDIT_PATH, p->temp_dir, name)) return false;
    wchar_t *d = w_dup(full);
    if (!d) return false;
    p->temp_files[p->ntemp++] = d;
    return true;
}

static void note_source(VeditPlan *p, const VeditSource *s) {
    for (int i = 0; i < p->nsources; i++)
        if (!wcscmp(p->sources[i].path, s->path)) return;
    if (p->nsources >= VEDIT_MAX_SOURCES) return;
    wcscpy(p->sources[p->nsources].path, s->path);
    p->sources[p->nsources].size = s->size;
    p->sources[p->nsources].mtime = s->mtime;
    p->nsources++;
}

/* The ffmpeg time options of one clip of a stream copy. */
typedef struct Cut {
    bool    has_ss, has_t;
    int64_t ss, t, a_pts, b_pts;
} Cut;

static bool clip_cut(const VeditList *l, const VeditClip *c, Cut *out) {
    const VeditSource *s = &l->sources[c->source];
    int64_t tol = half_frame(s), src_end = s->start_us + s->duration_us;
    VeditKey a, b, k0;
    memset(out, 0, sizeof *out);
    bool a_found = vedit_keys_find(s->keys, c->in_us, tol, &a);
    bool at_start = at_source_start(s, c->in_us);
    bool first = at_start || (a_found && vedit_keys_get(s->keys, 0, &k0) && k0.pts_us == a.pts_us);
    if (!a_found && !at_start) return false;
    out->a_pts = a_found ? a.pts_us : c->in_us;
    out->has_ss = !first;
    if (out->has_ss) {
        out->ss = out->a_pts - s->start_us - 1000;
        if (out->ss < 0) out->ss = 0;
    }
    if (at_source_end(s, c->out_us)) {
        out->b_pts = src_end;
    } else {
        if (!vedit_keys_find(s->keys, c->out_us, tol, &b) || !b.has_dts) return false;
        int64_t bound = (b.prev_dts_us + b.dts_us) / 2;
        out->has_t = true;
        out->b_pts = b.pts_us;
        out->t = out->has_ss ? bound - out->a_pts + 1000 : bound - s->start_us;
    }
    return true;
}

static const wchar_t *file_ext(const wchar_t *leaf) {
    const wchar_t *dot = wcsrchr(leaf, L'.');
    return dot && dot != leaf ? dot : L"";
}

/* ---- stream copy ----------------------------------------------------------------------------------------------- */

static void escape_path_utf8(Buf *b, const wchar_t *path) {
    char u[VEDIT_PATH * 3];
    u8_from_w(u, (int)sizeof u, path, -1);
    char one[2] = { 0, 0 };
    for (const char *c = u; *c; c++) {
        if (*c == '\\') b_add(b, "/");
        else if (*c == '\'') b_add(b, "'\\''");
        else { one[0] = *c; b_add(b, one); }
    }
}

static bool build_copy(const VeditList *l, VeditPlan *p, const wchar_t *ext, char *err, int cap) {
    int n = l->nclips;
    bool multi = n > 1;
    bool one_source = true;
    for (int i = 1; i < n; i++) if (l->clips[i].source != l->clips[0].source) one_source = false;
    wchar_t name[64];
    int list_at = -1;

    /* The journal accepts only a dot and 1 to 10 ASCII letters or digits. For another extension, use ".mkv". */
    {
        bool safe = ext[0] == L'.' && ext[1] && wcslen(ext) <= 11;
        for (const wchar_t *e = ext + 1; safe && *e; e++)
            if (!((*e >= L'0' && *e <= L'9') || (*e >= L'a' && *e <= L'z') || (*e >= L'A' && *e <= L'Z'))) safe = false;
        if (!safe) ext = L".mkv";
    }

    if (multi) {
        list_at = 0;
        if (!add_temp(p, L"list.ffconcat")) return false;
        p->list_index = list_at;
        for (int i = 0; i < n; i++) {
            _snwprintf(name, 63, L"part%d%ls", i + 1, ext);
            name[63] = 0;
            if (!add_temp(p, name)) return false;
        }
    }
    _snwprintf(name, 63, L"out%ls", ext);
    name[63] = 0;
    if (!add_temp(p, name)) return false;

    Buf list = { 0 };
    if (multi) b_add(&list, "ffconcat version 1.0\n");
    uint64_t est = 0;
    for (int i = 0; i < n; i++) {
        const VeditClip *c = &l->clips[i];
        const VeditSource *s = &l->sources[c->source];
        Cut cut;
        if (!clip_cut(l, c, &cut)) { set_err(err, cap, "A cut isn't on a keyframe."); free(list.p); return false; }
        Args a = { 0 };
        char t1[48], t2[48];
        a_common(&a);
        a_str(&a, "-protocol_whitelist"); a_str(&a, "file");
        if (cut.has_ss) { fmt_s(t1, sizeof t1, cut.ss); a_str(&a, "-ss"); a_str(&a, t1); }
        if (cut.has_t) { fmt_s(t2, sizeof t2, cut.t); a_str(&a, "-t"); a_str(&a, t2); }
        a_str(&a, "-i"); a_path(&a, s->path);
        a_str(&a, "-map"); a_str(&a, "0:v:0"); a_str(&a, "-map"); a_str(&a, "0:a?");
        a_str(&a, "-map_chapters"); a_str(&a, "-1"); a_str(&a, "-sn"); a_str(&a, "-dn");
        a_str(&a, "-c"); a_str(&a, "copy"); a_str(&a, "-copypriorss"); a_str(&a, "0");
        a_str(&a, "-avoid_negative_ts"); a_str(&a, "make_zero");
        a_path(&a, p->temp_files[multi ? 1 + i : 0]);
        if (!add_step(p, &a, c->out_us - c->in_us)) { free(list.p); return false; }

        if (multi) {
            char d[48];
            fmt_s(d, sizeof d, cut.b_pts - cut.a_pts);
            b_add(&list, "file '");
            escape_path_utf8(&list, p->temp_files[1 + i]);
            b_fmt(&list, "'\nduration %s\n", d);
        }
        p->length_us += c->out_us - c->in_us;
        if (s->duration_us > 0)
            est += (uint64_t)((double)s->size * (double)(c->out_us - c->in_us) / (double)s->duration_us);
    }
    p->has_audio = l->sources[l->clips[0].source].has_audio;   /* rule 4: all clips have the same format */
    if (multi) {
        if (list.bad) { free(list.p); return false; }
        p->list_text = list.p;
        Args a = { 0 };
        a_common(&a);
        a_str(&a, "-f"); a_str(&a, "concat"); a_str(&a, "-safe"); a_str(&a, "0");
        a_str(&a, "-auto_convert"); a_str(&a, one_source ? "0" : "1");
        a_str(&a, "-protocol_whitelist"); a_str(&a, "file");
        a_str(&a, "-i"); a_path(&a, p->temp_files[list_at]);
        a_str(&a, "-map"); a_str(&a, "0:v:0"); a_str(&a, "-map"); a_str(&a, "0:a?");
        a_str(&a, "-c"); a_str(&a, "copy");
        a_path(&a, p->temp_files[p->ntemp - 1]);
        if (!add_step(p, &a, p->length_us)) return false;
    }
    p->estimated_bytes = est;
    return true;
}

/* ---- encode ---------------------------------------------------------------------------------------------------- */

static int even_down(int v) { return v < 2 ? 2 : v & ~1; }

static void atempo_chain(char *out, size_t cap, double s) {
    char a[32];
    if (s >= 0.5 && s <= 2.0) { fmt_num(a, sizeof a, s); snprintf(out, cap, "atempo=%s", a); }
    else if (s < 0.5) { fmt_num(a, sizeof a, s / 0.5); snprintf(out, cap, "atempo=0.5,atempo=%s", a); }
    else { fmt_num(a, sizeof a, s / 2.0); snprintf(out, cap, "atempo=2,atempo=%s", a); }
}

/* GPU decode "where it helps" (docs/notes/video-editor.md, section "Hardware export"): HEVC, AV1 and VP9 are
 * heavy for the processor at all sizes, and H.264 from 4K. ffmpeg decodes on the processor when the card can not
 * decode a stream. */
static bool decode_on_gpu(const VeditSource *s) {
    if (!strcmp(s->vcodec, "hevc") || !strcmp(s->vcodec, "av1") || !strcmp(s->vcodec, "vp9")) return true;
    return !strcmp(s->vcodec, "h264") && (int64_t)s->width * s->height >= 3840LL * 2160LL;
}

/* What the encode needs to know to write the command line of one encoder. */
typedef struct Enc1 {
    const VeditList *l;
    const VeditOptions *o;
    const VeditCaps *caps;
    double speed, fps;
    int64_t out_us;
    double out_s;
    bool one_source, any_audio, hwdec;
    int base_w, base_h;   /* the picture size of the first source, even (the join of other sources) */
    int pr;
} Enc1;

/* The command line of the encode with encoder e. w, h: the size of the picture. vbps: the video rate. */
static bool encode_args(const Enc1 *E, VeditEnc e, VeditPlan *p, Args *a, int *ow, int *oh, int64_t *vbps) {
    const VeditList *l = E->l;
    const VeditOptions *o = E->o;
    const VeditFilters *f = &l->filters;
    const VeditSource *s0 = &l->sources[l->clips[0].source];
    const VeditEncInfo *info = vedit_enc_info(e);
    int n = l->nclips;
    bool d3d12 = info->family == VEDIT_FAM_D3D12, vaapi = info->family == VEDIT_FAM_VAAPI;

    /* The size of the picture, step by step. */
    int w = s0->width, h = s0->height;
    if (s0->rotation == 90 || s0->rotation == 270) { int t = w; w = h; h = t; }
    if (f->crop_w > 0 && f->crop_h > 0) { w = f->crop_w; h = f->crop_h; }
    if (f->rotate == 90 || f->rotate == 270) { int t = w; w = h; h = t; }
    char scale_text[160] = "";
    if (e == VEDIT_ENC_OPENH264 && (w > 4096 || h > 2304)) {
        double k = fmin(4096.0 / w, 2304.0 / h);
        w = even_down((int)(w * k));
        h = even_down((int)(h * k));
        strcpy(scale_text, "scale=w=4096:h=2304:force_original_aspect_ratio=decrease:force_divisible_by=2");
    }
    if (o->preset == VEDIT_SMALL && h > 720) {
        w = even_down((int)lround(w * 720.0 / h / 2.0) * 2);
        h = 720;
        cat(scale_text, (int)sizeof scale_text, ",", "scale=-2:720");
    }
    if (!scale_text[0] && ((w & 1) || (h & 1))) {
        w = even_down(w);
        h = even_down(h);
        strcpy(scale_text, "scale=trunc(iw/2)*2:trunc(ih/2)*2");
    }
    *ow = w;
    *oh = h;

    /* The video and audio filters after the join. */
    char vfx[600] = "", afx[400] = "", t[96], t2[48];
    double speed = E->speed, out_s = E->out_s;
    vedit_video_filters(f, vfx, (int)sizeof vfx);
    if (scale_text[0]) cat(vfx, (int)sizeof vfx, ",", scale_text);
    if (speed != 1.0) { fmt_num(t2, sizeof t2, speed); snprintf(t, sizeof t, "setpts=PTS/%s", t2); cat(vfx, (int)sizeof vfx, ",", t); }
    if (f->fade_in_s > 0) { fmt_num(t2, sizeof t2, f->fade_in_s); snprintf(t, sizeof t, "fade=t=in:st=0:d=%s", t2); cat(vfx, (int)sizeof vfx, ",", t); }
    if (f->fade_out_s > 0) {
        char st[48];
        double at = out_s - f->fade_out_s;
        fmt_num(st, sizeof st, at < 0 ? 0 : at);
        fmt_num(t2, sizeof t2, f->fade_out_s);
        snprintf(t, sizeof t, "fade=t=out:st=%s:d=%s", st, t2);
        cat(vfx, (int)sizeof vfx, ",", t);
    }
    /* Direct3D 12 and VAAPI take frames in the memory of the card: the last filter copies them there. */
    if (d3d12 || vaapi) cat(vfx, (int)sizeof vfx, ",", "format=nv12,hwupload");
    if (speed != 1.0) { atempo_chain(t, sizeof t, speed); cat(afx, (int)sizeof afx, ",", t); }
    if (f->gain_db != 0.0) { fmt_num(t2, sizeof t2, f->gain_db); snprintf(t, sizeof t, "volume=%sdB", t2); cat(afx, (int)sizeof afx, ",", t); }
    if (f->fade_in_s > 0) { fmt_num(t2, sizeof t2, f->fade_in_s); snprintf(t, sizeof t, "afade=t=in:st=0:d=%s", t2); cat(afx, (int)sizeof afx, ",", t); }
    if (f->fade_out_s > 0) {
        char st[48];
        double at = out_s - f->fade_out_s;
        fmt_num(st, sizeof st, at < 0 ? 0 : at);
        fmt_num(t2, sizeof t2, f->fade_out_s);
        snprintf(t, sizeof t, "afade=t=out:st=%s:d=%s", st, t2);
        cat(afx, (int)sizeof afx, ",", t);
    }

    /* The inputs. */
    a_common(a);
    if (vaapi) { a_str(a, "-init_hw_device"); a_str(a, "vaapi=hw"); a_str(a, "-filter_hw_device"); a_str(a, "hw"); }
    if (d3d12) {
        char dev[48];
        if (E->caps->d3d12_adapter >= 0) snprintf(dev, sizeof dev, "d3d12va=hw:%d", E->caps->d3d12_adapter);
        else snprintf(dev, sizeof dev, "d3d12va=hw");
        a_str(a, "-init_hw_device"); a_str(a, dev);
        a_str(a, "-filter_hw_device"); a_str(a, "hw");
    }
    int nsilent = 0;
    for (int i = 0; i < n; i++) {
        const VeditClip *c = &l->clips[i];
        const VeditSource *s = &l->sources[c->source];
        char ss[48], tt[48];
        int64_t start = c->in_us - s->start_us - 500;
        a_str(a, "-protocol_whitelist"); a_str(a, "file");
        if (E->hwdec && decode_on_gpu(s)) { a_str(a, "-hwaccel"); a_str(a, VEDIT_HWDEC); }
        if (start > 0) { fmt_s(ss, sizeof ss, start); a_str(a, "-ss"); a_str(a, ss); }
        fmt_s(tt, sizeof tt, c->out_us - c->in_us);
        a_str(a, "-t"); a_str(a, tt);
        a_str(a, "-i"); a_path(a, s->path);
    }
    int silent_index[VEDIT_MAX_CLIPS];
    if (E->any_audio) {
        for (int i = 0; i < n; i++) {
            silent_index[i] = -1;
            if (l->sources[l->clips[i].source].has_audio) continue;
            char tt[48];
            fmt_s(tt, sizeof tt, l->clips[i].out_us - l->clips[i].in_us);
            a_str(a, "-f"); a_str(a, "lavfi"); a_str(a, "-t"); a_str(a, tt);
            a_str(a, "-i"); a_str(a, "anullsrc=r=48000:cl=stereo");
            silent_index[i] = n + nsilent++;
        }
    }

    /* The graph. */
    Buf g = { 0 };
    const char *vlast = vfx[0] ? "vc" : "v", *alast = afx[0] ? "ac" : "a";
    for (int i = 0; i < n; i++) {
        const VeditSource *s = &l->sources[l->clips[i].source];
        char norm[300];
        if (E->one_source) snprintf(norm, sizeof norm, "setsar=1,format=yuv420p");
        else {
            int fn = s0->fps_num > 0 ? s0->fps_num : 30, fd = s0->fps_den > 0 ? s0->fps_den : 1;
            snprintf(norm, sizeof norm,
                     "scale=%d:%d:force_original_aspect_ratio=decrease,pad=%d:%d:(ow-iw)/2:(oh-ih)/2,fps=%d/%d,"
                     "setsar=1,format=yuv420p", E->base_w, E->base_h, E->base_w, E->base_h, fn, fd);
        }
        if (g.n) b_add(&g, ";");
        if (n == 1) b_fmt(&g, "[0:v:0]%s[%s]", norm, vlast);
        else b_fmt(&g, "[%d:v:0]%s[v%d]", i, norm, i);
        if (E->any_audio) {
            int ai = s->has_audio ? i : silent_index[i];
            if (n == 1) b_fmt(&g, ";[%d:a:0]aresample=48000,aformat=channel_layouts=stereo[%s]", ai, alast);
            else b_fmt(&g, ";[%d:a:0]aresample=48000,aformat=channel_layouts=stereo[a%d]", ai, i);
        }
    }
    if (n > 1) {
        b_add(&g, ";");
        for (int i = 0; i < n; i++) {
            b_fmt(&g, "[v%d]", i);
            if (E->any_audio) b_fmt(&g, "[a%d]", i);
        }
        b_fmt(&g, "concat=n=%d:v=1:a=%d[%s]", n, E->any_audio ? 1 : 0, vlast);
        if (E->any_audio) b_fmt(&g, "[%s]", alast);
    }
    if (vfx[0]) b_fmt(&g, ";[vc]%s[v]", vfx);
    if (E->any_audio && afx[0]) b_fmt(&g, ";[ac]%s[a]", afx);
    if (g.bad) { free(g.p); return false; }
    a_str(a, "-filter_complex"); a_str(a, g.p);
    free(g.p);
    a_str(a, "-map"); a_str(a, "[v]");
    if (E->any_audio) { a_str(a, "-map"); a_str(a, "[a]"); }

    /* The encoder. The rate in bits for each pixel and frame (in thousandths) is for H.264; HEVC and AV1 need less
     * for the same quality. */
    static const int factor_milli[4] = { 140, 80, 45, 80 };
    static const int crf[3] = { 18, 23, 28 }, qv[3] = { 3, 5, 8 };
    static const int audio_k[4] = { 192, 128, 96, 96 };
    int pr = E->pr;
    double codec_k = info->codec == VEDIT_HEVC ? 0.7 : info->codec == VEDIT_AV1 ? 0.6 : 1.0;
    int64_t video_bps = (int64_t)llround((double)w * h * E->fps * factor_milli[pr] / 1000.0 * codec_k);
    int64_t audio_bps = E->any_audio ? (int64_t)audio_k[pr] * 1000 : 0;
    int64_t size_bps = 0;
    if (pr == VEDIT_SIZE) {
        double bytes = (double)(o->size_mb > 0 ? o->size_mb : 1) * 1024.0 * 1024.0;
        size_bps = (int64_t)llround(bytes * 8.0 * 0.97 / (out_s > 0.001 ? out_s : 0.001)) - audio_bps;
        if (size_bps < 100000) size_bps = 100000;
        video_bps = size_bps;
    }
    *vbps = video_bps;
    char x[48], x2[48], x3[48], gop[24];
    snprintf(x, sizeof x, "%lld", (long long)video_bps);
    snprintf(x2, sizeof x2, "%lld", (long long)(pr == VEDIT_SIZE ? video_bps : video_bps * 3 / 2));   /* the peak */
    snprintf(x3, sizeof x3, "%lld", (long long)video_bps * 2);                                         /* the buffer */
    snprintf(gop, sizeof gop, "%d", (int)lround(E->fps * 5.0) > 1 ? (int)lround(E->fps * 5.0) : 150);
    a_str(a, "-c:v");
    a_str(a, info->name);
    switch (info->family) {
    case VEDIT_FAM_NVENC:
        a_str(a, "-preset"); a_str(a, "p5"); a_str(a, "-tune"); a_str(a, "hq"); a_str(a, "-rc"); a_str(a, "vbr");
        a_str(a, "-b:v"); a_str(a, x); a_str(a, "-maxrate"); a_str(a, x2); a_str(a, "-bufsize"); a_str(a, x3);
        break;
    case VEDIT_FAM_QSV:
        a_str(a, "-preset"); a_str(a, "medium");
        a_str(a, "-b:v"); a_str(a, x); a_str(a, "-maxrate"); a_str(a, x2); a_str(a, "-bufsize"); a_str(a, x3);
        break;
    case VEDIT_FAM_AMF:
        a_str(a, "-quality"); a_str(a, "balanced"); a_str(a, "-rc"); a_str(a, "vbr_peak");
        a_str(a, "-b:v"); a_str(a, x); a_str(a, "-maxrate"); a_str(a, x2); a_str(a, "-bufsize"); a_str(a, x3);
        break;
    case VEDIT_FAM_D3D12:
        a_str(a, "-rc_mode"); a_str(a, "VBR");
        a_str(a, "-b:v"); a_str(a, x); a_str(a, "-maxrate"); a_str(a, x2); a_str(a, "-bufsize"); a_str(a, x3);
        break;
    case VEDIT_FAM_VAAPI:        /* the driver takes the kind of rate control that it has */
        a_str(a, "-b:v"); a_str(a, x); a_str(a, "-maxrate"); a_str(a, x2); a_str(a, "-bufsize"); a_str(a, x3);
        break;
    case VEDIT_FAM_MF_HW:
        a_str(a, "-hw_encoding"); a_str(a, "1"); a_str(a, "-b:v"); a_str(a, x);
        break;
    default:
        if (e == VEDIT_ENC_X264) {
            if (pr == VEDIT_SIZE) {
                a_str(a, "-b:v"); a_str(a, x); a_str(a, "-maxrate"); a_str(a, x);
                a_str(a, "-bufsize"); a_str(a, x3);
            } else {
                char c[16];
                snprintf(c, sizeof c, "%d", crf[pr]);
                a_str(a, "-crf"); a_str(a, c); a_str(a, "-preset"); a_str(a, "medium");
            }
        } else if (e == VEDIT_ENC_MPEG4) {
            if (pr == VEDIT_SIZE) { a_str(a, "-b:v"); a_str(a, x); }
            else { char q[16]; snprintf(q, sizeof q, "%d", qv[pr]); a_str(a, "-q:v"); a_str(a, q); }
        } else if (e == VEDIT_ENC_X265) {
            a_str(a, "-preset"); a_str(a, "medium"); a_str(a, "-b:v"); a_str(a, x);
        } else if (e == VEDIT_ENC_SVTAV1) {
            a_str(a, "-preset"); a_str(a, "8"); a_str(a, "-b:v"); a_str(a, x);
        } else if (e == VEDIT_ENC_AOM) {
            a_str(a, "-cpu-used"); a_str(a, "6"); a_str(a, "-row-mt"); a_str(a, "1"); a_str(a, "-b:v"); a_str(a, x);
        } else if (e == VEDIT_ENC_RAV1E) {
            a_str(a, "-speed"); a_str(a, "8"); a_str(a, "-b:v"); a_str(a, x);
        } else {   /* libopenh264, h264_mf on the processor */
            a_str(a, "-b:v"); a_str(a, x);
        }
        break;
    }
    if (info->family != VEDIT_FAM_SOFTWARE) { a_str(a, "-g"); a_str(a, gop); }
    if (info->codec == VEDIT_HEVC) { a_str(a, "-tag:v"); a_str(a, "hvc1"); }   /* players on Apple devices need it */
    if (E->any_audio) {
        snprintf(x, sizeof x, "%dk", audio_k[pr]);
        a_str(a, "-c:a"); a_str(a, "aac"); a_str(a, "-b:a"); a_str(a, x);
    } else a_str(a, "-an");
    a_str(a, "-movflags"); a_str(a, "+faststart");
    a_path(a, p->temp_files[0]);
    return !a->bad;
}

static bool build_encode(const VeditList *l, const VeditOptions *o, const VeditCaps *caps, VeditPlan *p,
                         char *err, int cap) {
    int n = l->nclips;
    const VeditFilters *f = &l->filters;
    const VeditSource *s0 = &l->sources[l->clips[0].source];
    if (!caps->aac) { set_err(err, cap, "ffmpeg has no encoder for this video."); return false; }
    VeditCodec codec = (o->codec >= 0 && o->codec < VEDIT_CODECS) ? o->codec : VEDIT_H264;
    VeditEnc encs[8];
    int nenc = 0;
    if (o->force) {
        const VeditEncInfo *fi = vedit_enc_info(o->force);
        if (fi) { encs[0] = o->force; nenc = 1; codec = fi->codec; }
    } else {
        /* At most 3 cards and 2 processor encoders: a step that fails on each card still ends on the processor. */
        VeditEnc all[VEDIT_ENC_COUNT];
        int nall = vedit_pick_encoders(caps, codec, !o->no_hardware, all, VEDIT_ENC_COUNT), nhw = 0, nsw = 0;
        for (int k = 0; k < nall; k++) {
            bool hw = vedit_enc_hardware(all[k]);
            if (hw ? nhw++ < 3 : nsw++ < 2) encs[nenc++] = all[k];
        }
    }
    if (nenc == 0) {
        if (codec == VEDIT_H264) set_err(err, cap, "ffmpeg has no encoder for this video.");
        else snprintf(err, (size_t)cap, "This PC has no encoder for %s.", vedit_codec_label(codec));
        return false;
    }

    Enc1 E = { 0 };
    E.l = l;
    E.o = o;
    E.caps = caps;
    E.speed = f->speed > 0 ? f->speed : 1.0;
    if (E.speed < 0.25) E.speed = 0.25;
    if (E.speed > 4.0) E.speed = 4.0;
    E.one_source = true;
    for (int i = 0; i < n; i++) {
        if (l->clips[i].source != l->clips[0].source) E.one_source = false;
        if (l->sources[l->clips[i].source].has_audio) E.any_audio = true;
        p->length_us += l->clips[i].out_us - l->clips[i].in_us;
    }
    E.out_us = (int64_t)llround((double)p->length_us / E.speed);
    E.out_s = (double)E.out_us / 1e6;
    int w = s0->width, h = s0->height;
    if (s0->rotation == 90 || s0->rotation == 270) { int t = w; w = h; h = t; }
    E.base_w = even_down(w);
    E.base_h = even_down(h);
    E.fps = (s0->fps_num > 0 && s0->fps_den > 0) ? (double)s0->fps_num / s0->fps_den : 30.0;
    E.pr = (int)o->preset;
    if (E.pr < 0 || E.pr > 3) E.pr = 1;
    E.hwdec = caps->hwdec && !o->no_hardware && !o->force;

    if (!add_temp(p, L"out.mp4")) return false;

    /* The first encoder is the step; each next one is the alternative of the one before. */
    VeditStep *prev = NULL;
    int64_t vbps0 = 0;
    for (int k = 0; k < nenc; k++) {
        Args a = { 0 };
        int ow = 0, oh = 0;
        int64_t vbps = 0;
        if (!encode_args(&E, encs[k], p, &a, &ow, &oh, &vbps)) { a_free(&a); return false; }
        if (k == 0) {
            if (!add_step(p, &a, E.out_us)) return false;
            prev = &p->steps[0];
            prev->enc = encs[0];
            p->out_width = ow;
            p->out_height = oh;
            vbps0 = vbps;
        } else {
            VeditStep *alt = calloc(1, sizeof *alt);
            if (!alt) { a_free(&a); return false; }
            alt->argv = a.v;
            alt->argc = a.n;
            alt->length_us = E.out_us;
            alt->enc = encs[k];
            prev->alt = alt;
            prev = alt;
        }
    }

    static const int audio_k[4] = { 192, 128, 96, 96 };
    int64_t audio_bps = E.any_audio ? (int64_t)audio_k[E.pr] * 1000 : 0;
    int64_t est = vbps0 + audio_bps;
    if (E.pr == VEDIT_SIZE) est = (int64_t)llround((double)(o->size_mb > 0 ? o->size_mb : 1) * 1024.0 * 1024.0 * 8.0 / (E.out_s > 0.001 ? E.out_s : 0.001));
    p->estimated_bytes = (uint64_t)((double)est * E.out_s / 8.0);
    p->length_us = E.out_us;   /* the length after the speed filter */
    p->has_audio = E.any_audio;
    return true;
}

/* ---- the builder ----------------------------------------------------------------------------------------------- */

bool vedit_plan_build(const VeditList *l, const VeditOptions *o, const VeditCaps *caps, const wchar_t *ffmpeg,
                      VeditPlan *p, char *err, int cap) {
    memset(p, 0, sizeof *p);
    p->list_index = -1;
    if (l->nclips == 0) { set_err(err, cap, "The timeline has no clip."); return false; }
    if (!ffmpeg || !ffmpeg[0] || wcslen(ffmpeg) >= VEDIT_PATH) { set_err(err, cap, "The path of ffmpeg isn't valid."); return false; }
    wcscpy(p->ffmpeg, ffmpeg);
    if (!o->encode) {
        VeditCopyCheck cc = vedit_copy_check(l);
        if (cc != VEDIT_COPY_OK) { set_err(err, cap, vedit_copy_check_text(cc)); return false; }
    } else if (!caps) {
        /* The encoder list of ffmpeg is not known (for example, "ffmpeg -encoders" failed). */
        set_err(err, cap, "ffmpeg has no encoder for this video.");
        return false;
    }

    const VeditSource *s0 = &l->sources[l->clips[0].source];
    wchar_t folder[VEDIT_PATH];
    if (o->folder && o->folder[0]) { wcsncpy(folder, o->folder, VEDIT_PATH - 1); folder[VEDIT_PATH - 1] = 0; }
    else if (!path_parent(s0->path, folder, VEDIT_PATH)) { set_err(err, cap, "The folder of the video isn't valid."); return false; }

    const wchar_t *leaf = path_leaf(s0->path);
    const wchar_t *src_ext = file_ext(leaf);
    const wchar_t *ext = o->encode ? L".mp4" : src_ext;
    wchar_t stem[400];
    size_t stem_len = wcslen(leaf) - wcslen(src_ext);
    if (stem_len > 399) stem_len = 399;
    wmemcpy(stem, leaf, stem_len);
    stem[stem_len] = 0;

    bool named = o->name && o->name[0];
    if (named) {
        /* Decision 10: the name never chooses the container. A known video extension that does not match the
         * container gets the extension of the container. Another extension stays in the name, and the extension
         * of the container goes after it. A matching extension stays as typed (also in another case). */
        const wchar_t *nx = file_ext(o->name);
        bool keep_nx = nx[0] && !_wcsicmp(nx, ext);
        bool drop_nx = nx[0] && !keep_nx && known_video_ext(nx);
        p->ext_changed = nx[0] && !keep_nx;
        wchar_t ns[400], next[40];
        size_t nl = wcslen(o->name) - (keep_nx || drop_nx ? wcslen(nx) : 0);
        if (nl > 399) nl = 399;
        wmemcpy(ns, o->name, nl);
        ns[nl] = 0;
        wcsncpy(next, keep_nx ? nx : ext, 39);
        next[39] = 0;
        if (!find_free(folder, ns, next, NULL, p->final_path, VEDIT_PATH)) { set_err(err, cap, "No free name was found."); return false; }
    } else if (!vedit_free_name(folder, stem, ext, p->final_path, VEDIT_PATH)) {
        set_err(err, cap, "No free name was found.");
        return false;
    }

    wchar_t guid[39], dir[100];
    if (!plat_guid_text(guid)) { set_err(err, cap, "Couldn't make a name for the folder."); return false; }
    guid[37] = 0;
    _snwprintf(dir, 99, L".conqueror-edit-%ls", guid + 1);
    dir[99] = 0;
    if (!path_join(p->temp_dir, VEDIT_PATH, folder, dir)) { set_err(err, cap, "The folder name is too long."); return false; }

    int n = l->nclips;
    p->steps = calloc((size_t)n + 2, sizeof *p->steps);
    p->temp_files = calloc((size_t)n + 3, sizeof *p->temp_files);
    if (!p->steps || !p->temp_files) { vedit_plan_free(p); set_err(err, cap, "There isn't enough memory."); return false; }
    for (int i = 0; i < n; i++) note_source(p, &l->sources[l->clips[i].source]);
    p->copy = !o->encode;
    p->nclips = n;

    bool ok = o->encode ? build_encode(l, o, caps, p, err, cap) : build_copy(l, p, ext, err, cap);
    if (!ok) {
        if (err && cap > 0 && !err[0]) set_err(err, cap, "Couldn't plan the export.");
        vedit_plan_free(p);
        return false;
    }
    return true;
}
