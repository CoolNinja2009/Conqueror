/* graph.c: the filter graph of an edit that has more than cuts (docs/notes/video-editor.md, section "The composed graph").
 *
 * Each clip gets its own chain of filters, then a fixed number of frames and samples. Thus the picture and the sound stay
 * together over many clips: clip i has round(end * fps) - round(start * fps) frames, and the same count of samples at
 * 48000 Hz, so that no rounding error adds up. Then the clips are joined (concat, or xfade and acrossfade for a
 * transition), the titles and the pictures go on top, and the music goes below the sound.
 *
 * Text of the user never goes into the graph: a title is in a text file of the temporary folder (drawtext reads it with
 * expansion=none). ffmpeg runs in that folder, so the graph has only the name of the file. */
#include "vedit_in.h"
#include "plat_proc.h"

#define RATE 48000

bool vedit_decode_on_gpu(const VeditSource *s) {
    if (!strcmp(s->vcodec, "hevc") || !strcmp(s->vcodec, "av1") || !strcmp(s->vcodec, "vp9")) return true;
    return !strcmp(s->vcodec, "h264") && (int64_t)s->width * s->height >= 3840LL * 2160LL;
}

void vedit_input(Args *a, const VeditSource *s, int64_t from, int64_t len, bool hwdec) {
    char t[48];
    int64_t start = from - s->start_us - 500;
    a_str(a, "-protocol_whitelist"); a_str(a, "file");
    if (hwdec && vedit_decode_on_gpu(s)) { a_str(a, "-hwaccel"); a_str(a, VEDIT_HWDEC); }
    if (start > 0) { fmt_s(t, sizeof t, start); a_str(a, "-ss"); a_str(a, t); }
    fmt_s(t, sizeof t, len);
    a_str(a, "-t"); a_str(a, t);
    a_str(a, "-i"); a_path(a, s->path);
}

bool vedit_needs_graph(const VeditList *l) {
    if (l->novers > 0 || l->music.on) return true;
    bool fx = false;
    for (int i = 0; i < l->nclips; i++) {
        if (l->clips[i].fx.reverse || vedit_trans_len(l, i) > 0) return true;
        fx = fx || vedit_filters_active(&l->clips[i].fx);
    }
    return fx && l->nclips > 1;
}

/* ---- titles ----------------------------------------------------------------------------------------------------- */

static void font_text(int font, char *out, size_t cap) {
#ifdef _WIN32
    static const wchar_t *const files[VEDIT_FONTS] = { L"segoeui.ttf", L"segoeuib.ttf", L"georgia.ttf", L"consola.ttf" };
    wchar_t win[260], path[400], api[420];
    if (plat_env_get(L"WINDIR", win, 260) <= 0) wcscpy(win, L"C:\\Windows");
    _snwprintf(path, 399, L"%ls\\Fonts\\%ls", win, files[font >= 0 && font < VEDIT_FONTS ? font : 0]);
    path[399] = 0;
    path_for_api(api, 420, path);
    if (plat_attrs(api) != PLAT_ATTR_INVALID && !wcschr(path, L'\'')) {
        char u[1200];
        u8_from_w(u, (int)sizeof u, path, -1);
        size_t n = (size_t)snprintf(out, cap, "fontfile='");
        for (const char *c = u; *c && n + 4 < cap; c++) {
            if (*c == ':') { out[n++] = '\\'; out[n++] = ':'; }
            else out[n++] = *c == '\\' ? '/' : *c;
        }
        snprintf(out + n, cap - n, "'");
        return;
    }
#endif
    static const char *const names[] = { "Sans", "Sans\\:bold", "Serif", "Mono" };
    snprintf(out, cap, "font='%s'", names[font >= 0 && font < VEDIT_FONTS ? font : 0]);
}

