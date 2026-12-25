/* test-text: as it is
 * test_rodrives.c: the read-only drives of src/rodrives.c, through the calls of remote.c. The disks and the answers are in memory:
 * no test opens a disk or starts a program. */
#include "test.h"

#include <stdlib.h>

#include "ops.h"
#include "remote.h"
#include "remoteview.h"
#include "rodrives.h"
#include "rpath.h"

#define APFS "7c3457ef-0000-11aa-aa11-00306543ecac"
#define EXT "0fc63daf-8483-4772-8e79-3d69d8477de4"

static bool have_rights = true;
static int calls, reads;
static void *last_owner;
static char last_args[600];
static const char *fault;                    /* the code of an error in the place of each answer */
static bool cut;                             /* the reader gives less than the file has */

static bool rights(void) { return have_rights; }

/* "abcdef" in a folder with some names. A file has 10 bytes: "0123456789". */
static DiskRead *reader(const char *op, const DiskInfo *d, const DiskPartInfo *p, const char *args, void *owner) {
    (void)d;
    (void)p;
    calls++;
    if (owner) { last_owner = owner; have_rights = true; }
    snprintf(last_args, sizeof last_args, "%s", args);
    static char error[200];
    if (fault) {
        snprintf(error, sizeof error, "{\"event\":\"error\",\"code\":\"%s\",\"message\":\"Encrypted.\"}", fault);
        const char *e[] = { error };
        return disk_read_canned(e, 1, 0, NULL);
    }
    if (!strcmp(op, "fs_read")) {
        reads++;
        if (cut) {
            const char *l[] = { "{\"event\":\"done\",\"kind\":\"file\",\"size\":10}" };
            return disk_read_canned(l, 1, 0, NULL);
        }
        if (strstr(args, "\"offset\":4,\"length\":3}")) {
            const char *l[] = { "{\"event\":\"row\",\"offset\":4,\"data\":\"NDU2\"}", "{\"event\":\"done\",\"kind\":\"file\",\"size\":10}" };
            return disk_read_canned(l, 2, 0, NULL);
        }
        const char *l[] = { "{\"event\":\"row\",\"offset\":0,\"data\":\"MDEyMzQ1\"}", "{\"event\":\"row\",\"offset\":6,\"data\":\"Njc4OQ==\"}", "{\"event\":\"done\",\"kind\":\"file\",\"size\":10}" };
        return disk_read_canned(l, 3, 0, NULL);
    }
    if (strstr(args, "Photos")) {
        const char *in[] = { "{\"event\":\"row\",\"name\":\"b.txt\",\"kind\":\"file\",\"size\":10,\"time\":1600000000000}", "{\"event\":\"done\",\"total\":1,\"fs\":\"apfs\"}" };
        return disk_read_canned(in, 2, 0, NULL);
    }
    const char *l[] = {
        "{\"event\":\"row\",\"name\":\"Photos\",\"kind\":\"folder\",\"size\":0,\"time\":1000}",
        "{\"event\":\"row\",\"name\":\"a.txt\",\"kind\":\"file\",\"size\":10,\"time\":2000}",
        "{\"event\":\"row\",\"name\":\".hidden\",\"kind\":\"file\",\"size\":1,\"time\":0}",
        "{\"event\":\"row\",\"name\":\"to a\",\"kind\":\"link\",\"size\":5,\"time\":0}",
        "{\"event\":\"row\",\"name\":\"bad\\\\name\",\"kind\":\"file\",\"size\":1,\"time\":0}",
        "{\"event\":\"row\",\"name\":\"..\",\"kind\":\"folder\",\"size\":0,\"time\":0}",
        "{\"event\":\"done\",\"total\":6,\"fs\":\"apfs\",\"note\":\"Snapshots are not shown.\"}",
    };
    return disk_read_canned(l, 7, 0, NULL);
}

static DiskPartInfo parts[4];
static DiskInfo disks[1];
static DiskList list = { .disks = disks, .count = 1 };

