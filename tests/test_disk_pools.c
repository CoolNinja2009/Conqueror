/* test_disk_pools.c: the list of RAIDs, volume groups, Btrfs, ZFS and folders, what the user can do with them, and the requests. */
/* test-text: as it is */
#include "test.h"

#include <stdlib.h>
#include <string.h>

#include "disk_pools.h"

#define GIB (1024ull * 1024 * 1024)
#define CHECK_STR(is, want) do { const char *is_ = (is); bool ok_ = is_ && !strcmp(is_, want); if (!ok_) printf("  is: %s\n", is_ ? is_ : "(null)"); CHECK(ok_); } while (0)
static JsonNode *js(const char *s) { return json_parse(s, strlen(s)); }
static void row(PoolList *l, const char *s) { JsonNode *o = js(s); CHECK(o != NULL); pool_row(l, o); json_free(o); }
static void end(PoolList *l, const char *s) { JsonNode *o = js(s); CHECK(pool_done(l, o)); json_free(o); }
#define TOOLS "{\"event\":\"done\",\"tools\":{\"mdadm\":true,\"lvm\":true,\"btrfs\":true,\"zfs\":true,\"ext4\":true,\"xfs\":false},\"problems\":[]}"

static void fill(PoolList *l) {
    pool_free(l);
    row(l, "{\"kind\":\"folder\",\"uuid\":\"12-ab\",\"folder\":\"/mnt/music\",\"fs\":\"ext4\",\"mounted\":false,\"here\":false}");
    row(l, "{\"kind\":\"sub\",\"fs\":\"f1\",\"sub\":256,\"parent\":5,\"uuid\":\"s1\",\"path\":\"docs\",\"snapshot\":false,\"read_only\":false,\"default\":false,\"points\":[]}");
    row(l, "{\"kind\":\"sub\",\"fs\":\"f1\",\"sub\":257,\"parent\":256,\"uuid\":\"s2\",\"path\":\"docs/.snapshots/monday\",\"snapshot\":true,\"read_only\":true,\"default\":false,\"points\":[]}");
    row(l, "{\"kind\":\"lv\",\"uuid\":\"v1\",\"group\":\"g1\",\"name\":\"data\",\"path\":\"/dev/vg/data\",\"size\":53687091200,\"fs\":\"ext4\",\"origin\":\"\",\"snapshot\":false,\"plain\":true,\"broken\":false,\"merging\":false,\"used\":null,\"snapshots\":0,\"points\":[\"/mnt/a\",\"/mnt/b\"]}");
    row(l, "{\"kind\":\"lv\",\"uuid\":\"v2\",\"group\":\"g1\",\"name\":\"old\",\"path\":\"/dev/vg/old\",\"size\":10737418240,\"fs\":\"\",\"origin\":\"v3\",\"snapshot\":true,\"plain\":false,\"broken\":false,\"merging\":false,\"used\":12.5,\"snapshots\":0,\"points\":[]}");
    row(l, "{\"kind\":\"lv\",\"uuid\":\"v3\",\"group\":\"g1\",\"name\":\"web\",\"path\":\"/dev/vg/web\",\"size\":10737418240,\"fs\":\"xfs\",\"origin\":\"\",\"snapshot\":false,\"plain\":false,\"broken\":false,\"merging\":false,\"used\":null,\"snapshots\":1,\"points\":[]}");
    row(l, "{\"kind\":\"lv\",\"uuid\":\"lost\",\"group\":\"g9\",\"name\":\"no group\",\"path\":\"\",\"size\":1,\"fs\":\"\",\"points\":[]}");
    row(l, "{\"kind\":\"btrfs\",\"uuid\":\"f1\",\"label\":\"Photos\",\"size\":2000000000000,\"devices\":[\"sdf1\"],\"points\":[\"/mnt/p\"],\"system\":false,\"scrub\":{\"state\":\"running\",\"percent\":23.28,\"errors\":\"\"},\"balance\":{\"state\":\"\",\"percent\":-1}}");
    row(l, "{\"kind\":\"vg\",\"uuid\":\"g1\",\"name\":\"vg\",\"size\":107374182400,\"free\":42949672960,\"extent\":4194304,\"missing\":0,\"disks\":[{\"dev\":\"/dev/sdz1\"}],\"system\":false}");
    row(l, "{\"kind\":\"zpool\",\"name\":\"tank\",\"uuid\":\"42\",\"size\":4000000000000,\"used\":1000000000000,\"health\":\"DEGRADED\",\"scrub\":{\"state\":\"copies\",\"percent\":5,\"errors\":\"\"}}");
    row(l, "{\"kind\":\"md\",\"dev\":\"md127\",\"name\":\"films\",\"uuid\":\"aa:bb\",\"level\":\"raid1\",\"size\":1000000000000,\"disks\":2,\"degraded\":1,\"state\":\"clean\",\"action\":\"recover\",\"done\":500,\"total\":2000,\"speed\":10,"
           "\"members\":[{\"dev\":\"sdb1\",\"slot\":\"0\",\"state\":\"in_sync\",\"can_fail\":false},{\"dev\":\"sdc1\",\"slot\":\"1\",\"state\":\"spare\",\"can_fail\":true},{\"dev\":\"sdd1\",\"slot\":\"none\",\"state\":\"faulty\",\"can_fail\":false}],\"system\":false,\"points\":[]}");
    row(l, "{\"kind\":\"new\"}");
    row(l, "{}");
    end(l, TOOLS);
}
static int at(const PoolList *l, PoolKind k, const char *id, uint64_t sub) { int i = pool_find(l, k, id, sub); CHECK(i >= 0); return i; }

