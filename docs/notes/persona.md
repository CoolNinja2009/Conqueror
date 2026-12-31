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
- The times when a file came to this disk, changed and was last opened.
- The names in the list of recent files of the system, with their times.
- The names of the programs that the user started, with the time of the last start (UserAssist of Explorer, Windows only).
- The names of the Start menu shortcuts and of the folders in Program Files. On Linux, the names of the applications in the menu.
- The subjects and the trailers of the commits of the user (by `user.email`), for a maximum of 400 repositories and
  300 commits in each.
- The totals of the watch history.

The scan does not read these folders: Windows, Program Files, AppData, the profiles of other users, links,
dependency folders (`node_modules`), folders of programs (one `.exe` and three `.dll` files) and game libraries. It
counts the last three.

These files are not the work of the user, and the scan does not read them:

- A clone: a repository with commits, but without a commit of the user. The user made no commit with `user.email`, and
  the reflog has no commit.
- A second work tree and a submodule (`.git` is a file).
- A build folder (`CMakeCache.txt`, `_deps`), the folders of MSYS2 and most folders with a dot.
- The parts of a program that is directly in the profile or at the root of a drive. FL Studio can be there. A folder is
  a part when it came in the same ten minutes as three other folders.

## Work, not quantity

The number of files tells little. A sample pack has 10,000 files, and a person with 20 songs has 20. Thus the scan also
counts days:

- **Days with changes.** For each file group, the number of different days in the last year on which a file came or
  changed. A pack that came in one download is one day. The time is the later one of "created" and "changed", because an
  unpacked file keeps its old time of change.
- **Days with openings.** The same for the last opening. A backup or an indexer opens a large part of the disk in one day.
  A day with more than 1% of all files (and more than 500) does not count. The list of recent files always counts.
- **Programs.** A program that the user started in the last 60 days has the value 1, in the last year 0.6. A program that
  is only installed has 0.25. Without data about starts (Linux), each installed program has 1.
- **Projects.** A repository of the user, or a folder with a build file and code from more than one day.
- **Days with code and days with commits.**

The saved profile (`persona.raw` in the settings) has counts only. It has no file name and no commit subject.

## The first scan

The first scan starts only when the user selects "Start the scan" in the sheet. The reason is that the scan reads the
names of all files of the user. After a first scan, a scan that is older than seven days starts again by itself with
background priority. The same occurs after an update that changed the tables, because the old profile does not load.

## The network

- Inputs: five values for each file group (count, share of the files, share of the bytes, days with changes, days with
  openings), one for each name word,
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
4. It adds piles to 45% of the persons: the files, words and programs of one to three other titles, with a few days of
   use. The labels do not change. Thus the network learns that a sample library and an installed program make no title.
5. It removes some signals, and it makes some profiles as partial scans.

For a person who makes things, the days follow the amount, and the number of files is almost random. For a person who
keeps things (`KEEPERS` in `spec.py`: collectors, hoarders, photographers), the number of files is the evidence.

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
