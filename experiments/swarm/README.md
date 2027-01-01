# Swarm

Swarm is a test program: a music visualizer with up to four million particles in 3D. It is not a part of Conqueror or of Conqueror Player. Its build is its own, and the setup program does not have it.

## How it works

- Each particle has a place and a speed. The graphics card moves all of them in each frame. The forces are a spring to a form, a flow, the pressure of the gas, each kick, and the mouse.
- Each particle hears one frequency. It moves and gives light when that frequency plays.
- A grid of 96 x 96 x 96 cells counts the particles. It gives the pressure, the shadows and the fog.
- Swarm reads the full song before it starts to play. It finds the parts and the drops (`song.c`). Parts that sound alike get the same colors.
- There are 439 forms. Nine are in the shader: Star, Galaxy, Ocean, Knot, Helix, Flower, Being, Cover (the picture in the song file) and Name (the title of the song). The other 430 are shapes that the processor makes as points (`shapes*.c`): animals, people, plants, vehicles, things, buildings, surfaces, knots, fractals, attractors and more.
- A song gets a new form about each 12 seconds and at each drop. No form comes two times in one song.
- Before a drop, the particles become one of eight things: a black hole, a string, a crystal, a storm, a shell, a tunnel, three balls or a wall. The explosion has five kinds.
- `song.c` gives each drop a value for its force. A heavy drop throws the particles fast and far. A light drop gives a small and slow burst.
- Each peak of the loudness explodes too. The next peak sets the speed: the form is back before it. There are none in the 1.9 seconds of a build-up and in the first second after a drop.

## Keys

| Key | Action |
|---|---|
| H | Show the keys |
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

## Add a shape

1. Write a function in `shapes_life.c`, `shapes_things.c` or `shapes_math.c`. It gets a `Kit` and makes the shape from balls, tubes, plates, curves and points. `shapes.h` has the parts.
2. Add one row with its name to a group at the end of the file. The list, the search and the song find it.
3. Run `test_swarm_shapes sheet <folder> <number>`. It checks the shapes of one sheet and writes a picture of them.

## Build

1. Run `cmake -S experiments/swarm -B build-swarm -G "Visual Studio 17 2022" -A x64 -DBARE_DIR=<folder of Bare>`.
2. Run `cmake --build build-swarm --config Release --target swarm test_swarm_song test_swarm_shapes`.
3. Put `ffmpeg.exe` next to `Swarm.exe`. Swarm reads the songs with it.
4. Run `Swarm.exe <song>`.

`generated/swarm_shaders.h` has the compiled shaders. Only a change of a shader needs `glslc` and `shadercross`.

Swarm is for Windows now. At 1920 x 1080 with an RTX 5070, one million particles gave 176 to 200 frames a second, two million 119 to 200, and four million 81 to 102. These values are from before the shapes.
