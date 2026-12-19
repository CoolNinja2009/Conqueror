/* side_tree.h: the folder tree of the navigation pane. A node is a folder that the user opened with its chevron.
 * The model reads the subfolders of a node on a worker thread and keeps the lists for the session. It has no Bare
 * and no Windows headers. The UI thread calls all functions, except the worker. */
#ifndef CONQUEROR_SIDE_TREE_H
#define CONQUEROR_SIDE_TREE_H

#include <stdbool.h>
#include <wchar.h>

#define SIDE_TREE_MAX_KIDS 2000   /* the most subfolders that a node keeps */

typedef enum SideTreeState {
    SIDE_TREE_UNREAD,     /* never read: the folder can have subfolders */
    SIDE_TREE_LOADING,    /* the worker reads it now */
    SIDE_TREE_READY,      /* the list is valid */
    SIDE_TREE_FAILED,     /* the folder cannot be read: it shows no subfolders */
} SideTreeState;

typedef struct SideTreeKid {
    const wchar_t *name;  /* the name of the folder */
    const wchar_t *path;  /* the full path */
    bool hidden;          /* has the hidden or system attribute */
} SideTreeKid;

/* The function that the worker calls when a read ends (it must be thread-safe), for example app_wake. */
void side_tree_set_wake(void (*fn)(void));

/* Call once at the start of each frame. It frees the lists that a new read replaced. The pointers from
 * side_tree_get stay valid until the next call. */
void side_tree_frame(void);

/* True when the node is open. */
bool side_tree_is_open(const wchar_t *path);

/* Opens a closed node and starts a read (also when it was read before, to show new folders). Closes an open node. */
void side_tree_toggle(const wchar_t *path);

/* The subfolders of a node, sorted by name. The list can have folders that are hidden. Sets *st (may be NULL). The
 * result is NULL with a count of 0 when the node was not read. */
int side_tree_get(const wchar_t *path, const SideTreeKid **kids, SideTreeState *st);

/* Does the folder have subfolders that the user can see? 1 yes, 0 no, -1 not known (not read yet). */
int side_tree_has_kids(const wchar_t *path, bool show_hidden);

#endif
