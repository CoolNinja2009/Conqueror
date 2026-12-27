# Manual test: accessibility, motion, archives and clean machine

Run **Part A** twice, once in **Normal** and once in **Liquid**, with a fresh fixture, media fixture, archive fixture
and `CONQUEROR_STATE_DIR` folder for each run. Run **Part B** on a clean Windows Sandbox as a standard user and on a
shared PC as a second standard account. Use only disposable folders under `%TEMP%`; never point
`CONQUEROR_STATE_DIR` at real settings and never use personal files or a personal drive. Close any running
Conqueror windows before a run. Record the appearance, Windows version, Windows edition, display scale, contrast
theme, motion settings, each pass/fail, the exact wording of any unexpected dialog, and the filesystem state after
a failure. The wording should match `docs/notes/m5-wording.md`, `docs/notes/m3-wording.md` and
`docs/notes/file-ops-wording.md`.

Tools needed: the built Conqueror executable (use the installed copy or
`build-verify\bin\Release\Conqueror.exe`), 7-Zip 26.06's `7z.exe` for the archive fixture (from
<https://www.7-zip.org/download.html>), ffmpeg for the media fixture (or any short disposable video), the current
Conqueror setup and a `0.2.0` setup for the upgrade run, and Windows Sandbox (Windows 11 Pro or Enterprise) for
Part B. Record if a tool is unavailable instead of substituting personal files.

## Part A: accessibility, motion and archives in both appearances

