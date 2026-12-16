# Windows thumbnails, durations and the FFmpeg fallback

Sources: Microsoft Learn pages cited per section, and ffmpeg.org documentation. Conqueror's code:
`src/media.c` (durations via the Windows property system), `src/posters.c` (FFmpeg fallback posters), and Bare's
thumbnail path (`BarePictureOptions.poster` / `.cached_only`).

## IShellItemImageFactory::GetImage

Source: <https://learn.microsoft.com/en-us/windows/win32/api/shobjidl_core/nf-shobjidl_core-ishellitemimagefactory-getimage>

- `HRESULT GetImage(SIZE size, SIIGBF flags, HBITMAP *phbm)`. The default behavior is to load a thumbnail; if none
  exists it retrieves the item's icon; the thumbnail or icon is extracted if not cached. Free the returned `HBITMAP`
  with `DeleteObject`.
- Flag values (from the same page):
  - `SIIGBF_RESIZETOFIT = 0x0` — shrink to fit, preserve aspect ratio.
  - `SIIGBF_BIGGERSIZEOK = 0x1` — permit a larger cached thumbnail (caller stretches it).
  - `SIIGBF_MEMORYONLY = 0x2` — only return an item already in memory; no disk access.
  - `SIIGBF_ICONONLY = 0x4` — icon only, never a thumbnail.
  - `SIIGBF_THUMBNAILONLY = 0x8` — thumbnail only; fails if the item has no thumbnail.
  - `SIIGBF_INCACHEONLY = 0x10` — may access disk only to retrieve a cached item; returns a cached thumbnail or
    cached per-instance icon, but **does not extract a thumbnail or icon** if none is cached.
  - `SIIGBF_CROPTOSQUARE = 0x20`, `SIIGBF_WIDETHUMBNAILS = 0x40`,
    `SIIGBF_ICONBACKGROUND = 0x80`, `SIIGBF_SCALEUP = 0x100` (Windows 8+ flags).
- **Blocking / threads:** the page says icon extraction can be time consuming and `GetImage` generally should not
  be called from a UI thread; an extraction should never be done on a UI thread. `SIIGBF_INCACHEONLY` allows a UI
  thread call, but if the image is not cached the app should launch a background thread. For Conqueror, Bare's
  picture workers call the shell provider off the UI thread; visible video tiles ask for `.poster` (thumbnail
  provider, Windows caches it), and online-only files use `.cached_only`.

## IThumbnailCache

Sources: <https://learn.microsoft.com/en-us/windows/win32/api/thumbcache/nn-thumbcache-ithumbnailcache>,
<https://learn.microsoft.com/en-us/windows/win32/api/thumbcache/nf-thumbcache-ithumbnailcache-getthumbnail>,
<https://learn.microsoft.com/en-us/windows/win32/api/thumbcache/ne-thumbcache-wts_flags>,
<https://learn.microsoft.com/en-us/windows/win32/shell/thumbnail-providers>

- `IThumbnailCache` exposes a system thumbnail cache shared across applications. `GetThumbnail(IShellItem
  *pShellItem, UINT cxyRequestedThumbSize, WTS_FLAGS flags, ISharedBitmap **ppvThumb, WTS_CACHEFLAGS *pOutFlags,
  WTS_THUMBNAILID *pThumbnailID)` obtains a thumbnail; requested size maximum is 1024; `pOutFlags` returns
  `WTS_LOWQUALITY` (0x1) / `WTS_CACHED` (0x2).
- `WTS_FLAGS` values (`thumbcache.h`):
  - `WTS_EXTRACT = 0x0` (default: extract if not cached), `WTS_INCACHEONLY = 0x1` (only return if cached),
    `WTS_FASTEXTRACT = 0x2` (if not cached, only extract embedded EXIF thumbnail, typically 96x96),
    `WTS_FORCEEXTRACTION = 0x4`, `WTS_SLOWRECLAIM = 0x8`, `WTS_EXTRACTDONOTCACHE = 0x20`,
    `WTS_SCALETOREQUESTEDSIZE = 0x40`, `WTS_SKIPFASTEXTRACT = 0x80`, `WTS_EXTRACTINPROC = 0x100`,
    `WTS_CROPTOSQUARE = 0x200`, `WTS_INSTANCESURROGATE = 0x400`, `WTS_REQUIRESURROGATE = 0x800`,
    `WTS_APPSTYLE = 0x2000`, `WTS_WIDETHUMBNAILS = 0x4000`, `WTS_IDEALCACHESIZEONLY = 0x8000`,
    `WTS_SCALEUP = 0x10000`.