static DiskPartInfo parts[2];
static DiskInfo disk(const char *path, const char *serial) {
    memset(parts, 0, sizeof parts);
    parts[0] = (DiskPartInfo){ .number = 1, .start = 1048576, .length = GIB, .kind = DISK_PART_DATA };
    parts[1] = (DiskPartInfo){ .number = 2, .start = GIB * 2, .length = GIB, .kind = DISK_PART_DATA };
    snprintf(parts[0].fs, sizeof parts[0].fs, "ext4");
    DiskInfo d = { .size = GIB * 100, .sector = 512, .style = DISK_GPT, .parts = parts, .n_parts = 2 };
    snprintf(d.path, sizeof d.path, "%s", path);
    snprintf(d.serial, sizeof d.serial, "%s", serial);
    snprintf(d.model, sizeof d.model, "Disk %s", serial);
    snprintf(d.guid, sizeof d.guid, "00000000-0000-0000-0000-000000000001");
    return d;
}
static bool asks(const PoolAsk *a, const char *want) {
    char *s = pool_ask_json(a);
    JsonNode *o = s ? js(s) : NULL;
    bool ok = o && !strcmp(s, want);
    if (!ok) printf("got  %s\nwant %s\n", s ? s : "(null)", want);
    json_free(o);
    free(s);
    return ok;
}