1. **Prepare the fixtures and state folder.** In PowerShell run:

   ```powershell
   $tag = [guid]::NewGuid().ToString('N')
   $fixture = Join-Path $env:TEMP ('Conqueror-m5-' + $tag)
   $state = Join-Path $env:TEMP ('Conqueror-m5-state-' + $tag)
   $arcFixture = Join-Path $env:TEMP ('Conqueror-m5-archives-' + $tag)
   $mediaFixture = Join-Path $env:TEMP ('Conqueror-m5-media-' + $tag)
   powershell -ExecutionPolicy Bypass -File .\tools\make_fixture.ps1 -Path $fixture -Count 50 -Variety
   powershell -ExecutionPolicy Bypass -File .\tools\make_archive_fixture.ps1 -Path $arcFixture -SevenZip 'C:\Program Files\7-Zip\7z.exe'
   powershell -ExecutionPolicy Bypass -File .\tools\make_media_fixture.ps1 -Path $mediaFixture -Ffmpeg (Get-Command ffmpeg.exe).Source
   $deniedRoot = Join-Path $fixture 'Denied root'
   New-Item -ItemType Directory -Path (Join-Path $deniedRoot 'hidden') -Force | Out-Null
   [IO.File]::WriteAllText((Join-Path $deniedRoot 'ok.txt'), 'ok')
   [IO.File]::WriteAllText((Join-Path $deniedRoot 'hidden\secret.txt'), 'secret')
   icacls (Join-Path $deniedRoot 'hidden') /deny "$($env:USERNAME):(OI)(CI)(RX)" | Out-Null
   $largeDir = Join-Path $fixture 'Large copy source'
   [void][IO.Directory]::CreateDirectory($largeDir)
   $largeFile = Join-Path $largeDir 'large.bin'
   $fs = [IO.File]::Create($largeFile); $fs.SetLength(524288000); $fs.Close()
   [void][IO.Directory]::CreateDirectory($state)
   ```

   **Expected:** each fixture script exits 0. `$fixture` has the 50-file folder, `Variety`, `Nested`, `Empty folder`
   and `Denied root`; `Denied root\hidden` gives access denied when listed as the current user (restore it in step
   12); `$arcFixture` has `source\`, `archives\`, `broken\`, `unsafe\` and `expected.json`; `$mediaFixture` has the
   short test videos; `$largeFile` is 500 MB; `$state` is empty. Nothing outside `%TEMP%` was written except the
   denied ACL on the disposable fixture folder. Stop if a path is outside `%TEMP%`.

2. **Launch in the first appearance.** Close any running Conqueror. In the same PowerShell window:

   ```powershell
   $env:CONQUEROR_STATE_DIR = $state
   & .\build-verify\bin\Release\Conqueror.exe $fixture
   ```

   Choose **Normal** from the dock's More menu for the first run (**Liquid** for the second). Open `big`, `Variety`,
   `Nested\Deeper\Deepest`, `Empty folder`, `Denied root`, and use Ctrl+L to open `$arcFixture\archives\fixture.zip`.

   **Expected:** the chosen appearance is visible; the fixture folders and files open; the ZIP opens as an archive
   tab with entries and a capability view; the real saved settings, pins, tabs and files are not used or changed.
   Both appearances are available from More and share shortcuts and commands. The archive opens without a separate
   7-Zip installation because the engine is bundled.

3. **Keyboard-only use.** Do the whole step without a mouse.

   - Tab and Shift+Tab through the address bar, command bar, dock, sidebar, file list, preview pane and status
     area. Use arrow keys, Home, End, Page Up and Page Down in lists; type-to-select; Space for selection or
     preview; Ctrl+A and Esc. Open a folder with Enter, go Back, Forward and Up with Alt+Left, Alt+Right, Alt+Up and
     Backspace. Open Ctrl+K, type part of a command, move with arrows, press Enter, and close with Esc. Open F2
     rename, change a name, submit, and cancel with Esc. Open the More menu and change appearance, theme, glass and
     the manual motion setting with the keyboard.
   - In `$fixture`, select two or more files and open Ctrl+K: choose `Quick ZIP` and `Quick 7z`; check the review
     sheet shows Destination, Output name, Format, Source items and Estimated memory; choose Compress, then cancel
     one with Esc. Open `Compress…`: move through Output name, Destination and Change folder…, Format, Preset,
     Method, Dictionary, Thread limit, Solid mode, Split volumes, Encryption, Password, Confirm password, Encrypt
     file names and Save preset. Choose ZIP with AES-256 and read the Compatibility note; change to 7z and check the
     file-name encryption field; choose tar.gz and check the unavailable option explanation. Cancel with Esc and
     confirm nothing was created.
   - With the archive tab focused: move through entries with arrows; extract selected entries and all entries with
     the keyboard; choose a destination; open Test integrity; in a writable archive try Rename and Delete; check
     the capability table and disabled actions explain unavailable options. Trigger an extraction conflict, move
     between Replace, Skip, Keep both and Cancel with Tab/arrows, and cancel once with Esc.
   - Open `encrypted.7z` and `encrypted.zip` from `$arcFixture\archives`: check the Password needed prompt is
     reachable by keyboard, enter `fixture-pass`, and open. Cancel a prompt with Esc.
   - Select `Denied root` (or another folder with no cached size), open Ctrl+K, run `Calculate now`, then
     `Recalculate`; then open the More menu setting `Calculate folder sizes automatically` and toggle it on and off
     with Space.

   **Expected:** every focused control has a visible focus ring and an accessible name; every task is possible
   without a mouse; Enter activates the focused button or field and never silently deletes or replaces anything;
   Esc closes menus and sheets and returns focus to the control that opened them; no keyboard trap exists; every
   archive sheet has its fields labelled and the encrypted-ZIP compatibility note and tar.gz limitations are
   readable; canceling creates or changes nothing. `Quick ZIP`/`Quick 7z`/`Compress…` behave the same in Normal and
   Liquid.

4. **Narrator: selection, renames, dialogs and transfer panel.** Start Narrator with Ctrl+Win+Enter (use a moderate
   speech rate) and keep the mouse unused where possible.

   - **Selection:** in `big` focus a file; press Down and Up; hold Shift+Down to select a range; use Ctrl+Space on
     another item and Esc; press Ctrl+A and Esc. Listen for the item name, type, position, size when shown,
     selected state and the selection count after each change.
   - **Renames:** focus a file, press F2; type an invalid name such as `a:b`, submit and read the error; type a
     taken name and read it; type a trailing dot and read it; cancel. Rename one file successfully. Select several
     files, press F2 for bulk rename, move through fields and preview, enter `Trip ###` and read the summary and
     status labels; cancel.
   - **Dialogs:** open New folder (Ctrl+Shift+N), Delete permanently confirmation, the Quick ZIP review sheet,
     Compress… sheet, Password needed and Wrong password prompts, an extract conflict sheet, and a broken archive
     error. In each, check Narrator reads the title, body, field labels, current values and all button names, says
     which is the default, and announces validation errors without moving focus out of the field.
   - **Transfer panel:** start a copy that has a name conflict and an archive compression or extraction job. While
     the job runs, move to the transfer panel and read the job name, stage (Compressing, Verifying, Saving or
     Extracting), Input, Output, Ratio, Elapsed, and Cancel button. Let one job finish, one fail or cancel, and
     check the completion and failure messages and the Open destination and Copy archive buttons. Start a partial
     failure (for example extracting `unsafe.zip` or a broken or missing-part archive) and read the item list.

   **Expected:** Narrator announces selection changes without stealing focus; fields and buttons have meaningful
   names and states; errors are announced and focus stays where the user must correct them; closing a dialog returns
   focus to its trigger; the transfer panel is reachable by keyboard and reports running, done, canceled and failed
   states, per-item names and metrics; toasts are announced without moving focus. The same result occurs in Normal
   and Liquid.

