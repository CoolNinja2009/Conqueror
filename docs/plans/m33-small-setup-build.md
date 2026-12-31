# Small setup program: build plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan
> task by task. Steps use checkbox (`- [ ]`) syntax.

**Goal:** the setup program is about 28 MB. ffmpeg and libmpv are packages that a PC downloads only when they change.

**Architecture:** the media tools move to the folders `ffmpeg` and `mpv` next to `Conqueror.exe`. A generated table in the programs names each package with
its SHA-256. `mediaget.c` compares the folders with the table, downloads, checks, unpacks and exchanges a folder.

**Tech stack:** C11, `plat_http_stream`, `ConquerorArc.exe` (7-Zip), NSIS, CMake, GitHub Actions.

**Spec:** `docs/plans/m33-small-setup.md`

## Global constraints

- Windows only. Linux and macOS do not change.
- Packages: `ffmpeg` (`ffmpeg.exe`, `ffprobe.exe`, their DLLs) and `mpv` (`libmpv-2.dll`). Folders: `<app>\ffmpeg`, `<app>\mpv`.
- Tag of a package: `media-<name>-<version>`. A public package never changes and is never "latest".
- Nothing is unpacked before the SHA-256 of the package is correct.
- A portable copy never downloads. The portable ZIP is complete.
- The request has only the version in the User-Agent.
- No Windows call outside `src/plat/`. UI text follows `docs/notes/product-voice.md`.
- Each release of Conqueror increases the version number, also when only one program changed (the owner, 2026-12-31). All our programs get this number.
  A media package has the version of its tool. Its tag starts with `media-` and never changes the version of Conqueror.
- A push, a public package and a release each need a yes from the owner.

## Measured on 2026-12-31 (step 1 of the design)

| Value | Static build | Shared build |
|---|---|---|
| Size on the disk (two programs) | 268 MB | 168 MB |
| Package (LZMA2, dictionary 64 MB) | not made | 42.9 MB |
| `ffmpeg -version`, median of 40 | 32.0 ms | 34.2 ms |
| `ffprobe` of a clip | 34.6 ms | 37.0 ms |
| One picture of a clip | 72.8 ms | 75.8 ms |

A difference of 3 ms is not visible. The work continues.

## Review focus

1. The user has an own ffmpeg on `PATH`: Conqueror uses the package, and `ffmpeg` in the address bar still works. (Task 1)
2. `Conqueror.exe` is in a folder where the user cannot write: a clear state, no loop. (Task 4)
3. A virus scanner or a running player holds a file during the exchange: the old folder stays complete. (Task 4)
4. The user deletes the folder `ffmpeg` by hand: the next start gets it again. (Task 4)
5. An update from 1.0.5 on a PC without internet: thumbnails and the player still work. (Task 6)

---

### Task 1: the shared ffmpeg in its own folder

**Files:**
- Modify: `cmake/vedit.cmake` (the bundled ffmpeg), `cmake/packaging.cmake` (install), `src/fs.c` (`fs_find_tool`), `src/play/vis_feed.c`
  (`vis_find_ffmpeg`), `src/main.c`, `tools/ci/check_setup.ps1`, `tools/test_installer.ps1`, `tools/test_player.py`, `tools/test_song_covers.py`
- Documents: `third_party/ffmpeg/SOURCE.txt`, `third_party/ffmpeg/NOTICES.md`, `THIRD_PARTIES.md`, `docs/notes/build.md`
- Test: `tests/test_fs.c`, `tests/test_vis_ffmpeg.c`

**Interfaces:**
- Produces: `<app>\ffmpeg\ffmpeg.exe`. `fs_find_tool` and `vis_find_ffmpeg` look there after the variable and before the folder of the program.

- [x] **Step 1:** Add a test for the order. Blank files `ffmpeg\ffprobe.exe` and `ffprobe.exe` are next to the test program. `fs_find_tool` gives the first.
  After its removal, it gives the second. A different name (`rg.exe`) in the folder `ffmpeg` is not found.
- [x] **Step 2:** Run it. It fails, because the folder is not read.
- [x] **Step 3:** Change `fs_find_tool` and `vis_find_ffmpeg`. Only the names `ffmpeg` and `ffprobe` use the folder.
- [x] **Step 4:** At the start of `main.c`, add `<app>\ffmpeg` to the end of `PATH`, only when the folder is there and `PATH` does not have it.
- [x] **Step 5:** Fetch `ffmpeg-n8.1.3-1018-g945159fc5b-win64-lgpl-shared-8.1.zip`, SHA-256
  `ee25bbe9f737686b2184ff119cada3f3db3371e73d9a5839c63feaee84537d4e`, into the cache folder `ffmpeg-n8.1.3-lgpl-shared`. Copy and install `ffmpeg.exe`, `ffprobe.exe`
  and `bin/*.dll` to `ffmpeg`. Never install `ffplay.exe`.
