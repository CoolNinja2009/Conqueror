# Plan: milestone 4, the visualiser of Conqueror Player for audio-only files

Task: the task list, milestone 4 (Media), "Conqueror Player: audio-only files show a visualiser, in step with mpv"
(owner request, 2026-12-17). PRODUCT_SPEC.md has no section for this item. The task text in the task list and the
owner decisions of this run are the specification.

Read first: `src/play/play.c` (the three windows, `pump`, `read_clock`), `src/play/ui.c` (`ui_frame`),
`src/play/opts.c` (the panel and `player.conf`), `src/plat/plat_player_window.h`, `src/plat/plat_proc.h`,
`..\Bare\examples\ascii.c` (`fft`, `analyse`, `draw_sound`, `row_text`), `..\Bare\include\bare.h` (the sections
"Canvas", `bare_pass`, `bare_draw`), `..\Bare\cmake\BareShaders.cmake`, `..\Bare\examples\draw` and
`..\Bare\examples\compute`, and the work log entry "2026-12-08, Conqueror Player: anti-aliased controls
over the video".

Build folder: `build-m4-audiovis`. Fixtures: folders under `%TEMP%` only. State: set `CONQUEROR_STATE_DIR` to a
folder under `%TEMP%` for each live run. Close each test window by its process id only. Do not commit.

Do not edit the files of the other workflows: `src/vedit/`, `src/ui_vedit*.c`, `src/ops.c`, `src/plat/win/proc.c`,
`src/plat/win/fileop.c`, `src/plat/plat_proc.h`, `src/plat/plat_fileop.h`, the GPU code in `src/plat/`,
`cmake/vedit.cmake`, `docs/notes/video-editor.md`, `docs/notes/m13-wording.md`. This plan only calls the
`plat_proc_*`, `plat_pipe` and `plat_file_*` functions that are there now.

## 1. Decisions

1. **When the visualiser shows.** A file is "audio-only" when its track list has one audio track or more, and no
   video track that is a real video. A video track with `albumart` true (embedded or external cover art) is not a
   real video. A video track with `image` true and no audio track is a picture, and it keeps its normal picture.
   The rule looks at the streams of the file, not at the selected tracks: a video file with `vid=no` shows no
   visualiser.
2. **Cover art.** A file with audio and only cover art shows the visualiser. The cover art gives the colour
   (style "Cover art") and the picture of the centre disc of the Particles style. The style "Off" shows the normal
   picture of mpv (the cover art, or black). The default style is "ASCII spectrum".
3. **The audio samples: a second decode by the bundled ffmpeg, in a ring buffer of fixed size.** libmpv gives no
   audio callback. A worker thread starts `ffmpeg.exe` (below normal priority, no window, in a job object that
   ends it with the player). ffmpeg decodes the same file from a start time to mono signed 16-bit PCM at
   44,100 Hz on its standard output. The worker reads the pipe into a ring buffer of 524,288 samples (11.9 s,
   1 MB). The worker reads only until the buffer holds 6 s after the play position. Then it stops the reads, and
   ffmpeg stops in its pipe write and uses no processor time. Each frame, the visualiser reads 2,048 samples
   around the play position of mpv.
   - A seek inside the buffer (for example the 5 s arrow keys) needs no restart. A seek to a position before the
     buffer, or more than 8 s after its end, starts ffmpeg again with `-ss <position - 0.25 s>`. ffmpeg drops the
     decoded samples before that time, so the first sample is at that time. There is at most one start in each
     150 ms: a drag on the seek bar uses the last position only.
   - Memory is the same for a 3-minute file and a 3-hour file: 1 MB, plus the pipe buffer of 64 KB.
   - Rejected: `bare_sound_load` (it decodes the whole file: 4 GB for 3 hours). A hidden libmpv with `ao=pcm`
     (the samples have no time stamps after a seek). WASAPI process loopback (it follows volume and mute, it
     needs new COM code, and a headless test cannot run it).
   - Limit: the feed runs only for a local file. A network stream, `edl://`, an archive entry and a file that
     ffmpeg cannot open show the idle animation. The design note records this limit.
4. **The clock.** In visualiser mode the player reads the property `audio-pts` each frame (it includes the delay
   of the audio device), and `time-pos` when `audio-pts` is not available. A small clock model moves the estimate
   by `dt * speed` between the reads, corrects a small error slowly (10% each frame), and jumps when the error is
   more than 50 ms or when mpv sends `MPV_EVENT_SEEK` or `MPV_EVENT_PLAYBACK_RESTART`. Pause holds the clock. A
   speed change needs no other code, because the samples are read at the position of mpv.
5. **Direct mode for the window.** Today each Bare frame is read back from the GPU and shown in the layered "face"
   window. That is correct for controls that change a few times each second. It is too expensive for 60 frames
   each second. Thus in visualiser mode the player hides the video window and the face window, stops
   `bare_window_frames`, sets an opaque black background, and Bare's own window shows the picture directly. The
   controls are drawn in the same frame, above the visualiser. When a real video starts (or the style is "Off"),
   the player shows the two windows again and starts `bare_window_frames` again.
6. **Low use when not visible.** `plat_playwin_shown()` is false when the window is minimized, not visible, or
   cloaked (another virtual desktop). Then the player sets `bare_continuous(false)`, does no analysis, and pauses
   the feed (no reads, so ffmpeg stops). A window that another window fully covers is not detected: the design
   note records this limit. On pause with the idle animation off, the player draws one frame and stops.
