/* vedit.h: the core of the video editor (docs/plans/m13-video-edit.md, sections 2.2 to 2.7).
 *
 * This is the headless part: the edit list, the keyframe index, the parsers for ffprobe and ffmpeg text, and the
 * plan builder. It has no Bare code and no Windows code. These parts start no program and write no file.
 *
 * The processes part (section 2.6: run.c, probe.c, export.c, journal.c) starts ffmpeg and ffprobe through the plat_
 * layer and runs the export (docs/plans/m13-export.md, sections 2.3 to 2.6).
 *
 * All times are int64_t microseconds. A clip time is a source timestamp, as ffprobe prints it (pts_time). */
#ifndef CONQUEROR_VEDIT_H
#define CONQUEROR_VEDIT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <wchar.h>

#define VEDIT_MAX_SOURCES 16
#define VEDIT_MAX_CLIPS   256
#define VEDIT_UNDO_STEPS  64
#define VEDIT_PATH        2048

/* ---- reason codes ---------------------------------------------------------------------------------------------- */

/* The reason that the last operation of a list changed nothing (VeditList.why). */
typedef enum VeditWhy {
    VEDIT_WHY_NONE = 0,
    VEDIT_WAIT_KEYS,          /* the keyframe index does not cover the time yet */
    VEDIT_WHY_BAD_ARG,        /* no such clip or source, or a time outside the clip */
    VEDIT_WHY_AT_EDGE,        /* the time is at the edge of the clip: nothing to do */
    VEDIT_WHY_TOO_SHORT,      /* the result would be shorter than one frame */
    VEDIT_WHY_EMPTY_CLIPBOARD,
    VEDIT_WHY_FULL,           /* too many clips or sources */
    VEDIT_WHY_NOTHING,        /* nothing to undo or redo, or no change */
    VEDIT_WHY_NOT_MARKED,     /* no clip is selected */
    VEDIT_WHY_MEMORY
} VeditWhy;

/* ---- the keyframe index ---------------------------------------------------------------------------------------- */

typedef struct VeditKey {
    int64_t pts_us, dts_us, prev_dts_us;   /* prev_dts_us: the DTS of the packet before this one in file order */
    bool    has_dts;                       /* false when ffprobe printed N/A for one of the two DTS values */
} VeditKey;

typedef struct VeditKeys VeditKeys;        /* one lock protects it: the scan thread writes, the UI thread reads */

typedef enum VeditSnap { VEDIT_SNAP_NEAREST, VEDIT_SNAP_BEFORE, VEDIT_SNAP_AFTER } VeditSnap;

VeditKeys *vedit_keys_new(void);
void       vedit_keys_free(VeditKeys *k);
/* Gives a piece of the ffprobe output of probe.c ("pts_time,dts_time,flags" lines). A line can be cut between two
 * calls. Adds one key for each packet that has K in its flags. */
void       vedit_keys_feed(VeditKeys *k, const char *text, size_t n);
/* The scan ended: the index now covers all of the source, up to end_us. */
void       vedit_keys_done(VeditKeys *k, int64_t end_us);
int        vedit_keys_count(VeditKeys *k);
bool       vedit_keys_get(VeditKeys *k, int index, VeditKey *out);
int64_t    vedit_keys_covered(VeditKeys *k);   /* the largest PTS that the scan saw */
bool       vedit_keys_is_done(VeditKeys *k);
/* True when a snap in this direction gives the right answer for t_us (the keys that it needs are known). */
bool       vedit_keys_covers(VeditKeys *k, int64_t t_us, VeditSnap mode);
/* False when the index does not cover t_us, or when there is no key in the direction. Nearest: a tie gives the
 * earlier key. */
bool       vedit_keys_snap(VeditKeys *k, int64_t t_us, VeditSnap mode, int64_t *out_us);
/* A copy of the key whose PTS is within tolerance_us of pts_us (the nearest one). */
bool       vedit_keys_find(VeditKeys *k, int64_t pts_us, int64_t tolerance_us, VeditKey *out);

/* ---- the edit list --------------------------------------------------------------------------------------------- */

typedef struct VeditChapter { int64_t start_us, end_us; char title[160]; } VeditChapter;   /* from the start of the file */

typedef struct VeditSource {
    wchar_t  path[VEDIT_PATH];
    uint64_t size, mtime;           /* at open; the export refuses a source that changed */
    int64_t  start_us, duration_us; /* format start_time and duration */
    int      width, height, rotation; /* with square pixels: the shape on the screen. rotation: the display rotation of ffprobe, 0 to 359 */
    int      coded_w;               /* the width of the stored frames when their pixels are not square; 0: as width */
    bool     square_crop;           /* a project file: its crops count square pixels */
    int      fps_num, fps_den;      /* r_frame_rate */
    bool     has_audio;
    char     container[32], vcodec[32], acodec[32], pix_fmt[32];
    int      sample_rate, channels;
    uint32_t audio_tracks;          /* bit i: the audio stream 0:a:i can be decoded */
    char     v_time_base[24];
    int      nsubs;                 /* the number of subtitle streams */
    struct VeditChapter *chapters;  /* NULL: none; the list owns them */
    int      nchapters;
    VeditKeys *keys;                /* NULL when the source is added: the list makes one */
} VeditSource;

/* The filters of one clip. Use vedit_filters_reset first: 0 is not the default of each field. */
typedef struct VeditFilters {
    int    crop_w, crop_h, crop_x, crop_y;      /* 0 0 0 0: no crop */
    int    rotate;                              /* 0, 90, 180, 270 (clockwise) */
    int    flip_h, flip_v;                      /* after the rotation: left and right, top and bottom */
    int    mute, reverse, steady;               /* no sound; plays from its end to its start; less camera shake */
    double speed;                               /* 0.25 to 4; 1: no change */
    double brightness, contrast, saturation;    /* -1..1 (0), 0.5..2 (1), 0..3 (1) */
    double gain_db;                             /* -30..30; 0: no change */
    double fade_in_s, fade_out_s;               /* 0..10: from and to black, and from and to silence */
    double loud_db;                             /* the gain of "Same loudness" (vedit_measure_loudness) */
} VeditFilters;

