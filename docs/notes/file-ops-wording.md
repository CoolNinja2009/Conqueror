# File operation wording

Use these strings in Normal and Liquid. Replace `{name}`, `{source}`, `{destination}`, `{count}`, `{done}`, `{failed}`, and `{skipped}` with the displayed value. Quote item names in messages. Use the singular row for one item and the plural row for more than one. Show **Undo** only when a verified inverse is available; hide it after a canceled or failed operation unless specific completed items can be reversed safely. The transfer panel lists each completed, failed, skipped, and canceled item by name. Treat CON, PRN, AUX, NUL, COM1–COM9, and LPT1–LPT9 as reserved names, including when followed by an extension.

The rules for all areas are in `docs/notes/product-voice.md`.

| Where it appears | Title | Body | Buttons |
| --- | --- | --- | --- |
| New folder, name field | New folder | Enter a name in `{destination}`. | Create, Cancel |
| New folder, empty name | Name required | Enter a folder name. | Keep editing |
| New folder or Rename, forbidden character | Name not allowed | Names can't contain \ / : * ? " < > &#124;. Choose another name. | Keep editing |
| New folder or Rename, reserved name | Name not allowed | `{name}` is reserved by Windows. Choose another name. | Keep editing |
| New folder or Rename, period or trailing space | Name not allowed | Use a name other than `.` or `..`, and remove any space or period at the end. | Keep editing |
| New folder, name taken | Folder already exists | A folder named `{name}` is already here. Choose another name. | Keep editing |
| New folder, success toast | Folder created | Created `{name}`. | Undo, Dismiss |
| Rename, name field | Rename | Enter a new name for `{name}`. | Save, Cancel |
| Rename, empty name | Name required | Enter a new name. | Keep editing |
| Rename, name taken | Name already in use | An item named `{name}` is already here. Choose another name. | Keep editing |
| Rename, extension changed | Change file extension? | Changing the extension may make `{name}` harder to open. | Change, Keep editing |
| Rename, file open elsewhere | File in use | Close `{name}` in the other app, then try again. | Retry, Cancel |
| Rename, success toast | Item renamed | Renamed to `{name}`. | Undo, Dismiss |
| Bulk rename, preview | Rename {count} items | Check the old and new names before you rename. | Rename, Cancel |
| Bulk rename, duplicate proposed names | Names already in use | Two or more items would have the same name. Change the proposed names. | Keep editing |
| Bulk rename, success toast | Items renamed | Renamed {count} items. | Undo, Dismiss |
| Recycle confirmation, one file | Move to Recycle Bin? | Move `{name}` to the Recycle Bin? | Move, Cancel |
| Recycle confirmation, one folder | Move folder to Recycle Bin? | Move `{name}` and its contents to the Recycle Bin? | Move, Cancel |
| Recycle confirmation, many items | Move {count} items to Recycle Bin? | Move the selected items to the Recycle Bin? | Move, Cancel |
| Recycle Bin size limit | Recycle Bin unavailable for this item | `{name}` is too large for the Recycle Bin. Delete it permanently or cancel. | Delete permanently, Cancel |
| Recycle success toast, one item | Moved to Recycle Bin | Moved `{name}` to the Recycle Bin. | Undo, Dismiss |
| Recycle success toast, many items | Moved to Recycle Bin | Moved {count} items to the Recycle Bin. | Undo, Dismiss |
| Permanent delete confirmation, one file | Delete permanently? | Delete `{name}`? This can't be undone. | Delete permanently, Cancel |
| Permanent delete confirmation, one folder | Delete folder permanently? | Delete `{name}` and its contents? This can't be undone. | Delete permanently, Cancel |
| Permanent delete confirmation, many items | Delete {count} items permanently? | Delete the selected items? This can't be undone. Review their names before continuing. | Delete permanently, Cancel |
| Permanent delete success toast, one item | Item deleted | Permanently deleted `{name}`. | Dismiss |
| Permanent delete success toast, many items | Items deleted | Permanently deleted {count} items. | Dismiss |
| Delete to the Recycle Bin, some items deleted permanently | Items deleted | Moved to the Recycle Bin: {binned}. Permanently deleted: {count}. | Undo, Dismiss |
| Copy, destination review | Copy {count} items | From `{source}` to `{destination}`. | Copy, Cancel |
| Move, destination review | Move {count} items | From `{source}` to `{destination}`. | Move, Cancel |
| Add to new folder, name field | Add to new folder | Create a folder in `{destination}` and move {count} items into it. Enter a name. | Create and move, Cancel |
| Add to new folder, multiple parents | Choose a destination | These items come from different folders. Choose where to create the new folder. | Choose folder, Cancel |
| Add to new folder, folder within itself | Can't move this folder | Choose a destination outside `{name}`. | Choose folder, Cancel |
| Add to new folder, success toast | Folder created | Moved {count} items into `{name}`. | Undo, Dismiss |
| Copy or move, collision | Name already in use | `{destination}` already contains `{name}`. Choose what to do with this item. | Replace, Skip, Keep both, Cancel |
| Copy or move, collision scope | Apply to remaining conflicts? | Use this choice for the remaining name conflicts in this job? Review the affected names first. | Apply to all, This item only, Cancel |
| Copy, success toast, one item | Copy complete | Copied `{name}` to `{destination}`. | Undo, Dismiss |
| Copy, success toast, many items | Copy complete | Copied {count} items to `{destination}`. | Undo, Dismiss |
| Move, success toast, one item | Move complete | Moved `{name}` to `{destination}`. | Undo, Dismiss |
| Move, success toast, many items | Move complete | Moved {count} items to `{destination}`. | Undo, Dismiss |
| Operation canceled, no changes | Operation canceled | No items were changed. | Dismiss |
| Operation canceled, partial changes | Operation canceled | {done} items completed before cancellation. Review the transfer panel. | View details, Dismiss |
| Transfer panel, partial failure | Some items need attention | {done} completed, {failed} failed, and {skipped} skipped. Review each item before retrying. | View details, Dismiss |
| Transfer panel, full disk | Not enough space | Free space on `{destination}`, then retry the failed items. Completed items are listed here. | Retry failed, Dismiss |
| Transfer panel, locked item | File in use | Close `{name}` in the other app, then retry this item. | Retry, Skip |
| Transfer panel, access denied | Access denied | You don't have permission to change `{name}`. Request access or choose another location. | Retry, Skip |
| Transfer panel, read-only drive | Drive is read-only | Choose a writable destination or change the drive's write protection. | Choose destination, Cancel |
| Transfer panel, offline drive or share | Location unavailable | Reconnect `{destination}` or choose another location, then retry the failed items. | Retry, Choose destination, Cancel |
| Transfer panel, path too long | Path too long | Shorten the name or choose a folder closer to the drive root, then retry `{name}`. | Retry, Skip |
| Transfer panel, missing selected item | Item no longer available | `{name}` changed or was removed. Refresh the folder and select it again. | Refresh, Cancel |
| Undo, changed item or collision | Can't undo yet | `{name}` has changed or its original name is in use. Review the conflict before restoring it. | Review conflict, Cancel |
| Undo, partial success | Some items could not be restored | Restored {done} of {count} items. Skipped {failed} that changed since or couldn't be renamed. | View details, Dismiss |
| Undo, success toast | Change undone | Restored {count} items. | Dismiss |
| Undo, unavailable | Undo unavailable | The completed change can no longer be safely reversed. Review the items before making another change. | View details, Dismiss |
| Undo of a delete, one item | Change undone | Restored `{name}` from the Recycle Bin. | Dismiss |
| Undo of a delete, many items | Change undone | Restored {count} items from the Recycle Bin. | Dismiss |
| Undo of a delete, partial | Change undone | Restored {done} of {count} items. Left in the Recycle Bin: {failed} that changed since or whose names are taken. | Dismiss |
| Undo of a delete, names taken | Nothing restored | Nothing was restored because the original names are taken. | Dismiss |
| Undo of a delete, not in the bin | Nothing restored | Nothing was restored. The items are no longer in the Recycle Bin. | Dismiss |

