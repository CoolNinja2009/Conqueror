# Manual test: drag and drop and bulk rename

Run the numbered steps **twice**, once in Normal and once in Liquid, with a fresh fixture for each run. Use only
disposable test files. Record the appearance, Windows version, each pass/fail, the exact wording of any unexpected
dialog, and the filesystem state after a failure. The wording should match `docs/notes/m3-wording.md` and
`docs/notes/file-ops-wording.md`. Do not use a personal folder. For the desktop step, use the uniquely named test
file below and remove it from the desktop as soon as it is verified.

**Drive safety:** the drive-target steps need a **disposable drive** — a spare USB drive or a temporary VHD — whose
root contains no files you need. Never drop onto `C:\` or another drive that holds personal files; dropping on a
drive moves or copies the items into that drive's root. If no disposable drive is available, do not improvise with
the system drive: mark steps 7, 8 and 10 as not tested and record that no disposable drive was available.

1. **Prepare the fixture.** From the repository root, run the following in PowerShell. Keep this PowerShell
   window open; later steps use `$fixture`, `$tag`, `$state`, `$explorerSrc`, `$explorerDst`, `$bulk` and `$drive`.

   ```powershell
   $fixture = Join-Path $env:TEMP ('Conqueror-m3-' + [guid]::NewGuid().ToString('N'))
   $tag = Split-Path $fixture -Leaf
   $state = Join-Path $env:TEMP ('Conqueror-m3-state-' + $tag)
   $explorerDst = Join-Path $env:TEMP ('Conqueror-m3-explorer-' + $tag)
   powershell -ExecutionPolicy Bypass -File .\tools\make_fixture.ps1 -Path $fixture -Count 50 -Variety
   if (-not $fixture.StartsWith($env:TEMP, [System.StringComparison]::OrdinalIgnoreCase)) { throw 'Fixture is outside %TEMP%. Stop.' }
   foreach ($d in 'Folder row', 'List target', 'Drop target', 'Pinned target', 'Explorer source', 'Bulk rename') {
       New-Item -ItemType Directory -Path (Join-Path $fixture $d) -Force | Out-Null
   }
   New-Item -ItemType Directory -Path $state -Force | Out-Null
   New-Item -ItemType Directory -Path $explorerDst -Force | Out-Null
   $explorerSrc = Join-Path $fixture 'Explorer source'
   $bulk = Join-Path $fixture 'Bulk rename'
   $drops = 'drag 01.txt','drag 02.txt','drag 03.txt','drag 04.txt','drag 05.txt','drag 06.txt','drag 07.txt','drag 08.txt'
   foreach ($n in $drops) { Set-Content -LiteralPath (Join-Path $explorerSrc $n) -Value ("content of $n") }
   Set-Content -LiteralPath (Join-Path $fixture "desktop drag $tag.txt") -Value 'desktop drag content'
   Set-Content -LiteralPath (Join-Path $fixture 'internal drag.txt') -Value 'internal drag content'
   foreach ($c in 'a','b','c','d') {
       Set-Content -LiteralPath (Join-Path $explorerSrc "clash-$c.txt") -Value "new $c"
       Set-Content -LiteralPath (Join-Path $fixture "Drop target\clash-$c.txt") -Value "old $c"
   }
   1..20 | ForEach-Object {
       $n = '{0:d2}' -f $_
       Set-Content -LiteralPath (Join-Path $bulk "bulk photo $n.txt") -Value "photo $n"
   }
   Set-Content -LiteralPath (Join-Path $bulk 'Trip 007.txt') -Value 'keep me'

   # Disposable drive only: replace E:\ with the root of your disposable USB drive or temporary VHD.
   $drive = 'E:\'
   if ($drive.Substring(0,1).ToUpper() -eq $env:SystemDrive.Substring(0,1).ToUpper()) { throw 'Use a disposable drive, not the system drive.' }
   $driveSrc = Join-Path $drive ('Conqueror-m3-src-' + $tag)
   New-Item -ItemType Directory -Path $driveSrc -Force | Out-Null
   Set-Content -LiteralPath (Join-Path $driveSrc 'same-drive-move.txt') -Value 'same drive move content'
   ```

   **Expected:** `big` has 50 files; `Empty folder`, `Nested\Deeper\Deepest`, `Folder A` through `Folder J`, and
   `Variety` exist; `Variety` contains the Cyrillic, CJK and emoji folders and files, the hard-link pair,
   `read only.txt` and the `d01`–`d40` chain. The six new test folders exist under `$fixture`, `Explorer source`
   contains the `drag 01`–`drag 08` and `clash-a`–`clash-d` files, `Drop target` contains `clash-a`–`clash-d`,
   `Bulk rename` contains `bulk photo 01`–`bulk photo 20` and `Trip 007.txt`, and `$driveSrc` exists on the
   disposable drive. Stop if the fixture is outside `%TEMP%` or `$drive` is the system drive.

2. **Launch Conqueror in the first appearance and open Explorer.** Close any running Conqueror window. In the same
   PowerShell window:

   ```powershell
   $env:CONQUEROR_STATE_DIR = $state
   & .\build-verify\bin\Release\Conqueror.exe $fixture
   ```

   Choose **Normal** from the dock's More menu for the first run (**Liquid** for the second). Open an Explorer
   window at `$explorerSrc`. Keep the PowerShell window open.

   **Expected:** Conqueror shows the fixture root with the test folders and files; the state folder is `$state`
   (the real saved settings, pins and tabs are not used). Explorer shows `Explorer source` with the drag and clash
   files. The selected appearance is visible; the same shortcuts and commands are available in both.

3. **Pin a test folder.** In Conqueror at the fixture root, right-click `Pinned target` and choose **Pin to
   sidebar**.

   **Expected:** `Pinned target` appears in the sidebar; a toast confirms it was added. The real sidebar pins are
   unchanged because this run uses the temporary state folder.

4. **Drag from Explorer onto a folder row.** In Conqueror at the fixture root, from the Explorer window drag
   `drag 01.txt` onto the `Folder row` folder row. Pause over the row before releasing.

   **Expected:** the pointer label reads `Move to Folder row` and the row highlights. Releasing moves
   `drag 01.txt` into `Folder row`; it disappears from `Explorer source`; its content is `content of drag 01.txt`;
   a toast reports the move and offers Undo.

5. **Drag from Explorer onto the list.** In Conqueror open `List target` (double-click it; the folder is empty).
   From Explorer drag `drag 02.txt` onto the empty list area (not onto a row).

   **Expected:** the pointer label reads `Move to List target`. Releasing moves `drag 02.txt` into `List target`; it
   disappears from `Explorer source`; its content is unchanged; a toast reports the move and offers Undo.

6. **Drag from Explorer onto a pinned folder.** Go Back to the fixture root in Conqueror. From Explorer drag
   `drag 03.txt` onto the `Pinned target` entry in the sidebar.

   **Expected:** the pointer label reads `Move to Pinned target`. Releasing moves `drag 03.txt` into
   `Pinned target`; it disappears from `Explorer source`; the pin stays in the sidebar; a toast reports the move.

7. **Drag onto a drive: same drive moves.** In Conqueror stay at the fixture root (the disposable drive row is in
   the sidebar). In Explorer navigate to `$driveSrc`. Drag `same-drive-move.txt` from Explorer onto the `$drive`
   drive row in Conqueror's sidebar.

   **Expected:** the pointer label reads `Move to E:\` (the drive path with its backslash). Releasing moves the
   file to the drive root, `$drive\same-drive-move.txt`; it disappears from `$driveSrc`; a toast reports the move.

8. **Drag onto a drive: another drive copies.** In Explorer go back to `$explorerSrc` (on the system drive). Drag
   `drag 04.txt` onto the disposable drive row in Conqueror's sidebar.

   **Expected:** the pointer label reads `Copy to E:\`. Releasing copies the file to the drive root,
   `$drive\drag 04.txt`, with content `content of drag 04.txt`; the original stays in `Explorer source`; a toast
   reports the copy.

9. **Ctrl copies on the same drive.** With `Explorer source` shown in Explorer and the fixture root shown in
   Conqueror, hold Ctrl and drag `drag 05.txt` from Explorer onto the `Folder row` row in Conqueror.

   **Expected:** the pointer label reads `Copy to Folder row`. Releasing copies the file into `Folder row` with
   the same content; the original stays in `Explorer source`; a toast reports the copy.

10. **Shift moves to another drive.** Hold Shift and drag `drag 06.txt` from Explorer onto the disposable drive row
    in Conqueror's sidebar.

    **Expected:** the pointer label reads `Move to E:\`. Releasing moves the file to the drive root,
    `$drive\drag 06.txt`; it disappears from `Explorer source`; a toast reports the move.

11. **Drag out to Explorer.** In Conqueror navigate to `Explorer source`. Open a second Explorer window at
    `$explorerDst`. Arrange the windows so both are visible. Drag `drag 07.txt` from Conqueror's list out of the
    Conqueror window and drop it in the `$explorerDst` file area (no modifier).

    **Expected:** while inside Conqueror the label shows the drag; once the pointer leaves the Conqueror window the
    drag continues as a Windows drag and Windows draws the drag image. Dropping moves `drag 07.txt` into
    `$explorerDst` (same drive, no modifier by default); it disappears from `Explorer source`; its content is
    unchanged. Conqueror's list reloads after the drag.

12. **Drag out to the desktop.** In Conqueror go to the fixture root. Drag `desktop drag $tag.txt` out of the
    Conqueror window and drop it on the desktop. Verify with PowerShell, then remove it from the desktop:

    ```powershell
    $desktop = [Environment]::GetFolderPath('Desktop')
    Get-Content -LiteralPath (Join-Path $desktop "desktop drag $tag.txt")
    Test-Path -LiteralPath (Join-Path $fixture "desktop drag $tag.txt")
    Remove-Item -LiteralPath (Join-Path $desktop "desktop drag $tag.txt") -Force
    ```

    **Expected:** the file leaves the fixture and appears on the desktop with content `desktop drag content`; it is
    no longer in the fixture (the `Test-Path` result is `False`). Windows draws its own drag label outside
    Conqueror. After cleanup the desktop has no test file left.

13. **Drag a folder onto itself.** In Conqueror at the fixture root, drag `Folder A` and hover over its own row
    until the pointer label appears, then release.

    **Expected:** the pointer label reads `Can't go inside itself` with the not-allowed pointer. Releasing does
    nothing; `Folder A` stays in place and is still empty; no `Folder A` exists inside it.

