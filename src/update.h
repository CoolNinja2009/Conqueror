/* update.h: new versions of Conqueror from the releases of its GitHub repository (docs/plans/m30-fast-start.md, section 4).
 *
 * One worker asks for the list of releases, finds the newest one for this copy, and can get its setup program. It keeps the file only
 * when its SHA-256 is in the list SHA256SUMS of the same release. All addresses must start with the address of that repository.
 * It sends no data about the user: only the version in the User-Agent.
 *
 * A test release (1.1.0-beta) is offered only to a copy that is a test release too. */
#ifndef CONQUEROR_UPDATE_H
#define CONQUEROR_UPDATE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <wchar.h>

/* ---- the rules (no network, no files) ---- */

typedef struct UpdateRelease {
    char version[48];               /* "1.0.1" */
    char page[300];                 /* the page of the release */
    char setup[400], sums[400];     /* the addresses of the setup program and of SHA256SUMS; "" when the release has none */
    char name[100];                 /* the file name of the setup program */
} UpdateRelease;

/* Less than 0, 0 or more than 0. "1.0.0-beta" < "1.0.0-beta.2" < "1.0.0-rc" < "1.0.0" < "1.0.1". A "v" at the start does not count.
 * A text that is not a version is less than each version. */
int  update_version_cmp(const char *a, const char *b);
bool update_version_ok(const char *v);
/* The newest release after current in the answer of the releases service. root: "https://github.com/<owner>/<name>/". 1: found, 0: current
 * is the newest, -1: not a valid answer. */
int  update_read(const char *json, size_t len, const char *current, const char *root, UpdateRelease *out);
/* The SHA-256 of name in the text of SHA256SUMS. False when the name is not there exactly one time. */
bool update_sum(const char *text, const char *name, uint8_t out[32]);
/* True when the file has this SHA-256. */
bool update_file_ok(const wchar_t *path, const uint8_t sum[32]);
/* Deletes the setup programs in folder, also the parts, without the ones of the version keep ("": all of them). */
void update_tidy(const wchar_t *folder, const char *keep);
/* A complete setup program for a version after current is in folder: a run before this one, or another window, got it. */
bool update_waits(const wchar_t *folder, const char *current);

/* ---- the worker ---- */

typedef enum UpdateState {
    UPDATE_IDLE,                    /* not asked in this run */
    UPDATE_CHECKING,
    UPDATE_CURRENT,                 /* this version is the newest */
    UPDATE_FOUND,                   /* there is a new version, and its file is not here */
    UPDATE_LOADING,
    UPDATE_READY,                   /* the setup program is here and checked */
    UPDATE_NO_ANSWER,               /* no server answered */
    UPDATE_NO_RELEASES,             /* the service gives no releases: a repository without them, or a private one */
    UPDATE_BAD_FILE,                /* the file did not have the right SHA-256; it is gone again */
} UpdateState;

typedef struct UpdateInfo {
    UpdateState state;
    UpdateRelease release;          /* from UPDATE_FOUND */
    uint64_t done, total;           /* UPDATE_LOADING */
    int64_t checked;                /* unix time of the last answer in this run, 0: none */
} UpdateInfo;

typedef struct UpdateConfig {
    const char *repo;               /* "owner/name"; "": no updates */
    const char *current;            /* this version */
    const char *api, *root;         /* NULL: GitHub. A test gives its own server */
    const wchar_t *folder;          /* where the setup program goes; the worker makes it */
    void (*wake)(void);             /* called on the worker after each change */
} UpdateConfig;

void update_init(const UpdateConfig *c);
/* Asks for the newest version, and with load gets its setup program. A call during a run does nothing. */
void update_start(bool load);
void update_get(UpdateInfo *out);
/* Checks the file again and starts it without questions (Windows). relaunch: Conqueror starts again after it. */
bool update_install(bool relaunch);
void update_quit(void);             /* stops the worker */

#endif
