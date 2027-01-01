# Visualizer SDK

A visualizer for Conqueror Player is one text file with the extension `.cqvis`. It is a small Lua program that gets the sound and draws shapes.
The player adds the glow and the trails. A visualizer cannot open files, use the internet or start programs, so you can safely use one from a
different person.

## Make your first one

1. Play a song in Conqueror Player and open Options (Ctrl+comma) > Visualizer.
2. Open the list Shapes in the library, then choose Starter.
3. Choose "Make a copy to change". The player makes `My Starter.cqvis` and selects it.
4. Choose Edit. The file opens in your text editor.
5. Change a number or a color and save the file. The player shows the change in less than one second.

When the file has an error, the player shows the line and the reason. When a saved file cannot start, the last correct version stays.

The built-in files are in [visualizers/](../../visualizers). Each one shows a different part:

| File | What it shows |
|---|---|
| `starter` | Bars, settings and text, with a comment for each step |
| `halo` | A ring from the sound, the cover, values that follow slowly |
| `warp` | `trail`: a tunnel from a few lines |
| `ridges` | A history of the sound in 3D |
| `fireflies` | Particles that the beat pushes |
| `NCS/ncs_ring` | A neon ring and a ball of dots, in the style of the NoCopyrightSounds videos |

## Share it

Send the `.cqvis` file. The other person chooses "Add a file…" in Options > Visualizer, or puts the file into the folder that "Open folder" shows.
The library shows these files in "My visualizers". To make your own list, put the files into a folder there. The name of the folder, for example `Neon`, is the name of the list. Folders go one level deep.

Before you send it, check it. The check draws some seconds of made-up sound in a wide and a tall window, with each setting at its limits:

```powershell
ConquerorPlayer.exe --check-visualizer rings.cqvis | Write-Output
```

The exit code is 0 for a correct file, 1 for an error and 2 when there is no such file.

## The smallest visualizer

```lua
visualizer { api = 1, name = "Pulse" }

function draw()
  background("#08080C")
  circle(width / 2, height / 2, 150 + audio.bass * 250, "#48A0FF")
end
```

The player calls `draw` for each picture. Each picture starts empty.

## The size of the window

The shorter side of the window is always 1000 units. A wide window has `height` 1000 and a larger `width`. A tall window has `width` 1000 and a
larger `height`. So a visualizer looks the same in a small window, on the whole screen and in an exported video. x goes to the right and y goes down.

## visualizer { }

| Key | Value |
|---|---|
| `api` | Always 1. Necessary |
| `name` | The name in the list. Necessary |
| `author` | Your name |
| `bands` | The number of values in `audio.bands`, from 8 to 256. 64 without this key |
| `settings` | A list of up to 16 settings that the user can change |

### Settings

```lua
visualizer {
  api = 1, name = "Settings example", author = "You",
  settings = {
    { id = "size",  label = "Size",       type = "number", min = 50, max = 400, step = 10, default = 200 },
    { id = "fill",  label = "Filled",     type = "switch", default = true },
    { id = "shape", label = "Shape",      type = "choice", choices = { "Circle", "Square" }, default = "Circle" },
    { id = "tint",  label = "Main color", type = "color",  default = "#FF6A3D" },
  },
}

function draw()
  local x, y, r = width / 2, height / 2, setting.size * (1 + audio.beat * 0.2)
  if setting.shape == "Square" then
    if setting.fill then rect(x - r, y - r, r * 2, r * 2, setting.tint, 20)
    else outline(x - r, y - r, r * 2, r * 2, 8, setting.tint, 20) end
  elseif setting.fill then circle(x, y, r, setting.tint)
  else ring(x, y, r, 8, setting.tint) end
end
```

The value is in `setting.<id>`. An id has the characters a-z, 0-9 and `_`. For a color, the user can also choose the color of the cover.
The player keeps the values for each file.

## What you can read

| Name | Value |
|---|---|
| `width`, `height` | The size of the window in units |
| `time` | Seconds. It always goes forward |
| `dt` | Seconds since the last picture |
| `motion` | `false` when the user turned off animations in the system. Then leave out shakes and fast turns |
| `audio.bands[i]` | The level of each part of the sound, 0 to 1. Band 1 is the lowest bass |
| `audio.peaks[i]` | The same, but it falls slowly |
| `audio.wave[i]` | 512 values of the sound wave, -1 to 1 |
| `audio.bass`, `audio.mid`, `audio.treble`, `audio.level` | Averages, 0 to 1 |
| `audio.beat`, `audio.kick` | 1 on a beat or a bass drum, then it falls to 0 |
| `audio.beat_now`, `audio.kick_now` | `true` only in the picture where it starts |
| `song.title`, `song.artist` | Text. `""` when it is not known |
| `song.position`, `song.duration` | Seconds |
| `song.progress` | 0 to 1 |
| `song.paused` | `true` on pause |
| `cover.found` | `true` when the song has a cover |
| `cover.color1`, `cover.color2` | The two main colors of the cover |

## What you can draw

A later shape covers an earlier one. A value in [brackets] is optional. `color2` makes a gradient.

