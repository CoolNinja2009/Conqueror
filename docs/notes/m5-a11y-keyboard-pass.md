# Milestone 5: keyboard-only pass

Date: 2026-12-16. Build: Conqueror MSVC Release (`build-claude`) with the Bare changes of "Accessibility, part 3".
Windows 11 Pro 10.0.26300, 120 Hz display.

## Method

`tools\a11y_keys.ps1` runs each case as a new start of Conqueror with a new state folder in `%TEMP%`, scripted keys
(`BARE_EVENTS`) and one capture (`BARE_CAPTURE`). The fixture comes from `tools\make_fixture.ps1 -Count 20`. Each
"a" case stops before Esc, so that the capture shows what opened. The "b" case adds Esc, so that the capture shows
that it closed. The contrast presets come from `BARE_CONTRAST`. A real Windows contrast theme was not used.

Matrix: Normal and Liquid, each with `BARE_CONTRAST=off`, `aquatic` and `desert`. That is six runs.

## Cases

| Case | Keys | Expected result |
|------|------|-----------------|
| 1 | Tab, Tab, Tab, Shift+Tab | The ring is on a control of the chrome (the Up button). |
| 2 | Down, Down, End, Home, Shift+Down | The first two rows are selected and visible. |
| 3 | Home, Enter, Alt+Left, Alt+Right, Alt+Up, Backspace | The address shows the first folder ("big"). |
| 4a, 4b | Ctrl+K, "new", Down, then Esc | The palette opens with the selected command visible. Esc closes it. |
| 5a, 5b | Home, F2, "zzz", then Esc | The rename field shows its focus. Esc cancels. The name on disk does not change. |
| 6a, 6b | Ctrl+Shift+N, then Esc | The New folder sheet opens and closes. No folder is made. |
| 7 | Ctrl+comma, Tab, Tab, Ctrl+Tab | Settings opens. The ring is on a control inside Settings. |
| 8a, 8b | Shift+Tab, Enter, Down, then Esc | The More menu opens and the highlight moves. Esc closes it, and the focus goes back to the More button. |
| 9 | (high-contrast runs) | A selected row and a row that is not selected, a disabled control, a menu and the status area are readable. |

## Results

| Case | Normal, off | Normal, aquatic | Normal, desert | Liquid, off | Liquid, aquatic | Liquid, desert |
|------|-------------|-----------------|----------------|-------------|-----------------|----------------|
| 1 | pass | pass | pass | pass | pass | pass |
| 2 | pass | pass | pass | pass | pass | pass |
| 3 | pass | pass | pass | pass | pass | pass |
| 4 | pass | pass | pass | pass | pass | pass |
| 5 | pass | pass | pass | pass | pass | pass |
| 6 | pass | pass | pass | pass | pass | pass |
| 7 | pass (after fix 1) | pass (after fix 1) | pass (after fix 1) | pass (after fix 1) | pass (after fix 1) | pass (after fix 1) |
| 8 | pass (after fix 2) | pass (after fix 2) | pass (after fix 2) | pass (after fix 2) | pass (after fix 2) | pass (after fix 2) |
| 9 | not applicable | pass (after fix 3) | pass (after fix 3) | not applicable | pass (after fix 3) | pass (after fix 3) |

After each run, the fixture had its old names and no new folder.

In high contrast, Liquid draws the flat structure of Normal with the system colours. This is the design, because
glass and translucent tints cannot keep the colour pairs of the contrast theme.

## Defects found and corrected

1. Tab in Settings moved the focus to the controls behind the panel. Correction: Bare keeps Tab and Shift+Tab inside
   the last dialog on screen (`BARE_ROLE_DIALOG`; `..\Bare\src\core\focus.c`, test `a_dialog_keeps_tab_inside`).
   This also applies to the other sheets of Conqueror, which are dialogs too.
2. Esc did not close the More menu when the menu was opened with the keyboard. Bare used the Esc to remove its focus
   from the More button, so the menu did not get the key. Correction: an open menu takes Bare's focus, and Esc gives
   the focus back to the button that opened the menu (`src\main.c`, `shortcuts`).
3. In high contrast, a Settings switch that was off was a solid block: the track and the knob had the text colour.
   Correction: the track is a quarter mix of the text colour into the window colour (`src\look.c`).

## Not done in this pass

- The archive steps and the folder size steps of `docs/notes/m5-manual-test.md`, Part A, step 3: not run, the
  archive feature is in work.
- Conqueror Player: the Player draws its controls in a layered window. It shows them only while the real pointer is
  over the video, so a capture cannot show them. The owner checks the Player in high contrast at the machine.
- The Narrator run, the Accessibility Insights FastPass and a live change of a real Windows contrast theme need the
  owner at the machine.
