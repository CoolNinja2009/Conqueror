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
    REMOTE_E_NEEDS_PASSWORD = 13, /* network: type the password again (remote_net_confirm), then repeat the call */
    REMOTE_E_LOCKED = 14,      /* network: the identity is locked, or there is no setup */
    REMOTE_E_INVALID = 15,     /* network: input that the call can not use; the message says why */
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
/* The phones and other devices that are connected now: one line for each, the address, a tab and the name
 * ("mtp://pixel-7/\tPixel 7\n"). An empty text when there are none. */
int remote_devices(char *out, int cap, RemoteError *err);

/* ---- the Conqueror network (docs/notes/network-protocol.md) ------------------------------------------------------
 * Setup makes an identity key for this Windows user. The process keeps the key sealed with the password (Argon2id)
 * and, when the user selects it, with Windows Hello. Before setup and while the identity is locked, the process
 * does not listen and does not announce. Changes that need the password again return REMOTE_E_NEEDS_PASSWORD. */
enum { REMOTE_VIS_EVERYONE = 0, REMOTE_VIS_CONTACTS = 1, REMOTE_VIS_HIDDEN = 2 };

typedef struct RemoteNetState {
    bool setup;                /* an identity exists */
    bool unlocked;
    bool hello;                /* the identity unlocks with Windows Hello too */
    bool hello_available;      /* Windows Hello is set up on this computer */
    bool listening;
    uint8_t visibility;        /* REMOTE_VIS_* */
    bool private_only;         /* only on networks that Windows calls private */
    char user[160];
    char fingerprint[64];      /* "ABCDE-FGHJK-..." */
    char avatar[16];           /* one emoji (UTF-8) */
    uint32_t color;            /* 0xRRGGBB */
} RemoteNetState;

/* True when this Windows user has a network identity (a file check: it does not start the process). */
bool remote_net_identity_exists(void);
int remote_net_status(RemoteNetState *out, RemoteError *err);
int remote_net_setup(const char *user, const char *password, int visibility, bool private_only, bool hello,
                     RemoteNetState *out, RemoteError *err);
/* password NULL or "": Windows Hello. A wrong password gives REMOTE_E_AUTH. */
int remote_net_unlock(const char *password, RemoteNetState *out, RemoteError *err);
int remote_net_lock(RemoteError *err);
/* Checks the password again; the changes that need it are allowed for 2 minutes. */
int remote_net_confirm(const char *password, RemoteError *err);
int remote_net_set(int visibility, bool private_only, bool hello, RemoteNetState *out, RemoteError *err);
/* Writes a recovery file to path (UTF-8). code gets the recovery code that opens it ("ABCDE-..."). */
int remote_net_recovery(const char *path, char *code, int code_cap, RemoteError *err);
int remote_net_restore(const char *path, const char *code, const char *password, RemoteNetState *out,
                       RemoteError *err);
/* Removes the identity. A new setup makes a new key, and the contacts pair again. */
int remote_net_reset(RemoteError *err);

