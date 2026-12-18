# Online cover art for the player: design

Date: 2026-12-18. Status: approved by the owner ("do what you want, start work immediately").

## Intent

When the player (ConquerorPlayer) plays a song that has no cover art, Conqueror finds the cover on the internet.
The player shows the cover as if the song had one. Conqueror never changes the music file. The file list of
Conqueror also shows the found cover as the thumbnail of the song. A setting, "Find cover art online", is on by
default and turns the search off.

## Goals

- Find a cover for a song with tags (artist and title), or from its file name when it has no tags.
- Show the found cover in the visualiser at once, with the cover colours from it.
- Keep the found covers in a cache folder, so that the same song sends no requests again.
- Show a cached cover in the file list as the thumbnail of the song.

## Non-goals and anti-goals

- Conqueror never writes to a music file. (The owner rejected the write.)
- No AcoustID and no `fpcalc`. (The owner rejected them.)
- The file list sends no network requests. It shows only covers that the player found.
- A wrong cover is worse than no cover. The player shows a cover only when the match is good.

## Approaches

1. spotdl. Rejected: Python package, rewrites all tags, Spotify rate limits.
2. Direct requests to free sources (iTunes, Deezer, MusicBrainz with the Cover Art Archive). **Chosen.**

## The design

### 1. When the search starts

After `MPV_EVENT_FILE_LOADED`, when the file is a local audio-only file with no album art track, and the setting is
on. A worker thread does all network and file work. The UI thread never waits for it.

### 2. Which song it is

1. The tags from mpv's `metadata` property: artist and title (and album, when there is one).
2. The file name, when the tags have no artist or no title. `Artist - Title.mp3` gives the two parts. A track
   number at the start (`01 `, `01. `, `01 - `) is removed. A name with no ` - ` gives a title only.

### 3. The sources, in this order

1. iTunes Search API. `100x100bb` in `artworkUrl100` changes to `1200x1200bb`.
2. Deezer search. `album.cover_xl`.
3. MusicBrainz recording search, then `https://coverartarchive.org/release-group/<id>/front-1200`.

A good match: the normalised artist and title are equal, or one contains the other. To normalise: lower case, no
accents, no text in brackets, no "feat." part, no punctuation. Among the good matches, the same title comes first,
then the nearest duration. (Changed during the test: a radio edit of 4:08 must get the cover of the album version of
6:09.) For a title-only key, the titles must be equal and the durations must be within 10 seconds.

An empty Deezer list does not count as an answer: the Deezer API is closed in some countries and gives an empty list
for every search there. A 503 answer gets one more try after 1.5 seconds (MusicBrainz sheds load with 503).

### 4. The cache

`%APPDATA%\Conqueror\covers\` (or `CONQUEROR_STATE_DIR\covers\`). Two kinds of entry:

- `k-<hash of the song>.jpg`: the cover of a song (normalised artist and title).
- `f-<hash of the path>.txt`: the size and last-write time of a file, and its song. The file list uses it to find
  the cover of a file with no tags and no network.
- `n-<hash of the song>.txt`: "not found", for 7 days. No record when a source did not answer.

### 5. The file list

The thumbnail code of the file list asks the cache for an audio file when Windows gives no picture for it. A cache
hit gives the cover. A changed size or last-write time is a miss.

### 6. The setting

One toggle in Conqueror Settings, Playback card: "Find cover art online". On by default. Its description says that
the artist and title go to iTunes, Deezer and MusicBrainz. The setting is `covers\settings.txt` in the cache folder,
because Conqueror and the player have different state folders (`%LOCALAPPDATA%` and `%APPDATA%`). The player reads
it again at each new song.

### 7. Messages

- No message when a cover is found.
- "No cover art found for this song online." when at least one source answered and none had a good match.
- No message when no source answered (offline). The player tries again for the next song.

## New code

- `src/plat/plat_http.h`, `src/plat/win/http.c`: HTTPS GET with WinHTTP, 10-second timeout, 8 MB limit.
- `src/json.c`, `src/json.h`: a small JSON reader.
- `src/covers.c`, `src/covers.h`: the song key, the normalise and match rules, the sources, the cache. Shared by the
  player and Conqueror.
- `src/play/vis.c`: uses the found cover when mpv has none.
- `src/ui_settings.c`: the setting. `src/ui_files.c` (tiles) and `src/ui_quick.c` (Quick look): the cache lookup.
- `tests/test_covers.c`: the file name parse, the normalise and match rules, the JSON reader, the parse of saved
  source answers, the cache. No test sends network requests.
