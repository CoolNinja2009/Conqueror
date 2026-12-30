/* ui_net.c: the Conqueror network in the UI (PRODUCT_SPEC.md, "Conqueror network"). This file has the setup
 * sheet, the unlock sheet, the password check for changes, the network sheet (the identity and who can see it),
 * the recovery file, the restore from a recovery file and the reset. ConquerorRemote.exe keeps the identity; the
 * calls to it block, so each call runs on a thread of its own, and the sheet shows that it waits.
 * Protocol: docs/notes/network-protocol.md. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "remote.h"
#include "ui_net.h"
#include "ui_profiles.h"
#include "ui_commands.h"
#include "db.h"
#include "cmd.h"
#include "player.h"
#include "rpath.h"
#include "plat/plat_paths.h"

typedef enum Job {
    NJ_NONE, NJ_STATUS, NJ_SETUP, NJ_UNLOCK, NJ_LOCK, NJ_CONFIRM, NJ_SET, NJ_RECOVERY, NJ_RESTORE, NJ_RESET,
    NJ_PAIR, NJ_PAIR_ANSWER, NJ_SEND, NJ_OFFER_ANSWER, NJ_FORGET, NJ_CANCEL,
    NJ_SHARES, NJ_SHARE_SET, NJ_SHARE_ALLOW, NJ_GUEST_CODE, NJ_GUEST_JOIN, NJ_SYNC_SET, NJ_PROGRESS, NJ_COMMAND,
    NJ_STREAM, NJ_ADD, NJ_LOCALSEND
} Job;

typedef enum Sheet {
    NS_NONE, NS_SETUP, NS_UNLOCK, NS_CONFIRM, NS_NET, NS_RECOVERY_OFFER, NS_RECOVERY_CODE, NS_RESTORE, NS_RESET,
    NS_PAIR, NS_OFFER, NS_SHARES, NS_SHARE, NS_PEER, NS_JOIN, NS_CODE, NS_ADD
} Sheet;

/* What to do after a password check (NS_CONFIRM). */
typedef enum After { AFTER_NONE, AFTER_SET, AFTER_RECOVERY, AFTER_PAIR, AFTER_PAIR_ANSWER, AFTER_FORGET, AFTER_REDO } After;

#define MAX_PEERS 64
#define MAX_OFFERS 8
#define QUEUE 256

/* A peer from the events: paired, seen on the network, or both. */
typedef struct NetPeer {
    char device[40];
    char name[160];
    char fingerprint[64];
    char old_name[160];        /* REMOTE_PF_NAME_CHANGED: the name at the pairing */
    uint32_t flags;            /* REMOTE_PF_* */
    uint32_t color;
    uint32_t transfer;         /* a transfer with this peer runs: its id, its bytes */
    uint64_t done, total;
    uint32_t opts;             /* REMOTE_OPT_*: what this computer syncs with the peer */
    char allow[512];           /* the commands that the peer can run here */
} NetPeer;

static NetPeer peers[MAX_PEERS];
static int peer_count;

/* The pairing on the screen (NS_PAIR), and the offers that wait for an answer (NS_OFFER shows the first). */
static RemoteNetEvent pairing;
static RemoteNetEvent offers[MAX_OFFERS];
static int offer_count;

/* The watch thread: it reads the events of ConquerorRemote.exe into a queue, and the UI thread takes them. */
static struct {
    PlatLock lock;
    PlatThread *thread;
    bool quit, ended;
    RemoteNetEvent q[QUEUE];
    int head, count;
} W;

/* The running call. The thread writes the result fields and then sets done under the lock. */
static struct {
    PlatLock lock;
    PlatThread *thread;
    Job kind;
    bool done;
    /* input */
    char user[160], pw[256], path[1024], code_in[64];
    int vis;
    bool po, hello;
    char device[40];
    uint32_t tid;
    bool ok;
    char **paths;              /* NJ_SEND: UTF-8 paths, freed by the thread */
    int path_count;
    /* the shares, the sync, commands and streams: set only while no call runs */
    char share[80], root[1100], who[72], name[160], allow[512], line[2048], key[600];
    int perm;
    uint32_t opts;
    uint64_t pos, dur, at;
    int player;
    /* output */
    int rc;
    RemoteError err;
    RemoteNetState st;
    char code[64];
    char text[1200];           /* NET_TEXT: a guest code, a name, a stream URL */
} J;

/* The shares of this computer (NJ_SHARES): the thread fills job_shares, and the UI thread takes it. */
static RemoteShareList job_shares, shares_l;
static bool shares_have;

/* The changes of the share sheet, one call each, in order (NJ_SHARE_SET and NJ_SHARE_ALLOW). */
typedef struct NetOp { Job kind; char share[80], root[1100], who[72], name[160]; int perm; } NetOp;
static NetOp ops[MAX_PEERS + 8];
static int op_count, op_at;

/* Watch progress from peers (REMOTE_EV_PROGRESS_SYNC), and the videos that played here (their progress goes to
   the peers with progress sync on). */
#define SYNC_KEYS 512
static struct { char key[300]; uint64_t pos, dur, at; } synced[SYNC_KEYS];
static int synced_count;
#define PLAYED 8
static struct { WatchKey k; int64_t sent_at; } played[PLAYED];
static int played_count;
static uint64_t played_rev;

static struct {
    bool exists;               /* the identity file exists (known at start without the process) */
    bool have;                 /* st is from the process */
    RemoteNetState st;
    Sheet sheet;
    After after;
    bool open_when_known;      /* :net before the state was known */
    bool unlock_at_start;      /* the answer of the status call of the start opens the unlock sheet */
    bool busy;
    bool focus;
    bool escape;
    /* the fields of the sheets */
    char user[160];
    char pw[256], pw2[256];
    char code[64];
    char path[1024];
    int vis;
    bool po, hello;
    bool understood;           /* reset: the check box */
    bool ask_at_start;         /* the unlock sheet opens when Conqueror starts (the setting ASK_KEY) */
    char error[256];
    char shown_code[64];       /* the recovery code on the screen */
    char shown_path[1024];
    Sheet back;                /* the sheet under NS_CONFIRM */
    char dev[40];              /* the device, the id and the answer of the step after the password check */
    uint32_t pid;
    bool pok;
    Job redo;                  /* AFTER_REDO: the call to run again after the password check */
    /* the share sheet: -1 for a new share */
    int share_i;
    char sh_name[80], sh_root[1100];
    /* The paired peers of the share sheet, by device id (peers[] changes when a computer leaves). */
    struct { char device[40], name[160]; uint32_t color; int perm; } rows[MAX_PEERS];
    int row_count;
    bool guest_write;
    /* the computer sheet (N.dev) */
    bool p_clip, p_prog, p_cmd, p_note;
    char p_allow[512];
    char join_dev[40];
    char address[256];
} N;

#define ASK_KEY "net.ask_unlock_at_start"

static void wipe_secrets(void) {
    plat_secure_zero(N.pw, sizeof N.pw);
    plat_secure_zero(N.pw2, sizeof N.pw2);
    plat_secure_zero(N.code, sizeof N.code);
}

/* ---- calls on a thread ------------------------------------------------------------------------------------------- */

static unsigned job_main(void *arg) {
    (void)arg;
    RemoteError err = { 0 };
    RemoteNetState st = { 0 };
    char code[64] = "";
    static char text[1200];
    text[0] = 0;
    int rc;
    switch (J.kind) {
    case NJ_SHARES: rc = remote_net_shares(&job_shares, &err); break;
    case NJ_SHARE_SET: rc = remote_net_share_set(J.share, J.root, &err); break;
    case NJ_SHARE_ALLOW: rc = remote_net_share_allow(J.share, J.who, J.name, J.perm, &err); break;
    case NJ_GUEST_CODE: rc = remote_net_guest_code(J.share, J.perm, text, sizeof text, &err); break;
    case NJ_GUEST_JOIN: rc = remote_net_guest_join(J.device, J.code_in, text, sizeof text, &err); break;
    case NJ_SYNC_SET: rc = remote_net_sync_set(J.device, J.opts, J.allow, &err); break;
    case NJ_PROGRESS: rc = remote_net_progress_put(J.key, J.pos, J.dur, J.at, &err); break;
    case NJ_COMMAND: rc = remote_net_command(J.device, J.line, &err); break;
    case NJ_STREAM: rc = remote_net_stream(J.device, J.root, text, sizeof text, &err); break;
    case NJ_ADD: rc = remote_net_add_address(J.line, text, sizeof text, &err); break;
    case NJ_LOCALSEND: rc = remote_net_localsend(J.ok, &err); break;
    case NJ_STATUS: rc = remote_net_status(&st, &err); break;
    case NJ_SETUP: rc = remote_net_setup(J.user, J.pw, J.vis, J.po, J.hello, &st, &err); break;
    case NJ_UNLOCK: rc = remote_net_unlock(J.pw, &st, &err); break;
    case NJ_LOCK: rc = remote_net_lock(&err); if (rc == REMOTE_OK) rc = remote_net_status(&st, &err); break;
    case NJ_CONFIRM: rc = remote_net_confirm(J.pw, &err); break;
    case NJ_SET: rc = remote_net_set(J.vis, J.po, J.hello, &st, &err); break;
    case NJ_RECOVERY: rc = remote_net_recovery(J.path, code, sizeof code, &err); break;
    case NJ_RESTORE: rc = remote_net_restore(J.path, J.code_in, J.pw, &st, &err); break;
    case NJ_RESET: rc = remote_net_reset(&err); if (rc == REMOTE_OK) rc = remote_net_status(&st, &err); break;
    case NJ_PAIR: rc = remote_net_pair(J.device, &err); break;
    case NJ_PAIR_ANSWER: rc = remote_net_pair_answer(J.tid, J.ok, &err); break;
    case NJ_OFFER_ANSWER: rc = remote_net_offer_answer(J.tid, J.ok, &err); break;
    case NJ_FORGET: rc = remote_net_forget(J.device, &err); break;
    case NJ_CANCEL: rc = remote_net_transfer_cancel(J.tid, &err); break;
    case NJ_SEND: {
        uint32_t id = 0;
        rc = remote_net_send(J.device, (const char *const *)J.paths, J.path_count, &id, &err);
        for (int i = 0; i < J.path_count; i++) free(J.paths[i]);
        free(J.paths);
        J.paths = NULL;
        J.path_count = 0;
        st.color = id;   /* the transfer id travels in an unused field */
        break;
    }
    default: rc = REMOTE_E_PROTOCOL; break;
    }
    plat_secure_zero(J.pw, sizeof J.pw);
    plat_secure_zero(J.code_in, sizeof J.code_in);
    plat_lock(&J.lock);
    J.rc = rc;
    J.err = err;
    J.st = st;
    memcpy(J.code, code, sizeof code);
    memcpy(J.text, text, sizeof J.text);
    plat_secure_zero(text, sizeof text);
    J.done = true;
    plat_unlock(&J.lock);
    app_wake();
    return 0;
}

/* Starts a call with the fields of N. False when a call runs. */
static bool start(Job kind) {
    if (J.thread) return false;
    J.kind = kind;
    J.done = false;
    snprintf(J.user, sizeof J.user, "%s", N.user);
    snprintf(J.pw, sizeof J.pw, "%s", N.pw);
    snprintf(J.path, sizeof J.path, "%s", N.path);
    snprintf(J.code_in, sizeof J.code_in, "%s", N.code);
    J.vis = N.vis;
    J.po = N.po;
    J.hello = N.hello;
    snprintf(J.device, sizeof J.device, "%s", N.dev);
    J.tid = N.pid;
    J.ok = N.pok;
    J.thread = plat_thread_start(job_main, NULL);
    if (!J.thread) { app_toast("Couldn't start the network call."); return false; }
    N.busy = true;
    N.error[0] = 0;
    return true;
}

/* A call from a command or a download, for one computer. N.dev keeps the computer of the sheet that is open. */
static bool start_for(Job kind, const char *device) {
    char keep[sizeof N.dev];
    memcpy(keep, N.dev, sizeof keep);
    snprintf(N.dev, sizeof N.dev, "%s", device);
    bool ok = start(kind);
    memcpy(N.dev, keep, sizeof keep);
    return ok;
}

bool ui_net_busy(void) { return J.thread != NULL; }

/* The messages about finished jobs have their own thread: a job can end while a call of a sheet runs. */
#define NOTICES 4
static struct {
    PlatThread *thread;
    PlatAtomic done;
    char text[NOTICES][501];      /* text[0] is the one that the thread sends */
    int count;
} O;

static unsigned notice_main(void *arg) {
    (void)arg;
    RemoteError err;
    remote_net_notice(O.text[0], &err);      /* no message on an error: the job itself already told its result */
    plat_atomic_set(&O.done, 1);
    app_wake();
    return 0;
}
static void notice_step(void) {
    if (O.thread) {
        if (!plat_atomic_get(&O.done)) return;
        plat_thread_join(O.thread, PLAT_FOREVER);
        plat_thread_free(O.thread);
        O.thread = NULL;
        memmove(O.text[0], O.text[1], sizeof O.text[0] * (NOTICES - 1));
        O.count--;
    }
    if (O.count <= 0) return;
    plat_atomic_set(&O.done, 0);
    O.thread = plat_thread_start(notice_main, NULL);
    if (!O.thread) O.count = 0;
}

static void open_share(int i);
static void open_peer_settings(const NetPeer *p);

/* Starts the share call at op_at. */
static void run_op(void) {
    if (op_at >= op_count || J.thread) return;
    const NetOp *o = &ops[op_at];
    snprintf(J.share, sizeof J.share, "%s", o->share);
    snprintf(J.root, sizeof J.root, "%s", o->root);
    snprintf(J.who, sizeof J.who, "%s", o->who);
    snprintf(J.name, sizeof J.name, "%s", o->name);
    J.perm = o->perm;
    start(o->kind);
}

