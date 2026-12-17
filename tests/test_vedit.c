/* The core of the video editor (src/vedit/): the edit list, the keyframe index, the parsers, the copy check and the
 * plan builder. It needs no ffmpeg: the sources are made by hand and the keys come from canned text. The plan
 * builder writes no file; only the free name test reads a fixture folder under %TEMP%. */
#include "test.h"
#include "vedit.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

/* ---- helpers --------------------------------------------------------------------------------------------------- */

static void w2u(const wchar_t *w, char *out, int cap) {
    WideCharToMultiByte(CP_UTF8, 0, w, -1, out, cap, NULL, NULL);
}

/* Seconds text with 6 decimals, as ffprobe prints it. */
static void tfmt(char *out, size_t cap, int64_t us) {
    snprintf(out, cap, "%s%lld.%06lld", us < 0 ? "-" : "", (long long)(llabs(us) / 1000000),
             (long long)(llabs(us) % 1000000));
}

/* Keys for nsec seconds, one for each second: key s has PTS base + s, DTS PTS - 0.066667 and the packet before
 * it has DTS PTS - 0.1 (so key 4 gives B.prev_dts 3.900000 and B.dts 3.933333 at base 0). */
static void gen_keys(VeditKeys *k, int64_t base, int nsec, bool done, int64_t end_us) {
    for (int s = 0; s < nsec; s++) {
        int64_t pts = base + (int64_t)s * 1000000;
        char line[160], a[32], b[32];
        if (s > 0) {
            tfmt(a, sizeof a, pts - 300000);
            tfmt(b, sizeof b, pts - 100000);
            snprintf(line, sizeof line, "%s,%s,__\n", a, b);
            vedit_keys_feed(k, line, strlen(line));
        }
        tfmt(a, sizeof a, pts);
        tfmt(b, sizeof b, pts - 66667);
        snprintf(line, sizeof line, "%s,%s,K__\n", a, b);
        vedit_keys_feed(k, line, strlen(line));
    }
    if (done) vedit_keys_done(k, end_us);
}

static VeditSource mk_source(const wchar_t *path, int64_t start_us, int64_t dur_us, int w, int h, bool audio) {
    VeditSource s;
    memset(&s, 0, sizeof s);
    wcscpy(s.path, path);
    s.size = 8000000;
    s.mtime = 1234;
    s.start_us = start_us;
    s.duration_us = dur_us;
    s.width = w;
    s.height = h;
    s.fps_num = 30;
    s.fps_den = 1;
    strcpy(s.container, "mov,mp4,m4a,3gp,3g2,mj2");
    strcpy(s.vcodec, "mpeg4");
    strcpy(s.pix_fmt, "yuv420p");
    strcpy(s.v_time_base, "1/15360");
    if (audio) {
        s.has_audio = true;
        strcpy(s.acodec, "aac");
        s.sample_rate = 48000;
        s.channels = 2;
    }
    return s;
}

/* A list with one source of nsec seconds and a finished scan. */
static VeditList *mk_list(const wchar_t *path, int64_t start_us, int nsec, bool keys_done) {
    VeditList *l = vedit_list_new();
    VeditSource s = mk_source(path, start_us, (int64_t)nsec * 1000000, 320, 240, true);
    s.keys = vedit_keys_new();
    gen_keys(s.keys, start_us, nsec, keys_done, start_us + (int64_t)nsec * 1000000);
    vedit_add_source(l, &s);
    return l;
}

static VeditCaps caps_of(bool x264, bool oh264, bool mf, bool mpeg4) {
    VeditCaps c = { x264, oh264, mf, mpeg4, true };
    return c;
}

/* The arguments of a step, joined with one space. */
static void join_step(const VeditStep *st, char *out, int cap) {
    out[0] = 0;
    for (int i = 0; i < st->argc; i++) {
        char t[4096];
        w2u(st->argv[i], t, sizeof t);
        if (i) strncat(out, " ", (size_t)cap - strlen(out) - 1);
        strncat(out, t, (size_t)cap - strlen(out) - 1);
    }
}

/* The value after an option in a step, or "". */
static const char *arg_after(const VeditStep *st, const char *opt, char *buf, int cap) {
    buf[0] = 0;
    for (int i = 0; i + 1 < st->argc; i++) {
        char t[64];
        w2u(st->argv[i], t, sizeof t);
        if (!strcmp(t, opt)) { w2u(st->argv[i + 1], buf, cap); return buf; }
    }
    return buf;
}

static bool has_text(const char *hay, const char *needle) { return strstr(hay, needle) != NULL; }

static VeditPlan *build(const VeditList *l, bool encode, VeditPreset preset, int size_mb, const VeditCaps *caps,
                        const wchar_t *folder, const wchar_t *name, char *err, bool expect_ok) {
    VeditPlan *p = vedit_plan_new();
    VeditOptions o = { encode, preset, size_mb, folder, name };
    bool ok = vedit_plan_build(l, &o, caps, L"C:\\ff\\ffmpeg.exe", p, err, 256);
    CHECK(ok == expect_ok);
    if (ok != expect_ok) printf("    error text: %s\n", err);
    return p;
}

#define SRC L"C:\\vid\\clip.mp4"

/* ---- parsers --------------------------------------------------------------------------------------------------- */

TEST(t_parse_time) {
    int64_t v = 0;
    CHECK(vedit_parse_time_us("8.000000", &v) && v == 8000000);
    CHECK(vedit_parse_time_us("0.033333", &v) && v == 33333);
    CHECK(vedit_parse_time_us("-0.066667", &v) && v == -66667);
    CHECK(vedit_parse_time_us("2", &v) && v == 2000000);
    CHECK(vedit_parse_time_us("5.479", &v) && v == 5479000);
    CHECK(vedit_parse_time_us("12345.678901", &v) && v == 12345678901ll);
    CHECK(vedit_parse_time_us(".5", &v) && v == 500000);
    CHECK(vedit_parse_time_us("1.0000004", &v) && v == 1000000);   /* more than 6 decimals: round */
    CHECK(vedit_parse_time_us("1.0000005", &v) && v == 1000001);
    CHECK(vedit_parse_time_us(" 3.5\r", &v) && v == 3500000);
    CHECK(!vedit_parse_time_us("N/A", &v));
    CHECK(!vedit_parse_time_us("", &v));
    CHECK(!vedit_parse_time_us("-", &v));
    CHECK(!vedit_parse_time_us("1.2x", &v));
    CHECK(!vedit_parse_time_us("1e3", &v));
}

static const char FLAT_MP4[] =
    "streams.stream.0.index=0\n"
    "streams.stream.0.codec_name=\"mpeg4\"\n"
    "streams.stream.0.codec_type=\"video\"\n"
    "streams.stream.0.width=320\n"
    "streams.stream.0.height=240\n"
    "streams.stream.0.pix_fmt=\"yuv420p\"\n"
    "streams.stream.0.r_frame_rate=\"30/1\"\n"
    "streams.stream.0.time_base=\"1/15360\"\n"
    "streams.stream.0.side_data_list.side_data.0.rotation=-90\n"
    "streams.stream.1.index=1\n"
    "streams.stream.1.codec_name=\"aac\"\n"
    "streams.stream.1.codec_type=\"audio\"\n"
    "streams.stream.1.sample_rate=\"48000\"\n"
    "streams.stream.1.channels=2\n"
    "streams.stream.1.time_base=\"1/48000\"\n"
    "format.format_name=\"mov,mp4,m4a,3gp,3g2,mj2\"\n"
    "format.start_time=\"0.000000\"\n"
    "format.duration=\"8.000000\"\n";

static const char FLAT_MKV[] =
    "streams.stream.0.index=0\r\n"
    "streams.stream.0.codec_name=\"h264\"\r\n"
    "streams.stream.0.codec_type=\"video\"\r\n"
    "streams.stream.0.width=1920\r\n"
    "streams.stream.0.height=1080\r\n"
    "streams.stream.0.pix_fmt=\"yuv420p\"\r\n"
    "streams.stream.0.r_frame_rate=\"30000/1001\"\r\n"
    "streams.stream.0.time_base=\"1/1000\"\r\n"
    "format.format_name=\"matroska,webm\"\r\n"
    "format.start_time=\"5.479000\"\r\n"
    "format.duration=\"12.500000\"\r\n";

static const char FLAT_AUDIO_ONLY[] =
    "streams.stream.0.index=0\n"
    "streams.stream.0.codec_name=\"mp3\"\n"
    "streams.stream.0.codec_type=\"audio\"\n"
    "streams.stream.0.sample_rate=\"44100\"\n"
    "streams.stream.0.channels=2\n"
    "format.format_name=\"mp3\"\n"
    "format.start_time=\"0.000000\"\n"
    "format.duration=\"60.000000\"\n";

