/* ui_vedit.h: the private interface between the files of the video editor UI (docs/plans/m13-video-edit.md, section 2.9,
 * and docs/notes/video-editor.md, section "The window").
 *
 * ui_vedit.c           the state, the commands, the keys, the play and the frame of the workspace
 * ui_vedit_timeline.c  the timeline: the ruler, titles, clips and music, with their drags
 * ui_vedit_panel.c     the panel with the values of what is selected
 * ui_vedit_sheets.c    the sheets: Export, Close, Stop
 * ui_vedit_project.c   project files, the automatic copy and its recovery
 * ui_vedit_media.c     threads that read frames, waveforms, titles, pictures and the loudness with ffmpeg
 * ui_vedit_preview.c   the preview: three hidden mpv (two for videos, one for music)
 * ui_vedit_export.c    the export queue, its panel and its strip (docs/plans/m13-export.md, section 2.7)
 *
 * All times are microseconds. All functions run on the UI thread. */
#ifndef CONQUEROR_UI_VEDIT_H
#define CONQUEROR_UI_VEDIT_H

#include "app.h"
#include "vedit.h"
#include "plat/plat_sync.h"

/* ---- the preview (ui_vedit_preview.c) ---------------------------------------------------------------------------- */

/* The decks. During a transition two videos play at the same time; at a joint the next clip waits on the other deck. */
enum { VPREV_A, VPREV_B, VPREV_MUSIC, VPREV_DECKS };

/* The preview mpv runs with rebase-start-time=no and demuxer=lavf, so its time-pos is the source timestamp that ffprobe
 * prints. True when libmpv-2.dll is there (mpvlib_load, tried one time) and the preview mpv works. */
bool      vprev_ready(void);
/* Opens a file (NULL: lets go of the file) and shows the frame at us (an exact seek). The thread starts at the first call. */
void      vprev_open(int deck, const wchar_t *path, int64_t us);
/* Shows the frame at us of the open file. exact false: the nearest keyframe (fast, while the mouse scrubs). */
void      vprev_seek(int deck, int64_t us, bool exact);
void      vprev_play(int deck, bool on);
void      vprev_speed(int deck, double speed);        /* 0.25 to 4 */
void      vprev_volume(int deck, double factor);      /* 1: as the file */
/* The filter text of vedit_video_filters. width: the width of the frames (960 or 640). */
void      vprev_filters(int deck, const char *filters, int width);
/* The position of the open file after the last vprev_open or vprev_seek, also between two frames. False while that seek or load
 * runs, or when there is no file. eof: the file is at its end. */
bool      vprev_position(int deck, int64_t *us, bool *eof);
/* The last frame (made on the UI thread), or 0. */
BareImage vprev_frame(int deck, int *w, int *h);
/* True when the last vprev_open could not open the file. */
bool      vprev_failed(int deck);
/* Stops the threads and frees the mpv handles (at quit). */
void      vprev_quit(void);

/* ---- frames, waveforms, titles, loudness (ui_vedit_media.c) ------------------------------------------------------ */

/* A small frame of a source at a time (0: not there yet, it is asked for). Ask each frame for what shows. */
BareImage vm_frame(const VeditSource *s, int64_t at_us);
/* A title in a picture of w x h pixels, with the middle of its text in the middle. */
BareImage vm_title(int slot, const VeditOver *o, int w, int h);   /* slot: its number: the last picture stays until the new one is there */
BareImage vm_picture(const wchar_t *path, int w, int h);
/* The waveform of a file: VEDIT_PEAKS_PER_S values for each second, from its start. n: how many are there now. NULL: no sound
 * or not started. */
const uint8_t *vm_peaks(const wchar_t *path, int64_t duration_us, int *n);
/* Starts the measurement of a part of a source. The number of the job, or -1. */
int       vm_loudness_start(const VeditSource *s, int64_t in_us, int64_t out_us);
enum { VM_RUNS, VM_DONE, VM_FAILED };
int       vm_loudness_state(int job, double *lufs);
void      vm_loudness_clear(void);
void      vm_release(const wchar_t *path);  /* lets go of a file and forgets its pictures */
void      vm_frame_end(void);               /* once a frame: the pictures that arrived, and what nobody asks for now */
void      vm_quit(void);

/* ---- the state (ui_vedit.c) -------------------------------------------------------------------------------------- */

enum { SHEET_NONE, SHEET_EXPORT, SHEET_CLOSE, SHEET_STOP };
enum { HOLD_NONE, HOLD_REPLACE, HOLD_GONE };   /* a source that Replace holds, or that Replace removed */
enum { THEN_NONE, THEN_CLOSE, THEN_OPEN, THEN_WINDOW, THEN_RESTORE };
enum { PICK_CLIP, PICK_OVER, PICK_MUSIC };     /* what is selected: clips (their marks), a title or picture, or the music */
enum { GET_VIDEO, GET_PROJECT, GET_SOUND, GET_PICTURE };   /* what a probe reads */

