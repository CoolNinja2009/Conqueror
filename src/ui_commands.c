/* ui_commands.c: the table of commands and the code that runs them (see ui_commands.h).
 *
 * The palette, the right-click menus, the toolbar menus and the address bar's ":" line run their actions here. A
 * command gets its items from a menu (the item that was clicked), from the words typed after it (paths, relative
 * to the folder of the tab) or from the selection, in that order. */
#include "plat/plat_text.h"
#include "ui_commands.h"
#ifdef __APPLE__
#include "command_icons.h"
#else
#include "arcview.h"
#include "ui_about.h"
#include "ui_settings.h"
#include "ui_rules.h"
#include "ui_net.h"
#include "ui_openalways.h"
#include "ui_props.h"
#include "ui_tags.h"
#include "ui_fm.h"
#include "ui_quick.h"
#include "ui_term.h"
#include "ui_hashes.h"
#include "ui_persona.h"
#include "ui_storage.h"
#include "remoteview.h"
#include "disks_release.h"
#include "ui_side.h"
#include "ui_timeline.h"
#include "ui_gitdiff.h"
#include "git.h"
#include "ui_repos.h"
#include "ui_profiles.h"
#include "ui_safety.h"
#include "ui_seeds.h"
#include "ui_workspace.h"
#include "ui_theme.h"
#include "ui_plugins.h"
#include "portable.h"
#include "quick.h"
#include "rpath.h"
#include "icons.h"
#include "covers.h"
#include "db.h"
#include "nameindex.h"
#include "player.h"
#include "plat/plat_ui.h"
#include "picker.h"
#include "plat/plat_shell_menu.h"
#include "plat/plat_window.h"
#include "clip.h"
#include "ops.h"
#include "library.h"
#include "ui_library.h"
#include "ui_clean_pc.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *const order_choices[] = { "ascending", "descending", NULL };
static const char *const guide_choices[] = { "ssd", "failing", "full", "practice", "sale", NULL };
static const char *const player_choices[] = { "mpv", "vlc", NULL };
static const char *const report_choices[] = { "csv", "json", NULL };
static const char *const level_choices[] = { "surface", "mid", "deep", "extreme", "all", NULL };
static const char *const encoding_choices[] = { "utf-8", "utf-8-bom", "utf-16le", "utf-16be", "ansi", NULL };
static const char *const eol_choices[] = { "crlf", "lf", "cr", NULL };
static const char *const zoom_choices[] = { "in", "out", "fit", NULL };
static const char *const clips_choices[] = { "all", "none", NULL }, *const move_choices[] = { "left", "right", NULL };
static const char *const flip_choices[] = { "horizontal", "vertical", NULL }, *const switch_choices[] = { "on", "off", NULL };
static const char *const transition_choices[] = { "none", "fade", "black", NULL }, *const marker_choices[] = { "next", "previous", NULL };
static const char *const rotate_choices[] = { "0", "90", "180", "270", NULL };
static const char *const stop_choices[] = { "all", NULL };
static const char *const ui_choices[] = { "show", "hide", NULL };
static const char *const label_choices[] = { "red", "orange", "yellow", "green", "blue", "purple", "gray", "none", NULL };
static const char *const star_choices[] = { "0", "1", "2", "3", "4", "5", NULL };
static const char *const fm_scopes[] = { "all", NULL };
#ifdef _WIN32
static const char *const fm_memory[] = { "off", "ask", "auto", NULL };
#endif
static const char *const term_choices[] = { "open", "close", NULL };
static const char *const library_choices[] = { "films", "series", "music", NULL };
static const char *const whoami_choices[] = { "scan", NULL };
/* the keys of sidebar.c, and the widths of SideSize */
static const char *const side_choices[] = { "recent", "pinned", "smart", "devices", "tools", "network", "bin", "clean", "downloads", "games", "library",
                                            "coder", "vedit", "terminal", "storage", "diskmap", "duplicates", "rules", "seeds",
                                            "disks", "gauge", "filters", NULL };
static const char *const side_sizes[] = { "medium", "narrow", "wide", "extra-wide", NULL };
static const char *const timeline_choices[] = { "open", "show", "hide", NULL };
static const char *const portable_choices[] = { "on", "off", NULL };

#define PATHS(name) { name, CMD_ARG_PATH, false, true, NULL }
#define FOLDER_OPT(name) { name, CMD_ARG_FOLDER, true, false, NULL }
#define ORDER { "order", CMD_ARG_CHOICE, true, false, order_choices }
#define SEL CMD_SELECTION
#define CHG CMD_CHANGES_FILES

