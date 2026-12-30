# Video editor wording (milestone 13)

Use these strings in Normal and Liquid. Replace `{n}`, `{i}`, `{length}`, `{position}`, `{time}`, `{percent}`,
`{name}`, `{folder}`, `{size}`, `{lo}` and `{hi}` with the value shown in the interface. Sentence case, plain
words, no exclamation marks. Section 2.10 of `docs/plans/m13-video-edit.md` is the source of the first table. Use
each string exactly as it is written here.

The rules for all areas are in `docs/notes/product-voice.md`.

Times show as `m:ss.d` (for example `1:05.3`), and as `h:mm:ss.d` for one hour or more.

## Plan strings

| Where | Text |
| --- | --- |
| Tab | `Video editor` |
| Header | `Add clip` · `Filters` · `Export…` · `Close` |
| Header state | `{n} clips  ·  {length}` |
| Tools | `Split` · `Set start` · `Set end` · `Cut` · `Copy` · `Paste` · `Delete` · `Undo` · `Redo` |
| Switch | `Cut on keyframes` |
| Switch, tooltip | `On: each cut moves to a keyframe, and the export can copy the video with no quality loss. Off: each cut stays on the frame that you chose, and the export encodes the video again.` |
| Scan state | `Reading the keyframes: {percent}%` |
| Load state | `Reading the video…` |
| No ffmpeg, title | `Can't find ffmpeg.` |
| No ffmpeg, body | `Put ffmpeg.exe and ffprobe.exe next to Conqueror.exe or in a folder on PATH, then use :edit again.` |
| No video stream | `This file has no video.` |
| Probe failed | `Couldn't read this video.` |
| In an archive | `You can't edit a video in an archive. Extract it first.` |
| No libmpv | `Install Conqueror Player to see the video here.` |
| Source changed | `The video changed on disk. Open it again with :edit.` |
| No edit open | `Open a video with :edit first.` |
| No clip selected | `Select a clip first.` |
| Empty clipboard | `The editor has no clip to paste.` |
| Playhead at an edge | `The playhead is at the edge of the clip.` |
| Keys not read yet | `The keyframes are still loading. Try again in a moment.` |
| Filter panel | `Crop`: `Width`, `Height`, `Left`, `Top` · `Rotate`: `0°`, `90°`, `180°`, `270°` · `Speed` · `Color`: `Brightness`, `Contrast`, `Saturation` · `Sound`: `Gain`, `Fade in`, `Fade out` · `Reset filters` |
| Filter panel, note | `The preview shows the crop, the rotation, the color and the speed.` |
| Export sheet, title | `Export video` |
| Export sheet, how | `Copy (no quality loss)` · `Encode again` |
| Copy off: filters | `Copy isn't available because the filters change the picture or the sound.` |
| Copy off: cut | `Copy isn't available because a cut isn't on a keyframe.` |
| Copy off: formats | `Copy isn't available because the clips have different formats.` |
| Copy off: scan | `Copy isn't available because Conqueror is still reading the keyframes.` |
| Presets | `High quality` · `Balanced` · `Small file` · `Fit a size` |
| Fields | `Size (MB)` · `Name` · `Folder: {folder}` · `About {size}` |
| Sheet, note | `The original file doesn't change.` |
| Sheet, buttons | `Export` · `Cancel` · `Stop` |
| While it runs | `Conqueror writes the video.` |
| Done | `Saved {name}.` with the action `Show in folder` |
| Failed | `The export failed. No file was made.` |
| Stopped | `The export stopped. No file was made.` |
| Close sheet | `Save the edit?` · `A project keeps your cuts, titles and music, so you can go on later. The video files don't change.` · `Save` · `Don't save` · `Keep editing` |

## Other strings

These strings are not in the plan. The UI code uses them for states that the plan does not name.

