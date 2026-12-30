/* ui_term.h: the terminal pane at the bottom of the main panel: a shell in a pseudo console (ConPTY), with copy,
 * paste, a scrollback and a size that follows the pane (docs/plans/m14-git-terminal.md, section 3). The model is in
 * term.c; the pseudo console is in plat_pty.h. The command :term (Ctrl+`) opens and closes it. */
#ifndef CONQUEROR_UI_TERM_H
#define CONQUEROR_UI_TERM_H

#include "app.h"

/* Runs UC_TERM_PANE (argv[0]: "open", "close", or none: open or close). Called by ui_cmd_run only. */
bool ui_term_run(int id, Tab *t, const char *const *argv, int argc);
/* Types a program with its arguments into the shell, in this folder. The pane opens. False: a program has the whole
 * screen of the terminal, or the shell can't take the text (a message tells). */
bool ui_term_type(const wchar_t *folder, const char *const *argv, int argc);
bool ui_term_shown(void);
/* The height of the pane, or 0 when it is closed. */
float ui_term_height(void);
/* The pane, below the folder (ui_panels.c). Nothing when it is closed. */
void ui_term_pane(void);
/* The keys while the terminal has the focus (main.c, before the file-list keys). True: the keys are taken. Also
 * Ctrl+` from anywhere. */
bool ui_term_keys(void);
/* The terminal's text field has the focus. */
bool ui_term_focused(void);
/* Ends the shell (Conqueror closes). */
void ui_term_set_follow(bool on);       /* the setting `terminal.follow` */
void ui_term_quit(void);

#endif
