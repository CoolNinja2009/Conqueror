# Manual test: first file operations

Run the numbered steps **twice**, once in Normal and once in Liquid, with a fresh fixture for each run. Use only disposable test files. Record the appearance, Windows version, each pass/fail, the exact wording of unexpected dialogs, and the filesystem state after a failure. Do not use a personal folder or an existing USB folder. The Recycle Bin and permanent-delete cases deliberately remove test items.

1. **Prepare the fixture.** From the repository root, run the following in PowerShell. Keep this PowerShell window open; later steps use `$fixture` and `$tag`.

   ```powershell
   $fixture = Join-Path $env:TEMP ('BareSplorer-file-ops-' + [guid]::NewGuid().ToString('N'))
   $tag = Split-Path $fixture -Leaf
   powershell -ExecutionPolicy Bypass -File .\tools\make_fixture.ps1 -Path $fixture -Count 50 -Variety
   Set-Content -LiteralPath (Join-Path $fixture "recycle-$tag.txt") -Value 'recycle test'
   Set-Content -LiteralPath (Join-Path $fixture "permanent-$tag.txt") -Value 'permanent test'
   Set-Content -LiteralPath (Join-Path $fixture "locked-$tag.txt") -Value 'locked test'
   ```

   **Expected:** `big` contains 50 files; `Empty folder`, `Nested`, and `Variety` exist; `Variety\read only.txt` has the ReadOnly attribute. The three uniquely named test files exist at the fixture root. Stop if the path is outside `%TEMP%`.

2. **Open the fixture in the first appearance.** Launch the built BareSplorer executable with `$fixture` as its folder argument (for example, `& .\build-msvc\bin\Release\BareSplorer.exe $fixture`). Choose **Normal** from the dock's More menu for the first run and **Liquid** for the second. Return to the fixture root before each root-level action below.

   **Expected:** the address/location shows this fixture and its items. The selected appearance is visible; the same shortcuts and commands are available in both.

3. **Cancel New folder.** Press Ctrl+Shift+N, then cancel the name sheet or press Escape.

   **Expected:** the sheet closes and no new folder appears on disk.

4. **Create New folder.** Press Ctrl+Shift+N and accept the offered `New folder` name.

   **Expected:** `New folder` appears once in the fixture root, is selected, and a success toast reports it.

5. **Check the next free name and a collision.** Press Ctrl+Shift+N again. Confirm the offered name is `New folder (2)`; try changing it to `New folder`, then accept `New folder (2)`.

   **Expected:** the taken name is rejected without replacing the first folder; the field remains available for correction. `New folder (2)` is created and selected.

6. **Check name validation.** Start another New folder sheet and try an empty name, `CON`, `bad?name`, and `trailing.`; cancel afterward.

   **Expected:** each invalid name is explained before any folder is created. Neither an invalid name nor an unintended `New folder (3)` appears.

7. **Cancel Rename, then rename a folder.** Select `New folder (2)`, press F2, cancel, then press F2 again and rename it to `Renamed folder`.

   **Expected:** cancel leaves `New folder (2)` intact. The successful rename leaves exactly one `Renamed folder`, selects it, and shows a success toast.

8. **Check Rename collision and case-only change.** Select `Renamed folder`, press F2 and try `New folder`; correct the name to `RENAMED FOLDER` and save.

   **Expected:** the existing `New folder` is never replaced. The case-only rename succeeds; the displayed and on-disk name becomes `RENAMED FOLDER`, still selected.

9. **Check an extension change.** Select `recycle-$tag.txt`, press F2, and change its name to `recycle-$tag.md`. At the extension warning, choose **Keep editing** first, then submit the same change and choose **Change**.

   **Expected:** the first choice leaves the `.txt` file intact. The second changes only its name to `.md`; its contents remain `recycle test` and it is selected.

10. **Cancel a Recycle Bin delete.** With `recycle-$tag.md` selected, press Delete and cancel the confirmation.

    **Expected:** the file remains in the fixture with its contents intact and no new matching item appears in the Recycle Bin.

11. **Recycle one file.** Select `recycle-$tag.md` again, press Delete, and confirm with Enter.

    **Expected:** the file disappears from the fixture and selection, the toast reports a move to the Recycle Bin, and the same uniquely named item is present in Windows Recycle Bin. It is not permanently deleted.