/* ---- the recovery file ------------------------------------------------------------------------------------------- */

/* A new file name in Documents: "Conqueror recovery.cnrec", or "Conqueror recovery (2).cnrec" when it exists. */
static bool recovery_path(char *out, int cap) {
    wchar_t *docs = plat_known_folder(PLAT_FOLDER_DOCUMENTS, 0);
    if (!docs) return false;
    wchar_t path[PLAT_PATH_MAX];
    bool ok = false;
    for (int i = 1; i < 100 && !ok; i++) {
        if (i == 1) swprintf(path, PLAT_PATH_MAX, L"%ls" PLAT_SEPW L"Conqueror recovery.cnrec", docs);
        else swprintf(path, PLAT_PATH_MAX, L"%ls" PLAT_SEPW L"Conqueror recovery (%d).cnrec", docs, i);
        ok = plat_attrs(path) == PLAT_ATTR_INVALID;
    }
    free(docs);
    if (ok) u8_from_w(out, cap, path, -1);
    return ok;
}

/* The newest recovery file in Documents, for the restore sheet. */
static void recovery_guess(char *out, int cap) {
    out[0] = 0;
    wchar_t *docs = plat_known_folder(PLAT_FOLDER_DOCUMENTS, 0);
    if (!docs) return;
    wchar_t path[PLAT_PATH_MAX], last[PLAT_PATH_MAX] = L"";
    for (int i = 1; i < 100; i++) {
        if (i == 1) swprintf(path, PLAT_PATH_MAX, L"%ls" PLAT_SEPW L"Conqueror recovery.cnrec", docs);
        else swprintf(path, PLAT_PATH_MAX, L"%ls" PLAT_SEPW L"Conqueror recovery (%d).cnrec", docs, i);
        if (plat_attrs(path) == PLAT_ATTR_INVALID) break;
        wcscpy(last, path);
    }
    free(docs);
    if (last[0]) u8_from_w(out, cap, last, -1);
}

static void start_recovery(void) {
    if (!recovery_path(N.path, sizeof N.path)) { app_toast("Couldn't find the Documents folder."); return; }
    start(NJ_RECOVERY);
}

/* ---- results ----------------------------------------------------------------------------------------------------- */

static void open_sheet(Sheet s) {
    if (s != N.sheet) N.error[0] = 0;
    N.sheet = s;
    N.focus = true;
}

/* Opens the sheet that fits the state: setup, unlock or the network sheet. */
static void open_for_state(void) {
    wipe_secrets();
    if (!N.st.setup) {
        N.vis = REMOTE_VIS_EVERYONE;
        N.po = true;
        N.hello = N.st.hello_available;
        N.user[0] = 0;
        open_sheet(NS_SETUP);
    } else if (!N.st.unlocked) {
        open_sheet(NS_UNLOCK);
    } else {
        N.vis = N.st.visibility;
        N.po = N.st.private_only;
        N.hello = N.st.hello;
        open_sheet(NS_NET);
    }
}

static void set_state(const RemoteNetState *st) {
    N.st = *st;
    N.have = true;
    N.exists = st->setup;
    if (!st->unlocked) { peer_count = 0; offer_count = 0; }
}

static void finish(void) {
    plat_lock(&J.lock);
    bool done = J.done;
    plat_unlock(&J.lock);
    if (!J.thread || !done) return;
    plat_thread_join(J.thread, PLAT_FOREVER);
    plat_thread_free(J.thread);
    J.thread = NULL;
    N.busy = false;
    Job kind = J.kind;
    int rc = J.rc;
    const char *msg = J.err.message[0] ? J.err.message : remote_error_text(rc);
    if (rc == REMOTE_OK && J.st.fingerprint[0] && kind != NJ_SEND) set_state(&J.st);
    else if (rc == REMOTE_OK && (kind == NJ_LOCK || kind == NJ_RESET || kind == NJ_STATUS)) set_state(&J.st);

    /* A change that needs the password again: ask, then run the change again. */
    if (rc == REMOTE_E_NEEDS_PASSWORD &&
        (kind == NJ_SET || kind == NJ_RECOVERY || kind == NJ_PAIR || kind == NJ_PAIR_ANSWER || kind == NJ_FORGET ||
         kind == NJ_SHARE_SET || kind == NJ_SHARE_ALLOW || kind == NJ_GUEST_CODE || kind == NJ_SYNC_SET)) {
        N.after = kind == NJ_SET ? AFTER_SET : kind == NJ_RECOVERY ? AFTER_RECOVERY : kind == NJ_PAIR ? AFTER_PAIR
                : kind == NJ_PAIR_ANSWER ? AFTER_PAIR_ANSWER : kind == NJ_FORGET ? AFTER_FORGET : AFTER_REDO;
        N.redo = kind;
        N.back = N.sheet == NS_CONFIRM ? N.back : N.sheet;
        plat_secure_zero(N.pw, sizeof N.pw);
        open_sheet(NS_CONFIRM);
        return;
    }
    switch (kind) {
    case NJ_STATUS:
        if (rc != REMOTE_OK) { if (N.open_when_known) app_toast("%s", msg); N.open_when_known = false; break; }
        if (N.open_when_known) { N.open_when_known = false; open_for_state(); }
        else if (N.unlock_at_start && N.st.setup && !N.st.unlocked && N.sheet == NS_NONE) {
            /* The start of the app: the identity unlocks with Windows Hello or with the password. */
            open_for_state();
            if (N.st.hello) start(NJ_UNLOCK);   /* N.pw is empty: Windows Hello */
        }
        N.unlock_at_start = false;   /* a later status (after a lock) asks for nothing */
        break;
    case NJ_SETUP:
        if (rc != REMOTE_OK) { snprintf(N.error, sizeof N.error, "%s", msg); break; }
        wipe_secrets();
        if (N.hello && !N.st.hello) app_toast("Couldn't turn on " W_HELLO ". Unlock the network with your password.");
        open_sheet(NS_RECOVERY_OFFER);
        break;
    case NJ_UNLOCK:
        if (rc != REMOTE_OK) {
            /* A cancelled Hello prompt is not an error: the sheet stays for the password. */
            if (rc != REMOTE_E_CANCELLED) snprintf(N.error, sizeof N.error, "%s", msg);
            N.focus = true;
            break;
        }
        wipe_secrets();
        N.sheet = NS_NONE;
        app_toast("The Conqueror network is unlocked.");
        break;
    case NJ_LOCK:
        N.sheet = NS_NONE;
        app_toast(rc == REMOTE_OK ? "The Conqueror network is locked." : "%s", msg);
        break;
    case NJ_CONFIRM:
        if (rc != REMOTE_OK) { snprintf(N.error, sizeof N.error, "%s", msg); N.focus = true; break; }
        plat_secure_zero(N.pw, sizeof N.pw);
        N.sheet = N.back;
        if (N.after == AFTER_SET) start(NJ_SET);
        else if (N.after == AFTER_RECOVERY) start_recovery();
        else if (N.after == AFTER_PAIR) start(NJ_PAIR);
        else if (N.after == AFTER_PAIR_ANSWER) start(NJ_PAIR_ANSWER);
        else if (N.after == AFTER_FORGET) start(NJ_FORGET);
        else if (N.after == AFTER_REDO) start(N.redo);   /* the J fields of the call are as before */
        N.after = AFTER_NONE;
        break;
    case NJ_SET:
        if (rc != REMOTE_OK) { snprintf(N.error, sizeof N.error, "%s", msg); break; }
        N.vis = N.st.visibility;
        N.po = N.st.private_only;
        N.hello = N.st.hello;
        app_toast("Network settings saved.");
        break;
    case NJ_RECOVERY:
        if (rc != REMOTE_OK) { app_toast("Couldn't save the recovery file. %s", msg); break; }
        snprintf(N.shown_code, sizeof N.shown_code, "%s", J.code);
        snprintf(N.shown_path, sizeof N.shown_path, "%s", J.path);
        plat_secure_zero(J.code, sizeof J.code);
        open_sheet(NS_RECOVERY_CODE);
        break;
    case NJ_RESTORE:
        if (rc != REMOTE_OK) { snprintf(N.error, sizeof N.error, "%s", msg); break; }
        wipe_secrets();
        N.sheet = NS_NONE;
        app_toast("Network identity restored. Your contacts still know you.");
        break;
    case NJ_RESET:
        N.sheet = NS_NONE;
        if (rc != REMOTE_OK) app_toast("%s", msg);
        else app_toast("Network identity removed. Set up the network again to use it.");
        break;
    case NJ_PAIR:
        if (rc != REMOTE_OK) app_toast("Couldn't pair. %s", msg);
        else app_toast("Connecting\xE2\x80\xA6 Compare the numbers on both screens.");
        break;
    case NJ_PAIR_ANSWER:
        if (rc != REMOTE_OK) { app_toast("%s", msg); N.sheet = NS_NONE; }
        break;
    case NJ_OFFER_ANSWER:
        if (rc != REMOTE_OK) app_toast("%s", msg);
        break;
    case NJ_FORGET:
        if (rc != REMOTE_OK) app_toast("Couldn't forget the computer. %s", msg);
        else app_toast("The computer is no longer a contact.");
        break;
    case NJ_SHARES:
        if (rc != REMOTE_OK) { snprintf(N.error, sizeof N.error, "%s", msg); break; }
        remote_net_shares_free(&shares_l);
        shares_l = job_shares;
        memset(&job_shares, 0, sizeof job_shares);
        shares_have = true;
        break;
    case NJ_SHARE_SET: case NJ_SHARE_ALLOW:
        if (rc != REMOTE_OK) { snprintf(N.error, sizeof N.error, "%s", msg); op_count = 0; start(NJ_SHARES); break; }
        if (++op_at < op_count) run_op();
        else {
            bool removed = op_count == 1 && ops[0].kind == NJ_SHARE_SET && !ops[0].root[0];
            op_count = 0;
            if (N.sheet == NS_SHARE) N.sheet = NS_SHARES;
            app_toast(removed ? "The folder is no longer shared." : "Share saved.");
            start(NJ_SHARES);
        }
        break;
    case NJ_GUEST_CODE:
        if (rc != REMOTE_OK) { snprintf(N.error, sizeof N.error, "%s", msg); break; }
        snprintf(N.shown_code, sizeof N.shown_code, "%s", J.text);
        snprintf(N.shown_path, sizeof N.shown_path, "%s", J.share);
        open_sheet(NS_CODE);
        break;
    case NJ_GUEST_JOIN:
        if (rc != REMOTE_OK) { snprintf(N.error, sizeof N.error, "%s", msg); N.focus = true; break; }
        wipe_secrets();
        N.sheet = NS_NONE;
        app_toast("You joined a share from %s. Select %s in the sidebar to open it.", J.text, J.text);
        break;
    case NJ_SYNC_SET:
        if (rc != REMOTE_OK) { snprintf(N.error, sizeof N.error, "%s", msg); break; }
        if (N.sheet == NS_PEER) N.sheet = NS_NET;
        app_toast("Computer settings saved.");
        break;
    case NJ_PROGRESS: break;   /* the next change tries again */
    case NJ_COMMAND:
        if (rc != REMOTE_OK) app_toast("The command didn't run. %s", msg);
        else app_toast("%s received the command.", ui_net_peer_name(J.device));
        break;
    case NJ_STREAM:
        if (rc != REMOTE_OK) { app_toast("Couldn't play the video. %s", msg); break; }
        {
            static wchar_t url[1200];
            w_from_u8(url, countof(url), J.text, -1);
            PlayerResult pr = player_play(url, 0, (PlayerKind)J.player);
            if (pr == PLAYER_MISSING) app_toast("Install " W_PLAYERS " to play a video from another computer.");
            else if (pr != PLAYER_STARTED) app_toast("The player couldn't start.");
        }
        break;
    case NJ_ADD:
        if (rc != REMOTE_OK) { snprintf(N.error, sizeof N.error, "%s", msg); N.focus = true; break; }
        N.sheet = NS_NONE;
        app_toast("Added %s to the list of computers. Pair with %s to send files.", J.text, J.text);
        break;
    case NJ_LOCALSEND:
        if (rc != REMOTE_OK) app_toast("%s", msg);
        else shares_l.localsend = J.ok;
        break;
    case NJ_SEND:
        if (rc != REMOTE_OK) app_toast("Couldn't send. %s", msg);
        else {
            for (int i = 0; i < peer_count; i++)
                if (!strcmp(peers[i].device, J.device)) {
                    peers[i].transfer = J.st.color;
                    peers[i].done = peers[i].total = 0;
                    app_toast("Waiting for %s to accept the files\xE2\x80\xA6", peers[i].name);
                }
        }
        break;
    default: break;
    }
}

/* ---- events ------------------------------------------------------------------------------------------------------ */

static bool on_event(const RemoteNetEvent *e, void *user) {
    (void)user;
    plat_lock(&W.lock);
    if (W.count == QUEUE) { W.head = (W.head + 1) % QUEUE; W.count--; }   /* the oldest goes */
    W.q[(W.head + W.count) % QUEUE] = *e;
    W.count++;
    bool go = !W.quit;
    plat_unlock(&W.lock);
    app_wake();
    return go;
}

static unsigned watch_main(void *arg) {
    (void)arg;
    RemoteError err;
    remote_net_watch(on_event, NULL, &err);
    plat_lock(&W.lock);
    W.ended = true;
    plat_unlock(&W.lock);
    app_wake();
    return 0;
}

static void watch_start(void) {
    if (W.thread) return;
    W.ended = false;
    W.thread = plat_thread_start(watch_main, NULL);
}

static NetPeer *peer_of(const char *device) {
    for (int i = 0; i < peer_count; i++)
        if (!strcmp(peers[i].device, device)) return &peers[i];
    return NULL;
}