void vedit_filters_reset(VeditFilters *f);
void vedit_fit_crop(const VeditSource *s, VeditFilters *f);   /* the crop gets inside the picture of the source */
bool vedit_filters_active(const VeditFilters *f);   /* true when any filter is not at its default */

/* The change from the clip before to this clip. Both show at the same time for trans_us. */
typedef enum VeditTrans { VEDIT_TRANS_NONE = 0, VEDIT_TRANS_FADE, VEDIT_TRANS_BLACK, VEDIT_TRANS_COUNT } VeditTrans;

typedef struct VeditClip {
    int          source;
    int          marked;            /* the clip is selected (the UI); the operations with "marked" use it */
    int64_t      in_us, out_us;     /* [in, out), source timestamps, also with reverse */
    VeditFilters fx;
    int          trans, pad;        /* VeditTrans; the first clip has none */
    int64_t      trans_us;          /* as set; vedit_trans_len gives the length that is used */
} VeditClip;

/* A file that is not a video of the timeline: the music, or a picture on top. */
typedef enum VeditAssetKind { VEDIT_ASSET_SOUND, VEDIT_ASSET_PICTURE } VeditAssetKind;
typedef struct VeditAsset {
    wchar_t  path[VEDIT_PATH];
    uint64_t size, mtime;
    VeditAssetKind kind;
    int64_t  duration_us;           /* sound */
    int      width, height;         /* picture */
} VeditAsset;

/* A title or a picture on top of the video. Its times are on the timeline. The positions are parts of the picture: x, y
 * is the middle of the item (0.5, 0.5: the middle of the video). */
typedef enum VeditOverKind { VEDIT_OVER_TITLE, VEDIT_OVER_PICTURE } VeditOverKind;
typedef struct VeditOver {
    int      kind;                  /* VeditOverKind */
    int      asset;                 /* a picture: the asset */
    int64_t  start_us, end_us;
    double   x, y;
    double   size;                  /* a title: the height of the letters, a picture: the width; a part of the video (0..1) */
    double   opacity;               /* 0..1 */
    uint32_t color;                 /* a title: 0xRRGGBB */
    int      box;                   /* a title: a dark box behind the text */
    int      font;                  /* a title: VeditFont */
    int      fade;                  /* a title: a fade of 0.3 s at both ends */
    char     text[256];             /* a title: UTF-8; a new line is \n */
} VeditOver;
typedef enum VeditFont { VEDIT_FONT_SANS, VEDIT_FONT_BOLD, VEDIT_FONT_SERIF, VEDIT_FONT_MONO, VEDIT_FONTS } VeditFont;

/* The music below the video. */
typedef struct VeditMusic {
    int     on;                     /* 0: no music */
    int     asset;
    int     duck;                   /* the music gets quieter while the video has sound */
    int     loop;                   /* starts again until the end of the video */
    int64_t at_us;                  /* where it starts on the timeline */
    int64_t in_us;                  /* the part of the file that is not used at its start */
    double  gain_db, fade_in_s, fade_out_s;
} VeditMusic;

#define VEDIT_TITLE_FADE_S 0.3
#define VEDIT_MAX_ASSETS  24
#define VEDIT_MAX_OVERS   32
#define VEDIT_MAX_MARKERS 64

typedef struct VeditUndo VeditUndo;

typedef struct VeditList {
    VeditSource sources[VEDIT_MAX_SOURCES];
    int         nsources;
    VeditAsset  assets[VEDIT_MAX_ASSETS];   /* undo does not remove an asset, as it does not remove a source */
    int         nassets;
    VeditClip  *clips;
    int         nclips, cap;
    VeditOver   overs[VEDIT_MAX_OVERS];
    int         novers;
    VeditMusic  music;
    int64_t     markers[VEDIT_MAX_MARKERS];   /* on the timeline, in order */
    int         nmarkers;
    bool        on_keys;            /* default true: each cut moves to a keyframe */
    VeditClip  *clipboard;          /* the clipboard of the editor (it is not the Windows clipboard) */
    int         nclipboard;
    VeditWhy    why;                /* the reason that the last operation changed nothing */
    uint32_t    changes;            /* grows with each change, undo and redo included */
    int         group, group_pushed;
    VeditUndo  *undo;
} VeditList;

VeditList *vedit_list_new(void);
void       vedit_list_free(VeditList *l);
/* Adds a source and one clip for all of it, at the end. The list owns s->keys after success. Returns the source
 * number, or -1 (the keys are not freed then). It makes an undo step only when the list has a clip: the open of
 * the first video is not an undo step. */
int        vedit_add_source(VeditList *l, const VeditSource *s);
/* The number of the asset (the one that is there for the same path and kind), or -1 when the list is full. */
int        vedit_add_asset(VeditList *l, const VeditAsset *a);

/* Each operation returns false and sets l->why when it changes nothing. Times on the timeline are in
 * microseconds. When l->on_keys is true, a cut time first moves to a keyframe (nearest) or to the start or the
 * end of the source; when the index does not cover the time, the operation fails with VEDIT_WAIT_KEYS. */
bool vedit_split(VeditList *l, int64_t timeline_us);
bool vedit_set_start(VeditList *l, int clip, int64_t timeline_us);
bool vedit_set_end(VeditList *l, int clip, int64_t timeline_us);
typedef enum VeditEdge { VEDIT_EDGE_START, VEDIT_EDGE_END } VeditEdge;
/* Moves one edge, as the timeline shows it, to a source time (it can make the clip longer, up to the source). In a clip
 * with reverse, the start on the timeline is the end of the source range. */
bool vedit_trim_edge(VeditList *l, int clip, VeditEdge which, int64_t source_us);
bool vedit_delete(VeditList *l, int clip);
bool vedit_cut(VeditList *l, int clip);
bool vedit_copy(VeditList *l, int clip);
/* Puts the clips of the clipboard at the time. They get marked, the others not. */
bool vedit_paste(VeditList *l, int64_t timeline_us);
/* The same for the marked clips. */
int  vedit_marked(const VeditList *l);              /* the number of marked clips */
void vedit_mark(VeditList *l, int from, int to, bool only);   /* marks from..to; only: no other clip stays marked. No undo step. */
bool vedit_delete_marked(VeditList *l);
bool vedit_copy_marked(VeditList *l);
bool vedit_cut_marked(VeditList *l);
/* Moves the marked clips, in their order, to the place before clip `to` (nclips: the end), with the numbers before the
 * move. */