TEST(t_parse_source) {
    VeditSource s;
    CHECK(vedit_parse_source(FLAT_MP4, &s));
    CHECK(s.width == 320 && s.height == 240);
    CHECK(s.fps_num == 30 && s.fps_den == 1);
    CHECK(!strcmp(s.vcodec, "mpeg4") && !strcmp(s.pix_fmt, "yuv420p") && !strcmp(s.v_time_base, "1/15360"));
    CHECK(s.has_audio && !strcmp(s.acodec, "aac") && s.sample_rate == 48000 && s.channels == 2);
    CHECK(!strcmp(s.container, "mov,mp4,m4a,3gp,3g2,mj2"));
    CHECK(s.start_us == 0 && s.duration_us == 8000000);
    CHECK(s.rotation == 270);   /* -90 */

    CHECK(vedit_parse_source(FLAT_MKV, &s));
    CHECK(s.width == 1920 && s.height == 1080 && s.fps_num == 30000 && s.fps_den == 1001);
    CHECK(!s.has_audio && s.acodec[0] == 0);
    CHECK(s.start_us == 5479000 && s.duration_us == 12500000 && s.rotation == 0);
    CHECK(!strcmp(s.container, "matroska,webm"));

    CHECK(!vedit_parse_source(FLAT_AUDIO_ONLY, &s));
    CHECK(!vedit_parse_source("", &s));
}

TEST(t_parse_encoders) {
    static const char WITH[] =
        "Encoders:\n V..... = Video\n A..... = Audio\n ------\n"
        " V....D libx264              libx264 H.264 / AVC / MPEG-4 AVC / MPEG-4 part 10 (codec h264)\n"
        " V....D libx264rgb           libx264 H.264 / AVC / MPEG-4 AVC / MPEG-4 part 10 RGB (codec h264)\n"
        " V....D mpeg4                MPEG-4 part 2\n"
        " A....D aac                  AAC (Advanced Audio Coding)\n";
    static const char WITHOUT[] =
        "Encoders:\n ------\n"
        " V....D libx264rgb           libx264 H.264 RGB (codec h264)\n"
        " V....D libopenh264          OpenH264 H.264 / AVC (codec h264)\n"
        " V....D h264_mf              H264 via MediaFoundation (codec h264)\n"
        " A....D aac                  AAC (Advanced Audio Coding)\n";
    VeditCaps c;
    vedit_parse_encoders(WITH, &c);
    CHECK(c.libx264 && !c.libopenh264 && !c.h264_mf && c.mpeg4 && c.aac);
    vedit_parse_encoders(WITHOUT, &c);
    CHECK(!c.libx264 && c.libopenh264 && c.h264_mf && !c.mpeg4 && c.aac);
    vedit_parse_encoders("", &c);
    CHECK(!c.libx264 && !c.libopenh264 && !c.h264_mf && !c.mpeg4 && !c.aac);
}

/* ---- keys ------------------------------------------------------------------------------------------------------ */

TEST(t_keys_feed) {
    VeditKeys *k = vedit_keys_new();
    VeditKey key;
    /* Text cut in the middle of a line, and in the middle of a number. */
    const char *text = "0.000000,-0.066667,K__\n0.133333,0.100000,__\n2.000000,1.933333,K__\n3.2";
    size_t n = strlen(text);
    for (size_t i = 0; i < n; i += 5) vedit_keys_feed(k, text + i, n - i < 5 ? n - i : 5);
    CHECK(vedit_keys_count(k) == 2);
    CHECK(vedit_keys_get(k, 0, &key) && key.pts_us == 0 && key.dts_us == -66667 && key.has_dts);
    CHECK(vedit_keys_get(k, 1, &key) && key.pts_us == 2000000 && key.dts_us == 1933333 && key.prev_dts_us == 100000);
    CHECK(key.has_dts);
    CHECK(vedit_keys_covered(k) == 2000000);
    vedit_keys_feed(k, "00,3.1,K\n", 9);   /* ends the line "3.200,3.1,K": a key at 3.2 */
    CHECK(vedit_keys_count(k) == 3);
    CHECK(vedit_keys_get(k, 2, &key) && key.pts_us == 3200000);
    CHECK(!vedit_keys_is_done(k));
    vedit_keys_free(k);

    /* N/A values, CRLF, the older "packet," prefix, and a last line without a line ending. */
    k = vedit_keys_new();
    const char *na = "0.000000,0.000000,K_\r\n"
                     "1.000000,N/A,__\r\n"
                     "2.000000,1.900000,K_\r\n"        /* the packet before has no DTS: has_dts false */
                     "N/A,N/A,K_\r\n"                   /* no PTS: no key */
                     "packet,3.000000,N/A,K_\r\n"       /* its own DTS is N/A: has_dts false */
                     "4.000000,3.900000,_";             /* not a key, no line ending */
    vedit_keys_feed(k, na, strlen(na));
    CHECK(vedit_keys_count(k) == 3);
    CHECK(vedit_keys_get(k, 0, &key) && key.has_dts);
    CHECK(vedit_keys_get(k, 1, &key) && key.pts_us == 2000000 && !key.has_dts);
    CHECK(vedit_keys_get(k, 2, &key) && key.pts_us == 3000000 && !key.has_dts);
    CHECK(vedit_keys_covered(k) == 3000000);   /* the last line has no line ending yet */
    vedit_keys_done(k, 9000000);
    CHECK(vedit_keys_is_done(k) && vedit_keys_covered(k) == 9000000);
    vedit_keys_free(k);
}

TEST(t_keys_snap) {
    VeditKeys *k = vedit_keys_new();
    gen_keys(k, 0, 8, false, 0);   /* keys at 0..7, not done: covered up to 7.0 */
    int64_t out = -1;
    CHECK(vedit_keys_covered(k) == 7000000);
    CHECK(vedit_keys_snap(k, 2400000, VEDIT_SNAP_NEAREST, &out) && out == 2000000);
    CHECK(vedit_keys_snap(k, 2600000, VEDIT_SNAP_NEAREST, &out) && out == 3000000);
    CHECK(vedit_keys_snap(k, 2500000, VEDIT_SNAP_NEAREST, &out) && out == 2000000);   /* a tie: the earlier key */
    CHECK(vedit_keys_snap(k, 2999999, VEDIT_SNAP_BEFORE, &out) && out == 2000000);
    CHECK(vedit_keys_snap(k, 3000000, VEDIT_SNAP_BEFORE, &out) && out == 3000000);
    CHECK(vedit_keys_snap(k, 2000001, VEDIT_SNAP_AFTER, &out) && out == 3000000);
    CHECK(vedit_keys_snap(k, 3000000, VEDIT_SNAP_AFTER, &out) && out == 3000000);
    CHECK(vedit_keys_snap(k, 0, VEDIT_SNAP_BEFORE, &out) && out == 0);
    CHECK(vedit_keys_snap(k, -500000, VEDIT_SNAP_NEAREST, &out) && out == 0);
    /* The index does not cover these times. */
    CHECK(!vedit_keys_snap(k, 7500000, VEDIT_SNAP_NEAREST, &out));
    CHECK(!vedit_keys_snap(k, 7500000, VEDIT_SNAP_BEFORE, &out));
    CHECK(!vedit_keys_snap(k, 9000000, VEDIT_SNAP_AFTER, &out));
    CHECK(!vedit_keys_covers(k, 7000001, VEDIT_SNAP_BEFORE));
    CHECK(vedit_keys_covers(k, 7000000, VEDIT_SNAP_BEFORE) && vedit_keys_covers(k, 6500000, VEDIT_SNAP_NEAREST));
    /* find */
    VeditKey key;
    CHECK(vedit_keys_find(k, 3000000, 16000, &key) && key.pts_us == 3000000);
    CHECK(vedit_keys_find(k, 3010000, 16000, &key) && key.pts_us == 3000000);
    CHECK(vedit_keys_find(k, 2990000, 16000, &key) && key.pts_us == 3000000);
    CHECK(!vedit_keys_find(k, 3500000, 16000, &key));
    /* Done: the end of the source is covered, and a snap after the last key has no key. */
    vedit_keys_done(k, 8000000);
    CHECK(vedit_keys_snap(k, 7500000, VEDIT_SNAP_NEAREST, &out) && out == 7000000);
    CHECK(vedit_keys_snap(k, 7500000, VEDIT_SNAP_BEFORE, &out) && out == 7000000);
    CHECK(!vedit_keys_snap(k, 7500000, VEDIT_SNAP_AFTER, &out));
    vedit_keys_free(k);

    k = vedit_keys_new();   /* an empty index that is not done covers nothing */
    CHECK(!vedit_keys_snap(k, 0, VEDIT_SNAP_NEAREST, &out) && !vedit_keys_covers(k, 0, VEDIT_SNAP_BEFORE));
    vedit_keys_free(k);
}

/* ---- the edit list --------------------------------------------------------------------------------------------- */

static bool clip_is(const VeditList *l, int i, int src, int64_t in, int64_t out) {
    return i < l->nclips && l->clips[i].source == src && l->clips[i].in_us == in && l->clips[i].out_us == out;
}

