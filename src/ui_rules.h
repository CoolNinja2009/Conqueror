/* ui_rules.h: rules in the app (PRODUCT_SPEC "Automation"; docs/plans/m11-rules-engine.md, sections 2.8 and 2.11).
 *
 * The UI thread takes the runs of the rules engine (rules_engine.h) one at a time. For each run it makes a plan
 * (the actions with their placeholders put in, and the folders to make), shows the dry run when the rule needs one,
 * runs each action through ui_cmd_run in the unattended mode of ui_commands.h, waits for the job to end, writes the
 * run log and shows a toast. A run never starts an action while a sheet is open or a job runs.
 *
 * A script action (docs/plans/m11-lua-scripts.md, 2.5) runs a reviewed Lua script on its own thread (script.h). The
 * UI thread answers each command call of the script through the same code as an action. ui_rules_shutdown frees a
 * script that runs before it stops the engine. */
#ifndef CONQUEROR_UI_RULES_H
#define CONQUEROR_UI_RULES_H

#include "app.h"

#define IC_AUTOMATION 0xE945u       /* the icon of rules (a lightning bolt in the icon font) */

void ui_rules_init(void);           /* after ui_commands_init; the rules load 1 second after the first frame */
void ui_rules_update(void);         /* each frame, after ui_xfer_update */
void ui_rules_shutdown(void);       /* before db_close */

bool ui_rules_sheet_open(void);     /* the dry run sheet, the Rules sheet or the review sheet */
void ui_rules_review_first(void);   /* the toast button: the review sheet of the first file that needs review */
void ui_rules_sheet(void);          /* after the overlays */

/* The commands of section 2.11. */
bool ui_rules_run_now(const char *name, Tab *t);   /* :run <rule> */
void ui_rules_show(bool log);                      /* :rules show, :rules log */
void ui_rules_pause_all(bool paused);              /* :rules pause, :rules resume */
bool ui_rules_reload_now(void);                    /* :rules reload */
bool ui_rules_open_folder(void);                   /* :rules folder */
bool ui_rules_new(void);                           /* :rules new */
/* A rule file that cleans the safe items of a level in folder (NULL: the PC) each Sunday at 10:00 (the Clean screen).
 * level: surface, mid, deep, extreme or all. */
bool ui_rules_new_clean(const wchar_t *folder, const char *level);

/* A plugin command (ui_plugins.c; docs/plans/m14-workspaces.md, 3.3). Its script runs through the stages of a rule
 * run: the dry run before the first run of each digest, the command calls in the unattended mode, the run log and the
 * toast. The strings and paths are copied. False (and a toast) when another run goes on. */
typedef struct UiPluginRun {
    const char *plugin, *word, *script, *digest;
    const char *label;                   /* for the sheet, the toast and the run log */
    const char *const *paths;            /* the items: full paths, UTF-8 */
    int npaths;
} UiPluginRun;
bool ui_rules_run_plugin(const UiPluginRun *r);

/* Completion for ":run" (ui_cmdline.c). Gives the names of the rules that start with prefix, then the names that
 * contain it (case is not important). Gives at most cap names. It never runs a rule. file is the rules file and
 * state is a short word, such as "on" or "paused". Returns the number of names. */
typedef struct UiRuleName { char name[128], file[260], state[24]; } UiRuleName;
int ui_rules_names(const char *prefix, UiRuleName *out, int cap);

/* The item menu (ui_context.c). prepare finds the context rules that match all items, one time when the menu opens.
 * prepare(NULL, 0) frees them. run starts rule i with the items of prepare. */
void ui_rules_context_prepare(const wchar_t *const *paths, int n);
int  ui_rules_context_count(void);
const char *ui_rules_context_label(int i);
bool ui_rules_context_run(int i);

#endif