7. **The options** are in a new tab "Visualiser" of the options panel (`opts.c`). They are saved at once in
   `player-visualiser.conf` in the folder of `player.conf` (`CONQUEROR_STATE_DIR`, or `%APPDATA%\Conqueror`), as
   `key=value` lines. The save writes a temporary file and replaces the old file with `plat_move` and
   `PLAT_MOVE_REPLACE`. They are not mpv options, so they are not in `player.conf`.
8. **One code path to set an option.** `vis_set_option(key, value)` is used by the tab and by the mpv client
   message `script-message conqueror-vis <key> <value>`. The user can bind a key to it in `input.conf`. The
   scripted checks use it through the IPC pipe. There is no default key (mpv uses `v` and `V`).
9. **No copied code.** The Particles style is our own code on `bare_draw` and `bare_pass`. Study open-source
   projects only for the technique. Do not copy `examples/screenplus/three_lite.h` or `colorthief.h` (they are
   ports of MIT projects): the camera is ten lines of our own, and the cover colour is our own histogram. If a
   coder copies or closely ports code after all, section 6 applies.
10. **No logo, no name.** The UI says "Particles" and "ASCII spectrum". The centre shows the cover art or a plain
    disc. The letters "NCS" are only in the design note and in the task list.
11. **Safety for eyes.** A beat changes the particle speed, the disc size and the camera position. It does not
    flash the whole picture: the bloom strength changes by 15% at most. When the Windows setting for animations
    is off (`plat_playwin_animations()`), there is no camera shake and no idle animation.
12. **The window shape.** In visualiser mode `win_fit_video` does not fit the window to the cover art, and
    picture in picture uses 16:9.

## 2. Design

### 2.1 Files and libraries

| File | Library or program | Content |
| --- | --- | --- |
| `src/play/vis_dsp.c`, `vis_dsp.h` | `conq_vis` | FFT, bands, smoothing, peaks, auto gain, bass, beat, layouts, the ASCII cell grid, the cover colours, the clock model. No Bare, no Windows headers. |
| `src/play/vis_feed.c`, `vis_feed.h` | `conq_vis` | The sample reader: ring buffer, worker thread, the source interface, the ffmpeg source (through `plat_proc.h`, `plat_file.h`, `plat_sync.h`). |
| `src/play/vis_opts.c`, `vis_opts.h` | `conq_vis` | The options: structure, defaults, parse, format, load, save. |
| `src/play/vis_ascii.c` | `conq_vis_draw` | The ASCII renderer (Bare). |
| `src/play/vis_particles.c` | `conq_vis_draw` | The Particles renderer (Bare). |
| `src/play/vis_draw.h` | `conq_vis_draw` | `VisFrame`, `vis_ascii_draw`, `vis_particles_draw`, `vis_draw_free`. |
| `src/play/shaders/vis_*.glsl`, `src/play/generated/vis_shaders.h` | `conq_vis_draw` | The shaders and their compiled header (`bare_add_shaders`). Commit the header: a machine without glslc and shadercross uses it. |
| `src/play/vis.c`, `vis.h` | ConquerorPlayer | The controller: when the visualiser is active, the feed, the clock, the cover art, direct mode, the statistics, the client message. |
| `src/play/vis_ui.c` | ConquerorPlayer | The tab "Visualiser". |
| `tools/vis_demo.c` | `vis_demo` (not installed, `EXCLUDE_FROM_ALL`) | A Bare window that draws the visualiser of a file on Bare's clock, with no mpv. It makes `BARE_CAPTURE` and `BARE_RECORD` results that are the same on each run. |
| `tests/test_vis.c`, `tests/test_vis_ffmpeg.c` | `test_vis`, `test_vis_ffmpeg` | Headless tests. |
| `cmake/vis.cmake` | | The targets above. `CMakeLists.txt` gets one `include(cmake/vis.cmake)` line after the ConquerorPlayer target, and ConquerorPlayer gets the new sources and libraries there (`target_sources`, `target_link_libraries`). |

Small exact edits in files that are there: `src/play/play.c`, `src/play/ui.c`, `src/play/ui.h`,
`src/play/opts.c`, `src/play/opts.h`, `src/plat/plat_player_window.h`, `src/plat/win/player_window.c`,
`CMakeLists.txt`, `THIRD_PARTIES.md`, `README.md`, the task list, the work log. The two window functions go in
`player_window.c`, because the three window handles are private there. This file belongs to the player, not to
another workflow. Read it again just before the edit.

### 2.2 Analysis (`vis_dsp`)

- `vis_fft(re, im, n)`: the radix-2 FFT of `ascii.c`. `vis_spectrum(samples2048, mag1024)`: Hann window, magnitude
  `* 4 / N` (a full-scale sine reads 1.0).
- `vis_band_db(mag, rate, nbands, db_out)`: `nbands` log bands from 40 Hz to 16 kHz (1 to 320). A band that is
  narrower than one bin reads between two bins. A wider band takes the maximum. Add 3 dB for each octave above
  1 kHz, as in `ascii.c`.
