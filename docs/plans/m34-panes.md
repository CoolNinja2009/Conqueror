# Milestone 34: tabs that become panes

The user drags a tab to an edge of the file area, and the tab becomes a pane there. The window holds up to four panes.
Each pane has its own tabs. Cajonera is the reference for the interaction. The code is our own.

## The model (`src/panes.c`, no UI code)

- `PaneLayout` is a binary tree of splits. A leaf is a pane. A split has a direction (beside or below), two children and the share
  of the first child.
- A pane has a number from 0 to 3. The number stays the same while the pane is open, so the element IDs and the arrays of the UI stay
  correct. When only one pane stays, it gets the number 0.
- A layout of zeros is one pane with the number 0.
- The model makes the rectangles, finds the edges between panes, finds the drop place under a pointer, splits, closes, and writes
  and reads the layout as a short text: `r500(0,d500(1,2))`. `r` is beside, `d` is below, and the number is the share in thousandths.
- `tests/test_panes.c` tests it.

## The tabs

- All tabs stay in the one list `app.tabs`. `Tab.pane` tells the pane. So code that goes through all tabs stays correct.
- `app.active` is the tab on the screen in the pane with the focus. `app.pane_open[p]` is the tab on the screen of pane `p`.
- Use `app_activate(i)` to show a tab. Do not write `app.active` directly.
- The limit of 24 tabs is for all panes together.

## The behaviour

1. Drag a tab to an edge of a pane. The edge part is a quarter of the pane. A tinted area shows the place before the drop.
2. With two or more panes, the outer 18 pixels of the file area are the edge of all panes together.
3. A drop on the tab bar of a pane, or in the middle of another pane, puts the tab into that pane.
4. A drop in the middle of its own pane opens a new window, as before. A drop outside the window also does this.
5. Ctrl during the drop makes a copy of the tab, with its history.
6. A window with one tab keeps the tab and makes a copy in the new pane. Else the drag can do nothing.
7. A pane closes when its last tab closes, and its neighbour takes the space.
8. A place that gives a pane less than 200 by 140 pixels is not offered.
9. A drag of an edge changes the share. A double-click gives both sides the same size.

With one pane, the tabs are in the title bar. With more panes, each pane has its tab bar, and the title bar shows a small map of
the panes. A click on the map goes to a pane. A tool (Clean, Disks) and the editors still use the whole area. Then the title bar
shows the tabs of the pane with the focus. Tree stays in its pane. Only one Tree can be open at a time.

## The other pane

"The other pane" is the pane that had the focus before this one. When it closed, it is the next pane in reading order. The copy and move
commands show the folder and ask before they start.

## Commands

| Command | Key | Job |
|---|---|---|
| `:split` | Ctrl+\ | One pane: opens a second pane at the right. More panes: all tabs go into the pane with the focus |
| `:split right`, `left`, `down`, `up` | Alt+Shift+arrow | A new pane at that side, with a copy of the tab |
| `:pane next` | F6 (also the sidebar) | The next pane |
| `:pane other` | | The pane that had the focus before |
| `:pane close` | Ctrl+Shift+W | Closes the pane. Ctrl+Shift+T opens its tabs again |
| `:pane tab` | | Moves the tab to the other pane |
| | Alt+1 to Alt+4 | Goes to a pane, in reading order |

Ctrl+\ keeps its job in the code editor while the editor has the keys. Ctrl+W, Ctrl+Tab and Ctrl+1 to Ctrl+9 work in the pane with
the focus.

## Saved state (migration 21)

- `session_tabs.pane` is the pane of a tab. `active` is 1 for the open tab of a pane and 2 for the one with the focus. The table
  `session_layout` has the layout. The job that writes the tabs also writes it.
- `workspaces.panes` is the layout and `workspace_tabs.pane` and `is_open` belong to each tab.
- A workspace of an older version has `split` and a tab at the position -1. It opens as two panes beside each other.
- A damaged layout never loses a tab: the tab goes to the first pane.

## Steps

1. The model and its test.
2. The app uses the layout in place of `split` and `pane2`. All panes have a tab bar.
3. The drops of tabs, the edges, the commands.
4. The saved state.
5. Hidden UI tests (`tests/bare/panes_*.test`), captures, documents.