bool vedit_move_marked(VeditList *l, int to);

/* The groups of filters that vedit_apply_filters sets. */
enum {
    VEDIT_FX_CROP = 1, VEDIT_FX_ROTATE = 2, VEDIT_FX_FLIP = 4, VEDIT_FX_SPEED = 8, VEDIT_FX_COLOR = 16, VEDIT_FX_GAIN = 32,
    VEDIT_FX_MUTE = 64, VEDIT_FX_FADE = 128, VEDIT_FX_REVERSE = 256, VEDIT_FX_STEADY = 512, VEDIT_FX_LOUD = 1024,
    VEDIT_FX_ALL = 2047
};
/* Copies the groups in mask from f to the marked clips (all: to each clip). One undo step. */
bool vedit_apply_filters(VeditList *l, const VeditFilters *f, unsigned mask, bool all);
bool vedit_set_filters(VeditList *l, const VeditFilters *f);   /* all groups, each clip */
bool vedit_set_transition(VeditList *l, int clip, VeditTrans kind, int64_t us);   /* into this clip */
/* o->asset must be an asset of the list. Returns the number, or -1. */
int  vedit_add_over(VeditList *l, const VeditOver *o);
bool vedit_set_over(VeditList *l, int i, const VeditOver *o);
bool vedit_delete_over(VeditList *l, int i);
bool vedit_set_music(VeditList *l, const VeditMusic *m);
/* Adds a marker, or removes the one within near_us. */
bool vedit_toggle_marker(VeditList *l, int64_t timeline_us, int64_t near_us);
/* The next (dir 1) or previous (dir -1) marker. False when there is none. */
bool vedit_next_marker(const VeditList *l, int64_t timeline_us, int dir, int64_t *out_us);
bool vedit_undo(VeditList *l);
bool vedit_redo(VeditList *l);
/* A group makes the changes between begin and end one undo step (a drag of a clip edge). */
void vedit_group_begin(VeditList *l);
void vedit_group_end(VeditList *l);

/* The timeline is the output: the speed changes the length of a clip, and a transition puts the start of a clip before
 * the end of the clip before it. */
double  vedit_clip_speed(const VeditClip *c);
int64_t vedit_clip_len(const VeditClip *c);         /* on the timeline, with the speed */
int64_t vedit_trans_len(const VeditList *l, int clip);   /* 0: no transition. At most half of the shorter clip */
int64_t vedit_length(const VeditList *l);
int64_t vedit_clip_start(const VeditList *l, int clip);
int64_t vedit_clip_source_time(const VeditClip *c, int64_t offset_us);   /* the source time at an offset in the clip */
int64_t vedit_min_clip_us(const VeditSource *s);   /* one frame */
/* The clip under a timeline time and the source time in it. A joint belongs to the clip after it, and a transition too.
 * The end of the timeline gives the last clip and its last time. False before 0, after the end, and for an empty list. */
bool    vedit_at(const VeditList *l, int64_t timeline_us, int *clip, int64_t *source_us);
/* What the output shows and plays at a time: one clip, or two during a transition. For the preview. */
typedef struct VeditMix {
    int     n;                      /* 0, 1 or 2 */
    int     clip[2];                /* [0] is below, [1] is on top of it */
    int64_t src[2];
    double  opacity[2];             /* on black */
    double  volume[2];              /* a factor: the gain, the fades and mute */
} VeditMix;
void    vedit_mix_at(const VeditList *l, int64_t timeline_us, VeditMix *out);
/* The factor of the music at a time (fades and gain, no ducking), and the time in its file. False: no music there. */
bool    vedit_music_at(const VeditList *l, int64_t timeline_us, double *volume, int64_t *file_us);
double  vedit_over_opacity(const VeditOver *o, int64_t timeline_us);   /* 0 outside its time */
/* The size of the picture of a clip after its crop and rotation. */
void    vedit_clip_size(const VeditSource *s, const VeditFilters *f, int *w, int *h);
/* The size of the picture of the output, before a size of the export: the first clip after its crop and rotation, even. */
void    vedit_canvas(const VeditList *l, int *w, int *h);

/* ---- parsers (pure) -------------------------------------------------------------------------------------------- */

/* The video formats of an encode, and the encoders of the bundled ffmpeg (docs/notes/video-editor.md, section
 * "Hardware export"). The order of the encoders in each group is the order of choice. */
typedef enum VeditCodec { VEDIT_H264 = 0, VEDIT_HEVC, VEDIT_AV1, VEDIT_CODECS } VeditCodec;
typedef enum VeditEnc {
    VEDIT_ENC_NONE = 0,
    /* the graphics card */
    VEDIT_ENC_H264_NVENC, VEDIT_ENC_H264_QSV, VEDIT_ENC_H264_AMF, VEDIT_ENC_H264_D3D12, VEDIT_ENC_H264_MF_HW, VEDIT_ENC_H264_VAAPI,
    VEDIT_ENC_HEVC_NVENC, VEDIT_ENC_HEVC_QSV, VEDIT_ENC_HEVC_AMF, VEDIT_ENC_HEVC_D3D12, VEDIT_ENC_HEVC_MF_HW, VEDIT_ENC_HEVC_VAAPI,
    VEDIT_ENC_AV1_NVENC,  VEDIT_ENC_AV1_QSV,  VEDIT_ENC_AV1_AMF,  VEDIT_ENC_AV1_D3D12,  VEDIT_ENC_AV1_MF_HW, VEDIT_ENC_AV1_VAAPI,
    /* the processor */
    VEDIT_ENC_X264, VEDIT_ENC_OPENH264, VEDIT_ENC_H264_MF, VEDIT_ENC_MPEG4,
    VEDIT_ENC_X265,
    VEDIT_ENC_SVTAV1, VEDIT_ENC_AOM, VEDIT_ENC_RAV1E,
    VEDIT_ENC_COUNT
} VeditEnc;
/* The decoder of the graphics card. */
#ifdef _WIN32
#define VEDIT_HWDEC "d3d11va"
#else
#define VEDIT_HWDEC "vaapi"
#endif
typedef enum VeditFamily {
    VEDIT_FAM_NVENC, VEDIT_FAM_QSV, VEDIT_FAM_AMF, VEDIT_FAM_D3D12, VEDIT_FAM_MF_HW, VEDIT_FAM_VAAPI, VEDIT_FAM_SOFTWARE
} VeditFamily;
typedef struct VeditEncInfo {
    const char *name;       /* the ffmpeg encoder name ("h264_nvenc") */
    VeditCodec  codec;
    VeditFamily family;
    const char *label;      /* for the user: "NVIDIA NVENC", "OpenH264" */
} VeditEncInfo;
const VeditEncInfo *vedit_enc_info(VeditEnc e);   /* NULL for VEDIT_ENC_NONE and bad values */
bool vedit_enc_hardware(VeditEnc e);              /* the encoder runs on the graphics card */
const char *vedit_codec_label(VeditCodec c);      /* "H.264", "HEVC", "AV1" */