| Where | Text |
| --- | --- |
| Empty workspace | `Select a video and choose "Edit video", or enter :edit and a file name.` |
| Header state, one clip | `1 clip  ·  {length}` |
| Transport | `Play` · `Pause` |
| No memory | `There isn't enough memory.` |
| Transport, time | `{position} / {length}` |
| Timeline, name for screen readers | `Timeline` with the value `{position} of {length}` |
| Timeline, help for screen readers | `Left and Right move the playhead. S splits the clip.` |
| Other names for screen readers | `Video editor` (the pane and the header) · `Video editor tools` · `Preview` · `Filters` · `How` · `Quality` · `Close the message` |
| Clip, name for screen readers | `Clip {i} of {n}, {name}, starts at {time}, {length}` |
| Clip under the playhead has no frames | the file name of the clip, on a flat fill |
| Too many clips | `The timeline has 256 clips at most.` |
| Too many videos | `The editor opens 16 videos at most.` |
| Timeline empty | `The timeline has no clip.` |
| Value out of range | `Enter a value from {lo} to {hi}.` |
| Crop outside the picture | `The crop must be inside the picture.` |
| Crop with missing numbers | `Enter the width, height, left and top.` |
| Color with missing numbers | `Enter the brightness, contrast and saturation.` |
| Folder for `:edit add` is not a file | `Name a video to add it.` |
| A video that is not there | `Can't find "{name}".` |
| Export, failure detail | `The export failed. No file was made.` and, under it, the English reason from the export |
| Export sheet, a name with a bad character | `A name can't have these characters: \ / : * ? " < > \|` |

## Projects, titles and music

| Where | Text |
| --- | --- |
| Header state | `{n} clips  ·  {length}  ·  Not saved` |
| Tools | `Title` · `Picture` · `Music` · `Marker` · `Save frame` |
| Panel, no clip selected | `All clips` |
| Panel, clip | `Speed` · `Transition to the next clip` · `Transition from the clip before` · `Fades` · `Sound` · `Crop` · `Rotate and flip` · `Color` · `Motion` |
| Transition | `None` · `Cross-fade` · `Through black` · `Seconds` |
| Sound | `Gain (dB)` · `Mute` · `Same loudness` · `This clip: {gain} dB` |
| Flip | `Left and right` · `Top and bottom` |
| Title | `Letters` · `Dark box` · `Fade` · `Size and place` · `Or drag it in the preview.` |
| Music | `Quieter under speech` · `Repeat to the end` · `Skip of the song (s)` · `Other music…` |
| Export sheet, what | `Video` · `Sound only` · `GIF` · `Picture` |
| Export sheet, size and rate | `Size` · `Frames/s` · `As the video` |

## Export

Section 2.10 of `docs/plans/m13-export.md` is the source of the first table. Replace `{done}`, `{total}` and `{left}`
with times, `{speed}` with a number, and `{ext}` with an extension with its dot. Replace `{encoder}` with the name of
an encoder and its device, for example `NVIDIA NVENC (graphics card)`. Replace `{next}` and `{failed}` with the
name of an encoder only, for example `AMD AMF`. Do not show the `{left}` part
while the time left is not known. Do not show the `{speed}` part while ffmpeg did not tell the speed.