/* ---- the network runtime: discovery, pairing and quick send ---------------------------------------------------- */
enum {
    REMOTE_EV_PEER = 1,           /* a peer is new or changed: device, name, text (fingerprint), extra (the old
                                     name with REMOTE_PF_NAME_CHANGED), flags, a (color 0xRRGGBB) */
    REMOTE_EV_PEER_GONE = 2,      /* device */
    REMOTE_EV_PAIR_CODE = 3,      /* id, device, name, text (the six digits "123 456"), extra (fingerprint) */
    REMOTE_EV_PAIR_DONE = 4,      /* id, device, name, text (why it failed), REMOTE_PF_OK */
    REMOTE_EV_OFFER = 5,          /* id, device, name, text (the first file name), a (bytes), b (files) */
    REMOTE_EV_PROGRESS = 6,       /* id, name, text (the file), a (bytes done), b (bytes in all) */
    REMOTE_EV_TRANSFER_DONE = 7,  /* id, device, name, text (the folder, or why it failed), REMOTE_PF_OK */
    REMOTE_EV_STATE = 8,          /* the identity or the listener changed: ask remote_net_status again */
    REMOTE_EV_PROGRESS_SYNC = 9,  /* device, name, text (key "name|size"), a (position ms), b (duration ms),
                                     extra (when, Unix ms). The first events have no device: kept records. */
    REMOTE_EV_COMMAND = 10,       /* device, name, text (a command line that the allowlist lets the peer run) */
    REMOTE_EV_GUEST = 11,         /* name (the guest), text (the share): a guest joined with a guest code */
    REMOTE_EV_NOTICE = 12         /* device, name, text (a message about a finished job: plain text, to show only) */
};
enum {
    REMOTE_PF_PAIRED = 1, REMOTE_PF_ONLINE = 2, REMOTE_PF_KEY_CHANGED = 4, REMOTE_PF_NAME_CHANGED = 8,
    REMOTE_PF_MINE = 16,          /* this side started the pairing, or sends */
    REMOTE_PF_OK = 32,
    REMOTE_PF_HOST = 64           /* EV_PEER: this computer joined a share of the peer with a guest code */
};
/* EV_PEER of a paired peer: b = the sync options, extra = "<old name>\t<allowlist>". */
enum { REMOTE_OPT_CLIP = 1, REMOTE_OPT_PROGRESS = 2, REMOTE_OPT_COMMANDS = 4, REMOTE_OPT_NOTICES = 8 };
enum { REMOTE_PERM_NONE = 0, REMOTE_PERM_READ = 1, REMOTE_PERM_WRITE = 2 };
/* The device of LocalSend offers ("Phone (LocalSend, not verified)"). */
#define REMOTE_LOCALSEND_DEVICE "localsend"

typedef struct RemoteNetEvent {
    uint8_t kind;                 /* REMOTE_EV_* */
    uint32_t id;
    char device[40];              /* 32 hex digits */
    char name[160];
    char text[1024];
    char extra[512];
    uint32_t flags;               /* REMOTE_PF_* */
    uint64_t a, b;
} RemoteNetEvent;

/* Calls fn for each event until fn returns false (then it cancels the watch) or the process ends. Blocks: run
 * it on a thread of its own. The first events describe each known peer. */
typedef bool (*RemoteNetEventFn)(const RemoteNetEvent *e, void *user);
int remote_net_watch(RemoteNetEventFn fn, void *user, RemoteError *err);
/* Pairing and forgetting need the password check (REMOTE_E_NEEDS_PASSWORD); a yes to a pairing too. */
int remote_net_pair(const char *device, RemoteError *err);
int remote_net_pair_answer(uint32_t id, bool ok, RemoteError *err);
/* Sends files (UTF-8 paths) to a paired peer; *id gets the transfer id of the events. */
int remote_net_send(const char *device, const char *const *paths, int count, uint32_t *id, RemoteError *err);
int remote_net_offer_answer(uint32_t id, bool ok, RemoteError *err);
int remote_net_forget(const char *device, RemoteError *err);
int remote_net_transfer_cancel(uint32_t id, RemoteError *err);