5. **High contrast.** Turn on a Windows contrast theme (Settings > Accessibility > Contrast themes, for example
   Aquatic) and apply it. If Conqueror does not update live, close and relaunch it with the same `$fixture` and
   `$state`.

   **Expected:** in both Normal and Liquid, all text, icons, focus rings, selection highlights, disabled controls,
   menus, sidebar, preview pane, archive tabs, Compress… and password sheets, capability table, transfer panel,
   tooltips, folder size states (`Calculating…`, `At least ... (1 folder skipped)`, `Unavailable`) and Conqueror
   Player controls use readable system high-contrast colors; focus is always visible; no Liquid glass or
   refraction hides text; selected and unselected rows are distinguishable. Record the contrast theme name.

6. **Scaling 100%, 150%, 200% and a DPI change while open.** Set Windows display scaling to 100%, launch (or use)
   Conqueror and check the fixture, archive tab, Compress… sheet, password prompt, transfer panel and player
   controls. Repeat at 150% and at 200% (sign out and back in if Windows asks). Then leave Conqueror open, change
   the display scale to another value, or move the window between a 100% and a 150% monitor.

   **Expected:** text and icons are crisp at each scale; labels, buttons, columns, fields, sheets and transfer-panel
   rows are not clipped or overlapping; dialogs fit on screen; the file list, archive entries and folder sizes
   remain readable. A DPI change while open redraws and reflows the window at the new scale without restarting,
   preserving the open folder, selection and focus. Record any clipped control and its scale and appearance.

7. **Reduced motion and the manual motion setting.**

   - Turn on Windows Settings > Accessibility > Visual effects > Animation effects **Off**. Launch Liquid with a
     fresh state. Open tabs, switch folders with Back and Up, open and close the sidebar and preview pane, open
     menus from their buttons, open a dialog and a toast, select rows, open the archive manager and transfer panel.
   - Turn Windows reduced motion off in Settings. In Conqueror open Settings > Appearance and set Motion to
     Reduced; check Liquid transitions and panel movement stop while Liquid surfaces remain. Open and close a
     dialog, a menu, a tab and a toast. Set Motion to Follow Windows and repeat. Set Motion to Full with Windows
     reduced motion on, and check that everything moves again.

   **Expected:** with Windows reduced motion on, or with the manual motion setting on, every change is immediate:
   no sliding tab indicator, no springing panes, no menu emergence animation, no compression or fade; keyboard
   focus and hit targets respond immediately; content never waits for an animation; toasts and dialogs appear
   instantly. When both are off, Liquid animates feedback in 90–140 ms and panels in 160–240 ms, retargets from the
   current position when input reverses and stops redrawing when settled. Normal stays functional in all cases.
   The manual setting persists across restart and doesn't change the chosen appearance.

