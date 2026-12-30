# Milestone 31: covers from YouTube, song names from the sound, and a play log for the shuffle

**Goal:** almost each song in the player has its real cover and its real name, and the shuffle learns from what the user plays.

**Status:** plan, 2026-12-30. No code is written.

**Decisions of the owner:** no neural network and no trained model. The shuffle stays an algorithm with fixed rules. The cover search and
the name search must get as near to 100% of the songs as is honest. A wrong cover or a wrong name is worse than none.

The parts are independent. Each part can ship alone, in the order A0, A, C, B. Part B is last, because each user needs an own AcoustID
key from 1 January 2027.

## 0. Facts from the web (2026-12-30)

| Fact | State | Source |
|---|---|---|
| An AcoustID lookup needs `client` (application key), `duration`, `fingerprint`. | Confirmed | https://acoustid.org/webservice |
| **From 1 January 2027 a lookup also needs a user key.** Without it the answer is error 21, `user_key_required`. | Confirmed | same page, "API keys" |
| An application gets a user key with `v2/user/request_link` and `v2/user/link_status`. The user approves a short code on acoustid.org. | Confirmed | same page |
| Limit: about 3 requests in a second for each user. HTTP 429 with error 14 tells the client to wait. | Confirmed | same page |
| AcoustID is free for non-commercial use and for open source applications. Commercial use needs a contract (acoustid.biz). | Confirmed | same page, https://acoustid.org |
| Chromaprint: own code MIT, as a whole LGPL 2.1 because of FFmpeg parts. | Confirmed | https://github.com/acoustid/chromaprint/blob/master/LICENSE.md |
| FFmpeg has a `chromaprint` muxer. Default output: compressed, base64. Default algorithm 1. Input: signed 16-bit audio, 2 channels or fewer. | Confirmed | https://ffmpeg.org/ffmpeg-formats.html#chromaprint |
| The ffmpeg that Conqueror ships for Windows has `--enable-chromaprint`. | Confirmed | `third_party/ffmpeg/NOTICES.md` |
| yt-dlp: `--ignore-config`, `--flat-playlist`, `-J`, `--no-cache-dir`, `--socket-timeout`; fields `duration`, `channel`, `artist`, `track`, `album`. | Confirmed | https://man.archlinux.org/man/yt-dlp.1 |
| The fingerprint of the ffmpeg muxer is equal to the fingerprint of `fpcalc` for the same 120 seconds. | **Not confirmed**: `fpcalc` is not on the PC. ffmpeg gives algorithm 1, the one of the database. | step B2, see B.13 |
| An album track has a 16:9 thumbnail with the square album cover in the centre. | Confirmed (6 of 6): 1280 x 720 JPEG. The two bars have one colour each, with a standard deviation of 0. | step A1 |
| A search with `--flat-playlist` gives `channel`, `duration` and `thumbnails` for each result. | Confirmed for `ytsearch8:`. | step A1 |
| The description of an album track starts with "Provided to YouTube by". | Confirmed (6 of 6). An official video does not have it (2 of 2), and has no `artist`, `track` and `album`. | step A1 |
| YouTube has no public limit for searches without an account. | **Not confirmed** | the limits in A.6 are our choice |
| The other error codes of AcoustID (wrong key, wrong fingerprint). | **Not confirmed** | the page lists 14 and 21 only |

**Two assumptions were false (step A1, 2026-12-30, yt-dlp 2026.11.23, 12 public songs):**

1. `ytsearch8:` gives an album track for 3 of 12 songs only. The song search of YouTube Music
   (`https://music.youtube.com/search?q=<text>#songs`) gave one as the first results for 6 of 6. It gives the ID and the title only.
2. The channel of an album track is often the channel of the artist ("Queen Official"), not "<artist> - Topic". So the channel name proves
   nothing. The description, `artist`, `track` and the length prove the upload.

A.4 and A.5 have the new rules. A search needs 2 seconds and the data of one upload 4 seconds. The first result for "First Love" of
Hikaru Utada was a cover version of a different artist: the check of `artist` rejects it.

## A0. First: the YouTube ID in the file name

A count on the PC of the owner: 157 of 235 songs have the ID of their video at the end of the name, for example `Title [xxxxxxxxxxx].mp3`.
yt-dlp gives this name. With the ID, no search and no guess is necessary. This part is the first step, and it helps most.

1. A pure function `ytname_id(name, id)` finds the ID: 11 characters of `A-Z a-z 0-9 _ -` in square brackets, directly before the
   extension. Also take the ID from the tag `purl` or `comment` when it holds a YouTube address (yt-dlp writes it with `--embed-metadata`).
2. The clean title for the search and the display does not have the ID. Check that `covers_clean` and `tagfind_from_name` remove it.
3. One call of A.4 step 5 for this ID gives all facts. The length must agree in 5 seconds. If it does not, the ID is not used.
4. **Names.** `track`, `artist` and `album` of the answer (music uploads only) go to the present search of `tagjob.c` as a better question.
   The databases decide, and the user confirms, as now. When the databases do not know the song, the values of YouTube are the offer with the
   mark "From YouTube". When the answer has no `track`, only the title of the video is there: use it as the question, never as a tag.
