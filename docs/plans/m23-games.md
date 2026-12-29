# Milestone 23: Games view

The Games view (`:games`) shows the games that are installed on this PC, the space that each game uses, and its folders.
Home shows a Games block. To find games, Conqueror reads the local data of the launchers and the usual folders for games. It does not sign in,
it does not start a launcher to find games, and it never changes a game file. Only the covers and the details use the network
(see "Covers and details").

## Decisions

| Topic | Decision | Reason |
|---|---|---|
| Launchers | Steam, Epic Games, GOG and Xbox | The owner named them. A different launcher is one more source function. |
| Games without a launcher | Each folder with a program in the usual folders, each folder that the user adds, and each program that the user adds by hand | Owner request, 2026-12-23: all types of game programs, also a copied GOG folder. |
| Covers and details | The public store service of Steam, for the cover when the PC has none, and for the details of the selected game. On by default, with a switch | Owner request, 2026-12-23. This service needs no account and no key. Covers of songs work in the same way. |
| Play time | The time that Steam and GOG Galaxy save. For other games, Conqueror counts it from a start in Conqueror | Other launchers save no time in a file that can be read. An earlier time is not known. |
| Layout | A list with a cover, not a grid of covers | The space of each game is the subject of a file manager. A list shows size, drive and last play in columns. |
| Click on a row | A click selects. A double-click opens the folder | The view does the same as the file list. A double-click must not start a game by accident. |
| Home block | The games played last. When no launcher gives a time, the largest games | See "Home block". |
| Sizes | The size of the manifest for Steam and Epic Games. The folder size (`sizes.h`) for GOG and Xbox | GOG and Xbox save no size. `sizes.h` has a cache, its own workers and a setting, so the view adds no second scanner. |
| Uninstall | It opens the uninstaller of the launcher or of Windows. No silent argument goes with it | Conqueror does not delete a game. |
| State | No list is saved. `state.db` has `games.sort`, `home.games`, `games.online`, `games.choices` (what the user added or changed), `games.played.*` and `games.time.*` | A scan reads some small files and takes a few milliseconds. |
| Linux | Steam (also Flatpak and Snap) with the Proton folders for mods and saved games | The manifests are the same. Epic Games, GOG and Xbox have no official launcher for Linux. |

## Sources

All sources are optional. A missing file, a damaged file or a missing drive gives no game and no message.

**Steam.** The folder comes from `HKCU\Software\Valve\Steam` (`SteamPath`), then from
`HKLM\SOFTWARE\WOW6432Node\Valve\Steam` (`InstallPath`). `steamapps\libraryfolders.vdf` has the library folders, in the old form
and in the new form. Each `steamapps\appmanifest_<id>.acf` is one game: `name`, `installdir`, `SizeOnDisk`, `LastPlayed`
and `StateFlags`. A game shows when the bit "fully installed" (4) of `StateFlags` is set and its folder exists. Proton, the Steam
Linux Runtime and the common redistributables are tools, so they do not show. `userdata\<account>\config\localconfig.vdf` can have a
later time of the last play. The cover is in `appcache\librarycache`, in the old form (`<id>_library_600x900.jpg`) or in
the new form (`<id>\library_600x900.jpg`, also one folder deeper).

**Epic Games.** `%PROGRAMDATA%\Epic\EpicGamesLauncher\Data\Manifests\*.item` (JSON). An incomplete installation, an add-on and an
item that is not a game (the Unreal Engine) do not show. Epic Games saves no cover and no time of the last play in a file that can be
read, so the cover comes from the store service, or the row shows the icon of the program.

**GOG.** `HKLM\SOFTWARE\WOW6432Node\GOG.com\Games\<id>` has the name, the folder, the program and the uninstaller.
`goggame-<id>.info` in the folder has the name and the root game, so an add-on does not show. GOG Galaxy has the time of the last play
in `galaxy-2.0.db` (SQLite, opened with `immutable=1`, so Conqueror writes nothing next to it) and covers in its `webcache` folder.

**Xbox.** `.GamingRoot` in the root of a drive has the name of the games folder. Each `<folder>\<game>\Content\MicrosoftGame.config` (XML)
has the name, the package and the logo. The package family name is the package name and a hash of the publisher, so Conqueror
calculates it and does not ask Windows. The folder of a game from an older Store app cannot be read, so such a game does not show.

**Folders.** These folders are searched on each fixed and removable drive: `Games`, `Game`, `GOG Games`, `My Games`, `PC Games`, `EA Games`,
`Origin Games`, `Epic Games`, `Riot Games`, `Rockstar Games` and `Ubisoft Games`. The folders of the same launchers in Program Files and the
games of itch are searched too. Each subfolder with a program is a game. The rules:

1. A folder of a game that a launcher already gave does not show again. A Steam library is not searched.
2. A folder with a `goggame-<id>.info` file is a GOG game. Its program starts, because Galaxy does not know a copied folder.
3. `games_program_score` selects the program: a name like the folder, a `<name>_Data` folder (Unity) and a large file are good. An
   uninstaller, a redistributable and a crash reporter are never the game. A tool, a setup or a launcher is the last choice.
4. When the root has no program, the search goes four folders down (`Harbor\Binaries\Win64`). A subfolder with its own name and a program is
   a separate game (`RPG\Stone Path`).
5. The name comes from the folder: `Pebble.Quest.v1.4-GRP` gives "Pebble Quest".

