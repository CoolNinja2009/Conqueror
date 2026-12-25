# Milestone 26: less work and less memory for File Explorer

Status (2026-12-25): the separate folder windows, the memory keeper (stage 2) and the drives (stage 3a) are built. No real restart was tested, so the keeper
is off by default. The change reports of stage 1 and the desktop folder (5.4) are open. Windows only.

The owner prefers a full replacement of the Windows shell (section 8), if a test shows much less memory and CPU time.

The owner wants Conqueror to do most of the background work of File Explorer in a very cheap way, and to free much of the
memory that Explorer holds.

## 1. What we know

Measured on 2026-12-23, Windows 11 build 26300, 32 GB of memory. Conqueror was the default file manager and no Explorer
window was open.

| Moment | Private memory | Threads | Modules |
|---|---|---|---|
| After 7 hours | 385 MB | 221 | 379 |
| 30 s after a restart | 127 MB | 130 | 235 |
| 3 min after | 162 MB | 146 | 309 |
| 8 min after | 311 MB, 180 MB of it in RAM | 218 | 369 |

The desktop was back 0.6 s after the restart. `ConquerorOpen.exe --background` uses 2.1 MB (1 MB in RAM) and no CPU time in 30 s.
`Conqueror.exe` with one window uses 192 MB.

- **The memory grows in steps.** It was 311 MB without a change for 45 s. The last step came with about 60 modules, among them
  `FileExplorerExtensions.dll`, `NetworkExplorer.dll` and the WinUI toolkit. This is the code of a folder window. No folder window was
  open at that time. Thus one folder window probably costs about 150 MB until the next restart. We did not see the window itself.
- **A restart alone does not last.** The next folder window brings the memory back. The first job is to keep these windows out of the
  shell process.
- The default file manager setting does not prevent this. A window that opens through the shell (for example, the fallback of our
  launcher) is built in the shell process. A program that starts `explorer.exe <folder>` gets a separate process from Windows already,
  with each value of the option in section 5.1 (measured).
- Most of the CPU time of Explorer was in its thread `ChangeNotify`, while tests of Conqueror ran. In 12 s without tests it used
  almost no CPU time. A longer sample on a quiet PC is necessary.

## 2. Goals and limits

Goals:

1. A folder window leaves no memory in the shell process after it closes. In the Automatic mode, Explorer also stays below the limit of
   section 5.2.
2. Conqueror does each job of section 4 that can move.
3. The helper stays below 5 MB private. It uses less than 0.05% of one core when nothing happens.

Not goals:

- A new taskbar, Start menu, notification area or desktop picture. See section 8.
- Less memory for `Conqueror.exe`. That is a different task. No job of this plan needs an open Conqueror window.

It is a failure if one of these occurs:

- The user has no desktop and must repair it.
- A file copy stops because Conqueror restarted Explorer.
- A number looks better but the PC is not. For this reason, do not call `EmptyWorkingSet` on Explorer. The private working set (RAM
  that only Explorer uses) decides, not the private bytes, which also count memory that is not in RAM.

Rules: no administrator, no `HKLM` value, no code in the Explorer process, and an undo for each Windows setting.

## 3. Approaches

| Approach | Result | Decision |
|---|---|---|
| A. Keep folder windows out of the shell process, move the jobs that can move to the small helper, and restart Explorer at a safe time | It removes the largest step that we measured. Explorer keeps the taskbar and the desktop. | **Chosen** |
| B. Block the add-ons that load in Explorer | The gain is not measured. Sync marks and menu items disappear, also in the dialogs of other apps. | Later, if the log of 5.2 shows that an add-on causes the growth |
| C. Conqueror replaces the Windows shell | Explorer does not run. Conqueror then needs a taskbar, Start, a tray and notifications. | A separate experiment |

## 4. The jobs of Explorer

| Job | Who does it after this milestone |
|---|---|
| Folder windows, Win+E, "Show in folder" | Conqueror (done in milestone 14) |
| `explorer.exe <folder>` from a program | Explorer builds the window in a separate process that ends (5.1) |
| A new drive, AutoPlay | The helper (5.3) |
| Icons on the desktop, their menus and drops | Conqueror, when the user hides the icons (5.4) |
| Change reports to other programs | Explorer. Conqueror causes fewer of them (5.1) |
| Taskbar, Start, tray, desktop picture | Explorer, except during a game (5.5) |

