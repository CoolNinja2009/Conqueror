# Plan: milestone 13, the video editor (`:edit`)

Task: the task list, milestone 13, first item. Spec: PRODUCT_SPEC.md, section "Video editor", the `:edit <video>` row,
and exit test 13 ("lossless cuts match their source streams").

This plan does not include the background export. That is the next item in the task list. This task makes the
interface that the export task uses (section 2.7) and a minimal export for the checks.

Build folder for this task: `build-m13-edit`. Fixtures: folders under `%TEMP%` only.

## 1. Decisions

1. **Where the editor is.** The editor is a workspace in the Conqueror window, as the Editor tab of the code editor
   is. A "Video editor" tab shows in the tab strip while an edit is open. Reasons: the actions must be registry
   commands (the project rules), and the export task needs the file-operation journal. Both are in Conqueror.exe.
2. **What runs ffmpeg.** `ffmpeg.exe` and `ffprobe.exe` run as child processes through `plat_launch_helper`, as
   `rg.exe` does in `src/fs.c` (`content_worker`). No new Windows code is necessary.
3. **The core is headless.** All logic is in a new library `conq_vedit` (`src/vedit/`). It has no Bare code and no
   Windows headers. The tests link it.
4. **Timeline pictures.** The timeline uses `thumbs_open` and `thumbs_at` (`src/play/thumbs.c`), the frames of the
   player's seek bar. `thumbs` holds one file at a time. Thus only the clips of the source under the playhead show
   frames. The other clips show a flat fill and the file name.
5. **Preview.** A second hidden mpv (libmpv, through `mpvlib.h`) gives the frame at the playhead and plays with
   sound. It is a new file, `src/ui_vedit_preview.c`, made on the model of `thumbs.c`.
6. **Times.** All times are `int64_t` microseconds. A clip time is a source timestamp, as ffprobe prints it
   (`pts_time`). The preview mpv runs with `rebase-start-time=no` and `demuxer=lavf`, so its `time-pos` is the same
   timestamp.
7. **Filters are for the whole output.** Version one has no filter for one clip only.
8. **Streams.** Version one keeps the first video stream and all audio streams. It does not keep subtitles,
   chapters and data streams.
9. **The bundled ffmpeg** is the static LGPL build, release branch 8.1, from the dated tag
   `autobuild-2026-11-30-12-45` (section 2.8). The stream-copy recipe of section 2.4 was checked on ffmpeg 8.1.
10. **Never overwrite.** The export writes into a new temporary folder next to the destination. It moves the
    result to a name that is not used. It never uses `PLAT_MOVE_REPLACE`.

## 2. Design

### 2.1 Files

New files:

| File | Contents |
|---|---|
| `src/vedit/vedit.h` | The public interface of the core (all types and functions of sections 2.2 to 2.7). |
| `src/vedit/edl.c` | The edit list: sources, clips, operations, undo and redo, time mapping. |
| `src/vedit/keys.c` | The keyframe index and the snap functions. |
| `src/vedit/parse.c` | Parsers for ffprobe and ffmpeg text: source data, packet lines, the encoder list. |
| `src/vedit/plan.c` | The plan builder: the ffmpeg arguments, the concat list text, the filter text, the presets. |
| `src/vedit/run.c` | Starts ffmpeg or ffprobe, reads its two pipes, stops it. |
| `src/vedit/probe.c` | Finds the tools. Runs ffprobe for the source data and for the keyframes. |
| `src/vedit/export.c` | The minimal export: runs the steps of a plan on a thread. |
| `cmake/vedit.cmake` | The library, the two tests, the fetch of ffmpeg, the copy next to the programs. |
| `tests/test_vedit.c` | Headless tests without ffmpeg. |
| `tests/test_vedit_cut.c` | Fixture tests with ffmpeg and ffprobe (exit code 77 when a tool is not found). |
| `src/ui_vedit.c` | The workspace, the timeline, the filter panel, the export sheet, the keys, `ui_vedit_run`. |
| `src/ui_vedit_preview.c`, `src/ui_vedit.h` | The preview mpv and its thread. The header is private to the two UI files. |
| `third_party/ffmpeg/SOURCE.txt` | Where the source of the bundled ffmpeg is. |
| `docs/notes/m13-wording.md` | The UI wording (section 2.10). |
| `docs/notes/video-editor.md` | The technical note: the recipe of section 2.4 and the interface of section 2.7. |

Files that get small, exact changes: `CMakeLists.txt` (one `include` line), `cmake/packaging.cmake`,
`THIRD_PARTIES.md`, `tools/test_installer.ps1`, `src/app.h`, `src/main.c`, `src/ui_chrome.c`, `src/ui_panels.c`,
`src/ui_context.c`, `src/ui_commands.c`, `src/ui_commands.h`, `src/play/mpvlib.c`, `src/play/thumbs.c`,
`docs/notes/commands.md`, `README.md`, the work log, the task list.

The other workflow (m10) changes `CMakeLists.txt`, `src/app.h`, `src/ui_commands.c`, `src/ui_commands.h`,
`docs/notes/commands.md`, the work log and the task list at the same time. Read each of these files again
immediately before each edit. Add new lines only. Do not change or move a line of the other workflow.

### 2.2 The edit list (`edl.c`)

```c
typedef struct VeditSource {
    wchar_t  path[2048];
    uint64_t size, mtime;          /* at open; the export refuses a source that changed */
    int64_t  start_us, duration_us;/* format start_time and duration */
    int      width, height, rotation;
    int      fps_num, fps_den;     /* r_frame_rate */
    bool     has_audio;
    char     container[32], vcodec[32], acodec[32], pix_fmt[32];
    int      sample_rate, channels;
    char     v_time_base[24];
    VeditKeys *keys;               /* section 2.3 */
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
```

`VeditList` holds up to 16 sources, the clips (a growable array), the filters, the flag `on_keys` (default true),
one clip on the editor clipboard, the undo and redo stacks, and a change counter.

Operations. Each one is pure (no file access) and returns false with a reason code when it changes nothing:

- `vedit_list_new`, `vedit_list_free`, `vedit_add_source` (adds the source and one clip for all of it, at the end).
- `vedit_split(list, timeline_us)`: splits the clip under the time into two clips.
- `vedit_set_start(list, clip, timeline_us)` and `vedit_set_end`: trim one end of a clip. A clip keeps a length of
  one frame or more.
- `vedit_trim_edge(list, clip, which, source_us)`: the same for an edge that the mouse moves.
- `vedit_delete(list, clip)`: removes the clip. The clips after it move left (one track, no gap).
- `vedit_cut`, `vedit_copy`, `vedit_paste(list, timeline_us)`: the clipboard holds one clip. Paste splits the clip
  under the time, if it is not at an edge, and puts the copy there.
- `vedit_undo`, `vedit_redo`: each operation that changes the list first pushes a copy of the clips and the filters
  (64 steps at most).
