/* test_image_remote.c: an image to a remote location and back (src/image_remote.c). The location is a false one in memory, the image is a
 * file in a disposable folder. With the path of ConquerorRemote.exe as an argument, the same goes through the real program to a
 * test:// location in that folder. */
#include "test.h"

#include <stdlib.h>

#include "image_remote.h"
#include "util.h"

typedef struct Item { char path[512]; uint8_t *data; uint64_t n; bool folder; } Item;
static struct {
    Item v[64];
    int n, writes, fail_after, bad_write, short_read;       /* fail_after: the write with this number fails. bad_write: it stores a wrong byte */
    RiJob *stop;
    int stop_after;
} F;

static Item *item(const char *path, bool make) {
    for (int i = 0; i < F.n; i++) if (!strcmp(F.v[i].path, path)) return &F.v[i];
    if (!make) return NULL;
    Item *x = &F.v[F.n++];
    memset(x, 0, sizeof *x);
    snprintf(x->path, sizeof x->path, "%s", path);
    return x;
}
static int f_stat(void *c, const char *path, uint64_t *size, bool *folder, RemoteError *err) {
    (void)c; (void)err;
    Item *x = item(path, false);
    if (!x) return REMOTE_E_NOT_FOUND;
    *size = x->n; *folder = x->folder;
    return REMOTE_OK;
}
static int f_mkdir(void *c, const char *path, RemoteError *err) {
    (void)c; (void)err;
    if (item(path, false)) return REMOTE_E_EXISTS;
    item(path, true)->folder = true;
    return REMOTE_OK;
}
static int f_write(void *c, const char *path, uint64_t off, uint8_t flags, const void *d, uint32_t n, uint64_t *size, RemoteError *err) {
    (void)c;
    F.writes++;
    if (F.fail_after && F.writes >= F.fail_after) { snprintf(err->message, sizeof err->message, "The server went away."); return REMOTE_E_OFFLINE; }
    Item *x = item(path, true);
    if (flags & REMOTE_W_BEGIN) x->n = 0;
    if (off != x->n) { *size = x->n; return REMOTE_OK; }
    x->data = realloc(x->data, (size_t)(x->n + n + 1));
    memcpy(x->data + x->n, d, n);
    x->n += n;
    if (F.bad_write == F.writes) x->data[x->n - 1] ^= 1;
    *size = x->n;
    if (F.stop && F.writes >= F.stop_after) plat_atomic_set(&F.stop->stop, 1);
    return REMOTE_OK;
}
static int f_read(void *c, const char *path, uint64_t off, uint64_t len, RemoteSink sink, void *user, RemoteError *err) {
    (void)c; (void)err;
    Item *x = item(path, false);
    if (!x) return REMOTE_E_NOT_FOUND;
    uint64_t n = off < x->n ? x->n - off : 0;
    if (n > len) n = len;
    if (F.short_read && n) n--;
    return !n || sink(x->data + off, (uint32_t)n, off, user) ? REMOTE_OK : REMOTE_E_CANCELLED;
}
static int f_remove(void *c, const char *path, RemoteError *err) { (void)c; (void)path; (void)err; return REMOTE_OK; }
static const RiFar far_ = { NULL, f_stat, f_mkdir, f_write, f_read, f_remove };

static void reset(void) {
    for (int i = 0; i < F.n; i++) free(F.v[i].data);
    memset(&F, 0, sizeof F);
}
static char *u8_of(const wchar_t *rel) { wchar_t p[MAX_PATH * 2]; fx_path(p, rel); return u8_dup_w(p); }
static bool there(const wchar_t *rel) { wchar_t p[MAX_PATH * 2]; fx_path(p, rel); return GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES; }
static const char DATA[] = "0123456789abcdefghijklmnopqrstuvwxyz-ABCDEFGHIJKLMNOPQRSTUVWXYZ!";      /* 64 bytes: 3 parts of 24 */
static RiJob job(void) { RiJob j = { 0 }; j.part = 24; return j; }
static bool up(RiJob *j) {
    char *a = u8_of(L"disk.cqimg");
    const char *files[1] = { a };
    bool ok = ri_up(&far_, files, 1, "/backup", j);
    free(a);
    return ok;
}
#define FOLDER "/backup/disk.cqimg.cqremote"