## 5. The design

### 5.1 Stage 1: folder windows and change reports

**A separate process.** Windows has the option "Launch folder windows in a separate process" (`SeparateProcess` in
`HKCU\...\Explorer\Advanced`). The memory of a window goes back when its process ends. Turn it on together with the watch, keep the
earlier value, and put it back when the watch goes off.

Test it first, with a new Explorer process each time. Use it only when all of these are true:

- The shell process does not load `FileExplorerExtensions.dll`, and its private memory grows by less than 15 MB.
- The process of the window ends in 60 seconds or less after the close.
- The watch still hides the window in 80 ms or less.
- `explorer.exe /select,` and a click in the Control Panel still work.

`launched_by_explorer` in `fm_helper.c` compares the parent of the launcher only with the shell process. Change it to accept each
`explorer.exe` of the session, or a click in the Control Panel opens a new window. If the test fails, leave the option as it is and write
the result here. The memory keeper is then the main part.

**Results on 2026-12-23** (one Libraries window through the launcher, open for 6 s, read about 15 to 25 s after the close):

| `SeparateProcess` | RAM before | RAM after | Private bytes | Threads | Window code in the shell process |
|---|---|---|---|---|---|
| 0 | 104 MB | 144 MB | 204 to 260 MB | 153 to 194 | Yes |
| 1 | 99 MB | 102 MB | 199 to 203 MB | 171 to 171 | No |
| 1, second run | 111 MB | 112 MB | 210 to 212 MB | 159 to 155 | No |

- The process of the window uses up to 135 MB while it exists. In two cases it ended less than 60 s after the close.
- With the option on, a Win+E window was visible for 17 to 21 ms. `/select,` and the Control Panel window worked. Not tested: a click
  inside the Control Panel.
- **Fault, repaired: the watch stopped to work when Explorer restarted.** The `IShellWindows` object and its events belong to the old
  process. The message `TaskbarCreated` did not come to the helper in 28 s after a real restart. The helper now waits on the handle of the
  taskbar process (`shell_follow`), without CPU time. After the end of that process it connects again. In a real restart this took 1 s.
- Built: `plat_fm_set_separate` saves the earlier value (`SeparateBefore`) and turns the option on together with the watch. A later choice
  of the user stays. The undo runs when the watch goes off and at the uninstall.
- The CPU time of Explorer has no value for a quiet PC yet. Builds and tests ran during each sample.

**Which programs.** When the watch catches a window, it writes one log line with the foreground program and the parent of each
`explorer.exe` that is not the shell. This is a hint, not a proof. It shows if a part of Conqueror is the cause. We cannot change
other programs.

**Change reports.** A test tool counts the shell notices (`SHChangeNotifyRegister`) during a copy, a move, a delete and an instant
copy of 1,000 files. In the instant file tests, Explorer got many `SHCNE_UPDATEITEM` notices for the same file. Our code for instant
files does not call `SHChangeNotify`, so find the sender first. The target is one notice for each file and second at most. If Windows
sends them and no flag stops them, write that here and go on.

### 5.2 Stage 2: the memory keeper

The helper reads the private working set (`PrivateWorkingSetSize`), the private bytes, threads, handles and CPU time
of the shell process. The owner of `GetShellWindow` is the shell process.

- **The check.** One timer of 10 minutes (`SetCoalescableTimer`, tolerance 1 minute). It runs only while the keeper is on. This
  is the only regular timer in the helper.
- **The log.** Each check adds one line to `explorer.csv` in the state folder: time, both memory values, threads, handles, CPU, restart
  (0 or 1). The file keeps the last 14 days.
- **The limit.** 250 MB of private working set at the start. The user can select 150, 250, 400 or 600 MB. This is a first value: we have
  only one measurement in RAM (180 MB). Set the default again when the log has one week.

| Mode | What occurs above the limit |
|---|---|
| Off | Nothing. No timer and no log. |
| Ask (default when Conqueror is the default file manager) | One Windows notification, at most one each 24 hours. A click restarts Explorer. |
| Automatic | A restart at the next safe time while the PC is locked or the display is off. |

**A safe time.** The Automatic mode needs all five rules. A click or a command needs only rules 1 to 3.

1. `SHQueryUserNotificationState` gives "not present" (locked), "accepts notifications" or "quiet time". Thus no
   full-screen program and no presentation runs. This call does not find a game in a window. Rule 4 covers that case.