/* ---- shares, guest codes, sync and streams ------------------------------------------------------------------- */
#define REMOTE_MAX_SHARES 64
typedef struct RemoteShare { char name[80]; char root[1100]; } RemoteShare;
/* who: "dev:<device>" (a paired computer) or "key:<public key>" (a guest). */
typedef struct RemoteGrant { char share[80]; char who[72]; char name[160]; uint8_t perm; } RemoteGrant;
typedef struct RemoteShareList {
    RemoteShare shares[REMOTE_MAX_SHARES];
    int count;
    RemoteGrant *grants;          /* remote_net_shares_free */
    int grant_count;
    bool localsend;               /* the LocalSend compatibility is on */
} RemoteShareList;
int  remote_net_shares(RemoteShareList *out, RemoteError *err);
void remote_net_shares_free(RemoteShareList *l);
/* These three need the password check (REMOTE_E_NEEDS_PASSWORD). root: a folder or a remote URL; "" removes. */
int remote_net_share_set(const char *name, const char *root, RemoteError *err);
int remote_net_share_allow(const char *share, const char *who, const char *name, int perm, RemoteError *err);
/* code gets "123 456 789": one use, 10 minutes. */
int remote_net_guest_code(const char *share, int perm, char *code, int cap, RemoteError *err);
/* Joins a share of a computer on the network with its guest code; name gets the computer's name. */
int remote_net_guest_join(const char *device, const char *code, char *name, int cap, RemoteError *err);
/* REMOTE_OPT_*; allow: command names separated by spaces. More commands need the password check. */
int remote_net_sync_set(const char *device, uint32_t opts, const char *allow, RemoteError *err);
int remote_net_progress_put(const char *key, uint64_t pos_ms, uint64_t dur_ms, uint64_t at_ms, RemoteError *err);
/* Runs a command line on a paired computer: OK when its allowlist took it. Blocks until the answer. */
int remote_net_command(const char *device, const char *line, RemoteError *err);
/* Sends a message about a finished job (one line, 500 bytes or less) to each online paired computer with REMOTE_OPT_NOTICES.
 * OK at once: it does not tell if a computer took it. */
int remote_net_notice(const char *text, RemoteError *err);
/* url gets an http://127.0.0.1 address of a file of a peer's share (path "/Share/a/b.mkv"), for a player. */
int remote_net_stream(const char *device, const char *path, char *url, int cap, RemoteError *err);
/* Adds a computer by its address (Tailscale, ZeroTier); name gets its name. */
int remote_net_add_address(const char *address, char *name, int cap, RemoteError *err);
int remote_net_localsend(bool on, RemoteError *err);

/* Start over the network (docs/notes/netboot-protocol.md). op: 0 adapters, 1 start (a address, b rescue image, c disk image
 * or ""), 2 status, 3 code (a), 4 stop. out gets the text of the answer. */
int remote_netboot(int op, const char *a, const char *b, const char *c, char *out, int cap, RemoteError *err);

/* ---- downloads (docs/plans/m12-downloads.md) ----------------------------------------------------------------------
 * The process runs aria2 and yt-dlp, checks each link, scans pages for links and writes Mark-of-the-Web. */
enum {
    REMOTE_DL_CHECKING = 0, REMOTE_DL_QUEUED = 1, REMOTE_DL_ACTIVE = 2, REMOTE_DL_PAUSED = 3, REMOTE_DL_SEEDING = 4,
    REMOTE_DL_FINISHED = 5, REMOTE_DL_FAILED = 6, REMOTE_DL_SCHEDULED = 7, REMOTE_DL_CHOOSE = 8,
    REMOTE_DL_REMOVED = 255
};
enum { REMOTE_DLK_UNKNOWN = 0, REMOTE_DLK_FILE = 1, REMOTE_DLK_TORRENT = 2, REMOTE_DLK_VIDEO = 3, REMOTE_DLK_PAGE = 4 };
enum {
    REMOTE_DLF_AUDIO = 1,               /* yt-dlp keeps the sound only */
    REMOTE_DLF_PAUSED = 2,              /* remote_dl_add: add it paused */
    REMOTE_DLF_JUST_FINISHED = 256,     /* this event ends the download: run the rules and the send */
    REMOTE_DLF_NO_MARK = 512,           /* the disk did not take Mark-of-the-Web */
    REMOTE_DLF_PICK = 1024              /* a torrent that waits until the user selects its files */
};
/* The flags of the event with id 0: the tools that the process found. */
enum { REMOTE_DLT_ARIA2 = 1, REMOTE_DLT_YTDLP = 2, REMOTE_DLT_FFMPEG = 4 };
enum {
    REMOTE_DLO_PAUSE = 1, REMOTE_DLO_RESUME = 2, REMOTE_DLO_REMOVE = 3, REMOTE_DLO_TOP = 4, REMOTE_DLO_UP = 5,
    REMOTE_DLO_DOWN = 6, REMOTE_DLO_BOTTOM = 7, REMOTE_DLO_LIMIT = 8, REMOTE_DLO_RETRY = 9, REMOTE_DLO_START_NOW = 10,
    REMOTE_DLO_CLEAR = 11, REMOTE_DLO_SCHEDULE = 12,
    REMOTE_DLO_REMOVE_FILES = 13,       /* remove a download that is not complete, and delete its partial files */
    REMOTE_DLO_STOP_SEEDING = 14
};
enum { REMOTE_DLD_FILES = 1, REMOTE_DLD_PEERS = 2, REMOTE_DLD_TRACKERS = 3, REMOTE_DLD_LINKS = 4, REMOTE_DLD_LOG = 5 };

