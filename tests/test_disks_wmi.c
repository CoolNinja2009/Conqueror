/* test_disks_wmi.c: storage pools and network disks (src/plat/win/disks_spaces.c, disks_iscsi.c) with a made-up Windows. No request reaches
 * the pools or the iSCSI service of this PC. One test reads the lists of the real Windows, and changes nothing. */
#include "../src/plat/win/win.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/plat/win/disks_wmi.h"
#include "test.h"

#define GIB (1ull << 30)

/* ---- a made-up Windows ------------------------------------------------------------------------------------------------- */

enum { DISKS = 6, SPACES = 2 };
static struct {
    struct { const char *pool; int usage, health, parts; bool can, windows, twin; double foot; bool gone, on_space; } disk[DISKS];
    struct { bool there, windows, no_disk; int health, status; const char *pool; } space[SPACES];
    bool pool, read_only, clustered, primordial;
    bool no_flags;                 /* Windows doesn't tell if a disk or a pool is one of the running system */
    bool no_links;                 /* the list of the spaces of a pool is empty */
    bool old_disks;                /* a disk doesn't name its pool, only the list of links does */
    int job;                       /* the state of a storage job, 0: none */
    const char *no_rows;           /* this class can't be read */
    uint32_t fail, size_fail;
    double most;
    /* iSCSI */
    bool portal, target, connected, persistent, stray, no_used;
    int runs, service_fail;        /* the service */
    const char *fail_at;           /* the method that fails with `fail` */
    char log[3000];
    int calls;
} F;
static DiskInfo info[DISKS + SPACES];
static DiskPartInfo some_part;
static DiskList list = { info, DISKS + SPACES };