- `vedit_length(list)`, `vedit_clip_start(list, i)`, `vedit_at(list, timeline_us, &clip, &source_us)`.

When `on_keys` is true, split, set start, set end and trim edge first move the time to a keyframe with
`vedit_keys_snap` (nearest). When the index does not yet cover that time, the operation fails with the reason
`VEDIT_WAIT_KEYS`. The start of a source and the end of a source are always permitted cut points.

The clipboard of the editor is not the Windows clipboard.

### 2.3 The keyframe index (`keys.c`) and the parsers (`parse.c`)

```c
typedef struct VeditKey { int64_t pts_us, dts_us, prev_dts_us; bool has_dts; } VeditKey;
```

`prev_dts_us` is the DTS of the video packet immediately before the keyframe in file order. `has_dts` is false when
ffprobe printed `N/A` for one of the two DTS values.

- `vedit_keys_feed(keys, text, n)`: a stream parser. It takes pieces of the ffprobe output of section 2.6 (a line
  can be cut between two pieces). It keeps the last DTS that it saw, and adds one `VeditKey` for each packet with
  `K` in its flags. It sets `covered_us` to the largest PTS that it saw.
- `vedit_keys_done(keys)`: the scan ended. `covered_us` becomes the end of the source.
- `vedit_keys_snap(keys, t_us, VEDIT_SNAP_NEAREST | _BEFORE | _AFTER, &out_us)`: false when the index does not
  cover `t_us`.
- `vedit_keys_find(keys, pts_us, tolerance_us)`: the key at this time, or NULL.
- A lock protects the array, because the scan thread writes and the UI thread reads.

Parsers in `parse.c`, all pure:

- `vedit_parse_source(text, VeditSource *out)`: reads the `-of flat` output of ffprobe (lines such as
  `streams.stream.0.codec_name="h264"` and `format.duration="8.000000"`). It uses the first video stream and the
  first audio stream. It returns false when there is no video stream.
- `vedit_parse_time_us(text, &us)`: decimal seconds to microseconds, exact (no `double`). `N/A` gives false.
- `vedit_parse_encoders(text, VeditCaps *out)`: reads `ffmpeg -hide_banner -encoders`. `VeditCaps` has one flag for
  each of `libx264`, `libopenh264`, `h264_mf`, `mpeg4` and `aac`.

### 2.4 The stream-copy recipe (checked on ffmpeg 8.1 with H.264 and MPEG-4, in MP4, MKV and MPEG-TS)

The usual command (`-ss 2 -to 4 -i in -c copy out`) is wrong for this task. It gave two more packets at the end
and, without `-copypriorss 0`, 30 more packets at the start. The recipe below gave the same packets as the source
range in each fixture.

For a clip from keyframe `A` to keyframe `B` of a source with `start = format start_time`:

```
ffmpeg -nostdin -v error -nostats -progress pipe:1 -n
       -protocol_whitelist file
       -ss <A.pts - start - 0.001>            (not written when A is the first packet of the source)
       -t  <bound - A.pts + 0.001>            (not written when the clip ends at the end of the source)
       -i <source>
       -map 0:v:0 -map 0:a? -map_chapters -1 -sn -dn
       -c copy -copypriorss 0 -avoid_negative_ts make_zero
       <part or output>
bound = (B.prev_dts + B.dts) / 2
```

Why:

- `-ss` before `-i` is relative to the start time of the file. The files with a start time that is not zero
  failed without `- start`.
- ffmpeg seeks earlier than `-ss` when the video has B-frames. `-copypriorss 0` drops the packets before `-ss`,
  so the copy starts at keyframe `A` and not at the keyframe before it.
- ffmpeg ends a copied stream by DTS, not by PTS. With B-frames, `B.dts` is less than `B.pts`. Thus the limit must
  be between the DTS of the last wanted packet and `B.dts`.
- When `-ss` is not written, the `-t` value is `bound - start`.

More than one clip: each clip becomes a part file in the temporary folder, in the container of the source. Then
one more run joins the parts:

```
ffmpeg -nostdin -v error -nostats -progress pipe:1 -n
       -f concat -safe 0 -auto_convert <0 or 1> -protocol_whitelist file -i <list.ffconcat>
       -map 0:v:0 -map 0:a? -c copy <output>
```

The list file (UTF-8, no BOM):

```
ffconcat version 1.0
file '<part path>'
duration <B.pts - A.pts as seconds with 6 decimals>
```

- The `duration` line is necessary. Without it, MPEG-4 video with B-frames in MP4 got wrong timestamps at each
  joint.
- `-auto_convert 0` is necessary when all clips are from one source. With the default (1), the packets of H.264 in
  MP4 changed. Use `-auto_convert 1` only when the clips are from different files.
- In a `file` line, write each `'` in the path as `'\''`. Write the path with `/` separators.

Stream copy is permitted (`vedit_copy_check`) only when all of these are true:

1. No filter is set and the mode is not "encode again".
2. Each clip edge is the start or end of its source, or a keyframe (`vedit_keys_find`, tolerance half a frame)
   with `has_dts` true.
3. The keyframe index covers each edge.
4. All sources have the same container, video codec, width, height, pixel format, video time base, audio codec,
   sample rate and channel count.

The function returns one reason code for the first rule that fails. The UI shows the text for that code.

The output of a stream copy has the extension of the first source.

### 2.5 The encode recipe

One run, one input for each clip (the same file can be an input more than one time):

```
ffmpeg -nostdin -v error -nostats -progress pipe:1 -n
       -protocol_whitelist file -ss <in - start - 0.0005> -t <out - in> -i <source>     (for each clip)
       -filter_complex "<graph>" -map [v] -map [a]
       -c:v <encoder and its options> -c:a aac -b:a <rate> -movflags +faststart <output.mp4>
```

The graph:

- For each clip `i`: `[i:v:0]<normalize>[v_i]` and `[i:a:0]aresample=48000,aformat=channel_layouts=stereo[a_i]`.
  `<normalize>` is `setsar=1,format=yuv420p` for one source. For different sources it is first
  `scale=W:H:force_original_aspect_ratio=decrease,pad=W:H:(ow-iw)/2:(oh-ih)/2,fps=<rate>`, with the size and rate
  of the first clip.
- `[v_0][a_0][v_1][a_1]...concat=n=N:v=1:a=1[vc][ac]`. For one clip, no concat filter.
- Then the video filters in this order: `crop=w:h:x:y`, rotate (`transpose=1`, `hflip,vflip`, `transpose=2`),
  `eq=brightness=..:contrast=..:saturation=..`, `setpts=PTS/<speed>`, `fade=t=in:st=0:d=..`,
  `fade=t=out:st=<length - d>:d=..`. A filter at its default value is not written.
- The audio filters: `atempo` (one filter for 0.5 to 2, two filters outside that range), `volume=<x>dB`,
  `afade=t=in`, `afade=t=out`.
