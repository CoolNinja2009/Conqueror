# GitHub workflows

The workflows build Conqueror, test it and make its releases. They are in `.github/workflows/`. Only a person
can start a build or a release. The owner decided this on 2026-12-27: a push or a pull request starts no build.

**State on 2026-12-25:** Build and Lint are green on `master` (run 51763396571). The known failures below come from an older run on the branch
`cloud-dev` (run 51583207314).

## The workflows

| Workflow | File | Start | Job |
|---|---|---|---|
| Build | `build.yml` | By hand, Release | Builds Windows and Linux (about 15 minutes each, at the same time) and runs the tests |
| Helpers | `helpers.yml` | By hand, after a change of `remote/`, `disk/` or `context/` | Tests `remote` and `context` (Rust) and Ravager (Go). Compiles `disk` and its tests, and runs none of them. Clippy gives information only |
| Lint | `lint.yml` | Push to `master`, pull request, by hand | actionlint, full SHA of each action, the tools below, `check_plat`, `check_text`. shellcheck gives information only |
| Dependencies | `audit.yml` | Each Monday, a change of a `Cargo.lock`, by hand | cargo-deny, govulncheck. In a public repository also the review of new dependencies |
| CodeQL | `codeql.yml` | By hand | Looks for security faults. It skips while the repository is private |
| Sanitizers | `sanitizers.yml` | By hand | The Linux tests with AddressSanitizer and UndefinedBehaviorSanitizer |
| macOS | `macos.yml` | By hand, Release | The core tests on Apple silicon and Intel. With `app`: the app and its disk image |
| Release | `release.yml` | By hand | Builds, tests, makes the draft release and publishes it |
| Publish | `publish.yml` | By hand, Release with `publish` | Publishes a draft, after a check of its files and of the tests of its commit |
| Media | `media.yml` | By hand, only for a new version of ffmpeg or libmpv | Makes the draft of one media package and prints its entry for `cmake/media_packages.cmake` |
| Version bump | `version-bump.yml` | After a release is published, by hand | Writes the next version into `CMakeLists.txt` on `master` |

GitHub shows the button of a workflow only after its file is on the default branch, `master`.

`source_paths` is a test of `ctest`, so Build runs it. There is no format check, because no crate passes `cargo fmt --check` today.

## The version

The version is `<major>.<minor>.<bump>`. Its only source is `project(Conqueror VERSION ...)` in `CMakeLists.txt`. The version data of the
programs, the name of the setup program and the Linux and Mac packages come from it. The tag is `v<version>`.

- The owner chooses the major and the minor number. Version bump counts the third number.
- The bump number is 0 when no release has this major and minor number. After that, it is the highest released bump number plus 1.
- A new minor or major number starts again at bump number 0.
- `SKIPPED` in `tools/version.py` has numbers that only test builds had. No release gets them, because the updater offers only higher numbers. 1.0.1 is one.
- The owner decided on 2026-12-25: the first release is **1.0.0**, with **1.0.0-beta** before it.
- A test release has the same version and a label: `alpha`, `beta` or `rc`, with an optional number (`beta.2`). Its tag is `v1.0.0-beta`. The label is not
  in `CMakeLists.txt`: the option `prerelease` of Release gives it to the build (`CONQUEROR_PRERELEASE`). A test release does not use the number,
  so 1.0.0 comes after it, and Version bump does nothing. The version data of the programs has only `1.0.0`. The name of the setup program,
  Installed apps, `Conqueror.exe --version` and the dialog DLL have the label.
- The dialog DLL must have the label. An app can have the DLL of the beta loaded, and setup then removes that file at the next start of Windows. With
  the same name, the DLL of the final version would go.

`tools/version.py` has the rule:

```powershell
python tools/version.py show
```

Its other commands are `next`, `check` and `set bump|minor|major`. Do not write the bump number by hand.

## How to make a release

1. Push the change to `master`, and wait until Lint is green. A separate Build is not necessary: Release runs it.
2. Open Actions > Release > Run workflow. Keep the branch `master`.
3. Select the options, and start the workflow:

| Option | Default | Effect |
|---|---|---|
| `prerelease` | empty | The label of a test release, for example `beta`. GitHub shows it as a pre-release. It has the files for Windows only |
| `draft` | on | Makes the draft. Without it, the files stay in the run for 5 days, and a different branch than `master` is possible |
| `publish` | **on** | Publishes the draft when all jobs pass. Clear it to look at the draft first |
| `tests` | on | Runs Build too. A failure stops the draft |
| `disk_writes` | **off** | Conqueror can change disks. Select it only after the disk tests on the main PC pass (`docs/notes/release-test-0.2.0.md`) |
| `linux` | off | `.deb`, `.rpm`, `.tar.gz` and AppImage for x86_64 and arm64, and a build for musl. It needs `disk_writes`, because these packages always have the program that writes to disks |
| `macos` | off | The disk image of the macOS preview |

4. Without `publish`: open the draft on the page Releases. Download the setup program and compare it with `SHA256SUMS`. Install it on a PC.
5. Without `publish`: correct the notes, then start the workflow **Publish** with the tag of the draft. GitHub makes the tag now.
6. Version bump then writes the next version to `master`. Pull `master` before you continue to work.

The workflow stops before the build when the version is already released. Start Version bump by hand in that case. A second run for the same
version replaces the files of the draft and keeps the notes. It never changes a public release.

