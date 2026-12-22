# Daily file operations release checklist

Source: `PRODUCT_SPEC.md`, “File management” and “Context actions for the current selection”. Run every mutating case in disposable fixture directories under `%TEMP%`, never in a personal folder. For each case, record the selected item identities, source/destination paths, contents or hashes, transfer-panel outcome and filesystem state afterward. Run applicable interaction cases in both Normal and Liquid.

## Selection and command targeting

- [ ] Mouse, keyboard, range and disjoint selections, type-to-select, and inline F2 rename act on the intended items. A mixed file/folder selection and a selection from multiple search-result parents retain each item's identity.
- [ ] Capture the selection when a context menu opens. Change the live selection or rename/remove an item before choosing an action; revalidate identities and report missing items instead of acting on a replacement at the same path. Commands use the focused pane/window and show destination before a transfer across panes.
- [ ] Exercise ordinary, Unicode, long and UNC paths, spaces and command characters; shortcuts, reparse points, Recycle Bin, known folders and virtual shell items. Navigation through a link requires an explicit action. Recursive copy/move detects a junction or symlink cycle and refuses to group a folder into itself or a descendant.
- [ ] Check permission prompts for individual operations; denial leaves unaffected items intact and produces an accurate outcome. Verify shell context menus, Open with and Properties for applicable selections.

## Core operation matrix

Repeat copy, move, rename, recycle, permanent delete and new-folder creation where applicable. Include same-volume and cross-volume moves, drag/drop within and across windows, and file clipboard paste. Verify exact resulting bytes, source retention and identities, not only UI messages.

| Case | Release expectation |
| --- | --- |
| No collision | Correct items appear at the destination; only a completed move removes its source. Transfer panel shows source, destination, bytes or item counts and final outcome. |
| File/file, folder/folder and case-only name collision | Offer replace, skip and keep both with previewable scope. Verify each choice on one item and on a mixed batch; names and bytes match the chosen policy. Canceling the conflict leaves originals intact. |
| Cancel before commit and during a multi-item job | No premature source deletion. Completed items and untouched items are individually identifiable; partial destinations are handled or reported. |
| Full disk before and during copy/cross-volume move | Report failure and completed items. Keep the source until the destination copy succeeds. Never report an incomplete destination as a successful move. |
| Locked, read-only or access-denied item | Report the affected item and continue or stop according to the chosen job policy; do not silently skip or overwrite it. |
| Destination share disconnects before or during transfer | Show a recoverable failure, preserve uncopied sources, identify any completed destination items and handle reconnect without duplicating or deleting the wrong item. |
| Partial failure in a batch | Show successful, failed, skipped and canceled items in the transfer panel; recheck actual disk state against the report. Retry does not repeat an already completed destructive step. |
| Permanent delete versus Recycle Bin | Permanent deletion explicitly names affected items before confirmation. Recycle targets retain shell identity. Cancel or failed deletion leaves the item intact. |

## Rename, grouping and destination actions

- [ ] F2 rename handles Unicode, long paths, collision, denied access and cancellation. Bulk rename shows a before/after preview for every item; verify conflicts, duplicate proposed names, partial failure and an unchanged source for each failed rename.
- [ ] Add to new folder… is on the first context menu for one or more selected files/folders. For one file, one directory, mixed selection and multiple source parents, show proposed parent, name and item count before committing. Escape before confirmation makes no filesystem change.
- [ ] If the proposed new-folder name already exists, keep the name field open for correction. If a group move fails or is interrupted, report every successful and failed item. Select the resulting folder only when it exists; expose one Undo action for the completed group.
- [ ] Move to folder… and Copy to folder… accept recent locations, pinned folders, the other pane and a browsable picker. Before committing, display operation, destination and selection count. For search results from multiple parents, Add to new folder requires an explicit destination parent; undo retains each original parent.
- [ ] Test an unavailable/disconnected destination and a destination that becomes unavailable after preview. Revalidate paths and permissions at commit time. Check that no selection is silently redirected to a different drive after remount.

## Undo and recovery

- [ ] Offer Undo only when a valid inverse exists. Before reversing, recheck source and destination identities and prompt for a new collision; never overwrite a changed or replacement item automatically.
- [ ] Undo a successful Add to new folder group from one and multiple parents. Restore each completed move to its own original parent with conflict handling. Remove the created folder only when it is still the same folder and empty; keep files added later and leave the folder in place.
- [ ] After a partial group failure, Undo reverses only the successful moves and clearly reports anything it cannot restore. Repeat after an item was renamed, deleted, replaced or locked since the forward operation.
- [ ] Restart or close a window during a transfer and inspect final state and recorded outcome. No interrupted cross-volume move may delete an uncopied source. A failed or canceled operation must never advertise Undo that would destroy unrelated data.

## Context actions and interoperability

- [ ] Open with Code on a directory background opens the active folder; one selected folder opens as a project; multiple folders open together in one multi-root workspace; selected files open as editors. A bulk selection produces **one** Code invocation with paths as distinct literal arguments, including spaces, Unicode and command characters. An unavailable Code installation offers Locate Code in integration settings.
- [ ] Installed shell/configured actions, including applicable PowerRename, Image Resizer, File Locksmith, Open in Terminal and WizTree, appear only for suitable backgrounds, files, folders or mixed selections. Pin, reorder and hide actions separately for each context without losing built-in commands. Copy paths outputs one full Unicode path per line for all selected items.
- [ ] Clipboard and drag/drop use the same transfer outcomes where their semantics match. Check cut, copy and paste between panes, windows and Explorer; source survives canceled/failed cut or collision. Verify a copied list remains usable after its source window closes and that a changed destination is rechecked at paste time.
- [ ] Invoke each context action with Shift+F10 and with a mouse. Icon actions have usable text labels; focus order and commands work in both appearances. Confirm the first menu exposes Add to new folder and pinned actions without requiring an overflow menu.

Release gate: every operation preserves user data on cancellation and failure; transfer outcomes match actual filesystem state; Undo only reverses verified successful operations; and the listed context actions work for every applicable selection shape in both appearances. Record any unsupported shell-item combination explicitly rather than treating it as a pass.