- When no clip has audio, the graph has no audio and the command has `-an`. When only some clips have no audio,
  add an input `-f lavfi -t <length> -i anullsrc=r=48000:cl=stereo` for each such clip.

`vedit_video_filters(filters, out, cap)` returns the text of the crop, rotate and color filters only. The plan
builder and the preview (section 2.9) both use it, so the preview shows what the export makes.

The encode is frame-accurate: ffmpeg decodes from the keyframe before `-ss` and drops the frames before it.

Presets (`VeditPreset`): `VEDIT_HIGH`, `VEDIT_BALANCED`, `VEDIT_SMALL`, `VEDIT_SIZE` (with a size in MB).

| Preset | libx264 | libopenh264, h264_mf (bit rate) | mpeg4 | Audio |
|---|---|---|---|---|
| High quality | `-crf 18 -preset medium` | 0.14 bit for each pixel and frame | `-q:v 3` | 192k |
| Balanced | `-crf 23 -preset medium` | 0.08 | `-q:v 5` | 128k |
| Small file | `-crf 28 -preset medium`, height 720 at most | 0.045, height 720 at most | `-q:v 8` | 96k |
| Fit a size | `-b:v X -maxrate X -bufsize 2X` | `-b:v X` | `-b:v X` | 96k |

- Bit rate for a quality preset: `width * height * fps * factor`. `X` for "Fit a size":
  `size_bytes * 8 * 0.97 / output_seconds - audio rate`, 100k at least.
- The encoder is the first that the found ffmpeg has: `libx264`, `libopenh264`, `h264_mf`, `mpeg4`. The bundled LGPL
  build has no `libx264`.
- With `libopenh264`, limit the frame to 4096 x 2304 (`scale`). Make the width and height even.

### 2.6 Processes (`run.c`, `probe.c`, `export.c`)

`run.c`:

```c
typedef struct VeditRun VeditRun;
typedef void (*VeditOutFn)(void *user, const char *bytes, int n);   /* stdout, on the calling thread */
/* Runs exe with argv (argv[0] is not the program). Blocks until the program ends or *stop becomes true. Returns
 * the exit code, or -1 when the program did not start or was stopped. err_tail gets the last bytes of stderr. */
int vedit_run(const wchar_t *exe, const wchar_t *const *argv, int argc, const wchar_t *cwd,
              VeditOutFn out, void *user, volatile long *stop, char *err_tail, int err_cap);
```

- Make the command line with `win_arg_append` (`util.h`). Start with `plat_launch_helper`, flags
  `PLAT_PROC_NO_WINDOW | PLAT_PROC_KILL_ON_CLOSE | PLAT_PROC_INHERIT` (and `PLAT_PROC_LOW_PRIORITY` for the keyframe
  scan). Give `NUL` as stdin and two pipes as stdout and stderr, as `content_worker` in `src/fs.c` does.
- Read the two pipes in one loop: `plat_pipe_available` on each, then `plat_file_read` of the bytes that are there,
  then `plat_wait_any` on the process for 30 ms. Do not block on one pipe: a full stderr pipe stops ffmpeg.
- On stop: `plat_proc_kill`, wait 2 seconds, close the pipes, `plat_proc_free`.

`probe.c`:

- `vedit_tools(wchar_t *ffmpeg, wchar_t *ffprobe, int cap)`: `fs_find_tool(L"CONQUEROR_FFMPEG", L"ffmpeg.exe")` and
  `fs_find_tool(L"CONQUEROR_FFPROBE", L"ffprobe.exe")`. When ffprobe is not found, look in the folder of the found
  ffmpeg. It never downloads a program.
- `vedit_probe_source(path, VeditSource *out, err, cap)`: runs
  `ffprobe -v error -protocol_whitelist file -show_entries format=format_name,start_time,duration:stream=index,codec_type,codec_name,width,height,pix_fmt,r_frame_rate,time_base,sample_rate,channels:stream_side_data=rotation -of flat <path>`
  and gives the text to `vedit_parse_source`. It also records the size and the write time of the file.
- `vedit_probe_keys_start(source, wake)` and `vedit_probe_keys_stop(source)`: a thread runs
  `ffprobe -v error -protocol_whitelist file -select_streams v:0 -show_entries packet=pts_time,dts_time,flags -of csv=p=0:nk=0 <path>`
  at low priority and gives each piece of output to `vedit_keys_feed`. `wake` (can be NULL) runs when new keys
  arrive. Stop kills ffprobe and joins the thread.
- `vedit_caps(ffmpeg, VeditCaps *out)`: runs `ffmpeg -hide_banner -encoders` one time and keeps the result.
- Give paths to the tools through `path_for_api`, as `src/posters.c` does.

`export.c` (the minimal export; the next task replaces it with a job):

- `vedit_export_start(plan)`, `vedit_export_state(x, &state, err, cap)`, `vedit_export_stop(x)`,
  `vedit_export_free(x)`, and the blocking `vedit_export_run(plan, stop, err, cap)` that the others and the tests
  use.
- The sequence: check that each source has the size and write time of the plan; make the temporary folder; write
  the list file; run each step; move the temporary output to the final name; delete each temporary file by name;
  remove the temporary folder.
- When a step fails or the export stops: delete each temporary file by name and remove the folder. No output file
  stays.
- The final move is `plat_move(temp, final, 0)`. When the name is in use at that moment, take the next free name
  and try again (20 times at most).

### 2.7 The plan (the interface for the export task)

```c
typedef struct VeditStep { wchar_t **argv; int argc; int64_t length_us; } VeditStep;   /* one ffmpeg run */
typedef struct VeditPlan {
    VeditStep steps[VEDIT_MAX_STEPS];  int nsteps;
    bool      copy;                 /* stream copy: no quality loss */
    wchar_t   temp_dir[2048];       /* <destination folder>\.conqueror-edit-<guid> */
    wchar_t   temp_files[..][2048]; /* each file that the steps make, the temporary output last */
    char     *list_text;            /* the ffconcat text, or NULL; written to temp_files[list_index] */
    wchar_t   final_path[2048];     /* a name that was free when the plan was made */
    int64_t   length_us;            /* the length of the output */
    uint64_t  estimated_bytes;
    struct { wchar_t path[2048]; uint64_t size, mtime; } sources[16];  int nsources;
} VeditPlan;

typedef struct VeditOptions { bool encode; VeditPreset preset; int size_mb; const wchar_t *folder, *name; } VeditOptions;

VeditCopyCheck vedit_copy_check(const VeditList *list);
bool vedit_plan_build(const VeditList *list, const VeditOptions *o, const VeditCaps *caps, const wchar_t *ffmpeg,
                      VeditPlan *plan, char *err, int cap);
void vedit_plan_free(VeditPlan *plan);
```

- `vedit_plan_build` does no file write. It reads the folder only to find a free name. `folder` NULL is the folder
  of the first source. `name` NULL is `<name of the first source> (edited)<ext>`, then `(edited 2)`, and so on.
