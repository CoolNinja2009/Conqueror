/* The Conqueror network setup (remote.c, remote/src/net) against the real ConquerorRemote.exe, in a fixture folder
 * (CONQUEROR_NET_DIR): no identity at the start, the input checks, setup, lock and unlock, a wrong password, the
 * password check for changes, the recovery file, reset and restore with the same key. Windows Hello is not used.
 *
 * argv[1]: the path of ConquerorRemote.exe. */
#include "test.h"
#include "remote.h"
#include "plat.h"

#include <ctype.h>
#include <stdlib.h>

static const char *PW = "correct horse battery";
static char fingerprint[64];

TEST(no_identity) {
    CHECK(!remote_net_identity_exists());
    RemoteNetState st;
    RemoteError e;
    CHECK(remote_net_status(&st, &e) == REMOTE_OK);
    CHECK(!st.setup && !st.unlocked && !st.listening && !st.user[0]);
    CHECK(remote_net_unlock("whatever password", &st, &e) == REMOTE_E_LOCKED);
    CHECK(remote_net_confirm("whatever password", &e) == REMOTE_E_LOCKED);
    CHECK(remote_net_set(REMOTE_VIS_HIDDEN, true, false, &st, &e) == REMOTE_E_LOCKED);
}

TEST(input_checks) {
    RemoteNetState st;
    RemoteError e;
    CHECK(remote_net_setup("Ana", "short", REMOTE_VIS_EVERYONE, true, false, &st, &e) == REMOTE_E_INVALID);
    CHECK(strstr(e.message, "12") != NULL);
    CHECK(remote_net_setup("   ", PW, REMOTE_VIS_EVERYONE, true, false, &st, &e) == REMOTE_E_INVALID);
    CHECK(remote_net_setup("Ana", PW, 7, true, false, &st, &e) == REMOTE_E_INVALID);
    CHECK(!remote_net_identity_exists());
}

TEST(setup) {
    RemoteNetState st;
    RemoteError e;
    int rc = remote_net_setup(" Ana ", PW, REMOTE_VIS_CONTACTS, true, false, &st, &e);
    CHECK(rc == REMOTE_OK);
    if (rc != REMOTE_OK) printf("  setup: %d %s\n", rc, e.message);
    CHECK(st.setup && st.unlocked && !st.hello);
    CHECK(strcmp(st.user, "Ana") == 0);
    CHECK(st.visibility == REMOTE_VIS_CONTACTS && st.private_only);
    CHECK(strlen(st.fingerprint) == 47 && st.fingerprint[5] == '-');
    CHECK(st.color <= 0xFFFFFF && st.avatar[0]);
    snprintf(fingerprint, sizeof fingerprint, "%s", st.fingerprint);
    CHECK(remote_net_identity_exists());
    /* A second setup is refused: the identity stays. */
    CHECK(remote_net_setup("Bo", PW, REMOTE_VIS_EVERYONE, true, false, &st, &e) == REMOTE_E_EXISTS);
}

TEST(lock_unlock) {
    RemoteNetState st;
    RemoteError e;
    CHECK(remote_net_lock(&e) == REMOTE_OK);
    CHECK(remote_net_status(&st, &e) == REMOTE_OK && st.setup && !st.unlocked);
    CHECK(remote_net_unlock("correct horse batterx", &st, &e) == REMOTE_E_AUTH);
    /* No Hello copy: an empty password is refused. */
    CHECK(remote_net_unlock("", &st, &e) == REMOTE_E_UNSUPPORTED);
    CHECK(remote_net_unlock(PW, &st, &e) == REMOTE_OK);
    CHECK(st.unlocked && strcmp(st.fingerprint, fingerprint) == 0);
}

TEST(changes_need_password) {
    RemoteNetState st;
    RemoteError e;
    /* The unlock is not a password check for changes. */
    CHECK(remote_net_set(REMOTE_VIS_HIDDEN, false, false, &st, &e) == REMOTE_E_NEEDS_PASSWORD);
    CHECK(remote_net_recovery("C:\\nowhere.cnrec", NULL, 0, &e) == REMOTE_E_NEEDS_PASSWORD);
    CHECK(remote_net_confirm("wrong password!", &e) == REMOTE_E_AUTH);
    CHECK(remote_net_confirm(PW, &e) == REMOTE_OK);
    CHECK(remote_net_set(REMOTE_VIS_HIDDEN, false, false, &st, &e) == REMOTE_OK);
    CHECK(st.visibility == REMOTE_VIS_HIDDEN && !st.private_only);
    /* The change is in the file: a new process reads it. */
    remote_quit();
    CHECK(remote_net_status(&st, &e) == REMOTE_OK);
    CHECK(st.setup && !st.unlocked && st.visibility == REMOTE_VIS_HIDDEN);
}