- `VisAnalyser` holds the state: `level[320]`, `peak[320]`, the gain, the bass envelope, the beat state.
  `vis_analyse(a, samples, rate, nbands, dt, opt, playing, out)` fills `VisAudio { level[], peak[], nbands, bass,
  beat, rms }`.
  - Level (changed 2026-12-18 for a stronger response): `v = clamp01(shape * (0.6 + 0.6 * motion))`, with
    `shape = clamp01((db + 42 + gain) / 36)` and `motion` the band against its own 0.5 s average, from -6 dB to
    +6 dB, smoothed over 5 bands. See `docs/notes/player-visualiser.md`. Rise: `level += (v - level) *
    min(1, dt * 60)`. Fall: `level *= exp(-dt * k)`, k = 20 (Fast), 12 (Normal), 6 (Slow). `dt == 0` sets the
    level at once.
  - Peaks: `peak = max(peak - dt * 1.0, level)`. Peak hold off: no peak marks.
  - Gain: Low -6 dB, Normal 0 dB, High +6 dB. Auto: a reference follows the largest band value of each frame
    (rise in 0.2 s, fall 4 dB each second). The gain is `-10 dB - reference`, in the range -12 dB to +24 dB.
    Silence does not change the gain.
  - Bass: the mean linear magnitude from 40 Hz to 150 Hz, an envelope (attack 10 ms, release 150 ms), divided
    by its own slow maximum, times the bass sensitivity (0.7, 1.0, 1.4), in the range 0 to 1.
  - Beat: the positive change of the bass energy. A beat starts when the change is more than 1.5 times its
    1-second average plus a small floor, and the last beat is 120 ms or more in the past. `beat` is 1 at the
    start and falls with `exp(-6 dt)`. All time constants use `dt`, so 30 and 60 frames each second agree.
- Layouts (pure functions, `ncols` 2 to 320):
  - `vis_layout_symmetric(level, nbands, out, ncols)`: `u = |2c - (ncols - 1)| / (ncols - 1)` (0 in the middle,
    1 at the two edges). The value is the band at `u * (nbands - 1)` (linear interpolation), smoothed with a
    3-tap filter (0.25, 0.5, 0.25), times the taper. The taper is 1 for `u <= 0.70`, then
    `cos^2((u - 0.70) / 0.30 * pi / 2)`, and exactly 0 at `u = 1`. Thus the bass is in the middle, the highs go
    to both sides, and the first and the last column are zero for each input.
  - `vis_layout_linear`: one band for each column, lows on the left (the old layout).
  - `vis_layout_ring(level, nbands, angle)`: the band for an angle. The angle 0 is the top. The two halves are
    mirror images, so the shape is continuous at the top and at the bottom.
- `vis_ascii_cells(...)`: fills the characters and a shade index for each cell of a grid, for the layout, the
  character set, mirror on or off, the peaks and the idle state. It is the logic of `draw_sound`, with the
  distance `d` from the middle row (mirror on), from the bottom row (mirror off), or from the ring radius
  (layout Ring; a cell is 0.6 wide and 1 high). It makes UTF-8 for the sets Blocks and Dots.
- Character sets: Dense (the ramp of `ascii.c`), Blocks (` ░▒▓█`, with `▁▂▃▄▅▆▇` for the bar ends), Dots
  (braille patterns U+2800 to U+28FF: 2 by 4 dots in each cell), Simple (` .:-=+*#%@`).
- `vis_cover_colours(rgba, w, h, out)`: reduce the picture to 32 by 32, make a histogram of 12 hues with the
  weight saturation times value, take the mean colour of the best hue as the primary colour and of the
  second-best hue (2 bins or more away) as the secondary colour. A grey picture gives `found = false`.
- `VisClock`: `vis_clock_step(c, mpv_pos, paused, speed, dt)` and `vis_clock_jump(c, pos)` (decision 4).

### 2.3 The sample reader (`vis_feed`)

```c
typedef struct VisSource {            /* where the samples come from: ffmpeg, or a test */
    bool (*open)(void *self, double start_seconds);    /* the samples from this time on */
    int  (*read)(void *self, int16_t *out, int max);    /* blocks. >0: samples, 0: the end, <0: error or cancel */
    void (*cancel)(void *self);                         /* from another thread: read returns soon */
    void (*close)(void *self);
    void (*free)(void *self);
    void *self;
} VisSource;

VisFeed *vis_feed_new(int rate);                         /* starts the worker */
void     vis_feed_open(VisFeed *f, VisSource src);       /* a new file: the feed owns src. A zero src: no file */
void     vis_feed_set_time(VisFeed *f, double t);        /* the play position, each frame (never blocks) */
int      vis_feed_window(VisFeed *f, double t, float *out, int n);  /* n samples with t in the middle, zeros
                                                            where there are none. Returns the real samples */
void     vis_feed_pause(VisFeed *f, bool paused);        /* hidden window: no reads */
bool     vis_feed_wait(VisFeed *f, double t, uint32_t ms);   /* tests and vis_demo: until t is in the buffer */
VisFeedInfo vis_feed_info(VisFeed *f);                   /* state, opens, closes, samples read, ring size */
void     vis_feed_free(VisFeed *f);                      /* cancels, joins the worker, frees */
bool     vis_ffmpeg_source(const wchar_t *file, int stream_index, int rate, VisSource *out);
bool     vis_find_ffmpeg(wchar_t *out, int cap);
```

- States: `VIS_FEED_NONE`, `STARTING`, `RUNNING`, `ENDED`, `FAILED`.
- One lock and one condition (`plat_sync.h`) guard the ring, the positions and the requests. The worker holds
  the lock only to copy a chunk (4,096 samples) and to read the requests. It never holds the lock in `read`,
  `open` or `close`. The UI thread never waits for ffmpeg: `vis_feed_window` and `vis_feed_set_time` only take
  the lock for a copy.
- Restart rule: decision 3. After the end of the file the state is `ENDED`, the buffer stays, and a window after
  the end is zeros. A seek back out of the buffer starts ffmpeg again.
