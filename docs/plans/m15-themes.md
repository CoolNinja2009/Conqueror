# Milestone 15: themes and the rest of Nexus

## Decisions

1. A theme is one JSON file (`.cqtheme`) with no code. A theme from another person can not start a program or read a file.
2. A theme names colours, sizes, parts, fonts and icons. The parts are choices that the UI code draws (`src/theme.h` has the lists).
   A theme can not contain its own component templates. This is less than PRODUCT_SPEC.md asks, and it keeps the keyboard,
   Narrator and confirmation behaviour the same in all themes.
3. Nexus is a theme file (`themes/nexus.cqtheme`). The code asks for a part (`L.part[TP_...]`) and never for "Nexus".
4. The settings keep the full text of the theme in use (`theme.text`). A missing or damaged file does not change the appearance.
5. When Conqueror stops two times in the first 3 seconds with a theme, the next start uses the built-in appearance.
6. The check refuses text with a contrast below 2.5:1 and gives a warning below 4.5:1.
7. High contrast in Windows has priority over each theme.
8. Themes have no effect on ConquerorPlayer.

## Files

`src/theme.c` reads and writes the format (no Bare, no Windows). `src/ui_theme.c` has the themes, the commands and the Appearance
page. `src/look.c` applies a theme. `cmake/themes.cmake` puts the files of `themes/` in the program. The SDK is `docs/theme-sdk/`.
`tests/test_theme.c` also checks that the JSON schema has each name.

## Nexus parts

- **Drive graph.** `cardfacts.c` asks Windows for the disk counters each second (`IOCTL_DISK_PERFORMANCE`, no rights necessary).
  A drive without counters has no graph.
- **Waveform.** Media Foundation reads 28 short pieces of the sound. The highest piece gives the scale.
- **Archive cards.** Our own reader for the ZIP directory and the TAR headers. 7z and RAR keep the plain card.
- The worker has low I/O priority. It reads no remote file, no cloud file and no reparse point.
- **Icon rail.** The part `icon_rail`. The Git button shows only in a repository.
- **Inspect.** Bare has no perspective, so a picture gives the sloped edges and the content stays upright.
- **Commit graph.** `git log` for the selected file, 26 weeks, through `git_query`.

## Words

"Appearance", "Change it", "Import...", "Export this theme", "Save as", "In use: <name>". Messages: "Imported <name>.",
"Saved the theme <name>.", "The theme file <id> has an error, so Conqueror uses the last one that worked."
Inspect: "31 commits in 26 weeks". Status line: "Git: 2 to push", "Git: 1 to pull", "Git: up to date".
Archive cards: "5 items", "4000 or more items".
