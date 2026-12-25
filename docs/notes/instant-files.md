# Instant files: the headline feature

Date of the check: 2026-12-22. Status: the instant copy is built for Windows and Linux (`docs/plans/m22-instant-files.md`).
Extract, Paste as, Paste a link and Seeds are not built.

## The feature

A file is in the folder before its bytes are there. Any program can open it at once. The bytes come from the
source while the program reads them, and Conqueror moves the other bytes behind.

What a person sees in ten seconds:

1. The user pastes 100 GB of videos from a camera card, a NAS, a phone or a different PC.
2. All the files are in the folder after about one second, with their names and sizes.
3. The user double-clicks the last video, and it plays. The copy still runs behind.

The same engine gives four actions:

| Action | What occurs at once | Where the bytes come from |
|---|---|---|
| Paste | All files of the copy are there | The source folder, drive, server or phone |
| Extract | All files of the archive are there | The archive. Only the files that a program opens are extracted first |
| Paste as | `photo.jpg` is there, made from `photo.heic` | A conversion at the moment that a program opens the file |
| Paste a link | The file of the download is there | The web address |

The headline: **"This Windows file manager copies 100 GB in a second."** The second line must tell the truth:
"The files are ready to use at once. The bytes follow."

## Why this one

The owner asked for a feature that people did not think a file manager could have. Each candidate had two tests:
does it exist already, and does a person say "how is that possible?" and not only "that is nice".