static void world(void) {
    memset(&F, 0, sizeof F);
    memset(info, 0, sizeof info);
    for (int i = 0; i < DISKS; i++) {
        F.disk[i].usage = 1;
        F.disk[i].can = i >= 3;
        F.disk[i].pool = i < 3 ? "{P1}" : "{PRIM}";
        F.disk[i].foot = i < 3 ? 1e9 : 0;
        F.disk[i].on_space = i < 3;
        info[i].number = i;
        info[i].size = 100 * GIB;
        info[i].style = DISK_BLANK;
    }
    for (int i = 0; i < SPACES; i++) { info[DISKS + i].number = 10 + i; info[DISKS + i].size = 50 * GIB; F.space[i].pool = "p1"; F.space[i].status = 2; }
    F.pool = F.space[0].there = true;
    F.most = 200.0 * GIB;
    F.runs = 1;
    F.portal = F.target = true;
}
static JsonNode *fake_rows(WdWmi *w, const char *cls, const char *props, uint32_t *err) {
    static char t[20000];
    int n = 0;
    (void)w; (void)props;
    t[0] = 0;
    *err = 0;
    if (F.no_rows && !strcmp(F.no_rows, cls)) { *err = 0x80041001; return NULL; }
#define ADD(...) (n += snprintf(t + n, sizeof t - (size_t)n, __VA_ARGS__))
#define B(x) ((x) ? "true" : "false")
    ADD("[");
    if (!strcmp(cls, "MSFT_StorageSubSystem")) ADD("{\"path\":\"SYS\",\"Model\":\"Windows Storage\",\"SupportsStoragePoolCreation\":true}");
    if (!strcmp(cls, "MSFT_StoragePool")) {
        ADD("{\"path\":\"PRIM\",\"UniqueId\":\"{PRIM}\",\"FriendlyName\":\"Primordial\",\"IsPrimordial\":true,\"IsReadOnly\":false,\"IsClustered\":false}");
        if (F.pool) ADD(",{\"path\":\"P1\",\"UniqueId\":\"{P1}\",\"FriendlyName\":\"Photos \\\"1\\\"\",\"Size\":300000,\"AllocatedSize\":10,\"HealthStatus\":0,\"IsPrimordial\":%s,\"IsReadOnly\":%s,\"IsClustered\":%s}", B(F.primordial), F.no_flags ? "null" : B(F.read_only), F.no_flags ? "null" : B(F.clustered));
    }
    if (!strcmp(cls, "MSFT_PhysicalDisk")) for (int i = 0; i < DISKS; i++) if (!F.disk[i].gone)
        ADD("%s{\"path\":\"D%d\",\"UniqueId\":\"disk%d\",\"FriendlyName\":\"Disk\",\"SerialNumber\":\"S%d\",\"Size\":%llu,\"AllocatedSize\":%.0f,\"VirtualDiskFootprint\":%.0f,\"DeviceId\":\"%d\",\"CanPool\":%s,\"Usage\":%d,\"HealthStatus\":%d,\"OperationalStatus\":[2],\"MediaType\":3,\"StoragePoolUniqueId\":\"%s\"}",
            n > 1 ? "," : "", i, F.disk[i].twin ? 0 : i, i, (unsigned long long)(100 * GIB), F.disk[i].foot, F.disk[i].foot, i, B(F.disk[i].can), F.disk[i].usage, F.disk[i].health, F.old_disks ? "" : F.disk[i].pool);
    if (!strcmp(cls, "MSFT_VirtualDisk")) for (int i = 0; i < SPACES; i++) if (F.space[i].there)
        ADD("%s{\"path\":\"V%d\",\"UniqueId\":\"space%d\",\"FriendlyName\":\"Space %d\",\"ResiliencySettingName\":\"Mirror\",\"Size\":%llu,\"FootprintOnPool\":5,\"HealthStatus\":%d,\"OperationalStatus\":[%d]}", n > 1 ? "," : "", i, i, i, (unsigned long long)(50 * GIB), F.space[i].health, F.space[i].status);
    if (!strcmp(cls, "MSFT_Disk")) {
        for (int i = 0; i < DISKS; i++) ADD("%s{\"path\":\"W%d\",\"UniqueId\":\"disk%d\",\"Number\":%d,\"Size\":%llu,\"IsBoot\":%s,\"IsSystem\":false,\"BusType\":%d,\"NumberOfPartitions\":%d}", n > 1 ? "," : "", i, i, i, (unsigned long long)(100 * GIB), F.no_flags ? "null" : B(F.disk[i].windows), i == 5 && F.connected ? 9 : 11, F.disk[i].parts);
        for (int i = 0; i < SPACES; i++) if (F.space[i].there && !F.space[i].no_disk) ADD(",{\"path\":\"WV%d\",\"UniqueId\":\"space%d\",\"Number\":%d,\"IsBoot\":false,\"IsSystem\":%s,\"NumberOfPartitions\":1}", i, i, 10 + i, B(F.space[i].windows));
    }
    if (!strcmp(cls, "MSFT_StoragePoolToVirtualDisk")) for (int i = 0; i < SPACES; i++) if (F.space[i].there && !F.no_links) ADD("%s{\"path\":\"\",\"StoragePool\":\"%s\",\"VirtualDisk\":\"v%d\"}", n > 1 ? "," : "", F.space[i].pool, i);
    if (!strcmp(cls, "MSFT_VirtualDiskToPhysicalDisk")) for (int i = 0; i < DISKS; i++) if (F.disk[i].on_space && (F.space[0].there || F.space[1].there)) ADD("%s{\"path\":\"\",\"VirtualDisk\":\"v0\",\"PhysicalDisk\":\"d%d\"}", n > 1 ? "," : "", i);
    if (!strcmp(cls, "MSFT_StoragePoolToPhysicalDisk")) for (int i = 0; i < DISKS; i++) if (!F.disk[i].gone) ADD("%s{\"path\":\"\",\"StoragePool\":\"%s\",\"PhysicalDisk\":\"d%d\"}", n > 1 ? "," : "", F.pool && !strcmp(F.disk[i].pool, "{P1}") ? "p1" : "prim", i);
    if (!strcmp(cls, "MSFT_StorageJob") && F.job) ADD("{\"path\":\"J\",\"Name\":\"Repair\",\"JobState\":%d,\"PercentComplete\":40}", F.job);
    if (!strcmp(cls, "MSFT_iSCSITargetPortal") && F.portal) ADD("{\"path\":\"PO\",\"TargetPortalAddress\":\"nas.local\",\"TargetPortalPortNumber\":3260}");
    if (!strcmp(cls, "MSFT_iSCSITarget") && F.target) ADD("{\"path\":\"T\",\"NodeAddress\":\"iqn.2024-01.local.nas:data\",\"IsConnected\":%s}", B(F.connected));
    if (!strcmp(cls, "MSFT_iSCSISession") && F.connected) ADD("{\"path\":\"SE\",\"SessionIdentifier\":\"s-1\",\"TargetNodeAddress\":\"iqn.2024-01.local.nas:data\",\"IsConnected\":true,\"IsPersistent\":%s}", B(F.persistent));
    /* a reference has another case than the path of its object, as the real Windows has it */
    if (!strcmp(cls, "MSFT_iSCSISessionToDisk") && F.connected && !F.no_used) ADD("{\"path\":\"\",\"iSCSISession\":\"se\",\"Disk\":\"%s\"}", F.stray ? "W99" : "w5");
    if (!strcmp(cls, "MSFT_iSCSITargetToiSCSITargetPortal") && F.target) ADD("{\"path\":\"\",\"iSCSITarget\":\"t\",\"iSCSITargetPortal\":\"PO\"}");
    ADD("]");
    JsonNode *o = json_parse(t, strlen(t));
    if (!o) printf("  bad text of the test: %s\n", t);
    return o;
}
static uint32_t fake_call(WdWmi *w, const char *path, const char *method, const char *args, JsonNode **out) {
    (void)w;
    JsonNode *a = json_parse(args, strlen(args));
    CHECK(a && a->type == JSON_OBJECT);                       /* each call has valid values */
    json_free(a);
    if (out) *out = NULL;
    if (!strcmp(method, "GetSupportedSize")) {
        char t[100];
        snprintf(t, sizeof t, "{\"VirtualDiskSizeMax\":%.0f}", F.most);
        if (out) *out = json_parse(t, strlen(t));
        return F.size_fail;
    }
    size_t k = strlen(F.log);
    snprintf(F.log + k, sizeof F.log - k, "%s.%s%s;", path, method, args);
    F.calls++;
    if (F.fail && (!F.fail_at || !strcmp(F.fail_at, method))) return F.fail;
    if (!strcmp(method, "Connect")) { F.connected = true; F.persistent = strstr(args, "\"IsPersistent\":true") != NULL; }
    if (!strcmp(method, "Disconnect")) F.connected = false;
    if (!strcmp(method, "Unregister")) F.persistent = false;
    if (!strcmp(method, "New")) F.portal = F.target = true;
    if (!strcmp(method, "Remove")) F.portal = F.target = false;
    return !strcmp(method, "Repair") ? 4096 : 0;
}
static uint32_t fake_service(WdWmi *w, int want) {
    (void)w;
    if (!want) return (uint32_t)F.runs;
    size_t k = strlen(F.log);
    snprintf(F.log + k, sizeof F.log - k, "service %d;", want);
    if (F.service_fail) return (uint32_t)F.service_fail;
    F.runs = 1;
    return 0;
}
static WdWmi fake = { NULL, fake_rows, fake_call, fake_service };

