/* plan.c: the copy check and the plan builder (docs/plans/m13-video-edit.md, sections 2.4, 2.5 and 2.7).
 *
 * The builder makes the list of ffmpeg runs (the argument lists), the text of the concat list and the names of
 * the temporary files. It writes no file. It reads a folder only to find a free output name. */
#include "vedit_in.h"

enum { STEPS_MAX = VEDIT_JOURNAL_MAX_TEMP, TEXT_FIRST = 9001 };   /* the numbers of the text files: part9001.txt ... */

/* ---- small helpers --------------------------------------------------------------------------------------------- */

static void set_err(char *err, int cap, const char *text) {
    if (err && cap > 0) snprintf(err, (size_t)cap, "%s", text);
}

static int64_t half_frame(const VeditSource *s) { return vedit_min_clip_us(s) / 2; }

/* ---- filters --------------------------------------------------------------------------------------------------- */

int vedit_square_filter(const VeditSource *s, char *out, int cap) {
    if (cap > 0) out[0] = 0;
    if (cap <= 0 || s->coded_w <= 0 || s->coded_w == s->width) return 0;
    bool turned = s->rotation == 90 || s->rotation == 270;   /* ffmpeg turned the frame before the filters */
    return snprintf(out, (size_t)cap, "scale=%d:%d,setsar=1", turned ? s->height : s->width, turned ? s->width : s->height);
}

int vedit_video_filters(const VeditFilters *f, char *out, int cap) {
    char t[160];
    if (cap <= 0) return 0;
    out[0] = 0;
    if (f->steady) cat(out, cap, ",", "deshake=rx=32:ry=32:edge=mirror");
    if (f->crop_w > 0 && f->crop_h > 0) {
        snprintf(t, sizeof t, "crop=%d:%d:%d:%d", f->crop_w, f->crop_h, f->crop_x, f->crop_y);
        cat(out, cap, ",", t);
    }
    if (f->rotate == 90) cat(out, cap, ",", "transpose=1");
    else if (f->rotate == 180) cat(out, cap, ",", "hflip,vflip");
    else if (f->rotate == 270) cat(out, cap, ",", "transpose=2");
    if (f->flip_h) cat(out, cap, ",", "hflip");
    if (f->flip_v) cat(out, cap, ",", "vflip");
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
    case VEDIT_COPY_FILTERS: return "Copy isn't available because the edit changes the picture or the sound.";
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
    return !strcmp(a->container, b->container) && !strcmp(a->vcodec, b->vcodec) && a->width == b->width && a->coded_w == b->coded_w &&
           a->height == b->height && !strcmp(a->pix_fmt, b->pix_fmt) && !strcmp(a->v_time_base, b->v_time_base) &&
           !strcmp(a->acodec, b->acodec) && a->sample_rate == b->sample_rate && a->channels == b->channels &&
           a->has_audio == b->has_audio && a->rotation == b->rotation;
}