static const CmdDef table[] = {
#ifdef __APPLE__
    { UC_MAC_UPDATE, "update", "check", "Check for updates", "Checks for a new release.", "", IC_REFRESH, 0, { { 0 } }, 0 },
#endif
    /* tabs and places */
    { UC_TAB_NEW, "tab", "new", "New tab", "Opens a new tab here, or a tab for each folder you name.", "Ctrl+T", IC_ADD, CMD_IN_RULES,
      { { "folders", CMD_ARG_FOLDER, true, true, NULL } }, 1 },
    { UC_TAB_CLOSE, "tab", "close", "Close tab", "Closes the active tab.", "Ctrl+W", IC_CLOSE, 0, { { 0 } }, 0 },
    { UC_TAB_WINDOW, "tab", "window", "Move tab to a new window", "Moves the active tab into a new window.", "", IC_OPEN, 0, { { 0 } }, 0 },
    { UC_TAB_REOPEN, "tab", "reopen", "Reopen closed tab", "Opens the tab that you closed last.", "Ctrl+Shift+T", IC_BACK, 0, { { 0 } }, 0 },
    { UC_WINDOW_NEW, "window", "new", "New window", "Opens a new window at this folder, or at the folder you name.", "Ctrl+N", IC_OPEN, 0,
      { FOLDER_OPT("folder") }, 1 },
    { UC_FULLSCREEN, "window", "full", "Full screen", "Turns full screen on or off.", "F11", IC_VIEW, 0, { { 0 } }, 0 },
    { UC_SHORTCUT_CREATE, "shortcut", "create", "Create " W_SHORTCUT, "Makes a " W_SHORTCUT " to each selected item, next to it.", "", IC_LINK, CHG,
      { { 0 } }, 0 },
    { UC_SHORTCUT_PASTE, "shortcut", "paste", "Paste " W_SHORTCUT, "Makes " W_SHORTCUT "s here to the files on the clipboard.", "", IC_LINK, CHG,
      { { 0 } }, 0 },
    { UC_DRIVE_EJECT, "drive", "eject", "Eject", "Ejects a removable drive or disc, so you can remove it safely.", "", IC_DRIVE, 0,
      { FOLDER_OPT("drive") }, 1 },
#ifdef _WIN32   /* the windows of the system for a drive. They work in a build that only looks at disks too (disks_release.h) */
    { UC_DRIVE_FORMAT, "drive", "format", "Format with Windows", "Opens the Format window of Windows for a drive. Nothing changes until you select Start there.", "", 0xEA99 /* Broom */, 0,
      { FOLDER_OPT("drive") }, 1 },
    { UC_DRIVE_BITLOCKER, "drive", "bitlocker", "BitLocker settings of Windows", "Opens the page of Windows that encrypts and unlocks drives.", "", IC_LOCK, 0, { { 0 } }, 0 },
    { UC_DRIVE_OPTIMIZE, "drive", "optimize", "Optimize drives", "Opens the window of Windows that runs TRIM on an SSD and defragments a hard disk.", "", 0xE9F5, 0, { { 0 } }, 0 },
    { UC_DRIVE_DISCONNECT, "drive", "disconnect", "Disconnect a network drive", "Removes the letter of a network drive from this PC. The files on the server stay.", "", IC_CLOSE, 0,
      { FOLDER_OPT("drive") }, 1 },
#endif
    { UC_GO_HOME, "go", "home", "Go Home", "Shows Home.", "", IC_HOME, 0, { { 0 } }, 0 },
    { UC_GO_PC, "go", "pc", "Go to " W_PC, "Shows " W_PC ".", "", IC_PC, 0, { { 0 } }, 0 },
    { UC_GO_UP, "go", "up", "Go up", "Opens the folder that contains this folder.", "Alt+Up", IC_UP, 0, { { 0 } }, 0 },
    { UC_GO_BACK, "go", "back", "Go back", "Goes back one step in the tab's history.", "Alt+Left", IC_BACK, 0, { { 0 } }, 0 },
    { UC_GO_FORWARD, "go", "forward", "Go forward", "Goes forward one step in the tab's history.", "Alt+Right", IC_FORWARD, 0, { { 0 } }, 0 },
    { UC_GO_TO, "go", NULL, "Go to a folder", "Opens the folder you name.", "", IC_FOLDER, CMD_NO_PALETTE,
      { { "folder", CMD_ARG_FOLDER, false, false, NULL } }, 1 },
    { UC_REFRESH, "refresh", NULL, "Refresh", "Reads the folder again.", "F5", IC_REFRESH, 0, { { 0 } }, 0 },
    { UC_ADDRESS, "address", NULL, "Edit the address", "Selects the address so you can enter a new one.", "Ctrl+L", IC_RENAME, 0, { { 0 } }, 0 },

    /* items */
    { UC_OPEN, "open", NULL, "Open", "Opens the selection, or the items you name.", "Enter", IC_OPEN, SEL, { PATHS("items") }, 1 },
    { UC_OPEN_WITH, "openwith", NULL, "Open with\xE2\x80\xA6", "Shows the apps that can open a file.", "", IC_OPEN, SEL,
      { { "file", CMD_ARG_PATH, true, false, NULL } }, 1 },
    { UC_OPEN_ALWAYS, "openwith", "always", "Always open with\xE2\x80\xA6", "Chooses the app that opens every file of this media type.", "", IC_OPEN, SEL,
      { { "file", CMD_ARG_PATH, true, false, NULL } }, 1 },
    { UC_LOCATE, "locate", NULL, "Open file location", "Opens the folder of a file, with the file selected.", "Ctrl+Enter", IC_FOLDER, SEL,
      { { "file", CMD_ARG_PATH, true, false, NULL } }, 1 },
    { UC_CODE, "code", NULL, "Open with Code", "Opens the selection, or this folder, in Visual Studio Code.", "", IC_OPEN, SEL, { PATHS("items") }, 1 },
    { UC_CODE_LOCATE, "code", "locate", "Locate Code", "Chooses the Visual Studio Code app to use.", "", IC_OPEN, 0, { { 0 } }, 0 },
    { UC_TERMINAL, "terminal", NULL, "Open in Terminal", "Opens a terminal in this folder, or in the folder you name.", "", IC_CMD, 0,
      { FOLDER_OPT("folder") }, 1 },
    { UC_PROMPT, "prompt", NULL, "Open Command Prompt here", "Opens a Command Prompt in this folder.", "", IC_CMD, 0, { { 0 } }, 0 },
    { UC_MORE, "more", NULL, "Show more options", "Shows the " W_OS " menu for the selection, or for this folder.", "Shift+F10", IC_MORE, SEL,
      { { 0 } }, 0 },
    { UC_CUT, "clip", "cut", "Cut", "Puts the selection on the clipboard, to move it.", "Ctrl+X", IC_CUT, SEL, { { 0 } }, 0 },
    { UC_COPY, "clip", "copy", "Copy", "Puts the selection on the clipboard, to copy it.", "Ctrl+C", IC_COPY, SEL, { { 0 } }, 0 },
    { UC_PASTE, "paste", NULL, "Paste", "Pastes the clipboard into this folder.", "Ctrl+V", IC_PASTE, CHG, { { 0 } }, 0 },
    { UC_UNDO, "undo", NULL, "Undo", "Undoes the last change to files.", "Ctrl+Z", IC_BACK, CHG, { { 0 } }, 0 },
    { UC_NEW_FOLDER, "new", "folder", "New folder", "Makes a new folder here and lets you name it.", "Ctrl+Shift+N", IC_FOLDER, CHG, { { 0 } }, 0 },
    { UC_RENAME, "rename", NULL, "Rename", "Lets you enter a new name for the selection.", "F2", IC_RENAME, CHG | SEL, { { 0 } }, 0 },
    { UC_DELETE, "delete", NULL, "Delete", "Moves the selection, or the items you name, to the " W_BIN ". Asks first.", "Del",
      IC_DELETE, CHG | SEL | CMD_IN_RULES, { PATHS("items") }, 1 },
    { UC_DELETE_PERMANENT, "delete", "permanent", "Delete permanently", "Permanently deletes the selection, or the items you name. Asks first.",
      "Shift+Del", IC_DELETE, CHG | SEL | CMD_NO_PALETTE, { PATHS("items") }, 1 },
    { UC_GROUP, "group", NULL, "Add to new folder\xE2\x80\xA6", "Moves the selection into a new folder.", "", IC_FOLDER, CHG | SEL, { PATHS("items") }, 1 },
    { UC_MOVE_TO, "move", NULL, "Move to folder\xE2\x80\xA6", "Moves the selection, or the items you name, to a folder.", "", IC_CUT,
      CHG | SEL | CMD_IN_RULES, { FOLDER_OPT("destination"), PATHS("items") }, 2 },
    { UC_COPY_TO, "copy", NULL, "Copy to folder\xE2\x80\xA6", "Copies the selection, or the items you name, to a folder.", "", IC_COPY,
      CHG | SEL | CMD_IN_RULES, { FOLDER_OPT("destination"), PATHS("items") }, 2 },
    { UC_PANE_COPY, "pane", "copy", "Copy to the other pane", "Copies the selection into the folder of the other pane.", "", IC_COPY, CHG, { { 0 } }, 0 },
    { UC_PANE_MOVE, "pane", "move", "Move to the other pane", "Moves the selection into the folder of the other pane.", "", IC_CUT, CHG, { { 0 } }, 0 },
    { UC_PANE_OTHER, "pane", "other", "Switch to the other pane", "Moves the focus to the pane that had it before.", "", IC_SIDEBAR, 0, { { 0 } }, 0 },
    { UC_PANE_NEXT, "pane", "next", "Switch to the next pane", "Moves the focus to the next pane. Alt+1 to Alt+4 go to a pane.", "F6", IC_SIDEBAR, 0, { { 0 } }, 0 },
    { UC_PANE_CLOSE, "pane", "close", "Close the pane", "Closes the pane and its tabs. Ctrl+Shift+T opens the tabs again.", "Ctrl+Shift+W", IC_CLOSE, 0,
      { { 0 } }, 0 },
    { UC_PANE_TAB, "pane", "tab", "Move the tab to the other pane", "Moves the tab to the other pane. With one pane, it makes a new pane.", "", IC_SIDEBAR, 0,
      { { 0 } }, 0 },
    { UC_SPLIT, "split", NULL, "Split view: open or close the other panes",
      "Opens a second pane at the right. With two or more panes, it puts all tabs into the pane with the focus.", "Ctrl+\\", IC_SIDEBAR, 0, { { 0 } }, 0 },
    { UC_SPLIT_RIGHT, "split", "right", "New pane on the right", "Opens a pane at the right of this one, with a copy of the tab.", "Alt+Shift+Right", IC_SIDEBAR, 0,
      { { 0 } }, 0 },
    { UC_SPLIT_LEFT, "split", "left", "New pane on the left", "Opens a pane at the left of this one, with a copy of the tab.", "Alt+Shift+Left", IC_SIDEBAR, 0,
      { { 0 } }, 0 },
    { UC_SPLIT_DOWN, "split", "down", "New pane below", "Opens a pane below this one, with a copy of the tab.", "Alt+Shift+Down", IC_SIDEBAR, 0, { { 0 } }, 0 },
    { UC_SPLIT_UP, "split", "up", "New pane above", "Opens a pane above this one, with a copy of the tab.", "Alt+Shift+Up", IC_SIDEBAR, 0, { { 0 } }, 0 },
    { UC_SELECT_ALL, "select", "all", "Select all", "Selects every item.", "Ctrl+A", IC_CHECK, 0, { { 0 } }, 0 },
    { UC_SELECT_NONE, "select", "none", "Select none", "Clears the selection.", "", IC_CHECK, 0, { { 0 } }, 0 },
    { UC_COPY_PATH, "path", "copy", "Copy as path", "Copies the paths of the selection, or of this folder, as text.", "Ctrl+Shift+C", IC_LINK, SEL,
      { PATHS("items") }, 1 },
    { UC_COPY_FOLDER_PATH, "path", "folder", "Copy folder path", "Copies the path of this folder as text.", "", IC_LINK, 0, { { 0 } }, 0 },
    { UC_PROPERTIES, "properties", NULL, "Properties", "Shows the " W_OS " properties of the selection, or of this folder.", "Alt+Enter", IC_INFO, SEL,
      { PATHS("items") }, 1 },
    { UC_FOLDER_PROPERTIES, "properties", "folder", "Folder properties", "Shows the " W_OS " properties of this folder.", "", IC_INFO, 0, { { 0 } }, 0 },
    { UC_SHARE, "share", NULL, "Share the selection", "Shows the " W_OS " share sheet for the selected files.", "", IC_SHARE, SEL, { { 0 } }, 0 },
    { UC_PIN_ADD, "pin", "add", "Pin to sidebar", "Pins this folder, or the folder you name, to the sidebar.", "", IC_PIN, 0, { FOLDER_OPT("folder") }, 1 },
    { UC_PIN_REMOVE, "pin", "remove", "Unpin from sidebar", "Removes this folder, or the folder you name, from the sidebar.", "", IC_UNPIN, 0,
      { FOLDER_OPT("folder") }, 1 },
    { UC_PIN_UP, "pin", "up", "Move the pinned folder up", "Moves a pinned folder up in the sidebar.", "", IC_CHEVRON_U, CMD_NO_PALETTE,
      { FOLDER_OPT("folder") }, 1 },
    { UC_PIN_DOWN, "pin", "down", "Move the pinned folder down", "Moves a pinned folder down in the sidebar.", "", IC_CHEVRON_D, CMD_NO_PALETTE,
      { FOLDER_OPT("folder") }, 1 },
    { UC_PIN_REPLACE, "pin", "replace", "Replace the pinned folder", "Replaces a pinned folder in the sidebar with a different folder.", "",
      IC_REFRESH, CMD_NO_PALETTE, { FOLDER_OPT("folder") }, 1 },

    /* archives */
    { UC_FOLDER_ICON, "icon", NULL, "Change icon\xE2\x80\xA6", "Changes the icon of the selected folders, or this folder, in Conqueror.",
      "", IC_COLOR, SEL, { PATHS("folders") }, 1 },
    { UC_COVER_ADD, "cover", "add", "Add cover art\xE2\x80\xA6",
      "Shows a picture as the cover of the selected songs, in Conqueror and in its player. The music files don't change.", "", IC_PICTURES, SEL, { PATHS("songs") }, 1 },
    { UC_COVER_REMOVE, "cover", "remove", "Remove cover art", "Removes the cover art that you added to the selected songs.",
      "", IC_DELETE, SEL, { PATHS("songs") }, 1 },
    { UC_ARC_ZIP, "archive", "zip", "Quick ZIP", "Puts the selection in a new ZIP file after you review it.", "", IC_ZIP, CHG | SEL, { { 0 } }, 0 },
    { UC_ARC_7Z, "archive", "7z", "Quick 7z", "Puts the selection in a new 7z file after you review it.", "", IC_ZIP, CHG | SEL, { { 0 } }, 0 },
    { UC_ARC_COMPRESS, "archive", "compress", "Compress\xE2\x80\xA6", "Shows all options for a new archive of the selection.", "", IC_ZIP, CHG | SEL, { { 0 } }, 0 },
    { UC_ARC_ADD, "archive", "add", "Add files\xE2\x80\xA6", "Adds files to the open ZIP or 7z archive.", "", IC_ADD, CHG, { { 0 } }, 0 },
    { UC_ARC_EXTRACT, "archive", "extract", "Extract all\xE2\x80\xA6", "Asks for a destination, then extracts the open archive.", "", IC_DOWNLOAD, CHG, { { 0 } }, 0 },
    { UC_ARC_EXTRACT_SEL, "archive", "extract-selected", "Extract selected\xE2\x80\xA6", "Extracts the selected entries of the open archive.", "", IC_DOWNLOAD, CHG | SEL, { { 0 } }, 0 },
    { UC_ARC_TEST, "archive", "test", "Test integrity", "Reads every entry of the open archive to find damage.", "", IC_CHECK, 0, { { 0 } }, 0 },
    { UC_ARC_RENAME, "archive", "rename", "Rename entry", "Renames the selected entry of the open archive.", "", IC_RENAME, CHG | SEL | CMD_NO_PALETTE, { { 0 } }, 0 },
    { UC_ARC_DELETE, "archive", "delete", "Delete entries", "Deletes the selected entries of the open archive. Asks first.", "", IC_DELETE,
      CHG | SEL | CMD_NO_PALETTE, { { 0 } }, 0 },
    { UC_ARC_EXTRACT_HERE, "archive", "extract-here", "Extract here", "Extracts the archive into the folder that contains it.", "", IC_DOWNLOAD, CHG, { { 0 } }, 0 },
    { UC_ARC_EXTRACT_TO, "archive", "extract-to", "Extract to subfolder", "Extracts the archive into a folder with the archive's name.", "", IC_DOWNLOAD, CHG, { { 0 } }, 0 },
    { UC_ARC_EXTRACT_SMART, "archive", "extract-smart", "Smart extract", "Extracts here if the archive has one top-level item. Otherwise, extracts into a subfolder.", "", IC_DOWNLOAD, CHG, { { 0 } }, 0 },
    { UC_ARC_CONVERT, "archive", "convert", "Convert archive\xE2\x80\xA6", "Converts the archive to ZIP, 7z, tar.gz, tar.bz2 or tar.xz.", "", IC_ZIP, CHG, { { 0 } }, 0 },
    { UC_ARC_INFO, "archive", "info", "Archive info\xE2\x80\xA6", "Shows format, compression ratio, encryption, comments, and safety details for the archive.", "", IC_INFO, 0, { { 0 } }, 0 },
    { UC_ARC_COMMENT, "archive", "comment", "Archive comment\xE2\x80\xA6", "Views or edits the comment stored in a ZIP archive.", "", IC_DOC, CHG, { { 0 } }, 0 },
    { UC_ARC_REPAIR, "archive", "repair", "Repair ZIP archive\xE2\x80\xA6", "Rebuilds the file list of a damaged ZIP in a new file.", "", IC_WARN, CHG, { { 0 } }, 0 },
    { UC_ARC_MKDIR, "archive", "mkdir", "New folder in archive", "Creates an empty folder inside the open ZIP, 7z, or tar archive.", "", IC_ADD, CHG, { { 0 } }, 0 },
    { UC_ARC_SPLIT, "archive", "split", "Split file\xE2\x80\xA6", "Splits a file into .001, .002 and later parts of a size you choose.", "", IC_ZIP, CHG | SEL, { { 0 } }, 0 },
    { UC_ARC_COMBINE, "archive", "combine", "Combine files\xE2\x80\xA6", "Joins the .001, .002 and later parts back into one file.", "", IC_ZIP, CHG | SEL, { { 0 } }, 0 },
    { UC_ARC_BENCHMARK, "archive", "benchmark", "Archive benchmark\xE2\x80\xA6", "Measures how fast 7-Zip LZMA2 compresses and decompresses on this PC.", "", IC_INFO, 0, { { 0 } }, 0 },
    { UC_ARC_PASSWORDS, "archive", "passwords", "Session passwords\xE2\x80\xA6", "Manages the passwords kept until Conqueror closes.", "", IC_LOCK, 0, { { 0 } }, 0 },
    { UC_ARC_HASH, "archive", "hash", "Checksums and hashes", "Shows the MD5, SHA-1 and SHA-256 hashes of the archive or selection.", "", IC_CHECK, 0, { { 0 } }, 0 },

    /* search */
    { UC_FIND, "search", "here", "Search this folder", "Searches this folder for the text.", "Ctrl+F", IC_SEARCH, 0,
      { { "text", CMD_ARG_TEXT, true, true, NULL } }, 1 },
    { UC_EVERYWHERE, "search", "everywhere", "Search selected folders", "Searches the global search folders for the text.", "Ctrl+Shift+F",
      IC_SEARCH, 0, { { "text", CMD_ARG_TEXT, true, true, NULL } }, 1 },
    { UC_CONTENTS, "search", "contents", "Search inside files", "Searches the text inside the files of this folder.", "", IC_DOC, 0, { { 0 } }, 0 },
    { UC_SEARCH_CLOUD, "search", "cloud", "Search online-only files too", "Searches inside online-only files too. Asks first.", "", IC_SEARCH, 0,
      { { 0 } }, 0 },
    { UC_SEARCH_INCLUDE, "search", "include", "Include this folder in global search", "Adds this folder, or the folder you name, to global search.",
      "", IC_SEARCH, CMD_NO_PALETTE, { FOLDER_OPT("folder") }, 1 },
    { UC_SEARCH_EXCLUDE, "search", "exclude", "Remove from global search", "Removes this folder, or the folder you name, from global search.",
      "", IC_SEARCH, CMD_NO_PALETTE, { FOLDER_OPT("folder") }, 1 },
    { UC_INDEX_PAUSE, "index", "pause", "Pause or resume local indexing", "Pauses or resumes the local search index.", "", IC_SEARCH, 0, { { 0 } }, 0 },
    { UC_INDEX_REBUILD, "index", "rebuild", "Rebuild local search index", "Builds the local search index again.", "", IC_REFRESH, 0, { { 0 } }, 0 },
    { UC_INDEX_DRIVES, "index", "drives", "Turn the index of all drives on or off", "Keeps the names on all NTFS drives, so that a search needs no walk through the folders.", "", IC_SEARCH, 0, { { 0 } }, 0 },
    { UC_INDEX_REMOVE, "index", "remove", "Remove local search index", "Removes the local search index and pauses indexing.", "", IC_DELETE, 0,
      { { 0 } }, 0 },

    /* view */
    { UC_VIEW_DETAILS, "view", "details", "View as details", "Shows the items as rows with columns.", "", IC_LIST, 0, { { 0 } }, 0 },
    { UC_VIEW_LIST, "view", "list", "View as list", "Shows the items as a compact list.", "", IC_LIST, 0, { { 0 } }, 0 },
    { UC_MAP_FILES, "tree", "files", "Tree: toggle file list", "Switches between the map and files by size.", "", IC_LIST, 0, { { 0 } }, 0 },
    { UC_MAP_CLEAN, "tree", "clean", "Tree: space to clean", "Marks the items that Clean can remove.", "", IC_DELETE, 0, { { 0 } }, 0 },
    { UC_MAP_LESS, "tree", "less", "Tree: fewer levels", "Shows fewer folder levels.", "", IC_TILES, 0, { { 0 } }, 0 },
    { UC_MAP_MORE, "tree", "more", "Tree: more levels", "Shows more folder levels.", "", IC_TILES, 0, { { 0 } }, 0 },
    { UC_MAP_UP, "tree", "up", "Tree: up one level", "Shows the parent folder.", "", IC_UP, 0, { { 0 } }, 0 },
    { UC_MAP_RESET, "tree", "reset", "Tree: reset zoom", "Goes back to the scanned folder.", "", IC_HOME, 0, { { 0 } }, 0 },
    { UC_MAP_ZOOM, "tree", "zoom", "Tree: zoom in", "Zooms into the selected folder.", "", IC_SEARCH, 0, { { 0 } }, 0 },
    { UC_MAP_REVEAL, "tree", "reveal", "Tree: show in folder", "Shows the selected item in the tab.", "", IC_OPEN, 0, { { 0 } }, 0 },
    { UC_MAP_SCAN, "tree", "scan", "Tree: scan again", "Scans the folder again to update disk usage.", "", IC_REFRESH,
      0, { { 0 } }, 0 },
    { UC_VIEW_TREE, "view", "tree", "Tree view", "Shows disk usage by folder, file size and type.", "", IC_TILES, 0, { { 0 } }, 0 },
    { UC_VIEW_TILES, "view", "thumbnails", "View as thumbnails", "Shows the items as thumbnails.", "", IC_TILES, 0, { { 0 } }, 0 },
    { UC_VIEW_CONTENT, "view", "content", "View as content", "Shows each item with its type, date and size on two lines.", "",
      IC_LIST, 0, { { 0 } }, 0 },
    { UC_ICONS_MEDIUM, "view", "medium", "Medium icons", "Shows the items as thumbnails with medium pictures.", "", IC_TILES, 0, { { 0 } }, 0 },
    { UC_ICONS_LARGE, "view", "large", "Large icons", "Shows the items as thumbnails with large pictures.", "", IC_TILES, 0, { { 0 } }, 0 },
    { UC_ICONS_EXTRA_LARGE, "view", "extralarge", "Extra large icons", "Shows the items as thumbnails with extra large pictures.", "",
      IC_TILES, 0, { { 0 } }, 0 },
    { UC_GROUP_NONE, "group", "none", "Group by: none", "Shows the items in one list, with no groups.", "", IC_LIST, 0, { { 0 } }, 0 },
    { UC_GROUP_NAME, "group", "name", "Group by name", "Puts the items in groups by the first letter of the name.", "", IC_LIST, 0,
      { { 0 } }, 0 },
    { UC_GROUP_TYPE, "group", "type", "Group by type", "Puts the items in groups by their type.", "", IC_LIST, 0, { { 0 } }, 0 },
    { UC_GROUP_DATE, "group", "date", "Group by date modified", "Puts the items in groups by the date they changed.", "", IC_LIST, 0,
      { { 0 } }, 0 },
    { UC_GROUP_SIZE, "group", "size", "Group by size", "Puts the items in groups by their size.", "", IC_LIST, 0, { { 0 } }, 0 },
    { UC_GROUP_RATING, "group", "rating", "Group by rating", "Puts the items in groups by their star rating.", "", IC_LIST, 0,
      { { 0 } }, 0 },
    { UC_GROUP_TAKEN, "group", "taken", "Group by date taken", "Puts photos and videos in groups by the month they were taken.", "",
      IC_LIST, 0, { { 0 } }, 0 },
    { UC_CHECK_BOXES, "show", "checkboxes", "Item check boxes", "Shows or hides a check box on each item, to select items.", "",
      IC_CHECK, 0, { { 0 } }, 0 },
    { UC_VIEWS_FOLDER, "views", "folder", "Save view for this folder", "Keeps this view for this folder.", "", IC_VIEW, 0, { { 0 } }, 0 },
    { UC_VIEWS_SUBFOLDERS, "views", "subfolders", "Save view for this folder and subfolders", "Keeps this view for this folder and its subfolders.",
      "", IC_VIEW, 0, { { 0 } }, 0 },
    { UC_VIEWS_ALL, "views", "all", "Save view for all folders", "Keeps this view for all folders.", "", IC_VIEW, 0, { { 0 } }, 0 },
    { UC_VIEWS_INHERIT, "views", "inherit", "Use inherited view", "Removes the view of this folder, so it uses the view above it.", "", IC_VIEW, 0,
      { { 0 } }, 0 },
    { UC_SORT_NAME, "sort", "name", "Sort by name", "Sorts the items by name.", "", IC_SORT, 0, { ORDER }, 1 },
    { UC_SORT_DATE, "sort", "date", "Sort by date modified", "Sorts the items by the date they changed.", "", IC_SORT, 0, { ORDER }, 1 },
    { UC_SORT_TYPE, "sort", "type", "Sort by type", "Sorts the items by type.", "", IC_SORT, 0, { ORDER }, 1 },
    { UC_SORT_SIZE, "sort", "size", "Sort by size", "Sorts the items by size.", "", IC_SORT, 0, { ORDER }, 1 },
    { UC_SORT_RATING, "sort", "rating", "Sort by rating", "Sorts the items by their star rating.", "", IC_SORT, 0, { ORDER }, 1 },
    { UC_SORT_DIMS, "sort", "dimensions", "Sort by dimensions", "Sorts pictures and videos by their number of pixels.", "", IC_SORT, 0, { ORDER }, 1 },
    { UC_SORT_TAKEN, "sort", "taken", "Sort by date taken", "Sorts photos and videos by the date they were taken.", "", IC_SORT, 0, { ORDER }, 1 },
    { UC_SORT_WATCHED, "sort", "watched", "Sort by last watched", "Puts the videos you watched last first.", "", IC_SORT, 0, { { 0 } }, 0 },
    { UC_SORT_ASC, "sort", "ascending", "Sort ascending", "Keeps the sort column and sorts from low to high.", "", IC_SORT, 0, { { 0 } }, 0 },
    { UC_SORT_DESC, "sort", "descending", "Sort descending", "Keeps the sort column and sorts from high to low.", "", IC_SORT, 0, { { 0 } }, 0 },
    { UC_SHOW_PREVIEW, "show", "preview", "Show or hide the preview pane", "Shows or hides the preview pane.", "Alt+P", IC_PREVIEW, 0, { { 0 } }, 0 },
    { UC_SHOW_DETAILS, "show", "details", "Show or hide the details pane", "Shows or hides the details pane.", "Alt+Shift+P", IC_INFO, 0, { { 0 } }, 0 },
    { UC_SHOW_SIDEBAR, "show", "sidebar", "Show or hide the sidebar", "Shows or hides the sidebar.", "", IC_SIDEBAR, 0, { { 0 } }, 0 },
    { UC_SHOW_HIDDEN, "show", "hidden", "Show or hide hidden items", "Shows or hides hidden items.", "", IC_EYE, 0, { { 0 } }, 0 },
    { UC_SHOW_EXT, "show", "extensions", "Show or hide file name extensions", "Shows or hides the extensions of file names, such as .txt.", "", IC_DOC, 0, { { 0 } }, 0 },
    { UC_SHOW_LENGTH, "show", "length", "Show or hide the video Length column", "Shows or hides the video Length column.", "", IC_VIEW, 0, { { 0 } }, 0 },
    { UC_SHOW_RATING, "show", "rating", "Show or hide the Rating column", "Shows or hides the star rating of pictures, videos and songs in Details.", "", IC_VIEW, 0, { { 0 } }, 0 },
    { UC_SHOW_DIMS, "show", "dimensions", "Show or hide the Dimensions column", "Shows or hides the size in pixels of pictures and videos in Details.", "", IC_VIEW, 0, { { 0 } }, 0 },
    { UC_SHOW_TAKEN, "show", "taken", "Show or hide the Date taken column", "Shows or hides the date of photos and videos in Details.", "", IC_VIEW, 0, { { 0 } }, 0 },
    { UC_SHOW_UNFINISHED, "show", "unfinished", "Continue watching: show or hide unfinished videos", "Shows only the videos you didn't finish, or all items.",
      "", IC_PLAY, 0, { { 0 } }, 0 },
    { UC_RESTORE, "restore", NULL, "Restore previous session at start: on or off", "Sets whether your tabs open again when Conqueror starts.",
      "", IC_REFRESH, 0, { { 0 } }, 0 },
    { UC_ABOUT, "about", NULL, "About Conqueror", "Shows the version, the licenses and the updates.", "", IC_INFO, 0, { { 0 } }, 0 },
#ifndef __APPLE__
    { UC_UPDATE, "update", NULL, "Check for updates", "Looks for a new version of Conqueror on GitHub.", "", IC_REFRESH, 0, { { 0 } }, 0 },
#endif
    { UC_SETTINGS, "settings", NULL, "Settings", "Opens Settings, or finds a setting by its words.", "Ctrl+,", IC_SETTINGS, 0,
      { { "text", CMD_ARG_TEXT, true, true, NULL } }, 1 },
    { UC_HISTORY_CLEAR, "history", "clear", "Clear history: recent locations, searches, closed tabs, commands",
      "Lets you clear recent locations, searches, closed tabs and commands.", "", IC_HISTORY, 0, { { 0 } }, 0 },
    { UC_SIZE_CALC, "sizes", "calculate", "Calculate now", "Calculates the sizes of the selected folders.", "", IC_REFRESH, 0, { { 0 } }, 0 },
    { UC_SIZE_RECALC, "sizes", "recalculate", "Recalculate", "Calculates the sizes of the selected folders again.", "", IC_REFRESH, 0, { { 0 } }, 0 },
    { UC_SIZE_AUTO, "sizes", "auto", "Calculate folder sizes automatically: on or off", "Sets whether folder sizes are calculated automatically.",
      "", IC_FOLDER, 0, { { 0 } }, 0 },
    { UC_SIZE_DEC, "sizes", "decimal", "Sizes: 1 KB = 1,000 bytes", "Shows sizes with 1 KB as 1,000 bytes.", "", IC_VIEW, 0, { { 0 } }, 0 },
    { UC_SIZE_BIN, "sizes", "binary", "Sizes: 1 KB = 1,024 bytes" W_AS_EXPLORER, "Shows sizes with 1 KB as 1,024 bytes" W_AS_EXPLORER_DOES ".", "",
      IC_VIEW, 0, { { 0 } }, 0 },
    { UC_LIQUID, "appearance", "liquid", "Appearance: Liquid", "Uses the Liquid appearance.", "", IC_COLOR, 0, { { 0 } }, 0 },
    { UC_NEXUS, "appearance", "nexus", "Appearance: Nexus", "Uses dark panels and bright folder tiles.", "", IC_COLOR, 0, { { 0 } }, 0 },
    { UC_NORMAL, "appearance", "normal", "Appearance: Normal", "Uses the Normal appearance" W_LIKE_EXPLORER ".", "", IC_COLOR, 0, { { 0 } }, 0 },
    { UC_THEME_USE, "appearance", "use", "Use a theme", "Uses a theme by its name: :appearance use Ember.", "", IC_COLOR, 0,
      { { "theme", CMD_ARG_TEXT, false, true, NULL } }, 1 },
    { UC_THEME_UNDO, "appearance", "back", "Go back to the last appearance", "Uses the appearance or theme from before the last change.",
      "", IC_COLOR, 0, { { 0 } }, 0 },
    { UC_THEME_SAVE, "appearance", "save", "Save the appearance as a theme", "Saves the appearance with your changes as a theme with this name.",
      "", IC_COLOR, 0, { { "name", CMD_ARG_TEXT, false, true, NULL } }, 1 },
    { UC_THEME_IMPORT, "appearance", "import", "Import a theme", "Checks a theme file, copies it to your themes and uses it.", "",
      IC_COLOR, 0, { { "file", CMD_ARG_PATH, true, false, NULL } }, 1 },
    { UC_THEME_EXPORT, "appearance", "export", "Export the theme", "Writes the theme in use as a file in Downloads.", "", IC_COLOR, 0,
      { { 0 } }, 0 },
    { UC_THEME_TRY, "appearance", "try", "Try a theme file",
      "Uses a theme file where it is and reads it again each time you save it. A restart goes back to your theme.", "", IC_COLOR, 0,
      { { "file", CMD_ARG_PATH, false, false, NULL } }, 1 },
    { UC_THEME_FOLDER, "appearance", "folder", "Open the themes folder", "Opens the folder with your themes.", "", IC_FOLDER, 0,
      { { 0 } }, 0 },
    { UC_DARK, "theme", "dark", "Theme: dark", "Uses the dark theme.", "", IC_COLOR, 0, { { 0 } }, 0 },
    { UC_LIGHT, "theme", "light", "Theme: light", "Uses the light theme.", "", IC_COLOR, 0, { { 0 } }, 0 },
    { UC_FOLLOW, "theme", "system", "Theme: follow " W_OS, "Uses the theme of " W_OS ".", "", IC_COLOR, 0, { { 0 } }, 0 },
    { UC_CLEAR, "glass", "clear", "Glass: clear", "Makes the glass clear.", "", IC_COLOR, 0, { { 0 } }, 0 },
    { UC_FROST, "glass", "frosted", "Glass: frosted", "Makes the glass frosted.", "", IC_COLOR, 0, { { 0 } }, 0 },
    { UC_ICON_GRAPHITE, "icon", "graphite", "App icon: graphite", "Shows the graphite app icon.", "", IC_COLOR, 0, { { 0 } }, 0 },
    { UC_ICON_AMBER, "icon", "amber", "App icon: amber", "Shows the amber app icon.", "", IC_COLOR, 0, { { 0 } }, 0 },
    { UC_ICON_TEAL, "icon", "teal", "App icon: teal", "Shows the teal app icon.", "", IC_COLOR, 0, { { 0 } }, 0 },

    /* video */
    { UC_PLAY, "play", NULL, "Play or resume the video", "Plays the selected video from where you stopped, in " W_PLAYERS ".", "", IC_PLAY, SEL,
      { { "player", CMD_ARG_CHOICE, true, false, player_choices } }, 1 },
    { UC_PLAY_OVER, "play", "over", "Start the video over", "Plays the selected video from the start.", "", IC_START_OVER, SEL, { { 0 } }, 0 },
    { UC_PRIVATE, "private", NULL, "Private playback: on or off", "Sets whether new videos are kept out of Continue watching.", "", IC_PLAY, 0,
      { { 0 } }, 0 },
    { UC_PLAYER_MPV, "player", "mpv", "Play videos in mpv", "Plays videos in mpv.", "", IC_PLAY, 0, { { 0 } }, 0 },
    { UC_PLAYER_VLC, "player", "vlc", "Play videos in VLC", "Plays videos in VLC.", "", IC_PLAY, 0, { { 0 } }, 0 },
    { UC_PLAYER_LOCATE, "player", "locate", "Locate mpv", "Chooses the mpv app to use.", "", IC_PLAY, 0, { { 0 } }, 0 },
    { UC_WATCHED, "watched", "mark", "Mark watched", "Marks the selected videos as watched.", "", IC_CHECK, SEL, { { 0 } }, 0 },
    { UC_UNWATCH, "watched", "clear", "Clear progress", "Clears the watch progress of the selected videos.", "", IC_HISTORY, SEL, { { 0 } }, 0 },

    { UC_HELP, "help", NULL, "Help", "Shows the commands, or the help of one command.", "", IC_INFO, CMD_NO_PALETTE,
      { { "command", CMD_ARG_TEXT, true, false, NULL } }, 1 },

    /* rules (ui_rules.c) */
    { UC_RUN, "run", NULL, "Run a rule now", "Runs the rule you name. If the rule needs a dry run, shows it first.", "", IC_PLAY,
      CHG | CMD_NO_PALETTE, { { "rule", CMD_ARG_TEXT, false, true, NULL } }, 1 },
    { UC_RULES_SHOW, "rules", "show", "Show rules", "Shows the rules and their state.", "", IC_LIST, 0, { { 0 } }, 0 },
    { UC_RULES_LOG, "rules", "log", "Show the run log of rules", "Shows what the rules did.", "", IC_HISTORY, 0, { { 0 } }, 0 },
    { UC_RULES_PAUSE, "rules", "pause", "Pause all rules", "Pauses all rules. Their events aren't kept.", "", IC_PLAY, 0, { { 0 } }, 0 },
    { UC_RULES_RESUME, "rules", "resume", "Resume all rules", "Lets the rules run again.", "", IC_PLAY, 0, { { 0 } }, 0 },
    { UC_RULES_RELOAD, "rules", "reload", "Reload rules", "Reads the rules folder again.", "", IC_REFRESH, 0, { { 0 } }, 0 },
    { UC_RULES_FOLDER, "rules", "folder", "Open the rules folder", "Opens the rules folder in a new tab.", "", IC_FOLDER, 0, { { 0 } }, 0 },
    { UC_RULES_NEW, "rules", "new", "New rule", "Makes a new rules file from a short example and opens its folder.", "", IC_ADD, CHG,
      { { 0 } }, 0 },
    { UC_NOTIFY, "notify", NULL, "Show a message", "Shows the text as a message.", "", IC_INFO, CMD_IN_RULES | CMD_NO_PALETTE,
      { { "text", CMD_ARG_TEXT, false, true, NULL } }, 1 },

    /* the code editor (ui_coder.c); the keys act only while the workspace is shown or an editor has the focus */
    { UC_CODER, "coder", NULL, "Open the editor", "Opens the editor, or opens the file that you name in it.", "", IC_DOC, 0,
      { { "file", CMD_ARG_PATH, true, false, NULL } }, 1 },
    { UC_CODER_SAVE, "coder", "save", "Save", "Saves the document.", "Ctrl+S", IC_DOC, 0, { { 0 } }, 0 },
    { UC_CODER_NEW, "coder", "new", "New document", "Opens an empty document in the editor.", "Ctrl+N", IC_ADD, 0, { { 0 } }, 0 },
    { UC_CODER_SAVE_AS, "coder", "save-as", "Save as", "Saves the document to a different file.", "Ctrl+Shift+S", IC_DOC, 0,
      { { "file", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_CODER_SAVE_ALL, "coder", "save-all", "Save all", "Saves all documents that have changes.", "", IC_DOC, 0, { { 0 } }, 0 },
    { UC_CODER_COMPLETE, "coder", "complete", "Complete the word", "Shows the words that can follow at the caret.", "Ctrl+Space", IC_LIST, 0,
      { { 0 } }, 0 },
    { UC_CODER_COMPLETE_AUTO, "coder", "complete-auto", "Completions while you type", "Turns the list of completions while you type on or off.", "",
      IC_LIST, 0, { { 0 } }, 0 },
    { UC_CODER_TRUST, "coder", "trust", "Language server", "Shows the language server of the document, and if you trust its folder.", "", IC_LOCK, 0,
      { { 0 } }, 0 },
    { UC_CODER_PROBLEMS, "coder", "problems", "Problems", "Shows or hides the list of problems in the open documents.", "", IC_WARN, 0,
      { { 0 } }, 0 },
    { UC_CODER_PROBLEM, "coder", "next-problem", "Next problem", "Goes to the next problem of the document.", "F8", IC_LIST, 0,
      { { 0 } }, 0 },
    { UC_CODER_PROBLEM_BACK, "coder", "previous-problem", "Previous problem", "Goes to the problem before this one.", "Shift+F8", IC_LIST, 0,
      { { 0 } }, 0 },
    { UC_CODER_HOVER, "coder", "info", "Show information", "Shows the type and the help of the name at the caret.", "Ctrl+Shift+Space", IC_INFO, 0,
      { { 0 } }, 0 },
    { UC_CODER_DEFINITION, "coder", "definition", "Go to definition", "Goes to the place that defines the name at the caret.", "F12", IC_LINK, 0,
      { { 0 } }, 0 },
    { UC_CODER_REFERENCES, "coder", "references", "Find references", "Lists the places that use the name at the caret.", "Shift+F12", IC_LIST, 0,
      { { 0 } }, 0 },
    { UC_CODER_RENAME, "coder", "rename", "Rename symbol", "Changes the name at the caret in all files that use it. Shows the changes first.", "F2", IC_RENAME, 0,
      { { 0 } }, 0 },
    { UC_CODER_FORMAT, "coder", "format", "Format document", "Formats the document with its language server.", "Alt+Shift+F", IC_LIST, 0,
      { { 0 } }, 0 },
    { UC_CODER_BACK, "coder", "back", "Go back in the editor", "Returns to the place before the last jump.", "Alt+Left", IC_BACK, 0,
      { { 0 } }, 0 },
    { UC_CODER_SPLIT, "coder", "split", "Side by side", "Shows the next document at the right of this one, or only this one again.", "Ctrl+\\", IC_LIST, 0,
      { { 0 } }, 0 },
    { UC_CODER_STICKY, "coder", "sticky", "Keep function at the top", "Keeps the first line of the function or the class at the top while you scroll, or not.", "", IC_LIST, 0,
      { { 0 } }, 0 },
    { UC_CODER_FOLD, "coder", "fold", "Fold", "Hides the lines of the block at the caret.", "Ctrl+Shift+[", IC_LIST, 0,
      { { 0 } }, 0 },
    { UC_CODER_UNFOLD, "coder", "unfold", "Unfold", "Shows the lines that the line at the caret hides.", "Ctrl+Shift+]", IC_LIST, 0,
      { { 0 } }, 0 },
    { UC_CODER_FOLD_ALL, "coder", "fold-all", "Fold all", "Hides the lines of all blocks in the document.", "", IC_LIST, 0,
      { { 0 } }, 0 },
    { UC_CODER_UNFOLD_ALL, "coder", "unfold-all", "Unfold all", "Shows all lines of the document.", "", IC_LIST, 0,
      { { 0 } }, 0 },
    { UC_CODER_BOOKMARK, "coder", "bookmark", "Add or remove bookmark", "Puts a bookmark in the line of the caret, or removes it.", "Ctrl+F2", IC_PIN, 0,
      { { 0 } }, 0 },
    { UC_CODER_BOOKMARK_NEXT, "coder", "next-bookmark", "Next bookmark", "Goes to the next bookmark of the document.", "Alt+F2", IC_PIN, 0,
      { { 0 } }, 0 },
    { UC_CODER_BOOKMARK_BACK, "coder", "previous-bookmark", "Previous bookmark", "Goes to the bookmark before this line.", "Alt+Shift+F2", IC_PIN, 0,
      { { 0 } }, 0 },
    { UC_CODER_BOOKMARKS, "coder", "bookmarks", "Bookmarks", "Lists the bookmarks of all files.", "", IC_PIN, 0,
      { { 0 } }, 0 },
    { UC_CODER_FORMAT_SAVE, "coder", "format-on-save", "Format on save", "Turns the format of a document at each save on or off.", "", IC_DOC, 0,
      { { 0 } }, 0 },
    { UC_CODER_TRIM_SAVE, "coder", "trim-on-save", "Remove spaces at line ends on save", "Turns the removal of spaces at line ends at each save on or off.", "", IC_DOC, 0,
      { { 0 } }, 0 },
    { UC_CODER_NEWLINE_SAVE, "coder", "newline-on-save", "End with a new line on save", "Turns the new line at the end of the text at each save on or off.", "", IC_DOC, 0,
      { { 0 } }, 0 },
    { UC_CODER_BLAME, "coder", "blame", "Last change of the line", "Shows who changed the line of the caret last, or not (Git).", "", IC_INFO, 0,
      { { 0 } }, 0 },
    { UC_CODER_PREVIEW, "coder", "preview", "Markdown preview", "Shows or hides the preview of a Markdown document next to its text.", "Ctrl+Shift+V", IC_VIEW, 0,
      { { 0 } }, 0 },
    { UC_CODER_RUN, "coder", "run", "Run file", "Saves the document and runs it in the terminal.", "F5", IC_CMD, 0,
      { { 0 } }, 0 },
    { UC_CODER_CLOSE, "coder", "close", "Close document", "Closes the document. Asks first if the document has changes.",
      "Ctrl+W", IC_CLOSE, 0, { { 0 } }, 0 },
    { UC_CODER_NEXT, "coder", "next", "Next document", "Shows the next document.", "Ctrl+PgDn", IC_FORWARD, 0, { { 0 } }, 0 },
    { UC_CODER_PREVIOUS, "coder", "previous", "Previous document", "Shows the previous document.", "Ctrl+PgUp", IC_BACK, 0,
      { { 0 } }, 0 },
    { UC_CODER_FIND, "coder", "find", "Find in document", "Opens the find bar of the document.", "Ctrl+F", IC_SEARCH, 0,
      { { 0 } }, 0 },
    { UC_CODER_REPLACE, "coder", "replace", "Replace in document", "Opens the replace bar of the document.", "Ctrl+H",
      IC_SEARCH, 0, { { 0 } }, 0 },
    { UC_CODER_GOTO, "coder", "goto", "Go to line", "Moves to the line that you name, or opens the bar for a line number.",
      "Ctrl+G", IC_DOC, 0, { { "line", CMD_ARG_NUMBER, true, false, NULL } }, 1 },
    { UC_CODER_SYMBOL, "coder", "symbol", "Go to symbol", "Shows the symbols of the document.", "Ctrl+Shift+O", IC_LIST, 0,
      { { 0 } }, 0 },
    { UC_CODER_FOLDER, "coder", "folder", "Find in folder", "Searches the text of the files in a folder.", "Ctrl+Shift+F",
      IC_SEARCH, 0, { FOLDER_OPT("folder") }, 1 },
    { UC_CODER_WRAP, "coder", "wrap", "Word wrap", "Turns word wrap on or off.", "Alt+Z", IC_DOC, 0, { { 0 } }, 0 },
    { UC_CODER_MINIMAP, "coder", "minimap", "Minimap", "Shows or hides the minimap.", "", IC_VIEW, 0, { { 0 } }, 0 },
    { UC_CODER_CHANGES, "coder", "changes", "Changed lines", "Shows or hides the marks on added and changed lines.", "", IC_VIEW, 0, { { 0 } }, 0 },
    { UC_CODER_CHANGE, "coder", "next-change", "Next change", "Goes to the next added or changed line.", "Alt+F5", IC_LIST, 0, { { 0 } }, 0 },
    { UC_CODER_CHANGE_BACK, "coder", "previous-change", "Previous change", "Goes to the added or changed line before this one.", "Alt+Shift+F5", IC_LIST, 0, { { 0 } }, 0 },
    { UC_CODER_HEX, "coder", "hex", "Hex view", "Shows the bytes of the file.", "", IC_DOC, 0, { { 0 } }, 0 },
    { UC_CODER_ENCODING, "coder", "encoding", "Save with encoding", "Sets the encoding that the next save uses.", "", IC_DOC, 0,
      { { "encoding", CMD_ARG_CHOICE, true, false, encoding_choices } }, 1 },
    { UC_CODER_REOPEN, "coder", "reopen", "Reopen with encoding", "Reads the file again with the encoding that you name.", "",
      IC_REFRESH, 0, { { "encoding", CMD_ARG_CHOICE, true, false, encoding_choices } }, 1 },
    { UC_CODER_EOL, "coder", "eol", "Line endings", "Sets the line endings that the next save uses.", "", IC_DOC, 0,
      { { "eol", CMD_ARG_CHOICE, true, false, eol_choices } }, 1 },
    { UC_CODER_RELOAD, "coder", "reload", "Reload from disk", "Shows the text of the file on disk. Undo gets your text back.",
      "", IC_REFRESH, 0, { { 0 } }, 0 },
    { UC_CODER_COMPARE, "coder", "compare", "Compare with the file on disk",
      "Shows the differences between the file on disk and the editor.", "", IC_DOC, 0, { { 0 } }, 0 },

    /* the video editor (ui_vedit.c); the keys act only while the workspace shows */
    { UC_EDIT, "edit", NULL, "Edit video", "Opens the video in the video editor. Without a video, it shows the editor.", "",
      IC_VIDEO, SEL, { { "video", CMD_ARG_PATH, true, false, NULL } }, 1 },
    { UC_EDIT_ADD, "edit", "add", "Add clip", "Adds the videos at the end of the timeline.", "", IC_ADD, SEL,
      { PATHS("videos") }, 1 },
    { UC_EDIT_SPLIT, "edit", "split", "Split", "Splits the clip at the playhead.", "S", IC_CUT, 0, { { 0 } }, 0 },
    { UC_EDIT_START, "edit", "start", "Set start", "Removes the part of the clip before the playhead.", "I", IC_BACK, 0,
      { { 0 } }, 0 },
    { UC_EDIT_END, "edit", "end", "Set end", "Removes the part of the clip after the playhead.", "O", IC_FORWARD, 0,
      { { 0 } }, 0 },
    { UC_EDIT_CUT, "edit", "cut", "Cut clip", "Removes the selected clip and keeps it for Paste.", "Ctrl+X", IC_CUT, 0,
      { { 0 } }, 0 },
    { UC_EDIT_COPY, "edit", "copy", "Copy clip", "Keeps a copy of the selected clip for Paste.", "Ctrl+C", IC_COPY, 0,
      { { 0 } }, 0 },
    { UC_EDIT_PASTE, "edit", "paste", "Paste clip", "Puts the kept clip at the playhead.", "Ctrl+V", IC_PASTE, 0, { { 0 } }, 0 },
    { UC_EDIT_DELETE, "edit", "delete", "Delete clip", "Removes the selected clip from the timeline. The file doesn't change.",
      "Delete", IC_DELETE, 0, { { 0 } }, 0 },
    { UC_EDIT_UNDO, "edit", "undo", "Undo edit", "Undoes the last change to the timeline.", "Ctrl+Z", IC_BACK, 0, { { 0 } }, 0 },
    { UC_EDIT_REDO, "edit", "redo", "Redo edit", "Does the undone change again.", "Ctrl+Y", IC_FORWARD, 0, { { 0 } }, 0 },
    { UC_EDIT_PLAY, "edit", "play", "Play or pause", "Plays the edit from the playhead, or pauses it.", "Space", IC_PLAY, 0,
      { { 0 } }, 0 },
    { UC_EDIT_KEYFRAMES, "edit", "keyframes", "Cut on keyframes", "Sets whether each cut moves to a keyframe.", "K", IC_CHECK, 0,
      { { 0 } }, 0 },
    { UC_EDIT_ZOOM, "edit", "zoom", "Zoom the timeline", "Shows more or less time in the timeline.", "", IC_SEARCH, 0,
      { { "zoom", CMD_ARG_CHOICE, false, false, zoom_choices } }, 1 },
    { UC_EDIT_FILTERS, "edit", "filters", "Filters", "Shows or hides the filters.", "F", IC_VIEW, 0, { { 0 } }, 0 },
    { UC_EDIT_CROP, "edit", "crop", "Crop", "Crops the picture to a shape (16:9) or a rectangle. Alone, it removes the crop.", "",
      IC_VIEW, 0, { { "width", CMD_ARG_TEXT, true, false, NULL }, { "height", CMD_ARG_NUMBER, true, false, NULL },
                    { "left", CMD_ARG_NUMBER, true, false, NULL }, { "top", CMD_ARG_NUMBER, true, false, NULL } }, 4 },
    { UC_EDIT_ROTATE, "edit", "rotate", "Rotate", "Turns the picture clockwise.", "", IC_REFRESH, 0,
      { { "degrees", CMD_ARG_CHOICE, true, false, rotate_choices } }, 1 },
    { UC_EDIT_SPEED, "edit", "speed", "Speed", "Sets the speed, from 0.25 to 4.", "", IC_PLAY, 0,
      { { "number", CMD_ARG_NUMBER, true, false, NULL } }, 1 },
    { UC_EDIT_COLOR, "edit", "color", "Color", "Sets the brightness, the contrast and the saturation.", "", IC_COLOR, 0,
      { { "brightness", CMD_ARG_NUMBER, true, false, NULL }, { "contrast", CMD_ARG_NUMBER, true, false, NULL },
        { "saturation", CMD_ARG_NUMBER, true, false, NULL } }, 3 },
    { UC_EDIT_GAIN, "edit", "gain", "Sound gain", "Makes the sound louder or quieter, from -30 to 30 dB.", "", IC_MUSIC, 0,
      { { "dB", CMD_ARG_NUMBER, true, false, NULL } }, 1 },
    { UC_EDIT_FADE, "edit", "fade", "Fades", "Sets the seconds of the fade at the start and at the end.", "", IC_MUSIC, 0,
      { { "in", CMD_ARG_NUMBER, true, false, NULL }, { "out", CMD_ARG_NUMBER, true, false, NULL } }, 2 },
    { UC_EDIT_RESET, "edit", "reset", "Reset filters", "Removes all filters.", "", IC_REFRESH, 0, { { 0 } }, 0 },
    { UC_EDIT_EXPORT, "edit", "export", "Export video", "Shows the export options and makes a new video file.", "Ctrl+E",
      IC_DOWNLOAD, CHG, { { 0 } }, 0 },
    { UC_EDIT_CLOSE, "edit", "close", "Close the video editor", "Closes the edit. Asks first if the edit has changes.",
      "Ctrl+W", IC_CLOSE, 0, { { 0 } }, 0 },
    { UC_EDIT_STOP, "edit", "stop", "Stop export",
      "Stops the running export and removes its temporary files. With \"all\", queued exports stop too.", "",
      IC_CLOSE, 0, { { "all", CMD_ARG_CHOICE, true, false, stop_choices } }, 1 },
    { UC_EDIT_SAVE, "edit", "save", "Save project", "Saves the edit as a project, so you can go on later.", "Ctrl+S", 0xE74E, 0, { { 0 } }, 0 },
    { UC_EDIT_SAVE_AS, "edit", "saveas", "Save project as", "Saves the edit as a new project file.", "Ctrl+Shift+S", 0xE74E, 0, { { 0 } }, 0 },
    { UC_EDIT_RESTORE, "edit", "restore", "Restore the last edit", "Opens the edit that was not saved when Conqueror closed.", "",
      IC_HISTORY, 0, { { 0 } }, 0 },
    { UC_EDIT_SELECT, "edit", "select", "Select clips", "Selects all clips, or none.", "Ctrl+A", IC_CHECK, 0,
      { { "clips", CMD_ARG_CHOICE, true, false, clips_choices } }, 1 },
    { UC_EDIT_MOVE, "edit", "move", "Move clips", "Moves the selected clips one place to the left or to the right.", "Ctrl+Shift+Right",
      IC_FORWARD, 0, { { "side", CMD_ARG_CHOICE, false, false, move_choices } }, 1 },
    { UC_EDIT_STEP, "edit", "step", "Step frames", "Moves the playhead by exact frames. A negative number goes back.", ". ,", IC_FORWARD, 0,
      { { "frames", CMD_ARG_NUMBER, true, false, NULL } }, 1 },
    { UC_EDIT_FLIP, "edit", "flip", "Flip", "Changes left and right, or top and bottom.", "", IC_REFRESH, 0,
      { { "way", CMD_ARG_CHOICE, true, false, flip_choices } }, 1 },
    { UC_EDIT_MUTE, "edit", "mute", "Mute clips", "Removes the sound of the selected clips, or puts it back.", "", 0xE74F, 0,
      { { "switch", CMD_ARG_CHOICE, true, false, switch_choices } }, 1 },
    { UC_EDIT_REVERSE, "edit", "reverse", "Play backwards", "Plays the selected clips from the end to the start.", "", IC_BACK, 0,
      { { "switch", CMD_ARG_CHOICE, true, false, switch_choices } }, 1 },
    { UC_EDIT_STEADY, "edit", "steady", "Less shake", "Removes the shake of the camera from the selected clips.", "", IC_VIDEO, 0,
      { { "switch", CMD_ARG_CHOICE, true, false, switch_choices } }, 1 },
    { UC_EDIT_LOUD, "edit", "loudness", "Same loudness", "Measures the sound and makes the clips equally loud.", "", IC_MUSIC, 0, { { 0 } }, 0 },
    { UC_EDIT_TRANS, "edit", "transition", "Transition", "Sets the change between two clips, and its seconds.", "", IC_LINK, 0,
      { { "kind", CMD_ARG_CHOICE, false, false, transition_choices }, { "seconds", CMD_ARG_NUMBER, true, false, NULL } }, 2 },
    { UC_EDIT_MUSIC, "edit", "music", "Add music", "Puts music below the video.", "", IC_MUSIC, 0, { { "file", CMD_ARG_PATH, true, false, NULL } }, 1 },
    { UC_EDIT_PICTURE, "edit", "picture", "Add picture", "Puts a picture, such as a logo, on top of the video.", "", IC_PICTURES, 0,
      { { "file", CMD_ARG_PATH, true, false, NULL } }, 1 },
    { UC_EDIT_TITLE, "edit", "title", "Add title", "Puts text on the video at the playhead.", "T", 0xE8D2, 0,
      { { "text", CMD_ARG_TEXT, true, true, NULL } }, 1 },
    { UC_EDIT_MARKER, "edit", "marker", "Marker", "Adds or removes a marker at the playhead, or goes to the next one.", "M", IC_PIN, 0,
      { { "go", CMD_ARG_CHOICE, true, false, marker_choices } }, 1 },
    { UC_EDIT_FRAME, "edit", "frame", "Save frame as picture", "Saves the picture at the playhead as a PNG file.", "", 0xE722, CHG, { { 0 } }, 0 },

    /* remote locations (ui_remote.c) */
    { UC_CONNECT, "connect", NULL, "Connect to a server",
      "Opens an SFTP, FTP, FTPS, WebDAV, S3 or SMB server in a new tab. Without an address, asks for one.", "",
      IC_NETWORK, 0, { { "address", CMD_ARG_URL, true, false, NULL } }, 1 },

    /* the Conqueror network (ui_net.c) */
    { UC_NET, "net", NULL, "Conqueror network",
      "Shows your network identity and who can see you. The first time, sets up the network.", "", IC_NETWORK, 0,
      { { 0 } }, 0 },
    { UC_NET_LOCK, "net", "lock", "Lock the network", "Locks your network identity until you enter the password.", "",
      IC_LOCK, 0, { { 0 } }, 0 },
    { UC_NET_RECOVERY, "net", "recovery", "Save a network recovery file",
      "Saves a recovery file for your network identity in Documents. Asks for the password first.", "", IC_LOCK, 0,
      { { 0 } }, 0 },
    { UC_NET_RESTORE, "net", "restore", "Restore the network identity",
      "Restores your network identity from a recovery file and its code, with a new password.", "", IC_RESTORE, 0,
      { { 0 } }, 0 },
    { UC_NET_RESET, "net", "reset", "Reset the network identity",
      "Removes your network identity. Your contacts must pair again. Asks first.", "", IC_WARN, 0, { { 0 } }, 0 },
    { UC_NET_FORGET, "net", "forget", "Forget a paired computer",
      "Removes a computer from your contacts. To send to it again, pair again. Asks for the password first.", "", IC_DELETE, 0,
      { { "computer", CMD_ARG_TEXT, false, true, NULL } }, 1 },
    { UC_SEND, "send", NULL, "Send to a paired computer",
      "Sends the selection, or the files you name, to a paired computer on the Conqueror network. It can accept or decline.",
      "", IC_SHARE, SEL, { { "computer", CMD_ARG_TEXT, false, false, NULL }, PATHS("files") }, 2 },
    { UC_NET_SHARE, "net", "share", "Share a folder on the network",
      "Shares this folder with paired computers and guests. You choose who can read it and who can change it.", "",
      IC_SHARE, 0, { { 0 } }, 0 },
    { UC_NET_JOIN, "net", "join", "Join a share with a guest code",
      "Opens a share of another computer with the guest code that its owner gave you.", "", IC_LINK, 0,
      { { "computer", CMD_ARG_TEXT, true, false, NULL }, { "code", CMD_ARG_TEXT, true, true, NULL } }, 2 },
    { UC_NET_ADD, "net", "add", "Add a computer by its address",
      "Finds a Conqueror computer by its address when discovery can't reach it, for example on Tailscale or ZeroTier.",
      "", IC_NETWORK, 0, { { "address", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_ON, "on", NULL, "Run a command on a paired computer",
      "Sends a command to a paired computer. It runs only if you've allowed this PC to run it there. "
      "\"command @computer\" does the same.", "", IC_NETWORK, CMD_IN_RULES,
      { { "computer", CMD_ARG_TEXT, false, false, NULL }, { "command", CMD_ARG_TEXT, false, true, NULL } }, 2 },

    /* downloads (ui_download.c) */
    { UC_DOWNLOAD, "download", NULL, "Download",
      "Downloads to the current folder unless you name another. For a web page, shows its links to choose from. Without a "
      "link, opens the add sheet.", "", IC_DOWNLOAD, CMD_IN_RULES,
      { { "link", CMD_ARG_TEXT, true, false, NULL }, { "folder", CMD_ARG_TEXT, true, false, NULL } }, 2 },
    { UC_DL_OPEN, NULL, NULL, "Open file", "", "", IC_DOWNLOAD, CMD_NO_LINE | CMD_NO_PALETTE, { { 0 } }, 0 },
    { UC_DL_LOCATE, NULL, NULL, "Show in folder", "", "", IC_DOWNLOAD, CMD_NO_LINE | CMD_NO_PALETTE, { { 0 } }, 0 },
    { UC_DL_FOLDER, NULL, NULL, "Open destination folder", "", "", IC_DOWNLOAD, CMD_NO_LINE | CMD_NO_PALETTE, { { 0 } }, 0 },
    { UC_DL_TOGGLE, NULL, NULL, "Pause, resume, retry or choose links", "", "", IC_DOWNLOAD, CMD_NO_LINE | CMD_NO_PALETTE, { { 0 } }, 0 },
    { UC_DL_NOW, NULL, NULL, "Start now", "", "", IC_DOWNLOAD, CMD_NO_LINE | CMD_NO_PALETTE, { { 0 } }, 0 },
    { UC_DL_STOP_SEED, NULL, NULL, "Stop seeding", "", "", IC_DOWNLOAD, CMD_NO_LINE | CMD_NO_PALETTE, { { 0 } }, 0 },
    { UC_DL_FILES, NULL, NULL, "Select files\xE2\x80\xA6", "", "", IC_DOWNLOAD, CMD_NO_LINE | CMD_NO_PALETTE, { { 0 } }, 0 },
    { UC_DL_OPTIONS, NULL, NULL, "Schedule and speed limit", "", "", IC_DOWNLOAD, CMD_NO_LINE | CMD_NO_PALETTE, { { 0 } }, 0 },
    { UC_DL_AGAIN, NULL, NULL, "Download again\xE2\x80\xA6", "", "", IC_DOWNLOAD, CMD_NO_LINE | CMD_NO_PALETTE,
      { { 0 } }, 0 },
    { UC_DL_LINK, NULL, NULL, "Copy link", "", "", IC_DOWNLOAD, CMD_NO_LINE | CMD_NO_PALETTE, { { 0 } }, 0 },
    { UC_DL_PATH, NULL, NULL, "Copy saved path", "", "", IC_DOWNLOAD, CMD_NO_LINE | CMD_NO_PALETTE, { { 0 } }, 0 },
    { UC_DL_DIR, NULL, NULL, "Copy destination folder path", "", "", IC_DOWNLOAD, CMD_NO_LINE | CMD_NO_PALETTE, { { 0 } }, 0 },
    { UC_DL_NAME, NULL, NULL, "Copy file name", "", "", IC_DOWNLOAD, CMD_NO_LINE | CMD_NO_PALETTE, { { 0 } }, 0 },
    { UC_DL_ERROR, NULL, NULL, "Copy error", "", "", IC_DOWNLOAD, CMD_NO_LINE | CMD_NO_PALETTE, { { 0 } }, 0 },
    { UC_DL_TOP, NULL, NULL, "Move to top", "", "", IC_DOWNLOAD, CMD_NO_LINE | CMD_NO_PALETTE, { { 0 } }, 0 },
    { UC_DL_UP, NULL, NULL, "Move up", "", "", IC_DOWNLOAD, CMD_NO_LINE | CMD_NO_PALETTE, { { 0 } }, 0 },
    { UC_DL_DOWN, NULL, NULL, "Move down", "", "", IC_DOWNLOAD, CMD_NO_LINE | CMD_NO_PALETTE, { { 0 } }, 0 },
    { UC_DL_BOTTOM, NULL, NULL, "Move to bottom", "", "", IC_DOWNLOAD, CMD_NO_LINE | CMD_NO_PALETTE, { { 0 } }, 0 },
    { UC_DL_REMOVE, NULL, NULL, "Remove\xE2\x80\xA6", "", "", IC_DOWNLOAD, CMD_NO_LINE | CMD_NO_PALETTE, { { 0 } }, 0 },
    { UC_DL_RETRY_ALL, "download", "retry", "Retry all failed downloads", "Tries all failed downloads again.", "", IC_REFRESH, 0, { { 0 } }, 0 },
    { UC_DL_PASTE, "download", "paste", "Paste download links", "Shows the links on the clipboard so you can check them before they download.", "", IC_LINK, 0, { { 0 } }, 0 },
    { UC_DL_CLEAR, "download", "clear", "Clear finished and failed downloads", "Removes finished and failed downloads from the Downloads list.", "", IC_DOWNLOAD, 0, { { 0 } }, 0 },
    { UC_DL_UPDATE, "download", "update", "Update yt-dlp", "Gets the newest yt-dlp. Video sites change often, and an old yt-dlp stops working with them.", "", IC_DOWNLOAD, 0, { { 0 } }, 0 },
    { UC_DL_LIMITS, "download", "limits", "Download settings", "Opens the queue, speed limits, slow hours, proxy and seeding settings of Downloads.", "", IC_DOWNLOAD, 0, { { 0 } }, 0 },
    { UC_DOWNLOAD_UI, "download", "ui", "Show downloads", "Shows the Downloads tab, or hides it with \"hide\".", "",
      IC_DOWNLOAD, 0, { { "show", CMD_ARG_CHOICE, true, false, ui_choices } }, 1 },
    { UC_DOWNLOAD_PAUSE, "download", "pause", "Pause all downloads", "Pauses all downloads.", "", IC_DOWNLOAD,
      CMD_IN_RULES, { { "all", CMD_ARG_CHOICE, true, false, stop_choices } }, 1 },
    { UC_DOWNLOAD_RESUME, "download", "resume", "Resume all downloads", "Continues all paused downloads.", "",
      IC_DOWNLOAD, CMD_IN_RULES, { { "all", CMD_ARG_CHOICE, true, false, stop_choices } }, 1 },
    { UC_DOWNLOAD_LIMIT, "download", "limit", "Download speed limit",
      "Sets the speed limit of all downloads, for example 500K or 2M. 0 removes the limit.", "", IC_DOWNLOAD,
      CMD_IN_RULES, { { "speed", CMD_ARG_TEXT, false, false, NULL } }, 1 },

    /* the tools of a tab (ui_tools.c) */
    { UC_COMPARE, "compare", NULL, "Compare folders",
      "Compares two folders and shows what a sync would copy and delete. With one folder, compares it with the folder "
      "of the tab. With no folder, compares this pane with the other pane.", "", IC_VIEW, 0,
      { FOLDER_OPT("folder"), FOLDER_OPT("other") }, 2 },
    { UC_DUPLICATES, "duplicates", NULL, "Find duplicate files",
      "Finds files with the same content in a folder and its subfolders. Without a folder, uses the folder "
      "of the tab.", "", IC_COPY, 0, { FOLDER_OPT("folder") }, 1 },
    { UC_DISKMAP, "diskmap", NULL, "Disk map",
      "Shows the items of a folder as rectangles sized by the space they use. Without a folder, uses the folder "
      "of the tab.", "", IC_TILES, 0, { FOLDER_OPT("folder") }, 1 },
    { UC_CLEAN, "clean", NULL, "Clean",
      "Finds caches, build output and old files that you can move to the " W_BIN ".", "", 0xEA99 /* Broom */, 0,
      { FOLDER_OPT("folder") }, 1 },
    { UC_CLEAN_SAFE, "clean", "safe", "Clean the safe items",
      "Moves safe items that no app is using to the " W_BIN ", without a list. For rules. Undo puts them back.", "",
      0xEA99 /* Broom */, CMD_IN_RULES | CMD_RULE_DRY_RUN | CMD_NO_PALETTE, { FOLDER_OPT("folder") }, 1 },
    { UC_CLEAN_AUTO, "clean", "auto", "Clean the safe items of a level",
      "Moves the safe items of a level (surface, mid, deep, extreme or all) that no app is using to the " W_BIN ", "
      "without a list. For rules. Undo puts them back.", "", 0xEA99 /* Broom */, CMD_IN_RULES | CMD_RULE_DRY_RUN | CMD_NO_PALETTE,
      { { "level", CMD_ARG_CHOICE, false, false, level_choices }, FOLDER_OPT("folder") }, 2 },
    { UC_CLEAN_REPORT, "clean", "report", "Save the Clean list",
      "Saves the items that Clean shows as a file (csv or json) in a folder. Without a folder, asks for it.", "", IC_SHARE, 0,
      { { "format", CMD_ARG_CHOICE, true, false, report_choices }, FOLDER_OPT("folder") }, 2 },
#ifdef _WIN32
    { UC_CLEAN_WINDOWS, "clean", "windows", "Clean: Windows",
      "Shows the previous version of Windows, update files and virtual disks, and the space they use.", "", 0xEA99 /* Broom */, 0, { { 0 } }, 0 },
    { UC_CLEAN_APPS, "clean", "apps", "Clean: Installed apps",
      "Shows your installed apps with their size and last use. You can open their uninstallers.", "", 0xEA99 /* Broom */, 0, { { 0 } }, 0 },
    { UC_CLEAN_STARTUP, "clean", "startup", "Clean: Startup apps",
      "Shows the apps that start when you sign in, with a switch for each one.", "", 0xEA99 /* Broom */, 0, { { 0 } }, 0 },
#endif
    { UC_CLEAN_SURFACE, "clean", "surface", "Clean: Surface (caches)",
      "Opens Clean at the Surface level, with caches that apps rebuild on their own.", "", 0xEA99 /* Broom */, 0,
      { FOLDER_OPT("folder") }, 1 },
    { UC_CLEAN_MID, "clean", "mid", "Clean: Mid-level",
      "Opens Clean at the Mid-level, which adds package caches, old installers and crash dumps.", "",
        0xEA99 /* Broom */, 0,
      { FOLDER_OPT("folder") }, 1 },
    { UC_CLEAN_DEEP, "clean", "deep", "Clean: Deep (build output)",
      "Opens Clean at the Deep level, which adds build output and project dependencies.", "", 0xEA99 /* Broom */, 0,
      { FOLDER_OPT("folder") }, 1 },
    { UC_CLEAN_EXTREME, "clean", "extreme", "Clean: Extreme (virtual environments)",
      "Opens Clean at the Extreme level, which adds virtual environments, AI models, and old or leftover items.", "",
      0xEA99 /* Broom */, 0, { FOLDER_OPT("folder") }, 1 },
    { UC_CLEAN_ALL, "clean", "all", "Clean: All",
      "Opens Clean with every item the scan finds.", "", 0xEA99 /* Broom */, 0, { FOLDER_OPT("folder") }, 1 },
    { UC_GAMES, "games", NULL, "Games",
      "Shows your installed games, the space they use, and their mods and saved games.", "", 0xE7FC /* Game */, 0, { { 0 } }, 0 },
    { UC_GAMES_ADD, "games", "add", "Add a game",
      "Adds a program or a folder of games to Games, for games without a launcher.", "", 0xE7FC /* Game */, 0, { { "path", CMD_ARG_PATH, true, false, NULL } }, 1 },
    { UC_SEEDS, "seeds", NULL, "Seeds",
      "Shows your seeds: files that take no space, because their content comes back from another copy.", "", 0xE8BE /* Leaf */, 0, { { 0 } }, 0 },
    { UC_SHRINK, "shrink", NULL, "Shrink to seed",
      "Finds another copy of the selected files, then frees their space. They come back when you open them.", "", 0xE8BE, CHG | SEL,
      { PATHS("items") }, 1 },
    { UC_SEEDS_BACK, "seeds", "back", "Bring back",
      "Makes the selected seeds ordinary files again.", "", 0xE7A7 /* Undo */, CHG | SEL, { PATHS("items") }, 1 },
    { UC_SEEDS_BACK_ALL, "seeds", "back-all", "Bring back all seeds",
      "Makes all seeds ordinary files again.", "", 0xE7A7, 0, { { 0 } }, 0 },
    { UC_SEEDS_CHECK, "seeds", "check", "Check the sources of the seeds",
      "Reads all sources and compares them with the seeds.", "", 0xE73E /* Check */, 0, { { 0 } }, 0 },
    { UC_SEEDS_PACK, "seeds", "pack", "Save a seed packet",
      "Saves a small file with the links of the selected seeds, so another PC can make the same files.", "", 0xE8BE, SEL, { PATHS("items") }, 1 },
    { UC_SEEDS_PLANT, "seeds", "plant", "Plant a seed packet",
      "Makes the files of a packet as seeds. Their content comes from the internet when you open them.", "", 0xE8BE, 0,
      { { "packet", CMD_ARG_PATH, true, false, NULL } }, 1 },

    /* the Disks view (ui_disks.c). No row has CMD_IN_RULES: rules, scripts, plugins and other computers cannot use them */
    { UC_DISKS, "disks", NULL, "Disks",
      "Shows your disks and their partitions, with the space, the health and what you can change.", "", IC_DRIVE, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_FORMAT, "disks", "format", "Format a drive",
      "Opens the sheet that erases a drive and gives it a new file system.", "", 0xEA99 /* Broom */, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_RENAME, "disks", "rename", "Rename a drive",
      "Opens the sheet that changes the name of a drive.", "", IC_RENAME, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_LETTER, "disks", "letter", "Change a drive letter",
      "Opens the sheet that changes or removes the letter of a drive.", "", IC_TAG, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_NEW, "disks", "new", "New partition",
      "Opens the sheet that makes a partition in the unallocated space that is selected in Disks.", "", IC_ADD, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_DELETE, "disks", "delete", "Delete a partition",
      "Opens the sheet that deletes a partition with all its files.", "", IC_DELETE, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_RESIZE, "disks", "resize", "Resize a partition",
      "Opens the sheet that makes a partition smaller or larger.", "", 0xE799 /* AspectRatio */, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_SETUP, "disks", "setup", "Set up a disk",
      "Opens the sheet that erases a disk, or prepares a new one, with one empty partition.", "", IC_SETTINGS, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_SPACE, "disks", "space", "Give a drive more space",
      "Opens the sheet that moves empty space from another partition of the same disk.", "", IC_TILES, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_CLONE, "disks", "clone", "Clone a disk",
      "Opens the sheet that copies a full disk to another disk.", "", IC_COPY, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_CLONE_PART, "disks", "clonepart", "Clone a partition",
      "Opens the sheet that copies one partition to another place or disk.", "", IC_COPY, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_COMPARE, "disks", "compare", "Compare two disks",
      "Reads two disks and tells if they're the same. It changes nothing.", "", IC_SEARCH, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_IMAGE, "disks", "image", "Save an image of a drive",
      "Opens the sheet that saves the content of a partition to one file.", "", 0xE74E /* Save */, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_RESTORE, "disks", "restore", "Restore an image",
      "Opens the sheet that puts the content of an image on a partition.", "", IC_HISTORY, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_HEALTH, "disks", "health", "Health of a disk",
      "Shows the temperature, the wear and the errors of a disk.", "", IC_INFO, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_CONTINUE, "disks", "continue", "Continue a disk job",
      "Opens the sheet that continues a disk job that didn't finish.", "", IC_REFRESH, 0, { { 0 } }, 0 },

    /* the tools (ui_disks_tools.c): they only read */
    { UC_DISKS_TOOLS, "disks", "tools", "Disk tools",
      "Shows all tools for your disks.", "", IC_SETTINGS, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_FACTS, "disks", "facts", "Facts of a disk",
      "Shows the model, the connection, the sectors and the partition of a drive.", "", IC_INFO, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_TABLE, "disks", "table", "Partition table",
      "Shows the fields of the partition table and compares it with its copy.", "", 0xE8FD /* BulletedList */, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_BOOT, "disks", "boot", "Boot sector",
      "Shows the fields of the boot sector of a drive.", "", 0xE8FD, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_SECTORS, "disks", "sectors", "Sector viewer",
      "Shows the bytes of a disk. It only reads.", "", 0xE943 /* Code */, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_MAP, "disks", "map", "Map of a drive",
      "Shows where the files are on a drive, and which files are in pieces.", "", 0xE80A /* GridView */, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_SECTOR, "disks", "sector", "What is in a sector",
      "Finds the file that uses a sector.", "", IC_SEARCH, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_WHERE, "disks", "where", "Where is a file",
      "Shows the sectors of a file.", "", IC_SEARCH, 0, { { "file", CMD_ARG_PATH, true, false, NULL } }, 1 },
    { UC_DISKS_POOLS, "disks", "pools", "Pools and encryption",
      "Shows the partitions that belong to a pool, a RAID or a dynamic disk, or that are encrypted.", "", IC_TILES, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_STARTS, "disks", "starts", "Check if a disk starts a PC",
      "Looks for the start files of new (UEFI) and old (BIOS) PCs on a disk or a stick.", "", IC_PLAY, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_PCSTART, "disks", "pcstart", "How this PC starts",
      "Shows and changes the start entries of the PC (UEFI), and makes new start files for Windows.", "", IC_PLAY, 0, { { 0 } }, 0 },
    { UC_DISKS_NETBOOT, "disks", "netboot", "Start PCs over the network",
      "Starts PCs on your network with the rescue system, and gives them a disk image.", "", IC_PLAY, 0, { { 0 } }, 0 },
#if !defined(_WIN32) || defined(CONQUEROR_DEV_TOOLS)       /* only Linux has it. A build with sample data shows it for captures */
    { UC_DISKS_VOLUMES, "disks", "volumes", "RAID and volumes",
      "Shows and changes RAID, volume groups (LVM), Btrfs and ZFS drives, and drives in a folder.", "", IC_TILES, 0, { { 0 } }, 0 },
#endif
#ifdef _WIN32
    { UC_DISKS_RESCUEMENU, "disks", "rescuemenu", "Rescue system on this PC",
      "Puts the rescue system of a rescue stick into the start menu of this PC, or removes it.", "", IC_PLAY, 0, { { 0 } }, 0 },
#endif
    { UC_DISKS_NEWPC, "disks", "newpc", "Windows for a new PC",
      "Prepares a restored or cloned Windows for a PC with other hardware: its standard disk drivers start, and drivers from a folder come in.", "", IC_DRIVE, 0, { { 0 } }, 0 },
    { UC_DISKS_PROGRAMS, "disks", "programs", "Programs that use a disk",
      "Lists the programs with open files on a disk.", "", 0xE71D /* AllApps */, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_LARGEST, "disks", "largest", "Largest files of a drive",
      "Opens Tree for a drive.", "", IC_TILES, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_CLEAN, "disks", "clean", "Clean a drive",
      "Looks for files on a drive that you can remove.", "", 0xEA99, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_SCAN, "disks", "scan", "Surface scan",
      "Reads each block of a disk and shows the slow and bad ones.", "", 0xE9D9 /* Diagnostic */, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_SPEED, "disks", "speed", "Speed test",
      "Measures how fast a disk reads and writes.", "", 0xEC4A /* SpeedHigh */, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_VALUES, "disks", "values", "All health values",
      "Shows each value that the disk counts, with its limit.", "", 0xEB51 /* Heart */, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_SELFTEST, "disks", "selftest", "Self-test of a disk",
      "Lets the disk test itself.", "", 0xE9D9, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_CHECK, "disks", "check", "Check a file system",
      "Looks for errors in the file system of a drive and changes nothing.", "", IC_CHECK, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_EVENTS, "disks", "events", "System events of a disk",
      "Shows what the system log says about a disk.", "", IC_HISTORY, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_REPORT, "disks", "report", "Report of all disks",
      "Makes a report of your disks as text, HTML or JSON.", "", 0xE8A5 /* Document */, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_HISTORY, "disks", "history", "Changes of the partitions",
      "Shows when the partitions of a disk changed, and saves the layout.", "", IC_HISTORY, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_LOG, "disks", "log", "Log of disk jobs",
      "Shows each change that Conqueror made to a disk, with its steps and its end.", "", IC_HISTORY, 0, { { 0 } }, 0 },
    { UC_DISKS_PLANNED, "disks", "planned", "Planned disk changes",
      "Shows the changes that wait in the list of a disk, with the disk after each of them. It starts none.", "", IC_LIST, 0, { { 0 } }, 0 },
    { UC_DISKS_TRIM, "disks", "trim", "TRIM for an SSD",
      "Tells an SSD which space is free, so it stays fast.", "", 0xE945, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_STATE, "disks", "state", "State of a disk",
      
#ifdef _WIN32
      "Takes a disk offline or makes it read-only, and back."
#else
      "Makes a disk read-only, and back."
#endif
     , "", IC_LOCK, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_FOLDER, "disks", "folder", "Show a drive in a folder",
      "Shows a drive in an empty folder on another drive.", "", IC_FOLDER, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_LEVELS, "disks", "levels", "Noise and power of a disk",
      "Changes the levels of noise and power of a hard disk.", "", 0xE767, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_PARK, "disks", "sleep", "Stop the motor of a disk",
      "Stops the motor of a hard disk until an app needs it.", "", 0xE708, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_DEFRAG, "disks", "defrag", "Defragment a hard disk",
      "Puts the pieces of each file of a hard disk together.", "", 0xE9F5, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_CACHE, "disks", "cache", "Write cache of a disk",
      "Turns the write cache of a disk on or off.", "", 0xE8B7, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_COMPRESS, "disks", "compress", "Compress a folder",
      "Makes the files of an app or a game smaller on the drive.", "", 0xE73F, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_KEEPS, "disks", "keeps", "Space that Windows keeps",
      "Shows the space of hibernation, the page file and the restore points.", "", 0xEDA2, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_DEVDRIVE, "disks", "devdrive", "Dev Drive",
      "Formats a partition as a drive for code and builds.", "", 0xE943, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_FILES, "disks", "files", "Files of a partition",
      "Shows and copies the files of a partition that has no drive letter, also from Linux and Mac.", "", IC_FOLDER, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
#ifdef _WIN32
    { UC_DISKS_BITLOCKER, "disks", "bitlocker", "BitLocker",
      "Unlocks or locks a drive, turns BitLocker on or off, and shows the recovery key.",
#else
    { UC_DISKS_BITLOCKER, "disks", "encrypt", "Encryption",
      "Unlocks or locks an encrypted drive, and changes its password.",
#endif
      "", IC_LOCK, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_VALUES_EDIT, "disks", "part", "Partition values",
      "Changes the type, the name and the marks of a partition, or hides it.", "", IC_DRIVE, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_LOGICAL, "disks", "logical", "Primary or logical partition",
      "Changes a primary partition of an MBR disk to a logical one, or back. The files stay.", "", IC_TILES, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_SERIAL, "disks", "serial", "Serial number of a drive",
      "Gives a drive a new serial number. Its files don't change.", "", IC_DRIVE, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_FAT32, "disks", "fat32", "Format with FAT32",
      "Formats a drive with FAT32, also when it is larger than 32 GB.", "", IC_DRIVE, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_CLEAR, "disks", "clear", "Remove all partitions",
      "Removes all partitions of one or more disks.", "", IC_DRIVE, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_LAYOUT, "disks", "layout", "New layout for disks",
      "Makes the same new partitions on one or more disks.", "", IC_DRIVE, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_ERASE, "disks", "erase", "Erase a disk\xE2\x80\xA6",
      "Overwrites a disk, a partition or free space, and checks it.", "", IC_DELETE, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_WIPE_FILES, "disks", "erasefiles", "Erase files\xE2\x80\xA6",
      "Overwrites the data of files and folders and deletes them, so that nobody can recover them.", "", IC_DELETE, 0, { { "items", CMD_ARG_PATH, true, true, NULL } }, 1 },
    { UC_DISKS_WIPE_SPACE, "disks", "erasefree", "Erase free space\xE2\x80\xA6",
      "Overwrites the free space of a drive, so that nobody can recover deleted files.", "", IC_DELETE, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_STICK, "disks", "stick", "Start stick\xE2\x80\xA6",
      "Makes a stick that starts a PC from an ISO file or an image.", "", IC_DRIVE, 0, { { "file", CMD_ARG_PATH, true, false, NULL } }, 1 },
    { UC_DISKS_STICKS, "disks", "multistick", "Stick with several systems\xE2\x80\xA6",
      "Makes a stick that starts more than one system, from ISO files, with a menu.", "", IC_DRIVE, 0, { { "file", CMD_ARG_PATH, true, false, NULL } }, 1 },
#ifdef _WIN32
    { UC_DISKS_USB_WINDOWS, "disks", "winusb", "Windows on a USB disk\xE2\x80\xA6",
      "Puts Windows on a USB disk that starts on each PC, from an ISO file.", "", IC_DRIVE, 0, { { "file", CMD_ARG_PATH, true, false, NULL } }, 1 },
#endif
    { UC_DISKS_RECOVER, "disks", "recover", "Recover files\xE2\x80\xA6",
      "Looks for deleted and lost files on a disk and copies them to another one.", "", IC_SEARCH, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_RESCUE, "disks", "rescue", "Rescue a damaged disk\xE2\x80\xA6",
      "Copies all that a damaged disk can still read into an image.", "", IC_DRIVE, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_FIX, "disks", "fix", "Repair damage\xE2\x80\xA6",
      "Repairs a partition table, a boot sector or a file table from the copy on the same disk, and takes a repair back.", "", 0xE90F, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_BASIC, "disks", "basic", "Dynamic disk to basic disk",
      "Makes a dynamic disk of Windows a basic disk. The files on its volumes stay.", "", IC_REFRESH, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_SPACES, "disks", "spaces", "Storage pools",
      "Joins disks into a pool of Windows Storage Spaces, and takes care of its disks and spaces.", "", IC_TILES, 0, { { 0 } }, 0 },
    { UC_DISKS_ISCSI, "disks", "iscsi", "Network disks (iSCSI)",
      "Connects a disk of a server or a NAS in the network, and disconnects it.", "", IC_LINK, 0, { { 0 } }, 0 },
    { UC_DISKS_MOVE, "disks", "move", "Move a partition",
      "Moves a partition to the free space next to it.", "", IC_DRIVE, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_SPLIT, "disks", "split", "Split a partition",
      "Moves folders to a new partition on the same disk.", "", IC_DRIVE, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_MERGE, "disks", "merge", "Merge two partitions",
      "Joins a partition with the next one and keeps the files.", "", IC_DRIVE, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_REPAIR, "disks", "repair", "Repair a drive",
      "Corrects errors in the file system of a drive.", "", IC_DRIVE, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_CLUSTER, "disks", "cluster", "Cluster size of a drive",
      "Changes the cluster size and keeps the files.", "", IC_DRIVE, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_CONVERT_FS, "disks", "convertfs", "Change the file system",
      "Changes FAT32 to NTFS, or NTFS to FAT32, and keeps the files.", "", IC_DRIVE, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_CONVERT, "disks", "convert", "Change GPT or MBR",
      "Changes the partition table of a disk and keeps the files.", "", IC_DRIVE, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_DISKS_GUIDE, "disks", "guide", "Guide for a disk",
      "Shows the steps to move to a new SSD, to save a failing disk, to make space, to practice or to sell the PC.", "", IC_INFO, 0, { { "guide", CMD_ARG_CHOICE, false, false, guide_choices } }, 1 },

    /* images and virtual disks (ui_images.c) */
    { UC_DISKS_IMAGES, "disks", "images", "Images and virtual disks",
      "Shows the images of disks, the virtual disks and the ISO files that you used.", "", 0xE7B8, 0, { { 0 } }, 0 },
    { UC_DISKS_IMAGE_OPEN, "disks", "open", "Open an image\xE2\x80\xA6",
      "Shows what an image, a virtual disk or an ISO file has, and copies single files from it.", "", IC_OPEN, 0, { { "file", CMD_ARG_PATH, true, false, NULL } }, 1 },
    { UC_DISKS_VDISK, "disks", "virtual", "New virtual disk\xE2\x80\xA6",
      "Makes an empty VHDX or VHD file for a virtual PC or for Windows.", "", IC_DRIVE, 0, { { 0 } }, 0 },
    { UC_DISKS_ISO, "disks", "iso", "New ISO file\xE2\x80\xA6",
      "Makes an ISO file from a folder, or from a CD or DVD.", "", IC_FOLDER, 0, { { "folder", CMD_ARG_PATH, true, false, NULL } }, 1 },

    /* backup jobs (ui_disks_tasks.c) */
    { UC_DISKS_BACKUPS, "disks", "backups", "Backups",
      "Shows the backup jobs of your files and disks, and gives back files from a backup.", "", 0xE823, 0, { { 0 } }, 0 },
    { UC_DISKS_RUN, "disks", "run", "Start a backup job",
      "Starts a backup job by its name, for example from a rule.", "", 0xE768, CMD_IN_RULES | CMD_NO_PALETTE, { { "name", CMD_ARG_TEXT, true, false, NULL } }, 1 },

    { UC_DISKS_SHUTDOWN, "disks", "shutdown", "Back up, then turn off",
      "Runs the backups that are due before the PC turns off, then turns it off after a countdown. Or restart, or signout.", "", 0xE7E8, 0, { { "how", CMD_ARG_TEXT, true, false, NULL } }, 1 },

    { UC_DISKS_TRIAL, "disks", "trial", "Start a copy in a virtual PC\xE2\x80\xA6",
      "Tries if a copied disk starts, in a virtual PC of VirtualBox. It only reads the disk.", "", 0xE7F4, 0, { { "drive", CMD_ARG_TEXT, true, false, NULL } }, 1 },

    { UC_DISKS_REMOTE_IMAGE, "disks", "remoteimage", "Images on a remote location\xE2\x80\xA6",
      "Copies an image to a server or another remote location, or gets one from there. Enter get to get one.", "", 0xE753, 0, { { "what", CMD_ARG_TEXT, true, false, NULL } }, 1 },

    /* copies with a check of each file (ui_copies.c) */
    { UC_DISKS_COPIES, "disks", "copies", "Copies with a check",
      "Shows the copies that run, that wait and that are finished.", "", IC_COPY, 0, { { 0 } }, 0 },
    { UC_DISKS_COPY, "disks", "copy", "Copy with a check\xE2\x80\xA6",
      "Copies files and folders, then reads each copy again and compares it with the original.", "", IC_COPY, 0, { { "items", CMD_ARG_PATH, true, true, NULL } }, 1 },
    { UC_DISKS_CARD, "disks", "card", "Copy a camera card\xE2\x80\xA6",
      "Copies photos and videos into a folder for each date, with a check of each file.", "", 0xE722 /* Camera */, 0, { FOLDER_OPT("folder"), FOLDER_OPT("to") }, 2 },
    { UC_DISKS_MIRROR, "disks", "mirror", "Mirror a folder\xE2\x80\xA6",
      "Makes a folder on another drive the same as this one. You see each file that goes first.", "", IC_REFRESH, 0, { FOLDER_OPT("folder"), FOLDER_OPT("to") }, 2 },
    { UC_DISKS_VERIFY, "disks", "verify", "Check with a hash file\xE2\x80\xA6",
      "Compares files with the hashes that were saved for them.", "", IC_CHECK, 0, { { "file", CMD_ARG_PATH, true, false, NULL } }, 1 },
    { UC_DISKS_HASHES, "disks", "hashes", "Make a hash file\xE2\x80\xA6",
      "Saves the hash of each file in a folder, so you can check the files later.", "", 0xE8A5, 0, { FOLDER_OPT("folder") }, 1 },

    /* tags, labels, the folder filter and smart folders (ui_tags.c) */
    { UC_TAG, "tag", NULL, "Add tags",
      "Adds the tags to the selection. Put commas between two or more tags.", "", IC_TAG,
      SEL | CMD_IN_RULES, { { "tags", CMD_ARG_TEXT, false, true, NULL } }, 1 },
    { UC_UNTAG, "untag", NULL, "Remove tags",
      "Removes the tags from the selection. \"all\" removes all the tags.", "", IC_TAG,
      SEL | CMD_IN_RULES, { { "tags", CMD_ARG_TEXT, false, true, NULL } }, 1 },
    { UC_LABEL, "label", NULL, "Set the color label",
      "Gives the items, or the selection, a color label. \"none\" removes the label.", "", IC_COLOR,
      SEL | CMD_IN_RULES, { { "color", CMD_ARG_CHOICE, false, false, label_choices }, PATHS("items") }, 2 },
    { UC_FILTER, "filter", NULL, "Filter this folder",
      "Shows only the items of the folder that match the text, as in search (tag:work, ext:pdf, size:>1mb). It "
      "doesn't search subfolders. With no text, opens the filter bar.", "Ctrl+I", IC_FILTER, 0,
      { { "text", CMD_ARG_TEXT, true, true, NULL } }, 1 },
    { UC_FILTER_CLEAR, "filter", "clear", "Remove the folder filter", "Shows all the items of the folder again.", "",
      IC_FILTER, 0, { { 0 } }, 0 },
    { UC_SMART_SAVE, "smart", "save", "Save the search as a smart folder",
      "Saves the search of this tab in the sidebar under that name.", "", IC_SEARCH, 0,
      { { "name", CMD_ARG_TEXT, false, true, NULL } }, 1 },
    { UC_SMART_OPEN, "smart", "open", "Open a smart folder", "Opens the folder of the smart folder and runs its search.",
      "", IC_SEARCH, 0, { { "name", CMD_ARG_TEXT, false, true, NULL } }, 1 },
    { UC_SMART_REMOVE, "smart", "remove", "Remove a smart folder", "Removes the smart folder from the sidebar.", "",
      IC_DELETE, 0, { { "name", CMD_ARG_TEXT, false, true, NULL } }, 1 },
#ifndef __APPLE__
    { UC_DIALOGS_ON, "dialogs", "on", "Use Conqueror to open and save files", "Conqueror takes the place of the Open and Save dialogs, also in your other apps.",
      "", IC_FOLDER, 0, { { 0 } }, 0 },
    { UC_DIALOGS_OFF, "dialogs", "off", "Use the " W_OS " dialogs to open and save files", "Your apps get the " W_OS " dialogs again.",
      "", IC_FOLDER, 0, { { 0 } }, 0 },
#endif
    /* the default file manager (ui_fm.c) */
    { UC_FM_ON, "fm", "on", "Open folders in Conqueror",
      "Folders on the desktop and in other apps open in Conqueror. Use \"all\" for every user of this PC, which needs "
      "an administrator.", "", IC_FOLDER, 0, { { "scope", CMD_ARG_CHOICE, true, false, fm_scopes } }, 1 },
    { UC_FM_OFF, "fm", "off", "Open folders in " W_FM,
      "Opens folders in " W_FM " again, with the settings from before \":fm on\". Use \"all\" for every user.", "",
      IC_FOLDER, 0, { { "scope", CMD_ARG_CHOICE, true, false, fm_scopes } }, 1 },
#ifdef _WIN32
    { UC_FM_RESTART, "fm", "restart", "Restart File Explorer", "Restarts the taskbar and the desktop, which gives memory back. Your programs stay open.", "",
      IC_REFRESH, 0, { { 0 } }, 0 },
    { UC_FM_MEMORY, "fm", "memory", "Watch the memory of File Explorer",
      "Restarts File Explorer when it uses too much memory: \"off\", \"ask\" (asks you first) or \"auto\" (while the PC is locked or the display is off).", "",
      IC_SETTINGS, 0, { { "mode", CMD_ARG_CHOICE, false, false, fm_memory } }, 1 },
#endif
    { UC_EXPLORER, "explorer", NULL, "Open in " W_FM, "Opens this folder, or the folder you name, in " W_FM ".",
      "", IC_OPEN, 0, { FOLDER_OPT("folder") }, 1 },
    /* Quick look, metadata and the image convert (ui_quick.c) */
    { UC_QUICK, "look", NULL, "Quick look",
      "Shows a large preview of a picture, video, audio file, font, archive, text file, PDF or any other type that "
      W_OS " can preview.", "Space", IC_PREVIEW, SEL,
      { { "item", CMD_ARG_PATH, true, false, NULL } }, 1 },
#ifndef __APPLE__
    { UC_META, "meta", NULL, "Edit metadata",
      "Edits the details of a picture (EXIF) or the tags of an audio file (ID3). With a field and a value, sets that "
      "field on the selected files, for example :meta artist Nina Simone. With no value, clears the field.", "",
      IC_RENAME, SEL, { { "field", CMD_ARG_CHOICE, true, false, quick_field_words }, { "value", CMD_ARG_TEXT, true, true, NULL } }, 2 },
    { UC_RATE, "rate", NULL, "Set the star rating",
      "Gives the items, or the selection, a rating from 0 to 5 stars. 0 removes the rating. The rating is in the file, so "
      "other apps show it too.", "", IC_STAR, SEL, { { "stars", CMD_ARG_CHOICE, false, false, star_choices }, PATHS("items") }, 2 },
    { UC_IMAGE_CONVERT, "image", "convert", "Convert pictures",
      "Copies the selected pictures to another format and can make them smaller, for example :image convert png 50%. "
      "The "
      "size can be 50%, 1920x1080, 800 (the long side), 800x or x600. The original files don't change.", "", IC_PICTURES, SEL,
      { { "format", CMD_ARG_CHOICE, true, false, quick_format_words }, { "size", CMD_ARG_TEXT, true, false, NULL },
        { "quality", CMD_ARG_TEXT, true, false, NULL } }, 3 },
#endif
    { UC_IMAGE_RESIZE, "image", "resize", "Resize pictures",
      "Makes smaller copies of the selected pictures in the same format, for example :image resize 1920x1080. The "
      "original files don't change.", "", IC_PICTURES, SEL,
      { { "size", CMD_ARG_TEXT, true, false, NULL }, { "quality", CMD_ARG_TEXT, true, false, NULL } }, 2 },
    /* the terminal pane and file hashes (ui_term.c, ui_hashes.c) */
    { UC_TERM_PANE, "term", NULL, "Terminal pane",
      "Opens or closes the terminal at the bottom of the window. The terminal starts in the folder of the tab.",
      "Ctrl+`", IC_CMD, 0, { { "state", CMD_ARG_CHOICE, true, false, term_choices } }, 1 },
    { UC_HASH, "hash", NULL, "Hashes",
      "Shows the MD5, SHA-1 and SHA-256 hashes of a file. Paste a hash to compare it with the file.", "",
      IC_LOCK, SEL, { { "file", CMD_ARG_PATH, true, false, NULL } }, 1 },
    { UC_WHOAMI, "whoami", NULL, "What you are",
      "Shows the title that Conqueror gives you from your files, your programs and your commits. scan: reads them again.", "",
      IC_PERSON, 0, { { "action", CMD_ARG_CHOICE, true, false, whoami_choices } }, 1 },
    { UC_LIBRARY, "library", NULL, "Library",
      "Shows the films, series and music of the folders that you chose.", "", 0xE8F1 /* Library */, 0,
      { { "page", CMD_ARG_CHOICE, true, false, library_choices } }, 1 },
    { UC_LIBRARY_FOLDERS, "library", "folders", "Library folders",
      "Adds folders to the library, or removes them from it. The files don't change.", "", IC_FOLDER, 0, { {0} }, 0 },
    { UC_LIBRARY_SCAN, "library", "scan", "Read the library again",
      "Looks for new and changed files in the folders of the library.", "", IC_REFRESH, 0, { {0} }, 0 },
    /* the Git timeline (ui_timeline.c) */
    { UC_GIT_SPLIT, "gitsplitdiff", NULL, "Side-by-side diff", "Switches between two columns and a unified patch.",
      "", IC_LIST, 0, { { 0 } }, 0 },
    { UC_GIT_WORDS, "gitwords", NULL, "Word diff", "Shows changed words in the selected patch.",
      "", IC_DOC, 0, { { 0 } }, 0 },
    { UC_GIT_SPACE, "gitspace", NULL, "Ignore whitespace", "Ignores or shows whitespace changes in the selected patch.",
      "", IC_VIEW, 0, { { 0 } }, 0 },
    { UC_GIT_NEXT, "gitnext", NULL, "Next change", "Moves to the next hunk in the selected patch.",
      "", IC_CHEVRON_D, 0, { { 0 } }, 0 },
    { UC_GIT_PREV, "gitprev", NULL, "Previous change", "Moves to the previous hunk in the selected patch.",
      "", IC_CHEVRON_U, 0, { { 0 } }, 0 },
    { UC_GIT_EXPORT, "gitcopy", NULL, "Save historical file",
      "Saves a copy of the file from the read-only Git snapshot.",
      "", IC_COPY, 0, { { 0 } }, 0 },
    { UC_GIT_ANCESTRY, "gitancestry", NULL, "Show ancestors", "Shows history from the selected commit.",
      "", IC_HISTORY, 0, { { 0 } }, 0 },
    { UC_GIT_FILE_LOG, "gitfilelog", NULL, "File history", "Follows the selected file through earlier commits and renames.",
      "", IC_HISTORY, 0, { { 0 } }, 0 },
    { UC_GIT_BRANCH, "gitbranch", NULL, "Create branch", "Creates a local branch at the selected commit.",
      "", IC_HISTORY, 0, { { 0 } }, 0 },
    { UC_GIT_TAG, "gittag", NULL, "Create tag", "Creates a lightweight tag at the selected commit.",
      "", IC_HISTORY, 0, { { 0 } }, 0 },
    { UC_GIT_MEDIA, "gitmedia", NULL, "Play historical media", "Plays or stops the selected snapshot file.",
      "", IC_HISTORY, 0, { { 0 } }, 0 },
    { UC_GIT_TOOLS, "gittools", NULL, "Git tools", "Opens the repository tools in the timeline.",
      "", IC_LIST, 0, { { 0 } }, 0 },
    { UC_GIT_OLDER, "gitolder", NULL, "Older commits", "Shows the next page of older commits.",
      "", IC_HISTORY, 0, { { 0 } }, 0 },
    { UC_GIT_NEWER, "gitnewer", NULL, "Newer commits", "Goes back a page to newer commits.",
      "", IC_HISTORY, 0, { { 0 } }, 0 },
    { UC_GIT_GRAPH, "gitgraph", NULL, "Commit graph", "Switches between the graph and the time scale in the timeline.",
      "", IC_LIST, 0, { { 0 } }, 0 },
    { UC_GIT_SNAPSHOT, "gitsnapshot", NULL, "Browse snapshot", "Switches between changes and read-only files at the selected commit.",
      "", IC_FOLDER, 0, { { 0 } }, 0 },
    { UC_COMMIT_COPY, "commitcopy", NULL, "Open at commit", "Opens a temporary copy of the selected Git commit in a new tab.",
      "", IC_HISTORY, 0, { { 0 } }, 0 },
    { UC_BACK_LATEST, "backlatest", NULL, "Back to latest", "Returns to the original folder from a commit copy.",
      "", IC_BACK, 0, { { 0 } }, 0 },
    { UC_TIMELINE, "timeline", NULL, "Git timeline",
      "Shows or hides the timeline of the commits above the file list. :timeline open opens the large view.",
      "Ctrl+Shift+G", IC_HISTORY, 0, { { "action", CMD_ARG_CHOICE, true, false, timeline_choices } }, 1 },
    { UC_XFER_DETAILS, "transfer", "details", "Transfer details",
      "Shows or hides the speed, the time left and the files of the copy or the move that is running.", "", IC_COPY, 0, { { 0 } }, 0 },
    /* the storage graph (ui_storage.c) */
    { UC_STORAGE, "storage", NULL, "Storage graph",
      "Shows or hides the graph of the used space above the file list. :storage open opens the large view.",
      "Ctrl+Shift+U", IC_DRIVE, 0, { { "action", CMD_ARG_CHOICE, true, false, timeline_choices } }, 1 },
    { UC_STORAGE_OF, "storage", "of", "Storage graph of a folder",
      "Opens the storage graph of a folder or a drive in the large view. Without a folder, uses the folder of the tab.", "", IC_DRIVE, 0,
      { FOLDER_OPT("folder") }, 1 },
    { UC_STORAGE_CALC, "storage", "calculate", "Calculate the storage graph again",
      "Reads the dates of the files again and makes a new estimate of the past.", "", IC_REFRESH, 0, { { 0 } }, 0 },
    { UC_STORAGE_TRACK, "storage", "track", "Daily record of this folder",
      "Turns a daily record of the size of this folder on or off, also when you don't open the folder.", "", IC_HISTORY, 0, { { 0 } }, 0 },
    { UC_STORAGE_LIMIT, "storage", "limit", "Storage limit",
      "Tells you when this folder or drive passes a size, for example 500GB. 0 removes the limit.", "", IC_WARN, 0,
      { { "size", CMD_ARG_TEXT, false, true, NULL } }, 1 },
    { UC_STORAGE_EXPORT, "storage", "export", "Export the storage graph",
      "Saves the period on the screen as a table (CSV) in a folder. Without a folder, asks for it.", "", IC_SHARE, 0,
      { FOLDER_OPT("folder") }, 1 },
    { UC_STORAGE_CLEAR, "storage", "clear", "Clear the storage history",
      "Removes the recorded sizes of all folders and drives. Your limits and notes stay.", "", IC_DELETE, 0, { { 0 } }, 0 },
    /* the repositories of Home (ui_repos.c) */
    { UC_REPOS, "repos", NULL, "Repositories", "Shows your Git repositories on Home, or opens the one you name.", "", IC_FOLDER, 0,
      { { "name", CMD_ARG_TEXT, true, true, NULL } }, 1 },
    { UC_REPOS_REMOVE, "repos", "remove", "Remove from the list of repositories",
      "Removes the repository of this folder, or of the folder you name, from Home. Its files stay.", "", IC_CLOSE, 0,
      { FOLDER_OPT("folder") }, 1 },
    /* the groups and tools of the sidebar (ui_side.c) */
    { UC_SIDEBAR, "sidebar", NULL, "Sidebar settings", "Chooses the groups, the tools and the width of the sidebar.", "", IC_SIDEBAR, 0, { { 0 } }, 0 },
    { UC_SIDEBAR_SHOW, "sidebar", "show", "Show in sidebar", "Brings back a group or a tool, for example :sidebar show games.", "", IC_ADD, 0,
      { { "part", CMD_ARG_CHOICE, false, false, side_choices } }, 1 },
    { UC_SIDEBAR_HIDE, "sidebar", "hide", "Hide from sidebar", "Hides a group or a tool. The feature stays.", "", IC_CLOSE, 0,
      { { "part", CMD_ARG_CHOICE, false, false, side_choices } }, 1 },
    { UC_SIDEBAR_SIZE, "sidebar", "size", "Sidebar width", "Sets the width: narrow, medium, wide or extra-wide.", "", IC_SIDEBAR, 0,
      { { "width", CMD_ARG_CHOICE, false, false, side_sizes } }, 1 },
    { UC_SIDEBAR_COLLAPSE, "sidebar", "collapse", "Collapse all sidebar groups", "Shows only the headers of the groups.", "", IC_CHEVRON_R, 0, { { 0 } }, 0 },
    { UC_SIDEBAR_EXPAND, "sidebar", "expand", "Expand all sidebar groups", "Shows the rows of all groups.", "", IC_CHEVRON_D, 0, { { 0 } }, 0 },
    { UC_SIDEBAR_RESET, "sidebar", "reset", "Show all of the sidebar", "Brings back every hidden group and tool.", "", IC_REFRESH, 0, { { 0 } }, 0 },
    /* the profiles (ui_profiles.c) */
    { UC_PROFILE, "profile", NULL, "Profiles", "Shows what Conqueror is set up for, in Settings.", "", IC_PERSON, 0, { { 0 } }, 0 },
    { UC_PROFILE_USE, "profile", "use", "Use profiles",
      "Sets Conqueror up for the profiles you name: everyday, programmer, media, creator, office, gamer or power.", "", IC_PERSON, 0,
      { { "profiles", CMD_ARG_TEXT, false, true, NULL } }, 1 },
    { UC_PROFILE_ADD, "profile", "add", "Add a profile", "Adds profiles to the ones that are on.", "", IC_ADD, 0,
      { { "profiles", CMD_ARG_TEXT, false, true, NULL } }, 1 },
    { UC_PROFILE_REMOVE, "profile", "remove", "Remove a profile", "Removes profiles and keeps what you set yourself.", "", IC_CLOSE, 0,
      { { "profiles", CMD_ARG_TEXT, false, true, NULL } }, 1 },
    { UC_PROFILE_NONE, "profile", "none", "Use no profile", "Removes all profiles and brings back the settings from before.", "",
      IC_BACK, 0, { { 0 } }, 0 },
    { UC_PROFILE_SETUP, "profile", "setup", "Choose what you use this PC for", "Shows the panel of the first start again.", "",
      IC_PERSON, 0, { { 0 } }, 0 },
    /* safety and recovery (ui_safety.c) */
    { UC_IN_USE, "inuse", NULL, "Show what uses it",
      "Shows the apps that have a file open, with Switch to and Close.", "", IC_LOCK, SEL,
      { { "file", CMD_ARG_PATH, true, false, NULL } }, 1 },
    { UC_VERSIONS, "versions", NULL, "Previous versions",
      "Shows the earlier versions of a file or folder from restore points and File History, with Open, Copy to and "
      "Restore. With no item, shows the versions of the tab's folder.", "", IC_HISTORY, SEL,
      { { "item", CMD_ARG_PATH, true, false, NULL } }, 1 },
    { UC_RECYCLE, "recycle", NULL, W_BIN,
      "Shows the items in the " W_BIN " with their original folder and delete date. With a folder, shows only the "
      "items deleted from it.", "", IC_DELETE, 0, { FOLDER_OPT("folder") }, 1 },
    { UC_RECYCLE_RESTORE, "recycle", "restore", "Restore from the " W_BIN,
      "Puts the selected items of the " W_BIN " view back in their original folders.", "", 0xE7A7 /* Undo */, 0, { { 0 } }, 0 },
    { UC_RECYCLE_PURGE, "recycle", "delete", "Delete permanently from the " W_BIN,
      "Permanently deletes the selected items of the " W_BIN " view. Asks first.", "", IC_DELETE, 0, { { 0 } }, 0 },
    { UC_RECYCLE_EMPTY, "recycle", "empty", "Empty the " W_BIN,
      "Permanently deletes all the items that the " W_BIN " view shows. Asks first.", "", IC_DELETE, 0, { { 0 } }, 0 },
    { UC_KEEP, "keep", NULL, "Always keep on this device",
      "Keeps the selected files of a cloud folder, such as OneDrive, on this PC.", "", IC_PIN, SEL, { PATHS("items") }, 1 },
    { UC_FREE, "free", NULL, "Free up space",
      "Removes the local copy of the selected files of a cloud folder. They stay online.", "", IC_UNPIN, SEL,
      { PATHS("items") }, 1 },
    /* workspaces, plugins and portable mode (ui_workspace.c, ui_plugins.c) */
    { UC_WS_SAVE, "workspace", "save", "Save the workspace",
      "Saves the open tabs, the split and the panes as a workspace with the name you give: :workspace save Work.", "",
      IC_WORKSPACE, 0, { { "name", CMD_ARG_TEXT, true, true, NULL } }, 1 },
    { UC_WS_OPEN, "workspace", "open", "Open a workspace",
      "Opens the tabs, the split and the panes of a workspace. Saves the open workspace first.", "",
      IC_WORKSPACE, 0, { { "name", CMD_ARG_TEXT, true, true, NULL } }, 1 },
    { UC_WS_DELETE, "workspace", "delete", "Delete a workspace",
      "Deletes a saved workspace. Its folders and files don't change.", "", IC_DELETE, 0,
      { { "name", CMD_ARG_TEXT, false, true, NULL } }, 1 },
    { UC_WS_SHOW, "workspace", "show", "Show workspaces", "Shows the saved workspaces, with Open and Delete.", "",
      IC_WORKSPACE, 0, { { 0 } }, 0 },
    { UC_PLUGIN_SHOW, "plugin", "show", "Show plugins", "Shows the plugins, their state and what they add.", "",
      IC_PLUGIN, 0, { { 0 } }, 0 },
    { UC_PLUGIN_REVIEW, "plugin", "review", "Review a plugin",
      "Shows what a plugin adds and the text of its files, with Trust this version and Keep off. With no name, it "
      "shows the first plugin that needs a review.", "", IC_PLUGIN, 0, { { "plugin", CMD_ARG_TEXT, true, false,
        NULL } }, 1 },
    { UC_PLUGIN_OFF, "plugin", "off", "Turn off a plugin",
      "Turns off a plugin. Its commands, columns, previewers and sidebar sections go away until you trust it again.",
      "", IC_PLUGIN, 0, { { "plugin", CMD_ARG_TEXT, false, false, NULL } }, 1 },
    { UC_PLUGIN_RELOAD, "plugin", "reload", "Reload plugins", "Reads the plugin folder again.", "", IC_REFRESH, 0,
      { { 0 } }, 0 },
    { UC_PLUGIN_FOLDER, "plugin", "folder", "Open the plugin folder", "Opens the folder of the plugins in a new tab.",
      "", IC_FOLDER, 0, { { 0 } }, 0 },
    { UC_PLUGIN_NEW, "plugin", "new", "Make a sample plugin",
      "Makes a sample plugin with a command, a column, a previewer and a sidebar section, and opens its folder.", "",
      IC_ADD, 0, { { "plugin", CMD_ARG_TEXT, true, false, NULL } }, 1 },
    { UC_PORTABLE, "portable", NULL, "Portable mode",
      "Keeps Conqueror's data in the app folder and writes " W_NOTHING ". Takes effect the next time Conqueror starts.", "", IC_PORTABLE, 0,
      { { "state", CMD_ARG_CHOICE, true, false, portable_choices } }, 1 },
};

#ifdef __APPLE__
const CmdDef *ui_command_def(UiCmd id) {
    for (size_t i = 0; i < sizeof table / sizeof *table; i++)
        if (table[i].id == (int)id) return &table[i];
    return NULL;
}

/* Only a complete command matches. The address field calls this on Enter. */
UiCmd ui_command_id(const char *text) {
    for (size_t i = 0; i < sizeof table / sizeof *table; i++) {
        const CmdDef *d = &table[i];
        if (!d->name || (d->flags & CMD_NO_LINE)) continue;
        size_t n = strlen(d->name);
        if (strncmp(text, d->name, n)) continue;
        if (d->sub ? text[n] == ' ' && !strcmp(text+n+1, d->sub) : !text[n])
            return (UiCmd)d->id;
    }
    return UC_NONE;
}
#else
/* A build that only looks at disks (disks_release.h) has the reads, and the copies of files with a check. */
static bool looks(int id) {
    switch (id) {
    case UC_DISKS: case UC_DISKS_HEALTH: case UC_DISKS_TOOLS: case UC_DISKS_FACTS: case UC_DISKS_TABLE: case UC_DISKS_BOOT: case UC_DISKS_SECTORS:
    case UC_DISKS_MAP: case UC_DISKS_SECTOR: case UC_DISKS_WHERE: case UC_DISKS_PROGRAMS: case UC_DISKS_LARGEST: case UC_DISKS_CLEAN: case UC_DISKS_SCAN:
    case UC_DISKS_SPEED: case UC_DISKS_VALUES: case UC_DISKS_SELFTEST: case UC_DISKS_CHECK: case UC_DISKS_EVENTS: case UC_DISKS_REPORT:
    case UC_DISKS_HISTORY: case UC_DISKS_LOG: case UC_DISKS_FILES: case UC_DISKS_COPIES: case UC_DISKS_COPY: case UC_DISKS_CARD: case UC_DISKS_VERIFY:
    case UC_DISKS_HASHES:
        return true;
    default: {
        for (size_t i = 0; i < countof(table); i++) if (table[i].id == id) return !table[i].name || strcmp(table[i].name, "disks") != 0;
        return true;
    }
    }
}

/* A file dialog has one folder and no place for a view, a tab or a job of the main window. */
static bool not_in_dialog(int id) {
    static const char *const groups[] = {
        "backlatest", "clean", "coder", "commitcopy", "compare", "connect", "diskmap", "disks", "download", "duplicates", "edit", "games",
        "library", "net", "pane", "plugin", "portable", "profile", "recycle", "repos", "rules", "seeds", "send", "shrink", "split",
        "storage", "tab", "term", "timeline", "tree", "update", "whoami", "workspace",
    };
    if (!picker_active()) return false;
    if (id == UC_VIEW_TREE || id >= UC_PLUGIN_BASE) return true;
    for (size_t i = 0; i < countof(table); i++) {
        if (table[i].id != id) continue;
        if (!table[i].name) return false;
        if (!strncmp(table[i].name, "git", 3)) return true;
        for (size_t k = 0; k < countof(groups); k++) if (!strcmp(table[i].name, groups[k])) return true;
        return false;
    }
    return false;
}

static bool on_this_system(int id) {
    if (disks_look_only() && !looks(id)) return false;
#ifdef _WIN32
    return true;
#else
    return id != UC_DRIVE_FORMAT && id != UC_DRIVE_BITLOCKER && id != UC_DRIVE_OPTIMIZE && id != UC_DRIVE_DISCONNECT && id != UC_MORE && id != UC_PROMPT && id != UC_SHARE && id != UC_VERSIONS && id != UC_KEEP && id != UC_FREE &&
           id != UC_PLAYER_VLC && id != UC_DISKS_MOVE && id != UC_DISKS_SPLIT && id != UC_DISKS_MERGE && id != UC_DISKS_CLUSTER && id != UC_DISKS_CONVERT_FS &&
           id != UC_DISKS_CONVERT && id != UC_DISKS_SPACES && id != UC_DISKS_BASIC && id != UC_DISKS_FOLDER && id != UC_DISKS_DEFRAG && id != UC_DISKS_CACHE && id != UC_DISKS_COMPRESS && id != UC_DISKS_KEEPS && id != UC_DISKS_DEVDRIVE && id != UC_DISKS_NETBOOT;
#endif
}

bool ui_cmd_here(int id) { return on_this_system(id) && !not_in_dialog(id); }

void ui_commands_warm_icons(void) {
    static const float sizes[] = { 12, 14, 16 };
    for (size_t i = 0; i < countof(table); i++) {
        bool again = !table[i].icon;
        for (size_t k = 0; k < i && !again; k++) again = table[k].icon == table[i].icon;
        for (size_t s = 0; s < countof(sizes) && !again; s++) ui_icon(table[i].icon, sizes[s], L.window);
    }
}

void ui_commands_init(void) {
#ifdef _WIN32
    if (!disks_look_only()) { cmd_register(table, (int)countof(table)); return; }
#endif
    static CmdDef here[countof(table)];
    int n = 0;
    for (size_t i = 0; i < countof(table); i++) if (on_this_system(table[i].id)) here[n++] = table[i];
    cmd_register(here, n);
}

/* ---- items ----------------------------------------------------------------------------------------------------- */

/* A typed word as a full path: relative words start at the folder of the tab. */
static bool full_path(const Tab *t, const char *word, wchar_t *out, int cap) {
    wchar_t w[ADDR_MAX], joined[ADDR_MAX];
    w_from_u8(w, ADDR_MAX, word, -1);
    bool absolute = plat_has_root(w);
    if (absolute) wcscpy(joined, w);
    else if (t && t->kind == LOC_DIR && t->path) { if (!path_join(joined, ADDR_MAX, t->path, w)) return false; }
    else return false;
    return path_normalize(out, cap, joined);
}

/* The items a command works on, for one run. */
typedef struct Items {
    const wchar_t *const *list;
    int n;
    wchar_t **owned;                /* freed after the run */
    int owned_n;
} Items;

static void items_free(Items *it) {
    for (int i = 0; i < it->owned_n; i++) free(it->owned[i]);
    free(it->owned);
    memset(it, 0, sizeof *it);
}

/* argv words from `from` on, as full paths. */
static bool items_from_words(Items *it, const Tab *t, const char *const *argv, int argc, int from) {
    if (from >= argc) return false;
    it->owned = calloc((size_t)(argc - from), sizeof *it->owned);
    if (!it->owned) return false;
    for (int i = from; i < argc; i++) {
        wchar_t *p = malloc(sizeof(wchar_t) * ADDR_MAX);
        if (!p) break;
        if (!full_path(t, argv[i], p, ADDR_MAX)) { free(p); continue; }
        it->owned[it->owned_n++] = p;
    }
    it->list = (const wchar_t *const *)it->owned;
    it->n = it->owned_n;
    return it->n > 0;
}

static void items_from_selection(Items *it, Tab *t) {
    it->owned_n = ui_xfer_selection(t, &it->owned);
    it->list = (const wchar_t *const *)it->owned;
    it->n = it->owned_n;
}

/* The menu's items, else the words, else the selection. */
static void items_get(Items *it, Tab *t, const wchar_t *const *paths, int n, const char *const *argv, int argc, int from) {
    memset(it, 0, sizeof *it);
    if (paths && n > 0) { it->list = paths; it->n = n; return; }
    if (items_from_words(it, t, argv, argc, from)) return;
    items_free(it);
    items_from_selection(it, t);
}

/* One folder: the menu's item, the typed word, or the folder of the tab. */
static bool one_folder(Tab *t, const wchar_t *const *paths, int n, const char *const *argv, int argc, wchar_t *out) {
    if (paths && n > 0) { wcsncpy(out, paths[0], ADDR_MAX - 1); out[ADDR_MAX - 1] = 0; return true; }
    if (argc > 0) return full_path(t, argv[0], out, ADDR_MAX);
    if (t && t->kind == LOC_DIR && t->path) { wcsncpy(out, t->path, ADDR_MAX - 1); out[ADDR_MAX - 1] = 0; return true; }
    return false;
}

static void copy_paths(const wchar_t *const *list, int n) {
    shell_copy_paths(list, n);
    app_toast(n == 1 ? "Copied the path" : "Copied %d paths", n);
}

/* Paths that share the first one's parent, first in the list: the shell's verbs want one folder. */
static int same_parent(const wchar_t **list, int n) {
    if (n < 2) return n;
    wchar_t a[ADDR_MAX], b[ADDR_MAX];
    if (!path_parent(list[0], a, ADDR_MAX)) return 1;
    int k = 1;
    for (int i = 1; i < n; i++) {
        if (!path_parent(list[i], b, ADDR_MAX) || plat_path_cmp(a, b) != 0) continue;
        const wchar_t *x = list[k]; list[k] = list[i]; list[i] = x;
        k++;
    }
    return k;
}

static void everywhere(Tab *t, const char *text) {
    if (t->kind != LOC_HOME) tab_go(t, LOC_HOME, NULL, NULL);
    else if (t == front_tab()) app_show_files();   /* tab_go does this too: the results show, and not Downloads */
    tab_set_content(t, false);
    snprintf(t->filter, sizeof t->filter, "%s", text);
    bare_focus(BARE_ID("search"));
    bare_edit(BARE_ID("search"), BARE_EDIT_TEXT_END);
}

/* The words after the command, joined with spaces. */
static void join_words(const char *const *argv, int argc, char *out, int cap) {
    int k = 0;
    out[0] = 0;
    for (int i = 0; i < argc && k < cap; i++) k += snprintf(out + k, (size_t)(cap - k), "%s%s", i ? " " : "", argv[i]);
}

/* The words after the command for a paired computer: a word with a space, a tab or a ";" gets quotes, so the peer
 * splits the text into the same words. False when a word has a quote (the words have no escapes). */
static bool join_quoted(const char *const *argv, int argc, char *out, int cap) {
    int k = 0;
    out[0] = 0;
    for (int i = 0; i < argc; i++) {
        if (strchr(argv[i], '"')) return false;
        bool q = !argv[i][0] || argv[i][0] == '@' || strpbrk(argv[i], " \t;") != NULL;
        int w = snprintf(out + k, (size_t)(cap - k), q ? "%s\"%s\"" : "%s%s", i ? " " : "", argv[i]);
        if (w < 0 || w >= cap - k) return false;   /* too long */
        k += w;
    }
    return true;
}

/* The words of a search or a filter. A word with a space gets its quotes again, after the "-" and the key (tag:"work trip"):
 * with a quote before the key, the key is a plain word. */
static void join_query(const char *const *argv, int argc, char *out, int cap) {
    int k = 0;
    out[0] = 0;
    for (int i = 0; i < argc && k < cap; i++) {
        const char *s = argv[i];
        int at = s[0] == '-' && s[1] ? 1 : 0, c = at;
        bool q = strpbrk(s, " \t") && !strchr(s, '"');
        while ((s[c] >= 'a' && s[c] <= 'z') || (s[c] >= 'A' && s[c] <= 'Z')) c++;
        if (c - at > 1 && s[c] == ':' && s[c + 1] && s[c + 1] != ' ') at = c + 1;   /* "Re: meeting" and "C:\My Folder" have no key */
        k += snprintf(out + k, (size_t)(cap - k), q ? "%s%.*s\"%s\"" : "%s%.*s%s", i ? " " : "", at, s, s + at);
    }
}

static bool open_folder_first(Tab *t) {
    if (t->kind == LOC_DIR) return true;
    app_toast("Open a folder first");
    return false;
}

static void set_hidden(bool on) {
    app.show_hidden = on;
    for (int i = 0; i < app.tab_count; i++) tab_reload(app.tabs[i], true);
}

static void sort_by(Tab *t, FsSort s, bool desc_default, const char *const *argv, int argc) {
    bool desc = desc_default;
    if (argc > 0) desc = !_stricmp(argv[0], "descending");
    tab_set_sort(t, s, desc);
}

/* "Add cover art" and "Remove cover art" (covers.h): a picture for the selected songs, in the cover cache of
 * Conqueror. The music files do not change. */
static bool cover_art(const Items *it, bool add) {
    const wchar_t **songs = malloc(sizeof *songs * (size_t)(it->n > 0 ? it->n : 1));
    if (!songs) return false;
    int k = 0;
    for (int i = 0; i < it->n; i++) {
        uint32_t a = plat_attrs(it->list[i]);
        if (a != PLAT_ATTR_INVALID && !(a & PLAT_ATTR_DIRECTORY) && player_is_audio(it->list[i])) songs[k++] = it->list[i];
    }
    if (!k) { app_toast("Select a song first"); free(songs); return false; }
    if (!add) {
        int removed = 0;
        for (int i = 0; i < k; i++)
            if (covers_remove_own(songs[i])) removed++;
        if (!removed) app_toast(k == 1 ? "The song has no cover art that you added" : "The songs have no cover art that you added");
        else app_toast(removed == 1 ? "Removed the cover art" : "Removed the cover art of %d songs", removed);
        app_wake();
        free(songs);
        return removed > 0;
    }
    static const PlatFileType types[] = {
        { L"Pictures", L"*.jpg;*.jpeg;*.png;*.webp;*.bmp;*.gif;*.tif;*.tiff;*.heic;*.avif" },
        { L"All files", L"*.*" },
    };
    wchar_t dir[ADDR_MAX], picture[PLAT_PATH_MAX];
    if (!path_parent(songs[0], dir, ADDR_MAX)) dir[0] = 0;
    if (!picker_one(dir, false, L"Choose the cover art", types, countof(types), picture, countof(picture))) {
        free(songs);
        return true;   /* the user closed the dialog */
    }
    int done = 0, result = 1;
    for (int i = 0; i < k && result != 0; i++) {
        result = covers_set_own(songs[i], picture);
        if (result > 0) done++;
    }
    if (result == 0) app_toast("Can't read this picture");
    else if (done < k) app_toast(done ? "Couldn't add the cover art to some songs" : "Couldn't use this picture");
    else app_toast(k == 1 ? "Added the cover art" : "Added the cover art to %d songs", k);
    app_wake();
    free(songs);
    return done > 0;
}

/* ---- Eject ----------------------------------------------------------------------------------------------------- */

#ifdef _WIN32
/* The verb of the shell gives success also when another program keeps the drive in use. So a worker waits until the
 * volume is gone, and only then Conqueror says that the drive is safe to remove. */
typedef struct Ejecting { wchar_t root[PLAT_PATH_MAX]; char tag[128]; PlatAtomic state; } Ejecting;
enum { EJECT_FREE, EJECT_WAIT, EJECT_GONE, EJECT_IN_USE };
static Ejecting ejecting[8];

static unsigned eject_wait(void *arg) {
    Ejecting *e = arg;
    uint32_t mode = plat_quiet_errors_begin();
    int gone = 0;
    for (int i = 0; i < 40 && gone < 2; i++) {   /* 20 seconds */
        plat_sleep(500);
        /* Two reads: for a moment, a volume that Windows locks does not answer. */
        uint64_t total;
        bool away = plat_drive_type(e->root) == PLAT_DRIVE_NONE || !plat_disk_space(e->root, NULL, &total, NULL);
        gone = away ? gone + 1 : 0;
    }
    plat_quiet_errors_end(mode);
    plat_atomic_set(&e->state, gone >= 2 ? EJECT_GONE : EJECT_IN_USE);
    app_wake();
    return 0;
}

static bool eject_watch(const wchar_t *root, const char *tag) {
    for (int i = 0; i < (int)countof(ejecting); i++) {
        Ejecting *e = &ejecting[i];
        if (plat_atomic_get(&e->state) != EJECT_FREE) continue;
        wcsncpy(e->root, root, PLAT_PATH_MAX - 1);
        e->root[PLAT_PATH_MAX - 1] = 0;
        snprintf(e->tag, sizeof e->tag, "%s", tag);
        plat_atomic_set(&e->state, EJECT_WAIT);
        if (plat_thread_detach(eject_wait, e)) return true;
        plat_atomic_set(&e->state, EJECT_FREE);
        break;
    }
    return false;
}
#endif

void ui_cmd_frame(void) {
#ifdef _WIN32
    for (int i = 0; i < (int)countof(ejecting); i++) {
        Ejecting *e = &ejecting[i];
        long state = plat_atomic_get(&e->state);
        if (state == EJECT_GONE) app_toast("Ejected %s. It's safe to remove.", e->tag);
        else if (state == EJECT_IN_USE) app_toast("%s is still in use. Close the files that are open on it, then eject it again.", e->tag);
        else continue;
        plat_atomic_set(&e->state, EJECT_FREE);
        shell_refresh_drives();
    }
#endif
}

/* In an archive, the actions for files on disk aren't available. */
static bool disk_only(int id) {
    switch (id) {
    case UC_GROUP: case UC_MOVE_TO: case UC_COPY_TO: case UC_PANE_COPY: case UC_PANE_MOVE: case UC_SHARE:
    case UC_TERMINAL: case UC_PROMPT: case UC_CODE: case UC_FOLDER_PROPERTIES: case UC_PROPERTIES: case UC_NEW_FOLDER:
    case UC_SIZE_CALC: case UC_SIZE_RECALC: case UC_SEARCH_INCLUDE: case UC_CONTENTS: case UC_WATCHED: case UC_UNWATCH:
    case UC_PLAY: case UC_PLAY_OVER: case UC_MORE: case UC_CUT: case UC_COPY: case UC_COPY_PATH: case UC_OPEN_WITH: case UC_OPEN_ALWAYS:
    case UC_FOLDER_ICON: case UC_COVER_ADD: case UC_COVER_REMOVE: case UC_HASH: case UC_IN_USE: case UC_VERSIONS: case UC_KEEP: case UC_FREE:
    case UC_SHRINK: case UC_SEEDS_BACK: case UC_SEEDS_PACK:
        return true;
    default:
        return false;
    }
}

/* ---- the unattended mode (rules) ------------------------------------------------------------------------------- */

static struct {
    bool on;
    OpsConflict how;
    UiNote note;
    char why[160];
} U;

void ui_cmd_unattended_begin(OpsConflict how) {
    U.on = true;
    U.how = how;
    U.note = UI_NOTE_NONE;
    U.why[0] = 0;
}
void ui_cmd_unattended_note(UiNote note, const char *why) {
    if (!U.on || U.note != UI_NOTE_NONE || note == UI_NOTE_NONE) return;
    U.note = note;
    snprintf(U.why, sizeof U.why, "%s", why ? why : "");
}
UiNote ui_cmd_unattended_last(char *why, int cap) {
    if (why && cap > 0) snprintf(why, (size_t)cap, "%s", U.why);
    return U.note;
}
void ui_cmd_unattended_end(void) { U.on = false; }
bool ui_cmd_unattended(OpsConflict *how) {
    if (U.on && how) *how = U.how;
    return U.on;
}

/* In the unattended mode: a rule can run only commands with CMD_IN_RULES. A command that changes files works only
 * on the items it gets (never on the selection), and never deletes permanently. */
static bool unattended_refuses(int id, const char *const *argv, int argc, const wchar_t *const *paths, int n) {
    const CmdDef *d = cmd_by_id(id);
    if (!d || !(d->flags & CMD_IN_RULES)) return true;
    if (id == UC_DELETE_PERMANENT) return true;
    for (int i = 0; i < argc; i++)
        if (argv[i] && !_stricmp(argv[i], "permanent") && id == UC_DELETE) return true;
    if ((d->flags & CMD_CHANGES_FILES) && !(paths && n > 0)) return true;
    if ((id == UC_MOVE_TO || id == UC_COPY_TO) && argc < 1) return true;   /* no destination: it would ask */
    return false;
}

/* True when the command would work on the selection of a folder view that does not show (a tool, Downloads or an
 * editor is in its place). These commands change, send or remove files, or write in them. */
static bool takes_hidden_selection(int id, const Tab *t, int argc) {
    switch (id) {
    case UC_OPEN: case UC_DELETE: case UC_DELETE_PERMANENT: case UC_GROUP: if (argc > 0) return false; break;   /* the typed items */
    case UC_SHRINK: case UC_SHORTCUT_CREATE: if (argc > 0) return false; break;
    case UC_MOVE_TO: case UC_COPY_TO: case UC_SEND: case UC_LABEL: case UC_RATE:
        if (argc > 1) return false;
        break;   /* a destination (a computer, a color, the stars), then the typed items */
    case UC_TAG: case UC_UNTAG: case UC_META: case UC_IMAGE_CONVERT: case UC_IMAGE_RESIZE: case UC_PANE_COPY: case UC_PANE_MOVE:
    case UC_RENAME: case UC_CUT: case UC_COPY: case UC_ARC_RENAME: case UC_ARC_DELETE: break;
    case UC_ARC_EXTRACT_HERE: case UC_ARC_EXTRACT_TO: case UC_ARC_CONVERT: case UC_ARC_INFO: case UC_ARC_COMMENT: case UC_ARC_REPAIR: break;
    default: return false;
    }
    return t == active_tab() && (ui_download_shown() || (ui_tools_shown() && !ui_tools_map_shown()) ||
                                 ui_coder_shown() || ui_vedit_shown());
}

/* ---- running --------------------------------------------------------------------------------------------------- */

bool ui_cmd_run(int id, Tab *t, const char *const *argv, int argc, const wchar_t *const *paths, int n) {
    if (!t) return false;
    if (disks_look_only() && !looks(id)) { app_toast(DISKS_LOOK_TEXT); return false; }
    if (not_in_dialog(id)) { app_toast("Open Conqueror to use this. It isn't available in a file dialog."); return false; }
    if (U.on && unattended_refuses(id, argv, argc, paths, n)) {
        app_toast("This command can't run in a rule.");
        ui_cmd_unattended_note(UI_NOTE_REFUSED, "This command can't run in a rule.");
        return false;
    }
    if (id >= UC_PLUGIN_BASE) return ui_plugins_run(id, t, argv, argc, paths, n);
    bool dir = t->kind == LOC_DIR;
    if (!(paths && n) && takes_hidden_selection(id, t, argc)) {
        app_toast("Go back to the folder first.");
        return false;
    }
    if (t->arc && !(paths && n) && disk_only(id)) {
        app_toast("This action isn't available in archives. Extract the files first.");
        return false;
    }
    wchar_t folder[ADDR_MAX];
    Items it = { 0 };
    bool ok = true;
    bool many = id == UC_ARC_EXTRACT_HERE || id == UC_ARC_EXTRACT_TO;
    if (!(paths && n) && !t->arc && (many || id == UC_ARC_CONVERT || id == UC_ARC_INFO || id == UC_ARC_COMMENT || id == UC_ARC_REPAIR)) {
        /* the palette and the ":" line give no items: use the selected archives */
        items_get(&it, t, NULL, 0, argv, argc, 0);
        int k = 0;
        for (int i = 0; i < it.owned_n; i++) {
            uint32_t a = plat_attrs(it.owned[i]);
            if (a != PLAT_ATTR_INVALID && !(a & PLAT_ATTR_DIRECTORY) && arcview_is_archive_name(it.owned[i])) it.owned[k++] = it.owned[i];
            else free(it.owned[i]);
        }
        it.owned_n = it.n = k;
        if (k && (many || k == 1)) { paths = it.list; n = k; }
    }
    switch (id) {
    /* ---- tabs and places ---- */
    case UC_TAB_NEW:
        if ((paths && n) || argc) {
            items_get(&it, t, paths, n, argv, argc, 0);
            int before = app.tab_count;
            for (int i = 0; i < it.n; i++) app_new_tab(LOC_DIR, it.list[i], false);
            int added = app.tab_count - before;   /* at the limit of tabs, app_new_tab adds none and tells why */
            if (added) app_toast(added == 1 ? "Opened in a new tab" : "Opened %d new tabs", added);
            else ok = false;
        } else {
            app_new_tab(t->kind, t->path, true);
        }
        break;
    case UC_TAB_CLOSE:   /* the tab on the screen, as Ctrl+W: never a folder tab behind an editor or Downloads */
        if (ui_coder_shown()) return ui_cmd(UC_CODER_CLOSE, t);
        if (ui_vedit_shown()) return ui_cmd(UC_EDIT_CLOSE, t);
        if (ui_download_shown()) ui_download_close_tab();
        else app_close_tab(app.active);
        break;
    case UC_TAB_WINDOW: app_move_tab_to_window(); break;
    case UC_WINDOW_NEW: {
        /* A new tab at the folder, then that tab goes to a window of its own. It stays behind the current tab, so
         * that this window shows the same tab after the move. Only one tab can move at a time. */
        if (app_tab_moving()) { ok = false; break; }
        int before = app.tab_count;
        if (((paths && n) || argc) && one_folder(t, paths, n, argv, argc, folder)) app_new_tab(LOC_DIR, folder, false);
        else app_new_tab(t->kind, t->path, false);
        if (app.tab_count > before) app_move_tab_to_window_at(app.active + 1, false, 0, 0);
        else ok = false;   /* no new tab: the current tab must not move */
        break;
    }
    case UC_FULLSCREEN: plat_window_fullscreen(); break;
    case UC_SHORTCUT_CREATE: case UC_SHORTCUT_PASTE: {
        /* Create shortcut: next to each item. Paste shortcut: here, to each file on the clipboard. */
        wchar_t **clip = NULL;
        int clip_n = 0;
        if (id == UC_SHORTCUT_PASTE) {
            if (!open_folder_first(t)) { ok = false; break; }
            bool cut = false;
            clip_n = clip_get_files(&clip, &cut, plat_ui_owner());
            if (clip_n <= 0) { app_toast("Copy files first, then paste a " W_SHORTCUT "."); ok = false; break; }
        } else {
            items_get(&it, t, paths, n, argv, argc, 0);
            if (!it.n) { app_toast("Select the items first"); ok = false; break; }
        }
        const wchar_t *const *list = id == UC_SHORTCUT_PASTE ? (const wchar_t *const *)clip : it.list;
        int count = id == UC_SHORTCUT_PASTE ? clip_n : it.n, made = 0, on_desktop = 0;
        uint32_t err = 0;
        wchar_t last[ADDR_MAX] = L"";
        wchar_t **links = calloc(count > 0 ? (size_t)count : 1, sizeof *links);   /* all of them: one Undo step */
        int kept = 0;
        for (int i = 0; i < count; i++) {
            wchar_t where[ADDR_MAX];
            if (id == UC_SHORTCUT_PASTE) wcsncpy(where, t->path, ADDR_MAX - 1), where[ADDR_MAX - 1] = 0;
            bool root = id == UC_SHORTCUT_CREATE && !path_parent(list[i], where, ADDR_MAX);
            if (root) {   /* a drive has no folder next to it: the shortcut goes on the desktop, as in Explorer */
                PlatChar *desktop = plat_known_folder(PLAT_FOLDER_DESKTOP, 0);
                if (!desktop) { err = PLAT_ERR_PATH_NOT_FOUND; continue; }
                wcsncpy(where, desktop, ADDR_MAX - 1);
                where[ADDR_MAX - 1] = 0;
                free(desktop);
            }
            uint32_t e = ops_new_shortcut(where, list[i], last, ADDR_MAX);
            if (e) err = e;
            else {
                made++;
                on_desktop += root;
                if (links && (links[kept] = w_dup(last))) kept++;
            }
        }
        if (clip) clip_free_list(clip, clip_n);
        if (kept > 1) {
            char what[64];
            snprintf(what, sizeof what, "%d " W_SHORTCUT "s", kept);
            ui_undo_copies((const wchar_t *const *)links, kept, what);
        }
        for (int i = 0; i < kept; i++) free(links[i]);
        free(links);
        if (made == 1) {
            char name[NAME_MAX_U8];
            u8_from_w(name, sizeof name, path_leaf(last), -1);
            ui_undo_new_file(last, name);
            wchar_t in[ADDR_MAX];
            if (t->kind == LOC_DIR && t->path && path_parent(last, in, ADDR_MAX) && !plat_path_cmp(in, t->path)) tab_select_soon(t, name);
        }
        if (made && !err && on_desktop == made) app_toast(made == 1 ? "Created a " W_SHORTCUT " on the desktop" : "Created %d " W_SHORTCUT "s on the desktop", made);
        else if (made && !err) app_toast(made == 1 ? "Created a " W_SHORTCUT : "Created %d " W_SHORTCUT "s", made);
        else if (made) app_toast("Created %d " W_SHORTCUT "s. Some couldn't be created (" W_ERROR " %lu).", made, (unsigned long)err);
        else { app_toast("Couldn't create the " W_SHORTCUT " (" W_ERROR " %lu).", (unsigned long)err); ok = false; }
        if (t->kind == LOC_DIR) tab_reload(t, true);
        break;
    }
    case UC_DRIVE_EJECT: {
        if (!one_folder(t, paths, n, argv, argc, folder) || !shell_is_drive(folder)) { app_toast("Choose a drive first"); ok = false; break; }
        const wchar_t *one[] = { folder };
        char tag[128];
        Drive ds[32];
        int nd = shell_drives(ds, 32), at = shell_drive_of(ds, nd, folder);
        if (at >= 0) shell_drive_tag(&ds[at], tag, sizeof tag);
        else snprintf(tag, sizeof tag, "%lc:", folder[0]);
        const char *copy = ui_instant_uses_drive(folder);
        if (copy) { app_toast("%s is still needed to copy %s. Wait until the copy finishes.", tag, copy); ok = false; break; }
        copy = ui_copies_use_drive(folder);
        if (copy) { app_toast("The copy of %s still uses %s. Wait until it finishes, or stop it.", copy, tag); ok = false; break; }
        if (ui_disks_busy()) { app_toast("A disk job is running. Wait until it finishes."); ok = false; break; }
        ui_seeds_let_go(one, 1);   /* the helper of the seeds can hold their sources open */
        ui_backup_let_go(folder);
        if (!plat_shell_menu_verb("eject", NULL, one, 1)) { app_toast("Couldn't eject %s. Close the files that are open on it, then try again.", tag); ok = false; }
#ifdef _WIN32
        else if (eject_watch(folder, tag)) app_toast("Ejecting %s\xE2\x80\xA6", tag);
        else app_toast("Wait until Windows says that you can remove %s.", tag);
#else
        else app_toast("Ejected %s. It's safe to remove.", tag);
#endif
        shell_refresh_drives();
        break;
    }
    case UC_DRIVE_FORMAT: case UC_DRIVE_DISCONNECT: {
        if (!one_folder(t, paths, n, argv, argc, folder) || !shell_is_drive(folder)) { app_toast("Choose a drive first"); ok = false; break; }
        const wchar_t *one[] = { folder };
        const char *copy = ui_instant_uses_drive(folder);
        if (!copy) copy = ui_copies_use_drive(folder);
        if (copy) { app_toast("%lc: is still needed to copy %s. Wait until the copy finishes.", folder[0], copy); ok = false; break; }
        if (ui_disks_busy()) { app_toast("A disk job is running. Wait until it finishes."); ok = false; break; }
        if (id == UC_DRIVE_DISCONNECT && plat_drive_type(folder) != PLAT_DRIVE_REMOTE) { app_toast("This isn't a network drive."); ok = false; break; }
        ok = plat_shell_menu_verb(id == UC_DRIVE_FORMAT ? "format" : "disconnect", NULL, one, 1);
        if (!ok) app_toast(id == UC_DRIVE_FORMAT ? "Couldn't open the Format window of Windows." : "Couldn't disconnect the drive.");
        shell_refresh_drives();
        break;
    }
    case UC_DRIVE_BITLOCKER:
        ok = plat_ui_shell_open(NULL, L"control.exe", L"/name Microsoft.BitLockerDriveEncryption", NULL, true);
        if (!ok) app_toast("Couldn't open the BitLocker settings.");
        break;
    case UC_DRIVE_OPTIMIZE:
        ok = plat_ui_shell_open(NULL, L"dfrgui.exe", NULL, NULL, true);
        if (!ok) app_toast("Couldn't open Optimize Drives.");
        break;
    case UC_TAB_REOPEN: app_reopen_tab(); break;
    case UC_GO_HOME: tab_go(t, LOC_HOME, NULL, NULL); break;
    case UC_GO_PC: tab_go(t, LOC_THISPC, NULL, NULL); break;
    case UC_GO_UP: tab_up(t); break;
    case UC_GO_BACK: tab_back(t); break;
    case UC_GO_FORWARD: tab_forward(t); break;
    case UC_GO_TO:
        if (one_folder(t, paths, n, argv, argc, folder)) tab_go(t, LOC_DIR, folder, NULL);
        else ok = false;
        break;
    case UC_REFRESH: {   /* the user asks again, also after Cancel on the sign-in or server key sheet */
        RemoteView *v = t->remote && t->path ? remoteview_of(t->path, false) : NULL;
        if (v && v->cancelled) remoteview_retry(v);
        git_look_again();
        tab_reload(t, true);
        break;
    }
    case UC_ADDRESS: app_begin_edit(); break;
    case UC_CONNECT: {
        char text[1024];
        join_words(argv, argc, text, (int)sizeof text);
        ui_remote_connect(text);
        break;
    }
    case UC_NET: ui_net_open(NULL); break;
    case UC_NET_LOCK: ui_net_open("lock"); break;
    case UC_NET_RECOVERY: ui_net_open("recovery"); break;
    case UC_NET_RESTORE: ui_net_open("restore"); break;
    case UC_NET_RESET: ui_net_open("reset"); break;
    case UC_NET_FORGET: {
        char text[256];
        join_words(argv, argc, text, (int)sizeof text);
        ok = ui_net_forget(text);
        break;
    }
    case UC_NET_SHARE: ui_net_open("share"); break;
    case UC_NET_JOIN: {
        char text[256] = "";
        if (argc > 1) join_words(argv + 1, argc - 1, text, (int)sizeof text);
        ok = ui_net_join(argc > 0 ? argv[0] : NULL, text);
        break;
    }
    case UC_NET_ADD: ok = ui_net_add_address(argc > 0 ? argv[0] : NULL); break;
    case UC_DL_OPEN: case UC_DL_LOCATE: case UC_DL_FOLDER: case UC_DL_TOGGLE: case UC_DL_NOW:
    case UC_DL_OPTIONS: case UC_DL_AGAIN: case UC_DL_LINK: case UC_DL_PATH: case UC_DL_DIR:
    case UC_DL_NAME: case UC_DL_ERROR: case UC_DL_TOP: case UC_DL_UP: case UC_DL_DOWN:
    case UC_DL_RETRY_ALL: case UC_DL_PASTE: case UC_DL_STOP_SEED: case UC_DL_FILES: case UC_DL_UPDATE:
    case UC_DL_BOTTOM: case UC_DL_REMOVE: case UC_DL_CLEAR: case UC_DL_LIMITS:
    case UC_DOWNLOAD: case UC_DOWNLOAD_UI: case UC_DOWNLOAD_PAUSE: case UC_DOWNLOAD_RESUME: case UC_DOWNLOAD_LIMIT:
        ok = ui_download_run(id, t, argv, argc);
        break;
    case UC_CLEAN: {   /* the screen does not need a folder in the tab. The folder of a menu, else the typed folder, else the PC */
        wchar_t cf[ADDR_MAX];
        if (paths && n == 1 && paths[0] && wcslen(paths[0]) < ADDR_MAX) wcscpy(cf, paths[0]);   /* "Find space to clean here" */
        else if (argc > 0 && !full_path(t, argv[0], cf, ADDR_MAX)) { app_toast("Enter the full path of a folder."); ok = false; break; }
        ok = ui_clean_open(t, (paths && n == 1) || argc > 0 ? cf : NULL);
        break;
    }
    case UC_LIBRARY: {
        LibPage page = LIB_PAGE_LAST;
        for (int k = 0; argc > 0 && k < LIB_PAGES; k++) if (!_stricmp(argv[0], library_choices[k])) page = (LibPage)k;
        ok = ui_library_open(t, page);
        break;
    }
    case UC_LIBRARY_FOLDERS: ui_library_open_folders(t); break;
    case UC_LIBRARY_SCAN: ok = ui_library_open(t, LIB_PAGE_LAST); if (ok) library_rescan(); break;
    case UC_CLEAN_SURFACE: case UC_CLEAN_MID: case UC_CLEAN_DEEP: case UC_CLEAN_EXTREME: case UC_CLEAN_ALL: {
        wchar_t cf[ADDR_MAX];
        if (paths && n == 1 && paths[0] && wcslen(paths[0]) < ADDR_MAX) wcscpy(cf, paths[0]);
        else if (argc > 0 && !full_path(t, argv[0], cf, ADDR_MAX)) { app_toast("Enter the full path of a folder."); ok = false; break; }
        ui_clean_level((int)(id - UC_CLEAN_SURFACE));   /* before the open: the first marks of the scan follow the level */
        ok = ui_clean_open(t, (paths && n == 1) || argc > 0 ? cf : NULL);
        break;
    }
    case UC_CLEAN_WINDOWS: ok = ui_clean_page(t, CP_WINDOWS); break;
    case UC_CLEAN_APPS: ok = ui_clean_page(t, CP_APPS); break;
    case UC_CLEAN_STARTUP: ok = ui_clean_page(t, CP_STARTUP); break;
    case UC_CLEAN_REPORT: {   /* `:clean report [csv|json] [folder]` */
        wchar_t cf[ADDR_MAX];
        if (argc > 1 && !full_path(t, argv[1], cf, ADDR_MAX)) { app_toast("Enter the full path of a folder."); ok = false; break; }
        ok = ui_clean_report(argc > 0 && !_stricmp(argv[0], "json"), argc > 1 ? cf : NULL);
        break;
    }
    case UC_GAMES: ok = ui_games_open(t); break;
    case UC_SEEDS: ok = ui_seeds_open(t); break;
    case UC_SEEDS_BACK_ALL: ok = ui_seeds_back_all(); break;
    case UC_SEEDS_CHECK: ok = ui_seeds_check(); break;
    case UC_SHRINK: case UC_SEEDS_BACK: case UC_SEEDS_PACK:
        items_get(&it, t, paths, n, argv, argc, 0);
        if (!it.n) { app_toast("Select the items first"); ok = false; break; }
        ok = id == UC_SHRINK ? ui_seeds_shrink(it.list, it.n) : id == UC_SEEDS_BACK ? ui_seeds_back(it.list, it.n) : ui_seeds_pack(it.list, it.n, NULL);
        break;
    case UC_SEEDS_PLANT: {
        wchar_t packet[ADDR_MAX];
        if (paths && n == 1 && wcslen(paths[0]) < ADDR_MAX) wcscpy(packet, paths[0]);
        else if (argc > 0 && !full_path(t, argv[0], packet, ADDR_MAX)) { app_toast("Enter the full path of a seed packet."); ok = false; break; }
        ok = ui_seeds_plant((paths && n == 1) || argc > 0 ? packet : NULL);
        break;
    }
    case UC_GAMES_ADD: {
        wchar_t gf[ADDR_MAX];
        if (argc > 0 && !full_path(t, argv[0], gf, ADDR_MAX)) { app_toast("Enter the full path of a program or a folder."); ok = false; break; }
        ok = argc > 0 || (paths && n == 1) ? ui_games_add(t, paths && n == 1 ? paths[0] : gf) : ui_games_add_by_hand(t);
        break;
    }
    case UC_DISKS: case UC_DISKS_FORMAT: case UC_DISKS_RENAME: case UC_DISKS_LETTER: case UC_DISKS_NEW: case UC_DISKS_DELETE: case UC_DISKS_RESIZE:
    case UC_DISKS_SETUP: case UC_DISKS_SPACE: case UC_DISKS_CLONE: case UC_DISKS_CLONE_PART: case UC_DISKS_COMPARE: case UC_DISKS_IMAGE: case UC_DISKS_RESTORE: case UC_DISKS_HEALTH:
    case UC_DISKS_CONTINUE: case UC_DISKS_TOOLS: case UC_DISKS_FACTS: case UC_DISKS_TABLE: case UC_DISKS_BOOT: case UC_DISKS_SECTORS: case UC_DISKS_MAP:
    case UC_DISKS_SECTOR: case UC_DISKS_NEWPC: case UC_DISKS_RESCUEMENU: case UC_DISKS_VOLUMES: case UC_DISKS_STARTS: case UC_DISKS_PCSTART: case UC_DISKS_NETBOOT: case UC_DISKS_POOLS: case UC_DISKS_PROGRAMS: case UC_DISKS_LARGEST: case UC_DISKS_CLEAN: case UC_DISKS_SCAN: case UC_DISKS_SPEED:
    case UC_DISKS_VALUES: case UC_DISKS_SELFTEST: case UC_DISKS_CHECK: case UC_DISKS_EVENTS: case UC_DISKS_REPORT: case UC_DISKS_HISTORY: case UC_DISKS_LOG: case UC_DISKS_PLANNED:
    case UC_DISKS_TRIM: case UC_DISKS_STATE: case UC_DISKS_FOLDER: case UC_DISKS_LEVELS: case UC_DISKS_PARK: case UC_DISKS_DEFRAG: case UC_DISKS_CACHE: case UC_DISKS_COMPRESS: case UC_DISKS_KEEPS: case UC_DISKS_DEVDRIVE: case UC_DISKS_BITLOCKER: case UC_DISKS_FILES: case UC_DISKS_VALUES_EDIT: case UC_DISKS_SERIAL: case UC_DISKS_LOGICAL: case UC_DISKS_FAT32:
    case UC_DISKS_WIPE_SPACE: case UC_DISKS_BASIC: case UC_DISKS_SPACES: case UC_DISKS_ISCSI: case UC_DISKS_RECOVER: case UC_DISKS_RESCUE: case UC_DISKS_FIX: case UC_DISKS_ERASE: case UC_DISKS_CLEAR: case UC_DISKS_LAYOUT: case UC_DISKS_MOVE: case UC_DISKS_SPLIT: case UC_DISKS_MERGE: case UC_DISKS_REPAIR: case UC_DISKS_CLUSTER: case UC_DISKS_CONVERT_FS: case UC_DISKS_CONVERT: case UC_DISKS_COPIES: case UC_DISKS_IMAGES: case UC_DISKS_BACKUPS: case UC_DISKS_TRIAL: {
        char drive[ADDR_MAX * 3] = "";
        if (paths && n == 1) u8_from_w(drive, sizeof drive, paths[0], -1);
        else if (argc > 0) snprintf(drive, sizeof drive, "%s", argv[0]);
        ok = ui_disks_run((int)id, t, drive[0] ? drive : NULL);
        break;
    }
    case UC_DISKS_RUN: ok = argc > 0 && ui_backup_run(argv[0]); break;
    case UC_DISKS_REMOTE_IMAGE: ok = ui_disks_remote(t, argc > 0 ? argv[0] : NULL); break;
    case UC_DISKS_SHUTDOWN: ok = ui_backup_shutdown(argc > 0 ? argv[0] : NULL); break;
    case UC_DISKS_GUIDE: ok = argc > 0 && ui_disks_guide(t, argv[0]); break;
    case UC_DISKS_COPY: case UC_DISKS_CARD: case UC_DISKS_MIRROR: {
        const wchar_t *one[1] = { folder };
        bool view = ui_disks_shown() && !(paths && n) && !argc;      /* a button of the view: the files behind it do not count */
        memset(&it, 0, sizeof it);
        if (view) { }
        else if (id == UC_DISKS_COPY) items_get(&it, t, paths, n, argv, argc, 0);
        else if ((id == UC_DISKS_MIRROR || (paths && n) || argc) && one_folder(t, paths, n, argv, argc, folder)) { it.list = one; it.n = 1; }
        if (it.n && rpath_is_remote(it.list[0])) { app_toast("Copy these files to this PC first."); ok = false; }
        else {
            static wchar_t to[ADDR_MAX];
            bool target = id != UC_DISKS_COPY && !(paths && n) && argc > 1 && full_path(t, argv[1], to, ADDR_MAX);
            ui_copy_new((int)id, it.list, it.n, target ? to : NULL);
        }
        if (it.list != one) items_free(&it);
        break;
    }
    case UC_DISKS_WIPE_FILES:
        memset(&it, 0, sizeof it);
        if (!ui_disks_shown() || (paths && n) || argc) items_get(&it, t, paths, n, argv, argc, 0);      /* the files behind the view do not count */
        if (it.n && rpath_is_remote(it.list[0])) { app_toast("Conqueror can erase only files on a drive of this PC."); ok = false; }
        else ok = ui_disks_wipe_files(it.list, it.n);
        items_free(&it);
        break;
    case UC_DISKS_VDISK: ui_image_cmd(id, NULL); break;
    case UC_DISKS_STICK: case UC_DISKS_STICKS: case UC_DISKS_USB_WINDOWS: {
        wchar_t wf[ADDR_MAX];
        bool some = ((paths && n) || argc > 0) && one_folder(t, paths, n, argv, argc, wf);
        if (some && rpath_is_remote(wf)) { app_toast("Copy these files to this PC first."); ok = false; break; }
        ok = ui_disks_stick(id, t, some ? wf : NULL);
        break;
    }
    case UC_DISKS_IMAGE_OPEN: case UC_DISKS_ISO: {
        wchar_t wf[ADDR_MAX];
        bool some = ((paths && n) || argc > 0) && one_folder(t, paths, n, argv, argc, wf);
        if (some && rpath_is_remote(wf)) { app_toast("Copy these files to this PC first."); ok = false; break; }
        ui_image_cmd(id, some ? wf : NULL);
        break;
    }
    case UC_DISKS_VERIFY: case UC_DISKS_HASHES: {
        wchar_t wf[ADDR_MAX];
        bool some = (paths && n) || argc > 0 || (id == UC_DISKS_HASHES && !ui_disks_shown());
        if (some && !one_folder(t, paths, n, argv, argc, wf)) some = false;
        if (some && rpath_is_remote(wf)) { app_toast("Copy these files to this PC first."); ok = false; break; }
        ok = ui_copy_hashes(id == UC_DISKS_HASHES, some ? wf : NULL);
        break;
    }
    case UC_DISKS_WHERE: {
        wchar_t wf[ADDR_MAX];
        if (argc > 0 && !full_path(t, argv[0], wf, ADDR_MAX)) { app_toast("Enter the full path of a file."); ok = false; break; }
        ok = ui_disks_where(t, argc > 0 ? wf : paths && n == 1 ? paths[0] : NULL);
        break;
    }
    case UC_CLEAN_SAFE: {   /* `:clean safe [folder]`: a scan, then a clean of the safe items, in the background */
        wchar_t cf[ADDR_MAX];
        if (argc > 0 && !full_path(t, argv[0], cf, ADDR_MAX)) {
            app_toast("Enter the full path of a folder.");
            ui_cmd_unattended_note(UI_NOTE_REFUSED, "Enter the full path of a folder.");
            ok = false;
            break;
        }
        char why[160];
        ok = ui_clean_safe(argc > 0 ? cf : NULL, 4 /* all */, why, (int)sizeof why);
        if (!ok) { app_toast("%s", why); ui_cmd_unattended_note(UI_NOTE_REFUSED, why); }
        break;
    }
    case UC_CLEAN_AUTO: {   /* `:clean auto <level> [folder]` */
        int level = 4;
        for (int k = 0; level_choices[k]; k++) if (argc > 0 && !_stricmp(argv[0], level_choices[k])) level = k;
        wchar_t cf[ADDR_MAX];
        if (argc > 1 && !full_path(t, argv[1], cf, ADDR_MAX)) {
            app_toast("Enter the full path of a folder.");
            ui_cmd_unattended_note(UI_NOTE_REFUSED, "Enter the full path of a folder.");
            ok = false;
            break;
        }
        char why[160];
        ok = ui_clean_safe(argc > 1 ? cf : NULL, level, why, (int)sizeof why);
        if (!ok) { app_toast("%s", why); ui_cmd_unattended_note(UI_NOTE_REFUSED, why); }
        break;
    }
    case UC_COMPARE: case UC_DUPLICATES: case UC_DISKMAP: {
        wchar_t a[ADDR_MAX], b[ADDR_MAX];
        bool here = t && t->kind == LOC_DIR && t->path && wcslen(t->path) < ADDR_MAX;
        ok = false;
        if (id == UC_COMPARE && argc >= 2) {
            ok = full_path(t, argv[0], a, ADDR_MAX) && full_path(t, argv[1], b, ADDR_MAX);
        } else if (argc >= 1) {
            ok = full_path(t, argv[0], b, ADDR_MAX) && (id != UC_COMPARE || here);
            if (ok && id == UC_COMPARE) wcscpy(a, t->path);
            else if (ok) wcscpy(a, b);
        } else if (id != UC_COMPARE) {
            ok = here;
            if (ok) wcscpy(a, t->path);
        } else {
            Tab *o = app_other_pane();
            ok = here && o && o->kind == LOC_DIR && o->path && wcslen(o->path) < ADDR_MAX;
            if (ok) {   /* the first pane in reading order is the left side */
                int list[PANES_MAX];
                panes_list(&app.panes, list);
                bool first = true;
                for (int i = 0; list[i] != app.pane; i++) if (list[i] == o->pane) { first = false; break; }
                wcscpy(a, first ? t->path : o->path);
                wcscpy(b, first ? o->path : t->path);
            } else {
                app_toast("Enter a folder to compare with, as in :compare FOLDER, or open split view.");
                break;
            }
        }
        if (!ok) { app_toast("Open a folder, or enter the path of one."); break; }
        ok = ui_tools_run(id, t, a, b);
        break;
    }
    case UC_LABEL:
        items_get(&it, t, paths, n, argv, argc, 1);
        ok = ui_tags_run(id, t, argv, argc, it.list, it.n);
        break;
    case UC_TAG: case UC_UNTAG: {   /* all the words are the tags ("work, urgent"); the items: the menu's or the selection */
        char names[512];
        join_words(argv, argc, names, (int)sizeof names);
        const char *one[1] = { names };
        items_get(&it, t, paths, n, NULL, 0, 0);
        { wchar_t tp[ADDR_MAX]; bool comb = false; if (!(paths && n) && t == active_tab() && ui_tools_map_shown() && ui_tools_map_preview(tp, countof(tp), NULL, &comb, NULL) && !comb && tp[0]) { const wchar_t *onep[1] = { tp }; ok = ui_tags_run(id, t, one, argc ? 1 : 0, onep, 1); } else ok = ui_tags_run(id, t, one, argc ? 1 : 0, it.list, it.n); }
        break;
    }
#ifndef __APPLE__
    case UC_DIALOGS_ON: case UC_DIALOGS_OFF:
        ui_dialogs_use(id == UC_DIALOGS_ON);
        break;
#endif
    case UC_FM_ON: case UC_FM_OFF:
        ok = ui_fm_run(id, argc > 0 && strcmp(argv[0], "all") == 0, NULL);
        break;
#ifdef _WIN32
    case UC_FM_RESTART:
        ok = ui_fm_explorer_restart();
        break;
    case UC_FM_MEMORY: {
        int mode = argc < 1 ? -1 : !strcmp(argv[0], "off") ? 0 : !strcmp(argv[0], "ask") ? 1 : !strcmp(argv[0], "auto") ? 2 : -1;
        if ((ok = mode >= 0)) ui_fm_set_keep(mode);
        else app_toast("Enter off, ask or auto, as in :fm memory ask");
        break;
    }
#endif
    case UC_EXPLORER: {
        wchar_t f[ADDR_MAX];
        bool here = t && t->kind == LOC_DIR && t->path && wcslen(t->path) < ADDR_MAX;
        if (argc > 0) ok = full_path(t, argv[0], f, ADDR_MAX);
        else if ((ok = here)) wcscpy(f, t->path);
        ok = ui_fm_run(id, false, ok ? f : NULL);
        break;
    }
    case UC_QUICK:   /* the menu's item or the typed path; else the item with the focus (ui_quick.c) */
        if ((paths && n > 0) || argc > 0) {
            items_get(&it, t, paths, n, argv, argc, 0);
            ok = ui_quick_run(id, t, NULL, 0, it.list, it.n);
        } else {
            ok = ui_quick_run(id, t, NULL, 0, NULL, 0);
        }
        break;
    case UC_TERM_PANE: ok = ui_term_run(id, t, argv, argc); break;
    case UC_GIT_MEDIA: case UC_GIT_SPLIT: case UC_GIT_WORDS: case UC_GIT_SPACE: case UC_GIT_NEXT: case UC_GIT_PREV:
        ok = ui_gitdiff_command(id); break;
    case UC_GIT_TOOLS: case UC_GIT_OLDER: case UC_GIT_NEWER:
    case UC_GIT_EXPORT:
    case UC_GIT_ANCESTRY: case UC_GIT_FILE_LOG:
    case UC_GIT_BRANCH: case UC_GIT_TAG: case UC_GIT_GRAPH: case UC_GIT_SNAPSHOT:
    case UC_COMMIT_COPY:
    case UC_BACK_LATEST:
    case UC_TIMELINE: ok = ui_timeline_run(id, t, argv, argc); break;
    case UC_XFER_DETAILS:
        ok = ui_xfer_details();
        if (!ok) app_toast("Nothing is being copied or moved.");
        break;
    case UC_STORAGE: case UC_STORAGE_CALC: case UC_STORAGE_TRACK: case UC_STORAGE_LIMIT: case UC_STORAGE_CLEAR:
        ok = ui_storage_run(id, t, argv, argc, NULL);
        break;
    case UC_STORAGE_OF: case UC_STORAGE_EXPORT: {
        wchar_t place[ADDR_MAX];
        if (n > 0 && paths && paths[0]) ok = ui_storage_run(id, t, NULL, 0, paths[0]);
        else if (argc >= 1) ok = full_path(t, argv[0], place, ADDR_MAX) && ui_storage_run(id, t, NULL, 0, place);
        else ok = ui_storage_run(id, t, NULL, 0, NULL);
        break;
    }
    case UC_REPOS: {
        char name[512];
        join_words(argv, argc, name, (int)sizeof name);
        ok = ui_repos_show(t, name);
        break;
    }
    case UC_SIDEBAR: ui_settings_open_sidebar(); break;
    case UC_SIDEBAR_COLLAPSE: case UC_SIDEBAR_EXPAND: ui_side_open_all(id == UC_SIDEBAR_EXPAND); break;
    case UC_SIDEBAR_RESET: side_show_all(); app_toast("The sidebar shows all groups and tools."); break;
    case UC_SIDEBAR_SHOW: case UC_SIDEBAR_HIDE:
        ok = false;
        for (int p = 0; argc && p < SIDE_PARTS; p++) {
            if (_stricmp(argv[0], side_part((SidePart)p)->key)) continue;
            ok = true;
            if (id == UC_SIDEBAR_HIDE) { ui_side_hide((SidePart)p, NULL); break; }
            side_set((SidePart)p, true);
            if (p >= SIDE_TOOL_FIRST) side_set(SIDE_TOOLS, true);
            app_toast("\"%s\" is in the sidebar.", side_part((SidePart)p)->name);
        }
        if (!ok) ui_settings_open_sidebar();
        break;
    case UC_SIDEBAR_SIZE:
        ok = false;
        for (int s = 0; argc && s < SIDE_SIZES; s++) if (!_stricmp(argv[0], side_sizes[s])) { ui_side_size_set(s); ok = true; }
        if (!ok) ui_settings_open_sidebar();
        break;
    case UC_PROFILE: ui_settings_open_profiles(); break;
    case UC_PROFILE_USE: case UC_PROFILE_ADD: case UC_PROFILE_REMOVE: case UC_PROFILE_NONE: case UC_PROFILE_SETUP:
        ok = ui_profiles_run(id, argv, argc);
        break;
    case UC_REPOS_REMOVE:
        if (one_folder(t, paths, n, argv, argc, folder)) ok = ui_repos_remove(folder);
        else { app_toast("Open a folder first"); ok = false; }
        break;
    case UC_IN_USE: case UC_VERSIONS: case UC_KEEP: case UC_FREE:   /* the menu's items, the typed paths, the selection */
        items_get(&it, t, paths, n, argv, argc, 0);
        ok = ui_safety_run(id, t, it.list, it.n, NULL);
        break;
    case UC_RECYCLE: {   /* the typed folder only: no folder shows all the items */
        wchar_t under[ADDR_MAX];
        if (argc > 0 && !full_path(t, argv[0], under, ADDR_MAX)) { app_toast("Enter the full path of a folder."); ok = false; break; }
        ok = ui_safety_run(id, t, NULL, 0, argc > 0 ? under : NULL);
        break;
    }
    case UC_RECYCLE_RESTORE: case UC_RECYCLE_PURGE: case UC_RECYCLE_EMPTY:
        ok = ui_safety_run(id, t, NULL, 0, NULL);
        break;
    case UC_WHOAMI: ok = ui_persona_show(argc > 0 && !_stricmp(argv[0], "scan")); break;
    case UC_HASH:   /* the typed path, else the first selected file */
        items_get(&it, t, paths, n, argv, argc, 0);
        ok = ui_hashes_run(it.n ? it.list[0] : NULL);
        break;
    case UC_META: case UC_IMAGE_CONVERT: case UC_IMAGE_RESIZE:   /* the words are the values: the items are the menu's or the selection */
        items_get(&it, t, paths, n, NULL, 0, 0);
        ok = ui_quick_run(id, t, argv, argc, it.list, it.n);
        break;
    case UC_RATE:
        items_get(&it, t, paths, n, argv, argc, 1);
        ok = ui_quick_run(id, t, argv, argc, it.list, it.n);
        break;
    case UC_FILTER: case UC_FILTER_CLEAR: case UC_SMART_SAVE: case UC_SMART_OPEN: case UC_SMART_REMOVE: {
        char text[512];   /* the filter keeps its quotes ("annual report"); a name is the words */
        if (id == UC_FILTER) join_query(argv, argc, text, (int)sizeof text);
        else join_words(argv, argc, text, (int)sizeof text);
        const char *one[1] = { text };
        ok = ui_tags_run(id, t, one, argc ? 1 : 0, NULL, 0);
        break;
    }
    case UC_ON: {
        char text[CMD_LINE_MAX];
        ok = argc >= 2;
        if (!ok) app_toast("Enter a computer and a command, as in :on NAME COMMAND");
        if (ok && !join_quoted(argv + 1, argc - 1, text, (int)sizeof text)) {
            app_toast("A word in the command has a quote mark, or the command is too long.");
            ok = false;
        }
        if (ok) ok = ui_net_command(argv[0], text);
        break;
    }
    case UC_SEND: {
        if (argc < 1) { app_toast("Enter the name of a paired computer, as in :send NAME"); ok = false; break; }
        items_get(&it, t, paths, n, argv, argc, 1);
        if (!it.n) { app_toast("Select the files to send first."); ok = false; break; }
        ok = ui_net_send(argv[0], it.list, it.n);
        break;
    }

    /* ---- items ---- */
    case UC_OPEN:
        if ((paths && n) || argc) {
            items_get(&it, t, paths, n, argv, argc, 0);
            bool went = false;
            for (int i = 0; i < it.n; i++) {
                uint32_t a = plat_attrs(it.list[i]);
                const wchar_t *dir_path = a != PLAT_ATTR_INVALID && (a & PLAT_ATTR_DIRECTORY) ? it.list[i] : NULL;
                wchar_t linked[ADDR_MAX];
                if (!dir_path && tab_link_folder(it.list[i], linked, countof(linked))) dir_path = linked;
                if (dir_path) {
                    if (!went) tab_go(t, LOC_DIR, dir_path, NULL);
                    else app_new_tab(LOC_DIR, dir_path, false);
                    went = true;
                } else if (!ui_openalways_start(it.list[i])) {
                    wchar_t parent[ADDR_MAX];   /* a program starts in its own folder, as from the file list */
                    bool in = path_parent(it.list[i], parent, ADDR_MAX);
                    if (!plat_ui_shell_open(NULL, it.list[i], NULL, in ? parent : NULL, true)) {
                        app_toast("Couldn't open it");
                        ok = false;
                    }
                }
            }
        } else {
            tab_open_selection(t);
        }
        break;
    case UC_OPEN_WITH:
        items_get(&it, t, paths, n, argv, argc, 0);
        if (it.n != 1) { app_toast("Select one file first"); ok = false; break; }
        if (!ui_openwith_run((const wchar_t *const *)it.list, 1)) { app_toast("Couldn't show the list of apps"); ok = false; }
        break;
    case UC_OPEN_ALWAYS:
        items_get(&it, t, paths, n, argv, argc, 0);
        if (it.n != 1) { app_toast("Select one file first"); ok = false; break; }
        ok = ui_openalways_run(it.list[0]);
        break;
    case UC_LOCATE: {
        if (!(paths && n) && !argc) {
            const FsEntry *e = NULL;
            for (int i = 0; i < tab_count(t) && !e; i++)
                if (tab_selected(t, tab_at(t, i)->id)) e = tab_at(t, i);
            if (e && tab_searching(t)) { tab_reveal(t, e); break; }
        }
        items_get(&it, t, paths, n, argv, argc, 0);
        wchar_t parent[ADDR_MAX];
        if (it.n < 1 || !path_parent(it.list[0], parent, ADDR_MAX)) { app_toast("Select a search result first"); ok = false; break; }
        char name[NAME_MAX_U8];
        u8_from_w(name, sizeof name, path_leaf(it.list[0]), -1);
        tab_go(t, LOC_DIR, parent, name);
        break;
    }
    case UC_CODE:
        items_get(&it, t, paths, n, argv, argc, 0);
        if (it.n) ui_open_code(it.list, it.n);
        else if (dir) { const wchar_t *one[] = { t->path }; ui_open_code(one, 1); }
        else { app_toast("Select files or open a folder first."); ok = false; }
        break;
    case UC_CODE_LOCATE: ui_locate_code(); break;
    case UC_TERMINAL:
        if (one_folder(t, paths, n, argv, argc, folder)) ui_open_terminal(folder);
        else { app_toast("Open a folder first"); ok = false; }
        break;
    case UC_PROMPT: {
        if (!open_folder_first(t)) { ok = false; break; }
        AddrResult *r = calloc(1, sizeof *r);
        if (!r) { ok = false; break; }
        r->kind = ADDR_CMD;
        static wchar_t err[512];
        if (!addr_run(r, t->path, err, 512)) {
            char m[600];
            u8_from_w(m, sizeof m, err, -1);
            app_toast("%s", m);
            ok = false;
        }
        free(r);
        break;
    }
    case UC_MORE: ui_ctx_more(paths, n); break;
    case UC_CUT: case UC_COPY:
        if (paths && n == 1) ui_xfer_copy_path(paths[0], id == UC_CUT);
        else if (ui_xfer_can_copy(t)) ui_xfer_copy(t, id == UC_CUT);
        else { app_toast("Select the items first"); ok = false; }
        break;
    case UC_PASTE:
        if (paths && n == 1) ui_xfer_paste_into(t, paths[0]);
        else if (ui_xfer_can_paste(t)) ui_xfer_paste(t);
        else { app_toast("Nothing to paste here"); ok = false; }
        break;
    case UC_UNDO:
        if (ui_undo_available()) ui_undo();
        else { app_toast("Nothing to undo"); ok = false; }
        break;
    case UC_NEW_FOLDER:
        if (ui_ops_can_new(t)) ui_ops_new_folder(t);
        else { app_toast("Open a folder first"); ok = false; }
        break;
    case UC_RENAME:
        if (paths && n == 1) ui_ops_rename_path(t, paths[0]);
        else if (t->arc) { if (ui_arc_can_rename(t)) ui_arc_rename(t); else { app_toast("Select one entry first"); ok = false; } }
        else if (ui_ops_can_rename(t)) ui_ops_rename(t);
        else { app_toast("Select one item first"); ok = false; }
        break;
    case UC_DELETE: case UC_DELETE_PERMANENT: {
        bool permanent = id == UC_DELETE_PERMANENT;
        if ((paths && n) || (argc && !t->arc)) {
            /* the items of a menu, a rule or the words: in the unattended mode, no sheet opens */
            if (paths && n) ui_ops_delete_paths(paths, n, permanent);
            else if (items_from_words(&it, t, argv, argc, 0)) ui_ops_delete_paths(it.list, it.n, permanent);
            else { app_toast("Can't find these items."); ok = false; }
        }
        else if (t->arc) { if (ui_arc_can_delete(t)) ui_arc_delete(t); else { app_toast("Select the entries first"); ok = false; } }
        else if (ui_ops_can_delete(t)) ui_ops_delete(t, permanent);
        else { app_toast("Select the items first"); ok = false; }
        break;
    }
    case UC_GROUP:
        if ((paths && n) || argc) { items_get(&it, t, paths, n, argv, argc, 0); ui_ops_group(t, it.list, it.n); }
        else ui_ops_group(t, NULL, 0);
        break;
    case UC_MOVE_TO: case UC_COPY_TO: {
        bool move = id == UC_MOVE_TO;
        if (argc > 0) {
            /* a destination: the items go there after the usual review */
            if (!full_path(t, argv[0], folder, ADDR_MAX)) { ok = false; break; }
            items_get(&it, t, paths, n, argv, argc, 1);
            if (!it.n) { app_toast("Select the items first"); ok = false; break; }
            ui_xfer_drop(it.list, it.n, move, folder);
        } else {
            ui_xfer_to_folder(t, paths, paths ? n : 0, move);
        }
        break;
    }
    case UC_PANE_COPY: ui_xfer_to_pane(false); break;
    case UC_PANE_MOVE: ui_xfer_to_pane(true); break;
    case UC_PANE_OTHER:
    case UC_PANE_NEXT: {
        Tab *o = app_other_pane();
        if (o) { app.nav_side = false; ui_focus_pane(id == UC_PANE_OTHER ? o->pane : panes_next(&app.panes, app.pane, 1)); }
        else { app_toast("Open split view first"); ok = false; }
        break;
    }
    case UC_PANE_CLOSE: app_pane_close(app.pane); break;
    case UC_PANE_TAB: app_pane_to_other(); break;
    case UC_SPLIT: app_split(!app_is_split()); break;
    case UC_SPLIT_RIGHT: ok = app_pane_split(PANE_RIGHT); break;
    case UC_SPLIT_LEFT: ok = app_pane_split(PANE_LEFT); break;
    case UC_SPLIT_DOWN: ok = app_pane_split(PANE_BOTTOM); break;
    case UC_SPLIT_UP: ok = app_pane_split(PANE_TOP); break;
    case UC_SELECT_ALL:
        if (!ui_safety_run(id, t, NULL, 0, NULL)) tab_select_all(t);
        break;
    case UC_SELECT_NONE:
        if (!ui_safety_run(id, t, NULL, 0, NULL)) tab_select_none(t);
        break;
    case UC_COPY_PATH:
        items_get(&it, t, paths, n, argv, argc, 0);
        if (it.n) copy_paths(it.list, it.n);
        else if (dir) { const wchar_t *one[1] = { t->path }; copy_paths(one, 1); }
        else { app_toast("Select the items first"); ok = false; }
        break;
    case UC_COPY_FOLDER_PATH:
        if (open_folder_first(t)) { const wchar_t *one[1] = { t->path }; copy_paths(one, 1); }
        else ok = false;
        break;
    case UC_PROPERTIES: {
        items_get(&it, t, paths, n, argv, argc, 0);
        if (!it.n) {
            if (dir && ui_props_run((const wchar_t *const *)&t->path, 1)) break;
            app_toast(dir ? "Couldn't show the properties" : "Select the items first");
            ok = false;
            break;
        }
        const wchar_t **list = malloc(sizeof *list * (size_t)it.n);
        if (!list) { ok = false; break; }
        memcpy(list, it.list, sizeof *list * (size_t)it.n);
        int k = same_parent(list, it.n);
        ok = ui_props_run(list, k);
        if (!ok) app_toast("Couldn't show the properties");
        free(list);
        break;
    }
    case UC_FOLDER_PROPERTIES:
        if (!open_folder_first(t)) { ok = false; break; }
        if (!ui_props_run((const wchar_t *const *)&t->path, 1)) { app_toast("Couldn't show the properties"); ok = false; }
        break;
    case UC_SHARE:
        if (paths && n) { bool okf = shell_can_share(); if (!okf) { app_toast("Sharing isn't available in this version of " W_OS); ok = false; break; } for (int i = 0; i < n; i++) { uint32_t a = plat_attrs(paths[i]); if (a == PLAT_ATTR_INVALID || (a & PLAT_ATTR_DIRECTORY)) { okf = false; break; } } if (!okf) { app_toast("Folders can't be shared. Select files instead."); ok = false; break; } if (!shell_share(paths, n)) { app_toast("Couldn't open the share sheet"); ok = false; } } else if (t == active_tab() && ui_tools_map_shown()) { wchar_t tp[ADDR_MAX]; bool comb = false; FsEntry te = { 0 }; if (!shell_can_share()) { app_toast("Sharing isn't available in this version of " W_OS); ok = false; } else if (ui_tools_map_preview(tp, countof(tp), &te, &comb, NULL) && !comb && tp[0] && !fs_is_dir(&te)) { const wchar_t *onep[1] = { tp }; if (!shell_share(onep, 1)) { app_toast("Couldn't open the share sheet"); ok = false; } } else { app_toast("Select a file to share first."); ok = false; } } else if (ui_ops_can_share(t)) ui_ops_share(t);
        else {
            ok = false;
            if (!shell_can_share()) app_toast("Sharing isn't available in this version of " W_OS);
            else if (t->sel.count || t->focus) app_toast("Folders can't be shared. Select files instead.");
            else app_toast("Select files to share first");
        }
        break;
    case UC_PIN_ADD: case UC_PIN_REMOVE: case UC_PIN_UP: case UC_PIN_DOWN: case UC_PIN_REPLACE: {
        if (!one_folder(t, paths, n, argv, argc, folder)) { app_toast("Open a folder first"); ok = false; break; }
        int pin = pins_find(folder);
        if (id == UC_PIN_ADD) {
            if (pin >= 0) { app_toast("This folder is already pinned"); ok = false; }
            else ok = pins_add(folder);
        } else if (pin < 0) {
            app_toast("This folder isn't pinned");
            ok = false;
        } else if (id == UC_PIN_REMOVE) {
            pins_remove(pin);
        } else if (id == UC_PIN_REPLACE) {
            wchar_t picked[ADDR_MAX];
            if (shell_pick_folder(folder, picked, ADDR_MAX)) ok = pins_replace(pin, picked);
        } else {
            int d = id == UC_PIN_UP ? -1 : 1;
            if (pin + d < 0 || pin + d >= app.pin_count) ok = false;
            else pins_move(pin, d);
        }
        break;
    }
    case UC_FOLDER_ICON: {
        /* the folders among the items; none: the folder of the tab */
        items_get(&it, t, paths, n, argv, argc, 0);
        const wchar_t *dirs[64];
        int k = 0;
        for (int i = 0; i < it.n && k < countof(dirs); i++) {
            uint32_t a = plat_attrs(it.list[i]);
            if (a != PLAT_ATTR_INVALID && (a & PLAT_ATTR_DIRECTORY)) dirs[k++] = it.list[i];
        }
        if (!k && !it.n && t && t->kind == LOC_DIR && t->path) dirs[k++] = t->path;
        if (k) ui_icons_open(dirs, k);
        else { app_toast("Select a folder first"); ok = false; }
        break;
    }
    case UC_COVER_ADD: case UC_COVER_REMOVE:
        items_get(&it, t, paths, n, argv, argc, 0);
        ok = cover_art(&it, id == UC_COVER_ADD);
        break;

    /* ---- archives ---- */
    case UC_ARC_ZIP: case UC_ARC_7Z:
        if (ui_arc_can_compress(t)) ui_arc_quick(t, id == UC_ARC_7Z);
        else { app_toast("Select the items to compress first."); ok = false; }
        break;
    case UC_ARC_COMPRESS:
        if (ui_arc_can_compress(t)) ui_arc_compress(t);
        else { app_toast("Select the items to compress first."); ok = false; }
        break;
    case UC_ARC_ADD:
        if (ui_arc_can_change(t)) ui_arc_add_files(t);
        else {
            const char *why = t->arc ? ui_arc_why_not(t, UI_ARC_CHANGE) : NULL;
            app_toast("%s", why ? why : "Open a ZIP or 7z archive first.");
            ok = false;
        }
        break;
    case UC_ARC_EXTRACT:
        if (ui_arc_can_extract(t, false)) ui_arc_extract(t, false);
        else { app_toast("Open an archive first."); ok = false; }
        break;
    case UC_ARC_EXTRACT_SEL:
        if (ui_arc_can_extract(t, true)) ui_arc_extract(t, true);
        else { app_toast(t->arc ? "Select an entry to extract, rename or delete." : "Open an archive first."); ok = false; }
        break;
    case UC_ARC_TEST:
        if (ui_arc_can_test(t)) ui_arc_test(t);
        else { app_toast("Open an archive first."); ok = false; }
        break;
    case UC_ARC_RENAME:
        if (ui_arc_can_rename(t)) ui_arc_rename(t);
        else { app_toast("Select one entry of an archive first."); ok = false; }
        break;
    case UC_ARC_DELETE:
        if (ui_arc_can_delete(t)) ui_arc_delete(t);
        else { app_toast("Select entries of an archive first."); ok = false; }
        break;
    case UC_ARC_EXTRACT_HERE:
        if (paths && n > 0) ui_arc_extract_paths_here(paths, n);
        else if (ui_arc_can_extract(t, false)) ui_arc_extract_here(t);
        else { app_toast("Open or select an archive first."); ok = false; }
        break;
    case UC_ARC_EXTRACT_TO:
        if (paths && n > 0) ui_arc_extract_paths_to(paths, n);
        else if (ui_arc_can_extract(t, false)) ui_arc_extract_to_stem(t);
        else { app_toast("Open or select an archive first."); ok = false; }
        break;
    case UC_ARC_EXTRACT_SMART:
        if (ui_arc_can_extract(t, false)) ui_arc_extract_smart(t);
        else { app_toast("Open an archive first."); ok = false; }
        break;
    case UC_ARC_CONVERT:
        if (paths && n > 0) ui_arc_convert_open(paths[0]);
        else if (t->arc) {
            wchar_t a[ADDR_MAX], in[ADDR_MAX];
            if (arcview_split(t->path, a, ADDR_MAX, in, ADDR_MAX)) ui_arc_convert_open(a);
        } else { app_toast("Open or select an archive first."); ok = false; }
        break;
    case UC_ARC_INFO:
        if (paths && n > 0) ui_arc_info_open(paths[0]);
        else if (t->arc) ui_arc_info_tab(t);
        else { app_toast("Open or select an archive first."); ok = false; }
        break;
    case UC_ARC_COMMENT:
        if (paths && n > 0) ui_arc_comment_open(paths[0]);
        else if (t->arc) {
            wchar_t a[ADDR_MAX], in[ADDR_MAX];
            if (arcview_split(t->path, a, ADDR_MAX, in, ADDR_MAX)) ui_arc_comment_open(a);
        } else { app_toast("Open or select a ZIP archive first."); ok = false; }
        break;
    case UC_ARC_REPAIR:
        if (paths && n > 0) ui_arc_repair_open(paths[0]);
        else if (t->arc) {
            wchar_t a[ADDR_MAX], in[ADDR_MAX];
            if (arcview_split(t->path, a, ADDR_MAX, in, ADDR_MAX)) ui_arc_repair_open(a);
        } else { app_toast("Open or select a ZIP archive first."); ok = false; }
        break;
    case UC_ARC_MKDIR:
        if (ui_arc_can_change(t)) ui_arc_mkdir(t);
        else { app_toast("Open an editable archive first."); ok = false; }
        break;
    case UC_ARC_SPLIT:
        if (paths && n == 1) ui_arc_split_open(paths[0]);
        else {
            items_get(&it, t, paths, n, argv, argc, 0);
            if (it.n == 1) ui_arc_split_open(it.list[0]);
            else { app_toast("Select one file to split."); ok = false; }
        }
        break;
    case UC_ARC_COMBINE:
        if (paths && n == 1) ui_arc_combine_open(paths[0]);
        else {
            items_get(&it, t, paths, n, argv, argc, 0);
            if (it.n == 1) ui_arc_combine_open(it.list[0]);
            else { app_toast("Select a .001 split file to combine."); ok = false; }
        }
        break;
    case UC_ARC_BENCHMARK:
        ui_arc_benchmark_open();
        break;
    case UC_ARC_PASSWORDS:
        ui_arc_passwords_open();
        break;
    case UC_ARC_HASH:
        if (paths && n > 0) ui_cmd_on(UC_HASH, t, paths, n);
        else if (t->arc) {
            wchar_t a[ADDR_MAX], in[ADDR_MAX];
            if (arcview_split(t->path, a, ADDR_MAX, in, ADDR_MAX)) {
                const wchar_t *one[1] = { a };
                ui_cmd_on(UC_HASH, t, one, 1);
            }
        } else ui_cmd(UC_HASH, t);
        break;

    /* ---- search ---- */
    case UC_FIND:
        if (t == front_tab()) app_show_files();
        bare_focus(BARE_ID("search"));
        if (argc) {   /* the search keeps the quotes ("annual report"), as :filter does */
            join_query(argv, argc, t->filter, (int)sizeof t->filter);
            bare_edit(BARE_ID("search"), BARE_EDIT_TEXT_END);
        } else {
            bare_edit(BARE_ID("search"), BARE_EDIT_SELECT_ALL);
        }
        break;
    case UC_EVERYWHERE: {
        char text[sizeof t->filter];
        join_query(argv, argc, text, (int)sizeof text);
        everywhere(t, text);
        break;
    }
    case UC_CONTENTS:
        if (open_folder_first(t)) { tab_set_content(t, true); bare_focus(BARE_ID("search")); }
        else ok = false;
        break;
    case UC_SEARCH_CLOUD: ui_ops_search_cloud(t); break;
    case UC_SEARCH_INCLUDE: case UC_SEARCH_EXCLUDE: {
        if (!one_folder(t, paths, n, argv, argc, folder)) { app_toast("Open a folder first"); ok = false; break; }
        bool in = search_root_contains(folder);
        if (in == (id == UC_SEARCH_INCLUDE)) {
            app_toast(in ? "This folder is already in global search" : "This folder isn't in global search");
            ok = false;
        } else {
            search_root_toggle(folder);
        }
        break;
    }
    case UC_INDEX_PAUSE: {
        bool pause = !search_index_paused();
        search_index_pause(pause);
        app_toast(pause ? "Local indexing paused." : "Local indexing resumed.");
        break;
    }
    case UC_INDEX_REBUILD: search_index_reset(false); app_toast("Rebuilding the local search index."); break;
    case UC_INDEX_DRIVES: {
        if (!nameindex_available()) { app_toast("The index of all drives works only on Windows."); break; }
        bool on = !search_drives_on();
        search_drives_set(on);
        app_toast(on ? "Reading the names on your drives. Search works as usual until this is done." : "The index of all drives is off and deleted.");
        break;
    }
    case UC_INDEX_REMOVE: search_index_reset(true); app_toast("Removing the local index and pausing indexing."); break;

    /* ---- view ---- */
    case UC_VIEW_DETAILS: t->tree_bypass = false; views_set_mode(t, VIEW_DETAILS); break;
    case UC_VIEW_LIST: t->tree_bypass = false; views_set_mode(t, VIEW_LIST); break;
    case UC_VIEW_CONTENT: t->tree_bypass = false; views_set_mode(t, VIEW_CONTENT); break;
    case UC_MAP_FILES: case UC_MAP_LESS: case UC_MAP_MORE: case UC_MAP_CLEAN:
    case UC_MAP_UP: case UC_MAP_RESET: case UC_MAP_ZOOM: case UC_MAP_REVEAL: case UC_MAP_SCAN:
        return ui_tools_run(id, t, NULL, NULL);
    case UC_VIEW_TREE:
        if (!t || t->kind != LOC_DIR || !t->path || t->arc || t->remote) {
            app_toast("Choose a local folder for Tree view.");
            ok = false;
            break;
        }
        t->tree_bypass = false;
        views_set_mode(t, VIEW_TREE);
        ok = ui_tools_map(t, t->path);
        break;
    case UC_VIEW_TILES: t->tree_bypass = false; views_set_mode(t, VIEW_TILES); break;
    case UC_ICONS_MEDIUM: case UC_ICONS_LARGE: case UC_ICONS_EXTRA_LARGE:
        app.icon_size = id == UC_ICONS_MEDIUM ? ICONS_MEDIUM : id == UC_ICONS_LARGE ? ICONS_LARGE : ICONS_EXTRA_LARGE;
        db_set_int("icon_size", app.icon_size);
        t->tree_bypass = false;
        views_set_mode(t, VIEW_TILES);
        break;
    case UC_GROUP_NONE: case UC_GROUP_NAME: case UC_GROUP_TYPE: case UC_GROUP_DATE: case UC_GROUP_SIZE:
    case UC_GROUP_RATING: case UC_GROUP_TAKEN:
        if (!open_folder_first(t)) { ok = false; break; }
        views_set_group(t, (GroupBy)(id - UC_GROUP_NONE));
        break;
    case UC_CHECK_BOXES:
        app.check_boxes = !app.check_boxes;
        db_set_bool("item_checkboxes", app.check_boxes);
        break;
    case UC_VIEWS_FOLDER: case UC_VIEWS_SUBFOLDERS: case UC_VIEWS_ALL:
        if (!open_folder_first(t)) { ok = false; break; }
        views_save(t, id == UC_VIEWS_FOLDER ? VIEW_FROM_FOLDER : id == UC_VIEWS_SUBFOLDERS ? VIEW_FROM_SUBTREE : VIEW_FROM_ALL);
        break;
    case UC_VIEWS_INHERIT:
        if (dir && views_has_own(t)) views_forget(t);
        else { app_toast("This folder has no view of its own"); ok = false; }
        break;
    case UC_SORT_NAME: sort_by(t, FS_SORT_NAME, false, argv, argc); break;
    case UC_SORT_DATE: sort_by(t, FS_SORT_DATE, true, argv, argc); break;
    case UC_SORT_TYPE: sort_by(t, FS_SORT_TYPE, false, argv, argc); break;
    case UC_SORT_SIZE: sort_by(t, FS_SORT_SIZE, true, argv, argc); break;
    case UC_SORT_RATING: sort_by(t, FS_SORT_RATING, true, argv, argc); break;
    case UC_SORT_DIMS: sort_by(t, FS_SORT_DIMS, true, argv, argc); break;
    case UC_SORT_TAKEN: sort_by(t, FS_SORT_TAKEN, true, argv, argc); break;
    case UC_SORT_WATCHED:
        if (tab_lists(t)) tab_watch_sort(t, true);
        else { app_toast("Open a folder first."); ok = false; }
        break;
    case UC_SORT_ASC: case UC_SORT_DESC:
        if (t->last_watched) { app_toast("Last watched has only one sort order."); ok = false; }
        else tab_set_sort(t, tab_sort(t), id == UC_SORT_DESC);
        break;
    case UC_SHOW_PREVIEW: app.preview = !app.preview; if (app.preview) app.details = false; break;
    case UC_SHOW_DETAILS: app.details = !app.details; if (app.details) app.preview = false; break;
    case UC_SHOW_SIDEBAR: app.sidebar = !app.sidebar; break;
    case UC_SHOW_HIDDEN:
        set_hidden(!app.show_hidden);
        app_toast(app.show_hidden ? "Showing hidden items" : "Hiding hidden items");
        break;
    case UC_SHOW_EXT:
        app.show_ext = !app.show_ext;
        db_set_bool("file_extensions", app.show_ext);
        app_toast(app.show_ext ? "Showing file name extensions" : "Hiding file name extensions");
        break;
    case UC_SHOW_LENGTH: app.show_length = !app.show_length; break;
    case UC_SHOW_RATING: ui_files_column_toggle(COL_RATING); break;
    case UC_SHOW_DIMS: ui_files_column_toggle(COL_DIMS); break;
    case UC_SHOW_TAKEN: ui_files_column_toggle(COL_TAKEN); break;
    case UC_SHOW_UNFINISHED:
        if (tab_lists(t)) tab_watch_filter(t, !t->continue_watching);
        else { app_toast("Open a folder first."); ok = false; }
        break;
    case UC_RESTORE:
        app.restore_session = !app.restore_session;
        app_toast(app.restore_session ? "Your tabs will reopen when Conqueror starts." : "Conqueror will start with a new tab.");
        break;
    case UC_SETTINGS:
        ui_settings_open();
        if (argc) {
            char words[96];
            join_words(argv, argc, words, (int)sizeof words);
            ui_settings_find(words);
        }
        break;
    case UC_ABOUT: ui_settings_open_about(); break;
    case UC_UPDATE: ui_update_check(); break;
    case UC_HISTORY_CLEAR: ui_history_open(); break;
    case UC_SIZE_CALC: case UC_SIZE_RECALC: ui_sizes_calculate(t); break;
    case UC_SIZE_AUTO: ui_sizes_toggle_auto(); break;
    case UC_SIZE_DEC: app_size_units(false); break;
    case UC_SIZE_BIN: app_size_units(true); break;
    case UC_LIQUID: ui_theme_off(); look_choose(APPEAR_LIQUID); break;
    case UC_NEXUS: ui_theme_off(); look_choose(APPEAR_NEXUS); break;
    case UC_NORMAL: ui_theme_off(); look_choose(APPEAR_NORMAL); break;
    case UC_THEME_USE: case UC_THEME_SAVE: {
        char name[256];
        join_words(argv, argc, name, (int)sizeof name);
        ok = id == UC_THEME_USE ? ui_theme_use(name) : ui_theme_save(name);
        break;
    }
    case UC_THEME_UNDO: ok = ui_theme_undo(); break;
    case UC_THEME_EXPORT: ok = ui_theme_export(); break;
    case UC_THEME_IMPORT: case UC_THEME_TRY: {
        wchar_t file[ADDR_MAX];
        bool given = n > 0 || argc > 0;
        if (n > 0) wcsncpy(file, paths[0], ADDR_MAX - 1), file[ADDR_MAX - 1] = 0;
        else if (argc > 0 && !full_path(t, argv[0], file, ADDR_MAX)) { app_toast("Enter the full path of a theme file."); ok = false; break; }
        if (id == UC_THEME_TRY && !given) app_toast("Enter a theme file, as in :appearance try FILE");
        ok = id == UC_THEME_TRY ? given && ui_theme_try(file) : ui_theme_import(given ? file : NULL);
        break;
    }
    case UC_THEME_FOLDER: app_new_tab(LOC_DIR, ui_theme_folder(), true); break;
    case UC_DARK: app.follow_system_theme = false; app.dark = true; look_update(); break;
    case UC_LIGHT: app.follow_system_theme = false; app.dark = false; look_update(); break;
    case UC_FOLLOW: app.follow_system_theme = true; app.dark = shell_dark_mode(); look_update(); break;
    case UC_CLEAR: app.clear_glass = true; app.opaque_glass = false; look_update(); break;
    case UC_FROST: app.clear_glass = false; app.opaque_glass = false; look_update(); break;
    case UC_ICON_GRAPHITE: shell_app_icon_set(APP_ICON_GRAPHITE); break;
    case UC_ICON_AMBER: shell_app_icon_set(APP_ICON_AMBER); break;
    case UC_ICON_TEAL: shell_app_icon_set(APP_ICON_TEAL); break;

    /* ---- video ---- */
    case UC_PLAY: case UC_PLAY_OVER: {
        const FsEntry *e = ui_ops_play_target(t);
        if (!e) { app_toast("Select a video first"); ok = false; break; }
        PlayerKind k = PLAYER_PREFERRED;
        if (argc > 0) k = !_stricmp(argv[0], "vlc") ? PLAYER_VLC : PLAYER_MPV;
        ui_ops_play(t, e, id == UC_PLAY, k);
        break;
    }
    case UC_PRIVATE: {
        bool on = !watch_private();
        watch_set_private(on);
        app_toast(on ? "Private playback on for new videos." : "Private playback off for new videos.");
        break;
    }
    case UC_PLAYER_MPV: case UC_PLAYER_VLC: {
        PlayerKind k = id == UC_PLAYER_VLC ? PLAYER_VLC : PLAYER_MPV;
        player_set_preferred(k);
        app_toast(player_available(k) ? (k == PLAYER_VLC ? "Videos play in VLC" : "Videos play in mpv")
                                      : (k == PLAYER_VLC ? "Videos play in VLC once it's installed" : "Videos play in mpv once it's installed"));
        break;
    }
    case UC_PLAYER_LOCATE: ui_locate_mpv(); break;
    case UC_WATCHED: ui_ops_mark_watched(t); break;
    case UC_UNWATCH: ui_ops_clear_progress(t); break;

    case UC_HELP: break;   /* the address bar shows the help while you type */

    /* ---- rules ---- */
    case UC_RUN: {
        char name[256];
        join_words(argv, argc, name, (int)sizeof name);
        ok = ui_rules_run_now(name, t);
        break;
    }
    case UC_RULES_SHOW: ui_rules_show(false); break;
    case UC_RULES_LOG: ui_rules_show(true); break;
    case UC_RULES_PAUSE: case UC_RULES_RESUME: ui_rules_pause_all(id == UC_RULES_PAUSE); break;
    case UC_RULES_RELOAD: ok = ui_rules_reload_now(); break;
    case UC_RULES_FOLDER: ok = ui_rules_open_folder(); break;
    case UC_RULES_NEW: ok = ui_rules_new(); break;
    case UC_NOTIFY: {
        char text[512];
        join_words(argv, argc, text, (int)sizeof text);
        if (text[0]) app_toast("%s", text);
        else { app_toast("Enter the text to show."); ok = false; }
        break;
    }

    /* ---- the code editor (ui_coder.c) ---- */
    case UC_CODER:
        if (paths && n) {
            for (int i = 0; i < n; i++) ok = ui_coder_open(paths[i]) && ok;
        } else if (argc) {
            if (full_path(t, argv[0], folder, ADDR_MAX)) ok = ui_coder_open(folder);
            else { app_toast("Name a file to open it in the editor."); ok = false; }
        } else {
            ui_coder_show(true);
        }
        break;
    case UC_CODER_SAVE: case UC_CODER_CLOSE: case UC_CODER_NEXT: case UC_CODER_PREVIOUS: case UC_CODER_FIND:
    case UC_CODER_REPLACE: case UC_CODER_GOTO: case UC_CODER_SYMBOL: case UC_CODER_WRAP:
    case UC_CODER_CHANGES: case UC_CODER_CHANGE: case UC_CODER_CHANGE_BACK:
    case UC_CODER_MINIMAP: case UC_CODER_HEX: case UC_CODER_ENCODING: case UC_CODER_REOPEN: case UC_CODER_EOL:
    case UC_CODER_RELOAD: case UC_CODER_COMPARE: case UC_CODER_NEW: case UC_CODER_SAVE_AS: case UC_CODER_SAVE_ALL:
    case UC_CODER_COMPLETE: case UC_CODER_COMPLETE_AUTO: case UC_CODER_TRUST: case UC_CODER_PROBLEMS: case UC_CODER_PROBLEM:
    case UC_CODER_PROBLEM_BACK: case UC_CODER_HOVER: case UC_CODER_DEFINITION: case UC_CODER_REFERENCES: case UC_CODER_RENAME:
    case UC_CODER_FORMAT: case UC_CODER_BACK:
    case UC_CODER_SPLIT: case UC_CODER_STICKY: case UC_CODER_FOLD: case UC_CODER_UNFOLD: case UC_CODER_FOLD_ALL: case UC_CODER_UNFOLD_ALL:
    case UC_CODER_BOOKMARK: case UC_CODER_BOOKMARK_NEXT: case UC_CODER_BOOKMARK_BACK: case UC_CODER_BOOKMARKS:
    case UC_CODER_FORMAT_SAVE: case UC_CODER_TRIM_SAVE: case UC_CODER_NEWLINE_SAVE:
    case UC_CODER_BLAME: case UC_CODER_PREVIEW: case UC_CODER_RUN:
        ok = ui_coder_run(id, argv, argc);
        break;
    case UC_CODER_FOLDER:   /* the folder search panel (ui_coder_find.c): the named folder, else the tab's */
        if ((paths && n) || argc) {
            if (one_folder(t, paths, n, argv, argc, folder)) ok = ui_coder_find_open(folder);
            else { app_toast("Name a folder to search."); ok = false; }
        } else {
            ok = ui_coder_find_open(NULL);
        }
        break;

    /* ---- the video editor (ui_vedit.c) ---- */
    case UC_EDIT: case UC_EDIT_ADD:   /* the menu's items or the typed words as full paths; :edit add: the selection */
        if ((paths && n) || argc || id == UC_EDIT_ADD) items_get(&it, t, paths, n, argv, argc, 0);
        ok = ui_vedit_run(id, t, argv, argc, it.list, it.n);
        break;
    case UC_EDIT_SPLIT: case UC_EDIT_START: case UC_EDIT_END: case UC_EDIT_CUT: case UC_EDIT_COPY: case UC_EDIT_PASTE:
    case UC_EDIT_DELETE: case UC_EDIT_UNDO: case UC_EDIT_REDO: case UC_EDIT_PLAY: case UC_EDIT_KEYFRAMES:
    case UC_EDIT_ZOOM: case UC_EDIT_FILTERS: case UC_EDIT_CROP: case UC_EDIT_ROTATE: case UC_EDIT_SPEED:
    case UC_EDIT_COLOR: case UC_EDIT_GAIN: case UC_EDIT_FADE: case UC_EDIT_RESET: case UC_EDIT_EXPORT: case UC_EDIT_CLOSE:
    case UC_EDIT_STOP: case UC_EDIT_SAVE: case UC_EDIT_SAVE_AS: case UC_EDIT_RESTORE: case UC_EDIT_SELECT: case UC_EDIT_MOVE:
    case UC_EDIT_STEP: case UC_EDIT_FLIP: case UC_EDIT_MUTE: case UC_EDIT_REVERSE: case UC_EDIT_STEADY: case UC_EDIT_LOUD:
    case UC_EDIT_TRANS: case UC_EDIT_TITLE: case UC_EDIT_MARKER: case UC_EDIT_FRAME:
        ok = ui_vedit_run(id, t, argv, argc, NULL, 0);
        break;
    case UC_EDIT_MUSIC: case UC_EDIT_PICTURE:   /* without a file, they ask for one */
        if ((paths && n) || argc) items_get(&it, t, paths, n, argv, argc, 0);
        ok = ui_vedit_run(id, t, argv, argc, it.list, it.n);
        break;

    /* ---- workspaces, plugins and portable mode ---- */
    case UC_WS_SAVE: case UC_WS_OPEN: case UC_WS_DELETE: {
        char name[256];
        join_words(argv, argc, name, (int)sizeof name);
        ok = id == UC_WS_SAVE ? ui_workspace_save(name) : id == UC_WS_OPEN ? ui_workspace_open(name) : ui_workspace_delete(name);
        break;
    }
    case UC_WS_SHOW: ui_workspace_show(); break;
    case UC_PLUGIN_SHOW: ui_plugins_show(); break;
    case UC_PLUGIN_REVIEW: ok = ui_plugins_review(argc > 0 ? argv[0] : NULL); break;
    case UC_PLUGIN_OFF: ok = ui_plugins_off(argc > 0 ? argv[0] : NULL); break;
    case UC_PLUGIN_RELOAD: ui_plugins_reload(true); break;
    case UC_PLUGIN_FOLDER: ok = ui_plugins_open_folder(); break;
    case UC_PLUGIN_NEW: ok = ui_plugins_new(argc > 0 ? argv[0] : NULL); break;
    case UC_PORTABLE: ok = ui_plugins_portable(argc > 0 ? argv[0] : NULL); break;
    default: ok = false; break;
    }
    items_free(&it);
    return ok;
}

/* ---- a view in a new tab ---------------------------------------------------------------------------------------- */

bool ui_cmd_has_view(int id) {
    switch (id) {
    case UC_GO_HOME: case UC_GO_PC: case UC_DOWNLOAD_UI: case UC_LIBRARY: case UC_RECYCLE: case UC_GAMES: case UC_SEEDS: case UC_CLEAN:
    case UC_CLEAN_SURFACE: case UC_CLEAN_MID: case UC_CLEAN_DEEP: case UC_CLEAN_EXTREME: case UC_CLEAN_ALL:
    case UC_CLEAN_WINDOWS: case UC_CLEAN_APPS: case UC_CLEAN_STARTUP:
    case UC_DUPLICATES: case UC_DISKMAP: case UC_DISKS:
        return true;
    default:
        return false;
    }
}

/* The tab t has the tool of the command. */
static bool has_tool(int id, const Tab *t) {
    switch (id) {
    case UC_LIBRARY: return ui_library_on(t);
    case UC_RECYCLE: return ui_safety_bin_on(t);
    case UC_GAMES: return ui_games_on(t);
    case UC_SEEDS: return ui_seeds_on(t);
    case UC_CLEAN: return ui_clean_on(t);
    case UC_DISKS: return ui_disks_on(t);
    default: return false;
    }
}

bool ui_cmd_new_tab(int id, bool front) {
    Tab *cur = active_tab();
    if (!cur || !ui_cmd_has_view(id)) return false;
    if (id == UC_DOWNLOAD_UI) {
        if (front) { ui_download_show(true); return true; }
        ui_download_tab_add();
        app_toast("Opened in a new tab");
        return true;
    }
    for (int i = 0; i < app.tab_count; i++) {
        if (!has_tool(id, app.tabs[i])) continue;
        app_end_edit();
        app_activate(i);
        app_show_files();
        app_toast("%s is already open in this tab", cmd_by_id(id)->label);
        return true;
    }
    if (app.tab_count >= MAX_TABS) { app_new_tab(LOC_HOME, NULL, front); return false; }   /* it tells why */
    /* Duplicate files and the disk map read the folder of the tab. The others need no folder. */
    bool folder = id == UC_DUPLICATES || id == UC_DISKMAP;
    if (folder && cur->kind != LOC_DIR) return ui_cmd(id, cur);   /* it tells why it can't start */
    int count = app.tab_count, at = app.active + 1;
    app_new_tab(folder ? cur->kind : id == UC_GO_PC ? LOC_THISPC : LOC_HOME, folder ? cur->path : NULL, front);
    if (app.tab_count == count) return false;
    bool ok = id == UC_GO_HOME || id == UC_GO_PC || ui_cmd(id, app.tabs[at]);
    if (ok && !front) app_toast("Opened in a new tab");
    return ok;
}

bool ui_cmd_click(int id, Tab *t) {
    return bare_key_down(BARE_KEY_CTRL) && ui_cmd_has_view(id) ? ui_cmd_new_tab(id, true) : ui_cmd(id, t);
}

/* ---- the ":" line ---------------------------------------------------------------------------------------------- */

void ui_cmd_context(Tab *t, CmdContext *ctx) {
    static char dir[ADDR_MAX * 3];
    static char *sel[256];
    static int sel_n;
    bool over = false;
    for (int i = 0; i < sel_n; i++) free(sel[i]);
    sel_n = 0;
    memset(ctx, 0, sizeof *ctx);
    if (t && t->kind == LOC_DIR && t->path) {
        u8_from_w(dir, sizeof dir, t->path, -1);
        ctx->dir = dir;
    }
    if (t) {
        wchar_t path[ADDR_MAX];
        for (int i = 0; i < tab_count(t); i++) {
            const FsEntry *e = tab_at(t, i);
            if (!tab_selected(t, e->id)) continue;
            if (sel_n >= 256) { over = true; break; }   /* {sel} fails: it would miss items */
            tab_entry_path(t, e, path, ADDR_MAX);
            char *u = malloc(ADDR_MAX * 3);
            if (!u) break;
            u8_from_w(u, ADDR_MAX * 3, path, -1);
            sel[sel_n++] = u;
        }
    }
    ctx->sel = (const char *const *)sel;
    ctx->sel_count = sel_n;
    ctx->sel_over = over;
    ctx->clip = bare_clipboard();
}

/* Runs the commands of a text with the placeholders already put in (expanded once: a second expansion would change
 * a file name like "{dir}x.txt"). */
bool ui_cmd_run_expanded(const char *expanded, Tab *t, char *err, int cap) {
    if (err && cap) err[0] = 0;
    CmdContext ctx;
    ui_cmd_context(t, &ctx);
    int starts[64], lens[64];
    int count = cmd_split(expanded, starts, lens, 64);
    if (count > 64) {
        if (err && cap) snprintf(err, (size_t)cap, "Too many commands. The limit is 64.");
        return false;
    }
    static char one[CMD_LINE_MAX];
    static CmdParse p;
    for (int i = 0; i < count; i++) {
        int len = lens[i];
        if (len > CMD_LINE_MAX - 1) { if (err) snprintf(err, (size_t)cap, "The command is too long."); return false; }
        memcpy(one, expanded + starts[i], (size_t)len);
        one[len] = 0;
        if (!cmd_parse(one, &ctx, &p)) {
            if (p.status == CMD_EMPTY) continue;
            if (err) snprintf(err, (size_t)cap, "%s", p.error);
            return false;
        }
        double told = app.toast_at;
        if (p.peer[0]) {
            /* "command @computer": the words before the "@" go to the paired computer. */
            /* The peer is the last word, typed without quotes: it has no space, so it starts after the last space. */
            int e = (int)strlen(one);
            while (e > 0 && (one[e - 1] == ' ' || one[e - 1] == '\t')) e--;
            int a = e;
            while (a > 0 && one[a - 1] != ' ' && one[a - 1] != '\t') a--;
            one[a] = 0;
            if (!ui_net_command(p.peer, one)) {
                if (err && app.toast_at == told) snprintf(err, (size_t)cap, "Couldn't send the command to %s.", p.peer);
                return false;
            }
            continue;
        }
        if (!ui_cmd_run(p.def->id, t, p.argv, p.argc, NULL, 0)) {
            /* a command that said why in a toast keeps its message */
            if (err && app.toast_at == told)
                snprintf(err, (size_t)cap, "%s%s%s didn't run.", p.def->name, p.def->sub ? " " : "", p.def->sub ? p.def->sub : "");
            return false;
        }
        t = active_tab();   /* a command can change the active tab */
        if (!t) break;
        ui_cmd_context(t, &ctx);
    }
    return true;
}

bool ui_cmd_run_text(const char *text, Tab *t, char *err, int cap) {
    if (err && cap) err[0] = 0;
    CmdContext ctx;
    ui_cmd_context(t, &ctx);
    static char expanded[CMD_LINE_MAX];
    if (!cmd_expand(text, &ctx, expanded, sizeof expanded, err, cap)) return false;
    return ui_cmd_run_expanded(expanded, t, err, cap);
}
#endif