/* One download (or, with id 0, all downloads: down and up are the speeds of all, done and total the download and
 * upload limits, peers the number of active downloads, flags REMOTE_DLT_*, error a problem of aria2). */
typedef struct RemoteDlEvent {
    uint32_t id;
    uint8_t state, kind;                /* REMOTE_DL_*, REMOTE_DLK_* */
    uint32_t flags;                     /* REMOTE_DLF_* */
    char name[512];
    char folder[4096];
    char url[8200];                     /* the process takes links of 8,192 bytes */
    char error[512];
    char path[4096];                    /* the finished file, or the folder of a torrent with many files */
    char send_to[40];                   /* the device that gets the files at the end, or "" */
    uint64_t done, total, down, up;     /* bytes, bytes/s */
    uint32_t peers, seeds;
    uint64_t added, start_at, limit;    /* Unix ms, Unix ms (0 now), bytes/s (0 none) */
    uint32_t position;
} RemoteDlEvent;

/* True when a download waits to continue (the file "active" in the download folder; it does not start the
 * process). Conqueror starts the downloads at the start when it is true. */
bool remote_dl_pending(void);
/* A new download. folder: an existing folder (UTF-8). send_to: a device or "". start_at: Unix ms or 0. limit:
 * bytes/s or 0. referrer: the page of the link or "". options: as in
 * remote_dl_options, or NULL. *id gets the download id. */
int remote_dl_add(const char *url, const char *folder, const char *send_to, uint32_t flags, uint64_t start_at,
                  uint64_t limit, const char *referrer, const char *options, uint32_t *id, RemoteError *err);
/* Calls fn for each event until fn returns false or the process ends. Blocks: run it on a thread of its own. The
 * first events are the state of all downloads and each download. */
typedef bool (*RemoteDlEventFn)(const RemoteDlEvent *e, void *user);
int remote_dl_watch(RemoteDlEventFn fn, void *user, RemoteError *err);
/* An operation (REMOTE_DLO_*) on a download, or on all downloads (id 0). */
int remote_dl_ctrl(uint32_t id, int op, uint64_t value, RemoteError *err);
/* Lines with fields separated by tabs (REMOTE_DLD_*). *text: free it. */
int remote_dl_detail(uint32_t id, int what, char **text, RemoteError *err);
/* The limits of all downloads (bytes/s, 0 none), the number of active downloads, and the folder of ffmpeg. */
int remote_dl_set(uint64_t down, uint64_t up, uint32_t active, const char *ffmpeg, const char *options, RemoteError *err);
/* New options of a download: lines key=value (dlopts.h, remote/src/dl/opts.rs). An empty value removes one. */
/* The downloads continue in a process of their own after this one ends. Call it at quit. */
bool remote_dl_keep(void);
int remote_dl_options(uint32_t id, const char *options, RemoteError *err);
/* Downloads the links of a page that the user selected (only links that the page scan found). */
int remote_dl_choose(uint32_t id, const char *const *urls, int count, RemoteError *err);

/* A short message for an error code, for the UI when err has no message. */
const char *remote_error_text(int code);

#endif