TEST(t_edl_basic) {
    VeditList *l = mk_list(SRC, 0, 8, true);
    l->on_keys = false;
    int c;
    int64_t s;
    CHECK(l->nclips == 1 && clip_is(l, 0, 0, 0, 8000000) && vedit_length(l) == 8000000);

    /* split, at, joints */
    CHECK(vedit_split(l, 3000000));
    CHECK(l->nclips == 2 && clip_is(l, 0, 0, 0, 3000000) && clip_is(l, 1, 0, 3000000, 8000000));
    CHECK(vedit_clip_start(l, 1) == 3000000 && vedit_length(l) == 8000000);
    CHECK(vedit_at(l, 0, &c, &s) && c == 0 && s == 0);
    CHECK(vedit_at(l, 2999999, &c, &s) && c == 0 && s == 2999999);
    CHECK(vedit_at(l, 3000000, &c, &s) && c == 1 && s == 3000000);   /* a joint belongs to the clip after it */
    CHECK(vedit_at(l, 8000000, &c, &s) && c == 1 && s == 8000000);   /* the end */
    CHECK(!vedit_at(l, 8000001, &c, &s) && !vedit_at(l, -1, &c, &s));

    /* Undo and redo of the split. */
    CHECK(vedit_undo(l) && l->nclips == 1 && clip_is(l, 0, 0, 0, 8000000));
    CHECK(vedit_redo(l) && l->nclips == 2 && clip_is(l, 1, 0, 3000000, 8000000));
    CHECK(!vedit_redo(l) && l->why == VEDIT_WHY_NOTHING);

    /* Splits that change nothing. */
    uint32_t ch = l->changes;
    CHECK(!vedit_split(l, 3000000) && l->why == VEDIT_WHY_AT_EDGE);   /* at a joint */
    CHECK(!vedit_split(l, 0) && l->why == VEDIT_WHY_AT_EDGE);
    CHECK(!vedit_split(l, 9000000) && l->why == VEDIT_WHY_AT_EDGE);
    CHECK(!vedit_split(l, 3010000) && l->why == VEDIT_WHY_TOO_SHORT);   /* less than one frame */
    CHECK(l->changes == ch && l->nclips == 2);

    /* set start, set end, trim edge. */
    CHECK(vedit_set_start(l, 0, 1000000) && clip_is(l, 0, 0, 1000000, 3000000));
    CHECK(vedit_length(l) == 7000000 && vedit_clip_start(l, 1) == 2000000);
    CHECK(!vedit_set_start(l, 0, 0) && l->why == VEDIT_WHY_AT_EDGE);
    CHECK(vedit_set_end(l, 1, 2000000 + 2000000) && clip_is(l, 1, 0, 3000000, 5000000));
    CHECK(!vedit_set_end(l, 1, 4000000) && l->why == VEDIT_WHY_AT_EDGE);   /* the same edge */
    CHECK(!vedit_set_end(l, 1, 2000000) && l->why == VEDIT_WHY_TOO_SHORT);  /* the clip would have no length */
    CHECK(!vedit_set_end(l, 5, 0) && l->why == VEDIT_WHY_BAD_ARG);
    CHECK(!vedit_set_start(l, 0, 5000000) && l->why == VEDIT_WHY_BAD_ARG);   /* the time is not in the clip */
    CHECK(vedit_trim_edge(l, 1, VEDIT_EDGE_END, 7000000) && clip_is(l, 1, 0, 3000000, 7000000));   /* longer */
    CHECK(vedit_trim_edge(l, 1, VEDIT_EDGE_END, 9000000) && clip_is(l, 1, 0, 3000000, 8000000));   /* the source ends */
    CHECK(vedit_trim_edge(l, 0, VEDIT_EDGE_START, -5) && clip_is(l, 0, 0, 0, 3000000));            /* the source starts */
    CHECK(!vedit_trim_edge(l, 0, VEDIT_EDGE_START, 3000000 - 10000) && l->why == VEDIT_WHY_TOO_SHORT);
    CHECK(vedit_trim_edge(l, 0, VEDIT_EDGE_START, 3000000 - vedit_min_clip_us(&l->sources[0])));
    CHECK(vedit_min_clip_us(&l->sources[0]) == 33334);
    CHECK(vedit_undo(l) && clip_is(l, 0, 0, 0, 3000000));

    /* delete: the clips after it move left. */
    CHECK(vedit_delete(l, 0) && l->nclips == 1 && clip_is(l, 0, 0, 3000000, 8000000) && vedit_clip_start(l, 0) == 0);
    CHECK(!vedit_delete(l, 1) && l->why == VEDIT_WHY_BAD_ARG);
    CHECK(vedit_undo(l) && l->nclips == 2);
    CHECK(vedit_delete(l, 0) && vedit_delete(l, 0) && l->nclips == 0 && vedit_length(l) == 0);
    CHECK(!vedit_at(l, 0, &c, &s));
    CHECK(vedit_undo(l) && vedit_undo(l) && l->nclips == 2);
    vedit_list_free(l);
}

TEST(t_edl_clipboard) {
    VeditList *l = mk_list(SRC, 0, 8, true);
    l->on_keys = false;
    CHECK(vedit_split(l, 2000000) && vedit_split(l, 5000000));   /* [0,2) [2,5) [5,8) */
    CHECK(!vedit_paste(l, 0) && l->why == VEDIT_WHY_EMPTY_CLIPBOARD);
    CHECK(vedit_copy(l, 1) && l->has_clipboard && l->nclips == 3);
    vedit_list_free(l);

    l = mk_list(SRC, 0, 8, true);
    l->on_keys = false;
    CHECK(vedit_split(l, 2000000) && vedit_split(l, 5000000));
    CHECK(vedit_copy(l, 1));
    CHECK(vedit_paste(l, 2000000) && l->nclips == 4);                      /* at the edge of clip 1 */
    CHECK(clip_is(l, 1, 0, 2000000, 5000000) && clip_is(l, 2, 0, 2000000, 5000000));
    CHECK(vedit_paste(l, vedit_length(l)) && l->nclips == 5 && clip_is(l, 4, 0, 2000000, 5000000));   /* at the end */
    CHECK(vedit_paste(l, 0) && l->nclips == 6 && clip_is(l, 0, 0, 2000000, 5000000));                  /* at 0 */
    CHECK(vedit_undo(l) && vedit_undo(l) && vedit_undo(l) && l->nclips == 3);
    /* Paste in a clip: it splits. Clip 2 is [5,8) at 5 s of the timeline starting at 5; t = 6.5 s. */
    CHECK(vedit_paste(l, 6500000) && l->nclips == 5);
    CHECK(clip_is(l, 2, 0, 5000000, 6500000) && clip_is(l, 3, 0, 2000000, 5000000) && clip_is(l, 4, 0, 6500000, 8000000));
    CHECK(vedit_length(l) == 8000000 + 3000000);
    CHECK(vedit_undo(l) && l->nclips == 3 && clip_is(l, 2, 0, 5000000, 8000000));   /* one undo step */
    /* Cut: delete and keep. */
    CHECK(vedit_cut(l, 2) && l->nclips == 2 && l->has_clipboard && l->clipboard.in_us == 5000000);
    CHECK(vedit_paste(l, 0) && clip_is(l, 0, 0, 5000000, 8000000));
    CHECK(vedit_undo(l) && vedit_undo(l) && l->nclips == 3);   /* the paste and the cut are two steps */
    CHECK(!vedit_copy(l, 9) && l->why == VEDIT_WHY_BAD_ARG && !vedit_cut(l, -1));
    vedit_list_free(l);
}

TEST(t_edl_sources) {
    VeditList *l = mk_list(SRC, 0, 8, true);
    l->on_keys = false;
    VeditSource b = mk_source(L"C:\\vid\\other.mp4", 0, 4000000, 320, 240, true);
    CHECK(vedit_add_source(l, &b) == 1 && l->nsources == 2 && l->nclips == 2);
    CHECK(clip_is(l, 1, 1, 0, 4000000) && vedit_length(l) == 12000000);
    int c;
    int64_t s;
    CHECK(vedit_at(l, 7999999, &c, &s) && c == 0 && s == 7999999);
    CHECK(vedit_at(l, 8000000, &c, &s) && c == 1 && s == 0);        /* the joint of two sources */
    CHECK(vedit_at(l, 12000000, &c, &s) && c == 1 && s == 4000000);
    CHECK(vedit_split(l, 9000000) && clip_is(l, 1, 1, 0, 1000000) && clip_is(l, 2, 1, 1000000, 4000000));
    CHECK(vedit_undo(l) && vedit_undo(l) && l->nclips == 1);   /* the add is one step; the sources stay */
    CHECK(l->nsources == 2);
    CHECK(vedit_redo(l) && l->nclips == 2);
    VeditSource bad = mk_source(L"C:\\vid\\zero.mp4", 0, 0, 320, 240, true);
    CHECK(vedit_add_source(l, &bad) == -1 && l->nsources == 2);
    vedit_list_free(l);
}

