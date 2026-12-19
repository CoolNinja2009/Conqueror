/* ui_vedit.h: the private interface between the three files of the video editor UI (docs/plans/m13-video-edit.md,
 * section 2.9). ui_vedit.c is the workspace, the timeline, the sheets and the commands. ui_vedit_preview.c is the
 * preview: one hidden mpv (libmpv, through mpvlib.h) and one thread, on the model of src/play/thumbs.c.
 * ui_vedit_export.c is the export queue, its panel and its strip (docs/plans/m13-export.md, section 2.7).
 *
 * The preview mpv runs with rebase-start-time=no and demuxer=lavf, so its time-pos is the source timestamp that
 * ffprobe prints. All times are microseconds. Call each vprev_ function on the UI thread. */
#ifndef CONQUEROR_UI_VEDIT_H
#define CONQUEROR_UI_VEDIT_H

#include "app.h"
#include "vedit.h"

/* True when libmpv-2.dll is there (mpvlib_load, tried one time) and the preview mpv works. */
bool      vprev_ready(void);
/* Opens a file (NULL: lets go of the file) and shows the frame at us (an exact seek). The thread starts at the
 * first call. */
void      vprev_open(const wchar_t *path, int64_t us);
/* Shows the frame at us of the open file. exact false: the nearest keyframe (fast, while the mouse scrubs). */
void      vprev_seek(int64_t us, bool exact);
void      vprev_play(bool on);
void      vprev_speed(double speed);                  /* 0.25 to 4 */
/* The filter text of vedit_video_filters (crop, rotate, color). width: the width of the frames (960 or 640). */
void      vprev_filters(const char *filters, int width);
/* The position of the open file after the last vprev_open or vprev_seek. False while that seek or load runs, or
 * when there is no file. eof: the file is at its end. */
bool      vprev_position(int64_t *us, bool *eof);
/* The last frame (made on the UI thread), or 0. */
BareImage vprev_frame(int *w, int *h);
/* True when the last vprev_open could not open the file. */
bool      vprev_failed(void);
/* Stops the thread and frees the mpv handle (at quit). */
void      vprev_quit(void);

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
