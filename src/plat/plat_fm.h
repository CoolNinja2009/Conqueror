/* plat_fm.h: Conqueror as the default file manager (see plat_base.h, docs/plans/m14-default-fm.md).
 *
 * The setting sends folder opens (a double-click on a folder of the desktop, "Open folder" of other apps, Win+E)
 * to the helper ConquerorOpen.exe. The helper starts Conqueror, or opens Explorer for the folders that Conqueror
 * cannot show. Before it writes a value, plat_fm_set saves the earlier value. plat_fm_undo puts the saved values
 * back exactly. (Windows: the per-user or the machine keys of Folder\shell\open, Folder\shell\explore and the
 * Win+E CLSID, docs/notes/default-fm.md.) */
#ifndef CONQUEROR_PLAT_FM_H
#define CONQUEROR_PLAT_FM_H

#include "plat_base.h"

typedef enum PlatFmScope {
    PLAT_FM_USER,        /* this user only (no administrator) */
    PLAT_FM_ALL          /* every user of the computer (needs an administrator) */
} PlatFmScope;

typedef enum PlatFmState {
    PLAT_FM_OFF,         /* not set: nothing is saved */
    PLAT_FM_ON,          /* set, and all the values point to the launcher */
    PLAT_FM_RESET        /* set once (the earlier values are saved), but a value is gone or changed */
} PlatFmState;

/* For the tests: use the keys under HKCU\<root> (root\Classes, root\Saved) in place of the real ones, for both
 * scopes. NULL goes back to the real keys. */
void plat_fm_test_root(const PlatChar *root);

/* The state of the setting for the scope. launcher: the full path of ConquerorOpen.exe. */
PlatFmState plat_fm_state(PlatFmScope scope, const PlatChar *launcher);
/* Saves the earlier values (only when nothing is saved yet), then writes the values that send folder opens to the
 * launcher. PLAT_FM_ALL needs an administrator (else PLAT_ERR_ACCESS_DENIED). Tells the shell that the
 * associations changed. */
PlatErr plat_fm_set(PlatFmScope scope, const PlatChar *launcher);
/* Puts the saved values back and deletes the saved copy. Does nothing when nothing is saved. */
PlatErr plat_fm_undo(PlatFmScope scope);

/* What the launcher does with a path that the shell gives it. */
typedef enum PlatFmTarget {
    PLAT_FM_TO_EXPLORER, /* a shell folder that Conqueror cannot show (Control Panel, Recycle Bin, ...) */
    PLAT_FM_TO_FOLDER,   /* a folder of the file system, a drive or a share: Conqueror opens it */
    PLAT_FM_TO_HOME,     /* no path, or Home / Quick access */
    PLAT_FM_TO_PC        /* This PC */
} PlatFmTarget;
/* Classifies path by its text: a "::{CLSID}" or "shell:" path, or a file-system path. A file-system path that is
 * not a folder that exists goes to Explorer, which shows its own error. */
PlatFmTarget plat_fm_classify(const PlatChar *path);

/* Opens path in File Explorer through the Explorer verb handler, not through the folder verb (thus it does not come
 * back to Conqueror when the setting is on). Then the Explorer watch does not catch the window for some seconds. */
bool plat_fm_open_in_explorer(const PlatChar *path);
/* True when plat_fm_open_in_explorer opened path in the last 8 seconds (the Explorer watch skips that window). */
bool plat_fm_explorer_marked(const PlatChar *path);
/* True when plat_fm_open_in_explorer opened any path in the last 8 seconds. The Explorer watch then leaves a new
 * window alone from the start, so it does not hide the window for a moment. */
bool plat_fm_explorer_recent(void);

/* The folder of the Conqueror window that was active last, for the dialog jump of the helper. Each window
 * writes it when its folder changes; the last write wins. */
void plat_fm_publish_folder(const PlatChar *path);
bool plat_fm_last_folder(PlatChar *out, int cap);

/* "Show in folder" after the start of the window: the launcher posts the item that a caller of
 * SHOpenFolderAndSelectItems selected in folder (the path that the launcher gave Conqueror). The Conqueror window of
 * that folder takes it once, in the next 15 seconds. plat_fm_select_taken: true when no posted item waits. */
void plat_fm_post_select(const PlatChar *folder, const PlatChar *name);
bool plat_fm_take_select(const PlatChar *folder, PlatChar *name, int cap);
bool plat_fm_select_taken(void);