- Default thumbnails are extracted through registered `IExtractImage`/`IThumbnailProvider` handlers, by default in
  a separate surrogate process (`thumbnail-providers` page: "Handlers ... run by default in a separate process").
  `GetThumbnail` can return `WTS_E_FAILEDEXTRACTION` (item doesn't support thumbnails), `WTS_E_EXTRACTIONTIMEDOUT`
  (extraction exceeded the maximum allowable time), `WTS_E_SURROGATEUNAVAILABLE`, or
  `WTS_E_FASTEXTRACTIONNOTSUPPORTED`.
- Cache sizes documented in `thumbnail-providers`: 32x32, 96x96, 256x256, 1024x1024 (subject to change). Windows
  scales down to the requested size; it does not scale up unless asked. Use `SIIGBF_INCACHEONLY` /
  `WTS_INCACHEONLY` together with an attribute check for online-only items to guarantee no download.
- The `IThumbnailCache` page's advice for fast browsing: request `WTS_INCACHEONLY` or `WTS_FASTEXTRACT` on a
  higher-priority thread for cached results, then `WTS_EXTRACT` on a lower-priority thread if needed. Conqueror
  relies on Windows' shared thumbnail cache plus Bare's bounded picture workers instead of per-tile extraction
  threads.

## Online-only / cloud placeholders: never open or download

Source: <https://learn.microsoft.com/en-us/windows/win32/fileio/file-attribute-constants> (and directory
enumeration attributes)

- `FILE_ATTRIBUTE_OFFLINE = 0x1000`: file data is not available immediately; data is physically moved to offline
  storage (Remote Storage/HSM). Do not arbitrarily change it.
- `FILE_ATTRIBUTE_RECALL_ON_OPEN = 0x40000`: **only appears in directory enumeration classes**
  (`FILE_DIRECTORY_INFORMATION`, `FILE_BOTH_DIR_INFORMATION`, etc.); the item has no local physical
  representation; opening it will be more expensive and causes at least some data to be fetched from remote storage.
- `FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS = 0x400000`: the file/directory is not fully present locally; reading or
  enumerating it is more expensive and causes at least some data to be fetched from remote storage. Only kernel
  callers can set it.
- Consequence for Conqueror: `src/posters.c` checks `FILE_ATTRIBUTE_OFFLINE |
  FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS` and refuses to decode; `src/media.c`
  passes `GPS_FASTPROPERTIESONLY` for cloud files; Bare uses `.cached_only` (`SIIGBF_INCACHEONLY`-style behavior)
  for cloud tiles. A cloud video's duration may be missing until it is downloaded; that is preferable to
  downloading it implicitly.
- [Unconfirmed] OneDrive placeholder state is not limited to these three attributes (sync state also lives in
  shell properties); treat any item whose property read would block/download as cloud-only.

## Reading duration from the property system without opening the file

Source: <https://learn.microsoft.com/en-us/windows/win32/properties/props-system-media-duration>

- `System.Media.Duration` is `PKEY_Media_Duration`: `formatID = 64440490-4C8B-11D1-8B70-080036B11A03`,
  `propID = 3`, type `UInt64`, **100 ns units** ("measured in 100ns units, not milliseconds"). It is the actual
  play time of a media file.
- Read it with `SHGetPropertyStoreFromParsingName(path, NULL, flags, IID_IPropertyStore, &ps)` and
  `IPropertyStore_GetValue(ps, &key, &variant)`; cast to milliseconds with `v.uhVal.QuadPart / 10000`
  (`media_read_duration` in `src/media.c`).
- `GETPROPERTYSTOREFLAGS` (`propsys.h`): `GPS_DEFAULT` lets property handlers open the file (can block or trigger a
  cloud download); `GPS_FASTPROPERTIESONLY` only returns properties available without slow I/O, used for cloud
  files. This is not guaranteed non-blocking for local files either; Conqueror runs reads on one worker thread
  with `MEDIA_TIMEOUT_MS = 10000` and abandons a reader that hangs.
- Cache the result with file size and modification time; Conqueror stores up to `MEDIA_KEEP = 20000` rows in the
  SQLite `media_cache` table and prunes least recently read rows on load.

## FFmpeg fallback: poster frame and duration

Source: <https://ffmpeg.org/ffmpeg.html>, <https://ffmpeg.org/ffmpeg-filters.html#scale>,
<https://ffmpeg.org/ffprobe.html>

- **One poster frame (Conqueror's `src/posters.c`):**

  ```
  ffmpeg.exe -nostdin -v error -n -threads 1 -filter_threads 1 -protocol_whitelist file
      -i "video.mp4" -map 0:v:0
      -vf "scale=384:384:force_original_aspect_ratio=decrease"
      -pix_fmt rgb24 -frames:v 1 -update 1 "poster-<id>.png"
  ```

  - `-v error` sets log level (quietest useful); `-nostdin` disables interactive stdin; `-n` never overwrite
    an existing output; `-threads 1`/`-filter_threads 1` keep one decode light; `-protocol_whitelist file` limits
    protocols to local files (prevents a crafted playlist from making ffmpeg open network URLs).
  - `-i <input>` selects input; `-map 0:v:0` takes the first video stream; `-vf scale=...:
    force_original_aspect_ratio=decrease` is the scale filter's aspect-preserving shrink (filter docs:
    `scale=w:h:force_original_aspect_ratio=decrease`); `-pix_fmt rgb24`; `-frames:v 1` stops after one video frame;
    `-update 1` lets the image2 muxer overwrite one file instead of warning about a sequence pattern.
  - A later frame from a chosen time can use input seeking `-ss <seconds>` before `-i` (fast keyframe seek) or
    `-ss` after `-i` (decode-accurate); for posters Conqueror wants the first frame so no `-ss` is needed.
  - [Unconfirmed] exact PNG encoder behavior with unusual pixel formats; `rgb24` plus `.png` is used by Conqueror.
