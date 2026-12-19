# Video editor wording (milestone 13)

Use these strings in Normal and Liquid. Replace `{n}`, `{i}`, `{length}`, `{position}`, `{time}`, `{percent}`,
`{name}`, `{folder}`, `{size}`, `{lo}` and `{hi}` with the value shown in the interface. Sentence case, plain
words, no exclamation marks. Section 2.10 of `docs/plans/m13-video-edit.md` is the source of the first table. Use
each string exactly as it is written here.

Times show as `m:ss.d` (for example `1:05.3`), and as `h:mm:ss.d` for one hour or more.

## Plan strings

| Where | Text |
| --- | --- |
| Tab | `Video editor` |
| Header | `Add clip` · `Filters` · `Export…` · `Close` |
| Header state | `{n} clips · {length}` |
| Tools | `Split` · `Set start` · `Set end` · `Cut` · `Copy` · `Paste` · `Delete` · `Undo` · `Redo` |
| Switch | `Cut on keyframes` |
| Switch, tooltip | `On: each cut moves to a keyframe, and the export can copy the video with no quality loss. Off: each cut stays on the frame that you chose, and the export encodes the video again.` |
| Scan state | `Conqueror reads the keyframes: {percent}%` |
| Load state | `Conqueror reads the video.` |
| No ffmpeg, title | `Conqueror did not find ffmpeg.` |
| No ffmpeg, body | `Put ffmpeg.exe and ffprobe.exe next to Conqueror.exe or in a folder on PATH. Then use :edit again.` |
| No video stream | `This file has no video.` |
| Probe failed | `Conqueror could not read this video.` |
| In an archive | `You can not edit a video in an archive. Extract it first.` |
| No libmpv | `Install Conqueror Player to see the video here.` |
| Source changed | `The video changed on disk. Open it again with :edit.` |
| No edit open | `Open a video with :edit first.` |
| No clip selected | `Select a clip first.` |
| Empty clipboard | `The editor has no clip to paste.` |
| Playhead at an edge | `The playhead is at the edge of the clip.` |
| Keys not read yet | `Conqueror still reads the keyframes. Try again in a moment.` |
| Filter panel | `Crop`: `Width`, `Height`, `Left`, `Top` · `Rotate`: `0°`, `90°`, `180°`, `270°` · `Speed` · `Color`: `Brightness`, `Contrast`, `Saturation` · `Sound`: `Gain`, `Fade in`, `Fade out` · `Reset filters` |
| Filter panel, note | `The preview shows the crop, the rotation, the color and the speed.` |
| Export sheet, title | `Export video` |
| Export sheet, how | `Copy (no quality loss)` · `Encode again` |
| Copy off: filters | `Copy is not available: the filters change the picture or the sound.` |
| Copy off: cut | `Copy is not available: a cut is not on a keyframe.` |
| Copy off: formats | `Copy is not available: the clips have different formats.` |
| Copy off: scan | `Copy is not available: Conqueror still reads the keyframes.` |
| Presets | `High quality` · `Balanced` · `Small file` · `Fit a size` |
| Fields | `Size (MB)` · `Name` · `Folder: {folder}` · `About {size}` |
| Sheet, note | `The original file does not change.` |
| Sheet, buttons | `Export` · `Cancel` · `Stop` |
| While it runs | `Conqueror writes the video.` |
| Done | `Saved {name}.` with the action `Show in folder` |
| Failed | `The export failed. No file was made.` |
| Stopped | `The export stopped. No file was made.` |
| Close sheet | `Close the video editor?` · `The edit is not saved. The video files do not change.` · `Close editor` · `Keep editing` |

## Other strings

These strings are not in the plan. The UI code uses them for states that the plan does not name.

| Where | Text |
| --- | --- |
| Empty workspace | `Select a video and choose "Edit video", or type :edit and a file name.` |
| Header state, one clip | `1 clip · {length}` |
| Transport | `Play` · `Pause` |
| No memory | `Conqueror is out of memory.` |
| Transport, time | `{position} / {length}` |
| Timeline, name for screen readers | `Timeline` with the value `{position} of {length}` |
| Timeline, help for screen readers | `Left and Right move the playhead. S splits the clip.` |
| Other names for screen readers | `Video editor` (the pane and the header) · `Video editor tools` · `Preview` · `Filters` · `How` · `Quality` · `Close the message` |
| Clip, name for screen readers | `Clip {i} of {n}, {name}, starts at {time}, {length}` |
| Clip under the playhead has no frames | the file name of the clip, on a flat fill |
| Too many clips | `The timeline has 256 clips at most.` |
| Too many videos | `The editor opens 16 videos at most.` |
| Timeline empty | `The timeline has no clip.` |
| Value out of range | `Type a value from {lo} to {hi}.` |
| Crop outside the picture | `The crop must be inside the picture.` |
| Crop with missing numbers | `Type the width, the height, the left and the top.` |
| Color with missing numbers | `Type the brightness, the contrast and the saturation.` |
| Folder for `:edit add` is not a file | `Name a video to add it.` |
| A video that is not there | `"{name}" is not there.` |
| Export, failure detail | `The export failed. No file was made.` and, under it, the English reason from the export |
| Export sheet, a name with a bad character | `A name can not have these characters: \ / : * ? " < > \|` |

## Export

Section 2.10 of `docs/plans/m13-export.md` is the source of the first table. Replace `{done}`, `{total}` and `{left}`
with times, `{speed}` with a number, and `{ext}` with an extension with its dot. Replace `{encoder}` with the name of
an encoder and its device, for example `NVIDIA NVENC (graphics card)`. Replace `{next}` and `{failed}` with the
name of an encoder only, for example `AMD AMF`. Do not show the `{left}` part
while the time left is not known. Do not show the `{speed}` part while ffmpeg did not tell the speed.

