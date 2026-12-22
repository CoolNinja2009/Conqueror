# Launch video

This folder makes `Conqueror-Launch.mp4` (66 seconds, 60 frames per second, with a soundtrack). The app in the video is real:
`capture.py` records Conqueror with Bare, and `render.js` puts the recordings into the motion design. The output is not in Git.

| File | Job |
|---|---|
| `fixture.py` | Makes the disposable folder `C:\Studio` that the app shows |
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
4. Record the app: `python promo\launch\capture.py --exe <Conqueror.exe> --state <state folder> --out <takes>`.
5. Split the recordings: `python promo\launch\frames.py <takes> <work>`.
6. Read the letters: `python promo\launch\glyphs.py <fonts> <work>\glyphs.json`.
7. Look at some stills: `node render.js --work <work> --times 1.6,8.4,53.3`. They are in `<work>\stills`.
8. Render the video: `bash promo/launch/final.sh <work> Conqueror-Launch.mp4`.

Remove `C:\Studio` when you have the recordings.

## Rules for a change

- One beat is 0.5 seconds. Put a cut or a large movement on a beat of `music.py`.
- Each sound effect plays one time only.
- The mistakes are deliberate: the typed "flies", the wrong folder, the crooked headline, the circle that misses and the deleted file.
- Show real app behavior only. Do not draw a screen of the app by hand.