/* libx264 .. aac: the -encoders list (the first fields, for the tests). listed: the -encoders list, for each
 * encoder. works: the test encode of a hardware encoder (vedit_hw_probe): 1 it works, 0 it failed or was not tested.
 * hw_tested: the test encodes ran; before that, no hardware encoder is chosen. */
typedef struct VeditCaps {
    bool libx264, libopenh264, h264_mf, mpeg4, aac;
    bool listed[VEDIT_ENC_COUNT];
    signed char works[VEDIT_ENC_COUNT];
    bool hw_tested;
    int  d3d12_adapter;     /* the adapter of D3D12 that passed the test: -1 the default adapter */
    bool hwdec;             /* the decoder device of ffmpeg starts (-hwaccel VEDIT_HWDEC) */
    unsigned no_filter;     /* VEDIT_NO_: ffmpeg lists its filters, and this one is not in the list */
    bool no_mp3;            /* ffmpeg lists its encoders, and it has none for MP3 */
} VeditCaps;
enum {   /* the filters that an ffmpeg can lack (vedit_parse_filters) */
    VEDIT_NO_TITLE = 1, VEDIT_NO_TRANS = 2, VEDIT_NO_DUCK = 4, VEDIT_NO_STEADY = 8, VEDIT_NO_REVERSE = 16, VEDIT_NO_GIF = 32,
    VEDIT_NO_LOUD = 64
};

/* "8.000000", "-0.033333", "2" to microseconds, exact (no double). False for "N/A" and for bad text. */
bool vedit_parse_time_us(const char *text, int64_t *us);
/* The output of ffprobe -of flat. False when there is no video stream. */
bool vedit_parse_source(const char *text, VeditSource *out);
/* The same text for the music or for a picture on top. False when the file has no sound or no picture. */
bool vedit_parse_asset(const char *text, VeditAssetKind kind, VeditAsset *out);
/* The output of ffmpeg -hide_banner -encoders. */
void vedit_parse_encoders(const char *text, VeditCaps *out);
/* The output of ffmpeg -hide_banner -filters: the VEDIT_NO_ bits. An empty list gives 0. */
unsigned vedit_parse_filters(const char *text);
/* Why this edit can not be made with this ffmpeg (a filter is missing), or NULL. */
const char *vedit_caps_problem(const VeditCaps *caps, const VeditList *l);

/* The progress text of ffmpeg -progress pipe:1, as a stream: a line can be cut between two calls. It reads
 * out_time_us= (and out_time_ms=, which ffmpeg also writes in microseconds), speed=1.25x and progress=continue|end.
 * "N/A" and a negative time keep the last value. A line that is too long is ignored. Start with a zeroed struct. */
typedef struct VeditProgressParse {
    char    line[256];
    int     n;
    bool    skip;        /* the line is too long: ignore it up to the next new line */
    int64_t out_us;      /* the last output time, 0 before the first */
    double  speed;       /* the last speed, 0 when not known */
    bool    end;         /* progress=end was read */
} VeditProgressParse;
void vedit_progress_feed(VeditProgressParse *p, const char *bytes, size_t n);

/* ---- the plan -------------------------------------------------------------------------------------------------- */

typedef enum VeditPreset { VEDIT_HIGH, VEDIT_BALANCED, VEDIT_SMALL, VEDIT_SIZE } VeditPreset;

typedef enum VeditCopyCheck {
    VEDIT_COPY_OK = 0,
    VEDIT_COPY_FILTERS,       /* rule 1: a filter is set */
    VEDIT_COPY_NOT_KEY,       /* rule 2: a cut is not on a keyframe */
    VEDIT_COPY_SCAN,          /* rule 3: the keyframe index does not cover a cut yet */
    VEDIT_COPY_FORMATS,       /* rule 4: the clips have different formats */
    VEDIT_COPY_EMPTY          /* no clip */
} VeditCopyCheck;

/* One ffmpeg run. An encode step can have an alternative: the same output with the next encoder. When the step
 * fails (not on a stop, a full disk or a folder that can not be written), the export deletes the output of the
 * step and runs the alternative. */
typedef struct VeditStep {
    wchar_t **argv; int argc; int64_t length_us;
    VeditEnc enc;                     /* the video encoder of the step, VEDIT_ENC_NONE for a copy */
    struct VeditStep *alt;            /* NULL, or the step to run when this one fails; the plan owns it */
} VeditStep;

/* What an export makes. */
typedef enum VeditOut { VEDIT_OUT_VIDEO, VEDIT_OUT_SOUND, VEDIT_OUT_GIF, VEDIT_OUT_FRAME, VEDIT_OUTS } VeditOut;
typedef enum VeditSound { VEDIT_MP3, VEDIT_M4A, VEDIT_WAV, VEDIT_SOUNDS } VeditSound;