static char got[8000];              /* the members of the last answer */
static WdErr err;
static const char *pool_do(const char *args) {
    WdPool p;
    WdBuf b = { 0 };
    JsonNode *a = json_parse(args, strlen(args));
    memset(&err, 0, sizeof err);
    F.log[0] = 0;
    F.calls = 0;
    CHECK(a != NULL);
    bool ok = wd_pool_read(a, &p, &err) && wd_pool_work(&fake, &list, &p, &b, &err);
    snprintf(got, sizeof got, "%s", b.s ? b.s : "");
    wd_buf_free(&b);
    json_free(a);
    CHECK(ok == !err.code);
    return ok ? "" : !strcmp(err.code, "check") ? err.check : err.code;
}
/* A plan, and then its apply. `between` changes the world after the plan. */
static const char *plan_and_apply(const char *members, void (*between)(void)) {
    char t[1000], hash[20] = "";
    snprintf(t, sizeof t, "{%s,\"step\":\"plan\"}", members);
    const char *r = pool_do(t);
    CHECK(!F.calls);                 /* a plan changes nothing */
    if (*r) return r;
    const char *h = strstr(got, "\"plan\":\"");
    CHECK(h != NULL);
    if (h) snprintf(hash, sizeof hash, "%.16s", h + 8);
    if (between) between();
    snprintf(t, sizeof t, "{%s,\"step\":\"apply\",\"plan\":\"%s\"}", members, hash);
    return pool_do(t);
}
#define LOG(want) (strcmp(F.log, want) ? (printf("  is: %s\n  want: %s\n", F.log, want), false) : true)
#define NEW "\"do\":\"new_pool\",\"name\":\"My pool\",\"disks\":[\"disk3\",\"disk4\"]"
#define SPACE(layout, size) "\"do\":\"new_space\",\"pool\":\"{P1}\",\"name\":\"Data\",\"layout\":\"" layout "\",\"size\":" size
#define ON_DISK(what, id) "\"do\":\"" what "\",\"pool\":\"{P1}\",\"disks\":[\"" id "\"]"

TEST(pool_requests) {
    static const char *const bad[] = {
        "{}", "{\"do\":\"format\"}", "{\"do\":\"list\",\"step\":\"plan\"}", "{" NEW "}", "{" NEW ",\"step\":\"now\"}", "{" NEW ",\"step\":\"apply\"}", "{" NEW ",\"step\":\"plan\",\"plan\":\"0123456789abcdef\"}",
        "{" NEW ",\"step\":\"apply\",\"plan\":\"xyz\"}", "{" NEW ",\"step\":\"plan\",\"force\":true}", "{\"do\":\"new_pool\",\"name\":\"A\",\"disks\":[],\"step\":\"plan\"}",
        "{\"do\":\"new_pool\",\"name\":\"A\",\"disks\":[\"disk3\",\"disk3\"],\"step\":\"plan\"}", "{\"do\":\"new_pool\",\"name\":\"\",\"disks\":[\"disk3\"],\"step\":\"plan\"}",
        "{\"do\":\"new_pool\",\"name\":\"a\\\"b\",\"disks\":[\"disk3\"],\"step\":\"plan\"}", "{\"do\":\"new_pool\",\"name\":\"A\",\"disks\":[3],\"step\":\"plan\"}",
        "{" SPACE("raid", "0") ",\"step\":\"plan\"}", "{" SPACE("simple", "-1") ",\"step\":\"plan\"}", "{" SPACE("simple", "1.5") ",\"step\":\"plan\"}", "{\"do\":\"delete_pool\",\"step\":\"plan\"}",
        "{\"do\":\"retire\",\"pool\":\"{P1}\",\"disks\":[\"disk0\"],\"step\":\"plan\"}", "{\"do\":\"add_disk\",\"pool\":\"{P1}\",\"disks\":[\"disk3\",\"disk4\"],\"step\":\"plan\"}", "{\"do\":\"delete_space\",\"pool\":\"{P1}\",\"step\":\"plan\"}",
    };
    world();
    for (int i = 0; i < (int)(sizeof bad / sizeof *bad); i++) { const char *r = pool_do(bad[i]); if (strcmp(r, "protocol")) printf("  %s -> %s\n", bad[i], r); CHECK(!strcmp(r, "protocol") && !F.calls); }
}

TEST(pool_list) {
    world();
    CHECK(!*pool_do("{\"do\":\"list\"}") && !F.calls);
    char t[8100];
    snprintf(t, sizeof t, "{\"x\":1%s}", got);
    JsonNode *o = json_parse(t, strlen(t));
    const JsonNode *p = json_at(json_get(o, "pools"), 0);
    CHECK(o && json_get(o, "pools")->count == 1 && json_get(p, "disks")->count == 3 && json_get(p, "spaces")->count == 1 && json_get(o, "free")->count == 3);      /* the pool of all free disks doesn't show */
    CHECK(json_get_num(json_at(json_get(p, "spaces"), 0), "number", 0) == 10 && !strcmp(json_get_str(p, "name"), "Photos \"1\""));
    json_free(o);
    F.no_rows = "MSFT_StoragePoolToVirtualDisk";
    CHECK(!strcmp(pool_do("{\"do\":\"list\"}"), "engine"));
    CHECK(!strcmp(pool_do("{\"do\":\"delete_pool\",\"pool\":\"{P1}\",\"step\":\"plan\"}"), "engine"));      /* without that list, the pool looks empty */
}

