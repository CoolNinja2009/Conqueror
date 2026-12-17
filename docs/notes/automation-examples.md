# Automation examples

This note gives 20 rules that people can use in Conqueror. Each rule uses the YAML format of the spec's
"Automation" section: `name`, `on` (the triggers), `if` (the conditions) and `do` (the actions). Each action is a
registry command, as you type it in the address bar after a `:`.

The rules engine (milestone 11) is the authority for the final format. If the engine changes a key, change this
note to match. The engine tests can read the YAML blocks of this note as fixtures.

## Words and placeholders in these examples

- `on` is a list of triggers. A rule runs when one of its triggers fires.
  - `folder` and `event`: a change in a folder. `event` is `created`, `changed`, `renamed` or `deleted`.
    `subfolders: true` also watches the subfolders.
  - `schedule`: a time. `daily 09:00`, `weekly mon 08:30`, `hourly` or `every 15m`.
  - `hotkey`: a key combination, for example `Ctrl+Alt+J`.
  - `menu`: a label. The rule shows in the right-click menu of the items that match the conditions.
  - `download: finished`: a download is complete (milestone 12).
  - `transfer: received`: a peer sent files (milestone 9).
  - `peer: online`: a paired computer is available (milestone 9).
- `if` is a list of conditions. All of them must match. A condition can be `name` (wildcards), `type`
  (`file` or `folder`), `ext`, `size` (`> 100mb`), `modified` or `created` (`older 30d`, `newer 1h`), `tag`
  (milestone 14) and `peer`. A `folder` condition with a schedule, hotkey or peer trigger runs the actions one
  time for each item of that folder that matches the other conditions.
- `do` is a list of commands. They run in sequence, and they stop at the first error.
- Placeholders: `{file}` is the item that started the rule (in quotes when it needs them), `{name}` is its name,
  `{stem}` is its name without the extension, `{ext}` is its extension, `{dir}` is its folder, `{year}`, `{month}`
  and `{day}` are the date of the run, and `{peer}` is the name of the peer.
- YAML 1.1 tools (for example PyYAML) read the key `on` as the value true. libyaml gives the plain text `on`, so the
  engine must read it as a key. The engine must also accept `"on"` in quotes.
- A rule with a command that changes files shows a dry run the first time and after each edit.

Some commands in these examples come in later milestones: `:download` (12), `:send` and `@peer` (9), `:tag` (14),
`:coder` (10) and `:edit` (13). Example 6 also needs `:archive extract` to take an archive and a destination as
arguments; today it asks for the destination. A rule that uses a command that is not in the registry is not correct, and the
engine tells you which command is missing.

## 1. Sort downloaded invoices

Moves each PDF invoice from Downloads into a folder for the year.

```yaml
name: Sort downloaded invoices
on:
  - folder: "%USERPROFILE%\\Downloads"
    event: created
if:
  name: "*invoice*.pdf"
do:
  - ":move D:\\Documents\\Invoices\\{year} {file}"
```

## 2. Put screenshots in a folder for each month

Moves new screenshots into `Screenshots\2026-12`.

```yaml
name: Screenshots by month
on:
  - folder: "%USERPROFILE%\\Pictures\\Screenshots"
    event: created
if:
  ext: png
do:
  - ":move \"%USERPROFILE%\\Pictures\\Screenshots\\{year}-{month}\" {file}"
```

## 3. Move installers out of Downloads

Moves setup files to an Installers folder, so that Downloads stays short.

```yaml
name: Collect installers
on:
  - folder: "%USERPROFILE%\\Downloads"
    event: created
if:
  ext: [exe, msi, msix]
do:
  - ":move \"%USERPROFILE%\\Downloads\\Installers\" {file}"
```

## 4. Clean old files from Downloads every week

Sends files older than 30 days in Downloads to the Recycle Bin. The Recycle Bin keeps them, so you can get them back.

```yaml
name: Clean old downloads
on:
  - schedule: weekly sun 20:00
if:
  type: file
  modified: older 30d
  folder: "%USERPROFILE%\\Downloads"
do:
  - ":delete {file}"
```

## 5. Compress a finished project folder

Adds an entry to the right-click menu of folders. It makes a 7z archive of the folder.

```yaml
name: Archive project
on:
  - menu: Archive this project
if:
  type: folder
do:
  - ":archive 7z {file}"
```

## 6. Extract downloaded ZIP files

Extracts each ZIP file that arrives in Downloads into a folder with the same name. The archive stays.

```yaml
name: Extract downloaded ZIP files
on:
  - folder: "%USERPROFILE%\\Downloads"
    event: created
if:
  ext: zip
  size: "< 2gb"
do:
  - ":archive extract {file} \"{dir}\\{stem}\""
```

## 7. Open today's notes folder with a hotkey

Opens the notes folder of today in a new tab.

```yaml
name: Today's notes
on:
  - hotkey: Ctrl+Alt+N
do:
  - ":tab new \"D:\\Notes\\{year}\\{month}\""
```