typedef struct VeditPlan {
    VeditOut  what;
    wchar_t   ffmpeg[VEDIT_PATH];     /* the program to run (argv[0] is not the program) */
    VeditStep *steps;  int nsteps;
    bool      copy;                   /* stream copy: no quality loss */
    wchar_t   temp_dir[VEDIT_PATH];   /* <destination folder>\.conqueror-edit-<guid> */
    wchar_t **temp_files; int ntemp;  /* each file that the steps make, the temporary output last */
    int       list_index;             /* the index in temp_files of the list file, or -1 */
    char     *list_text;              /* the ffconcat text, or NULL; the export writes it to temp_files[list_index] */
    struct { int temp; char *text; } *texts;   /* small files that the export writes before the steps */
    int       ntexts;
    uint64_t  temp_bytes;             /* about the size of the temporary files that the output does not need */
    wchar_t   final_path[VEDIT_PATH]; /* a name that was free when the plan was made */
    bool      ext_changed;            /* the typed name got the extension of the container (decision 10) */
    int64_t   length_us;              /* the length of the output, after the speed filter */
    uint64_t  estimated_bytes;
    int       out_width, out_height;  /* an encode: the size of the picture */
    bool      has_audio;              /* the output has an audio stream */
    int       nclips;                 /* the number of clips (the check of the length uses it) */
    struct { wchar_t path[VEDIT_PATH]; uint64_t size, mtime; } sources[VEDIT_MAX_SOURCES + VEDIT_MAX_ASSETS];
    int       nsources;               /* the videos first, then the music and the pictures */
} VeditPlan;

typedef struct VeditOptions {
    bool encode; VeditPreset preset; int size_mb;
    const wchar_t *folder, *name;     /* NULL: the folder of the first source, and a name that is free */
    VeditCodec codec;                 /* an encode: the video format (0: H.264) */
    bool no_hardware;                 /* an encode: use only the encoders of the processor */
    VeditEnc force;                   /* an encode: this encoder only, with no alternative (the tests); 0: choose */
    VeditOut what;                    /* 0: a video. The others do not need encode */
    int height;                       /* an encode and a GIF: the height of the picture; 0: as the first clip (a GIF: 480 at most) */
    int fps_num, fps_den;             /* an encode and a GIF: the frame rate; 0: as the first clip (a GIF: 15) */
    VeditSound sound;                 /* VEDIT_OUT_SOUND: the format */
    int64_t at_us;                    /* VEDIT_OUT_FRAME: the time on the timeline */
} VeditOptions;

/* The encoders for an encode, in the order of choice: the hardware encoders that passed the test (when hardware
 * is true), then the software encoders that ffmpeg lists. Writes at most cap encoders to out. Returns the count. */
int vedit_pick_encoders(const VeditCaps *caps, VeditCodec codec, bool hardware, VeditEnc *out, int cap);

VeditPlan     *vedit_plan_new(void);   /* a zeroed plan on the heap (it is large) */
VeditCopyCheck vedit_copy_check(const VeditList *l);
const char    *vedit_copy_check_text(VeditCopyCheck c);   /* the English reason, or "" */
/* Replace (docs/plans/m13-export.md, section 2.6): the output goes in place of the only source video. */
typedef enum VeditReplaceCheck {
    VEDIT_REPLACE_OK = 0,
    VEDIT_REPLACE_EMPTY,      /* no clip */
    VEDIT_REPLACE_CLIPS,      /* the clips come from more than one video */
    VEDIT_REPLACE_FORMAT      /* an encode makes MP4, and the source is not MP4 */
} VeditReplaceCheck;
/* All clips must come from one source, and an encode needs a source with the extension .mp4 (case is not
 * important). The UI also sets the folder of the source as the target folder; the export refuses a replace plan
 * with a temporary folder in another folder. */
VeditReplaceCheck vedit_replace_check(const VeditList *l, bool encode);
const char       *vedit_replace_check_text(VeditReplaceCheck c);   /* the English reason, or "" */
/* Builds the plan. It writes no file; it reads the folder only to find a free name. False with a text in err.
 * caps can be NULL when the encoders are not known: then an encode plan is false. A typed name (o->name) with a
 * known video extension that is not the extension of the container gets the extension of the container; a name
 * with another extension ("my.video") keeps it and gets the extension of the container after it. In these two
 * cases ext_changed is true. The extension of the temporary output is always the extension of the container. */
bool vedit_plan_build(const VeditList *l, const VeditOptions *o, const VeditCaps *caps, const wchar_t *ffmpeg,
                      VeditPlan *plan, char *err, int cap);
void vedit_plan_free(VeditPlan *plan);     /* frees what the plan owns and zeroes it; it does not free the plan */
/* The text of the picture filters of a clip: steady, crop, rotate, flip and color (the preview and the export both use
 * it). Returns the length; 0 when no such filter is set. */
int  vedit_video_filters(const VeditFilters *f, char *out, int cap);
/* The filter that gives the frames of a source square pixels, before all other filters; 0 when they are square. */
int  vedit_square_filter(const VeditSource *s, char *out, int cap);
/* The gain, mute and the fades of the sound of a clip of len_s seconds. */
int  vedit_sound_filters(const VeditFilters *f, double len_s, char *out, int cap);
/* The drawtext filter of a title for a picture of height h. text_file: the name of a file in the folder where ffmpeg
 * runs. timed: with its time and its fade (the export); else the title always shows (the preview). */
int  vedit_title_filter(const VeditOver *o, int h, const char *text_file, bool timed, char *out, int cap);
/* The first name "<stem> (edited)<ext>", "<stem> (edited 2)<ext>", ... that is free in folder. */
bool vedit_free_name(const wchar_t *folder, const wchar_t *stem, const wchar_t *ext, wchar_t *out, int cap);

/* ---- processes (run.c) ----------------------------------------------------------------------------------------- */

/* Gets the stdout bytes of the program, on the thread that called vedit_run. */
typedef void (*VeditOutFn)(void *user, const char *bytes, int n);
enum { VEDIT_RUN_LOW_PRIORITY = 1 };   /* vedit_run_ex flags: the program runs below normal priority */
/* Runs exe with argv (argv[0] is not the program: vedit_run puts exe first). The program gets NUL as stdin and no
 * window. Blocks until the program ends or *stop becomes non-zero (stop can be NULL). On stop it kills the
 * program and all programs that it started (plat_proc_kill_tree) and waits 2 seconds at most. Returns the exit
 * code, or -1 when the program did not start or was stopped. err_tail (can be NULL) gets the last err_cap - 1
 * bytes of stderr. out can be NULL. */
