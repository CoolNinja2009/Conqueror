# Milestone 14: folder compare and sync, duplicates, disk map

This plan is for the task list item "Folder compare and sync with a preview, through the transfer engine and undo;
the duplicate finder; the disk space map on the folder-size scanner."

## 1. Decisions

- Three core modules do the work without a window: `src/compare.c` (two folder trees), `src/dupes.c` (files with
  the same content) and `src/diskmap.c` (the layout of the map). They use the `plat_*` interface only. A worker
  thread of the UI calls them.
- One UI module, `src/ui_tools.c`, shows a tool view in place of the folder view of one tab. The tab keeps its
  folder. A tab can show one tool at a time. The Close button or Esc gives the folder view back. A change of the
  folder of the tab also closes the tool.
- The commands are `:compare [folder]`, `:duplicates [folder]` and `:diskmap [folder]`. `:compare` with split view
  on and no folder compares the two panes. Without a folder, `:duplicates` and `:diskmap` use the folder of the tab.
- A sync never overwrites a file. It first moves each file that it replaces or deletes to the Recycle Bin
  (`ops_delete`). Then it copies through `ops_transfer` with `OPS_SKIP`, so a file that is still there stays. One
  Ctrl+Z undoes all of the sync: the copies go to the Recycle Bin, then the old files come back
  (`plat_recycle_restore`). Undo leaves alone an item that changed after the sync (the file ID is different).
- The duplicate finder deletes to the Recycle Bin only, with the same undo as a delete.
- The disk map uses the folder-size scanner (`dirsize_scan`) and the totals of the size cache (`sizes_get_path`).

## 2. Compare

Each relative path gets one row. A folder that is on one side only is one row (its items copy with it).

| State | Meaning |
|---|---|
| Same | Same size and the same time (2 s tolerance, for FAT disks). With "Compare content", the same bytes. |
| Left only, Right only | The item is on one side only. |
| Left newer, Right newer | The sizes or the times are different, and one time is later. |
| Different | Same time, different size, or different bytes ("Compare content"). |
| Type | A file on one side and a folder on the other side. |

Each row has an action: none, copy to the right, copy to the left, delete on the right, delete on the left. The
direction sets the first actions:

| Direction | Actions |
|---|---|
| Update right | New and newer items of the left go to the right. Nothing is deleted. |
| Mirror right | The right becomes the same as the left. Items that are on the right only go to the Recycle Bin. |
| Two ways | New and newer items go to the other side. "Different" and "Type" rows get no action. |
| Update left, Mirror left | The same as above, to the left. |

The user can change the action of each row before the sync. The sheet shows the totals before Sync starts.

## 3. Duplicates

1. List all files under the folder (links and junctions are not followed). Files of 0 bytes are not shown.
2. Group the files by size. A size with one file is not a duplicate.
3. Read the first 64 KiB of each file of a group, and group again by a hash.
4. Read each file to the end, and group again by a hash of all the bytes.
5. Compare the bytes of each file with the first file of its group. Only equal files stay in the group.

The view shows the groups, the largest waste first. The first selection keeps the oldest file of each group.

## 4. Disk map

The map shows the items of one folder as rectangles (a squarified treemap). The area is the size. A folder gets
its size from the size cache, or from a scan of its own. A click on a folder shows the map of that folder. Up goes
back. A double click opens the folder in the tab.

## 5. Not in this task

- Compare of remote folders and archives (local folders only).
- A sync that runs again on a schedule (rules can run `:compare` later).