static void size_text(uint64_t n, char *out, int cap) {
    if (n < 1024) snprintf(out, (size_t)cap, n == 1 ? "%llu byte" : "%llu bytes", (unsigned long long)n);
    else if (n < (1u << 20)) snprintf(out, (size_t)cap, "%.1f KB", n / 1024.0);
    else if (n < (1ull << 30)) snprintf(out, (size_t)cap, "%.1f MB", n / 1048576.0);
    else snprintf(out, (size_t)cap, "%.2f GB", n / 1073741824.0);
}

static void on_peer(const RemoteNetEvent *e) {
    NetPeer *p = peer_of(e->device);
    if (e->kind == REMOTE_EV_PEER_GONE) {
        if (p) { *p = peers[--peer_count]; }
        return;
    }
    if (!p) {
        if (peer_count == MAX_PEERS) return;
        p = &peers[peer_count++];
        memset(p, 0, sizeof *p);
        snprintf(p->device, sizeof p->device, "%s", e->device);
    }
    snprintf(p->name, sizeof p->name, "%s", e->name);
    snprintf(p->fingerprint, sizeof p->fingerprint, "%s", e->text);
    /* extra: "<the name at the pairing>\t<allowlist>" for a paired peer */
    const char *tab = strchr(e->extra, '\t');
    int old_len = tab ? (int)(tab - e->extra) : (int)strlen(e->extra);
    snprintf(p->old_name, sizeof p->old_name, "%.*s", old_len, e->extra);
    snprintf(p->allow, sizeof p->allow, "%s", tab ? tab + 1 : "");
    p->flags = e->flags;
    p->color = (uint32_t)e->a;
    p->opts = (uint32_t)e->b;
}

/* ---- watch progress, commands and streams ------------------------------------------------------------------- */

/* The key of a video for the progress sync: its file name in lowercase and its size ("film.mkv|734003200"). The
 * same video on two computers has the same key, in any folder. */
static bool progress_key(const WatchKey *k, char *out, int cap) {
    char name[NAME_MAX_U8];
    u8_from_w(name, sizeof name, path_leaf(k->path), -1);
    if (!name[0]) return false;
    for (char *c = name; *c; c++) if (*c >= 'A' && *c <= 'Z') *c = (char)(*c + 32);
    snprintf(out, (size_t)cap, "%s|%llu", name, (unsigned long long)k->size);
    return true;
}

static void on_progress(const RemoteNetEvent *e) {
    int i = 0;
    while (i < synced_count && strcmp(synced[i].key, e->text) != 0) i++;
    if (i == synced_count) {
        if (synced_count < SYNC_KEYS) synced_count++;
        else i = (int)(e->id % SYNC_KEYS);   /* full: one goes */
        snprintf(synced[i].key, sizeof synced[i].key, "%s", e->text);
        synced[i].at = 0;
    }
    uint64_t at = strtoull(e->extra, NULL, 10);
    if (at < synced[i].at) return;
    synced[i].pos = e->a;
    synced[i].dur = e->b;
    synced[i].at = at;
}

static bool any_opt(uint32_t opt) {
    for (int i = 0; i < peer_count; i++)
        if ((peers[i].flags & REMOTE_PF_PAIRED) && (peers[i].opts & opt)) return true;
    return false;
}

void ui_net_progress_play(const WatchKey *k) {
    if (!k || watch_private()) return;
    char key[300];
    if (!progress_key(k, key, sizeof key)) return;
    WatchInfo w;
    bool have = watch_find(k, &w);
    for (int i = 0; i < synced_count; i++) {
        if (strcmp(synced[i].key, key) != 0) continue;
        /* progress from a peer that is newer than the progress here: take it before the player starts */
        if ((!have || w.watched_at < (int64_t)synced[i].at) && synced[i].pos > 0) {
            int64_t session = watch_begin(k, "sync");
            if (session) {
                int64_t dur = synced[i].dur ? (int64_t)synced[i].dur : -1;
                bool ended = dur > 0 && (int64_t)synced[i].pos >= dur;
                watch_checkpoint(session, k, (int64_t)synced[i].pos, dur, ended ? WATCH_ENDED : WATCH_PROGRESS);
            }
        }
        break;
    }
    if (!any_opt(REMOTE_OPT_PROGRESS)) return;
    int at = 0;
    while (at < played_count && wcscmp(played[at].k.path, k->path) != 0) at++;
    if (at == played_count) {
        if (played_count < PLAYED) played_count++;
        else { memmove(&played[0], &played[1], sizeof played[0] * (PLAYED - 1)); at = PLAYED - 1; }
        played[at].k = *k;
        played[at].sent_at = watch_find(k, &w) ? w.watched_at : 0;
    }
}

/* Sends the progress of a video that played here when it changes (one call at a time). */
static void progress_out(void) {
    if (!played_count || J.thread || N.sheet != NS_NONE || !any_opt(REMOTE_OPT_PROGRESS)) return;
    uint64_t rev = watch_revision();
    if (rev == played_rev) return;
    for (int i = 0; i < played_count; i++) {
        WatchInfo w;
        if (!watch_find(&played[i].k, &w) || w.watched_at <= played[i].sent_at) continue;
        if (!progress_key(&played[i].k, J.key, sizeof J.key)) continue;
        played[i].sent_at = w.watched_at;
        J.dur = w.duration_ms > 0 ? (uint64_t)w.duration_ms : 0;
        J.pos = w.completed && J.dur ? J.dur : (uint64_t)(w.position_ms > 0 ? w.position_ms : 0);
        J.at = (uint64_t)w.watched_at;
        start(NJ_PROGRESS);
        return;   /* the next frame looks at the others */
    }
    played_rev = rev;
}

/* A command from a paired computer: ConquerorRemote.exe checked the allowlist. It runs as a rule step does (the
 * unattended mode: no sheet opens, and only commands that rules can run work), and a message shows it. */
static void run_peer_command(const RemoteNetEvent *e) {
    NetPeer *p = peer_of(e->device);
    Tab *t = active_tab();
    if (!p || !(p->flags & REMOTE_PF_PAIRED) || !(p->opts & REMOTE_OPT_COMMANDS) || !t) return;
    if (strpbrk(e->text, ";\r\n{")) { app_toast("%s sent a command that Conqueror doesn't run: \"%s\".", p->name, e->text); return; }
    static CmdParse cp;
    CmdContext ctx;
    ui_cmd_context(t, &ctx);
    if (!cmd_parse(e->text, &ctx, &cp) || cp.peer[0]) { app_toast("%s sent a command that isn't valid. %s", p->name, cp.error); return; }
    /* the allowlist has the name of the command (its first word) */
    bool allowed = false;
    char list[512];
    snprintf(list, sizeof list, "%s", p->allow);
    for (char *w = strtok(list, " "); w && !allowed; w = strtok(NULL, " ")) allowed = !_stricmp(w, cp.def->name);
    if (!allowed) { app_toast("%s can't run :%s on this PC.", p->name, cp.def->name); return; }
    ui_cmd_unattended_begin(OPS_KEEP_BOTH);
    bool ok = ui_cmd_run(cp.def->id, t, cp.argv, cp.argc, NULL, 0);
    char why[200] = "";
    UiNote note = ui_cmd_unattended_last(why, sizeof why);
    ui_cmd_unattended_end();
    if (ok && note != UI_NOTE_REFUSED) app_toast("%s ran \"%s\" on this PC.", p->name, e->text);
    else app_toast("%s couldn't run \"%s\" on this PC. %s", p->name, e->text, why);
}

static void show_next_offer(void) {
    if (offer_count && N.sheet == NS_NONE) open_sheet(NS_OFFER);
}

static bool pairing_held;   /* a pairing request waits for the open sheet to close */

static bool hold_pairing(void) {
    return N.sheet == NS_RECOVERY_CODE || N.sheet == NS_CONFIRM || N.sheet == NS_SETUP || N.sheet == NS_RESTORE ||
           N.sheet == NS_CODE;
}

static void on_event_ui(const RemoteNetEvent *e) {
    NetPeer *p = peer_of(e->device);
    switch (e->kind) {
    case REMOTE_EV_PEER: case REMOTE_EV_PEER_GONE: on_peer(e); break;
    case REMOTE_EV_PAIR_CODE:
        pairing = *e;
        /* A sheet with a secret or a password check stays: the pairing waits until it closes. */
        if (hold_pairing()) pairing_held = true;
        else open_sheet(NS_PAIR);
        break;
    case REMOTE_EV_PAIR_DONE:
        if (N.sheet == NS_PAIR && (pairing.id == e->id || !e->id)) N.sheet = NS_NONE;
        if (pairing_held && (pairing.id == e->id || !e->id)) pairing_held = false;
        if (e->flags & REMOTE_PF_OK) app_toast("%s is now a contact. You can send files to each other.", e->name);
        else app_toast("The pairing didn't finish. %s", e->text);
        show_next_offer();
        break;
    case REMOTE_EV_OFFER:
        if (offer_count < MAX_OFFERS) offers[offer_count++] = *e;
        else if (!J.thread) { N.pid = e->id; N.pok = false; start(NJ_OFFER_ANSWER); }   /* a call runs: the offer waits for its timeout */
        show_next_offer();
        break;
    case REMOTE_EV_PROGRESS:
        if (p) { p->transfer = e->id; p->done = e->a; p->total = e->b; }
        break;
    case REMOTE_EV_TRANSFER_DONE: {
        if (p && p->transfer == e->id) p->transfer = 0;
        /* An offer that the other side stopped before the answer. */
        for (int i = 0; i < offer_count; i++)
            if (offers[i].id == e->id) { offers[i] = offers[--offer_count]; i--; }
        if (N.sheet == NS_OFFER && !offer_count) N.sheet = NS_NONE;
        bool mine = e->flags & REMOTE_PF_MINE, ok = e->flags & REMOTE_PF_OK;
        if (ok && mine) app_toast("%s received the files.", e->name);
        else if (ok) app_toast("You received files from %s. They are in %s.", e->name, e->text);
        else if (mine) app_toast("Couldn't send to %s. %s", e->name, e->text);
        else app_toast("The transfer from %s stopped. %s", e->name, e->text);
        break;
    }
    case REMOTE_EV_STATE:
        if (!J.thread) start(NJ_STATUS);
        break;
    case REMOTE_EV_PROGRESS_SYNC: on_progress(e); break;
    case REMOTE_EV_COMMAND: run_peer_command(e); break;
    case REMOTE_EV_NOTICE: {
        /* Only text to show: it never runs or opens anything. ConquerorRemote.exe checked the switch and the rate. */
        if (!p || !(p->flags & REMOTE_PF_PAIRED) || !(p->opts & REMOTE_OPT_NOTICES)) break;
        /* a toast has a limit: cut between two characters */
        int room = (int)(sizeof app.toast - 1 - strlen(e->name) - 2), n = (int)strlen(e->text);
        if (n > room) for (n = room; n > 0 && ((unsigned char)e->text[n] & 0xC0) == 0x80;) n--;
        app_toast("%s: %.*s", e->name, n, e->text);
        break;
    }
    case REMOTE_EV_GUEST:
        app_toast("%s joined your share \"%s\" with a guest code.", e->name, e->text);
        if ((N.sheet == NS_SHARES || N.sheet == NS_SHARE) && !J.thread) start(NJ_SHARES);
        break;
    default: break;
    }
}

static void events(void) {
    for (;;) {
        RemoteNetEvent e;
        plat_lock(&W.lock);
        bool have = W.count > 0;
        if (have) { e = W.q[W.head]; W.head = (W.head + 1) % QUEUE; W.count--; }
        bool ended = W.ended;
        plat_unlock(&W.lock);
        if (have) { on_event_ui(&e); continue; }
        if (ended && W.thread) {
            /* The process ended (or the app quits): the network is locked now. */
            plat_thread_join(W.thread, PLAT_FOREVER);
            plat_thread_free(W.thread);
            W.thread = NULL;
            W.ended = false;
            peer_count = 0;
            offer_count = 0;
            pairing_held = false;
            if (N.st.unlocked) { N.st.unlocked = false; N.have = false; }
        }
        break;
    }
    if (N.have && N.st.unlocked && !W.thread && !W.quit) watch_start();
}

/* ---- life -------------------------------------------------------------------------------------------------------- */