bool vedit_run_fits(const wchar_t *exe, const wchar_t *const *argv, int argc);   /* the command line is not too long for Windows */
int vedit_run(const wchar_t *exe, const wchar_t *const *argv, int argc, const wchar_t *cwd,
              VeditOutFn out, void *user, volatile long *stop, char *err_tail, int err_cap);
int vedit_run_ex(const wchar_t *exe, const wchar_t *const *argv, int argc, const wchar_t *cwd, unsigned flags,
                 VeditOutFn out, void *user, volatile long *stop, char *err_tail, int err_cap);
/* Gets the process id of the program after it started, and 0 after it ended. It runs on the thread that called
 * vedit_run_pid. */
typedef void (*VeditPidFn)(void *user, uint32_t pid);
/* As vedit_run_ex. pid (can be NULL) gets the process id of the program. out and pid get the same user. */
int vedit_run_pid(const wchar_t *exe, const wchar_t *const *argv, int argc, const wchar_t *cwd, unsigned flags,
                  VeditOutFn out, VeditPidFn pid, void *user, volatile long *stop, char *err_tail, int err_cap);
/* As vedit_run, with a time limit: after timeout_ms the program and its children are killed, and the result is -1. */
int vedit_run_timed(const wchar_t *exe, const wchar_t *const *argv, int argc, uint32_t timeout_ms,
                    volatile long *stop, char *err_tail, int err_cap);

/* ---- tools and probes (probe.c) -------------------------------------------------------------------------------- */

/* Finds ffmpeg.exe and ffprobe.exe with fs_find_tool (CONQUEROR_FFMPEG and CONQUEROR_FFPROBE, the folder of the
 * program, an absolute folder on PATH). When ffprobe is not found, it looks in the folder of the found ffmpeg. A
 * tool that is not found gives "". True when both are found. It never downloads a program. */
bool vedit_tools(wchar_t *ffmpeg, wchar_t *ffprobe, int cap);
/* Reads the source data with ffprobe and records the size and the write time of the file. out->keys is NULL after
 * success. False with an English text in err. stop can be NULL. */
bool vedit_probe_source(const wchar_t *ffprobe, const wchar_t *path, VeditSource *out, volatile long *stop,
                        char *err, int cap);

/* The same for the music or a picture on top. */
bool vedit_probe_asset(const wchar_t *ffprobe, const wchar_t *path, VeditAssetKind kind, VeditAsset *out, volatile long *stop,
                       char *err, int cap);

/* The keyframe scan of one source: a thread runs ffprobe at low priority and feeds source->keys. */
typedef struct VeditScan VeditScan;
typedef void (*VeditWakeFn)(void *user);   /* runs on the scan thread when new keys arrive and at the end */
typedef enum VeditScanState { VEDIT_SCAN_RUNNING, VEDIT_SCAN_DONE, VEDIT_SCAN_FAILED } VeditScanState;
/* source->keys must not be NULL, and it must stay until vedit_probe_keys_stop returns. wake can be NULL. When the
 * scan ends without error, it calls vedit_keys_done(keys, start + duration). */
VeditScan     *vedit_probe_keys_start(const wchar_t *ffprobe, const VeditSource *source, VeditWakeFn wake, void *user);
VeditScanState vedit_probe_keys_state(VeditScan *s);
/* Stops ffprobe, joins the thread and frees s. s can be NULL. */
void           vedit_probe_keys_stop(VeditScan *s);
/* Runs ffmpeg -hide_banner -encoders one time for each ffmpeg path and keeps the result. When the test encodes of
 * this ffmpeg are done, out also has their result (works, hw_tested, d3d12_adapter, hwdec). */
bool vedit_caps(const wchar_t *ffmpeg, VeditCaps *out);
/* The test encodes: a short encode of a test picture with each hardware encoder that the caps list, several at a
 * time, each with a time limit of 15 s. Sets works, d3d12_adapter, hwdec and hw_tested. stop can be NULL. */
void vedit_hw_probe(const wchar_t *ffmpeg, VeditCaps *caps, volatile long *stop);
/* The test encodes on a thread, one time for each ffmpeg path (the result is kept for vedit_caps). wake (can be
 * NULL) runs on that thread at the end. True when the result is there now. */
bool vedit_hw_start(const wchar_t *ffmpeg, void (*wake)(void));
/* Stops the thread of the test encodes and waits for it (at the exit of the program). */
void vedit_hw_shutdown(void);
/* The words of an ffmpeg error: the most telling line of the stderr tail (not "Conversion failed!" or a line about
 * a thread), without the "[name @ 0x...]" prefix. */
void vedit_ffmpeg_reason(const char *tail, char *out, int cap);

/* ---- pictures, waveforms and loudness (measure.c) --------------------------------------------------------------- */

/* All of these block: call them on a worker thread. stop can be NULL. */
#define VEDIT_PEAKS_PER_S 50
/* The loudest sample of each 1/50 s, 0 to 255, for a waveform. n: the size of peaks. ready (can be NULL) gets the count of
 * the values that are there, on the calling thread. False when the file has no sound. */
bool vedit_measure_peaks(const wchar_t *ffmpeg, const wchar_t *path, uint8_t *peaks, int n, volatile long *ready, void (*wake)(void),
                         volatile long *stop);
/* The loudness of a part of a file in LUFS (EBU R 128). False when it is not known. A silent part gives -70. */
bool vedit_measure_loudness(const wchar_t *ffmpeg, const VeditSource *s, int64_t in_us, int64_t out_us, double *lufs, volatile long *stop);
#define VEDIT_LOUD_TARGET (-16.0)
double vedit_loud_gain(double lufs);   /* the gain to the target, from -20 to 20 dB; 0 for silence */
/* The frame of a video at a source time, in w x h pixels (RGBA, black bars). rgba: w * h * 4 bytes. */
bool vedit_frame_pixels(const wchar_t *ffmpeg, const VeditSource *s, int64_t at_us, int w, int h, uint8_t *rgba, volatile long *stop);
/* A title in the picture of a video of w x h pixels, as the export writes it. The rest is transparent. folder: a folder for
 * a small text file, which the function removes. */
