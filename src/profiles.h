/* profiles.h: the profiles ("what is this PC for?") and the settings that each one starts with (docs/plans/m24-profiles.md).
 *
 * The chosen profiles are a set of bits, so the order of the choice has no effect. Two rules join them (section 2.1 of the plan):
 * a setting that profiles can share gets the highest wish, the one that shows more. A setting with room for one thing gets the
 * wish of the first profile in profile_order. A setting without a wish gets its base value.
 *
 * No UI, no database, no Windows headers. ui_profiles.c reads and writes the real settings and gives them here as numbers. */
#ifndef CONQUEROR_PROFILES_H
#define CONQUEROR_PROFILES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum ProfileId {
    PF_EVERYDAY, PF_PROGRAMMER, PF_MEDIA, PF_CREATOR, PF_OFFICE, PF_GAMER, PF_POWER,
    PF_COUNT
} ProfileId;

typedef uint32_t ProfileSet;            /* bit i: the profile i is chosen. 0: no profile */
#define PF_BIT(id) (1u << (id))
#define PF_ALL ((1u << PF_COUNT) - 1)

typedef enum ProfileSetting {
    /* Home */
    PS_CONTINUE, PS_REPOS, PS_GAMES, PS_TOOLS, PS_RECENT,
    /* the window */
    PS_LIBRARY, PS_TIMELINE, PS_PANE, PS_SPLIT, PS_TERM_FOLLOW,
    /* folders */
    PS_CONTENT, PS_ICONS, PS_LENGTH, PS_RATING, PS_DIMS, PS_TAKEN, PS_HIDDEN,
    /* the sidebar: two groups and the rows of Tools (sidebar.h) */
    PS_SIDE_RECENT, PS_SIDE_NETWORK, PS_SIDE_CLEAN, PS_SIDE_DOWNLOADS, PS_SIDE_GAMES, PS_SIDE_CODER, PS_SIDE_VEDIT, PS_SIDE_TERM,
    PS_SIDE_STORAGE, PS_SIDE_DISKMAP, PS_SIDE_DUPES, PS_SIDE_RULES, PS_SIDE_SEEDS, PS_SIDE_DISKS,
    /* on for all from the start: a profile only turns them on again when the user asks for that */
    PS_EXT, PS_SIZES, PS_DOCS, PS_TAGS, PS_INSTANT, PS_STORAGE,
    /* an order and not a part: the strip that a repository shows first. 1: Git, 0: the storage graph */
    PS_GITFIRST,
    /* a size and not a part: the width of the sidebar (SideSize, or SIDE_SIZES for a width of the user) */
    PS_SIDE_SIZE,
    PS_COUNT
} ProfileSetting;

enum { PANE_NONE, PANE_DETAILS, PANE_PREVIEW };        /* PS_PANE */
enum { RECENT_BY_LOOK, RECENT_ON, RECENT_OFF };        /* PS_RECENT. By look: Liquid and Nexus show the block, Normal does not */

typedef enum ProfileRule {
    PR_SHARE,                           /* the wishes fit together: the highest one wins */
    PR_ONE,                             /* there is room for one: the first profile in profile_order wins */
} ProfileRule;

/* Who goes first when there is room for one: a profile for one kind of work before a general one. Home uses the same order. */
extern const ProfileId profile_order[PF_COUNT];

typedef struct ProfileRow {
    const char *key;                    /* its name in the saved record */
    ProfileRule rule;
    int app;                            /* the value without a profile */
    int base;                           /* the value when no chosen profile has a wish */
    int wish[PF_COUNT];                 /* -1: no wish */
} ProfileRow;

const ProfileRow *profile_row(ProfileSetting s);
const char *profile_id(ProfileId p);    /* "media-fan": in the saved set and in commands */

/* The value of a setting for a set. An empty set gives the value of the app. */
int profile_value(ProfileSet set, ProfileSetting s);
/* The chosen profiles that wish this value: whose part it is. 0 when it is a base value. */
ProfileSet profile_from(ProfileSet set, ProfileSetting s);
/* The chosen profiles that wish another value and don't get it. Only a PR_ONE setting has them. */
ProfileSet profile_over(ProfileSet set, ProfileSetting s);
/* The first profile of the set in profile_order. PF_COUNT for an empty set. */
ProfileId profile_first(ProfileSet set);

/* ---- the apply ---- */

/* What a profile did to one setting. A value that differs from `set` is a change by the user. */
typedef struct ProfileMark { bool has; int before, set; } ProfileMark;

typedef enum ProfileStep {
    PSTEP_SAME,                         /* it has the value */
    PSTEP_CHANGE,
    PSTEP_KEPT,                         /* the user changed it by hand, so it stays */
} ProfileStep;

typedef struct ProfilePlan {
    int from[PS_COUNT], to[PS_COUNT];   /* kept: `to` is the value that the profiles wanted */
    ProfileStep step[PS_COUNT];
    int changes, kept;
} ProfilePlan;

/* What an apply of the set does. now: the values of this moment. force: also change what the user changed by hand.
 * An empty set is "no profile": each setting that a profile changed gets its value from before. */
void profile_plan(ProfileSet set, const int now[PS_COUNT], const ProfileMark marks[PS_COUNT], bool force, ProfilePlan *out);
/* The marks after the plan was applied. */
void profile_marks_after(ProfileSet set, const ProfilePlan *plan, ProfileMark marks[PS_COUNT]);

/* ---- the saved forms ---- */

/* Names of profiles, with spaces or commas between them: ids, or the start of one ("media", "power user", "student").
 * False when a word is not a profile; bad (can be NULL) then gets the word. */
bool profile_set_parse(const char *text, ProfileSet *set, char *bad, size_t cap);
/* Reads the saved set. A name from a newer version is left out. */
ProfileSet profile_set_read(const char *text);
void profile_set_write(ProfileSet set, char *out, size_t cap);
void profile_marks_read(const char *text, ProfileMark marks[PS_COUNT]);
void profile_marks_write(const ProfileMark marks[PS_COUNT], char *out, size_t cap);

/* ---- Home ---- */

typedef enum HomeBlock { HB_QUICK, HB_TOOLS, HB_CONTINUE, HB_REPOS, HB_GAMES, HB_DRIVES, HB_RECENT, HB_COUNT } HomeBlock;
/* The blocks from top to bottom. */
void profile_home_order(ProfileSet set, HomeBlock out[HB_COUNT]);

#endif