- [x] **Step 6:** Correct the checks and the documents. LGPL: the text about static links in `NOTICES.md` now describes the DLLs.
- [x] **Step 7:** Build. Run `fs`, `media`, `vis_ffmpeg`, `vedit`, `vedit_cut`, `vedit_export` and `source_paths`. All pass, and none is skipped.
- [x] **Step 8:** Commit.

**Result, 2026-12-31:** the setup program has 114 MB (1.0.6: 145 MB). The portable ZIP has 144 MB (1.0.5: 191 MB). All tests of step 7 passed with a `PATH` without a
different ffmpeg, and the hidden tests of the app, the player and the editor too. `tools/test_installer.ps1` did not run: it changes the real installation of the PC.

### Task 2: libmpv in its own folder

**Files:** `cmake/packaging.cmake`, `cmake/play.cmake` or `CMakeLists.txt` (the copy of the DLL), `src/play/mpvlib.c`, `src/player.c`, `cmake/NSIS.template.in`
(`SecPlayer`, `REMOVE_BUNDLED_PLAYER`), `tools/make_portable.ps1`, the two checks of task 1.

**Interfaces:**
- Produces: `<app>\mpv\libmpv-2.dll`. `mpvlib_load(NULL)` looks in `<app>\mpv`, then in the folder of the program.

- [ ] **Step 1:** Add `tests/test_mpvlib_place.c`: `mpvlib_find(const wchar_t *app, wchar_t *out, int cap)` gives `mpv\libmpv-2.dll` before `libmpv-2.dll`, and
  false without both.
- [ ] **Step 2:** Run it. It fails: `mpvlib_find` is not there.
- [ ] **Step 3:** Write `mpvlib_find` and use it in `load_dir` and `player_find_mpv`.
- [ ] **Step 4:** Change the build, setup, the portable ZIP and the checks to the new folder.
- [ ] **Step 5:** Run `python tools/test_player.py <build>` and `python tools/test_video_editor.py <build>`. Both pass.
- [ ] **Step 6:** Commit. After this task, a release is possible.

### Task 3: the packages and their table

**Files:**
- Create: `cmake/media_packages.cmake`, `tools/make_media_package.py`, `.github/workflows/media.yml`, `src/mediapack.h`
- Modify: `.github/workflows/release.yml`, `docs/notes/ci.md`, `tools/ci/test_tools.py`

**Interfaces:**
- Produces, in `src/mediapack.h`, with a generated `mediapack_table.c`:

```c
typedef struct MediaFile { const char *name; uint8_t sum[32]; } MediaFile;
typedef struct MediaPackage {
    const char *name, *version, *url;   /* "ffmpeg", its version, the address of the .7z */
    uint64_t size;                      /* bytes of the package */
    uint8_t sum[32];                    /* SHA-256 of the package */
    const MediaFile *files; int count;  /* programs and DLLs, not the license files */
    bool needed;                        /* true: do not use an older one */
} MediaPackage;
extern const MediaPackage media_packages[2];
```

- [ ] **Step 1:** Test in `tools/ci/test_tools.py`: two runs of `make_media_package.py` on the same folder give the same file names and the same SHA-256 for each
  file. A folder with `ffplay.exe` gives a fault.
- [ ] **Step 2:** Write `make_media_package.py <name> <folder> <out>`: a `.7z` (LZMA2, dictionary 64 MB) and the text for `media_packages.cmake`.
- [ ] **Step 3:** Write the workflow **Media**: by hand, input `name`. It makes the package from the fixed sources, and makes a draft with the tag
  `media-<name>-<version>` and `--latest=false`. It stops when the tag is already there.
- [ ] **Step 4:** Release gets a job that reads each address of the table and compares the SHA-256. It stops before the build when one is wrong.
- [ ] **Step 5:** Add a test to `tests/test_update.c`: a list that has a `media-ffmpeg-n8.1.3` release gives the same result as a list without it.
- [ ] **Step 6:** Commit. **Ask the owner** before the first public package.

### Task 4: the download

**Files:**
- Create: `src/mediaget.c`, `src/mediaget.h`, `tests/test_mediaget.c`
- Modify: `src/plat/plat_http.h`, `src/plat/win/http.c` (`bool plat_http_metered(void)`), `CMakeLists.txt`

**Interfaces:**

