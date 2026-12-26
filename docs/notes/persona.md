# What you are

The status line shows a title for the user, for example "Programmer 71%". A scan of the disk gives a profile, and a
small neural network gives each title a share from the profile. All work is local. Conqueror has no network code, and
this feature adds none.

## Parts

| Part | File | Job |
|---|---|---|
| Model | `tools/persona/spec.py` | The titles, the file groups, the word lists, the programs and the scalars |
| Data set | `tools/persona/dataset.py` | Makes the training profiles from the model |
| Training | `tools/persona/train.py` | Trains the network and writes the C headers |
| Tables | `src/persona_table.h` | Written by `gen_tables.py`. Do not edit it |
| Weights | `src/persona_weights.h` | Written by `train.py`. Do not edit it |
| Pure code | `src/persona.c` | Counts of names and commits, the inputs, the forward pass, the reasons, the saved form |
| Scanner | `src/persona_scan.c` | One worker thread that reads the disk |
| UI | `src/ui_persona.c` | The item in the status line, the sheet, the settings |

## What the scan reads

- The names, sizes and dates of files. It does not read the contents of a file.
- The profile folder of the user and each fixed drive.
- The names of the Start menu shortcuts and of the folders in Program Files. On Linux, the names of the applications in the menu.
- The subjects and the trailers of the commits of the user (by `user.email`), for a maximum of 60 repositories and
  300 commits in each.
- The totals of the watch history.

The scan does not read these folders: Windows, Program Files, AppData, the profiles of other users, links,
dependency folders (`node_modules`), folders of programs (one `.exe` and three `.dll` files) and game libraries. It
counts the last three.

The saved profile (`persona.raw` in the settings) has counts only. It has no file name and no commit subject.

## The first scan

The first scan starts only when the user selects "Start the scan" in the sheet. The reason is that the scan reads the
names of all files of the user. After a first scan, a scan that is older than seven days starts again by itself with
background priority.

## The network

- Inputs: three values for each file group (count, share of the files, share of the bytes), one for each name word,
  one for each commit word, one for each program and one for each scalar.
- Layers: inputs, 192, 96, two values for each title. ReLU.
- The first value of a title is its share (softmax). The shares divide 100% between all titles, so a second hobby
  gets a small share.
- The second value tells if the title applies to the user at all (sigmoid, 0.5 and more). It does not divide. The
  sheet shows a check mark for such a title, and lists it also when its share is small.
- Weights: 8-bit integers with one scale for each layer. The forward pass is plain C.
- `persona_features` in C must be the same as `features` in `dataset.py`. `tests/test_persona.c` compares the two
  with the profiles in `tests/persona_vectors.h`.

## The data set

No data set of real disks with a known title exists. `dataset.py` makes one from `spec.py`:

1. It draws one to eight titles for a person, and an amount for each (1 is the full amount of the title).
   The share of a title is its part of the total amount. A person with five full hobbies has 20% for each.
2. It adds the files, name words, programs and commits that each title has, in proportion to the amount.
   Some persons give neutral names to their files, and some do not have a secondary kind of file.
3. It adds the files that all persons have, files of programs that a scan reads by accident, and noise.
4. It removes some signals, and it makes some profiles as partial scans.

The label is the weight of each title. A person with little of the hobby on the disk becomes partly "Casual user".
A second label is 1 for each title that applies to the person. In some profiles one title has 4 to 40 times more
files than its weight tells (clones of repositories, a sample library), and the labels do not change.

Thus the knowledge of the network comes from `spec.py`. To change what a title means, change `spec.py`, then make the
data set and train again.

## How to train again

```powershell
cd tools\persona
python dataset.py
python train.py
```

`dataset.py` writes `tools/persona/data` (not in Git). `train.py` needs PyTorch. It prints the titles with the lowest
score. Then build `test_persona` and run it.

To see the result on a real disk, set `CONQUEROR_PERSONA_REAL` to a file path and run `test_persona.exe`. It prints
the first titles with their reasons and writes the profile to the file.

## Wording

| Place | Text |
|---|---|
| Item, no scan | What are you? |
| Item, first scan | Reading your files… |
| Item, result | `<Title> <percent>%` |
| Sheet title | What you are |
| Buttons | Start the scan, Scan again, Stop the scan, Show all titles, Show the first titles, Close |
| Reasons heading | Why `<Title>` |
| Reasons heading, title does not apply | `<Title>` does not apply to you. The scan found: |
| Below the blurb | The shares divide 100% between all titles. A check mark shows each title that applies to you. |
| No reasons | The scan found nothing that is typical for this title. |
| Footer | From the names of `<count>` files, scanned today. |
| Settings | Show what you are in the status line; Allow rude titles |
| Command | `:whoami`, `:whoami scan` |

The rude titles are Script kiddie, Gooner, Pirate and Crypto bro. With "Allow rude titles" off, they get no share.
