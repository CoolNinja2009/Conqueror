/* disks_wmi.h: the requests `pool` and `iscsi` of the session (docs/notes/disks-read-protocol.md). ConquerorAdmin.exe only.
 *
 * disks_wmi.c has the calls of the storage classes of Windows (ROOT\Microsoft\Windows\Storage) and the thread of a request. disks_spaces.c has
 * the rules of the storage pools, disks_iscsi.c the ones of the network disks. Both see Windows only through WdWmi, so a test can be Windows. */
#ifndef CONQUEROR_DISKS_WMI_H
#define CONQUEROR_DISKS_WMI_H

#include "disks_engine.h"

typedef struct WdWmi WdWmi;
struct WdWmi {
    void *self;
    /* All objects of a class: an array of objects with these properties ("A,B") and with "path". A reference is a path too: compare them with
     * wd_wmi_same, because one provider writes "root" and the other one "ROOT". NULL: *err has the reason. The caller frees the array. */
    JsonNode *(*rows)(WdWmi *w, const char *cls, const char *props, uint32_t *err);
    /* A method. path: of an object, or a class for a static method. args: a JSON object; a text in a list of objects is a path. 0 is good, and 4096
     * is a job that goes on. out: NULL, or the values that came back. */
    uint32_t (*call)(WdWmi *w, const char *path, const char *method, const char *args, JsonNode **out);
    /* The service of iSCSI. 0: 1 when it runs. 1: starts it. 2: it also starts with Windows. The result of 1 and 2: 0 or an error of Windows. */
    uint32_t (*service)(WdWmi *w, int want);
};
bool wd_wmi_open(WdWmi *w, WdErr *e);
uint32_t wd_wmi_fits(WdWmi *w, const char *path, const char *method, const char *args);      /* 0: Windows has this method and these values. It calls nothing */
bool wd_wmi_same(const char *a, const char *b);            /* two paths name one object */
bool wd_wmi_linked(const JsonNode *links, const char *key, const JsonNode *objects);      /* each link has its object, so no link is lost in silence */
void wd_wmi_close(WdWmi *w);

/* A request with the name op. False: *e says why, and no answer comes. */
bool wd_wmi_is(const char *op);
void wd_wmi_init(void (*emit)(WdBuf *), bool (*forget)(int));
bool wd_wmi_start(int id, const char *op, const JsonNode *args, WdErr *e);
bool wd_wmi_stop(int id);                                  /* true: it is a request of this file. A call of Windows goes on to its end */
bool wd_wmi_writes(void);                                  /* a change is in work */
void wd_wmi_end(void);

/* ---- storage pools (disks_spaces.c) ---- */

enum { WD_POOL_DISKS = 32 };
typedef enum WdPoolDo { WD_POOL_LIST = 0, WD_POOL_NEW, WD_POOL_SPACE, WD_POOL_ADD, WD_POOL_RETIRE, WD_POOL_REMOVE, WD_POOL_REPAIR, WD_POOL_DROP_SPACE, WD_POOL_DROP } WdPoolDo;
typedef struct WdPool {
    WdPoolDo what;
    bool apply;
    char plan[20];                                         /* apply: of the plan that the user saw */
    char pool[300], space[300], disk[WD_POOL_DISKS][300];  /* the UniqueId of each */
    int n_disks, on;                                       /* on: retire, 0: use it again */
    char name[128], layout[8];                             /* layout: "simple", "mirror", "parity" */
    uint64_t size;                                         /* 0: all that fits */
} WdPool;
bool wd_pool_read(const JsonNode *args, WdPool *p, WdErr *e);
/* disks: what the disk manager knows about the disks now. out: the members of the answer, each after a comma. */
bool wd_pool_work(WdWmi *w, const DiskList *disks, const WdPool *p, WdBuf *out, WdErr *e);

/* ---- network disks (disks_iscsi.c) ---- */

typedef enum WdNetDo { WD_NET_LIST = 0, WD_NET_FIND, WD_NET_FORGET, WD_NET_CONNECT, WD_NET_DISCONNECT } WdNetDo;
typedef struct WdNet {
    WdNetDo what;
    char address[256], target[228], user[224], secret[64];
    int port;
    bool start;                                            /* connect again at each start of Windows */
} WdNet;
bool wd_net_read(const JsonNode *args, WdNet *n, WdErr *e);
bool wd_net_work(WdWmi *w, const DiskList *disks, WdNet *n, WdBuf *out, WdErr *e);

#endif
