# Milestone 23: Continue watching on Home, and the media library

This plan is for people who watch films and series and collect music. It uses the watch history (`src/watch.c`), the player
(`src/player.c`), the posters (`src/posters.c`) and the cover art (`src/covers.c`) that exist.

## 1. Continue watching on Home

### Decisions

- The block is one row of cards after Quick access, in all appearances. "Show all" opens the other rows. Reason: Home stays
  short.
- The switch is `home.continue` (on by default), in Settings > Layout, group "Home".
- The block shows a video when it has a saved position, is not watched to the end, and passes two limits: at least 30 seconds
  or 5% played, and less than 95% played. Reason: a short look and the credits are not unfinished films.
- The newest video is first. The limit is 24 videos.
- Remove hides the video and keeps its position. The video comes back when the user plays it again. Reason: the user can make a
  mistake, and Clear progress already deletes the position. The Delete key does the same as the button.
- Private playback on: the block does not show. Reason: other people can look at the screen. Clear playback history empties the
  block and the list of removed videos at once.
- A video on a drive that is not connected does not show. It comes back with the drive. Reason: a card that cannot play is an
  error with a delay.
- Remote locations (`sftp:` and others) and the shares of paired computers do not show. Reason: a check would connect to them.

### Parts

- `watch_unfinished` in `src/watch.c` gives the rows from memory. `watch_hide` keeps pairs of row id and session number in the
  setting `watch.hidden`. A new playback has a new session number, so the pair is not valid then. No migration is necessary.
- `src/recheck.c` (core) has one worker. It gets a list of paths, reads the identity and the correct spelling of each file, and
  gives the result to the UI thread. Local drives come first, network drives last, and each result shows at once. A read that
  hangs holds only the worker. The program does not wait for it at the end.
- The worker looks again when the history changes, when the list of drives changes, and when Home opens.
- A click checks the file on a thread of its own and then plays it. A file that is gone gives one toast.
- `src/ui_continue.c` draws the block and has `ui_video_picture` (the poster code of the thumbnails).

## 2. The library

### Decisions

- `:library` opens the view in the tab, as `:clean` does. The one item is a row in the sidebar, after Home. Reasons: the sidebar
  is there in each folder and in all appearances, a library is a place and not a report, and Home stays short. The switch
  `side.library` in Settings > Layout removes the row. The later profile menu can set it.
- Nothing is scanned before the user adds a folder. The empty view offers Videos, Music and "Choose a folder".
- The view has three pages: Films, Series and Music. A series opens a page with its seasons. An artist opens a page with the
  albums.
- A video with an episode number is an episode. A video with a year or a release tag in its name, or with a length of 40 minutes
  or more, is a film. The other videos are in "Other videos" below the films. Reason: clips of a phone are not films, but a
  file that the library hides looks like an error.
- Songs use the tags. Without tags, the names of the file and its folders are used ("Artist/Album/01 - Title.mp3").
- The album artist groups an album. An album with different artists and no album artist is under "Various artists".
- "Continue" on the page of a series plays the episode that played last, or the one after it when that one is watched.
- Posters are pictures from the video, in 16:9, from the code that exists. Nothing comes from the internet. The cover art setting
  does not change: the library shows what the file list shows.
- A click plays the item with the player that the user chose. A video continues at its saved position.
- The right-click menu is the menu of the file. The library has no action that changes a file.
- An online-only file is not opened. Its name gives the data.

### The scan

- `src/library.c` has one worker, with low priority. It starts when the view opens for the first time.
- Step 1 loads the cache, so the last result shows at once. Step 2 reads the folders (names, sizes and times). Step 3 reads the
  tags and lengths of new and changed files only. The view gets a new result each second in step 3.
- The result is a snapshot that does not change. The UI thread takes a reference and never waits for the worker.
- The worker watches the folders. After a change it waits for 2 seconds without changes (20 seconds at most), then reads
  only the changed items. When too many changes came, it reads the folder again.
- A folder that cannot be read keeps its items in the cache, and the view does not show them. So a USB drive that comes back
  needs no new scan of tags.
- The scan does not follow links, and it skips hidden and system items, samples, trailers and extras.
- The cache is `library.cache` in the cache folder, with a version and a checksum. A damaged file starts a new scan.
- Settings: `library.folders` (one path for each line), `library.page`, `library.sort`.

### Parts

| File | Job |
|---|---|
| `src/libname.c` | The parser: a path gives a film (title, year) or an episode (series, season, episode, title), and a song (artist, album, number, title) |
| `src/libgroup.c` | The groups: films, series with seasons, artists with albums; the sort and the search text |
| `src/library.c` | The folders, the scan worker, the cache and the watches |
| `src/ui_library.c` | The view, its keys and its folder sheet |
| `tests/test_libname.c`, `tests/test_library.c` | The parser, the groups, the scan, the cache and the updates, in fixtures |

## 3. Tests and checks

1. `test_watch`: the limits, the order, Remove and its return, Clear playback history, private playback.
2. `test_libname`: a table of real name patterns. `test_library`: groups, a scan, an update after a change, a damaged cache, a
   folder that goes away and comes back.
3. Captures of empty and full states in Liquid, Normal and Nexus. Players start with `--mute=yes`.
4. A library of 50,000 files (empty fixture files) must keep the frame time of the UI thread.

## 4. Not in this plan

- An online film database, poster files next to the films, and a queue of the songs of an album (Conqueror Player already
  continues with the next file of the folder).