static void got_parts(void) { F.disk[4].parts = 1; }
static void other_disk(void) { F.disk[4].gone = true; }
static void sick_disk(void) { F.disk[1].health = 1; }

TEST(a_new_pool) {
    world();
    CHECK(!*plan_and_apply(NEW, NULL) && LOG("SYS.CreateStoragePool{\"FriendlyName\":\"My pool\",\"PhysicalDisks\":[\"D3\",\"D4\"],\"RunAsJob\":false};"));
    pool_do("{" NEW ",\"step\":\"plan\"}");
    CHECK(strstr(got, "\"loses\":true") != NULL);
    CHECK(!strcmp(plan_and_apply(NEW, got_parts), "partitions") && !F.calls);
    world();
    CHECK(!strcmp(plan_and_apply(NEW, other_disk), "identity") && !F.calls);
    world(); F.disk[3].windows = true;
    CHECK(!strcmp(plan_and_apply(NEW, NULL), "system"));
    world(); info[3].system = true;                      /* only the disk manager knows it */
    CHECK(!strcmp(plan_and_apply(NEW, NULL), "system"));
    world(); info[4].parts = &some_part; info[4].n_parts = 1;
    CHECK(!strcmp(plan_and_apply(NEW, NULL), "partitions"));
    world(); info[4].read_only = true;
    CHECK(!strcmp(plan_and_apply(NEW, NULL), "health"));
    world(); info[4].size = 99 * GIB;
    CHECK(!strcmp(plan_and_apply(NEW, NULL), "unknown"));
    world(); info[4].error = 5;                          /* its table can't be read, so it only looks empty */
    CHECK(!strcmp(plan_and_apply(NEW, NULL), "unknown"));
    world(); F.no_flags = true;                          /* nobody knows if Windows uses it */
    CHECK(!strcmp(plan_and_apply(NEW, NULL), "system"));
    world(); F.disk[4].can = false;
    CHECK(!strcmp(plan_and_apply(NEW, NULL), "can_pool"));
    world(); F.disk[3].twin = true;                      /* two disks with one ID */
    CHECK(!strcmp(plan_and_apply("\"do\":\"new_pool\",\"name\":\"A\",\"disks\":[\"disk0\"]", NULL), "identity"));
    world(); F.fail = 40001;
    CHECK(!strcmp(plan_and_apply(NEW, NULL), "denied") && F.calls == 1);
    world();
    CHECK(!strcmp(plan_and_apply("\"do\":\"new_pool\",\"name\":\"Primordial\",\"disks\":[\"disk3\"]", NULL), "name"));
}

TEST(a_new_space) {
    world();
    CHECK(!*plan_and_apply(SPACE("mirror", "0"), NULL) && LOG("P1.CreateVirtualDisk{\"FriendlyName\":\"Data\",\"ResiliencySettingName\":\"Mirror\",\"ProvisioningType\":2,\"UseMaximumSize\":true,\"RunAsJob\":false};"));
    CHECK(!*plan_and_apply(SPACE("parity", "10737418240"), NULL) && strstr(F.log, "\"Parity\"") && strstr(F.log, "\"Size\":10737418240,") && !strstr(F.log, "UseMaximumSize"));
    CHECK(!*pool_do("{" SPACE("simple", "0") ",\"step\":\"plan\"}") && strstr(got, "\"warn\":\"no_copy\"") && strstr(got, "\"loses\":false") && strstr(got, "\"most\":214748364800"));
    CHECK(!strcmp(plan_and_apply(SPACE("simple", "1073741823"), NULL), "size") && !strcmp(plan_and_apply(SPACE("simple", "214748364801"), NULL), "size"));
    F.disk[0].usage = 4;
    CHECK(!strcmp(plan_and_apply(SPACE("parity", "0"), NULL), "count") && !*plan_and_apply(SPACE("mirror", "0"), NULL));
    F.disk[1].health = 2;
    CHECK(!strcmp(plan_and_apply(SPACE("mirror", "0"), NULL), "count"));
    world();
    CHECK(!strcmp(plan_and_apply(SPACE("mirror", "0"), sick_disk), "changed") && !F.calls);
    F.size_fail = 1;
    CHECK(!strcmp(plan_and_apply(SPACE("simple", "0"), NULL), "room"));
    world(); F.read_only = true;
    CHECK(!strcmp(plan_and_apply(SPACE("simple", "0"), NULL), "read_only"));
    world(); F.clustered = true;
    CHECK(!strcmp(plan_and_apply(SPACE("simple", "0"), NULL), "cluster"));
    world(); F.primordial = true;
    CHECK(!strcmp(plan_and_apply(SPACE("simple", "0"), NULL), "identity"));
    world(); F.pool = F.space[0].there = false;
    CHECK(!strcmp(plan_and_apply(SPACE("simple", "0"), NULL), "identity"));
}