14. **Drop with taken names.** In Conqueror open `Drop target` (it shows `clash-a.txt` through `clash-d.txt` with
    contents `old a` through `old d`). In Explorer show `$explorerSrc` (it has `clash-a.txt` through
    `clash-d.txt` with contents `new a` through `new d`). Drag each conflict file onto Conqueror's list area and
    handle the collision sheet as described:

    a. Drag `clash-a.txt`; when the collision sheet appears, click **Cancel**.
       **Expected:** the sheet names the conflict before anything changes (wording per
       `docs/notes/file-ops-wording.md`; buttons Replace, Skip, Keep both, Cancel). Cancel leaves
       `Drop target\clash-a.txt` with content `old a` and `Explorer source\clash-a.txt` still present.

    b. Drag `clash-b.txt`; choose **Skip**.
       **Expected:** `Drop target\clash-b.txt` still has `old b`; `Explorer source\clash-b.txt` is still present; a
       toast reports that nothing was moved (skipped).

    c. Drag `clash-c.txt`; choose **Keep both**.
       **Expected:** `Drop target\clash-c.txt` still has `old c`; a second file with a free name (for example
       `clash-c - Copy.txt` or `clash-c (2).txt`) appears in `Drop target` with content `new c`;
       `Explorer source\clash-c.txt` is gone; a toast reports the move and offers Undo.

    d. Drag `clash-d.txt`; choose **Replace**.
       **Expected:** `Drop target\clash-d.txt` now has content `new d`; `Explorer source\clash-d.txt` is gone; a
       toast reports the move and offers Undo. `clash-d.txt` is not left with `old d`.

