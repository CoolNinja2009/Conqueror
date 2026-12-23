# Launch video

This folder makes `Conqueror-Launch.mp4` (74 seconds, 60 frames per second, with a soundtrack). The app in the video is real:
`capture.py` records Conqueror with Bare, and `render.js` puts the recordings into the motion design. The output is not in Git.

| File | Job |
|---|---|
| `fixture.py` | Makes the disposable folder `C:\Studio` that the app shows |
| `card.py` | Makes the disposable folder `C:\Card` with 40 videos and 100 GB, for the instant files scene |
| `player_take.py` | Records Conqueror Player while the copy runs |
| `capture.py`, `takes.py` | Record the app with a scripted pointer (`takes.py` has the steps of each take) |
| `frames.py` | Splits the recordings into pictures |
| `glyphs.py` | Reads the letter outlines of Archivo and Caveat, at different weights and widths |
| `engine.js` | The parts: text, window, pen, handwriting, file tiles, transitions |
| `scenes.js` | The script: each scene, its text and its times |
| `main.js`, `index.html` | The frame loop, with motion blur and paper grain (three.js) |
| `render.js` | Renders stills or video in headless Edge |
| `music.py` | Makes the soundtrack with numpy, at 120 BPM |
| `final.sh` | Renders the full video in parts and adds the soundtrack |

## Make the video

You need Python with numpy, scipy and fontTools, Node.js, Edge and ffmpeg. The fonts have the Open Font License. They are
not in this repository.

1. Install the packages: `npm install` in this folder.
2. Make the Git fixture: `tools\make_git_fixture.ps1 -Root "$env:TEMP\conq-launch\orbit" -Commits 420`.
3. Make the folder for the recordings: `python promo\launch\fixture.py`.
4. Make the folder of the memory card: `python promo\launch\card.py`. Make an empty folder `G:\Trip` on another NTFS drive,
   or change `TRIP` in `takes.py`. The take `instant` removes its copies from that folder.
5. Record the take `setup` first. It makes `<takes>\setup-state`, which is the state folder for the other takes.
6. Record the app: `python promo\launch\capture.py --exe <Conqueror.exe> --state <state folder> --out <takes>`.
   The take `who` needs a state folder with a finished scan of "What you are".
7. Record the player: `python promo\launch\player_take.py <folder of Conqueror.exe> <takes> <state folder>`.
8. Split the recordings: `python promo\launch\frames.py <takes> <work>`.
9. Read the letters: `python promo\launch\glyphs.py <fonts> <work>\glyphs.json`.
10. Look at some stills: `node render.js --work <work> --times 1.6,8.4,53.3`. They are in `<work>\stills`.
11. Render the video: `bash promo/launch/final.sh <work> Conqueror-Launch.mp4`.

Remove `C:\Studio`, `C:\Card` and `G:\Trip` when you have the recordings.

## Rules for a change

- One beat is 0.5 seconds. Put a cut or a large movement on a beat of `music.py`.
- Each sound effect plays one time only.
- The mistakes are deliberate: the typed "flies", "100 MB" with the correction, the crooked headline, the circle that misses and the deleted file.
- The copy in the take `instant` reads at 90 MB/s (`CONQUEROR_INSTANT_LIMIT`), as from a slow card. Do not cut between the click on
  Copy and the files, because the text says "in a second".
- Show real app behavior only. Do not draw a screen of the app by hand.