TEST(the_disks_of_a_pool) {
    world();
    CHECK(!*plan_and_apply(ON_DISK("add_disk", "disk5"), NULL) && LOG("P1.AddPhysicalDisk{\"PhysicalDisks\":[\"D5\"],\"Usage\":1,\"RunAsJob\":false};"));
    F.disk[5].parts = 2;
    CHECK(!strcmp(plan_and_apply(ON_DISK("add_disk", "disk5"), NULL), "partitions"));
    /* an exchange: retire, repair, remove */
    world();
    CHECK(!strcmp(plan_and_apply(ON_DISK("remove_disk", "disk1"), NULL), "retire"));
    CHECK(!*plan_and_apply(ON_DISK("retire", "disk1") ",\"on\":true", NULL) && LOG("D1.SetUsage{\"Usage\":4};"));
    CHECK(!strcmp(plan_and_apply(ON_DISK("retire", "disk1") ",\"on\":false", NULL), "changed"));
    F.disk[1].usage = 4;
    CHECK(!strcmp(plan_and_apply(ON_DISK("remove_disk", "disk1"), NULL), "data"));
    F.space[0].health = 1;
    CHECK(!strcmp(plan_and_apply(ON_DISK("remove_disk", "disk1"), NULL), "repair"));
    CHECK(!*plan_and_apply("\"do\":\"repair\",\"pool\":\"{P1}\",\"space\":\"space0\"", NULL) && LOG("V0.Repair{\"RunAsJob\":true};") && strstr(got, "\"runs\":true"));
    F.job = 4;
    CHECK(!strcmp(plan_and_apply(ON_DISK("remove_disk", "disk1"), NULL), "job"));
    F.job = 7;
    F.space[0].health = 0;
    F.disk[1].on_space = false;
    CHECK(!strcmp(plan_and_apply(ON_DISK("remove_disk", "disk1"), NULL), "data"));      /* one list says that it is empty, the other one not */
    F.disk[1].foot = 0;
    CHECK(!*plan_and_apply(ON_DISK("remove_disk", "disk1"), NULL) && LOG("P1.RemovePhysicalDisk{\"PhysicalDisks\":[\"D1\"],\"RunAsJob\":false};"));
    CHECK(!strcmp(plan_and_apply(ON_DISK("remove_disk", "disk4"), NULL), "identity"));      /* a disk outside the pool */
    /* a disk for a journal isn't a retired one */
    world(); F.disk[1].usage = 5;
    CHECK(!strcmp(plan_and_apply(ON_DISK("retire", "disk1") ",\"on\":false", NULL), "changed") && !F.calls);
    /* an older Windows names the pool of a disk only in the list of links */
    world(); F.old_disks = true;
    CHECK(!*plan_and_apply(ON_DISK("retire", "disk1") ",\"on\":true", NULL) && LOG("D1.SetUsage{\"Usage\":4};"));
    /* the other disks have no room for its data */
    world();
    F.disk[0].foot = F.disk[2].foot = 100.0 * GIB;
    CHECK(!*pool_do("{" ON_DISK("retire", "disk1") ",\"on\":true,\"step\":\"plan\"}") && strstr(got, "\"warn\":\"room\""));
}

TEST(spaces_and_pools_go) {
#define DROP "\"do\":\"delete_space\",\"pool\":\"{P1}\",\"space\":\"space0\""
#define DROP_POOL "\"do\":\"delete_pool\",\"pool\":\"{P1}\""
    world();
    CHECK(!strcmp(plan_and_apply(DROP_POOL, NULL), "spaces"));
    CHECK(!*plan_and_apply(DROP, NULL) && LOG("V0.DeleteObject{\"RunAsJob\":false};"));
    F.space[0].windows = true;
    CHECK(!strcmp(plan_and_apply(DROP, NULL), "system"));
    F.space[0].windows = false;
    info[DISKS].system = true;                            /* for example its page file */
    CHECK(!strcmp(plan_and_apply(DROP, NULL), "system"));
    world(); F.space[0].no_disk = true;
    CHECK(!strcmp(plan_and_apply(DROP, NULL), "unknown"));
    F.space[0].status = 0xD002;
    CHECK(!*plan_and_apply(DROP, NULL));
    F.space[0].pool = "PRIM";
    CHECK(!strcmp(plan_and_apply(DROP, NULL), "identity"));
    F.space[0].pool = "P9";                                /* a link to a pool that isn't in the list: nobody knows what is in P1 */
    CHECK(!strcmp(plan_and_apply(DROP, NULL), "engine") && !F.calls);
    CHECK(!strcmp(plan_and_apply(DROP_POOL, NULL), "engine") && !F.calls);
    world(); info[DISKS].number = 77;                      /* the disk manager doesn't know the disk of the space: nobody knows if Windows uses it */
    CHECK(!strcmp(plan_and_apply(DROP, NULL), "unknown") && !F.calls);
    /* the lists of the spaces are late or empty, and the disks tell that they have data of a space */
    world(); F.space[0].there = false;
    CHECK(!strcmp(plan_and_apply(DROP_POOL, NULL), "data") && !F.calls);
    for (int i = 0; i < 3; i++) F.disk[i].foot = 0;
    for (int i = 0; i < 3; i++) F.disk[i].gone = true;     /* a pool without disks: nobody knows what is on them */
    CHECK(!strcmp(plan_and_apply(DROP_POOL, NULL), "unknown") && !F.calls);
    for (int i = 0; i < 3; i++) F.disk[i].gone = false;
    CHECK(!*plan_and_apply(DROP_POOL, NULL) && LOG("P1.DeleteObject{\"RunAsJob\":false};"));
    /* a plan is only for its own request */
    world();
    pool_do("{" DROP ",\"step\":\"plan\"}");
    char hash[20], t[400];
    snprintf(hash, sizeof hash, "%.16s", strstr(got, "\"plan\":\"") + 8);
    F.space[1].there = true;
    snprintf(t, sizeof t, "{\"do\":\"delete_space\",\"pool\":\"{P1}\",\"space\":\"space1\",\"step\":\"apply\",\"plan\":\"%s\"}", hash);
    CHECK(!strcmp(pool_do(t), "changed") && !F.calls);
}

