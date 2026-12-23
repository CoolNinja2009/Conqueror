/* test_servers.c: the remote client and ConquerorRemote against a real server. tools/linux/servers/run.sh starts the servers and
 * runs it. It is not in ctest: it needs containers.
 *
 * test_servers <ConquerorRemote> <address> <folder on the server for the test>. The user is "ana", the password "fixture-pass". */
#include "test.h"
#include "remote.h"
#include "plat.h"

#include <stdlib.h>
#include <string.h>

static const char *url, *base;
static uint32_t loc;
static RemoteError e;

#define OK(call) do { int rc_ = (call); if (rc_) printf("  %s: %d %s\n", #call, rc_, e.message); CHECK(rc_ == REMOTE_OK); } while (0)

static const char *at(const char *name) {
    static char p[4][300];
    static int k;
    k = (k + 1) & 3;
    snprintf(p[k], sizeof p[k], "%s/%s", base, name);
    return p[k];
}

TEST(sign_in) {
    RemoteOpened o;
    int rc = remote_open(url, &o, &e);
    if (rc == REMOTE_E_NEEDS_TRUST) {
        CHECK(!strncmp(o.fingerprint, "SHA256:", 7) && !o.changed);
        OK(remote_trust_host_key(url, o.fingerprint, &e));
        rc = remote_open(url, &o, &e);
    }
    CHECK(rc == REMOTE_E_NEEDS_AUTH);
    OK(remote_set_credential(url, "ana", "wrong", false, &e));
    CHECK(remote_open(url, &o, &e) == REMOTE_E_NEEDS_AUTH);
    OK(remote_set_credential(url, "ana", "fixture-pass", false, &e));
    OK(remote_open(url, &o, &e));
    printf("  %s, home %s, abilities %x\n", o.display, o.home, o.caps);
    loc = o.loc;
}

static uint8_t *big;
enum { BIG = 3 * 1024 * 1024 + 77 };
static uint64_t got;
static bool same;
static bool sink(const void *data, uint32_t n, uint64_t offset, void *user) {
    (void)user;
    if (offset + n > BIG || memcmp(big + offset, data, n)) same = false;
    got += n;
    return true;
}

TEST(files) {
    uint64_t size = 0;
    OK(remote_mkdir(loc, at("new folder"), &e));
    OK(remote_write(loc, at("new folder/\xc3\xa4 \xe6\x97\xa5.txt"), 0, REMOTE_W_BEGIN | REMOTE_W_END, "hello", 5, &size, &e));
    big = malloc(BIG);
    for (int i = 0; i < BIG; i++) big[i] = (uint8_t)(i * 7 + i / 251);
    for (uint32_t p = 0; p < BIG; p += REMOTE_CHUNK) {
        uint32_t n = BIG - p < REMOTE_CHUNK ? BIG - p : REMOTE_CHUNK;
        OK(remote_write(loc, at("new folder/big.bin"), p, (uint8_t)((p ? 0 : REMOTE_W_BEGIN) | (p + n == BIG ? REMOTE_W_END : 0)), big + p, n, &size, &e));
    }
    RemoteListing l;
    OK(remote_list(loc, at("new folder"), &l, &e));
    CHECK(l.count == 2);
    int seen = 0;
    for (int i = 0; i < l.count; i++) {
        if (!strcmp(l.items[i].name, "big.bin")) seen += l.items[i].size == BIG && l.items[i].kind == REMOTE_FILE;
        if (!strcmp(l.items[i].name, "\xc3\xa4 \xe6\x97\xa5.txt")) seen += l.items[i].size == 5;
    }
    CHECK(seen == 2);
    remote_listing_free(&l);
    got = 0; same = true;
    OK(remote_read(loc, at("new folder/big.bin"), 0, UINT64_MAX, sink, NULL, &e));
    CHECK(got == BIG && same);
    got = 0;
    OK(remote_read(loc, at("new folder/big.bin"), 2000000, 1000, sink, NULL, &e));
    CHECK(got == 1000 && same);
    free(big);
}

TEST(changes) {
    RemoteEntry x;
    char name[300];
    OK(remote_rename(loc, at("new folder/big.bin"), at("new folder/moved.bin"), &e));
    OK(remote_stat(loc, at("new folder/moved.bin"), &x, name, sizeof name, &e));
    CHECK(x.size == BIG);
    CHECK(remote_stat(loc, at("new folder/big.bin"), &x, name, sizeof name, &e) == REMOTE_E_NOT_FOUND);
    OK(remote_delete(loc, at("new folder"), true, &e));
    CHECK(remote_stat(loc, at("new folder"), &x, name, sizeof name, &e) == REMOTE_E_NOT_FOUND);
    OK(remote_forget_credential(url, &e));
}

int main(int argc, char **argv) {
    if (argc < 4) return 2;
    wchar_t exe[1024];
    plat_utf8_to_utf16(argv[1], -1, exe, 1024);
    url = argv[2]; base = argv[3];
    printf("%s\n", url);
    remote_configure(exe, NULL);
    RUN(sign_in);
    RUN(files);
    RUN(changes);
    remote_quit();
    return TEST_EXIT();
}