static void fill(void) {
    memset(parts, 0, sizeof parts);
    memset(disks, 0, sizeof disks);
    for (int i = 0; i < 4; i++) {
        parts[i].number = i + 1;
        parts[i].start = 1048576ull + (uint64_t)i * (1ull << 30);
        parts[i].length = 1ull << 30;
        parts[i].kind = DISK_PART_DATA;
        snprintf(parts[i].guid, sizeof parts[i].guid, "00000000-0000-4000-8000-00000000000%d", i);
    }
    strcpy(parts[0].type, APFS);
    strcpy(parts[0].label, "Mac backup");
    strcpy(parts[1].type, EXT);
    strcpy(parts[2].type, "ebd0a0a2-b9e5-4433-87c0-68b6b72699c7");      /* a normal drive of Windows */
    strcpy(parts[2].fs, "NTFS");
    strcpy(parts[2].mount, "E:");
    strcpy(parts[3].type, "c12a7328-f81f-11d2-ba4b-00a0c93ec93b");      /* EFI */
    parts[3].kind = DISK_PART_EFI;
    disks[0].style = DISK_GPT;
    disks[0].removable = true;
    disks[0].size = 8ull << 30;
    strcpy(disks[0].path, "test:");
    strcpy(disks[0].model, "Samsung T7");
    disks[0].parts = parts;
    disks[0].n_parts = 4;
}

static RoDrive mac;

TEST(which_drives) {
    fill();
    CHECK(rodrives_set(&list));
    CHECK(!rodrives_set(&list));             /* the same list changes nothing */
    RoDrive d[RODRIVES_MAX];
    int n = rodrives_get(d, RODRIVES_MAX);
    CHECK(n == 2);
    CHECK(n > 0 && strstr(d[0].name, "Mac backup") != NULL);
    CHECK(n > 0 && d[0].removable && d[0].size == 1ull << 30);
    CHECK(n > 1 && d[1].name[0] && strcmp(d[0].url, d[1].url) != 0);
    mac = d[0];
    CHECK(rodrives_find(mac.url, &d[1]));
    wchar_t p[200];
    CHECK(rpath_join(mac.url, "/", p, 200) && rpath_is_remote(p) && rpath_is_drive(p));
    CHECK(!rpath_is_drive(L"sftp://a/b") && !rpath_is_drive(L"C:\\drive"));
}

/* A foreign file system in a partition with a type of Windows, and on a disk without a table. */
TEST(types_of_windows) {
    fill();
    CHECK(!rodrives_wanted(&disks[0], &parts[2], NULL));                /* NTFS with a letter */
    parts[2].mount[0] = 0;
    CHECK(!rodrives_wanted(&disks[0], &parts[2], NULL));                /* and without one */
    strcpy(parts[2].fs, "RAW");
#ifdef _WIN32
    CHECK(rodrives_wanted(&disks[0], &parts[2], NULL));
    DiskPartInfo home = { .length = 1 << 20, .type = "933AC7E1-2EB4-4F13-B844-0E14E2AEF915" };
    const char *name = "";
    CHECK(rodrives_wanted(&disks[0], &home, &name) && !strcmp(name, "Linux"));
    parts[2].locked = true;
    CHECK(!rodrives_wanted(&disks[0], &parts[2], NULL));                /* BitLocker */
    DiskInfo d = { .style = DISK_BLANK, .size = 4ull << 30, .model = "Stick" };
    DiskList l = { .disks = &d, .count = 1 };
    RoDrive r;
    CHECK(rodrives_set(&l) && rodrives_get(&r, 1) == 1 && r.size == d.size);
    d.style = DISK_OTHER;
    CHECK(rodrives_set(&l) && rodrives_get(&r, 1) == 0);                /* a normal volume */
    d.raw_volume = true;
    CHECK(rodrives_set(&l) && rodrives_get(&r, 1) == 1);
#endif
    fill();
    CHECK(rodrives_set(&list));
}

TEST(rights_come_with_a_click) {
    RemoteOpened o;
    RemoteError e;
    have_rights = false;
    calls = 0;
    CHECK(remote_open(mac.url, &o, &e) == REMOTE_E_NEEDS_RIGHTS);
    CHECK(calls == 0);                       /* no question without a click */
    int me;
    rodrives_allow(&me);
    CHECK(remote_open(mac.url, &o, &e) == REMOTE_OK);
    CHECK(last_owner == &me);
    CHECK((o.loc & RODRIVE_LOC) != 0);
    have_rights = false;
    CHECK(remote_open(mac.url, &o, &e) == REMOTE_E_NEEDS_RIGHTS);       /* one click, one question */
    have_rights = true;
    CHECK(remote_open("drive://nothing", &o, &e) == REMOTE_E_OFFLINE);
}