- Each step has `-progress pipe:1`, so the export task can read `out_time_us=` lines from stdout. `length_us` of a
  step is the length that the step writes. This task does not parse the progress.
- The export task keeps this interface and replaces only `export.c`.

### 2.8 The bundled ffmpeg (`cmake/vedit.cmake`, `cmake/packaging.cmake`)

- Source: the BtbN FFmpeg-Builds releases. The download page of ffmpeg.org links to them.
- Tag: `autobuild-2026-11-30-12-45`. The repository keeps the last build of each month for two years.
- File: `ffmpeg-n8.1.3-1018-g945159fc5b-win64-lgpl-8.1.zip` (171 MB).
- SHA-256, from `checksums.sha256` of the same release:
  `a38f0e8a61686838186ac51e7b81afe3e23a5950b5e9346b38114689da8e02bc`.
- URL:
  `https://github.com/BtbN/FFmpeg-Builds/releases/download/autobuild-2026-11-30-12-45/ffmpeg-n8.1.3-1018-g945159fc5b-win64-lgpl-8.1.zip`

CMake, on the model of ripgrep and 7-Zip in `CMakeLists.txt`:

```cmake
option(SPLORER_SHIP_FFMPEG "Fetch the LGPL ffmpeg build and ship it with Conqueror" ON)
set(SPLORER_FFMPEG_DIR "" CACHE PATH "Folder with ffmpeg.exe, ffprobe.exe and their license file (empty: the fetched build)")
```

- With the option on and no folder: `FetchContent_Declare(ffmpeg_build SOURCE_DIR "${SPLORER_DEPS_CACHE}/ffmpeg-n8.1.3-lgpl"
  URL ... URL_HASH SHA256=... DOWNLOAD_EXTRACT_TIMESTAMP ON SOURCE_SUBDIR no-cmake-build)`. Use the 7-Zip pattern
  (`FETCHCONTENT_SOURCE_DIR_...` when `bin/ffmpeg.exe` is in the cache), so each build folder does not download
  171 MB again. Set `SPLORER_DEPS_CACHE` with the same `set(... CACHE PATH ...)` line as the 7-Zip block.
- Fail the configure step when `bin/ffmpeg.exe`, `bin/ffprobe.exe` or the license file is not there.
- Copy the two programs next to Conqueror.exe with a `POST_BUILD` `copy_if_different` on the `Conqueror` target, as
  `rg.exe` is. The tests are in the same folder, so `fs_find_tool` finds the bundled programs first.
- Set `splorer_ffmpeg_dir` for `cmake/packaging.cmake`. There: `install(PROGRAMS ffmpeg.exe ffprobe.exe DESTINATION .
  COMPONENT app)` and `install(FILES <the license files of the zip> third_party/ffmpeg/SOURCE.txt DESTINATION
  licenses/ffmpeg COMPONENT app)`.
- Do not install `ffplay.exe`.

License: look at the license file in the zip and at the `configuration:` line of `ffmpeg -version`. FFmpeg is
LGPL-2.1-or-later. If the build has `--enable-version3`, the programs are under LGPL-3.0-or-later. Write in
`THIRD_PARTIES.md` and in `SOURCE.txt` what the build says, not what this plan expects. Make sure that the
configuration has no `--enable-gpl` and no `--enable-nonfree`; stop and report if it has.

`third_party/ffmpeg/SOURCE.txt`, on the model of `third_party/mpv/SOURCE.txt`: the programs are not changed; the
FFmpeg commit (`945159fc5b`, branch release/8.1) with its URL; the build scripts (the BtbN repository at the tag);
the license.

### 2.9 The UI (`src/ui_vedit.c`, `src/ui_vedit_preview.c`)

Public functions in `src/app.h` (one new block after the code editor block):

```c
void ui_vedit_init(void);  void ui_vedit_quit(void);  void ui_vedit_frame(void);
bool ui_vedit_shown(void); void ui_vedit_show(bool on); bool ui_vedit_tab_wanted(void);
bool ui_vedit_open(const wchar_t *video);       /* a new edit; asks first when an edit has changes */
bool ui_vedit_dirty(void); void ui_vedit_window_close(void);
bool ui_vedit_owns_keys(void); bool ui_vedit_keys(void);
void ui_vedit_workspace(void); bool ui_vedit_sheet_open(void); void ui_vedit_sheet(void);
bool ui_vedit_run(int id, Tab *t, const char *const *argv, int argc, const wchar_t *const *paths, int n);
```

Hooks (each is one or two lines next to the same hook of the code editor):

- `src/ui_panels.c`: `ui_main` draws `ui_vedit_workspace()` in place of the folder when `ui_vedit_shown()`. The
  preview pane does not show then.
- `src/ui_chrome.c` (`ui_titlebar`): one more tab, "Video editor", after the Editor tab, when
  `ui_vedit_tab_wanted()`. A click shows the workspace. A click on a folder tab or on the Editor tab hides it. The
  indicator uses the rectangle of this tab when the workspace shows.
- `src/main.c`: `ui_vedit_init`, `ui_vedit_quit`, `ui_vedit_frame`; `app_sheet_open` and the Ctrl+K condition;
  the keys (`ui_vedit_owns_keys`, `ui_vedit_keys`, and no folder keys while the workspace shows); Ctrl+Tab has one
  more slot; Ctrl+1 to Ctrl+9 hide the workspace; F6 has a stop for the workspace; `ui_vedit_sheet()` with the
  overlays; the window close guard is on when `ui_vedit_dirty()`, and `ui_vedit_window_close()` runs first.
- `ui_vedit_show(true)` calls `ui_coder_show(false)`. The code that shows the Editor tab calls
  `ui_vedit_show(false)`.
- `src/ui_context.c`: an "Edit video" row for one video file, after the Play rows. It runs `UC_EDIT`.

The workspace, from top to bottom:

1. Header: the file name, the text "{n} clips · {length}", and the buttons Add clip, Filters, Export, Close.
2. Body: the preview (it grows) and, when it is on, the filter panel (280 wide) at the right.
3. Transport: Play or Pause, the time "{position} / {length}", and the "Cut on keyframes" switch with the scan
   state.
4. Tools: Split, Set start, Set end, Cut, Copy, Paste, Delete, Undo, Redo.
5. Timeline (96 high): one block for each clip, with a width in proportion to its length. It has the frames from
   `thumbs_at`, the selected clip, the playhead, a tick for each keyframe when the ticks are 6 pixels or more apart,
   zoom and a horizontal scroll.

Timeline input:

- A click moves the playhead and selects the clip. A drag scrubs.
- A drag of a clip edge trims it (`vedit_trim_edge`), one undo step for each drag.
- Ctrl+wheel zooms at the mouse. The wheel scrolls.
- The timeline is one focus stop (role slider, value text "{position} of {length}"). Each clip has an
  accessibility label "Clip {i} of {n}, {name}, starts at {time}, {length}".

