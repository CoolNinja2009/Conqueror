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
| `src/vedit/enc.c` | The table of the video encoders and the choice of the encoders for an export. |
| `src/vedit/run.c`, `probe.c`, `export.c` | Child processes, the probe, the keyframe scan and the export engine. |
| `src/vedit/graph.c` | The filter graph of an edit that has more than cuts. |
| `src/vedit/measure.c` | Frames, sound peaks, loudness, and the pixels of titles and pictures for the window. |
| `src/vedit/project.c` | The project file. |
| `src/ui_vedit.c`, `src/ui_vedit.h` | The workspace: state, commands, keys, play, tools. The header is private to `ui_vedit*.c`. |
| `src/ui_vedit_timeline.c` | The timeline: drags, selection, snap, frames, sound waves, markers. |
| `src/ui_vedit_panel.c` | The values of the selected clips, title, picture or music. |
| `src/ui_vedit_sheets.c` | The sheets Export, Stop and Close. |
| `src/ui_vedit_project.c` | Save, the copy for recovery, and the file dialogs. |
| `src/ui_vedit_media.c` | The workers that read frames, sound and titles for the window. |
| `src/ui_vedit_preview.c` | The mpv decks: two for video and one for music. |
| `src/ui_vedit_export.c` | The export queue. |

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
- Each clip has its own filters: speed, crop, rotate, flip, brightness, contrast, saturation, gain, mute, fades, reverse,
  less shake and the correction of its loudness.
- The timeline shows the time of the output. A speed of 2 makes a clip half as long, and a cross-fade makes two clips overlap.
- The list also holds up to 32 titles and pictures, one music track and up to 64 markers. Undo includes all of them.
- The clipboard of the editor holds the selected clips. It is not the Windows clipboard.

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

The export engine (`vedit_export_run`, `vedit_export_start`) is in the section "The export".

## Project files

- A project is a UTF-8 text file with the extension `.cqedit`. The header comment of `src/vedit/project.c` has the format.
- The project has the paths of the videos, not the videos. It also has the path from its own folder, so that a folder
  with the project and its videos can move.
- A save never replaces a file that is not a project.
- A project can come from another person. A path on a server opens only when the user opened a file of that server before,
  or when the project is on the same server. The setting `edit.servers` has these names. Windows would else sign in to an
  unknown server. For another path, the editor looks for the file next to the project.
- When a video is shorter than before, its clips become shorter or go. The editor tells the number of clips.
- The editor writes a copy 2 seconds after a change to `video-edits` in the state folder. A lock file tells that a
  window uses the copy. At the next start of the editor, a copy without a lock is offered with Restore.
- Conqueror removes the copy after a save or "Don't save". It removes copies that are older than 60 days.

## The composed graph

An edit with only cuts uses the stream copy or the encode of one source. Each other edit uses `src/vedit/graph.c`:

1. Each clip gets its filters, the size of the output and a fixed count of frames and samples.
2. `concat`, `xfade` and `acrossfade` join the clips. "Through black" is a fade out and a fade in.
3. `drawtext` and `overlay` put the titles and the pictures on top. The text of a title goes through a file and never
   into the graph, so no character of the user can change the graph.
4. `sidechaincompress` makes the music quieter while the video has sound, and `amix` adds it.

A reversed clip needs all its frames in memory. Thus the export first writes it in short parts, from the last part to the first.

The bundled ffmpeg has no `vidstab`, so "Less shake" uses `deshake`. `loudnorm` changes the sound over time, so
"Same loudness" measures each clip with `ebur128` and uses one gain to get to -16 LUFS.

`vedit_caps` reads the list of filters one time. When a filter is missing, the window
hides its button or gives the reason, and the plan of the export fails before a file is made.

## The window

- Two mpv decks show the video. The second deck gets the next clip before a joint and draws the cross-fade.
- The titles in the preview are pixels that ffmpeg made with the filter of the export, so they look the same.
- The music plays in a third deck. The window calculates the lower volume from the sound peaks. This is near to the export,
  but not equal.
- mpv runs without `deshake` while the preview is paused, because one frame has no frame before it.
- `python tools/test_video_editor.py <build folder> [name]` tests the window hidden, with videos that it makes. The scripts
  are in `tests/bare/edit/`.

## Limits

- One export can have about 100 to 200 clips, because Windows limits the length of a command line. The plan refuses more.
- One video track, up to 16 sources, 256 clips and one music track.
- A stream copy keeps all audio streams, and the subtitles and chapters that the new file can hold. An
  encode of one video also keeps all audio streams that ffmpeg can decode, and each gets the cuts, the speed, the gain and
  the fades. An edit that needs a mix or more than one video (`graph.c`, or a join of different videos) has one sound, from the
  first audio stream of each video. An export with a file size keeps only the first audio stream when all of them need more than
  a quarter of that size.