/* One ffprobe run (or the read of a project), on a thread. */
typedef struct VeProbe {
    int kind;                       /* GET_ */
    wchar_t ffprobe[VEDIT_PATH], ffmpeg[VEDIT_PATH], path[VEDIT_PATH];
    wchar_t servers[1500];          /* vp_servers, for a project */
    VeditSource src;
    VeditAsset asset;
    VeditList *list;                /* a project */
    VeditProject extra;
    bool recovered;                 /* the project is an automatic copy */
    VeditCaps caps;
    bool ok, caps_ok;
    char err[256];
    PlatAtomic stop, done;
    PlatThread *thread;
} VeProbe;

typedef struct VeState {
    bool open;                      /* an edit is open (the first probe can still run) */
    bool shown;                     /* the workspace shows (when the Editor tab does not) */
    VeditList *list;
    wchar_t ffmpeg[VEDIT_PATH], ffprobe[VEDIT_PATH];
    VeditCaps caps;
    bool caps_ok;
    VeditScan *scans[VEDIT_MAX_SOURCES];
    char names[VEDIT_MAX_SOURCES][256];   /* the file name of each source, UTF-8 */
    VeProbe *probe;
    struct { wchar_t *path; int kind; } queue[VEDIT_MAX_SOURCES + 8];   /* files that wait for the probe */
    int nqueue;
    uint32_t clean;                 /* list->changes when the edit had no change to save */
    int64_t playhead;               /* on the timeline */
    int pick, sel, over;            /* PICK_, the last clip that was clicked (or -1), the title or picture (or -1) */
    bool reveal;                    /* scroll the timeline to the playhead */
    /* play */
    bool playing;
    int play_clip;
    uint32_t play_changes;
    double play_clock;              /* the time of the last frame, for a clip that no deck plays */
    /* what each deck shows */
    struct { int source; int clip; int64_t us; bool exact; bool play; int asset; } deck[VPREV_DECKS];   /* source, asset -1: no file */
    int pv_width;
    BareRect pv_rect;               /* the picture of the output in the window */
    int over_drag;                  /* the title or picture that the mouse moves in the preview, or -1 */
    double over_dx, over_dy;
    /* the timeline */
    double pps;                     /* pixels for one second */
    double scroll;                  /* pixels */
    bool fit;                       /* the zoom follows the width */
    BareRect track;                 /* last frame */
    bool scrubbing;
    /* the panel, the sheets, the keys */
    bool filters;
    int sheet, then;
    wchar_t then_path[VEDIT_PATH];
    bool esc_now, esc_prev;
    int focus_next;                 /* frames that give the focus to the timeline (other code can take it first) */
    /* Replace (ui_vedit_export.c): the editor lets go of a source while the export replaces it */
    int hold[VEDIT_MAX_SOURCES];    /* HOLD_ */
    bool rescan[VEDIT_MAX_SOURCES]; /* the keyframe scan stopped before its end: it starts again after the hold */
    /* the result of the last export */
    bool saved;                     /* the notice "Saved {name}." shows */
    char saved_name[256];
    wchar_t saved_path[VEDIT_PATH];
    /* the project file (ui_vedit_project.c) */
    wchar_t project[VEDIT_PATH];    /* "" when the edit has no file */
    /* Same loudness: the jobs that run, one for each clip */
    int nloud;
    struct { int clip, job; } loud[VEDIT_MAX_CLIPS];
    uint32_t loud_changes;
} VeState;
extern VeState ve_state;
#define V ve_state

BareId  ve_timeline_id(void);
void    ve_fmt_num(char *out, int cap, double v);
bool    ve_have_edit(void);
VeditClip *ve_clip(int i);                 /* NULL when there is none */
VeditOver *ve_over(void);                  /* the selected title or picture, or NULL */
bool    ve_src_off(int source);            /* the editor must not open the source now (Replace holds it) */
bool    ve_at_playhead(int *clip, int64_t *src);
void    ve_after_change(void);             /* after each change: the selection and the playhead stay inside the timeline */
bool    ve_op_done(bool ok);               /* the same, with a message when an operation changed nothing */
void    ve_stop_playing(void);
void    ve_move_playhead(int64_t t);
void    ve_pick_clip(int i);               /* selects one clip */
void    ve_zoom(double factor, double at_px);
void    ve_edit_free(void);
bool    ve_edit_start(const wchar_t *path);
bool    ve_get(int kind, const wchar_t *path);   /* starts a probe, or puts the file in the queue */
void    ve_adopt(VeProbe *p);              /* a project that was read becomes the edit */
bool    ve_video_ok(const wchar_t *path);
bool    ve_can(unsigned no);               /* this ffmpeg has the filter (VEDIT_NO_) */
VeditFilters ve_shown_filters(void);       /* of the selected clip, or of the clip at the playhead */
int     ve_scan_percent(void);
void    ve_window_close_edit(void);
BareBox ve_field_box(void);
BareTextStyle ve_field_text(void);
void    ve_small_text(const char *text, BareColor color);
/* A choice chip; true when it was chosen. count 0: a switch of its own, not one of a group. */
bool    ve_chip(BareId id, const char *label, bool on, bool enabled, int index, int count, const char *help);