Keys, only while the workspace shows and no text field has the focus. Each key runs its command with `ui_cmd`:

| Key | Command |
|---|---|
| Space | `edit play` |
| S, I, O | `edit split`, `edit start`, `edit end` |
| Ctrl+X, Ctrl+C, Ctrl+V, Delete | `edit cut`, `edit copy`, `edit paste`, `edit delete` |
| Ctrl+Z, Ctrl+Y | `edit undo`, `edit redo` |
| K, F | `edit keyframes`, `edit filters` |
| Ctrl+E, Ctrl+W | `edit export`, `edit close` |
| +, -, 0 | `edit zoom in`, `edit zoom out`, `edit zoom fit` |

Keys that are not commands (they move the playhead only): Left and Right (one frame, or one keyframe when "Cut on
keyframes" is on), Shift+Left and Shift+Right (one second), Home, End, Ctrl+Left and Ctrl+Right (the clip before
or after).

The preview (`ui_vedit_preview.c`):

- One mpv handle and one thread, on the model of `thumbs.c`. Options as in `make_mpv` of `thumbs.c`, with these
  differences: sound is on (`ao` default, `aid=auto`), `hr-seek=yes`, `rebase-start-time=no`, `demuxer=lavf`,
  `vf=<filters>,scale=w=960:h=-2` (640 when the area is narrower).
- Functions: open a file, seek exact, seek to keyframes (while the mouse scrubs), play or pause, set the filter
  text, set the speed, step one frame; the last frame as a `BareImage` (made on the UI thread), the position, the
  end of file. Close and join at quit.
- While it plays, the thread takes a frame with `screenshot-raw` 30 times in a second at most, and calls
  `bare_wake`.
- Play goes through the edit: when the position reaches the end of a clip, the UI seeks to the start of the next
  clip (and loads the other file when the source changes).
- The filter text is `vedit_video_filters`. The preview shows crop, rotate, color and speed. It does not play the
  gain and the fades.
- When libmpv is not there, the preview area shows the text of the wording note, and the editor works without
  pictures.

Changes to shared player files:

- `src/play/mpvlib.c`: `mpvlib_load(NULL)` keeps its first result and returns it on each later call.
- `src/play/thumbs.c`: `thumbs_close` does nothing when the thread never started, and can run two times (set
  `T.thread = NULL` after the join). `ui_vedit_quit` calls it.
- `ui_vedit.c` calls `thumbs_open` in each frame that draws the timeline, because the tile code of `ui_files.c`
  can open another file.

Open and close:

