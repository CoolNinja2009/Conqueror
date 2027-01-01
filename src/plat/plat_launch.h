/* plat_launch.h: open items with the program the system has for them, and start helper programs (see
 * plat_base.h). */
#ifndef CONQUEROR_PLAT_LAUNCH_H
#define CONQUEROR_PLAT_LAUNCH_H

#include "plat_proc.h"

/* Opens path (a file, a folder, a URL or a shell target such as "ms-settings:display") as a double-click does.
 * dir: the working folder, or NULL. Shows no error dialog. False and the last error on failure.
 * (Windows: ShellExecuteExW with SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI.) */
bool plat_launch_open(const PlatChar *path, const PlatChar *dir);
/* Opens a text file in the text editor of the system: the program for its extension, else Notepad on Windows. False on failure. */
bool plat_launch_edit(const PlatChar *path);

/* Turns the computer off, as the start menu does: a program with unsaved work can stop it. False: the system refused. */
bool plat_power_off(void);

/* The command line that installs a tool with the package manager of the system: winget on Windows. On Linux it is a shell line with
 * sudo and the package manager, for a new console (PLAT_PROC_NEW_CONSOLE), where the user types the password. False: the
 * system has no package manager that this function knows. */
typedef enum PlatTool { PLAT_TOOL_MPV, PLAT_TOOL_VLC, PLAT_TOOL_ARIA2, PLAT_TOOL_YTDLP } PlatTool;
bool plat_launch_install_command(PlatTool tool, PlatChar *out, int cap);
/* The command that gets a newer version of an installed tool. */
bool plat_launch_update_command(PlatTool tool, PlatChar *out, int cap);

/* The program writes its output to a terminal, so it needs a terminal window. (Windows makes a console for such a
 * program itself, so the answer is false. Linux: no application of the desktop starts this program without one.) */
bool plat_launch_in_terminal(const PlatChar *program);

/* Starts a helper program as plat_proc_start does with PLAT_PROC_INHERIT, but the child gets only the std handles
 * of the spec and no other handle that Conqueror lets children get. Thus a pipe of another helper does not stay
 * open in this child. std_out and std_err can be one pipe. NULL and the last error on failure; *create_failed is true when the system refused to start
 * the program, false when the preparation failed. */
PlatProc *plat_launch_helper(const PlatProcSpec *spec, bool *create_failed);

#endif
