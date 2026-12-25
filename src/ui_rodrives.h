/* ui_rodrives.h: the drives that Conqueror only reads (rodrives.h), in This PC, on Home, in the sidebar and in a tab (ui_rodrives.c). */
#ifndef CONQUEROR_UI_RODRIVES_H
#define CONQUEROR_UI_RODRIVES_H

#include "app.h"
#include "rodrives.h"

void ui_rodrives_frame(void);                /* each frame, before the tabs */
void ui_rodrives_list(const DiskList *l);    /* a new list of the disks came (ui_disks_watch.c) */
int  ui_rodrives(const RoDrive **out);       /* the drives of this frame */
void ui_rodrive_path(const RoDrive *d, wchar_t *out, int cap);
BareImage ui_rodrive_icon(const RoDrive *d, float px);
void ui_rodrive_line(const RoDrive *d, char *out, size_t cap);      /* "APFS · 500 GB · Read-only" */
void ui_rodrive_allow(const wchar_t *path);  /* the user clicked on something that opens this path. Any other path does nothing */
void ui_rodrive_card(Tab *t, int i, float w, bool meter);           /* a card of This PC. meter: a row of Home in Liquid */
void ui_rodrive_bar(Tab *t);                 /* above the files: "Read-only", and what it means */
bool ui_rodrive_name(const wchar_t *path, char *out, size_t cap);   /* the name of the drive of a path */
/* The text for a folder that did not open. False: it is not such a drive. *ask: only a click of the user is missing. */
bool ui_rodrive_failed(const wchar_t *path, const char **title, char *detail, size_t cap, bool *ask);
bool ui_rodrive_refuse(const wchar_t *path); /* a change in this place: true, with a message, when the drive is read-only */
void ui_rodrive_copied(const wchar_t *path); /* files went to the clipboard, path is the first one */
bool ui_rodrive_closed(const wchar_t *path); /* a copy from this place: true, with a message, when the drive must be opened again */

#endif
