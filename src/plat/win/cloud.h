/* cloud.h: what the users of the Cloud Files API share: instant files (instant.c) and seeds (seed.c). Only these files and
 * cloud.c include it. The facts about the API are in the header of instant.c and in docs/notes/instant-files.md. */
#ifndef CONQUEROR_PLAT_WIN_CLOUD_H
#define CONQUEROR_PLAT_WIN_CLOUD_H

#define NTDDI_VERSION 0x0A00000B   /* cfapi.h needs Windows 10 version 1709 or later */
#include "win.h"

#include <winternl.h>   /* NTSTATUS, for cfapi.h */
#include <cfapi.h>

#ifndef CF_SIZE_OF_OP_PARAM
#define CF_SIZE_OF_OP_PARAM(f) (FIELD_OFFSET(CF_OPERATION_PARAMETERS, f) + RTL_FIELD_SIZE(CF_OPERATION_PARAMETERS, f))
#endif

#define WIN_CLOUD_PATH 32768
#define SHARE_ALL (FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE)
#define NO_BYTES_ATTRS (FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS | FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_OFFLINE)

/* The connection of a root. Each callback starts with cloud_enter and ends with cloud_leave. A fetch that finds leaving set
 * writes the time to fetched and refuses. */
typedef struct CloudLink {
    CF_CONNECTION_KEY key;
    bool connected;
    volatile LONG inside;      /* so many callbacks run */
    volatile LONG leaving;     /* the root disconnects */
    volatile LONG64 fetched;   /* the time of the last fetch while it does */
} CloudLink;

PlatErr  cloud_err(HRESULT hr);
wchar_t *cloud_long_path(const wchar_t *path);                 /* "\\?\C:\x", a new string */
bool     cloud_in_root(const wchar_t *path);                   /* path is a sync root, or it is in one */
bool     cloud_below(const wchar_t *dir);                      /* a cloud folder of another program is at dir or below it */
HRESULT  cloud_connect(CloudLink *l, const wchar_t *root, const CF_CALLBACK_REGISTRATION *cb, void *context);
HRESULT  cloud_disconnect(CloudLink *l);                       /* no callback runs after it */
bool     cloud_enter(CloudLink *l);                            /* false: return at once, without cloud_leave */
void     cloud_leave(CloudLink *l);
/* The answer to a fetch. failed: the range gets an error, and buf is not used. */
HRESULT  cloud_transfer(const CF_CALLBACK_INFO *ci, const void *buf, LONGLONG off, LONGLONG n, bool failed);

#endif