8. **Switch appearance during playback.** In the media fixture open a short test video (`testsrc 61s.mp4` or
   `testsrc 5s.mp4`) in Conqueror Player (Play/Enter from the file). Let it play, note the time, and while it is
   playing open More and switch Normal to Liquid and back.

   **Expected:** playback continues without pausing, restarting, losing position or losing audio; Conqueror Player
   has one look of its own and doesn't change with the appearance, keeping its window size and state; Conqueror's
   own window redraws in the new appearance; the video's position keeps advancing; pause, seek and close still work. Closing after the test keeps the watch position; reopening resumes
   from the saved position within the checkpoint. Repeat with VLC helper if installed.

9. **Switch appearance during a copy.** With `$largeFile` (500 MB) in `$fixture\Large copy source`, create a
   destination folder `$fixture\Large copy destination` in Conqueror. Select `large.bin`, start Copy (Ctrl+C) and
   Paste (Ctrl+V) into the destination. While the transfer panel shows progress, switch Normal to Liquid and back.
   Cancel nothing. Then start a second copy so the destination conflict sheet opens, and switch appearance while
   the conflict sheet is waiting; choose Keep both, then cancel another run.

   **Expected:** the running copy continues to completion in both appearances; the transfer panel keeps the same
   job, progress, metrics and Cancel button and redraws in the new appearance without restarting or restarting the
   copy; the completed file has the same size (524,288,000 bytes) as the source. While the conflict sheet is open,
   switching appearance preserves the question, the focus and its buttons; the chosen action applies and Cancel
   changes nothing. No error toast appears from switching appearance. Delete `Large copy destination` and `Large
   copy source\large.bin` after the step if disk space is needed.

