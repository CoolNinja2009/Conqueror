# Memory of Conqueror

`tools/measure_memory.py` measures the app at rest on a hidden desktop, for each look, with an empty state folder. All values are in MB.

## Results of 2026-12-26

NVIDIA card, driver in the process, window 1280 x 800, the median of three runs, 10 seconds after the start.

| Look | Home: private | In RAM | Card | Shared | Folder of 300 files: private | In RAM | Card | Shared |
|---|---|---|---|---|---|---|---|---|
| Ink | 49 | 23 | 0 | 0 | 43 | 18 | 0 | 0 |
| Normal | 175 | 65 | 52 | 29 | 161 | 59 | 48 | 27 |
| Paper | 174 | 65 | 52 | 29 | 161 | 59 | 48 | 27 |
| Liquid | 215 | 77 | 61 | 30 | 192 | 68 | 54 | 27 |
| Compact | 209 | 79 | 60 | 30 | 197 | 72 | 54 | 29 |
| Nexus | 192 | 68 | 64 | 30 | 184 | 65 | 61 | 29 |
| Ember | 191 | 68 | 64 | 30 | 184 | 64 | 61 | 29 |

Normal with *Drawing* on Processor needs about 57 MB on Home (one run). After two rounds through all seven looks, Ink needs 64 MB and nothing on the card.


- **Private** is memory that only Conqueror can use. **In RAM** is the part of it that is in RAM (private working set).
- **Card** is memory of the graphics card. **Shared** is memory of the PC that the card uses.

## What the memory is

- The driver of the graphics card is most of it. In Normal it needs about 85 MB of private blocks, 34 MB of changed pages in its DLLs,
  50 MB on the card and 27 MB of shared memory. The lists, names and icons of Conqueror are small next to it.
- Liquid needs more, because glass has its own pictures of the window and of the desktop.
- What stays without the driver is about 50 MB: 23 MB of changed pages in the programs of Windows and Conqueror, the pictures of the
  window and of the letters, and the workers.

## How a window needs no graphics card

`bare_window_cpu(true)` of Bare makes no GPU device, or closes the one that is there. The processor then draws the window (`soft.c` in Bare).

1. A look asks for it with the theme part `drawing: processor` (`look_draws_on_processor` in `src/look.c`). Glass needs the card, so
   Liquid never does. High contrast keeps it.
2. The GPU device is made before the saved state is read. So an empty file `processor` in the state folder tells a start what the last
   look was (`ui_theme_note_start`). The process that waits for the next start is made again when this changes.
3. Only two views need the card: the large Git timeline and the large storage graph. It starts for them, and goes 4 seconds after their
   last picture. The strips above the list use boxes in place of the shader.
4. Only rows of pixels that changed are drawn again.
5. Windows ignores GDI in a window that had a flip model swap chain. So after a live change to the processor, the pictures go to a child
   window that the mouse does not see (`picture_pane` in Bare). A start with the processor does not need it.

Bare does this on Windows only. On Linux and macOS the part has no effect.

## Speed

| | Start to the second frame | Time between frames in a scroll, 1280 x 800: middle, 99% | The same, 2560 x 1440 |
|---|---|---|---|
| Ink (processor) | 79 to 111 ms | 5.25 ms, 5.6 ms | 5.25 ms, 6.0 to 6.9 ms |
| Normal (card) | 276 to 302 ms | 5.00 ms, 5.2 ms | 5.00 ms, 5.2 ms |

The screen has 200 Hz, so 5.0 ms is the limit. A scroll in Ink uses the processor more than one in Normal at large window sizes.