- A video with pixels that are not square gets square pixels first (`vedit_square_filter`): the width is the stored width times
  the sample aspect ratio. The preview, the crop and the encode use this size. A stream copy does not change the pixels.
- The editor has no automatic subtitles, no green screen and no change of a value over time.
- The bundled LGPL ffmpeg has no libx264 and no libx265. On the processor, H.264 uses OpenH264 or Media Foundation,
  HEVC has no encoder, and AV1 uses SVT-AV1, libaom or rav1e. See "Hardware export".
- The bundled LGPL ffmpeg has no `eq` filter (it is GPL only). The color filters use `lutyuv` for the brightness
  and the contrast of the luma, and `hue=s=` for the saturation. A comma in the `lutyuv` text is `\,`.
- In the Liquid look, the `:` address bar is hidden while the workspace shows. Use Ctrl+K or Ctrl+L there.

## The export

The export is a background job. The editor stays usable while it runs. Files: `src/vedit/export.c` (the
engine), `src/vedit/journal.c` (the journal and the recovery), `src/ui_vedit_export.c` (the queue, the strip and
the panel card). The words for the user are in `docs/notes/m13-wording.md`, section "Export".

### The queue

- One export runs at a time. Up to 8 exports wait. Each waiting export holds its own copy of the plan, so the user
  can change the edit, close it or open another video.
- Export closes the sheet at once. The editor strip shows the percent, the speed and the time left. The card in the
  transfer panel shows the same. A finished or failed export keeps a card with a Close button.
- `:edit stop` stops the export that runs. `:edit stop all` also removes the waiting exports. The Stop buttons in
  the strip and in the panel call the same command.
- The ffmpeg process runs at low priority, so the window stays smooth.

### The sequence

`vedit_export_run` does these steps:

1. Refuse a plan where a step writes outside the temporary folder, or writes to a source.
2. Check the size and the write time of each source, and the free space of the target volume.
3. Write the journal `vedit-<GUID>.job` in `<state folder>\video-exports`, and keep it open with read sharing only.
4. Make the hidden folder `.conqueror-edit-<GUID>` in the target folder. The call fails when the name is there.
5. Run each step. The progress comes from the `-progress pipe:1` lines of ffmpeg.
6. Check the output (see "The check").
7. Flush the output, check the sources again, and move the output to the final name with no replace. When the
   name is taken, use the next free "(edited N)" name.
8. Delete each temporary file by name, remove the empty folder, and delete the journal.

A failure or a stop deletes the temporary files and the journal. Nothing else changes. A stop kills the whole
process tree of ffmpeg, with the job object, or with a walk of the child processes. A stop takes less than 3 s.

### The journal and the recovery

The journal has four states: writing, publishing, replacing and replaced. At each start, `ui_vedit_init` runs
`vedit_recover` on a thread. No export starts before it ends. The recovery does this:

- It skips a journal that a running Conqueror holds open.
- It refuses a journal with bad data (a relative path, a folder name that is not `.conqueror-edit-<GUID>`, a file
  name that the export does not make, or a folder that is a link). It keeps the journal and touches nothing.
- State writing: it deletes the listed files and removes the empty folder.
- State publishing: it moves the output to the final name, or to a free name. It never replaces a file.
- States replacing and replaced: it moves the output to the path of the original when this name is free. Else it
  uses a free "(edited)" name. The original stays in the Recycle Bin.
- It never deletes a folder tree. It shows the toast "Conqueror removed the temporary files of an export that was
  cut off." when it did work.

### Replace and Undo

Replace is a choice in the export sheet. It is available when all clips come from one video, the output has the
extension of that video, and the target is the folder of that video. The sheet shows the reason when it is not.

1. The journal goes to state replacing. The export waits in the state READY_TO_REPLACE.
2. The UI lets go of the original: the preview, the thumbnails and the keyframe scan close the file. It waits
   0.5 s, then the export continues.
3. The export checks the original again, then sends it to the Recycle Bin with `ops_delete`. It writes the path in
   the Recycle Bin to the journal.
4. The export moves the new video to the path of the original, with no replace.

If a step fails, for example because another program holds the original open, the original stays and the new
video gets the free "(edited)" name. The result text tells this.

The toast has an Undo button. Undo gives the new video a free "(edited)" name, then restores the original from the
Recycle Bin with `plat_recycle_restore`. If the restore fails, the new video gets its name back. Undo never deletes
the new video. The Undo steps are not kept after a restart: then the user restores the original from the Recycle
Bin.

### The check

Before the move, `ffprobe` opens the temporary output. The check passes when ffprobe ends with code 0, the output
has a video stream (and an audio stream when the plan has sound), and the duration is near the length of the plan.
The tolerance is the larger of 500 ms and 2 percent, plus 100 ms for each clip. A failed check is a failed
export, and no file stays.

