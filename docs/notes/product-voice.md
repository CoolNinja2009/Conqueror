# Product voice

These rules apply to all text that a user reads: the app, the player, the installer and the program properties.
The wording note of an area (`docs/notes/*-wording.md`) decides the words of that area. This note decides how all
areas write. When a wording note and this note disagree, this note is correct, and the wording note must change.

This note itself follows the rules of Simplified Technical English (ASD-STE100). The app text follows the rules below. The two sets are
different in three places: app text uses contractions, app text uses American spelling, and a toast can be a
fragment ("Cleanup history cleared.").

The counts in this note come from `tools/list_text.ps1` and `grep` on 2026-12-22. They show how much each rule
changes.

## 1. Rules

### 1.1 Tell the result first, then the next step

A message tells what occurred. If the user can do something about it, the second sentence tells what. Do not tell
what Conqueror tried.

| Not this | This |
|---|---|
| Conqueror could not make the plan of the sync. | Couldn't plan the sync. Refresh both folders, then try again. |
| Couldn't use the clipboard. Another app may be holding it; try again. | Another app is using the clipboard. Try again. |

### 1.2 Write what a person says

A line can follow each rule of Simplified Technical English and still be wrong. Read the line aloud. If no person
says it to a different person, write it again.

| Not this | This |
|---|---|
| A scan or a clean works now. The rule did not clean. | A scan or a cleanup is running, so the rule didn't run. |
| A rule cleans now. Wait until it is complete. | A rule is cleaning. Wait until it finishes. |
| The history of the cleans is clear. | Cleanup history cleared. |
| The disk did not take the mark of the internet. | Windows couldn't mark this file as downloaded from the internet. |
| The folder is not there now. | That folder is gone. |

The last line shows a habit of the text today: 54 lines end with "now." to tell that a state changed. Use "is
gone", "no longer" or the new state.

### 1.3 Use contractions

Use "can't", "couldn't", "doesn't", "isn't", "didn't" and "don't". Do not use "can not" (7 lines) or "cannot"
(14 lines). Today "couldn't" has 81 lines and "could not" has 70.

Keep the full form in one case: a warning about a loss that the user can't undo. "Do not use this plugin." is
correct, because the full form is stronger.

### 1.4 Keep it short

- A toast has two sentences or fewer.
- The help below a setting has one sentence. A second sentence is correct only when it tells what the setting
  costs (privacy, disk space, a download).
- A sheet has one paragraph of body text, of three sentences or fewer, before its controls.
- A button has one to three words and starts with a verb.

### 1.5 Do not explain what the user knows

Do not put a line on the screen for a standard gesture: double-click, right-click, drag, the arrow keys, Enter,
Esc. A shortcut belongs in the tooltip or the menu row of its command. An empty state can give one hint for the
action that fills it.

| Not this | This |
|---|---|
| Double-click a file to open it or a folder to zoom. Space for Quick look. Alt+P for preview. Right-click for actions. | (no line) |
| Arrows: next item   Space or Esc: close   Enter: open | (no line; the buttons have tooltips) |

### 1.6 Do not talk to the user

Conqueror is a tool. It does not greet, thank, apologise or comment. The text today has no "please", no "sorry"
and no "successfully", and this must stay. Home shows the date and no greeting.

| Not this | This |
|---|---|
| Good morning | (no line) |
| C: is 91% full, 20 GB left. Everything else has room to spare. | C: is 91% full, 20 GB left. |

### 1.7 Speak to "you". Conqueror is seldom the subject

Use "you" and "your". A label that the user selects can use "my" ("Keep my changes", "Only my contacts"). Never
use "we".

Do not start a failure with "Conqueror can't" or "Conqueror couldn't" (48 lines). Start with what failed. Use
"Conqueror" as the subject only when the line must tell Conqueror from Windows or from a different app.

### 1.8 No internal names

The user does not read the name of a helper program, a file of the state folder or a code symbol. Name the
feature.

| Not this | This |
|---|---|
| The cleaner program (ravager.exe) is not next to Conqueror. | Clean isn't installed. Install Conqueror again. |
| ConquerorOpen.exe isn't next to Conqueror, so folders can't open here. | A part of Conqueror is missing, so folders can't open here. Install Conqueror again. |
| Remember password for this session (RAM only) | Remember the password until Conqueror closes |

A name that the user must enter or find stays: `git.exe`, `winget`, `mpv`, `aria2`, a file name of the user.

### 1.9 An error code comes last

Tell the cause in words when Conqueror knows it. Put the code at the end as "(error 5)". Today the text has three
forms: "Windows reported error %u" (15 lines), "Windows error 0x%08X" (9 lines) and "(error %u)" (4 lines). Use
the last form only. A Win32 code is decimal: "(error 5)". An HRESULT is hexadecimal, because a person searches for
it in that form: "(error 0x80070005)".

| Not this | This |
|---|---|
| Couldn't make the rules file (Windows error 0x%08X). | Couldn't create the rules file (error 0x%08X). |
| Deleted 3 of 5 items for good. Windows reported error 5. | Deleted 3 of 5 items permanently. 2 couldn't be deleted (error 5). |

### 1.10 Warnings stay complete