| Where | Text |
| --- | --- |
| Panel, title | `Exporting "{name}"` |
| Panel and strip, line | `{done} of {total} · {speed}× · About {left} left` |
| Panel, start | `Conqueror starts the export.` |
| Panel, check | `Conqueror checks the new video.` |
| Panel, queue | `1 more export waits.` · `{n} more exports wait.` |
| Strip | `Export: {percent}%` |
| Buttons | `Stop` · `Stopping` |
| Queued | `The export started.` · `The export waits for {n} other exports.` |
| Queue full | `Eight exports wait. Wait for one to end.` |
| No export | `No export runs.` |
| Where | `Save as a new file` · `Replace the original` |
| Replace, note | `The original goes to the Recycle Bin. Undo puts it back.` |
| Replace off: clips | `Replace is not available: the clips come from more than one video.` |
| Replace off: format | `Replace is not available: Encode again makes an MP4 file, and the original is not MP4.` |
| Extension changed | `The name ends in {ext}, because the video format needs it.` |
| Replaced | `Replaced {name}. The original is in the Recycle Bin.` with the action `Undo` |
| Replaced, no bin | `Replaced {name}. The original was too large for the Recycle Bin, and it was deleted.` |
| Replace fell back | `Conqueror could not put the original in the Recycle Bin. The new video is saved as {name}.` |
| Undo of Replace | `The original "{name}" is back. The new video is now "{new}".` |
| Undo of Replace failed | `Conqueror could not put the original back: "{name}" is taken now.` |
| No space | `The export failed. The disk does not have enough free space. No file was made.` |
| Folder | `The export failed. Conqueror can not write to this folder. No file was made.` |
| Check failed | `The export failed. The new video did not pass the check. No file was made.` |
| ffmpeg killed | `The export failed. ffmpeg stopped. No file was made.` |
| Temporary file kept | `The export stopped. Conqueror removes a temporary file at the next start.` |
| Recovery, cleaned | `Conqueror removed the temporary files of an export that was cut off.` |
| Recovery, finished | `Conqueror finished an export that was cut off: {name}.` |
| Close sheet | `Stop the export?` · `An export runs. When you close the window, the export stops and no file is made.` · `Stop and close` · `Keep exporting` |
| Sheet, format | `Format`: `H.264` · `HEVC` · `AV1` |
| Sheet, encoder | `Encoder`: `Graphics card` · `Processor` |
| Format off, processor | `The processor has no encoder for this format.` |
| Format off | `This PC has no encoder for this format.` |
| Graphics card off, tests run | `Conqueror tests the graphics card.` |
| Graphics card off | `This PC has no graphics card that can encode this format.` |
| Sheet, encoder line | `Encoder: {encoder}.` · `Encoder: {encoder}. If it fails, Conqueror uses {next}.` · `Encoder: {encoder}. Conqueror tests the graphics card.` |
| Export while the tests run | `Conqueror tests the graphics card. Try again in a moment.` |
| No encoder for a format | `This PC has no encoder for {format}.` |
| Panel, encoder | `Encoder: {encoder}` |
| Done, after a fallback | `Saved {name}. {failed} failed, so {encoder} made the video.` (here `{encoder}` has no device) |

### Other export strings

These strings are not in the plan. The export engine (`src/vedit/export.c`) and the UI use them for states that the
plan does not name.

| Where | Text |
| --- | --- |
| Queued, one before it | `The export waits for 1 other export.` |
| Panel, a failed export | the text of the failure, and the button `Close` |
| Panel, name for screen readers | `Video export` |
| Strip, name for screen readers | `Video export` |
| No recovery file | `The export failed. Conqueror could not write its recovery file. No file was made.` |
| ffmpeg made no output | `The export failed. No file was made. ffmpeg made no output.` |
| ffmpeg did not start | `The export failed. No file was made. ffmpeg did not start.` |
| ffmpeg error | `The export failed. No file was made. ffmpeg: {line}` (`{line}`: the last line of ffmpeg that tells the cause) |
| No temporary folder | `The export failed. Conqueror could not make a temporary folder next to the new video.` |
| No list of parts | `The export failed. Conqueror could not write the list of parts.` |
| Move failed | `The export failed. Conqueror could not move the new video to its folder.` |
| No free name | `The export failed. No free name was found.` |
| Replace, the move failed | `Conqueror could not put the new video at the path of the original. The new video is saved as {name}.` (rare: the original is in the Recycle Bin, but the move of the new video failed) |
| Replace, no name, the original put back | the failure text, then ` The original is back at its path.` |
| Replace, no name, the original in the bin | the failure text, then ` The original is in the Recycle Bin. The new video stays in the hidden folder {folder}. Conqueror moves it to its folder at the next start.` |
| Replace, no name, the original deleted | the failure text, then ` The original was too large for the Recycle Bin, and it was deleted. The new video stays in the hidden folder {folder}. Conqueror moves it to its folder at the next start.` |
| A temporary file stays after a failure | the failure text, then ` Conqueror removes a temporary file at the next start.` |
| Undo of Replace, not in the bin | `Conqueror could not put the original back: it is not in the Recycle Bin now.` |
| Undo of Replace, other error | `Conqueror could not put the original back. Windows reported error {code}.` |
| Undo of Replace, the new video changed | `"{name}" was moved or changed since, so it was left as it is.` |
| Undo of Replace, the new video stays at the other name | the failure text, then ` The new video is now "{new}".` |
