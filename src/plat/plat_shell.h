/* plat_shell.h: what the system shell knows about files and folders (see plat_base.h): type names and icons,
 * known folders, shortcuts, the file dialogs, program launch, and a few system settings for the UI.
 *
 * Icons come as pixels (straight-alpha RGBA, rows top to bottom), so the caller makes its own pictures from them.
 * The functions that use the shell must run on a thread that called plat_thread_os_begin. */
#ifndef CONQUEROR_PLAT_SHELL_H
#define CONQUEROR_PLAT_SHELL_H

#include "plat_base.h"
#include "plat_proc.h"
#include "plat_paths.h"

/* ---- icons and type names ------------------------------------------------------------------------------------ */

/* Gets the system icon lists (48 px and 256 px). Call once, on the UI thread, before the icon functions. */
void plat_shell_icons_init(void);

/* The type of a file name that need not exist (Windows: SHGetFileInfo with SHGFI_USEFILEATTRIBUTES): its icon
 * index, or -1, and its type name ("Text Document") in type_name ("" when the shell has none). folder: the name is
 * a folder. */
int plat_shell_type_info(const PlatChar *name, bool folder, PlatChar *type_name, int cap);

/* An existing item (a path, a drive root): its display name and its icon index. name or icon may be NULL; then
 * the call does not ask for that part. False when the shell does not know the item (name is "" then). */
bool plat_shell_item(const PlatChar *path, PlatChar *name, int cap, int *icon);

/* The pixels of icon `index`: 48 x 48, or 256 x 256 when big. A type that has no large art gets its 48 px icon at
 * the centre of the 256 px tile. NULL when the icon is blank or not available. Free with free(). Any thread. */
unsigned char *plat_shell_icon_pixels(int index, bool big);

/* The icons that come with Windows, in its two icon libraries. An icon has the number of its resource, which stays the same
 * when Windows adds icons. Other systems have none. */
enum { PLAT_ICONS_IMAGERES, PLAT_ICONS_SHELL32, PLAT_ICON_LIBS };
/* The numbers of the icons of a library, in its order. Returns how many there are (at most cap). Any thread. */
int plat_shell_library_icons(int lib, int *ids, int cap);
/* The pixels of one icon, px x px. NULL when it is blank or not there. Free with free(). Any thread. */
unsigned char *plat_shell_library_icon(int lib, int id, int px);

/* ---- shortcuts --------------------------------------------------------------------------------------------- */

/* The target path of a shortcut file (.lnk), as stored (environment variables not expanded). */
bool plat_shell_link_target(const PlatChar *lnk, PlatChar *out, int cap);

/* ---- file dialogs ------------------------------------------------------------------------------------------ */

bool plat_shell_matches(const PlatChar *name, const PlatChar *pattern);
/* True when Windows has a file type for ext (".txt"). */
bool plat_shell_ext_known(const PlatChar *ext);
bool plat_shell_result(const char *utf8);
int plat_shell_dialog_wait(PlatProc *child, PlatFile *pipe, char **data);

typedef struct PlatFileType { const PlatChar *name, *pattern; } PlatFileType;   /* "mpv executable", "mpv.exe" */

/* The system dialog for one existing item. folders_only: a folder; otherwise a file, with the title and the
 * types when given. initial: the folder it opens in, or NULL. False when the user cancels, or the path does not
 * fit in cap. */
bool plat_shell_pick(const PlatChar *initial, bool folders_only, const PlatChar *title, const PlatFileType *types,
                     int type_count, PlatChar *path, int cap);
/* The system dialog for several existing files. Their full paths go to *out, a malloc'd array of malloc'd strings.
 * Returns the count, 0 when there are none. */
int  plat_shell_pick_files(const PlatChar *initial, const PlatChar *title, PlatChar ***out);

/* ---- programs ---------------------------------------------------------------------------------------------- */

/* True when path is a program that the system can run (Windows: GetBinaryType). */
bool plat_shell_is_program(const PlatChar *path);
/* Opens program with these arguments the way the shell does (Windows: ShellExecuteEx "open", no UI, so .bat and
 * .cmd run as usual). dir: the working folder, or NULL. False and the last error on failure. */
bool plat_shell_run(const PlatChar *program, const PlatChar *args, const PlatChar *dir);

/* ---- system settings and the clipboard ------------------------------------------------------------------- */

/* The system setting for animation of the controls in windows (Windows: SPI_GETCLIENTAREAANIMATION). True when
 * the system cannot tell. */
bool plat_shell_animations(void);
#ifdef __linux__
/* The files that programs opened lately, the newest first. */
void plat_shell_recent(int max, void (*fn)(void *ctx, const PlatChar *path, uint64_t at), void *ctx);
/* The look that the user chose for the desktop. The first call waits for a short time for the answer of the desktop. */
typedef struct PlatLook { bool dark, has_accent, contrast, animations; uint8_t accent[3]; } PlatLook;
void plat_shell_look(PlatLook *out);
void plat_shell_look_changed(void (*fn)(void));      /* fn runs on another thread after a change */
#endif
/* Puts text on the clipboard (Unicode text), in place of what is there. */
bool plat_shell_clip_text(const PlatChar *text);
/* A data resource of the program's file (Windows: RT_RCDATA with this id): its bytes and size. NULL when the
 * build has none. The bytes stay valid while the program runs. */
const void *plat_shell_app_data(int id, int *size);
/* Puts icon `id` of the program's file (Windows: the RT_GROUP_ICON with this id) on the main window of the calling
 * thread: the taskbar button, Alt+Tab and the title bar use it. The program file keeps its own icon. False when the
 * window or the icon is not there. Call it on the window's thread. */
bool plat_shell_window_icon(int id);

#endif
