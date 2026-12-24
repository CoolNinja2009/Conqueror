# M28: sidebar groups and changed lines

Branch: `ui-upgrade` in Conqueror and in Bare. The Conqueror branch needs the Bare branch, because the editor marks
are a new part of `BareEditor`.

## The request

1. All tools (Clean, Downloads, Games and others) are in the sidebar.
2. The user can close and remove each group of the sidebar. Settings brings a removed group back.
3. Each profile has its own sidebar rows and its own sidebar width.
4. The code editor and the preview show the added and changed lines, with a minimap and an overview strip, as VS Code does.
5. All parts operate on Windows and on Linux.

## Sidebar

The start order is: Home, Recent, Pinned, Smart folders, Devices, Tools, Network, Recycle Bin, plugin sections. The user can
move the groups. Home stays at the top and Settings stays at the foot. The user cannot remove these two.

The model is `src/sidebar.c`, which has no Bare code. `src/ui_side.c` draws it, and `src/ui_context.c` has the two menus.

- Each group has the same header with a chevron. A click or Enter collapses or expands the group. The headers and the rows
  move with the same motion.
- The header shows an X when the pointer is on it. The X removes the group, and a toast has Undo.
- The right-click menu has Collapse or Expand, Collapse all, Expand all, Move up, Move down, Hide from sidebar and Sidebar
  settings. The menu of Tools also has a check mark for each tool.
- Each tool is one row. The right-click menu of a row can hide it. The Tools header goes away when no tool is on. A small
  dot shows that the terminal or the disk map is open together with the folder.
- Recent has no header when there are no recent folders.
- The closed groups are one saved text (`side.closed`). It also has the labels of plugin sections. The other
  keys are in `docs/notes/schema.md`.
- `:sidebar` opens the settings. `show`, `hide`, `size`, `collapse`, `expand` and `reset` do one step each.

Settings > Sidebar has one switch for each group and each tool, and the width: Narrow (200), Medium (236), Wide (268) and
Extra wide (300). These are the pixels in Liquid. Normal is 12 pixels less at Medium. A drag of the edge replaces the width. A new selection of a width removes the result of the drag.

## Profiles

| Profile | Width | Tools |
|---|---|---|
| Everyday | Medium | Clean, Downloads |
| Programmer | Wide | Clean, Code editor, Terminal |
| Media fan | Medium | Downloads, Library |
| Creator | Narrow | Video editor, Storage graph, Duplicate files |
| Student or office | Wide | Clean, Downloads, Duplicate files |
| Gamer | Narrow | Clean, Downloads, Games, Storage graph, Seeds |
| Power user | Extra wide | Clean, Downloads, Code editor, Terminal, Storage graph, Disk map, Rules, Seeds, Duplicate files |

Recent is on for Everyday, Programmer, Creator, Student or office and Power user. Network is on for Everyday, Programmer, Media
fan, Student or office and Power user.

Without a profile all tools are on. More than one profile gives the sum of the tools. The width comes from the first
profile in `profile_order`. Pinned, Smart folders, Devices and Recycle Bin do not change with a profile, because they hold
the places of the user. A value that the user set is kept, as for all profile settings.

## Changed lines

`src/ed/edmarks.c` compares the lines of a document with a base and gives a list of marks: added, changed or deleted.

- **Base.** The base is the file in the last commit. A file without a commit uses the text at the time when it was opened.
- **Git.** The file list delivers the results of Git, but the editor hides the list. Thus the editor calls `ui_git_tick` too.
- **Focus.** Bare draws no focus ring around the text while it has the keys, because the ring looked like a mark.
- **Speed.** A worker does the comparison. An edit moves the marks at once, and the worker then corrects them.
- **Bare.** `BareEditor.marks` draws a bar at the line numbers, a tint in the minimap and a block in the overview strip.
- **Preview.** It has the same marks, a narrow minimap and the overview strip.
- **Commands.** Next change (Alt+F5), Previous change (Alt+Shift+F5) and a switch for the marks.

## Approaches that were not used

- One switch "show tools" for all tools: it is simple, but a user cannot remove one tool.
- Marks only against the text at the open: it needs no Git, but the marks go away after a restart.
- A minimap made in Conqueror: Bare has a minimap already, and two would become different.
