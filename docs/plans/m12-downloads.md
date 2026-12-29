# Plan: milestone 12, the download manager

Tasks: the task list, milestone 12 ("`:download` with aria2 and yt-dlp as child processes, page scanning for other
links, Mark-of-the-Web, automation and peer hooks" and "The download window"). Spec: PRODUCT_SPEC.md, section
"Download manager", and exit test 12 ("HTTP, torrent, magnet and video-site downloads complete, resume after a
restart and carry Mark-of-the-Web").

## 1. Decisions

1. **`ConquerorRemote.exe` runs the downloads.** It is the only part of Conqueror that opens sockets and parses
   network data (`docs/notes/remote-protocol.md`). The Rust module `remote/src/dl/` starts aria2 and yt-dlp as
   child processes, talks to aria2 through JSON-RPC on 127.0.0.1, reads the HTML of pages for the link scan, and
   writes Mark-of-the-Web. The app has no network code. It shows the list and sends requests through the pipe.
2. **The list of downloads is the source of truth.** The process keeps it in `downloads.json` in the download
   folder of the state (section 4). aria2 has no session file. At the start of aria2, the process adds each
   download that is not finished again, with its old GID and `continue=true`. aria2 then continues from its
   `.aria2` control file. A yt-dlp download starts yt-dlp again, and yt-dlp continues its `.part` file.
3. **aria2 listens on 127.0.0.1 only**, on a free port, with a random 32-byte secret (`--rpc-secret`). The process
   gives aria2 `--stop-with-process=<its own id>`. The app starts the process in a job object, so aria2 and yt-dlp
   stop when Conqueror stops.
4. **What a link becomes** (the "check" of a new download):
   1. `magnet:`, `ftp://`, a link that ends in `.torrent`, or a `.torrent` file on this computer: aria2.
   2. `http://` and `https://`: the process reads the headers (GET, 20 s). A response that is not HTML: aria2.
   3. An HTML page: yt-dlp reads the page (`-J --flat-playlist`, 60 s). When an extractor other than `Generic`
      knows the page, yt-dlp downloads it.
   4. Any other page: the process reads up to 4 MiB of HTML and lists the links to files (section 3). The download
      waits in the state "Choose" until the user selects links. The video that the `Generic` extractor found is
      the first item of the list.
5. **Mark-of-the-Web.** Each finished file gets a `Zone.Identifier` stream with `ZoneId=3`, `HostUrl` (the link,
   or `about:internet` for a magnet) and `ReferrerUrl` (the page, for a link from a page). A torrent marks each of
   its files. A disk without streams (FAT32, exFAT) gets no mark; the download says so in its detail.
6. **Automation and peers.** When a download finishes, the app calls `rules_on_download_finished(path, link)`.
   `:download` has `CMD_IN_RULES`, so a rule can start a download, and a paired computer can run
   `:download LINK @COMPUTER` when its allowlist has `download`. A download can have a computer to send to: the
   app sends the finished file or folder there with the Conqueror network (`:send`).
7. **The download window is a workspace tab**, as the video editor is: "Downloads" in the tab strip, drawn in
   place of the folder. `:download ui show` shows it.
8. **The tools install on demand through winget**, in a console window of their own, as mpv does
   (`aria2.aria2`, `yt-dlp.yt-dlp`). The process finds them next to `ConquerorRemote.exe`, in winget's Links
   folders, and on `PATH`. yt-dlp gets the ffmpeg of the video editor (`--ffmpeg-location`) to join video and
   audio.

## 2. States

| State | Meaning |
|---|---|
| Checking | The process finds out what the link is (decision 4). |
| Queued | Waits for a free place (the limit of active downloads). |
| Active | Downloads. |
| Paused | Stopped by the user. It continues from the same place. |
| Seeding | A torrent that is complete and sends to other peers. It counts as finished. |
| Finished | All files are on the disk and have the mark. |
| Failed | The message says why. Retry starts it again. |
| Scheduled | Starts at the time that the user set. |
| Choose | A page. The user selects the links to download. |

## 3. The link scan

The scan reads `href`, `src`, `data-src` and `poster` of each tag, and `content` of `og:video`, `og:audio` and
`og:image`. It resolves each value against the page (and `<base href>`), and keeps `http`, `https`, `ftp` and
`magnet` links. It removes duplicates and fragments. It sorts the links by kind: video, audio, image, archive,
document, program, torrent, then other pages. It keeps at most 1000 links.

## 4. Files

The download folder of the state: `CONQUEROR_DL_DIR`, else `<CONQUEROR_STATE_DIR>\downloads`, else
`%LOCALAPPDATA%\Conqueror\downloads`.

| File | Contents |
|---|---|
| `downloads.json` | The list: link, kind, state, folder, name, GIDs, sizes, limits, the time to start, the computer to send to, the found links of a page |
| `active` | Is there while a download is not finished. At the start, the app looks for it and starts the process, so that downloads continue after a restart. |

The process writes `downloads.json` to `downloads.json.tmp` and renames it.

Each window has its own `ConquerorRemote`, but only one process runs the downloads (`remote/src/dl/share.rs`). This owner
holds a lock on the file `lock` and writes the name of its pipe to the file `owner`. The other processes send their
download requests through that pipe. When the owner ends, a process that watches the downloads becomes the owner and
continues them. Only the window of the owner gets the flag "finished now", so the rules run one time. `DL_SET` starts the
yt-dlp downloads again only when the download limit or the ffmpeg folder is different.

## 5. Pipe messages

The frames are those of `docs/notes/remote-protocol.md`. An older process answers with `E_PROTOCOL`.

| Kind | Request | Payload | Reply |
|---|---|---|---|
| 70 | `DL_ADD` | link, folder, send-to device (strings), flags `u32`, start time `u64` (Unix ms, 0 now), limit `u64` (bytes/s, 0 none), referrer string, options string | `NET_STARTED` with the download ID |
| 71 | `DL_WATCH` | none | `DL_EVENT` replies until `CANCEL` |
| 72 | `DL_CTRL` | ID `u32` (0 all), operation `u8`, value `u64` | `OK` |
| 73 | `DL_DETAIL` | ID `u32`, what `u8` | `NET_TEXT`: one line for each item, the fields separated by tabs |
| 74 | `DL_SET` | download limit `u64`, upload limit `u64`, active downloads `u32`, ffmpeg folder string, options string | `OK` |
| 75 | `DL_CHOOSE` | ID `u32`, count `u32` (1 to 1000), links (strings) | `OK` |
| 76 | `DL_OPTIONS` | ID `u32`, options string (new values; an empty value removes one) | `OK` |

**Options** are lines `key=value`. `remote/src/dl/opts.rs` has the list and checks each value.

- Videos: `quality`, `container`, `sound`, `subs`, `autosubs`, `items`, `browser`, `cookiefile`, `meta`, `sponsor`, `cut`.
- Files: `name`, `hash`, `user`, `pass`, `cookie`, `header`. The last four stay in memory. They are never in a file or on a command line.
- Torrents: `files`, `pick` (the torrent waits until the user selects files), `ratio`, `seedtime`, `trackers`.
- All downloads (`DL_SET`): `retry`, `bytype`, `proxy`, `ratio`, `seedtime`, `browser`, `cookiefile`.

`DL_ADD` flags: `AUDIO` 1 (yt-dlp keeps the sound only), `PAUSED` 2 (add it paused).

`DL_CTRL` operations: `PAUSE` 1, `RESUME` 2, `REMOVE` 3 (the files stay), `TOP` 4, `UP` 5, `DOWN` 6, `BOTTOM` 7,
`LIMIT` 8 (value: bytes/s, 0 none), `RETRY` 9, `START_NOW` 10, `CLEAR` 11 (ID 0: removes the finished and failed
downloads from the list), `SCHEDULE` 12 (value: Unix ms), `REMOVE_FILES` 13 (also deletes the partial files that
the download made), `STOP_SEEDING` 14.

`DL_DETAIL` what: `FILES` 1 (path, size, done, 1 when selected), `PEERS` 2 (address, client, download speed, upload speed, percent,
seeder), `TRACKERS` 3 (address, tier), `LINKS` 4 (link, kind, name), `LOG` 5 (one message on each line).

| Kind | Reply | Payload |
|---|---|---|
| 130 | `DL_EVENT` | ID `u32`, state `u8`, kind `u8`, flags `u32`, name, folder, link, error, path, send-to device (strings), done `u64`, total `u64`, download speed `u64`, upload speed `u64`, peers `u32`, seeds `u32`, added `u64`, start time `u64`, limit `u64`, position `u32` |

`DL_EVENT` with ID 0 is the state of all downloads: download speed and upload speed of all downloads, done = the
download limit, total = the upload limit, peers = the number of active downloads allowed, flags = the tools found
(`ARIA2` 1, `YTDLP` 2, `FFMPEG` 4), error = a problem of aria2 ("aria2 did not start").

`DL_EVENT` state: `CHECKING` 0, `QUEUED` 1, `ACTIVE` 2, `PAUSED` 3, `SEEDING` 4, `FINISHED` 5, `FAILED` 6,
`SCHEDULED` 7, `CHOOSE` 8, `REMOVED` 255 (the app removes the row). Kind: `UNKNOWN` 0, `FILE` 1, `TORRENT` 2,
`VIDEO` 3, `PAGE` 4. Flags: `AUDIO` 1, `JUST_FINISHED` 256 (this event is the end of the download: the app runs
the rules and the send), `NO_MARK` 512 (the disk did not take the mark), `PICK` 1024 (a torrent that waits for a selection of its
files). A download with the state `SCHEDULED` and an error text tries again at its start time.

## 6. App side

- `src/remote.c`: the calls `remote_dl_*`.
- `src/dl.c`, `src/dl.h`: the model on the UI thread, the watch thread, the hooks (rules, send), the start after
  a restart, the tool install.
- `src/ui_download.c`: the Downloads tab, the add sheet and the choose sheet.
- `src/ui_commands.c`: `:download LINK [FOLDER]`, `:download ui show`, `:download pause all`,
  `:download resume all`, `:download limit SPEED`.

## 7. Not in this milestone

- A tray icon. Downloads can continue without a window (Settings > Files): `ConquerorRemote.exe --downloads` takes the list when
  the last window closes. It ends when there is no more work, or after 30 minutes without new data.
- A browser extension that sends links to Conqueror.