void ui_net_init(void) {
    plat_lock_init(&J.lock);
    plat_lock_init(&W.lock);
    N.exists = remote_net_identity_exists();
    /* For captures: CONQUEROR_NET_SHEET=setup|unlock|confirm|net|offer|recovery|restore|reset|pair|incoming opens that
       sheet with sample data (only a build with CONQUEROR_DEV_TOOLS has it). In every build, "none" opens no sheet at
       the start. */
#ifdef CONQUEROR_DEV_TOOLS
    const char *sheet = getenv("CONQUEROR_NET_SHEET");
    if (sheet && sheet[0]) {
        static const char *const names[] = { "", "setup", "unlock", "confirm", "net", "offer", "recovery", "restore", "reset",
                                             "pair", "incoming", "shares", "share", "peer", "join", "code", "add" };
        for (int i = 1; i < (int)countof(names); i++)
            if (!strcmp(sheet, names[i])) N.sheet = (Sheet)i;
        N.vis = REMOTE_VIS_EVERYONE;
        N.po = N.hello = true;
        N.ask_at_start = true;
        N.st.hello_available = N.st.hello = true;
        snprintf(N.st.user, sizeof N.st.user, "Ana");
        snprintf(N.st.fingerprint, sizeof N.st.fingerprint, "K7TQ2-9HMXP-4RDV8-ZB3NC-W6YEA-1FGJ5-S0QKT-H2M9V");
        snprintf(N.st.avatar, sizeof N.st.avatar, "\xF0\x9F\xA6\x8A");
        N.st.color = 0x3A8FD0;
        N.st.setup = N.st.unlocked = true;
        snprintf(N.shown_code, sizeof N.shown_code, "M4QZT-8KD2W-RX7HB-3NVPA-YF6JC");
        snprintf(N.shown_path, sizeof N.shown_path, "C:\\Users\\Ana\\Documents\\Conqueror recovery.cnrec");
        N.have = true;
        N.exists = strcmp(sheet, "setup") != 0;
        /* Peers for the sidebar, the network sheet, the pairing and the offer. */
        static const struct { const char *name; uint32_t flags, color; } fake[] = {
            { "Bo", REMOTE_PF_PAIRED | REMOTE_PF_ONLINE, 0xD0603A }, { "Cy", REMOTE_PF_ONLINE, 0x4FA36B },
            { "Dee", REMOTE_PF_PAIRED, 0x8A5BD0 }, { "Ed", REMOTE_PF_PAIRED | REMOTE_PF_ONLINE | REMOTE_PF_KEY_CHANGED, 0xC9A227 } };
        for (int i = 0; i < 4; i++) {
            NetPeer *p = &peers[peer_count++];
            snprintf(p->device, sizeof p->device, "%032d", i);
            snprintf(p->name, sizeof p->name, "%s", fake[i].name);
            snprintf(p->fingerprint, sizeof p->fingerprint, "R2D9K-7QWPA-M3XTB-8HCVN-Y6FJE-4KZQ1-TS0GM-W5PDH");
            p->flags = fake[i].flags;
            p->color = fake[i].color;
        }
        peers[0].transfer = 1; peers[0].done = 42; peers[0].total = 100;
        pairing = (RemoteNetEvent){ .kind = REMOTE_EV_PAIR_CODE, .id = 1 };
        snprintf(pairing.name, sizeof pairing.name, "Cy");
        snprintf(pairing.text, sizeof pairing.text, "482 913");
        snprintf(pairing.extra, sizeof pairing.extra, "R2D9K-7QWPA-M3XTB-8HCVN-Y6FJE-4KZQ1-TS0GM-W5PDH");
        offers[0] = (RemoteNetEvent){ .kind = REMOTE_EV_OFFER, .id = 2, .a = 129000000, .b = 48, .flags = 1 };
        snprintf(offers[0].name, sizeof offers[0].name, "Bo");
        snprintf(offers[0].text, sizeof offers[0].text, "Holiday photos");
        snprintf(offers[0].extra, sizeof offers[0].extra, "folder");
        offer_count = 1;
        /* Shares for the share sheets, and the settings of Bo. */
        shares_have = true;
        shares_l.count = 2;
        snprintf(shares_l.shares[0].name, sizeof shares_l.shares[0].name, "Photos");
        snprintf(shares_l.shares[0].root, sizeof shares_l.shares[0].root, "C:\\Users\\Ana\\Pictures");
        snprintf(shares_l.shares[1].name, sizeof shares_l.shares[1].name, "Server");
        snprintf(shares_l.shares[1].root, sizeof shares_l.shares[1].root, "sftp://ana@nas.local/srv/media");
        static RemoteGrant grants[3];
        grants[0] = (RemoteGrant){ .share = "Photos", .name = "Bo", .perm = REMOTE_PERM_WRITE };
        snprintf(grants[0].who, sizeof grants[0].who, "dev:%s", peers[0].device);
        grants[1] = (RemoteGrant){ .share = "Photos", .who = "key:00", .name = "Fay", .perm = REMOTE_PERM_READ };
        grants[2] = (RemoteGrant){ .share = "Server", .name = "Dee", .perm = REMOTE_PERM_READ };
        snprintf(grants[2].who, sizeof grants[2].who, "dev:%s", peers[2].device);
        shares_l.grants = grants;
        shares_l.grant_count = 3;
        shares_l.localsend = true;
        if (N.sheet == NS_SHARE) { open_share(0); N.sheet = NS_SHARE; }
        if (N.sheet == NS_PEER) {
            peers[0].opts = REMOTE_OPT_CLIP | REMOTE_OPT_PROGRESS | REMOTE_OPT_COMMANDS | REMOTE_OPT_NOTICES;
            snprintf(peers[0].allow, sizeof peers[0].allow, "play fetch");
            open_peer_settings(&peers[0]);
        }
        if (N.sheet == NS_JOIN) { snprintf(N.join_dev, sizeof N.join_dev, "%s", peers[1].device); snprintf(N.code, sizeof N.code, "482 913 027"); }
        if (N.sheet == NS_CODE) { snprintf(N.shown_code, sizeof N.shown_code, "482 913 027"); snprintf(N.shown_path, sizeof N.shown_path, "Photos"); }
        if (N.sheet == NS_ADD) snprintf(N.address, sizeof N.address, "100.64.0.2");
        return;
    }
#endif
    /* With an identity, the network starts with the app: ask the process for the state (it unlocks then). A
       capture run without CONQUEROR_NET_SHEET does not ask. With "Do not ask when Conqueror starts", the process
       does not start: the sidebar shows the network as locked, and :net unlocks it. */
    N.ask_at_start = db_get_bool(ASK_KEY, true);
    if (!ui_profiles_waiting()) ui_net_ask_start();
}

void ui_net_ask_start(void) {
    const char *sheet = getenv("CONQUEROR_NET_SHEET"), *capture = getenv("BARE_CAPTURE");
    if (N.exists && N.ask_at_start && !(capture && capture[0]) && !(sheet && sheet[0])) N.unlock_at_start = start(NJ_STATUS);
}

void ui_net_quit(void) {
    plat_lock(&W.lock);
    W.quit = true;
    plat_unlock(&W.lock);
    if (W.thread) { plat_thread_join(W.thread, PLAT_FOREVER); plat_thread_free(W.thread); W.thread = NULL; }
    if (J.thread) { plat_thread_join(J.thread, PLAT_FOREVER); plat_thread_free(J.thread); J.thread = NULL; }
    if (O.thread) { plat_thread_join(O.thread, PLAT_FOREVER); plat_thread_free(O.thread); O.thread = NULL; }
    O.count = 0;
    wipe_secrets();
    plat_secure_zero(N.shown_code, sizeof N.shown_code);
}

void ui_net_update(void) {
    static Sheet last_sheet;
    finish();
    events();
    if (last_sheet == NS_RECOVERY_CODE && N.sheet != NS_RECOVERY_CODE && N.sheet != NS_CODE)
        plat_secure_zero(N.shown_code, sizeof N.shown_code);
    last_sheet = N.sheet;
    if (pairing_held && !hold_pairing()) { pairing_held = false; open_sheet(NS_PAIR); }
    if (N.have && N.st.unlocked) progress_out();
    notice_step();
}

bool ui_net_sheet_open(void) { return N.sheet != NS_NONE; }

bool ui_net_unlocked(void) { return N.have && N.st.unlocked; }

void ui_net_notice(const char *text) {
    if (!N.have || !N.st.unlocked || !any_opt(REMOTE_OPT_NOTICES) || O.count >= NOTICES) return;
    snprintf(O.text[O.count++], sizeof O.text[0], "%s", text);
    notice_step();
}

void ui_net_open(const char *sub) {
    if (sub && !strcmp(sub, "lock")) {
        if (N.have && N.st.unlocked) start(NJ_LOCK);
        else app_toast("The Conqueror network isn't unlocked.");
        return;
    }
    if (sub && !strcmp(sub, "reset")) { N.understood = false; open_sheet(NS_RESET); return; }
    if (sub && !strcmp(sub, "restore")) {
        wipe_secrets();
        recovery_guess(N.path, sizeof N.path);
        open_sheet(NS_RESTORE);
        return;
    }
    if (sub && !strcmp(sub, "recovery")) {
        if (!N.have || !N.st.unlocked) { app_toast("Unlock the Conqueror network first."); return; }
        start_recovery();
        return;
    }
    if (sub && !strcmp(sub, "share")) {
        if (!N.have || !N.st.unlocked) { app_toast("Unlock the Conqueror network first (:net)."); return; }
        open_share(-1);
        return;
    }
    /* :net, :net setup, :net unlock: the sheet that fits the state, after the state is known. */
    if (J.thread) return;
    N.open_when_known = true;
    start(NJ_STATUS);
}

/* The paired peer that text names: its device id, its name, or the start of its name (one peer only). */
static NetPeer *find_peer(const char *text) {
    NetPeer *hit = NULL, *exact = NULL;
    int hits = 0, exacts = 0;
    size_t n = strlen(text);
    for (int i = 0; i < peer_count; i++) {
        if (!(peers[i].flags & REMOTE_PF_PAIRED)) continue;
        if (!strcmp(peers[i].device, text)) return &peers[i];
        if (!_stricmp(peers[i].name, text)) { exact = &peers[i]; exacts++; }
        else if (n && !_strnicmp(peers[i].name, text, n)) { hit = &peers[i]; hits++; }
    }
    if (exacts) {
        if (exacts > 1) { app_toast("More than one computer has this name. Use the device ID."); return NULL; }
        return exact;
    }
    return hits == 1 ? hit : NULL;
}

const char *ui_net_peer_name(const char *device) {
    for (int i = 0; i < peer_count; i++)
        if (!strcmp(peers[i].device, device)) return peers[i].name;
    return "the other computer";
}

const char *ui_net_peer_device(const char *name) {
    NetPeer *p = find_peer(name);
    return p ? p->device : NULL;
}

bool ui_net_send(const char *peer, const wchar_t *const *paths, int n) {
    if (!N.have || !N.st.unlocked) { app_toast("Unlock the Conqueror network first (:net)."); return false; }
    NetPeer *p = find_peer(peer);
    if (!p) { app_toast("No paired computer has the name \"%s\".", peer); return false; }
    if (p->flags & REMOTE_PF_KEY_CHANGED) {
        app_toast("The key of %s changed. Do not send until you know why. To trust the new key, forget the computer and pair again.", p->name);
        return false;
    }
    if (!(p->flags & REMOTE_PF_ONLINE)) { app_toast("%s isn't on the network.", p->name); return false; }
    if (J.thread) { app_toast("Wait a moment and try again."); return false; }
    char **list = calloc((size_t)n, sizeof *list);
    if (!list) return false;
    for (int i = 0; i < n; i++) {
        list[i] = malloc(PLAT_PATH_MAX * 3);
        if (list[i]) u8_from_w(list[i], PLAT_PATH_MAX * 3, paths[i], -1);
        else { for (int k = 0; k < i; k++) free(list[k]); free(list); return false; }
    }
    J.paths = list;
    J.path_count = n;
    if (!start_for(NJ_SEND, p->device)) {
        for (int i = 0; i < n; i++) free(list[i]);
        free(list);
        J.paths = NULL;
        J.path_count = 0;
        return false;
    }
    return true;
}

/* The sheet of a share: i is its index in shares_l, or -1 for the folder of the active tab. */
static void open_share(int i) {
    N.share_i = i;
    N.guest_write = false;
    memset(N.rows, 0, sizeof N.rows);
    N.row_count = 0;
    for (int p = 0; p < peer_count; p++) {
        if (!(peers[p].flags & REMOTE_PF_PAIRED)) continue;
        int r = N.row_count++;
        snprintf(N.rows[r].device, sizeof N.rows[r].device, "%s", peers[p].device);
        snprintf(N.rows[r].name, sizeof N.rows[r].name, "%s", peers[p].name);
        N.rows[r].color = peers[p].color;
    }
    if (i >= 0) {
        snprintf(N.sh_name, sizeof N.sh_name, "%s", shares_l.shares[i].name);
        snprintf(N.sh_root, sizeof N.sh_root, "%s", shares_l.shares[i].root);
        for (int g = 0; g < shares_l.grant_count; g++) {
            const RemoteGrant *gr = &shares_l.grants[g];
            if (strcmp(gr->share, N.sh_name) != 0 || strncmp(gr->who, "dev:", 4) != 0) continue;
            for (int r = 0; r < N.row_count; r++)
                if (!strcmp(N.rows[r].device, gr->who + 4)) N.rows[r].perm = gr->perm;
        }
    } else {
        Tab *t = active_tab();
        N.sh_name[0] = N.sh_root[0] = 0;
        if (t && t->kind == LOC_DIR && t->path && !t->arc) {
            u8_from_w(N.sh_root, sizeof N.sh_root, t->path, -1);
            u8_from_w(N.sh_name, sizeof N.sh_name, path_leaf(t->path), -1);
            if (!N.sh_name[0]) snprintf(N.sh_name, sizeof N.sh_name, "Share");
            /* a drive ("C:\\") has no leaf name */
            for (char *c = N.sh_name; *c; c++) if (*c == ':' || *c == '\\' || *c == '/') *c = ' ';
        }
        if (!shares_have && !J.thread) start(NJ_SHARES);
    }
    open_sheet(NS_SHARE);
}

static void open_peer_settings(const NetPeer *p) {
    snprintf(N.dev, sizeof N.dev, "%s", p->device);
    N.p_clip = p->opts & REMOTE_OPT_CLIP;
    N.p_prog = p->opts & REMOTE_OPT_PROGRESS;
    N.p_cmd = p->opts & REMOTE_OPT_COMMANDS;
    N.p_note = p->opts & REMOTE_OPT_NOTICES;
    snprintf(N.p_allow, sizeof N.p_allow, "%s", p->allow);
    open_sheet(NS_PEER);
}

/* A computer on the network that is not paired, by device id or (the start of) its name. */
static NetPeer *find_online(const char *text) {
    NetPeer *hit = NULL, *exact = NULL;
    int hits = 0, exacts = 0;
    size_t n = strlen(text);
    for (int i = 0; i < peer_count; i++) {
        if (!(peers[i].flags & REMOTE_PF_ONLINE)) continue;
        if (!strcmp(peers[i].device, text)) return &peers[i];
        if (!_stricmp(peers[i].name, text)) { exact = &peers[i]; exacts++; }
        else if (n && !_strnicmp(peers[i].name, text, n)) { hit = &peers[i]; hits++; }
    }
    if (exacts) {
        if (exacts > 1) { app_toast("More than one computer has this name. Use the device ID."); return NULL; }
        return exact;
    }
    return hits == 1 ? hit : NULL;
}

