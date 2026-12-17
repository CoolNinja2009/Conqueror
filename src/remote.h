/* remote.h: the client of ConquerorRemote.exe, the Rust process that connects remote locations (SFTP, FTP, WebDAV,
 * S3, SMB). The protocol is in docs/notes/remote-protocol.md. No UI here.
 *
 * The process starts on the first call. The calls block, so call them on a worker thread, never on the UI thread.
 * Calls from many threads run at the same time on one pipe. When the process ends (a crash), each waiting call
 * fails with REMOTE_E_GONE, remote_epoch changes, and the next call starts the process again. A location id from
 * an earlier epoch is not valid: open the location again.
 *
 * The app never parses remote data itself: it receives only listings, data and short messages from the process,
 * and checks each frame's lengths. Strings are UTF-8, and paths in a location are "/" or "/a/b". */
#ifndef CONQUEROR_REMOTE_H
#define CONQUEROR_REMOTE_H

#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>

/* Error codes: the process's (proto.rs E_*), and the client's own from 100. */
enum {
    REMOTE_OK = 0,
    REMOTE_E_PROTOCOL = 1,
    REMOTE_E_NOT_FOUND = 2,
    REMOTE_E_DENIED = 3,
    REMOTE_E_AUTH = 4,
    REMOTE_E_OFFLINE = 5,
    REMOTE_E_UNSUPPORTED = 6,
    REMOTE_E_EXISTS = 7,
    REMOTE_E_CANCELLED = 8,
    REMOTE_E_INTERNAL = 9,
    REMOTE_E_BAD_URL = 10,
    REMOTE_E_NO_LOCATION = 11,
    REMOTE_E_HOST_KEY = 12,
    REMOTE_E_GONE = 100,       /* the process ended or could not start */
    REMOTE_E_NO_MEMORY = 101,
    REMOTE_E_NEEDS_AUTH = 102, /* remote_open: the location asks for a user name and password */
    REMOTE_E_NEEDS_TRUST = 103 /* remote_open: the server's key is not known, or changed */
};

/* What a location supports (proto.rs CAP_*). */
enum {
    REMOTE_CAP_READ = 1,
    REMOTE_CAP_WRITE = 2,
    REMOTE_CAP_MKDIR = 4,
    REMOTE_CAP_DELETE = 8,
    REMOTE_CAP_RENAME = 16,
    REMOTE_CAP_READ_RANGE = 32,
    REMOTE_CAP_MTIME = 64,
    REMOTE_CAP_OFFLINE = 1 << 30
};

enum { REMOTE_FILE = 0, REMOTE_DIR = 1, REMOTE_LINK = 2 };
enum { REMOTE_F_READONLY = 1, REMOTE_F_HIDDEN = 2 };
enum { REMOTE_W_BEGIN = 1, REMOTE_W_END = 2 };

#define REMOTE_CHUNK (1u << 20)

typedef struct RemoteError {
    int code;
    char message[256];
} RemoteError;

typedef struct RemoteEntry {
    char *name;                /* UTF-8, NUL-terminated */
    uint8_t kind;              /* REMOTE_FILE, REMOTE_DIR, REMOTE_LINK */
    uint32_t flags;            /* REMOTE_F_* */
    uint64_t size;
    int64_t mtime_ms;          /* since 1970 (UTC); 0: not known */
} RemoteEntry;

typedef struct RemoteListing {
    RemoteEntry *items;
    int count;
    bool offline;              /* the last listing that the process kept: the location is not reachable */
    char *names;               /* internal: the names' storage */
} RemoteListing;
void remote_listing_free(RemoteListing *l);

typedef struct RemoteOpened {
    uint32_t loc;              /* REMOTE_OK */
    uint32_t caps;
    char home[1024];           /* the folder that the location opens at ("/home/me" on SFTP, else "/") */
    char display[512];         /* REMOTE_OK and REMOTE_E_NEEDS_AUTH: "user@host" */
    char user[256];            /* REMOTE_E_NEEDS_AUTH: the user name to suggest */
    char fingerprint[128];     /* REMOTE_E_NEEDS_TRUST: "SHA256:..." */
    bool changed;              /* REMOTE_E_NEEDS_TRUST: the server had another key before */
} RemoteOpened;

/* Tests: the program to start and a folder that test:// URLs open. NULL: ConquerorRemote.exe beside Conqueror.exe,
 * and no test root. */
void remote_configure(const wchar_t *exe, const wchar_t *test_root);
/* Stops the process (at exit). Waiting calls fail with REMOTE_E_GONE. */
void remote_quit(void);
/* Changes each time the process starts. 0 before the first start. */
uint64_t remote_epoch(void);
/* The process id of the running process, 0 when none runs (tests). */
uint32_t remote_pid(void);

/* Each call returns REMOTE_OK or an error code, and fills err (may be NULL) on an error. */
int remote_open(const char *url, RemoteOpened *out, RemoteError *err);
int remote_close(uint32_t loc);
int remote_list(uint32_t loc, const char *path, RemoteListing *out, RemoteError *err);
int remote_stat(uint32_t loc, const char *path, RemoteEntry *out, char *name, int name_cap, RemoteError *err);
/* Reads len bytes from offset (UINT64_MAX: to the end), in chunks of at most REMOTE_CHUNK bytes. sink returns
 * false to stop; then the call cancels the read and returns REMOTE_E_CANCELLED. */
typedef bool (*RemoteSink)(const void *data, uint32_t n, uint64_t offset, void *user);
int remote_read(uint32_t loc, const char *path, uint64_t offset, uint64_t len, RemoteSink sink, void *user,
                RemoteError *err);
/* Sends one chunk of an upload. The first chunk has REMOTE_W_BEGIN, the last REMOTE_W_END (both for a small file).
 * *size gets the bytes that the process has: when it is not offset + n, send again from *size. After
 * REMOTE_W_END, REMOTE_OK means that the file is at its place with the full size. */
int remote_write(uint32_t loc, const char *path, uint64_t offset, uint8_t flags, const void *data, uint32_t n,
                 uint64_t *size, RemoteError *err);
int remote_mkdir(uint32_t loc, const char *path, RemoteError *err);
int remote_delete(uint32_t loc, const char *path, bool recursive, RemoteError *err);
int remote_rename(uint32_t loc, const char *from, const char *to, RemoteError *err);
/* Credentials go to Credential Manager, in the process. The app does not keep the secret. */
int remote_set_credential(const char *url, const char *user, const char *secret, bool save, RemoteError *err);
int remote_forget_credential(const char *url, RemoteError *err);
int remote_trust_host_key(const char *url, const char *fingerprint, RemoteError *err);

/* A short message for an error code, for the UI when err has no message. */
const char *remote_error_text(int code);

#endif