10. **Folder size states and actions.** With a fresh `$state` and automatic calculation On (its default), open the
    fixture root in both list and Details/thumbnail views.

    - Watch a folder's Size cell: it shows `Calculating…` while measuring, then a formatted size such as `860 MB` or
      `12.4 GB`. `Empty folder` shows `0 KB`. Hover and keyboard-focus the Size cell or tile line and read the
      tooltip and accessible description. Open a folder after it was measured and check the cached state line.
    - Select a measured folder, open Ctrl+K and choose `Recalculate`. Check the old size stays visible with
      `Recalculating…` until the new result arrives and the row stays anchored.
    - Select `Denied root`: after calculating it shows `At least 1 KB (1 folder skipped)` (`ok.txt`'s 2 bytes,
      shown as files are, plus one skipped folder) and the tooltip gives `Exact bytes counted: 2 bytes`, the item
      counts, calculation time, coverage and skipped folder count. No `0 KB` is shown for this incomplete folder.
    - Open More and turn `Calculate folder sizes automatically` off. Select a folder with no cached size (create a
      new empty folder inside the fixture if needed): its Size cell is empty, with tooltip `Automatic size
      calculation is off. Choose Calculate now to measure this folder.` Choose `Calculate now` from the context menu
      or Ctrl+K: it shows `Calculating…` and then its size. Turn the setting back on.
    - If a network or removable drive is available, open it with a fresh state and automatic calculation On: its
      folders' Size cells are empty, with the tooltip `This location is calculated only when you ask. Choose Calculate now to
      measure this folder.` until Calculate now is chosen. Record "not tested" if no such location exists.

    **Expected:** every state is distinct (`Calculating…`, cached `{size}`, `At least ... (1 folder skipped)`,
    `0 KB`, not calculated (empty), `Unavailable`); tooltips include exact bytes, file and folder counts, calculation time and coverage
    and reflect hard links counted per name and junction/symlink folders not followed; `Calculate now` and
    `Recalculate` work by keyboard and mouse; the setting turns automatic background calculation off and on without
    losing cached sizes; sorting uses the underlying bytes.

11. **Repeat in the other appearance.** Close Conqueror. Restore the denied ACL and remove the first run's
    fixtures using the commands in step 12, then run step 1 again with a new `$tag` (new fixture and state folders)
    and repeat steps 2–10 choosing the other appearance in step 2.

    **Expected:** both appearances pass every keyboard, Narrator, high-contrast, scaling/DPI, reduced-motion,
    appearance-switch and folder-size step with the same results, wording and filesystem outcomes.

12. **Clean up Part A.** Close Conqueror and restore the denied ACL before removing fixtures. Use the same
    PowerShell window (with the current `$tag`, or each tag kept):

    ```powershell
    icacls (Join-Path $deniedRoot 'hidden') /remove:d "$($env:USERNAME)" | Out-Null
    Get-ChildItem -LiteralPath $fixture -Filter 'large.bin' -Recurse -ErrorAction SilentlyContinue | ForEach-Object { Remove-Item -LiteralPath $_.FullName -Force }
    Remove-Item -LiteralPath $fixture -Recurse -Force -ErrorAction SilentlyContinue
    Remove-Item -LiteralPath $state -Recurse -Force -ErrorAction SilentlyContinue
    Remove-Item -LiteralPath $arcFixture -Recurse -Force -ErrorAction SilentlyContinue
    Remove-Item -LiteralPath $mediaFixture -Recurse -Force -ErrorAction SilentlyContinue
    Remove-Item Env:CONQUEROR_STATE_DIR -ErrorAction SilentlyContinue
    ```

    **Expected:** all disposable fixtures, archives, media and state are gone; the denied ACL is removed before
    deletion; no personal files, settings, pins or tabs were touched; no test process remains.

## Part B: clean machine in Windows Sandbox and a second account

Use Windows Sandbox for the clean-machine run and a disposable second standard account on the shared PC. The
owner's primary account must not be used as the second account.

13. **Prepare a read-only share for the Sandbox.** On the host, create a disposable share folder and put in it:
    the **current** setup exe, the **0.2.0** setup exe, and an archive fixture made on the host with the same
    command as step 1 (copy the whole `$arcFixture` folder). Then write a `.wsb` file pointing at the share:

    ```powershell
    $share = Join-Path $env:TEMP ('Conqueror-m5-share-' + [guid]::NewGuid().ToString('N'))
    New-Item -ItemType Directory -Force -Path $share | Out-Null
    Copy-Item -LiteralPath 'C:\path\to\current-Conqueror-setup.exe' -Destination (Join-Path $share 'Conqueror-current-setup.exe')
    Copy-Item -LiteralPath 'C:\path\to\Conqueror-0.2.0-setup.exe' -Destination (Join-Path $share 'Conqueror-0.2.0-setup.exe')
    Copy-Item -LiteralPath $arcFixture -Destination (Join-Path $share 'archive-fixture') -Recurse
    @"
    <Configuration>
      <MappedFolders>
        <MappedFolder>
          <HostFolder>$share</HostFolder>
          <SandboxFolder>C:\Share</SandboxFolder>
          <ReadOnly>true</ReadOnly>
        </MappedFolder>
      </MappedFolders>
      <ClipboardRedirection>true</ClipboardRedirection>
    </Configuration>
    "@ | Set-Content -LiteralPath (Join-Path $share 'Conqueror-m5.wsb') -Encoding ASCII
    ```

    **Expected:** `$share` contains the two setup exes, `archive-fixture\expected.json` and the `.wsb`. No personal
    folder is shared. Double-clicking the `.wsb` opens Windows Sandbox with `C:\Share` read-only. If Windows
    Sandbox is unavailable on this Windows edition, record that and still do the shared-PC second-account run.

14. **Sandbox: confirm a standard-user baseline.** In Windows Sandbox the built-in account is an administrator.
    Create a local standard test user and run the tests from it. In an administrator PowerShell inside the Sandbox:

    ```powershell
    $pw = ConvertTo-SecureString 'Conq-M5-Test' -AsPlainText -Force
    New-LocalUser -Name 'ConqM5' -Password $pw -FullName 'Conqueror M5 test'
    ```

    Verify `ConqM5` is not in the Administrators group. Sign in as `ConqM5` (or start an interactive session as
    `ConqM5` with `runas /user:.\ConqM5 cmd`; record which method worked). In the `ConqM5` session open PowerShell
    and check:

    ```powershell
    whoami
    (Get-LocalGroupMember Administrators).Name
    Test-Path (Join-Path $env:LOCALAPPDATA 'Programs\Conqueror')
    Test-Path 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\Conqueror'
    Test-Path (Join-Path ([Environment]::GetFolderPath('Programs')) 'Conqueror.lnk')
    ```

    **Expected:** `whoami` ends in `\ConqM5`; `ConqM5` is absent from Administrators; the Conqueror folder, HKCU
    uninstall key and Start menu shortcut do not exist; `C:\Share` is visible and read-only. No 7-Zip is installed
    in the clean Sandbox.

15. **Sandbox: clean install as the standard user.** From the `ConqM5` session run
    `C:\Share\Conqueror-current-setup.exe` interactively (do not use silent switches for this step). Go through the
    wizard pages, leave compact archive associations at their default (opt-in), and install to the default folder.

    **Expected:** no administrator or UAC prompt appears; the wizard completes; files are installed under
    `C:\Users\ConqM5\AppData\Local\Programs\Conqueror`; Start menu has one Conqueror shortcut; Settings > Apps >
    Installed apps lists Conqueror with the current version and the setup's publisher; launching Conqueror starts
    without errors and the archive engine works without a separate 7-Zip install (no `C:\Program Files\7-Zip`
    needed). `licenses\ripgrep` and `rg.exe` are present when included by the current setup.

16. **Sandbox: archive round trip in both appearances.** In `ConqM5`, copy `C:\Share\archive-fixture` to a writable
    `%TEMP%\arc-trip` folder (the share is read-only). Launch Conqueror and open the fixture archives from
    `%TEMP%\arc-trip`:

    - Open and extract `fixture.zip` with Extract all into `arc-trip\out-zip`; repeat for `fixture.7z` into
      `out-7z`, `solid.7z` into `out-solid`, and `fixture.tar.gz` into `out-tar.gz`.
    - Open `encrypted.7z` and `encrypted.zip`: at the password prompt (on opening for 7z, on extraction for ZIP),
      first enter a wrong password and check `Wrong password` and that no wrong files are shown; then enter
      `fixture-pass` and extract into `out-enc7z` and `out-enczip`. Confirm encrypted 7z hides the file names until
      the password is entered.
    - Open `archives\split.7z.001` with all volumes present, extract into `out-split`, then open
      `broken\split-missing.7z.001`: check the broken/incomplete message naming the missing part.
    - Open `broken\truncated.7z` and `broken\random.zip`: check `This archive is incomplete`/`Can't open this
      archive`/`This isn't an archive` wording and that Retry/Close work.
    - Open `unsafe\unsafe.zip`: extract all; check the summary lists refused entries and the transfer panel names
      each refused entry with its reason; confirm nothing is written outside the destination (no `evil.txt` or
      `C:\evil.txt` appears). Open `unsafe\link.tar`: check `link.txt` is refused as a link pointing outside, and
      no `outside` path is created.
    - Extract `fixture.zip` again over an existing extraction to trigger the conflict sheet; choose Skip, Keep
      both and Cancel as appropriate; confirm the chosen outcome and no accidental replacement.
    - Select the copied `archive-fixture\source` folder's files in Conqueror and use `Compress…` to create a new
      encrypted 7z or ZIP with password `fixture-pass`; check the encrypted-ZIP compatibility note when ZIP is
      selected; create it and reopen/extract it.
    - Compare every extracted file with `expected.json`:

      ```powershell
      $trip = Join-Path $env:TEMP 'arc-trip'
      $exp = Get-Content (Join-Path $trip 'expected.json') -Raw | ConvertFrom-Json
      foreach ($out in 'out-zip','out-7z','out-solid','out-tar.gz','out-enc7z','out-enczip','out-split') {
          foreach ($f in $exp.files) {
              $rel = $f.path -replace '/', '\'
              $p = Join-Path (Join-Path $trip $out) $rel
              $got = if (Test-Path -LiteralPath $p) { (Get-FileHash -LiteralPath $p -Algorithm SHA256).Hash.ToLower() } else { 'missing' }
              "{0} {1} {2}" -f ($got -eq $f.sha256), $out, $f.path
          }
      }
      ```

    - Choose Normal in More for the first archive pass and Liquid for the second; repeat opening and extracting
      `fixture.zip`, `fixture.7z`, `fixture.tar.gz` and the encrypted archives in the other appearance. Check
      that the empty folder from `source` exists in extracted archives too.

    **Expected:** every line of the hash check prints `True` for the supported archives; all archives open and
    extract in both appearances with the same results; the password prompt and wrong-password behavior match
    `docs/notes/m5-wording.md`; the broken and missing-part archives fail cleanly without leaving a partial archive
    under the final name; unsafe entries are refused and listed; the conflict sheet does not silently replace a
    file; the newly created archive reopens and extracts to the source files. The archive engine needs no separate
    7-Zip installation.

