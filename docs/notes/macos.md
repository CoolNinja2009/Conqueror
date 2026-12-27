# macOS preview

The preview has tabs, folder history, live refresh, search, copy, rename, Trash, Quick Look, media, and ZIP or 7z
creation and tests. Its limits:

- It has its own tab model. It does not load Windows sessions, settings or saved views.
- It has no other Windows workspaces, archive browsing, transfer queue or Undo, and most commands are absent.
- Large folder reads and copies can block the window.
- Play needs a separate install of mpv or VLC 3. A double-click uses the default app.

Use macOS 14 or later, the Xcode command line tools, CMake 3.24 or later and Bare in `../Bare`. Run these commands
from the Conqueror folder on a Mac.

```sh
cmake -S . -B build-mac -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_ARCHITECTURES="x86_64;arm64"
cmake --build build-mac -j 4
ctest --test-dir build-mac --output-on-failure
cmake --build build-mac --target mac_dmg
open build-mac/Conqueror.app
```

The app uses Bare on Metal. A native window works on a virtual machine without Metal. It adds a menu bar, drag and
drop and Quick Look thumbnails. Command+T opens a tab, Command+L goes to the address and Command+F searches. See
[the macOS build notes](build.md#macos) for the window choice, options and releases.
