/* sidebar.h: which parts the sidebar has, and which groups are closed (docs/plans/m28-ui-upgrade.md).
 *
 * A part is a group (Recent, Pinned, Tools and others) or one row of the group Tools. The user can hide each part, and
 * Settings > Sidebar brings it back. The switch of a part is the setting side.<key>. A plugin adds groups with a label
 * of its own, so the hidden and the closed groups are lists of names. No UI, no Windows headers. */
#ifndef CONQUEROR_SIDEBAR_H
#define CONQUEROR_SIDEBAR_H

#include <stdbool.h>
#include <stddef.h>

typedef enum SidePart {
    /* the groups, in the order of the start */
    SIDE_RECENT, SIDE_PINNED, SIDE_SMART, SIDE_DEVICES, SIDE_TOOLS, SIDE_NETWORK, SIDE_BIN,
    /* two parts of the Nexus sidebar, above the groups */
    SIDE_GAUGE, SIDE_FILTERS,
    /* the rows of Tools, in their order */
    SIDE_CLEAN, SIDE_DOWNLOADS, SIDE_GAMES, SIDE_LIBRARY, SIDE_CODER, SIDE_VEDIT, SIDE_TERM, SIDE_STORAGE, SIDE_DISKMAP,
    SIDE_DUPES, SIDE_RULES, SIDE_SEEDS, SIDE_DISKS,
    SIDE_PARTS
} SidePart;
#define SIDE_GROUPS (SIDE_NETWORK + 1)          /* SIDE_RECENT .. SIDE_NETWORK: groups that open and close */
#define SIDE_TOOL_FIRST SIDE_CLEAN

typedef struct SidePartInfo {
    const char *key;                            /* "clean": the setting side.clean, and its name in the list of closed groups */
    const char *name;                           /* "Clean" */
    const char *help;                           /* one sentence for Settings */
} SidePartInfo;
const SidePartInfo *side_part(SidePart p);

/* Is the part shown? Each part is on from the start. */
bool side_on(SidePart p);
void side_set(SidePart p, bool on);

/* A group is open or closed. name: the key of the part, or the label of a plugin group. */
bool side_open(const char *name);
void side_open_set(const char *name, bool open);

/* The groups in the order of the user. side_move puts a group before (-1) or after (+1) the next group that is shown.
 * False: it is already the first or the last one. test: changes nothing. */
void side_order(SidePart out[SIDE_GROUPS]);
bool side_move(SidePart group, int step, bool test);

/* A group of a plugin is shown or hidden, by its label. */
bool side_label_on(const char *label);
void side_label_set(const char *label, bool on);

/* True when a part or a plugin group is hidden. */
bool side_any_hidden(void);
/* Shows all parts and all plugin groups. */
void side_show_all(void);

/* The width without a drag of the edge. SIDE_MEDIUM is the width that the look gives. */
typedef enum SideSize { SIDE_MEDIUM, SIDE_NARROW, SIDE_WIDE, SIDE_EXTRA_WIDE, SIDE_SIZES } SideSize;
float side_width(SideSize s, float medium);

/* ---- a list of names in one text, for the tests too: the names have line feeds between them ---- */

bool side_list_has(const char *list, const char *name);
/* Puts the name in the list or removes it. False when the list has no space: it is then not changed. */
bool side_list_set(char *list, size_t cap, const char *name, bool in);

#endif