2. No visible window has the class `CabinetWClass`, `ExploreWClass` or `OperationStatusWindow`.
3. Explorer reads and writes less than 1 MB in 2 seconds (`GetProcessIoCounters`). A copy shows its window late, so rule 2 is
   not sufficient.
4. The PC is locked, or the display is off (`GUID_CONSOLE_DISPLAY_STATE`). An idle mouse is not sufficient: a person can watch a video
   or play with a gamepad.
5. The current Explorer process is older than 1 hour, and the last automatic restart is older than 6 hours.

When it is not a safe time, the helper looks again at the next check, when the user locks the PC
(`WTSRegisterSessionNotification`) and when the display goes off. A command or a click that is not safe tells the user
which program or window is the reason.

**The restart.**

1. Ask the Restart Manager to close the shell process (`RmShutdown`, no force), so Explorer can save its state.
2. If it does not end in 10 seconds, stop and report. Do not force it in the Automatic mode. After a click or a command, end the
   process, because the user asked for it.
3. Call `RmRestart`. If there is no shell window after 5 seconds, start `%SystemRoot%\explorer.exe` without rights of an
   administrator.
   A new Explorer never starts next to the old process. If the taskbar is gone and the old process stays, end that process, also in the Automatic mode.
4. Wait for the shell window for 15 seconds and try step 3 one more time. Then turn the Automatic mode off.
5. After 10 minutes, compare the memory. If less than 20% came back, set the mode to Ask and write it in the log.

The first task of this stage is a test of steps 1 to 3 on this build. We measured only the forced end, after which Windows
started Explorer again by itself. If the Restart Manager does not work for the shell, use the forced end in all modes. The same
test must show if Explorer stays closed after `RmShutdown`, because game mode needs that.

Some old programs do not add their tray icon again after a restart. The text of the setting says this.

### 5.3 Stage 3a: drives

The helper gets `WM_DEVICECHANGE` for volumes. Its window is a top-level window, so it needs no registration and no timer.

| Setting "When you connect a drive" | What occurs |
|---|---|
| Let Windows decide (default) | Nothing changes. |
| Show a notification | "KINGSTON (E:) is ready". A click opens it in Conqueror. |
| Open it in Conqueror | A new tab, or a new window when Conqueror is closed. |

The last two set `DisableAutoplay` in `HKCU\...\Explorer\AutoplayHandlers` and keep the earlier value. AutoPlay then also stops for
phones, cameras and discs. The text of the setting says this. The helper never starts a program from the drive.

### 5.4 Stage 3b: the desktop folder

The setting "Show desktop icons" hides the icons with the switch that the desktop menu of Windows uses. Desktop is then a pinned
place in Conqueror, so menus and drops there run in Conqueror. The setting is on (icons visible) until the user changes it.

Measure first: restart Explorer with visible icons and with hidden icons, three times each, and read the memory after 10 minutes. If
hidden icons do not save 15 MB, do not build this part.

### 5.5 Stage 4: game mode

**Dropped.** The owner does not want it (2026-12-23). The text stays only as a record.

The setting "Close File Explorer while you play" is off by default. It is for games that the user starts from Conqueror. Games from
Xbox are excluded, because packaged games need the shell.

1. Conqueror starts `ConquerorOpen.exe --game <folder of the game>` and then the game. This guard is a separate process.
2. The guard waits until a program from that folder runs. If none runs in 3 minutes, the guard ends.
3. The guard checks rules 2 and 3 of a safe time. If one is false, it leaves Explorer open and ends.
4. It closes Explorer with `RmShutdown` and does not call `RmRestart`. If the test of 5.2 shows that Explorer does not stay closed, do
   not build this stage: the other way is an `HKLM` value, which section 2 forbids.
5. It waits on the handle of the game process. It uses no timer during the game. When the process ends, it looks for another
   program from the folder for 30 seconds, because launchers start games again.
6. It starts Explorer, waits for the shell window and ends.

**Safety.** The guard and the helper wait on each other. If the guard stops, the helper starts Explorer in 3 seconds or less. If
the helper stops, the guard goes on. Ctrl+Alt+Shift+E brings Explorer back at once. If both processes stop, Ctrl+Shift+Esc opens Task
Manager, and the next sign-in starts Explorer. The setting shows the shortcut and says that the taskbar, Start, tray and
notifications are away during the game.

