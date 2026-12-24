/* pickmsg.h: the request that the dialog DLL sends to the picker, its messages, and the name rules of a Save dialog.
 * No Bare and no Win32. The protocol is in docs/notes/dialog-protocol.md, the DLL is src/plat/win/apps/dialog_shim.c. */
#ifndef CONQUEROR_PICKMSG_H
#define CONQUEROR_PICKMSG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The options of a dialog (the FOS_ values of Windows). */
enum {
    PO_OVERWRITE = 0x2, PO_STRICT_TYPES = 0x4, PO_FOLDERS = 0x20, PO_NO_VALIDATE = 0x100, PO_MANY = 0x200,
    PO_PATH_EXISTS = 0x800, PO_FILE_EXISTS = 0x1000, PO_CREATE = 0x2000, PO_NO_READONLY = 0x8000,
    PO_HIDE_PINS = 0x40000, PO_NO_LINKS = 0x100000, PO_OK_WAITS = 0x200000, PO_NO_RECENT = 0x2000000,
    PO_SHOW_HIDDEN = 0x10000000, PO_PREVIEW = 0x40000000
};

typedef enum PickCtlKind {
    PC_MENU, PC_BUTTON, PC_COMBO, PC_RADIO, PC_CHECK, PC_EDIT, PC_SEPARATOR, PC_TEXT, PC_GROUP, PC_OPEN
} PickCtlKind;
#define PC_NO_ITEM 0xffffffffu
enum { PC_ENABLED = 1, PC_VISIBLE = 2 };   /* the state of a control or of an item */

typedef struct PickCtlItem { uint32_t id, state; char *label; } PickCtlItem;
typedef struct PickCtl {
    PickCtlKind kind;
    uint32_t id, group, state, selected;
    bool on, prominent;
    char *label;
    char text[1024];
    PickCtlItem *items;
    int n_items;
} PickCtl;

typedef struct PickSpec { char *name, *spec; } PickSpec;   /* "Text files", "*.txt;*.log" */

typedef struct PickRequest {
    bool save, forget;
    uint32_t options;
    int64_t owner;                 /* the window of the app */
    int64_t hidden;                /* the Windows dialog that the helper hid, or 0 */
    char *title, *ok, *cancel, *label, *name, *ext, *folder, *default_folder, *app, *client;
    int index;                     /* the type, from 1 */
    int name_rev, type_rev, folder_rev;   /* they grow when the app sets the value */
    PickSpec *types;
    int n_types;
    PickCtl *ctls;
    int n_ctls;
    char **places;
    int n_places;
} PickRequest;

typedef enum PickMsg { PM_BAD, PM_OPEN, PM_STATE, PM_ANSWER, PM_CLOSE } PickMsg;

/* Reads one message. PM_OPEN fills *r (zeroed before the first call). PM_STATE replaces the parts that it has.
 * PM_ANSWER gives the number of the event and the answer. A version that is not known gives PM_BAD. */
PickMsg pickmsg_read(const char *text, size_t len, PickRequest *r, int64_t *id, int *answer);
void pickmsg_free(PickRequest *r);

/* A message to the DLL. Free the text of pickmsg_end. */
typedef struct PickOut { char *p; size_t n, cap; bool bad; } PickOut;
void pickmsg_begin(PickOut *o, const char *type, int64_t id);
void pickmsg_num(PickOut *o, const char *key, int64_t v);
void pickmsg_str(PickOut *o, const char *key, const char *v);
void pickmsg_list(PickOut *o, const char *key, char *const *v, int n);
void pickmsg_controls(PickOut *o, const PickRequest *r);     /* the values that the user can change */
char *pickmsg_end(PickOut *o, size_t *len);                  /* NULL: no memory */

PickCtl *pickmsg_ctl(PickRequest *r, uint32_t id);
/* A label of Windows without the mark of the access key: "&Save" gives "Save", "A && B" gives "A & B". */
void pick_label(char *out, size_t cap, const char *label);

/* The first extension of a pattern list ("*.txt;*.log" gives "txt"), or "" for "*.*" and for a wildcard in it. */
void pick_first_ext(char *out, size_t cap, const char *spec);
/* The name with the extension of a new type: "a.txt" with "*.md" gives "a.md". Only an extension that one of the types
 * has is replaced. Other names do not change. */
void pick_retype(char *name, size_t cap, const PickRequest *r, int index);
/* True when name has an extension that one of the types lists. */
bool pick_known_ext(const PickRequest *r, const char *name);
/* The extension that a Save adds to name ("" for none). known: Windows knows the extension that name has. */
void pick_add_ext(char *out, size_t cap, const PickRequest *r, int index, const char *name, bool known);

/* The names in a text such as "a.txt" "b.txt" (with quotes). Returns the count, 0 when the text has no quotes. Free
 * each name and the list. */
int pick_names(const char *text, char ***out);

#endif
