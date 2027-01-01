# Player visualiser wording and manual test

Wording is sentence case, no exclamation marks, and matches the strings in the app (`src/play/vis_ui.c`,
`src/play/vis.c`). The plan is `docs/plans/m4-audio-visualiser.md` (section 2.7). The design note is
`docs/notes/player-visualiser.md`.

The rules for all areas are in `docs/notes/product-voice.md`.

## Wording

### The tab "Visualizer" of the options panel

| Where it appears | Text |
| --- | --- |
| Tab button in the options panel (Ctrl+,) | Visualizer |
| Heading of the tab | Visualizer |
| Help line under the heading | Shows for files with no video. |
| Button at the end of the tab | Reset to defaults |
| Line under the row Mirror, when the layout is Ring (the chips are disabled) | Not available with the layout Ring. |
| Accessible name of the scroll area of the tab | Visualizer |
| Accessible name of the picture of the visualiser (role image) | Visualizer |

The tab shows the switch "Show the visualizer", the library, then only the settings of the chosen visualizer, then "Reset to defaults".
With the switch off, the library does not show. Each row is a label above a group of chips. The chips have the role radio. Tab and Shift+Tab
move between the chips, and Enter or Space selects one.

### Status lines

A status line shows under the help line only when it applies.

| State | Text |
| --- | --- |
| No ffmpeg was found (`vis_find_ffmpeg`) | ffmpeg wasn't found. The visualizer can't follow the sound. |
| The source is not a local file (a network stream, an archive, an EDL), or ffmpeg cannot read it | The visualizer can't follow this source. |
| The device cannot make the canvases or the shaders of the style Particles (the picture uses the ASCII style with no glow) | The folder 3D isn't available on this PC. |
| The same for the style Phonk | The folder Phonk isn't available on this PC. |
| The same for the style Custom | Visualizers from files aren't available on this PC. |
| "A different preset for each song" is on (below the presets, first line) | This song uses `<preset>`. |
| "A different preset for each song" is on (below the presets) | Each song has its own preset now. Turn this off below to use the preset that you select. |

### The library

| Where it appears | Text |
| --- | --- |
| Switch | Show the visualizer |
| Heading of the folders | Library |
| Folders | ASCII, 3D, Phonk, NCS, Shapes, My visualizers, and the folders of the user |
| Buttons below the folders | Add a file…, Open folder |
| Line below the buttons | A visualizer is one .cqvis file. It only draws: it can't open your files or use the internet. |
| Heading of the settings, and the Export menu | `<folder>` · `<name>` |

### Visualizers from files

The source is `src/play/vis_list.c`. The errors of a file come from `src/play/vis_script.c` and start with the file and the line.

| Where it appears | Text |
| --- | --- |
| Button of a built-in visualizer | Make a copy to change |
| Button of a file of the user | Edit |
| After the button | Made by `<author>` |
| Help line, file of the user | Save the file and the player shows the change at once. To share it, send the file. |
| Button below changed settings | Reset this visualizer |
| Over the picture, after an error | This visualizer has an error |
| Below the error, when a saved file cannot start | The last correct version shows until you correct the file. |
| The chosen file is not there | `<file>` isn't in the folder of your visualizers. |
| After a copy | Copied. Choose Edit to change it. |
| A file that cannot be added | Couldn't use this file. `<reason>` |
| Export after an error | This visualizer has an error. Choose a different one. |

### The options

The file is `player-visualiser.conf` in the state folder of the player (`%LOCALAPPDATA%\Conqueror`, or
`CONQUEROR_STATE_DIR`). The first value is the default. The tab shows the choices in the order of the last column.

| Key | Values | Label in the tab | Choices in the tab |
| --- | --- | --- | --- |
| `style` | `ascii`, `particles`, `phonk`, `custom`, `off` | Library | The folders ASCII, 3D, Phonk and the folders of files; off is the switch "Show the visualizer" |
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
| `phonk-look` | The 52 values of `src/play/vis_looks.h` | Preset | The 52 labels of `src/play/vis_looks.h`, four in a row |
| `phonk-picture-size` | `normal`, `large`, `largest` | Picture size | Normal, Large, Largest (only for a face) |
| `phonk-picture-place` | `middle`, `higher`, `lower` | Picture position | Higher, Middle, Lower (only for a face) |
| `phonk-change` | `no`, `yes` | A different preset for each song | On, Off |
| `phonk-colour` | `look`, `cover`, `gold`, `red`, `green`, `blue`, `violet`, `white` | Color | From the preset, Cover art, Gold, Red, Green, Blue, Violet, White |
| `phonk-centre` | `letters`, `cover`, `none` | Center | Initials, Cover art, Nothing |
| `phonk-timer` | `yes`, `no` | Song time | On, Off |
| `phonk-smoke` | `yes`, `no` | Smoke | On, Off |
| `phonk-camera` | `yes`, `no` | Camera moves | On, Off |

The chips Blocks and Dots show only when a font with these characters is available (JetBrains Mono, else
Cascadia Mono). The style Particles shows no logo and no name.

### Script messages

A script or the IPC pipe can set an option: `script-message conqueror-vis <key> <value>`, for example
`script-message conqueror-vis ascii-layout ring`. `script-message conqueror-vis reset` sets the defaults. The
player keeps the change in `player-visualiser.conf`.

## Manual test

Use a disposable folder under `%TEMP%`. Set `CONQUEROR_STATE_DIR` to a temporary folder.

1. Open an audio file with no cover (for example a FLAC file). Make sure that the visualiser shows behind the
   controls.
2. Move the mouse over the controls. Make sure that the controls show and take clicks.
3. Pause. Make sure that the bars fall. After 1 s, make sure that the idle animation shows (when Windows
   animations are on).
4. Seek with the arrow keys and with the seek bar. Make sure that the picture follows the sound.
5. Open a video file. Make sure that the normal picture shows, with no visualiser.
6. Open an audio file with a cover picture. Make sure that the visualiser shows. Set the style Off. Make sure that
   the cover picture shows.
7. Open the options panel (Ctrl+,) and the tab Visualiser. Change options with Tab and Space. Close and open the
   player again. Make sure that the options stay.
8. Set the layout Ring. Make sure that the row Mirror is disabled and shows "Not available with the layout Ring."
9. Move, resize, maximize and minimize the window, use full screen and picture in picture. Make sure that no stale
   picture shows.