TEST(t_edl_undo_limit) {
    VeditList *l = mk_list(SRC, 0, 8, true);
    l->on_keys = false;
    int64_t base = l->clips[0].out_us;
    /* 70 changes: each one moves the end one millisecond. */
    for (int i = 1; i <= 70; i++) CHECK(vedit_trim_edge(l, 0, VEDIT_EDGE_END, base - i * 1000));
    CHECK(l->clips[0].out_us == base - 70000);
    int undone = 0;
    while (vedit_undo(l)) undone++;
    CHECK(undone == VEDIT_UNDO_STEPS);
    CHECK(l->clips[0].out_us == base - 6000);   /* the first 6 changes can not be undone */
    int redone = 0;
    while (vedit_redo(l)) redone++;
    CHECK(redone == VEDIT_UNDO_STEPS && l->clips[0].out_us == base - 70000);
    /* A new change clears the redo stack. */
    CHECK(vedit_undo(l) && vedit_trim_edge(l, 0, VEDIT_EDGE_END, base - 100000) && !vedit_redo(l));
    vedit_list_free(l);

    /* A group is one undo step. */
    l = mk_list(SRC, 0, 8, true);
    l->on_keys = false;
    vedit_group_begin(l);
    for (int i = 1; i <= 5; i++) CHECK(vedit_trim_edge(l, 0, VEDIT_EDGE_END, 8000000 - i * 100000));
    vedit_group_end(l);
    CHECK(l->clips[0].out_us == 7500000);
    CHECK(vedit_undo(l) && l->clips[0].out_us == 8000000);
    CHECK(vedit_undo(l) && l->nclips == 0);   /* the add of the source */
    vedit_list_free(l);
}

TEST(t_edl_filters) {
    VeditList *l = mk_list(SRC, 0, 8, true);
    VeditFilters f = l->filters;
    CHECK(!vedit_filters_active(&f) && f.speed == 1.0 && f.contrast == 1.0 && f.saturation == 1.0);
    CHECK(!vedit_set_filters(l, &f));   /* no change */
    f.speed = 2.0;
    CHECK(vedit_set_filters(l, &f) && l->filters.speed == 2.0 && vedit_filters_active(&l->filters));
    CHECK(vedit_undo(l) && l->filters.speed == 1.0);
    CHECK(vedit_redo(l) && l->filters.speed == 2.0);
    vedit_list_free(l);
}

TEST(t_edl_keys) {
    /* on_keys: a cut moves to the nearest keyframe. */
    VeditList *l = mk_list(SRC, 0, 8, true);
    CHECK(l->on_keys);
    CHECK(vedit_split(l, 2400000) && clip_is(l, 0, 0, 0, 2000000) && clip_is(l, 1, 0, 2000000, 8000000));
    CHECK(vedit_split(l, 2000000 + 3600000) && clip_is(l, 2, 0, 6000000, 8000000));          /* 5.6 s -> 6 s */
    CHECK(vedit_set_start(l, 1, vedit_clip_start(l, 1) + 1100000) && clip_is(l, 1, 0, 3000000, 6000000));   /* 3.1 -> 3 */
    CHECK(vedit_set_end(l, 1, vedit_clip_start(l, 1) + 2400000) && clip_is(l, 1, 0, 3000000, 5000000));   /* 5.4 -> 5 */
    CHECK(vedit_trim_edge(l, 1, VEDIT_EDGE_START, 3900000) && clip_is(l, 1, 0, 4000000, 5000000));
    /* The start of the source and the end of it are cut points. */
    vedit_list_free(l);

    /* Near the end: the end of the source is nearer than the key at 7 s, so the cut is the end: nothing to split. */
    l = mk_list(SRC, 0, 8, true);
    CHECK(!vedit_split(l, 7950000) && l->why == VEDIT_WHY_AT_EDGE && l->nclips == 1);
    CHECK(!vedit_split(l, 100000) && l->why == VEDIT_WHY_AT_EDGE);   /* the start of the source is nearest */
    vedit_list_free(l);

    /* A scan that is not done: the index covers 0 to 3 s only. */
    l = vedit_list_new();
    VeditSource s = mk_source(SRC, 0, 8000000, 320, 240, true);
    s.keys = vedit_keys_new();
    gen_keys(s.keys, 0, 4, false, 0);   /* keys 0,1,2,3 */
    vedit_add_source(l, &s);
    CHECK(vedit_split(l, 2400000) && clip_is(l, 0, 0, 0, 2000000));
    vedit_list_free(l);

    l = vedit_list_new();
    s = mk_source(SRC, 0, 8000000, 320, 240, true);
    s.keys = vedit_keys_new();
    gen_keys(s.keys, 0, 4, false, 0);
    vedit_add_source(l, &s);
    uint32_t ch = l->changes;
    CHECK(!vedit_split(l, 5000000) && l->why == VEDIT_WAIT_KEYS && l->changes == ch && l->nclips == 1);
    CHECK(!vedit_set_start(l, 0, 6000000) && l->why == VEDIT_WAIT_KEYS);
    CHECK(!vedit_trim_edge(l, 0, VEDIT_EDGE_END, 5000000) && l->why == VEDIT_WAIT_KEYS);
    CHECK(!vedit_split(l, 3500000) && l->why == VEDIT_WAIT_KEYS);   /* after the last key that is known */
    CHECK(vedit_split(l, 2600000) && clip_is(l, 1, 0, 3000000, 8000000));
    /* The scan goes on: the same cut now works. */
    gen_keys(s.keys, 0, 8, true, 8000000);   /* feeds keys 0..7 again (the same keys are not added twice) */
    CHECK(vedit_keys_count(s.keys) == 8);
    CHECK(vedit_split(l, 5400000) && clip_is(l, 2, 0, 5000000, 8000000));
    vedit_list_free(l);
}

/* ---- the copy check -------------------------------------------------------------------------------------------- */

TEST(t_copy_check) {
    VeditList *l = mk_list(SRC, 0, 8, true);
    CHECK(vedit_copy_check(l) == VEDIT_COPY_OK);   /* all of the source */
    CHECK(vedit_split(l, 3000000));                /* on_keys: a keyframe */
    CHECK(vedit_copy_check(l) == VEDIT_COPY_OK);
    CHECK(vedit_copy_check_text(VEDIT_COPY_OK)[0] == 0 && vedit_copy_check_text(VEDIT_COPY_NOT_KEY)[0] != 0);

    /* Rule 1: a filter. It wins over the other rules. */
    VeditFilters f = l->filters;
    f.brightness = 0.1;
    CHECK(vedit_set_filters(l, &f));
    l->on_keys = false;
    CHECK(vedit_trim_edge(l, 1, VEDIT_EDGE_END, 7500000));   /* also not on a keyframe */
    CHECK(vedit_copy_check(l) == VEDIT_COPY_FILTERS);
    vedit_filters_reset(&f);
    CHECK(vedit_set_filters(l, &f));
    CHECK(vedit_copy_check(l) == VEDIT_COPY_NOT_KEY);   /* rule 2: 7.5 s is not a keyframe */
    vedit_list_free(l);

    /* Rule 2 with a key that has no DTS. */
    l = vedit_list_new();
    VeditSource s = mk_source(SRC, 0, 8000000, 320, 240, true);
    s.keys = vedit_keys_new();
    {
        const char *txt = "0.000000,0.000000,K_\n1.000000,0.900000,__\n2.000000,N/A,K_\n3.000000,2.900000,__\n4.000000,3.900000,K_\n";
        vedit_keys_feed(s.keys, txt, strlen(txt));
    }
    vedit_keys_done(s.keys, 8000000);
    vedit_add_source(l, &s);
    l->on_keys = false;
    CHECK(vedit_trim_edge(l, 0, VEDIT_EDGE_END, 4000000));
    CHECK(vedit_copy_check(l) == VEDIT_COPY_OK);
    CHECK(vedit_trim_edge(l, 0, VEDIT_EDGE_END, 2000000));
    CHECK(vedit_copy_check(l) == VEDIT_COPY_NOT_KEY);
    vedit_list_free(l);

    /* Rule 3: the index does not cover a cut yet. */
    l = vedit_list_new();
    s = mk_source(SRC, 0, 8000000, 320, 240, true);
    s.keys = vedit_keys_new();
    gen_keys(s.keys, 0, 4, false, 0);
    vedit_add_source(l, &s);
    l->on_keys = false;
    CHECK(vedit_trim_edge(l, 0, VEDIT_EDGE_END, 6000000));
    CHECK(vedit_copy_check(l) == VEDIT_COPY_SCAN);
    CHECK(vedit_trim_edge(l, 0, VEDIT_EDGE_END, 3000000) && vedit_copy_check(l) == VEDIT_COPY_OK);
    CHECK(vedit_trim_edge(l, 0, VEDIT_EDGE_START, 1500000) && vedit_copy_check(l) == VEDIT_COPY_NOT_KEY);   /* covered, no key */
    vedit_list_free(l);

    /* Rule 4: the formats. */
    l = mk_list(SRC, 0, 8, true);
    VeditSource b = mk_source(L"C:\\vid\\other.mp4", 0, 4000000, 320, 240, true);
    b.keys = vedit_keys_new();
    gen_keys(b.keys, 0, 4, true, 4000000);
    vedit_add_source(l, &b);
    CHECK(vedit_copy_check(l) == VEDIT_COPY_OK);   /* the same formats */
    vedit_list_free(l);
    const char *what[] = { "width", "height", "vcodec", "pix_fmt", "timebase", "acodec", "rate", "channels", "container", "audio" };
    for (int i = 0; i < 10; i++) {
        l = mk_list(SRC, 0, 8, true);
        b = mk_source(L"C:\\vid\\other.mp4", 0, 4000000, 320, 240, true);
        b.keys = vedit_keys_new();
        gen_keys(b.keys, 0, 4, true, 4000000);
        switch (i) {
        case 0: b.width = 640; break;
        case 1: b.height = 480; break;
        case 2: strcpy(b.vcodec, "h264"); break;
        case 3: strcpy(b.pix_fmt, "yuv444p"); break;
        case 4: strcpy(b.v_time_base, "1/30000"); break;
        case 5: strcpy(b.acodec, "mp3"); break;
        case 6: b.sample_rate = 44100; break;
        case 7: b.channels = 1; break;
        case 8: strcpy(b.container, "matroska,webm"); break;
        default: b.has_audio = false; b.acodec[0] = 0; b.sample_rate = 0; b.channels = 0; break;
        }
        vedit_add_source(l, &b);
        if (vedit_copy_check(l) != VEDIT_COPY_FORMATS) { test_failures++; printf("  FAIL formats: %s\n", what[i]); }
        test_checks++;
        vedit_list_free(l);
    }
    l = vedit_list_new();
    CHECK(vedit_copy_check(l) == VEDIT_COPY_EMPTY);
    vedit_list_free(l);
}