void    ve_timeline(void);                 /* ui_vedit_timeline.c */
void    ve_drag_cancel(void);
bool    ve_dragging(void);                 /* the mouse trims or moves something */
bool    ve_set_filters(const VeditFilters *f, unsigned mask);   /* to the selected clips; without a selection, to all clips */
void    ve_picture_size(int *w, int *h);   /* the picture of the shown clip before its filters */
void    ve_over_size(const VeditOver *o, double aspect, double *w, double *h);   /* about, in parts of the picture */
void    ve_panel(void);                    /* ui_vedit_panel.c */
void    ve_panel_done(void);               /* the value that the user types is complete: the next change is a new undo step */
bool    ve_panel_typing(void);             /* a field of the panel has the focus */
void    ve_export_open(void);              /* ui_vedit_sheets.c */
void    ve_do_then(void);                  /* what waited for the answer of the Close sheet */

/* ---- the project file (ui_vedit_project.c) ----------------------------------------------------------------------- */

bool vp_save(void);                        /* to its file; without one, it asks for a name */
bool vp_save_as(const wchar_t *path);      /* NULL: asks for a name */
void vp_save_then(void);                    /* Save of the Close sheet: V.then runs after it */
void vp_dialogs(void);                     /* each frame of the workspace: the answers of the file dialogs */
void vp_frame(void);                       /* each frame: the automatic copy */
void vp_init(void);                        /* at start: looks for copies that a crash left */
void vp_forget(void);                      /* the edit closes: its automatic copy goes */
void vp_quit(void);                        /* an edit with changes keeps its copy */
int  vp_recoverable(void);                 /* the number of copies that wait, as vp_init or vp_look saw them */
int  vp_look(void);                        /* reads the folder again */
void vp_servers(wchar_t *out, int cap);    /* the servers that a project can name */
void vp_trust(const wchar_t *path);        /* the user opened this file: its server is known */
bool vp_restore(void);                     /* opens the newest one */
void vp_adopted(const VeProbe *p);
void vp_ask_music(void);
void vp_ask_picture(void);

/* ---- the export queue (ui_vedit_export.c, docs/plans/m13-export.md, section 2.7) --------------------------------- */

/* At start: the recovery thread runs vedit_recover on <folder of db_file()>\video-exports. */
void vx_init(void);
/* At quit: stops the export, joins it (the clean-up runs), frees the waiting plans and joins the recovery. */
void vx_quit(void);
/* Each frame (from ui_vedit_frame): polls the export, does the Replace hand-over, shows the result, starts the next
 * export. */
void vx_frame(void);
/* Puts a plan (from vedit_plan_new) in the queue. After success the queue owns the plan. replace: the output goes in
 * place of the only source (plan->sources[0]). ffprobe: the program for the check. False with a message when the
 * queue is full: the caller keeps the plan then. */
bool vx_enqueue(VeditPlan *plan, bool replace, const wchar_t *ffprobe);
bool vx_busy(void);                 /* an export runs or waits */
int  vx_count(void);                /* the number of exports that run or wait */
/* Stops the export that runs. all: the waiting exports also stop. False with "No export runs." when there is none. */
bool vx_stop(bool all);
/* The progress strip of the editor (under the header), while an export runs or waits. */
void vx_strip(void);
/* True while the export holds the file at path for Replace (after READY_TO_REPLACE, until the end). */
bool vx_holding(const wchar_t *path);
/* "NVIDIA NVENC (graphics card)", "OpenH264 (processor)"; "" for VEDIT_ENC_NONE. */
void vx_enc_text(VeditEnc e, char *out, int cap);

/* ---- hooks in ui_vedit.c for the export queue -------------------------------------------------------------------- */

/* READY_TO_REPLACE: the editor lets go of the file at path (the keyframe scan, the preview file and the frames of the
 * timeline) and opens it again only after vedit_source_back. */
void vedit_let_go(const wchar_t *path);
/* The end of a Replace. gone: the file is not at path now (it is in the Recycle Bin): the editor shows the "Source
 * changed" text for it. Else the editor opens the file again. */
void vedit_source_back(const wchar_t *path, bool gone);
/* A normal export ended: the editor shows the notice "Saved {name}." with Show in folder. */
void vedit_saved(const wchar_t *path);
/* m:ss.d, or h:mm:ss.d for one hour or more. */
void vedit_fmt_time(char *out, int cap, int64_t us);

#endif