- A failed `open` gives `FAILED`. The worker tries again only after `vis_feed_open` or a seek, and not more
  than one time in 150 ms. It never spins.
- The ffmpeg source: `vis_find_ffmpeg` looks at `CONQUEROR_FFMPEG`, then the folder of this program, then its
  parent folder when the folder of this program has the name `player` (the installed layout), then the absolute
  folders of `PATH`. It never looks in the current folder. The command line:
  `"<ffmpeg>" -nostdin -hide_banner -loglevel error -protocol_whitelist file,pipe -ss <t, 3 decimals>
  -i "<file>" -map 0:<stream index> -vn -sn -dn -ac 1 -ar 44100 -f s16le -` (`-map 0:a:0` when the index is
  not known). Quote each argument with the Windows rules (a local function, the same rules as `win_arg_append`
  in `src/util.c`; `conq_vis` does not link `splorer_core`). Flags: `PLAT_PROC_NO_WINDOW`,
  `PLAT_PROC_LOW_PRIORITY`, `PLAT_PROC_KILL_ON_CLOSE`, `PLAT_PROC_INHERIT`. The standard output is a pipe of
  64 KB. Read `src/vedit/run.c` to see how it gives the child an empty standard input and no standard error (do
  not edit it). `cancel` kills the process, so the blocked read returns. `close` frees the process and the pipe.
- The file: the property `path` of mpv. Text with `://` is not a file. Make a relative path absolute with the
  property `working-directory`. The file must exist (`plat_attrs`). The stream: the properties
  `current-tracks/audio/ff-index` and `current-tracks/audio/external-filename` (an external audio file is the
  input, with `-map 0:a:0`).

### 2.4 The controller (`vis.c`) and the edits in the player

- `ui.h`: `Track` gets `bool albumart, image;`. `play.c` `read_tracks` reads them.
- `vis.h`: `vis_init`, `vis_shutdown`, `vis_tracks_changed`, `vis_file_loaded`, `vis_seeked`,
  `vis_message(int argc, const char **argv)`, `vis_active`, `vis_view(BareVec2 size)`, `vis_set_option`,
  `vis_options`, `vis_feed_state_text`.
- `play.c` `pump`: `OB_TRACKS` calls `vis_tracks_changed`; `MPV_EVENT_FILE_LOADED` calls `vis_file_loaded`;
  `MPV_EVENT_SEEK` and `MPV_EVENT_PLAYBACK_RESTART` call `vis_seeked`; `MPV_EVENT_CLIENT_MESSAGE` with the first
  argument `conqueror-vis` calls `vis_message`. `main` calls `vis_init` after `start_mpv` and `vis_shutdown`
  before `mpv_terminate_destroy`. `win_fit_video` and `win_pip`: decision 12.
- Active: audio-only (decision 1) and the style is not "Off" and mpv is not idle. Between two files of a
  playlist, keep the old state until the track list of the new file arrives (no flash).
- A change of the active state calls `vis_direct(bool)`: `plat_playwin_set_direct`, `bare_window_frames(on_frame
  or NULL)`, `bare_background` (opaque black or clear). `play.c` gives `vis.c` a small function for this, because
  `on_frame` is there.
- `plat_player_window.h` and `player_window.c` get two functions:
  `void plat_playwin_set_direct(bool on)` (hides or shows the video window and the face window with
  `ShowWindow`, and keeps `follow_overlay` and `plat_playwin_mouse_inside` correct in both modes), and
  `bool plat_playwin_shown(void)` (decision 6: `IsIconic`, `IsWindowVisible`, `DWMWA_CLOAKED`).
- Each frame (`vis_view`, the first child of the root stack in `ui_frame`, below all controls):
  1. Read the clock (decision 4) and call `vis_feed_set_time`.
  2. Get the window of samples, run `vis_analyse` with the number of bands that the layout needs.
  3. Draw the style (`vis_ascii_draw` or `vis_particles_draw`) in a box of the full size with the accessible name
     "Visualiser".
  4. `bare_continuous(true)` when the window is shown and (mpv plays, or the levels still fall, or the idle
     animation runs). Otherwise `bare_continuous(false)`. The idle animation uses `bare_wake_in(1 / 30)`.
- Pause: the levels fall. After 1 s the picture changes to the idle animation (a slow made-up spectrum at 45%
  brightness for ASCII; slow particles and a slow ring for Particles), when the option is on.
- Cover art: after `vis_file_loaded`, when a cover track is selected and `dwidth` is known, run the mpv command
  `screenshot-raw video` one time (`mpv_command_ret`). Reduce the picture on the CPU to 512 pixels or fewer on
  its long side, make a `BareImage`, call `vis_cover_colours`, free the node. Try 3 times in 3 frames, then use
  no cover. If mpv gives no picture when its window is hidden, use `bare_picture(path, .poster = true)` for the
  disc and the default colour. A new file frees the old image.
- Statistics: when `CONQUEROR_VIS_STATS` names a file, append one line each second: frames, mean, 95th
  percentile and maximum frame time, analysis time, feed state, real samples of the last window, clock error,
  restarts. The checks use this. The file is written only where the variable says.
- `opts.h` gets `bool opts_state_file(const wchar_t *name, wchar_t *out)` (the folder logic of `conf_path`, for
  another file name). `opts.c`: the tab enum gets `TAB_VISUALISER`, the tab row gets "Visualiser", the search
  field does not show on this tab, and `opts_panel` calls `vis_options_tab()` of `vis_ui.c`. Share the chip
  helper through `opts.h` (`opts_chip`), do not copy it.