### Limits

- The ffmpeg error text in the card is the last line of stderr that tells the cause. `vedit_ffmpeg_reason` skips
  the general lines at the end, for example "Conversion failed!", and removes the "[name @ address]" prefix.
- A full disk is tested with a fault switch and with a fake ffmpeg (`tests/vedit_fake_ffmpeg.c`). A real full disk
  is not tested.
- The estimate of the time left starts after 1.5 s. The estimate of a copy export is not good, because a copy step
  is very fast.
- The Undo steps of Replace are kept in memory only.
- The editor strip shows the progress while the workspace shows. The card in the transfer panel shows only when
  the workspace is closed, so the card does not cover the editor buttons.
- A close of the window with an export that runs shows "Stop the export?". "Stop and close" stops the export. When
  the edit has changes, the question "Close the video editor?" follows.

## Hardware export

An Encode export uses the graphics card when it can. Files: `src/vedit/enc.c` (the table and the choice),
`src/vedit/probe.c` (the test encodes), `src/vedit/plan.c` (the command lines), `src/vedit/export.c` (the
fallback).

### The formats and the encoders

The export sheet has the choice "Format": H.264, HEVC or AV1. The choice "Encoder" is "Graphics card" or
"Processor". The table in `enc.c` gives the order of the encoders for each format:

| Format | Graphics card (in this order) | Processor (in this order) |
|---|---|---|
| H.264 | `h264_nvenc`, `h264_qsv`, `h264_amf`, `h264_d3d12va`, `h264_mf` (hardware) | `libx264`, `libopenh264`, `h264_mf`, `mpeg4` |
| HEVC | `hevc_nvenc`, `hevc_qsv`, `hevc_amf`, `hevc_d3d12va`, `hevc_mf` (hardware) | `libx265` |
| AV1 | `av1_nvenc`, `av1_qsv`, `av1_amf`, `av1_d3d12va`, `av1_mf` (hardware) | `libsvtav1`, `libaom-av1`, `librav1e` |

A processor encoder is a choice only when `ffmpeg -encoders` lists it. When a format has no encoder, the sheet
disables the format chip and selects H.264.

### The test encodes

The list of `ffmpeg -encoders` does not tell if a hardware encoder works on this PC. So, when the workspace opens
for the first time, `vedit_hw_start` starts a thread that does a test encode with each listed hardware encoder:

- The input is 10 frames of `testsrc2` at 640x360. The output goes to the `null` muxer. No file is written.
- Four tests run at the same time, at low priority. Each test has a limit of 15 s.
- The Direct3D 12 encoders need a device. The test tries the default adapter, then the adapters 1, 2 and 3. The
  first adapter that works is kept in `caps.d3d12_adapter`.
- A last test decodes with `-init_hw_device d3d11va`. When it works, `caps.hwdec` is true.

The results are kept until Conqueror closes. While the tests run, the sheet shows "Conqueror tests the graphics
card." and an export uses the processor encoders. On a PC with an NVIDIA and an AMD card, the tests take about 2.6 s.

### The plan and the fallback

`build_encode` puts up to 3 hardware encoders that passed the test, then up to 2 processor encoders, into a chain.
The first encoder is the step. The other encoders are in `step->alt`, with the same output name. The estimate of
the size uses the first encoder.

When the step fails, the export deletes the output of the step and runs the next encoder in the chain. The
result has `enc` (the encoder that made the video) and `failed_enc` (the first encoder that failed). The toast
then says which encoder failed. A full disk, a folder error and a stop do not go to the next encoder.

The rate of the video: HEVC uses 70 percent of the H.264 rate, and AV1 uses 60 percent. A hardware encoder uses a
variable rate with a peak of 1.5 times the rate (the size preset uses the rate as the peak) and a keyframe each
5 s. HEVC gets the tag `hvc1`, so that more players open the file.

### The decode on the graphics card

When `caps.hwdec` is true and the user did not select "Processor", the plan adds `-hwaccel d3d11va` for sources
in HEVC, AV1 or VP9, and for H.264 sources of 3840x2160 or more. ffmpeg decodes on the processor when the
graphics card cannot decode the source.

### Limits of the hardware export

- The test encodes ran on one PC (NVIDIA RTX 5070 and AMD Radeon). Quick Sync is not tested, because this PC has
  no Intel graphics. The Media Foundation hardware encoders failed the test on this PC, and AV1 on AMF and Direct3D
  12 also failed.
- The Direct3D 12 encoders work only on the adapter that the test found. A PC with a new graphics card gets the
  new adapter at the next start.
- `force` in `VeditOptions` uses one encoder with no chain. Only the tests use it.