| Where | Text |
| --- | --- |
| Panel, title | `Exporting "{name}"` |
| Panel and strip, line | `{done} of {total} · {speed}× ·  About {left} left` |
| Panel, start | `Starting the export…` |
| Panel, check | `Checking the new video…` |
| Panel, queue | `1 more export is waiting.` · `{n} more exports are waiting.` |
| Strip | `Export: {percent}%` |
| Buttons | `Stop` · `Stopping` |
| Queued | `The export started.` · `The export starts after {n} other exports.` |
| Queue full | `Eight exports are waiting. Wait for one to finish.` |
| No export | `No export is running.` |
| Where | `Save as a new file` · `Replace the original` |
| Replace, note | `The original goes to the Recycle Bin. Undo puts it back.` |
| Replace off: clips | `Replace isn't available because the clips come from more than one video.` |
| Replace off: format | `Replace isn't available because Encode again makes an MP4 file, and the original isn't MP4.` |
| Extension changed | `The name ends in {ext}, because the video format needs it.` |
| Replaced | `Replaced {name}. The original is in the Recycle Bin.` with the action `Undo` |
| Replaced, no bin | `Replaced {name}. The original was too large for the Recycle Bin, so it was deleted permanently.` |
| Replace fell back | `Couldn't move the original to the Recycle Bin. The new video is saved as {name}.` |
| Undo of Replace | `The original "{name}" is back. The new video is now "{new}".` |
| Undo of Replace failed | `Couldn't restore the original because the name "{name}" is taken.` |
| No space | `The export failed. The disk doesn't have enough free space. No file was made.` |
| Folder | `The export failed. Couldn't write to this folder. No file was made.` |
| Check failed | `The export failed. The new video didn't pass the check. No file was made.` |
| ffmpeg killed | `The export failed. ffmpeg stopped. No file was made.` |
| Temporary file kept | `The export stopped. Conqueror removes a temporary file at the next start.` |
| Recovery, cleaned | `Removed the temporary files of an interrupted export.` |
| Recovery, finished | `Finished an interrupted export: {name}.` |
| Close sheet | `Stop the export?` · `An export is running. If you close the window, it stops and no file is made.` · `Stop and close` · `Keep exporting` |
| Sheet, format | `Format`: `H.264` · `HEVC` · `AV1` |
| Sheet, encoder | `Encoder`: `Graphics card` · `Processor` |
| Format off, processor | `The processor has no encoder for this format.` |
| Format off | `This PC has no encoder for this format.` |
| Graphics card off, tests run | `Testing the graphics card…` |
| Graphics card off | `This PC has no graphics card that can encode this format.` |
| Sheet, encoder line | `Encoder: {encoder}.` · `Encoder: {encoder}. If it fails, {next} takes over.` · `Encoder: {encoder}. Testing the graphics card…` |
| Export while the tests run | `The graphics card test is still running. Try again in a moment.` |
| No encoder for a format | `This PC has no encoder for {format}.` |
| Panel, encoder | `Encoder: {encoder}` |
| Done, after a fallback | `Saved {name}. {failed} failed, so {encoder} made the video.` (here `{encoder}` has no device) |

### Other export strings

These strings are not in the plan. The export engine (`src/vedit/export.c`) and the UI use them for states that the
plan does not name.

| Where | Text |
| --- | --- |
| Queued, one before it | `The export starts after 1 other export.` |
| Panel, a failed export | the text of the failure, and the button `Close` |
| Panel, name for screen readers | `Video export` |
| Strip, name for screen readers | `Video export` |
| No recovery file | `The export failed. Couldn't write the recovery file. No file was made.` |
| ffmpeg made no output | `The export failed. No file was made. ffmpeg made no output.` |
| ffmpeg did not start | `The export failed. No file was made. ffmpeg didn't start.` |
| ffmpeg error | `The export failed. No file was made. ffmpeg: {line}` (`{line}`: the last line of ffmpeg that tells the cause) |
| No temporary folder | `The export failed. Couldn't create a temporary folder next to the new video.` |
| No list of parts | `The export failed. Couldn't write the list of parts.` |
| Move failed | `The export failed. Couldn't move the new video to its folder.` |
| No free name | `The export failed. No free name was found.` |
| Replace, the move failed | `Couldn't move the new video to the path of the original. The new video is saved as {name}.` (rare: the original is in the Recycle Bin, but the move of the new video failed) |
| Replace, no name, the original put back | the failure text, then ` The original is back at its path.` |
| Replace, no name, the original in the bin | the failure text, then ` The original is in the Recycle Bin. The new video stays in the hidden folder {folder}. Conqueror moves it to its folder at the next start.` |
| Replace, no name, the original deleted | the failure text, then ` The original was too large for the Recycle Bin, and it was deleted. The new video stays in the hidden folder {folder}. Conqueror moves it to its folder at the next start.` |
| A temporary file stays after a failure | the failure text, then ` Conqueror removes a temporary file at the next start.` |
| Undo of Replace, not in the bin | `Couldn't restore the original because it's no longer in the Recycle Bin.` |
| Undo of Replace, other error | `Couldn't restore the original (error {code}).` |
| Undo of Replace, the new video changed | `"{name}" has been moved or changed since, so the change wasn't undone.` |
| Undo of Replace, the new video stays at the other name | the failure text, then ` The new video is now "{new}".` |