### 2.5 The ASCII style (`vis_ascii.c`)

- The grid: the character size from the option Density (8, 11 or 15 points; a cell is 0.6 wide and 1 high),
  320 columns and 140 rows at most, 16 pixels of margin. Draw each row as one `bare_paragraph` with one span for
  each run of one colour (`row_text` of `ascii.c`). Reduce each colour to 6 levels for each channel, so a row
  has few spans.
- Font: `BARE_MONO` for Dense and Simple. Check with a capture that `BARE_MONO` has the glyphs of Blocks and
  Dots with the same advance. If it does not, load `CascadiaMono.ttf` from the Windows fonts folder
  (`load_system_font` in `play.c`) for these two sets. If no font with these glyphs is there, the tab does not
  show that set.
- Colours: White, Green, Amber (the tints of `ascii.c`), Spectrum (the 4-stop gradient of `ascii.c` across the
  bands), Aurora (a second gradient: teal, blue, violet), Cover art (a gradient from the primary colour to the
  secondary colour of the cover; Spectrum when there is no cover or it is grey). In the layout Symmetric the
  gradient follows `u`, so the colours are symmetric too.
- Glow: a pass shader (`vis_glow.glsl`) draws a soft shape of the same levels behind the characters, into a
  canvas of half the size of the window. The levels go to the shader as a texture of `ncols` by 1 pixels
  (`bare_texture`, `bare_image_update` each frame; red is the level, green is the peak). The glow is 35% of the
  colour at most.
- Mirror off: the bars rise from the bottom row. Layout Ring: mirror has no effect, and the tab shows it as not
  available.

### 2.6 The Particles style (`vis_particles.c`)

All parts are our own code. The camera looks along +z with a field of view of 60 degrees.

1. **Canvases**: the scene is `BARE_RGBA16F` at the pixel size of the window (2560 by 1440 at most, larger
   windows use a scale). Make the canvases again when the size changes, and free the old ones.
2. **Background** (`vis_bg.glsl`, a pass): a dark radial gradient with a little of the primary colour.
3. **Particles** (`vis_particles.glsl`, a program for `bare_draw`, additive blend): each particle is an instanced
   quad of 4 vertices (a strip). The vertex half makes the position from a hash of `gl_InstanceIndex`: x and y in
   a box around the axis, `z = far - mod(seed * depth + travel * (0.6 + 0.8 * seed2), depth)`. The CPU keeps one
   number, `travel += dt * speed`, with `speed = 0.35 + 2.2 * bass + 1.2 * beat`, smoothed over 0.12 s. Thus
   the particles move to the camera, and faster on the beat, with no state for each particle. A small sine drift
   in x and y adds life. The size follows the perspective. The brightness fades in at the far end and fades
   out near the camera. Counts: 2,000, 6,000, 16,000. If a draw with instances and no instance data does not
   work, give a constant array of seeds (16 bytes for each particle).
4. **Ring** (`vis_ring.glsl`, a program): 64 bands for each half, from `vis_layout_ring`, in the uniform block.
   Line: a triangle strip of 257 pairs between the base radius and the base radius plus the amplitude, with a
   smooth curve through the bands (Catmull-Rom in the vertex half) and a bright edge. Bars: 128 instanced
   quads. Dots: 128 instanced discs at the ends of the bars. Draw three layers: two coloured layers behind with
   more smoothing in time and a scale of 1.15 and 1.30, and a white layer in front.
5. **Disc** (`vis_disc.glsl`, a program): a circle with a soft edge and a thin rim. It shows the cover art (the
   texture, cut to the circle) or a plain gradient of the primary colour. The radius is
   `0.21 * min(w, h) * (1 + 0.06 * bass)`.
6. **Camera shake**: an envelope rises on a beat when the bass is more than 0.6, and falls with `exp(-8 dt)`.
   The offset is smooth noise at 9 Hz to 13 Hz in x and y, 1.2% of the height at most, plus a very small roll.
   It moves the particles, the ring and the disc. Off: the option, or decision 11.
7. **Bloom and output**: `vis_bloom.glsl` (bright pass and half size), `vis_blur.glsl` (separable Gaussian
   blur, two passes at half size and two at quarter size), `vis_post.glsl` (scene plus bloom, tone map,
   vignette, a little grain from `bare_blue_noise`) into an `BARE_RGBA8` canvas. A `bare_box` with `.image`
   shows it.
8. Colours: Cover art (the two cover colours; Blue when there is no cover or it is grey), Blue, Violet, Pink,
   Amber, Green, White. Each fixed colour has its own secondary colour.

Projects to study (technique only): search for open-source "audio visualizer" projects with a circular spectrum
and a particle field for three.js, WebGL, GLSL, Processing and C++. The design note must list each project that
the coder really read: its URL, its commit or date, and its license. Read at least three.

### 2.7 The options and the wording

File keys and values (the first value is the default). Unknown keys and values are ignored.

