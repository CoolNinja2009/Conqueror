# Words of Settings > About and of the updates

The page has three cards: the app, Updates and Project. The rules of `product-voice.md` apply. The code is `src/ui_about.c`.

| Place | Text |
|---|---|
| App card | `Conqueror 1.0.0` · `A file manager for Windows and Linux, written in C.` · button `Copy version` |
| Not asked in this run | `Not checked yet.` · `Last checked today.` · `Last checked yesterday.` · `Last checked 4 days ago.` · button `Check now` |
| Check runs | `Looking for a new version…` |
| No new version | `You have the newest version.` · button `Check again` |
| New version | `Conqueror 1.1.0 is available.` · button `Download`, or `Open page` for a copy that setup did not install |
| Download | `Downloading Conqueror 1.1.0: 40 MB of 142 MB` |
| Ready, automatic | `Conqueror 1.1.0 is ready. It installs when you close the window.` · button `Restart and update` |
| Ready, not automatic | `Conqueror 1.1.0 is ready to install.` · button `Restart and update` |
| No answer | `Couldn't reach GitHub. Check your internet connection.` · button `Try again` |
| No releases | `GitHub shows no releases of Conqueror right now.` · button `Try again` |
| Wrong SHA-256 | `The download was damaged, so it was deleted.` · button `Try again` |
| Switch | `Update automatically` · `Checks GitHub once a day and installs a new version when you close Conqueror.` |
| Other copies | `This copy doesn't update itself, because setup didn't install it.` · Linux: `The software center of your system installs updates.` |
| Unsaved work | `Save or finish your work first.` |
| Project | `Source code` · `Found a bug?` · `Licenses` |

"New version" is the word for a release that is newer. "Update" is the word for the change of this copy. The page does not say "upgrade" or "patch".

## Video tools

The card "Video tools" is only in a copy that setup installed (Windows). It has one row, "ffmpeg and libmpv". The code is `src/mediatools.c`.

| State | Text |
|---|---|
| Check | `Looking for the video tools…` |
| Download | `Downloading ffmpeg: 12 MB of 40 MB` |
| Unpack | `Unpacking libmpv…` |
| Ready | `Ready. They make thumbnails, play videos and export edits.` · button `Check again` (reads all files, and repairs a damaged one) |
| Metered connection | `Your connection has a data limit. ffmpeg needs a download of 39 MB.` · button `Download` |
| Old one in use | `A new ffmpeg is ready. Conqueror uses it from the next start.` |
| No answer | `Couldn't get ffmpeg from GitHub. Check your internet connection.` · button `Try again` |
| Wrong SHA-256 | `The download was damaged, so it was deleted.` · button `Try again` |
| Wrong own file | `This file isn't a package for this version of Conqueror.` · button `Try again` |
| No space | `There isn't enough space for libmpv on this drive.` · button `Try again` |
| No write permission | `Conqueror can't write to its own folder.` · button `Try again` |
| Unpack failed | `Couldn't unpack ffmpeg. An antivirus program can cause this.` · button `Try again` |
| After a failure, second row | `Use a file` · `Download the packages on a different PC, and choose one here.` · button `Choose` |

The video editor, the player and the "no player" sheet show the same text after `Conqueror gets its video tools now.` After a failure they show
`The video tools are missing.` before it, and `See Settings > About.` after it. The titles of the sheet are `The player isn't ready yet` and `The player is ready`.
The player shows `The player can't use its video tools. In Conqueror, open Settings > About and choose Check again.` when libmpv is there but doesn't load.