15. **Esc during a drag.** Check both sources:

    a. From Explorer, start dragging `drag 08.txt` over Conqueror until the pointer label shows a drop target (for
       example `Move to Folder row`). Keep the mouse button held, press **Esc**, then release.
       **Expected:** the pointer label disappears, no drop happens, and nothing changes; `Explorer source\drag 08.txt`
       is still present and `Folder row` does not gain it.

    b. In Conqueror at the fixture root, start dragging `internal drag.txt` over the `Folder row` row until the
       pointer label reads `Move to Folder row`. Keep the mouse button held, press **Esc**, then release.
       **Expected:** the label disappears, the drag is canceled, and `internal drag.txt` stays at the fixture root;
       `Folder row` is unchanged.

16. **Open the bulk rename sheet and check numbering with a taken name.** In Conqueror open `Bulk rename`. Make
    sure the view is sorted by **Name**, ascending. Click `bulk photo 01.txt`, then Shift+click `bulk photo 20.txt`,
    so all 20 `bulk photo NN.txt` files and not `Trip 007.txt` are selected (the status line shows 20 selected).
    Press **F2**.

    **Expected:** the bulk rename sheet opens with title `Rename 20 items` and a preview with columns Old name,
    New name and Status. Initially every row is marked `Stays the same`, the summary says to type a new name or
    find and replace, and Rename is disabled. In `New name (# for a number)`, type `Trip ###` and leave `Start at`
    at `1`.

    **Expected after typing `Trip ###`:** the Old name column shows `bulk photo 01.txt` through
    `bulk photo 20.txt`; the New name column shows `Trip 001.txt` through `Trip 020.txt` with `.txt` kept as the
    extension; 19 rows have no status and will be renamed; the row whose New name is `Trip 007.txt` (with Name
    sort, old name `bulk photo 07.txt`) shows status `An item there already has this name` because `Trip 007.txt`
    already exists outside the selection; the summary reads
    `19 will be renamed. The marked ones can't be.`; Rename is enabled. Nothing on disk has changed yet.