A shorter line must not hide a loss. Each message before a permanent delete, an overwrite, a trust decision
(plugin, script, host key, pairing) or a history edit keeps these three facts: what is lost, whether Undo can
get it back, and what the safe choice is.

## 2. Form

| Topic | Rule |
|---|---|
| Capital letters | Sentence case in all text. Capital letters for the names of features ("Quick look", "Clean", "Recycle Bin") and of keys. |
| Spelling | American in app text, as Windows: "color", "canceled", "license". The 5 lines with "colour" change. Documents keep their spelling. |
| Full stop | A sentence ends with a full stop. A label, a button, a heading and a tooltip of one phrase have none. |
| Exclamation mark | Never. |
| Ellipsis | The one character `…` (`\xE2\x80\xA6`), never three full stops (23 lines). Use it at the end of a command that opens a sheet for more input ("Compress…"), and for work in progress ("Connecting…"). |
| Dash | Do not join two phrases with a dash. Use a full stop or a comma. A dash alone is correct as the mark of an empty value. |
| Separator | The middle dot with two spaces on each side (`"  \xC2\xB7  "`) between two values on one line. The two spaces give the correct gap in the UI font. |
| Colon | Correct after a label that has a value ("Size: 2 GB"). Do not use it to join two sentences. Use a full stop, "so" or "because". |
| Semicolon | Never (12 lines). |
| Brackets | Only for a shortcut, a unit, an example value or an error code. Not for a second thought. |
| Abbreviations | No "e.g." (4 lines) and no "etc.". Write "for example" or "such as". |
| Quotation marks | Straight double marks around a name that the user gave: a file, a folder, a rule, a plugin. No marks around a feature or a button. |
| Numbers | Digits, with a singular and a plural form of the line. Never "item(s)". |
| Keys | "Ctrl+Shift+G", with a plus sign and no spaces. "Press" for a key. |
| Undo | Tell "Ctrl+Z undoes it." one time, in the toast of the action. Do not repeat it in a sheet. |

## 3. Terms

Use one term for one thing. The second column must not occur with that meaning.

| Use | Not | Meaning and notes |
|---|---|---|
| app | program (42 lines), application, software | What the user installs or opens. "program" stays in two places: a command-line program in the address bar, and the warnings "A plugin is a program" and "A script is a program". |
| this PC | this computer, this machine, this device | The machine that Conqueror runs on. "This PC" with a capital letter is the place in the sidebar. |
| computer | PC, device, machine, peer | A different machine on the Conqueror network or a server. |
| device | | A phone, a camera or a drive that connects to this PC. Also "device ID" on the network. |
| folder | directory (2 lines) | |
| item | entry, object, element | A file or a folder in a list. "entry" is correct only for an item in an archive. |
| sidebar | navigation pane (4 lines), left pane | The pane on the left. |
| permanently | for good (16 lines), forever | A delete that does not use the Recycle Bin. |
| delete | erase, wipe, trash | The item leaves its folder. Tell where it goes: "to the Recycle Bin" or "permanently". |
| erase | wipe, destroy, lose | Only in Disks: all files of a partition or a disk go away, without the Recycle Bin and without Undo. Tell which drive, its size and its disk. |
| remove | delete, clear | The item leaves a list and the file stays: a pin, a tag, a download row, a contact. |
| clear | remove, reset, wipe | Empties a history or a field. |
| cleanup | clean (as a noun), cleaning | One run of the Clean screen. "Clean" stays as the name of the screen and as the verb. |
| select | pick (8 lines), click, check, highlight | Marks an item in a list. Also for a control, so the line is correct for the mouse and the keyboard. |
| choose | pick, select | A decision between options: a folder, a format, a player. |
| enter | type, input, key in | Text that the user puts in a field. Not "type", which also means the kind of a file. |
| press | hit, push, tap | For a key only. |
| open | launch, start, run | For a file, a folder, an app and a sheet. "run" is correct for a command, a rule and a script. |
| canceled | cancelled, aborted, stopped | The user stopped the job. "stopped" is correct when the job stopped for a different cause. |
| online-only | only online (2 lines), cloud-only | A cloud file that is not on the disk. |
| picture | image, photo | "photo" stays in the names of folders and apps. |
| sound | audio | What the user hears. "audio file" stays for the kind of file. |
| File Explorer | Explorer, Windows Explorer | The Windows app. 24 lines write "Explorer" only. |
| Settings | preferences, options | "Settings > Startup" for a place in Settings. |
| window | dialog, sheet, popup | Do not name the container when the line is correct without it. |
| try again | retry | In a sentence. "Retry" is correct as a button. |
| couldn't | failed to, was unable to, unable | "Failed" is correct as a state in a list ("3 failed"). |

## 4. How to change a line

1. Find the line with `tools/list_text.ps1 -Match "<words>"`.
2. Search `tests/` for the line. If a test compares it, change the test in the same commit.
3. Change the text only. Keep each format specifier (`%s`, `%d`, `%ls`) and its order.
4. Change the wording note of the area in the same commit.
5. Look at the line on the screen in Liquid and in Normal. A longer line can be cut, and a shorter line can leave
   a gap.