/* Windows runs from a space of the pool: Conqueror changes nothing in this pool. */
TEST(the_pool_of_windows) {
    static const char *const all[] = { SPACE("mirror", "0"), ON_DISK("add_disk", "disk5"), ON_DISK("retire", "disk1") ",\"on\":true", ON_DISK("remove_disk", "disk1"),
                                        "\"do\":\"repair\",\"pool\":\"{P1}\",\"space\":\"space0\"", "\"do\":\"delete_space\",\"pool\":\"{P1}\",\"space\":\"space1\"" };
    for (int k = 0; k < 2; k++) for (int i = 0; i < 6; i++) {
        world();
        F.space[1].there = true;
        if (k) info[DISKS].system = true; else F.space[0].windows = true;
        const char *r = plan_and_apply(all[i], NULL);
        if (strcmp(r, "system")) printf("  %s -> %s\n", all[i], r);
        CHECK(!strcmp(r, "system") && !F.calls);
    }
}

/* ---- network disks ------------------------------------------------------------------------------------------------------- */

static const char *net_do(const char *args) {
    WdNet n;
    WdBuf b = { 0 };
    JsonNode *a = json_parse(args, strlen(args));
    memset(&err, 0, sizeof err);
    F.log[0] = 0;
    F.calls = 0;
    CHECK(a != NULL);
    bool ok = wd_net_read(a, &n, &err) && wd_net_work(&fake, &list, &n, &b, &err);
    snprintf(got, sizeof got, "%s", b.s ? b.s : "");
    wd_buf_free(&b);
    json_free(a);
    CHECK(ok == !err.code && !strstr(got, "s3cret") && !strstr(err.text, "s3cret"));
    return ok ? "" : err.code;
}
#define IQN "iqn.2024-01.local.nas:data"
#define CONNECT "\"do\":\"connect\",\"address\":\"nas.local\",\"port\":3260,\"target\":\"" IQN "\""

TEST(net_requests) {
    static const char *const bad[] = {
        "{}", "{\"do\":\"login\"}", "{\"do\":\"list\",\"address\":\"a\"}", "{\"do\":\"find\"}", "{\"do\":\"find\",\"address\":\"\"}", "{\"do\":\"find\",\"address\":\"a b\"}", "{\"do\":\"find\",\"address\":\"a\\\"b\"}",
        "{\"do\":\"find\",\"address\":\"-x\"}", "{\"do\":\"find\",\"address\":\"nas\",\"port\":0}", "{\"do\":\"find\",\"address\":\"nas\",\"port\":70000}", "{\"do\":\"find\",\"address\":\"fe80::1%4\"}",
        "{\"do\":\"disconnect\"}", "{\"do\":\"disconnect\",\"target\":\"data\"}", "{\"do\":\"disconnect\",\"target\":\"iqn.x y\"}", "{" CONNECT ",\"user\":\"me\"}", "{" CONNECT ",\"secret\":\"s3cret-s3cret\"}", "{" CONNECT ",\"start\":1}", "{" CONNECT ",\"multipath\":true}",
    };
    world();
    for (int i = 0; i < (int)(sizeof bad / sizeof *bad); i++) { const char *r = net_do(bad[i]); if (strcmp(r, "protocol")) printf("  %s -> %s\n", bad[i], r); CHECK(!strcmp(r, "protocol") && !F.log[0]); }
    CHECK(!strcmp(net_do("{" CONNECT ",\"user\":\"me\",\"secret\":\"s3cret\"}"), "weak") && !strcmp(net_do("{" CONNECT ",\"user\":\"me\",\"secret\":\"s3cret-s3cret-s3cret\"}"), "weak") && !F.log[0]);
    CHECK(!*net_do("{\"do\":\"find\",\"address\":\"192.168.1.20\"}") && !*net_do("{\"do\":\"find\",\"address\":\"fe80::1\"}"));
}

