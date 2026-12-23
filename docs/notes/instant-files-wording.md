# Wording of instant files

The rules for all areas are in `docs/notes/product-voice.md`. The feature has no name in the app. The user sees a copy that
is "ready to use". Do not write "placeholder", "hydrate", "virtual", "cloud" or "instant files" in the app.

| Where it appears | Text |
|---|---|
| Panel, before the items are there | Preparing "{name}" / To {folder} |
| Panel, during the copy | "{name}" is ready to use / {done} of {total} copied. Keep {source} connected. (Keep the originals.) |
| Panel, the drive of the source is away | Connect {source} again to finish the copy. |
| Panel, the drive of the target is away | Connect the drive of {folder} again to finish the copy. |
| Panel, a full disk | The drive of {folder} is full. Free up space to finish the copy. |
| Panel button | Stop |
| Toast at the end | Copied "{name}" to {folder}. You can remove {source}. (the second sentence only for a removable or network drive) |
| Toast at the end, files with errors | Copied "{name}" to {folder}, but couldn't read {count} files, such as "{file}". |
| Toast after Stop | Stopped. {done} of {total} files were copied. / Stopped. Nothing was copied. |
| Toast after Undo | Undid the copy. |
| Delete or move of the originals during the copy | "{name}" is still being copied. Stop the copy or wait until it finishes. |
| Eject during the copy | This drive is still needed to copy {name}. Wait until the copy finishes. |
| Mark on a file that waits (screen reader) | Still copying |
| Settings > Files | Use large copies right away / Shows every file at once and copies the rest in the background, even after you close Conqueror. |
| Uninstall during a copy | Conqueror is still copying files. If you remove it now, the copy stops. Finished files stay, and the originals don't change. |