/* ---- the plan, stream copy ------------------------------------------------------------------------------------- */

static void narrow_temp(const VeditPlan *p, int i, char *out, int cap) { w2u(p->temp_files[i], out, cap); }

TEST(t_plan_copy_one) {
    char err[256] = "", got[4096], exp[4096], out[1024];
    VeditCaps caps = caps_of(true, false, false, true);
    wchar_t folder[MAX_PATH * 2];
    fx_path(folder, L"out");
    fx_dir(L"out");

    /* The fixture numbers: A.pts 2.000000, B.prev_dts 3.900000, B.dts 3.933333. */
    VeditList *l = mk_list(SRC, 0, 8, true);
    CHECK(vedit_trim_edge(l, 0, VEDIT_EDGE_START, 2000000) && vedit_trim_edge(l, 0, VEDIT_EDGE_END, 4000000));
    VeditPlan *p = build(l, false, VEDIT_BALANCED, 0, &caps, folder, NULL, err, true);
    CHECK(p->copy && p->nsteps == 1 && p->ntemp == 1 && p->list_index == -1 && p->list_text == NULL);
    CHECK(p->length_us == 2000000 && p->steps[0].length_us == 2000000);
    CHECK(p->nsources == 1 && p->sources[0].size == 8000000 && p->sources[0].mtime == 1234);
    narrow_temp(p, 0, out, sizeof out);
    join_step(&p->steps[0], got, sizeof got);
    snprintf(exp, sizeof exp,
             "-nostdin -v error -nostats -progress pipe:1 -n -protocol_whitelist file -ss 1.999000 -t 1.917666 "
             "-i C:\\vid\\clip.mp4 -map 0:v:0 -map 0:a? -map_chapters -1 -sn -dn -c copy -copypriorss 0 "
             "-avoid_negative_ts make_zero %s", out);
    CHECK(!strcmp(got, exp));
    if (strcmp(got, exp)) printf("    got: %s\n    exp: %s\n", got, exp);
    CHECK(has_text(out, ".conqueror-edit-") && has_text(out, "out.mp4"));
    wchar_t fin[MAX_PATH * 2], want[MAX_PATH * 2];
    _snwprintf(want, MAX_PATH * 2, L"%ls\\clip (edited).mp4", folder);
    CHECK_WSTR(p->final_path, want);
    (void)fin;
    CHECK(wcsncmp(p->temp_dir, folder, wcslen(folder)) == 0 && wcsncmp(p->temp_files[0], p->temp_dir, wcslen(p->temp_dir)) == 0);
    CHECK(p->estimated_bytes > 1900000 && p->estimated_bytes < 2100000);   /* 8 MB * 2 / 8 */
    vedit_plan_free(p);
    free(p);
    vedit_list_free(l);

    /* A source with a start time of 5.479: -ss is relative to the start. */
    l = mk_list(SRC, 5479000, 8, true);
    CHECK(vedit_trim_edge(l, 0, VEDIT_EDGE_START, 5479000 + 2000000) && vedit_trim_edge(l, 0, VEDIT_EDGE_END, 5479000 + 4000000));
    p = build(l, false, VEDIT_BALANCED, 0, &caps, folder, NULL, err, true);
    join_step(&p->steps[0], got, sizeof got);
    CHECK(has_text(got, "-ss 1.999000 -t 1.917666 -i "));
    vedit_plan_free(p);
    free(p);
    vedit_list_free(l);

    /* A clip from the first packet: no -ss. -t is bound - start. */
    l = mk_list(SRC, 0, 8, true);
    CHECK(vedit_trim_edge(l, 0, VEDIT_EDGE_END, 4000000));
    p = build(l, false, VEDIT_BALANCED, 0, &caps, folder, NULL, err, true);
    join_step(&p->steps[0], got, sizeof got);
    CHECK(!has_text(got, "-ss") && has_text(got, "-t 3.916666 -i "));
    vedit_plan_free(p);
    free(p);
    vedit_list_free(l);

    /* The first packet with a start time: -t is bound - start. */
    l = mk_list(SRC, 5479000, 8, true);
    CHECK(vedit_trim_edge(l, 0, VEDIT_EDGE_END, 5479000 + 4000000));
    p = build(l, false, VEDIT_BALANCED, 0, &caps, folder, NULL, err, true);
    join_step(&p->steps[0], got, sizeof got);
    CHECK(!has_text(got, "-ss") && has_text(got, "-t 3.916666 -i "));
    vedit_plan_free(p);
    free(p);
    vedit_list_free(l);

    /* A clip to the end: no -t. */
    l = mk_list(SRC, 0, 8, true);
    CHECK(vedit_trim_edge(l, 0, VEDIT_EDGE_START, 2000000));
    p = build(l, false, VEDIT_BALANCED, 0, &caps, folder, NULL, err, true);
    join_step(&p->steps[0], got, sizeof got);
    CHECK(has_text(got, "-ss 1.999000 -i ") && !has_text(got, " -t "));
    vedit_plan_free(p);
    free(p);
    vedit_list_free(l);

    /* All of the source: no -ss and no -t. */
    l = mk_list(SRC, 0, 8, true);
    p = build(l, false, VEDIT_BALANCED, 0, &caps, folder, NULL, err, true);
    join_step(&p->steps[0], got, sizeof got);
    CHECK(!has_text(got, "-ss") && !has_text(got, " -t ") && has_text(got, "-protocol_whitelist file -i C:\\vid\\clip.mp4"));
    vedit_plan_free(p);
    free(p);

    /* The plan refuses a copy that the check refuses. */
    l->on_keys = false;
    CHECK(vedit_trim_edge(l, 0, VEDIT_EDGE_END, 4500000));
    p = build(l, false, VEDIT_BALANCED, 0, &caps, folder, NULL, err, false);
    CHECK(has_text(err, "keyframe") && p->nsteps == 0 && p->steps == NULL);
    free(p);
    vedit_list_free(l);
}

