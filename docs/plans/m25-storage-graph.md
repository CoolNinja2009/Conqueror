# Milestone 25: the storage graph

The owner drew a graph of "Storage used" against "Time", with a mark for the maximum. Each folder, each drive and This PC
gets this graph, in the row where the Git timeline is. A click opens a large view with the details.

## 1. What the user sees

- **The strip.** A row above the file list, in a folder, a drive and This PC. It has a drop-down (Storage graph or Git timeline),
  the range, the graph, the size, and a button for the large view.
- **The scale.** A drive shows its used space and a line at its maximum. This PC adds all local disks. A folder has no maximum,
  so the scale ends just above its highest point.
- **The drop-down.** In a repository, it has the Git timeline and the storage graph. The choice is kept for each repository.
- **The large view.** Five forms of the graph, a list of what changed and when, figures, a forecast, limits, notes and an export.

## 2. Decisions

| Question | Decision |
|---|---|
| Where does the past come from? | The creation dates of the files that are there now give an estimate of the past. Conqueror records the real values from now on. The graph shows the estimate as a dashed line and the recorded part as a solid line. |
| What about files that the user deleted? | The estimate cannot show them, so "Removed" counts only the recorded part of a period. |
| Which folders are calculated? | Only the folder that the tab shows ("source folder"). The scan stops when the tab goes to another folder. A drive is scanned one time for its past, in the background. |
| Network, cloud and removable places | No automatic scan of a folder there. The strip has the button Calculate. |
| Which strip is first in a repository? | The choice in the drop-down for this repository. Without one: Git for the Programmer profile and for a PC without a profile, else the storage graph (`strip.git_first`). Power user starts with the storage graph. With both profiles, Git is first (section 2.1 of `m24-profiles.md`). |
| Drive totals | The system gives them without a scan, at each visit and each 5 minutes while Conqueror runs. |
| Used space and the sum of the files are not the same | The past of a drive is anchored to the first recorded value. The part that no file explains counts as "there from the start". |
| Free space of This PC | The local disks that are connected now. A disk without a value for a date gives its first known value, so a new disk makes no step. |

Other ways that were examined:

- **Record only.** It is exact, but the graph is empty on the first day. It is the second half of this design.
- **The NTFS change journal.** It has deletes, but it needs an administrator and keeps only some days.

## 3. Parts

| File | Job |
|---|---|
| `src/storehist.c` | The model, without disk, database or UI: points, estimate, buckets, jumps, forecast, groups, log, CSV (`tests/test_storehist.c`) |
| `src/storescan.c` | The workers: the scan of one folder, the samples of the drives, the saved points, the watch (`tests/test_storescan.c`) |
| `src/ui_storage.c` | The strip, the drop-down, its menus and the commands |
| `src/ui_storage_big.c` | The large view |
| `src/ui_storage_draw.c`, `src/shaders/storage.glsl` | The shapes of the graph on the GPU, with a fallback of boxes. The shader is in `timeline_shaders.h`, because a target can have only one shader header |

The time axis (zoom, pan, inertia, labels) is the one of the Git timeline (`TlAxis` in `gitlog.c`).

## 4. The scan

One scan gives a list of items, sorted by date. An item is one file with its name, or a cell: the small files of one hour, one
subfolder and one type together. When there are more than 200,000 named files, the limit for "small" doubles and more files go
into cells. Thus the memory has a limit also for a full drive. The scan reads no file content. It runs at low priority
while the user looks at the place, and in the background mode of Windows when not. On a busy disk that mode was 27 times slower.
For the strip, the scan works for one eighth of the time after the first 0.5 s (`dirsize_rest`). The large view and "Calculate
again" get full speed.

Sparse, compressed and large files count with their space on the disk, not with their size (`plat_file_disk_size`).

The date of a file is its creation date (when it came to this disk). Without one, or with a date in the future, it is the
date of the last change.

Each sample of a drive comes from a short thread of its own (`DriveRead`). A disk that sleeps, or a volume that Windows mounts
again, can hold a call for 10 seconds. The state thread must not wait for it, because it also starts the scans of the folders. A
drive that did not answer is not asked again. This PC waits one second for a new drive, then it shows the drives that answered.

## 5. Saved state (migration 18)

- `storage_points`: key, time, used, total, files, source (0 estimate, 1 recorded).
- `storage_parts`: the size of each subfolder when it changed. The log uses it to name the folder that grew or shrank.
- `storage_places`: the path of a key, the switch "Keep a daily record", and the limit.
- `storage_notes`: the notes of the user.

The key of a folder is the volume and the file ID, so a rename keeps the history. The key of a drive is its volume.
Recorded points become fewer with age: all for 7 days, one for each hour for 90 days, then one for each day.
A folder that nobody opened for a year goes, unless it has a daily record, a limit or a note.

## 6. The large view

| Part | Content |
|---|---|
| Forms | Total, Folders (drives in This PC), Types, Changes (bars for each period), Calendar (a year of days) |
| Range | Day, week, month, 3 and 6 months, year, all. The wheel zooms, Shift and the wheel move, a drag selects a period |
| Figures | Used now, change, new files, removed, largest day, the usual month or "Full in about 5 months" |
| Jumps | The largest steps have a number on the graph. A click selects the period and shows its files |
| Log | One row for each hour, day, week or month: the change, the files, the folder and the largest file. A row opens to its files |
| Folders, Types, Largest files | The same period, by folder, by type and by file. A folder or a drive opens its own graph |
| Forecast | A dashed line into the future from the last 90 days |
| Limit | A line at a size that the user sets. A toast tells when the place passes it, and again only after the size was 2% below it |
| Notes | A text at a date, on the graph and in the log |
| More | Keep a daily record, Calculate again, Find space to clean, Show in Tree, Export a table (CSV), Copy a summary |

## 7. Colours

The parts of a stack use the eight validated colours of the chart palette, in a fixed order, and "Other" is gray. The Total graph
uses the accent. High contrast uses the system colours.

## 8. Tests

- `test_storehist`: the estimate, the join with recorded points, This PC, buckets, jumps, forecast, groups, CSV, sizes.
- `test_storescan`: a real folder with set dates, the saved points after a restart, a rename, a delete, the limit, thinning.
- Captures of the strip and of the large view in Liquid, Normal and Nexus, dark and light.
