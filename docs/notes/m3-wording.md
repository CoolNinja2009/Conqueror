# Drag and drop, bulk rename and split view wording

Use these strings in Normal and Liquid. Replace `{name}`, `{folder}`, `{destination}`, `{count}`, `{ok}`,
`{done}`, `{asked}`, `{program}` and `{reason}` with the value shown in the interface. Quote item names. Use the
singular row for one item and the plural row for more than one. Sentence case, plain words, no exclamation
marks. Say what to do next when something is refused or fails. Conflict questions, transfer failures, the
transfer panel and Undo reuse the rows in `docs/notes/file-ops-wording.md`; the strings below cover the surfaces
those rows do not.

The rules for all areas are in `docs/notes/product-voice.md`.

## Drag and drop

Dragging files from Explorer, the desktop or another app into Conqueror shows Windows's drag image with one of
these labels under the pointer. Dragging the selection inside the window, or from one pane into the other, shows
the same wording in Conqueror's own pointer label. Past the window's edge the drag continues as Windows's own,
and Explorer or the other app draws the label and decides the result. Without a modifier a drop moves on the
same drive and copies to another drive; Ctrl copies and Shift moves. Release the mouse over the target to drop;
press Esc to cancel without changing anything. A refused drop shows the not-allowed pointer and no label except
where a label is listed below.

### Label at the pointer

| Where it appears | Text |
| --- | --- |
| Over a folder row or tile, the open folder's list, a pinned folder or a drive on the same drive (no modifier) | `Move to {folder}` |
| Over a folder on another drive (no modifier), or with Ctrl held | `Copy to {folder}` |
| With Shift held, when the source allows a move | `Move to {folder}` |
| Over a program that opens dropped files (`.exe`, `.com`, `.bat`, `.cmd`) | `Open with {program}` |
| Over the dragged folder itself, or a folder inside it | `Can't go inside itself` |
| When moving into the folder the items are already in | `It's already here` for one item; `They're already here` for more than one |
| With Alt held, or Ctrl+Shift | `Shortcuts can't be made here` |
| Over a place that can't receive files (empty space, Home, This PC, search results) or when the source allows neither copy nor move | No label; not-allowed pointer |