TEST(t_plan_copy_many) {
    char err[256] = "", got[4096], t0[1024], t1[1024], t2[1024];
    VeditCaps caps = caps_of(true, false, false, true);
    wchar_t folder[MAX_PATH * 2];
    /* A folder with ' and spaces in the name. */
    fx_path(folder, L"it's a dir");

    VeditList *l = mk_list(SRC, 0, 8, true);
    CHECK(vedit_trim_edge(l, 0, VEDIT_EDGE_START, 5000000) && vedit_trim_edge(l, 0, VEDIT_EDGE_END, 7000000));
    /* A second clip of the same source, 1 s to 3 s, put after the first. */
    l->clipboard.source = 0;
    l->clipboard.in_us = 1000000;
    l->clipboard.out_us = 3000000;
    l->has_clipboard = true;
    CHECK(vedit_paste(l, vedit_length(l)) && l->nclips == 2);
    VeditPlan *p = build(l, false, VEDIT_BALANCED, 0, &caps, folder, NULL, err, true);
    CHECK(p->copy && p->nsteps == 3 && p->ntemp == 4 && p->list_index == 0 && p->list_text != NULL);
    CHECK(p->length_us == 4000000 && p->steps[2].length_us == 4000000);
    narrow_temp(p, 0, t0, sizeof t0);
    narrow_temp(p, 1, t1, sizeof t1);
    narrow_temp(p, 2, t2, sizeof t2);
    CHECK(has_text(t0, "list.ffconcat") && has_text(t1, "part1.mp4") && has_text(t2, "part2.mp4"));
    join_step(&p->steps[0], got, sizeof got);
    CHECK(has_text(got, "-ss 4.999000 -t 1.917666 -i"));
    CHECK(has_text(got, t1));
    join_step(&p->steps[1], got, sizeof got);
    CHECK(has_text(got, "-ss 0.999000 -t 1.917666 -i") && has_text(got, t2));
    /* The join step. */
    char exp[4096], t3[1024];
    narrow_temp(p, 3, t3, sizeof t3);
    join_step(&p->steps[2], got, sizeof got);
    snprintf(exp, sizeof exp,
             "-nostdin -v error -nostats -progress pipe:1 -n -f concat -safe 0 -auto_convert 0 -protocol_whitelist file "
             "-i %s -map 0:v:0 -map 0:a? -c copy %s", t0, t3);
    CHECK(!strcmp(got, exp));
    if (strcmp(got, exp)) printf("    got: %s\n    exp: %s\n", got, exp);
    /* The list text: UTF-8, / separators, each ' written as '\''. Each duration is B.pts - A.pts. */
    char fwd1[1024], fwd2[1024], listexp[4096], esc1[1200], esc2[1200];
    strcpy(fwd1, t1);
    strcpy(fwd2, t2);
    for (char *c = fwd1; *c; c++) if (*c == '\\') *c = '/';
    for (char *c = fwd2; *c; c++) if (*c == '\\') *c = '/';
    esc1[0] = esc2[0] = 0;
    for (const char *c = fwd1; *c; c++) { if (*c == '\'') strcat(esc1, "'\\''"); else strncat(esc1, c, 1); }
    for (const char *c = fwd2; *c; c++) { if (*c == '\'') strcat(esc2, "'\\''"); else strncat(esc2, c, 1); }
    snprintf(listexp, sizeof listexp, "ffconcat version 1.0\nfile '%s'\nduration 2.000000\nfile '%s'\nduration 2.000000\n", esc1, esc2);
    CHECK(!strcmp(p->list_text, listexp));
    if (strcmp(p->list_text, listexp)) printf("    got:\n%s    exp:\n%s", p->list_text, listexp);
    CHECK(has_text(p->list_text, "it'\\''s a dir/.conqueror-edit-"));
    vedit_plan_free(p);
    free(p);

    /* Two sources: -auto_convert 1. */
    VeditSource b = mk_source(L"C:\\vid\\other.mp4", 0, 4000000, 320, 240, true);
    b.keys = vedit_keys_new();
    gen_keys(b.keys, 0, 4, true, 4000000);
    VeditList *l2 = mk_list(SRC, 0, 8, true);
    CHECK(vedit_add_source(l2, &b) == 1);
    p = build(l2, false, VEDIT_BALANCED, 0, &caps, folder, NULL, err, true);
    CHECK(p->nsteps == 3 && p->nsources == 2);
    join_step(&p->steps[2], got, sizeof got);
    CHECK(has_text(got, "-auto_convert 1 ") && has_text(got, "-f concat -safe 0"));
    join_step(&p->steps[1], got, sizeof got);
    CHECK(has_text(got, "C:\\vid\\other.mp4") && !has_text(got, " -t ") && !has_text(got, "-ss"));
    CHECK(has_text(p->list_text, "duration 8.000000\n") && has_text(p->list_text, "duration 4.000000\n"));
    vedit_plan_free(p);
    free(p);
    vedit_list_free(l2);
    vedit_list_free(l);
}

TEST(t_plan_names) {
    char err[256] = "", got[256];
    VeditCaps caps = caps_of(true, false, false, true);
    wchar_t dir[MAX_PATH * 2], src[MAX_PATH * 2], want[MAX_PATH * 2];
    fx_dir(L"names");
    fx_path(dir, L"names");
    _snwprintf(src, MAX_PATH * 2, L"%ls\\m4.mp4", dir);

    VeditList *l = mk_list(src, 0, 8, true);
    VeditPlan *p = build(l, false, VEDIT_BALANCED, 0, &caps, NULL, NULL, err, true);   /* the folder of the source */
    _snwprintf(want, MAX_PATH * 2, L"%ls\\m4 (edited).mp4", dir);
    CHECK_WSTR(p->final_path, want);
    vedit_plan_free(p);
    free(p);

    fx_file(L"names\\m4 (edited).mp4", "x");
    p = build(l, false, VEDIT_BALANCED, 0, &caps, NULL, NULL, err, true);
    _snwprintf(want, MAX_PATH * 2, L"%ls\\m4 (edited 2).mp4", dir);
    CHECK_WSTR(p->final_path, want);
    vedit_plan_free(p);
    free(p);

    fx_file(L"names\\m4 (edited 2).mp4", "x");
    p = build(l, true, VEDIT_BALANCED, 0, &caps, NULL, NULL, err, true);   /* an encode is always .mp4 */
    _snwprintf(want, MAX_PATH * 2, L"%ls\\m4 (edited 3).mp4", dir);
    CHECK_WSTR(p->final_path, want);
    vedit_plan_free(p);
    free(p);

    /* A name that the user gives: used as it is; "name 2" style when it is in use; the extension is added. */
    p = build(l, true, VEDIT_BALANCED, 0, &caps, dir, L"mine", err, true);
    _snwprintf(want, MAX_PATH * 2, L"%ls\\mine.mp4", dir);
    CHECK_WSTR(p->final_path, want);
    vedit_plan_free(p);
    free(p);
    fx_file(L"names\\mine.mp4", "x");
    p = build(l, true, VEDIT_BALANCED, 0, &caps, dir, L"mine.mp4", err, true);
    _snwprintf(want, MAX_PATH * 2, L"%ls\\mine (2).mp4", dir);
    CHECK_WSTR(p->final_path, want);
    vedit_plan_free(p);
    free(p);
    vedit_list_free(l);

    /* A copy has the extension of the source. */
    _snwprintf(src, MAX_PATH * 2, L"%ls\\clip.mkv", dir);
    l = mk_list(src, 0, 8, true);
    p = build(l, false, VEDIT_BALANCED, 0, &caps, NULL, NULL, err, true);
    _snwprintf(want, MAX_PATH * 2, L"%ls\\clip (edited).mkv", dir);
    CHECK_WSTR(p->final_path, want);
    w2u(p->temp_files[0], got, sizeof got);
    CHECK(strstr(got, "out.mkv") != NULL);
    vedit_plan_free(p);
    free(p);
    vedit_list_free(l);
}

/* ---- the plan, encode ------------------------------------------------------------------------------------------ */

static const char *graph_of(const VeditPlan *p, char *buf, int cap) { return arg_after(&p->steps[0], "-filter_complex", buf, cap); }

#define G_V "[0:v:0]setsar=1,format=yuv420p"
#define G_A "[0:a:0]aresample=48000,aformat=channel_layouts=stereo"

/* Builds an encode plan of one clip (2 s to 4 s) with the filters f; returns the graph in g. */
static VeditPlan *enc1(const VeditFilters *f, VeditPreset pr, int mb, const VeditCaps *caps, char *g, int gcap,
                       int sw, int sh, bool audio) {
    char err[256] = "";
    VeditList *l = vedit_list_new();
    VeditSource s = mk_source(SRC, 0, 8000000, sw, sh, audio);
    vedit_add_source(l, &s);
    l->on_keys = false;
    CHECK(vedit_trim_edge(l, 0, VEDIT_EDGE_START, 2000000) && vedit_trim_edge(l, 0, VEDIT_EDGE_END, 4000000));
    if (f) CHECK(vedit_set_filters(l, f));
    VeditPlan *p = build(l, true, pr, mb, caps, NULL, NULL, err, true);
    if (p->nsteps) graph_of(p, g, gcap);
    vedit_list_free(l);
    return p;
}