TEST(list_and_stat) {
    RemoteOpened o;
    RemoteError e;
    CHECK(remote_open(mac.url, &o, &e) == REMOTE_OK);
    RoDrive d;
    CHECK(rodrives_find(mac.url, &d) && !strcmp(d.fs, "APFS") && !strcmp(d.note, "Snapshots are not shown."));
    RemoteListing l;
    CHECK(remote_list(o.loc, "/", &l, &e) == REMOTE_OK);
#ifdef _WIN32
    CHECK(l.count == 4);                     /* no name with the separator, and not ".." */
#else
    CHECK(l.count == 5);
#endif
    if (l.count >= 4) {
        CHECK(!strcmp(l.items[0].name, "Photos") && l.items[0].kind == REMOTE_DIR);
        CHECK(!strcmp(l.items[1].name, "a.txt") && l.items[1].kind == REMOTE_FILE && l.items[1].size == 10 && l.items[1].mtime_ms == 2000);
        CHECK((l.items[2].flags & REMOTE_F_HIDDEN) != 0);
        CHECK(l.items[3].kind == REMOTE_LINK);
    }
    remote_listing_free(&l);
    int before = calls;
    RemoteEntry s;
    char name[300];
    CHECK(rodrive_stat(o.loc, "/a.txt", &s, name, sizeof name, &e) == REMOTE_OK && s.size == 10 && !strcmp(name, "a.txt"));
    CHECK(rodrive_stat(o.loc, "/b.txt", &s, name, sizeof name, &e) == REMOTE_E_NOT_FOUND);
    CHECK(rodrive_stat(o.loc, "/", &s, name, sizeof name, &e) == REMOTE_OK && s.kind == REMOTE_DIR);
    CHECK(calls == before);                  /* from the cache */
    CHECK(remote_list(o.loc, "/A \"b\"", &l, &e) == REMOTE_OK);
    CHECK(strstr(last_args, "/A \\\"b\\\"") != NULL);                  /* the name is safe in the request */
    remote_listing_free(&l);
}

static char got[64];
static size_t got_n;
static bool sink(const void *data, uint32_t n, uint64_t offset, void *user) {
    (void)offset;
    if (user) return false;
    if (got_n + n < sizeof got) { memcpy(got + got_n, data, n); got_n += n; got[got_n] = 0; }
    return true;
}

TEST(read_a_file) {
    RemoteOpened o;
    RemoteError e;
    CHECK(remote_open(mac.url, &o, &e) == REMOTE_OK);
    got_n = 0;
    CHECK(rodrive_read(o.loc, "/a.txt", 0, UINT64_MAX, sink, NULL, &e) == REMOTE_OK);
    CHECK(got_n == 10 && !strcmp(got, "0123456789"));
    got_n = 0;
    CHECK(rodrive_read(o.loc, "/a.txt", 4, 3, sink, NULL, &e) == REMOTE_OK);
    CHECK(got_n == 3 && !strcmp(got, "456"));
    CHECK(rodrive_read(o.loc, "/a.txt", 0, 10, sink, got, &e) == REMOTE_E_CANCELLED);
    cut = true;
    reads = 0;
    CHECK(rodrive_read(o.loc, "/a.txt", 0, 10, sink, NULL, &e) == REMOTE_E_PROTOCOL);      /* a short file is not a good copy */
    CHECK(reads == 1);
    cut = false;
}

TEST(no_change) {
    RemoteOpened o;
    RemoteError e;
    CHECK(remote_open(mac.url, &o, &e) == REMOTE_OK);
    int before = calls;
    CHECK(remote_mkdir(o.loc, "/new", &e) == REMOTE_E_READ_ONLY);
    CHECK(calls == before);
}

