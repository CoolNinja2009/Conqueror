# M32: the Phonk style of the visualiser

## Goal

Conqueror Player shows the looks of popular phonk videos with the sound of any song. The code and all shapes are our own.

## Design

1. One engine draws all looks. A look is one row of the table `LOOKS` in `src/play/vis_phonk.c`.
2. The parts are the background, the sparks, the outline with its echoes, the black shape with liquid, the letters or the
   cover, the text ring, the song time and the smoke.
3. The backgrounds are a pile of skulls, one large face, the cover, or black.
4. The passes are: distances, picture, zoom blur, bloom and output.

| Look | Main parts |
| --- | --- |
| Liquid | Gold light, liquid in the shape, smoke, skulls |
| Hyper | Green light, strong zoom blur |
| Neon | Red light, thin white outlines, echoes |
| Grin | Green ring in the mouth of a red stone face with a wide grin |
| Text ring | White outline, title and artist round the ring, the cover as background |
| Halo | Thin red ring, much smoke, black background |
| Chrome | Orange light, metal ring, skulls |

The row Color changes all parts, also the face of Grin.

## Tests

`tests/test_vis.c` has the options. `tests/bare_player/visualizer_phonk.test` uses the rows in the hidden player.
`tools/vis_demo.c` shows one look (`style=phonk phonk-look=grin`). `BARE_RECORD` records it at 60 frames a second.

## Limits

- Linux and macOS were not built or tested with this style.
- The letters have only A to Z and digits. The text ring and the initials leave other characters out.