VeditCopyCheck vedit_copy_check(const VeditList *l) {
    if (l->nclips == 0) return VEDIT_COPY_EMPTY;
    if (vedit_needs_graph(l)) return VEDIT_COPY_FILTERS;
    for (int i = 0; i < l->nclips; i++)
        if (vedit_filters_active(&l->clips[i].fx)) return VEDIT_COPY_FILTERS;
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
        L".rm", L".rmvb", L".mxf", L".mp3", L".m4a", L".wav", L".gif", L".png"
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

/* The length of a name as the file system counts it: UTF-16 units, or the bytes of UTF-8 on Linux. */
static size_t name_units(const wchar_t *s) {
#ifdef _WIN32
    return wcslen(s);
#else
    size_t n = 0;
    for (; *s; s++) n += *s < 0x80 ? 1 : *s < 0x800 ? 2 : *s < 0x10000 ? 3 : 4;
    return n;
#endif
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
        size_t len = wcslen(stem), room = name_units(mid) + name_units(ext);
        if (len > 399) len = 399;
        wmemcpy(name, stem, len);
        name[len] = 0;
        while (len > 1 && name_units(name) + room > 255) {   /* a leaf has 255 units at most: the stem gets shorter */
            len--;
            if (((uint32_t)name[len] & 0xFC00) == 0xDC00 && len > 1) len--;   /* both halves of a pair */
            name[len] = 0;
        }
        _snwprintf(name + len, 599 - len, L"%ls%ls", mid, ext);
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
    for (int i = 0; i < p->ntexts; i++) free(p->texts[i].text);
    free(p->texts);
    memset(p, 0, sizeof *p);
    p->list_index = -1;
}

static bool add_step(VeditPlan *p, Args *a, int64_t length_us) {
    if (a->bad || p->nsteps >= STEPS_MAX) { a_free(a); return false; }
    VeditStep *s = &p->steps[p->nsteps++];
    s->argv = a->v;
    s->argc = a->n;
    s->length_us = length_us;
    memset(a, 0, sizeof *a);
    return true;
}

int vedit_plan_temp(VeditPlan *p, const wchar_t *name) {
    wchar_t full[VEDIT_PATH];
    if (p->ntemp >= VEDIT_JOURNAL_MAX_TEMP || !path_join(full, VEDIT_PATH, p->temp_dir, name)) return -1;
    wchar_t *d = w_dup(full);
    if (!d) return -1;
    p->temp_files[p->ntemp] = d;
    return p->ntemp++;
}

static bool add_temp(VeditPlan *p, const wchar_t *name) { return vedit_plan_temp(p, name) >= 0; }

/* The same text again (the command of the next encoder) gives the same file. */
int vedit_plan_text(VeditPlan *p, char *text) {
    for (int i = 0; i < p->ntexts; i++)
        if (!strcmp(p->texts[i].text, text)) { free(text); return p->texts[i].temp; }
    void *g = realloc(p->texts, (size_t)(p->ntexts + 1) * sizeof *p->texts);
    if (!g) { free(text); return -1; }
    p->texts = g;
    wchar_t name[32];
    _snwprintf(name, 31, L"part%d.txt", TEXT_FIRST + p->ntexts);
    name[31] = 0;
    int k = vedit_plan_temp(p, name);
    if (k < 0) { free(text); return -1; }
    p->texts[p->ntexts].temp = k;
    p->texts[p->ntexts++].text = text;
    return k;
}

static void note_source(VeditPlan *p, const wchar_t *path, uint64_t size, uint64_t mtime) {
    for (int i = 0; i < p->nsources; i++)
        if (!wcscmp(p->sources[i].path, path)) return;
    if (p->nsources >= VEDIT_MAX_SOURCES + VEDIT_MAX_ASSETS) return;
    wcscpy(p->sources[p->nsources].path, path);
    p->sources[p->nsources].size = size;
    p->sources[p->nsources].mtime = mtime;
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

/* ---- chapters ---------------------------------------------------------------------------------------------------- */

static void metadata_text(Buf *b, const char *s) {
    char one[3] = { 0 };
    for (; *s; s++) {
        if (strchr("=;#\\\n", *s)) { one[0] = '\\'; one[1] = *s; }
        else { one[0] = *s; one[1] = 0; }
        b_add(b, one);
    }
}

/* The containers that keep chapters. */
static bool ext_has_chapters(const wchar_t *ext) {
    static const wchar_t *const e[] = { L".mp4", L".m4v", L".mov", L".m4a", L".mkv", L".mk3d", L".webm" };
    for (int i = 0; i < (int)(sizeof e / sizeof e[0]); i++)
        if (!_wcsicmp(ext, e[i])) return true;
    return false;
}

/* The chapters of the sources at their new times, as an ffmetadata file. Returns its number in temp_files, or -1 when
 * there is no chapter. */
static int chapters_file(const VeditList *l, VeditPlan *p, const wchar_t *ext) {
    if (!ext_has_chapters(ext)) return -1;
    Buf b = { 0 };
    b_add(&b, ";FFMETADATA1\n");
    int64_t at = 0, open_start = 0, open_end = 0;
    const VeditChapter *open = NULL;
    int n = 0;
    for (int i = 0; i <= l->nclips; i++) {
        const VeditClip *c = i < l->nclips ? &l->clips[i] : NULL;
        const VeditSource *s = c ? &l->sources[c->source] : NULL;
        at -= c ? vedit_trans_len(l, i) : 0;
        for (int k = 0; k < (s ? s->nchapters : 1); k++) {
            const VeditChapter *ch = s && s->nchapters ? &s->chapters[c->fx.reverse ? s->nchapters - 1 - k : k] : NULL;
            int64_t from = 0, to = 0;
            if (ch) {
                int64_t a = ch->start_us, z = ch->end_us;   /* ffprobe gives them on the clock of the file, as the clips */
                if (a < c->in_us) a = c->in_us;
                if (z > c->out_us) z = c->out_us;
                if (z - a < 200000) continue;   /* a cut next to the edge of a chapter leaves a small part of it */
                double sp = vedit_clip_speed(c);
                from = at + (int64_t)((double)(c->fx.reverse ? c->out_us - z : a - c->in_us) / sp);
                to = at + (int64_t)((double)(c->fx.reverse ? c->out_us - a : z - c->in_us) / sp);
            }
            if (open && ch == open && from <= open_end + 1000) { open_end = to; continue; }   /* a split in a chapter */
            if (open) {
                b_fmt(&b, "[CHAPTER]\nTIMEBASE=1/1000000\nSTART=%lld\nEND=%lld\ntitle=", (long long)open_start,
                      (long long)open_end);
                metadata_text(&b, open->title);
                b_add(&b, "\n");
                n++;
            }
            open = ch;
            open_start = from;
            open_end = to;
        }
        if (c) at += vedit_clip_len(c);
    }
    if (!n || b.bad) { free(b.p); return -1; }
    return vedit_plan_text(p, b.p);
}

/* The options for the metadata of an output: the chapters of the file and nothing else, for example no chapters of the
 * music. The title and the date come from the first video (in: its input), not from the file of the chapters. */
static void chapters_map(Args *a, int chapters_in, int video_in) {
    char t[16];
    a_str(a, "-map_chapters");
    if (chapters_in < 0) { a_str(a, "-1"); return; }
    snprintf(t, sizeof t, "%d", chapters_in);
    a_str(a, t);
    snprintf(t, sizeof t, "%d", video_in);
    a_str(a, "-map_metadata"); a_str(a, t);
}

static void chapters_input(Args *a, const VeditPlan *p, int file) {
    if (file < 0) return;
    a_str(a, "-f"); a_str(a, "ffmetadata"); a_str(a, "-i"); a_path(a, p->temp_files[file]);
}

/* ---- stream copy ----------------------------------------------------------------------------------------------- */

void vedit_concat_path(Buf *b, const wchar_t *path) {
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
        /* ffmpeg chooses the container by the extension, and it does not know these. The final name keeps its own. */
        static const wchar_t *const same[][2] = {
            { L".mk3d", L".mkv" }, { L".divx", L".avi" }, { L".qt", L".mov" }, { L".mp4v", L".mp4" }, { L".tod", L".ts" },
            { L".trp", L".ts" }, { L".tp", L".ts" }, { L".mod", L".mpg" },
        };
        for (size_t i = 0; i < sizeof same / sizeof same[0]; i++) if (!_wcsicmp(ext, same[i][0])) { ext = same[i][1]; break; }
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
    /* The subtitles stay when all clips come from one source: its container can hold them. */
    bool subs = one_source && l->sources[l->clips[0].source].nsubs > 0;
    int chapters = chapters_file(l, p, ext);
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
        if (!multi) chapters_input(&a, p, chapters);
        a_str(&a, "-map"); a_str(&a, "0:v:0"); a_str(&a, "-map"); a_str(&a, "0:a?");
        if (subs) { a_str(&a, "-map"); a_str(&a, "0:s?"); }
        a_str(&a, "-map_chapters"); a_str(&a, !multi && chapters >= 0 ? "1" : "-1");
        if (!subs) a_str(&a, "-sn");
        a_str(&a, "-dn");
        a_str(&a, "-c"); a_str(&a, "copy"); a_str(&a, "-copypriorss"); a_str(&a, "0");
        a_str(&a, "-avoid_negative_ts"); a_str(&a, "make_zero");
        a_path(&a, p->temp_files[multi ? 1 + i : p->ntemp - 1]);
        if (!add_step(p, &a, c->out_us - c->in_us)) { free(list.p); return false; }

        if (multi) {
            char d[48];
            fmt_s(d, sizeof d, cut.b_pts - cut.a_pts);
            b_add(&list, "file '");
            vedit_concat_path(&list, p->temp_files[1 + i]);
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
        chapters_input(&a, p, chapters);
        a_str(&a, "-map"); a_str(&a, "0:v:0"); a_str(&a, "-map"); a_str(&a, "0:a?");
        if (subs) { a_str(&a, "-map"); a_str(&a, "0:s?"); }
        if (chapters >= 0) { a_str(&a, "-map_chapters"); a_str(&a, "1"); }
        a_str(&a, "-c"); a_str(&a, "copy");
        a_path(&a, p->temp_files[p->ntemp - 1]);
        if (!add_step(p, &a, p->length_us)) return false;
    }
    p->estimated_bytes = est;
    return true;
}

/* ---- encode ---------------------------------------------------------------------------------------------------- */

static int even_down(int v) { return v < 2 ? 2 : v & ~1; }

void vedit_atempo(char *out, size_t cap, double s) {
    char a[32];
    if (s >= 0.5 && s <= 2.0) { fmt_num(a, sizeof a, s); snprintf(out, cap, "atempo=%s", a); }
    else if (s < 0.5) { fmt_num(a, sizeof a, s / 0.5); snprintf(out, cap, "atempo=0.5,atempo=%s", a); }
    else { fmt_num(a, sizeof a, s / 2.0); snprintf(out, cap, "atempo=2,atempo=%s", a); }
}

/* ---- clips in reverse --------------------------------------------------------------------------------------------- */

/* The filter "reverse" keeps all of its frames in memory. So a clip in reverse is made in pieces, the last piece first,
 * each with no loss in a temporary file. The memory of one piece is 700 MB at most. */
enum { REV_PIECES = 200, REV_BYTES = 700 * 1000 * 1000, REV_PRE_S = 5 };

static void source_fps(const VeditSource *s, int *num, int *den) {
    *num = s->fps_num;
    *den = s->fps_den;
    if (*num <= 0 || *den <= 0 || (double)*num / *den > 300 || (double)*num / *den < 1) { *num = 30; *den = 1; }
}

/* The time of one frame, with the rate that the graph uses: a recording of a browser can say 1000 frames per second. */
static int64_t frame_us(const VeditSource *s) {
    int num, den;
    source_fps(s, &num, &den);
    return (1000000ll * den + num - 1) / num;
}

static bool reverse_steps(const VeditList *l, VeditPlan *p, VeditRev *rev, bool video, bool audio, char *err, int cap) {
    int part = 0;
    wchar_t name[32];
    for (int i = 0; i < l->nclips; i++) {
        const VeditClip *c = &l->clips[i];
        const VeditSource *s = &l->sources[c->source];
        rev[i].list = rev[i].sound = -1;
        if (!c->fx.reverse) continue;
        int64_t len = c->out_us - c->in_us;
        if (video) {
            int num, den;
            source_fps(s, &num, &den);
            double fps = (double)num / den;
            int64_t frames = (int64_t)llround((double)len / 1e6 * fps);
            if (frames < 1) frames = 1;
            int stored = s->coded_w > 0 ? s->coded_w : s->width;
            int64_t piece = (int64_t)(REV_BYTES / ((double)stored * s->height * (strstr(s->pix_fmt, "10") ? 3.0 : 1.5) + 1));
            if (piece < 1) piece = 1;
            if (piece > (int64_t)(fps * 10) && fps >= 1) piece = (int64_t)(fps * 10);
            if ((frames + piece - 1) / piece > REV_PIECES || p->ntemp > VEDIT_JOURNAL_MAX_TEMP - REV_PIECES - 80) {
                set_err(err, cap, "A clip is too long to play in reverse. Split it, or make it shorter.");
                return false;
            }
            Buf list = { 0 };
            b_add(&list, "ffconcat version 1.0\n");
            for (int64_t end = frames; end > 0; end -= piece) {
                int64_t from = end > piece ? end - piece : 0, n = end - from;
                /* The piece starts some time before its first frame: a video with a changing frame rate can have no frame in it. */
                int64_t pre = (int64_t)(fps * REV_PRE_S);
                int64_t most = from + (int64_t)((double)(c->in_us - s->start_us) / 1e6 * fps);   /* also before the clip */
                if (pre > most) pre = most;
                if (pre < 0) pre = 0;
                int64_t at = c->in_us + (int64_t)llround((double)(from - pre) / fps * 1e6), dur = (int64_t)llround((double)n / fps * 1e6);
                _snwprintf(name, 31, L"part%d.mkv", ++part);
                name[31] = 0;
                int k = vedit_plan_temp(p, name);
                Args a = { 0 };
                if (k < 0) { free(list.p); return false; }
                a_common(&a);
                vedit_input(&a, s, at, dur + (int64_t)llround((double)pre / fps * 1e6), false);
                a_str(&a, "-an"); a_str(&a, "-sn"); a_str(&a, "-dn"); a_str(&a, "-map_chapters"); a_str(&a, "-1"); a_str(&a, "-vf");
                a_fmt(&a, "fps=%d/%d:start_time=0,tpad=stop=-1:stop_mode=clone,trim=start_frame=%lld:end_frame=%lld,setpts=PTS-STARTPTS,reverse", num, den,
                      (long long)pre, (long long)(pre + n));
                a_str(&a, "-c:v"); a_str(&a, "ffv1"); a_str(&a, "-level"); a_str(&a, "3"); a_str(&a, "-slices"); a_str(&a, "16");
                a_path(&a, p->temp_files[k]);
                if (!add_step(p, &a, dur)) { free(list.p); return false; }
                b_fmt(&list, "file 'part%d.mkv'\nduration %.6f\n", part, (double)n / fps);
                p->temp_bytes += (uint64_t)((double)n * stored * s->height * 0.75);
            }
            if (list.bad) { free(list.p); return false; }
            rev[i].list = vedit_plan_text(p, list.p);
            if (rev[i].list < 0) return false;
        }
        if (audio && s->has_audio) {
            _snwprintf(name, 31, L"part%d.wav", ++part);
            name[31] = 0;
            int k = vedit_plan_temp(p, name);
            Args a = { 0 };
            if (k < 0) return false;
            a_common(&a);
            vedit_input(&a, s, c->in_us, len, false);
            a_str(&a, "-vn"); a_str(&a, "-sn"); a_str(&a, "-dn"); a_str(&a, "-map_chapters"); a_str(&a, "-1"); a_str(&a, "-af");
            a_fmt(&a, "aresample=48000:first_pts=0,aformat=channel_layouts=stereo,apad,atrim=end_sample=%lld,areverse",
                  (long long)llround((double)len / 1e6 * 48000));
            a_str(&a, "-c:a"); a_str(&a, "pcm_s16le"); a_str(&a, "-rf64"); a_str(&a, "auto");
            a_path(&a, p->temp_files[k]);
            if (!add_step(p, &a, len)) return false;
            rev[i].sound = k;
            p->temp_bytes += (uint64_t)((double)len / 1e6 * 192000);
        }
    }
    return true;
}

/* What the encode needs to know to write the command line of one encoder. */
typedef struct Enc1 {
    const VeditList *l;
    const VeditOptions *o;
    const VeditCaps *caps;
    double speed, fps;
    int fps_num, fps_den;
    int64_t out_us;
    double out_s;
    bool one_source, any_audio, hwdec, graph;
    int base_w, base_h;   /* the picture size of the first source, even (the join of other sources) */
    int pr, chapters;
    int ntracks, tracks[32];   /* the audio streams of the output: numbers of the streams in each clip */
    const VeditRev *rev;
    const wchar_t *out;
} Enc1;

/* The size with the short side o->height. */
static void fit_height(int height, int *w, int *h) {
    if (height <= 0) return;
    int sw = *w, sh = *h;
    if (sw >= sh) { *h = height; *w = (int)lround((double)sw * height / sh); }
    else { *w = height; *h = (int)lround((double)sh * height / sw); }
}

/* Adds -filter_complex. A long graph goes into a text file, because Windows limits a command line to 32767 characters. */
static bool add_graph(VeditPlan *p, Args *a, Buf *g) {
    if (g->bad) { free(g->p); return false; }
    size_t all = g->n;
    for (int i = 0; i < a->n; i++) all += wcslen(a->v[i]) + 3;
    if (all < 30000) { a_str(a, "-filter_complex"); a_str(a, g->p); free(g->p); return true; }
    int k = vedit_plan_text(p, g->p);
    if (k < 0) return false;
    a_str(a, "-/filter_complex"); a_path(a, p->temp_files[k]);
    return true;
}

/* The start of the label of an audio stream in the graph: "" for the first one, then "t1", "t2"... */
static const char *track_name(int k, char out[16]) {
    if (k) snprintf(out, 16, "t%d", k);
    else out[0] = 0;
    return out;
}

/* The command line of the encode with encoder e. w, h: the size of the picture. vbps: the video rate. */
static bool encode_args(const Enc1 *E, VeditEnc e, VeditPlan *p, Args *a, int *ow, int *oh, int64_t *vbps) {
    const VeditList *l = E->l;
    const VeditOptions *o = E->o;
    const VeditClip *c0 = &l->clips[0];
    const VeditFilters *f = &c0->fx;   /* without the composed graph, only a single clip has filters */
    const VeditSource *s0 = &l->sources[c0->source];
    const VeditEncInfo *info = vedit_enc_info(e);
    int n = l->nclips;
    bool d3d12 = info->family == VEDIT_FAM_D3D12, vaapi = info->family == VEDIT_FAM_VAAPI;

    /* The size of the picture, step by step. */
    int w, h;
    vedit_clip_size(s0, f, &w, &h);
    char scale_text[160] = "";
    if (o->height > 0) {
        fit_height(o->height, &w, &h);
        w = even_down(w);
        h = even_down(h);
        snprintf(scale_text, sizeof scale_text, "scale=%d:%d", w, h);
    }
    if (e == VEDIT_ENC_OPENH264 && (w > 4096 || h > 2304)) {
        double k = fmin(4096.0 / w, 2304.0 / h);
        w = even_down((int)(w * k));
        h = even_down((int)(h * k));
        strcpy(scale_text, "scale=w=4096:h=2304:force_original_aspect_ratio=decrease:force_divisible_by=2");
    }
    if (o->preset == VEDIT_SMALL && o->height <= 0 && h > 720) {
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
    char vfx[900] = "", afx[400] = "", t[96], t2[48];
    double speed = E->speed, out_s = E->out_s;
    if (!E->graph) {
        vedit_video_filters(f, vfx, (int)sizeof vfx);
        if (scale_text[0]) cat(vfx, (int)sizeof vfx, ",", scale_text);
        if (speed != 1.0) { fmt_num(t2, sizeof t2, speed); snprintf(t, sizeof t, "setpts=PTS/%s", t2); cat(vfx, (int)sizeof vfx, ",", t); }
        if (o->fps_num > 0) { snprintf(t, sizeof t, "fps=%d/%d", E->fps_num, E->fps_den); cat(vfx, (int)sizeof vfx, ",", t); }
        if (f->fade_in_s > 0) { fmt_num(t2, sizeof t2, f->fade_in_s); snprintf(t, sizeof t, "fade=t=in:st=0:d=%s", t2); cat(vfx, (int)sizeof vfx, ",", t); }
        if (f->fade_out_s > 0) {
            char st[48];
            double at = out_s - f->fade_out_s;
            fmt_num(st, sizeof st, at < 0 ? 0 : at);
            fmt_num(t2, sizeof t2, f->fade_out_s);
            snprintf(t, sizeof t, "fade=t=out:st=%s:d=%s", st, t2);
            cat(vfx, (int)sizeof vfx, ",", t);
        }
        if (speed != 1.0) { vedit_atempo(t, sizeof t, speed); cat(afx, (int)sizeof afx, ",", t); }
        char snd[300];
        if (vedit_sound_filters(f, out_s, snd, (int)sizeof snd)) cat(afx, (int)sizeof afx, ",", snd);
        if (f->gain_db + f->loud_db > 0 && f->loud_db != 0) cat(afx, (int)sizeof afx, ",", "alimiter=limit=0.97:level=false:latency=true");
    }
    /* Direct3D 12 and VAAPI take frames in the memory of the card: the last filter copies them there. */
    if (d3d12 || vaapi) cat(vfx, (int)sizeof vfx, ",", "format=nv12,hwupload");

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
    chapters_input(a, p, E->chapters);
    int c_in = E->chapters >= 0 ? 1 : 0;   /* the chapters are input 0: the graph counts its inputs after it */
    const char *vlast = vfx[0] ? "vc" : "v", *alast = afx[0] ? "ac" : "a";
    char tn[16];
    Buf g = { 0 };
    if (E->graph) {
        VeditGraph G = { l, p, E->rev, true, E->any_audio, E->hwdec, w, h, E->fps_num, E->fps_den, c_in };
        if (!vedit_graph(&G, a, &g, vlast, alast)) { free(g.p); return false; }
    } else {
        int nsilent = 0;
        for (int i = 0; i < n; i++) {
            const VeditClip *c = &l->clips[i];
            vedit_input(a, &l->sources[c->source], c->in_us, c->out_us - c->in_us, E->hwdec);
        }
        int silent_index[VEDIT_MAX_CLIPS];
        for (int i = 0; E->any_audio && i < n; i++) {
            silent_index[i] = -1;
            if (l->sources[l->clips[i].source].has_audio) continue;
            char tt[48];
            fmt_s(tt, sizeof tt, l->clips[i].out_us - l->clips[i].in_us);
            a_str(a, "-f"); a_str(a, "lavfi"); a_str(a, "-t"); a_str(a, tt);
            a_str(a, "-i"); a_str(a, "anullsrc=r=48000:cl=stereo");
            silent_index[i] = n + nsilent++;
        }
        for (int i = 0; i < n; i++) {
            const VeditSource *s = &l->sources[l->clips[i].source];
            char norm[360];
            int k = vedit_square_filter(s, norm, 64);
            if (k) norm[k++] = ',';
            if (E->one_source) snprintf(norm + k, sizeof norm - (size_t)k, "setsar=1,format=yuv420p");
            else {
                snprintf(norm + k, sizeof norm - (size_t)k,
                         "scale=%d:%d:force_original_aspect_ratio=decrease,pad=%d:%d:(ow-iw)/2:(oh-ih)/2,fps=%d/%d,"
                         "setsar=1,format=yuv420p", E->base_w, E->base_h, E->base_w, E->base_h, E->fps_num, E->fps_den);
            }
            if (g.n) b_add(&g, ";");
            if (n == 1) b_fmt(&g, "[%d:v:0]%s[%s]", c_in, norm, vlast);
            else b_fmt(&g, "[%d:v:0]%s[v%d]", i + c_in, norm, i);
            if (E->any_audio) {
                int ai = (s->has_audio ? i : silent_index[i]) + c_in;
                for (int t0 = 0; t0 < E->ntracks; t0++) {
                    b_fmt(&g, ";[%d:a:%d]aresample=48000,aformat=channel_layouts=stereo", ai, s->has_audio ? E->tracks[t0] : 0);
                    if (n == 1) b_fmt(&g, "[%s%s]", track_name(t0, tn), alast);
                    else b_fmt(&g, "[%sa%d]", track_name(t0, tn), i);
                }
            }
        }
        if (n > 1) {
            b_add(&g, ";");
            for (int i = 0; i < n; i++) {
                b_fmt(&g, "[v%d]", i);
                for (int k = 0; k < E->ntracks; k++) b_fmt(&g, "[%sa%d]", track_name(k, tn), i);
            }
            b_fmt(&g, "concat=n=%d:v=1:a=%d[%s]", n, E->ntracks, vlast);
            for (int k = 0; k < E->ntracks; k++) b_fmt(&g, "[%s%s]", track_name(k, tn), alast);
        }
    }
    if (vfx[0]) b_fmt(&g, ";[vc]%s[v]", vfx);
    for (int k = 0; k < E->ntracks && afx[0]; k++) { b_fmt(&g, ";[%sac]%s", track_name(k, tn), afx); b_fmt(&g, "[%sa]", tn); }
    if (!add_graph(p, a, &g)) return false;
    a_str(a, "-map"); a_str(a, "[v]");
    for (int k = 0; k < E->ntracks; k++) { a_str(a, "-map"); a_fmt(a, "[%sa]", track_name(k, tn)); }
    chapters_map(a, E->chapters >= 0 ? 0 : -1, c_in);
    for (int k = 0; k < E->ntracks && E->ntracks > 1; k++) {   /* the language and the name of each stream */
        a_fmt(a, "-map_metadata:s:a:%d", k);
        a_fmt(a, "%d:s:a:%d", c_in, E->tracks[k]);
    }

    /* The encoder. The rate in bits for each pixel and frame (in thousandths) is for H.264; HEVC and AV1 need less
     * for the same quality. */
    static const int factor_milli[4] = { 140, 80, 45, 80 };
    static const int crf[3] = { 18, 23, 28 }, qv[3] = { 3, 5, 8 };
    static const int audio_k[4] = { 192, 128, 96, 96 };
    int pr = E->pr;
    double codec_k = info->codec == VEDIT_HEVC ? 0.7 : info->codec == VEDIT_AV1 ? 0.6 : 1.0;
    int64_t video_bps = (int64_t)llround((double)w * h * E->fps * factor_milli[pr] / 1000.0 * codec_k);
    int64_t audio_bps = (int64_t)audio_k[pr] * 1000 * E->ntracks;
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
    a_path(a, E->out);
    return !a->bad;
}

static bool build_encode(const VeditList *l, const VeditOptions *o, const VeditCaps *caps, VeditPlan *p,
                         char *err, int cap) {
    int n = l->nclips;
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
    E.graph = vedit_needs_graph(l);
    E.speed = vedit_clip_speed(&l->clips[0]);
    E.one_source = true;
    E.any_audio = l->music.on != 0;
    for (int i = 0; i < n; i++) {
        if (l->clips[i].source != l->clips[0].source) E.one_source = false;
        if (l->sources[l->clips[i].source].has_audio) E.any_audio = true;
    }
    /* The cuts and the filters of one video go to each of its audio streams. A mix has one sound: the first stream. */
    if (E.any_audio) {
        E.ntracks = 1;
        if (E.one_source && !E.graph) {
            int k = 0;
            for (int i = 0; i < 32; i++) if (s0->audio_tracks >> i & 1) E.tracks[k++] = i;
            if (k) E.ntracks = k;
        }
    }
    E.out_us = p->length_us = vedit_length(l);
    E.out_s = (double)E.out_us / 1e6;
    int w = s0->width, h = s0->height;
    if (s0->rotation == 90 || s0->rotation == 270) { int t = w; w = h; h = t; }
    E.base_w = even_down(w);
    E.base_h = even_down(h);
    source_fps(s0, &E.fps_num, &E.fps_den);
    if (o->fps_num > 0 && o->fps_den > 0) { E.fps_num = o->fps_num; E.fps_den = o->fps_den; }
    E.fps = (double)E.fps_num / E.fps_den;
    E.pr = (int)o->preset;
    if (E.pr < 0 || E.pr > 3) E.pr = 1;
    E.hwdec = caps->hwdec && !o->no_hardware && !o->force;
    /* A small file for a long video has no room for more sounds: the picture gets three quarters at least, or one sound stays. */
    if (E.pr == VEDIT_SIZE && E.ntracks > 1 &&
        E.ntracks * 96000.0 * E.out_s > (o->size_mb > 0 ? o->size_mb : 1) * 1024.0 * 1024.0 * 8.0 / 4) E.ntracks = 1;

    VeditRev *rev = calloc((size_t)n, sizeof *rev);
    if (!rev) return false;
    E.rev = rev;
    wchar_t out_path[VEDIT_PATH];
    if (!path_join(out_path, VEDIT_PATH, p->temp_dir, L"out.mp4") || !reverse_steps(l, p, rev, true, true, err, cap)) {
        free(rev);
        return false;
    }
    E.out = out_path;
    E.chapters = chapters_file(l, p, L".mp4");

    /* The first encoder is the step; each next one is the alternative of the one before. */
    VeditStep *prev = NULL;
    int64_t vbps0 = 0;
    for (int k = 0; k < nenc; k++) {
        Args a = { 0 };
        int ow = 0, oh = 0;
        int64_t vbps = 0;
        if (!encode_args(&E, encs[k], p, &a, &ow, &oh, &vbps)) { a_free(&a); free(rev); return false; }
        if (k == 0) {
            if (!add_step(p, &a, E.out_us)) { free(rev); return false; }
            prev = &p->steps[p->nsteps - 1];
            prev->enc = encs[0];
            p->out_width = ow;
            p->out_height = oh;
            vbps0 = vbps;
        } else {
            VeditStep *alt = calloc(1, sizeof *alt);
            if (!alt) { a_free(&a); free(rev); return false; }
            alt->argv = a.v;
            alt->argc = a.n;
            alt->length_us = E.out_us;
            alt->enc = encs[k];
            prev->alt = alt;
            prev = alt;
        }
    }
    free(rev);
    if (!add_temp(p, L"out.mp4")) return false;   /* the output is the last file */

    static const int audio_k[4] = { 192, 128, 96, 96 };
    int64_t audio_bps = (int64_t)audio_k[E.pr] * 1000 * E.ntracks;
    int64_t est = vbps0 + audio_bps;
    if (E.pr == VEDIT_SIZE) est = (int64_t)llround((double)(o->size_mb > 0 ? o->size_mb : 1) * 1024.0 * 1024.0 * 8.0 / (E.out_s > 0.001 ? E.out_s : 0.001));
    p->estimated_bytes = (uint64_t)((double)est * E.out_s / 8.0);
    p->has_audio = E.any_audio;
    return true;
}

/* ---- sound, GIF and a picture ------------------------------------------------------------------------------------- */

const char *vedit_caps_problem(const VeditCaps *caps, const VeditList *l) {
    unsigned no = caps ? caps->no_filter : 0;
    if (!no) return NULL;
    for (int i = 0; i < l->novers; i++)
        if (l->overs[i].kind == VEDIT_OVER_TITLE && (no & VEDIT_NO_TITLE)) return "This ffmpeg can't write titles. Remove the titles.";
    for (int i = 0; i < l->nclips; i++) {
        if (vedit_trans_len(l, i) > 0 && (no & VEDIT_NO_TRANS)) return "This ffmpeg can't make transitions. Remove the transitions.";
        if (l->clips[i].fx.steady && (no & VEDIT_NO_STEADY)) return "This ffmpeg can't steady a video. Turn off Steady.";
        if (l->clips[i].fx.reverse && (no & VEDIT_NO_REVERSE)) return "This ffmpeg can't play a clip in reverse. Turn off Reverse.";
    }
    if (l->music.on && l->music.duck && (no & VEDIT_NO_DUCK)) return "This ffmpeg can't lower the music under speech. Turn that off.";
    return NULL;
}

static bool build_sound(const VeditList *l, const VeditOptions *o, const VeditCaps *caps, VeditPlan *p, const wchar_t *ext, char *err, int cap) {
    bool any = l->music.on != 0;
    for (int i = 0; i < l->nclips; i++) any = any || l->sources[l->clips[i].source].has_audio;
    if (!any) { set_err(err, cap, "The video has no sound."); return false; }
    if (o->sound == VEDIT_MP3 && caps && caps->no_mp3) { set_err(err, cap, "This ffmpeg can't make MP3 files. Use M4A or WAV."); return false; }
    VeditRev *rev = calloc((size_t)l->nclips, sizeof *rev);
    wchar_t name[32], out[VEDIT_PATH];
    _snwprintf(name, 31, L"out%ls", ext);
    name[31] = 0;
    bool ok = rev && path_join(out, VEDIT_PATH, p->temp_dir, name) && reverse_steps(l, p, rev, false, true, err, cap);
    Args a = { 0 };
    Buf g = { 0 };
    if (ok) {
        VeditGraph G = { l, p, rev, false, true, false, 0, 0, 30, 1, 0 };
        a_common(&a);
        ok = vedit_graph(&G, &a, &g, "v", "a");
        if (ok) ok = add_graph(p, &a, &g);
        else free(g.p);
    }
    free(rev);
    if (!ok) { a_free(&a); return false; }
    p->length_us = vedit_length(l);
    a_str(&a, "-map"); a_str(&a, "[a]"); a_str(&a, "-map_chapters"); a_str(&a, "-1"); a_str(&a, "-c:a");
    double bps = 192000;
    if (o->sound == VEDIT_WAV) { a_str(&a, "pcm_s16le"); a_str(&a, "-rf64"); a_str(&a, "auto"); bps = 1536000; }
    else {
        a_str(&a, o->sound == VEDIT_MP3 ? "libmp3lame" : "aac"); a_str(&a, "-b:a"); a_str(&a, "192k");
        if (o->sound == VEDIT_M4A) { a_str(&a, "-movflags"); a_str(&a, "+faststart"); }
    }
    a_path(&a, out);
    if (!add_step(p, &a, p->length_us)) return false;
    p->has_audio = true;
    p->estimated_bytes = (uint64_t)((double)p->length_us / 1e6 * bps / 8);
    return add_temp(p, name);
}

/* Two runs: the colors of the whole video, then the GIF with them. One run would keep all frames in memory. */
static bool build_gif(const VeditList *l, const VeditOptions *o, VeditPlan *p, char *err, int cap) {
    int w, h, num = o->fps_num > 0 ? o->fps_num : 15, den = o->fps_num > 0 && o->fps_den > 0 ? o->fps_den : 1;
    vedit_canvas(l, &w, &h);
    int height = o->height;
    if (height <= 0 && (w < h ? w : h) > 480) height = 480;
    fit_height(height, &w, &h);
    w = even_down(w);
    h = even_down(h);
    VeditRev *rev = calloc((size_t)l->nclips, sizeof *rev);
    wchar_t pal[VEDIT_PATH], out[VEDIT_PATH];
    bool ok = rev && path_join(pal, VEDIT_PATH, p->temp_dir, L"part8000.png") && path_join(out, VEDIT_PATH, p->temp_dir, L"out.gif") &&
              reverse_steps(l, p, rev, true, false, err, cap);
    p->length_us = vedit_length(l);
    for (int run = 0; run < 2 && ok; run++) {
        Args a = { 0 };
        Buf g = { 0 };
        VeditGraph G = { l, p, rev, true, false, false, w, h, num, den, run };
        a_common(&a);
        if (run) { a_str(&a, "-protocol_whitelist"); a_str(&a, "file"); a_str(&a, "-i"); a_path(&a, pal); }
        ok = vedit_graph(&G, &a, &g, "vc", "a");
        if (!ok) { free(g.p); a_free(&a); break; }
        b_add(&g, run ? ";[vc][0:v:0]paletteuse=dither=bayer:bayer_scale=4:diff_mode=rectangle[v]" : ";[vc]palettegen=stats_mode=diff[v]");
        ok = add_graph(p, &a, &g);
        a_str(&a, "-map"); a_str(&a, "[v]"); a_str(&a, "-map_chapters"); a_str(&a, "-1");
        if (run) { a_str(&a, "-loop"); a_str(&a, "0"); }
        else { a_str(&a, "-frames:v"); a_str(&a, "1"); a_str(&a, "-update"); a_str(&a, "1"); }
        a_path(&a, run ? out : pal);
        if (!ok) a_free(&a);
        else ok = add_step(p, &a, p->length_us);
    }
    free(rev);
    if (!ok) return false;
    p->out_width = w;
    p->out_height = h;
    p->estimated_bytes = (uint64_t)((double)w * h * 0.25 * (double)p->length_us / 1e6 * num / den);
    return add_temp(p, L"part8000.png") && add_temp(p, L"out.gif");
}

/* Cuts the part of clip c before `before` and after `after` (offsets on the timeline) away. A fade that is cut goes. */
static void trim_clip(VeditClip *c, int64_t before, int64_t after) {
    int64_t len = vedit_clip_len(c), a = c->in_us, b = c->out_us;
    VeditClip k = *c;
    if (after < len) {
        int64_t t = vedit_clip_source_time(&k, after);
        if (k.fx.reverse) a = t; else b = t;
        c->fx.fade_out_s = 0;
    }
    if (before > 0) {
        int64_t t = vedit_clip_source_time(&k, before);
        if (k.fx.reverse) b = t; else a = t;
        c->fx.fade_in_s = 0;
    }
    c->in_us = a;
    c->out_us = b;
}

/* The picture at a time: only the clips at that time, cut to a short part around it, so that ffmpeg does not decode the
 * whole video. */
static bool build_frame(const VeditList *l, const VeditOptions *o, VeditPlan *p, char *err, int cap) {
    int64_t t = o->at_us, total = vedit_length(l);
    int64_t frame = frame_us(&l->sources[l->clips[0].source]);
    if (t > total - frame) t = total - frame;
    if (t < 0) t = 0;
    VeditMix m;
    vedit_mix_at(l, t, &m);
    VeditList *k = m.n ? calloc(1, sizeof *k) : NULL;
    if (!k) return false;
    *k = *l;   /* it shares the sources; only its clips are its own */
    VeditClip two[2];
    k->clips = two;
    k->nclips = m.n;
    k->music.on = 0;
    int w, h;
    vedit_canvas(l, &w, &h);
    int64_t tr = m.n == 2 ? vedit_trans_len(l, m.clip[1]) : 0, origin = 0;
    for (int i = 0; i < m.n; i++) {
        const VeditClip *c = &l->clips[m.clip[i]];
        int64_t start = vedit_clip_start(l, m.clip[i]), len = vedit_clip_len(c), off = t - start;
        /* some frames before the time: a video with a lower frame rate has no frame right at the time */
        int64_t own = frame_us(&l->sources[c->source]), before = off - (3 * (own > frame ? own : frame) > 1000000 ? 3 * (own > frame ? own : frame) : 1000000), after = off + 4 * frame;
        if (before < 0) before = 0;
        if (i == 1 || off < (int64_t)(c->fx.fade_in_s * 1e6)) before = 0;
        if ((m.n == 2 && i == 0) || len - off < (int64_t)(c->fx.fade_out_s * 1e6)) after = len;
        if (m.n == 2 && i == 0 && before > len - 2 * tr - frame) before = len - 2 * tr - frame > 0 ? len - 2 * tr - frame : 0;
        if (m.n == 2 && i == 1 && after < len && after < 2 * tr + frame) after = 2 * tr + frame;
        if (after > len) after = len;
        if (after - before < frame) before = after > frame ? after - frame : 0;
        two[i] = *c;
        if (i == 0) two[i].trans = VEDIT_TRANS_NONE;
        trim_clip(&two[i], before, after);
        if (i == 0) origin = start + before;
    }
    for (int i = 0; i < k->novers; i++) { k->overs[i].start_us -= origin; k->overs[i].end_us -= origin; }
    VeditRev rev[2];
    wchar_t out[VEDIT_PATH];
    bool ok = path_join(out, VEDIT_PATH, p->temp_dir, L"out.png") && reverse_steps(k, p, rev, true, false, err, cap);
    Args a = { 0 };
    Buf g = { 0 };
    int num, den;
    source_fps(&l->sources[l->clips[0].source], &num, &den);
    if (ok) {
        VeditGraph G = { k, p, rev, true, false, false, w, h, num, den, 0 };
        a_common(&a);
        ok = vedit_graph(&G, &a, &g, "v", "a");
        if (ok) ok = add_graph(p, &a, &g);
        else free(g.p);
    }
    free(k);
    if (!ok) { a_free(&a); return false; }
    a_str(&a, "-map"); a_str(&a, "[v]"); a_str(&a, "-map_chapters"); a_str(&a, "-1");
    if (t - origin > frame / 2) { char ss[48]; fmt_s(ss, sizeof ss, t - origin - frame / 2); a_str(&a, "-ss"); a_str(&a, ss); }
    a_str(&a, "-frames:v"); a_str(&a, "1"); a_str(&a, "-update"); a_str(&a, "1");
    a_path(&a, out);
    p->length_us = frame;
    if (!add_step(p, &a, frame)) return false;
    p->out_width = w;
    p->out_height = h;
    p->estimated_bytes = (uint64_t)w * (uint64_t)h * 2;
    return add_temp(p, L"out.png");
}

/* ---- the builder ----------------------------------------------------------------------------------------------- */

bool vedit_plan_build(const VeditList *l, const VeditOptions *o, const VeditCaps *caps, const wchar_t *ffmpeg,
                      VeditPlan *p, char *err, int cap) {
    memset(p, 0, sizeof *p);
    p->list_index = -1;
    if (l->nclips == 0) { set_err(err, cap, "The timeline has no clip."); return false; }
    if (!ffmpeg || !ffmpeg[0] || wcslen(ffmpeg) >= VEDIT_PATH) { set_err(err, cap, "The path of ffmpeg isn't valid."); return false; }
    wcscpy(p->ffmpeg, ffmpeg);
    p->what = o->what;
    const char *problem = vedit_caps_problem(caps, l);
    if (problem) { set_err(err, cap, problem); return false; }
    if (o->what != VEDIT_OUT_VIDEO) {
        if (o->what == VEDIT_OUT_GIF && caps && (caps->no_filter & VEDIT_NO_GIF)) { set_err(err, cap, "This ffmpeg can't make a GIF."); return false; }
    } else if (!o->encode) {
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
    static const wchar_t *const sound_ext[VEDIT_SOUNDS] = { L".mp3", L".m4a", L".wav" };
    const wchar_t *ext = o->what == VEDIT_OUT_SOUND ? sound_ext[o->sound >= 0 && o->sound < VEDIT_SOUNDS ? o->sound : 0]
                       : o->what == VEDIT_OUT_GIF ? L".gif" : o->what == VEDIT_OUT_FRAME ? L".png" : o->encode ? L".mp4" : src_ext;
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
    } else if (o->what == VEDIT_OUT_VIDEO ? !vedit_free_name(folder, stem, ext, p->final_path, VEDIT_PATH)
                                          : !find_free(folder, stem, ext, NULL, p->final_path, VEDIT_PATH)) {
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
    p->steps = calloc(STEPS_MAX, sizeof *p->steps);
    p->temp_files = calloc(VEDIT_JOURNAL_MAX_TEMP, sizeof *p->temp_files);
    if (!p->steps || !p->temp_files) { vedit_plan_free(p); set_err(err, cap, "There isn't enough memory."); return false; }
    for (int i = 0; i < n; i++) {
        const VeditSource *s = &l->sources[l->clips[i].source];
        note_source(p, s->path, s->size, s->mtime);
    }
    for (int i = 0; i < l->nassets; i++) {   /* only the music and the pictures that the edit uses */
        bool used = l->music.on && l->music.asset == i;
        for (int k = 0; k < l->novers; k++) used = used || (l->overs[k].kind == VEDIT_OVER_PICTURE && l->overs[k].asset == i);
        if (used) note_source(p, l->assets[i].path, l->assets[i].size, l->assets[i].mtime);
    }
    p->copy = o->what == VEDIT_OUT_VIDEO && !o->encode;
    p->nclips = n;

    bool ok = o->what == VEDIT_OUT_SOUND ? build_sound(l, o, caps, p, ext, err, cap)
              : o->what == VEDIT_OUT_GIF ? build_gif(l, o, p, err, cap)
              : o->what == VEDIT_OUT_FRAME ? build_frame(l, o, p, err, cap)
              : o->encode ? build_encode(l, o, caps, p, err, cap) : build_copy(l, p, ext, err, cap);
    if (!ok) {
        if (err && cap > 0 && !err[0]) set_err(err, cap, "Couldn't plan the export.");
        vedit_plan_free(p);
        return false;
    }
    for (int i = 0; i < p->nsteps; i++) {
        if (vedit_run_fits(p->ffmpeg, (const wchar_t *const *)p->steps[i].argv, p->steps[i].argc)) continue;
        vedit_plan_free(p);
        set_err(err, cap, "This edit has too many clips for one export. Export it in two parts, then join the two videos.");
        return false;
    }
    return true;
}
