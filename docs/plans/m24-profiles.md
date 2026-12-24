# Profiles, the first-start panel and views that match the content

A new user tells Conqueror what the PC is for, and Conqueror starts with the settings that fit. The user can choose more
than one profile, or none. The parts for the profiles are in `master` (`docs/plans/m23-*.md`). This plan adds the choice.

## 1. What the user sees

- **The panel.** It shows once, at the first start with a new state folder. On the left are the seven profiles. On the
  right is a small model of the Conqueror window. The model changes when the user selects a profile: blocks go to Home in
  their real order, columns and panes open. Each part has the colour of the profile that brings it. A list below the
  model says the same in words. Nothing changes before the user selects **Use these**. **Skip** gives Everyday.
- **Settings > Profiles.** The same list and the same model. The user changes the choice, reads what will change and
  what stays, and applies it. Without a marked profile, "Go back" returns to the values from before the first profile.
- **Commands.** `:profile` opens the section. `:profile use|add|remove <names>`. `:profile none` goes back. `:profile setup` shows the panel.
- **Home.** The blocks of the chosen profiles come first. The block Tools has buttons for the tools of the profiles.
- **Views that match the content.** Settings > Files. A folder of mostly pictures and videos opens as large thumbnails.
  A folder of mostly songs opens in Content, with cover art.

## 2. Decisions

1. **The set decides, not the clicks.** The chosen profiles are a bit set, and section 2.1 has the rules that join them. Thus the
   order of the clicks cannot have an effect.
2. **Everyday is the start value of each setting that no profile asks for.** It is a profile with no wish except views
   that match the content. Together with other profiles it takes nothing away.
3. **No profile and Everyday are different.** "No profile" is the state of an existing installation: all start values
   of the app as before. Skip in the panel is Everyday.
4. **A profile switches blocks of Home, a sidebar row, columns and panes. It removes nothing.** Each command and each view
   stays available.
5. **A value that the user changed by hand stays.** Conqueror keeps a record of the values that a profile set. A setting
   with a different value than its record is the user's own. Without a record, a setting that is different from the start
   value of the app is the user's own. Settings > Profiles names these settings. "Also change what I set myself" is a
   switch of its own, off.
6. **Go back** (an empty set) **returns each setting to its value from before the first profile**, except for what the user changed after it.
7. **File name extensions stay on for all.** A hidden `.exe` after `.pdf` is a danger, so no profile hides them.
8. **Cover art from the internet is not part of a profile.** It sends names to a server, so only the user turns it on.
   The start value is as before.
9. **The Git column needs no profile.** It shows by itself in a repository.
10. **The panel comes only at a plain start.** A start with a folder, `--fm`, `--take-tab` or `--picker` does not show it.
    The panel then waits for the next plain start.
11. **The panel comes before the network sheet.** The network asks for its key after the panel closes.
12. **Esc is Skip. To close the window is no answer**, so the panel comes again at the next start.
13. **A click on a profile in the list never applies it.** Only the button does.

### 2.1 Which profile wins

From the strongest to the weakest:

1. **The choice at the place.** In a repository, the drop-down of the strip. It is only for that repository.
2. **The value that the user set** (decision 5). A profile does not change it.
3. **The chosen profiles**, with one of two rules:
   - **Share.** The wishes fit together: blocks, columns, strips and switches. Each profile gets its parts, so the highest value wins.
   - **One.** There is room for one thing. The first profile in the order below wins.
4. **The base value**, when no chosen profile has a wish.

The order for "one" is: Programmer, Media fan, Gamer, Student or office, Creator, Power user, Everyday. A profile for one kind of work
comes before a general profile. The top block of Home follows the same order (section 4), so there is only one order to learn.

| Room for one | Wishes | Result |
|---|---|---|
| The strip that a repository shows first (`strip.git_first`) | Programmer: Git. Power user: the storage graph | Power user: the storage graph. Both: Git |
| The pane at the side | Creator, Student or office: preview | No conflict today |
| The size of thumbnails | Creator: extra large | No conflict today |

The loser loses only the first place. Both strips stay on, and the drop-down shows the other one. The panel and Settings > Profiles
name the winner: "First in a repository: Git timeline. Programmer goes before Power user here."

A new setting gets its rule in the table of `src/profiles.c`. When a row changes for profiles that people use, add it to `table_update`
in `src/ui_profiles.c` and increase `TABLE_VERSION`. The new value then comes one time, and what the user set stays.

## 3. The table (`src/profiles.c`)

"App" is the start value without a profile. "Base" is the value when profiles are chosen and none asks for the setting.

