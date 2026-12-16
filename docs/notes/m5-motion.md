# Liquid motion: the system and its measurements

One motion system in `src/look.c` drives every animation in both appearances. This note gives the timings, the
rules and the frame times measured on 2026-12-16.

## Timings

| Style | Used for | Animation | Settles in |
| --- | --- | --- | --- |
| `fast` | Feedback: hover, press, focus, colours | Ease-out, 120 ms | 120 ms |
| `ui` | Controls that change shape, menus, sheets, toasts | Spring, response 0.18 s, damping 0.86 | About 180 ms to the eye |
| `panel_anim` | Panes and panels that open, close or resize | Spring, response 0.22 s, damping 0.9 | About 220 ms to the eye |
| `slide` | Indicators that travel (active tab, selection rail) | Spring, response 0.2 s, damping 0.78 | About 200 ms, a small bounce |

The player (`src/play/ui.c`) uses one fade of 140 ms. It is instant when Windows' Animation effects are off.

## Rules

- Every animation starts from where the element is now. A reversed input retargets without a jump.
- Rows and tiles are keyed by file ID. Bare frees the state of an element that is not drawn, so a row that
  comes back into view starts without animation, and a row never inherits another file's animation.
- A menu grows out of the control that opened it (`.pivot` in Bare). The context menu grows out of the pointer.
- Menus are at least their set width and grow to fit their widest label, because labels don't wrap.
- Reduced motion makes every style instant. Settings > Appearance > Motion chooses Follow Windows (Windows'
  Animation effects), Full or Reduced. Keyboard focus and hit targets never wait for an animation.
- Settings > Appearance > Glass > Opaque gives Liquid solid surfaces. Conqueror then doesn't read the desktop.
- Bare draws a frame only for input, a timer or a running animation. An animation stops when it is within a
  quarter of a logical pixel (and the same small step in colour, opacity and scale) of its target.

## Measurements

Debug build, 1280 × 800 window at 100%, on the real clock. The input came from `BARE_EVENTS`, and
`CONQUEROR_FRAMETIMES` logged each frame. "Drawing" is the time from the click until the last frame of the
animation. "Build" is the UI pass of each frame (median and 99th percentile of the run).

| Appearance | Action | Frames | Drawing | Frame interval | Build median / p99 |
| --- | --- | --- | --- | --- | --- |
| Normal light | View menu opens | 23 | 110 ms | 5.0 ms | 0.37 / 0.54 ms |
| Normal light | Preview pane opens | 68 | 335 ms | 5.0 ms | 0.36 / 0.54 ms |
| Liquid dark | More menu opens | 61 | 299 ms | 5.0 ms | 0.32 / 1.00 ms |
| Liquid dark | Preview pane closes | 68 | 335 ms | 5.0 ms | 0.24 / 0.92 ms |

Before the settle change, the preview pane drew for 440 ms and the Liquid menu for 440 ms; the last 100 ms or more
moved by less than a quarter of a pixel. The pane is within 3 px of its place after about 180 ms.

Idle, with no input for 8.5 s: Normal draws no frames. Liquid draws one frame each 2 s, when it reads the
desktop behind the glass (the "Screenshots work" mode). With opaque glass it reads nothing.

To measure again: run Conqueror with `CONQUEROR_FRAMETIMES=<file>` and `BARE_EVENTS` (for example
`200:move:1219:111; 201:down:1219:111; 202:up:1219:111`), without `BARE_FIXED_DT`. Bare keeps frames running
until the last scripted frame, then waits. The frames after the click are the animation. Real mouse movement over
the window also makes frames, so keep the pointer away from the window during a run.

Not measured here: a Release build, 150% and 200% scaling, and a 60 Hz display. The release pass does these.