## 8. Copy camera photos to the backup drive

Copies each new photo from the camera import folder to a second drive.

```yaml
name: Back up camera photos
on:
  - folder: "%USERPROFILE%\\Pictures\\Camera Roll"
    event: created
if:
  ext: [jpg, jpeg, heic, raw, dng]
do:
  - ":copy \"E:\\Backup\\Photos\\{year}\" {file}"
```

## 9. Sort videos from the phone

Moves videos that a paired phone sends into the Videos folder.

```yaml
name: Phone videos to Videos
on:
  - transfer: received
if:
  peer: My phone
  ext: [mp4, mov, mkv]
do:
  - ":move \"%USERPROFILE%\\Videos\\From phone\" {file}"
```

## 10. Send finished renders to the laptop

Sends each new render to the laptop when it is online.

```yaml
name: Send renders to the laptop
on:
  - folder: "D:\\Renders"
    event: created
if:
  ext: [mp4, mov]
do:
  - ":send {file} @Laptop"
```

## 11. Tag large video files

Adds the tag `large` to videos bigger than 4 GB, so that you can find them with `tag:large`.

```yaml
name: Tag large videos
on:
  - folder: "D:\\Videos"
    event: created
    subfolders: true
if:
  ext: [mp4, mkv, mov]
  size: "> 4gb"
do:
  - ":tag add large {file}"
```

## 12. Move torrent downloads to the media drive

Moves a finished download into the media folder on the second drive.

```yaml
name: Downloads to the media drive
on:
  - download: finished
if:
  ext: [mkv, mp4]
do:
  - ":move \"E:\\Media\\Inbox\" {file}"
```

## 13. Share the Exchange folder when the desktop is online

Opens the shared folder of the desktop in a new tab when the desktop comes online.

```yaml
name: Open the desktop's Exchange folder
on:
  - peer: online
if:
  peer: Desktop
do:
  - ":tab new \"@Desktop\\Exchange\""
```

## 14. Make a weekly ZIP of the documents folder

Makes a ZIP file of a work folder every Friday evening.

```yaml
name: Weekly documents backup
on:
  - schedule: weekly fri 18:00
do:
  - ":go D:\\Work\\Documents"
  - ":select all"
  - ":archive zip"
```

## 15. Open log files in the code editor

Adds an entry to the right-click menu of log files. It opens the file in the code editor.

```yaml
name: Open in the code editor
on:
  - menu: Open in the code editor
if:
  ext: [log, txt, json, yaml, ini]
do:
  - ":coder {file}"
```

## 16. Trim a recording in the video editor

Adds an entry to the right-click menu of screen recordings. It opens the video editor.

```yaml
name: Trim a recording
on:
  - menu: Trim in the video editor
if:
  name: "Recording*"
  ext: mp4
do:
  - ":edit {file}"
```

## 17. Move scanned documents by name

Moves scanner output that starts with `receipt` into the receipts folder.

```yaml
name: File scanned receipts
on:
  - folder: "D:\\Scans"
    event: created
if:
  name: "receipt*"
  ext: [pdf, jpg]
do:
  - ":move \"D:\\Documents\\Receipts\\{year}\" {file}"
```

## 18. Copy the path of the current folder with a hotkey

Copies the path of the folder in the active tab as text.

```yaml
name: Copy the folder path
on:
  - hotkey: Ctrl+Alt+C
do:
  - ":path folder"
```

## 19. Calculate folder sizes on the media drive every night

Calculates the sizes of the main media folders at night, so that the Size column is ready in the morning.

```yaml
name: Media folder sizes
on:
  - schedule: daily 03:00
do:
  - ":go E:\\Media"
  - ":select all"
  - ":sizes recalculate"
```

## 20. Download links from a list

Adds an entry to the right-click menu of text files named `links.txt`. It downloads the first link of the
clipboard. Use this rule after you copy a link from the file.

```yaml
name: Download the copied link
on:
  - menu: Download the copied link
if:
  name: links.txt
do:
  - ":download {clip}"
```

## What these examples test

| Area | Examples |
| --- | --- |
| Folder triggers | 1, 2, 3, 6, 8, 10, 11, 17 |
| Schedules | 4, 14, 19 |
| Hotkeys | 7, 18 |
| Right-click menu | 5, 15, 16, 20 |
| Download finished (milestone 12) | 12 |
| Received transfer and peer online (milestone 9) | 9, 13 |
| Conditions: name, ext, size, dates, peer, type, tag | 1, 3, 4, 6, 9, 11, 17 |
| A list of values in a condition | 3, 8, 9, 15 |
| Several actions in sequence | 14, 19 |
| File-changing actions that need a dry run | 1, 2, 3, 4, 6, 8, 9, 11, 12, 17 |
| Placeholders `{year}`, `{month}`, `{dir}`, `{stem}`, `{clip}` | 1, 2, 6, 7, 20 |
