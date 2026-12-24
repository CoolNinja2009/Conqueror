# The protocol between the dialog DLL and the picker

Design: `docs/plans/m18-file-dialogs.md`, section 7. The DLL is `src/plat/win/apps/dialog_shim.c`. The picker side is
`src/pickpipe.c` (the pipe and the events) and `src/pickmsg.c` (the messages, with no UI code).

## The pipe

1. The DLL starts `Conqueror.exe --picker --pipe <name>`. The name is `\\.\pipe\ConquerorDialog-<session>-<random>`.
2. The picker makes the pipe. Only the current user can open it, and not from the network. It has one client.
3. The DLL opens the pipe and checks that the server is the process that it started.
4. The DLL sends `open`. The picker makes its window and sends `ready`.

Each message is a length (4 bytes, little-endian) and that number of bytes of UTF-8 JSON. The largest message is 64 MB.
Each side ignores the fields and the message types that it does not know.

## Messages of the DLL

| Type | Content |
|---|---|
| `open` | `v` (1), `mode` (`open` or `save`), all the fields of `state`, `default_folder`, `owner` (the window), `hidden` (the Windows dialog that the helper made transparent, or missing: when the pipe breaks, the picker shows it again), `app` (the full path), `client` (the GUID of the app, or empty), `forget` (the app cleared its memory), `places` (paths) |
| `state` | `options` (the `FOS_` value), `title`, `ok`, `cancel`, `label`, `name`, `ext`, `index` (from 1), `types` (pairs of name and pattern), `folder`, `controls`. `name_rev`, `type_rev` and `folder_rev` grow when the app sets the value. The picker takes a value only when its number changed, so it does not lose what the user typed |
| `answer` | `id` (of the event) and `r` |
| `close` | The app called `Close` |

A control has `kind` (`menu`, `button`, `combo`, `radio`, `check`, `edit`, `separator`, `text`, `group` or `open`), `id`,
`group` (the id of its group), `state` (1 enabled, 2 visible), `on`, `selected`, `prominent`, `label`, `text` and `items`.

## Messages of the picker

Each event has an `id`. The DLL answers all events except `ready`, `cancel` and `text`.

| Type | Content | `r` in the answer |
|---|---|---|
| `ready` | The window is on the screen | No answer |
| `folder` | `path` | 0: the app refuses the folder, and the picker goes back |
| `selection` | `paths` (1,000 at most), `name` | Not used |
| `type` | `index` | Not used |
| `text` | `name` and `controls`: what the user typed | No answer |
| `overwrite` | `paths` (one), `name`, `controls` | 0: the picker asks the user. 1: replace. 2: keep |
| `accept` | `paths`, `name`, `index`, `controls` | 1: the end. 0: the app refuses. 2: another program uses the file |
| `ctl_item`, `ctl_button`, `ctl_check`, `ctl_active` | `ctl`, `item`, `on`, `controls` | Not used |
| `cancel` | None | No answer. The DLL closes the pipe |

When the app changes something in an event, the DLL sends `state` before `answer`.

## The end

- After `accept` with the answer 1, and after `cancel`, the DLL enables the window of the app first. Then it closes the
  pipe. The picker waits for this (0.6 s at most) before its window goes, so no other window comes to the front.
- If the pipe breaks before a result, or the picker is not ready in 12 s, the DLL shows the dialog of Windows with the
  same settings. It counts the failure under `HKCU\Software\Conqueror\Dialogs\Apps`. After two failures, the app keeps the
  dialog of Windows. A dialog that works sets the count to zero.
- If the pipe breaks in the picker, the picker closes with no result.