TEST(rows) {
    static PoolList l;
    char t[700];
    fill(&l);
    static const PoolKind order[] = { POOL_MD, POOL_VG, POOL_LV, POOL_LV, POOL_LV, POOL_BTRFS, POOL_SUB, POOL_SUB, POOL_ZFS, POOL_FOLDER };
    CHECK(l.n == 10);        /* a volume without its group doesn't show */
    for (int i = 0; i < l.n && i < 10; i++) CHECK(l.v[i].kind == order[i]);
    CHECK(l.tool[POOL_T_MDADM] && !l.tool[POOL_T_XFS] && pool_works(&l));
    pool_title(&l.v[0], t, sizeof t);
    CHECK_STR(t, "films (RAID 1)");
    pool_line(&l.v[0], t, sizeof t);
    CHECK(strstr(t, "1 disk missing") && strstr(t, "Copies data, 25%"));
    CHECK(pool_part(&l.v[0]) > 0.24f && pool_part(&l.v[0]) < 0.26f && pool_part(&l.v[1]) < 0);
    pool_line(&l.v[at(&l, POOL_LV, "v1", 0)], t, sizeof t);
    CHECK(strstr(t, "Open in /mnt/a and 1 more"));
    pool_line(&l.v[at(&l, POOL_LV, "v2", 0)], t, sizeof t);
    CHECK(strstr(t, "Snapshot") && strstr(t, "12% used"));
    pool_line(&l.v[at(&l, POOL_BTRFS, "f1", 0)], t, sizeof t);
    CHECK(strstr(t, "Check runs, 23%"));
    pool_line(&l.v[at(&l, POOL_ZFS, "42", 0)], t, sizeof t);
    CHECK(strstr(t, "A disk is missing or failed") && strstr(t, "Copies data, 5%"));
    pool_line(&l.v[at(&l, POOL_FOLDER, "12-ab", 0)], t, sizeof t);
    CHECK(strstr(t, "The drive isn't connected"));
    CHECK(pool_find(&l, POOL_SUB, "s1", 999) == -1);
    pool_free(&l);
    end(&l, "{\"problems\":[\"One.\",\"Two.\"]}");
    CHECK_STR(l.problems, "One.\nTwo.");
    CHECK(l.n == 0 && !pool_works(&l));
}

TEST(what_the_user_can_do) {
    static PoolList l;
    fill(&l);
    int md = 0, vg = 1, v1 = at(&l, POOL_LV, "v1", 0), v2 = at(&l, POOL_LV, "v2", 0), v3 = at(&l, POOL_LV, "v3", 0), f1 = at(&l, POOL_BTRFS, "f1", 0), s1 = at(&l, POOL_SUB, "s1", 256), s2 = at(&l, POOL_SUB, "s2", 257);
    CHECK(pool_no(POOL_NEW_RAID, &l, -1, -1) == NULL && pool_no(POOL_GROW, &l, -1, 0) && pool_no(POOL_GROW, &l, 99, 0) && pool_no(POOL_GROW, &l, md, 0));
    /* RAID: the disk that has all the data stays */
    CHECK_STR(pool_no(POOL_FAIL, &l, md, -1), "Select a disk of the RAID first");
    CHECK_STR(pool_no(POOL_FAIL, &l, md, 0), "Wait until the copy is complete");
    CHECK(pool_no(POOL_FAIL, &l, md, 1) == NULL && pool_no(POOL_FAIL, &l, md, 2) != NULL);
    CHECK_STR(pool_no(POOL_TAKE, &l, md, 0), "Mark it as failed first");
    CHECK(pool_no(POOL_TAKE, &l, md, 2) == NULL && pool_no(POOL_ADD_DISK, &l, md, -1) == NULL);
    /* LVM */
    CHECK(pool_no(POOL_GROW, &l, v1, -1) == NULL && pool_no(POOL_SHRINK, &l, v1, -1) == NULL && pool_no(POOL_SNAP, &l, v1, -1) == NULL && pool_no(POOL_DROP_VOLUME, &l, v1, -1) == NULL);
    CHECK_STR(pool_no(POOL_SHRINK, &l, v3, -1), "Remove its snapshots first");
    CHECK_STR(pool_no(POOL_DROP_VOLUME, &l, v3, -1), "Remove its snapshots first");
    CHECK(pool_fits(POOL_MERGE, &l.v[v2]) && !pool_fits(POOL_MERGE, &l.v[v1]) && !pool_fits(POOL_SHRINK, &l.v[v2]) && pool_no(POOL_MERGE, &l, v2, -1) == NULL);
    CHECK_STR(pool_no(POOL_DROP_GROUP, &l, vg, -1), "Remove its volumes first");
    snprintf(l.v[v1].fs, sizeof l.v[v1].fs, "xfs");
    CHECK_STR(pool_no(POOL_SHRINK, &l, v1, -1), "Only ext4 can get smaller");
    l.v[vg].free = 0;
    CHECK(pool_no(POOL_NEW_VOLUME, &l, vg, -1) && pool_no(POOL_GROW, &l, v1, -1) && pool_no(POOL_SNAP, &l, v1, -1));
    l.v[vg].missing = 1;
    CHECK_STR(pool_no(POOL_DROP_VOLUME, &l, v1, -1), "A disk of the group is missing");
    l.v[vg].system = true;
    CHECK_STR(pool_no(POOL_DROP_VOLUME, &l, v1, -1), "This system runs on this group");
    l.v[md].system = true;
    CHECK_STR(pool_no(POOL_FAIL, &l, md, 0), "This system runs on this RAID");
    CHECK(pool_no(POOL_ADD_DISK, &l, md, -1) == NULL && pool_no(POOL_TAKE, &l, md, 2) == NULL && pool_no(POOL_IN_FOLDER, &l, md, -1));
    /* Btrfs and ZFS */
    CHECK(!pool_fits(POOL_SCRUB, &l.v[f1]) && pool_fits(POOL_SCRUB_STOP, &l.v[f1]) && pool_fits(POOL_BALANCE, &l.v[f1]) && !pool_fits(POOL_BALANCE_STOP, &l.v[f1]));
    CHECK(!pool_fits(POOL_ZFS_STOP, &l.v[at(&l, POOL_ZFS, "42", 0)]));      /* it repairs a disk */
    CHECK_STR(pool_no(POOL_DROP_SUB, &l, s1, -1), "Delete the subvolumes in it first");
    CHECK(pool_no(POOL_DROP_SUB, &l, s2, -1) == NULL);
    l.v[f1].n_points = 0;
    CHECK(pool_no(POOL_NEW_SUB, &l, s1, -1) && pool_no(POOL_SNAP_SUB, &l, f1, -1));
    l.tool[POOL_T_LVM] = l.tool[POOL_T_MDADM] = l.tool[POOL_T_BTRFS] = false;
    CHECK(pool_no(POOL_NEW_RAID, &l, -1, -1) && pool_no(POOL_NEW_GROUP, &l, -1, -1) && pool_no(POOL_DROP_SUB, &l, s2, -1));
    pool_free(&l);
}

