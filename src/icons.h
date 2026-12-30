/* icons.h: Conqueror's own folder, drive and place icons, and the icon that a person gives a folder.
 *
 * The art is in res/icons.pack (tools/make_folder_icons.py makes it), embedded in the .exe. A library icon is a
 * folder colour with an optional emblem pressed into its front: the spec "blue", or "red/music". Every colour
 * goes with every emblem, so the picker offers colours x emblems.
 *
 * A folder's own icon is kept in the database (folder_icons), in Conqueror only: the folder itself is not
 * changed, and Explorer does not show it. Its spec is "lib:<colour>/<emblem>", "win:<library>/<number>" for an icon
 * that comes with Windows ("win:imageres/108"), or "file:<path>" for a picture
 * of the person's own, which is copied into Conqueror's state folder first, so that it stays when the original
 * moves. */
#ifndef CONQUEROR_ICONS_H
#define CONQUEROR_ICONS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <wchar.h>

#include "bare.h"

typedef struct IconColour {
    const char *key, *label;
    uint32_t front;                 /* 0xRRGGBB, the folder's front, for the picker's swatch */
    uint32_t emb_top, emb_bottom;   /* the emblem's colour, top and bottom */
    uint32_t glyph;                 /* the glyph's colour on a tile of this colour: white, or dark on a light tile */
} IconColour;

typedef struct IconEmblem { const char *key, *label, *group; } IconEmblem;

int               icons_colour_count(void);
const IconColour *icons_colour(int i);
int               icons_emblem_count(void);
const IconEmblem *icons_emblem(int i);

/* The icons that come with Windows, from its icon libraries: the folders first, then the others. None on other systems. */
typedef struct WindowsIcon {
    int lib, id;                    /* PLAT_ICONS_*, and the number of the icon */
    const char *label;              /* its name, or NULL: only the number tells it apart */
    const char *group;
} WindowsIcon;
int                icons_windows_count(void);
const WindowsIcon *icons_windows(int i);
void               icons_windows_spec(const WindowsIcon *w, char *spec, size_t cap);
/* The icon of a "win:" spec in the list, or NULL. */
const WindowsIcon *icons_windows_find(const char *spec);

/* How library icons look. Colourful (the default): each known folder has its own colour, and a small icon (32 px
 * or less) with an emblem is a coloured tile with the emblem on it, large and white. Classic: blue folders with
 * the emblem pressed into the front, at every size. Windows: the folders and drives have the icons of Windows (only where
 * icons_windows_count is not 0). Saved as the setting "folder_icons.style". */
enum { ICON_STYLE_COLOURFUL, ICON_STYLE_CLASSIC, ICON_STYLE_WINDOWS };
int  icons_style(void);
void icons_set_style(int style);

/* A library folder ("blue", "red/music"), sized for `px` logical pixels at the window's pixel scale. 0 while it is
 * made (a few each frame; a frame comes when there are more) or when the spec is not known. */
BareImage icons_folder(const char *spec, float px);
/* A whole icon: "drive", "drive-system", "drive-network", "drive-usb", "drive-optical", "pc", "network", "home". */
BareImage icons_object(const char *name, float px);
BareImage icons_window(const char *name, float px);   /* the same, or 0 when the look has line icons */
BareImage icons_plain(float px);                      /* the plain folder in the style of now, or 0 when the look has line icons */
/* What a spec shows, "lib:...", "win:..." or "file:...". */
BareImage icons_spec(const char *spec, float px);

/* The icon a folder shows: its own (icons_set), a known folder's (Desktop, Downloads, ...), or the plain folder. */
BareImage icons_for_folder(const wchar_t *path, float px);
/* A drive: its own icon, or one for its type. type is a PlatDriveType. */
BareImage icons_for_drive(const wchar_t *root, int type, float px);
/* A folder or a drive root, as the tab strip shows it. */
BareImage icons_for_location(const wchar_t *path, float px);
/* A pinned folder: as icons_for_location, but a folder named like a known folder (`like`, "music") shows its icon. */
BareImage icons_for_pin(const wchar_t *path, const char *like, float px);
/* A row of a folder listing: its folder icon, or 0 for a file (the shell's type icon is the file's). */
struct Tab;
struct FsEntry;
BareImage icons_for_entry(const struct Tab *t, const struct FsEntry *e, float px);
/* True when a folder directly in `dir` could show another icon than the plain folder (a known folder, or one with
 * its own icon): the list builds the full path of a folder row only then. */
bool icons_dir_special(const wchar_t *dir);

/* The folder icons people chose, from the database: once, after db_open. */
void icons_load(void);
/* Gives a folder an icon (a spec), or takes its own icon away (spec NULL or ""). "file:<path>": the picture is
 * copied into the state folder first. False when the picture cannot be copied. */
bool icons_set(const wchar_t *path, const char *spec);
/* A folder was renamed or moved: its own icon, and those of the folders in it, follow it. */
void icons_moved(const wchar_t *from, const wchar_t *to);
/* The same for items that changed places in one step ("a" to "b" and "b" to "c"). A NULL path is left out. */
void icons_moved_many(const wchar_t *const *from, const wchar_t *const *to, int n);
/* The folder's own spec, or false. */
bool icons_get(const wchar_t *path, char *spec, size_t cap);
/* The library spec that a known folder shows in the current style ("pink/music"), or false. */
bool icons_place_spec(const wchar_t *path, char *spec, size_t cap);

/* The "Change icon" sheet (ui_icons.c), for one or more folders. */
void ui_icons_open(const wchar_t *const *paths, int n);
bool ui_icons_open_now(void);
void ui_icons_sheet(void);

#endif
