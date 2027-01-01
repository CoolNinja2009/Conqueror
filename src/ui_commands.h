/* ui_commands.h: the app's commands, registered in the command registry (cmd.h), and the code that runs them.
 *
 * The palette, the right-click menus, the toolbar menus and the address bar's ":" line all run their actions
 * through ui_cmd_run, so each action has one name and one behavior. */
#ifndef CONQUEROR_UI_COMMANDS_H
#define CONQUEROR_UI_COMMANDS_H

#ifndef __APPLE__
#include "app.h"
#endif
#include "cmd.h"

typedef enum UiCmd {
    UC_NONE = 0,
    /* tabs and places */
    UC_TAB_NEW, UC_TAB_CLOSE, UC_TAB_WINDOW, UC_TAB_REOPEN,
    UC_GO_HOME, UC_GO_PC, UC_GO_UP, UC_GO_BACK, UC_GO_FORWARD, UC_GO_TO, UC_REFRESH, UC_ADDRESS,
    /* items */
    UC_OPEN, UC_OPEN_WITH, UC_OPEN_ALWAYS, UC_LOCATE, UC_CODE, UC_CODE_LOCATE, UC_TERMINAL, UC_PROMPT, UC_MORE,
    UC_CUT, UC_COPY, UC_PASTE, UC_UNDO, UC_NEW_FOLDER, UC_RENAME, UC_DELETE, UC_GROUP, UC_MOVE_TO, UC_COPY_TO,
    UC_PANE_COPY, UC_PANE_MOVE, UC_PANE_OTHER, UC_PANE_NEXT, UC_PANE_CLOSE, UC_PANE_TAB,
    UC_SPLIT, UC_SPLIT_RIGHT, UC_SPLIT_LEFT, UC_SPLIT_DOWN, UC_SPLIT_UP, UC_SELECT_ALL, UC_SELECT_NONE,
    UC_COPY_PATH, UC_COPY_FOLDER_PATH, UC_PROPERTIES, UC_FOLDER_PROPERTIES, UC_SHARE,
    UC_PIN_ADD, UC_PIN_REMOVE, UC_PIN_UP, UC_PIN_DOWN, UC_PIN_REPLACE, UC_FOLDER_ICON, UC_COVER_ADD, UC_COVER_REMOVE,
    /* archives */
    UC_ARC_ZIP, UC_ARC_7Z, UC_ARC_COMPRESS, UC_ARC_ADD, UC_ARC_EXTRACT, UC_ARC_EXTRACT_SEL, UC_ARC_TEST,
    UC_ARC_RENAME, UC_ARC_DELETE,
    UC_ARC_EXTRACT_HERE, UC_ARC_EXTRACT_TO, UC_ARC_EXTRACT_SMART, UC_ARC_CONVERT, UC_ARC_INFO,
    UC_ARC_COMMENT, UC_ARC_REPAIR, UC_ARC_MKDIR, UC_ARC_SPLIT, UC_ARC_COMBINE, UC_ARC_BENCHMARK,
    UC_ARC_PASSWORDS, UC_ARC_HASH,
    /* search */
    UC_FIND, UC_EVERYWHERE, UC_CONTENTS, UC_SEARCH_CLOUD, UC_SEARCH_INCLUDE, UC_SEARCH_EXCLUDE,
    UC_INDEX_PAUSE, UC_INDEX_REBUILD, UC_INDEX_REMOVE, UC_INDEX_DRIVES,
    /* view */
    UC_VIEW_DETAILS, UC_VIEW_LIST, UC_VIEW_TILES, UC_VIEWS_FOLDER, UC_VIEWS_SUBFOLDERS, UC_VIEWS_ALL, UC_VIEWS_INHERIT,
    UC_SORT_NAME, UC_SORT_DATE, UC_SORT_TYPE, UC_SORT_SIZE, UC_SORT_RATING, UC_SORT_DIMS, UC_SORT_TAKEN, UC_SORT_WATCHED, UC_SORT_ASC, UC_SORT_DESC,
    UC_SHOW_PREVIEW, UC_SHOW_SIDEBAR, UC_SHOW_HIDDEN, UC_SHOW_EXT, UC_SHOW_LENGTH, UC_SHOW_RATING, UC_SHOW_DIMS, UC_SHOW_TAKEN, UC_SHOW_UNFINISHED,
    UC_RESTORE, UC_SETTINGS, UC_ABOUT, UC_UPDATE, UC_HISTORY_CLEAR,
    UC_SIZE_CALC, UC_SIZE_RECALC, UC_SIZE_AUTO, UC_SIZE_DEC, UC_SIZE_BIN,
    UC_LIQUID, UC_NORMAL, UC_DARK, UC_LIGHT, UC_FOLLOW, UC_CLEAR, UC_FROST,
    UC_ICON_GRAPHITE, UC_ICON_AMBER, UC_ICON_TEAL,
    /* video */
    UC_PLAY, UC_PLAY_OVER, UC_PRIVATE, UC_PLAYER_MPV, UC_PLAYER_VLC, UC_PLAYER_LOCATE, UC_WATCHED, UC_UNWATCH,
    UC_HELP,
    /* rules (ui_rules.c) */
    UC_DELETE_PERMANENT, UC_RUN, UC_RULES_SHOW, UC_RULES_LOG, UC_RULES_PAUSE, UC_RULES_RESUME, UC_RULES_RELOAD,
    UC_RULES_FOLDER, UC_RULES_NEW, UC_NOTIFY,
    /* the code editor (ui_coder.c) */
    UC_CODER, UC_CODER_SAVE, UC_CODER_CLOSE, UC_CODER_NEXT, UC_CODER_PREVIOUS, UC_CODER_FIND, UC_CODER_REPLACE,
    UC_CODER_GOTO, UC_CODER_SYMBOL, UC_CODER_FOLDER, UC_CODER_WRAP, UC_CODER_MINIMAP, UC_CODER_HEX,
    UC_CODER_CHANGES, UC_CODER_CHANGE, UC_CODER_CHANGE_BACK,
    UC_CODER_ENCODING, UC_CODER_REOPEN, UC_CODER_EOL, UC_CODER_RELOAD, UC_CODER_COMPARE,
    UC_CODER_NEW, UC_CODER_SAVE_AS, UC_CODER_SAVE_ALL,
    UC_CODER_COMPLETE, UC_CODER_COMPLETE_AUTO, UC_CODER_TRUST, UC_CODER_PROBLEMS, UC_CODER_PROBLEM, UC_CODER_PROBLEM_BACK,
    UC_CODER_HOVER, UC_CODER_DEFINITION, UC_CODER_REFERENCES, UC_CODER_RENAME, UC_CODER_FORMAT, UC_CODER_BACK,
    UC_CODER_SPLIT, UC_CODER_STICKY, UC_CODER_FOLD, UC_CODER_UNFOLD, UC_CODER_FOLD_ALL, UC_CODER_UNFOLD_ALL,
    UC_CODER_BOOKMARK, UC_CODER_BOOKMARK_NEXT, UC_CODER_BOOKMARK_BACK, UC_CODER_BOOKMARKS,
    UC_CODER_FORMAT_SAVE, UC_CODER_TRIM_SAVE, UC_CODER_NEWLINE_SAVE,
    UC_CODER_BLAME, UC_CODER_PREVIEW, UC_CODER_RUN,
    /* the video editor (ui_vedit.c) */
    UC_EDIT, UC_EDIT_ADD, UC_EDIT_SPLIT, UC_EDIT_START, UC_EDIT_END, UC_EDIT_CUT, UC_EDIT_COPY, UC_EDIT_PASTE,
    UC_EDIT_DELETE, UC_EDIT_UNDO, UC_EDIT_REDO, UC_EDIT_PLAY, UC_EDIT_KEYFRAMES, UC_EDIT_ZOOM, UC_EDIT_FILTERS,
    UC_EDIT_CROP, UC_EDIT_ROTATE, UC_EDIT_SPEED, UC_EDIT_COLOR, UC_EDIT_GAIN, UC_EDIT_FADE, UC_EDIT_RESET,
    UC_EDIT_EXPORT, UC_EDIT_CLOSE,
    UC_EDIT_STOP, UC_EDIT_SAVE, UC_EDIT_SAVE_AS, UC_EDIT_RESTORE, UC_EDIT_SELECT, UC_EDIT_MOVE, UC_EDIT_STEP,
    UC_EDIT_FLIP, UC_EDIT_MUTE, UC_EDIT_REVERSE, UC_EDIT_STEADY, UC_EDIT_LOUD, UC_EDIT_TRANS, UC_EDIT_MUSIC,
    UC_EDIT_PICTURE, UC_EDIT_TITLE, UC_EDIT_MARKER, UC_EDIT_FRAME,
    /* remote locations (ui_remote.c) */
    UC_CONNECT,
    /* the Conqueror network (ui_net.c) */
    UC_NET, UC_NET_LOCK, UC_NET_RECOVERY, UC_NET_RESTORE, UC_NET_RESET, UC_NET_FORGET, UC_SEND,
    UC_NET_SHARE, UC_NET_JOIN, UC_NET_ADD, UC_ON,
    /* downloads (ui_download.c) */
    UC_DOWNLOAD, UC_DOWNLOAD_UI, UC_DOWNLOAD_PAUSE, UC_DOWNLOAD_RESUME, UC_DOWNLOAD_LIMIT,
    /* the tools of a tab (ui_tools.c) */
    UC_COMPARE, UC_DUPLICATES, UC_DISKMAP, UC_CLEAN, UC_CLEAN_SAFE, UC_CLEAN_AUTO,
    UC_CLEAN_REPORT, UC_CLEAN_WINDOWS, UC_CLEAN_APPS, UC_CLEAN_STARTUP, UC_CLEAN_SURFACE, UC_CLEAN_MID, UC_CLEAN_DEEP, UC_CLEAN_EXTREME, UC_CLEAN_ALL, UC_GAMES, UC_GAMES_ADD,
    /* the Disks view (ui_disks.c). These open the view or a sheet, and none starts a change */
    UC_DISKS, UC_DISKS_FORMAT, UC_DISKS_RENAME, UC_DISKS_LETTER, UC_DISKS_NEW, UC_DISKS_DELETE, UC_DISKS_RESIZE, UC_DISKS_SETUP,
    UC_DISKS_SPACE, UC_DISKS_CLONE, UC_DISKS_IMAGE, UC_DISKS_RESTORE, UC_DISKS_HEALTH, UC_DISKS_CONTINUE,
    UC_DISKS_TOOLS, UC_DISKS_FACTS, UC_DISKS_TABLE, UC_DISKS_BOOT, UC_DISKS_SECTORS, UC_DISKS_MAP, UC_DISKS_SECTOR, UC_DISKS_WHERE, UC_DISKS_POOLS,
    UC_DISKS_PROGRAMS, UC_DISKS_LARGEST, UC_DISKS_CLEAN, UC_DISKS_SCAN, UC_DISKS_SPEED, UC_DISKS_VALUES, UC_DISKS_SELFTEST, UC_DISKS_CHECK, UC_DISKS_EVENTS,
    UC_DISKS_REPORT, UC_DISKS_HISTORY, UC_DISKS_LOG, UC_DISKS_GUIDE, UC_DISKS_PLANNED,
    UC_DISKS_TRIM, UC_DISKS_STATE, UC_DISKS_FOLDER, UC_DISKS_LEVELS, UC_DISKS_PARK,
    UC_DISKS_DEFRAG, UC_DISKS_CACHE, UC_DISKS_COMPRESS, UC_DISKS_KEEPS, UC_DISKS_DEVDRIVE, UC_DISKS_BITLOCKER, UC_DISKS_FILES,
    UC_DISKS_VALUES_EDIT, UC_DISKS_STICKS, UC_DISKS_USB_WINDOWS, UC_DISKS_NEWPC, UC_DISKS_BASIC, UC_DISKS_SPACES, UC_DISKS_ISCSI, UC_DISKS_RESCUEMENU, UC_DISKS_VOLUMES, UC_DISKS_SERIAL, UC_DISKS_LOGICAL, UC_DISKS_FAT32, UC_DISKS_CLEAR, UC_DISKS_LAYOUT, UC_DISKS_ERASE, UC_DISKS_STICK, UC_DISKS_RECOVER, UC_DISKS_RESCUE, UC_DISKS_FIX, UC_DISKS_STARTS, UC_DISKS_PCSTART, UC_DISKS_NETBOOT, UC_DISKS_WIPE_FILES, UC_DISKS_WIPE_SPACE,
    UC_DISKS_MOVE, UC_DISKS_SPLIT, UC_DISKS_MERGE, UC_DISKS_REPAIR, UC_DISKS_CLUSTER, UC_DISKS_CONVERT_FS, UC_DISKS_CONVERT,
    UC_DISKS_BACKUPS, UC_DISKS_RUN, UC_DISKS_SHUTDOWN, UC_DISKS_TRIAL, UC_DISKS_REMOTE_IMAGE, UC_DISKS_IMAGES, UC_DISKS_IMAGE_OPEN, UC_DISKS_VDISK, UC_DISKS_ISO, UC_DISKS_CLONE_PART, UC_DISKS_COMPARE,
    UC_DISKS_COPIES, UC_DISKS_COPY, UC_DISKS_CARD, UC_DISKS_MIRROR, UC_DISKS_VERIFY, UC_DISKS_HASHES,
    /* seeds (ui_seeds.c) */
    UC_SEEDS, UC_SHRINK, UC_SEEDS_BACK, UC_SEEDS_BACK_ALL, UC_SEEDS_CHECK, UC_SEEDS_PACK, UC_SEEDS_PLANT,
    /* tags, labels, the folder filter and smart folders (ui_tags.c) */
    UC_TAG, UC_UNTAG, UC_LABEL, UC_FILTER, UC_FILTER_CLEAR, UC_SMART_SAVE, UC_SMART_OPEN, UC_SMART_REMOVE,
    /* the default file manager (ui_fm.c) */
    UC_DIALOGS_ON, UC_DIALOGS_OFF, UC_FM_ON, UC_FM_OFF, UC_EXPLORER, UC_FM_RESTART, UC_FM_MEMORY,
    /* Quick look, metadata and the image convert (ui_quick.c) */
    UC_QUICK, UC_META, UC_RATE, UC_IMAGE_CONVERT, UC_IMAGE_RESIZE,
    /* the terminal pane and file hashes (ui_term.c, ui_hashes.c) */
    UC_TERM_PANE, UC_HASH,
    /* the "What you are" item of the status line (ui_persona.c) */
    UC_WHOAMI,
    /* safety and recovery (ui_safety.c) */
    UC_IN_USE, UC_VERSIONS, UC_RECYCLE, UC_RECYCLE_RESTORE, UC_RECYCLE_PURGE, UC_RECYCLE_EMPTY, UC_KEEP, UC_FREE,
    /* workspaces, plugins and portable mode (ui_workspace.c, ui_plugins.c; docs/plans/m14-workspaces.md) */
    UC_THEME_USE, UC_THEME_TRY, UC_THEME_IMPORT, UC_THEME_EXPORT, UC_THEME_SAVE, UC_THEME_UNDO, UC_THEME_FOLDER,
    UC_WS_SAVE, UC_WS_OPEN, UC_WS_DELETE, UC_WS_SHOW,
    UC_PLUGIN_SHOW, UC_PLUGIN_REVIEW, UC_PLUGIN_OFF, UC_PLUGIN_RELOAD, UC_PLUGIN_FOLDER, UC_PLUGIN_NEW, UC_PORTABLE,
    /* windows */
    UC_WINDOW_NEW, UC_FULLSCREEN,
    /* shortcuts and drives */
    UC_SHORTCUT_CREATE, UC_SHORTCUT_PASTE, UC_DRIVE_EJECT, UC_DRIVE_FORMAT, UC_DRIVE_BITLOCKER, UC_DRIVE_OPTIMIZE, UC_DRIVE_DISCONNECT,
    /* icon sizes, Group by and item check boxes (ui_files.c) */
    UC_ICONS_MEDIUM, UC_ICONS_LARGE, UC_ICONS_EXTRA_LARGE, UC_VIEW_CONTENT,
    UC_GROUP_NONE, UC_GROUP_NAME, UC_GROUP_TYPE, UC_GROUP_DATE, UC_GROUP_SIZE, UC_GROUP_RATING, UC_GROUP_TAKEN, UC_CHECK_BOXES,
    /* the Details pane (ui_details.c) */
    UC_SHOW_DETAILS,
    /* the Git timeline (ui_timeline.c) */
    UC_XFER_DETAILS,
    UC_STORAGE, UC_STORAGE_OF, UC_STORAGE_CALC, UC_STORAGE_TRACK, UC_STORAGE_LIMIT, UC_STORAGE_EXPORT, UC_STORAGE_CLEAR,
    UC_TIMELINE, UC_COMMIT_COPY, UC_BACK_LATEST, UC_GIT_BRANCH, UC_GIT_TAG, UC_GIT_MEDIA, UC_GIT_TOOLS, UC_GIT_OLDER, UC_GIT_NEWER, UC_GIT_GRAPH, UC_GIT_SNAPSHOT, UC_GIT_ANCESTRY, UC_GIT_FILE_LOG, UC_GIT_EXPORT,
    UC_GIT_SPLIT, UC_GIT_WORDS, UC_GIT_SPACE, UC_GIT_NEXT, UC_GIT_PREV,
    UC_NEXUS,
    UC_VIEW_TREE, UC_MAP_UP, UC_MAP_RESET, UC_MAP_ZOOM, UC_MAP_REVEAL, UC_MAP_SCAN,
    UC_MAP_FILES, UC_MAP_LESS, UC_MAP_MORE, UC_MAP_CLEAN,
    UC_DL_OPEN, UC_DL_LOCATE, UC_DL_FOLDER, UC_DL_TOGGLE, UC_DL_NOW, UC_DL_STOP_SEED, UC_DL_FILES,
    UC_DL_OPTIONS, UC_DL_AGAIN, UC_DL_LINK, UC_DL_PATH, UC_DL_DIR,
    UC_DL_NAME, UC_DL_ERROR, UC_DL_TOP, UC_DL_UP, UC_DL_DOWN,
    UC_DL_BOTTOM, UC_DL_REMOVE, UC_DL_CLEAR, UC_DL_LIMITS, UC_DL_RETRY_ALL, UC_DL_PASTE, UC_DL_UPDATE,
    /* the repositories of Home (ui_repos.c) */
    UC_REPOS, UC_REPOS_REMOVE,
    UC_SIDEBAR, UC_SIDEBAR_SHOW, UC_SIDEBAR_HIDE, UC_SIDEBAR_SIZE, UC_SIDEBAR_COLLAPSE, UC_SIDEBAR_EXPAND, UC_SIDEBAR_RESET,   /* ui_side.c */
    UC_LIBRARY, UC_LIBRARY_FOLDERS, UC_LIBRARY_SCAN,   /* the media library (ui_library.c) */
    UC_PROFILE, UC_PROFILE_USE, UC_PROFILE_ADD, UC_PROFILE_REMOVE, UC_PROFILE_NONE, UC_PROFILE_SETUP,   /* ui_profiles.c */
#ifdef __APPLE__
    UC_MAC_UPDATE,
#endif
    UC_COUNT
} UiCmd;

