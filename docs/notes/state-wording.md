# Saved state wording and manual test

Use these strings in Liquid and Normal. Replace `{path}` with the displayed path. Clear actions affect Conqueror's per-user state only. Do not describe a cache clear as clearing pins, saved views, or watch history.

The rules for all areas are in `docs/notes/product-voice.md`.

## Exact wording

| Where | Title or label | Body or help text | Buttons |
| --- | --- | --- | --- |
| Startup preference | Restore previous session | Reopen your tabs and their locations when Conqueror starts. | On, Off |
| Save view menu | Save view for | Choose where to use this folder's view, sorting, grouping, columns, widths, and density. | This folder, This folder and subfolders, All folders, Cancel |
| Save view scope | This folder | Use this view only in the current folder. | — |
| Save view scope | This folder and subfolders | Use this view here and in folders below it, unless a folder has its own saved view. | — |
| Save view scope | All folders | Use this view as the default for folders without a more specific saved view. | — |
| Folder view menu | Use inherited view | Remove this folder's saved view and use the nearest parent or all-folders view. | Use inherited view, Cancel |
| Folder context menu | Pin to sidebar | Keep this folder in the sidebar for quick access. | Pin to sidebar |
| Pinned folder context menu | Unpin from sidebar | Remove this shortcut from the sidebar. The folder stays where it is. | Unpin from sidebar |
| Pinned folder context menu | Replace… | Put a different folder in the place of this shortcut. The folders stay where they are. | Replace… |
| Pin replace success toast | Folder replaced | Replaced `{old}` with `{new}` in the sidebar. | Dismiss |
| Pin success toast | Folder pinned | Added `{path}` to the sidebar. | Dismiss |
| Unpin success toast | Folder unpinned | Removed `{path}` from the sidebar. The folder wasn't changed. | Dismiss |
| Damaged settings notice, shown once | Settings were reset | Couldn't read your saved settings, so Conqueror started new ones. Your files weren't changed, and the old settings file is kept as {file}. | Open settings, Dismiss |
| Restored tab with a missing folder | Folder not found | This tab's folder, `{path}`, is no longer available. Check the path or choose another folder. Your other tabs remain open. | Retry, Choose folder, Close tab |

### Clear controls

Each Clear button opens the confirmation shown below. After completion, show the success text as a toast. Cancel makes no change.

| Control | Help text, including what is kept | Confirmation title and body | Buttons | Success text |
| --- | --- | --- | --- | --- |
| Clear recent locations | Removes recent locations but keeps pinned folders. | **Clear recent locations?** Removes all recent locations. Pinned folders and open tabs stay. | Clear, Cancel | Recent locations cleared. |
| Clear searches | Removes recent searches but keeps pinned searches. | **Clear searches?** Removes all recent searches. Pinned searches stay. | Clear, Cancel | Searches cleared. |
| Clear closed tabs | Removes the Ctrl+Shift+T list but keeps open tabs. | **Clear closed tabs?** Removes the closed-tab list, so you can't reopen those tabs. Open tabs stay. | Clear, Cancel | Closed tabs cleared. |
| Clear command history | Removes all entered commands. Your folders and tabs stay. | **Clear command history?** Removes all entered commands. Your folders and tabs stay. | Clear, Cancel | Command history cleared. |
| Clear playback history | Removes video positions and watched status but keeps video files. | **Clear playback history?** Removes saved positions and watched status. Video files and thumbnails stay. | Clear, Cancel | Playback history cleared. |
| Clear thumbnails | Removes saved video lengths and posters but keeps playback history. | **Clear thumbnails?** Removes saved video lengths and posters. They're read again when shown. | Clear, Cancel | Thumbnails cleared. |
| Clear document text | Removes the text kept for searches inside documents but keeps the documents. | **Clear document text?** Removes the text kept from your documents. It's read again when you search. | Clear, Cancel | Document text cleared. |

## Manual test for S2 to S4

Run this after S2, S3, and S4 are implemented. Use a disposable Windows test account. Keep its fixture and state database under `%TEMP%`; do not point `CONQUEROR_STATE_DIR` at a personal state folder. Repeat the checks in Liquid and Normal with a fresh state directory for each run. Record the appearance, result, and any mismatch.

1. In the test account, create a fresh `%TEMP%\Conqueror-state-test` directory. Set `CONQUEROR_STATE_DIR` to it in the shell that launches Conqueror. Run `tools\make_fixture.ps1 -Path <a fresh folder under %TEMP%> -Count 50 -Variety`. Expected: the fixture and state are separate from personal folders and settings.
2. Before launching, redirect this test account's Downloads known folder to an empty folder inside the fixture using Windows' Downloads **Properties > Location** control. Expected: Home's Downloads tile opens that fixture folder. Do not redirect a personal account's Downloads.
3. Start Conqueror. Set the appearance, theme, contrast, motion, clear-glass, hidden-items, preview, and sidebar choices to values that differ from their defaults. Resize a details column. Close and restart. Expected: each choice and column width returns in both appearances.
4. Pin two fixture folders from their folder context menus. Reorder them in the sidebar, close and restart. Expected: both pins return in the chosen order. Known folders remain available until the user changes the list.
5. Unpin one fixture folder. Expected: its sidebar shortcut disappears, while the folder and its contents remain intact. Restart and confirm it stays unpinned.
6. Turn **Restore previous session** off. Open two fixture tabs, close and restart. Expected: the previous tabs are not reopened. Turn the preference on for the remaining session checks.
7. Open the fixture's `Nested` folder in one tab and `Folder A` in another. In `Nested`, go to `Deeper`, focus an item, scroll, and use Back. Close and restart. Expected: the tabs, active location, navigation history, focused item, and scroll position return. Forward and Back still work.
8. Close one fixture tab with Ctrl+W, close the app, restart, and press Ctrl+Shift+T. Expected: the closed tab reopens with its location and history.
9. Open two fixture folders in separate tabs and close the app. Rename one of those fixture folders outside Conqueror, then restart. Expected: its restored tab shows **Folder not found** with Retry and Choose folder. The other tab opens normally. Restore the fixture name afterward.
10. Set an **All folders** view with Group by None, a distinct sort order, visible columns, column widths, density, and view mode. Open two unrelated fixture folders and restart. Expected: both use that view and Group by None remains selected.
11. In `Nested`, save a different view for **This folder and subfolders**. Open `Nested\Deeper` and a sibling such as `Folder A`. Expected: `Deeper` inherits the subtree view; `Folder A` uses the all-folders view.
12. In `Nested\Deeper`, save a third view for **This folder**. Close and reopen it, then restart. Expected: its exact-folder view wins over the `Nested` subtree view. `Nested` itself still uses its subtree view.
13. In `Nested\Deeper`, choose **Use inherited view**. Expected: it immediately takes the `Nested` subtree view. Restart and confirm the exact-folder override does not return.
14. Open the test account's redirected Downloads folder from Home. Save a distinctive **This folder** view: Group by None, an unusual column width and order, and a distinct sort. Open the same folder by typing its full drive path, then close and restart with that tab restored. Expected: all three routes show the same saved view.
15. Change the Downloads view through its full drive path, save it again for **This folder**, and return through Home. Expected: Home shows the updated view. No duplicate view is created for a different route to the same folder.
16. Close Conqueror cleanly. Launch it once more and confirm the last saved settings, pins, tab state, and view scopes remain. Expected: no preference or view silently reverts.
