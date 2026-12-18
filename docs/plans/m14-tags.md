# Milestone 14: tags, color labels, smart folders and the folder filter

This plan is for the TASKS.md item "Tags and color labels by file ID, the `tag:` filter, smart folders in the
sidebar, filter-in-folder and column quick filters."

The default file manager task is before this task in the list. It needs `docs/notes/default-fm.md` from gemini
first, and that note is not in the repository yet. Thus claude does this task first.

## 1. Decisions

- One core module, `src/tags.c`, keeps the tags, the color labels and the smart folders. It keeps all rows in
  memory and writes each change on the writer thread of the database, as `src/watch.c` does. The file list can
  ask for each row in each frame, and the search worker can ask from its thread.
- One UI module, `src/ui_tags.c`, runs the commands, draws the smart folders in the sidebar, draws the filter
  bar of a tab and gives the choices of the column quick filters.
- All actions are commands in `src/ui_commands.c`. The context menu, the sidebar, the column menus and the
  keys run these commands. There is no second code path.

## 2. Identity of a file

A row has the volume serial number and the file ID of the item, and its full path (lower case).

1. The file list finds a row by the volume and the file ID first.
2. If there is no row with that ID, it finds a row by the path.
3. When the ID finds a row with a different path, the item was renamed or moved on its volume. The row takes
   the new path.
4. When the path finds a row with a different ID, a program saved the file through a new file (many editors do
   this). The row takes the new ID. The tags stay with the file.
5. Search results have no file ID. They find a row by the path only.

Folders can have tags and labels too. A move to a different volume does not keep the tags (the file gets a new
ID and a new path).

## 3. Data

Migration 14 adds two tables.

| Table | Columns |
|---|---|
| `file_tags` | `id`, `volume_id` (hex, or NULL), `file_id` (or NULL), `norm_path`, `label` (0 to 7), `tags` (text), `updated_at` |
| `smart_folders` | `name` (no case), `folder` (`''` is all the search folders, as on Home), `query`, `created_at` |

`tags` is the list of tags, with `;` between them, in the first spelling that the user typed. A compare of two
tags ignores the case. A tag cannot have `;` or `,` in it. A row with no label and no tags is deleted.

The labels are Red, Orange, Yellow, Green, Blue, Purple and Gray.

## 4. Search terms

| Term | Matches |
|---|---|
| `tag:work` | items with the tag "work" |
| `tag:` | items with one or more tags |
| `label:red` | items with the red label |
| `label:` | items with a label |

A `-` before the term excludes the items. The terms work in a search (the search box), in the folder filter and
in smart folders. Items in remote folders have no tags. goz does not know tags, so the query that goz gets does
not have these terms, and `query_match` decides.

## 5. Folder filter

The folder filter is a bar above the list of a tab. It filters the items that the tab shows now, in place. It
does not search the subfolders. It uses the same terms as search.

- Ctrl+I, the `:filter` command and the column quick filters open the bar.
- With the setting "Typing filters the folder" on, a letter typed in the list opens the bar with that letter.
  The setting is off at first, so typing selects the first match, as in Explorer.
- Esc in the bar, or the X of the bar, removes the filter and closes the bar. A different folder in the tab also
  removes the filter.

## 6. Column quick filters

In Details, the headers of Date modified, Type, Size and Tags have a filter button. The button shows when the
pointer is on the header, or when the column has a term in the filter. The button opens a menu of choices. A
choice puts its term in the filter text, in place of a term with the same key. A choice that is in the filter
already comes out of the filter.

| Column | Choices |
|---|---|
| Date modified | Today, Yesterday, Last 7 days, Last 30 days, Last year, Earlier |
| Type | Folders, Files, and the ten most frequent extensions in the list |
| Size | Empty, Tiny, Small, Medium, Large, Huge |
| Tags | Any label, the seven labels, Any tag, and the most frequent tags |

## 7. Show

- A label shows as a colored dot after the name, in every view.
- The Tags column (Details) shows the tags of each item. It shows when the store has one or more rows. The
  setting "Tags column" can hide it.

## 8. Commands

| Command | Action |
|---|---|
| `:tag NAMES [ITEMS]` | Adds the tags (with commas between them) to the items, or to the selection. Rules can run it. |
| `:untag NAMES [ITEMS]` | Removes the tags. `all` removes all the tags. Rules can run it. |
| `:label COLOR [ITEMS]` | Sets the color label. `none` removes it. Rules can run it. |
| `:filter [TEXT]` | Sets the folder filter. With no text, it opens the bar. |
| `:smart save NAME` | Saves the search of the tab as a smart folder in the sidebar. |
| `:smart open NAME` | Opens the folder of the smart folder and runs its search again. |
| `:smart remove NAME` | Removes the smart folder. |

The context menu of the selection has a row of label dots and "Tags...". "Tags..." puts `:tag ` in the address
bar. The context menu of the folder has "Save search as smart folder..." while the search box has text.

## 9. Not in this task

- A copy of the tags to the Windows property system (System.Keywords). The spec says "optionally".
- Tags that follow a move to a different volume.