5. **Cover.** A "Topic" upload: the rules of A.5. Another upload: the thumbnail is the picture of exactly this file, so it is not a wrong
   picture, but it is often not the album cover. Order: a picture in the file, the music databases, the square of a "Topic" upload, then the
   centre of this thumbnail with the label "FROM THE VIDEO". The generated cover is the last.
6. The rules in A.2 "only album tracks" and "no cover" for a 16:9 picture are for a **search**. They do not apply to a known ID.
7. The same limits, records and switch as A.6 and A.8. The question to YouTube holds the ID only.
8. Tests: names with an ID, with 10 or 12 characters, with a word of 11 letters in brackets such as `[Remastered1]` (the length check and a
   missing video must catch it), with characters that are not English, and a fake yt-dlp for the answers.

The songs without an ID (78 of 235) go to part A.

## A. Covers from YouTube

### A.1 What the user gets

A song that iTunes, Deezer and the Cover Art Archive do not have gets the cover of its album track on YouTube. The player uses the
thumbnail only. It never downloads a video or a sound. The song file never changes.

### A.2 Decisions

- **Only album tracks.** YouTube makes one upload for each track of a release, on a channel with the name "<artist> - Topic". Its picture
  is the cover of the release. An "official audio" upload of an artist can show any picture, so the player does not use it.
- **A video frame is never necessary.** For an album track, each frame is the thumbnail. For other uploads, a frame is not a cover. A frame
  also needs a download of the video stream.
- **A song needs an artist and a title.** A loose key (words in any order, `CoverSong.loose`) never goes to YouTube.
- **The length must agree.** The length of the file and of the upload must be known, and the difference must be 5 seconds or less.
- **No cookies and no configuration.** Each call has `--ignore-config` and `--no-cache-dir`. The player never gives `--cookies` or
  `--cookies-from-browser`.
- **Risk:** the terms of YouTube do not allow automated access. The limits in A.6 keep the use small, and the switch can turn it off.

### A.3 Files and functions

| File | Change |
|---|---|
| `src/toolfind.c`, `toolfind.h` (new) | `tool_find(name, env, out, cap)`: the same order as `find` in `remote/src/dl/tools.rs`: the variable (`CONQUEROR_YTDLP`), the `tools` folder and the folder of the program, the Links folders of winget, `~/.local/bin`, then PATH. In a test run (`plat_test_run`) only the variable counts, so a test never uses the real YouTube. |
| `src/runout.c`, `runout.h` (new) | `run_output(args, n, max, timeout_ms, stop, ctx, &code)`: starts a program without a window and returns its standard output. It is the pipe code of `measure` in `src/play/loud.c`, with a time limit and `plat_proc_kill_tree`. |
| `src/ytcover.c`, `ytcover.h` (new, in `conq_covers`) | Pure: `ytcover_query`, `ytcover_pick` (the results of a search), `ytcover_proof` (the full data of one upload), `ytcover_square` (the crop). Not pure: `ytcover_find(song, hash, stop)`, which `search` in `covers.c` calls. |
| `src/covers.c`, `covers.h` | `search`: after `search_album` gives nothing, it calls `ytcover_find`. `covers_version(title)`: the table of version words moves here from `version_of` in `src/tagfind.c`, so the two searches use one rule. `covers_source(picture)`: tells if a cached picture is from YouTube. `covers_reject` also writes the `y-` record. `covers_youtube_enabled`, `covers_set_youtube`. |
| `src/webget.c` | A row for `i.ytimg.com` in `hosts[]`, with a pause of 500 ms. |
| `src/plat/plat_quick.h`, `plat/win/quick.c`, `plat/linux/image.c` | `plat_image_pixels(path, max_side, &w, &h)`: RGBA for the bar check. `plat_image_crop(src, dst, x, y, side, out_side, quality)`: a square JPEG. Windows uses WIC as `plat_image_write` does. Linux uses the stb code that is there. |
| `src/play/art.c`, `art.h`, `panel.c` | `ArtKind` gets `ART_YOUTUBE`. The large cover shows the label of A.7. "Wrong cover" is there for `ART_ONLINE` and `ART_YOUTUBE`. |
| `src/ui_settings.c`, `src/ui_download.c` | The switch of A.8. `ui_download_install_ytdlp()` makes the install of `ui_download.c` public for the button. |
| `cmake/covers.cmake`, `cmake/linux.cmake`, `CLAUDE.md` | The new sources, the tests, the rows of the code map. |

### A.4 The search and the match rules