| Candidate | Nearest work that exists | Reaction | Result |
|---|---|---|---|
| **Instant paste and extract** | [dm-clone](https://docs.kernel.org/admin-guide/device-mapper/dm-clone.html) (Linux, block devices), [LazyCopy](https://github.com/aleksk/LazyCopy) (a Windows driver, no file manager) | How? | **Selected** |
| **Paste as (made when opened)** | [ffmpegfs](https://github.com/nschlia/ffmpegfs), [mp3fs](https://khenriks.github.io/mp3fs/) (Linux, media only) | How? | **Selected, same engine** |
| Seeds: a file becomes 0 bytes and comes back from its source | [Saving Storage Space Using Files on the Web](https://arxiv.org/abs/2503.22089) (2025), [git-annex](https://git-annex.branchable.com/special_remotes/web/) | How? | Second release, same engine |
| Live view of the programs that read files | Process Monitor, [DiskEye](https://github.com/leiting084/disk-eye) | Nice | Later |
| Copy of a folder that programs or agents can change, then merge | [AgentFS](https://turso.tech/blog/agentfs-overlay) | How? | No: many tools in 2026 |
| Undo for one program | [sysundo](https://github.com/acus9345/sysundo) (Windows, 2026) | How? | No: it exists |
| Delete each trace of a file | [PrivaZer](https://privazer.com/en/how-to-clean-usn-journal-traces-on-windows.php) | How? | No: the promise cannot be true on an SSD |
| Family tree of a file | [FileGrail](https://github.com/osintshifu/filegrail) | Nice | No |
| Real or AI column | [c2paview-tab](https://github.com/adamwoodland2/c2paview-tab) | Nice | No |
| Two users in one folder, live | [Teamtype](https://github.com/teamtype/teamtype) (editors only) | Nice | No |

Seeds has the strongest sentence, but it is second for two reasons. It removes good bytes, so a defect can lose a
file. The gain is also small on many PCs: the paper found 989 MB for each user in the 25 largest files.

## What we can say in public

The idea is not new. The use in a file manager seems to be new: about 48 searches found no file manager that does
it. "Not found" does not prove that it does not exist.

- Safe: "As far as we know, Conqueror is the first file manager in which a paste, an extraction or a conversion
  is ready to use at once."
- Not safe: "never done before", "first ever", "the copy takes one second".
- Name the relatives first: OneDrive Files On-Demand (the same Windows API), dm-clone and ffmpegfs.

## What the probe measured

The probe was a throwaway C program with the Windows Cloud Files API (`cfapi.h`). It ran on Windows 11 (build 26300)
on NTFS, as a normal user without administrator rights. The antivirus was Defender.

| Question | Result |
|---|---|
| Can an ordinary folder have such files? | Yes, without administrator rights, a driver or a cloud account |
| How fast do the files appear? | 10,000 files of 10 MB (100 GB shown) in 1.3 seconds. They used 5.7 MB |
| Can a different program open one? | Yes. PowerShell read one 10 MB file in 23 ms |
| Are the bytes correct? | Yes. A 256 MB file had the same SHA-256 after its bytes were removed and came back |
| Can a file be made when it is opened? | Yes. `ffprobe` got a real JPEG with the correct size, made at that moment from the newest PNG |
| Can the user rename or move a file with no bytes yet? | Yes. Also out of the folder, and the folder itself |
| Do the files become ordinary files at the end? | Yes, after `CfUnregisterSyncRoot`, when all bytes are there |

The probe did not test a real copy from a slow drive, a phone or a server. It also did not test Explorer thumbnails,
Windows Search, backup programs or a restart of Windows during a copy.

## Limits and hazards

1. **The target must be NTFS on this PC.** A copy to an exFAT USB stick or into a OneDrive folder stays an ordinary
   copy. A copy from those places can be instant, but this is not tested. ([Microsoft](https://learn.microsoft.com/en-us/windows/win32/cfapi/build-a-cloud-file-sync-engine))
2. **An open gets the whole file first.** A security scan (Defender) asks for all bytes that are not there when a
   program opens a file. A small file is quick, but a video of 20 GB waits. So the helper refuses this request for video
   and audio of 64 MB or more, when at least 16 MB are not there. The program then gets the ranges that it reads. Never
   refuse it for programs, scripts, documents or archives, because the scan protects the user.
3. **`CfUnregisterSyncRoot` deletes the files that have no bytes yet.** ([Microsoft](https://learn.microsoft.com/en-us/windows/win32/api/cfapi/nf-cfapi-cfunregistersyncroot))
   Never call it before each file is complete. An uninstall must complete or cancel the copies first.
4. **Do not register a folder above a registered folder.** In the probe Windows permitted it, and the inner folder
   lost its registration. Check the parents and the children first.
5. **The helper process must run until the copy is complete.** Without it, a program gets the error "The cloud file
   provider is not running". The helper must start again when the user signs in.
6. **A move must keep the source.** Delete the source only after all bytes are there and the check of the bytes passes.
7. **The source can go away.** The folder must show "Do not remove drive E: yet", with the amount that is left.
8. **A size change needs the `FULL` policy.** Paste as needs it, and range reads need `PROGRESSIVE`. Thus the two use
   different folders. ([Microsoft](https://learn.microsoft.com/en-us/windows/win32/api/cfapi/ns-cfapi-cf_operation_parameters))
9. **Do not use the `PARTIAL` policy.** Microsoft does not support it. ([Microsoft](https://learn.microsoft.com/en-us/windows/win32/api/cfapi/ne-cfapi-cf_hydration_policy_primary))
10. **The root needs the `VALIDATION_REQUIRED` modifier.** Without it, Windows lets a read continue before its bytes are on
    the disk. The program gets zeros without an error, or error 327 when it reads from a place that is no multiple of
    4 KB. Players and `ffmpeg` do that. With the modifier, the helper must answer each `VALIDATE_DATA` callback.
11. **Send each byte once.** Two transfers for the same bytes at one time can lose the request of a program. They can also
    stop all cloud files of the computer until a restart. So the helper sends only the required range.
    Windows breaks this rule itself. After each answer it asks for the page that follows, also when a program asked for that
    page. Then Windows sometimes forgets to ask for the validation, and the read of the program waited 20 to 35 seconds.
    Two rules prevent that: the request that starts directly after a page gets its answer first, and the helper asks again
    for a small range without a validation after 60 ms. Each rule alone was not sufficient (measured: 12 of 96 runs had a
    long wait before, 0 of 192 with both). Do not ask again for large ranges or more than one time: a read then got an error.
12. **Do not answer during a disconnect.** `CfDisconnectSyncRoot` and `CfExecute` at the same time can wait for each other
    in the kernel. The effect is the same as in item 11. So the helper waits for its callbacks before it disconnects.
    Windows also does not end a fetch without an answer. Its program waits for about a minute, and so does each later
    request for the same bytes. So the helper refuses each fetch before it disconnects.
13. **One request for a complete file holds its readers.** A read or an open then waits until the copy comes to its place.
    So a video that a program uses is copied in parts of 4 MB, and the next 8 MB of each program come first.
14. **A memory map of a large video can fail during the copy.** `CreateFileMapping` asks for all bytes, and the helper
    refuses that request as in item 2. The error is 389. Players read with `ReadFile`, so this limit does not affect them.
15. **Delete with POSIX semantics.** The ordinary delete keeps the name until the last program closes the file. Then a stop
    waits for a player.
16. **A copy by another program needs complete files.** `CopyFile` (Explorer, robocopy) reads in the kernel. It fails with
    error 379 when a file is only partly on the disk, with and without `VALIDATION_REQUIRED`. The policy `FULL` has no such
    error, because each read waits for the complete file. So a copy without a large video or sound file (64 MB) uses `FULL`.
    A copy with one stays `PROGRESSIVE`, so that the video plays at once. In such a folder, a copy by another program can
    still fail until the files are complete. The fault is in each file of the folder, also in a small one.
    A copy by Conqueror does not fail (2026-12-25): `plat_instant_finish` reads each such file to its end first, because an
    ordinary read waits for its bytes. `ops.c` calls it before the engine of the shell starts.
17. **Attempts to correct item 16 in the callbacks (2026-12-25, not in the program).** `CopyFile` reads 1 MB and 64 KB at a time and
    has three reads open. These attempts made the fault rare, but not away:
    - The first block of the file comes last, in one transfer. The next read then still failed when Windows asked for a
      validation of each 4 KB of it.
    - One `ACK_DATA` for all bytes that are on the disk. This made the 4,400 questions of a test 190. But an answer for a range with a hole
      gives error 380 to the program, and three answers at the same time still gave error 379 sometimes.
    - No refusal of the request for a complete video. A refusal gives error 389 to each program that reads the file.
    Each request of a program needs its own answer, also when its bytes are there already. Without one, the program waited 50 seconds.

## Order of work

1. **Instant paste of a folder** from a local drive to NTFS (built, 2026-12-23). A new helper process owns the files. The transfer panel
   shows "Ready to use" and the amount that is left. Test a stop of the process, a restart of Windows, a full disk and
   a removed source at each step.
2. **Extract** from ZIP. A solid 7z file must be read from its start, so it gets the ordinary extraction at first.
3. **Remote sources:** phone, SFTP, S3 and paired PCs through `ConquerorRemote.exe`.
4. **Paste as** for pictures, music and video through the converters that Conqueror has.
5. **Seeds**, only for files with a local source or with a hash from the publisher.

Step 1 is sufficient for the video and the headline.

## Sources

One research agent read the linked pages. A second agent read LazyCopy, the paper and three of the Microsoft pages
again, and the claims agreed. The probe measured all numbers in "What the probe measured".