TEST(t_plan_encode_graph) {
    char g[1024], got[4096], exp[4096], out[1024];
    VeditCaps x264 = caps_of(true, false, false, true);
    VeditPlan *p = enc1(NULL, VEDIT_BALANCED, 0, &x264, g, sizeof g, 320, 240, true);
    CHECK(!p->copy && p->nsteps == 1 && p->ntemp == 1 && p->length_us == 2000000 && p->steps[0].length_us == 2000000);
    CHECK(!strcmp(g, G_V "[v];" G_A "[a]"));
    narrow_temp(p, 0, out, sizeof out);
    join_step(&p->steps[0], got, sizeof got);
    snprintf(exp, sizeof exp,
             "-nostdin -v error -nostats -progress pipe:1 -n -protocol_whitelist file -ss 1.999500 -t 2.000000 "
             "-i C:\\vid\\clip.mp4 -filter_complex %s -map [v] -map [a] -c:v libx264 -crf 23 -preset medium "
             "-c:a aac -b:a 128k -movflags +faststart %s", g, out);
    CHECK(!strcmp(got, exp));
    if (strcmp(got, exp)) printf("    got: %s\n    exp: %s\n", got, exp);
    CHECK(has_text(out, "out.mp4") && p->out_width == 320 && p->out_height == 240);
    vedit_plan_free(p);
    free(p);

    /* Each filter alone. */
    VeditFilters f;
    typedef struct Case { const char *name, *vfx, *afx; } Case;
    Case cases[8];
    int n = 0;
    cases[n++] = (Case){ "crop", "crop=100:80:10:20", NULL };
    cases[n++] = (Case){ "rotate90", "transpose=1", NULL };
    cases[n++] = (Case){ "rotate180", "hflip,vflip", NULL };
    cases[n++] = (Case){ "rotate270", "transpose=2", NULL };
    cases[n++] = (Case){ "color", "lutyuv=y=clip((val-(minval+maxval)/2)*1.5+(minval+maxval)/2+0.2*(maxval-minval)\\,minval\\,maxval),hue=s=0", NULL };
    cases[n++] = (Case){ "speed", "setpts=PTS/2", "atempo=2" };
    cases[n++] = (Case){ "gain", NULL, "volume=6dB" };
    cases[n++] = (Case){ "fades", "fade=t=in:st=0:d=1,fade=t=out:st=0.5:d=1.5", "afade=t=in:st=0:d=1,afade=t=out:st=0.5:d=1.5" };
    for (int i = 0; i < n; i++) {
        vedit_filters_reset(&f);
        switch (i) {
        case 0: f.crop_w = 100; f.crop_h = 80; f.crop_x = 10; f.crop_y = 20; break;
        case 1: f.rotate = 90; break;
        case 2: f.rotate = 180; break;
        case 3: f.rotate = 270; break;
        case 4: f.brightness = 0.2; f.contrast = 1.5; f.saturation = 0; break;
        case 5: f.speed = 2; break;
        case 6: f.gain_db = 6; break;
        default: f.fade_in_s = 1; f.fade_out_s = 1.5; break;
        }
        p = enc1(&f, VEDIT_BALANCED, 0, &x264, g, sizeof g, 320, 240, true);
        char want[1024];
        snprintf(want, sizeof want, "%s[%s];%s[%s]%s%s%s%s", G_V, cases[i].vfx ? "vc" : "v", G_A, cases[i].afx ? "ac" : "a",
                 cases[i].vfx ? ";[vc]" : "", cases[i].vfx ? cases[i].vfx : "", cases[i].vfx ? "[v]" : "", "");
        if (cases[i].afx) { strcat(want, ";[ac]"); strcat(want, cases[i].afx); strcat(want, "[a]"); }
        if (strcmp(g, want)) { test_failures++; printf("  FAIL graph %s\n    got: %s\n    exp: %s\n", cases[i].name, g, want); }
        test_checks++;
        vedit_plan_free(p);
        free(p);
    }

    /* The sizes after crop and rotation. */
    vedit_filters_reset(&f);
    f.crop_w = 100; f.crop_h = 80; f.rotate = 90;
    p = enc1(&f, VEDIT_BALANCED, 0, &x264, g, sizeof g, 320, 240, true);
    CHECK(p->out_width == 80 && p->out_height == 100);
    CHECK(!strcmp(g, G_V "[vc];" G_A "[a];[vc]crop=100:80:0:0,transpose=1[v]"));
    vedit_plan_free(p);
    free(p);

    /* All filters at once: the order is crop, rotate, lutyuv, hue, setpts, fade; atempo, volume, afade. A 2 s clip
     * at speed 2 is 1 s long, so the fade out of 0.5 s starts at 0.5. */
    vedit_filters_reset(&f);
    f.crop_w = 100; f.crop_h = 80; f.crop_x = 4; f.crop_y = 6; f.rotate = 270;
    f.brightness = -0.1; f.contrast = 1.2; f.saturation = 1.5; f.speed = 2; f.gain_db = -3.5;
    f.fade_in_s = 0.25; f.fade_out_s = 0.5;
    p = enc1(&f, VEDIT_BALANCED, 0, &x264, g, sizeof g, 320, 240, true);
    CHECK(p->length_us == 1000000 && p->steps[0].length_us == 1000000);
    CHECK(!strcmp(g, G_V "[vc];" G_A "[ac];[vc]crop=100:80:4:6,transpose=2,"
                  "lutyuv=y=clip((val-(minval+maxval)/2)*1.2+(minval+maxval)/2-0.1*(maxval-minval)\\,minval\\,maxval),hue=s=1.5,"
                  "setpts=PTS/2,fade=t=in:st=0:d=0.25,fade=t=out:st=0.5:d=0.5[v];"
                  "[ac]atempo=2,volume=-3.5dB,afade=t=in:st=0:d=0.25,afade=t=out:st=0.5:d=0.5[a]"));
    if (strcmp(g, G_V "[vc];" G_A "[ac];[vc]crop=100:80:4:6,transpose=2,"
                  "lutyuv=y=clip((val-(minval+maxval)/2)*1.2+(minval+maxval)/2-0.1*(maxval-minval)\\,minval\\,maxval),hue=s=1.5,"
                  "setpts=PTS/2,fade=t=in:st=0:d=0.25,fade=t=out:st=0.5:d=0.5[v];"
                  "[ac]atempo=2,volume=-3.5dB,afade=t=in:st=0:d=0.25,afade=t=out:st=0.5:d=0.5[a]")) printf("    got: %s\n", g);
    vedit_plan_free(p);
    free(p);

    /* atempo at 0.25, 0.5, 2, 3 and 4. */
    static const struct { double speed; const char *text; } tempos[] = {
        { 0.25, "atempo=0.5,atempo=0.5" }, { 0.5, "atempo=0.5" }, { 2, "atempo=2" }, { 3, "atempo=2,atempo=1.5" },
        { 4, "atempo=2,atempo=2" } };
    for (int i = 0; i < 5; i++) {
        vedit_filters_reset(&f);
        f.speed = tempos[i].speed;
        p = enc1(&f, VEDIT_BALANCED, 0, &x264, g, sizeof g, 320, 240, true);
        char want[200];
        snprintf(want, sizeof want, ";[ac]%s[a]", tempos[i].text);
        if (!strstr(g, want)) { test_failures++; printf("  FAIL atempo %g: %s\n", tempos[i].speed, g); }
        test_checks++;
        CHECK(p->length_us == (int64_t)llround(2000000.0 / tempos[i].speed));
        vedit_plan_free(p);
        free(p);
    }
    /* Speed 0.25: the length is 8 s and the fade out has the right start. */
    vedit_filters_reset(&f);
    f.speed = 0.25; f.fade_out_s = 2;
    p = enc1(&f, VEDIT_BALANCED, 0, &x264, g, sizeof g, 320, 240, true);
    CHECK(has_text(g, "setpts=PTS/0.25,fade=t=out:st=6:d=2[v]") && has_text(g, "afade=t=out:st=6:d=2[a]"));
    vedit_plan_free(p);
    free(p);
}

TEST(t_plan_encode_inputs) {
    char err[256] = "", g[2048], got[4096];
    VeditCaps x264 = caps_of(true, false, false, true);

    /* A clip without audio: no audio in the graph, -an. */
    VeditPlan *p = enc1(NULL, VEDIT_BALANCED, 0, &x264, g, sizeof g, 320, 240, false);
    CHECK(!strcmp(g, G_V "[v]"));
    join_step(&p->steps[0], got, sizeof got);
    CHECK(has_text(got, "-map [v] -c:v libx264") && !has_text(got, "-map [a]") && has_text(got, " -an -movflags +faststart ") &&
          !has_text(got, "-c:a"));
    vedit_plan_free(p);
    free(p);

    /* Two clips of one source. The first starts at the start of the source: no -ss. */
    VeditList *l = mk_list(SRC, 0, 8, true);
    l->on_keys = false;
    CHECK(vedit_trim_edge(l, 0, VEDIT_EDGE_END, 2000000));
    l->clipboard.source = 0;
    l->clipboard.in_us = 5000000;
    l->clipboard.out_us = 7000000;
    l->has_clipboard = true;
    CHECK(vedit_paste(l, vedit_length(l)) && l->nclips == 2);
    p = build(l, true, VEDIT_BALANCED, 0, &x264, NULL, NULL, err, true);
    graph_of(p, g, sizeof g);
    CHECK(!strcmp(g, "[0:v:0]setsar=1,format=yuv420p[v0];[0:a:0]aresample=48000,aformat=channel_layouts=stereo[a0];"
                     "[1:v:0]setsar=1,format=yuv420p[v1];[1:a:0]aresample=48000,aformat=channel_layouts=stereo[a1];"
                     "[v0][a0][v1][a1]concat=n=2:v=1:a=1[v][a]"));
    join_step(&p->steps[0], got, sizeof got);
    CHECK(has_text(got, "-protocol_whitelist file -t 2.000000 -i C:\\vid\\clip.mp4 -protocol_whitelist file -ss 4.999500 "
                        "-t 2.000000 -i C:\\vid\\clip.mp4 -filter_complex "));
    CHECK(p->length_us == 4000000 && p->nsteps == 1);
    vedit_plan_free(p);
    free(p);

    /* Two clips with filters: concat first, then the filters. */
    VeditFilters f;
    vedit_filters_reset(&f);
    f.rotate = 90;
    CHECK(vedit_set_filters(l, &f));
    p = build(l, true, VEDIT_BALANCED, 0, &x264, NULL, NULL, err, true);
    graph_of(p, g, sizeof g);
    CHECK(has_text(g, "[v0][a0][v1][a1]concat=n=2:v=1:a=1[vc][a];[vc]transpose=1[v]"));
    CHECK(p->out_width == 240 && p->out_height == 320);
    vedit_plan_free(p);
    free(p);
    vedit_list_free(l);

    /* Two sources of different sizes, the second one without audio: scale and pad to the first, a silent input. */
    l = mk_list(SRC, 0, 8, true);
    l->on_keys = false;
    CHECK(vedit_trim_edge(l, 0, VEDIT_EDGE_END, 2000000));
    VeditSource b = mk_source(L"C:\\vid\\other.mp4", 0, 4000000, 641, 361, false);
    CHECK(vedit_add_source(l, &b) == 1);
    CHECK(vedit_trim_edge(l, 1, VEDIT_EDGE_END, 3000000));
    p = build(l, true, VEDIT_BALANCED, 0, &x264, NULL, NULL, err, true);
    graph_of(p, g, sizeof g);
    const char *norm = "scale=320:240:force_original_aspect_ratio=decrease,pad=320:240:(ow-iw)/2:(oh-ih)/2,fps=30/1,setsar=1,format=yuv420p";
    char want[1200];
    snprintf(want, sizeof want,
             "[0:v:0]%s[v0];[0:a:0]aresample=48000,aformat=channel_layouts=stereo[a0];"
             "[1:v:0]%s[v1];[2:a:0]aresample=48000,aformat=channel_layouts=stereo[a1];"
             "[v0][a0][v1][a1]concat=n=2:v=1:a=1[v][a]", norm, norm);
    CHECK(!strcmp(g, want));
    if (strcmp(g, want)) printf("    got: %s\n    exp: %s\n", g, want);
    join_step(&p->steps[0], got, sizeof got);
    CHECK(has_text(got, "-i C:\\vid\\other.mp4 -f lavfi -t 3.000000 -i anullsrc=r=48000:cl=stereo -filter_complex "));
    CHECK(p->nsources == 2);
    vedit_plan_free(p);
    free(p);
    vedit_list_free(l);
}

