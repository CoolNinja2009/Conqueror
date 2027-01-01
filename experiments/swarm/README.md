# Swarm

Swarm is a test program: a music visualizer with up to four million particles in 3D. It is not a part of Conqueror or of Conqueror Player. Its build is its own, and the setup program does not have it.

## How it works

- Each particle has a place and a speed. The graphics card moves all of them in each frame. The forces are a spring to a form, a flow, the pressure of the gas, each kick, and the mouse.
- Each particle hears one frequency. It moves and gives light when that frequency plays.
- A grid of 96 x 96 x 96 cells counts the particles. It gives the pressure, the shadows and the fog.
- Swarm reads the full song before it starts to play. It finds the parts and the drops (`song.c`). Parts that sound alike get the same form and the same colors.
- Before a drop, the particles become a black hole that bends the light. At the drop it explodes.
- The forms are Star, Galaxy, Ocean, Knot, Helix, Flower, Being, Cover (the picture in the song file) and Name (the title of the song).

## Keys

| Key | Action |
|---|---|
| H | Show the keys |
| 1 to 9 | Select a form |
| C | Change the colors |
| A | Let the song select the form and the colors again |
| P | Change the number of particles (260,000, 1, 2 or 4 million) |
| Right mouse button | Pull the particles. Hold Shift to push them |
| Drag, wheel | Turn the camera, go nearer |
| Space, Left, Right, Up, Down | Pause, 5 seconds back or forward, volume |
| F | Full screen |

Drop a song on the window to play it.

## Build

1. Run `cmake -S experiments/swarm -B build-swarm -G "Visual Studio 17 2022" -A x64 -DBARE_DIR=<folder of Bare>`.
2. Run `cmake --build build-swarm --config Release --target swarm test_swarm_song`.
3. Put `ffmpeg.exe` next to `Swarm.exe`. Swarm reads the songs with it.
4. Run `Swarm.exe <song>`.

`generated/swarm_shaders.h` has the compiled shaders. Only a change of a shader needs `glslc` and `shadercross`.

Swarm is for Windows now. At 1920 x 1080 with an RTX 5070, one million particles gave 176 to 200 frames a second, two million 119 to 200, and four million 81 to 102.