### The detailed transfer view

| Place | Text |
|---|---|
| Panel, line | `{percent}% · About {n} min left` |
| Time left | `A few seconds left` · `About {n} seconds left` (5 to 55, in steps of 5) · `About {n} min left` · `About {n} h {n} min left` · `More than a day left` |
| Time left, not known | `Working out the time left` (at the start) · `The time left isn't known yet` · `Stopping` |
| End | `Done at about {time}` (from 1 minute) |
| Graph | `Speed` · `Average {speed}` · under the mouse: `{speed} at {time}` |
| Figures | `Speed now` · `Highest speed` · `Copied` · `Files` · `Selected items` · `Time so far`. After the end: `Average speed` and `Time taken`. `Selected items` is `{n} of {n}`, and only `{n}` for a copy that is ready at once |
| Files | `Copying now` |
| The shell engine does all of it | `Windows does this, so the speed isn't known.` |
| The shell engine does the rest | `Windows copies the other items, so their speed isn't known.` |
| A file failed | `Couldn't copy {name}` · `Couldn't copy {name} and {n} more` |
| Report, files inside a folder | `Copied "{name}", but {n} items inside it weren't:` |
| After the end, the shell engine did the rest | `Windows copied the other items, so their speed isn't known.` |
| Stop inside a folder | `Stopped. Only a part of "{name}" was copied.` · `Stopped. {n} of {n} items were copied, {n} of them only in part.` |
| Stop after a failure, report | `{n} items couldn't be copied before you stopped:` |
| Command, nothing runs | `Nothing is being copied or moved.` |

For one selected item, show its name rather than a count in the destination review. A toast with **Undo** is shown only after the operation and its inverse have been verified; otherwise omit **Undo** and keep **Dismiss**. For permanent deletion, show the affected item names in the confirmation list, including for a folder and a multiple-item selection. Choosing **Delete permanently** after the Recycle Bin size warning opens the matching permanent delete confirmation.