The keeper does nothing while a guard runs.

## 6. What the user sees

Settings > Startup gets the block "File Explorer". The final words follow `docs/notes/product-voice.md`.

```
File Explorer                                    uses 180 MB now
  Restart it when it uses too much memory        [Ask first     v]
  Memory limit                                   [250 MB        v]
  Restart now                                    [Restart]
  When you connect a drive                       [Let Windows decide v]
  Show desktop icons                             [on]
  Close File Explorer while you play             [off]
```

New commands in the registry: `:fm restart`, `:fm memory off|ask|auto`. The notification of the Ask mode: "File Explorer uses
300 MB of memory. Restart it to free about 150 MB?" The second number is the difference from the settled value in the log. Without a settled
value, the text has only the first number.

Portable mode has none of this, because the helper does not run there.

## 7. Parts and tests

| File | Job |
|---|---|
| `src/explorerkeep.c`, `.h` (new) | The rules without Windows: mode, limit, safe time, log lines, what came back |
| `src/plat/plat_explorer.h`, `src/plat/win/explorer.c` (new) | Read the shell process, the safe time facts, close, start, the Windows settings with their undo |
| `src/plat/win/apps/fm_helper.c` | The timer, the notification, drives and the guard |
| `src/plat/win/fm.c`, `src/plat/plat_fm.h` | New options next to the options of the watch. The helper runs while one of them is on |
| `src/ui_fm.c`, `src/ui_settings.c`, `src/ui_commands.c` | The settings and the commands |
| `src/games_play.c`, `src/ui_games.c` | The start of the guard |
| `tests/test_explorerkeep.c` (new) | The rules, with a fake clock and fake facts |
| `tools/measure_explorer.ps1` (new) | Memory, threads and CPU of Explorer and the helper, and the count of shell notices |

Linux and macOS do not show the block and do not build the Windows parts.

Tests on a real PC, for each stage:

| Test | Pass |
|---|---|
| Restart with an open folder window, a running copy to a slow drive, a full-screen game | No restart, and the reason is correct |
| Restart 10 times | The desktop is back each time in 5 seconds or less |
| End the helper during a restart | Windows or the next start brings the desktop back |
| Game mode: end the guard, then the helper, then the game | Explorer is back in 3 seconds or less each time |
| The helper for 1 hour without events | Less than 5 MB and less than 1.8 s of CPU time |
| Uninstall with all settings on | Each Windows setting has its earlier value |

Ask the owner before a live test that restarts Explorer. Do not run one during a game.

## 8. Order, and what is not in this plan

Each stage ends with its tests and a commit, and is useful without the next one.

1. Stage 1: folder windows and change reports.
2. Stage 2: the memory keeper.
3. Stage 3: drives, then the desktop folder if its measurement passes.
4. Stage 4: game mode. Dropped, see 5.5.

A full Windows shell needs its own plan. First test a bare shell in a separate Windows account. Continue only when it saves 120 MB of RAM
or more, and when Settings, Store apps and notifications work or have a good substitute. On 2026-12-23, Explorer, Start, the search window
and the flyouts used 203 MB of RAM together, so this is the most that a new shell can save. Stages 1 to 3 do not remove the taskbar and the desktop from Explorer.

**Result of the first test on 2026-12-23** (Explorer closed for 2 minutes in the account of the owner, no new account):

| | With Explorer | Without Explorer |
|---|---|---|
| RAM of Explorer, Start, search, flyouts and text input | 334 MB | 3 MB |
| Committed memory of the PC | 40,214 MB | 38,680 MB (other programs also changed) |
| Windows Settings | opens | error 0x80040900 after 45 s |
| Calculator (a Store app) | opens in 0.5 s | no window in 12 s |
| Notification | on the screen | accepted, but not on the screen |

- The memory part passes: more than 120 MB. The part about the features fails. A full shell needs a solution for Store apps first, and we do
  not know one. A sign-in without Explorer is not tested. Do not start the full shell with these facts.
- For game mode (5.5), close Explorer with the message 0x5B4 to `Shell_TrayWnd` ("Exit Explorer"). The taskbar closed in 0.5 s and Windows
  did not start Explorer again. The process can stay for more than 15 s. In one run, a new Explorer that started next to the old process had a
  taskbar that did not answer, until the old process ended. Thus wait for the end of the old process, or end it, before a new start.
