# Storage graph wording

The UI words of the storage graph (`src/ui_storage.c`, `src/ui_storage_big.c`). The design is `docs/plans/m25-storage-graph.md`.
The rules for all areas are in `docs/notes/product-voice.md`.

| Thing | Word | Not |
|---|---|---|
| The row above the file list, and the large view | Storage graph | Storage history, usage chart |
| The sizes that Conqueror measured | recorded | tracked, sampled |
| The past from the dates of the files | estimate | guess, reconstruction |
| The measurement of a folder on each day | Daily record | Watch, monitor |
| The size at which Conqueror tells the user | Storage limit | Quota, alert |
| Files that came in a period and are still there | New files | Added, came and stayed |
| Space that went away in a period | Removed | Deleted (a file can also become smaller) |
| The size of a drive | Max | Capacity |

- A folder in a stack without its own colour is in "Everything else".
- Before the first recorded size, "Removed" shows "not recorded yet". The estimate can't know what went away.
- The forecast says "about": "Full in about 4 weeks".
