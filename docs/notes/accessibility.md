# Accessibility design (milestone 5)

Status: parts 1, 2 and 3 are built (Bare `src/core/a11y.c`, `src/backend/uia_win32.c`,
`src/backend/contrast_win32.c`, `tests/test_a11y.c`; every Conqueror screen and Conqueror Player). Part 3 added the
high-contrast colours, the focus ring, Tab that stays inside a dialog, and setting a slider's value. The scripted
keyboard pass is in `docs/notes/m5-a11y-keyboard-pass.md`. The automated FastPass checks pass on every screen (see
"Checks"). The first Narrator run is done, and its two findings are fixed. A Narrator check of the fixes and a
real contrast theme are still open (the task list, "Accessibility, part 3").

Rows not declared: a list or table whose items come from `bare_visible` in the box that has the role, with `.index`
and `.count` on each item, has `virt` set. Its ItemContainer hands out a placeholder for a position not declared
(its list's id and the position; offscreen, no name, VirtualizedItem and ScrollItem only). Realize or
ScrollIntoView queues `bare_ctx_a11y_show_item`, which scrolls the box so that position is declared in the next
frame; it finds which run element holds which items from one that is declared, so a row of four tiles works.
From then on the placeholder answers as the declared item. Finding by name or selection only sees declared items.

How Conqueror becomes usable with Narrator, keyboard only and high contrast. The UI Automation work goes into Bare,
because the spec asks for "accessible virtual lists" as a general Bare capability; Conqueror only supplies names,
roles and states.

## Bare: what an app declares

Bare is immediate mode: every frame redeclares the tree, and each element has a stable `BareId`. Two new optional
`BareBox` fields, 0 meaning "none" as with every Bare option:

- `.a11y`, a `BareA11y`, whose `.role` is a `BareRole` (button, text, edit, check box, list, list item, table, row, cell, tab list, tab, menu, menu
  item, tool bar, status bar, group, dialog, progress bar, slider, image, link, tree, tree item).
- `.label`: the accessible name, copied into the frame arena like text.

and a small state set (`.selected`, `.checked`, `.expanded`, `.disabled`) that only matters when a role is set.

Bare's widgets fill these themselves: `bare_button` is a button named by its text, `bare_text_field` an edit with its
placeholder as the name when there's no label, `bare_list_item` a list item with its selected state, a scroll box
that holds a `bare_visible` run a list whose item count is the run's total. An element with no role is not exposed,
but its text becomes part of the name of the nearest ancestor that has a role and no label.

## Bare: the provider

- After layout each frame, Bare builds a snapshot of the elements that have a role: id, parent, role, name, screen
  rectangle, states, value. It costs nothing when no client is listening (`UiaClientsAreListening` false and no
  `WM_GETOBJECT` seen): the snapshot isn't built.
- The Win32 backend subclasses the window and answers `WM_GETOBJECT` with `UiaRootObjectId` through
  `UiaReturnRawElementProvider`. Provider objects are C COM objects (vtables by hand; Bare stays C11): one root
  (`IRawElementProviderSimple`, `IRawElementProviderFragmentRoot`) and one fragment per `BareId`, cached, which look
  their element up in the newest snapshot and return `UIA_E_ELEMENTNOTAVAILABLE` once it is gone. Runtime IDs come
  from the `BareId`, so an element keeps its identity across frames.
- Patterns: Invoke (buttons, menu items, links), Value (edits: read and set), Text (edits: below), Toggle (check
  boxes), SelectionItem and Selection (list items, tabs; a tab list reports that a selection is required),
  ExpandCollapse (menus, tree items), ScrollItem (scrolls the element into view), Grid and Table (lists with
  columns), RangeValue (sliders, progress).
- Text pattern (edits): a screen reader reads a field by character, word and line, and reads the caret and the
  selection as a range. The node of a focused field has `caret` and `anchor` (byte offsets into its value; -1 when
  it has no focus or is a password), and a moved caret raises TextSelectionChanged. A range keeps UTF-16 offsets
  and reads the text again on each call. `Select` on a range queues `bare_ctx_a11y_select_text`, which moves the
  field's selection next frame. Bare has no glyph positions here, so a range with text is bounded by the field's
  box. Actions don't run inside the UIA call: they
  are queued and the element sees them on its next declaration as a click, a toggle or a text change, the same path
  keyboard activation takes.
- Events, from the difference between this snapshot and the last: focus changed, selection changed, property
  changed (name, value, toggle, expand), structure changed for a list whose items changed. `bare_announce(text,
  important)` raises a UIA notification for toasts and progress, which Narrator reads without moving focus.
- Virtual lists: only declared rows exist as elements; the list reports the full count (Grid row count, and
  `ItemContainerPattern` plus `VirtualizedItemPattern` so Narrator can ask for a row that isn't declared, which Bare
  answers by scrolling it into view and declaring it next frame).
- Hit testing (`ElementProviderFromPoint`) and `GetFocus` read the snapshot.
- High contrast: `bare_system_contrast` reads `SPI_GETHIGHCONTRAST` and the system colours (`GetSysColor`).
  Conqueror draws both appearances flat and opaque from them (no glass in high contrast; the saved appearance does
  not change). A selected row is a mix of the window and highlight colours that keeps 7:1 for the text, with a
  highlight border. The focus ring (`bare_set_focus_ring`) is the text colour and always shows in high contrast; at
  other times it is the accent colour and shows for the keyboard only.

## Conqueror: what it supplies

- Names for icon-only buttons (Back, Forward, Up, Refresh, view switches, sidebar toggles, the player's controls).
- The file list as a list (or a table in Details) of rows named by file name, with type, size and date as the
  cells' values, and the selection state; the address bar as an edit; tabs as a tab list; menus and the palette as
  menus; the transfer panel's jobs as progress bars with their text; sheets and prompts as dialogs.
- Announcements: selection counts after a range selection, toasts, a finished or failed transfer, search results.

## Checks

Accessibility Insights for Windows (FastPass) on every screen in both appearances, Narrator walk-throughs from
`docs/notes/m5-manual-test.md`, and an automated test in Bare that builds a tree, queries it through the UIA client
API in the same process and checks names, roles, patterns and focus events.

FastPass, automated checks, 2026-12-17: Axe.Windows 2.4.2 (`AxeWindowsCLI`, the rule engine of FastPass), one
scan for each screen, with 0 errors on each: the main window (Normal light and dark, Liquid), the home view,
Settings, the command palette, the thumbnail view, a search, split view, the Compress and Rename sheets, an open
archive, Clear history (Normal and Liquid), and Conqueror Player. The first scans found three faults, which are
fixed: the tab lists didn't report "selection required", the edits had no Text pattern, and the six "Clear"
buttons of Clear history had the same name (each now reads "Clear <list>"). FastPass's Tab stops step is the
keyboard pass.

Narrator, 2026-12-17 (Release build, Liquid, a fresh state, the media fixture; real keys; the words are from
Narrator's speech recap):

- Command palette: "Command palette window, Command or place, edit, Esc", the typed characters, then each result
  ("Downloads, 1 of 9, selected").
- Search: "Search Conqueror-media-fixture, edit", and the typed characters.
- Settings: "Settings sections tab, Appearance tab item, 1 of 7, selected", then "Layout tab item, 2 of 7".
- File list: "Enter Table Conqueror-media-fixture, 15 by 4, nested, selected, read-only, Folder, size 54 KB,
  modified 17-12-2026 12:16 AM, 1 of 15", then each row the same way.
- Rename (F2 with two items): "Rename items window, New name (# for a number), edit, Rename 2 items". Esc goes back
  to the table and its row.

Findings, fixed on 2026-12-17 (checked through UI Automation and Axe.Windows; not yet with Narrator):

1. Each file row said "read-only": the row's details were a Value pattern that can't be set. Now an item (list
   item, row, tree item) has no Value pattern, and its details come first in its item status (Bare
   `uia_win32.c`). Fields and combo boxes keep the Value pattern.
2. Conqueror Player: Tab didn't reach the controls, and under 560 pixels wide the window hid Volume. Now the
   buttons, the menu rows, Position and Volume take the focus (`src/play/ui.c` `ui_wants_key`), and the Audio
   track menu has Mute and Volume in a narrow window. With keys posted to a test Player: Tab walked every control,
   Enter on Audio track opened the menu on Mute, and Left twice on Volume gave 98 from 100.

For the next run: Narrator keeps the release of Alt from its own commands (Narrator+Alt+X for the recap) when the
keys are sent by SendInput. Windows then holds Alt down, and later keys become Alt+Tab or Alt+letter. Release
the modifiers after each Narrator command. The test helpers are not in the repository.