17. **Sandbox: upgrade from 0.2.0 and uninstall.** Still as `ConqM5`:

    1. Uninstall the current Conqueror from Settings > Apps (or the Start menu uninstaller); wait for it to finish.
       **Expected:** app files, shortcuts and HKCU keys for `ConqM5` are gone; no admin prompt.
    2. Run `C:\Share\Conqueror-0.2.0-setup.exe` interactively; install for `ConqM5`. Record the installed files and
       version `0.2.0`. Put a user file in the install folder, for example
       `C:\Users\ConqM5\AppData\Local\Programs\Conqueror\licenses\mpv\user-keep.txt` with the text
       `Keep this file across the upgrade.` Also note files the 0.2.0 setup shipped that the current setup does not
       (for example a `vlc\` runtime folder if present in that 0.2.0 package).
    3. Run `C:\Share\Conqueror-current-setup.exe` interactively over the 0.2.0 installation. **Expected:** no
       administrator/UAC prompt; setup completes over the same folder; Settings > Apps > Conqueror shows the
       current setup's version (not 0.2.0); only one Start menu shortcut exists; the user file is still there with
       the same text; old-0.2.0-only files such as `vlc\` are gone (this fails until the installer follow-up in
       the task list removes dropped files; record it as known); launching the app and opening an archive works.
    4. Uninstall the upgraded Conqueror from Settings > Apps > Installed apps; wait for it to finish.
       **Expected:** `Conqueror.exe`, `ConquerorPlayer.exe`, `rg.exe`, `licenses\ripgrep\`, installed notices and
       the uninstaller are gone; old-0.2.0-only files are gone; the HKCU Uninstall and app keys and Start menu
       shortcut are gone; the user-created `user-keep.txt` is preserved; no administrator prompt appears. Uninstall
       leaves no files outside `ConqM5`'s profile.
    5. Close Windows Sandbox (discarding its changes). On the host, remove `$share` and any temporary fixture
       folders.

    **Expected:** the full clean-machine lifecycle succeeds for a standard user in Windows Sandbox, and no host
    file other than `$share` was changed.

18. **Shared PC: second standard account isolation.** On a disposable shared test PC (or a fresh Sandbox) prepare
    two standard accounts, `ConqFirst` and `ConqSecond`. Sign in to `ConqFirst`, install the current setup
    normally, save a few settings (appearance, theme, a pinned folder, two tabs, a changed view), make a user file
    in the `ConqFirst` install folder, and leave a known fixture folder. Sign out or switch to `ConqSecond`
    (standard user), and in `ConqSecond` repeat steps 14–17 with a fresh share copy: confirm no admin prompt;
    install the current setup; do the archive round trip (including `expected.json` hash check) in Normal and
    Liquid; reset and upgrade from `0.2.0` as in step 17; then uninstall. Finally sign back in to `ConqFirst` and
    check its installation, state, pins, tabs, settings, shortcuts and user file.

    **Expected:** `ConqSecond`'s install, HKCU keys, shortcuts, settings and archive jobs stay in
    `ConqSecond`'s profile; install, upgrade and uninstall succeed without administrator rights; uninstall removes
    only `ConqSecond`'s installation; `ConqFirst`'s files, settings, pins, tabs, shortcuts and running app are
    unchanged and still work; neither account sees the other's recent locations, pins, settings or default archive
    associations.

19. **Clean up.** Sign out of test accounts, remove the disposable share, `.wsb`, fixtures, test downloads and
    setup copies created in this run, and delete disposable test accounts. Close all test Conqueror windows and
    Conqueror Player windows.

    **Expected:** only disposable `%TEMP%` fixtures, test share and test accounts were removed; the owner's primary
    account, files, installed Conqueror, settings and shortcuts are untouched (unless the owner asked for a real
    install test, which is outside this script).
