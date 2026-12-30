/* The core of the video editor (src/vedit/): the edit list, the keyframe index, the parsers, the copy check, the
 * plan builder, the replace check and the recovery journal of the export. It needs no ffmpeg: the sources are made
 * by hand and the keys come from canned text. The plan builder writes no file; the free name test and the journal
 * tests use a fixture folder under %TEMP% only. */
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

    /* The format has no duration (N/A): the duration of the video stream is used. */
    static const char FLAT_NA[] =
        "streams.stream.0.codec_name=\"vp8\"\n"
        "streams.stream.0.codec_type=\"video\"\n"
        "streams.stream.0.width=640\n"
        "streams.stream.0.height=480\n"
        "streams.stream.0.duration=\"3.500000\"\n"
        "format.format_name=\"matroska,webm\"\n"
        "format.duration=\"N/A\"\n";
    CHECK(vedit_parse_source(FLAT_NA, &s) && s.duration_us == 3500000);
    CHECK(vedit_parse_source(FLAT_NA + 0, &s) && s.width == 640);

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
    CHECK(vedit_copy(l, 1) && l->nclipboard == 1 && l->nclips == 3);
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
    CHECK(vedit_cut(l, 2) && l->nclips == 2 && l->nclipboard == 1 && l->clipboard[0].in_us == 5000000);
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
    CHECK(!vedit_undo(l) && l->nclips == 1);   /* the open of the first video is not an undo step (nit d) */
    vedit_list_free(l);
}

/* Puts one clip on the clipboard of the editor. */
static void put_clip(VeditList *l, int source, int64_t in, int64_t out) {
    free(l->clipboard);
    l->clipboard = calloc(1, sizeof *l->clipboard);
    l->clipboard->source = source;
    l->clipboard->in_us = in;
    l->clipboard->out_us = out;
    vedit_filters_reset(&l->clipboard->fx);
    l->nclipboard = 1;
}

TEST(t_edl_filters) {
    VeditList *l = mk_list(SRC, 0, 8, true);
    VeditFilters f = l->clips[0].fx;
    CHECK(!vedit_filters_active(&f) && f.speed == 1.0 && f.contrast == 1.0 && f.saturation == 1.0);
    CHECK(!vedit_set_filters(l, &f));   /* no change */
    f.speed = 2.0;
    CHECK(vedit_set_filters(l, &f) && l->clips[0].fx.speed == 2.0 && vedit_filters_active(&l->clips[0].fx));
    CHECK(vedit_undo(l) && l->clips[0].fx.speed == 1.0);
    CHECK(vedit_redo(l) && l->clips[0].fx.speed == 2.0);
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
    VeditFilters f = l->clips[0].fx;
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
    put_clip(l, 0, 1000000, 3000000);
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
    /* test-text: off */
    for (const char *c = fwd1; *c; c++) { if (*c == '\'') strcat(esc1, "'\\''"); else strncat(esc1, c, 1); }
    for (const char *c = fwd2; *c; c++) { if (*c == '\'') strcat(esc2, "'\\''"); else strncat(esc2, c, 1); }
    snprintf(listexp, sizeof listexp, "ffconcat version 1.0\nfile '%s'\nduration 2.000000\nfile '%s'\nduration 2.000000\n", esc1, esc2);
    CHECK(!strcmp(p->list_text, listexp));
    if (strcmp(p->list_text, listexp)) printf("    got:\n%s    exp:\n%s", p->list_text, listexp);
    CHECK(has_text(p->list_text, "it'\\''s a dir/.conqueror-edit-"));
    /* test-text: on */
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
             "-i C:\\vid\\clip.mp4 -filter_complex %s -map [v] -map [a] -map_chapters -1 -c:v libx264 -crf 23 -preset medium "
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
    cases[n++] = (Case){ "color", "lutyuv=y=clip((val-(minval+maxval)/2)*1.5+(minval+maxval)/2+0.2*(maxval-minval)\\,minval\\,maxval),hue=s=0", NULL };      /* no regex: as it is */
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
    /* test-text: off */
    CHECK(!strcmp(g, G_V "[vc];" G_A "[ac];[vc]crop=100:80:4:6,transpose=2,"
                  "lutyuv=y=clip((val-(minval+maxval)/2)*1.2+(minval+maxval)/2-0.1*(maxval-minval)\\,minval\\,maxval),hue=s=1.5,"
                  "setpts=PTS/2,fade=t=in:st=0:d=0.25,fade=t=out:st=0.5:d=0.5[v];"
                  "[ac]atempo=2,volume=-3.5dB,afade=t=in:st=0:d=0.25,afade=t=out:st=0.5:d=0.5[a]"));
    /* test-text: on */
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
    CHECK(has_text(got, "-map [v] -map_chapters -1 -c:v libx264") && !has_text(got, "-map [a]") && has_text(got, " -an -movflags +faststart ") &&
          !has_text(got, "-c:a"));
    vedit_plan_free(p);
    free(p);

    /* Two clips of one source. The first starts at the start of the source: no -ss. */
    VeditList *l = mk_list(SRC, 0, 8, true);
    l->on_keys = false;
    CHECK(vedit_trim_edge(l, 0, VEDIT_EDGE_END, 2000000));
    put_clip(l, 0, 5000000, 7000000);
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

    /* Two clips with filters: the composed graph, each clip with its own filters and an exact number of frames. */
    VeditFilters f;
    vedit_filters_reset(&f);
    f.rotate = 90;
    CHECK(vedit_set_filters(l, &f));
    p = build(l, true, VEDIT_BALANCED, 0, &x264, NULL, NULL, err, true);
    graph_of(p, g, sizeof g);
    CHECK(has_text(g, "[0:v:0]transpose=1,setsar=1,format=yuv420p,fps=30/1:start_time=0,tpad=stop=-1:stop_mode=clone,trim=end_frame=60"));
    CHECK(has_text(g, "[1:v:0]transpose=1,") && has_text(g, "atrim=end_sample=96000[a1]") && has_text(g, "[v0][v1]concat=n=2:v=1:a=0"));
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

/* ---- the export: the progress parser, the extension rule, the replace check ----------------------------------- */

static void feed(VeditProgressParse *p, const char *s) { vedit_progress_feed(p, s, strlen(s)); }

TEST(t_progress_parse) {
    VeditProgressParse p;
    memset(&p, 0, sizeof p);
    CHECK(p.out_us == 0 && p.speed == 0.0 && !p.end);
    /* N/A before the first frame keeps 0. */
    feed(&p, "frame=0\nout_time_us=N/A\nout_time_ms=N/A\nspeed=N/A\nprogress=continue\n");
    CHECK(p.out_us == 0 && p.speed == 0.0 && !p.end);
    /* A line cut in the middle, in three calls. */
    feed(&p, "out_time_");
    CHECK(p.out_us == 0);
    feed(&p, "us=12345");
    CHECK(p.out_us == 0);   /* no new line yet */
    feed(&p, "67\r\nspeed=1.25x\n");
    CHECK(p.out_us == 1234567 && p.speed == 1.25);
    /* out_time_ms is also in microseconds. */
    feed(&p, "out_time_ms=2500000\n");
    CHECK(p.out_us == 2500000);
    /* N/A and a negative time keep the last value. */
    feed(&p, "out_time_us=N/A\nspeed=N/A\nout_time_us=-9223372036854775807\nout_time_ms=-5\n");
    CHECK(p.out_us == 2500000 && p.speed == 1.25);
    /* Bad text keeps the last value. */
    feed(&p, "out_time_us=12abc\nspeed=fast\nspeed=2.5\n");
    CHECK(p.out_us == 2500000 && p.speed == 2.5);
    /* A very long line is ignored, also when it looks like a progress line at its end. */
    char lng[600];
    memset(lng, 'a', sizeof lng);
    memcpy(lng + 500, "out_time_us=99\n", 16);
    vedit_progress_feed(&p, lng, 515);
    CHECK(p.out_us == 2500000);
    feed(&p, "out_time_us=3000000\n");
    CHECK(p.out_us == 3000000);
    /* The end, one byte at a time. */
    const char *end = "out_time_us=4000000\nspeed=103x\nprogress=end\n";
    for (const char *c = end; *c; c++) vedit_progress_feed(&p, c, 1);
    CHECK(p.out_us == 4000000 && p.speed == 103.0 && p.end);
}

/* Nit d: the open of one video is not an undo step; the add of a second video is one undo step. */
TEST(t_edl_open_undo) {
    VeditList *l = vedit_list_new();
    VeditSource a = mk_source(SRC, 0, 8000000, 320, 240, true);
    CHECK(vedit_add_source(l, &a) == 0 && l->nclips == 1);
    CHECK(!vedit_undo(l) && l->why == VEDIT_WHY_NOTHING && l->nclips == 1);
    VeditSource b = mk_source(L"C:\\vid\\other.mp4", 0, 4000000, 320, 240, true);
    CHECK(vedit_add_source(l, &b) == 1 && l->nclips == 2);
    CHECK(vedit_undo(l) && l->nclips == 1 && clip_is(l, 0, 0, 0, 8000000));
    CHECK(!vedit_undo(l));
    CHECK(vedit_redo(l) && l->nclips == 2);
    /* A list that had all its clips deleted: the add is not an undo step, and it clears the redo steps. */
    CHECK(vedit_delete(l, 1) && vedit_delete(l, 0) && l->nclips == 0);
    CHECK(vedit_undo(l) && l->nclips == 1 && vedit_redo(l) && l->nclips == 0);
    VeditSource c = mk_source(L"C:\\vid\\third.mp4", 0, 2000000, 320, 240, true);
    CHECK(vedit_add_source(l, &c) == 2 && l->nclips == 1);
    CHECK(!vedit_redo(l));
    vedit_list_free(l);
}

TEST(t_plan_ext_rule) {
    char err[256] = "";
    VeditCaps caps = caps_of(true, false, false, true);
    wchar_t dir[MAX_PATH * 2], src[MAX_PATH * 2], want[MAX_PATH * 2], leaf[64];
    fx_dir(L"ext");
    fx_path(dir, L"ext");
    _snwprintf(src, MAX_PATH * 2, L"%ls\\clip.mp4", dir);
    VeditList *l = mk_list(src, 0, 8, true);
    static const struct { const wchar_t *typed, *got; bool encode, changed; } cases[] = {
        { L"x.mkv",    L"x.mp4",        false, true  },   /* a known video extension for an MP4 copy */
        { L"x.MKV",    L"x.mp4",        true,  true  },
        { L"my.video", L"my.video.mp4", false, true  },   /* an unknown extension stays */
        { L"x.MP4",    L"x.MP4",        false, false },   /* a matching extension in another case stays */
        { L"x.mp4",    L"x.mp4",        true,  false },
        { L"plain",    L"plain.mp4",    false, false },   /* no extension */
        { L"a.b.mov",  L"a.b.mp4",      true,  true  },
    };
    for (int i = 0; i < (int)(sizeof cases / sizeof cases[0]); i++) {
        VeditPlan *p = build(l, cases[i].encode, VEDIT_BALANCED, 0, &caps, dir, cases[i].typed, err, true);
        _snwprintf(want, MAX_PATH * 2, L"%ls\\%ls", dir, cases[i].got);
        CHECK_WSTR(p->final_path, want);
        CHECK(p->ext_changed == cases[i].changed);
        /* The temporary output always has the extension of the container. */
        wcscpy(leaf, wcsrchr(p->temp_files[p->ntemp - 1], L'\\') + 1);
        CHECK_WSTR(leaf, L"out.mp4");
        CHECK(p->has_audio && p->nclips == 1);
        vedit_plan_free(p);
        free(p);
    }
    /* The plan's own name has no ext_changed. */
    VeditPlan *p = build(l, false, VEDIT_BALANCED, 0, &caps, dir, NULL, err, true);
    CHECK(!p->ext_changed);
    vedit_plan_free(p);
    free(p);
    vedit_list_free(l);

    /* An MKV copy: ".mp4" typed gives ".mkv". */
    _snwprintf(src, MAX_PATH * 2, L"%ls\\clip.mkv", dir);
    l = mk_list(src, 0, 8, true);
    p = build(l, false, VEDIT_BALANCED, 0, &caps, dir, L"y.mp4", err, true);
    _snwprintf(want, MAX_PATH * 2, L"%ls\\y.mkv", dir);
    CHECK_WSTR(p->final_path, want);
    CHECK(p->ext_changed);
    vedit_plan_free(p);
    free(p);

    /* The length of an encode is the length after the speed filter; a source without sound gives no audio. */
    VeditFilters f = l->clips[0].fx;
    f.speed = 2.0;
    CHECK(vedit_set_filters(l, &f));
    p = build(l, true, VEDIT_BALANCED, 0, &caps, dir, NULL, err, true);
    CHECK(p->length_us == 4000000 && p->steps[0].length_us == 4000000 && p->has_audio);
    vedit_plan_free(p);
    free(p);
    vedit_list_free(l);
    l = vedit_list_new();
    VeditSource s = mk_source(src, 0, 8000000, 320, 240, false);
    vedit_add_source(l, &s);
    p = build(l, true, VEDIT_BALANCED, 0, &caps, dir, NULL, err, true);
    CHECK(!p->has_audio && p->nclips == 1);
    vedit_plan_free(p);
    free(p);
    vedit_list_free(l);
}

TEST(t_replace_check) {
    VeditList *l = vedit_list_new();
    CHECK(vedit_replace_check(l, false) == VEDIT_REPLACE_EMPTY);
    VeditSource a = mk_source(SRC, 0, 8000000, 320, 240, true);
    vedit_add_source(l, &a);
    CHECK(vedit_replace_check(l, false) == VEDIT_REPLACE_OK && vedit_replace_check(l, true) == VEDIT_REPLACE_OK);
    CHECK(vedit_replace_check_text(VEDIT_REPLACE_OK)[0] == 0);
    VeditSource b = mk_source(L"C:\\vid\\other.mp4", 0, 4000000, 320, 240, true);
    vedit_add_source(l, &b);
    CHECK(vedit_replace_check(l, false) == VEDIT_REPLACE_CLIPS && vedit_replace_check(l, true) == VEDIT_REPLACE_CLIPS);
    CHECK(strstr(vedit_replace_check_text(VEDIT_REPLACE_CLIPS), "more than one video") != NULL);
    /* All clips from the second video: one video, so Replace is available. */
    CHECK(vedit_delete(l, 0) && vedit_replace_check(l, true) == VEDIT_REPLACE_OK);
    vedit_list_free(l);

    /* An MKV source: a copy keeps MKV, an encode makes MP4. Case is not important. */
    l = vedit_list_new();
    VeditSource m = mk_source(L"C:\\vid\\clip.mkv", 0, 8000000, 320, 240, true);
    vedit_add_source(l, &m);
    CHECK(vedit_replace_check(l, false) == VEDIT_REPLACE_OK && vedit_replace_check(l, true) == VEDIT_REPLACE_FORMAT);
    CHECK(strstr(vedit_replace_check_text(VEDIT_REPLACE_FORMAT), "isn't MP4") != NULL);
    vedit_list_free(l);
    l = vedit_list_new();
    VeditSource u = mk_source(L"C:\\vid\\CLIP.MP4", 0, 8000000, 320, 240, true);
    vedit_add_source(l, &u);
    CHECK(vedit_replace_check(l, true) == VEDIT_REPLACE_OK);
    vedit_list_free(l);
}

/* ---- the journal and the recovery ------------------------------------------------------------------------------ */

#define GUID_A L"0123abcd-4567-89ef-ABCD-0123456789ab"

/* The number of items in a folder ("." and ".." not counted). */
static int items_in_dir(const wchar_t *folder) {
    wchar_t pat[MAX_PATH * 2];
    _snwprintf(pat, MAX_PATH * 2, L"%ls\\*", folder);
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileW(pat, &fd);
    if (f == INVALID_HANDLE_VALUE) return 0;
    int n = 0;
    do if (wcscmp(fd.cFileName, L".") && wcscmp(fd.cFileName, L"..")) n++; while (FindNextFileW(f, &fd));
    FindClose(f);
    return n;
}


static VeditJournalData *jd_new(const wchar_t *folder, const wchar_t *guid) {
    VeditJournalData *d = calloc(1, sizeof *d);
    d->state = VEDIT_JOURNAL_WRITING;
    _snwprintf(d->temp_dir, VEDIT_PATH, L"%ls\\.conqueror-edit-%ls", folder, guid);
    _snwprintf(d->final_path, VEDIT_PATH, L"%ls\\clip (edited).mp4", folder);
    wcscpy(d->leaves[0], L"list.ffconcat");
    wcscpy(d->leaves[1], L"part1.mp4");
    wcscpy(d->leaves[2], L"part12.mp4");
    wcscpy(d->leaves[3], L"out.mp4");
    d->nleaves = 4;
    return d;
}

TEST(t_journal_valid) {
    VeditJournalData *d = jd_new(L"C:\\vid", GUID_A);
    CHECK(vedit_journal_valid(d));
    VeditJournalData *e = malloc(sizeof *e);
    static const wchar_t *const bad_leaves[] = { L"evil.txt", L"part0.mp4", L"part.mp4", L"out", L"out.", L"out.a-b",
                                                 L"out.abcdefghijk", L"..", L"part1.mp4\\x", L"OUT.mp4", L"list.txt" };
    for (int i = 0; i < (int)(sizeof bad_leaves / sizeof bad_leaves[0]); i++) {
        *e = *d;
        wcscpy(e->leaves[1], bad_leaves[i]);
        CHECK(!vedit_journal_valid(e));
    }
    static const wchar_t *const bad_dirs[] = {
        L"C:\\vid\\notours",
        L"C:\\vid\\.conqueror-edit-0123abcd-4567-89ef-ABCD-0123456789a",     /* one digit less */
        L"C:\\vid\\.conqueror-edit-0123abcd-4567-89ef-ABCD-0123456789abc",   /* one digit more */
        L"C:\\vid\\.conqueror-edit-0123abcg-4567-89ef-ABCD-0123456789ab",    /* not hexadecimal */
        L"vid\\.conqueror-edit-" GUID_A,                                      /* relative */
        L"C:vid\\.conqueror-edit-" GUID_A,
        L"C:\\vid\\..\\.conqueror-edit-" GUID_A,
        L"C:\\vid\\.\\.conqueror-edit-" GUID_A,
        L"C:/vid/.conqueror-edit-" GUID_A,
        L"\\\\?\\C:\\vid\\.conqueror-edit-" GUID_A,
    };
    for (int i = 0; i < (int)(sizeof bad_dirs / sizeof bad_dirs[0]); i++) {
        *e = *d;
        wcscpy(e->temp_dir, bad_dirs[i]);
        CHECK(!vedit_journal_valid(e));
    }
    /* The final path and the original must be in the folder of the temporary folder. */
    *e = *d;
    wcscpy(e->final_path, L"C:\\other\\clip (edited).mp4");
    CHECK(!vedit_journal_valid(e));
    *e = *d;
    wcscpy(e->final_path, L"clip (edited).mp4");
    CHECK(!vedit_journal_valid(e));
    *e = *d;
    wcscpy(e->original, L"C:\\Windows\\clip.mp4");
    CHECK(!vedit_journal_valid(e));
    *e = *d;
    wcscpy(e->original, L"C:\\VID\\clip.mp4");   /* case is not important on Windows */
#ifdef _WIN32
    CHECK(vedit_journal_valid(e));
#else
    CHECK(!vedit_journal_valid(e));
#endif
    /* Two "out" leaves, the same leaf two times, no leaf. */
    *e = *d;
    wcscpy(e->leaves[1], L"out.mkv");
    CHECK(!vedit_journal_valid(e));
    *e = *d;
    wcscpy(e->leaves[2], L"PART1.mp4");
    CHECK(!vedit_journal_valid(e));
    *e = *d;
    e->nleaves = 0;
    CHECK(!vedit_journal_valid(e));
    /* States 3 and 4 need the original; state 4 needs the path in the Recycle Bin. */
    *e = *d;
    e->state = VEDIT_JOURNAL_REPLACING;
    CHECK(!vedit_journal_valid(e));
    wcscpy(e->original, L"C:\\vid\\clip.mp4");
    CHECK(vedit_journal_valid(e));
    e->state = VEDIT_JOURNAL_REPLACED;
    CHECK(!vedit_journal_valid(e));
    wcscpy(e->recycled, L"C:\\$Recycle.Bin\\S-1-5-21-1\\$R1.mp4");
    CHECK(vedit_journal_valid(e));
    e->state = 5;
    CHECK(!vedit_journal_valid(e));
#ifdef _WIN32
    /* A UNC folder. */
    free(d);
    d = jd_new(L"\\\\server\\share\\vid", GUID_A);
    CHECK(vedit_journal_valid(d));
#endif
    free(d);
    free(e);
}

/* Writes a journal file by hand (for the tests of a journal that the export does not make). */
static void put_w(HANDLE h, const wchar_t *s) {
    DWORD w, n = (DWORD)wcslen(s);
    WriteFile(h, &n, 4, &w, NULL);
    WriteFile(h, s, n * 2, &w, NULL);
}

static bool write_raw(const wchar_t *path, const VeditJournalData *d) {
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_NEW, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD w, state = (DWORD)d->state, count = (DWORD)d->nleaves;
    WriteFile(h, "CONQVED1", 8, &w, NULL);
    WriteFile(h, &state, 4, &w, NULL);
    WriteFile(h, &count, 4, &w, NULL);
    put_w(h, d->temp_dir);
    for (int i = 0; i < d->nleaves; i++) put_w(h, d->leaves[i]);
    put_w(h, d->final_path);
    put_w(h, d->original);
    if (d->recycled[0]) put_w(h, d->recycled);
    CloseHandle(h);
    return true;
}

static bool exists_w(const wchar_t *p) { return GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES; }

static bool has_bytes(const wchar_t *path, const char *want) {
    char buf[256] = "";
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD got = 0;
    ReadFile(h, buf, sizeof buf - 1, &got, NULL);
    CloseHandle(h);
    buf[got] = 0;
    return !strcmp(buf, want);
}

static void make_file(const wchar_t *path, const char *data) {
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_NEW, 0, NULL);
    DWORD w;
    if (h == INVALID_HANDLE_VALUE) return;
    WriteFile(h, data, (DWORD)strlen(data), &w, NULL);
    CloseHandle(h);
}

