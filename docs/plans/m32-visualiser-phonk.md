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

## The outline and the kick

The first version made the ears from a fixed shape and the kick. The ears then fell to 0 after each hit. The videos do not do
that. Free presets for Avee Player (`.viz` files, a ZIP with `scene.json`) show the method. We read their values only as data. No
file and no picture from them is in Conqueror.

- The outline is the spectrum of the bass around the disc, and the other half is its mirror image. The low notes are at the top.
- So the note decides the place of the ears. A held note holds them, and a note that slides moves them.
- `vis_ring` makes four spectra from windows of 0.100, 0.131, 0.151 and 0.200 s. The shader paints them over each other: light,
  black, light, black. On a hit the short windows are larger, so a thick light edge shows. On a held note only a line stays.
- `SHAPES` in `vis_phonk.c` has the frequency range of each shape. We found the range of the cat ears (30 to 128 Hz) from one
  video and the same song as a file.
- The outline follows a hit in one frame and falls with a time constant of 0.14 s. A quiet note is lifted. Only silence is a disc.
- The camera, the zoom and the light follow `R.punch`: the level of the note, and `VisAudio.kick` for the start of a hit.
- Four hits in 1.2 s keep the light at 62% or more, so the window does not flash more than three times each second.
- The camera smears the picture along its own move (`move` in `vis_zoom.glsl`).

The face is a table of points (`FACE_SHAPE` and `FACE_POINT` in `vis_phonk.c`). The shader reads them as data. Do not put them
into the shader as constants: the shader compiler then needs many minutes.