int vedit_title_filter(const VeditOver *o, int h, const char *text_file, bool timed, char *out, int cap) {
    char font[1300], size[32], x[32], y[32], op[32], box[96] = "", when[400] = "", align[24] = "";
    font_text(o->font, font, sizeof font);
    int px = (int)lround(o->size * h);
    if (px < 6) px = 6;
    snprintf(size, sizeof size, "%d", px);
    fmt_num(x, sizeof x, o->x);
    fmt_num(y, sizeof y, o->y);
    fmt_num(op, sizeof op, o->opacity);
    if (o->box) snprintf(box, sizeof box, ":box=1:boxcolor=black@0.55:boxborderw=%d", px / 3 + 1);
    if (strchr(o->text, '\n')) snprintf(align, sizeof align, ":text_align=C");
    if (timed) {
        char s[48], e[48], f[32];
        fmt_s(s, sizeof s, o->start_us);
        fmt_s(e, sizeof e, o->end_us);
        fmt_num(f, sizeof f, VEDIT_TITLE_FADE_S);
        int n = 0;
        if (o->fade)
            n = snprintf(when, sizeof when, ":alpha='%s*clip((t-(%s))/%s,0,1)*clip((%s-t)/%s,0,1)'", op, s, f, e, f);
        else if (o->opacity < 1) n = snprintf(when, sizeof when, ":alpha=%s", op);
        snprintf(when + n, sizeof when - (size_t)n, ":enable='gte(t,%s)*lt(t,%s)'", s, e);
    }
    return snprintf(out, (size_t)cap,
                    "drawtext=%s:textfile=%s:expansion=none:fontsize=%s:fontcolor=0x%06X:x=w*%s-tw/2:y=h*%s-th/2%s%s%s", font,
                    text_file, size, (unsigned)(o->color & 0xFFFFFF), x, y, align, box, when);
}

/* ---- the chains of a clip ---------------------------------------------------------------------------------------- */

static int64_t frame_at(const VeditGraph *G, int64_t us) {
    return (int64_t)llround((double)us / 1e6 * G->fps_num / G->fps_den);
}
static int64_t sample_at(int64_t us) { return (int64_t)llround((double)us / 1e6 * RATE); }

typedef struct Span { int64_t start, end; } Span;   /* a clip on the timeline */

static void video_chain(const VeditGraph *G, int i, Span sp, int input, Buf *g) {
    const VeditClip *c = &G->l->clips[i];
    const VeditSource *s = &G->l->sources[c->source];
    char fx[600], n1[48], n2[48];
    int w, h;
    b_fmt(g, "[%d:v:0]", input);
    if (vedit_square_filter(s, fx, (int)sizeof fx)) { b_add(g, fx); b_add(g, ","); }
    if (vedit_video_filters(&c->fx, fx, (int)sizeof fx)) { b_add(g, fx); b_add(g, ","); }
    vedit_clip_size(s, &c->fx, &w, &h);
    if (w != G->w || h != G->h)
        b_fmt(g, "scale=%d:%d:force_original_aspect_ratio=decrease:force_divisible_by=2,pad=%d:%d:(ow-iw)/2:(oh-ih)/2,",
              G->w, G->h, G->w, G->h);
    b_add(g, "setsar=1,format=yuv420p,");
    double speed = vedit_clip_speed(c);
    if (speed != 1.0) { fmt_num(n1, sizeof n1, speed); b_fmt(g, "setpts=PTS/%s,", n1); }
    int64_t frames = frame_at(G, sp.end) - frame_at(G, sp.start);
    if (frames < 1) frames = 1;
    /* the last frame stays when the source ends early, then exactly the frames of the clip */
    b_fmt(g, "fps=%d/%d:start_time=0,tpad=stop=-1:stop_mode=clone,trim=end_frame=%lld", G->fps_num, G->fps_den,
          (long long)frames);
    double len_s = (double)(sp.end - sp.start) / 1e6;
    if (c->fx.fade_in_s > 0) { fmt_num(n1, sizeof n1, c->fx.fade_in_s); b_fmt(g, ",fade=t=in:st=0:d=%s", n1); }
    if (c->fx.fade_out_s > 0) {
        double at = len_s - c->fx.fade_out_s;
        fmt_num(n1, sizeof n1, at < 0 ? 0 : at);
        fmt_num(n2, sizeof n2, c->fx.fade_out_s);
        b_fmt(g, ",fade=t=out:st=%s:d=%s", n1, n2);
    }
    b_fmt(g, ",settb=AVTB[v%d]", i);
}

int vedit_sound_filters(const VeditFilters *f, double len_s, char *out, int cap) {
    char n1[48], n2[48], t[120];
    out[0] = 0;
    double db = f->gain_db + f->loud_db;
    if (f->mute) cat(out, cap, ",", "volume=0");
    else if (db != 0.0) { fmt_num(n1, sizeof n1, db); snprintf(t, sizeof t, "volume=%sdB", n1); cat(out, cap, ",", t); }
    if (f->fade_in_s > 0) { fmt_num(n1, sizeof n1, f->fade_in_s); snprintf(t, sizeof t, "afade=t=in:st=0:d=%s", n1); cat(out, cap, ",", t); }
    if (f->fade_out_s > 0) {
        double at = len_s - f->fade_out_s;
        fmt_num(n1, sizeof n1, at < 0 ? 0 : at);
        fmt_num(n2, sizeof n2, f->fade_out_s);
        snprintf(t, sizeof t, "afade=t=out:st=%s:d=%s", n1, n2);
        cat(out, cap, ",", t);
    }
    return (int)strlen(out);
}