`{folder}` is the target folder's displayed name. For a drive root it is the drive path including its backslash,
for example `Move to Documents` and `Copy to D:\`. `{program}` is the program's file name. When a drag source
only allows one effect, show the label for the allowed effect, or no label when neither is allowed.

### Drop refusals and errors

| When | What appears | Outcome and next step |
| --- | --- | --- |
| A folder is dragged over itself or a folder inside it | Pointer label `Can't go inside itself`; not-allowed pointer | Releasing does nothing. Nothing changes on disk. |
| A drop or paste still reaches a folder going into itself (for example inside a larger selection) | Toast `"{name}" can't go inside itself. Choose another folder.` | Nothing is moved or copied. Choose another folder. |
| Moving items into the folder they are already in | Pointer label `It's already here` or `They're already here`; if the whole move reaches the check, toast `It's already in this folder.` or `They're already in this folder.` | Nothing is moved. The items stay where they are. |
| Alt or Ctrl+Shift is held during a drag (shortcuts) | Pointer label `Shortcuts can't be made here` | Nothing is created or moved. Drag without Alt to copy or move. |
| A drop lands on empty space, Home, This PC, search results, or a source that allows neither copy nor move | No label; not-allowed pointer | Nothing changes. Drop on a folder, the file list, a pinned folder or a drive. |
| Another transfer is already running | Toast `Wait for the current transfer to finish, then drop.` | Nothing is queued. Drop again when the current transfer finishes. |
| The destination already has one of the names | The collision sheet and scope question from `docs/notes/file-ops-wording.md` (`Name already in use`; Replace, Skip, Keep both, Cancel) | Choose an option. Cancel leaves everything as it was. Keep both gives the new item a free name; nothing is replaced unless Replace is chosen. |
| Some items fail during the drop (open in another app, no permission, missing item, read-only or offline drive, path too long, full disk, or a folder into itself) | The transfer panel and failure wording from `docs/notes/file-ops-wording.md`; a folder into itself is listed as `{name}: a folder can't go inside itself` | Completed items stay. Follow the panel's next step for the failed item, or skip it. |
| Dragging out cannot start | Toast `Couldn't start dragging these items.` | Try again, or use Copy and Paste instead. |
| Dropping on a program cannot prepare the file list | Toast `Couldn't prepare the files for this app.` | Try again, or open the program first and open the files from it. |
| Too many files for one program launch | Toast `Too many files to open at once. Select fewer, then try again.` | Select fewer items and drop them again. |
| The program didn't start | Toast `Couldn't open these files with the app (error {code}).` | Check that the program is still installed, then try again. |
| Esc is pressed during a drag | No message; the pointer label and highlight disappear | The drag is canceled. Nothing changes. |

## Bulk rename

Select more than one item and press F2, or choose Rename from the command bar, the context menu or the command
palette. The sheet previews every item before and after as the fields change. Nothing on disk changes until
Rename. Esc or Cancel closes the sheet without changing anything.

### Sheet, fields and rules

| Where it appears | Title | Body | Buttons |
| --- | --- | --- | --- |
| Bulk rename sheet | `Rename {count} items` | `Check the old and new names before you rename.` | Rename, Cancel |

Rename stays disabled until at least one item will be renamed. The summary line under the preview shows the
result:

| State | Summary line |
| --- | --- |
| No rule typed yet | `Enter a new name, or text to find and replace, to preview.` |
| Nothing can be renamed | `Nothing can be renamed. Check the names marked below.` |
| All will be renamed | `All {count} will be renamed.` |
| Some will be renamed, some stay the same | `{ok} will be renamed. Some stay the same.` |
| Some will be renamed, some can't be | `{ok} will be renamed. The marked ones can't be.` |
| All three states present | `{ok} will be renamed. Some stay the same. The marked ones can't be.` |

| Control | Label | Placeholder or choices | Rule |
| --- | --- | --- | --- |
| New name | `New name (# for a number)` | `Keep each name` | Blank keeps each item's own name. Otherwise this replaces the name; a run of `#` is the item's number, padded with zeros to the run's length. With no `#` and more than one item, ` (1)`, ` (2)` and so on are added; a single item gets the name with no number. |
| Start at | `Start at` | `1` | The first number. Blank or 0 is treated as 1. |
| Find | `Find` | empty | Literal text to replace in the name. Blank changes nothing. |
| Replace with | `Replace with` | empty | The replacement text. Blank removes what Find matched. |
| Match case | `Match case` | on or off | Off matches letters in any case; on matches only the same case. |
| Include extension | `Include extension` | on or off | Off keeps the extension as it is and leaves it out of find, replace and case changes. On applies find, replace and case changes to the extension too, so the extension can change. The preview's New name column shows whether the extension was kept or changed. Folders have no extension; the whole folder name is the name. |
| Case | `Keep case`, `lower`, `UPPER`, `Title` | one chosen | Applies to the name (and to the extension only when Include extension is on). Title capitalizes the first letter of each word, for example `my holiday photo` becomes `My Holiday Photo`. Works with Cyrillic and accented names. |

### Preview

The preview is a table with these columns:

| Column | Content |
| --- | --- |
| Old name | The item's name now. |
| New name | The name the rule produces, including the extension kept or changed. |
| Status | Blank when the item will be renamed; otherwise one of the statuses below. |

| Situation | Status column | What it means and what to do next |
| --- | --- | --- |
| The item will be renamed | blank | Nothing to fix. |
| The new name is the same as the current name | `Stays the same` | The item is left alone. It is not an error. |
| Another item in the batch would get the same name in the same folder | `Another item would get this name` | Change the rule, or rename one of the items separately. Neither item is renamed. |
| Something outside the batch already has that name | `An item there already has this name` | Choose another name or replacement. The existing item is never replaced. |
| Windows refuses the new name | `Windows doesn't allow this name` | Names can't contain \ / : * ? " < > &#124;, end with a space or period, or use a reserved name such as CON, NUL, COM1 or LPT1. Change the rule. |