1. `ytcover_query` makes the text `<artist> <title>` from the clean names (`covers_clean`). A changed version ("slowed", "nightcore") stops here.
2. Call 1: `yt-dlp --ignore-config --no-cache-dir --no-warnings --flat-playlist --playlist-items 1-8 -J --encoding utf-8 --socket-timeout 15 -- "https://music.youtube.com/search?q=<text>#songs"`.
3. `ytcover_pick` keeps a result when the clean titles are equal, or one contains the other, and `covers_version` gives the same set of
   version words for the two titles (live, remix, acoustic, instrumental, karaoke, cover, demo, radio edit, extended, sped up, slowed,
   nightcore).
4. Equal titles come first, then the order of YouTube. The player takes the first three at most.
5. Call 2, for each of them: `yt-dlp --ignore-config --no-cache-dir --no-warnings -J --skip-download --encoding utf-8 --socket-timeout 15 -- "https://www.youtube.com/watch?v=<id>"`.
6. `ytcover_proof` accepts the upload when the description starts with "Provided to YouTube by", the fields `artist` and `track` pass
   `covers_match`, the version words are the same, and the length is known and different by 5 seconds or less. When the file has an album
   tag, `album` must be the same name. If the album is different, the next result gets its turn.
7. The thumbnail: from the list `thumbnails`, the JPEG address on `i.ytimg.com` with the largest height. WebP addresses are not used,
   because the player reads JPEG and PNG only. `web_get` downloads it (8 MB at most), and `covers_is_picture` checks it.

### A.5 The square (`ytcover_square`)

The function is pure: it gets RGBA and gives a square or "no cover".

1. Width equal to height (2% tolerance): the whole picture is the cover.
2. Width to height between 1.70 and 1.80, and a height of 480 or more: the centre square (side = height) is the candidate. It is the
   cover only when the two side strips are flat: the standard deviation of each colour channel in each strip is below 6. (The rules for a
   hard edge and for blur are gone. Step A1 did not need them, and one side of an official video passed the rule for blur.)
3. All other shapes (4:3 with bars above and below, a real 16:9 photo, a height below 480): no cover.
4. A square with a standard deviation below 4 is blank: no cover.

`plat_image_crop` writes the square as a JPEG with a side of 1200 pixels at most to `k-<hash of the song>.jpg`.

### A.6 Limits, cache and threads

- **Threads.** `ytcover_find` runs on the worker of `covers.c` (the song that plays) or of `src/play/artjob.c` (the queue). One lock in
  `ytcover.c` lets only one yt-dlp run at a time. The `stop` function of the caller ends the wait and kills the process tree.
- **Pause.** 4 seconds or more between two starts of yt-dlp. One call has a limit of 30 seconds.
- **Day limit.** 600 calls of yt-dlp in a day (a song without an ID needs 2 or more). `y-budget.txt` in the cache folder: `<day number> <count>`.
- **Blocked.** When yt-dlp ends with "Sign in to confirm", "HTTP Error 429" or "HTTP Error 403" in its error text, `y-pause.txt` gets
  the time. The player does not ask YouTube for 6 hours. The song gets no record, so a later search tries again.
- **Records** in the covers cache folder (`covers_folder`), next to the records that are there:

  | File | Content | Life |
  |---|---|---|
  | `y-<hash of the song>.txt` | `ok <video id> <file time>` | while the picture is there |
  | same | `none <file time>`: YouTube answered, no upload passed the rules | 30 days |
  | same | `wrong <video id>`: the user said so | until the user clears the cache folder |

- A `wrong` record also deletes `k-<hash>.jpg`, so another file of the same song does not get the wrong cover.

### A.7 What the user sees

- The menu of the song has the label "COVER FROM YOUTUBE" or "COVER FROM THE VIDEO" in the place where a generated cover has
  "GENERATED COVER" (`panel.c`). The large cover has "From YouTube" or "From the video" below it (`art_label`).
- The names in the queue do not show the ID at the end of a file name (`queue_drop_id`).
- The right-click menu of the song has "Wrong cover" (it is there now for covers from the internet). It removes the cover, and the
  player does not look for this song on YouTube again. The message stays "Cover removed. The player won't look for this one again."
- "Choose a cover…" stays the way to give the right picture. A cover that the user chose always wins (`covers_own`).
- "Find missing covers" in the queue menu also uses YouTube. Its last message does not change.

### A.8 The switch, and a PC without yt-dlp

- Settings > Playback gets a row below "Find cover art online": **"Find covers and names on YouTube"**, with the text "For a song that
  these databases don't have, the player sends its artist and title, or the video ID in its file name, to YouTube."
- The value is in `settings.txt` of the cache folder (`youtube=off`). It is on when "Find cover art online" is on. Private playback
  never searches (`store_is_private`, as now).
- Without yt-dlp the row has the button "Install yt-dlp" (`ui_download_install_ytdlp`). The player never installs a program. It skips
  the YouTube step without a message, and writes no `none` record.
- An old yt-dlp that gives no JSON: the same as "blocked", with a pause of 6 hours. "Update yt-dlp" in the download manager corrects it.