The text `games.choices` has one line for each choice of the user: an added folder (`+`), a removed folder (`-`), an added program (`!`), and a
different program (`=`), name (`#`), cover (`@`) or store item (`$`) of a game.

## Covers and details

`src/games_online.c` asks the store service of Steam. It sends the name of a game without a cover and of the game that is selected, or the number of its store item. It
sends nothing else, and it uses no account. The answer gives the cover, the developer, the year and a short text. A name counts only when it is
equal, or when it is different by an edition ("Definitive Edition"). For all other names the user selects the game in the sheet "Edit". Each answer is
kept in `<state folder>\games`, so a game is asked for once. Settings > Playback > "Find game covers online" stops it.

## Play time

Steam saves the minutes in `localconfig.vdf`, and GOG Galaxy saves them in the table `GameTimes`. For the other games, `src/games_play.c` looks
every 5 seconds for a program that runs from the folder of the game. It starts at Play and ends when the game ends. It saves the time each minute.
Conqueror must be open during the game. A program that does not tell its path to Windows is not counted.
A game that the user added can be on a drive root, or in Downloads, Desktop or Documents. Then only its own program counts.

## Mods and saved games

The two actions show only when Conqueror is sure of the folder.

1. The table `known[]` in `src/games.c` has the folders of games whose locations are known. A row has the name of the game and a
   pattern for each folder. A pattern starts with a base: `{game}`, `{documents}`, `{saved}`, `{roaming}`, `{local}` or `{locallow}`.
2. For mods, the common names are `Mods` and `BepInEx\plugins` in the folder of the game, and the Steam Workshop folder of the game.
3. For saved games, the common places have the exact name of the game: `{saved}\<name>`, `{documents}\My Games\<name>`,
   `{local}\<name>\Saved\SaveGames`, and `Saves`, `Save` or `SaveGames` in the folder of the game. When two of these places exist, the
   result is not sure and the action does not show.
4. When there is no other result, the Steam Cloud folder `userdata\<account>\<id>\remote` is correct if only one account has it.

## Home block

The block shows the games played last. A person returns to the game of yesterday, and Home is the place for things to return to
(Quick access, Recent). The largest games answer "What fills my drive?", and Home already has "Find space" for that. But only Steam
and GOG save the time. When no game has a time, the block shows the largest games, because an empty block helps nobody. The second line
of each tile tells which one it is ("Yesterday" or "84 GB"). The block does not mix the two orders.

A click on a tile opens the Games view with that game selected. The tile has a Play button for the pointer. The block draws nothing when there is no game or
when `home.games` is off (Settings > Layout). Then Conqueror also does no scan for Home.

## Code

| File | Job |
|---|---|
| `src/games.h`, `src/games.c` | The list, the parsers (VDF, `.item`, `goggame-*.info`, `.GamingRoot`, `MicrosoftGame.config`), the order, the totals for each drive, the table of known folders. No disk access except the check of a folder |
| `src/games_scan.c`, `src/games_scan.h` | The worker: registry, files, Galaxy database, and the finished list |
| `src/games_online.c`, `src/games_online.h` | The search, the details and the covers from the Steam store, with a cache |
| `src/games_play.c`, `src/games_play.h` | The counter of the play time |
| `src/ui_games.c` | The view, the menu, the actions, the sheet that adds and edits a game, the Home block |
| `tests/test_games.c`, `tests/test_games_online.c` | Parsers with correct and damaged text, and a scan of a made-up folder. No test uses the network |
| `tools/make_games_fixture.ps1` | A folder with made-up games for captures |

The worker gives a new `GameList` to the UI thread through one pointer, so the UI thread never waits. During the first scan it gives the
list after each source. Libraries on network drives come last, because a drive that does not answer can take a long time.
A game whose drive is not connected shows as "Not connected", without actions for its folders.

`CONQUEROR_GAMES_ROOT=<folder>` (only in a build with `CONQUEROR_DEV_TOOLS`) replaces all sources with one folder. With it, Play and Uninstall
start nothing. They show the address that they would open.

## Wording

| Where | Text |
|---|---|
| Command | Games |
| Command help | Shows your installed games, the space they use, and their mods and saved games. |
| Columns | Name, Drive, Last played, Play time, Size |
| Drive card | {drive} / {size} in {count} games |
| Actions | Play, Open folder, Mods folder, Saved games, Show in Tree, Uninstall |
| Time | Today, Yesterday, {count} days ago, a date. An unknown time is an empty cell |
| No games | No games found. / Games from Steam, Epic Games, GOG and Xbox show up here, and so do folders with games. |
| Add a game | Add game. In the sheet: Choose program, Name, Find online, Choose cover, Add a folder, Add |
| Remove from the list | Remove from Games |
| Settings, network | Find game covers online / Games sends the names of your games to the Steam store to get covers and details. |
| No result for the search | No games match the search. |
| Drive missing | Not connected |
| Settings | Games on Home / The games you played last, or your largest games. |
| Uninstall, Epic Games | Uninstall the game in the Epic Games library. |
| Uninstall, Xbox | Uninstall the game in the list of installed apps. |

## Tests

- `test_games`: each parser with correct, empty, cut and incorrect text, the package family name with the known value of Microsoft,
  the order, the filter, the totals, and a scan of a made-up folder with a missing library and damaged manifests.
- Captures of the empty view, the full view and Home in Liquid, Normal and Nexus.
- No test starts a game, a launcher or an uninstaller, and no test reads the games of the owner.
