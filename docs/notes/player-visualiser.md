# The visualiser of Conqueror Player

Conqueror Player shows a visualiser for audio-only files. The plan is `docs/plans/m4-audio-visualiser.md`. This note
records how the visualiser works and why. Step 1 of the plan wrote the sections "The samples" and "The analysis".
The other sections come with steps 2 to 4.

The core is the static library `conq_vis` (`cmake/vis.cmake`). It has three parts:

| File | Content |
| --- | --- |
| `src/play/vis_feed.c`, `vis_feed.h` | The sample reader: the ring buffer, the worker thread, the source interface, the ffmpeg source. |
| `src/play/vis_dsp.c`, `vis_dsp.h` | The analysis: FFT, bands, smoothing, peaks, gain, bass, beat, layouts, the ASCII cell grid, the cover colours, the clock model. |
| `src/play/vis_opts.c`, `vis_opts.h` | The options and the file `player-visualiser.conf`. |

`conq_vis` links `conqueror_plat` only. It has no Bare code and no Windows headers, so the headless tests link it.
The test `vis` needs no ffmpeg. The test `vis_ffmpeg` uses the ffmpeg that `vis_find_ffmpeg` finds, and it is
skipped (exit code 77) when there is no ffmpeg.

## Export a song

1. Open a local song in Conqueror Player.
2. Choose a style and its settings in Options > Visualizer (Ctrl+,).
3. Right-click the visualiser and choose Export. Check the song and the preset.
4. Choose 720p at 30 fps, 1080p at 30 or 60 fps, or 1440p at 60 fps.
   Vertical is 1080 by 1920 at 60 fps, for a phone. It uses the picture for a tall window.
5. Choose a new file name. Keep the player open until the export ends.

The MP4 has H.264 video and AAC sound. It starts at the start of the selected audio track at normal speed.
The player controls, the queue, the volume and the equalizer have no effect on the video.
Export keeps the settings at the time the menu opens. A later change applies to the next export.
For Phonk, the menu shows the actual preset even when each song has its own preset.

The player tests GPU encoding at the chosen resolution, frame rate and bitrate. It uses the first working
H.264 encoder in this order — NVIDIA NVENC, Intel Quick Sync, AMD AMF, Direct3D 12, Media Foundation
hardware and VAAPI. The progress display names the encoder. If none works, the player uses the CPU.
If the hardware encoder fails during export, the player discards the partial video and retries once on the
CPU from the start with the same settings.

Measured on a 6 s synthetic clip (`Phonk · Neon`, 360 frames, NVIDIA GeForce RTX 5070, driver 621.14, two runs each in opposite orders):
- 1080p at 60 fps: CPU (`libopenh264`) avg 7.45 s (7.57 s, 7.32 s), NVENC (`h264_nvenc`) avg 3.61 s (3.62 s, 3.61 s) — 2.06× faster.
- 1440p at 60 fps: CPU (`libopenh264`) avg 12.69 s (11.93 s, 13.44 s), NVENC (`h264_nvenc`) avg 4.97 s (5.02 s, 4.91 s) — 2.55× faster.

`vis_export.c` starts a hidden copy of the player with two private file handles. The request holds the song, the stream,
the settings, the cover pixels and the background paths. The helper reads it, empties it and reports progress there.
It waits for the samples of each frame, including the wide window of Phonk. The end of the samples decides the last frame.
The helper sends the picture from Bare to ffmpeg. The encoder writes to the second handle in the destination folder.
The player renames that file only after success, without replacement. Cancel export and a close of the player cancel the job.

## The samples

### The method

libmpv gives no audio callback. Thus the visualiser decodes the file a second time with the bundled ffmpeg:

1. A worker thread starts `ffmpeg.exe` with no window, below normal priority, and in a job object that ends it
   with the player (`PLAT_PROC_NO_WINDOW`, `PLAT_PROC_LOW_PRIORITY`, `PLAT_PROC_KILL_ON_CLOSE`,
   `PLAT_PROC_INHERIT`). The child gets three handles only (`plat_launch_helper`, as `src/vedit/run.c` does): NUL as
   standard input, a pipe of 64 KB as standard output, and NUL as standard error. Thus a pipe of another helper does
   not stay open in this child.
2. The command line is:
   `"<ffmpeg>" -nostdin -hide_banner -loglevel error -protocol_whitelist file,pipe -ss <t> -i "<file>" -map 0:<stream>
   -vn -sn -dn -ac 1 -ar 44100 -f s16le -`. A local function quotes each argument with the rules of
   `win_arg_append` (`src/util.c`). `-map 0:a:0` is used when the stream index is not known. `-ss` before `-i`
   makes ffmpeg drop the decoded samples before `t`, so the first sample is at `t`.
3. The worker reads the pipe into a ring buffer of 524,288 mono 16-bit samples (11.9 s at 44,100 Hz, 1 MB). It reads
   chunks of 4,096 samples, and only until the ring holds 6 s after the play position. Then it stops the reads.
   ffmpeg stops in its pipe write and uses no processor time.
4. Each frame, the UI thread gives the play position (`vis_feed_set_time`) and copies 2,048 samples around it
   (`vis_feed_window`). Both functions only take the lock for a copy. The UI thread never waits for ffmpeg.

One lock and one condition (`plat_sync.h`) guard the ring, the positions and the requests. The worker holds the
lock only to copy a chunk and to read the requests. It never holds the lock in `open`, `read` or `close` of the
source.

The restart rule:

- A play position in the ring, or up to 8 s after its end, needs no restart. A seek of 5 s with the arrow keys
  stays in the ring.
- A play position before the ring, or more than 8 s after its end, starts ffmpeg again at the position minus
  0.25 s.
- There is at most one start in each 150 ms. During a drag on the seek bar, the request keeps only the newest
  position.
- Each start request and each new source gets a new generation number. The worker drops a chunk of an old
  generation. A request also cancels a read that runs: the ffmpeg source kills its process, so the blocked read
  returns at once.
- After the end of the file the state is `ENDED`. The ring stays, and a window after the end is zeros. A position
  before the ring starts ffmpeg again.
- A failed open, or a failed read, gives `FAILED`. The worker tries again only after a new source
  (`vis_feed_open`) or a seek (a jump of more than 2 s), and at most one time in 150 ms. It never spins.
