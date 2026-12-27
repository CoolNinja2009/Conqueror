# Milestone 14: Quick look, EXIF and ID3 editing, batch image convert

This plan is for the task list item "Quick look (Space) with preview handlers, images, PDF, fonts, audio and
archives; EXIF/ID3 editing; batch image convert and resize."

## 1. Decisions

- One core module, `src/quick.c` (in `splorer_core`, no Bare and no Windows), has the rules that tests can
  check: the kind of a file for Quick look, the text sniff, the table of metadata fields and the check of their
  values, the size words of a resize ("50%", "1920x1080", "800", "x600"), the fit of a picture in a size, and
  the name of a converted file.
- One UI module, `src/ui_quick.c` with `src/ui_quick.h`, draws the Quick look sheet, the metadata sheet and the
  convert sheet, and runs their commands. It does not change `app.h`.
- One platform file, `src/plat/win/quick.c` with `src/plat/plat_quick.h`, has all the Windows calls:
  - the host of a preview handler (`IPreviewHandler`) in a popup window that the main window owns. A child
    window does not show, because Bare's swap chain draws above the child windows,
  - the sound player (Media Foundation `IMFPMediaPlayer`, loaded from `mfplay.dll` at run time),
  - the property store of a file (`IPropertyStore`, `GPS_READWRITE`) for EXIF and ID3 values,
  - the image convert and resize (WIC: decoder, EXIF rotation, scaler, encoder).
- All actions are commands in `src/ui_commands.c`. The Space key, the context menu and the palette run these
  commands. There is no second code path.

## 2. Quick look

1. Space on the file list (without Ctrl) runs `:look`. Ctrl+Space still adds the item to the selection or
   removes it.
2. The sheet covers the window. It shows the name, "N of M", the size and the date, and the buttons Open,
   Edit metadata (pictures and sound files only) and Close.
3. Space, Esc, or a click outside the panel closes it. The Left, Right, Up and Down arrows go to the
   previous or the next item of the folder. The selection and the focus of the list move with them, so the
   list shows the same item after the close.
4. The content by kind:

| Kind | What shows |
|---|---|
| Picture, video | `bare_picture` at the size of the panel (a video moves for some seconds) |
| Sound | the cover (the system thumbnail), title, artist and album, Play and Pause, the position bar |
| Font | the font from the file (`bare_font_load`) at five sizes, and the letters and the numbers |
| Archive | the list of entries from `arcview` (name, size), at most 2000 rows |
| Text | the first 256 KB, in the mono font, at most 2000 lines |
| PDF, Office and others | the preview handler of the system, in a popup window over the content area |
| Folder or no handler | the large icon, the type, the size and the date |

5. The popup window of a preview handler shows only while the sheet is open and no other sheet or menu is
   above it. It does not take the keyboard: the main window gets the focus back after each load.

## 3. EXIF and ID3 editing

1. `:meta` opens the metadata sheet for the focused file. `:meta FIELD VALUE` sets one field of the selected
   files with no sheet.
2. The fields of a picture: title, comment, keywords, authors, copyright, rating, date taken. The fields of a
   sound file: title, artist, album, album artist, year, track, genre, comment. There is no subject field: the
   JPEG property handler writes the title into the subject.
3. Only these types have the sheet and the command: JPEG, TIFF, HEIC and JPEG XR pictures, and MP3, FLAC, M4A
   and WMA sound files. Windows has no property handler that writes the values of the other types.
4. The system property handlers write the values (EXIF and XMP in JPEG and TIFF, ID3 in MP3, the tags of
   FLAC, M4A and WMA). Conqueror does not write the bytes of the tags itself.
5. The property handler writes a new file and puts it in the place of the old file, so the file gets a new
   file ID. The list finds the selected items again by their names after the refresh (`keep_replaced` in
   `src/tabs.c`).
6. Before a write, the sheet reads the old values. Undo (Ctrl+Z) writes the old values back.

## 4. Batch image convert and resize

1. `:image convert FORMAT [SIZE] [QUALITY]` and `:image resize SIZE` work on the selected pictures. With no
   words, the command opens the convert sheet.
2. The formats are JPEG, PNG, BMP, TIFF and GIF. "keep" keeps the format of the old file. When Windows cannot
   write that format (for example HEIC or WebP), the new file is a JPEG. SIZE is "50%", "1920x1080" (fit in the box), "800" (the long
   side) or "x600" (the height). A picture never gets larger.
3. The new file is next to the old file. When the name is in use (or is the old file), the name gets " (2)",
   " (3)" and so on. The old file does not change.
4. The work runs on a worker thread. Undo moves the new files to the Recycle Bin.

## 5. Tests

`tests/test_quick.c`: the kinds, the text sniff, the field checks, the size words, the fit, the output names,
and on Windows a round trip: write a BMP, convert it to JPEG and PNG at a smaller size, read the size back,
write a title through the property store and read it back.