TEST(recovery_reset_restore) {
    RemoteNetState st;
    RemoteError e;
    CHECK(remote_net_unlock(PW, &st, &e) == REMOTE_OK);
    CHECK(remote_net_confirm(PW, &e) == REMOTE_OK);
    char path[MAX_PATH * 3], code[64];
    wchar_t wpath[MAX_PATH * 2];
    fx_path(wpath, L"recovery.cnrec");
    WideCharToMultiByte(CP_UTF8, 0, wpath, -1, path, sizeof path, NULL, NULL);
    CHECK(remote_net_recovery(path, code, sizeof code, &e) == REMOTE_OK);
    CHECK(strlen(code) == 29 && code[5] == '-');
    CHECK(GetFileAttributesW(wpath) != INVALID_FILE_ATTRIBUTES);

    CHECK(remote_net_reset(&e) == REMOTE_OK);
    CHECK(!remote_net_identity_exists());
    CHECK(remote_net_status(&st, &e) == REMOTE_OK && !st.setup);

    /* A wrong code, a short password, a missing file. */
    CHECK(remote_net_restore(path, "AAAAA-AAAAA-AAAAA-AAAAA-AAAAA", "a new password!", &st, &e) == REMOTE_E_AUTH);
    CHECK(remote_net_restore(path, code, "short", &st, &e) == REMOTE_E_INVALID);
    CHECK(remote_net_restore("C:\\no\\such.cnrec", code, "a new password!", &st, &e) == REMOTE_E_NOT_FOUND);
    CHECK(!remote_net_identity_exists());

    /* The code in small letters and with spaces works too. */
    char loose[64];
    int n = 0;
    for (const char *p = code; *p && n < 62; p++) loose[n++] = *p == '-' ? ' ' : (char)tolower((unsigned char)*p);
    loose[n] = 0;
    int rc = remote_net_restore(path, loose, "a new password!", &st, &e);
    CHECK(rc == REMOTE_OK);
    if (rc != REMOTE_OK) printf("  restore: %d %s\n", rc, e.message);
    CHECK(st.setup && st.unlocked && strcmp(st.user, "Ana") == 0);
    CHECK(strcmp(st.fingerprint, fingerprint) == 0);   /* the same key: contacts know this identity */
    CHECK(remote_net_lock(&e) == REMOTE_OK);
    CHECK(remote_net_unlock(PW, &st, &e) == REMOTE_E_AUTH);
    CHECK(remote_net_unlock("a new password!", &st, &e) == REMOTE_OK);
}

/* A file that is not a recovery file. */
TEST(bad_recovery_file) {
    RemoteNetState st;
    RemoteError e;
    fx_file(L"bad.cnrec", "conqueror-recovery 1\nkdf 99999999 1 1\n");
    wchar_t w[MAX_PATH * 2];
    char path[MAX_PATH * 3];
    fx_path(w, L"bad.cnrec");
    WideCharToMultiByte(CP_UTF8, 0, w, -1, path, sizeof path, NULL, NULL);
    CHECK(remote_net_restore(path, "AAAAA", "a new password!", &st, &e) == REMOTE_E_INVALID);
}

/* Shares, permissions, guest codes and the sync settings through the pipe (milestone 9, task 3). The sessions
 * between two computers are in the Rust tests (remote/src/net/runtime.rs, shares_and_sync). */
