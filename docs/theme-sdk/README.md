# Theme SDK

A Conqueror theme is one JSON file with the extension `.cqtheme`. It holds colours, sizes and choices. It holds no code,
so a theme from another person cannot run a program or read your files.

## Make a theme

1. Copy a starter theme from `themes/`. `compact` is the smallest one. `paper` uses the layout of Normal, `ember` starts from Nexus,
   `ink` is one plain sheet that needs very little memory, and `nexus` is the full Nexus appearance as a theme.
2. Type `:appearance try C:\path\my.cqtheme` in the address bar. Conqueror uses the file where it is.
3. Change the file and save it. Conqueror reads it again in one second. When the file has an error, the last correct version stays.
4. Look at the result in Settings > Appearance. The warnings are there.
5. Type `:appearance import C:\path\my.cqtheme` to keep the theme.

To start without a text editor, change the settings below "Change it" in Settings > Appearance, choose Save, then Export this theme.

Check a file without the window (exit code 0: correct, 1: not usable):

```powershell
Conqueror.exe --check-theme my.cqtheme | Write-Output
```

An editor that knows JSON Schema can use [theme.schema.json](theme.schema.json).

## The smallest theme

```json
{
  "conqueror_theme": 1,
  "name": "Sea",
  "colors": { "accent": "#1FA8B8" }
}
```

What a theme does not name comes from its base. When a theme changes only `accent`, the selection, the marker and the
soft accent follow it.

## The file

| Key | Value |
|---|---|
| `conqueror_theme` | The format. Always 1. A newer number gives an error in this version |
| `name` | The name on the card. Necessary |
| `id` | 2 to 40 characters a-z, 0-9 and -. Made from the name when it is missing. An import never replaces a theme: the second `sea` becomes `sea-2` |
| `author`, `version`, `description` | Text |
| `base` | `liquid` (panels), `normal` (the Explorer layout) or `nexus` |
| `mode` | `both`, `dark` or `light`. With `dark` or `light`, the setting "Dark or light" has no effect |
| `colors` | Colours for both modes |
| `dark`, `light` | Colours for one mode. They come before `colors` |
| `sizes`, `parts`, `gradient`, `fonts`, `icons` | See below |

A colour is `#RGB`, `#RRGGBB` or `#RRGGBBAA` (AA: 00 is clear, FF is solid). An unknown key gives a warning, and Conqueror ignores it.

### Colours

| Name | Where |
|---|---|
| `text` | File names and all main text |
| `muted` | Second lines, dates and sizes |
| `faint` | Headings, hints and inactive text |
| `accent` | Marks, active icons and links |
| `on_accent` | Text on a filled accent button |
| `window` | Behind all panels, and the window in Normal |
| `tab_strip` | The tab strip (Normal) |
| `toolbar` | The tool bar and the active tab (Normal) |
| `panel` | The file list and the preview |
| `sidebar` | The navigation pane |
| `field` | The address and search fields |
| `field_border` | Their edge |
| `line` | Thin lines and edges of panels |
| `hover` | Below the pointer |
| `press` | While a button is down |
| `selection` | Selected rows and cards |
| `selection_hover` | A selected row below the pointer |
| `selection_border` | The edge of a selection |
| `card` | Cards and file cards |
| `card_hover` | A card below the pointer |
| `card_border` | The edge of a card |
| `accent_soft` | A light accent fill, for example a chip that is on |
| `marker` | The short bar at the current place |
| `meter_track` | The empty part of a meter |
| `danger` | Delete and errors |
| `warning` | A drive that is nearly full |
| `good` | Done |
| `glass` | The tint of the glass panels (desktop background only) |
| `menu` | Menus, sheets and the dock |
| `search_glow` | Light around the search field |
| `selection_glow` | Light around a selected card |
| `place_desktop` | Desktop |
| `place_downloads` | Downloads |
| `place_documents` | Documents |
| `place_pictures` | Pictures |
| `place_music` | Music |
| `place_videos` | Videos |

### Sizes

| Name | Range | What |
|---|---|---|
| `panel_radius` | 0 to 28 | Corners of the panels |
| `card_radius` | 0 to 24 | Corners of cards |
| `control_radius` | 0 to 18 | Corners of buttons and rows |
| `chip_radius` | 0 to 14 | Corners of small labels |
| `row_height` | 20 to 56 | A row in Details |
| `sidebar_row_height` | 20 to 56 | A row in the navigation pane |
| `text_size` | 10 to 18 | Main text |
| `caption_size` | 10 to 16 | Small text |
| `title_size` | 14 to 32 | Titles |
| `shadow` | 0 to 2 | Strength of shadows. 1 is the one of the base |
| `glass_blur` | 0 to 40 | How soft the desktop is behind the glass |
| `glass_refraction` | 0 to 1 | How much the edge bends the picture |
| `glass_dispersion` | 0 to 1 | Colour at the bent edge |
| `glass_shine` | 0 to 2 | Light on the edge |
| `motion_speed` | 0.5 to 2 | 2 is two times as fast. Reduced motion in Windows turns movement off |
| `corner_limit` | 0 to 28 | No corner is rounder than this. Small circles stay circles. Without it there is no limit |

