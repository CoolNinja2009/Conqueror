/* vedit.h: the core of the video editor (docs/plans/m13-video-edit.md, sections 2.2 to 2.7).
 *
 * This is the headless part: the edit list, the keyframe index, the parsers for ffprobe and ffmpeg text, and the
 * plan builder. It has no Bare code and no Windows code. These parts start no program and write no file.
 *
 * The processes part (section 2.6: run.c, probe.c, export.c) starts ffmpeg and ffprobe through the plat_ layer and
 * runs the minimal export.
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
    VEDIT_WHY_NOTHING,        /* nothing to undo or redo */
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

typedef struct VeditSource {
    wchar_t  path[VEDIT_PATH];
    uint64_t size, mtime;           /* at open; the export refuses a source that changed */
    int64_t  start_us, duration_us; /* format start_time and duration */
    int      width, height, rotation; /* rotation: the display rotation of ffprobe, 0 to 359 */
    int      fps_num, fps_den;      /* r_frame_rate */
    bool     has_audio;
    char     container[32], vcodec[32], acodec[32], pix_fmt[32];
    int      sample_rate, channels;
    char     v_time_base[24];
    VeditKeys *keys;                /* NULL when the source is added: the list makes one */
} VeditSource;

typedef struct VeditClip { int source; int64_t in_us, out_us; } VeditClip;   /* [in, out), source timestamps */

typedef struct VeditFilters {
    int    crop_w, crop_h, crop_x, crop_y;      /* 0 0 0 0: no crop */
    int    rotate;                              /* 0, 90, 180, 270 (clockwise) */
    double speed;                               /* 0.25 to 4; 1: no change */
    double brightness, contrast, saturation;    /* -1..1 (0), 0.5..2 (1), 0..3 (1) */
    double gain_db;                             /* -30..30; 0: no change */
    double fade_in_s, fade_out_s;               /* 0..10 */
} VeditFilters;

void vedit_filters_reset(VeditFilters *f);
bool vedit_filters_active(const VeditFilters *f);   /* true when any filter is not at its default */

typedef struct VeditUndo VeditUndo;

typedef struct VeditList {
    VeditSource sources[VEDIT_MAX_SOURCES];
    int         nsources;
    VeditClip  *clips;
    int         nclips, cap;
    VeditFilters filters;
    bool        on_keys;            /* default true: each cut moves to a keyframe */
    VeditClip   clipboard;          /* the clipboard of the editor (it is not the Windows clipboard) */
    bool        has_clipboard;
    VeditWhy    why;                /* the reason that the last operation changed nothing */
    uint32_t    changes;            /* grows with each change, undo and redo included */
    int         group, group_pushed;
    VeditUndo  *undo;
} VeditList;

VeditList *vedit_list_new(void);
void       vedit_list_free(VeditList *l);
/* Adds a source and one clip for all of it, at the end. The list owns s->keys after success. Returns the source
 * number, or -1 (the keys are not freed then). */
int        vedit_add_source(VeditList *l, const VeditSource *s);

/* Each operation returns false and sets l->why when it changes nothing. Times on the timeline are in
 * microseconds. When l->on_keys is true, a cut time first moves to a keyframe (nearest) or to the start or the
 * end of the source; when the index does not cover the time, the operation fails with VEDIT_WAIT_KEYS. */
bool vedit_split(VeditList *l, int64_t timeline_us);
bool vedit_set_start(VeditList *l, int clip, int64_t timeline_us);
bool vedit_set_end(VeditList *l, int clip, int64_t timeline_us);
typedef enum VeditEdge { VEDIT_EDGE_START, VEDIT_EDGE_END } VeditEdge;
/* Moves one edge to a source time (it can make the clip longer, up to the source). */
bool vedit_trim_edge(VeditList *l, int clip, VeditEdge which, int64_t source_us);
bool vedit_delete(VeditList *l, int clip);
bool vedit_cut(VeditList *l, int clip);
bool vedit_copy(VeditList *l, int clip);
bool vedit_paste(VeditList *l, int64_t timeline_us);
bool vedit_set_filters(VeditList *l, const VeditFilters *f);
bool vedit_undo(VeditList *l);
bool vedit_redo(VeditList *l);
/* A group makes the changes between begin and end one undo step (a drag of a clip edge). */
void vedit_group_begin(VeditList *l);
void vedit_group_end(VeditList *l);