- **Timeout:** ffmpeg has no wall-clock timeout option; the parent must enforce one. `src/posters.c` starts
  `CreateProcessW` with `CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS`, waits with
  `WaitForSingleObject(hProcess, 30)` in a loop, and calls `TerminateProcess` after 5 s or when the request is no
  longer wanted; it deletes the temporary `.poster-<guid>.png` on failure and renames it into place only after
  verifying the source file's size/mtime are unchanged.
- **Duration with ffprobe (alternative when `System.Media.Duration` is missing):**

  ```
  ffprobe.exe -v error -show_entries format=duration -of default=noprint_wrappers=1:nokey=1 "video.mp4"
  ```

  ffprobe's `-show_entries` / `-of` writers are described in <https://ffmpeg.org/ffprobe.html> (Writers section:
  default, compact/csv, flat, ini, json, xml). The output is a decimal seconds value (or a stream-level duration
  if you use `-show_entries stream=duration`); ffprobe returns a positive exit code when the URL can't be opened or
  recognized. Apply the same process timeout and `TerminateProcess` rule. Conqueror does not run ffprobe for
  normal lengths: it uses `System.Media.Duration` in the background and only the ffmpeg poster fallback when
  Windows' thumbnail providers have no image. (The task asked for the fallback command lines; adding ffprobe
  duration as a further fallback would need a worker with a timeout like posters.)

## FFmpeg build and license for an AGPL app

Sources: <https://ffmpeg.org/legal.html>, <https://ffmpeg.org/>

- FFmpeg is licensed LGPL-2.1-or-later by default, but enabling optional parts such as `--enable-gpl` (x264,
  x265, etc.) makes the whole binary GPL-2.0-or-later; `--enable-nonfree` makes it redistributable-only and
  incompatible with any GPL/LGPL open-source license. FFmpeg's legal checklist recommends, for LGPL compliance:
  compile without `--enable-gpl` and `--enable-nonfree`, use dynamic linking for FFmpeg libraries (not relevant
  to Conqueror, which only launches the executable), distribute the exact corresponding source, explain the
  configure line, and include the LGPL notice.
- For Conqueror (AGPL-3.0-or-later), an **LGPL build** (no `--enable-gpl`, no `--enable-nonfree`) is the simplest
  match if FFmpeg is ever shipped. A GPL build is also separately redistributable if Conqueror ships the full
  corresponding source and notices under GPL (mere aggregation with Conqueror via a separate executable helps, but
  legal review is prudent). [Unconfirmed/legal review required for bundling any particular Windows FFmpeg build.]
- Currently Conqueror does **not** ship ffmpeg.exe: `src/posters.c` looks for `CONQUEROR_FFMPEG`, `ffmpeg.exe` next
  to Conqueror.exe, or `PATH` via `fs_find_tool`. `THIRD_PARTIES.md` lists FFmpeg only for inspecting the fixture
  tooling/fallback, not as a bundled runtime. If a future installer bundles ffmpeg, add `licenses/FFmpeg` notices,
  pin the build and version, and prefer an LGPL configured build.
- The Windows FFmpeg Gyan build used on this PC (`ffmpeg 8.1-full_build`) is a full build that includes GPL parts
  (`--enable-gpl`); it is used only as an external tool in tests (`CONQUEROR_TEST_VIDEO` / `CONQUEROR_FFMPEG`) and
  not copied into build output.

## Unconfirmed

- The exact maximum time Windows' thumbnail surrogate waits before returning `WTS_E_EXTRACTIONTIMEDOUT` (the
  constant is documented, the timeout value is not).
- Thumbnail cache sizes and whether `GetImage` with `SIIGBF_INCACHEONLY` can still touch the disk for metadata on
  every Windows build (the docs say it accesses disk only for cached items).
- Whether `FILE_ATTRIBUTE_RECALL_ON_OPEN` is visible through `GetFileAttributesExW` vs only directory enumeration
  on all Windows 11 builds; Conqueror checks the attributes it receives in listings and from `GetFileAttributesExW`
  in `posters.c`.
- Exact ffprobe output for every container (some live/streamed inputs report `N/A` or a stream duration instead of
  a format duration).