17. **Rename and verify the result.** Click **Rename**.

    **Expected:** the sheet closes; a toast reports that 19 items were renamed and offers Undo; the folder shows
    `Trip 001.txt` through `Trip 006.txt`, `Trip 008.txt` through `Trip 020.txt`, the unchanged `bulk photo 07.txt`,
    and the outside `Trip 007.txt`. The other 19 `bulk photo` files are gone. Contents follow the new names:
    `Trip 001.txt` contains `photo 01`, `Trip 008.txt` contains `photo 08`, and so on. `Trip 007.txt` still
    contains `keep me` and was never replaced. Check with PowerShell:

    ```powershell
    Get-ChildItem -LiteralPath $bulk | Select-Object -ExpandProperty Name | Sort-Object
    Get-Content -LiteralPath (Join-Path $bulk 'Trip 001.txt')
    Get-Content -LiteralPath (Join-Path $bulk 'Trip 007.txt')
    Get-Content -LiteralPath (Join-Path $bulk 'bulk photo 07.txt')
    ```

    **Expected:** the sorted name list has `Trip 001.txt`–`Trip 006.txt`, `Trip 007.txt`, `Trip 008.txt`–`Trip 020.txt`
    and `bulk photo 07.txt` (21 files in all); the three contents read `photo 01`, `keep me` and `photo 07`.

