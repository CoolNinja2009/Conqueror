# Media wording and manual test

Wording is sentence case, no exclamation marks, and matches the strings in the app (`src/ui_*.c`, `src/watch.c`,
`src/player.c`, `src/ui_getplayer.c`). Both appearances (Liquid and Normal) show the same wording.

The rules for all areas are in `docs/notes/product-voice.md`.

## Wording

### Playing a video

| Where it appears | Title / control | Body / toast |
| --- | --- | --- |
| Video tile on hover or keyboard focus (no progress) | Play | |
| Video tile on hover or focus (unfinished progress) | Resume / Start over | |
| Video context menu (single selected video, no progress) | Play | |
| Video context menu (single selected video with unfinished progress) | Resume / Start over | |
| Video context menu (another player is installed) | Play in VLC / Play in mpv | |
| Video context menu (selected videos) | Mark watched / Clear progress | |
| Context menu, no playable video target | Play | Select a video first |
| Palette / menu with a video selected | Play or resume the video / Start the video over | |
| Double-click / Enter on a video | (opens in the tracked player according to the preference) | |

### Always open with

| Where it appears | Title / control | Body / toast |
| --- | --- | --- |
| Context menu, one video, song or picture | Always open with… | |
| Sheet | Always open .mp4 files with | This applies in Conqueror only. You can change it here at any time. |
| First row, video or song | Default (the player in Conqueror) | |
| First row, picture | Default (the Windows default app) | |
| The row in use | Current | |
| Buttons | Choose another app… / Cancel / Always open | |
| After a choice | | .mp4 files now open with VLC media player. |
| After Default | | Conqueror opens .mp4 files the default way again. |
| The app is gone or doesn't start | | Couldn't open it with VLC media player. Choose another app in "Always open with". |

### Cover art of songs

| Where it appears | Title / control | Body / toast |
| --- | --- | --- |
| Context menu, all items are songs, none has a chosen cover | Add cover art… | |
| Context menu, songs, at least one has a chosen cover | Change cover art… / Remove cover art | |
| Picture dialog | Choose the cover art | |
| After Add | | Added the cover art / Added the cover art to 3 songs |
| Add, the picture cannot be read | | Can't read this picture |
| Add, some songs failed | | Couldn't add the cover art to some songs |
| Add, all songs failed | | Couldn't use this picture |
| After Remove | | Removed the cover art / Removed the cover art of 3 songs |
| Remove, no chosen cover | | The song has no cover art that you added |
| Command with no song | | Select a song first |
| Settings, Playback card | Find cover art and lyrics online | The player sends the artist and title of a song with no cover to iTunes, Deezer and MusicBrainz. For lyrics, it sends the artist, album, title and length of each song to LRCLIB. |
| Settings, Playback card | Find covers, names and lyrics on YouTube | For a song that these databases don't have, the player sends its artist and title, or the video ID in its file name, to YouTube. |
| Player, menus and Song details | Get lyrics / Get lyrics for 3 songs | Looking for lyrics: 3 of 12… |
| Player, end of the search | Save as .lrc / Undo / Close the result | Lyrics for 9 of 12 songs. 7 with times · 2 without times · 1 had them before · 1 has no words · 2 not found · 1 without an answer |
| Player, after Save as .lrc | | Saved 9 .lrc files. / Saved 8 .lrc files. 1 was there before. / Saved 8 .lrc files. 1 couldn't be saved. |
| Player, after Undo | | Removed 9 .lrc files. / Removed 8 .lrc files. 1 changed since the save, so it stays. |
| Lyrics page, source | | Lyrics from LRCLIB / From YouTube / From the song file / From the .lrc file |
| Player, no source had the song | | No cover art found for this song online. |

### Progress labels

| State | Text |
| --- | --- |
| Watched position and known duration (for example 24 of 90 minutes) | `24 of 90 minutes` |
| Watched position and duration under one minute | `24 of 59 seconds` (seconds) |
| Progress with unknown duration | `12 minutes in` (or `45 seconds in`, `1 minute in`) |
| Played to the end, or marked watched | `Watched` |
| No progress | (no bar, no chip) |

The thin bar under a video tile fills to `position / duration`; a completed video fills the whole bar and shows the
`Watched` chip. A video with unknown duration shows the elapsed-time label instead of a filled fraction.

### Continue watching and sorting

| Where it appears | Text |
| --- | --- |
| View menu item | Continue watching |
| Palette item | Continue watching: show or hide unfinished videos |
| Sort menu item | Last watched |
| Palette item | Sort by last watched |
| Status line when the filter is on | `· Continue watching` (after the item count) |
| Empty folder/filter state heading | No videos to continue |
| Empty state body | Videos you started and haven't finished appear here. |
| Empty state button | Show all items |

### Continue watching on Home

| Where it appears | Text |
| --- | --- |
| Heading of the block | Continue watching |
| Button when there is more than one row | Show all / Show less |
| Below the name | `%d min left`, `%d h left`, `%d h %d min left` |
| Name of the X button | Remove "%s" from Continue watching |
| Toast after the removal | Removed "%s" from Continue watching. |
| Toast when the file is not there | Couldn't find "%s". It may have moved, or its drive isn't connected. |
| Settings > Layout, group Home | Continue watching: The videos you didn't finish. Private playback hides them. |