The setup program and the portable ZIP always come from a build with `CONQUEROR_DEV_TOOLS=OFF`. Without `disk_writes`, `tools/make_installer.ps1` must have its
switch `-DiskWrites`, which the branch `windows-rest` adds. The workflow stops when the switch is not there. It also installs the setup program
on the runner, compares the version of each program, looks for the disk writers, and removes it again (`tools/ci/check_setup.ps1`).
Then it installs the release before this one, updates it, downloads the media packages from GitHub and removes all (`tools/test_installer.ps1`).

`tools/make_portable.ps1` makes `Conqueror-<version>-portable.zip` from the same staged files, without goz and with the file
`Conqueror.portable`. `check_setup.ps1 -Portable` checks it. Publish stops when a draft has no setup program or no portable ZIP.

## The media packages

An installed Conqueror downloads ffmpeg and libmpv from their own releases, `media-ffmpeg-<version>` and `media-mpv-<version>`. A release of
Conqueror does not make or upload them again. `cmake/media_packages.cmake` has the address, the size and the SHA-256 of each package. Release stops
when a package is not online or has a different size (`tools/ci/check_media.py`).

For a new version of a tool:

1. Change its source in `cmake/vedit.cmake` (ffmpeg) or `.github/pins.env` (libmpv), and its texts in `third_party/`.
2. Start the workflow Media with the name and the version of the package. A version has small letters, digits, dots and hyphens.
3. Publish the draft. Do not mark it as the latest release.
4. Put the entry that the workflow prints into `cmake/media_packages.cmake`.

Do not change or delete a public package. Older versions of Conqueror download it. The updater ignores these releases, because their tags are not versions.

## Secrets and settings

No secret is necessary. Without a certificate, the programs have no signature, and Windows and macOS show a warning. Set secrets on GitHub in Settings >
Secrets and variables > Actions. The two certificates are the base64 text of the file.

| Secret | Use |
|---|---|
| `WINDOWS_CERTIFICATE_PFX`, `WINDOWS_CERTIFICATE_PASSWORD` | The signature of the Windows programs |
| `ACOUSTID_APP_KEY` | The key of Conqueror for AcoustID. Without it, the player has no names from the sound (`docs/notes/player.md`) |
| `MACOS_CERTIFICATE_P12`, `MACOS_CERTIFICATE_PASSWORD`, `MACOS_SIGN_IDENTITY` | The signature of the Mac app ("Developer ID Application: ...") |
| `NOTARY_APPLE_ID`, `NOTARY_TEAM_ID`, `NOTARY_PASSWORD` | The notarization by Apple, with an app password |

The variable `CONQUEROR_CODEQL` with the value `true` starts CodeQL in a private repository that has GitHub Code Security.

Version bump pushes a commit to `master`. A rule that protects `master` must let GitHub Actions do that. If the push fails, the message
gives the command for a PC. GitHub starts no Build for this commit.

## The neighbour repositories

Bare and Ravager are public, so the runners get them without a token. `.github/pins.env` has their exact commits, and the exact versions
of Rust, Go and libmpv. When Conqueror needs a newer Bare or Ravager:

1. Push that repository.
2. Put the full SHA of its commit into `.github/pins.env`, in the same change as the code of Conqueror.

If one of them becomes private, `.github/actions/setup/action.yml` needs a token with read access to it.

## Tests that do not run

`tools/ci/tests.json` is the one list, with a reason for each name. `tools/ci/run_tests.py` reads it.

- `disk`: each test that can reach a disk or start a disk program. These tests run in no automatic job. `tools/test_disks.ps1` and
  `tools/test_disk_suite.ps1` are in no workflow. The one exception is `apfs`: the Mac workflow runs it when a person starts it
  with the option `apfs`, on virtual disks of the runner.
- `no_disk`: tests with a disk name that touch no disk. They run.
- `known_failures`: tests that fail on a runner of GitHub. Build runs them only by hand with the option `known`, and their result does not stop it.
  Release does not run them. On 2026-12-26 the Windows runner stopped two times during these tests (run 51978537205). The cause is not known.
- `other_workflow`: tests that Helpers runs.

A new test with "disk", "wipe" or a similar word in its name must go into `disk` or `no_disk`. Until then, the job stops before it starts a test.
Lint checks this too:

```powershell
python tools/ci/run_tests.py --check-list
```

## Costs

The repository is private, so GitHub counts the minutes: Windows counts twice, and macOS ten times. One run of Build is about 80 counted minutes. A free account
has 2,000 each month. For that reason all builds start by hand, and Release has options. Uploaded programs stay for 3 days, test reports for 7 and release files for 5.

## Safety

- Each workflow can only read, and only the job that makes the draft or the version commit can write.
- Each action has the full SHA of a commit. Dependabot proposes newer ones each month (`.github/dependabot.yml`).
- The programs that Build uploads do not include the disk writers.
- The release build uses no cache.

## What was checked

On a PC, 2026-12-25: a YAML parser read all files. The PowerShell and bash blocks have no syntax errors. The unit tests of the tools pass.
The steps of Version bump, the version check and the draft ran with a local Git repository and a false `gh`. `run_tests.py` ran with a small
false test folder, where no disk test started. cargo-deny passes for the three crates.

Not checked: `actionlint` (it is not on the PC, and Lint runs it), CodeQL, clippy, the sanitizers, a signature, and all builds on GitHub.