| Key | Values | Label in the tab | Choices in the tab |
| --- | --- | --- | --- |
| `style` | `ascii`, `particles`, `off` | Style | ASCII spectrum, Particles, Off |
| `sensitivity` | `auto`, `low`, `normal`, `high` | Sensitivity | Auto, Low, Normal, High |
| `idle` | `yes`, `no` | Idle animation on pause | On, Off |
| `ascii-layout` | `symmetric`, `linear`, `ring` | Layout | Symmetric, Left to right, Ring |
| `ascii-chars` | `dense`, `blocks`, `dots`, `simple` | Characters | Dense, Blocks, Dots, Simple |
| `ascii-colour` | `spectrum`, `white`, `green`, `amber`, `aurora`, `cover` | Colour | Spectrum, White, Green, Amber, Aurora, Cover art |
| `ascii-mirror` | `yes`, `no` | Mirror | On, Off |
| `ascii-density` | `normal`, `fine`, `large` | Density | Fine, Normal, Large |
| `ascii-fall` | `normal`, `fast`, `slow` | Fall speed | Fast, Normal, Slow |
| `ascii-peaks` | `yes`, `no` | Peak hold | On, Off |
| `ascii-glow` | `yes`, `no` | Glow | On, Off |
| `particles-colour` | `cover`, `blue`, `violet`, `pink`, `amber`, `green`, `white` | Colour | Cover art, Blue, Violet, Pink, Amber, Green, White |
| `particles-count` | `normal`, `few`, `many` | Particles | Few, Normal, Many |
| `particles-ring` | `line`, `bars`, `dots` | Ring | Bars, Line, Dots |
| `particles-bass` | `normal`, `low`, `high` | Bass sensitivity | Low, Normal, High |
| `particles-shake` | `yes`, `no` | Camera shake | On, Off |

The tab shows the heading "Visualiser", the row Style, then only the rows of the chosen style, then "Reset to
defaults". Each row is a label and a group of chips with the role radio (`opts_chip`). One line of help under
the heading: "Shows for files with no video." Status lines, only when they apply: "ffmpeg was not found. The
visualiser cannot follow the sound." and "The visualiser cannot follow this source." Write these strings and
the table in `docs/notes/player-visualiser-wording.md`, in the form of `docs/notes/media-wording.md`.

`vis_opts.c`: `vis_opts_defaults`, `vis_opts_set(o, key, value)` (false for an unknown key or value),
`vis_opts_format(o, text, cap)`, `vis_opts_parse(o, text)` (lines of 256 characters at most, CR LF and a BOM
accepted, `#` comments), `vis_opts_load(o, file)` (reads 64 KB at most), `vis_opts_save(o, file)` (decision 7).

## 3. Steps

### Step 1 (hard: a worker thread, a child process, pipes): the core library and its tests