### Parts of the window

| Name | Choices | What |
|---|---|---|
| `sidebar` | `left`, `right` | The side of the navigation pane |
| `drives` | `meter`, `gauge` | A thin meter for each drive, or a ring and a storage gauge |
| `app_name` | `show`, `hide` | The name plate at the top of the navigation pane |
| `tab_shape` | `round`, `square` | The form of the tabs |
| `tab_icons` | `pictures`, `lines` | Folder pictures or line icons in the tabs |
| `header` | `title`, `path` | A large title with the path below it, or the path only |
| `path_marks` | `arrows`, `nodes` | What is between the folders of a path |
| `tiles` | `icons`, `cards` | Thumbnails view: icons, or large folders and file cards |
| `dock` | `full`, `short`, `hide` | The floating command bar. hide: the menus and shortcuts have the same commands |
| `status_line` | `hide`, `show` | The line with item counts below the files |
| `preview` | `plain`, `inspect` | The preview pane, or the Inspect pane with Git and tags |
| `backdrop` | `desktop`, `gradient`, `solid` | What is behind the panels |
| `icon_rail` | `hide`, `show` | A column of icons between the navigation pane and the files |
| `density` | `normal`, `compact` | The size of the controls: tabs, buttons, fields and spaces |
| `surfaces` | `panels`, `sheet` | sheet: the window is one plain surface with no panels, shadows or glass. Menus have a thin line around them |
| `file_icons` | `pictures`, `lines` | Pictures of folders, files and drives, or line icons. Thumbnails and icons that the user chose stay |
| `size_lines` | `hide`, `show` | A thin line under each name shows its size next to the largest item of the folder. Drives have the same line |
| `drawing` | `card`, `processor` | What draws the window (Windows). processor: Conqueror needs about 120 MB less memory |

The first choice is the one of Liquid. With the base `normal`, only `sidebar`, `drives`, `tab_icons`, `path_marks`, `tiles`,
`preview`, `file_icons`, `size_lines` and `drawing` have an effect. `surfaces` and `drawing` have no effect with the backdrop `desktop`,
because glass needs the graphics card. The size lines are as long as the square root of the size, so a small file next to a film still has one. The backdrop `gradient` needs `"gradient": [top left, top right, bottom left, bottom right]`.

### Fonts and icons

`fonts` has `text` and `display`: the file name of a font that is in the fonts folder of Windows, for example `bahnschrift.ttf`. When the
font is not there, Conqueror uses Inter.

`icons` gives another picture of Segoe Fluent Icons to a name, for example `"folder": "E8D5"`. The names are: `back`, `forward`, `up`, `refresh`, `search`, `home`, `add`, `cut`, `copy`, `paste`, `rename`, `share`, `delete`, `sort`, `view`, `more`, `arrow_right`, `arrow_down`, `close`, `pin`, `folder`, `document`, `drive`, `pc`, `network`, `list`, `tiles`, `preview`, `terminal`, `info`, `warning`, `lock`, `check`, `desktop`, `download`, `pictures`, `music`, `video`, `eye`, `link`, `open`, `star`, `play`, `history`, `settings`, `archive`.

## Commands

| Command | What it does |
|---|---|
| `:appearance use <name>` | Use a theme |
| `:appearance try <file>` | Use a file where it is, and read it again after each change. A restart goes back to your theme |
| `:appearance import <file>` | Check, copy and use |
| `:appearance export` | Write the theme in use to Downloads |
| `:appearance save <name>` | Save the appearance with your changes |
| `:appearance back` | Go back to the last appearance |
| `:appearance folder` | Open the themes folder |

## What Conqueror does for every theme

- Keyboard, focus order, names for Narrator, and the questions before a delete are the same in each theme. A theme cannot change them.
- High contrast in Windows wins: Conqueror then uses the colours of Windows and no theme. Only `drawing` stays.
- Reduced motion wins over `motion_speed`.
- Text with a contrast below 2.5:1 is an error, because the user could not find the way back. Below 4.5:1 is a warning.
- Tabs, selection, focus and transfers stay as they are when the theme changes.
- When the file of the theme is gone or wrong at a start, Conqueror uses the last text that worked.
- When Conqueror stops two times in the first 3 seconds with a theme, the third start uses the built-in appearance.

## Limits of format 1

- A theme selects between the forms of a part. It cannot draw a new form or move the parts freely.
- The video player, the code editor syntax colours and the helper windows keep their own colours.
- A theme cannot hold pictures or font files.
