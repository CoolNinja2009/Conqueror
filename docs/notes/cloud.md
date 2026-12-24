# Work on Conqueror without the PC

A cloud session at claude.ai/code, or in the Code tab of the Claude mobile app, works on a copy of this repository. It builds and
tests the Linux version. GitHub Actions builds and tests the Windows version.

## Start a session

1. Open claude.ai/code and connect GitHub. Give Claude access to `CoolNinja2009/Conqueror` (it is private).
2. Select the repository `Conqueror` and the branch `master`. The default environment is sufficient.
3. Write the task. CLAUDE.md tells Claude to run `tools/cloud/setup.sh` first.
4. Tell Claude to open a pull request. The pull request starts the workflow `Build`.
5. To try the Windows version, open the run in the Actions tab and download `Conqueror-windows`. It stays there for 7 days.

## In the session

```bash
bash tools/cloud/setup.sh                                          # packages, Bare, Ravager, archives, configure
ninja -C build-cloud                                               # the first build is long: run it in the background
ctest --test-dir build-cloud -j4 --output-on-failure
bash tools/cloud/capture.sh window.png /some/folder                # a picture of the window
```

- A session does not compile the code in `src/plat/win/`. The job `windows` of the workflow does. A Windows change is not
  finished before that job passes.
- `../Bare` is a clone of the public repository. To change Bare, add `CoolNinja2009/Bare` to the session and make a separate
  pull request there. The workflow uses the branch `main` of Bare.

## The branch cloud-deps

A cloud session cannot download source archives of other GitHub repositories, or files from sqlite.org and lua.org. The branch
`cloud-deps` has these archives. The name of each file is its hash, and `tools/cloud/deps.cmake` gives them to CMake.
When you change a URL or a hash in a `.cmake` file, run `python tools/cloud/deps.py <folder>` and commit the new files to that branch.
SDL and DiligentCore are not in the branch. CMake clones them with Git.

## Limits

- The Actions quota of a private repository is limited, and Windows minutes count two times. The workflow runs only for pull
  requests that change code, and by hand.
- Real disks, removable drives, phones and other programs on Windows need the PC.