### Library

| Where it appears | Text |
| --- | --- |
| Sidebar row, title of the view, command | Library |
| Pages | Films / Series / Music |
| Heading below the films | Other videos |
| Season 0 | Specials |
| A song without an artist, songs without an album | Unknown artist / Songs without an album |
| No folder yet | Your films, series and music in one place |
| Buttons for folders | Add Videos / Add Music / Choose a folder… |
| Button of a series | Continue S01E02 / Play S01E01 |
| Sort button | By name / Newest first |
| Status while the worker reads | Reading tags and lengths: %d of %d files… |
| Status when a folder is away | %d folder isn't connected. Its files come back with it. |
| Folder sheet | Library folders. When you remove a folder here, its files stay. |
| Settings > Layout | Library in the sidebar: The films, series and music in the folders you choose. |

### Watching, clearing and private playback

| Where it appears | Text |
| --- | --- |
| Video context menu / palette | Mark watched |
| Video context menu / palette | Clear progress |
| Toast after Mark watched (one video) | Marked as watched |
| Toast after Mark watched (several) | `%d videos marked as watched` |
| Toast after Mark watched with no video | Select a video first |
| Toast after Clear progress (one video) | Progress cleared |
| Toast after Clear progress (several) | `Progress cleared for %d videos` |
| Toast after Clear progress with no video | Select a video first |
| Palette item | Private playback: on or off |
| Toast turning private playback on | Private playback on for new videos. |
| Toast turning private playback off | Private playback off for new videos. |

### Choosing mpv or VLC

| Where it appears | Text |
| --- | --- |
| Palette item (mpv) | Play videos in mpv |
| Palette item (VLC) | Play videos in VLC |
| Palette item (mpv path) | Locate mpv |
| Toast choosing mpv when installed | Videos play in mpv |
| Toast choosing VLC when installed | Videos play in VLC |
| Toast choosing mpv when missing | Videos play in mpv once it's installed |
| Toast choosing VLC when missing | Videos play in VLC once it's installed |
| File picker title / filter for Locate mpv | Locate mpv.exe / mpv executable (`mpv.exe;mpv.com;ConquerorPlayer.exe`) |
| Toast after Locate mpv saves a file | Saved the mpv location. |
| Toast after Locate mpv gets a non-executable | Select an executable file, such as mpv.exe. |

### Player missing, unavailable or failed

| Situation | Text |
| --- | --- |
| Play finds neither tracked player and the get-a-player sheet is off | No app on this PC can play this video. (when Windows also couldn't open it) |
| Play asks for a specific missing player | mpv isn't installed / VLC isn't installed |
| Player could not be started | The player couldn't start. |
| Get-a-player sheet heading | Play videos with Conqueror |
| Get-a-player sheet body | This video opened in the Windows default player. With mpv or VLC, Conqueror remembers where you stopped and marks what you've watched. Install one, and Conqueror uses it automatically. |
| Get-a-player sheet checkbox | Don't show this again |
| Get-a-player sheet buttons | Not now / Install VLC / Install mpv |
| Installing heading | `Installing %s` (mpv or VLC) |
| Installing body | winget is installing %s in its own window. Answer any questions there. Conqueror starts to use %s when it's done. |
| Installing buttons | Hide (while installing), OK (when done/failed) |
| Done heading | `%s is ready` |
| Done body | Videos now open in %s, and Conqueror keeps track of what you watch. |
| Failed heading | `%s didn't install` |
| Failed body | winget stopped before it installed %s (code %lu). |

When a tracked player crashes or is killed, Conqueror shows no dialog: the next time the video is opened, Resume
uses the latest saved checkpoint (at most one 5-second checkpoint old). If the player can't be launched, the toast is
"The player couldn't start.".

### Clear playback history and thumbnails

| Where it appears | Text |
| --- | --- |
| Clear history sheet list title | Clear playback history |
| List help text | Removes video positions and watched status but keeps video files. |
| Count | Nothing kept / 1 video / `%d videos` |
| Confirm title | Clear playback history? |
| Confirm body | Removes saved positions and watched status. Video files and thumbnails stay. |
| Confirm buttons | Cancel / Clear |
| Toast after clearing | Playback history cleared. |
| Clear history sheet list title (lengths/posters) | Clear thumbnails |
| Clear thumbnails help text | Removes saved video lengths and posters but keeps playback history. |
| Clear thumbnails confirm body | Removes saved video lengths and posters. They're read again when shown. |

## Manual test: media recovery, rename and restart

Run each numbered test once in Liquid and once in Normal (switch in the dock's More menu or Ctrl+K). Make a
disposable folder with `powershell -ExecutionPolicy Bypass -File tools\make_media_fixture.ps1 -Path <a fresh folder
under %TEMP%>` (pass `-Ffmpeg <path to ffmpeg.exe>` if ffmpeg is not on PATH). Use a fresh
`CONQUEROR_STATE_DIR` under `%TEMP%` for the run, or a state folder you can clear, and do not touch personal
folders. Use `testsrc 61s.mkv` (or any 61 s clip) unless a step says otherwise.

1. Open the fixture folder in Conqueror. Hover a video tile, or focus it with the arrow keys.
   **Expected:** the tile shows **Play**; a video with saved progress shows **Resume** and **Start over**.
2. Play `testsrc 61s.mkv` in mpv (Conqueror Player is the mpv choice when installed). Let it play to about 0:24 by
   the player's clock (or use Right to seek, watching the player's time). Press Space to pause.
   **Expected:** the player pauses; Conqueror's list/tile shows a progress bar around 39% after a moment (or the
   `24 of 61 seconds` style label in the details bar).