bool ui_net_join(const char *peer, const char *code) {
    if (!N.have || !N.st.unlocked) { app_toast("Unlock the Conqueror network first (:net)."); return false; }
    wipe_secrets();
    N.join_dev[0] = 0;
    NetPeer *p = peer && peer[0] ? find_online(peer) : NULL;
    if (peer && peer[0] && !p) { app_toast("No computer on the network has the name \"%s\".", peer); return false; }
    if (p) snprintf(N.join_dev, sizeof N.join_dev, "%s", p->device);
    if (code) snprintf(N.code, sizeof N.code, "%s", code);
    if (p && code && code[0] && !J.thread) {
        snprintf(N.dev, sizeof N.dev, "%s", p->device);
        open_sheet(NS_JOIN);
        return start(NJ_GUEST_JOIN);
    }
    open_sheet(NS_JOIN);
    return true;
}

bool ui_net_add_address(const char *address) {
    if (!N.have || !N.st.unlocked) { app_toast("Unlock the Conqueror network first (:net)."); return false; }
    snprintf(N.address, sizeof N.address, "%s", address ? address : "");
    open_sheet(NS_ADD);
    if (N.address[0] && !J.thread) {
        snprintf(J.line, sizeof J.line, "%s", N.address);
        return start(NJ_ADD);
    }
    return true;
}

bool ui_net_command(const char *peer, const char *line) {
    if (!N.have || !N.st.unlocked) { app_toast("Unlock the Conqueror network first (:net)."); return false; }
    NetPeer *p = find_peer(peer);
    if (!p) { app_toast("No paired computer has the name \"%s\".", peer); return false; }
    if (!(p->flags & REMOTE_PF_ONLINE)) { app_toast("%s isn't on the network.", p->name); return false; }
    if (J.thread) { app_toast("Wait a moment and try again."); return false; }
    while (*line == ' ' || *line == ':') line++;
    snprintf(J.line, sizeof J.line, ":%s", line);
    size_t n = strlen(J.line);
    while (n > 1 && J.line[n - 1] == ' ') J.line[--n] = 0;
    return start_for(NJ_COMMAND, p->device);
}

bool ui_net_play_peer(const wchar_t *path, int player_kind) {
    if (_wcsnicmp(path, L"peer://", 7) != 0) return false;
    char u8[ADDR_MAX * 3];
    u8_from_w(u8, sizeof u8, path + 7, -1);
    char *slash = strchr(u8, '/');
    if (!slash || slash - u8 >= 40) { app_toast("The address of the video isn't valid."); return true; }
    if (J.thread) { app_toast("Wait a moment and try again."); return true; }
    char device[40];
    snprintf(device, sizeof device, "%.*s", (int)(slash - u8), u8);
    snprintf(J.root, sizeof J.root, "%s", slash);
    J.player = player_kind;
    start_for(NJ_STREAM, device);
    app_toast("Starting the video from %s\xE2\x80\xA6", ui_net_peer_name(device));
    return true;
}

/* Opens the shares of a computer (paired, or a guest host) in a new tab: peer://<device>/. */
static void open_peer_tab(const NetPeer *p) {
    wchar_t path[64];
    swprintf(path, countof(path), L"peer://%hs/", p->device);
    app_end_edit();
    app_new_tab(LOC_DIR, path, true);
}

bool ui_net_forget(const char *peer) {
    NetPeer *p = find_peer(peer);
    if (!p) { app_toast("No paired computer has the name \"%s\".", peer); return false; }
    snprintf(N.dev, sizeof N.dev, "%s", p->device);
    return start(NJ_FORGET);
}

static void pair_with(const NetPeer *p) {
    snprintf(N.dev, sizeof N.dev, "%s", p->device);
    start(NJ_PAIR);
}

/* ---- sheets ------------------------------------------------------------------------------------------------------ */

static void title_row(uint32_t glyph, const char *text, BareColor c) {
    bare_row(.gap = 10, .align = BARE_CENTER) {
        ui_icon(glyph, 18, c);
        bare_text(text, .font = app.font, .size = 17, .weight = BARE_SEMIBOLD, .color = L.text, .shadow = L.text_shadow);
    }
}

static void body(const char *text, BareColor c) {
    bare_text(text, .font = app.font, .size = L.font, .color = c, .shadow = L.text_shadow);
}

static void label(const char *text) {
    bare_text(text, .font = app.font, .size = 12.5f, .color = L.muted, .shadow = L.text_shadow);
}

static BareBox field_box(bool error) {
    return (BareBox){ .padding = 9, .radius = L.liquid ? 12.0f : 4.0f, .color = L.field, .border = 1,
                      .border_color = error ? L.danger : L.accent };
}

#define SHEET(idv, lbl, w)                                                                                          \
    bare_stack(.id = BARE_ID(idv "_scrim"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW,       \
               .a11y = { .role = BARE_ROLE_DIALOG, .label = (lbl) }, .align = BARE_CENTER,                          \
               .color = BARE_RGBA(0, 0, 0, L.liquid ? 60 : 110))                                                     \
        bare_column(.id = BARE_ID(idv), .width = (w), .padding = 22, .gap = 12, .radius = L.liquid ? 26.0f : 8.0f,   \
                    .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 },                                            \
                    .color = L.liquid ? BARE_RGBA(0, 0, 0, 0) : L.bar, .border = 1, .border_color = L.edge,      \
                    .shadow = L.float_shadow, .animate = L.ui)

static void check_row(BareId id, const char *text, bool *on, bool enabled) {
    bare_row(.id = id, .gap = 8, .align = BARE_CENTER, .focusable = enabled, .radius = L.liquid ? 8.0f : 3.0f,
             .pad = { 3, 6, 3, 2 }, .hover = { .color = enabled ? L.hover : BARE_CLEAR },
             .a11y = { .role = BARE_ROLE_CHECKBOX, .label = text, .checked = *on, .disabled = !enabled }, .animate = L.fast) {
        if (bare_this().clicked && enabled) *on = !*on;
        bare_stack(.width = 16, .height = 16, .radius = 4, .align = BARE_CENTER, .border = 1,
                   .border_color = *on ? L.accent : L.hairline, .color = *on ? L.accent : BARE_CLEAR, .animate = L.fast) {
            if (*on) ui_icon(IC_CHECK, 10, BARE_RGBA(255, 255, 255, 255));
        }
        bare_text(text, .font = app.font, .size = L.font, .color = enabled ? L.text : L.faint, .shadow = L.text_shadow);
    }
}

static void radio_row(BareId id, const char *text, const char *note, int value, int *at) {
    bool on = *at == value;
    bare_row(.id = id, .width = BARE_GROW, .gap = 10, .align = BARE_START, .focusable = true,
             .radius = L.liquid ? 10.0f : 3.0f, .pad = { 5, 8, 5, 4 }, .hover = { .color = L.hover },
             .a11y = { .role = BARE_ROLE_RADIO, .label = text, .checked = on }, .animate = L.fast) {
        if (bare_this().clicked) *at = value;
        bare_stack(.width = 16, .height = 16, .radius = 8, .align = BARE_CENTER, .border = on ? 5.0f : 1.0f,
                   .border_color = on ? L.accent : L.hairline, .animate = L.fast) {}
        bare_column(.width = BARE_GROW, .gap = 1) {
            bare_text(text, .font = app.font, .size = L.font, .color = L.text, .shadow = L.text_shadow);
            if (note) bare_text(note, .font = app.font, .size = 12, .color = L.muted, .shadow = L.text_shadow);
        }
    }
}

static void visibility_rows(void) {
    label("Who can see this PC");
    radio_row(BARE_ID("net_vis_all"), "Everyone on this network", "People on the same network can find you and ask to pair.",
              REMOTE_VIS_EVERYONE, &N.vis);
    radio_row(BARE_ID("net_vis_contacts"), "Only my contacts", "Only the computers you paired with can find you.",
              REMOTE_VIS_CONTACTS, &N.vis);
    radio_row(BARE_ID("net_vis_hidden"), "Nobody", "Nobody can find you. You can still send to your contacts.",
              REMOTE_VIS_HIDDEN, &N.vis);
    check_row(BARE_ID("net_private"), "Only on private networks, not in caf\xC3\xA9s or airports", &N.po, true);
}

/* The avatar: the first letter of the user name on a circle in the key's color. Bare has no color emoji, so the
 * emoji of NET_STATE is not drawn; the color and the fingerprint tell two people with the same name apart. */
static void avatar(const RemoteNetState *st, float size) {
    BareColor c = BARE_RGBA((st->color >> 16) & 255, (st->color >> 8) & 255, st->color & 255, 255);
    char letter[8] = "?";
    const unsigned char *u = (const unsigned char *)st->user;
    if (u[0]) {
        int n = u[0] < 0x80 ? 1 : u[0] < 0xE0 ? 2 : u[0] < 0xF0 ? 3 : 4;
        int i = 0;
        for (; i < n && u[i]; i++) letter[i] = (char)u[i];
        letter[i] = 0;
        if (n == 1 && letter[0] >= 'a' && letter[0] <= 'z') letter[0] = (char)(letter[0] - 32);
    }
    bare_stack(.width = size, .height = size, .radius = size / 2, .color = c, .align = BARE_CENTER,
               .a11y = { .role = BARE_ROLE_IMAGE, .label = "Avatar" }) {
        bare_text(letter, .font = app.font, .size = size * 0.5f, .weight = BARE_SEMIBOLD,
                  .color = BARE_RGBA(255, 255, 255, 255));
    }
}

static void error_line(void) {
    if (N.error[0]) body(N.error, L.danger);
}

static void password_field(const char *idv, BareId id, char *buf, int cap, const char *lbl, bool error, BareState *out) {
    (void)idv;
    BareBox box = field_box(error);
    *out = bare_input(buf, cap, .id = id, .style = &box, .width = BARE_GROW, .caret = L.accent, .password = true,
                      .label = lbl);
}

static void setup_sheet(void) {
    if (N.escape && !N.busy) { wipe_secrets(); N.sheet = NS_NONE; return; }
    SHEET("net_setup", "Set up the Conqueror network", 520) {
        title_row(IC_NETWORK, "Set up the Conqueror network", L.accent);
        body("Computers with Conqueror on the same network can find each other and send files. Each transfer is "
             "encrypted from one computer to the other.", L.muted);
        label("User name, visible to other people");
        BareBox ub = field_box(false);
        if (N.focus) { N.focus = false; bare_focus(BARE_ID("net_setup_user")); }
        BareState fu = bare_input(N.user, sizeof N.user, .id = BARE_ID("net_setup_user"), .style = &ub,
                                  .width = BARE_GROW, .caret = L.accent, .label = "User name", .placeholder = "Your name");
        if (fu.submitted) bare_focus(BARE_ID("net_setup_pw"));
        label("Password, at least 12 characters");
        BareState fp, fp2;
        password_field("pw", BARE_ID("net_setup_pw"), N.pw, sizeof N.pw, "Password", false, &fp);
        if (fp.submitted) bare_focus(BARE_ID("net_setup_pw2"));
        label("Enter the password again");
        bool differ = N.pw2[0] && strcmp(N.pw, N.pw2) != 0;
        password_field("pw2", BARE_ID("net_setup_pw2"), N.pw2, sizeof N.pw2, "Enter the password again", differ, &fp2);
        bare_row(.width = BARE_GROW, .padding = 10, .gap = 10, .radius = L.liquid ? 12.0f : 4.0f, .color = L.field,
                 .border = 1, .border_color = L.hairline, .align = BARE_START) {
            ui_icon(IC_WARN, 16, L.danger);
            body("No server keeps a copy of your password, so nobody can recover it. Without it, you must make a new "
                 "identity, and your contacts must pair with you again. Save a recovery file after the setup.", L.text);
        }
        visibility_rows();
        check_row(BARE_ID("net_hello"), N.st.hello_available ? "Unlock with " W_HELLO
                                                             : "Unlock with " W_HELLO " (not set up on this PC)",
                  &N.hello, N.st.hello_available);
        error_line();
        int chars = 0;
        for (const char *p = N.pw; *p; p++) chars += ((unsigned char)*p & 0xC0) != 0x80;
        bool ok_input = N.user[0] && chars >= 12 && !strcmp(N.pw, N.pw2);
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END, .align = BARE_CENTER) {
            if (N.busy) body("Making your identity\xE2\x80\xA6", L.muted);
            bool cancel = ui_button(BARE_ID("net_setup_cancel"), 0, "Cancel", !N.busy, false).clicked;
            bool ok = ui_button(BARE_ID("net_setup_ok"), 0, "Set up", ok_input && !N.busy, true).clicked ||
                      (fp2.submitted && ok_input && !N.busy);
            if (cancel) { wipe_secrets(); N.sheet = NS_NONE; }
            else if (ok) {
                if (!N.st.hello_available) N.hello = false;
                start(NJ_SETUP);
            }
        }
        if (!N.busy && N.pw[0] && chars < 12) body("Use at least 12 characters for the password.", L.muted);
        else if (differ) body("The passwords don't match.", L.danger);
    }
}