static void audio_chain(const VeditGraph *G, int i, Span sp, int input, Buf *g) {
    const VeditClip *c = &G->l->clips[i];
    char fx[400], t[96];
    b_fmt(g, "[%d:a:0]aresample=%d:first_pts=0,aformat=sample_fmts=fltp:channel_layouts=stereo", input, RATE);
    double speed = vedit_clip_speed(c);
    if (speed != 1.0) { vedit_atempo(t, sizeof t, speed); b_fmt(g, ",%s", t); }
    if (vedit_sound_filters(&c->fx, (double)(sp.end - sp.start) / 1e6, fx, (int)sizeof fx)) b_fmt(g, ",%s", fx);
    int64_t n = sample_at(sp.end) - sample_at(sp.start);
    b_fmt(g, ",apad,atrim=end_sample=%lld[a%d]", (long long)(n < 1 ? 1 : n), i);
}

/* ---- the join ---------------------------------------------------------------------------------------------------- */

/* Joins the clips of one kind (v or a). The label of the result goes to out. */
static void join(const VeditGraph *G, const Span *sp, bool video, Buf *g, char *out, size_t cap) {
    int n = G->l->nclips;
    const char *k = video ? "v" : "a";
    int64_t done = 0;   /* frames or samples of the result up to now */
    char cur[24] = "";
    for (int i = 0; i < n;) {
        int e = i + 1;   /* clips i..e-1 follow each other with no transition */
        while (e < n && vedit_trans_len(G->l, e) <= 0) e++;
        char part[24];
        int64_t len = 0;
        for (int j = i; j < e; j++)
            len += video ? frame_at(G, sp[j].end) - frame_at(G, sp[j].start) : sample_at(sp[j].end) - sample_at(sp[j].start);
        if (e - i == 1) snprintf(part, sizeof part, "%s%d", k, i);
        else {
            snprintf(part, sizeof part, "%sj%d", k, i);
            b_add(g, ";");
            for (int j = i; j < e; j++) b_fmt(g, "[%s%d]", k, j);
            b_fmt(g, "concat=n=%d:v=%d:a=%d[%s]", e - i, video ? 1 : 0, video ? 0 : 1, part);
        }
        if (!cur[0]) { snprintf(cur, sizeof cur, "%s", part); done = len; }
        else {
            char next[24], o[48], d[48];
            snprintf(next, sizeof next, "%sx%d", k, i);
            if (video) {
                int64_t over = frame_at(G, sp[i - 1].end) - frame_at(G, sp[i].start);
                if (over < 1) over = 1;
                double fps = (double)G->fps_num / G->fps_den;
                if (G->l->clips[i].trans == VEDIT_TRANS_BLACK) {
                    /* The first part goes to black in one half of the time, then the second part comes from black. */
                    int64_t h = over / 2, keep = done - (over - h);
                    b_fmt(g, ";[%s]trim=end_frame=%lld,fade=t=out:st=%.6f:d=%.6f,settb=AVTB[%sb]", cur, (long long)keep, (double)(keep - h) / fps,
                          (double)(h > 0 ? h : 1) / fps, next);
                    b_fmt(g, ";[%s]trim=start_frame=%lld,setpts=PTS-STARTPTS,fade=t=in:st=0:d=%.6f,settb=AVTB[%sc]", part, (long long)h,
                          (double)(over - h) / fps, next);
                    b_fmt(g, ";[%sb][%sc]concat=n=2:v=1:a=0,fps=%d/%d,settb=AVTB[%s]", next, next, G->fps_num, G->fps_den, next);
                } else {
                    snprintf(d, sizeof d, "%.6f", (double)over / fps);
                    snprintf(o, sizeof o, "%.6f", (double)(done - over) / fps);
                    b_fmt(g, ";[%s][%s]xfade=transition=fade:duration=%s:offset=%s,settb=AVTB,fps=%d/%d,settb=AVTB[%s]", cur, part, d, o,
                          G->fps_num, G->fps_den, next);
                }
                done += len - over;
            } else {
                int64_t over = sample_at(sp[i - 1].end) - sample_at(sp[i].start);
                if (over < 1) over = 1;
                b_fmt(g, ";[%s][%s]acrossfade=ns=%lld:c1=tri:c2=tri[%s]", cur, part, (long long)over, next);
                done += len - over;
            }
            snprintf(cur, sizeof cur, "%s", next);
        }
        i = e;
    }
    snprintf(out, cap, "%s", cur);
}