3. Close the player window (or press `q` in Conqueror Player).
   **Expected:** the player closes; the tile keeps the progress bar at about 0:24.
4. Open the video again from Conqueror (double-click the tile or press Enter).
   **Expected:** playback resumes within 2 seconds of pressing Play/Enter, at about 0:24 (subject to seek
   precision), and the clock continues from there.
5. Pause at a different known point (for example 0:40) in the same player. Close the window. Reopen the video.
   **Expected:** it resumes at about 0:40 within 2 seconds.
6. Choose VLC (Ctrl+K → Play videos in VLC or **Play in VLC** in the context menu). Open the same video.
   **Expected:** VLC opens in `ConquerorVLC.exe`; **Resume** continues from the last position saved by mpv (about
   0:40), and pausing/closing VLC saves the new position.
7. Pause in VLC at about 0:20, close the VLC helper window, then open the video again with mpv selected.
   **Expected:** the video resumes in mpv at about 0:20 within 2 seconds; the same file resumes across both players.
8. Kill the player instead of closing it (Task Manager → End task on ConquerorPlayer.exe, or `mpv.exe`; for VLC,
   end `ConquerorVLC.exe`).
   **Expected:** Conqueror stays responsive; within one 5-second checkpoint of the last playing time, the saved
   position is still available when the video is opened again (Resume starts within about 5 seconds of where it was
   killed, never at the previous much older checkpoint).
9. Mark watched: right-click the video → **Mark watched** (or Ctrl+K → Mark watched). Reopen it.
   **Expected:** the tile shows **Watched**; opening the video (Play) starts at 0:00 even though it has a saved
   position; **Start over** also starts at 0:00.
10. Clear progress: right-click the video → **Clear progress** (or Ctrl+K → Clear progress).
    **Expected:** the bar and Watched chip disappear; the context menu now offers **Play** (not Resume); reopening
    starts at 0:00.
11. Continue watching: play a video partway, stop, then open the View menu (or Ctrl+K) and turn on **Continue
    watching**. **Expected:** the list shows only unfinished videos, the status line includes `· Continue watching`,
    and a folder with no unfinished videos shows "No videos to continue" / "Videos you started and haven't finished
    appear here." with a **Show all items** button. Turn it off again and all items return.
12. Sort by last watched: play two different videos at different times, then choose Sort → **Last watched** (or Ctrl+K
    → Sort by last watched). **Expected:** the most recently played video is first; sort by Name/Date/Type/Size
    restores normal sorting.
13. Private playback: Ctrl+K → **Private playback: on or off** (toast "Private playback on for new videos."). Play a
    video partway and close it. **Expected:** no progress bar or Watched status is saved for that playback; toggle
    private playback off again (toast "Private playback off for new videos.").
14. Rename and restart: with a video partway through (around 0:25), close Conqueror to the desktop. Rename the
    video in File Explorer (for example `testsrc 61s.mkv` → `renamed.mkv`). Start Conqueror again and open the
    fixture folder. **Expected:** the folder opens (restored tab or typed path); the renamed video shows the same
    progress bar (it is the same volume and file ID), and Resume continues near 0:25, within 2 seconds.
15. Restart after closing everything: close Conqueror and all players cleanly, start Conqueror, open the video.
    **Expected:** the saved position is still there (progress survives the app restart); Resume continues within
    2 seconds of the saved point.
16. Clear playback history: More → Clear history → **Clear playback history** → confirm **Clear** (or Ctrl+K).
    **Expected:** the sheet count shows the number of videos; after clearing, the toast says "Playback history
    cleared." and all progress bars/watched chips are gone; video files and thumbnails are untouched.
17. Player hotkeys (Conqueror Player): open a video in Conqueror Player, press Ctrl++ (audio delay +0.1), Alt++
    (zoom in; the picture grows), Ctrl+KP_ADD, Alt+KP_ADD and KP1/KP2/KP4/KP6/KP8/KP9 (zoom/scale), and `]`/`[`
    (speed). **Expected:** each changes the matching mpv property (zoom/scale/speed/audio delay) and the audio or
    picture reflects it; all default mpv bindings and any bindings in the user's input.conf work.

If a step fails, note the appearance, the exact visible text and what the player's clock/Conqueror's bar showed.