/* The full path of ConquerorOpen.exe next to the running program. */
bool plat_fm_launcher_path(PlatChar *out, int cap);
/* Linux: "Show in folder" goes to a window that already shows the folder. plat_fm_listen starts a thread that takes the requests of
 * the launcher. wake asks the window for a frame. The window reads the request with plat_fm_asked (name "" for a folder without an
 * item) and must answer: true when it shows the item. The launcher waits for half a second for the answer. */
bool plat_fm_listen(void (*wake)(void));
bool plat_fm_asked(PlatChar *folder, int cap, PlatChar *name, int name_cap);
void plat_fm_answer(bool shown);
/* The side of the launcher: true when a window took the item. */
bool plat_fm_ask_windows(const char *folder, const char *name);
/* Linux: this process becomes the D-Bus service of the launcher. D-Bus cannot start a program inside an AppImage, so it starts
 * the AppImage with --file-manager-service. It returns only when that failed. */
int  plat_fm_service(void);
/* Starts the helper with the arguments (for example L"--background"). elevated: ask for an administrator (UAC);
 * then it waits for the helper and returns its exit code in *exit_code. False when it could not start (or the user
 * said no to UAC). */
bool plat_fm_run_helper(const PlatChar *args, bool elevated, uint32_t *exit_code);

/* The options of the background helper, kept for this user (Windows: HKCU\Software\Conqueror\DefaultFM). The helper
 * reads them when it starts and when Conqueror runs "ConquerorOpen.exe --background" again. */
typedef enum PlatFmOpt {
    PLAT_FM_OPT_WATCH,   /* catch new File Explorer windows (Win+E) */
    PLAT_FM_OPT_TRAY,    /* the icon in the notification area */
    PLAT_FM_OPT_JUMP,    /* Ctrl+G in an Open or Save dialog goes to the last folder of Conqueror */
    PLAT_FM_OPT_DECIDED, /* the user chose on or off (Settings, :fm or setup), so Conqueror does not ask again */
    PLAT_FM_OPT_ASKED,   /* how many times Conqueror asked at start (a count, not on or off) */
    /* Windows only (docs/plans/m26-explorer-relief.md): */
    PLAT_FM_OPT_KEEP,        /* the memory keeper of File Explorer: KeepMode of explorerkeep.h */
    PLAT_FM_OPT_KEEP_LIMIT,  /* its limit in MB, 0: the default */
    PLAT_FM_OPT_KEEP_ASKED,  /* the last question and the last automatic restart, in minutes since 1970 */
    PLAT_FM_OPT_KEEP_DONE,
    PLAT_FM_OPT_DRIVES       /* a new drive: PlatFmDrives */
} PlatFmOpt;
typedef enum PlatFmDrives { PLAT_FM_DRIVES_WINDOWS, PLAT_FM_DRIVES_TELL, PLAT_FM_DRIVES_OPEN } PlatFmDrives;
/* True when an option needs the background helper. */
bool plat_fm_any_option(void);
bool plat_fm_option(PlatFmOpt o);
PlatErr plat_fm_set_option(PlatFmOpt o, bool on);
uint32_t plat_fm_option_value(PlatFmOpt o);
PlatErr plat_fm_set_option_value(PlatFmOpt o, uint32_t v);

/* Windows only: the option of File Explorer "Launch folder windows in a separate process". Without it, a folder window that opens
 * through the shell leaves about 40 MB in the process of the taskbar until the next restart (docs/plans/m26-explorer-relief.md).
 * on: saves the earlier value and turns the option on, one time only, so a later choice of the user stays. off: puts the earlier
 * value back, but only when the option is still on. The helper calls it with the state of PLAT_FM_OPT_WATCH. */
PlatErr plat_fm_set_separate(bool on);
/* The same for AutoPlay of Windows: on turns it off while Conqueror tells about new drives. It then also stops for phones, cameras and
 * discs. The helper calls it with the state of PLAT_FM_OPT_DRIVES. */
PlatErr plat_fm_set_autoplay_off(bool on);

/* The value "ConquerorOpen" under the per-user Run key, which starts the helper at sign-in. */
PlatErr plat_fm_set_autostart(bool on);
bool plat_fm_autostart(void);

#endif
