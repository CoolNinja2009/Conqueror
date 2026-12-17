# Video editor (`:edit`)

This note describes the video editor of milestone 13. The plan is in `docs/plans/m13-video-edit.md`. The words
for the UI are in `docs/notes/m13-wording.md`.

## Files

| Path | What |
|---|---|
| `src/vedit/` | The library `conq_vedit`. It has no Bare code and no Windows header. |
| `src/vedit/edl.c` | The edit list: sources, clips, filters, undo and redo. |
| `src/vedit/keys.c` | The index of keyframes, and the snap functions. |
| `src/vedit/parse.c` | The parsers for ffprobe output and for the `-encoders` list. |
| `src/vedit/plan.c` | The copy check and the plan builder (the ffmpeg command lines). |
| `src/vedit/run.c`, `probe.c`, `export.c` | Child processes, the probe, the keyframe scan and the minimal export. |
| `src/ui_vedit.c`, `src/ui_vedit_preview.c` | The workspace, the 24 commands and the preview. |

## The edit list

- A source has a path, a size, a write time, the stream data from ffprobe and a keyframe index.
- A clip is `[in_us, out_us)` in the timestamps of one source. All times are `int64_t` microseconds.
- The list holds up to 16 sources and up to 256 clips. The clips play in order on one track, with no gap.
- The operations are split, set start, set end, trim edge, delete, cut, copy, paste and set filters. An operation
  that changes nothing returns false and sets `list->why`.
- Undo and redo keep 64 steps. `vedit_group_begin` and `vedit_group_end` make one undo step for a mouse drag.
- When `on_keys` is true, split, set start, set end and trim edge move the time to the nearest keyframe. The start
  and the end of a source are always permitted. When the index does not cover the time, the operation fails with
  `VEDIT_WAIT_KEYS`.
- The filters are for the whole output: crop, rotate, speed, brightness, contrast, saturation, gain and fades.
- The clipboard of the editor holds one clip. It is not the Windows clipboard.

## The stream-copy recipe

The usual command `-ss 2 -to 4 -i in -c copy out` is wrong for this task. It gave extra packets at both ends.
The recipe below gave the same packets as the source range. The check used H.264 and MPEG-4, in MP4, MKV and
MPEG-TS, on ffmpeg 8.1.

For one clip from keyframe A to keyframe B:

```
ffmpeg -nostdin -v error -nostats -progress pipe:1 -n -protocol_whitelist file
       -ss <A.pts - start - 0.001>   -t <bound - A.pts + 0.001>   -i <source>
       -map 0:v:0 -map 0:a? -map_chapters -1 -sn -dn
       -c copy -copypriorss 0 -avoid_negative_ts make_zero  <part or output>
bound = (B.prev_dts + B.dts) / 2
```

The reasons:

- `-ss` before `-i` counts from the start time of the file. A file with a start time that is not zero fails
  when the start time is not subtracted.
- With B-frames, ffmpeg seeks to a keyframe before `-ss`. `-copypriorss 0` drops the packets before `-ss`.
  The copy then starts at keyframe A.
- ffmpeg ends a copied stream by DTS, not by PTS. With B-frames, `B.dts` is less than `B.pts`. Thus the limit
  must be between the DTS of the last wanted packet and `B.dts`. This is why the key index keeps `prev_dts`.
- When A is the first packet, `-ss` is not written. When the clip ends at the end of the source, `-t` is not
  written.

For more than one clip, each clip becomes a part file in the temporary folder. One more run joins the parts:

```
ffmpeg ... -f concat -safe 0 -auto_convert <0 or 1> -protocol_whitelist file -i <list.ffconcat>
       -map 0:v:0 -map 0:a? -c copy <output>
```

- The list file needs a `duration` line for each part. Without it, MPEG-4 with B-frames got wrong timestamps at
  the joints.
- Use `-auto_convert 0` when all clips come from one source. With 1, the H.264 packets in MP4 changed. Use 1 only
  for clips from different files.
- Write each `'` in a path as `'\''`, and use `/` as the separator.

Stream copy is permitted (`vedit_copy_check`) only when all of these are true:

1. No filter is set, and the mode is not "encode again".
2. Each edge of a clip is the start or the end of its source, or a keyframe with a known DTS.
3. The keyframe index covers each edge.
4. All sources have the same container, codecs, size, pixel format, video time base, sample rate and channels.

## Known effects of a stream copy

- A copied clip can lose about two frames at its end. In a video with open GOPs, the B-frames that follow keyframe
  B in file order show before it, and they need B. A copy that ends before B cannot keep them. The packets that
  stay are the packets of the source range, and the file decodes without errors.
- The sound can start or end up to about 0.1 s away from the picture cut, because audio packets do not start on
  video keyframes.
- The output has the extension of the first source.

## The plan interface for the export task

`vedit_plan_build(list, options, caps, ffmpeg, plan, err, cap)` writes no file. It reads the destination folder
only to find a free name (`(edited)`, then `(edited 2)`). Make the plan with `vedit_plan_new`, free it with
`vedit_plan_free` and `free`.

The plan holds:

- `steps`: each step is one ffmpeg command line (`argv`) and the length that it writes (`length_us`).
  Each step has `-progress pipe:1`.
- `temp_dir`: `<destination folder>\.conqueror-edit-<guid>`.
- `temp_files`: the list file first (when there is one), then the parts, then the temporary output last.
- `list_text`: the ffconcat text, or NULL. It goes to the list file.
- `final_path`: a name that was free when the plan was made. `length_us`, `estimated_bytes` and `copy`.
- `sources`: the path, the size and the write time of each source at the time of the probe.

The minimal export (`vedit_export_run`, `vedit_export_start`) does these things:

1. Check the size and the write time of each source, before the start and before the move.
2. Make the temporary folder with `plat_make_dir`, and write the list file with `CREATE_NEW`.
3. Run each step. A stop kills the child and waits 2 s at most.
4. Move the output with `plat_move(..., 0)`. When the name is in use, take the next free name. The code never
   uses `PLAT_MOVE_REPLACE`.
5. Delete each temporary file by name, then remove the empty folder. The code never deletes a tree.

## Limits of version one

- One video track. Each filter applies to the whole output.
- The program keeps the first video stream and all audio streams. It drops subtitles, chapters and data streams.
- Up to 16 sources and 256 clips. The editor clipboard holds one clip.
- The timeline shows frames for the clips of the source under the playhead only (`thumbs` holds one file).
- The length in the timeline is the source time. It does not show the change of the speed filter.
- The preview has no frame step. Left and Right do an exact seek of one frame, or a snap to a keyframe.
- The bundled LGPL ffmpeg has no libx264, so Encode uses the next encoder in the list (see HANDOFF.md).
- The bundled LGPL ffmpeg has no `eq` filter (it is GPL only). The color filters use `lutyuv` for the brightness
  and the contrast of the luma, and `hue=s=` for the saturation. A comma in the `lutyuv` text is `\,`.
- In the Liquid look, the `:` address bar is hidden while the workspace shows. Use Ctrl+K there.

## What the export task must do

The next item of TASKS.md is the background export. It keeps the plan interface and replaces `export.c`.

1. **Job.** Run the export as a job of the transfer panel, not as a sheet that blocks. Keep the editor usable.
2. **Progress.** Read `out_time_us=` lines from the stdout of each step (`-progress pipe:1`). Sum the finished
   steps and the part of the step that runs. Divide by the sum of `length_us` of all steps.
3. **Cancel.** Stop the child, wait for it, and delete the temporary files by name. A cancel leaves no file.
4. **Cleanup after a crash.** `PLAT_PROC_KILL_ON_CLOSE` ends ffmpeg when Conqueror dies, but the
   `.conqueror-edit-<guid>` folder stays. At the next start, find these folders and remove them. Remove the
   files by name, and never delete a tree. Record each folder in the journal when the job starts.
5. **Replace.** An output that replaces a file must go through the file-operation journal. The minimal export
   never replaces a file. A Replace option needs the journal, the checks of the move, and an undo.
6. **Checks.** Keep the check of the size and the write time of each source, and the rule that no command has a
   source as its output.