static void unlock_sheet(void) {
    if (N.escape && !N.busy) { wipe_secrets(); N.sheet = NS_NONE; return; }
    SHEET("net_unlock", "Unlock the Conqueror network", 520) {
        title_row(IC_LOCK, "Unlock the Conqueror network", L.accent);
        bare_row(.gap = 12, .align = BARE_CENTER) {
            avatar(&N.st, 40);
            bare_column(.gap = 2) {
                bare_text(N.st.user, .font = app.font, .size = 15, .weight = BARE_SEMIBOLD, .color = L.text);
                label("Enter your password to find your contacts and to receive files.");
            }
        }
        label("Password");
        if (N.focus) { N.focus = false; bare_focus(BARE_ID("net_unlock_pw")); }
        BareState fp;
        password_field("pw", BARE_ID("net_unlock_pw"), N.pw, sizeof N.pw, "Password", N.error[0] != 0, &fp);
        error_line();
        bool dont_ask = !N.ask_at_start;
        check_row(BARE_ID("net_unlock_dont_ask"), "Don't ask when Conqueror starts", &dont_ask, true);
        if (dont_ask == N.ask_at_start) {
            N.ask_at_start = !dont_ask;
            db_set_bool(ASK_KEY, N.ask_at_start);
        }
        bool forgot = false;
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
            bare_row(.id = BARE_ID("net_forgot"), .focusable = true, .pad = { 2, 4, 2, 4 }, .radius = 4,
                     .hover = { .color = L.hover }, .a11y = { .role = BARE_ROLE_LINK, .label = "I forgot the password" }) {
                if (bare_this().clicked && !N.busy) forgot = true;
                bare_text("I forgot the password", .font = app.font, .size = 12.5f, .color = L.accent, .nowrap = true);
            }
            bare_row(.width = BARE_GROW) {}
            bool later = ui_button(BARE_ID("net_unlock_later"), 0, "Not now", !N.busy, false).clicked;
            bool hello = N.st.hello && ui_button(BARE_ID("net_unlock_hello"), 0, W_HELLO, !N.busy, false).clicked;
            bool ok = ui_button(BARE_ID("net_unlock_ok"), 0, "Unlock", N.pw[0] && !N.busy, true).clicked ||
                      (fp.submitted && N.pw[0] && !N.busy);
            if (later) { wipe_secrets(); N.sheet = NS_NONE; }
            else if (hello) { plat_secure_zero(N.pw, sizeof N.pw); start(NJ_UNLOCK); }
            else if (ok) start(NJ_UNLOCK);
        }
        if (forgot) {
            wipe_secrets();
            recovery_guess(N.path, sizeof N.path);
            open_sheet(NS_RESTORE);
        }
    }
}

static void confirm_sheet(void) {
    if (N.escape && !N.busy) { wipe_secrets(); N.after = AFTER_NONE; N.sheet = N.back; return; }
    SHEET("net_confirm", "Enter your password", 440) {
        title_row(IC_LOCK, "Enter your password", L.accent);
        body("This change needs your password again. This stops other people at this PC from changing "
             "who can connect to you.", L.muted);
        if (N.focus) { N.focus = false; bare_focus(BARE_ID("net_confirm_pw")); }
        BareState fp;
        password_field("pw", BARE_ID("net_confirm_pw"), N.pw, sizeof N.pw, "Password", N.error[0] != 0, &fp);
        error_line();
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
            bool cancel = ui_button(BARE_ID("net_confirm_cancel"), 0, "Cancel", !N.busy, false).clicked;
            bool ok = ui_button(BARE_ID("net_confirm_ok"), 0, "Continue", N.pw[0] && !N.busy, true).clicked ||
                      (fp.submitted && N.pw[0] && !N.busy);
            if (cancel) {
                wipe_secrets();
                /* A no to a pairing needs no password: the other side learns it at once. */
                if (N.after == AFTER_PAIR_ANSWER) { N.pok = false; N.sheet = NS_NONE; N.after = AFTER_NONE; start(NJ_PAIR_ANSWER); }
                else { N.after = AFTER_NONE; N.sheet = N.back; }
            }
            else if (ok) start(NJ_CONFIRM);
        }
    }
}

static void net_sheet(void) {
    if (N.escape && !N.busy) { N.sheet = NS_NONE; return; }
    SHEET("net_main", "Conqueror network", 540) {
        title_row(IC_NETWORK, "Conqueror network", L.accent);
        bare_row(.width = BARE_GROW, .gap = 14, .align = BARE_CENTER) {
            avatar(&N.st, 48);
            bare_column(.width = BARE_GROW, .gap = 3) {
                bare_text(N.st.user, .font = app.font, .size = 16, .weight = BARE_SEMIBOLD, .color = L.text);
                label("Your fingerprint, as your contacts see it:");
                bare_row(.a11y = { .role = BARE_ROLE_TEXT, .label = "Fingerprint", .value = N.st.fingerprint }) {
                    bare_text(N.st.fingerprint, .font = app.font, .size = 12.5f, .color = L.text);
                }
            }
        }
        visibility_rows();
        check_row(BARE_ID("net_hello"), "Unlock with " W_HELLO, &N.hello, N.st.hello_available || N.st.hello);
        bool ask = N.ask_at_start;
        check_row(BARE_ID("net_ask_start"), "Ask to unlock when Conqueror starts", &ask, true);
        if (ask != N.ask_at_start) {
            N.ask_at_start = ask;
            db_set_bool(ASK_KEY, ask);
        }
        int contacts = 0;
        for (int i = 0; i < peer_count; i++) contacts += (peers[i].flags & REMOTE_PF_PAIRED) != 0;
        if (contacts) {
            label("Paired computers");
            for (int i = 0; i < peer_count; i++) {
                NetPeer *p = &peers[i];
                if (!(p->flags & REMOTE_PF_PAIRED)) continue;
                bare_row(.id = BARE_IDI("net_contact", (uint32_t)i), .width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
                    RemoteNetState look = { .color = p->color };
                    snprintf(look.user, sizeof look.user, "%s", p->name);
                    avatar(&look, 22);
                    bare_column(.width = BARE_GROW, .gap = 0) {
                        bare_text(p->name, .font = app.font, .size = L.font, .color = L.text);
                        bare_text(p->fingerprint, .font = app.font, .size = 11, .color = L.faint);
                    }
                    if (p->flags & REMOTE_PF_KEY_CHANGED) bare_text("key changed", .font = app.font, .size = 12, .color = L.danger);
                    if (ui_button(BARE_IDI("net_peer_set", (uint32_t)i), IC_SETTINGS, "Sync\xE2\x80\xA6", !N.busy, false).clicked)
                        open_peer_settings(p);
                    if (ui_button(BARE_IDI("net_forget", (uint32_t)i), 0, "Forget", !N.busy, false).clicked) {
                        snprintf(N.dev, sizeof N.dev, "%s", p->device);
                        start(NJ_FORGET);
                    }
                }
            }
        }
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
            bool shares = ui_button(BARE_ID("net_shares"), IC_SHARE, "Shared folders\xE2\x80\xA6", !N.busy, false).clicked;
            bool join = ui_button(BARE_ID("net_join"), IC_LINK, "Join with a guest code\xE2\x80\xA6", !N.busy, false).clicked;
            bool add = ui_button(BARE_ID("net_add"), IC_ADD, "Add by address\xE2\x80\xA6", !N.busy, false).clicked;
            if (shares) { if (!J.thread) start(NJ_SHARES); open_sheet(NS_SHARES); }
            else if (join) ui_net_join(NULL, NULL);
            else if (add) ui_net_add_address(NULL);
        }
        error_line();
        bool changed = N.vis != N.st.visibility || N.po != N.st.private_only || N.hello != N.st.hello;
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
            bool rec = ui_button(BARE_ID("net_recovery"), 0, "Save a recovery file\xE2\x80\xA6", !N.busy, false).clicked;
            bool lock = ui_button(BARE_ID("net_lock"), IC_LOCK, "Lock", !N.busy, false).clicked;
            bool reset = ui_button(BARE_ID("net_reset"), 0, "Reset\xE2\x80\xA6", !N.busy, false).clicked;
            bare_row(.width = BARE_GROW) {}
            if (N.busy) body("Wait\xE2\x80\xA6", L.muted);
            bool close = ui_button(BARE_ID("net_close"), 0, changed ? "Cancel" : "Close", !N.busy, !changed).clicked;
            bool save = changed && ui_button(BARE_ID("net_save"), 0, "Save", !N.busy, true).clicked;
            if (rec) start_recovery();
            else if (lock) start(NJ_LOCK);
            else if (reset) { N.understood = false; open_sheet(NS_RESET); }
            else if (close) N.sheet = NS_NONE;
            else if (save) start(NJ_SET);
        }
    }
}

static void recovery_offer_sheet(void) {
    if (N.escape && !N.busy) { N.sheet = NS_NONE; return; }
    SHEET("net_offer", "Save a recovery file", 480) {
        title_row(IC_CHECK, "The Conqueror network is set up", L.accent);
        bare_row(.gap = 12, .align = BARE_CENTER) {
            avatar(&N.st, 40);
            bare_text(N.st.user, .font = app.font, .size = 15, .weight = BARE_SEMIBOLD, .color = L.text);
        }
        body("Save a recovery file now. With the file and its recovery code, you can set a new password if you "
             "forget yours. Keep the file and the code in different places.", L.muted);
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END, .align = BARE_CENTER) {
            if (N.busy) body("Wait\xE2\x80\xA6", L.muted);
            bool later = ui_button(BARE_ID("net_offer_later"), 0, "Not now", !N.busy, false).clicked;
            bool save = ui_button(BARE_ID("net_offer_save"), 0, "Save a recovery file", !N.busy, true).clicked;
            if (later) N.sheet = NS_NONE;
            else if (save) start_recovery();
        }
    }
}

static void recovery_code_sheet(void) {
    if (N.escape) { plat_secure_zero(N.shown_code, sizeof N.shown_code); N.sheet = NS_NONE; return; }
    SHEET("net_code", "Your recovery code", 500) {
        title_row(IC_LOCK, "Write down your recovery code", L.accent);
        body("The recovery file opens only with this code. Write the code on paper and keep it away from this PC. "
             "You will not see the code again.", L.muted);
        bare_row(.width = BARE_GROW, .padding = 14, .justify = BARE_CENTER, .radius = L.liquid ? 12.0f : 4.0f,
                 .color = L.field, .border = 1, .border_color = L.accent,
                 .a11y = { .role = BARE_ROLE_TEXT, .label = "Recovery code", .value = N.shown_code }) {
            bare_text(N.shown_code, .font = app.font, .size = 20, .weight = BARE_SEMIBOLD, .color = L.text);
        }
        label("Saved recovery file:");
        bare_text(N.shown_path, .font = app.font, .size = 12.5f, .color = L.text);
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
            bool show = ui_button(BARE_ID("net_code_show"), IC_FOLDER, "Show the file", true, false).clicked;
            bool done = ui_button(BARE_ID("net_code_done"), 0, "I wrote it down", true, true).clicked;
            if (show) {
                wchar_t w[PLAT_PATH_MAX], dir[PLAT_PATH_MAX];
                w_from_u8(w, countof(w), N.shown_path, -1);
                if (path_parent(w, dir, countof(dir))) {
                    app_new_tab(LOC_DIR, dir, true);
                    u8_from_w(active_tab()->pending_focus, NAME_MAX_U8, path_leaf(w), -1);
                }
            }
            if (done) { plat_secure_zero(N.shown_code, sizeof N.shown_code); N.sheet = NS_NONE; }
        }
    }
}

static void restore_sheet(void) {
    if (N.escape && !N.busy) { wipe_secrets(); N.sheet = NS_NONE; return; }
    SHEET("net_restore", "Restore from a recovery file", 520) {
        title_row(IC_RESTORE, "Restore from a recovery file", L.accent);
        body("Enter the location of the recovery file, the recovery code and a new password. Your contacts still "
             "know you. If you don't have the file and the code, reset the identity.", L.muted);
        label("Recovery file");
        BareBox pb = field_box(false);
        if (N.focus) { N.focus = false; bare_focus(N.path[0] ? BARE_ID("net_restore_code") : BARE_ID("net_restore_path")); }
        bare_input(N.path, sizeof N.path, .id = BARE_ID("net_restore_path"), .style = &pb, .width = BARE_GROW,
                   .caret = L.accent, .label = "Recovery file", .placeholder = W_EX_HOME W_EX_SEP "Conqueror recovery.cnrec");
        label("Recovery code");
        BareBox cb = field_box(false);
        bare_input(N.code, sizeof N.code, .id = BARE_ID("net_restore_code"), .style = &cb, .width = BARE_GROW,
                   .caret = L.accent, .label = "Recovery code", .placeholder = "XXXXX-XXXXX-XXXXX-XXXXX-XXXXX");
        label("New password, at least 12 characters");
        BareState fp, fp2;
        password_field("pw", BARE_ID("net_restore_pw"), N.pw, sizeof N.pw, "New password", false, &fp);
        label("Enter the new password again");
        bool differ = N.pw2[0] && strcmp(N.pw, N.pw2) != 0;
        password_field("pw2", BARE_ID("net_restore_pw2"), N.pw2, sizeof N.pw2, "Enter the new password again", differ, &fp2);
        if (differ) body("The passwords don't match.", L.danger);
        error_line();
        bool ok_input = N.path[0] && N.code[0] && N.pw[0] && !strcmp(N.pw, N.pw2);
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
            bool reset = ui_button(BARE_ID("net_restore_reset"), 0, "Reset instead\xE2\x80\xA6", !N.busy, false).clicked;
            bare_row(.width = BARE_GROW) {}
            if (N.busy) body("Wait\xE2\x80\xA6", L.muted);
            bool cancel = ui_button(BARE_ID("net_restore_cancel"), 0, "Cancel", !N.busy, false).clicked;
            bool ok = ui_button(BARE_ID("net_restore_ok"), 0, "Restore", ok_input && !N.busy, true).clicked ||
                      (fp2.submitted && ok_input && !N.busy);
            if (reset) { wipe_secrets(); N.understood = false; open_sheet(NS_RESET); }
            else if (cancel) { wipe_secrets(); N.sheet = NS_NONE; }
            else if (ok) start(NJ_RESTORE);
        }
    }
}