| Setting | App | Base | Profiles that raise it |
|---|---|---|---|
| Continue watching on Home (`home.continue`) | on | off | Media fan |
| Repositories on Home (`home.repos`) | on | off | Programmer |
| Games on Home (`home.games`) | on | off | Gamer |
| Tools on Home (`home.tools`) | off | off | all but Everyday |
| Recent files on Home (`home.recent`) | by look | by look | Everyday, Student or office |
| Library in the sidebar (`side.library`) | on | off | Media fan |
| Tools, Recent and Network in the sidebar (`side.*`) | on | off | See the table in `m28-ui-upgrade.md` |
| Width of the sidebar (`side.size`, room for one) | medium | medium | Programmer, Student or office: wide. Creator, Gamer: narrow. Power user: extra wide |
| Git timeline strip (`timeline.show`) | on | off | Programmer, Power user |
| Git timeline first in a repository (`strip.git_first`, room for one) | on | off | Programmer: on. Power user: off |
| Storage graph strip (`storage.show`) | on | on | Gamer, Power user |
| Views that match the content (`views.content`) | off | off | Everyday, Media fan, Creator |
| Size of thumbnails (`icon_size`) | large | large | Creator: extra large |
| Pane at the side (`preview_pane`, `details_pane`) | none | none | Creator, Student or office: preview |
| Length column | off | off | Media fan |
| Rating, Dimensions, Date taken columns | off | off | Creator |
| Terminal follows the folder (`terminal.follow`) | off | off | Programmer |
| Hidden items | off | off | Power user |
| Start with two panes (`startup.split`) | off | off | Power user |

`home.recent` "by look" is as today: Liquid and Nexus show the block, Normal does not.

Some wishes of the profiles are already on for all: file name extensions, folder sizes, text search in documents, the
tags column and instant files. The table keeps them, so the panel can name them and so a forced apply turns them on again.

## 4. The order of Home

Each block has a place. The place in a set of profiles is the lowest of the places that the chosen profiles give. Two blocks
with the same place keep the order of the table. Thus the order also does not depend on the clicks.

| Block | Base | Changed by |
|---|---|---|
| Quick access | 20 | |
| Tools | 30 | Creator 15 |
| Continue watching | 40 | Media fan 11 |
| Repositories | 50 | Programmer 10 |
| Games | 60 | Gamer 12 |
| Drives | 70 | Gamer 22, Power user 21 |
| Recent | 80 | Student or office 14, Everyday 65 |

Without a profile, the order is the order of today.

## 5. Saved state

- `profiles.chosen`: the ids of the chosen profiles, for example `media-fan programmer`. Not there: no choice.
- `profiles.applied`: `key=before>set` for each setting that a profile set. It answers "is this the user's own value?" and
  it is the source of "Go back".
- `profiles.table`: the version of the table that the values came from (`TABLE_VERSION`). Not there: 1.
- `profiles.setup`: `ask` until the user answers the panel. Only a new `state.db` gets it. An update of an existing
  installation has no such key and shows no panel. A state file that is damaged or that cannot be written gets none.

No migration is necessary.

## 6. Views that match the content (`src/viewrule.c`)

The rule reads names and sizes only.

1. It ignores hidden items and files that go with others (`.xmp`, `.srt`, `.cue`, `.nfo`, `.log`, `desktop.ini`).
2. Folders count as other items.
3. With 3 or more pictures and videos that are 60% or more of the items: thumbnails, in the size of the user.
4. With 3 or more songs that are 60% or more of the items: Content, with cover art.
5. Else: the start view of the look.

**No flicker.** The decision comes once for each visit. A tab shows no rows until the listing is complete, or until 120 ms
passed and there are 24 items or more. Then the view stays for the visit, also when the rest of the list changes the
count. **A saved view always wins**, for a folder, its subfolders or all folders. A change of the layout by the user
saves the folder's own view, as before. Archives, remote folders and searches do not use the rule.

## 7. The panel

The panel is one sheet and not a wizard. It has a title, the list, the model, the words and two buttons.

- **Model.** A drawing of the real layout, from the same plan that the button applies. It is an image for a screen reader, and
  the words below it are the accessible form.
- **Liquid.** The glass of the model holds liquid. Its level is the part of the optional parts that are on, and a caption
  says it: "9 of 17 optional parts are on". The liquid has the colour of the profile that the user marked last. This is the same idea as the sidebar, where the level is the space of the drive. No other
  gloss and no light border.
- **Normal** draws the model flat, with the lines of Explorer. **Nexus** draws it with its panels and tiles.
- **Keyboard.** Up and Down move in the list, Space selects, Enter on a row selects it too, Tab goes to the buttons, Ctrl+Enter applies.
- **Screen reader.** A dialog with check boxes. Each change is announced, for example "Programmer on. It adds 5 parts."
- **Small window.** Below 800 px wide the list and the model get narrower and stay side by side, and the list scrolls. The buttons always stay visible.
- **High contrast** uses the colours of the system, and the model marks each part with a word and not only with a colour.
- **Own values.** The model shows a value that the user keeps, and not the value that the profile wants.
- **Reduced motion** changes the model at once.

`CONQUEROR_PROFILE_PANEL=none` never shows the panel. `=show` shows it at each start. A capture, a recording or a script of
events does not show it without `=show`.

## 8. "Suggested"

`:whoami` can tell which profile fits. The panel has no button for it at the first start: the scan takes longer than the
choice. Settings > Profiles marks a row "Suggested" when the user already ran `:whoami`. It starts no scan.

## 9. Tests

- `tests/test_profiles.c`: the table, each profile, who goes first, all 127 sets against each order of the clicks, own values, add, remove,
  go back, the saved forms and the order of Home.
- `tests/test_viewrule.c`: the counts, the limits, the ignored files, the time rule and the decision that stays.