/* The commands of plugins have ids from UC_PLUGIN_BASE (ui_plugins.c registers them with cmd_register_extra). */
#define UC_PLUGIN_BASE 10000

#ifdef __APPLE__
const CmdDef *ui_command_def(UiCmd id);
UiCmd ui_command_id(const char *text);
#else
/* Registers the table. Call once at start, before the first frame. */
void ui_commands_warm_icons(void);   /* draws the icons of the commands once, in a hidden window (main.c, warm_frames) */
void ui_commands_init(void);

/* Runs a command. argv: the words after the command and its subcommand (from the ":" line), or NULL. paths: the
 * items of a menu (NULL: the PATH words of argv, else the selection). Shows a message and returns false when the
 * command can't run here. */
/* False for a command that this system does not have ("Show more options" and Command Prompt on Linux). */
bool ui_cmd_here(int id);
bool ui_cmd_run(int id, Tab *t, const char *const *argv, int argc, const wchar_t *const *paths, int n);
void ui_cmd_frame(void);   /* once each frame: the end of an Eject */
static inline bool ui_cmd(int id, Tab *t) { return ui_cmd_run(id, t, NULL, 0, NULL, 0); }
static inline bool ui_cmd_on(int id, Tab *t, const wchar_t *const *paths, int n) {
    return ui_cmd_run(id, t, NULL, 0, paths, n);
}

