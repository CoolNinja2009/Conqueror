/* ui_profiles.h: the profiles in the app (docs/plans/m24-profiles.md): the real settings behind the table of profiles.h, the
 * panel of the first start, the page of Settings, the commands, and the order and the Tools block of Home. */
#ifndef CONQUEROR_UI_PROFILES_H
#define CONQUEROR_UI_PROFILES_H

#include "app.h"
#include "sidebar.h"
#include "profiles.h"

/* After settings_load. A new state.db (db_is_new) asks for the panel. */
void ui_profiles_init(void);
/* The panel waits for a start without a folder, or shows. The network sheet waits for it. */
bool ui_profiles_waiting(void);
/* open_start ended. plain: no folder and no file was asked for, so the panel can show. */
void ui_profiles_started(bool plain);
void ui_profiles_answered(void);    /* the panel has its answer: it does not come again */

ProfileSet ui_profiles_chosen(void);
/* Applies a set. force: also what the user changed by hand. Undo (Ctrl+Z) goes back. */
void ui_profiles_apply(ProfileSet set, bool force);
/* What an apply would do now. */
void ui_profiles_plan(ProfileSet set, bool force, ProfilePlan *plan);
bool ui_profiles_run(int id, const char *const *argv, int argc);    /* the commands */

/* ---- ui_setup.c: what the user sees ---- */

int ui_profile_side(ProfileSetting s);         /* the part of the sidebar (SidePart) that the setting shows, -1: none */
const char *ui_profile_name(ProfileId p);                           /* "Media fan" */
void ui_profile_names(ProfileSet set, char *out, size_t cap);      /* "Programmer, Gamer and Power user" */
void ui_setup_open(void);
bool ui_setup_open_now(void);
void ui_setup_sheet(void);
void ui_profiles_page(void);        /* the page of Settings */
void ui_profiles_page_reset(void);  /* the page opens: it shows the chosen profiles again */

/* ---- Home ---- */

void ui_home_order(HomeBlock out[HB_COUNT]);
bool ui_home_recent_on(void);       /* the setting `home.recent`, else by look: Liquid and Nexus show it */
void ui_home_recent_set(bool on);
bool ui_home_tools_on(void);
void ui_home_tools_set(bool on);
void ui_home_tools(Tab *t, float w);    /* the block Tools: nothing when it is off */
void ui_home_recent(Tab *t, float w);   /* the block Recent (ui_home.c) */

bool ui_start_split(void);          /* "Start with two panes" */
void ui_start_split_set(bool on);

#endif