18. **Undo the bulk rename.** Click **Undo** on the toast (or press Ctrl+Z while that change is still the latest
    change).

    **Expected:** a toast reports that the 19 items were restored; the folder reloads and again shows
    `bulk photo 01.txt` through `bulk photo 20.txt` with contents `photo 01` through `photo 20`. The 19 `Trip`
    files created by the rename are gone; `Trip 007.txt` still exists with content `keep me`; there are no leftover
    temporary or renamed files. Check with PowerShell:

    ```powershell
    Get-ChildItem -LiteralPath $bulk | Select-Object -ExpandProperty Name | Sort-Object
    ```

    **Expected:** the sorted list is `Trip 007.txt`, `bulk photo 01.txt`, …, `bulk photo 20.txt` (21 files).

19. **Check the disk state of the drag tests.** Run the following in the same PowerShell window:

    ```powershell
    "Folder row: " + ((Get-ChildItem -LiteralPath (Join-Path $fixture 'Folder row') | Sort-Object Name).Name -join ', ')
    "List target: " + ((Get-ChildItem -LiteralPath (Join-Path $fixture 'List target') | Sort-Object Name).Name -join ', ')
    "Pinned target: " + ((Get-ChildItem -LiteralPath (Join-Path $fixture 'Pinned target') | Sort-Object Name).Name -join ', ')
    "Explorer source: " + ((Get-ChildItem -LiteralPath $explorerSrc | Sort-Object Name).Name -join ', ')
    "Explorer destination: " + ((Get-ChildItem -LiteralPath $explorerDst | Sort-Object Name).Name -join ', ')
    "Drop target: " + ((Get-ChildItem -LiteralPath (Join-Path $fixture 'Drop target') | Sort-Object Name).Name -join ', ')
    "Drive root test files: " + ((Get-ChildItem -LiteralPath $drive -File | Where-Object { $_.Name -in @('same-drive-move.txt','drag 04.txt','drag 06.txt') } | Sort-Object Name).Name -join ', ')
    "Folder A items: " + (Get-ChildItem -LiteralPath (Join-Path $fixture 'Folder A')).Count
    ```

    **Expected:** `Folder row` has `drag 01.txt` and `drag 05.txt`; `List target` has `drag 02.txt`; `Pinned target`
    has `drag 03.txt`; `Explorer source` has `drag 04.txt`, `drag 05.txt`, `drag 08.txt`, `clash-a.txt` and
    `clash-b.txt`; `Explorer destination` has `drag 07.txt`; `Drop target` has `clash-a.txt` (`old a`),
    `clash-b.txt` (`old b`), `clash-c.txt` (`old c`), `clash-d.txt` (`new d`) and one free-named copy of
    `clash-c` with content `new c`; the drive root has `drag 04.txt`, `drag 06.txt` and `same-drive-move.txt`;
    `Folder A` has 0 items.

20. **Clean up and repeat in the other appearance.** Close the test Conqueror window and the test Explorer
    windows. In PowerShell, verify each path is the one created above (all inside `%TEMP%` except the disposable
    drive paths with `$tag`), then remove them:

    ```powershell
    Remove-Item -LiteralPath $fixture -Recurse -Force
    Remove-Item -LiteralPath $state -Recurse -Force
    Remove-Item -LiteralPath $explorerDst -Recurse -Force
    Remove-Item -LiteralPath $driveSrc -Recurse -Force
    foreach ($n in 'same-drive-move.txt','drag 04.txt','drag 06.txt') {
        Remove-Item -LiteralPath (Join-Path $drive $n) -Force -ErrorAction SilentlyContinue
    }
    Remove-Item Env:CONQUEROR_STATE_DIR
    ```

    **Expected:** the disposable fixture, state folder, Explorer destination, drive source folder and the three
    uniquely named drive-root files are gone; the desktop has no test file; no real Conqueror pins or state were
    changed. Repeat steps 1–19 with a new fixture, choosing **Liquid** instead of Normal.

Scope: this script covers drag and drop in and out of Conqueror, drops on a folder row, the list, a pinned folder
and a drive, the drop modifiers and refusals, and bulk rename with numbering, a taken name and Undo. Split view
and clipboard transfers are covered by their own manual checks.