TEST(t_plan_encode_presets) {
    char g[1024], got[4096], v[64], err[256];
    /* 320 x 240, 30 fps, a 2 s clip with sound. */
    struct { VeditCaps caps; const char *enc; } encs[4] = {
        { { true, true, true, true, true }, "libx264" },
        { { false, true, true, true, true }, "libopenh264" },
        { { false, false, true, true, true }, "h264_mf" },
        { { false, false, false, true, true }, "mpeg4" } };
    static const char *crf[3] = { "18", "23", "28" }, *qv[3] = { "3", "5", "8" }, *ab[4] = { "192k", "128k", "96k", "96k" };
    static const char *rate[3] = { "322560", "184320", "103680" };
    for (int e = 0; e < 4; e++) {
        for (int pr = 0; pr < 4; pr++) {
            VeditPlan *p = enc1(NULL, (VeditPreset)pr, 1, &encs[e].caps, g, sizeof g, 320, 240, true);
            join_step(&p->steps[0], got, sizeof got);
            char want[300] = "";
            if (e == 0) {
                if (pr < 3) snprintf(want, sizeof want, "-c:v libx264 -crf %s -preset medium -c:a aac -b:a %s ", crf[pr], ab[pr]);
                else snprintf(want, sizeof want, "-c:v libx264 -b:v 3972475 -maxrate 3972475 -bufsize 7944950 -c:a aac -b:a 96k ");
            } else if (e == 3) {
                if (pr < 3) snprintf(want, sizeof want, "-c:v mpeg4 -q:v %s -c:a aac -b:a %s ", qv[pr], ab[pr]);
                else snprintf(want, sizeof want, "-c:v mpeg4 -b:v 3972475 -c:a aac -b:a 96k ");
            } else {
                snprintf(want, sizeof want, "-c:v %s -b:v %s -c:a aac -b:a %s ", encs[e].enc, pr < 3 ? rate[pr] : "3972475", ab[pr]);
            }
            if (!strstr(got, want)) { test_failures++; printf("  FAIL preset %d encoder %s\n    got: %s\n    exp: %s\n", pr, encs[e].enc, got, want); }
            test_checks++;
            CHECK(p->estimated_bytes > 0);
            if (pr == 3) CHECK(p->estimated_bytes > 1048576 * 9 / 10 && p->estimated_bytes < 1048576 * 11 / 10);
            vedit_plan_free(p);
            free(p);
        }
    }
    (void)v; (void)err;

    /* Fit a size with no audio: no audio rate to take off (1 MB, 2 s: 4068475 bit/s). */
    VeditPlan *p = enc1(NULL, VEDIT_SIZE, 1, &encs[3].caps, g, sizeof g, 320, 240, false);
    join_step(&p->steps[0], got, sizeof got);
    CHECK(has_text(got, "-c:v mpeg4 -b:v 4068475 -an "));
    vedit_plan_free(p);
    free(p);

    /* The 720 limit: only for "Small file". 1920 x 1080 gives 1280 x 720. */
    VeditPlan *big = enc1(NULL, VEDIT_SMALL, 0, &encs[0].caps, g, sizeof g, 1920, 1080, true);
    CHECK(big->out_width == 1280 && big->out_height == 720);
    CHECK(!strcmp(g, G_V "[vc];" G_A "[a];[vc]scale=-2:720[v]"));
    vedit_plan_free(big);
    free(big);
    big = enc1(NULL, VEDIT_SMALL, 0, &encs[1].caps, g, sizeof g, 1920, 1080, true);
    join_step(&big->steps[0], got, sizeof got);
    CHECK(has_text(got, "-c:v libopenh264 -b:v 1244160 "));   /* 1280 * 720 * 30 * 0.045 */
    vedit_plan_free(big);
    free(big);
    big = enc1(NULL, VEDIT_BALANCED, 0, &encs[0].caps, g, sizeof g, 1920, 1080, true);
    CHECK(big->out_width == 1920 && big->out_height == 1080 && !strcmp(g, G_V "[v];" G_A "[a]"));
    vedit_plan_free(big);
    free(big);
    big = enc1(NULL, VEDIT_SMALL, 0, &encs[0].caps, g, sizeof g, 1280, 720, true);   /* not above 720 */
    CHECK(big->out_width == 1280 && big->out_height == 720 && !strcmp(g, G_V "[v];" G_A "[a]"));
    vedit_plan_free(big);
    free(big);

    /* libopenh264: at most 4096 x 2304. */
    big = enc1(NULL, VEDIT_BALANCED, 0, &encs[1].caps, g, sizeof g, 8192, 4608, true);
    CHECK(big->out_width == 4096 && big->out_height == 2304);
    CHECK(!strcmp(g, G_V "[vc];" G_A "[a];[vc]scale=w=4096:h=2304:force_original_aspect_ratio=decrease:force_divisible_by=2[v]"));
    vedit_plan_free(big);
    free(big);
    big = enc1(NULL, VEDIT_BALANCED, 0, &encs[0].caps, g, sizeof g, 8192, 4608, true);   /* libx264: no limit */
    CHECK(big->out_width == 8192 && !strcmp(g, G_V "[v];" G_A "[a]"));
    vedit_plan_free(big);
    free(big);

    /* Even sizes. */
    big = enc1(NULL, VEDIT_BALANCED, 0, &encs[0].caps, g, sizeof g, 321, 241, true);
    CHECK(big->out_width == 320 && big->out_height == 240);
    CHECK(!strcmp(g, G_V "[vc];" G_A "[a];[vc]scale=trunc(iw/2)*2:trunc(ih/2)*2[v]"));
    vedit_plan_free(big);
    free(big);
    VeditFilters f;
    vedit_filters_reset(&f);
    f.crop_w = 101; f.crop_h = 81;
    big = enc1(&f, VEDIT_BALANCED, 0, &encs[0].caps, g, sizeof g, 320, 240, true);
    CHECK(big->out_width == 100 && big->out_height == 80);
    CHECK(has_text(g, "[vc]crop=101:81:0:0,scale=trunc(iw/2)*2:trunc(ih/2)*2[v]"));
    vedit_plan_free(big);
    free(big);

    /* No encoder: the plan fails and frees what it made. */
    VeditCaps none = { false, false, false, false, true };
    VeditList *l = mk_list(SRC, 0, 8, true);
    VeditPlan *np = build(l, true, VEDIT_BALANCED, 0, &none, NULL, NULL, err, false);
    CHECK(has_text(err, "encoder") && np->steps == NULL && np->temp_files == NULL);
    free(np);
    VeditCaps noaac = { true, false, false, false, false };
    np = build(l, true, VEDIT_BALANCED, 0, &noaac, NULL, NULL, err, false);
    free(np);
    /* The encoders are not known (caps is NULL): an encode plan fails, and a copy plan does not use caps. */
    err[0] = 0;
    np = build(l, true, VEDIT_BALANCED, 0, NULL, NULL, NULL, err, false);
    CHECK(has_text(err, "encoder") && np->steps == NULL && np->temp_files == NULL);
    free(np);
    l->on_keys = true;
    np = build(l, false, VEDIT_BALANCED, 0, NULL, NULL, NULL, err, true);
    CHECK(np->copy);
    vedit_plan_free(np);
    free(np);
    vedit_list_free(l);
}

int main(void) {
    fx_begin(L"vedit");
    RUN(t_parse_time);
    RUN(t_parse_source);
    RUN(t_parse_encoders);
    RUN(t_keys_feed);
    RUN(t_keys_snap);
    RUN(t_edl_basic);
    RUN(t_edl_clipboard);
    RUN(t_edl_sources);
    RUN(t_edl_undo_limit);
    RUN(t_edl_filters);
    RUN(t_edl_keys);
    RUN(t_copy_check);
    RUN(t_plan_copy_one);
    RUN(t_plan_copy_many);
    RUN(t_plan_names);
    RUN(t_plan_encode_graph);
    RUN(t_plan_encode_inputs);
    RUN(t_plan_encode_presets);
    fx_end();
    return TEST_EXIT();
}