int64_t vedit_length(const VeditList *l);
int64_t vedit_clip_start(const VeditList *l, int clip);
int64_t vedit_min_clip_us(const VeditSource *s);   /* one frame */
/* The clip under a timeline time and the source time in it. A joint belongs to the clip after it. The end of
 * the timeline gives the last clip and its out time. False before 0, after the end, and for an empty list. */
bool    vedit_at(const VeditList *l, int64_t timeline_us, int *clip, int64_t *source_us);

/* ---- parsers (pure) -------------------------------------------------------------------------------------------- */

typedef struct VeditCaps { bool libx264, libopenh264, h264_mf, mpeg4, aac; } VeditCaps;

/* "8.000000", "-0.033333", "2" to microseconds, exact (no double). False for "N/A" and for bad text. */
bool vedit_parse_time_us(const char *text, int64_t *us);
/* The output of ffprobe -of flat. False when there is no video stream. */
bool vedit_parse_source(const char *text, VeditSource *out);
/* The output of ffmpeg -hide_banner -encoders. */
void vedit_parse_encoders(const char *text, VeditCaps *out);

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

typedef struct VeditStep { wchar_t **argv; int argc; int64_t length_us; } VeditStep;   /* one ffmpeg run */

typedef struct VeditPlan {
    wchar_t   ffmpeg[VEDIT_PATH];     /* the program to run (argv[0] is not the program) */
    VeditStep *steps;  int nsteps;
    bool      copy;                   /* stream copy: no quality loss */
    wchar_t   temp_dir[VEDIT_PATH];   /* <destination folder>\.conqueror-edit-<guid> */
    wchar_t **temp_files; int ntemp;  /* each file that the steps make, the temporary output last */
    int       list_index;             /* the index in temp_files of the list file, or -1 */
    char     *list_text;              /* the ffconcat text, or NULL; the export writes it to temp_files[list_index] */
    wchar_t   final_path[VEDIT_PATH]; /* a name that was free when the plan was made */
    int64_t   length_us;              /* the length of the output */
    uint64_t  estimated_bytes;
    int       out_width, out_height;  /* an encode: the size of the picture */
    struct { wchar_t path[VEDIT_PATH]; uint64_t size, mtime; } sources[VEDIT_MAX_SOURCES];
    int       nsources;
} VeditPlan;

typedef struct VeditOptions {
    bool encode; VeditPreset preset; int size_mb;
    const wchar_t *folder, *name;     /* NULL: the folder of the first source, and a name that is free */
} VeditOptions;

VeditPlan     *vedit_plan_new(void);   /* a zeroed plan on the heap (it is large) */
VeditCopyCheck vedit_copy_check(const VeditList *l);
const char    *vedit_copy_check_text(VeditCopyCheck c);   /* the English reason, or "" */
/* Builds the plan. It writes no file; it reads the folder only to find a free name. False with a text in err.
 * caps can be NULL when the encoders are not known: then an encode plan is false. */
bool vedit_plan_build(const VeditList *l, const VeditOptions *o, const VeditCaps *caps, const wchar_t *ffmpeg,
                      VeditPlan *plan, char *err, int cap);
void vedit_plan_free(VeditPlan *plan);     /* frees what the plan owns and zeroes it; it does not free the plan */
/* The text of the crop, rotate and color filters only (the preview and the export both use it). Returns the
 * length; 0 when no such filter is set. */