/* A plan of a copy with two clips in the fixture folder "jr" (temporary leaves: list, two parts, out). */
static VeditPlan *jr_plan(VeditList **lo, const wchar_t *dir) {
    wchar_t src[MAX_PATH * 2];
    _snwprintf(src, MAX_PATH * 2, L"%ls\\clip.mp4", dir);
    VeditList *l = mk_list(src, 0, 8, true);
    CHECK(vedit_split(l, 3000000) && l->nclips == 2);
    char err[256] = "";
    VeditCaps caps = caps_of(true, false, false, true);
    VeditPlan *p = build(l, false, VEDIT_BALANCED, 0, &caps, NULL, NULL, err, true);
    CHECK(p->ntemp == 4);
    *lo = l;
    return p;
}

static void journal_file(const VeditPlan *p, const wchar_t *jdir, wchar_t *out) {
    _snwprintf(out, MAX_PATH * 2, L"%ls\\vedit-%ls.job", jdir, wcsstr(p->temp_dir, L".conqueror-edit-") + 16);
}

TEST(t_journal_round_trip) {
    wchar_t dir[MAX_PATH * 2], jdir[MAX_PATH * 2], jpath[MAX_PATH * 2], src[MAX_PATH * 2];
    fx_dir(L"jr");
    fx_dir(L"jr\\journal");
    fx_path(dir, L"jr");
    fx_path(jdir, L"jr\\journal");
    VeditList *l;
    VeditPlan *p = jr_plan(&l, dir);
    _snwprintf(src, MAX_PATH * 2, L"%ls\\clip.mp4", dir);
    VeditJournalData *d = malloc(sizeof *d);

    /* Write: state 1, the leaves, the final path, no original. */
    VeditJournal *j = vedit_journal_create(jdir, p, NULL);
    CHECK(j != NULL);
    journal_file(p, jdir, jpath);
    CHECK_WSTR(vedit_journal_path(j), jpath);
    CHECK(vedit_journal_read(jpath, d));
    CHECK(d->state == VEDIT_JOURNAL_WRITING && d->nleaves == 4);
    CHECK_WSTR(d->temp_dir, p->temp_dir);
    CHECK_WSTR(d->final_path, p->final_path);
    CHECK_WSTR(d->leaves[0], L"list.ffconcat");
    CHECK_WSTR(d->leaves[1], L"part1.mp4");
    CHECK_WSTR(d->leaves[2], L"part2.mp4");
    CHECK_WSTR(d->leaves[3], L"out.mp4");
    CHECK(d->original[0] == 0 && d->recycled[0] == 0 && vedit_journal_valid(d));
    /* A second journal of the same plan can not be made. */
    CHECK(vedit_journal_create(jdir, p, NULL) == NULL);
    /* The change of state. */
    CHECK(vedit_journal_set_state(j, VEDIT_JOURNAL_PUBLISHING));
    CHECK(vedit_journal_read(jpath, d) && d->state == VEDIT_JOURNAL_PUBLISHING && d->nleaves == 4);
    CHECK(!vedit_journal_set_state(j, 9));
    /* The lock: the recovery skips the journal of a live export and touches nothing. */
    CHECK(vedit_recover(jdir, NULL, NULL) == 0 && exists_w(jpath));
    vedit_journal_close(j, true);
    CHECK(!exists_w(jpath));

    /* Replace: the original, then the path in the Recycle Bin and state 4. */
    j = vedit_journal_create(jdir, p, src);
    CHECK(j != NULL);
    CHECK(vedit_journal_set_state(j, VEDIT_JOURNAL_REPLACING));
    CHECK(vedit_journal_read(jpath, d) && d->state == VEDIT_JOURNAL_REPLACING && d->recycled[0] == 0);
    CHECK_WSTR(d->original, src);
    CHECK(vedit_journal_set_recycled(j, L"C:\\$Recycle.Bin\\S-1-5-21-1\\$R1AB2CD.mp4"));
    CHECK(vedit_journal_read(jpath, d) && d->state == VEDIT_JOURNAL_REPLACED && vedit_journal_valid(d));
    CHECK_WSTR(d->recycled, L"C:\\$Recycle.Bin\\S-1-5-21-1\\$R1AB2CD.mp4");
    CHECK_WSTR(d->original, src);
    vedit_journal_close(j, false);
    CHECK(exists_w(jpath));
    DeleteFileW(jpath);

    /* The journal refuses an original in another folder, and a plan with a temporary file outside its folder. */
    CHECK(vedit_journal_create(jdir, p, L"C:\\other\\clip.mp4") == NULL);
    wchar_t *keep = p->temp_files[1], elsewhere[] = L"C:\\elsewhere\\part1.mp4";
    p->temp_files[1] = elsewhere;
    CHECK(vedit_journal_create(jdir, p, NULL) == NULL);
    p->temp_files[1] = keep;
    CHECK(!exists_w(jpath) && items_in_dir(jdir) == 0);

    /* A cut file is not a journal. */
    VeditJournalData *raw = jd_new(dir, GUID_A);
    CHECK(write_raw(jpath, raw));
    free(raw);
    HANDLE h = CreateFileW(jpath, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    SetFilePointer(h, 30, NULL, FILE_BEGIN);
    SetEndOfFile(h);
    CloseHandle(h);
    CHECK(!vedit_journal_read(jpath, d));
    DeleteFileW(jpath);

    free(d);
    vedit_plan_free(p);
    free(p);
    vedit_list_free(l);
}

typedef struct Reports { int n[5]; wchar_t published[MAX_PATH * 2]; } Reports;

static void on_report(void *user, VeditRecoverWhat what, const wchar_t *journal, const wchar_t *published) {
    Reports *r = user;
    (void)journal;
    if ((int)what < 5) r->n[what]++;
    if (published) wcscpy(r->published, published);
}

/* Makes the temporary folder of a plan with each listed file (the text is the leaf), and a journal. */
static VeditJournal *stage(const VeditPlan *p, const wchar_t *jdir, const wchar_t *original, int state) {
    CreateDirectoryW(p->temp_dir, NULL);
    for (int i = 0; i < p->ntemp; i++) {
        char t[64];
        w2u(wcsrchr(p->temp_files[i], L'\\') + 1, t, sizeof t);
        make_file(p->temp_files[i], t);
    }
    VeditJournal *j = vedit_journal_create(jdir, p, original);
    CHECK(j != NULL);
    if (j && state > 1) CHECK(vedit_journal_set_state(j, state));
    return j;
}

TEST(t_recover) {
    wchar_t dir[MAX_PATH * 2], jdir[MAX_PATH * 2], jpath[MAX_PATH * 2], src[MAX_PATH * 2], other[MAX_PATH * 2];
    fx_dir(L"rc");
    fx_dir(L"rc\\journal");
    fx_path(dir, L"rc");
    fx_path(jdir, L"rc\\journal");
    fx_path(other, L"rc\\other.txt");
    make_file(other, "other");
    VeditList *l;
    VeditPlan *p = jr_plan(&l, dir);
    _snwprintf(src, MAX_PATH * 2, L"%ls\\clip.mp4", dir);
    Reports rp;

    /* State 1: the listed files go, a file that is not listed stays, so the folder stays. */
    VeditJournal *j = stage(p, jdir, NULL, VEDIT_JOURNAL_WRITING);
    journal_file(p, jdir, jpath);
    wchar_t stranger[MAX_PATH * 2];
    _snwprintf(stranger, MAX_PATH * 2, L"%ls\\keep.txt", p->temp_dir);
    make_file(stranger, "keep");
    vedit_journal_close(j, false);
    memset(&rp, 0, sizeof rp);
    CHECK(vedit_recover(jdir, on_report, &rp) == 1 && rp.n[VEDIT_RECOVER_CLEANED] == 1 && rp.published[0] == 0);
    for (int i = 0; i < p->ntemp; i++) CHECK(!exists_w(p->temp_files[i]));
    CHECK(has_bytes(stranger, "keep") && exists_w(p->temp_dir) && !exists_w(jpath));
    DeleteFileW(stranger);
    RemoveDirectoryW(p->temp_dir);
    CHECK(!exists_w(p->final_path) && has_bytes(other, "other"));

    /* A live journal and a journal that another program holds open: skipped, nothing touched. */
    vedit_plan_free(p);
    free(p);
    vedit_list_free(l);
    p = jr_plan(&l, dir);
    j = stage(p, jdir, NULL, VEDIT_JOURNAL_WRITING);
    journal_file(p, jdir, jpath);
    memset(&rp, 0, sizeof rp);
    CHECK(vedit_recover(jdir, on_report, &rp) == 0 && rp.n[VEDIT_RECOVER_LIVE] == 1);
    vedit_journal_close(j, false);
    HANDLE h = CreateFileW(jpath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    CHECK(h != INVALID_HANDLE_VALUE);
    memset(&rp, 0, sizeof rp);
    CHECK(vedit_recover(jdir, on_report, &rp) == 0 && rp.n[VEDIT_RECOVER_LIVE] == 1);
    for (int i = 0; i < p->ntemp; i++) CHECK(exists_w(p->temp_files[i]));
    CloseHandle(h);

    /* State 2: the output gets the final name; here the final name is taken, so it gets the next free name. */
    {
        /* change the state of the closed journal by hand: set it again through a new open */
        HANDLE w = CreateFileW(jpath, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
        DWORD state = VEDIT_JOURNAL_PUBLISHING, n;
        SetFilePointer(w, 8, NULL, FILE_BEGIN);
        WriteFile(w, &state, 4, &n, NULL);
        CloseHandle(w);
    }
    make_file(p->final_path, "taken");
    wchar_t next[MAX_PATH * 2];
    _snwprintf(next, MAX_PATH * 2, L"%ls\\clip (edited 2).mp4", dir);
    memset(&rp, 0, sizeof rp);
    CHECK(vedit_recover(jdir, on_report, &rp) == 1 && rp.n[VEDIT_RECOVER_PUBLISHED] == 1);
    CHECK_WSTR(rp.published, next);
    CHECK(has_bytes(p->final_path, "taken") && has_bytes(next, "out.mp4"));
    CHECK(!exists_w(p->temp_dir) && !exists_w(jpath) && has_bytes(other, "other"));
    DeleteFileW(next);
    DeleteFileW(p->final_path);

    /* State 4: the original is in the Recycle Bin, so its name is free: the output goes there. */
    vedit_plan_free(p);
    free(p);
    vedit_list_free(l);
    p = jr_plan(&l, dir);
    j = stage(p, jdir, src, VEDIT_JOURNAL_REPLACING);
    CHECK(vedit_journal_set_recycled(j, L"C:\\$Recycle.Bin\\S-1-5-21-1\\$R1.mp4"));
    vedit_journal_close(j, false);
    memset(&rp, 0, sizeof rp);
    CHECK(vedit_recover(jdir, on_report, &rp) == 1 && rp.n[VEDIT_RECOVER_PUBLISHED] == 1);
    CHECK_WSTR(rp.published, src);
    CHECK(has_bytes(src, "out.mp4") && !exists_w(p->temp_dir) && !exists_w(p->final_path));
    DeleteFileW(src);

    /* State 3: the original is still there: it stays, and the output gets a free "(edited)" name. */
    vedit_plan_free(p);
    free(p);
    vedit_list_free(l);
    p = jr_plan(&l, dir);
    make_file(src, "original");
    j = stage(p, jdir, src, VEDIT_JOURNAL_REPLACING);
    vedit_journal_close(j, false);
    memset(&rp, 0, sizeof rp);
    CHECK(vedit_recover(jdir, on_report, &rp) == 1 && rp.n[VEDIT_RECOVER_PUBLISHED] == 1);
    CHECK_WSTR(rp.published, p->final_path);
    CHECK(has_bytes(src, "original") && has_bytes(p->final_path, "out.mp4") && !exists_w(p->temp_dir));
    DeleteFileW(p->final_path);
    DeleteFileW(src);

    /* A refused leaf and a refused folder name: the journal stays and no file changes. */
    VeditJournalData *d = jd_new(dir, GUID_A);
    wcscpy(d->leaves[1], L"evil.txt");
    CreateDirectoryW(d->temp_dir, NULL);
    wchar_t evil[MAX_PATH * 2], out[MAX_PATH * 2], raw[MAX_PATH * 2];
    _snwprintf(evil, MAX_PATH * 2, L"%ls\\evil.txt", d->temp_dir);
    _snwprintf(out, MAX_PATH * 2, L"%ls\\out.mp4", d->temp_dir);
    make_file(evil, "evil");
    make_file(out, "out");
    _snwprintf(raw, MAX_PATH * 2, L"%ls\\vedit-%ls.job", jdir, GUID_A);
    CHECK(write_raw(raw, d));
    memset(&rp, 0, sizeof rp);
    CHECK(vedit_recover(jdir, on_report, &rp) == 0 && rp.n[VEDIT_RECOVER_REFUSED] == 1);
    CHECK(has_bytes(evil, "evil") && has_bytes(out, "out") && exists_w(raw));
    DeleteFileW(raw);
    DeleteFileW(evil);
    DeleteFileW(out);
    RemoveDirectoryW(d->temp_dir);

    wchar_t notours[MAX_PATH * 2];
    _snwprintf(notours, MAX_PATH * 2, L"%ls\\notours", dir);
    CreateDirectoryW(notours, NULL);
    _snwprintf(d->temp_dir, VEDIT_PATH, L"%ls", notours);
    wcscpy(d->leaves[1], L"part1.mp4");
    _snwprintf(out, MAX_PATH * 2, L"%ls\\out.mp4", notours);
    make_file(out, "mine");
    d->state = VEDIT_JOURNAL_WRITING;
    CHECK(write_raw(raw, d));
    memset(&rp, 0, sizeof rp);
    CHECK(vedit_recover(jdir, on_report, &rp) == 0 && rp.n[VEDIT_RECOVER_REFUSED] == 1);
    CHECK(has_bytes(out, "mine") && exists_w(raw));
    DeleteFileW(raw);

    /* A relative temporary folder. */
    _snwprintf(d->temp_dir, VEDIT_PATH, L"rc\\.conqueror-edit-%ls", GUID_A);
    _snwprintf(d->final_path, VEDIT_PATH, L"rc\\clip (edited).mp4");
    CHECK(write_raw(raw, d));
    memset(&rp, 0, sizeof rp);
    CHECK(vedit_recover(jdir, on_report, &rp) == 0 && rp.n[VEDIT_RECOVER_REFUSED] == 1 && exists_w(raw));
    DeleteFileW(raw);
    /* A file with another name in the journal folder is not a journal. */
    _snwprintf(raw, MAX_PATH * 2, L"%ls\\other.job", jdir);
    make_file(raw, "x");
    memset(&rp, 0, sizeof rp);
    CHECK(vedit_recover(jdir, on_report, &rp) == 0 && rp.n[0] + rp.n[1] + rp.n[2] + rp.n[3] + rp.n[4] == 0);
    CHECK(has_bytes(raw, "x"));
    DeleteFileW(raw);
    DeleteFileW(out);
    RemoveDirectoryW(notours);
    free(d);

    /* The temporary folder is now a junction to another folder: the recovery refuses the journal, keeps it, and
     * touches no file in the target of the junction. */
    vedit_plan_free(p);
    free(p);
    vedit_list_free(l);
    p = jr_plan(&l, dir);
    j = stage(p, jdir, NULL, VEDIT_JOURNAL_WRITING);
    journal_file(p, jdir, jpath);
    vedit_journal_close(j, false);
    for (int i = 0; i < p->ntemp; i++) DeleteFileW(p->temp_files[i]);
    CHECK(RemoveDirectoryW(p->temp_dir));
    wchar_t target[MAX_PATH * 2], cmd[MAX_PATH * 6], t[MAX_PATH * 2];
    fx_dir(L"rc\\elsewhere");
    fx_path(target, L"rc\\elsewhere");
    for (int i = 0; i < p->ntemp; i++) {   /* files with the names of the temporary files, in the target */
        _snwprintf(t, MAX_PATH * 2, L"%ls%ls", target, wcsrchr(p->temp_files[i], L'\\'));
        make_file(t, "user data");
    }
    _snwprintf(cmd, MAX_PATH * 6, L"cmd /c mklink /J \"%ls\" \"%ls\" >nul", p->temp_dir, target);
    int made = _wsystem(cmd);
    CHECK(made == 0);
    if (made == 0) {
        DWORD a = GetFileAttributesW(p->temp_dir);
        CHECK(a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_REPARSE_POINT));
        memset(&rp, 0, sizeof rp);
        CHECK(vedit_recover(jdir, on_report, &rp) == 0 && rp.n[VEDIT_RECOVER_REFUSED] == 1 && exists_w(jpath));
        CHECK(!exists_w(p->final_path));
        RemoveDirectoryW(p->temp_dir);   /* removes the junction, not the target */
    }
    for (int i = 0; i < p->ntemp; i++) {
        _snwprintf(t, MAX_PATH * 2, L"%ls%ls", target, wcsrchr(p->temp_files[i], L'\\'));
        CHECK(has_bytes(t, "user data"));
        DeleteFileW(t);
    }
    DeleteFileW(jpath);
    RemoveDirectoryW(target);

    CHECK(items_in_dir(jdir) == 0 && has_bytes(other, "other"));
    vedit_plan_free(p);
    free(p);
    vedit_list_free(l);
}

/* ---- hardware export (docs/notes/video-editor.md, section "Hardware export") ----------------------------------- */

/* The caps of a PC with an NVIDIA card and an AMD card: NVENC for all three formats, AMF for H.264 and HEVC (the
 * AV1 test failed), Direct3D 12 on adapter 1, the processor encoders of the bundled LGPL ffmpeg. */
static VeditCaps hw_caps(bool tested) {
    VeditCaps c;
    memset(&c, 0, sizeof c);
    c.aac = c.libopenh264 = c.h264_mf = c.mpeg4 = true;
    VeditEnc listed[] = { VEDIT_ENC_H264_NVENC, VEDIT_ENC_HEVC_NVENC, VEDIT_ENC_AV1_NVENC, VEDIT_ENC_H264_AMF,
                          VEDIT_ENC_HEVC_AMF, VEDIT_ENC_AV1_AMF, VEDIT_ENC_H264_D3D12, VEDIT_ENC_H264_QSV,
                          VEDIT_ENC_H264_MF_HW, VEDIT_ENC_SVTAV1, VEDIT_ENC_AOM, VEDIT_ENC_OPENH264, VEDIT_ENC_H264_MF,
                          VEDIT_ENC_MPEG4 };
    for (size_t i = 0; i < sizeof listed / sizeof listed[0]; i++) c.listed[listed[i]] = true;
    c.d3d12_adapter = 1;
    if (tested) {
        c.hw_tested = true;
        c.works[VEDIT_ENC_H264_NVENC] = c.works[VEDIT_ENC_HEVC_NVENC] = c.works[VEDIT_ENC_AV1_NVENC] = 1;
        c.works[VEDIT_ENC_H264_AMF] = c.works[VEDIT_ENC_HEVC_AMF] = 1;
        c.works[VEDIT_ENC_H264_D3D12] = 1;
        c.hwdec = true;
    }
    return c;
}

TEST(t_enc_table) {
    for (int e = VEDIT_ENC_NONE + 1; e < VEDIT_ENC_COUNT; e++) {
        const VeditEncInfo *i = vedit_enc_info((VeditEnc)e);
        CHECK(i && i->name && i->name[0] && i->label && i->label[0]);
    }
    CHECK(!vedit_enc_info(VEDIT_ENC_NONE) && !vedit_enc_info(VEDIT_ENC_COUNT));
    CHECK(vedit_enc_hardware(VEDIT_ENC_AV1_NVENC) && vedit_enc_hardware(VEDIT_ENC_H264_MF_HW));
    CHECK(!vedit_enc_hardware(VEDIT_ENC_H264_MF) && !vedit_enc_hardware(VEDIT_ENC_SVTAV1));
    CHECK(!strcmp(vedit_codec_label(VEDIT_HEVC), "HEVC") && !strcmp(vedit_codec_label(VEDIT_AV1), "AV1"));

    /* The -encoders list sets "listed" for each row of the table (h264_mf is a hardware and a software row). */
    static const char LIST[] =
        "Encoders:\n ------\n"
        " V....D av1_nvenc            NVIDIA NVENC av1 encoder (codec av1)\n"
        " V....D h264_mf              H264 via MediaFoundation (codec h264)\n"
        " V..... libsvtav1            SVT-AV1 (codec av1)\n"
        " V....D hevc_d3d12va         D3D12VA hevc encoder (codec hevc)\n";
    VeditCaps c;
    vedit_parse_encoders(LIST, &c);
    CHECK(c.listed[VEDIT_ENC_AV1_NVENC] && c.listed[VEDIT_ENC_H264_MF] && c.listed[VEDIT_ENC_H264_MF_HW]);
    CHECK(c.listed[VEDIT_ENC_SVTAV1] && c.listed[VEDIT_ENC_HEVC_D3D12] && !c.listed[VEDIT_ENC_H264_NVENC]);
    CHECK(c.h264_mf && !c.hw_tested && c.d3d12_adapter == -1);
}

TEST(t_pick_encoders) {
    VeditEnc e[8];
    VeditCaps c = hw_caps(false);
    /* Before the test encodes: the processor only. */
    int n = vedit_pick_encoders(&c, VEDIT_H264, true, e, 8);
    CHECK(n == 3 && e[0] == VEDIT_ENC_OPENH264 && e[1] == VEDIT_ENC_H264_MF && e[2] == VEDIT_ENC_MPEG4);
    CHECK(vedit_pick_encoders(&c, VEDIT_HEVC, true, e, 8) == 0);
    n = vedit_pick_encoders(&c, VEDIT_AV1, true, e, 8);
    CHECK(n == 2 && e[0] == VEDIT_ENC_SVTAV1 && e[1] == VEDIT_ENC_AOM);
    /* After: the cards that passed, in the order NVENC, Quick Sync, AMF, Direct3D 12, Media Foundation. A listed
     * encoder that failed its test (Quick Sync, Media Foundation, AMF AV1) is not chosen. */
    c = hw_caps(true);
    n = vedit_pick_encoders(&c, VEDIT_H264, true, e, 8);
    CHECK(n == 6 && e[0] == VEDIT_ENC_H264_NVENC && e[1] == VEDIT_ENC_H264_AMF && e[2] == VEDIT_ENC_H264_D3D12 &&
          e[3] == VEDIT_ENC_OPENH264);
    n = vedit_pick_encoders(&c, VEDIT_HEVC, true, e, 8);
    CHECK(n == 2 && e[0] == VEDIT_ENC_HEVC_NVENC && e[1] == VEDIT_ENC_HEVC_AMF);
    n = vedit_pick_encoders(&c, VEDIT_AV1, true, e, 8);
    CHECK(n == 3 && e[0] == VEDIT_ENC_AV1_NVENC && e[1] == VEDIT_ENC_SVTAV1);
    /* The processor only. */
    n = vedit_pick_encoders(&c, VEDIT_H264, false, e, 8);
    CHECK(n == 3 && e[0] == VEDIT_ENC_OPENH264);
    CHECK(vedit_pick_encoders(&c, VEDIT_HEVC, false, e, 8) == 0);
    /* The limit of out. */
    CHECK(vedit_pick_encoders(&c, VEDIT_H264, true, e, 2) == 2 && e[1] == VEDIT_ENC_H264_AMF);
    CHECK(vedit_pick_encoders(NULL, VEDIT_H264, true, e, 8) == 0);
}

/* Builds an encode of one clip (2 s to 4 s) with the codec and the switches. */
static VeditPlan *enc_hw(const VeditCaps *caps, VeditCodec codec, bool no_hw, VeditEnc force, const char *vcodec,
                         int w, int h, char *err, bool expect_ok) {
    VeditList *l = vedit_list_new();
    VeditSource s = mk_source(SRC, 0, 8000000, w, h, true);
    strcpy(s.vcodec, vcodec);
    vedit_add_source(l, &s);
    l->on_keys = false;
    CHECK(vedit_trim_edge(l, 0, VEDIT_EDGE_START, 2000000) && vedit_trim_edge(l, 0, VEDIT_EDGE_END, 4000000));
    VeditPlan *p = vedit_plan_new();
    VeditOptions o = { 0 };
    o.encode = true;
    o.preset = VEDIT_BALANCED;
    o.codec = codec;
    o.no_hardware = no_hw;
    o.force = force;
    err[0] = 0;
    bool ok = vedit_plan_build(l, &o, caps, L"C:\\ff\\ffmpeg.exe", p, err, 256);
    CHECK(ok == expect_ok);
    if (ok != expect_ok) printf("    error text: %s\n", err);
    vedit_list_free(l);
    return p;
}

static int chain_len(const VeditStep *s) { int n = 0; for (; s; s = s->alt) n++; return n; }

/* VAAPI: the device, the copy to the card and the rate. x264 is the alternative. */
TEST(t_plan_vaapi) {
    char err[256], got[8192];
    VeditCaps c;
    memset(&c, 0, sizeof c);
    c.aac = c.hw_tested = c.listed[VEDIT_ENC_X264] = c.listed[VEDIT_ENC_H264_VAAPI] = true;
    c.works[VEDIT_ENC_H264_VAAPI] = 1;
    VeditPlan *p = enc_hw(&c, VEDIT_H264, false, VEDIT_ENC_NONE, "h264", 1280, 720, err, true);
    CHECK(p->nsteps == 1 && p->steps[0].enc == VEDIT_ENC_H264_VAAPI && chain_len(&p->steps[0]) == 2);
    join_step(&p->steps[0], got, sizeof got);
    CHECK(has_text(got, "-init_hw_device vaapi=hw -filter_hw_device hw ") && has_text(got, "[vc]format=nv12,hwupload[v]"));
    CHECK(has_text(got, "-c:v h264_vaapi -b:v 2211840 -maxrate 3317760 -bufsize 4423680 -g 150 "));
    if (p->steps[0].alt) join_step(p->steps[0].alt, got, sizeof got);
    CHECK(p->steps[0].alt && p->steps[0].alt->enc == VEDIT_ENC_X264 && !has_text(got, "hwupload"));
    vedit_plan_free(p);
}

TEST(t_plan_hardware) {
    char err[256], got[8192], v[256], out[1024];
    VeditCaps c = hw_caps(true);

    /* H.264 on NVENC, with AMF, Direct3D 12 and two processor encoders as the alternatives (3 cards and 2
     * processor encoders at most). */
    VeditPlan *p = enc_hw(&c, VEDIT_H264, false, VEDIT_ENC_NONE, "h264", 1280, 720, err, true);
    CHECK(p->nsteps == 1 && p->steps[0].enc == VEDIT_ENC_H264_NVENC && chain_len(&p->steps[0]) == 5);
    join_step(&p->steps[0], got, sizeof got);
    /* 1280 x 720 x 30 x 0.080 = 2211840 bit/s, the peak 1.5 times, the buffer 2 times, a keyframe each 5 s */
    CHECK(has_text(got, "-c:v h264_nvenc -preset p5 -tune hq -rc vbr -b:v 2211840 -maxrate 3317760 -bufsize 4423680 "
                        "-g 150 -c:a aac -b:a 128k -movflags +faststart "));
    CHECK(!has_text(got, "-hwaccel"));   /* H.264 under 4K decodes on the processor */
    narrow_temp(p, 0, out, sizeof out);
    const VeditStep *a1 = p->steps[0].alt, *a2 = a1 ? a1->alt : NULL, *a3 = a2 ? a2->alt : NULL;
    CHECK(a1 && a1->enc == VEDIT_ENC_H264_AMF && a2 && a2->enc == VEDIT_ENC_H264_D3D12 && a3 &&
          a3->enc == VEDIT_ENC_OPENH264 && a3->alt && a3->alt->enc == VEDIT_ENC_H264_MF && !a3->alt->alt);
    for (const VeditStep *st = &p->steps[0]; st; st = st->alt) {   /* each one writes the same file, with -n */
        char last[1024];
        w2u(st->argv[st->argc - 1], last, sizeof last);
        CHECK(!strcmp(last, out) && st->length_us == p->steps[0].length_us);
        join_step(st, got, sizeof got);
        CHECK(has_text(got, " -n "));
    }
    if (a1) {
        join_step(a1, got, sizeof got);
        CHECK(has_text(got, "-c:v h264_amf -quality balanced -rc vbr_peak -b:v 2211840 -maxrate 3317760 "));
    }
    if (a2) {   /* Direct3D 12: the device of adapter 1, and the upload at the end of the graph */
        join_step(a2, got, sizeof got);
        CHECK(has_text(got, "-init_hw_device d3d12va=hw:1 -filter_hw_device hw "));
        CHECK(has_text(got, "-c:v h264_d3d12va -rc_mode VBR -b:v 2211840 "));
        arg_after(a2, "-filter_complex", v, sizeof v);
        CHECK(!strcmp(v, "[0:v:0]setsar=1,format=yuv420p[vc];" G_A "[a];[vc]format=nv12,hwupload[v]"));
    }
    if (a3) {   /* the processor: the graph and the arguments of the first version */
        join_step(a3, got, sizeof got);
        CHECK(has_text(got, "-c:v libopenh264 -b:v 2211840 -c:a aac") && !has_text(got, "-g "));
        arg_after(a3, "-filter_complex", v, sizeof v);
        CHECK(!strcmp(v, G_V "[v];" G_A "[a]"));
    }
    vedit_plan_free(p);
    CHECK(p->nsteps == 0 && p->steps == NULL);
    free(p);

    /* HEVC: the hvc1 tag, 0.7 times the rate; an HEVC source decodes on the card. */
    p = enc_hw(&c, VEDIT_HEVC, false, VEDIT_ENC_NONE, "hevc", 1280, 720, err, true);
    CHECK(p->steps[0].enc == VEDIT_ENC_HEVC_NVENC && chain_len(&p->steps[0]) == 2);
    join_step(&p->steps[0], got, sizeof got);
    CHECK(has_text(got, "-c:v hevc_nvenc ") && has_text(got, "-b:v 1548288 ") && has_text(got, "-tag:v hvc1 "));
    CHECK(has_text(got, "-hwaccel " VEDIT_HWDEC " -ss 1.999500 -t 2.000000 -i C:\\vid\\clip.mp4"));
    vedit_plan_free(p);
    free(p);

    /* AV1: NVENC, then SVT-AV1 and libaom. */
    p = enc_hw(&c, VEDIT_AV1, false, VEDIT_ENC_NONE, "h264", 3840, 2160, err, true);
    CHECK(p->steps[0].enc == VEDIT_ENC_AV1_NVENC && p->steps[0].alt && p->steps[0].alt->enc == VEDIT_ENC_SVTAV1);
    join_step(&p->steps[0], got, sizeof got);
    CHECK(has_text(got, "-c:v av1_nvenc ") && has_text(got, "-hwaccel " VEDIT_HWDEC " "));   /* H.264 at 4K: the card */
    if (p->steps[0].alt) {
        join_step(p->steps[0].alt, got, sizeof got);
        CHECK(has_text(got, "-c:v libsvtav1 -preset 8 -b:v "));
    }
    vedit_plan_free(p);
    free(p);

    /* The processor only: no -hwaccel, no hardware encoder. */
    p = enc_hw(&c, VEDIT_H264, true, VEDIT_ENC_NONE, "hevc", 1280, 720, err, true);
    CHECK(p->steps[0].enc == VEDIT_ENC_OPENH264 && chain_len(&p->steps[0]) == 2);
    join_step(&p->steps[0], got, sizeof got);
    CHECK(!has_text(got, "-hwaccel") && !has_text(got, "nvenc"));
    vedit_plan_free(p);
    free(p);
    p = enc_hw(&c, VEDIT_HEVC, true, VEDIT_ENC_NONE, "h264", 1280, 720, err, false);
    CHECK(!strcmp(err, "This PC has no encoder for HEVC."));
    free(p);

    /* A forced encoder: one step with no alternative (the tests of the real cards use it). */
    p = enc_hw(&c, VEDIT_H264, false, VEDIT_ENC_HEVC_AMF, "h264", 1280, 720, err, true);
    CHECK(p->steps[0].enc == VEDIT_ENC_HEVC_AMF && !p->steps[0].alt);
    vedit_plan_free(p);
    free(p);

    /* Before the test encodes, the processor makes the H.264 video. */
    VeditCaps untested = hw_caps(false);
    p = enc_hw(&untested, VEDIT_H264, false, VEDIT_ENC_NONE, "hevc", 1280, 720, err, true);
    CHECK(p->steps[0].enc == VEDIT_ENC_OPENH264);
    join_step(&p->steps[0], got, sizeof got);
    CHECK(!has_text(got, "-hwaccel"));
    vedit_plan_free(p);
    free(p);
}

TEST(t_ffmpeg_reason) {
    char r[400];
    vedit_ffmpeg_reason("[vost#0:0/av1_d3d12va @ 000001e754a83940] [enc:av1_d3d12va @ 000001e757201ec0] Error while "
                        "opening encoder - maybe incorrect parameters such as bit_rate, rate, width or height\n"
                        "[vf#0:0 @ 000001e79d5ae1c0] Error sending frames to consumers: Invalid argument\n"
                        "[vf#0:0 @ 000001e79d5ae1c0] Terminating thread with return code -22 (Invalid argument)\n"
                        "[out#0/null @ 000001e75717d6c0] Nothing was written into output file, because at least one "
                        "of its streams received no packets.\n", r, sizeof r);
    CHECK(!strncmp(r, "Error while opening encoder", 27));
    vedit_ffmpeg_reason("[vost#0:0 @ 00000228f5877b80] Unknown encoder 'nosuchcodec'\n[vost#0:0 @ 00000228f5877b80] "
                        "Error selecting an encoder\nError opening output file -.\nError opening output files: Encoder "
                        "not found\r\n", r, sizeof r);
    CHECK(!strcmp(r, "Unknown encoder 'nosuchcodec'"));
    vedit_ffmpeg_reason("Conversion failed!\n", r, sizeof r);   /* only a generic line: it stays */
    CHECK(!strcmp(r, "Conversion failed!"));
    vedit_ffmpeg_reason("", r, sizeof r);
    CHECK(r[0] == 0);
    vedit_ffmpeg_reason(NULL, r, sizeof r);
    CHECK(r[0] == 0);
    vedit_ffmpeg_reason("one line with no end", r, sizeof r);
    CHECK(!strcmp(r, "one line with no end"));
}

/* ---- the parts of the complete editor ------------------------------------------------------------------------------- */

TEST(t_edl_marked) {
    VeditList *l = mk_list(SRC, 0, 8, true);
    CHECK(vedit_split(l, 2000000) && vedit_split(l, 4000000) && vedit_split(l, 6000000) && l->nclips == 4);
    vedit_mark(l, -1, -1, true);
    CHECK(vedit_marked(l) == 0 && !vedit_delete_marked(l) && l->why == VEDIT_WHY_NOT_MARKED);
    vedit_mark(l, 0, 0, true);
    vedit_mark(l, 2, 2, false);
    CHECK(vedit_marked(l) == 2);
    /* 0 2 | 4 6 -> clips 0 and 2 to the end: 1 3 0 2 */
    CHECK(vedit_move_marked(l, 4) && clip_is(l, 0, 0, 2000000, 4000000) && clip_is(l, 1, 0, 6000000, 8000000) &&
          clip_is(l, 2, 0, 0, 2000000) && clip_is(l, 3, 0, 4000000, 6000000));
    CHECK(l->clips[2].marked && l->clips[3].marked && !l->clips[0].marked);
    CHECK(!vedit_move_marked(l, 4) && !vedit_move_marked(l, 2));   /* they are there */
    CHECK(vedit_undo(l) && clip_is(l, 0, 0, 0, 2000000) && clip_is(l, 1, 0, 2000000, 4000000));
    vedit_mark(l, 1, 2, true);
    CHECK(vedit_copy_marked(l) && l->nclipboard == 2 && vedit_paste(l, 0) && l->nclips == 6 && clip_is(l, 0, 0, 2000000, 4000000) &&
          clip_is(l, 1, 0, 4000000, 6000000) && vedit_marked(l) == 2);
    CHECK(vedit_cut_marked(l) && l->nclips == 4 && vedit_undo(l) && l->nclips == 6);
    vedit_mark(l, 0, 5, true);
    CHECK(vedit_delete_marked(l) && l->nclips == 0 && vedit_undo(l) && l->nclips == 6);
    vedit_list_free(l);
}

TEST(t_edl_clip_filters) {
    VeditList *l = mk_list(SRC, 0, 8, true);
    CHECK(vedit_split(l, 4000000));
    vedit_mark(l, 1, 1, true);
    VeditFilters f;
    vedit_filters_reset(&f);
    f.speed = 2;
    f.fade_in_s = 1;
    CHECK(vedit_apply_filters(l, &f, VEDIT_FX_SPEED, false) && l->clips[0].fx.speed == 1 && l->clips[1].fx.speed == 2 &&
          l->clips[1].fx.fade_in_s == 0);
    CHECK(vedit_length(l) == 6000000 && vedit_clip_len(&l->clips[1]) == 2000000);
    int c;
    int64_t src;
    CHECK(vedit_at(l, 5000000, &c, &src) && c == 1 && src == 6000000);
    /* a split at the speed: 5 s on the timeline is 6 s in the source */
    CHECK(vedit_split(l, 5000000) && clip_is(l, 1, 0, 4000000, 6000000) && clip_is(l, 2, 0, 6000000, 8000000) &&
          l->clips[2].fx.speed == 2 && vedit_length(l) == 6000000);
    /* a fade stays at the outer edges */
    vedit_mark(l, 0, 0, true);
    f.fade_in_s = 0.5; f.fade_out_s = 0.75;
    CHECK(vedit_apply_filters(l, &f, VEDIT_FX_FADE, false) && vedit_split(l, 2000000) && l->clips[0].fx.fade_in_s == 0.5 &&
          l->clips[0].fx.fade_out_s == 0 && l->clips[1].fx.fade_in_s == 0 && l->clips[1].fx.fade_out_s == 0.75);
    /* reverse: the start on the timeline is the end of the source range */
    vedit_mark(l, 0, 0, true);
    f.reverse = 1;
    CHECK(vedit_apply_filters(l, &f, VEDIT_FX_REVERSE, false) && vedit_at(l, 0, &c, &src) && c == 0 && src == 2000000);
    CHECK(vedit_split(l, 1000000) && clip_is(l, 0, 0, 1000000, 2000000) && clip_is(l, 1, 0, 0, 1000000));
    /* a crop outside the picture gets smaller */
    f.crop_w = 1000; f.crop_h = 100; f.crop_x = 50; f.crop_y = 200;
    CHECK(vedit_apply_filters(l, &f, VEDIT_FX_CROP, true) && l->clips[0].fx.crop_w == 320 && l->clips[0].fx.crop_x == 0 &&
          l->clips[0].fx.crop_y == 140);
    vedit_list_free(l);
}

TEST(t_edl_transitions) {
    VeditList *l = mk_list(SRC, 0, 8, true);
    CHECK(vedit_split(l, 4000000));
    CHECK(!vedit_set_transition(l, 0, VEDIT_TRANS_FADE, 1000000));   /* the first clip has none */
    CHECK(vedit_set_transition(l, 1, VEDIT_TRANS_FADE, 1000000));
    CHECK(vedit_length(l) == 7000000 && vedit_clip_start(l, 1) == 3000000 && vedit_trans_len(l, 1) == 1000000);
    CHECK(vedit_copy_check(l) == VEDIT_COPY_FILTERS);
    VeditMix m;
    vedit_mix_at(l, 1000000, &m);
    CHECK(m.n == 1 && m.clip[0] == 0 && m.src[0] == 1000000 && m.volume[0] == 1);
    vedit_mix_at(l, 3500000, &m);
    CHECK(m.n == 2 && m.clip[0] == 0 && m.clip[1] == 1 && m.src[0] == 3500000 && m.src[1] == 4500000);
    CHECK(fabs(m.volume[0] - 0.5) < 0.01 && fabs(m.volume[1] - 0.5) < 0.01 && fabs(m.opacity[1] - 0.5) < 0.01);
    /* half of the shorter clip at most */
    CHECK(vedit_trim_edge(l, 1, VEDIT_EDGE_END, 5000000) && vedit_trans_len(l, 1) == 500000);
    CHECK(vedit_set_transition(l, 1, VEDIT_TRANS_NONE, 0) && vedit_length(l) == 5000000);
    vedit_list_free(l);
}

static VeditAsset mk_asset(const wchar_t *path, VeditAssetKind kind) {
    VeditAsset a;
    memset(&a, 0, sizeof a);
    wcscpy(a.path, path);
    a.kind = kind;
    a.size = 1000;
    a.mtime = 5;
    a.duration_us = kind == VEDIT_ASSET_SOUND ? 3000000 : 0;
    a.width = kind == VEDIT_ASSET_PICTURE ? 100 : 0;
    a.height = kind == VEDIT_ASSET_PICTURE ? 50 : 0;
    return a;
}

static VeditOver mk_title(int64_t from, int64_t to, const char *text) {
    VeditOver o;
    memset(&o, 0, sizeof o);
    o.kind = VEDIT_OVER_TITLE;
    o.start_us = from; o.end_us = to;
    o.x = 0.5; o.y = 0.8; o.size = 0.1; o.opacity = 1; o.color = 0xFFCC00; o.fade = 1; o.box = 1;
    strcpy(o.text, text);
    return o;
}

TEST(t_edl_overs) {
    VeditList *l = mk_list(SRC, 0, 8, true);
    VeditOver t = mk_title(1000000, 3000000, "Hello");
    CHECK(vedit_add_over(l, &t) == 0 && l->novers == 1);
    CHECK(vedit_over_opacity(&t, 999999) == 0 && fabs(vedit_over_opacity(&t, 1150000) - 0.5) < 0.01 && vedit_over_opacity(&t, 2000000) == 1 &&
          vedit_over_opacity(&t, 3000000) == 0);
    VeditOver bad = t;
    bad.end_us = bad.start_us;
    CHECK(vedit_add_over(l, &bad) == -1 && l->why == VEDIT_WHY_BAD_ARG);
    bad = t;
    bad.kind = VEDIT_OVER_PICTURE;
    CHECK(vedit_add_over(l, &bad) == -1);   /* no such asset */
    VeditAsset pic = mk_asset(L"C:\\vid\\logo.png", VEDIT_ASSET_PICTURE), snd = mk_asset(L"C:\\vid\\song.mp3", VEDIT_ASSET_SOUND);
    CHECK(vedit_add_asset(l, &pic) == 0 && vedit_add_asset(l, &snd) == 1 && vedit_add_asset(l, &pic) == 0 && l->nassets == 2);
    CHECK(vedit_add_over(l, &bad) == 1);
    VeditMusic m;
    memset(&m, 0, sizeof m);
    m.on = 1; m.asset = 1; m.loop = 1; m.at_us = 1000000; m.gain_db = -6; m.fade_out_s = 2;
    CHECK(vedit_set_music(l, &m));
    double v;
    int64_t at;
    CHECK(!vedit_music_at(l, 500000, &v, &at) && vedit_music_at(l, 5000000, &v, &at) && at == 1000000 && fabs(v - 0.501) < 0.01);
    CHECK(vedit_music_at(l, 7000000, &v, &at) && fabs(v - 0.2505) < 0.01);
    CHECK(vedit_toggle_marker(l, 4000000, 1000) && vedit_toggle_marker(l, 2000000, 1000) && l->nmarkers == 2 && l->markers[0] == 2000000);
    CHECK(vedit_next_marker(l, 2000000, 1, &at) && at == 4000000 && vedit_next_marker(l, 4000000, -1, &at) && at == 2000000 &&
          !vedit_next_marker(l, 4000000, 1, &at));
    CHECK(vedit_toggle_marker(l, 4000500, 1000) && l->nmarkers == 1);
    CHECK(vedit_undo(l) && l->nmarkers == 2 && vedit_undo(l) && vedit_undo(l) && l->nmarkers == 0 && vedit_undo(l) && !l->music.on &&
          vedit_undo(l) && l->novers == 1 && vedit_undo(l) && l->novers == 0);
    vedit_list_free(l);
}

TEST(t_parse_more) {
    VeditSource s;
    const char *txt =
        "streams.stream.0.index=0\nstreams.stream.0.codec_name=\"h264\"\nstreams.stream.0.codec_type=\"video\"\n"
        "streams.stream.0.width=320\nstreams.stream.0.height=240\nstreams.stream.1.codec_type=\"subtitle\"\n"
        "streams.stream.2.codec_type=\"audio\"\n"
        "chapters.chapter.0.start_time=\"0.000000\"\nchapters.chapter.0.end_time=\"2.000000\"\nchapters.chapter.0.tags.title=\"A \\\"b\\\" c\"\n"
        "chapters.chapter.1.start_time=\"2.000000\"\nchapters.chapter.1.end_time=\"8.000000\"\n"
        "format.format_name=\"matroska,webm\"\nformat.start_time=\"0.000000\"\nformat.duration=\"8.000000\"\n";
    CHECK(vedit_parse_source(txt, &s) && s.nsubs == 1 && s.has_audio && s.nchapters == 2 && !strcmp(s.chapters[0].title, "A \"b\" c") &&
          s.chapters[1].start_us == 2000000 && s.chapters[1].end_us == 8000000 && !s.chapters[1].title[0]);
    free(s.chapters);
    VeditAsset a;
    memset(&a, 0, sizeof a);
    CHECK(vedit_parse_asset(txt, VEDIT_ASSET_SOUND, &a) && a.duration_us == 8000000);
    CHECK(vedit_parse_asset(txt, VEDIT_ASSET_PICTURE, &a) && a.width == 320 && a.height == 240);
    CHECK(!vedit_parse_asset("format.duration=\"8.0\"\n", VEDIT_ASSET_SOUND, &a));
    CHECK(vedit_parse_filters("") == 0 && vedit_parse_filters(NULL) == 0);
    unsigned no = vedit_parse_filters("Filters:\n  T.. = Timeline support\n .S. xfade             VV->V      Cross fade.\n .. acrossfade AA->A x\n"
                                      " T. deshake V->V x\n");
    CHECK(no == (VEDIT_NO_TITLE | VEDIT_NO_DUCK | VEDIT_NO_REVERSE | VEDIT_NO_GIF | VEDIT_NO_LOUD));
}

TEST(t_caps_problem) {
    VeditList *l = mk_list(SRC, 0, 8, true);
    VeditCaps caps = caps_of(true, false, false, true);
    char err[256];
    caps.no_filter = VEDIT_NO_TITLE | VEDIT_NO_TRANS | VEDIT_NO_DUCK | VEDIT_NO_STEADY | VEDIT_NO_REVERSE;
    CHECK(vedit_caps_problem(&caps, l) == NULL);
    VeditOver t = mk_title(0, 1000000, "x");
    vedit_add_over(l, &t);
    CHECK(has_text(vedit_caps_problem(&caps, l), "titles"));
    VeditPlan *p = build(l, true, VEDIT_BALANCED, 0, &caps, NULL, NULL, err, false);
    CHECK(has_text(err, "titles"));
    free(p);
    vedit_delete_over(l, 0);
    vedit_mark(l, 0, 0, true);
    VeditFilters f;
    vedit_filters_reset(&f);
    f.steady = 1;
    vedit_apply_filters(l, &f, VEDIT_FX_ALL, true);
    CHECK(has_text(vedit_caps_problem(&caps, l), "steady"));
    vedit_list_free(l);
}

/* The composed graph: a transition, a title, a picture and music. */
TEST(t_plan_composed) {
    static char g[8192];
    char err[256] = "", got[16384];
    VeditCaps caps = caps_of(true, false, false, true);
    VeditList *l = mk_list(SRC, 0, 8, true);
    CHECK(vedit_split(l, 4000000) && vedit_set_transition(l, 1, VEDIT_TRANS_BLACK, 1000000));
    VeditOver t = mk_title(1000000, 3000000, "it's 100% \\ : [x]");
    CHECK(vedit_add_over(l, &t) == 0);
    VeditAsset pic = mk_asset(L"C:\\vid\\logo.png", VEDIT_ASSET_PICTURE), snd = mk_asset(L"C:\\vid\\song.mp3", VEDIT_ASSET_SOUND);
    VeditOver o = t;
    o.kind = VEDIT_OVER_PICTURE;
    o.asset = vedit_add_asset(l, &pic);
    o.text[0] = 0;
    CHECK(vedit_add_over(l, &o) == 1);
    VeditMusic m;
    memset(&m, 0, sizeof m);
    m.on = 1; m.asset = vedit_add_asset(l, &snd); m.duck = 1; m.loop = 1;
    CHECK(vedit_set_music(l, &m));
    VeditPlan *p = build(l, true, VEDIT_BALANCED, 0, &caps, NULL, NULL, err, true);
    graph_of(p, g, sizeof g);
    CHECK(has_text(g, "trim=end_frame=105,fade=t=out:st=3.000000:d=0.500000") && has_text(g, "trim=start_frame=15,setpts=PTS-STARTPTS,fade=t=in:st=0:d=0.500000") && has_text(g, "acrossfade=ns=48000"));
    CHECK(has_text(g, "textfile=part9001.txt:expansion=none") && !has_text(g, "100%") && has_text(g, "overlay="));
    CHECK(has_text(g, "sidechaincompress") && has_text(g, "alimiter"));
    CHECK(p->length_us == 7000000 && p->nsources == 3 && p->ntexts >= 1 && !strcmp(p->texts[0].text, "it's 100% \\ : [x]"));
    VeditJournalData *d = malloc(sizeof *d);
    CHECK(vedit_journal_from_plan(p, NULL, d));   /* the names of the text files are names that the recovery removes */
    free(d);
    join_step(&p->steps[0], got, sizeof got);
    CHECK(has_text(got, "logo.png") && has_text(got, "song.mp3"));
    vedit_plan_free(p);
    free(p);
    vedit_list_free(l);
}

TEST(t_plan_outputs) {
    char err[256] = "", got[16384];
    VeditCaps caps = caps_of(true, false, false, true);
    VeditList *l = mk_list(SRC, 0, 8, true);
    static const struct { VeditOut what; VeditSound sound; const wchar_t *ext; const char *text; int steps; } want[] = {
        { VEDIT_OUT_SOUND, VEDIT_MP3, L".mp3", "-c:a libmp3lame -b:a 192k", 1 }, { VEDIT_OUT_SOUND, VEDIT_M4A, L".m4a", "-c:a aac", 1 },
        { VEDIT_OUT_SOUND, VEDIT_WAV, L".wav", "-c:a pcm_s16le", 1 }, { VEDIT_OUT_GIF, 0, L".gif", "paletteuse", 2 },
        { VEDIT_OUT_FRAME, 0, L".png", "-frames:v 1", 1 } };
    for (int i = 0; i < 5; i++) {
        VeditOptions o = { .what = want[i].what, .sound = want[i].sound, .at_us = 5000000 };
        VeditPlan *p = vedit_plan_new();
        CHECK(vedit_plan_build(l, &o, &caps, L"C:\\t\\ffmpeg.exe", p, err, sizeof err));
        CHECK(p->nsteps == want[i].steps && !p->copy && wcsstr(p->final_path, want[i].ext) != NULL && p->what == want[i].what);
        if (p->nsteps) join_step(&p->steps[p->nsteps - 1], got, sizeof got);
        CHECK(has_text(got, want[i].text));
        if (want[i].what == VEDIT_OUT_FRAME) CHECK(has_text(got, "-i C:\\vid\\clip.mp4") && has_text(got, "-ss 3.999"));   /* it does not decode from the start */
        vedit_plan_free(p);
        free(p);
    }
    caps.no_mp3 = true;
    VeditOptions o = { .what = VEDIT_OUT_SOUND };
    VeditPlan *p = vedit_plan_new();
    CHECK(!vedit_plan_build(l, &o, &caps, L"C:\\t\\ffmpeg.exe", p, err, sizeof err) && has_text(err, "MP3"));
    vedit_list_free(l);
    /* a size and a frame rate */
    l = mk_list(SRC, 0, 8, true);
    VeditOptions e = { .encode = true, .preset = VEDIT_BALANCED, .height = 120, .fps_num = 15, .fps_den = 1 };
    CHECK(vedit_plan_build(l, &e, &caps, L"C:\\t\\ffmpeg.exe", p, err, sizeof err) && p->out_width == 160 && p->out_height == 120);
    join_step(&p->steps[0], got, sizeof got);
    CHECK(has_text(got, "scale=160:120") && has_text(got, "fps=15/1"));
    vedit_plan_free(p);
    free(p);
    vedit_list_free(l);
}

TEST(t_plan_reverse) {
    char err[256] = "", got[16384];
    VeditCaps caps = caps_of(true, false, false, true);
    VeditList *l = mk_list(SRC, 0, 25, true);
    VeditFilters f;
    vedit_filters_reset(&f);
    f.reverse = 1;
    CHECK(vedit_set_filters(l, &f));
    VeditPlan *p = build(l, true, VEDIT_BALANCED, 0, &caps, NULL, NULL, err, true);
    /* 25 s in pieces of 10 s, the sound, and the encode */
    CHECK(p->nsteps == 5 && p->ntexts == 1 && p->temp_bytes > 0 && p->length_us == 25000000);
    if (p->nsteps == 5) {
        join_step(&p->steps[0], got, sizeof got);
        CHECK(has_text(got, "-ss 9.999500 -t 15.000000") && has_text(got, "trim=start_frame=150:end_frame=450,setpts=PTS-STARTPTS,reverse") && has_text(got, "part1.mkv"));
        join_step(&p->steps[2], got, sizeof got);
        CHECK(!has_text(got, "-ss ") && has_text(got, "start_frame=0:end_frame=150,setpts=PTS-STARTPTS,reverse"));
        join_step(&p->steps[3], got, sizeof got);
        CHECK(has_text(got, "areverse") && has_text(got, "part4.wav"));
        CHECK(has_text(p->texts[0].text, "file 'part1.mkv'\nduration 10.000000\nfile 'part2.mkv'"));
    }
    vedit_plan_free(p);
    free(p);
    vedit_list_free(l);
}

TEST(t_plan_many) {   /* a command line that Windows can not run is refused in the plan, with a reason */
    wchar_t vid[MAX_PATH * 2], name[160];
    wmemset(name, L'n', 140); wcscpy(name + 140, L".mp4");
    fx_path(vid, name);
    VeditList *l = mk_list(vid, 0, 60, false);
    l->on_keys = false;
    for (int i = 1; i < 250; i++) CHECK(vedit_split(l, i * 200000ll));
    VeditOver t = mk_title(0, 1000000, "x");
    CHECK(vedit_add_over(l, &t) == 0);
    VeditOptions o = { .encode = true };
    VeditCaps c = caps_of(false, true, false, false);
    VeditPlan *p = vedit_plan_new();
    char err[300] = "";
    CHECK(!vedit_plan_build(l, &o, &c, L"C:\\ffmpeg.exe", p, err, sizeof err) && has_text(err, "too many clips"));
    printf("    %s\n", err);
    vedit_plan_free(p); free(p);
    vedit_list_free(l);
}

TEST(t_plan_keep) {   /* chapters and subtitles stay in a copy */
    char err[256] = "", got[4096];
    wchar_t folder[MAX_PATH * 2];
    VeditCaps caps = caps_of(true, false, false, true);
    fx_path(folder, L"");
    VeditList *l = mk_list(L"C:\\vid\\clip.mkv", 0, 8, true);
    l->sources[0].nsubs = 2;
    l->sources[0].chapters = calloc(2, sizeof(VeditChapter));
    l->sources[0].nchapters = 2;
    l->sources[0].chapters[0] = (VeditChapter){ 0, 3000000, "One = 1; #" };
    l->sources[0].chapters[1] = (VeditChapter){ 3000000, 8000000, "Two" };
    CHECK(vedit_trim_edge(l, 0, VEDIT_EDGE_START, 2000000));
    VeditPlan *p = build(l, false, VEDIT_BALANCED, 0, &caps, folder, NULL, err, true);
    join_step(&p->steps[0], got, sizeof got);
    CHECK(has_text(got, "-map 0:s? -map_chapters 1") && !has_text(got, " -sn") && has_text(got, "-f ffmetadata -i"));
    /* test-text: off */
    CHECK(p->ntexts == 1 && has_text(p->texts[0].text, "START=0\nEND=1000000\ntitle=One \\= 1\\; \\#\n") &&
    /* test-text: on */
          has_text(p->texts[0].text, "START=1000000\nEND=6000000\ntitle=Two\n"));
    vedit_plan_free(p);
    free(p);
    vedit_list_free(l);
}

TEST(t_project) {
    wchar_t dir[MAX_PATH * 2], path[MAX_PATH * 2], vid[MAX_PATH * 2];
    char err[300];
    fx_dir(L"proj");
    fx_dir(L"proj\\sub");
    fx_file(L"proj\\sub\\my clip.mp4", "x");
    fx_file(L"proj\\other.txt", "not a project");
    fx_path(dir, L"proj");
    fx_path(vid, L"proj\\sub\\my clip.mp4");
    fx_path(path, L"proj\\edit.cqedit");
    VeditList *l = mk_list(vid, 0, 8, true);
    CHECK(vedit_split(l, 4000000) && vedit_set_transition(l, 1, VEDIT_TRANS_FADE, 700000));
    vedit_mark(l, 1, 1, true);
    VeditFilters f;
    vedit_filters_reset(&f);
    f.speed = 1.5; f.crop_w = 100; f.crop_h = 80; f.crop_x = 3; f.crop_y = 4; f.rotate = 270; f.flip_v = 1; f.mute = 1; f.reverse = 1;
    f.steady = 1; f.brightness = -0.25; f.contrast = 1.25; f.saturation = 0.5; f.gain_db = -3.5; f.fade_in_s = 0.3; f.fade_out_s = 0.7; f.loud_db = 2.5;
    CHECK(vedit_apply_filters(l, &f, VEDIT_FX_ALL, false));
    VeditOver t = mk_title(1000000, 3000000, "it's 100% = \xC3\xA9\nsecond line");
    CHECK(vedit_add_over(l, &t) == 0);
    VeditAsset pic = mk_asset(L"C:\\vid\\logo.png", VEDIT_ASSET_PICTURE), snd = mk_asset(L"C:\\vid\\song.mp3", VEDIT_ASSET_SOUND);
    VeditOver o = t;
    o.kind = VEDIT_OVER_PICTURE; o.asset = vedit_add_asset(l, &pic); memset(o.text, 0, sizeof o.text); o.color = 0; o.box = o.fade = 0;
    CHECK(vedit_add_over(l, &o) == 1);
    VeditMusic m;
    memset(&m, 0, sizeof m);
    m.on = 1; m.asset = vedit_add_asset(l, &snd); m.duck = 1; m.at_us = 500000; m.in_us = 100; m.gain_db = -9; m.fade_out_s = 2;
    CHECK(vedit_set_music(l, &m) && vedit_toggle_marker(l, 2500000, 1));
    VeditProject x = { .playhead_us = 1234567 }, y;
    CHECK(vedit_project_save(l, &x, path, err, sizeof err) && vedit_project_save(l, &x, path, err, sizeof err));   /* new, then again */
    char *text = vedit_project_text(l, &x, path);
    CHECK(has_text(text, "rel=sub/my%20clip.mp4"));
    VeditList *r = vedit_project_parse(text, path, NULL, &y, err, sizeof err);
    CHECK(r != NULL);
    if (r) {
        CHECK(y.playhead_us == 1234567 && r->nsources == 1 && !wcscmp(r->sources[0].path, vid) && r->nclips == 2 && r->nassets == 2);
        for (int i = 0; i < 2; i++) CHECK(!memcmp(&r->clips[i].fx, &l->clips[i].fx, sizeof f) && r->clips[i].in_us == l->clips[i].in_us &&
                                          r->clips[i].out_us == l->clips[i].out_us && r->clips[i].trans == l->clips[i].trans && r->clips[i].trans_us == l->clips[i].trans_us);
        CHECK(r->novers == 2 && !memcmp(&r->overs[0], &l->overs[0], sizeof t) && !memcmp(&r->overs[1], &l->overs[1], sizeof t));
        CHECK(!memcmp(&r->music, &l->music, sizeof m) && r->nmarkers == 1 && r->markers[0] == 2500000);
        vedit_list_free(r);
    }
    /* The folder moved: the relative path finds the video. */
    wchar_t dir2[MAX_PATH * 2], path2[MAX_PATH * 2], vid2[MAX_PATH * 2];
    fx_path(dir2, L"proj2");
    fx_path(path2, L"proj2\\edit.cqedit");
    fx_path(vid2, L"proj2\\sub\\my clip.mp4");
    CHECK(MoveFileW(dir, dir2));
    r = vedit_project_parse(text, path2, NULL, &y, err, sizeof err);
    CHECK(r != NULL);
    if (r) CHECK_WSTR(r->sources[0].path, vid2);
    vedit_list_free(r);
    /* It never replaces another file, and it leaves no temporary file. */
    fx_path(path, L"proj2\\other.txt");
    CHECK(!vedit_project_save(l, &x, path, err, sizeof err) && has_text(err, "isn't a video project"));
    fx_path(path, L"proj2\\*.tmp");
    WIN32_FIND_DATAW fd;
    CHECK(FindFirstFileW(path, &fd) == INVALID_HANDLE_VALUE);
    /* Damaged text: no crash, a clear reason. Each cut of the text also has to be safe. */
    CHECK(!vedit_project_parse("hello", NULL, NULL, &y, err, sizeof err) && has_text(err, "isn't a video project"));
    CHECK(!vedit_project_parse("conqueror-video-edit 2\n", NULL, NULL, &y, err, sizeof err) && has_text(err, "newer"));
    CHECK(!vedit_project_parse("conqueror-video-edit 1\nclip video=0 in=0 out=5\n", NULL, NULL, &y, err, sizeof err) && has_text(err, "damaged"));
    CHECK(!vedit_project_parse("conqueror-video-edit 1\nvideo path=a\nlogo from=0 to=5 file=7\n", NULL, NULL, &y, err, sizeof err));
    CHECK(!vedit_project_parse("conqueror-video-edit 1\nvideo path=a\nclip video=9 in=0 out=5\n", NULL, NULL, &y, err, sizeof err));
#ifdef _WIN32   /* Linux has no paths of servers */
    /* A path of another server is not opened: only a server that the user knows, or the one of the project. */
    const char *evil = "conqueror-video-edit 1\nvideo path=\\\\evil\\s\\x.mp4\nclip video=0 in=0 out=5\n";
    r = vedit_project_parse(evil, L"C:\\p\\a.cqedit", L"|nas|", &y, err, sizeof err);
    CHECK(r && !wcscmp(r->sources[0].path, L"C:\\p\\x.mp4"));
    vedit_list_free(r);
    r = vedit_project_parse(evil, NULL, NULL, &y, err, sizeof err);
    vedit_list_free(r);
    wchar_t srv[64];
    CHECK(vedit_server_of(L"\\\\nas\\s\\x", srv, 64) && !wcscmp(srv, L"nas") && !vedit_server_of(L"\\\\?\\C:\\x", srv, 64) && !vedit_server_of(L"C:\\x", srv, 64));
#endif
    CHECK(vedit_server_known(L"|a|NAS|", L"nas") && !vedit_server_known(L"|nas2|", L"nas") && !vedit_server_known(L"|xnas|", L"nas") && !vedit_server_known(L"", L"nas") && !vedit_server_known(NULL, L"nas"));
    for (size_t n = strlen(text); n > 0; n--) {
        text[n - 1] = 0;
        vedit_list_free(vedit_project_parse(text, NULL, NULL, &y, err, sizeof err));
    }
    test_checks++;
    free(text);
    CHECK(vedit_is_project(L"C:\\a.CQEDIT") && !vedit_is_project(L"C:\\a.mp4") && !vedit_is_project(L".cqedit"));
    vedit_list_free(l);
}

/* Names at the limit of 255 characters, and the extensions that ffmpeg does not know. */
TEST(t_plan_long_name) {
    char err[256] = "", got[2048];
    VeditCaps caps = caps_of(true, false, false, true);
    wchar_t src[400] = L"C:\\vid\\";
    for (int i = 0; i < 251; i++) wcscat(src, L"n");
    wcscat(src, L".mp4");
    VeditList *l = mk_list(src, 0, 8, true);
    VeditPlan *p = build(l, false, VEDIT_BALANCED, 0, &caps, NULL, NULL, err, true);
    const wchar_t *leaf = wcsrchr(p->final_path, L'\\') + 1;
    CHECK(wcslen(leaf) == 255 && wcsstr(leaf, L"nnn (edited).mp4"));
    vedit_plan_free(p);
    free(p);
    vedit_list_free(l);

    l = mk_list(L"C:\\vid\\a.mk3d", 0, 8, true);
    p = build(l, false, VEDIT_BALANCED, 0, &caps, NULL, NULL, err, true);
    CHECK_WSTR(p->final_path, L"C:\\vid\\a (edited).mk3d");
    w2u(p->temp_files[p->ntemp - 1], got, sizeof got);
    CHECK(strstr(got, "out.mkv") != NULL);
    vedit_plan_free(p);
    free(p);
    vedit_list_free(l);

    /* The recording of a browser says 1000 frames per second: the join uses 30. */
    l = vedit_list_new();
    VeditSource a = mk_source(L"C:\\vid\\a.webm", 0, 4000000, 640, 360, true), b = mk_source(L"C:\\vid\\b.mp4", 0, 4000000, 640, 360, true);
    a.fps_num = 1000;
    CHECK(vedit_add_source(l, &a) == 0 && vedit_add_source(l, &b) == 1);
    p = build(l, true, VEDIT_BALANCED, 0, &caps, NULL, NULL, err, true);
    graph_of(p, got, sizeof got);
    CHECK(has_text(got, "fps=30/1") && !has_text(got, "fps=1000/1"));
    vedit_plan_free(p);
    free(p);
    vedit_list_free(l);
}

/* A chapter title that is too long ends with a whole character. */
TEST(t_parse_long_title) {
    static char text[2000];
    strcpy(text, FLAT_MP4);
    strcat(text, "chapters.chapter.0.start_time=\"0.000000\"\nchapters.chapter.0.end_time=\"2.000000\"\nchapters.chapter.0.tags.title=\"a");
    for (int i = 0; i < 100; i++) strcat(text, "\xD0\xB6");
    strcat(text, "\"\n");
    VeditSource s;
    CHECK(vedit_parse_source(text, &s) && s.nchapters == 1);
    if (s.nchapters == 1) {
        size_t n = strlen(s.chapters[0].title);
        CHECK(n > 100 && n % 2 == 1);   /* "a" and pairs of bytes */
    }
    free(s.chapters);
}

/* The shape of the pixels and the audio streams of a source, and what the encode does with them. */
TEST(t_square_and_tracks) {
    static char text[3000], got[4096];
    char err[256] = "", sq[64];
    static const struct { const char *sar; int w, coded; } cases[] = {
        { "64:45", 1024, 720 }, { "8:9", 640, 720 }, { "1:1", 720, 0 }, { "0:1", 720, 0 }, { "N/A", 720, 0 }, { "-4:3", 720, 0 }, { "9000:1", 720, 0 }, { "720:719", 720, 0 } };
    VeditSource s;
    for (int i = 0; i < (int)(sizeof cases / sizeof cases[0]); i++) {
        snprintf(text, sizeof text, "streams.stream.0.codec_type=\"video\"\nstreams.stream.0.width=720\nstreams.stream.0.height=576\nstreams.stream.0.sample_aspect_ratio=\"%s\"\n"
                 "format.duration=\"4\"\n", cases[i].sar);
        CHECK(vedit_parse_source(text, &s) && s.width == cases[i].w && s.coded_w == cases[i].coded && s.height == 576);
        CHECK((vedit_square_filter(&s, sq, sizeof sq) > 0) == (cases[i].coded > 0));
    }
    strcpy(text, FLAT_MP4);
    strcat(text, "streams.stream.2.codec_type=\"audio\"\nstreams.stream.2.channels=4\nstreams.stream.2.sample_rate=\"48000\"\n"   /* ffmpeg does not know the codec */
                 "streams.stream.3.codec_type=\"audio\"\nstreams.stream.3.codec_name=\"aac\"\nstreams.stream.3.channels=1\nstreams.stream.3.sample_rate=\"44100\"\n");
    CHECK(vedit_parse_source(text, &s) && s.audio_tracks == 5 && s.rotation == 270);
    s.coded_w = 240;   /* turned: the width is the height of the frame */
    CHECK(vedit_square_filter(&s, sq, sizeof sq) && !strcmp(sq, "scale=240:320,setsar=1"));

    strcat(text, "streams.stream.4.codec_type=\"audio\"\nstreams.stream.4.codec_name=\"ac4\"\nstreams.stream.4.channels=2\nstreams.stream.4.sample_rate=\"48000\"\n");
    CHECK(vedit_parse_source(text, &s) && s.audio_tracks == 5);   /* ffmpeg has no decoder for it */

    s = mk_source(SRC, 0, 8000000, 1024, 576, true);
    s.coded_w = 720;
    s.audio_tracks = 5;
    VeditList *l = vedit_list_new();
    CHECK(vedit_add_source(l, &s) == 0);
    VeditCaps caps = caps_of(true, false, false, true);
    VeditPlan *p = build(l, true, VEDIT_BALANCED, 0, &caps, NULL, NULL, err, true);
    graph_of(p, got, sizeof got);
    CHECK(!strcmp(got, "[0:v:0]scale=1024:576,setsar=1,setsar=1,format=yuv420p[v];[0:a:0]aresample=48000,aformat=channel_layouts=stereo[a];"
                       "[0:a:2]aresample=48000,aformat=channel_layouts=stereo[t1a]"));
    join_step(&p->steps[0], got, sizeof got);
    CHECK(has_text(got, "-map [a] -map [t1a]") && has_text(got, "-map_metadata:s:a:1 0:s:a:2") && p->out_width == 1024 && p->out_height == 576);
    vedit_plan_free(p);
    free(p);
    /* 1 MB for 8 seconds has room for both sounds. For 60 seconds it has not: one stays, and the file keeps its size. */
    p = build(l, true, VEDIT_SIZE, 1, &caps, NULL, NULL, err, true);
    join_step(&p->steps[0], got, sizeof got);
    CHECK(has_text(got, "-map [t1a]"));
    vedit_plan_free(p);
    free(p);
    vedit_list_free(l);
    s.duration_us = 60000000;
    l = vedit_list_new();
    CHECK(vedit_add_source(l, &s) == 0);
    p = build(l, true, VEDIT_SIZE, 1, &caps, NULL, NULL, err, true);
    join_step(&p->steps[0], got, sizeof got);
    CHECK(has_text(got, "-map [a]") && !has_text(got, "[t1a]"));
    vedit_plan_free(p);
    free(p);
    vedit_list_free(l);
}

#ifdef _WIN32
/* The export was on a drive that is away now: its journal stays for the next start. */
TEST(t_recover_no_drive) {
    wchar_t dir[] = L"?:\\v", jdir[MAX_PATH * 2], jpath[MAX_PATH * 2];
    DWORD have = GetLogicalDrives();
    for (int i = 25; i > 2 && dir[0] == L'?'; i--) if (!(have >> i & 1)) dir[0] = (wchar_t)(L'A' + i);
    if (dir[0] == L'?') return;
    fx_dir(L"nd");
    fx_path(jdir, L"nd");
    VeditList *l;
    VeditPlan *p = jr_plan(&l, dir);
    VeditJournal *j = vedit_journal_create(jdir, p, NULL);
    CHECK(j != NULL && vedit_journal_set_state(j, VEDIT_JOURNAL_PUBLISHING));
    journal_file(p, jdir, jpath);
    vedit_journal_close(j, false);
    Reports rp;
    memset(&rp, 0, sizeof rp);
    CHECK(vedit_recover(jdir, on_report, &rp) == 0 && rp.n[VEDIT_RECOVER_KEPT] == 1 && exists_w(jpath));
    vedit_plan_free(p);
    free(p);
    vedit_list_free(l);
}
#endif

/* A project with the longest name, loud music and a file with two dots in a folder. */
TEST(t_project_edges) {
    char err[300];
    wchar_t path[MAX_PATH * 3], clip[MAX_PATH * 2], leaf[260] = L"";
    fx_dir(L"pe");
    fx_dir(L"pe\\sub");
    fx_file(L"pe\\sub\\my..clip.mp4", "x");
    fx_path(clip, L"pe\\sub\\my..clip.mp4");
    for (int i = 0; i < 248; i++) wcscat(leaf, L"p");
    wcscat(leaf, L".cqedit");
    wchar_t dir[MAX_PATH * 2];
    fx_path(dir, L"pe");
    _snwprintf(path, MAX_PATH * 3, L"%ls\\%ls", dir, leaf);
    VeditList *l = mk_list(clip, 0, 8, true);
    VeditAsset a = { 0 };
    a.kind = VEDIT_ASSET_SOUND;
    a.duration_us = 9000000;
    wcscpy(a.path, L"C:\\vid\\song.mp3");
    VeditMusic m;
    memset(&m, 0, sizeof m);
    m.on = 1;
    m.asset = vedit_add_asset(l, &a);
    m.gain_db = 30;
    CHECK(vedit_set_music(l, &m));
    VeditProject x = { 0 }, y;
    CHECK(vedit_project_save(l, &x, path, err, sizeof err));
    VeditList *r = vedit_project_parse("conqueror-video-edit 1\nvideo path=C:\\gone\\my..clip.mp4 rel=sub/my..clip.mp4\n", path, NULL, &y, err, sizeof err);
    CHECK(r != NULL);
    if (r) CHECK_WSTR(r->sources[0].path, clip);
    vedit_list_free(r);
    char *text = vedit_project_text(l, &x, path);
    r = vedit_project_parse(text, path, NULL, &y, err, sizeof err);
    CHECK(r && r->music.gain_db == 30);
    vedit_list_free(r);
    free(text);
    vedit_list_free(l);
}

int main(void) {
    fx_begin(L"vedit");
    RUN(t_plan_long_name);
    RUN(t_parse_long_title);
    RUN(t_square_and_tracks);
#ifdef _WIN32
    RUN(t_recover_no_drive);
#endif
    RUN(t_project_edges);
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
    RUN(t_edl_marked);
    RUN(t_edl_clip_filters);
    RUN(t_edl_transitions);
    RUN(t_edl_overs);
    RUN(t_parse_more);
    RUN(t_caps_problem);
    RUN(t_plan_composed);
    RUN(t_plan_outputs);
    RUN(t_plan_reverse);
    RUN(t_plan_many);
    RUN(t_plan_keep);
    RUN(t_project);
    RUN(t_edl_keys);
    RUN(t_copy_check);
    RUN(t_plan_copy_one);
    RUN(t_plan_copy_many);
    RUN(t_plan_names);
    RUN(t_plan_encode_graph);
    RUN(t_plan_encode_inputs);
    RUN(t_plan_encode_presets);
    RUN(t_progress_parse);
    RUN(t_edl_open_undo);
    RUN(t_plan_ext_rule);
    RUN(t_replace_check);
    RUN(t_journal_valid);
    RUN(t_journal_round_trip);
    RUN(t_recover);
    RUN(t_enc_table);
    RUN(t_plan_vaapi);
    RUN(t_pick_encoders);
    RUN(t_plan_hardware);
    RUN(t_ffmpeg_reason);
    fx_end();
    return TEST_EXIT();
}