- `vis_feed_pause(true)` (a hidden window) stops the reads and the starts.

The end of the pipe: when ffmpeg gave no sample and its exit code is not 0, the read is a failure (`FAILED`).
Otherwise the read is the end of the file (`ENDED`). Thus a text file with the extension `.mp3` gives `FAILED`.

`vis_feed_free` cancels the source, then joins the worker for 1.5 s at most. The ffmpeg source kills its process
in `cancel`, so the join is fast. A source that does not return from a read keeps the worker. Then
`vis_feed_free` returns after 1.5 s, and the worker frees the feed itself when it ends (a reference count of 2).

`vis_find_ffmpeg` looks in this sequence: the variable `CONQUEROR_FFMPEG`, the folder of the program, its parent
folder when the folder of the program has the name `player` (the installed layout), then the absolute folders of
`PATH`. It never looks in the current folder or in the folder of the media file.

Memory is the same for a 3-minute file and a 3-hour file: 1 MB for the ring, plus the pipe buffer of 64 KB.

### Rejected methods

- `bare_sound_load`. It decodes the whole file into memory: 4 GB for a file of 3 hours.
- A hidden second libmpv with `ao=pcm`. The samples have no time stamps after a seek, so the picture cannot stay in
  step with the sound.
- WASAPI process loopback. It follows the volume and the mute of the player, it needs new COM code, and a headless
  test cannot run it.

### Limits

- The feed runs only for a local file. A network stream, `edl://`, an archive entry and a file that ffmpeg cannot
  open show the idle animation.
- An MP3 file without a seek table, and a file with wrong time stamps, can be more than 50 ms off after a seek.
  ffmpeg and mpv can seek in such a file in different ways. The tests use clean files.
- ffmpeg runs with the rights of the user, as mpv does. A hostile media file reaches the same decoders as in mpv.
  `-protocol_whitelist file,pipe` stops a playlist-like file that points to the network.

### Test results (step 1)

The test `vis` uses a made-up source: sample i has a value that tells i. The test `vis_ffmpeg` makes a WAV file of
12 s (a 1 kHz sine at -20 dB and one full-scale click at 5.000 s) and FLAC, MP3, M4A and Opus copies.

| Check | Result |
| --- | --- |
| The click from 0 and after a start at 4.2 s (WAV, FLAC, MP3, M4A, Opus, a Unicode file name) | 5.0000 s for each file (0.0 ms off) |
| A position after the end | Zeros and `ENDED` for each file |
| A text file with the extension `.mp3` | `FAILED` |
| A source of 3 hours, play position moved in large steps | The ring stays at 524,288 samples. The worker reads at most 6.011 s to 6.066 s after the play position (two runs; the limit is 6 s plus one chunk: 6.093 s). |
| `vis_feed_free` with a source whose read never returns | Returns in 1.5 s |
| A source whose open fails, 1 s of seeks | `FAILED`, 7 opens |
| 200 random seeks | The opens equal the closes |
| ffmpeg processes after the test | None of the started processes runs |

## The analysis