/* ---- the whole graph --------------------------------------------------------------------------------------------- */

#define MUSIC_PARTS 64
#define MUSIC_MEMORY_US 600000000ll   /* aloop keeps the music in memory: 10 minutes at most */

bool vedit_graph(const VeditGraph *G, Args *a, Buf *g, const char *vout, const char *aout) {
    const VeditList *l = G->l;
    int n = l->nclips, ninputs = G->first;
    Span *sp = calloc((size_t)n + 1, sizeof *sp);
    int *vin = calloc((size_t)n + 1, sizeof *vin), *ain = calloc((size_t)n + 1, sizeof *ain);
    if (!sp || !vin || !ain) { free(sp); free(vin); free(ain); return false; }
    int64_t total = vedit_length(l);
    char t[64];

    /* The inputs of the clips. */
    int64_t at = 0;
    for (int i = 0; i < n; i++) {
        const VeditClip *c = &l->clips[i];
        const VeditSource *s = &l->sources[c->source];
        at -= vedit_trans_len(l, i);
        sp[i].start = at;
        at += vedit_clip_len(c);
        sp[i].end = at;
        bool rev = c->fx.reverse && G->rev;
        vin[i] = ain[i] = -1;
        if (rev) {
            if (G->video) {
                a_str(a, "-protocol_whitelist"); a_str(a, "file"); a_str(a, "-f"); a_str(a, "concat"); a_str(a, "-safe");
                a_str(a, "0"); a_str(a, "-i"); a_path(a, G->p->temp_files[G->rev[i].list]);
                vin[i] = ninputs++;
            }
            if (G->audio && G->rev[i].sound >= 0) {
                a_str(a, "-protocol_whitelist"); a_str(a, "file"); a_str(a, "-i"); a_path(a, G->p->temp_files[G->rev[i].sound]);
                ain[i] = ninputs++;
            }
        } else if (G->video || s->has_audio) {
            vedit_input(a, s, c->in_us, c->out_us - c->in_us, G->hwdec && G->video);
            vin[i] = ninputs++;
            if (s->has_audio) ain[i] = vin[i];
        }
        if (G->audio && ain[i] < 0) {
            fmt_s(t, sizeof t, c->out_us - c->in_us);
            a_str(a, "-f"); a_str(a, "lavfi"); a_str(a, "-t"); a_str(a, t); a_str(a, "-i"); a_str(a, "anullsrc=r=48000:cl=stereo");
            ain[i] = ninputs++;
        }
    }

    for (int i = 0; i < n; i++) {
        if (G->video) { if (g->n) b_add(g, ";"); video_chain(G, i, sp[i], vin[i], g); }
        if (G->audio) { if (g->n) b_add(g, ";"); audio_chain(G, i, sp[i], ain[i], g); }
    }

    bool ok = true;
    if (G->video) {
        char cur[24];
        join(G, sp, true, g, cur, sizeof cur);
        for (int i = 0; i < l->novers && ok; i++) {
            const VeditOver *o = &l->overs[i];
            if (o->start_us >= total || o->end_us <= 0 || o->opacity <= 0) continue;
            if (o->kind == VEDIT_OVER_TITLE) {
                if (!o->text[0]) continue;
                char *copy = malloc(strlen(o->text) + 1), f[2200], file[64];
                if (!copy) { ok = false; break; }
                strcpy(copy, o->text);
                int k = vedit_plan_text(G->p, copy);
                if (k < 0) { ok = false; break; }
                u8_from_w(file, (int)sizeof file, path_leaf(G->p->temp_files[k]), -1);
                vedit_title_filter(o, G->h, file, true, f, (int)sizeof f);
                b_fmt(g, ";[%s]%s[o%d]", cur, f, i);
            } else {
                if (o->asset < 0 || o->asset >= l->nassets) continue;
                char x[32], y[32], op[32], s[48], e[48];
                a_str(a, "-protocol_whitelist"); a_str(a, "file"); a_str(a, "-i"); a_path(a, l->assets[o->asset].path);
                int in = ninputs++;
                int w = (int)lround(o->size * G->w);
                if (w < 2) w = 2;
                fmt_num(x, sizeof x, o->x);
                fmt_num(y, sizeof y, o->y);
                fmt_num(op, sizeof op, o->opacity);
                fmt_s(s, sizeof s, o->start_us);
                fmt_s(e, sizeof e, o->end_us);
                b_fmt(g, ";[%d:v:0]trim=end_frame=1,format=rgba,scale=%d:-1", in, w);
                if (o->opacity < 1) b_fmt(g, ",colorchannelmixer=aa=%s", op);
                b_fmt(g, "[p%d];[%s][p%d]overlay=x=W*%s-w/2:y=H*%s-h/2:eof_action=repeat:enable='gte(t,%s)*lt(t,%s)',format=yuv420p[o%d]",
                      i, cur, i, x, y, s, e, i);
            }
            snprintf(cur, sizeof cur, "o%d", i);
        }
        b_fmt(g, ";[%s]null[%s]", cur, vout);
    }
    if (G->audio && ok) {
        char cur[24];
        join(G, sp, false, g, cur, sizeof cur);
        const VeditMusic *m = &l->music;
        bool loud = false;
        for (int i = 0; i < n; i++) loud = loud || l->clips[i].fx.gain_db + l->clips[i].fx.loud_db > 0;
        if (m->on && m->asset >= 0 && m->asset < l->nassets && m->at_us < total) {
            const VeditAsset *as = &l->assets[m->asset];
            int64_t dur = as->duration_us - m->in_us, play = total - m->at_us;
            if (dur < 1000) dur = 1000;
            if (!m->loop && play > dur) play = dur;
            bool again = play > dur, memory = again && dur <= MUSIC_MEMORY_US;
            int parts = again && !memory ? (int)((play + dur - 1) / dur) : 1;
            if (parts > MUSIC_PARTS) parts = MUSIC_PARTS;
            int first = ninputs;
            for (int k = 0; k < parts; k++) {
                a_str(a, "-protocol_whitelist"); a_str(a, "file");
                if (m->in_us > 0) { fmt_s(t, sizeof t, m->in_us); a_str(a, "-ss"); a_str(a, t); }
                a_str(a, "-vn"); a_str(a, "-i"); a_path(a, as->path);
                ninputs++;
            }
            b_add(g, ";");
            for (int k = 0; k < parts; k++) b_fmt(g, "[%d:a:0]", first + k);
            if (parts > 1) b_fmt(g, "concat=n=%d:v=0:a=1,", parts);
            b_fmt(g, "aresample=%d:first_pts=0,aformat=sample_fmts=fltp:channel_layouts=stereo", RATE);
            if (memory) b_add(g, ",aloop=loop=-1:size=2147483647");
            b_fmt(g, ",atrim=end_sample=%lld", (long long)sample_at(play));
            VeditFilters f;
            char fx[400];
            vedit_filters_reset(&f);
            f.gain_db = m->gain_db;
            f.fade_in_s = m->fade_in_s;
            f.fade_out_s = m->fade_out_s;
            if (vedit_sound_filters(&f, (double)play / 1e6, fx, (int)sizeof fx)) b_fmt(g, ",%s", fx);
            if (m->at_us > 0) b_fmt(g, ",adelay=%lldS:all=1", (long long)sample_at(m->at_us));
            b_fmt(g, ",apad,atrim=end_sample=%lld[m]", (long long)sample_at(total));
            if (m->duck)
                b_fmt(g, ";[%s]asplit=2[as][ak];[m][ak]sidechaincompress=threshold=0.02:ratio=10:attack=80:release=900[md];"
                         "[as][md]", cur);
            else b_fmt(g, ";[%s][m]", cur);
            b_add(g, "amix=inputs=2:duration=first:dropout_transition=0:normalize=0[mix]");
            strcpy(cur, "mix");
            loud = true;
        }
        /* the limiter stops a sum or a gain from going over the maximum */
        if (loud) b_fmt(g, ";[%s]alimiter=limit=0.97:level=false:latency=true[%s]", cur, aout);
        else b_fmt(g, ";[%s]anull[%s]", cur, aout);
    }
    free(sp);
    free(vin);
    free(ain);
    return ok && !g->bad && !a->bad;
}