static void reset_sheet(void) {
    if (N.escape && !N.busy) { N.sheet = NS_NONE; return; }
    SHEET("net_reset", "Reset the network identity", 480) {
        title_row(IC_WARN, "Reset the network identity", L.danger);
        body("The reset removes your identity key from this PC. Your contacts cannot connect to you until you "
             "set up the network again and pair with each contact again. You cannot undo the reset.", L.muted);
        check_row(BARE_ID("net_reset_ok_check"), "I understand that my contacts must pair again", &N.understood, true);
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END, .align = BARE_CENTER) {
            if (N.busy) body("Wait\xE2\x80\xA6", L.muted);
            /* Cancel is the primary button, so Enter does not reset. */
            bool cancel = ui_button(BARE_ID("net_reset_cancel"), 0, "Cancel", !N.busy, true).clicked;
            bool ok = ui_button(BARE_ID("net_reset_ok"), IC_DELETE, "Reset", N.understood && !N.busy, false).clicked;
            if (cancel) N.sheet = NS_NONE;
            else if (ok) start(NJ_RESET);
        }
    }
}

static void pair_answer(bool ok) {
    N.pid = pairing.id;
    N.pok = ok;
    if (!ok) N.sheet = NS_NONE;
    start(NJ_PAIR_ANSWER);
}

static void pair_sheet(void) {
    if (N.escape && !N.busy) { pair_answer(false); return; }
    char title[256], line[600];
    snprintf(title, sizeof title, "Pair with %s", pairing.name);
    if (pairing.flags & REMOTE_PF_MINE)
        snprintf(line, sizeof line, "Look at the screen of %s. Select \"They match\" only when it shows the same numbers.",
                 pairing.name);
    else
        snprintf(line, sizeof line, "%s asks to pair with you. Ask that person to read the numbers on their screen. Select "
                 "\"They match\" only if they are the same as these numbers.", pairing.name);
    SHEET("net_pair", title, 480) {
        title_row(IC_LINK, title, L.accent);
        body(line, L.muted);
        bare_row(.width = BARE_GROW, .padding = 16, .justify = BARE_CENTER, .radius = L.liquid ? 12.0f : 4.0f,
                 .color = L.field, .border = 1, .border_color = L.accent,
                 .a11y = { .role = BARE_ROLE_TEXT, .label = "Pairing numbers", .value = pairing.text }) {
            bare_text(pairing.text, .font = app.font, .size = 34, .weight = BARE_SEMIBOLD, .color = L.text);
        }
        label("The other computer's fingerprint:");
        bare_text(pairing.extra, .font = app.font, .size = 12.5f, .color = L.text);
        if (!(pairing.flags & REMOTE_PF_MINE))
            body("Pair only with people you know. A contact can send you files, and you accept each transfer.", L.muted);
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END, .align = BARE_CENTER) {
            if (N.busy) body("Waiting for the other computer\xE2\x80\xA6", L.muted);
            /* No is the primary button: Enter does not pair. */
            bool no = ui_button(BARE_ID("net_pair_no"), 0, "They don't match", !N.busy, true).clicked;
            bool yes = ui_button(BARE_ID("net_pair_yes"), IC_CHECK, "They match", !N.busy, false).clicked;
            if (no) pair_answer(false);
            else if (yes) pair_answer(true);
        }
    }
}

static void offer_answer(bool ok) {
    N.pid = offers[0].id;
    N.pok = ok;
    offers[0] = offers[--offer_count];
    N.sheet = NS_NONE;
    start(NJ_OFFER_ANSWER);
}

static void offer_sheet(void) {
    if (!offer_count) { N.sheet = NS_NONE; return; }
    if (N.escape && !N.busy) { offer_answer(false); return; }
    const RemoteNetEvent *o = &offers[0];
    char title[256], size[64], line[700];
    size_text(o->a, size, sizeof size);
    snprintf(title, sizeof title, "%s wants to send you files", o->name);
    /* text: the first item; extra "folder" when it is a folder; flags: the items; b: the files in all of them */
    bool folder = !strcmp(o->extra, "folder");
    unsigned long long files = (unsigned long long)o->b, more = o->flags > 1 ? o->flags - 1 : 0;
    const char *noun = files == 1 ? "file" : "files";
    if (!more && folder) snprintf(line, sizeof line, "The folder \"%s\": %llu %s (%s)", o->text, files, noun, size);
    else if (!more) snprintf(line, sizeof line, "\"%s\" (%s)", o->text, size);
    else if (!folder && files == more + 1)
        snprintf(line, sizeof line, more == 1 ? "\"%s\" and %llu more file (%s in all)" : "\"%s\" and %llu more files (%s in all)",
                 o->text, more, size);
    else snprintf(line, sizeof line, more == 1 ? "\"%s\" and %llu more item: %llu %s (%s in all)"
                                               : "\"%s\" and %llu more items: %llu %s (%s in all)", o->text, more, files, noun, size);
    SHEET("net_offer_in", title, 480) {
        title_row(IC_DOWNLOAD, title, L.accent);
        body(line, L.text);
        body("The files go to your Downloads folder. " W_OS " marks them as downloaded from the internet. Open files "
             "only from people you trust.", L.muted);
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
            bool no = ui_button(BARE_ID("net_offer_no"), 0, "Decline", !N.busy, false).clicked;
            bool yes = ui_button(BARE_ID("net_offer_yes"), 0, "Accept", !N.busy, true).clicked;
            if (no) offer_answer(false);
            else if (yes) offer_answer(true);
        }
    }
}

static void text_field(BareId id, char *buf, int cap, const char *lbl, const char *placeholder, BareState *out) {
    BareBox box = field_box(false);
    *out = bare_input(buf, cap, .id = id, .style = &box, .width = BARE_GROW, .caret = L.accent, .label = lbl,
                      .placeholder = placeholder);
}

static const char *perm_text(int perm) {
    return perm == REMOTE_PERM_WRITE ? "Read and change" : perm == REMOTE_PERM_READ ? "Read" : "No access";
}

static void shares_sheet(void) {
    if (N.escape && !N.busy) { N.sheet = NS_NET; return; }
    SHEET("net_shares", "Shared folders", 560) {
        title_row(IC_SHARE, "Shared folders", L.accent);
        body("Paired computers and guests open your shared folders as tabs. For each folder, you choose who can "
             "read it and who can change it. Nobody else can see the folders.", L.muted);
        if (!shares_have) body("Wait\xE2\x80\xA6", L.muted);
        else if (!shares_l.count) body("You haven't shared any folders.", L.text);
        for (int i = 0; i < shares_l.count; i++) {
            const RemoteShare *s = &shares_l.shares[i];
            int who = 0;
            for (int g = 0; g < shares_l.grant_count; g++) who += !strcmp(shares_l.grants[g].share, s->name);
            char count[64];
            snprintf(count, sizeof count, who == 1 ? "1 computer" : "%d computers", who);
            bare_row(.id = BARE_IDI("net_share_row", (uint32_t)i), .width = BARE_GROW, .gap = 10, .align = BARE_CENTER) {
                ui_icon(strstr(s->root, "://") ? IC_NETWORK : IC_FOLDER, 16, L.accent);
                bare_column(.width = BARE_GROW, .gap = 0) {
                    bare_text(s->name, .font = app.font, .size = L.font, .color = L.text);
                    bare_text(s->root, .font = app.font, .size = 11, .color = L.faint, .nowrap = true, .ellipsis = true);
                }
                bare_text(count, .font = app.font, .size = 12, .color = L.muted, .nowrap = true);
                if (ui_button(BARE_IDI("net_share_edit", (uint32_t)i), 0, "Edit\xE2\x80\xA6", !N.busy, false).clicked) open_share(i);
            }
        }
        bool ls = shares_l.localsend;
        check_row(BARE_ID("net_localsend"), "Receive files from LocalSend apps (not verified)", &ls, shares_have && !N.busy);
        if (ls != shares_l.localsend && !J.thread) { N.pok = ls; start(NJ_LOCALSEND); }
        label("LocalSend apps on phones and other computers can then send files to this PC. LocalSend doesn't "
              "verify the sender, so you accept each transfer.");
        error_line();
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
            bool share = ui_button(BARE_ID("net_share_new"), IC_ADD, "Share the current folder\xE2\x80\xA6", !N.busy, false).clicked;
            bare_row(.width = BARE_GROW) {}
            bool close = ui_button(BARE_ID("net_shares_close"), 0, "Close", !N.busy, true).clicked;
            if (share) open_share(-1);
            else if (close) N.sheet = NS_NET;
        }
    }
}

static void add_op(Job kind, const char *share, const char *root, const char *who, const char *name, int perm) {
    if (op_count >= (int)countof(ops)) return;
    NetOp *o = &ops[op_count++];
    o->kind = kind;
    snprintf(o->share, sizeof o->share, "%s", share);
    snprintf(o->root, sizeof o->root, "%s", root ? root : "");
    snprintf(o->who, sizeof o->who, "%s", who ? who : "");
    snprintf(o->name, sizeof o->name, "%s", name ? name : "");
    o->perm = perm;
}

static void share_sheet(void) {
    if (N.escape && !N.busy) { N.sheet = NS_SHARES; return; }
    bool is_new = N.share_i < 0 || N.share_i >= shares_l.count;
    char title[200];
    if (is_new) snprintf(title, sizeof title, "Share a folder");
    else snprintf(title, sizeof title, "Share \"%s\"", N.sh_name);
    SHEET("net_share", title, 560) {
        title_row(IC_SHARE, title, L.accent);
        label("Name, visible to other computers");
        BareState f;
        if (is_new) {
            if (N.focus) { N.focus = false; bare_focus(BARE_ID("net_share_name")); }
            text_field(BARE_ID("net_share_name"), N.sh_name, sizeof N.sh_name, "Name", "Photos", &f);
        } else {
            bare_text(N.sh_name, .font = app.font, .size = L.font, .weight = BARE_SEMIBOLD, .color = L.text);
        }
        label("Folder, or a remote location such as sftp:// or smb://");
        text_field(BARE_ID("net_share_root"), N.sh_root, sizeof N.sh_root, "Folder", W_EX_HOME W_EX_SEP "Photos", &f);
        label(N.row_count ? "Paired computers" : "Pair with a computer first, or give a guest code.");
        for (int i = 0; i < N.row_count; i++) {
            bare_row(.id = BARE_IDI("net_share_peer", (uint32_t)i), .width = BARE_GROW, .gap = 6, .align = BARE_CENTER) {
                RemoteNetState look = { .color = N.rows[i].color };
                snprintf(look.user, sizeof look.user, "%s", N.rows[i].name);
                avatar(&look, 20);
                bare_row(.width = BARE_GROW, .clip = true) {
                    bare_text(N.rows[i].name, .font = app.font, .size = L.font, .color = L.text, .nowrap = true, .ellipsis = true);
                }
                for (int v = REMOTE_PERM_NONE; v <= REMOTE_PERM_WRITE; v++) {
                    char name[300];
                    snprintf(name, sizeof name, "%s: %s", N.rows[i].name, perm_text(v));
                    if (ui_button_named(BARE_IDI("net_share_perm", (uint32_t)(i * 4 + v)), 0, perm_text(v), name, !N.busy,
                                        N.rows[i].perm == v).clicked)
                        N.rows[i].perm = v;
                }
            }
        }
        if (!is_new) {
            for (int g = 0; g < shares_l.grant_count; g++) {
                const RemoteGrant *gr = &shares_l.grants[g];
                if (strcmp(gr->share, N.sh_name) != 0 || strncmp(gr->who, "key:", 4) != 0) continue;
                bare_row(.id = BARE_IDI("net_share_guest", (uint32_t)g), .width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
                    ui_icon(IC_LINK, 14, L.muted);
                    char line[300];
                    snprintf(line, sizeof line, "%s (guest): %s", gr->name, perm_text(gr->perm));
                    bare_row(.width = BARE_GROW) { bare_text(line, .font = app.font, .size = L.font, .color = L.text); }
                    if (ui_button(BARE_IDI("net_share_guest_rm", (uint32_t)g), 0, "Remove", !N.busy, false).clicked && !J.thread) {
                        op_count = op_at = 0;
                        add_op(NJ_SHARE_ALLOW, gr->share, NULL, gr->who, gr->name, REMOTE_PERM_NONE);
                        run_op();
                    }
                }
            }
            bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
                check_row(BARE_ID("net_guest_write"), "Guests can change files", &N.guest_write, !N.busy);
                bare_row(.width = BARE_GROW) {}
                if (ui_button(BARE_ID("net_guest_code"), IC_LINK, "Make a guest code\xE2\x80\xA6", !N.busy, false).clicked && !J.thread) {
                    snprintf(J.share, sizeof J.share, "%s", N.sh_name);
                    J.perm = N.guest_write ? REMOTE_PERM_WRITE : REMOTE_PERM_READ;
                    start(NJ_GUEST_CODE);
                }
            }
            label("A guest code lets an unpaired computer open this share. It works once, for 10 minutes.");
        }
        error_line();
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
            bool stop = !is_new && ui_button(BARE_ID("net_share_stop"), IC_DELETE, "Stop sharing", !N.busy, false).clicked;
            bare_row(.width = BARE_GROW) {}
            if (N.busy) body("Wait\xE2\x80\xA6", L.muted);
            bool cancel = ui_button(BARE_ID("net_share_cancel"), 0, "Cancel", !N.busy, false).clicked;
            bool save = ui_button(BARE_ID("net_share_save"), 0, "Save", N.sh_name[0] && N.sh_root[0] && !N.busy, true).clicked;
            if (cancel) N.sheet = NS_SHARES;
            else if ((stop || save) && !J.thread) {
                op_count = op_at = 0;
                bool taken = false;
                if (is_new && !stop)
                    for (int g = 0; g < shares_l.count; g++)
                        if (!_stricmp(shares_l.shares[g].name, N.sh_name)) taken = true;
                if (taken) snprintf(N.error, sizeof N.error, "A share with this name already exists.");
                else if (stop) add_op(NJ_SHARE_SET, N.sh_name, "", NULL, NULL, 0);
                else {
                    if (is_new || strcmp(N.sh_root, shares_l.shares[N.share_i].root) != 0)
                        add_op(NJ_SHARE_SET, N.sh_name, N.sh_root, NULL, NULL, 0);
                    for (int i = 0; i < N.row_count; i++) {
                        int was = REMOTE_PERM_NONE;
                        char who[72];
                        snprintf(who, sizeof who, "dev:%s", N.rows[i].device);
                        for (int g = 0; !is_new && g < shares_l.grant_count; g++)
                            if (!strcmp(shares_l.grants[g].share, N.sh_name) && !strcmp(shares_l.grants[g].who, who))
                                was = shares_l.grants[g].perm;
                        if (N.rows[i].perm != was) add_op(NJ_SHARE_ALLOW, N.sh_name, NULL, who, N.rows[i].name, N.rows[i].perm);
                    }
                }
                if (taken) {}
                else if (op_count) run_op();
                else N.sheet = NS_SHARES;
            }
        }
    }
}