bool vedit_title_pixels(const wchar_t *ffmpeg, const VeditOver *o, const wchar_t *folder, int w, int h, uint8_t *rgba, volatile long *stop);
/* A picture in w x h pixels (RGBA). */
bool vedit_picture_pixels(const wchar_t *ffmpeg, const wchar_t *path, int w, int h, uint8_t *rgba, volatile long *stop);

/* ---- project files (project.c) ----------------------------------------------------------------------------------- */

#define VEDIT_PROJECT_EXT L".cqedit"
/* What a project keeps next to the edit list. */
typedef struct VeditProject {
    int64_t playhead_us;
    wchar_t saved_as[VEDIT_PATH];   /* a recovery file: the project file of the edit, or "" */
    int     lost;                   /* vedit_project_open: the clips that are shorter or gone, because their video is shorter now */
} VeditProject;

/* The text of a project (UTF-8, on the heap). path: the project file, for the relative paths; "" for none. */
char *vedit_project_text(const VeditList *l, const VeditProject *extra, const wchar_t *path);
/* Reads the text. The sources and assets of the list have a path only: vedit_project_open fills the rest. NULL with a text
 * in err. servers: "|name|name|", the servers that a path can name; NULL for none but the server of the project. */
VeditList *vedit_project_parse(const char *text, const wchar_t *path, const wchar_t *servers, VeditProject *extra, char *err, int cap);
/* Writes the file (a temporary file, then a replace). It refuses a file that is there and is no project. */
bool vedit_project_save(const VeditList *l, const VeditProject *extra, const wchar_t *path, char *err, int cap);
bool vedit_project_write(const char *text, const wchar_t *path, char *err, int cap);   /* the same with a text that is ready */
/* Reads the file and probes its videos, music and pictures. A video that moved is searched next to the project file. Each
 * clip then fits into its source. It blocks: call it on a worker thread. */
VeditList *vedit_project_open(const wchar_t *path, const wchar_t *ffprobe, const wchar_t *servers, VeditProject *extra, volatile long *stop, char *err, int cap);
bool vedit_server_of(const wchar_t *path, wchar_t *out, int cap);
bool vedit_server_known(const wchar_t *list, const wchar_t *server);
bool vedit_is_project(const wchar_t *path);   /* by the extension */

/* ---- the recovery journal (journal.c) -------------------------------------------------------------------------- */

/* Each export has a journal <journal folder>\vedit-<GUID>.job (the GUID of its temporary folder). It is a binary
 * file: "CONQVED1", the state (4 bytes), the number of temporary files (4 bytes), then texts (a length of 4 bytes
 * and UTF-16 units): the temporary folder, the leaf of each temporary file, the final path, the original path
 * ("" without replace) and, from state 4, the path of the original in the Recycle Bin. */
enum {
    VEDIT_JOURNAL_WRITING    = 1,   /* the steps run: the temporary files are not checked */
    VEDIT_JOURNAL_PUBLISHING = 2,   /* the output passed the check: it gets the final name */
    VEDIT_JOURNAL_REPLACING  = 3,   /* the output passed the check: it goes in place of the original */
    VEDIT_JOURNAL_REPLACED   = 4    /* the original is in the Recycle Bin */
};
#define VEDIT_JOURNAL_LEAF     64
#define VEDIT_JOURNAL_MAX_TEMP 1000

typedef struct VeditJournalData {
    int     state;
    wchar_t temp_dir[VEDIT_PATH];
    wchar_t final_path[VEDIT_PATH];
    wchar_t original[VEDIT_PATH];   /* "" without replace */
    wchar_t recycled[VEDIT_PATH];   /* "" before state 4 */
    int     nleaves;
    wchar_t leaves[VEDIT_JOURNAL_MAX_TEMP][VEDIT_JOURNAL_LEAF];
} VeditJournalData;                 /* it is large: put it on the heap */

typedef struct VeditJournal VeditJournal;
/* Makes the journal of the plan with state 1 (it fails when the file is there), writes it through to the disk and
 * keeps it open with read sharing only: this is the lock that tells vedit_recover that the export is live.
 * original: the path for replace, or NULL. NULL when the plan or the paths are not valid (vedit_journal_valid), or
 * the file can not be made. The folder must exist. */
VeditJournal  *vedit_journal_create(const wchar_t *journal_dir, const VeditPlan *plan, const wchar_t *original);
/* Writes the state at its fixed place and flushes the file. */
bool           vedit_journal_set_state(VeditJournal *j, int state);
/* Adds the path of the original in the Recycle Bin at the end, flushes, then sets state 4. */
bool           vedit_journal_set_recycled(VeditJournal *j, const wchar_t *recycled);
const wchar_t *vedit_journal_path(const VeditJournal *j);
/* Closes the journal. remove: the file is deleted (before the lock ends). j can be NULL. */
void           vedit_journal_close(VeditJournal *j, bool remove);
/* Reads a journal file (also one that is open by a live export). False when it is not a full journal. */
bool           vedit_journal_read(const wchar_t *path, VeditJournalData *out);
/* The rules of the recovery: the paths are full paths (a drive or a UNC path, no "." or ".." part); the leaf of
 * the temporary folder is ".conqueror-edit-" and a GUID (8-4-4-4-12 hexadecimal digits); each leaf is
 * "list.ffconcat", "part<N><ext>" or "out<ext>" (<ext>: a dot and 1 to 10 letters or digits), and only one is an
 * "out" leaf; the final path and the original are in the folder of the temporary folder. */
bool           vedit_journal_valid(const VeditJournalData *d);
/* The data of the journal of a plan, with state 1. False when a temporary file is not a leaf in temp_dir, the last
 * one is not the "out" leaf, or vedit_journal_valid refuses the data. original can be NULL. */
bool           vedit_journal_from_plan(const VeditPlan *plan, const wchar_t *original, VeditJournalData *out);
/* Moves the file temp to final_path with no replace. When final_path is taken, it takes the next free name
 * ("<name> (edited N)<ext>" or "<name> (N)<ext>", 20 tries). done gets the name. Returns 0 or a Win32 error
 * (ERROR_ALREADY_EXISTS when no free name was found). */