| Function | Shape |
|---|---|
| `background(color, [color2])` | The whole window. With `color2`: from the top to the bottom |
| `rect(x, y, w, h, color, [radius], [color2])` | A box from its top left corner. `color2` is at the bottom |
| `outline(x, y, w, h, line, color, [radius])` | The edge of a box |
| `circle(x, y, r, color, [color2])` | A disc. `color2` is at its edge |
| `ring(x, y, r, line, color)` | A circle line |
| `arc(x, y, r, line, from, to, color)` | A part of a ring. Angles are in radians: 0 is right, and they go clockwise |
| `spot(x, y, r, color)` | A soft light that fades to its edge |
| `ball(x, y, r, amount, phase, color, [dot], [seed], [side])` | A ball of 103,684 dots, as in the NCS videos. The dots that leave the ball become a thick ring. See below |
| `line(x1, y1, x2, y2, w, color, [color2])` | A line with round ends |
| `polyline(points, w, color, [closed])` | A line through `{ x1, y1, x2, y2, ... }` |
| `polygon(points, color)` | A filled shape. Use it for shapes without a deep notch |
| `area(points, base_y, color, [color2])` | The area between a line of points and the height `base_y` |
| `text(words, x, y, size, color, [align], [max_width])` | `align` is `"left"`, `"center"` or `"right"` |
| `picture("cover", x, y, w, h, [radius], [opacity])` | The cover of the song. Without a cover it draws nothing |

The graphics card moves the dots of `ball`, so it costs your script almost nothing:

- `r` is the radius at the full `amount`. The ball is 75% of that at 0.
- `amount` is how much the sound pushes the dots, 0 to 1. Use `follow` with the bass, so it moves softly.
- `phase` is the time of the waves. Add a little in each picture, and more when the song is loud.
- `dot` is the size of a dot (1 is normal). `seed` gives a different pattern. `side` is the number of dots on one side of the sheet, 322 at most.

The movement is from [spicetify-visualizer](https://github.com/Konsl/spicetify-visualizer) by Konsl (MIT License).

### Effects

| Function | Effect |
|---|---|
| `glow(amount)` | The glow of bright parts, 0 to 2. It is 0.6 when you do not call it |
| `blend("add")` | The next shapes add their light. `blend("normal")` ends this |
| `trail { keep = 0.9, zoom = 1.02, turn = 0.01, x = 0, y = 0 }` | The last picture stays below the new one. `keep` is how much of it stays, `zoom` makes it larger, `turn` turns it (radians), and `x` and `y` move it. Do not use `background` with it, because that covers the trail |

### Move, turn and scale

`move(x, y)`, `rotate(angle)` and `scale(factor)` change where the next shapes go. `push()` keeps the current state and `pop()` brings it back.
Each picture starts without a change.

```lua
visualizer { api = 1, name = "Flower", bands = 24 }

function draw()
  trail { keep = 0.9, zoom = 1.015 }
  move(width / 2, height / 2)
  rotate(time * 0.2)
  for i = 1, #audio.bands do
    push()
    rotate(i / #audio.bands * math.pi * 2)
    line(120, 0, 130 + audio.bands[i] * 300, 0, 12, hsv(i / #audio.bands, 0.7, 1))
    pop()
  end
end
```

## Colors and numbers

A color is `"#RRGGBB"` or `"#RRGGBBAA"` (AA: 00 is clear, FF is solid).

| Function | Result |
|---|---|
| `rgb(r, g, b, [a])`, `hsv(h, s, v, [a])` | A color. All values are 0 to 1 |
| `mix(color, color2, part)` | A color between two colors. `part` is 0 to 1 |
| `fade(color, opacity)` | The same color, less solid |
| `clamp(v, [low], [high])` | `v` inside the limits. The limits are 0 and 1 when you leave them out |
| `lerp(a, b, part)` | A number between `a` and `b` |
| `follow(now, target, seconds)` | A step from `now` to `target`. A larger `seconds` is slower. Use it to make a value smooth |
| `noise(x, [y], [z])` | A smooth random value, -1 to 1 |

Lua's `math` and `utf8` are complete. `string` has no patterns (`find`, `match`, `gsub`), and `table` has no `move`. There is no `require`, `io`, `os`,
`load`, `pcall` or `coroutine`.

`math.random` gives the same numbers after each start, so an export looks the same each time.

## Good habits

- Keep values that stay between pictures in a `local` above `draw`.
- Multiply each movement by `dt`. Then the speed is the same at 30 and at 144 pictures a second.
- Look at it in a wide and a tall window. A phone video is tall.
- Do not flash the whole window more than three times a second. It can cause a seizure in some people.

## Limits

| Limit | Value |
|---|---|
| The file | 256 KB |
| Balls in a picture | 4 |
| Shapes in a picture | 20,000. Each part of a `polyline` or an `area` is one or two shapes |
| Texts in a picture | 32 |
| Memory | 32 MB |
| Work in a picture | 5 million steps of Lua. All built-in files stay far below this |

A file that goes above a limit stops, and the player shows the line.