### A.9 Failure cases

| Case | Result |
|---|---|
| No network, or a time limit | `COVERS_OFFLINE` as now; no record |
| The JSON is not valid | no record, pause of 6 hours |
| Two uploads of two different albums pass, and the file has no album tag | the first by `covers_score`; the user can say "Wrong cover" |
| The thumbnail is not a JPEG or is smaller than 1 KB | no cover, record `none` |
| The song is a live version and YouTube has the studio version only | no cover (version words) |
| The file has no length (a damaged header) | no search on YouTube |

### A.10 Linux

`tool_find` looks in `~/.local/bin` and PATH. `run_output` uses the POSIX pipes of `plat_proc`. `plat_image_pixels` and `plat_image_crop`
use stb in `plat/linux/image.c`. No other difference.

### A.11 Tests

- `tests/test_ytcover.c` (pure): the query; `ytcover_pick` with saved JSON (a Topic upload, an official video, a live version, a
  wrong length, a missing length); `ytcover_proof` with and without the description; `ytcover_square` with made pictures (flat bars,
  blurred bars, a 16:9 photo, 4:3, blank, a square).
- `tests/ytdlp_stub.c`: a false yt-dlp (as `tests/clean_stub.c`). `CONQUEROR_YTDLP` names it. It prints the JSON of a file for a query,
  can wait, and can print the "Sign in to confirm" error. The test fails when it gets `--cookies` or no `--ignore-config`.
- `tests/test_covers.c`: `search` with the stub and `CONQUEROR_WEB_SERVER`: found, `none`, `wrong`, pause, day limit, stop in a call.
- `tools/test_player.py`: the false server answers `/i.ytimg.com/...` with a 1280 x 720 picture with bars.
- `tests/bare_player/covers_youtube.test`: the queue shows the cover, the label "FROM YOUTUBE", "Wrong cover", then the generated cover.
- `tests/test_toolfind.c`: the order of the folders, and the rule for a test run.

### A.12 Definition of done

1. The measure of step A1 is in this document: the hit rate and the wrong covers on 200 songs or more of the owner without a cover.
2. No wrong cover in the measure passes the rules. If one does, the rules become stricter before the release.
3. All tests of A.11 pass on Windows and Linux. `check_plat` and `check_text` pass.
4. With the switch off, or without yt-dlp, no process starts (the stub proves it).

## B. Song names from the sound

### B.1 What the user gets

"Song details" (`src/play/details.c`) also finds a song whose file has no tags and a useless name, for example `track03.mp3` or
`AUD-20240113-WA0007.mp3`. The player makes a fingerprint of the sound, and AcoustID tells the recording. The user sees the new
values and says yes before a file changes, as now. Undo works as now (`tagwrite_undo`).

### B.2 What is wrong in the idea, and the decisions

- **One application key is not sufficient.** From 1 January 2027, each user must connect an AcoustID account of his own. So this part
  can't work for all users without a step of theirs. The player shows this step only when a song needs it.
- **No new program on Windows.** The shipped `ffmpeg.exe` makes the fingerprint (`-f chromaprint`). `fpcalc` is only the second way, for
  a Linux ffmpeg without this muxer. The library is not linked, so no licence changes. The notice of Chromaprint is in
  `third_party/ffmpeg/NOTICES.md`.
- **AcoustID gives the artist and the title only.** The search of `tagjob.c` that is there then finds the album, year, track and cover in
  iTunes and MusicBrainz with these two names.
- **The sound is used only when the names fail.** A fingerprint costs 1 to 3 seconds of ffmpeg for each song.

### B.3 What the owner does (only the owner can)

