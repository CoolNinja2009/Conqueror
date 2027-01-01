# M34: a framework for visualisers of other people

## Goal

A person who is not a C programmer can make a visualiser for Conqueror Player, see it while they write it, and give it to others as one file.
A file from a stranger must be safe to use.

## Decision

A visualiser is one Lua file with the extension `.cqvis`. It gets the values of the sound and draws shapes. The player adds trails and glow.

| Way | For | Against |
| --- | --- | --- |
| **A Lua file with drawing calls (chosen)** | Lua is already in the program. One file works on Windows and Linux. An error has a line number. It is easy for a beginner | No own pixel shaders |
| Own GPU shaders | Any picture is possible | The player must carry a shader compiler for each system. A bad shader can stop the graphics driver |
| A scene file (JSON) with ready parts | Very easy | It can only make what we thought of |
| A DLL | Fast | It can do anything to the PC. Nobody can safely share it |

The trails (`trail`) read the last picture with a zoom, a turn and a move. That gives most of what people use shaders for.

## Design

1. `src/play/vis_script.c` runs the file. It has no Bare code, so a headless test runs it. The result of a frame is a list of shapes (`VisScene`).
2. `src/play/vis_custom.c` draws the list: the last picture (`vis_trail.glsl`), the shapes (`vis_shape.glsl`, one instance for each shape),
   then the bloom and the output of the style Particles.
3. `src/play/vis_list.c` has the folder, the choice, the saved settings, the new read after a save, and the rows in Options > Visualizer.
4. `visualizers/` has the built-in visualisers. They are in the program (`cmake/vis.cmake`), and they are the examples. They use only the public functions.
5. The export gets the text of the file and the values of its settings in its job. It opens no other file.

## The library

Options > Visualizer has one library for all visualisers. It has lists that open in place, one at a time. The settings of the chosen visualiser are below the lists.

- ASCII, 3D and Phonk are the styles of the program. Each value of one key (`ascii-layout`, `particles-ring`, `phonk-look`) is a visualiser. The table is
  `NATIVE` in `vis_ui.c`. They draw with their own shaders in C, because a `.cqvis` file has no pixel shaders. So a user cannot copy and change them.
- NCS and Shapes are the built-in files, from the folders of `visualizers/`. A new folder there is a new list in the library.
- "My visualizers" and the lists of the user (folders in the folder of the user) come last.
- `player-visualiser.conf` keeps its keys, so the choice of an older version stays.

## The ball of dots

`ball()` is the one shape that the graphics card moves (`vis_ball.glsl`). The ring of the NCS videos is not a line: it is a flat sheet of about 100,000 dots that
noise moves, and each dot that leaves the ball stays on its edge. Lua can't move so many dots in each frame, and a ring of lines looked cheap. The movement and its
numbers are from spicetify-visualizer (MIT, `res/licenses/visualizer-ball.txt`, also in the setup program).

## Safety

- The file gets only parts of the base, `math`, `string`, `table` and `utf8` libraries. There is no file, network, program or `load`.
- A frame has 5 million instructions at most, a start has 50 million, and the memory is 32 MB at most. The limits count work and not time, so an export
  gives the same picture as another export. A frame that takes more than 2 seconds also stops.
- C functions that can run without an end are not there (patterns, `table.move`), or have a limit (`string.rep`).
- `pcall`, `coroutine` and `__gc` are not there, because they can hide the stop.
- After an error the player shows the message with the line. It tries again when the file changes. When a saved file does not start, the last
  correct version stays.

## Coordinates

The shorter side of the window is always 1000 units. So a visualiser looks the same in a small window, on the whole screen and in an export.

## Limits

- The only picture is the cover of the song (`picture("cover", ...)`). Own pictures need a folder or an archive in place of one file.
- There is no gallery on the internet. People send the files.
- The macOS preview has no Conqueror Player.

## Tests

`tests/test_vis_script.c` has the sandbox, the limits, the settings, the shapes and all built-in files. `tests/bare_player/visualizer_custom*.test` use the
rows in the hidden player. `vis_demo <song> script=<file>` shows one file. `ConquerorPlayer.exe --check-visualizer <file>` checks a file for its author.
