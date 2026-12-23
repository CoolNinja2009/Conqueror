# M23: photo and media columns

People who sort photos, video and audio need the rating, the size of the picture and the date of the photo in the file
list. This plan adds them to the Details layout, sets the rating from the list, and shows it on thumbnails.

## What the user gets

1. Rating, Dimensions and Date taken are three columns of Details. They are off until the user selects them in the menu of
   the header. The user can move them, resize them and sort by them.
2. Group by has two new choices: Rating, and Date taken (a group for each month).
3. The right-click menu has a row of five stars for files that can have a rating. `:rate 4` does the same.
   A click on the present rating removes it. Ctrl+Z gets the old rating back.
4. A thumbnail shows its stars at the bottom left of the picture. A picture without a rating shows nothing.
5. `rating:5`, `rating:>=3`, `rating:none` and `rating:` (all rated files) work in search and in the folder filter. The
   header of Rating has these choices as a quick filter.

## Decisions

- Dimensions are the size after the EXIF orientation, as in the convert sheet. The sort uses the number of pixels.
- Date taken of a video is the "Media created" date. A date before 1990 in a video is an empty field of the camera.
- Files without a value come last in both sort directions.
- Group by Dimensions has no useful groups, so it is not there.
- The rating goes through the write path of the metadata editor. The editor now also shows Rating for audio.
- A RAW file and a PNG cannot hold a rating in a safe way. The message tells which formats can. There is no sidecar file (XMP).
- A video shows a rating that it has. Conqueror does not write one, because a write can copy the whole file.
- An online-only file is not read and gets no rating, because both download it. Only the values that the system has
  without a read show.
- On Windows, the rating goes to JPEG, TIFF, HEIC, MP3, M4A and WMA files. FLAC cannot hold it: the message tells it.
- Letters or digits alone do not set a rating, because they select files by name.

## Parts

| Part | File | Job |
|---|---|---|
| Columns | `src/cols.c`, `src/cols.h` | The `COL_*` list, the saved order, the saved widths and the hidden columns. No Bare |
| Facts | `src/photo.c`, `src/photo.h` | The worker threads and the cache of rating, size and date |
| JPEG | `src/jpeghead.c`, `src/jpeghead.h` | The fast reader of the JPEG header. No file access |
| Read | `plat_photo_read` in `src/plat/plat_media.h` | Windows: the property store and the codecs. Linux: `plat_props_*` and the image size |
| Write | `src/ui_quick.c` | One job on a worker for `:meta` and `:rate`, with Undo |
| Order | `src/tabs.c` | Sort, Group by and the folder filter with the facts |

### Reads

- The list asks only for the rows that it draws. A row that the user scrolled away goes out of the queue before its read.
- Sort, Group by and the folder filter need all files of the folder. These requests go to a second queue with a lower
  priority. It stops when the user leaves the folder. While values arrive, the order changes at most two times a second (ten times in
  a folder with fewer than 2,000 items).
- The property handler of Windows needs about 10 ms for each photo, and more threads do not help. So a JPEG goes to an own
  reader of its header first. It gives the values that Windows gives: the percent of EXIF, then the stars of EXIF. When a
  rating or a date is only in XMP or IPTC, or something is not clear, Windows reads the file.
- Three threads read. A thread that does not come back in 10 s is left behind, as in `media.c`.
- The key of the cache is volume, file ID, size and time. A search result has no file ID, so its key is the hash of its
  path in memory. The worker finds the real key before it reads.
- While a changed file is read again, the old value stays on the screen.
- The table is `photo_cache` (migration 17, because the branch for repositories has 16). It is disposable: Clear thumbnails empties it. It loads at the first use.

### Writes

- One job runs at a time. A job of less than 120 ms ends in the same frame. A longer one goes on while the window stays usable,
  and the stars change file by file. Ctrl+Z stops it and puts back the files that it changed.
- A write that fails starts again up to five times in 200 ms, because a thumbnail or a reader can hold the file.
- Windows puts a new file with a new file ID in the place of the photo. The tags and labels follow by the path.

### Saved column state

- New columns have the numbers after Git, so the saved widths of an older version keep their places. A width that is not
  there gets the width of a new tab.
- `columns.order` keeps its form: one digit for each column. Four digits from an older version get the new columns at the
  end. An older version that reads seven digits uses its default order.
- `columns.hidden` stays as it is. `columns.extra` holds the new columns that are on.

## Tests

- `tests/test_cols.c`: old and new forms of the order, the widths and the hidden columns.
- `tests/test_jpeghead.c`: the rules, the cases for the system, cut files and 200,000 damaged files.
- `tests/test_photo.c`: read, the same values from both readers, the cache after a restart, a changed file, a file with a new
  ID, a queue that stops, cloud attributes and the wait of a search.
- `tests/test_search.c`: `rating:`.

## Results (2026-12-23, this PC, Release)

| Measurement | Result |
|---|---|
| First read of 10,000 photos (3000 x 2000), for Sort by rating | 1.5 s (about 45 s with the property handler only) |
| UI pass while the wheel scrolls through them, columns off | 0.54 ms typical, 2.8 ms at 99% |
| The same with the three columns on, first read | 0.58 ms typical, 1.2 ms at 99% |
| The same with Sort by rating, first read | 0.57 ms typical, 1.0 ms at 99% |

Checked with copies: the rating of JPEG, TIFF, MP3, M4A and WMA files. The pixels and the sound stay the same, and Undo removes
the rating. PNG, FLAC, OGG, MP4, MKV and read-only files do not change. A rating of 400 photos, and Ctrl+Z during such a job.

Not checked: real RAW photos (a synthetic DNG gives its dimensions, a damaged CR2 gives empty cells), HEIC, a real file in the
cloud that is not on the disk, and the Linux build.