Names that other items in the batch have now still work (a swap or a chain), through a temporary name. A taken
name is never replaced. Items marked with a problem are left as they are when the rest are renamed.

### Toast after Rename

| Outcome | Text | Buttons |
| --- | --- | --- |
| All requested items renamed, one item | `Renamed 1 item.` | Undo, Dismiss |
| All requested items renamed, several | `Renamed {count} items.` | Undo, Dismiss |
| Some renamed, one failed | `Renamed {done} of {asked}. "{name}" wasn't renamed because {reason}.` | Undo, Dismiss |
| Rename couldn't start | `Couldn't start. Nothing was renamed.` | Dismiss |
| Undo of a bulk rename completed | `Restored {count} items.` | Dismiss |

`{reason}` is one of: `it's open in another app`, `you don't have permission`, `the name is already taken`,
`it was moved or deleted`, `the drive is read-only`, or `Windows refused`. When a reason is given, say what to do
next: close the file in the other app or choose another name, then try again.

## Split view

### Opening, closing and which pane commands act on

| Where it appears | Text |
| --- | --- |
| View menu item | `Split view` (ticked while the second pane is open; choosing it again closes the second pane) |
| Command palette: open or close | `Split view: open or close the second pane` |
| Command palette: switch focus | `Switch to the other pane` (F6) |
| Close button tooltip on the second pane's header | `Close the second pane (Ctrl+W)` |
| Opening feedback (toast or status line, and screen-reader announcement) | `Split view opened. The second pane has focus.` |
| Focus hint shown in the status line while split view is open | `Commands act on the focused pane. Click a pane or press F6 to switch.` |
| Closing feedback (Ctrl+W in the second pane, its close button, or the View menu) | `Split view closed. The first pane has focus.` |
| Pane header accessible name | `{folder}` when unfocused; `{folder}, focused pane` when focused |
| Switching panes when split view isn't open | `Open split view first` |
| Moving or copying to the other pane when it isn't showing a folder | `Open a folder in the other pane first.` |
| Moving or copying with nothing selected | `Select something to move first.` or `Select something to copy first.` |

Opening split view puts a second pane beside the first, starting in the same folder, and gives the second pane
focus. A click anywhere in a pane, or F6 (Shift+F6 goes back), moves focus; the focused pane's title is shown in
bold with an accent underline. The address bar, Back, Forward, Up, Refresh, search, selection, file commands
(New folder, Rename, Delete, Cut, Copy, Paste, Share), the Sort and View menus, and commands from the palette
all act on the focused pane. The other pane is only a destination for `Copy to the other pane`, `Move to the
other pane`, the `Other pane` button in the Move to Folder and Copy to Folder sheets, and a drop or drag from
the focused pane into it.

### Question before a transfer across panes

| Where it appears | Title | Body | Buttons |
| --- | --- | --- | --- |
| Move or copy one item to the other pane | `Move "{name}" to the other pane` or `Copy "{name}" to the other pane` | `It goes into {destination}.` | Move or Copy, Cancel |
| Move or copy several items to the other pane | `Move {count} items to the other pane` or `Copy {count} items to the other pane` | `They go into {destination}.` | Move or Copy, Cancel |
| The destination folder is gone when confirmed | (toast) | `That folder is gone. Nothing was changed.` | Dismiss |

`{destination}` is the other pane's folder name, or its drive path for a drive root. Nothing changes until Move
or Copy is chosen. Esc or Cancel closes the question without changing anything. After confirmation the transfer
uses the transfer panel, collision sheet, failure wording and Undo from `docs/notes/file-ops-wording.md`.
Dragging from one pane into the other doesn't ask this question; it uses the drag label and, when a name is
taken, the collision sheet from Drag and drop above.