```c
typedef enum MediaState { MEDIA_IDLE, MEDIA_CHECKING, MEDIA_READY, MEDIA_METERED, MEDIA_LOADING, MEDIA_UNPACKING,
    MEDIA_IN_USE, MEDIA_NO_ANSWER, MEDIA_BAD_FILE, MEDIA_NO_SPACE, MEDIA_NO_RIGHTS } MediaState;
typedef struct MediaInfo { MediaState state; const char *name; uint64_t done, total; } MediaInfo;
typedef struct MediaConfig { const wchar_t *app, *folder; const char *agent; const MediaPackage *list; int count; void (*wake)(void); } MediaConfig;
void mediaget_init(const MediaConfig *c);
void mediaget_start(bool asked);                 /* asked: also on a metered connection */
void mediaget_use_file(const wchar_t *path);     /* a package that the user has */
void mediaget_get(MediaInfo *out);
void mediaget_quit(void);
```

- [ ] **Step 1:** Write the tests with a local server and small packages:
  - `fresh`: both folders appear, `package.txt` has the SHA-256, no `.new` or `.old` stays.
  - `current`: a correct `package.txt` causes no request.
  - `adopt`: correct files without `package.txt` cause no request, and `package.txt` appears.
  - `deleted`: a removed `ffmpeg.exe` causes a new download, also with a correct `package.txt`.
  - `bad_sum`: `MEDIA_BAD_FILE`, the download is gone, the old folder has all its files.
  - `resume`: the server ends the connection at 50%. The second start asks from that byte.
  - `in_use`: a test program holds a file in the old folder. `MEDIA_IN_USE`, the old folder has all its files. The next start completes it without a download.
  - `no_rights`: a folder without write permission. `MEDIA_NO_RIGHTS`, and no request.
  - `two`: two processes at once cause one download, and both end with `MEDIA_READY`.
  - `steps`: a stop after each step of the exchange. The next start always ends with one complete folder.
  - `from_file`: a correct file is used, and a wrong one gives `MEDIA_BAD_FILE`.
- [ ] **Step 2:** Run them. They fail at the link.
- [ ] **Step 3:** Write `mediaget.c` as section 5 of the design. The lock is a file in the state folder that is open without share, as the `.part` of `update.c`.
- [ ] **Step 4:** Run them until they pass, then ten times more. No run fails.
- [ ] **Step 5:** Commit.

### Task 5: the app

**Files:** `src/main.c` (`--get-media`, the start after the first frame), `src/ui_about.c`, `src/ui_getplayer.c`, `src/ui_vedit.c`, `src/posters.c`, `src/play/play.c`,
`docs/notes/about-wording.md`, `tests/bare/media_tools.test`, the feature list and the map in `CLAUDE.md`.

- [ ] **Step 1:** Write the words into `about-wording.md`: one text and one button for each `MediaState`, and the row "Video tools" with "Use a file".
- [ ] **Step 2:** Write `media_tools.test`: the row shows each state from a sample variable (only with `CONQUEROR_DEV_TOOLS`).
- [ ] **Step 3:** `--get-media` runs without a window and ends with 0 for `MEDIA_READY`, else 1. A portable copy ends with 0 and does nothing.
- [ ] **Step 4:** After `MEDIA_READY`, `posters.c`, `mpvlib_load` and the editor look for their tools again, without a restart.
- [ ] **Step 5:** The player, the "no player" sheet and the editor show the progress when their tool is not there.
- [ ] **Step 6:** Run the hidden tests of the app, the player and the editor. Commit.

### Task 6: setup and release

**Files:** `cmake/NSIS.template.in`, `cmake/packaging.cmake`, `tools/make_portable.ps1`, `tools/ci/check_setup.ps1`, `tools/test_installer.ps1`, `tools/test_setup_update.py`,
`docs/notes/ci.md`, `docs/notes/build.md`

- [ ] **Step 1:** Extend `test_installer.ps1`: install without a server (Conqueror starts, no media tool), install with a local server, an update from the 1.0.5
  setup without a server (`ffmpeg\ffmpeg.exe` and `mpv\libmpv-2.dll` are there), an update without a request, full uninstall (no `ffmpeg`, `mpv`, `.new`, `.old`).
- [ ] **Step 2:** Run it. The new cases fail.
- [ ] **Step 3:** Setup leaves out the two folders. Before the old uninstaller runs, setup moves the three old files to the new folders. At its end, setup starts
  `Conqueror.exe --get-media` and does not wait. The page of the options tells about the download and its size.
- [ ] **Step 4:** The portable ZIP gets the two folders from the build.
- [ ] **Step 5:** `check_setup.ps1`: setup has no media tool and is smaller than 40 MB. The portable ZIP has all of them.
- [ ] **Step 6:** Run all checks, then all of `ctest`. Commit. **Ask the owner** before a push or a release.