- `:edit` on a file in an archive view shows the message of the wording note and opens nothing.
- `ui_vedit_open` finds the tools, probes the source on a thread (the workspace shows "Conqueror reads the
  video."), then starts the keyframe scan.
- With an edit that has changes, `:edit <other video>`, `:edit close` and the close of the window first open the
  "Close the video editor?" sheet.
- The edit list is in memory only. Version one does not save it.

The export sheet (`:edit export`):

- "Copy (no quality loss)" or "Encode again". When `vedit_copy_check` fails, Copy is off and the reason shows.
- For an encode: the four presets, and the size field for "Fit a size".
- The name field (the free name from the plan), the folder, the estimated size, and the line "The original file
  does not change."
- Export builds the plan again and starts `vedit_export_start`. The sheet then shows "Conqueror writes the video."
  and Stop. At the end it closes and a message shows. The window can not start a second export while one runs.

### 2.10 Commands and wording

Registry rows (`src/ui_commands.c`), ids before `UC_COUNT` in `src/ui_commands.h`. `ui_cmd_run` gives all of them
to `ui_vedit_run`. Only `edit` and `edit add` take paths and have `CMD_SELECTION`. `edit export` has
`CMD_CHANGES_FILES`. No row has `CMD_IN_RULES`.

| Id | Text | Label | Help | Key |
|---|---|---|---|---|
| `UC_EDIT` | `edit [video]` | Edit video | Opens the video in the video editor. Without a video, it shows the editor. | |
| `UC_EDIT_ADD` | `edit add [videos]` | Add clip | Adds the videos at the end of the timeline. | |
| `UC_EDIT_SPLIT` | `edit split` | Split | Splits the clip at the playhead. | S |
| `UC_EDIT_START` | `edit start` | Set start | Removes the part of the clip before the playhead. | I |
| `UC_EDIT_END` | `edit end` | Set end | Removes the part of the clip after the playhead. | O |
| `UC_EDIT_CUT` | `edit cut` | Cut clip | Removes the selected clip and keeps it for Paste. | Ctrl+X |
| `UC_EDIT_COPY` | `edit copy` | Copy clip | Keeps a copy of the selected clip for Paste. | Ctrl+C |
| `UC_EDIT_PASTE` | `edit paste` | Paste clip | Puts the kept clip at the playhead. | Ctrl+V |
| `UC_EDIT_DELETE` | `edit delete` | Delete clip | Removes the selected clip from the timeline. The file does not change. | Delete |
| `UC_EDIT_UNDO` | `edit undo` | Undo edit | Undoes the last change to the timeline. | Ctrl+Z |
| `UC_EDIT_REDO` | `edit redo` | Redo edit | Does the undone change again. | Ctrl+Y |
| `UC_EDIT_PLAY` | `edit play` | Play or pause | Plays the edit from the playhead, or pauses it. | Space |
| `UC_EDIT_KEYFRAMES` | `edit keyframes` | Cut on keyframes | Sets whether each cut moves to a keyframe. | K |
| `UC_EDIT_ZOOM` | `edit zoom <in\|out\|fit>` | Zoom the timeline | Shows more or less time in the timeline. | |
| `UC_EDIT_FILTERS` | `edit filters` | Filters | Shows or hides the filters. | F |
| `UC_EDIT_CROP` | `edit crop [width height left top]` | Crop | Keeps a rectangle of the picture. Without numbers, it removes the crop. | |
| `UC_EDIT_ROTATE` | `edit rotate [0\|90\|180\|270]` | Rotate | Turns the picture clockwise. | |
| `UC_EDIT_SPEED` | `edit speed [number]` | Speed | Sets the speed, from 0.25 to 4. | |
| `UC_EDIT_COLOR` | `edit color [brightness contrast saturation]` | Color | Sets the brightness, the contrast and the saturation. | |
| `UC_EDIT_GAIN` | `edit gain [dB]` | Sound gain | Makes the sound louder or quieter, from -30 to 30 dB. | |
| `UC_EDIT_FADE` | `edit fade [in out]` | Fades | Sets the seconds of the fade at the start and at the end. | |
| `UC_EDIT_RESET` | `edit reset` | Reset filters | Removes all filters. | |
| `UC_EDIT_EXPORT` | `edit export` | Export video | Shows the export options and makes a new video file. | Ctrl+E |
| `UC_EDIT_CLOSE` | `edit close` | Close the video editor | Closes the edit. It asks first when the edit has changes. | Ctrl+W |

A filter command without a value shows the filter panel (but `edit crop`, which removes the crop). If
`CMD_ARG_NUMBER` refuses a minus sign, use `CMD_ARG_TEXT` for `dB` and `brightness` and check the value in
`ui_vedit_run`. In `docs/notes/commands.md`, add one row for each command to "All commands", with "video editor
keys" in the last column for the rows with a key.

Wording (`docs/notes/m13-wording.md`; write it before the UI code). The note has these texts:

| Where | Text |
|---|---|
| Tab | Video editor |
| Header | Add clip · Filters · Export… · Close |
| Header state | {n} clips · {length} |
| Tools | Split · Set start · Set end · Cut · Copy · Paste · Delete · Undo · Redo |
| Switch | Cut on keyframes |
| Switch, tooltip | On: each cut moves to a keyframe, and the export can copy the video with no quality loss. Off: each cut stays on the frame that you chose, and the export encodes the video again. |
| Scan state | Conqueror reads the keyframes: {percent}% |
| Load state | Conqueror reads the video. |
| No ffmpeg, title | Conqueror did not find ffmpeg. |
| No ffmpeg, body | Put ffmpeg.exe and ffprobe.exe next to Conqueror.exe or in a folder on PATH. Then use :edit again. |
| No video stream | This file has no video. |
| Probe failed | Conqueror could not read this video. |
| In an archive | You can not edit a video in an archive. Extract it first. |
| No libmpv | Install Conqueror Player to see the video here. |
| Source changed | The video changed on disk. Open it again with :edit. |
| No edit open | Open a video with :edit first. |
| No clip selected | Select a clip first. |
| Empty clipboard | The editor has no clip to paste. |
| Playhead at an edge | The playhead is at the edge of the clip. |
| Keys not read yet | Conqueror still reads the keyframes. Try again in a moment. |
| Filter panel | Crop: Width, Height, Left, Top · Rotate: 0°, 90°, 180°, 270° · Speed · Color: Brightness, Contrast, Saturation · Sound: Gain, Fade in, Fade out · Reset filters |
| Filter panel, note | The preview shows the crop, the rotation, the color and the speed. |
| Export sheet, title | Export video |
| Export sheet, how | Copy (no quality loss) · Encode again |
| Copy off: filters | Copy is not available: the filters change the picture or the sound. |
| Copy off: cut | Copy is not available: a cut is not on a keyframe. |
| Copy off: formats | Copy is not available: the clips have different formats. |
| Copy off: scan | Copy is not available: Conqueror still reads the keyframes. |
| Presets | High quality · Balanced · Small file · Fit a size |
| Fields | Size (MB) · Name · Folder: {folder} · About {size} |
| Sheet, note | The original file does not change. |
| Sheet, buttons | Export · Cancel · Stop |
| While it runs | Conqueror writes the video. |
| Done | Saved {name}. (action: Show in folder) |
| Failed | The export failed. No file was made. |
| Stopped | The export stopped. No file was made. |
| Close sheet | Close the video editor? · The edit is not saved. The video files do not change. · Close editor · Keep editing |

## 3. Steps

### Step 1 (normal): the core model and the plan builder

Files: `src/vedit/vedit.h`, `src/vedit/edl.c`, `src/vedit/keys.c`, `src/vedit/parse.c`, `src/vedit/plan.c`,
`cmake/vedit.cmake`, `CMakeLists.txt`, `tests/test_vedit.c`.

1. Write `vedit.h` with the types and functions of sections 2.2 to 2.5 and 2.7.
2. Write `edl.c`, `keys.c`, `parse.c` and `plan.c`. Use no Bare header and no Windows header.
3. Write `cmake/vedit.cmake`: `add_library(conq_vedit STATIC ...)` with `${SPLORER_WARNINGS}`, linked `PUBLIC` to
   `splorer_core`; the test `test_vedit` linked to `conq_vedit`, with `add_test(NAME vedit ...)`.
4. Add the line `include(cmake/vedit.cmake)` to `CMakeLists.txt`, immediately before
   `include(cmake/packaging.cmake)`. Do not change the `foreach` line of the tests.
5. Write `tests/test_vedit.c`.

Checks (`tests/test_vedit.c`, all without ffmpeg):

- Edit list: split, set start, set end, trim edge, delete, cut, copy, paste at an edge and in a clip, two
  sources, the minimum clip length, undo and redo of each operation, the 64-step limit, `vedit_at` at each joint.
- Keys: `vedit_keys_feed` with a canned ffprobe text that is cut in the middle of a line; `N/A` values; snap
  nearest, before and after; a time that the index does not cover; `on_keys` operations that snap or that fail with
  `VEDIT_WAIT_KEYS`.
- Parsers: a canned `-of flat` text (MP4 with audio, MKV without audio, a file without video); times with 6
  decimals and negative times; a canned `-encoders` text with and without `libx264`.
- Copy check: one test for each of the four rules of section 2.4.
- Plan, stream copy: the exact argument list for one clip (with the `-ss` and `-t` values of the fixture numbers
  A.pts 2.000000, B.prev_dts 3.900000, B.dts 3.933333: `-ss 1.999000`, `-t 1.917666`, because `bound` is an
  integer division in microseconds); a source with a start time
  of 5.479; a clip from the first packet (no `-ss`); a clip to the end (no `-t`); two clips (two part steps, the
  list text with `duration` lines, `-auto_convert 0`); two sources (`-auto_convert 1`); a path with `'` and with
  spaces in the list text.
- Plan, encode: the filter graph text for one clip, for two clips, for each filter alone and for all filters;
  `atempo` at 0.25, 0.5, 2 and 4; a clip without audio; each preset with each encoder; the bit rate numbers; the
  720 limit; even sizes.
- Names: `(edited)`, then `(edited 2)` when the first is in use (a fixture folder under `%TEMP%`).
- Build `build-m13-edit` (configure it if it does not exist). `ctest -R "vedit|check_plat"` passes.

### Step 2 (hard: child processes, threads, files): the worker processes and the minimal export

Files: `src/vedit/run.c`, `src/vedit/probe.c`, `src/vedit/export.c`, `src/vedit/vedit.h`, `cmake/vedit.cmake`,
`tests/test_vedit_cut.c`.

1. Write `run.c`, `probe.c` and `export.c` as in section 2.6. Add them to `conq_vedit`.
2. Add `test_vedit_cut` to `cmake/vedit.cmake`, with `add_test(NAME vedit_cut ...)`, `SKIP_RETURN_CODE 77` and a
   timeout of 300 seconds.
3. Write `tests/test_vedit_cut.c`. It prints the paths of the tools that it found. When a tool is not found, it
   prints "skipped: ffmpeg.exe or ffprobe.exe was not found" and returns 77.

The fixtures, made by the test with the found ffmpeg in its `%TEMP%` fixture folder (8 seconds, 30 frames in a
second, a keyframe each second, sound that does not repeat):

```
ffmpeg -nostdin -v error -f lavfi -i testsrc2=size=320x240:rate=30
       -f lavfi -i "aevalsrc=sin(2*PI*(220+40*t)*t):sample_rate=48000"
       -t 8 -c:v mpeg4 -g 30 -bf 2 -sc_threshold 0 -q:v 5 -c:a aac -b:a 96k m4.mp4      (also m4.mkv)
```

When the found ffmpeg has `libx264` or `libopenh264`, make `h264.mp4` with it also (`-g 30`, and `-bf 2` for
`libx264`).

Checks (`tests/test_vedit_cut.c`). The packet list of a file is the output of
`ffprobe -v error -select_streams <v:0 or a:0> -show_entries packet=pts_time,dts_time,flags,data_hash -show_data_hash md5 -of csv=p=0:nk=0`:

- Probe: the source data of each fixture is correct (320 x 240, 30 fps, about 8 seconds, audio). The keyframe scan
  gives keys at 0, 1, ... 7 seconds.
- **The exit test.** For each fixture: a clip from 2 s to 4 s, stream copy. The list of video packet hashes of the
  output is equal to the list of the source from the keyframe at 2 s up to, and not including, the keyframe at
  4 s.
- The audio packets of that output are one continuous run of the audio packets of the source. The run starts
  0.03 s or less after 2 s and ends between 3.85 s and 4.03 s.
- Two clips in a changed order (5 s to 7 s, then 1 s to 3 s), stream copy: the video hashes are the two source
  ranges, one after the other. `ffmpeg -v error -i <output> -f null -` prints nothing. The length is 4 s, 0.05 s
  more or less.
- A clip from 0 s to 1 s and a clip from 7 s to the end: the hashes are equal to the source ranges.
- A cut at 2.5 s with `on_keys` off: `vedit_copy_check` gives the "cut" reason. The encode plan runs. The output
  has 60 video frames, one more or less, for a clip from 2.5 s to 4.5 s.
- An encode with all filters set runs with exit code 0, and the output has the size after the crop and rotation.
- After each export, the temporary folder is gone. The source has the same size, write time and hash as before.
- A name in use: with `m4 (edited).mp4` there before the export, the output is `m4 (edited 2).mp4` and the first
  file is not changed.
- A failed export (the source deleted after the plan was made) and a stopped export (stop set after 100 ms of an
  encode of a 60 s fixture): no output file, no temporary folder.
- A source that changed after the plan was made: the export refuses it.
- `ctest -R vedit` passes two times in sequence. No `ffmpeg.exe` or `ffprobe.exe` process that the test started
  stays.

### Step 3 (hard: installer, third-party code): the bundled ffmpeg

Files: `cmake/vedit.cmake`, `cmake/packaging.cmake`, `third_party/ffmpeg/SOURCE.txt`, `THIRD_PARTIES.md`,
`tools/test_installer.ps1`, `README.md`.

1. Add the fetch, the options and the copy of section 2.8 to `cmake/vedit.cmake`.
2. Configure `build-m13-edit` at once after this edit, so that the shared cache has the files before another build
   folder configures.
3. Run `bin\Release\ffmpeg.exe -version` and read the license file of the zip. Do the license check of section
   2.8.
4. Write `third_party/ffmpeg/SOURCE.txt`.
5. Add the install rules to `cmake/packaging.cmake`, after the ripgrep block.
6. Add a row for FFmpeg to "Used now" in `THIRD_PARTIES.md`: the version, the tag, the license that the build
   has, "fetched by CMake, checked against the SHA-256 of the release's `checksums.sha256`, shipped unchanged next
   to Conqueror.exe with `licenses/ffmpeg/`". Change the "Build and development only" line: FFmpeg is now shipped.
7. Add checks to `tools/test_installer.ps1`, next to the ripgrep checks: `ffmpeg.exe`, `ffprobe.exe` and
   `licenses\ffmpeg` after the install, and gone after the uninstall and after the upgrade check.
8. Add to `README.md`, where it describes ripgrep in the build: the two options and the size of the download.

Checks:

- A configure with a wrong hash fails (change one digit, configure, see the error, put the digit back).
- `build-m13-edit\bin\Release` has `ffmpeg.exe` and `ffprobe.exe`. The `configuration:` line has no `--enable-gpl`
  and no `--enable-nonfree`.
- `ctest -R vedit` passes, and `test_vedit_cut` prints the path of the bundled ffmpeg. This is the exit test with
  the program that ships.
- With `-DSPLORER_SHIP_FFMPEG=OFF` in a second scratch configure under `%TEMP%`, the configure step passes and
  downloads nothing.
- With `CONQUEROR_FFMPEG` set to a path that does not exist and the two programs renamed in a copy of the `bin`
  folder under `%TEMP%`, `test_vedit_cut` finds the ffmpeg on PATH or returns 77.
- If NSIS is on the machine: `cpack -C Release` in `build-m13-edit`, then `tools/test_installer.ps1`. If NSIS is not
  there, run `cmake --install build-m13-edit --config Release --component app --prefix <a %TEMP% folder>` and check
  the files.

### Step 4 (hard: threads, libmpv, shared window code): the editor workspace

Files: `docs/notes/m13-wording.md`, `src/ui_vedit.c`, `src/ui_vedit_preview.c`, `src/ui_vedit.h`,
`cmake/vedit.cmake`, `src/app.h`, `src/main.c`, `src/ui_chrome.c`, `src/ui_panels.c`, `src/ui_context.c`,
`src/ui_commands.c`, `src/ui_commands.h`, `src/play/mpvlib.c`, `src/play/thumbs.c`, `docs/notes/commands.md`.

1. Write `docs/notes/m13-wording.md` from section 2.10.
2. Change `mpvlib.c` and `thumbs.c` as in section 2.9.
3. Write `ui_vedit_preview.c` and `ui_vedit.h`.
4. Write `ui_vedit.c`. Add the two UI files to the `Conqueror` target in `cmake/vedit.cmake` with
   `target_sources`, and link `conq_vedit` to `Conqueror`.
5. Add the block to `src/app.h` and the hooks of section 2.9. Read each shared file again before each edit.
6. Add the ids, the table rows and the `case` block to `src/ui_commands.h` and `src/ui_commands.c`. Add the rows
   to `docs/notes/commands.md`.
7. Add the "Edit video" row to `src/ui_context.c`.

Checks. Use a fixture video under `%TEMP%` (make it with the command of step 2, 20 seconds long), and a
`CONQUEROR_STATE_DIR` under `%TEMP%`. Close each test window by its process id.

- The Conqueror target builds with no new warning. `ctest` in `build-m13-edit` passes (all tests, `check_plat`
  included).
- `:edit <fixture>` opens the workspace and the tab. The timeline shows frames. The preview shows the frame at the
  playhead.
- Split at 5 s and at 10 s with "Cut on keyframes" on: the cuts are on keyframes. Delete the middle clip. Undo and
  redo give the earlier states.
- Cut the first clip and paste it at the end. `:edit add <second fixture>` adds a clip.
- Space plays through a joint with sound, and pauses.
- Each filter control changes the preview (crop, rotate, color, speed) and the state of the export sheet (Copy is
  off, with the filter reason).
- Export with Copy: the new file is in the fixture folder, the source is not changed, and the video packet hashes
  of the new file are equal to the source ranges (the ffprobe command of step 2).
- Export with "Encode again" and "Small file" gives a file that plays. Stop while an export runs leaves no file and
  no temporary folder.
- Each command of section 2.10 runs from the ":" line, and each key of section 2.9 runs its command. The commands
  show in Ctrl+K. A command without an open edit shows "Open a video with :edit first."
- Tab reaches each control of the workspace. F6 reaches the workspace. Escape closes the panel and the sheets.
- With `CONQUEROR_FFMPEG` and `CONQUEROR_FFPROBE` set to paths that do not exist, and the two programs not next to
  the test copy of Conqueror.exe and not on PATH: `:edit` shows "Conqueror did not find ffmpeg." and the app does not
  crash.
- Without `libmpv-2.dll` next to the program (a copy of the `bin` folder under `%TEMP%`): the editor opens, shows
  "Install Conqueror Player to see the video here.", and split and export work.
- A click on a folder tab hides the workspace and the edit stays. The Editor tab of the code editor still works.
  Hover over a video tile in a folder, then go back: the timeline frames come back.
- Close the window with a changed edit: the "Close the video editor?" sheet shows. "Keep editing" keeps the window.
- Open and close the editor 10 times: no `ffprobe.exe` process stays, and the app ends in less than 3 seconds.
- Navigation still works (the project rules): an empty folder, a nested folder, an invalid path, Back and Up.

### Step 5 (normal): the visual check, the notes and the handoff

Files: `docs/notes/video-editor.md`, the work log, the task list.

1. Take a Bare capture of the workspace (`BARE_CAPTURE`, see README.md "For checking visuals") in Liquid dark and
   in Normal light, with a fixture video, three clips, one selected, and the filter panel open.
2. Make a short recording (`BARE_RECORD` with `BARE_EVENTS`) with real interactions: open, scrub, split, delete a
   clip, undo, open the export sheet.
3. Look at the capture and the recording. Correct what is wrong (cut text, overlap, a missing focus ring, a tab
   indicator in the wrong place). Keep the captures out of the repository.
4. Write `docs/notes/video-editor.md`: the edit list, the recipe of section 2.4 with the reasons, the plan
   interface, the limits of version one, and what the export task must do.
5. Add the work log entry at the top (Changed, Checked, Open). Do not change the state of the task in the task list
   to done; the main session does that after the review.

Checks:

- The capture shows the tab, the header, the preview, the tools, the timeline with frames and the playhead, and no
  cut text at a window width of 1100.
- The recording shows the playhead and the clips change after each interaction.
- All prose is in ASD-STE100 Simplified Technical English.
- `git status` shows changes only in the files that this plan names (and the files of the other workflow).

## 4. Risks

Data loss:

- **The original file.** No ffmpeg command has a source as its output, and each command has `-n`. The output and
  the parts are in a new folder with a GUID in its name. The final move has no replace flag. The tests check the
  size, the write time and the hash of the source after each export.
- **A partial file.** The output gets its final name only after all steps pass. On failure or stop, the export
  deletes its files by name and removes its folder. It never deletes a folder tree.
- **A crash of Conqueror during an export** leaves the `.conqueror-edit-<guid>` folder. `PLAT_PROC_KILL_ON_CLOSE`
  ends ffmpeg. The export task (the journal) must remove such folders at the next start.
- **A source that changed** during the edit gives wrong cuts. The export compares the size and the write time
  with the values from the probe and refuses a difference.
- **An edit that is not saved** is lost when the window closes. The close sheet asks first.

Threads:

- The keyframe scan thread writes the index while the UI reads it. One lock protects it. `vedit_probe_keys_stop`
  joins the thread before the source is freed.
- The preview thread and the `thumbs` thread each own one mpv handle. `M` (the libmpv function table) is written
  one time only, after the `mpvlib.c` change.
- `thumbs` is one shared object. The tile code and the editor both call `thumbs_open`. The editor opens its file
  again in each frame, and the two are never on the screen together.
- The export thread owns the plan until `vedit_export_free`. The UI reads only the state.
- At quit: stop the export, the scans and the preview, then join. Each stop has a time limit, so the window
  closes.

Security:

- A media file can name other files or network addresses (HLS lists, concat scripts, MOV references). Each input
  has `-protocol_whitelist file`, so ffmpeg and ffprobe open local files only. The preview mpv has `ytdl=no` and
  `load-scripts=no`, as `thumbs.c` has.
- Paths go to the programs as full paths through `win_arg_append`, so a file name can not become an option. The
  list file escapes `'`.
- The tools come from `CONQUEROR_FFMPEG`, the folder of Conqueror.exe, or an absolute folder on PATH
  (`fs_find_tool`). An installed copy downloads them (`docs/plans/m33-small-setup.md`). The build checks the SHA-256 of the pinned zip.
- The child gets three handles only (`plat_launch_helper`).

Other:

- **Size.** The two static programs are about 280 MB on disk, and the installer grows by about 100 MB. The
  `win64-lgpl-shared` zip of the same release is about half of that, but it needs a folder of DLLs and a change to
  how the tools are found. The owner can decide later.
- **License.** The plan expects LGPL. Step 3 checks what the build says and reports a difference.
- **No libx264 in the bundled build.** The encode uses `libopenh264` (bit rate control only), so "quality" presets
  are bit rates there.
- **A long file.** The keyframe scan reads all video packets. For a file of some GB on a slow disk it takes a
  minute or more. The UI shows the percent, and the editor works during the scan (exact cuts, or a wait message).
- **A stream copy cut** can start or end the sound up to about 0.1 s away from the picture cut, because audio
  packets do not start on video keyframes. The technical note says this.
- **The other workflow** edits the same shared files. Small edits and a new read before each edit lower the risk.
  If the build fails in a file of the other workflow, wait one minute and build again (five times at most), then
  report it.

## 5. What needs the owner

- A Narrator run of the workspace: the tab, the timeline (slider value, clip labels), the filter panel, the export
  sheet.
- An install on a clean machine: `ffmpeg.exe` and `ffprobe.exe` are next to Conqueror.exe, `licenses\ffmpeg` is
  there, and `:edit` works without ffmpeg on PATH.
- A review of the license of the pinned build (step 3 reports it) and of the installer size.
- A check with real videos from a camera and a phone (variable frame rate, rotation metadata, HEVC).