int  vedit_video_filters(const VeditFilters *f, char *out, int cap);
/* The first name "<stem> (edited)<ext>", "<stem> (edited 2)<ext>", ... that is free in folder. */
bool vedit_free_name(const wchar_t *folder, const wchar_t *stem, const wchar_t *ext, wchar_t *out, int cap);

/* ---- processes (run.c) ----------------------------------------------------------------------------------------- */

/* Gets the stdout bytes of the program, on the thread that called vedit_run. */
typedef void (*VeditOutFn)(void *user, const char *bytes, int n);
enum { VEDIT_RUN_LOW_PRIORITY = 1 };   /* vedit_run_ex flags: the program runs below normal priority */
/* Runs exe with argv (argv[0] is not the program: vedit_run puts exe first). The program gets NUL as stdin and no
 * window. Blocks until the program ends or *stop becomes non-zero (stop can be NULL). On stop it kills the
 * program and waits 2 seconds at most. Returns the exit code, or -1 when the program did not start or was
 * stopped. err_tail (can be NULL) gets the last err_cap - 1 bytes of stderr. out can be NULL. */
int vedit_run(const wchar_t *exe, const wchar_t *const *argv, int argc, const wchar_t *cwd,
              VeditOutFn out, void *user, volatile long *stop, char *err_tail, int err_cap);
int vedit_run_ex(const wchar_t *exe, const wchar_t *const *argv, int argc, const wchar_t *cwd, unsigned flags,
                 VeditOutFn out, void *user, volatile long *stop, char *err_tail, int err_cap);

/* ---- tools and probes (probe.c) -------------------------------------------------------------------------------- */

/* Finds ffmpeg.exe and ffprobe.exe with fs_find_tool (CONQUEROR_FFMPEG and CONQUEROR_FFPROBE, the folder of the
 * program, an absolute folder on PATH). When ffprobe is not found, it looks in the folder of the found ffmpeg. A
 * tool that is not found gives "". True when both are found. It never downloads a program. */
bool vedit_tools(wchar_t *ffmpeg, wchar_t *ffprobe, int cap);
/* Reads the source data with ffprobe and records the size and the write time of the file. out->keys is NULL after
 * success. False with an English text in err. stop can be NULL. */
bool vedit_probe_source(const wchar_t *ffprobe, const wchar_t *path, VeditSource *out, volatile long *stop,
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
/* Runs ffmpeg -hide_banner -encoders one time for each ffmpeg path and keeps the result. */
bool vedit_caps(const wchar_t *ffmpeg, VeditCaps *out);

/* ---- the minimal export (export.c) ----------------------------------------------------------------------------- */

typedef enum VeditExportState {
    VEDIT_EXPORT_RUNNING, VEDIT_EXPORT_DONE, VEDIT_EXPORT_FAILED, VEDIT_EXPORT_STOPPED
} VeditExportState;

/* Runs the plan on the calling thread: it checks the sources, makes temp_dir, writes the list file, runs each
 * step, moves the output to a free name (done_path gets it) and removes its temporary files and folder. On
 * failure or stop, no output and no temporary folder stay. err gets an English text. Returns DONE, FAILED or
 * STOPPED. */
VeditExportState vedit_export_run(const VeditPlan *plan, volatile long *stop, wchar_t *done_path, int done_cap,
                                  char *err, int cap);

typedef struct VeditExport VeditExport;
/* Starts vedit_export_run on a thread. After success the export owns the plan (from vedit_plan_new): it frees it
 * in vedit_export_free. */
VeditExport     *vedit_export_start(VeditPlan *plan);
/* RUNNING while it runs. After the end, done_path and err get the result (each can be NULL). */
VeditExportState vedit_export_state(VeditExport *x, wchar_t *done_path, int done_cap, char *err, int cap);
void             vedit_export_stop(VeditExport *x);   /* returns at once; the state changes later */
/* Stops the export if it runs, joins the thread and frees the export and the plan. */
void             vedit_export_free(VeditExport *x);

#endif