TEST(disks) {
    PoolList l = { 0 };
    PoolAsk a = { 0 };
    DiskInfo b = disk("/dev/sdb", "B1");
    pool_ask_start(&a, POOL_NEW_RAID, &l, -1, -1);
    CHECK(pool_ask_disk(&a, &b, 0) && a.n == 1 && pool_ask_has(&a, &b, 0) && !pool_ask_has(&a, &b, 1));
    CHECK(pool_ask_disk(&a, &b, 1) && a.n == 1 && pool_ask_has(&a, &b, 1));      /* one member on one disk */
    CHECK(pool_ask_disk(&a, &b, 1) && a.n == 0);
    pool_ask_free(&a);
    CHECK(pool_disk_no(&b, 0, POOL_NEW_RAID) == NULL && pool_disk_no(&b, -1, POOL_NEW_RAID) == NULL && pool_disk_shown(&b, 0));
    b.system = true;
    CHECK(pool_disk_no(&b, 0, POOL_NEW_RAID) && pool_disk_no(&b, 0, POOL_IN_FOLDER) == NULL);
    parts[0].system = true;
    CHECK(pool_disk_no(&b, 0, POOL_IN_FOLDER) != NULL);
    b.system = false;
    b.read_only = true;
    CHECK(pool_disk_no(&b, 0, POOL_NEW_RAID) != NULL);
    b.read_only = false;
    b.serial[0] = b.guid[0] = 0;
    CHECK(pool_disk_no(&b, 0, POOL_NEW_RAID) != NULL);
    CHECK(pool_disk_no(&b, 1, POOL_IN_FOLDER) != NULL);        /* no file system */
    parts[1].kind = DISK_PART_EFI;
    CHECK(!pool_disk_shown(&b, 1));
}