12. **Recycle multiple items.** Create two uniquely named disposable files in the fixture root with PowerShell, refresh the listing if needed, select both, press Delete, and confirm.

    ```powershell
    Set-Content -LiteralPath (Join-Path $fixture "multi-a-$tag.txt") -Value 'A'
    Set-Content -LiteralPath (Join-Path $fixture "multi-b-$tag.txt") -Value 'B'
    ```

    **Expected:** the confirmation identifies two items. Both leave the fixture and appear in the Recycle Bin; the toast gives the completed count, and neither deleted item remains selected.

13. **Cancel permanent deletion, including Enter.** Select `permanent-$tag.txt`, press Shift+Delete, inspect the named item and irreversible warning, then press Enter without clicking the destructive button. Cancel the sheet.

    **Expected:** Enter does not confirm permanent deletion. The file and its contents remain, and the Recycle Bin has no matching item.

14. **Permanently delete the test file.** Select `permanent-$tag.txt`, press Shift+Delete, and click **Delete permanently**.

    **Expected:** that file disappears from the fixture and selection; the toast reports permanent deletion; no matching item is placed in the Recycle Bin.

15. **Check a read-only file.** Open `Variety` and inspect the ReadOnly attribute of `read only.txt` in Windows. Select it and try F2 rename to `read only renamed.txt`; note the outcome. Select whichever name remains, press Delete, and confirm the ordinary Recycle Bin request. Cancel if Windows instead offers permanent deletion.

    **Expected:** BareSplorer reports the actual rename outcome and never replaces another item. If the shell permits the Recycle Bin move, the file appears in the Bin; if it refuses, an actionable error identifies the item and the file remains intact. Canceling a permanent-delete offer also leaves it intact. Record which behavior Windows supplied. No silent permanent deletion counts as a pass.

16. **Check a file held open elsewhere.** At the fixture root, keep the following PowerShell handle open while trying F2 rename of `locked-$tag.txt` to `locked-renamed-$tag.txt`, then Delete on whichever name remains. Confirm the ordinary Recycle Bin request, but cancel any offer to delete permanently. Release the handle afterward.

    ```powershell
    $held = [IO.File]::Open((Join-Path $fixture "locked-$tag.txt"), [IO.FileMode]::Open, [IO.FileAccess]::ReadWrite, [IO.FileShare]::None)
    # After the BareSplorer attempts:
    $held.Dispose()
    ```

    **Expected:** an operation blocked by the exclusive handle identifies the file and tells the tester to close it and retry; the file stays intact. If Windows permits an operation, the UI outcome must match the on-disk name and contents, and a recycled file must appear in the Bin. After releasing the handle, retry a previously blocked rename on the still-present file and expect it to succeed.

17. **Check the shell's cannot-recycle warning on a separate test drive.** Use a dedicated USB drive, or another disposable drive confirmed to have no Recycle Bin or a Bin capacity below the test item's size. Make a new uniquely named **test subfolder** on that drive and put one disposable test file inside it. Open that subfolder in BareSplorer, select only that file, and press Delete. Read the Windows shell warning that the item cannot be recycled or is too large; choose **Cancel**. Do not choose permanent deletion for this check.

    **Expected:** a Windows warning appears before any permanent deletion. Cancel leaves the file byte-for-byte intact in the test subfolder and absent from the Recycle Bin. Record the warning text and whether the drive lacked a Bin or the item exceeded its limit. If no such warning appears, record this case as untested on that drive; do not infer a pass from a regular Recycle Bin confirmation.

18. **Finish the appearance run.** Check the fixture root and `Variety` in BareSplorer and PowerShell against the outcomes above. Repeat steps 1–17 in the other appearance with a new `$fixture`. Leave the first run's fixture and Recycle Bin items alone until results are recorded; then remove only the uniquely identified disposable test data if desired.

    **Expected:** Normal and Liquid give the same operation results, confirmations, selection updates, and error handling. Any failure is logged with the appearance, step number, visible message, and actual filesystem state.

Scope: this script covers the first implemented file operations. Undo, clipboard transfer, drag and drop, and bulk rename are later Milestone 3 work.