Files: `src/play/vis_dsp.c`, `src/play/vis_dsp.h`, `src/play/vis_feed.c`, `src/play/vis_feed.h`,
`src/play/vis_opts.c`, `src/play/vis_opts.h`, `tests/test_vis.c`, `tests/test_vis_ffmpeg.c`, `cmake/vis.cmake`,
`CMakeLists.txt` (one include line), `docs/notes/player-visualiser.md` (the sections "The samples" and "The
analysis").

1. Write `conq_vis` as in 2.2, 2.3 and 2.7. It links `conqueror_plat` only. It has no Bare code and no Windows
   headers (`check_plat` must pass).
2. Write `test_vis` (ctest name `vis`), with no ffmpeg:
   - FFT: an impulse gives a flat spectrum; a full-scale sine on bin k gives a peak of 1.0 (2% tolerance) on
     bin k.
   - Bands: the edges rise from 40 Hz to 16 kHz; sines of 100 Hz, 1 kHz and 10 kHz give the largest value in
     the correct band for 64, 128 and 320 bands; the tilt is 3 dB for each octave; no value is NaN for 1 band
     and for 320 bands.
   - Smoothing and peaks: fast rise, the three fall speeds, `peak >= level`, `dt == 0`.
   - Auto gain: a signal at -30 dB reaches a top level of 0.7 or more in 3 s; silence keeps the gain in its
     range; a full-scale signal stays at 1.0 or less.
   - Bass and beat: a made-up kick at 120 beats each minute for 10 s gives 19 to 21 beats at `dt` 1/60 and at
     1/30; silence gives 0; a constant sine gives 1 at most.
   - Symmetric layout: for inputs all ones, random, and bass only, with 2, 3, 80, 81 and 320 columns: the first
     and the last column are exactly 0, column i equals column n-1-i, the bass-only input has its maximum in the
     middle, and the constant input changes by a small bound between two columns (a smooth taper).
   - Linear layout equals the bands. Ring layout: the same value on both sides of the top and of the bottom.
   - ASCII cells: mirror symmetry of the rows, only characters of the chosen set, an empty centre in Ring.
   - Clock: follows a clock that moves in steps of 50 ms with an error below 20 ms, jumps on a seek, holds on
     pause, has slope 2 at speed 2.
   - Cover colours: a red picture, a grey picture, a picture of two colours.
   - Options: the defaults; each value of each key through format and parse; unknown keys, garbage, long lines,
     CR LF and a BOM; save and load in a folder under `%TEMP%`; a missing file; a file of 1 MB of garbage.
   - The feed with a made-up source (sample i has a value that tells i):
     sequential windows are correct; a short seek forward makes no restart; a far seek forward and a seek back
     make one restart each and give correct samples; a source of 3.2 s gives zeros after its end, the state
     `ENDED`, and correct samples after a seek back; a source of 3 hours with the play position moved in large
     steps keeps the ring at 524,288 samples and never reads more than 6 s plus one chunk after the play
     position (back-pressure); `vis_feed_pause(true)` stops the reads; a source whose `read` never returns lets
     `vis_feed_free` return in 2 s; a source whose `open` fails gives `FAILED` and 10 opens or fewer in 1 s;
     after 200 random seeks the number of opens equals the number of closes.
3. Write `test_vis_ffmpeg` (ctest name `vis_ffmpeg`, `SKIP_RETURN_CODE 77`, `TIMEOUT 180`): it returns 77 when
   `vis_find_ffmpeg` finds nothing. It makes a folder `%TEMP%\conq-vis-<process id>` and, with ffmpeg, a WAV
   file of 12 s (a 1 kHz sine at -20 dB and one full-scale click at 5.000 s), then FLAC, MP3, M4A and Opus
   copies (skip a format that this ffmpeg cannot encode). For each file: from 0 the click is at 5.000 s
   (5 ms for WAV and FLAC, 30 ms for the others); after a start at 4.2 s the click is at the same time; a
   position after the end gives zeros and `ENDED`. Also: a file name with a space, `&`, `(1)` and non-ASCII
   letters; a text file with the extension `.mp3` gives `FAILED`; after the test no ffmpeg process of the test
   runs (check by the process ids it started). Remove the folder at the end.

Checks: the build of `build-m4-audiovis` (Release) has no new warning; `ctest -C Release` passes, with `vis`
passed and `vis_ffmpeg` passed (not skipped) on this machine; `check_plat` passes.

### Step 2 (hard: Win32 windows, mpv events, the thread of the feed in the player): the player and the ASCII style

Files: `src/play/vis.c`, `src/play/vis.h`, `src/play/vis_ui.c`, `src/play/vis_ascii.c`, `src/play/vis_draw.h`,
`src/play/shaders/vis_glow.glsl`, `src/play/generated/vis_shaders.h`, `tools/vis_demo.c`, `cmake/vis.cmake`,
`src/play/play.c`, `src/play/ui.c`, `src/play/ui.h`, `src/play/opts.c`, `src/play/opts.h`,
`src/plat/plat_player_window.h`, `src/plat/win/player_window.c`, `docs/notes/player-visualiser-wording.md`,
`docs/notes/player-visualiser.md`.

1. Add `conq_vis_draw` and `vis_demo` to `cmake/vis.cmake`, with `bare_add_shaders(conq_vis_draw ...)`.
2. Write the two window functions (2.4). Check both modes: the mouse reaches the controls, the window moves,
   resizes, goes to full screen and to picture in picture, and minimizes and restores, with no stale window.
3. Write `vis.c` and the edits of 2.4. Write `vis_ascii.c` (2.5), `vis_ui.c` and the edits of `opts.c` (2.7).
   Until step 3, the style Particles draws the ASCII style (a temporary `vis_particles_draw` in `vis_ascii.c`).
4. Write `vis_demo`: `vis_demo <file> [key=value ...]`. It uses `vis_feed_wait` each frame, so a fixed clock
   gets the correct samples.
5. Write the wording note. Add the sections "When it shows", "Direct mode", "The options" and "Limits" to the
   design note.

Checks:
- Build and ctest as in step 1.
- Make the fixture `%TEMP%\conq-vis-fixture\mix.flac` with ffmpeg: a sweep from 40 Hz to 16 kHz (8 s), a drum
  beat (a 60 Hz burst each 0.5 s, 8 s), silence (4 s). Make `cover.mp3` (the same sound with an embedded
  coloured cover picture) and `clip.mp4` (a short video with sound).
- `vis_demo` with `BARE_CAPTURE` for each layout and each character set, and with `BARE_RECORD` (20 s) for the
  layout Symmetric. Look at the pictures: the sweep moves from the middle to both edges, the two edges stay
  empty, the drum beat shows in the middle, the silence shows the middle line.
- The real player with `CONQUEROR_STATE_DIR` under `%TEMP%`, `--input-ipc-server`, and `CONQUEROR_VIS_STATS`:
  `mix.flac` shows the visualiser; `clip.mp4` shows its normal picture; a playlist `mix.flac`, `clip.mp4`,
  `cover.mp3` changes mode at each file with no stale picture; the style "Off" shows the cover of `cover.mp3`.
  Through the IPC pipe: pause, seek +5, seek -5, seek to 60%, speed 2, speed 0.5, `playlist-next`, and
  `script-message conqueror-vis ascii-layout ring`. After each seek the statistics show a full window in 0.5 s
  or less and a clock error of 50 ms or less. An on-screen capture of each state (the window must not be
  covered).
- Change options in the tab with real keys (`tools/a11y_keys.ps1` shows how to send them), close the player,
  start it again: the options are the same, and `player-visualiser.conf` has them.
- Minimize the window for 20 s: the processor time of ConquerorPlayer and of its ffmpeg child grows by less
  than 1% of one core. Record the numbers.
- End the player from the task manager path (`Stop-Process` by its id): no ffmpeg process of this player stays.

### Step 3 (hard: a GPU pipeline of HDR canvases, instanced draws and passes on Bare; it can find a Bare fault): the Particles style

Files: `src/play/vis_particles.c`, `src/play/shaders/vis_bg.glsl`, `vis_particles.glsl`, `vis_ring.glsl`,
`vis_disc.glsl`, `vis_bloom.glsl`, `vis_blur.glsl`, `vis_post.glsl`, `src/play/generated/vis_shaders.h`,
`src/play/vis_draw.h`, `src/play/vis.c` (the cover image and the colours), `src/play/vis_ui.c`,
`cmake/vis.cmake`, `docs/notes/player-visualiser.md` (the sections "The Particles style" and "Projects that
were studied"), `THIRD_PARTIES.md` (only if section 6 applies).

1. Study three or more open-source projects for the technique. Record them in the design note.
2. Write the renderer and the shaders (2.6). Tune the constants with `vis_demo` captures.
3. A Bare change is allowed only if `bare_draw` or `bare_pass` cannot do a part of 2.6. Then make the smallest
   change in `..\Bare`, do not change its examples, and record it in the work log.

Checks:
- Build and ctest as in step 1 (the committed `vis_shaders.h` is the one that this build made).
- `vis_demo` with `BARE_CAPTURE` for the three ring styles, the three counts, a cover and no cover, and with
  `BARE_RECORD` (20 s) over the drum beat: the disc pulses, the particles go faster on each beat, the camera
  moves a little on strong beats and not at all with `particles-shake=no`. No logo and no name is in the
  picture.
- The real player: the checks of step 2 with `style=particles` (`cover.mp3` shows its cover in the disc and
  its colours; `mix.flac` shows the plain disc).
- Resize the window many times, and go to full screen and back: the picture has the correct size, and the
  memory of the process does not grow (compare the working set before and after 50 resizes).

### Step 4 (normal): the measurements, the recording, the documents

Files: `docs/notes/player-visualiser.md` (the section "Measurements"), `README.md` (one sentence in the player
section), `THIRD_PARTIES.md` (one sentence: the player also runs the bundled ffmpeg), the task list, the work log.

1. Record the real player (the screen area of its window, 30 s for each style) during real interactions: play,
   pause, seek, speed, track change, playlist next, a style change in the tab. Look at the recording. Keep the
   recordings under `%TEMP%`, not in the repository.
2. Measure with `CONQUEROR_VIS_STATS` at 1920 by 1080 and at full screen, for each style: the mean, the 95th
   percentile and the maximum frame time over 60 s. Measure the processor use of ConquerorPlayer and of ffmpeg
   (processor time over 60 s) for: each style while it plays, pause with the idle animation on and off, the
   window minimized, and a normal video (to show that a video costs the same as before). Write the numbers in
   the design note. Do not write a performance claim that was not measured.
3. Play a made-up file of 3 hours (`ffmpeg -f lavfi` sine and noise to Opus or MP3) for 3 minutes with seeks to
   2 h 50 min and back: the working set of the player stays in a band of 10 MB, and each seek gives a full
   window in 0.5 s or less.
4. Mark the task list item `[x]` with one line of result. Add the work log entry: changed, checked, open (the
   limits of decision 3 and decision 6, and the owner items below). Read each of the two files again just before
   each small edit.

Checks: all the numbers are in the design note; `ctest -C Release` passes; `git status` shows only the files
that this plan names; no file under `build*`, no capture and no recording is in the work tree outside ignored
folders.

## 4. Risks

- **Data loss: none for user files.** The feature opens media files for read only. It writes
  `player-visualiser.conf` (temporary file, then replace), the statistics file that an environment variable
  names, and test fixtures under `%TEMP%`. A damaged options file gives the defaults.
- **Threading.** One worker thread for the feed. Risks: a deadlock in `vis_feed_free` (the worker blocked in a
  pipe read: `cancel` kills the process first, then join), a race on the ring (one lock, copies only), a restart
  storm during a drag (150 ms limit), a stale restart after a new file (each request has a generation number;
  the worker drops samples of an old generation). The UI thread never waits for the pipe or the process. All
  mpv and Bare calls stay on the UI thread.
- **Processes.** ffmpeg must never stay after the player: `PLAT_PROC_KILL_ON_CLOSE` (a job object), and the
  check with `Stop-Process`. Each restart frees the old process and pipe (the test counts opens and closes).
- **Security.** The command line is built from quoted arguments and an absolute file path, so a file name
  cannot add an option. `-protocol_whitelist file,pipe` stops a playlist-like file that points to the network.
  ffmpeg is taken only from the named places, never from the current folder or from the folder of the media
  file. A hostile media file reaches the same decoders as in mpv; ffmpeg runs at the rights of the user, as
  mpv does. The client message can only set the options of the table in 2.7.
- **Windows.** Direct mode changes which window shows the picture. Risks: a stale face window after a mode
  change, a wrong hit test, a black frame at the change, a wrong state after minimize and restore. Step 2 checks
  each one. The video path is not changed when the visualiser is not active.
- **GPU.** A device with no float render targets or a lost device: when a canvas or a shader cannot be made,
  the Particles style falls back to the ASCII style with the glow off, and the tab says "Particles is not
  available on this device." (add this string to the wording note).
- **Glyphs.** The sets Blocks and Dots need a monospace font with these glyphs (2.5).
- **Sync.** MP3 files without a seek table and files with wrong time stamps can be more than 50 ms off after a
  seek in ffmpeg and in mpv in different ways. The test uses clean files. The design note records the limit.
- **Other sessions.** The work log, the task list, `README.md`, `THIRD_PARTIES.md` and `CMakeLists.txt` change
  under other tasks. Make one small exact edit in each, and read the file again just before the edit. If the
  build fails in a file of another task, wait one minute and build again (5 times at most), then report it.

## 5. What needs the owner

- A person listens and looks: the picture is in step with the sound on the real speakers and on a Bluetooth
  device (the scripted checks measure the clock and the samples, not the sound in the room).
- A Narrator pass over the tab "Visualiser".
- The owner's opinion of the look and of the defaults (the default style, the default colours).

## 6. If code is copied or closely ported

Only code under MIT, BSD, zlib, Apache-2.0 or GPL-3.0. Record the URL, the commit and the license at the top of
the file and in `THIRD_PARTIES.md`, and add the notice to the installer when the license asks for it
(another task has changes in `cmake/packaging.cmake` in this work tree: record the need in the work log and do not
edit that file). The port of `..\Bare\examples\ascii.c` is the owner's own code and needs no record.