#define DISK_B "{\"path\":\"/dev/sdb\",\"serial\":\"B1\",\"model\":\"Disk B1\",\"size\":107374182400,\"guid\":\"00000000-0000-0000-0000-000000000001\",\"style\":\"gpt\"}"
TEST(requests) {
    static PoolList l;
    PoolAsk a = { 0 };
    char why[300];
    fill(&l);
    DiskInfo b = disk("/dev/sdb", "B1");
    pool_ask_start(&a, POOL_NEW_RAID, &l, 0, -1);
    CHECK(a.item.kind == POOL_KINDS && a.level == 1 && !strcmp(a.fs, "ext4") && pool_wrong(&a, why, sizeof why));
    static const char *const bad[] = { "a b", "-a", "a/b", "a;b", "\xC3\xA9", "0123456789012345678901234567890" };
    for (int i = 0; i < 6; i++) { snprintf(a.name, sizeof a.name, "%s", bad[i]); pool_ask_disk(&a, &b, 0); CHECK(pool_wrong(&a, why, sizeof why) && strstr(why, "letters")); }
    pool_ask_free(&a);
    pool_ask_start(&a, POOL_NEW_RAID, &l, -1, -1);
    snprintf(a.name, sizeof a.name, "films");
    pool_ask_disk(&a, &b, 0);
    CHECK(pool_wrong(&a, why, sizeof why));
    CHECK_STR(why, "RAID 1 needs 2 disks or more.");
    DiskInfo c = disk("/dev/sdc", "C1");
    pool_ask_disk(&a, &c, -1);
    CHECK(!pool_wrong(&a, why, sizeof why) && pool_loses(a.what));
#ifndef _WIN32
    CHECK(asks(&a, "{\"op\":\"md_create\",\"name\":\"films\",\"level\":1,\"fs\":\"ext4\",\"members\":[{\"disk\":" DISK_B ",\"part\":{\"number\":1,\"start\":1048576,\"length\":1073741824}},"
               "{\"disk\":{\"path\":\"/dev/sdc\",\"serial\":\"C1\",\"model\":\"Disk C1\",\"size\":107374182400,\"guid\":\"00000000-0000-0000-0000-000000000001\",\"style\":\"gpt\"},\"part\":null}]}"));
#endif
    a.level = 5; CHECK(pool_wrong(&a, why, sizeof why));
    a.level = 6; CHECK(pool_wrong(&a, why, sizeof why));
    a.level = 10; CHECK(pool_wrong(&a, why, sizeof why));
    a.level = 0; CHECK(!pool_wrong(&a, why, sizeof why));

    static const struct { PoolDo what; PoolKind k; const char *id; uint64_t sub; int member; const char *want; } t[] = {
        { POOL_FAIL, POOL_MD, "aa:bb", 0, 1, "{\"op\":\"md_fail\",\"array\":\"aa:bb\",\"device\":\"sdc1\",\"slot\":\"1\"}" },
        { POOL_TAKE, POOL_MD, "aa:bb", 0, 2, "{\"op\":\"md_remove\",\"array\":\"aa:bb\",\"device\":\"sdd1\",\"slot\":\"none\"}" },
        { POOL_DROP_GROUP, POOL_VG, "g1", 0, -1, "{\"op\":\"vg_remove\",\"group\":\"g1\"}" },
        { POOL_NEW_VOLUME, POOL_VG, "g1", 0, -1, "{\"op\":\"lv_create\",\"group\":\"g1\",\"name\":\"new\",\"size\":0,\"fs\":\"ext4\"}" },
        { POOL_GROW, POOL_LV, "v1", 0, -1, "{\"op\":\"lv_grow\",\"volume\":\"v1\",\"size\":53687091200}" },
        { POOL_SHRINK, POOL_LV, "v1", 0, -1, "{\"op\":\"lv_shrink\",\"volume\":\"v1\",\"size\":53687091200}" },
        { POOL_SNAP, POOL_LV, "v1", 0, -1, "{\"op\":\"lv_snapshot\",\"volume\":\"v1\",\"name\":\"new\",\"size\":5368709120}" },
        { POOL_MERGE, POOL_LV, "v2", 0, -1, "{\"op\":\"lv_merge\",\"volume\":\"v2\"}" },
        { POOL_DROP_VOLUME, POOL_LV, "v2", 0, -1, "{\"op\":\"lv_remove\",\"volume\":\"v2\"}" },
        { POOL_NEW_SUB, POOL_BTRFS, "f1", 0, -1, "{\"op\":\"sub_create\",\"fs\":\"f1\",\"sub\":5,\"name\":\"new\"}" },
        { POOL_SNAP_SUB, POOL_SUB, "s1", 256, -1, "{\"op\":\"sub_snapshot\",\"fs\":\"f1\",\"sub\":256,\"read_only\":true,\"name\":\"new\"}" },
        { POOL_DROP_SUB, POOL_SUB, "s2", 257, -1, "{\"op\":\"sub_delete\",\"fs\":\"f1\",\"sub\":257,\"uuid\":\"s2\"}" },
        { POOL_SCRUB, POOL_BTRFS, "f1", 0, -1, "{\"op\":\"scrub_start\",\"fs\":\"f1\"}" },
        { POOL_BALANCE, POOL_BTRFS, "f1", 0, -1, "{\"op\":\"balance_start\",\"fs\":\"f1\",\"usage\":50}" },
        { POOL_ZFS_SCRUB, POOL_ZFS, "42", 0, -1, "{\"op\":\"zfs_scrub\",\"pool\":\"42\"}" },
        { POOL_IN_FOLDER, POOL_LV, "v3", 0, -1, "{\"op\":\"folder_add\",\"volume\":\"v3\",\"folder\":\"/mnt/new\"}" },
        { POOL_IN_FOLDER, POOL_MD, "aa:bb", 0, -1, "{\"op\":\"folder_add\",\"array\":\"aa:bb\",\"folder\":\"/mnt/new\"}" },
        { POOL_OUT_FOLDER, POOL_FOLDER, "12-ab", 0, -1, "{\"op\":\"folder_remove\",\"folder\":\"/mnt/music\",\"uuid\":\"12-ab\"}" },
    };
    for (int i = 0; i < (int)(sizeof t / sizeof *t); i++) {
        char s[1400], e[900];
        pool_ask_start(&a, t[i].what, &l, at(&l, t[i].k, t[i].id, t[i].sub), t[i].member);
        snprintf(a.name, sizeof a.name, "new");
        snprintf(a.folder, sizeof a.folder, "/mnt/new");
        CHECK(asks(&a, t[i].want));
        pool_ask_text(&a, s, sizeof s);
        pool_end_text(&a, NULL, e, sizeof e);
        CHECK(s[0] && e[0] && pool_verb(t[i].what)[0]);
        pool_loss_text(&a, s, sizeof s);
        CHECK(!pool_loses(t[i].what) || (s[0] && !strchr(s, '\n')));
    }
    /* only a RAID with copies has a copy in work */
    pool_ask_start(&a, POOL_NEW_RAID, &l, -1, -1);
    char raid[1400];
    pool_ask_text(&a, raid, sizeof raid);
    CHECK(strstr(raid, "copy in the background"));
    a.level = 0;
    pool_ask_text(&a, raid, sizeof raid);
    CHECK(!strstr(raid, "copy"));
    /* a wrong member gives no request */
    pool_ask_start(&a, POOL_FAIL, &l, 0, 9);
    CHECK(pool_ask_json(&a) == NULL);
    /* sizes */
    int v1 = at(&l, POOL_LV, "v1", 0);
    pool_ask_start(&a, POOL_GROW, &l, v1, -1);
    CHECK(pool_wrong(&a, why, sizeof why));
    a.size += GIB; CHECK(!pool_wrong(&a, why, sizeof why));
    pool_ask_start(&a, POOL_SHRINK, &l, v1, -1);
    CHECK(pool_wrong(&a, why, sizeof why));
    a.size = 1; CHECK(pool_wrong(&a, why, sizeof why));
    a.size = GIB; CHECK(!pool_wrong(&a, why, sizeof why));
    /* a drive from the list goes into a folder */
    pool_ask_start(&a, POOL_IN_FOLDER, &l, -1, -1);
    CHECK(pool_wrong(&a, why, sizeof why));
    b = disk("/dev/sdb", "B1");
    pool_ask_disk(&a, &b, 0);
    CHECK(pool_wrong(&a, why, sizeof why));
    snprintf(a.folder, sizeof a.folder, "/mnt/new");
    CHECK(!pool_wrong(&a, why, sizeof why));
#ifndef _WIN32
    CHECK(asks(&a, "{\"op\":\"folder_add\",\"disk\":" DISK_B ",\"part\":{\"number\":1,\"start\":1048576,\"length\":1073741824},\"folder\":\"/mnt/new\"}"));
#endif
    pool_word(&a, why, sizeof why);
    pool_ask_start(&a, POOL_DROP_SUB, &l, at(&l, POOL_SUB, "s2", 257), -1);
    pool_word(&a, why, sizeof why);
    CHECK_STR(why, "monday");
    pool_ask_free(&a);
    pool_free(&l);
}