static void peer_settings_sheet(void) {
    if (N.escape && !N.busy) { N.sheet = NS_NET; return; }
    const char *name = ui_net_peer_name(N.dev);
    char title[260], t1[300], t2[300], t3[300];
    snprintf(title, sizeof title, "Sync with %s", name);
    snprintf(t1, sizeof t1, "Sync the clipboard text with %s", name);
    snprintf(t2, sizeof t2, "Sync how far you watched each video with %s", name);
    snprintf(t3, sizeof t3, "%s can run commands on this PC", name);
    SHEET("net_peer", title, 520) {
        title_row(IC_SETTINGS, title, L.accent);
        body("A sync works only when both computers turn it on. The data goes directly between the two "
             "computers, encrypted.", L.muted);
        check_row(BARE_ID("net_peer_clip"), t1, &N.p_clip, !N.busy);
        check_row(BARE_ID("net_peer_prog"), t2, &N.p_prog, !N.busy);
        check_row(BARE_ID("net_peer_note"), "Messages about finished backups and disk jobs", &N.p_note, !N.busy);
        check_row(BARE_ID("net_peer_cmd"), t3, &N.p_cmd, !N.busy);
        if (N.p_cmd) {
            label("Commands it can run, as names separated by spaces");
            BareState f;
            text_field(BARE_ID("net_peer_allow"), N.p_allow, sizeof N.p_allow, "Commands", "play fetch notify", &f);
            body("Only commands that rules can run work from another computer. Conqueror shows each command that "
                 "runs. Changing this list needs your password.", L.muted);
        }
        error_line();
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END, .align = BARE_CENTER) {
            if (N.busy) body("Wait\xE2\x80\xA6", L.muted);
            bool cancel = ui_button(BARE_ID("net_peer_cancel"), 0, "Cancel", !N.busy, false).clicked;
            bool save = ui_button(BARE_ID("net_peer_save"), 0, "Save", !N.busy, true).clicked;
            if (cancel) N.sheet = NS_NET;
            else if (save && !J.thread) {
                J.opts = (N.p_clip ? REMOTE_OPT_CLIP : 0) | (N.p_prog ? REMOTE_OPT_PROGRESS : 0) | (N.p_cmd ? REMOTE_OPT_COMMANDS : 0) |
                         (N.p_note ? REMOTE_OPT_NOTICES : 0);
                snprintf(J.allow, sizeof J.allow, "%s", N.p_cmd ? N.p_allow : "");
                start(NJ_SYNC_SET);
            }
        }
    }
}

static void join_sheet(void) {
    if (N.escape && !N.busy) { wipe_secrets(); N.sheet = NS_NONE; return; }
    SHEET("net_join", "Join with a guest code", 500) {
        title_row(IC_LINK, "Join with a guest code", L.accent);
        body("Get a guest code from the owner of the share. Select their computer, then enter the code.", L.muted);
        int online = 0;
        for (int i = 0; i < peer_count; i++) {
            NetPeer *p = &peers[i];
            if (!(p->flags & REMOTE_PF_ONLINE) || (p->flags & REMOTE_PF_PAIRED)) continue;
            online++;
            bool on = !strcmp(N.join_dev, p->device);
            int at = on ? 1 : 0;
            radio_row(BARE_IDI("net_join_peer", (uint32_t)i), p->name, p->fingerprint, 1, &at);
            if (at == 1 && !on) snprintf(N.join_dev, sizeof N.join_dev, "%s", p->device);
        }
        if (!online) body("No other computers are on the network.", L.text);
        label("Guest code (9 digits)");
        if (N.focus) { N.focus = false; bare_focus(BARE_ID("net_join_code")); }
        BareState f;
        text_field(BARE_ID("net_join_code"), N.code, sizeof N.code, "Guest code", "123 456 789", &f);
        error_line();
        int digits = 0;
        for (const char *c = N.code; *c; c++) digits += *c >= '0' && *c <= '9';
        bool ok_input = N.join_dev[0] && digits == 9;
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END, .align = BARE_CENTER) {
            if (N.busy) body("Checking the code\xE2\x80\xA6", L.muted);
            bool cancel = ui_button(BARE_ID("net_join_cancel"), 0, "Cancel", !N.busy, false).clicked;
            bool ok = ui_button(BARE_ID("net_join_ok"), 0, "Join", ok_input && !N.busy, true).clicked ||
                      (f.submitted && ok_input && !N.busy);
            if (cancel) { wipe_secrets(); N.sheet = NS_NONE; }
            else if (ok) { snprintf(N.dev, sizeof N.dev, "%s", N.join_dev); start(NJ_GUEST_JOIN); }
        }
    }
}

static void code_sheet(void) {
    if (N.escape) { plat_secure_zero(N.shown_code, sizeof N.shown_code); N.sheet = NS_SHARE; return; }
    char title[200];
    snprintf(title, sizeof title, "A guest code for \"%s\"", N.shown_path);
    SHEET("net_code_guest", title, 480) {
        title_row(IC_LINK, title, L.accent);
        body("Give this code to the guest. On their computer, they select Conqueror network, then Join with a "
             "guest code. The code works once, for 10 minutes.", L.muted);
        bare_row(.width = BARE_GROW, .padding = 16, .justify = BARE_CENTER, .radius = L.liquid ? 12.0f : 4.0f,
                 .color = L.field, .border = 1, .border_color = L.accent,
                 .a11y = { .role = BARE_ROLE_TEXT, .label = "Guest code", .value = N.shown_code }) {
            bare_text(N.shown_code, .font = app.font, .size = 30, .weight = BARE_SEMIBOLD, .color = L.text);
        }
        body("Give the code only to a person you know. Say it or show it, but do not post it.", L.muted);
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
            if (ui_button(BARE_ID("net_code_guest_done"), 0, "Done", true, true).clicked) {
                plat_secure_zero(N.shown_code, sizeof N.shown_code);
                N.sheet = NS_SHARE;
                if (!J.thread) start(NJ_SHARES);
            }
        }
    }
}

static void add_sheet(void) {
    if (N.escape && !N.busy) { N.sheet = NS_NONE; return; }
    SHEET("net_add", "Add a computer by address", 480) {
        title_row(IC_NETWORK, "Add a computer by address", L.accent);
        body("Use this for a computer that discovery doesn't find, for example on Tailscale or ZeroTier. The "
             "Conqueror network must be running on that computer.", L.muted);
        label("IP address or host name, with the port if it isn't 43217");
        if (N.focus) { N.focus = false; bare_focus(BARE_ID("net_add_address")); }
        BareState f;
        text_field(BARE_ID("net_add_address"), N.address, sizeof N.address, "Address", "100.64.0.2", &f);
        error_line();
        bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END, .align = BARE_CENTER) {
            if (N.busy) body("Connecting\xE2\x80\xA6", L.muted);
            bool cancel = ui_button(BARE_ID("net_add_cancel"), 0, "Cancel", !N.busy, false).clicked;
            bool ok = ui_button(BARE_ID("net_add_ok"), 0, "Add", N.address[0] && !N.busy, true).clicked ||
                      (f.submitted && N.address[0] && !N.busy);
            if (cancel) N.sheet = NS_NONE;
            else if (ok && !J.thread) { snprintf(J.line, sizeof J.line, "%s", N.address); start(NJ_ADD); }
        }
    }
}

void ui_net_sheet(void) {
    static bool escape_was_down;
    bool escape_down = bare_key_down(BARE_KEY_ESCAPE);
    N.escape = escape_down && !escape_was_down;
    escape_was_down = escape_down;
    switch (N.sheet) {
    case NS_SETUP: setup_sheet(); break;
    case NS_UNLOCK: unlock_sheet(); break;
    case NS_CONFIRM: confirm_sheet(); break;
    case NS_NET: net_sheet(); break;
    case NS_RECOVERY_OFFER: recovery_offer_sheet(); break;
    case NS_RECOVERY_CODE: recovery_code_sheet(); break;
    case NS_RESTORE: restore_sheet(); break;
    case NS_RESET: reset_sheet(); break;
    case NS_PAIR: pair_sheet(); break;
    case NS_OFFER: offer_sheet(); break;
    case NS_SHARES: shares_sheet(); break;
    case NS_SHARE: share_sheet(); break;
    case NS_PEER: peer_settings_sheet(); break;
    case NS_JOIN: join_sheet(); break;
    case NS_CODE: code_sheet(); break;
    case NS_ADD: add_sheet(); break;
    default: break;
    }
}

/* ---- the sidebar ------------------------------------------------------------------------------------------------- */

void ui_net_side(void) {
    const char *text = !N.exists ? "Set up Conqueror network\xE2\x80\xA6"
                       : N.have && N.st.user[0] ? N.st.user : "Conqueror network";
    bool locked = N.exists && (!N.have || !N.st.unlocked);
    bare_row(.id = BARE_ID("side_conq_net"), .width = BARE_GROW, .height = L.side_row_h, .pad = { 0, 10, 0, 26 },
             .gap = 10, .align = BARE_CENTER, .radius = L.liquid ? L.r_control : 4, .hover = { .color = L.hover },
             .focusable = true, .a11y = { .role = BARE_ROLE_BUTTON, .label = text }, .animate = L.fast) {
        if (bare_this().clicked) ui_cmd(UC_NET, active_tab());
        if (N.exists && N.have && N.st.avatar[0]) avatar(&N.st, 16);
        else ui_icon(N.exists ? IC_NETWORK : IC_ADD, 14, L.muted);
        bare_row(.width = BARE_GROW, .clip = true) {
            bare_text(text, .font = app.font, .size = L.font, .color = N.exists ? L.text : L.muted, .nowrap = true,
                      .ellipsis = true, .shadow = L.text_shadow);
        }
        if (locked) ui_icon(IC_LOCK, 12, L.faint);
    }
    for (int i = 0; i < peer_count; i++) {
        NetPeer *p = &peers[i];
        bool paired = p->flags & REMOTE_PF_PAIRED, online = p->flags & REMOTE_PF_ONLINE, host = p->flags & REMOTE_PF_HOST;
        bool warn = p->flags & (REMOTE_PF_KEY_CHANGED | REMOTE_PF_NAME_CHANGED);
        char status[64] = "";
        if (p->transfer && p->total) snprintf(status, sizeof status, "%d%%", (int)(p->done * 100 / p->total));
        else if (p->flags & REMOTE_PF_KEY_CHANGED) snprintf(status, sizeof status, "key changed");
        else if (host && !online) snprintf(status, sizeof status, "offline");
        else if (host) snprintf(status, sizeof status, "guest");
        else if (!paired) snprintf(status, sizeof status, "pair");
        else if (!online) snprintf(status, sizeof status, "offline");
        char label_text[300];
        snprintf(label_text, sizeof label_text, "%s, %s", p->name, status[0] ? status : "paired");
        /* A paired computer that is online takes dropped files: they go to it as a quick send. */
        BareId id = BARE_IDI("side_peer", (uint32_t)i);
        bool hot = ui_dnd_hot(id);
        bare_row(.id = id, .width = BARE_GROW, .height = L.side_row_h, .pad = { 0, 10, 0, 36 },
                 .gap = 8, .align = BARE_CENTER, .radius = L.liquid ? L.r_control : 4, .hover = { .color = L.hover },
                 .color = hot ? L.accent_soft : BARE_CLEAR, .border = hot ? 1.0f : 0, .border_color = L.accent,
                 .focusable = true, .a11y = { .role = BARE_ROLE_BUTTON, .label = label_text }, .animate = L.fast) {
            if (paired && online && !(p->flags & REMOTE_PF_KEY_CHANGED)) ui_dnd_peer_zone(id, bare_this().rect, p->device);
            if (bare_this().clicked) {
                if (p->flags & REMOTE_PF_KEY_CHANGED)
                    app_toast("The key of %s changed, so another computer might be pretending to be %s. If %s reset the network, "
                              "forget the computer (:net forget) and pair again.", p->name, p->name, p->name);
                else if (p->flags & REMOTE_PF_NAME_CHANGED)
                    app_toast("%s was named \"%s\" when you paired. The key is the same.", p->name, p->old_name);
                else if ((paired || host) && online) open_peer_tab(p);   /* its shared folders */
                else if (!paired && online) pair_with(p);
                else app_toast("%s isn't on the network.", p->name);
            }
            RemoteNetState look = { .color = p->color };
            snprintf(look.user, sizeof look.user, "%s", p->name);
            bare_stack(.width = 16, .height = 16, .align = BARE_CENTER) { avatar(&look, online ? 16.0f : 12.0f); }
            bare_row(.width = BARE_GROW, .clip = true) {
                bare_text(p->name, .font = app.font, .size = L.font, .color = online ? L.text : L.muted, .nowrap = true,
                          .ellipsis = true, .shadow = L.text_shadow);
            }
            if (warn) ui_icon(IC_WARN, 12, L.danger);
            if (status[0]) bare_text(status, .font = app.font, .size = 11, .color = warn ? L.danger : L.faint, .nowrap = true);
        }
    }
}