TEST(net_find_and_connect) {
    world();
    F.runs = 0;
    CHECK(!*net_do("{\"do\":\"list\"}") && !F.log[0] && strstr(got, "\"service\":false"));      /* a look starts no service */
    F.portal = F.target = false;
    CHECK(!*net_do("{\"do\":\"find\",\"address\":\"nas.local\",\"port\":3260}") && LOG("service 1;MSFT_iSCSITargetPortal.New{\"TargetPortalAddress\":\"nas.local\",\"TargetPortalPortNumber\":3260};") && strstr(got, IQN));
    CHECK(!*net_do("{\"do\":\"find\",\"address\":\"NAS.local\",\"port\":3260}") && !strncmp(F.log, "PO.Update", 9));
    CHECK(!*net_do("{" CONNECT "}") && LOG("MSFT_iSCSITarget.Connect{\"NodeAddress\":\"" IQN "\",\"TargetPortalAddress\":\"nas.local\",\"TargetPortalPortNumber\":3260,\"IsPersistent\":false,\"AuthenticationType\":\"NONE\"};"));
    CHECK(strstr(got, "\"connected\":true,\"disks\":[{\"number\":5,") && strstr(got, "\"start\":false") && !strcmp(net_do("{" CONNECT "}"), "changed") && !F.calls);
    F.connected = false;
    CHECK(!*net_do("{" CONNECT ",\"start\":true,\"user\":\"me\",\"secret\":\"s3cret-s3cret\"}"));
    CHECK(!strncmp(F.log, "service 2;", 10) && strstr(F.log, "\"IsPersistent\":true,\"AuthenticationType\":\"ONEWAYCHAP\",\"ChapUsername\":\"me\",\"ChapSecret\":\"s3cret-s3cret\"}") && strstr(got, "\"start\":true"));
    F.connected = false;
    static const struct { uint32_t code; const char *word; } all[] = { { 0xEFFF0009, "password" }, { 0xEFFF0003, "network" }, { 0xEFFF0029, "changed" }, { 0xEFFF004A, "weak" }, { 0x80041003, "denied" }, { 0xEFFF0001, "engine" } };
    for (int i = 0; i < 6; i++) { F.fail = all[i].code; CHECK(!strcmp(net_do("{" CONNECT ",\"user\":\"me\",\"secret\":\"s3cret-s3cret\"}"), all[i].word) && !F.connected); }
    F.fail = 0;
    F.service_fail = 5;
    CHECK(!strcmp(net_do("{" CONNECT ",\"start\":true}"), "service") && !F.calls);
    F.runs = 0;
    CHECK(!strcmp(net_do("{\"do\":\"find\",\"address\":\"nas.local\"}"), "service") && !F.calls);
    world(); F.target = false;
    CHECK(!strcmp(net_do("{" CONNECT "}"), "changed") && !F.calls);
    CHECK(!*net_do("{\"do\":\"forget\",\"address\":\"nas.local\"}") && !strncmp(F.log, "PO.Remove", 9) && !strcmp(net_do("{\"do\":\"forget\",\"address\":\"nas.local\"}"), "changed"));
}

TEST(net_disconnect) {
#define OFF "{\"do\":\"disconnect\",\"target\":\"" IQN "\"}"
    world();
    CHECK(!strcmp(net_do(OFF), "changed") && !F.calls);
    F.connected = true;
    CHECK(!*net_do(OFF) && LOG("T.Disconnect{};") && strstr(got, "\"connected\":false"));
    F.connected = F.persistent = true;
    CHECK(!*net_do(OFF) && LOG("SE.Unregister{};T.Disconnect{};"));
    F.connected = F.persistent = true;
    F.fail = 0xEFFF0040;
    F.fail_at = "Disconnect";
    CHECK(!strcmp(net_do(OFF), "in_use") && !strcmp(err.check, "start") && F.connected);      /* the answer tells that it doesn't come at the next start */
    F.persistent = false;
    CHECK(!strcmp(net_do(OFF), "in_use") && !err.check[0]);
    F.fail = 0;
    F.disk[5].windows = true;
    CHECK(!strcmp(net_do(OFF), "system") && !F.calls);
    F.disk[5].windows = false;
    info[5].system = true;
    CHECK(!strcmp(net_do(OFF), "system") && !F.calls);
    info[5].system = false;
    info[5].number = 77;                                   /* the disk manager doesn't know the disk: nobody knows if Windows uses it */
    CHECK(!strcmp(net_do(OFF), "changed") && !F.calls);
    info[5].number = 5;
    F.stray = true;                                        /* a session has a disk that isn't in the list */
    CHECK(!strcmp(net_do(OFF), "engine") && !F.calls);
    F.stray = false;
    F.no_used = true;                                      /* the list is empty, and Windows has a disk of a server: it can be this one */
    CHECK(!strcmp(net_do(OFF), "engine") && !F.calls);
    F.no_used = false;
    F.disk[5].windows = false;
    F.no_flags = true;
    CHECK(!strcmp(net_do(OFF), "system") && !F.calls);
    F.no_flags = false;
    F.no_rows = "MSFT_iSCSISessionToDisk";
    CHECK(!strcmp(net_do(OFF), "engine") && !F.calls);
}

/* ---- the real classes, only a read ------------------------------------------------------------------------------------------- */