/* The commands that open a view in place of the folder of a tab (Home, Library, Clean), and Downloads, which has a tab of
 * its own. ui_cmd_new_tab opens the view in a new tab. front false: the tab opens behind the current one. A tool can be in
 * one tab only: when a tab has it already, that tab comes to the front. */
bool ui_cmd_has_view(int id);
bool ui_cmd_new_tab(int id, bool front);
bool ui_cmd_click(int id, Tab *t);   /* after a click or Enter on a row or a button: a new tab when Ctrl is down */

/* The context for cmd_parse and cmd_expand from a tab (its folder, its selection and the clipboard text). The
 * strings stay until the next call. */
void ui_cmd_context(Tab *t, CmdContext *ctx);

/* Runs every command of a ":" text, in order (placeholders put in first). Stops at the first command that is not
 * valid or that can't run, with the reason in err. */
bool ui_cmd_run_text(const char *text, Tab *t, char *err, int cap);
/* The same for a text with the placeholders already put in: it is not expanded again. */
bool ui_cmd_run_expanded(const char *expanded, Tab *t, char *err, int cap);

/* The unattended mode, for a rule run (ui_rules.c). Between begin and end, ui_cmd_run is the same code path as the
 * menus and the ":" line, but no question opens: a transfer uses `how` when a name is taken, and Delete starts with
 * no sheet, because the accepted dry run of the rule was the confirmation. In this mode ui_cmd_run refuses commands
 * without CMD_IN_RULES, a file-changing command with no `paths`, and a permanent delete. */
void ui_cmd_unattended_begin(OpsConflict how);
void ui_cmd_unattended_end(void);
/* True in the unattended mode. how (can be NULL) gets the answer for taken names. */
bool ui_cmd_unattended(OpsConflict *how);
/* The note of the last ui_cmd_run in the unattended mode. NOTHING_TO_DO: the command was right and had nothing to
 * change (a rule logs "skipped"). REFUSED: the command did not run (a rule logs "failed", with the reason). The
 * first note of a run stays. ui_cmd_unattended_begin clears it. ui_cmd_unattended_note does nothing outside the
 * unattended mode. why can be NULL. */
typedef enum UiNote { UI_NOTE_NONE, UI_NOTE_NOTHING_TO_DO, UI_NOTE_REFUSED } UiNote;
void   ui_cmd_unattended_note(UiNote note, const char *why);
UiNote ui_cmd_unattended_last(char *why, int cap);

#endif
#endif
