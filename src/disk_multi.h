/* disk_multi.h: the model of a stick with several systems, and of Windows on a USB disk (docs/plans/m24-disk-suite.md, features 192, 268, 270
 * and 271). Pure: no window and no disk. Both are operations of the disk writer (docs/notes/disks-write-protocol.md, Start media), so their
 * plan, their word from the user and their run are the ones of disk_write.c and ui_clone.c. */
#ifndef DISK_MULTI_H
#define DISK_MULTI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct JsonNode;
struct WriteAsk;

#define MULTI_MOST 8
#define MULTI_EDITIONS 32

/* One ISO file. */
typedef struct MultiItem {
    char file[2300], name[200];
    uint64_t size;
    bool known;                    /* the read `media_info` has an answer, also a bad one */
    bool readable, disc, windows, uefi, secure, keeps;      /* keeps: the system can keep changes on the stick */
    int keep_gb;
} MultiItem;
typedef struct WriteMulti { MultiItem item[MULTI_MOST]; int n, at; } WriteMulti;      /* at: 1 + the item that is being read, 0: none */

/* The editions in an ISO file of Windows. */
typedef struct WriteUsbWin {
    struct { int index; char name[96]; uint64_t size; } edition[MULTI_EDITIONS]; int n;
    int on;                        /* the chosen one, a place in `edition` */
    bool known, windows;
} WriteUsbWin;

/* 1: it is in the list now. 0: it was there. -1: the list is full. */
int multi_add(WriteMulti *m, const char *file);
void multi_remove(WriteMulti *m, int i);
int multi_next(WriteMulti *m);                                         /* the next item to read, and it is `at` from here. -1: none, or one is being read */
void multi_info(WriteMulti *m, const struct JsonNode *done);           /* the answer for the item `at`. NULL: the file can't be read */
const char *multi_item_no(const WriteMulti *m, int i);                 /* NULL: it can go to the stick. Else a short reason */
uint64_t multi_size(const WriteMulti *m);                              /* the stick needs about these bytes */
char *multi_json(const WriteMulti *m);                                 /* ,"items":[...] for the request. malloc */

void usbwin_info(WriteUsbWin *u, const struct JsonNode *done);

/* For disk_write.c: these two operations. The first one says what is missing. */
bool multi_wrong(const struct WriteAsk *a, char *why, size_t cap);
char *multi_ask_json(const struct WriteAsk *a);                        /* the members after `targets`, with a comma first. malloc */
void multi_end_text(const struct WriteAsk *a, int good, char *out, size_t cap);

#endif