TEST(shares) {
    RemoteNetState st;
    RemoteError e;
    RemoteShareList l;
    const char *pw = "a new password!";
    CHECK(remote_net_status(&st, &e) == REMOTE_OK);
    if (!st.unlocked) CHECK(remote_net_unlock(pw, &st, &e) == REMOTE_OK);
    CHECK(remote_net_shares(&l, &e) == REMOTE_OK && l.count == 0 && l.grant_count == 0 && !l.localsend);
    remote_net_shares_free(&l);
    wchar_t wdir[MAX_PATH * 2];
    char dir[MAX_PATH * 3];
    fx_dir(L"shared");
    fx_path(wdir, L"shared");
    WideCharToMultiByte(CP_UTF8, 0, wdir, -1, dir, sizeof dir, NULL, NULL);
    /* Sharing a folder is a change of who can connect: it needs the password again. */
    CHECK(remote_net_share_set("Fix", dir, &e) == REMOTE_E_NEEDS_PASSWORD);
    CHECK(remote_net_confirm(pw, &e) == REMOTE_OK);
    CHECK(remote_net_share_set("Fix", dir, &e) == REMOTE_OK);
    CHECK(remote_net_share_set("Gone", "C:\\no\\such\\folder", &e) == REMOTE_E_NOT_FOUND);
    CHECK(remote_net_share_set("a/b", dir, &e) == REMOTE_E_INVALID);
    const char *bo = "dev:0123456789abcdef0123456789abcdef";
    CHECK(remote_net_share_allow("Fix", bo, "Bo", REMOTE_PERM_WRITE, &e) == REMOTE_OK);
    CHECK(remote_net_share_allow("Nothing", bo, "Bo", REMOTE_PERM_READ, &e) == REMOTE_E_INVALID);
    CHECK(remote_net_share_allow("Fix", "dev:zz", "Bo", REMOTE_PERM_READ, &e) == REMOTE_E_INVALID);
    char code[64];
    CHECK(remote_net_guest_code("Fix", REMOTE_PERM_READ, code, sizeof code, &e) == REMOTE_OK);
    CHECK(strlen(code) == 11 && code[3] == ' ' && code[7] == ' ');
    CHECK(remote_net_shares(&l, &e) == REMOTE_OK);
    CHECK(l.count == 1 && !strcmp(l.shares[0].name, "Fix") && !strcmp(l.shares[0].root, dir));
    CHECK(l.grant_count == 1 && !strcmp(l.grants[0].who, bo) && l.grants[0].perm == REMOTE_PERM_WRITE);
    remote_net_shares_free(&l);
    /* The sync of a computer that is not paired, a progress record, an address with nothing there. */
    CHECK(remote_net_sync_set("0123456789abcdef0123456789abcdef", REMOTE_OPT_CLIP, "", &e) == REMOTE_E_NOT_FOUND);
    CHECK(remote_net_progress_put("film.mkv|1000", 5000, 9000, 1, &e) == REMOTE_OK);
    CHECK(remote_net_progress_put("bad\tkey", 1, 2, 3, &e) == REMOTE_E_INVALID);
    char name[160];
    CHECK(remote_net_add_address("127.0.0.1:1", name, sizeof name, &e) == REMOTE_E_OFFLINE);
    CHECK(remote_net_command("0123456789abcdef0123456789abcdef", ":play", &e) != REMOTE_OK);
    /* A notice with no paired computer goes nowhere. A text with a line break is refused. */
    CHECK(remote_net_notice("The clone is done", &e) == REMOTE_OK);
    CHECK(remote_net_notice("two\nlines", &e) == REMOTE_E_INVALID);
    CHECK(remote_net_notice("", &e) == REMOTE_E_INVALID);
    CHECK(remote_net_localsend(false, &e) == REMOTE_OK);
    /* The shares are in the file: a new process reads them. */
    remote_quit();
    CHECK(remote_net_unlock(pw, &st, &e) == REMOTE_OK);
    CHECK(remote_net_shares(&l, &e) == REMOTE_OK && l.count == 1 && l.grant_count == 1);
    remote_net_shares_free(&l);
    CHECK(remote_net_confirm(pw, &e) == REMOTE_OK);
    CHECK(remote_net_share_set("Fix", "", &e) == REMOTE_OK);
    CHECK(remote_net_shares(&l, &e) == REMOTE_OK && l.count == 0 && l.grant_count == 0);
    remote_net_shares_free(&l);
}

int main(int argc, char **argv) {
    if (argc < 2) { printf("usage: test_net <ConquerorRemote.exe>\n"); return 2; }
    wchar_t exe[MAX_PATH];
    MultiByteToWideChar(CP_UTF8, 0, argv[1], -1, exe, MAX_PATH);
    if (GetFileAttributesW(exe) == INVALID_FILE_ATTRIBUTES) { printf("no %s\n", argv[1]); return 2; }
    fx_begin(L"net");
    wchar_t dir[MAX_PATH * 2], env[MAX_PATH * 2 + 32];
    fx_path(dir, L"net");
    _snwprintf(env, sizeof env / sizeof env[0], L"CONQUEROR_NET_DIR=%ls", dir);
    _wputenv(env);   /* the process inherits it */
    remote_configure(exe, NULL);
    RUN(no_identity);
    RUN(input_checks);
    RUN(setup);
    RUN(lock_unlock);
    RUN(changes_need_password);
    RUN(recovery_reset_restore);
    RUN(bad_recovery_file);
    RUN(shares);
    remote_quit();
    fx_end();
    return TEST_EXIT();
}
