# Swarm

Swarm is a music visualizer with up to four million particles in 3D. Two programs show it:

- Conqueror Player (Windows): Options > Visualizer > Swarm. `cmake/vis.cmake` compiles the files of this folder into the player, and `src/play/vis_swarm.c` connects them.
- `Swarm.exe`, a small test program with its own build. The setup program does not have it.

Both use `show.c`, and both use the settings, presets and shapes in `%APPDATA%\Conqueror\Swarm`.

In the player, the keys have Alt: Alt+S opens the settings, Alt+L lists the shapes, Alt+M changes between Mild and Intense, and Alt+H shows all keys. The wheel changes the volume, so the picture has no zoom there. A file of more than 30 minutes and a stream have no map of the song: the swarm reacts to the sound, without the explosions. Export makes an MP4 with the settings, shape, plan and camera of that moment. The hidden renderer reads the whole song first, and it writes no settings.

The rest of this page is about the test program.

## How it works

- Each particle has a place and a speed. The graphics card moves all of them in each frame. The forces are a spring to a form, a flow, the pressure of the gas, each kick, and the mouse.
- Each particle hears one frequency. It moves and gives light when that frequency plays.
- A grid of 96 x 96 x 96 cells counts the particles. It gives the pressure, the shadows and the fog.
- Swarm reads the full song before it starts to play. It finds the parts and the drops (`song.c`). Parts that sound alike get the same colors.
- There are 439 forms. Nine are in the shader: Star, Galaxy, Ocean, Knot, Helix, Flower, Being, Cover (the picture in the song file) and Name (the title of the song). The other 430 are shapes that the processor makes as points (`shapes*.c`): animals, people, plants, vehicles, things, buildings, surfaces, knots, fractals, attractors and more.
- A song gets a new form about each 12 seconds and at each drop. No form comes two times in one song.
- Before a drop, the particles become one of eight things: a black hole, a string, a crystal, a storm, a shell, a tunnel, three balls or a wall. The explosion has five kinds.
- `song.c` gives each drop a value for its force. A heavy drop throws the particles fast and far. A light drop gives a small and slow burst.
- Intense: each peak of the loudness explodes too. The next peak sets the speed: the form is back before it. There are none in the 1.9 seconds of a build-up and in the first second after a drop.
- Mild: only the drops and the hardest bass hits explode, with 3.6 seconds or more between them.

## Settings

Press S. No setting needs a change of the source. A change shows at once, and Swarm saves it.

- **Mild** and **Intense** change only how often and how hard the song explodes. The other choices stay. M changes between them.
- The groups have 94 settings: explosions, build-ups, shapes, sound, motion, camera, light, colors, own colors and the program. The search field finds them. Reset gives one value its start value.
- **Surprise me** makes a new look. **Undo** (Ctrl+Z) goes back, up to 40 steps.
- **Presets** keeps looks with a name. **Copy as text** puts all settings on the clipboard for a friend, and **Paste** reads them.
- The stars in the list of shapes (L) mark favorites. "Only shapes with a star" uses only these. My shapes has a switch for each group of shapes.

The folder of the user (My shapes > Open the folder) has text files. Swarm reads a changed file again in about one second:

| File | What it has |
|---|---|
| `settings.txt` | One line `name = value` for each setting, with its range and its meaning |
| `presets/<name>.txt` | The same for a preset. Put the file of a friend here before you start Swarm |
| `shapes/` | Own shapes: OBJ and STL models, pictures (PNG, JPG, BMP), points (XYZ, CSV) |
| `shapes/words.txt` | Each line is a shape |

To add a shape, drop its file on the window. Swarm copies it into the folder. A picture is bright where the particles are. Swarm turns a dark drawing on white around. Swarm reads 300 own shapes at most, and no file above 200 MB.

## Keys

| Key | Action |
|---|---|
| H | Show the keys |
| S | The settings |
| M | Mild or Intense |
| Ctrl+Z | Undo a change of the settings |
| N, B | The next or the previous form |
| L | The list of all forms, with a search field. Enter selects the first result |
| R | New forms for this song |
| 1 to 9 | Select one of the first nine forms |
| C | Change the colors |
| A | Let the song select the form and the colors again |
| P | Change the number of particles (260,000, 1, 2 or 4 million) |
| Right mouse button | Pull the particles. Hold Shift to push them |
| Drag, wheel | Turn the camera, go nearer |
| Space, Left, Right, Up, Down | Pause, 5 seconds back or forward, volume |
| F | Full screen |

Drop a song on the window to play it.

## Add a shape to the program

1. Write a function in `shapes_life.c`, `shapes_things.c` or `shapes_math.c`. It gets a `Kit` and makes the shape from balls, tubes, plates, curves and points. `shapes.h` has the parts.
2. Add one row with its name to a group at the end of the file. The list, the search and the song find it.
3. Run `test_swarm_shapes sheet <folder> <number>`. It checks the shapes of one sheet and writes a picture of them.

## Build

1. Run `cmake -S experiments/swarm -B build-swarm -G "Visual Studio 17 2022" -A x64 -DBARE_DIR=<folder of Bare>`.
2. Run `cmake --build build-swarm --config Release --target swarm test_swarm_song test_swarm_settings test_swarm_own test_swarm_shapes`.
3. Put `ffmpeg.exe` next to `Swarm.exe`. Swarm reads the songs with it.
4. Run `Swarm.exe <song>`.

For a test, `silent=yes` plays no sound and uses no files of the user. `folder=<path>` gives another folder, `panel=yes` opens the settings, `set=<name>:<value>` changes one setting and `form=<name>` selects a form (`_` for a space).

To add a setting, add one row to the table in `settings.h` and use it. The panel, the file, the search and the presets then have it.

`generated/swarm_shaders.h` has the compiled shaders. Only a change of a shader needs `glslc` and `shadercross`.

Swarm is for Windows now. At 1920 x 1080 with an RTX 5070, one million particles gave 176 to 200 frames a second, two million 119 to 200, and four million 81 to 102. These values are from before the shapes.