uint32_t       vedit_publish(const wchar_t *temp, const wchar_t *final_path, wchar_t *done, int cap);

typedef enum VeditRecoverWhat {
    VEDIT_RECOVER_CLEANED,    /* the temporary files were deleted; the journal is deleted */
    VEDIT_RECOVER_PUBLISHED,  /* the checked output got a name (published); the journal is deleted */
    VEDIT_RECOVER_LIVE,       /* a live export holds the journal: nothing was touched */
    VEDIT_RECOVER_REFUSED,    /* the journal is not valid: nothing was touched, the journal stays */
    VEDIT_RECOVER_KEPT        /* a file could not be moved or deleted: the journal stays for the next start */
} VeditRecoverWhat;
/* journal: the journal file. published: the path of the published output, or NULL. */
typedef void (*VeditRecoverFn)(void *user, VeditRecoverWhat what, const wchar_t *journal, const wchar_t *published);
/* Handles each "vedit-*.job" file in journal_dir (docs/plans/m13-export.md, section 2.4). It never deletes a folder
 * tree, never deletes a file that the journal does not list, and never replaces a file. report can be NULL.
 * Returns the number of journals that it handled and deleted. */
int vedit_recover(const wchar_t *journal_dir, VeditRecoverFn report, void *user);

/* ---- the export (export.c) ------------------------------------------------------------------------------------- */

typedef enum VeditExportState {
    VEDIT_EXPORT_RUNNING, VEDIT_EXPORT_READY_TO_REPLACE, VEDIT_EXPORT_DONE, VEDIT_EXPORT_FAILED, VEDIT_EXPORT_STOPPED
} VeditExportState;

enum { VEDIT_PHASE_RUN, VEDIT_PHASE_CHECK, VEDIT_PHASE_PUBLISH };

typedef struct VeditProgress {
    int64_t  done_us, total_us;   /* the sum over all steps */
    double   speed;               /* the speed= of ffmpeg for the step that runs (media seconds in one second), 0 unknown */
    int64_t  left_us;             /* the time left, -1 when it is not known yet */
    int      step, nsteps;        /* step: from 0 */
    uint32_t pid;                 /* the ffmpeg that runs, 0 between steps */
    int      phase;               /* VEDIT_PHASE_RUN, _CHECK or _PUBLISH */
    VeditEnc enc;                 /* the video encoder of the step that runs, VEDIT_ENC_NONE for a copy */
    bool     fell_back;           /* an encoder failed, and an alternative runs */
} VeditProgress;

typedef struct VeditExportOptions {
    const wchar_t *ffprobe;       /* required: the check of the output */
    const wchar_t *journal_dir;   /* required: no export without a journal; the export makes the folder */
    bool  replace;                /* put the output in place of the only source (section 2.6) */
    void *owner;                  /* the window for the question of the shell (an item too large for the Recycle Bin) */
    void (*wake)(void *user);     /* at most 4 times in a second, and at each change of state; can be NULL */
    void *wake_user;
} VeditExportOptions;

typedef struct VeditResult {
    wchar_t done_path[VEDIT_PATH];     /* the published file, "" when none */
    wchar_t original[VEDIT_PATH];      /* replace: the path of the original */
    wchar_t recycled[VEDIT_PATH];      /* replace: the original in the Recycle Bin, "" when it was not recycled */
    bool    replaced;                  /* the output is at the path of the original */
    bool    original_deleted;          /* the shell deleted the original (it was too large for the Recycle Bin) */
    bool    replace_fell_back;         /* the output got the free "(edited)" name of the plan */
    char    err[512];                  /* English (docs/notes/m13-wording.md); a note when DONE with a fallback */
    VeditEnc enc;                      /* the video encoder that made the output, VEDIT_ENC_NONE for a copy */
    VeditEnc failed_enc;               /* the first encoder that failed before an alternative ran, or NONE */
} VeditResult;

typedef struct VeditExport VeditExport;
/* Starts the export on a thread. After success the export owns the plan (from vedit_plan_new): it frees it in
 * vedit_export_free. The export copies the options. NULL when the thread does not start. */
VeditExport     *vedit_export_start(VeditPlan *plan, const VeditExportOptions *o);
/* The state now. p (can be NULL) gets the progress. r (can be NULL) gets the result after the end (DONE, FAILED or
 * STOPPED), and the original during READY_TO_REPLACE. */
VeditExportState vedit_export_poll(VeditExport *x, VeditProgress *p, VeditResult *r);
/* After READY_TO_REPLACE: the UI let go of the original, and the replace can go on. */
void             vedit_export_continue(VeditExport *x);
void             vedit_export_stop(VeditExport *x);       /* returns at once; the state changes later */
/* Stops the export if it runs, joins the thread (the clean-up runs) and frees the export and the plan. */
void             vedit_export_free(VeditExport *x);

/* The same work on the calling thread (the tests). stop can be NULL. progress (can be NULL) runs on that thread.
 * In replace mode the run goes on at once after READY_TO_REPLACE. out must not be NULL. Returns DONE, FAILED or
 * STOPPED. On FAILED and STOPPED no output and no temporary folder stay (when a temporary file can not be deleted,
 * the journal stays and the next start deletes the file). */
typedef void (*VeditProgressFn)(void *user, const VeditProgress *p);
VeditExportState vedit_export_run(const VeditPlan *plan, const VeditExportOptions *o, volatile long *stop,
                                  VeditProgressFn progress, void *user, VeditResult *out);

/* Test faults (docs/plans/m13-export.md, section 3, step 3). The fault applies to all exports of the process. */
typedef enum VeditFault {
    VEDIT_FAULT_NONE,
    VEDIT_FAULT_NO_SPACE,       /* the check of the free space sees 0 bytes */
    VEDIT_FAULT_HANG_RUN,       /* waits for ever at the first progress of the first step */
    VEDIT_FAULT_HANG_PUBLISH,   /* waits for ever after the journal got state 2 */
    VEDIT_FAULT_HANG_REPLACED   /* waits for ever after the journal got state 4 */
} VeditFault;
void vedit_export_test_fault(VeditFault f);

#endif
