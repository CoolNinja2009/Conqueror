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
2. **An open gets the whole file first.** In the probe, each open for read caused a request for all bytes of that file.
   When the probe refused that request, the open succeeded and the program got only the 4 KB that it read. The
   probable cause is the real-time scan of Defender. This is not proved. One small file is quick, but a video of
   20 GB waits. Refuse the request only for video and audio. Never refuse it for programs, scripts, documents or
   archives, because the scan protects the user.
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
