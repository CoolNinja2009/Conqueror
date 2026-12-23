# Launch video

This folder makes two versions of the launch video from the same recordings, at 60 frames per second with a soundtrack. The output is not in Git.

- `Conqueror-Launch-plain.mp4` (134 seconds) looks like the work of one person with a screen recorder.
- `Conqueror-Launch-flashy.mp4` (128 seconds) has large text that moves, a colour for each scene, transitions and a beat.

The app in the video is real: `capture.py` records Conqueror with Bare, and `render.js` puts the recordings into the video.

| File | Job |
|---|---|
| `fixture.py` | Makes the disposable folder `C:\Studio` that the app shows |
| `card.py` | Makes the disposable folder `C:\Card` with 40 videos and 100 GB, for the instant files scene |
| `features.py` | Makes the disposable folders for seeds, the storage graph, the Library and the search in documents. `--remove` removes them |
| `player_take.py` | Records Conqueror Player while the copy runs |
| `capture.py`, `takes.py` | Record the app with a scripted pointer (`takes.py` has the steps of each take) |
| `frames.py` | Splits the recordings into pictures |
| `glyphs.py` | Reads the letter outlines of Archivo and Caveat, at different weights and widths |
| `engine.js` | The parts: text, window, pen, handwriting, and the tiles and files of the flashy version |
| `scenes.js` | The script of the plain version: the list `SHOTS` has each shot, its text and its times |
| `flashy/scenes.js` | The script of the flashy version. `HOLDS` has the places where the time is slower, so that a person can read the text |
| `flashy/music.py` | The soundtrack of the flashy version: 109 BPM, with the same holds |
| `check.mjs` | Checks that each line of text stays long enough to read |
| `main.js`, `index.html` | The frame loop, with a little motion blur (three.js) |
| `render.js` | Renders stills or video in headless Edge |
| `music.py` | Makes the soundtrack with numpy: a slow piano loop at 80 BPM |
| `final.sh` | Renders the full video in parts and adds the soundtrack |

## Make the video

You need Python with numpy, scipy and fontTools, Node.js, Edge and ffmpeg. The fonts have the Open Font License. They are
not in this repository.

1. Install the packages: `npm install` in this folder.
2. Make the Git fixture: `tools\make_git_fixture.ps1 -Root "$env:TEMP\conq-launch\orbit" -Commits 420`.
3. Make the folder for the recordings: `python promo\launch\fixture.py`.
4. Make the folder of the memory card: `python promo\launch\card.py`. Make an empty folder `G:\Trip` on another NTFS drive,
   or change `TRIP` in `takes.py`. The take `instant` removes its copies from that folder.
5. Make the folders of the newer features: `python promo\launch\features.py`. It also makes the games.
6. Record the take `setup` first. It makes `<takes>\setup-state`, which is the state folder for the other takes.
7. Record the app: `python promo\launch\capture.py --exe <Conqueror.exe> --state <state folder> --out <takes>`.
   The take `who` needs a state folder with a finished scan of "What you are".
   The take `seeds` waits until all five files are seeds, records the take `seeded`, and brings all the bytes back.
   The take `disks` needs a program with the disk manager. It uses made-up disks (`CONQUEROR_DISKS_SAMPLE`).
8. Remove the folders of step 5 if the target drive has less than 100 GB free. Instant files need the full space.
9. Record the player: `python promo\launch\player_take.py <folder of Conqueror.exe> <takes> <state folder>`.
10. Split the recordings: `python promo\launch\frames.py <takes> <work>`.
11. Read the letters: `python promo\launch\glyphs.py <fonts> <work>\glyphs.json`.
12. Look at some stills: `node render.js --work <work> --times 1.6,8.4,53.3`. They are in `<work>\stills`. Add `--cut flashy` for the flashy version.
13. Render the plain version: `bash promo/launch/final.sh <work> Conqueror-Launch-plain.mp4`.
14. Render the flashy version: `bash promo/launch/final.sh <work> Conqueror-Launch-flashy.mp4 flashy`.

Remove `C:\Studio`, `C:\Card` and `G:\Trip` when you have the recordings.

## Rules for a change

The first four rules are for the plain version only. In the flashy version, each cut is on the beat, and `node check.mjs flashy` must pass.

- Keep it plain: one background colour, the app in one place, one line of text below it, and hard cuts. Do not add transitions, camera
  movement, letters that move or a different colour for each scene. The owner asked for a video that one person could make.
- Keep the text slow. `node check.mjs` must pass: 0.8 seconds for each line and one second for each 13 letters.
- Write the text in lowercase, as one person speaks. Use the red pen for jokes and corrections only.
- The typing at the start is the only sound effect. The cuts do not follow the beat.
- The mistakes are deliberate: the typed "flies", "100 MB" with the correction, the circle that misses and the deleted file.
- The copy in the take `instant` reads at 90 MB/s (`CONQUEROR_INSTANT_LIMIT`), as from a slow card. Do not cut between the click on
  Copy and the files, because the text says "about a second".
- The disk manager is experimental. Keep that in its text and in the picture until the label is gone from the app, and keep the sidebar out of the picture there.
- Do not remove the state folder of a take that has seeds. It has the data that brings the bytes back.
- Show real app behavior only. Do not draw a screen of the app by hand.