The FFT, the band logic and the cell logic are a port of `..\Bare\examples\ascii.c` (the owner's own code). All time
constants use `dt`, so 30 and 60 frames each second give the same result.

### The spectrum

- `vis_spectrum`: a Hann window over 2,048 samples, the radix-2 FFT of `ascii.c`, and the magnitude times
  `4 / N`. A full-scale sine on a bin reads 1.0 (the test reads 0.9995).
- `vis_band_db`: `nbands` log bands from 40 Hz to 16 kHz (1 to 320 bands), in dB, plus 3 dB for each octave above
  1 kHz (minus 3 dB for each octave below), as in `ascii.c`.
  - A band that is one bin wide or wider takes the largest bin whose centre is in the band. (`ascii.c` also took
    the bin below the band. With that bin, two bands can get the same bin, and the tilt then gives the sine to
    the wrong band.)
  - A band that is narrower than one bin reads the windowed spectrum at its centre frequency. One Goertzel pass
    over the 2,048 windowed samples gives the exact value between two bins. With 320 bands, about 180 bands are
    narrower than one bin. This costs about 370,000 multiplications for each frame.
  - A narrow band uses the tilt of the stronger of its two neighbour bins, not the tilt of its centre. The lobe of
    one sine is 4 bins wide, and it covers many narrow bands. A smooth tilt across the lobe moves the largest value
    to a higher band (at 100 Hz with 320 bands: one band). With the tilt of the neighbour bin, all the bands in the
    lobe get the same tilt, and the largest value stays in the correct band. A broad sound gets small steps in the
    tilt at the bin edges (1.75 dB at most, from bin 2 to bin 3).
- Test: sines of 100 Hz, 1 kHz and 10 kHz give the largest value in the correct band for 64, 128 and 320 bands. A
  sweep of 60 sines from 45 Hz to 15 kHz gives the largest value in the correct band for 57 (64 bands), 59
  (128 bands) and 58 (320 bands) sines, and in the next band for the others. A sine near a band edge is in the
  main lobe of two bands, so the next band is not an error.

### The levels

- Level: `v = clamp01(shape * (0.6 + 0.6 * motion))`.
  - `shape = clamp01((db + 42 + gain) / 36)`: the band in a 36 dB window under the reference.
  - `motion`: the band against its own average of the last 0.5 s (`avg_db`, a time constant of 0.5 s), as
    `clamp((db - avg) / 6 dB, -1, 1)`, smoothed over 5 bands (weights 1, 2, 3, 2, 1). The first frame and
    `dt == 0` set the averages. A pause keeps them.
- Rise: `level += (v - level) * min(1, dt * 60)`. Fall: `level = max(v, level * exp(-dt * k))`, with k = 20
  (Fast), 12 (Normal), 6 (Slow). `dt == 0` sets the level at once. (`ascii.c` lets the level fall below `v`.
  The maximum keeps a steady sound steady.)
- The owner asked for a strong response (2026-12-18). Before, the window was 56 dB and linear, so all the bands
  near the loudest band stayed near the top. An 18 dB window with a square curve moved the bars, but it cut the
  shape into separate spikes, and the owner did not like it. Now the shape uses a wide window, and the motion
  comes from each band against its own recent level. A steady sound reads 0.6 of its shape, 3 dB more lifts a bar
  by half of its shape, and 6 dB more fills it.
- On pause (`playing` false), `v` is 0, so the levels fall.
- Peaks: `peak = max(peak - dt * 1.0, level)`. The analyser always makes the peaks. The option "Peak hold" only
  stops the peak marks in the picture.
- When the number of bands changes (a new window size), the levels and the peaks are resampled to the new number.

### The gain

- Low: -6 dB. Normal: 0 dB. High: +6 dB.
- Auto: a reference follows the loudest band of each frame. It rises with a time constant of 0.2 s and falls
  4 dB each second. The gain is `-10 dB - reference`, from -12 dB to +24 dB. The first frame with sound sets the
  reference at once. A frame whose loudest band is below -65 dB is silence: it does not change the reference.
  Thus a quiet file shows full bars at once, and silence does not raise the gain.
- Test: a sine at -30 dB gives a top level of 0.53 (gain +21 dB). A 1 kHz sine at -12 dB reads 0.48; 3 dB more
  lifts it to 0.80, and after 3 s it settles at 0.53. Silence keeps the gain in its range. A full-scale
  signal stays at 1.0 or less.

### The bass and the beat

- Bass: the mean magnitude of the bins from 40 Hz to 150 Hz. An envelope follows it (attack 10 ms, release
  150 ms). The envelope is divided by its own slow maximum (it falls with a time constant of 1.5 s, and it is
  0.001 or more), times the bass sensitivity (0.7, 1.0, 1.4), from 0 to 1.
- Beat: the energy is the square of the raw bass divided by the slow maximum. The flux is the positive change of
  the energy for each second (the change divided by `dt`). A beat starts when the flux is more than 1.5 times its
  1-second average plus 3.0, the last beat is 120 ms or more in the past, and the bass is above -60 dB. `beat` is
  1 at the start and falls with `exp(-6 dt)`. Because the flux is a change for each second, 30 and 60 frames each
  second agree.
- Test: a made-up kick at 120 beats each minute for 10 s gives 20 beats at 60 and at 30 frames each second.
  Silence gives 0 beats. A constant 80 Hz sine gives 0 beats.

### The layouts

- `vis_layout_symmetric`: for column c of n, `u = |2c - (n - 1)| / (n - 1)` (0 in the middle, 1 at the two edges).
  The value is the band at `u * (nbands - 1)` (linear interpolation), smoothed with the filter (0.25, 0.5, 0.25),
  times the taper. The taper is 1 for `u <= 0.70`, then `cos^2((u - 0.70) / 0.30 * pi / 2)`, and exactly 0 at
  `u = 1`. The function calculates the left half and copies it to the right half. Thus column i equals column
  n - 1 - i exactly, and the first and the last column are 0 for each input. The test shows this for 2, 3, 80, 81
  and 320 columns.
- `vis_layout_linear`: one band for each column, the lows on the left.
- `vis_layout_ring`: 0 is the top and the angle goes clockwise. The bass is at the top and the highs are at the
  bottom. The two halves are mirror images, so the shape is continuous at the top and at the bottom.

### The cell grid of the ASCII style

`vis_ascii_cells` fills a code point, a shade (0 dim, 1 middle, 2 bright) and a place on the spectrum (0 to 255, for
the colour gradient) for each cell. It is the logic of `draw_sound` in `ascii.c`, with the distance `d`:

- Mirror on: from the middle row (`d = |r + 0.5 - rows / 2| / (rows / 2)`). The sparkle hash uses the mirrored row,
  so the top half and the bottom half are mirror images.
- Mirror off: from the bottom row.
- Ring: from the base radius. A cell is 0.6 wide and 1 high. The base radius is 0.42 of the largest radius, and
  the bars go from the base radius to the largest radius. The centre stays empty.

The character sets:

| Set | Inside the bar | Bar end | Peak | Base line |
| --- | --- | --- | --- | --- |
| Dense | The ramp of `ascii.c` | `.` and `:` | `-` | `.` |
| Simple | ` .:-=+*#%@` | `.` and `:` | `-` | `.` |
| Blocks | `▒ ▓ █` | `▁` to `▇` (a bar that grows up), `▔ ▀` (a bar that grows down), `░ ▒` (Ring) | `─` | `·` |
| Dots | Braille patterns (U+2801 to U+28FF): 2 by 4 dots in each cell, each dot from its own `d` | | one dot row | sparse dots |

The base line also shows in silence. `ascii.c` did not show it for an even number of rows (the middle rows have
`d` equal to the limit). The limit now includes that value. `vis_utf8` makes the UTF-8 bytes for the renderer.

The idle state draws a slow made-up spectrum of 64 bands (the formula of `ascii.c`) through the same layout. The
renderer draws it at 45% brightness.

### The cover colours

`vis_cover_colours` reduces the picture to 32 by 32 cells, and makes a histogram of 12 hues. The weight of a cell
is its saturation times its value. The primary colour is the mean colour of the best hue. The secondary colour is
the mean colour of the best hue that is 2 bins or more away and has 5% or more of the weight of the best hue.
When there is no such hue, the secondary colour is the primary colour at half brightness. A grey picture (a mean
weight below 0.04) gives `found = false`.

### The clock model

`vis_clock_step(c, mpv_pos, paused, speed, dt)` and `vis_clock_jump(c, pos)` (decision 4 of the plan):

- The estimate moves by `dt * speed` each frame. Pause holds it.
- A fresh reading (a value that is not the same as the last one) corrects 10% of a small error. An error of more
  than 50 ms jumps. A seek event calls `vis_clock_jump`.
- The same reading again does not pull the estimate back. mpv can give the same value for some frames, and the
  real position is then between the reading and the reading plus the time since it changed. The estimate jumps
  only when it is more than 50 ms outside this range.
- Test: a reading that moves in steps of 50 ms gives an error of 16.7 ms at most (one frame at 60 frames each
  second). At speed 2 the slope is 2.002.

## When it shows

The controller is `src/play/vis.c`. The player calls it from its mpv events (`src/play/play.c`) and from the root
of its UI (`vis_view`, the first child of the root in `src/play/ui.c`, so all controls are above it).

The visualiser is active when all of these conditions are true:

- The track list of the file has one or more audio tracks.
- Each video track of the file is cover art (`albumart` in the track list of mpv). An embedded cover picture or a
  `cover.jpg` that mpv loads is cover art. A real video stream is not.
- The style is not Off.
- mpv is not idle (a file is open).

Between two files mpv sends an empty track list. The controller keeps the old state until the list of the new
file comes, so the window does not change mode two times.

Each frame of an active visualiser does these steps:

1. The clock. `vis_clock_step` moves the estimate with the frame time and the speed, and corrects it with
   `audio-pts` (or `time-pos` when `audio-pts` is not available or below 0). A seek event and a playback restart
   call `vis_clock_jump`.
2. The samples. When the window shows, the controller gives the position to the feed and copies 2,048 samples.
3. The analysis. `vis_analyse` makes the levels for the number of bands of the layout.
4. The picture. `vis_ascii_draw` (`src/play/vis_ascii.c`) or `vis_particles_draw` (`src/play/vis_particles.c`).
5. The frame rule. Bare draws continuous frames only while the window shows and the picture moves. A paused
   picture draws until the levels fall to zero. Then the idle animation draws at 30 frames each second, or no
   frames come.

The feed opens for each new file and for a new audio track. The source is the local file of the audio track: the
file of the player, or an external audio file. A path with `://`, a folder or a file that is not there gives no
source. Then the idle animation shows while the file plays, and the tab shows "The visualiser cannot follow this
source."

The cover picture. For a file with cover art, the controller asks mpv for `screenshot-raw video` in the first
three frames after the file loads. It makes the picture 512 pixels or smaller, gives it to Bare
(`bare_image_from_pixels`) and calculates the cover colours (`vis_cover_colours`). The colour "Cover art" uses
these colours. When mpv gives no picture, the style Particles uses `bare_picture` of the file (`.poster`).

## Direct mode

Usually the player has three windows: Bare's window (the overlay), the video window of mpv, and the face window,
which shows Bare's frames with `UpdateLayeredWindow` (see `src/plat/win/player_window.c`). The face window copies
each frame from the GPU to the processor. For a visualiser that draws each frame, this copy costs too much.

Thus an active visualiser uses direct mode (`win_direct` in `src/play/play.c`):

- `bare_window_frames(NULL)`: Bare gives no more frames to the face window.
- `bare_background` is opaque black: Bare's own swapchain shows the visualiser and the controls.
- `plat_playwin_set_direct(true)` hides the video window and the face window.

In direct mode, `picture_proc` removes `SWP_SHOWWINDOW` from each position change of the two hidden windows. Thus
a restore of Bare's window from the taskbar does not show them again. When direct mode ends, the face window stays
hidden until its first new frame (`face_wait`). Thus the last frame of the visualiser does not show over the
video.

`plat_playwin_shown()` tells if the window can show: it is false when the window is minimized, hidden or cloaked
(for example on another virtual desktop). While the window does not show, the feed is paused, the analysis
stops, the visualiser draws nothing and Bare gets no continuous frames.

Other rules of direct mode:

- `win_fit_video` does nothing. The window keeps its size.
- Picture in picture uses the aspect 16:9.
- When the visualiser ends (a video file comes next), the player fits the window to the new video only after the
  size of its picture comes. The player also fits the window only after all mpv events of a frame, so a new width
  with an old height does not give a wrong size.

## The options

The options are in `player-visualiser.conf` in the state folder (`opts_state_file`, the same folder as
`player.conf`). `vis_init` reads the file. Each change from the tab or from a script message writes the file.

The tab "Visualizer" of the options panel is `vis_options_tab` (`src/play/vis_ui.c`). The words are in
`docs/notes/player-visualiser-wording.md`. Each row is a label and a group of chips with the role radio
(`opts_chip` in `src/play/opts.c`). The chips take the keyboard focus, and Enter or Space selects a chip.

The option Characters. Dense and Simple use ASCII characters only. Blocks and Dots need a font with the block and
the Braille characters. `vis_ascii.c` tests the glyphs of JetBrains Mono (`BARE_MONO`), then of Cascadia Mono
(`CascadiaMono.ttf` in the Fonts folder of Windows). When no font has them, the tab does not show these chips and
the picture uses Dense.

The option Glow. A pass shader (`src/play/shaders/vis_glow.glsl`, compiled into
`src/play/generated/vis_shaders.h` by `bare_add_shaders`) draws a soft light behind the bars in a canvas of half
the size of the window. The idle animation has no glow.

The tool `vis_demo` (`tools/vis_demo.c`, not in the default build) shows one file with the visualiser and no mpv.
Use it with `BARE_CAPTURE` and `BARE_RECORD`:

```
vis_demo <file> [key=value ...] [at=<seconds>] [size=<w>x<h>] [demo-idle=yes] [cover=rrggbb,rrggbb]
         [cover-image=<picture file>]
```

## The Particles style

The style Particles is `src/play/vis_particles.c` and seven shaders in `src/play/shaders/`. It is our own code on
`bare_draw` and `bare_pass`. It needs no Bare change. The camera is at the origin and looks along +z, with a field
of view of 60 degrees. All sizes come from the canvas size, so the picture is the same at each window size.

### The canvases

| Canvas | Format | Size |
| --- | --- | --- |
| The scene | `BARE_RGBA16F` | The pixel size of the window, 2,560 by 1,440 at most (a larger window uses a scale) |
| Two bloom canvases | `BARE_RGBA16F` | Half of the scene |
| Two bloom canvases | `BARE_RGBA16F` | A quarter of the scene |
| The output | `BARE_RGBA8` | The size of the scene. A `bare_box` with `.image` shows it. |

When the size changes, the style frees the six canvases and makes them again. When a canvas or a shader cannot be
made, the style frees all its resources and draws the ASCII style with no glow. The tab then shows "Particles is not
available on this device." (`vis_particles_available`).

### The passes of one frame

1. `vis_bg.glsl` (a pass): a dark radial gradient with 5% of the primary colour and less of the secondary colour.
2. `vis_particles.glsl` (a draw, additive blend): 2,000, 6,000 or 16,000 instances of a quad of 4 vertices (a
   strip), with no vertex data and no instance data. The position comes from a hash of `gl_InstanceIndex`: an angle,
   a distance from the axis from 0.45 to 8.95 world units, and
   `z = far - mod(seed * depth + travel * (0.6 + 0.8 * seed2), depth)`, with `near = 0.5` and `far = 16`. A small
   sine drift moves each particle. The size follows the perspective, with 1.1 pixels (at 1,080 rows) at least. A far
   particle that is smaller keeps its light, not its size. The brightness fades in over the far 4 units and fades out
   over the near 1.5 units. A fast particle stretches along the line from the centre (a streak), and its brightness
   goes down by the same factor. The count Few is brighter and the count Many is darker, so the three counts have a
   similar total light.
3. `vis_ring.glsl` (three draws, alpha blend): the ring. See below.
4. `vis_disc.glsl` (a draw, alpha blend): the disc. See below.
5. `vis_bloom.glsl` (a pass to half size): four bilinear taps (a box of 4 by 4 pixels), then the light above 0.85
   with a soft knee of 0.35.
6. `vis_blur.glsl` (four passes): a Gaussian of 9 taps in 5 bilinear reads, horizontal and vertical at half size,
   then horizontal from half size to quarter size, and vertical at quarter size.
7. `vis_post.glsl` (a pass into the output): the scene, plus 0.55 times the half-size bloom and 0.65 times the
   quarter-size bloom. Then a tone map with a soft shoulder at 0.72 (lower values do not change, so the cover art
   keeps its colours), a vignette of 45% at the corners, and a grain of 3/255 from `bare_blue_noise`.

### The speed of the particles

The CPU keeps one number, `travel`. Each frame, `travel += dt * speed`. The speed goes to
`0.35 + 2.2 * bass + 1.2 * beat` with a time constant of 0.12 s. On pause, the speed goes to 0 with a time constant of
0.4 s. In the idle animation, the speed is 0.12.

### The ring

The ring has 128 values around the circle: value i is at i / 128 of a turn, 0 at the top, clockwise. They come from
`vis_layout_ring` with 64 bands (`vis_draw_bands` gives 64 for this style). The two halves are mirror images, so the
shape is closed at the top and at the bottom. The bass is at the top.

- Line: a triangle strip of 257 pairs of vertices from the base radius to the base radius plus the value. A
  Catmull-Rom curve goes through the 128 values. The outer edge is anti-aliased and bright.
- Bars: 128 instances of a quad. The width of a bar is 72% of the space for one bar.
- Dots: 128 instances of a disc at the end of each bar.

There are three layers. The layer behind has the secondary colour and a scale of 1.30. The middle layer has the
primary colour and a scale of 1.15. The layer in front is white. The two coloured layers follow the values with more
smoothing: they rise in half of their time constant and fall in 0.08 s (middle) and 0.16 s (behind). The base radius
is 98.5% of the disc radius, so the disc hides the inner edge. The amplitude is 17% of the short side of the canvas.
A minimum length keeps a thin ring in silence.

### The disc

The radius is `0.21 * min(w, h) * (1 + 0.06 * bass)`. The disc shows the middle square of the cover picture, cut to
a circle with an anti-aliased edge. With no cover picture, it shows a gradient from the primary colour to a darker
secondary colour. A thin white rim is at the outer edge.

The cover picture comes from `vis.c`: the result of `screenshot-raw video`, or `bare_picture` of the file when mpv
gives no picture. The colours come from `vis_cover_colours` of the result of `screenshot-raw`.

### The camera shake

A beat with a bass of more than 0.6 sets an envelope to the bass value. The envelope falls with `exp(-8 dt)`. The
offset is the envelope times 1.2% of the canvas height times a smooth noise: the mean of two sines at 9.3 Hz and
12.7 Hz for x, and at 10.1 Hz and 11.9 Hz for y. The roll is 0.004 radians at most, at 10.7 Hz. The shake moves the
particles, the ring and the disc. It is off when the option Camera shake is Off, when the system setting for
animations is off (`plat_playwin_animations()`), and in the idle animation.

### Safety for eyes

A beat changes the particle speed, the disc size, the ring and the camera position. The bloom strength changes by 12%
at most (`1 + 0.12 * beat`). The background does not change with the sound. A recording of 20 s at the drum beat
shows the mean brightness of the area outside the ring from 4.6 to 5.1 (of 255), with no step on a beat.

### The colours

| Colour | Primary (RGB 0 to 1) | Secondary |
| --- | --- | --- |
| Blue (also Cover art with no cover, or a grey cover) | 0.25, 0.55, 1.00 | 0.35, 0.92, 1.00 |
| Violet | 0.60, 0.35, 1.00 | 1.00, 0.40, 0.85 |
| Pink | 1.00, 0.32, 0.62 | 1.00, 0.62, 0.35 |
| Amber | 1.00, 0.64, 0.18 | 1.00, 0.32, 0.18 |
| Green | 0.28, 1.00, 0.52 | 0.20, 0.82, 1.00 |
| White | 0.92, 0.94, 1.00 | 0.58, 0.68, 0.86 |

Cover art uses the two colours of `vis_cover_colours`. A colour with a largest channel below 0.85 is made brighter
to 0.85, so that it shows on black.

The idle animation (on pause) shows slow particles and a slow made-up ring at 60% brightness.

No logo and no name show in the picture or in the tab.

### Projects that were studied

The coder read these projects for the technique only. No code was copied or ported from them, so
`THIRD_PARTIES.md` does not change.

| Project | Commit or date | License | What was learned |
| --- | --- | --- | --- |
| [Konsl/spicetify-visualizer](https://github.com/Konsl/spicetify-visualizer) (`src/components/renderer/NCSVisualizer.tsx`, `src/shaders/ncs-visualizer/*.ts`) | `5f2c41a5`, 2026-10-21 | MIT | The order of the passes: particles, a separable blur, then a final pass that adds the blur to the sharp picture. The amplitude is a moving average over 0.15 s. The particle field moves by an offset that grows with the integral of the loudness: the same idea as `travel`. |
| [Roonil/NCS_Spectrum_GLava](https://github.com/Roonil/NCS_Spectrum_GLava) (`ncs/1.frag`, `ncs/3.frag`) | `09844550`, 2026-05-16 | No license file | A glow pass after the picture. The bands go through a peak hold before they move the shape. The radius of the circle grows with the audio. It keeps a state for each particle in images (OpenGL 4.2); we keep no state for each particle. |
| [kekkorider/threejs-circular-audio-visualizer](https://github.com/kekkorider/threejs-circular-audio-visualizer) (`src/index.js`, `src/shaders/sample.vertex.glsl`) | `e1a14b30`, 2022-11-26 | MIT | Instances of rings with a time parameter that wraps (each instance moves out and starts again), additive blend for a glow with no bloom pass, and a perspective camera. |
| [gyng/STARFIELD](https://github.com/gyng/STARFIELD) (`js/starfield.js`, `js/audio.js`) | `ee76429d`, 2015-06-29 | No license file | Stars that start near the centre and move out faster as they come near, and a size that grows on the way. A beat test against a sliding mean plus a part of the standard deviation. |

## Limits

- A network stream, a file in an archive and an EDL have no local file. The visualiser shows the idle animation.
- An MP3 file with no seek table can start ffmpeg a little before or after the real position after a seek. The
  picture is then some milliseconds out of step with the sound.
- `plat_playwin_shown()` does not find a window that other windows cover. A covered window continues to draw.
- The style Particles needs canvases of `BARE_RGBA16F` and instanced draws. On a device that cannot make them, the
  style draws the ASCII picture with no glow. This path was not tested on such a device.
- In direct mode the window keeps its size for an audio file. It does not fit to the size of the cover picture.

### Test results (step 2)

These results come from a real player with `CONQUEROR_STATE_DIR` and `CONQUEROR_VIS_STATS` under `%TEMP%`, on the
fixtures of step 1.

| Check | Result |
| --- | --- |
| Time from a seek to a full window of 2,048 samples (seek +5, seek -5, seek to 60%) | 0 ms (the ring holds the position); 28 to 34 ms at the start of a file |
| Clock error, the largest value in each second, playing at speed 0.5, 1 and 2 | 0.3 to 18 ms; 40 ms for one second at a pause |
| Analysis and drawing time each frame | 0.14 ms and 0.18 ms |
| Frames while paused, after the idle delay | about 30 each second |
| Processor time while minimized for 20 s, a 3-minute FLAC file that plays (two rounds) | visualiser on: 4.8% and 7.8% of one core; style Off: 7.3% and 6.1%; the player before step 2: 3.8% and 6.0%. ffmpeg: 0%. |
| `Stop-Process` on the player | no ffmpeg child stays |

### Test results (step 3)

These results come from `vis_demo` (`BARE_FIXED_DT`, `BARE_CAPTURE`, `BARE_RECORD`) and from the real player with
`CONQUEROR_STATE_DIR` and `CONQUEROR_VIS_STATS` under `%TEMP%`, on the fixtures of step 1 (`mix.flac` has a drum beat
of 2 beats each second from 8 s to 16 s).

| Check | Result |
| --- | --- |
| Captures of the ring styles Line, Bars and Dots, the counts Few, Normal and Many, a cover picture and no cover, the idle animation | Correct. The ring is closed and smooth at the top and the bottom. No logo and no name. |
| Disc radius in the recording (960 by 540), measured from the pixels | 110 pixels before a beat, 113 to 115 pixels after it |
| Particle motion (the mean change of the pixels outside the ring from one frame to the next) | 0.73 with no drums; 1.5 before a beat and 3.0 after it |
| Camera offset of the disc in x on the drum beat | -4.9 to 3.3 pixels with Camera shake On (1.2% of 540 is 6.5 pixels); -0.8 to -0.3 pixels (the error of the measurement) with Off |
| Real player, `mix.flac` and `cover.mp3`, `style=particles` | `mix.flac` shows the plain disc. `cover.mp3` shows its cover in the disc and its two colours. Pause, seek +5, seek -5, seek to 60%, speed 2 and 0.5, playlist next and previous, and option changes through the client message work. A video (`clip.mp4`) shows the video. The clock error was 45 ms at most (at a pause). |
| 200 window sizes from a script and full screen two times | Each capture has the size of the window and a round disc. Full screen draws at 2,560 by 1,440. The working set went from 133.9 MB to 137.8 MB, most of it at the first full screen, and did not grow after that. |
| `Stop-Process` on the player | no ffmpeg child stays |

## Measurements

These numbers come from step 4. Each run used the Release build `build-m4-audiovis`, a new player process, and
`CONQUEROR_STATE_DIR` and `CONQUEROR_VIS_STATS` under `%TEMP%`. The machine has one screen of 2,560 by 1,440 pixels.
Other programs ran at the same time, so each number has noise. One run is one number. The runs were not repeated,
except where the text says so.

### Method

- The audio file is `long.flac` (180 s, looped). The window was not covered.
- "1080p" is a client area of 1,920 by 1,080 pixels. "Full screen" is 2,560 by 1,440 pixels. The other states use
  the default window of 960 by 540 pixels.
- The frame time is the time from one frame to the next frame, as the statistics file shows it (`dt`), over 60 s,
  after 9 s of start. It is the time of the loop of the player, not the time of the GPU. A GPU time was not
  measured.
- Each statistics line covers 1 s. The mean is the mean of all frames. The "95th percentile" column is the mean of the
  60 values of 95th percentile, one for each second. The "95th, worst" column is the largest of those 60 values.
  The maximum is the largest frame time of all 60 s. The true 95th percentile of the 60 s cannot be found from
  these lines.
- The processor use is the processor time (kernel and user) of ConquerorPlayer.exe or of its ffmpeg child, divided
  by 60 s. 100% is one core.

### Frame time

| Style | Size | Frames each second | Mean (ms) | 95th percentile (ms) | 95th, worst (ms) | Maximum (ms) | Analysis (ms) | Drawing, CPU (ms) |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| ASCII | 1080p | 170.5 | 5.94 | 11.79 | 30.87 | 44.68 | 0.303 | 0.715 |
| ASCII | full screen | 150.1 | 6.74 | 15.46 | 34.57 | 72.26 | 0.336 | 1.109 |
| Particles | 1080p | 202.9 | 5.00 | 5.27 | 6.39 | 8.80 | 0.125 | 0.005 |
| Particles | full screen | 161.3 | 6.21 | 13.53 | 32.38 | 47.16 | 0.122 | 0.005 |

The player draws about 150 to 200 frames each second in these runs. The reason that the frame rate is not limited to
the rate of the screen was not examined. The mean is 5 to 7 ms for each style at each size. The maximum was 72.26 ms (ASCII, full screen), which
is more than 4 frames of a 60 Hz screen. A claim of "no frame longer than 16.7 ms" is not true for the ASCII style, and
it was not true for the Particles style at full screen. Particles at 1080p had no frame longer than 8.80 ms.

### Processor use

| State | Player (% of one core) | ffmpeg (% of one core) |
| --- | --- | --- |
| ASCII, plays, 1080p | 27.79 | 0.23 |
| ASCII, plays, full screen | 34.24 | 0.31 |
| Particles, plays, 1080p | 11.11 | 0.16 |
| Particles, plays, full screen | 9.46 | 0.31 |
| Style Off, plays, 1080p (the video mode, no visualiser) | 25.14 | no ffmpeg |
| ASCII, paused, idle animation On | 2.67 | 0.03 |
| ASCII, paused, idle animation Off | 4.39 | 0.00 |
| Particles, paused, idle animation On | 1.79 | 0.00 |
| Particles, paused, idle animation Off | 0.10 | 0.00 |
| ASCII, plays, minimized | 5.59 | 0.03 |
| Particles, plays, minimized | 6.69 | 0.00 |
| A video (`clip.mp4`, 640 by 360), this build, three runs | 17.15, 14.24, 12.17 | no ffmpeg |
| The same video, the player before step 2 (`build-claude`), two runs | 15.48, 19.95 | no ffmpeg |

- The video costs the same as before, within the noise. The three runs of this build (12.17 to 17.15%) and the two
  runs of the old build (15.48 to 19.95%) overlap.
- The ASCII style costs more than the Particles style. The drawing takes 0.7 to 1.1 ms of CPU for each frame, and
  the player draws 150 to 200 frames each second. Particles used 11.11% at 1080p and ASCII used 27.79%. The reason
  was not examined.
- Style Off at 1080p used 25.14%. This is the video mode (three windows), so the two numbers show different window
  modes. Do not read them as the cost of the visualiser alone.
- With the idle animation Off, the ASCII run had frames in 25 of 60 s and the Particles run had no frame. The
  largest ASCII frame time was 250 ms. That is the wait of the player while it has nothing to draw. It is not a
  slow frame. The statistics file of that ASCII run shows frames again from 30 s, and play again at 41.9 s
  (`paused=0`). The script sent no command then, so an input from outside came to the window during that run.
- While minimized, the player draws nothing, but the loop still ran at about 200 turns each second. The cost is
  5.59% and 6.69%. Step 2 found the same behaviour in the old player (an audio file that plays while minimized).
  The section "Processor use after the knob fix" gives the cause and the new numbers.
- The ffmpeg process used 0.00% to 0.31% of one core in each run. No ffmpeg process stayed after any run.

### Processor use after the knob fix

The cause of the 200 loop turns each second was the knob of the seek bar in `src/play/ui.c`, not mpv. The knob had
`.animate = FADE`, and this also animated its position. The position moves with the clock in each frame, so the
animation never settled, and Bare asked for one more frame after each frame, also while the window was minimized. A
test build counted the mpv wake-ups, the mpv events and the loop turns each second. While minimized, it showed
0 wake-ups, 0 events and 200 turns. The knob now has `.animate_layout = BARE_INSTANT` (a change in `ui.c` after
step 4).

The numbers below come from the method of step 4 (`long.flac`, 60 s, a new player process for each run), after the
fix. The last row is the same test build without the fix, for 20 s.

| State | Player (% of one core) | ffmpeg (% of one core) | Frames |
| --- | --- | --- | --- |
| ASCII, plays, minimized | 0.39 | 0.00 | none after the minimize |
| Particles, plays, minimized | 0.42 | 0.00 | none after the minimize |
| ASCII, paused, idle animation Off | 0.05 | 0.03 | about 3 s while the levels fall, then none |
| Particles, paused, idle animation Off | 0.03 | 0.03 | about 3 s while the levels fall, then none |
| ASCII, plays, minimized, without the knob fix | 6.48 | 0.00 | 200 each second |

- Minimized, the player and ffmpeg together use less than 0.5% of one core. The limit of decision 6 (less than 1%
  of one core) is kept for the two styles.
- On pause with the idle animation Off, the two styles draw until the levels and the peaks fall to zero, and then
  they stop. The rule of decision 6 holds for ASCII and for Particles.
- After a restore, the visualiser draws again at once (150 frames in the first second, then 200 each second).

### A file of 3 hours

The file `long3h.opus` has 3 hours of a sine wave and pink noise (Opus, 32 kbit/s, 13 MB, made with `ffmpeg -f lavfi`).
It plays for 180 s, with Particles. The script seeks to 2 h 50 min (10,200 s) at 20 s, to 5 s at 45 s, to 10,200 s at
70 s, to 600 s at 95 s, to 10,200 s at 120 s, and to 30 s at 150 s. The working set of the player was read each 0.8 s.

| Run | Working set from 15 s (MB) | Band (MB) | Private bytes (MB) |
| --- | --- | --- | --- |
| Particles, first run | 136.3 to 149.3 | 13.0 | 175.2 to 186.0 |
| Particles, second run | 136.6 to 141.4 | 4.8 | 174.8 to 180.3 |
| ASCII | 138.3 to 138.9 | 0.6 | 168.1 to 168.8 |
| Style Off (no visualiser) | 130.3 to 130.5 | 0.2 | 159.6 to 159.8 |
| Particles, after the knob fix, run 1 (the cursor went into the window at 137 s) | 136.7 to 142.7 | 6.0 | 174.7 to 181.5 |
| Particles, after the knob fix, run 2 | 135.1 to 136.0 | 0.9 | 174.6 to 175.7 |
| Particles, after the knob fix, run 3 | 134.8 to 135.8 | 1.0 | 177.9 to 179.0 |
| Particles, after the knob fix, run 4 | 134.5 to 135.2 | 0.7 | 177.3 to 178.3 |

- In step 4, the first Particles run rose by 13 MB at about 47 s (2 s after the seek to 5 s) and the second run rose
  by 4.8 MB at 117 s (between two seeks). After each rise the working set was flat. The ASCII style and the Off style
  did not rise. The script of step 4 did not record the mouse cursor.
- The four runs after the knob fix used the same seeks, with a 36 MB copy of `long3h.opus`. The script read the
  working set and the private bytes just before each seek, and it recorded the mouse cursor and the GPU memory of
  the process. No seek moved the working set by more than 0.4 MB. The only rise after 15 s (run 1: 5.6 MB of
  working set and 6.1 MB of private bytes) came at 137 s to 139 s, between two seeks, when the mouse cursor went
  into the window. The shared GPU memory of the process rose by 2 MB at the same time.
- A second script moved the cursor on purpose (90 s, two seeks). A cursor in the middle of the window and the two
  seeks did not move the working set. One pass of the cursor over the bottom controls and the seek bar added 3.6 MB
  and 3.7 MB in two of three Particles runs, one time only. The next pass added nothing. With ASCII and with Off,
  the same pass added nothing.
- Thus the rise is a one-time growth at the first show of the controls of the seek bar, not a growth from the
  seeks. Two sources match these facts. The renderer of Bare makes its instance and draw buffers two times larger
  when a frame needs more, and it never makes them smaller. The ASCII style draws many text runs in each frame, so
  its buffers are already large. Also, the hover box of the seek bar asks the hidden mpv of the thumbnails
  (`thumbs.c`) for a picture. A heap tool did not measure which source it is. The rises of step 4 are probably the
  same growth: an outside input came to the window in other runs of step 4 too (see "Processor use").
- The check of step 4.3 passes in the four runs after the knob fix: the largest band is 6.0 MB, and the limit is
  10 MB. In these runs each seek gave a full window in 50 ms or less, with one restart of ffmpeg for each seek.
- The time from a seek to a full window of 2,048 samples (`full_after_seek_ms`) was 45 to 62 ms for each of the
  6 seeks in the first run. The limit is 500 ms. Each seek made one restart of ffmpeg and no other restart.
- The feed never read the file in full: the ring has 524,288 samples (step 1 checked the limit with a source of
  3 hours). The player took about 130 MB of working set before the visualiser started to work, so most of the working
  set is not the visualiser.

## The Phonk style

The style Phonk is `src/play/vis_phonk.c` and four shaders: `vis_skull.glsl`, `vis_field.glsl`, `vis_phonk.glsl` and
`vis_zoom.glsl`. The plan is `docs/plans/m32-visualiser-phonk.md`. The style has one engine and
a table of 52 presets (`LOOKS`). `src/play/vis_looks.h` has their names.

### The source of the looks

We studied the popular Shorts of one phonk channel. The parts agree with public templates for the Android app Avee Player:
the same text ring, the same time below the ring and the same skulls. The channel does not name its tool. We copied no
template, code, picture or font. The skulls, the face, the liquid and the letters are formulas in our own code.

### The background pictures

The videos show pictures behind the disc: a stone face, a dark figure and two walls of skulls. A drawing cannot look the
same, so these presets show a picture. The built-in pictures are in `res/visualizer`, and the build puts them into the folder
`visualizer` next to the player. The user can choose a different picture: Settings > Visualizer > Background picture. WebP works too.
Two pictures of a face (tall and wide) each have their own Remove. "Picture size" and "Picture position" move the picture of a
face behind the disc, so its eyes can show (`phonk-picture-size`, `phonk-picture-place`). Remove takes
the picture of the user away, and the built-in one shows again. A second Remove gives the drawing. "Use built-in" takes it back.

| Key in `visualizer-face.txt` | Built-in file | Presets | Window |
|---|---|---|---|
| `tall`, `wide` | `face.jpg` for both | Grin, Blue grin, Toxic grin, Deep grin, Red grin | The shape of the picture decides. If one is empty, the other one shows |
| `figure` | `figure.jpg` | Shadow, Ronin, Inferno, Spirit | All |
| `skulls` | `skull-wall.jpg` | The presets with `BACK_SKULLS` | Tall only. The drawn wall is better at the sides of a wide window |
| `pile` | `skull-pile.jpg` | The presets with `BACK_BONES` | Tall only |

- The style takes only the light of the picture. The preset gives the color. Pale parts and red lights get their own color.
- The pictures of `figure`, `skulls` and `pile` have the disc in the middle, at 0.515 of the height. Its radius is 0.1068 of
  the height. Thus the picture agrees with the disc in each window.
- The file is in the state folder and has only the paths. The value `-` means: no picture, show the drawing. The player does not copy or change the pictures.
- Without a picture, or when the file is gone, the drawing of `vis_skull.glsl` shows.
- The owner of Conqueror made the figure and the two skull pictures. The owner also supplied `face.jpg`. It is cut so that
  the eyes are above the disc and the grin is below it at the size Normal. It replaced a statue that is art of another owner. `.gitignore`
  keeps the statue files out.

### Measured values

The values come from 624 frames of one Short, with 16.8 ms between two frames.

| Part | In the video | In the style |
| --- | --- | --- |
| Outline | The left half mirrors the right half. | The same, 96 radii |
| Ears | The spectrum of the bass around the disc: the note decides the place | The same (`vis_ring`) |
| Outline on a kick | Up in 2 to 3 frames. It stays while the bass stays, then falls in about 0.33 s | The same times |
| Camera | Up to 1.4 to 1.5 times the size, with a blur from the centre | A value for each look |
| Room light | Up in about 50 ms, back with a time constant of 150 ms | The same times |

### Light and motion

A beat changes the room light of this style. This is an exception to the 12% rule of the other styles. A guard limits
it: with four or more beats in 1.2 s, the light stays at 62% or more. When the animations of the system are off, the
light and the camera stay calm. "Camera moves" turns the camera off.

### Speed

At 1920 x 1080 the fast graphics card of the test PC used 5.0 ms for each frame. The integrated chip used 26.6 ms with
the look Hyper. When a frame takes more than 1/48 s for 1.5 s, the style makes its canvases 25% smaller, down to half
the size. The integrated chip then used 12.4 ms. If a smaller canvas does not help, the style goes back one step.