TEST(plans_and_errors) {
    char t[600];
    int pool = 9;
    JsonNode *o = js("{\"pool\":4,\"can_apply\":true,\"checks\":[{\"status\":\"ok\",\"detail\":\"A.\"},{\"status\":\"warn\",\"detail\":\"B.\"},{\"status\":\"warn\",\"detail\":\"C.\"}]}");
    CHECK(pool_plan_text(o, &pool, t, sizeof t) && pool == 4);
    CHECK_STR(t, "B.\nC.");
    json_free(o);
    o = js("{\"pool\":4,\"can_apply\":false,\"checks\":[{\"status\":\"warn\",\"detail\":\"B.\"},{\"status\":\"fail\",\"detail\":\"No.\"}]}");
    CHECK(!pool_plan_text(o, &pool, t, sizeof t) && pool == 0);
    CHECK_STR(t, "No.");
    json_free(o);
    CHECK(!pool_plan_text(NULL, &pool, t, sizeof t) && t[0]);
    o = js("{\"can_apply\":true}");                                    /* no number: nothing can start */
    CHECK(!pool_plan_text(o, &pool, t, sizeof t));
    json_free(o);
    pool_fail_text("cancelled", "x", "", t, sizeof t);
    CHECK_STR(t, "You didn't give the rights. Nothing changed.");
    pool_fail_text("engine", "lvreduce ended with the code 5.", "later", t, sizeof t);
    CHECK_STR(t, "lvreduce ended with the code 5. A part of the work is done. Look at the list to see the state now.");
    pool_fail_text("locked", "A program uses files in /mnt/a.", "first", t, sizeof t);
    CHECK_STR(t, "A program uses files in /mnt/a. Nothing changed.");
    pool_fail_text("unsupported", "The program blkid isn't installed.", "", t, sizeof t);
    CHECK_STR(t, "The program blkid isn't installed.");
    pool_fail_text("unsupported", "", "", t, sizeof t);
    CHECK_STR(t, "This works only on Linux.");
    pool_fail_text("other", NULL, NULL, t, sizeof t);
    CHECK_STR(t, "It didn't work.");
}

int main(void) {
    RUN(rows);
    RUN(what_the_user_can_do);
    RUN(disks);
    RUN(requests);
    RUN(plans_and_errors);
    return TEST_EXIT();
}
