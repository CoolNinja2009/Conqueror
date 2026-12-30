# Conqueror Player: music and videos

The player treats a queue of songs and a queue of videos as two different things. More than half songs gives music mode, all else gives video
mode. *Queue options* > *This queue is* sets the mode by hand. Music mode plays without a gap and has shuffle. Video mode stops on the last
picture and shows *Up next*.

## Parts (`src/play/`)

| File | Job |
|---|---|
| `plist.c` | The queue as data: the kind of a file, the mode, M3U8 read and write, the order without shuffle |
| `shuffle.c` | The order of smart, plain and album shuffle |
| `queue.c` | The queue of mpv and its copy with tags, the kept queue, folders, repeat |
| `tagread.c`, `store.c` | The worker that reads tags. The choices (`player-prefs.conf`) and the plays (`player-plays.txt`) |
| `panel.c`, `pages.c`, `kit.c` | The side panel (*Queue*, *Lyrics*, *Sound*, *Picture*, *Subtitles*) and the shared controls |
| `art.c`, `artjob.c`, `../covergen.c` | The picture of an item, the search for missing covers, and the covers that are drawn from names |
| `details.c`, `tagjob.c`, `../tagfind.c`, `../tagwrite.c` | *Song details*: the sheet, its worker, the match rules, the write with a journal |
| `lyrics.c`, `lyricfind.c` | The reader of LRC files and subtitles, and where the words of one song come from |
| `lyricjob.c`, `lyricmany.c` | The words of the song that plays, *Get lyrics* for many songs, and *Save as .lrc* with its Undo |
| `soundid.c`, `../acoustid.c` | The names from the sound (AcoustID): the fingerprint, the account of the user, the answers |
| `taste.c` | What the log of plays (`player-log.txt`) says about a song, for the shuffle |
| `sound.c`, `soundrule.c`, `loud.c` | The equalizer, even loudness, crossfade, night sound and the sleep timer |

## Rules that are easy to break

- **Song details.** A write needs a sure match: the title, the artist and the length must agree. A song without a sure match stays as it is. The
  journal `player-tags-undo.txt` is on the disk before the first write, so *Undo last change* also works after a crash.
  A change goes to `player-tags-undo.txt.new` until its first song is written, so a change that fails keeps the undo before it. A value that
  is too long to show is never changed, and a name that is too long is never cut.
- **Files that the player has open.** The song that plays, the next song (mpv opens it early) and the old song of a crossfade are written later,
  or when the player closes.
- **Scripts.** `src/textfonts.c` gives Bare the fonts for the text that Inter can't draw, for Conqueror and the player. Bare opens a file when
  the first such character comes. Khmer, Burmese, Tibetan and vowels of India with a part on both sides need HarfBuzz to be fully correct.
- **Two windows.** Both use the same state files. A write reads the file again and adds only its own changes. *Clear playback history* in
  Conqueror writes `player-cleared`, so a player that is open does not bring the old plays back.
- **Commands to mpv.** mpv keeps about 1,000 answers. `queue.c` sends 400 commands at most and keeps the rest, or a long queue loses songs.
- **The order of covers.** The choice of the user, the file, a picture next to the song, the internet, then a generated cover. A generated
  cover is never saved and never goes to a file. Large views show "Generated cover".
- **Names from the sound (`soundid.c`).** Only a build with a key for AcoustID has this: `-DCONQUEROR_ACOUSTID_KEY=<key>`, or the variable with this
  name at the first run of cmake. Never write the key into a file of the repository. The search asks for the sound only when the names give nothing.
  The fingerprint, the length and the keys leave the PC, never a name or a path. Each user connects an account of AcoustID.
- **The log of plays (`store.c`).** `player-log.txt` has a hash of each song, the time, how it started and how it ended, and no name. "Clear history"
  deletes it. The shuffle uses it only when "Learn from my plays" is on (off at the start). Run `bench_shuffle <player-log.txt>` on a log of four weeks
  or more before you change this start value: it tells if the log predicts the skips better than the shuffle without it.
- **YouTube (`../ytcover.c`).** A song that no database knows gets the cover of its album track. With a video ID in the name or the comment of
  the file, only this upload counts. yt-dlp reads the pages, without the configuration and the cookies of the user. One call each 4
  seconds, 600 in a day, and 6 hours of pause after a block. `CONQUEROR_COVERS_LIVE=youtube test_covers` tries it with known songs.
  The switch is in Settings > Playback.
- **Requests.** `src/webget.c` makes all of them. They contain the artist, title, album and length of a song, never a path. The switch for online
  search in Settings stops all of them, and private playback asks for nothing.
- **Lyrics.** An `.lrc` file next to the song, the tag of the file, the cache (`lyrics` in the state folder), LRCLIB, then the subtitles of the
  video on YouTube. "Not found" stays for 7 days: `none` when only LRCLIB was asked, `none2` when YouTube was asked too. "No internet" does not stay.
- **Names for lyrics.** The names of the tags without "(Official Video)" and "VEVO", then the parts of "Artist - Title", then the names of the
  upload on YouTube. An answer counts only with the same title and artist and a length within 2.5 seconds. These names never go to the file.
- **Subtitles as lyrics.** Only for the video ID of the file or a sure match, only with the length of the song, and only the subtitles that a
  person made in the language of the upload. Automatic captions and translations never count. The page shows "From YouTube".
- **When the player looks.** The song that plays is looked for after 2 seconds, also when the page is closed. With the page open, it is at once.
- **Get lyrics.** For the queue, for the selected songs (Ctrl+click, Shift+click) and in *Song details*. It skips songs with an `.lrc` file, words in
  the tags or a cached answer. After 3 songs without an answer it stops. For one song, it asks again also when an earlier search found nothing.
- **Save as .lrc.** Only after a click, and never over a file. Undo removes the files of the last save that did not change. It ends with the player.
- **Gapless.** mpv opens the next song early. With the same format, the samples join without a gap. With the equalizer on, mpv starts the filter
  again for each file. A small step at the joint is then possible.
- **Crossfade.** A second mpv plays the end of the old song. There is no fade between songs that follow each other on an album, for songs
  below 30 seconds, for repeat one, and with exclusive audio. A move inside the song ends the fade.
- **Even loudness.** ReplayGain tags come first: album gain in the order of the album, track gain in shuffle. ffmpeg measures a song without
  tags (EBU R 128). The target is -18 LUFS with a true peak of -1 dB at most. `player-loudness.txt` keeps the results.
- **Volume.** Loudness, crossfade and the sleep timer change `volume-gain` only. The volume of the user stays.

## Tests

- Without a window: `test_plist`, `test_shuffle`, `test_tagfind`, `test_tagwrite`, `test_covergen`, `test_lyrics`, `test_soundrule`, `test_store`, `test_covers`, `test_ytcover`, `test_toolfind`, `test_taste`,
  `test_lyricfind` (`CONQUEROR_LYRICS_LIVE=1` tries it with known songs), `test_acoustid`, `test_soundid` (it needs the ffmpeg of the build).
- Hidden window: `python tools/test_player.py <build folder> [script.test]`. It makes its own media, answers as the music databases do, and
  makes no sound. `--keep <folder>` keeps the media for the next run.