static OpsResult copy(const char *name, bool move) {
    char inner[60];
    wchar_t from[300], to[MAX_PATH * 2];
    snprintf(inner, sizeof inner, "/%s", name);
    CHECK(rpath_join(mac.url, inner, from, 300));
    fx_path(to, L"to");
    const wchar_t *p[] = { from }, *d[] = { to };
    OpsResult res = { 0 };
    OpsJob *j = ops_transfer(p, d, NULL, 1, move, OPS_REPLACE, NULL, NULL);
    for (int i = 0; j && i < 4000 && !ops_finished(j, &res); i++) Sleep(5);
    if (j) ops_free(j);
    return res;
}
static bool same(const wchar_t *rel) {
    wchar_t p[MAX_PATH * 2];
    char b[32] = "";
    fx_path(p, rel);
    FILE *f = _wfopen(p, L"rb");
    if (!f) return false;
    size_t n = fread(b, 1, sizeof b, f);
    fclose(f);
    return n == 10 && !memcmp(b, "0123456789", 10);
}

/* The copy engine of the app, from a drive to a real folder. */
TEST(copy_to_a_folder) {
    fx_begin(L"rodrives");
    fx_dir(L"to");
    wchar_t top[200];                        /* a copy uses the connection that a tab opened */
    CHECK(rpath_join(mac.url, "/", top, 200));
    RemoteView *v = remoteview_of(top, true);
    for (int i = 0; v && v->state != RV_READY && i < 1000; i++) { remoteview_update(); Sleep(5); }
    CHECK(v && v->state == RV_READY);
    copy("a.txt", false);
    CHECK(same(L"to\\a.txt"));
    copy("Photos", false);
    CHECK(same(L"to\\Photos\\b.txt"));
#ifdef _WIN32
    wchar_t p[MAX_PATH * 2];
    WIN32_FILE_ATTRIBUTE_DATA a = { 0 };
    fx_path(p, L"to\\Photos\\b.txt");
    CHECK(GetFileAttributesExW(p, GetFileExInfoStandard, &a));
    uint64_t t = (uint64_t)a.ftLastWriteTime.dwHighDateTime << 32 | a.ftLastWriteTime.dwLowDateTime;
    CHECK(t == 1600000000000ull * 10000 + 116444736000000000ull);       /* the date of the file on the drive */
#endif
    cut = true;                              /* the drive gives less than the file has: no file, and no part of one */
    fx_dir(L"to\\x");
    wchar_t old[MAX_PATH * 2];
    fx_path(old, L"to\\a.txt");
    DeleteFileW(old);
    copy("a.txt", false);
    CHECK(!same(L"to\\a.txt") && GetFileAttributesW(old) == INVALID_FILE_ATTRIBUTES);
    cut = false;
    fx_end();
}

TEST(errors_and_unplug) {
    RemoteOpened o;
    RemoteError e;
    fault = "unsupported";
    CHECK(remote_open(mac.url, &o, &e) == REMOTE_E_UNSUPPORTED && !strcmp(e.message, "Encrypted."));      /* the words of the reader */
    fault = "cancelled";
    CHECK(remote_open(mac.url, &o, &e) == REMOTE_E_NEEDS_RIGHTS);
    fault = NULL;
    CHECK(remote_open(mac.url, &o, &e) == REMOTE_OK);
    DiskList none = { 0 };
    CHECK(rodrives_set(&none));
    RemoteListing l;
    CHECK(remote_list(o.loc, "/", &l, &e) == REMOTE_E_NO_LOCATION);
    fill();
    CHECK(rodrives_set(&list));
    RoDrive d;
    CHECK(rodrives_find(mac.url, &d));       /* the same path after a new connection */
    CHECK(remote_list(o.loc, "/", &l, &e) == REMOTE_E_NO_LOCATION);     /* but the disk can have new content: open it again */
    CHECK(remote_open(mac.url, &o, &e) == REMOTE_OK);
}

int main(void) {
    rodrives_reader(reader, rights);
    RUN(which_drives);
    RUN(types_of_windows);
    RUN(rights_come_with_a_click);
    RUN(list_and_stat);
    RUN(read_a_file);
    RUN(no_change);
    RUN(copy_to_a_folder);
    RUN(errors_and_unplug);
    rodrives_quit();
    return TEST_EXIT();
}
