# M32: the Phonk style of the visualiser

## Goal

Conqueror Player shows the looks of popular phonk videos with the sound of any song. The code and all shapes are our own.

## Design

1. One engine draws all looks. A preset is one row of the table `LOOKS` in `src/play/vis_phonk.c`.
2. The parts are the background, the sparks, the outline with its echoes, the black shape with liquid, the letters or the
   cover, the text ring, the song time and the smoke.
3. The backgrounds are a pile of skulls, one large face, the cover, or black.
4. The passes are: distances, picture, zoom blur, bloom and output.

We looked at about 400 thumbnails of the channel. The videos are combinations of a small number of parts. Each preset takes one
value from each list.

| Part | Values |
| --- | --- |
| Outline (`ShapeId`) | Cat, bunny, horn, bat, bull, star, demon, upside down, planet, crown, diamond, ring |
| Background (`Back`) | Pile of skulls, large skulls, one skull, face, warrior, eye, two eyes, column of light, two-colour clouds, cover, black |
| Disc (`Disc`) | Empty, arcs, claws, medals, thorns, swirl, and the text ring |
| Start values | `FLUID` (liquid and smoke), `FLOOD` (strong light and blur), `SHARP` (thin lines and paper), `CALM` (quiet ring), `STAGE` (a scene) |
| Colour | Eleven tones |

To add a preset, add one name to `VIS_LOOKS` and one row to `LOOKS`. The build stops when a row at the end is missing.
"A different preset for each song" selects the preset from the title and the artist, so a song always has the same one.

The row Color changes all parts, also the face of Grin.

## Tests

`tests/test_vis.c` has the options. `tests/bare_player/visualizer_phonk.test` uses the rows in the hidden player.
`tools/vis_demo.c` shows one look (`style=phonk phonk-look=grin`). `BARE_RECORD` records it at 60 frames a second.

## Limits

- Linux and macOS were not built or tested with this style.
- The letters have only A to Z and digits. The text ring and the initials leave other characters out.

## The kick

The bass of phonk does not stop between the hits, so its level says nothing about them. `vis_analyse` finds the rise of the
energy against its least value of the last 0.12 s (`VisAudio.kick`). The kick goes up in about 0.05 s and then falls to 0, also
when the bass goes on.

We measured one video of the channel at 60 frames each second. These rules come from it:

- The ears rise in 3 to 4 frames and fall in a straight line to 0 in about 0.18 s.
- The light stays full for about 0.1 s after the peak and then falls more slowly than the ears.
- In Grin the disc grows by 1.1 only. The black shape around it grows by 1.4 (`swell` in `Shape`).
- The camera smears the picture along its own move (`move` in `vis_zoom.glsl`).
- Four hits in 1.2 s keep the light at 62% or more, so the window does not flash more than three times each second.

The face is a table of points (`FACE_SHAPE` and `FACE_POINT` in `vis_phonk.c`). The shader reads them as data. Do not put them
into the shader as constants: the shader compiler then needs many minutes.