1. Sign in on https://acoustid.org (it accepts a MusicBrainz or Google account).
2. Open https://acoustid.org/new-application. Register the name "Conqueror" with the version and the address of the project.
3. Copy the application key. It is not a secret (the service says: ship it with the application), but keep it out of the source.
4. Put it in the GitHub secret `ACOUSTID_APP_KEY`, and give it to a local build with `-DCONQUEROR_ACOUSTID_KEY=<key>`.
5. Confirm that Conqueror stays free of charge. If Conqueror is sold one day, AcoustID needs a contract (https://acoustid.biz).
6. For the test of step B6: connect the player to your account one time, with the code that the player shows.

**A build without a key:** `acoustid_app_key()` returns the CMake value, else the variable `CONQUEROR_ACOUSTID_KEY`, else "". With "",
the player shows nothing of this part and sends nothing. All tests run, because they set the variable to `test` and use the false server.

### B.4 What leaves the PC

| To | What | When |
|---|---|---|
| `api.acoustid.org` | the fingerprint (numbers from the first 120 seconds of the sound), the length in seconds, the application key, the user key | one request for a song that needs it, after the user started "Song details" |
| `api.acoustid.org` | the application key and the name of the PC (the optional `device`; the player sends "Conqueror" in its place) | when the user connects |
| iTunes, MusicBrainz | the found artist and title | as now |

The path, the file name and the tags never go to AcoustID. The fingerprint tells the service which known recording the sound is. The
player never submits a fingerprint to the database.

### B.5 Files and functions

| File | Change |
|---|---|
| `src/acoustid.c`, `acoustid.h` (new, in `conq_play`) | Pure: `acoustid_body` (the POST text), `acoustid_read` (the answer into `TagHit` rows with a score), `acoustid_link_read`, `acoustid_status_read`, `acoustid_app_key`. |
| `src/tagfind.c`, `tagfind.h` | `tagfind_useless(const TagWant *)`: the rule of B.6. `TagSource` gets `TAG_ACOUSTID`. `tagfind_choose` gives a hit of this source `TAG_STRONG` only by the rules of B.7. |
| `src/play/soundid.c`, `soundid.h` (new) | `soundid_print(path, out, cap, stop)`: the fingerprint with ffmpeg (`vis_find_ffmpeg`, `run_output`), else with `fpcalc` (`tool_find("fpcalc", "CONQUEROR_FPCALC")`). `soundid_can()`: one call of `ffmpeg -hide_banner -h muxer=chromaprint`, kept for the run. `soundid_key`, `soundid_connect`, `soundid_poll`, `soundid_disconnect`: the user key in `acoustid.key` of the state folder. |
| `src/webget.c`, `webget.h` | `web_post(url, headers, body, ...)` and a row for `api.acoustid.org` with a pause of 400 ms. A 429 gives a pause of 30 seconds, and the second one of 5 minutes. |
| `src/plat/plat_http.h`, `plat/win/http.c`, `plat/linux/http.c` | `plat_http_post_form(url, user_agent, headers, body, timeout, max, &res)`. The keys go in the headers `Acoustid-App-Key` and `Acoustid-User-Key`, not in the address. |
| `src/play/tagjob.c` | `search_folder`: a row that would end as `ROW_NONE`, or whose name is useless, gets `soundid_print` and one lookup. The found names fill `w[i].have` for the search that is there. New `RowState`: `ROW_NEEDS_KEY`. |
| `src/play/details.c` | The words of B.8, the Connect sheet, and the note "From the sound" on a row. |
| `src/ui_settings.c` | Settings > Playback: the state of the connection and "Disconnect". |
| `CMakeLists.txt`, `cmake/play.cmake`, `.github/workflows/` | `CONQUEROR_ACOUSTID_KEY`, the secret, the new sources and tests. |

The fingerprint command: `ffmpeg -nostdin -hide_banner -loglevel error -protocol_whitelist file,pipe -i <file> -map 0:a:0 -vn -sn -dn -t 120 -f chromaprint -fp_format base64 -`.
Silence detection stays off (algorithm 1), as the FFmpeg page tells for AcoustID.

### B.6 When a name is useless (`tagfind_useless`)

After `tagfind_from_name`, the song is useless when it has no artist tag and one of these is true for the title:

- it is empty, or has 2 letters or fewer;
- it has digits and signs only;
- it is one of `track`, `audio`, `aud`, `song`, `rec`, `recording`, `voice`, `file`, `untitled`, `unknown`, `new recording`, with or
  without a number;
- it is a name of a phone or a chat program (`AUD-<date>-WA<number>`, `VID_<date>_<time>`), or 12 or more hex digits or a UUID.

A song with a usable name that iTunes and MusicBrainz do not find also gets a fingerprint. A song shorter than 30 seconds never gets one.

### B.7 The match rules for an answer of AcoustID

- The first result must have a score of 0.90 or more, and one of its recordings a length within 7 seconds of the file.
- The recordings of this result vote: the pair of artist and title (`tagfind_same`) with the most recordings wins. A tie is weak.
- A second result with a different title and a score within 0.05 of the first: weak.
- A score from 0.70 to 0.90: weak. Below 0.70: not found.
- The file has a usable title, and the found title is different: weak.
- A weak hit is `TAG_WEAK`. The sheet shows it, and it is not selected, as weak hits are now.

### B.8 The connection of the user

1. A search finds songs that need the sound, and there is no user key. Their rows show "Needs your AcoustID account."
2. The sheet shows one line: "5 songs have no usable name. Connect AcoustID to find them from their sound." with the button "Connect".
3. "Connect" calls `v2/user/request_link`. The player keeps `user.apikey` at once, shows the code and the button "Open acoustid.org", and
   tells when the code ends. It asks `v2/user/link_status` each 3 seconds until `approved`, `declined` or the end time.
4. `approved`: the search of these rows starts again. `declined`, `revoked`: the key goes, and the player asks only after a new click.
5. Error 21 or a refused key in a lookup: the rows go back to "Needs your AcoustID account."

All words go through `docs/notes/product-voice.md` in step B5 (`check_text`).

### B.9 Threads and failure cases

The worker of `tagjob.c` does the fingerprint and the lookup, one song at a time. The poll of the connection is a small worker in
`soundid.c`. The window only reads states.

| Case | Result |
|---|---|
| No ffmpeg with the muxer and no fpcalc | the rows stay "Not found."; Settings tells what is missing |
| ffmpeg can't read the file, or the fingerprint is shorter than 200 characters | "Not found." |
| No network | "No answer. Check your connection." (as now) |
| 429 | the pause of `web_post`; the row waits |
| The file is only online (`TAGW_CLOUD`) | no fingerprint: it would download the file |
| Private playback, or "Find cover art online" is off | no request, as now (`S.online`) |

### B.10 Linux

The ffmpeg of the system can be without the muxer. Then the player uses `fpcalc` (package `chromaprint` or `libchromaprint-tools`). The
package files of `packaging/linux/` name it as an optional package. The user key file has the mode 0600.

### B.11 Tests

- `tests/test_acoustid.c` (pure): the body, answers (one clear recording, a tie, a low score, a wrong length, error 14, error 21, not
  JSON), the link answers of each state.
- `tests/test_tagfind.c`: `tagfind_useless` with 40 names, and `tagfind_choose` with hits of `TAG_ACOUSTID`.
- `tests/test_soundid.c`: the fingerprint of a made sine song with the real ffmpeg (skipped without the muxer), equal on two runs.
- `tools/test_player.py`: the false server answers `/api.acoustid.org/v2/lookup`, `request_link` and `link_status`, and fails a request
  that has a key in the address or a path in the body.
- `tests/bare_player/details_sound.test`: a file `track03.mp3`: "Needs your AcoustID account.", Connect, the code, approved by the false
  server, the found names, the write, Undo.
- A build with an empty key and without the variable: `details.test` passes, and the false server gets no request for AcoustID.

### B.12 Definition of done

1. The owner did B.3, and a release build has the key.
2. On 100 songs of the owner with removed tags and new names, the measure is in this document: found, weak, wrong. No wrong name is strong.
3. The tests of B.11 pass on Windows and Linux.
4. Settings > Playback tells in one sentence what goes to AcoustID.

### B.13 What was built, and what is not measured (2026-12-30)

- The files are `src/acoustid.c` (pure) and `src/play/soundid.c`, with `web_post` in `webget.c` and `plat_http_post_form`. The keys go in the
  heads `Acoustid-App-Key` and `Acoustid-User-Key`, never in an address and never in a body.
- A user key that waits for its approval is in `acoustid.wait`, an approved one in `acoustid.key` (state folder). When the user approves the code
  after the player closed, the next search finds this.
- A server that asks for a pause gets one more request after 30 seconds. The next refusal starts a pause of 5 minutes. In this time a song shows
  "No answer" at once, so the sheet does not stand still.
- Without a key, `soundid_on()` is false: no row, no text and no request (`tests/bare_player/details_sound_off.test`).
- **Not measured, because there is no key:** a real answer of AcoustID, the two result limits (0.90 and 0.70) on real songs, and the form of an error.
  The reader takes the error numbers 14 and 21 from the documentation. For a wrong key it also looks at the text.
- **Not measured, because `fpcalc` is not on the PC:** the comparison of B2. The ffmpeg that Conqueror ships gives a fingerprint of algorithm 1
  (it starts with `AQ`), which is the algorithm of the database, and two runs give the same text (`tests/test_soundid.c`).

## C. A play log for the shuffle

### C.1 What the user gets

Smart shuffle puts the songs that the user chooses by hand earlier, and the songs that the user skips later. A skip counts less each
week. Some places go to songs that the user did not hear for a long time. All rules are fixed numbers in `src/play/taste.c`.

### C.2 The log

`player-log.txt` in the state folder, one line for each song that started (music mode only):

```
<start, file time, hex> <hash of the path, 16 hex> <how> <heard s> <length s> <end> <local hour> <hash of the song before, or 0>
```

| Field | Values |
|---|---|
| how | `h` by hand (`queue_play`, `queue_open` with an index, "Play next", Previous), `s` the shuffle chose it, `o` the next in order |
| end | `e` the song ended, `n` Next, `p` the user chose another song, `q` the player closed, or Previous (it tells nothing about this song), `x` removed |
| heard | the seconds of `S.heard` (speed counted), not more than the length |

- A song that did not play at all (the kept queue of the last time) gives no line. An end by itself is `e` in the last 20 seconds or with
  80% heard (a crossfade ends a song early), else `n` (a key of mpv).
- An **early skip** is an end `n` or `p` with less than 20 seconds or less than 15% heard. A **late skip** has 50% or more.
- The file holds 50,000 lines at most. `store_close` then removes the oldest 10,000.
- Two windows: `store_close` reads the file again and adds only its own new lines, as `plays_merge` does.
- Private playback writes nothing (`store_is_private`).
- `player-plays.txt` stays as it is. Videos and the watched marks use it.

### C.3 Files and functions

| File | Change |
|---|---|
| `src/play/store.c`, `store.h` | `PlayEvent`, `plays_log(const PlayEvent *)`, `plays_log_read(&n)`. `plays_clear` also empties the log. Own lines older than `player-cleared` do not get written. |
| `src/play/queue.c` | `S.cause` and `S.end`: `queue_play`, `queue_open`, `queue_step`, `queue_remove` and the automatic change set them. `check_playing` keeps the cause of the new song. `leave` calls `plays_log` with the hash of the song before. `shuffle_now` fills the new fields of `ShuffleSong`. |
| `src/play/taste.c`, `taste.h` (new, pure, in `conq_play`) | `taste_build(events, n, now)` and `taste_of(table, song, hour)`: the numbers of C.4. |
| `src/play/shuffle.c`, `shuffle.h` | `ShuffleSong` gets `like`, `has_like`, `hour_fit`, `surprise` and `after[4]`. `numbers`, `pair` and `at_place` use them (C.4). |
| `src/player.c` | `player_kept_clear`: `player-log.txt` joins `names[]`. |
| `tests/bench_shuffle.c` (new) | The check of C.6 on a log file. |

### C.4 The fixed rules

**Like** of a song: the sum of its events. Each event has a value and loses half of it after its half-life.

| Event | Value | Half-life |
|---|---|---|
| Started by hand, heard 50% or 30 seconds or more | +3 | 90 days |
| Started by the shuffle or in order, heard 80% or more | +1 | 90 days |
| Early skip of a song that the shuffle or the order started | -2 | 30 days |
| Early skip of a song that the user started by hand (a wrong click) | -0.5 | 30 days |
| Late skip, or the player closed | 0 | |

The sum stays between -6 and +9.

**In the cost** (`numbers` in `shuffle.c`), with a log of 50 events or more:

- `4 * shuffle_skip_rate(plays, skips)` becomes `1.0 - 0.35 * like`, kept between -2 and 4. A song without events has 1.0, as now.
- The cost for a song that played lately stays: `6 * exp(-hours / 72)`. The star rating and the bonus for a song that never played stay.
- **Hour:** a song with 5 positive events or more gets `-0.5 * fit`. `fit` goes from -1 to 1: the share of its positive value within 2
  hours of the hour now, against the share of all songs.
- **Song before** (`pair` at distance 1): B after A costs 1.0 less when the user started B by hand directly after A 3 times or more.
  It costs 0.5 more after 3 early skips of B directly after A. Each song keeps its 4 best partners.
- **Surprise** (`at_place`): the places 4, 12, 20 and so on are for surprise songs. A surprise song has no event in 180 days, or a
  negative like whose last skip is older than 60 days. At these places it costs 2.0 less, and each other song costs 1.0 more.

With fewer than 50 events, or after "Clear play history", the present rules work without a change.

### C.5 Threads, failure cases, Linux

All of it runs on the window thread, as `store.h` tells. `taste_build` reads 50,000 lines in some milliseconds, and `queue.c` keeps the
table until the log changes. A line that is not valid is ignored. A log that can't be read gives the present rules. A file that moved has
a new hash and starts without events. Linux has no difference.

### C.6 How to check that it is better

`bench_shuffle <player-log.txt>` uses the first 80% of the events (by time) as the past and the last 20% as the test.

1. For each test event it calculates the start cost of the song with the present rules and with the new rules, from the past only.
2. **Measure 1 (AUC):** a rule is good when the songs that the user then chose by hand or heard to the end have a lower cost than the
   songs that the user then skipped early.
3. **Measure 2:** the early-skip share of the test songs in the cheapest third of each rule.
4. The new rules pass when the AUC is higher by 0.03 or more and measure 2 is not higher, on a log with 500 test events or more.

The limit of this check: the log comes from the present shuffle, so it does not show songs that the present shuffle never played.

`tests/test_taste.c` has a made listener with secret likes and a fixed seed. The new rules must give 15% fewer early skips than the
present rules in 2,000 simulated songs. This test decides the merge. The log of the owner decides the default (step C5).

**Results with made data** (the log of the owner does not exist yet):

- The made listener: 15.9% fewer early skips, as a mean of 5 and also of 40 more listeners. The limit is 15%, so the margin is small. Most of
  the gain comes from the songs that the listener starts by hand.
- `bench_shuffle` with 6,000 made events: over 28 days the AUC goes from 0.64 to 0.73, over 100 days from 0.71 to 0.75 (both pass). Over 500
  days with a taste that never changes, it goes from 0.77 to 0.76 (no pass), because the new rules forget old skips on purpose.
- The order of 1,500 songs takes about 19 ms in place of 18 ms.

So "Learn from my plays" (`shuffle-learn`) is off until `bench_shuffle` passes on the log of the owner.

### C.7 How the user clears the log

- "Clear play history" in the queue menu of the player (`panel.c`) clears the plays and the log. The message stays "Play history cleared."
- "Clear playback history" in Conqueror (`ui_history.c`, `player_kept_clear`) deletes the log file too. Its text "the plays of songs" is correct.
- The pref `shuffle-learn=0` in `player-prefs.conf` stops the use of the log. The shuffle menu gets the check row "Learn from my plays".

### C.8 Tests and definition of done

- `tests/test_store.c`: the lines, the limit, two writers, clear, private.
- `tests/test_taste.c`: each row of the table in C.4, the half-lives, the limits, the hour, the partners, the made listener.
- `tests/test_shuffle.c`: the present tests pass without a change when `has_like` is false. New: a liked song comes earlier, a skipped
  song comes later and comes back after 90 days, surprise places, the same seed gives the same order.
- `tests/bare_player/shuffle_log.test`: play, Next, a click on a row, close; `# file: player-log.txt has` the three lines; then
  "Clear play history" and an empty file.

Done: the tests pass on Windows and Linux, `bench_shuffle` passes on the log of the owner of 4 weeks or more, and the shuffle of 1,500
songs is not slower than 10% (measure `shuffle_order` before and after).

## Steps (one commit each)

**Part A**

1. A1: measure by hand with the installed yt-dlp and 20 known songs: the fields of a flat search, the description, the thumbnail sizes.
   Write the results into A.0. Correct A.4 and A.5 when a fact is different.
2. A2: `toolfind.c` and `runout.c` with `test_toolfind`. No caller yet.
3. A3: `covers_version` moves from `tagfind.c` to `covers.c`. The present tests pass.
4. A4: `ytcover_query`, `ytcover_pick`, `ytcover_proof` and their tests (pure).
5. A5: `plat_image_pixels`, `plat_image_crop` (Windows, Linux) and `ytcover_square` with its tests.
6. A6: `ytcover_find`, the records, the limits, the call in `search`, `ytdlp_stub`, the tests in `test_covers`.
7. A7: `ART_YOUTUBE`, the label, "Wrong cover", the hidden script.
8. A8: the switch in Settings, the install button, the code map.
9. A9: the measure on the songs of the owner (A.12), and stricter rules if necessary.

**Part B**

10. B1: `tagfind_useless` and its tests.
11. B2: `soundid_print`, `soundid_can`, `test_soundid`. Compare the ffmpeg fingerprint with `fpcalc` on 5 files, and write the result into A.0.
12. B3: `acoustid.c` (pure) with its tests. `CONQUEROR_ACOUSTID_KEY` in CMake and in the workflows.
13. B4: `plat_http_post_form`, `web_post`, the host row, the false server.
14. B5: the lookup in `search_folder`, `TAG_ACOUSTID` in `tagfind_choose`, `ROW_NEEDS_KEY`.
15. B6: the connection (`soundid_connect`, the sheet in `details.c`), Settings, the hidden script, the text check.
16. B7: the measure on 100 songs of the owner (B.12), Linux with `fpcalc`, the code map.

**Part C**

17. C1: `PlayEvent`, `plays_log`, the limit, the merge, clear in the player and in `player_kept_clear`, `test_store`.
18. C2: the causes and ends in `queue.c`, the hidden script. The log ships here. The shuffle does not change yet.
19. C3: `taste.c` with its tests and the made listener.
20. C4: the new fields in `shuffle.c`, the fill in `shuffle_now`, "Learn from my plays" (off), `bench_shuffle`, the code map.
21. C5: after 4 weeks of log, run `bench_shuffle` on the log of the owner. If it passes, the default becomes on.

## Risks

1. **AcoustID needs an account of each user from 1 January 2027.** Few users will connect. Part B then helps only them. Part A and the
   name parser stay the main way to high numbers.
2. **YouTube can block searches** or change the form of its pages. The pause, the day limit and the switch make this a missing cover, not
   an error. An old yt-dlp fails first.
3. **The thumbnail facts are not confirmed.** If album tracks do not have the cover in the centre square, `ytcover_square` rejects them
   and part A finds nothing. Step A1 comes first for this reason.
4. **A cover of the wrong release** (single or album) can pass when the file has no album tag. It is a real cover of the song, and
   "Wrong cover" removes it.
5. **The terms of YouTube** do not allow automated access. The owner decides if the switch is on in a release.
6. **The fingerprint of ffmpeg can be different from fpcalc.** Step B2 measures it. If it is different, AcoustID finds fewer songs, and
   the player must ship or ask for `fpcalc` on Windows too.
7. **The shuffle check uses a log from the present shuffle.** A pass does not prove that users like the new order more. The made
   listener and the switch "Learn from my plays" limit the damage.
8. **A path hash is the name of a song in the log.** A moved library loses its history. A key from artist and title is a later change.
9. **100% is not possible.** Songs that no database and no album track has (own recordings, rare mixes) keep the generated cover.
