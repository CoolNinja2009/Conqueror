# Release checklist: Windows 0.2.0

The owner decided on 2026-12-25: this release has the version **1.0.0**, and **1.0.0-beta** comes first, on 2026-12-25. Read 1.0.0 for each 0.2.0 below.
For the beta, start Release with `prerelease` = `beta`. The tests continue on 2026-12-26, before 1.0.0.

The release day is 2026-12-26. The first list needs the owner. The second list is done.

## To do

1. **Main PC: disk tests.** Do the steps in the task list, Milestone 24, "Main PC only". No test of the disks ran on the second PC.
   - If a test fails or does not run, release without disk writes. This is the default of `tools/make_installer.ps1` and of the workflow Release.
   - If all tests pass, the owner can select `disk_writes` in Release.
2. **Push.** Merge `windows-rest` into `master` and push it. This starts Build on GitHub. The first Build of `master` compiled all programs, but its Windows
   test step had a fault in the workflow. `windows-rest` has the correction.
3. **Clean PC or Windows Sandbox.** Install the setup program, start Conqueror, copy a file, open an archive, play a video and uninstall it.
4. **File Explorer.** Select Settings > Startup > File Explorer > Restart. The taskbar must come back. No test did a real restart.
   This part is off until the user turns it on.
5. **Narrator.** Do the check in the task list: a file row, and the volume of the player.
6. **License of `ConquerorRemote`.** Done: the owner decided AGPL-3.0-or-later for all three Rust crates.
7. **Certificate.** Without a certificate, Windows SmartScreen can show a warning for the setup program. `docs/notes/ci.md` names the secrets.
8. **Draft.** Start the workflow Release from `master` with its default options. Install the file of the draft one time.
9. **Publish.** Publish the draft. GitHub makes the tag `v0.2.0`, and Version bump writes 0.2.1 to `master`.

Do not publish when step 2, 3 or 8 fails.

## Done on the second PC, 2026-12-25

All of this is for the release settings: no developer tools, no disk writes.

- **Build.** The branch `windows-rest` builds with Visual Studio 2022, with no error.
- **Tests.** 92 of the 123 tests ran and pass. `edsearch` failed one time on a busy PC (a limit of time) and passes alone. The other 31 tests are about
  disks and wait for the main PC.
- **Start.** The release build crashed at the start, because the check that hides disk commands read a command without a name. This is corrected.
- **Captures.** The file list in Normal and Liquid, Settings, the block File Explorer, the sidebar with Disks, and the disk commands in the palette.
- **Setup program.** `Conqueror-0.2.0-setup.exe`, 100.7 MB, with the player. `tools/ci/check_setup.ps1` passes: all files, the correct versions, no program that
  writes to disks. `tools/test_installer.ps1` passes 46 checks: install, update, uninstall.

Not checked: the Disks view of a build without disk writes, and the transfer panel with both kinds of cards. Both need the disk programs, so they are for the
main PC. A real restart of File Explorer, a new drive, and the notifications of the memory keeper also did not run.
