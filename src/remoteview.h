/* remoteview.h: remote locations as folders in tabs (rpath.h for the paths, remote.h for the process). Each
 * location is connected once and stays connected while tabs show it. A tab reads a folder of it as an ordinary
 * listing (fs_items), which a worker thread fetches. When the location asks for a password or for trust in its key,
 * the view waits, and the UI asks the user (ui_remote.c). When the process restarts after a crash, each view
 * connects again and keeps its listings on the screen, marked offline, until then. All calls are on the UI thread. */
#ifndef CONQUEROR_REMOTEVIEW_H
#define CONQUEROR_REMOTEVIEW_H

#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>

#include "fs.h"
#include "remote.h"

typedef enum RvState {
    RV_CONNECTING = 0,
    RV_READY,
    RV_ASK_AUTH,              /* waits for a user name and a password (remoteview_sign_in) */
    RV_ASK_TRUST,             /* waits for the user to trust the server's key (remoteview_trust) */
    RV_FAILED                 /* err says why; remoteview_retry connects again */
} RvState;

typedef struct RemoteView {
    char url[1024];           /* the location: "sftp://me@host", "s3://minio:9000/bucket" */
    RvState state;
    uint32_t loc, caps;       /* RV_READY: the process's location id and what it supports (REMOTE_CAP_*) */
    uint64_t epoch;           /* remote_epoch() when it connected */
    char home[1024];          /* where a URL without a folder opens */
    char display[512];
    char user[256];           /* RV_ASK_AUTH: the user name to suggest */
    bool wrong;               /* RV_ASK_AUTH: the last password was refused */
    char fingerprint[128];    /* RV_ASK_TRUST */
    bool changed;             /* RV_ASK_TRUST: the server had another key before (a warning) */
    RemoteError err;          /* RV_FAILED */
    bool offline;             /* the listings come from the cache: the location is not reachable now */
    bool cancelled;           /* the user cancelled the sign-in: no new attempt until remoteview_retry */
    uint64_t gen;             /* changes when the state changes */
} RemoteView;

void remoteview_init(void (*wake)(void));
void remoteview_quit(void);
void remoteview_update(void);                       /* each frame: takes the results of finished workers */

/* The view of a remote path (connects it when open and it is not known), or NULL. */
RemoteView *remoteview_of(const wchar_t *path, bool open);
/* The listing of a remote folder: the last one known, or a loading one while the worker lists it. */
FsListing *remoteview_listing(const wchar_t *path, const FsOptions *o);
/* Changes when the folder's listing or its view's state changes (call each frame while a tab shows it). */
uint64_t remoteview_touch(const wchar_t *path);
/* Lists the folder again (Refresh, or after a change made here). */
void remoteview_refresh(const wchar_t *path);
/* Something in this folder changed (a transfer, a new folder): lists it again when a tab showed it. */
void remoteview_changed(const wchar_t *path);
/* A path for a tab that opens a location without a folder: its home folder ("sftp://me@host" ->
 * "sftp://me@host/home/me"). False until the location is connected. */
bool remoteview_home(const wchar_t *path, wchar_t *out, int cap);

RemoteView *remoteview_asking(void);                /* a view that waits for the user, or NULL */
/* The answer to RV_ASK_AUTH; user NULL: cancel. save: keep the password in Credential Manager. */
void remoteview_sign_in(RemoteView *v, const char *user, const char *secret, bool save);
void remoteview_trust(RemoteView *v, bool trust);   /* the answer to RV_ASK_TRUST */
void remoteview_retry(RemoteView *v);

/* For operations: the connected location of a path and the folder or item in it. False when the location is not
 * ready (connecting, asking, failed or offline). */
bool remoteview_target(const wchar_t *path, uint32_t *loc, uint32_t *caps, char *inner, int inner_cap);
/* A name search below a folder of a connected location (UI thread), as fs_search. The walk lists the folders
 * through the process, breadth first, on the listing's worker. NULL when the location is not connected. */
struct Query;
FsListing *remoteview_search(const wchar_t *path, struct Query *q, const FsOptions *o);

/* The Win32-style error that a folder of a failed view shows (fs_items), for a remote error code. */
uint32_t remoteview_error(int code);

#endif