TEST(the_real_windows) {
    WdWmi w;
    WdErr e = { 0 };
    uint32_t code = 0;
    char one_path[4000] = "";
    HRESULT com = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (!wd_wmi_open(&w, &e)) printf("  no storage classes: %s\n", e.text);
    else {
        JsonNode *d = w.rows(&w, "MSFT_PhysicalDisk", "UniqueId,Size,CanPool,Usage,OperationalStatus", &code);
        JsonNode *p = w.rows(&w, "MSFT_StoragePool", "UniqueId,IsPrimordial", &code), *in = w.rows(&w, "MSFT_StoragePoolToPhysicalDisk", "StoragePool,PhysicalDisk", &code);
        printf("  %d disks, %d pools\n", d ? d->count : -1, p ? p->count : -1);
        if (d && d->count) {
            const JsonNode *one = d->child;
            snprintf(one_path, sizeof one_path, "%s", json_get_str(one, "path") ? json_get_str(one, "path") : "");
            CHECK(json_get_str(one, "path") && json_get_num(one, "Size", 0) > 0 && json_get(one, "CanPool")->type != JSON_NULL && json_get(one, "OperationalStatus")->type == JSON_ARRAY);
        }
        bool same = !in || !in->count || !p || !p->count;      /* a reference and a path are equal texts */
        for (const JsonNode *a = in ? in->child : NULL; a; a = a->next)
            for (const JsonNode *b = p ? p->child : NULL; b; b = b->next) if (json_get_str(a, "StoragePool") && json_get_str(b, "path") && wd_wmi_same(json_get_str(a, "StoragePool"), json_get_str(b, "path"))) same = true;
        CHECK(same);
        json_free(d); json_free(p); json_free(in);
        JsonNode *none = w.rows(&w, "MSFT_NoSuchClass", "A", &code);
        CHECK(!none && code);
        json_free(none);
        /* each method of the two files has these names and types in the real Windows. Nothing is called */
        static const struct { const char *cls, *method, *args; } fits[] = {
            { "MSFT_StoragePool", "GetSupportedSize", "{\"ResiliencySettingName\":\"Mirror\"}" },
            { "MSFT_StoragePool", "CreateVirtualDisk", "{\"FriendlyName\":\"A\",\"ResiliencySettingName\":\"Mirror\",\"ProvisioningType\":2,\"Size\":107374182400,\"RunAsJob\":false}" },
            { "MSFT_StoragePool", "CreateVirtualDisk", "{\"FriendlyName\":\"A\",\"ResiliencySettingName\":\"Mirror\",\"ProvisioningType\":2,\"UseMaximumSize\":true,\"RunAsJob\":false}" },
            { "MSFT_StoragePool", "DeleteObject", "{\"RunAsJob\":false}" },
            { "MSFT_VirtualDisk", "DeleteObject", "{\"RunAsJob\":false}" },
            { "MSFT_VirtualDisk", "Repair", "{\"RunAsJob\":true}" },
            { "MSFT_PhysicalDisk", "SetUsage", "{\"Usage\":4}" },
            { "MSFT_iSCSITargetPortal", "New", "{\"TargetPortalAddress\":\"nas.local\",\"TargetPortalPortNumber\":3260}" },
            { "MSFT_iSCSITargetPortal", "Update", "{\"TargetPortalAddress\":\"nas.local\",\"TargetPortalPortNumber\":3260}" },
            { "MSFT_iSCSITargetPortal", "Remove", "{\"TargetPortalAddress\":\"nas.local\",\"TargetPortalPortNumber\":3260}" },
            { "MSFT_iSCSITarget", "Connect", "{\"NodeAddress\":\"iqn.a\",\"TargetPortalAddress\":\"nas.local\",\"TargetPortalPortNumber\":3260,\"IsPersistent\":true,\"AuthenticationType\":\"ONEWAYCHAP\",\"ChapUsername\":\"u\",\"ChapSecret\":\"123456789012\"}" },
            { "MSFT_iSCSITarget", "Disconnect", "{}" },
            { "MSFT_iSCSISession", "Unregister", "{}" },
        };
        for (size_t i = 0; i < sizeof fits / sizeof *fits; i++) {
            uint32_t r = wd_wmi_fits(&w, fits[i].cls, fits[i].method, fits[i].args);
            if (r) printf("  %s.%s: 0x%08x\n", fits[i].cls, fits[i].method, r);
            CHECK(!r);
        }
        CHECK(wd_wmi_fits(&w, "MSFT_PhysicalDisk", "SetUsage", "{\"Usage\":\"4\"}") && wd_wmi_fits(&w, "MSFT_PhysicalDisk", "SetUsage", "{\"Other\":4}"));
        if (one_path[0]) {                                    /* a list of disks goes as objects */
            char t[9000];
            WdBuf q = { 0 };
            wd_str(&q, one_path, 4000);
            static const char *const with[][2] = { { "MSFT_StorageSubSystem", "CreateStoragePool" }, { "MSFT_StoragePool", "AddPhysicalDisk" }, { "MSFT_StoragePool", "RemovePhysicalDisk" } };
            for (int i = 0; i < 3; i++) {
                snprintf(t, sizeof t, "{%s\"PhysicalDisks\":[%s]%s,\"RunAsJob\":false}", i ? "" : "\"FriendlyName\":\"A\",", q.s, i == 1 ? ",\"Usage\":1" : "");
                uint32_t r = wd_wmi_fits(&w, with[i][0], with[i][1], t);
                if (r) printf("  %s: 0x%08x\n", with[i][1], r);
                CHECK(!r);
            }
            wd_buf_free(&q);
        }
        WdPool pl = { .what = WD_POOL_LIST };                 /* all properties of the list are in the real classes */
        WdNet nl = { .what = WD_NET_LIST };
        WdBuf b = { 0 }, c = { 0 };
        bool pools = wd_pool_work(&w, &list, &pl, &b, &e);
        printf("  list of the pools: %s%s\n", pools ? "yes" : e.code, pools ? "" : e.text);
        CHECK(pools && b.s && !b.bad);
        memset(&e, 0, sizeof e);
        bool net = wd_net_work(&w, &list, &nl, &c, &e);       /* it doesn't start the service */
        printf("  list of the network disks: %s%s\n", net ? c.s : e.code, net ? "" : e.text);
        CHECK(net);
        wd_buf_free(&b);
        wd_buf_free(&c);
        wd_wmi_close(&w);
    }
    if (SUCCEEDED(com)) CoUninitialize();
}

int main(void) {
    RUN(pool_requests);
    RUN(pool_list);
    RUN(a_new_pool);
    RUN(a_new_space);
    RUN(the_disks_of_a_pool);
    RUN(spaces_and_pools_go);
    RUN(the_pool_of_windows);
    RUN(net_requests);
    RUN(net_find_and_connect);
    RUN(net_disconnect);
    RUN(the_real_windows);
    return TEST_EXIT();
}