TEST(up_and_down) {
    reset();
    fx_file(L"disk.cqimg", DATA);
    RiJob j = job();
    bool r = up(&j);
    if (!r) printf("  error: %s\n", j.error);
    CHECK(r && !j.error[0]);
    CHECK(item(FOLDER "/f00-p000000", false) && item(FOLDER "/f00-p000002", false)->n == 16 && item(FOLDER "/index.json", false));
    CHECK(there(L"disk.cqimg") && !j.removed);
    /* a second time sends nothing */
    int writes = F.writes;
    j = job();
    CHECK(up(&j) && F.writes == writes);
    char *to = u8_of(L"back");
    fx_dir(L"back");
    j = job();
    CHECK(ri_down(&far_, FOLDER, to, &j) && !j.error[0] && there(L"back\\disk.cqimg") && !there(L"back\\disk.cqimg.cqpart"));
    wchar_t p[MAX_PATH * 2];
    fx_path(p, L"back\\disk.cqimg");
    HANDLE h = CreateFileW(p, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    char got[128] = "";
    DWORD n = 0;
    ReadFile(h, got, sizeof got, &n, NULL);
    CloseHandle(h);
    CHECK(n == 64 && !memcmp(got, DATA, 64));
    /* another file of the user with this name stays */
    fx_file(L"back\\disk.cqimg", "mine");
    j = job();
    CHECK(!ri_down(&far_, FOLDER, to, &j) && j.error[0]);
    free(to);
}

TEST(stop_and_go_on) {
    reset();
    fx_file(L"disk.cqimg", DATA);
    RiJob j = job();
    F.stop = &j;
    F.stop_after = 2;
    j.remove_local = true;
    CHECK(!up(&j) && !j.error[0] && there(L"disk.cqimg") && !item(FOLDER "/index.json", false));
    F.stop = NULL;
    int before = F.writes;
    j = job();
    j.remove_local = true;
    CHECK(up(&j) && j.removed && !there(L"disk.cqimg"));
    CHECK(F.writes - before == 2);          /* the last part and the index: the two good parts are not sent again */
}

TEST(errors_keep_the_file) {
    reset();
    fx_file(L"disk.cqimg", DATA);
    RiJob j = job();
    j.remove_local = true;
    F.fail_after = 2;
    CHECK(!up(&j) && !strcmp(j.error, "The server went away.") && there(L"disk.cqimg"));
    /* a part that arrives wrong is sent again, and the second copy is right */
    reset();
    F.bad_write = 1;
    j = job();
    CHECK(up(&j) && F.writes == 5);
    reset();
    F.short_read = 1;
    j = job();
    j.remove_local = true;
    CHECK(!up(&j) && j.error[0] && there(L"disk.cqimg") && !item(FOLDER "/index.json", false));
}

TEST(another_image_stays) {
    reset();
    fx_file(L"disk.cqimg", DATA);
    RiJob j = job();
    CHECK(up(&j));
    char other[65];
    memcpy(other, DATA, 65);
    other[3] = '*';
    fx_file(L"disk.cqimg", other);
    j = job();
    CHECK(!up(&j) && strstr(j.error, "Another image"));
    CHECK(item(FOLDER "/f00-p000000", false)->data[3] == '3');
    fx_file(L"disk.cqimg", "short");
    j = job();
    CHECK(!up(&j) && strstr(j.error, "Another image"));
}

TEST(bad_index) {
    static const char *const bad[] = {
        "{}", "{\"conqueror_remote_image\":1,\"part\":24,\"files\":[{\"name\":\"..\\\\x\",\"size\":\"0\",\"parts\":[]}]}",
        "{\"conqueror_remote_image\":1,\"part\":24,\"files\":[{\"name\":\"a/b\",\"size\":\"0\",\"parts\":[]}]}",
        "{\"conqueror_remote_image\":1,\"part\":24,\"files\":[{\"name\":\"a\",\"size\":\"99\",\"parts\":[]}]}",
        "{\"conqueror_remote_image\":1,\"part\":1,\"files\":[{\"name\":\"a\",\"size\":\"0\",\"parts\":[]}]}",
        "{\"conqueror_remote_image\":1,\"part\":24,\"files\":[{\"name\":\"a\",\"size\":\"999999999999999999\",\"parts\":[]}]}",
        "{\"conqueror_remote_image\":1,\"part\":24,\"files\":[{\"name\":\"nul.cqimg\",\"size\":\"0\",\"parts\":[]}]}",
        "{\"conqueror_remote_image\":1,\"part\":24,\"files\":[{\"name\":\"COM1\",\"size\":\"0\",\"parts\":[]}]}",
        /* Windows has one file for both names: the second one would count as here, without a check */
        "{\"conqueror_remote_image\":1,\"part\":24,\"files\":[{\"name\":\"a.img\",\"size\":\"0\",\"parts\":[]},{\"name\":\"A.IMG\",\"size\":\"0\",\"parts\":[]}]}",
        "not json",
    };
    char *to = u8_of(L"");
    for (int i = 0; i < (int)(sizeof bad / sizeof *bad); i++) {
        reset();
        Item *x = item(FOLDER "/index.json", true);
        x->n = strlen(bad[i]);
        x->data = malloc((size_t)x->n + 1);
        memcpy(x->data, bad[i], (size_t)x->n + 1);
        RiJob j = job();
        CHECK(!ri_down(&far_, FOLDER, to, &j) && j.error[0]);
    }
    reset();
    RiJob j = job();
    CHECK(!ri_down(&far_, FOLDER, to, &j) && j.error[0]);
    free(to);
}

static void real(const char *arg) {
    wchar_t exe[MAX_PATH], p[MAX_PATH * 2];
    MultiByteToWideChar(CP_UTF8, 0, arg, -1, exe, MAX_PATH);
    fx_dir(L"far");
    fx_dir(L"got");
    fx_path(p, L"far");
    remote_configure(exe, p);
    RemoteOpened o;
    RemoteError e = { 0 };
    CHECK(remote_open("test://", &o, &e) == REMOTE_OK);
    RiFar server = ri_far(&o.loc);
    /* 2.5 MB in parts of 1.25 MB: more than one chunk for each part */
    wchar_t src[MAX_PATH * 2];
    fx_path(src, L"big.cqimg");
    static uint8_t data[2621440], back[2621440];
    for (size_t i = 0; i < sizeof data; i++) data[i] = (uint8_t)(i * 31 + (i >> 11));
    HANDLE h = CreateFileW(src, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    DWORD n = 0;
    WriteFile(h, data, sizeof data, &n, NULL);
    CloseHandle(h);
    char *a = u8_of(L"big.cqimg"), *to = u8_of(L"got");
    const char *files[1] = { a };
    RiJob j = { 0 };
    j.part = 1310720;
    j.remove_local = true;
    bool ok = ri_up(&server, files, 1, "/", &j);
    if (!ok) printf("  error: %s\n", j.error);
    CHECK(ok && j.removed && !there(L"big.cqimg") && there(L"far\\big.cqimg.cqremote\\index.json") && there(L"far\\big.cqimg.cqremote\\f00-p000001"));
    j.remove_local = false;
    ok = ri_down(&server, "/big.cqimg.cqremote", to, &j);
    if (!ok) printf("  error: %s\n", j.error);
    fx_path(src, L"got\\big.cqimg");
    h = CreateFileW(src, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    ReadFile(h, back, sizeof back, &n, NULL);
    CloseHandle(h);
    CHECK(ok && n == sizeof data && !memcmp(data, back, sizeof data));
    remote_close(o.loc);
    remote_quit();
    free(a);
    free(to);
}

int main(int argc, char **argv) {
    fx_begin(L"image-remote");
    if (argc > 1) real(argv[1]);
    RUN(up_and_down);
    RUN(stop_and_go_on);
    RUN(errors_keep_the_file);
    RUN(another_image_stays);
    RUN(bad_index);
    reset();
    fx_end();
    return TEST_EXIT();
}
