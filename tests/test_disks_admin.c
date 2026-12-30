/* test_disks_admin.c: the elevated side of the disk manager (src/plat/win/disks_*.c) without a disk and without administrator rights.
 *
 * Part 1 is pure: requests, identities, command lines, the lines of the engine, the journal, MBR tables and SMART.
 * Part 2 starts the real ConquerorAdmin.exe as a normal process, next to tests/disks_engine_stub.c in the place of partmove.exe and
 * ssdclone.exe, with disks from a JSON file. It ends at once when this process is elevated: an elevated helper works with real disks. */
#include "test.h"
#include <winioctl.h>
#include <objbase.h>
#include <tlhelp32.h>

#include <io.h>
#include <stdlib.h>

#include "disks.h"
#include "elevate.h"
#include "plat/plat_hash.h"
#include "plat/plat_safety.h"
#include "plat/plat_sync.h"
#include "plat/plat_time.h"
#include "plat/win/disks_engine.h"

#define MIB (1024ull * 1024ull)
#define GIB (1024ull * MIB)
#define G_DISK "11111111-2222-3333-4444-555555555555"
#define G_PART1 "aaaaaaaa-0000-0000-0000-000000000001"
#define G_PART2 "aaaaaaaa-0000-0000-0000-000000000002"
#define G_DATA "ebd0a0a2-b9e5-4433-87c0-68b6b72699c7"

/* ---- requests ---------------------------------------------------------------------------------------------------- */

#define DISK "\"disk\":{\"number\":907,\"serial\":\"SN1\",\"model\":\"Test Disk\",\"size\":4294967296,\"guid\":\"" G_DISK "\",\"style\":\"gpt\"}"
#define TARGET "{\"number\":908,\"serial\":\"SN2\",\"model\":\"Test Disk\",\"size\":8589934592,\"guid\":null,\"style\":\"blank\"}"
#define PART "\"part\":{\"number\":2,\"start\":1048576,\"length\":1073741824,\"guid\":\"" G_PART1 "\"}"
#define PLAN(op, rest) "{\"v\":1,\"id\":7,\"req\":\"plan\",\"op\":\"" op "\"," DISK rest "}"

static bool req_ok(const char *line, WdReq *r) {
    WdErr e = { 0 };
    bool ok = wd_parse_request(line, r, &e);
    if (!ok) printf("  %s: %s\n  %s\n", e.code, e.text, line);
    return ok;
}

static const char *req_code(const char *line) {
    static WdErr e;
    WdReq r;
    memset(&e, 0, sizeof e);
    return wd_parse_request(line, &r, &e) ? "accepted" : e.code && e.text[0] ? e.code : "no code";
}
#define BAD(line) CHECK(!strcmp(req_code(line), "protocol"))

TEST(requests_ok) {
    WdReq r;
    CHECK(req_ok(PLAN("format", "," PART ",\"args\":{\"fs\":\"NTFS\",\"label\":\"My \\\"disk\\\"\",\"full\":true}"), &r));
    CHECK(r.kind == WD_PLAN && r.id == 7 && r.op == DISK_OP_FORMAT && r.has_part && r.part.number == 2 && r.part.start == MIB && r.part.length == GIB);
    CHECK(r.disk.number == 907 && r.disk.size == 4 * GIB && r.disk.style == DISK_GPT && !strcmp(r.disk.guid, G_DISK) && !strcmp(r.disk.model, "Test Disk"));
    CHECK(!strcmp(r.fs, "NTFS") && !strcmp(r.label, "My \"disk\"") && r.full);
    CHECK(req_ok(PLAN("label", "," PART ",\"args\":{\"label\":\"\"}"), &r) && r.op == DISK_OP_LABEL && !r.label[0]);
    CHECK(req_ok(PLAN("letter", "," PART ",\"args\":{\"letter\":\"E\"}"), &r) && !strcmp(r.letter, "E"));
    CHECK(req_ok(PLAN("letter", "," PART ",\"args\":{\"letter\":null}"), &r) && !strcmp(r.letter, "none"));
    CHECK(req_ok(PLAN("create", ",\"args\":{\"offset\":2097152,\"size\":10485760,\"fs\":\"exFAT\",\"label\":\"x\",\"letter\":\"auto\"}"), &r));
    CHECK(r.offset == 2 * MIB && r.size == 10 * MIB && !r.has_part && !strcmp(r.letter, "auto"));
    CHECK(req_ok(PLAN("delete", "," PART ",\"args\":{}"), &r) && r.op == DISK_OP_DELETE);
    CHECK(req_ok(PLAN("resize", "," PART ",\"args\":{}"), &r) && r.size == 0);
    CHECK(req_ok(PLAN("resize", "," PART ",\"args\":{\"size\":536870912}"), &r) && r.size == 512 * MIB);
    CHECK(req_ok(PLAN("setup", ",\"args\":{\"style\":\"mbr\",\"fs\":\"FAT32\",\"label\":\"USB\"}"), &r) && r.style == DISK_MBR);
    CHECK(req_ok(PLAN("allocate", "," PART ",\"args\":{\"from\":3,\"from_start\":3221225472,\"size\":1048576}"), &r) && r.from == 3 && r.from_start == 3221225472ull);
    CHECK(req_ok(PLAN("clone", ",\"args\":{\"target\":" TARGET ",\"grow\":true}"), &r) && r.target.number == 908 && r.grow && r.target.style == DISK_BLANK && !r.target.guid[0]);
    CHECK(req_ok(PLAN("backup", "," PART ",\"args\":{\"file\":\"D:\\\\back up\\\\a.pmimg\"}"), &r) && !strcmp(r.file, "D:\\back up\\a.pmimg"));
    CHECK(req_ok(PLAN("restore", ",\"args\":{\"file\":\"D:\\\\a.pmimg\",\"offset\":1048576}"), &r) && !r.has_part && r.offset == MIB);
    CHECK(req_ok(PLAN("restore", "," PART ",\"args\":{\"file\":\"D:\\\\a.pmimg\",\"offset\":1048576}"), &r) && r.has_part);
    CHECK(req_ok(PLAN("resume", ",\"args\":{}"), &r) && r.op == DISK_OP_RESUME);
    CHECK(req_ok("{\"v\":1,\"id\":8,\"req\":\"apply\",\"plan\":3}", &r) && r.kind == WD_APPLY && r.plan == 3 && r.id == 8);
    CHECK(req_ok("{\"v\":1,\"id\":8,\"req\":\"resume\",\"plan\":3}", &r) && r.kind == WD_RESUME);
    CHECK(req_ok("{\"v\":1,\"id\":8,\"req\":\"stop\"}", &r) && r.kind == WD_STOP);
    CHECK(req_ok("{\"v\":1,\"id\":8,\"req\":\"status\"}", &r) && r.kind == WD_STATUS);
    CHECK(req_ok("{\"v\":1,\"id\":8,\"req\":\"close\"}", &r) && r.kind == WD_CLOSE);
    CHECK(req_ok("{\"v\":1,\"id\":8,\"req\":\"health\"," DISK "}", &r) && r.kind == WD_HEALTH && r.disk.number == 907);
}

TEST(requests_refused) {
    BAD("");
    BAD("hello");
    BAD("[]");
    BAD("{}");
    BAD("{\"v\":2,\"id\":7,\"req\":\"stop\"}");
    BAD("{\"v\":1,\"id\":0,\"req\":\"stop\"}");
    BAD("{\"v\":1,\"id\":-1,\"req\":\"stop\"}");
    BAD("{\"v\":1,\"id\":1.5,\"req\":\"stop\"}");
    BAD("{\"v\":1,\"req\":\"stop\"}");
    BAD("{\"v\":1,\"id\":7,\"req\":\"run\"}");
    BAD("{\"v\":1,\"id\":7,\"req\":\"stop\",\"plan\":1}");
    BAD("{\"v\":1,\"id\":7,\"req\":\"apply\"}");
    BAD("{\"v\":1,\"id\":7,\"req\":\"apply\",\"plan\":1,\"args\":{\"force\":true}}");     /* an apply carries no other value */
    BAD("{\"v\":1,\"id\":7,\"req\":\"apply\",\"plan\":\"1\"}");
    BAD("{\"v\":1,\"id\":7,\"req\":\"apply\",\"plan\":1,\"plan\":2}");                   /* two readers can take different ones */
    CHECK(!strcmp(req_code(PLAN("wipe", "," PART ",\"args\":{}")), "unsupported"));
    BAD(PLAN("format", ",\"args\":{\"fs\":\"NTFS\",\"label\":\"\",\"full\":false}"));            /* no partition */
    BAD(PLAN("setup", "," PART ",\"args\":{\"style\":\"gpt\",\"fs\":\"NTFS\",\"label\":\"\"}"));  /* a partition for a full disk */
    BAD(PLAN("format", "," PART ",\"args\":{\"fs\":\"NTFS\",\"label\":\"\"}"));
    BAD(PLAN("format", "," PART ",\"args\":{\"fs\":\"ReFS\",\"label\":\"\",\"full\":false}"));
    BAD(PLAN("format", "," PART ",\"args\":{\"fs\":\"NTFS\",\"label\":\"\",\"full\":1}"));
    BAD(PLAN("format", "," PART ",\"args\":{\"fs\":\"NTFS\",\"label\":\"--apply\",\"full\":false}"));
    BAD(PLAN("format", "," PART ",\"args\":{\"fs\":\"NTFS\",\"label\":\"a\\u0000b\",\"full\":false}"));
    BAD(PLAN("format", "," PART ",\"args\":{\"fs\":\"NTFS\",\"label\":\"a\\nb\",\"full\":false}"));
    BAD(PLAN("format", "," PART ",\"args\":{\"fs\":\"NTFS\",\"label\":\"\",\"full\":false,\"force_system\":true}"));
    BAD(PLAN("letter", "," PART ",\"args\":{\"letter\":\"e\"}"));
    BAD(PLAN("letter", "," PART ",\"args\":{\"letter\":\"EF\"}"));
    BAD(PLAN("letter", "," PART ",\"args\":{\"letter\":\"auto\"}"));
    BAD(PLAN("letter", "," PART ",\"args\":{}"));
    BAD(PLAN("create", ",\"args\":{\"offset\":-1,\"size\":10485760,\"fs\":\"NTFS\",\"label\":\"x\",\"letter\":\"auto\"}"));
    BAD(PLAN("create", ",\"args\":{\"offset\":1e300,\"size\":10485760,\"fs\":\"NTFS\",\"label\":\"x\",\"letter\":\"auto\"}"));
    BAD(PLAN("create", ",\"args\":{\"offset\":9007199254740993,\"size\":10485760,\"fs\":\"NTFS\",\"label\":\"x\",\"letter\":\"auto\"}"));
    BAD(PLAN("resize", "," PART ",\"args\":{\"size\":0}"));
    BAD(PLAN("resize", "," PART));
    BAD(PLAN("allocate", "," PART ",\"args\":{\"from\":2,\"from_start\":2147483648,\"size\":1048576}"));                 /* from itself */
    BAD(PLAN("allocate", "," PART ",\"args\":{\"from\":3,\"from_start\":3221225472,\"size\":0}"));
    BAD(PLAN("clone", ",\"args\":{\"target\":{\"number\":907},\"grow\":false}"));
    BAD(PLAN("clone", ",\"args\":{\"target\":{\"number\":907,\"serial\":\"\",\"model\":\"\",\"size\":1,\"guid\":null,\"style\":\"gpt\"},\"grow\":false}"));
    BAD(PLAN("backup", "," PART ",\"args\":{\"file\":\"a.pmimg\"}"));
    BAD(PLAN("backup", "," PART ",\"args\":{\"file\":\"\\\\\\\\server\\\\x\\\\a.pmimg\"}"));
    BAD(PLAN("backup", "," PART ",\"args\":{\"file\":\"\\\\\\\\.\\\\PhysicalDrive0\"}"));
    BAD(PLAN("backup", "," PART ",\"args\":{\"file\":\"D:\\\\a.txt:stream\"}"));
    BAD(PLAN("backup", "," PART ",\"args\":{\"file\":\"D:\\\\x\\\\..\\\\a\"}"));
    BAD(PLAN("restore", "," PART ",\"args\":{\"file\":\"D:\\\\a.pmimg\",\"offset\":2097152}"));    /* not the start of the partition */
    BAD("{\"v\":1,\"id\":7,\"req\":\"health\",\"disk\":{\"number\":3}}");
    BAD("{\"v\":1,\"id\":7,\"req\":\"health\",\"disk\":{\"number\":3,\"serial\":\"\",\"model\":\"\",\"size\":10,\"guid\":\"{x}\",\"style\":\"gpt\"}}");
    BAD("{\"v\":1,\"id\":7,\"req\":\"health\",\"disk\":{\"number\":3,\"serial\":\"\",\"model\":\"\",\"size\":10,\"guid\":null,\"style\":\"ufs\"}}");
}

/* ---- identities -------------------------------------------------------------------------------------------------- */

static GUID guid(const char *s) {
    wchar_t w[48];
    GUID g = { 0 };
    swprintf(w, 48, L"{%hs}", s);
    CLSIDFromString(w, &g);
    return g;
}

static size_t descriptor(uint8_t *b, const char *model, const char *serial) {
    STORAGE_DEVICE_DESCRIPTOR d = { 0 };
    size_t head = sizeof d, m = head, s = m + strlen(model) + 1, end = s + strlen(serial) + 1;
    d.Version = sizeof d;
    d.Size = (DWORD)end;
    d.BusType = BusTypeUsb;
    d.ProductIdOffset = (DWORD)m;
    d.SerialNumberOffset = serial[0] ? (DWORD)s : 0;
    memcpy(b, &d, sizeof d);
    strcpy((char *)b + m, model);
    strcpy((char *)b + s, serial);
    return end;
}

static uint8_t layout[sizeof(DRIVE_LAYOUT_INFORMATION_EX) + 16 * sizeof(PARTITION_INFORMATION_EX)];
#define L ((DRIVE_LAYOUT_INFORMATION_EX *)layout)

static size_t gpt(void) {
    memset(layout, 0, sizeof layout);
    L->PartitionStyle = PARTITION_STYLE_GPT;
    L->PartitionCount = 2;
    L->Gpt.DiskId = guid(G_DISK);
    L->Gpt.StartingUsableOffset.QuadPart = 17408;
    L->Gpt.UsableLength.QuadPart = (LONGLONG)(4 * GIB - 2 * 17408);
    L->Gpt.MaxPartitionCount = 128;
    for (int i = 0; i < 2; i++) {
        PARTITION_INFORMATION_EX *p = &L->PartitionEntry[i];
        p->PartitionStyle = PARTITION_STYLE_GPT;
        p->PartitionNumber = (DWORD)i + 1;
        p->StartingOffset.QuadPart = (LONGLONG)(i ? 2 * GIB : MIB);
        p->PartitionLength.QuadPart = (LONGLONG)GIB;
        p->Gpt.PartitionType = guid(G_DATA);
        p->Gpt.PartitionId = guid(i ? G_PART2 : G_PART1);
    }
    return sizeof(DRIVE_LAYOUT_INFORMATION_EX) + sizeof(PARTITION_INFORMATION_EX);
}

static size_t mbr(void) {
    memset(layout, 0, sizeof layout);
    L->PartitionStyle = PARTITION_STYLE_MBR;
    L->PartitionCount = 4;
    L->Mbr.Signature = 0x1234ABCD;
    PARTITION_INFORMATION_EX *p = &L->PartitionEntry[0];
    p->PartitionNumber = 1;
    p->StartingOffset.QuadPart = (LONGLONG)MIB;
    p->PartitionLength.QuadPart = (LONGLONG)GIB;
    p->Mbr.PartitionType = 7;
    return offsetof(DRIVE_LAYOUT_INFORMATION_EX, PartitionEntry) + 4 * sizeof(PARTITION_INFORMATION_EX);
}

static bool make_id(WdId *id, size_t len) {
    uint8_t d[256];
    size_t n = descriptor(d, "Test Disk", " SN1 ");
    return wd_id_from(907, 4 * GIB, 512, d, n, layout, len, id);
}

TEST(identity) {
    static WdId a, b;
    CHECK(make_id(&a, gpt()));
    CHECK(a.style == DISK_GPT && a.n == 2 && !strcmp(a.serial, "SN1") && !strcmp(a.model, "Test Disk") && !strcmp(a.guid, G_DISK));
    b = a;
    CHECK(!wd_id_diff(&a, &b));
    b.number = 908;                                  /* Windows can give a disk another number: it is not the identity */
    CHECK(!wd_id_diff(&a, &b));
    WdId none = a;                                   /* two empty places are no proof that two disks are the same */
    CHECK(wd_id_known(&none));
    none.serial[0] = 0; CHECK(wd_id_known(&none));
    none.guid[0] = 0; none.path[0] = 0; CHECK(!wd_id_known(&none));
    strcpy(none.path, "x"); CHECK(wd_id_known(&none));
#define DIFF(change, name) do { b = a; change; const char *d_ = wd_id_diff(&a, &b); CHECK(d_ && !strcmp(d_, name)); } while (0)
    DIFF(strcpy(b.serial, "SN2"), "serial number");
    DIFF(strcpy(b.model, "Other"), "model");
    DIFF(b.size += 512, "size");
    DIFF(b.sector = 4096, "sector size");
    DIFF(strcpy(b.path, "\\\\?\\usb#2"), "place of the device");
    DIFF(b.style = DISK_MBR, "partition style");
    DIFF(b.guid[0] = '2', "disk GUID");
    DIFF(b.signature = 1, "disk signature");
    DIFF(b.n = 1, "number of partitions");
    DIFF(b.e[1].start += 512, "partition table");
    DIFF(b.e[1].length += 512, "partition table");
    DIFF(b.e[1].number = 5, "partition table");
    DIFF(b.e[1].id[0] ^= 1, "partition table");
    DIFF(b.e[1].type[0] ^= 1, "partition table");

    WdDiskRef r = { .number = 907, .size = 4 * GIB, .style = DISK_GPT, .serial = "SN1", .model = "Test Disk", .guid = G_DISK };
    CHECK(!wd_id_diff_ref(&a, &r));
    WdDiskRef q = r; q.number = 1; CHECK(wd_id_diff_ref(&a, &q));
    q = r; q.serial[0] = 0; CHECK(wd_id_diff_ref(&a, &q));
    q = r; q.model[0] = 'x'; CHECK(wd_id_diff_ref(&a, &q));
    q = r; q.size--; CHECK(wd_id_diff_ref(&a, &q));
    q = r; q.guid[0] = 0; CHECK(wd_id_diff_ref(&a, &q));
    q = r; q.style = DISK_MBR; CHECK(wd_id_diff_ref(&a, &q));

    WdPartRef p = { 2, 2 * GIB, GIB, G_PART2 };
    CHECK(wd_id_part(&a, &p) == &a.e[1]);
    WdPartRef o = p; o.number = 1; CHECK(!wd_id_part(&a, &o));
    o = p; o.start += 512; CHECK(!wd_id_part(&a, &o));
    o = p; o.length -= 512; CHECK(!wd_id_part(&a, &o));
    o = p; strcpy(o.guid, G_PART1); CHECK(!wd_id_part(&a, &o));
    o = p; o.guid[0] = 0; CHECK(!wd_id_part(&a, &o));

    char text[1000];
    CHECK(wd_expect(&a, text, sizeof text));
    CHECK(!strcmp(text, "v2:4294967296:534e31:" G_DISK ":1,1048576,1073741824," G_PART1 ";2,2147483648,1073741824," G_PART2));
    CHECK(!wd_expect(&a, text, 60));
    CHECK(make_id(&a, mbr()) && a.style == DISK_MBR && a.signature == 0x1234ABCD && a.n == 1 && a.e[0].type[0] == 7);
    CHECK(wd_expect(&a, text, sizeof text) && !strcmp(text, "v2:4294967296:534e31:-:1,1048576,1073741824,-"));
    WdPartRef m = { 1, MIB, GIB, "" };
    CHECK(wd_id_part(&a, &m) != NULL);
    memset(layout, 0, sizeof layout);
    L->PartitionStyle = PARTITION_STYLE_RAW;
    CHECK(make_id(&a, sizeof(DRIVE_LAYOUT_INFORMATION_EX)) && a.style == DISK_BLANK && a.n == 0);
    CHECK(wd_expect(&a, text, sizeof text) && !strcmp(text, "v2:4294967296:534e31:-:-"));
    memset(layout, 0, sizeof layout);                /* the real answer of Windows 11 for a blank disk: 48 bytes, MBR, no place, no signature */
    CHECK(make_id(&a, 48) && a.style == DISK_BLANK && a.n == 0 && !a.signature);
    L->Mbr.Signature = 7;
    CHECK(make_id(&a, 48) && a.style == DISK_MBR && a.n == 0 && a.signature == 7);     /* a table without a partition */
    CHECK(!make_id(&a, 10));
    gpt();
    CHECK(!make_id(&a, 60));                         /* fewer bytes than its count of partitions */
}

/* ---- command lines ------------------------------------------------------------------------------------------------ */

static char last_cmd[40000];
static const char *command(const char *line, bool apply, const WdId *id, const WdId *target, bool system, bool alloc_journal, bool used) {
    static const WdPaths paths = { L"C:\\Program Files\\Conqueror\\partmove.exe", L"C:\\PD\\disks\\partmove.journal", L"C:\\PD\\disks\\engine.log" };
    WdReq r;
    last_cmd[0] = 0;
    if (!req_ok(line, &r)) return "";
    wchar_t *w = wd_command(&r, &paths, apply, id, target, system, alloc_journal, used);
    if (!w) return "";
    WideCharToMultiByte(CP_UTF8, 0, w, -1, last_cmd, sizeof last_cmd, NULL, NULL);
    free(w);
    return last_cmd;
}

#define EXE "\"C:\\Program Files\\Conqueror\\partmove.exe\" "
#define EXPECT "v2:4294967296:534e31:" G_DISK ":1,1048576,1073741824," G_PART1 ";2,2147483648,1073741824," G_PART2
#define APPLY " --apply --yes --stdin-stop --log C:\\PD\\disks\\engine.log --expect-device " EXPECT
#define JOURNAL " --journal C:\\PD\\disks\\partmove.journal"

TEST(command_lines) {
    static WdId id, target;
    CHECK(make_id(&id, gpt()));
    target = id;
    target.number = 908;
    target.n = 0;
    strcpy(target.serial, "SN2");
    const char *format = PLAN("format", "," PART ",\"args\":{\"fs\":\"NTFS\",\"label\":\"a b\\\\\",\"full\":false}");
    CHECK(!strcmp(command(format, false, &id, NULL, false, false, false), EXE "format 907 2 --fs ntfs --label \"a b\\\\\" --json"));
    CHECK(!strcmp(command(format, true, &id, NULL, false, false, false), EXE "format 907 2 --fs ntfs --label \"a b\\\\\" --json" APPLY));
    CHECK(strstr(command(PLAN("format", "," PART ",\"args\":{\"fs\":\"exFAT\",\"label\":\"x\\\" --force-system\",\"full\":true}"), true, &id, NULL, false, false, false),
                 "--label \"x\\\" --force-system\" --full --json"));                  /* it stays one argument */
    CHECK(!strcmp(command(PLAN("create", ",\"args\":{\"offset\":2097152,\"size\":10485760,\"fs\":\"FAT32\",\"label\":\"\",\"letter\":\"none\"}"), true, &id, NULL, false, false, false),
                  EXE "create 907 --size 10485760 --offset 2097152 --fs fat32 --no-letter --json" APPLY));
    CHECK(strstr(command(PLAN("create", ",\"args\":{\"offset\":2097152,\"size\":10485760,\"fs\":\"FAT32\",\"label\":\"\",\"letter\":\"K\"}"), false, &id, NULL, false, false, false), " --letter K --json"));
    CHECK(!strcmp(command(PLAN("delete", "," PART ",\"args\":{}"), true, &id, NULL, false, false, false), EXE "delete 907 2 --json" APPLY));
    CHECK(!strcmp(command(PLAN("resize", "," PART ",\"args\":{}"), false, &id, NULL, false, false, false), EXE "resize 907 2 --by 0 --json"));
    CHECK(!command(PLAN("resize", "," PART ",\"args\":{}"), true, &id, NULL, false, false, false)[0]);      /* a range never applies */
    CHECK(!strcmp(command(PLAN("resize", "," PART ",\"args\":{\"size\":536870912}"), true, &id, NULL, false, false, false), EXE "resize 907 2 --size 536870912 --json" APPLY));
    const char *allocate = PLAN("allocate", "," PART ",\"args\":{\"from\":3,\"from_start\":3221225472,\"size\":1048576}");
    CHECK(!strcmp(command(allocate, true, &id, NULL, false, false, false), EXE "allocate 907 --from 3 --to 2 --size 1048576 --json" JOURNAL APPLY));
    CHECK(!strcmp(command(allocate, true, &id, NULL, true, false, false), EXE "allocate 907 --from 3 --to 2 --size 1048576 --json" JOURNAL " --allow-system-disk" APPLY));
    CHECK(!strcmp(command(PLAN("backup", "," PART ",\"args\":{\"file\":\"D:\\\\a b.pmimg\"}"), true, &id, NULL, true, false, false), EXE "backup 907 2 --to \"D:\\a b.pmimg\" --json" APPLY));
    CHECK(!strcmp(command(PLAN("restore", ",\"args\":{\"file\":\"D:\\\\a.pmimg\",\"offset\":1048576}"), true, &id, NULL, false, false, false), EXE "restore D:\\a.pmimg 907 --new --offset 1048576 --json" APPLY));
    CHECK(!strcmp(command(PLAN("restore", "," PART ",\"args\":{\"file\":\"D:\\\\a.pmimg\",\"offset\":1048576}"), true, &id, NULL, false, false, false), EXE "restore D:\\a.pmimg 907 --part 2 --json" APPLY));
    CHECK(!strcmp(command(PLAN("resume", ",\"args\":{}"), true, &id, NULL, false, true, false), EXE "resume --json" JOURNAL APPLY));
    CHECK(strstr(command(PLAN("resume", ",\"args\":{}"), true, &id, NULL, true, true, false), "--allow-system-disk"));
    CHECK(!strstr(command(PLAN("resume", ",\"args\":{}"), true, &id, NULL, true, false, false), "--allow-system-disk"));
    const char *clone = PLAN("clone", ",\"args\":{\"target\":" TARGET ",\"grow\":true}");
    CHECK(!strcmp(command(clone, false, &id, &target, false, false, true), EXE "clone 907 908 --grow-c --plan-used-target --json"));
    CHECK(!strcmp(command(clone, true, &id, &target, false, false, true), EXE "clone 907 908 --grow-c --json --apply --yes --stdin-stop --log C:\\PD\\disks\\engine.log"
                  " --expect-device v2:4294967296:534e32:" G_DISK ":- --expect-source " EXPECT));
    CHECK(!command(clone, true, &id, NULL, false, false, false)[0]);
    /* the engine never gets label, letter and setup */
    CHECK(!command(PLAN("label", "," PART ",\"args\":{\"label\":\"x\"}"), true, &id, NULL, false, false, false)[0]);
    CHECK(!command(PLAN("setup", ",\"args\":{\"style\":\"gpt\",\"fs\":\"NTFS\",\"label\":\"\"}"), true, &id, NULL, false, false, false)[0]);

    /* a system disk gets the switch only for allocate, and no request gets --force-system */
    static const char *const all[] = {
        PLAN("format", "," PART ",\"args\":{\"fs\":\"NTFS\",\"label\":\"\",\"full\":false}"), PLAN("delete", "," PART ",\"args\":{}"),
        PLAN("create", ",\"args\":{\"offset\":2097152,\"size\":10485760,\"fs\":\"FAT32\",\"label\":\"\",\"letter\":\"K\"}"),
        PLAN("resize", "," PART ",\"args\":{\"size\":536870912}"), PLAN("backup", "," PART ",\"args\":{\"file\":\"D:\\\\a\"}"),
        PLAN("restore", ",\"args\":{\"file\":\"D:\\\\a\",\"offset\":1048576}"), PLAN("clone", ",\"args\":{\"target\":" TARGET ",\"grow\":false}") };
    for (int i = 0; i < 7; i++)
        for (int apply = 0; apply < 2; apply++) {
            const char *c = command(all[i], apply != 0, &id, &target, true, true, true);
            CHECK(c[0] && !strstr(c, "--allow-system-disk") && !strstr(c, "force"));
            CHECK((strstr(c, "--expect-device v2:") != NULL) == (apply != 0) && (strstr(c, "--apply") != NULL) == (apply != 0));
        }
}

/* ---- the lines of the engine -------------------------------------------------------------------------------------- */

#define E_TARGET(serial, size, start) "{\"number\":907,\"model\":\"Test Disk\",\"serial\":\"" serial "\",\"bus\":\"USB\",\"size\":" size ",\"disk_guid\":\"" G_DISK "\"," \
    "\"system\":false,\"removable\":true,\"style\":\"GPT\",\"parts\":[{\"number\":1,\"start\":" start ",\"length\":1073741824,\"kind\":\"data\",\"id\":\"" G_PART1 "\",\"mount\":\"E:\"}," \
    "{\"number\":2,\"start\":2147483648,\"length\":1073741824,\"kind\":\"data\",\"id\":\"" G_PART2 "\",\"mount\":\"\"}]}"
#define E_SAME E_TARGET("SN1", "4294967296", "1048576")
#define PART1 "\"part\":{\"number\":1,\"start\":1048576,\"length\":1073741824,\"guid\":\"" G_PART1 "\"}"
#define E_FORMAT(target) "{\"event\":\"plan\",\"op\":\"format\",\"disk\":907,\"partition\":1,\"part_id\":\"" G_PART1 "\",\"kind\":\"basic\",\"start\":1048576,\"length\":1073741824,\"fs\":\"NTFS\"," \
    "\"label\":null,\"quick\":true,\"checks\":[{\"id\":\"bitlocker\",\"status\":\"ok\",\"name\":\"BitLocker\",\"detail\":\"off\",\"fix\":\"\"}," \
    "{\"id\":\"open\",\"status\":\"warn\",\"name\":\"n\",\"detail\":\"d \\\"q\\\"\",\"fix\":\"close it\",\"action\":null}],\"apply\":false,\"target\":" target "}"

static WdRun run_of(const char *request, const char *const *lines, bool dry) {
    static WdReq r;
    static WdId id;
    static WdRun run;
    make_id(&id, gpt());
    memset(&run, 0, sizeof run);
    CHECK(req_ok(request, &r));
    run.op = r.op;
    run.id = r.id;
    run.dry = dry;
    run.req = &r;
    run.disk = run.target = &id;
    for (int i = 0; lines[i]; i++) {
        WdBuf b = { 0 };
        wd_run_line(&run, lines[i], &b);
        wd_buf_free(&b);
    }
    return run;
}
#define LINES(...) (const char *const[]) { __VA_ARGS__, NULL }

TEST(engine_plans) {
    const char *format = PLAN("format", "," PART1 ",\"args\":{\"fs\":\"NTFS\",\"label\":\"\",\"full\":false}");
    WdRun r = run_of(format, LINES(E_FORMAT(E_SAME), "{\"event\":\"dry_run\"}"), true);
    CHECK(r.has_plan && r.has_dry_run && !r.error.code && r.checks.count == 2 && !r.checks.failed && r.n_steps == 1);
    CHECK(!strcmp(r.checks.json.s, "{\"id\":\"bitlocker\",\"status\":\"ok\",\"detail\":\"off\",\"fix\":null},"
                                   "{\"id\":\"open\",\"status\":\"warn\",\"detail\":\"d \\\"q\\\"\",\"fix\":\"close it\"}"));
    CHECK(!strcmp(r.steps.s, "{\"n\":1,\"kind\":\"format\",\"partition\":1,\"from\":1048576,\"to\":1048576,\"length\":1073741824}"));
    wd_run_free(&r);
    /* the plan of the engine for a disk or partition that is not the one of the request */
#define OTHER(target, want) do { r = run_of(format, LINES(E_FORMAT(target)), true); CHECK(r.error.code && !strcmp(r.error.code, want)); wd_run_free(&r); } while (0)
    OTHER(E_TARGET("SN9", "4294967296", "1048576"), "identity");
    OTHER(E_TARGET("SN1", "4294967297", "1048576"), "identity");
    OTHER(E_TARGET("SN1", "4294967296", "1048577"), "identity");
    OTHER("null", "identity");
    r = run_of(PLAN("format", "," PART ",\"args\":{\"fs\":\"NTFS\",\"label\":\"\",\"full\":false}"), LINES(E_FORMAT(E_SAME)), true);
    CHECK(r.error.code && !strcmp(r.error.code, "engine"));
    wd_run_free(&r);
    r = run_of(PLAN("delete", "," PART1 ",\"args\":{}"), LINES(E_FORMAT(E_SAME)), true);
    CHECK(r.error.code != NULL);
    wd_run_free(&r);
    r = run_of(format, LINES(E_FORMAT(E_SAME), E_FORMAT(E_SAME)), true);
    CHECK(r.error.code != NULL);
    wd_run_free(&r);
    r = run_of(format, LINES("{\"event\":\"error\",\"message\":\"pre-check failed: x\"}"), true);
    CHECK(!r.has_plan && !strcmp(r.error.code, "check") && !strcmp(r.error.text, "pre-check failed: x"));
    wd_run_free(&r);
    /* a check that this version does not know, with a status that it does not know, stops the plan */
    r = run_of(format, LINES("{\"event\":\"plan\",\"op\":\"format\",\"partition\":1,\"part_id\":\"" G_PART1 "\",\"start\":1048576,\"length\":1073741824,"
                             "\"checks\":[{\"id\":\"new\",\"status\":\"maybe\",\"detail\":\"?\"}],\"target\":" E_SAME "}"), true);
    CHECK(!r.error.code && r.checks.failed);
    wd_run_free(&r);

    r = run_of(PLAN("allocate", "," PART1 ",\"args\":{\"from\":2,\"from_start\":2147483648,\"size\":1048576}"),
               LINES("{\"event\":\"plan\",\"disk\":907,\"from\":2,\"to\":1,\"size\":1048576,\"free\":0,\"steps\":["
                     "{\"n\":1,\"kind\":\"shrink\",\"partition\":2,\"from_length\":1073741824,\"new_length\":1072693248},"
                     "{\"n\":2,\"kind\":\"move\",\"partition\":2,\"type\":\"x\",\"kind_name\":\"basic\",\"from\":2147483648,\"to\":2148532224,\"length\":1072693248},"
                     "{\"n\":3,\"kind\":\"extend\",\"partition\":1,\"from_length\":1073741824,\"new_length\":1074790400}],\"checks\":[],\"moves\":[2],\"max_size\":900000000,"
                     "\"target\":" E_SAME ",\"apply\":false}", "{\"event\":\"dry_run\"}"), true);
    CHECK(!r.error.code && r.n_steps == 3 && r.max == 900000000);
    CHECK(strstr(r.steps.s, "\"kind\":\"shrink\",\"partition\":2,\"from\":1073741824,\"to\":1072693248,\"length\":1048576}"));
    CHECK(strstr(r.steps.s, "\"kind\":\"move\",\"partition\":2,\"from\":2147483648,\"to\":2148532224,\"length\":1072693248}"));
    wd_run_free(&r);
    r = run_of(PLAN("allocate", "," PART1 ",\"args\":{\"from\":2,\"from_start\":2147483648,\"size\":2097152}"),
               LINES("{\"event\":\"plan\",\"from\":2,\"to\":1,\"size\":1048576,\"steps\":[],\"checks\":[],\"target\":" E_SAME "}"), true);
    CHECK(r.error.code != NULL);                     /* another size than the user confirmed */
    wd_run_free(&r);
#define E_RESIZE(len) "{\"event\":\"plan\",\"op\":\"resize\",\"partition\":1,\"part_id\":\"" G_PART1 "\",\"start\":1048576,\"length\":1073741824,\"new_length\":" len \
    ",\"min_length\":104857600,\"max_length\":2146435072,\"checks\":[],\"target\":" E_SAME "}"
    r = run_of(PLAN("resize", "," PART1 ",\"args\":{}"), LINES(E_RESIZE("1073741824")), true);
    CHECK(!r.error.code && r.min == 104857600 && r.max == 2146435072 && r.n_steps == 0);
    wd_run_free(&r);
    r = run_of(PLAN("resize", "," PART1 ",\"args\":{\"size\":536870912}"), LINES(E_RESIZE("536870912")), true);
    CHECK(!r.error.code && r.n_steps == 1);
    wd_run_free(&r);
    r = run_of(PLAN("resize", "," PART1 ",\"args\":{\"size\":536870912}"), LINES(E_RESIZE("536870400")), true);
    CHECK(r.error.code != NULL);
    wd_run_free(&r);
    const char *create = PLAN("create", ",\"args\":{\"offset\":3221225472,\"size\":104857600,\"fs\":\"NTFS\",\"label\":\"\",\"letter\":\"auto\"}");
#define E_CREATE(start, len) "{\"event\":\"plan\",\"op\":\"create\",\"partition\":3,\"start\":" start ",\"length\":" len ",\"checks\":[],\"target\":" E_SAME "}"
    r = run_of(create, LINES(E_CREATE("3221225472", "104857600")), true); CHECK(!r.error.code); wd_run_free(&r);
    r = run_of(create, LINES(E_CREATE("3220176896", "104857600")), true); CHECK(r.error.code != NULL); wd_run_free(&r);
    r = run_of(create, LINES(E_CREATE("3221225472", "104858112")), true); CHECK(r.error.code != NULL); wd_run_free(&r);
}

static char sent[4000];
static const char *line_of(WdRun *r, const char *line) {
    WdBuf b = { 0 };
    sent[0] = 0;
    if (wd_run_line(r, line, &b)) snprintf(sent, sizeof sent, "%s", b.s);
    wd_buf_free(&b);
    JsonNode *o = sent[0] ? json_parse(sent, strlen(sent)) : NULL;
    CHECK(!sent[0] || o);
    json_free(o);
    return sent;
}
static const char *end_of(WdRun *r, uint32_t code) {
    WdBuf b = { 0 };
    wd_run_end(r, code, &b);
    snprintf(sent, sizeof sent, "%s", b.s ? b.s : "");
    wd_buf_free(&b);
    return sent;
}

TEST(engine_jobs) {
    WdRun r = { .op = DISK_OP_ALLOCATE, .id = 5 };
    CHECK(!line_of(&r, "{\"event\":\"plan\"}")[0]);
    CHECK(!line_of(&r, "{\"event\":\"step\",\"n\":2,\"of\":3,\"kind\":\"move\",\"partition\":4,\"state\":\"start\"}")[0]);
    CHECK(!strcmp(line_of(&r, "{\"event\":\"progress\",\"step\":2,\"done\":5,\"total\":10,\"overall_done\":25,\"overall_total\":40,\"rate\":7}"),
                  "{\"event\":\"progress\",\"id\":5,\"phase\":\"copy\",\"step\":2,\"steps\":3,\"done\":25,\"total\":40,\"rate\":7}"));
    CHECK(!strcmp(line_of(&r, "{\"event\":\"warning\",\"message\":\"a \\\\ b\"}"), "{\"event\":\"warning\",\"id\":5,\"message\":\"a \\\\ b\"}"));
    CHECK(!line_of(&r, "{\"event\":\"vss\"}")[0]);
    CHECK(!line_of(&r, "text of a program")[0]);
    CHECK(!line_of(&r, "{\"event\":\"done\",\"seconds\":12}")[0]);        /* it waits for the end of the process */
    CHECK(!strcmp(end_of(&r, 0), "{\"event\":\"done\",\"id\":5,\"seconds\":12}"));
    CHECK(strstr(end_of(&r, 1), "\"event\":\"error\""));
    r = (WdRun) { .op = DISK_OP_FORMAT, .id = 5 };
    CHECK(strstr(line_of(&r, "{\"event\":\"progress\",\"phase\":\"format\",\"done\":50,\"total\":100}"), "\"phase\":\"format\",\"step\":1,\"steps\":1,\"done\":50,\"total\":100,\"rate\":0}"));
    CHECK(strstr(end_of(&r, 0), "\"code\":\"engine\""));                  /* exit 0 without a result is no success */
    r = (WdRun) { .op = DISK_OP_ALLOCATE, .id = 5 };
    line_of(&r, "{\"event\":\"stopped\",\"resumable\":true}");
    CHECK(!strcmp(end_of(&r, 98), "{\"event\":\"stopped\",\"id\":5,\"resumable\":true}"));
    r = (WdRun) { .op = DISK_OP_ALLOCATE, .id = 5 };
    line_of(&r, "{\"event\":\"error\",\"message\":\"target disk serial changed since the plan; re-run the dry run\"}");
    CHECK(!strcmp(end_of(&r, 1), "{\"event\":\"error\",\"id\":5,\"code\":\"identity\",\"message\":\"target disk serial changed since the plan; re-run the dry run\"}"));
    line_of(&r, "{\"event\":\"done\",\"seconds\":1}");
    CHECK(strstr(end_of(&r, 0), "\"event\":\"error\""));                  /* an error is never a success */

    /* a refusal before the first change keeps the id of its check, but only an id */
    r = (WdRun) { .op = DISK_OP_ALLOCATE, .id = 5 };
    line_of(&r, "{\"event\":\"error\",\"message\":\"pre-check failed [unreadable]: read at 5 failed (Win32 error 23)\",\"check\":\"unreadable\"}");
    CHECK(strstr(end_of(&r, 1), "\"code\":\"check\"") && strstr(end_of(&r, 1), ",\"check\":\"unreadable\"}"));
    r = (WdRun) { .op = DISK_OP_ALLOCATE, .id = 5 };
    line_of(&r, "{\"event\":\"error\",\"message\":\"no\",\"check\":\"a\\\"b\"}");
    CHECK(!strstr(end_of(&r, 1), "\"check\""));
    CHECK(strstr(line_of(&(WdRun) { .op = DISK_OP_ALLOCATE, .id = 5 }, "{\"event\":\"progress\",\"phase\":\"examine\",\"done\":1,\"total\":2,\"rate\":0}"), "\"phase\":\"examine\""));

    CHECK(!strcmp(wd_code_of("journal C:\\x exists: an earlier operation is unfinished"), "busy"));
    CHECK(!strcmp(wd_code_of("cannot lock \\\\.\\HarddiskVolume4 (files open? pagefile?): x (Win32 error 5)"), "locked"));
    CHECK(!strcmp(wd_code_of("open disk failed (Win32 error 5)"), "denied"));
    CHECK(!strcmp(wd_code_of("read failed (Win32 error 23)"), "io"));
    CHECK(!strcmp(wd_code_of("something"), "engine"));
}

/* ---- move, split, merge, cluster, convert, convert_fs, repair ---- */

#define P_HEAD(op) "{\"event\":\"plan\",\"op\":\"" op "\",\"disk\":907,"
#define P_TAIL "\"checks\":[],\"apply\":false,\"target\":" E_SAME "}"
#define P_PART "\"partition\":1,\"part_id\":\"" G_PART1 "\",\"start\":1048576,\"length\":1073741824,"
#define P_MOVE(to) "{\"event\":\"plan\",\"disk\":907,\"partition\":1,\"part_id\":\"" G_PART1 "\",\"from\":1048576,\"to\":" to ",\"length\":1073741824," P_TAIL
#define P_SPLIT(name) P_HEAD("split") "\"steps\":[{\"n\":1,\"kind\":\"resize\",\"partition\":1,\"part_id\":\"" G_PART1 "\",\"new_length\":536870912}," \
    "{\"n\":2,\"kind\":\"create\",\"partition\":null,\"part_id\":\"x\",\"start\":537919488,\"length\":536870912,\"label\":\"P\",\"letter\":null}," \
    "{\"n\":3,\"kind\":\"move\",\"partition\":1,\"src\":\"" name "\",\"to_partition\":null,\"dst\":\"" name "\"}],\"files\":12,\"bytes\":3456,\"problems\":[]," P_TAIL
#define P_MERGE(b) P_HEAD("merge") "\"steps\":[{\"n\":1,\"kind\":\"move\",\"partition\":" b ",\"src\":\"\",\"to_partition\":1,\"dst\":\"_merged_2\"}," \
    "{\"n\":2,\"kind\":\"delete\",\"partition\":" b "},{\"n\":3,\"kind\":\"resize\",\"partition\":1,\"part_id\":\"" G_PART1 "\",\"new_length\":3220176896}]," \
    "\"files\":2,\"bytes\":3,\"problems\":[]," P_TAIL
#define RC_STEPS "\"steps\":[{\"n\":1,\"kind\":\"stage\",\"partition\":1},{\"n\":2,\"kind\":\"format\",\"partition\":1},{\"n\":3,\"kind\":\"restore\",\"partition\":1}],\"files\":1,\"bytes\":2,"
#define P_CLUSTER(size, stage) P_HEAD("recluster") "\"partition\":1,\"stage\":\"" stage "\",\"cluster_from\":4096,\"cluster_to\":" size "," RC_STEPS P_TAIL
#define P_FAT(stage, loss) P_HEAD("fsconvert") "\"to\":\"fat32\",\"partition\":1,\"stage\":\"" stage "\"," RC_STEPS "\"losses\":[],\"accept_loss\":" loss "," P_TAIL
#define P_NTFS P_HEAD("fsconvert") P_PART "\"to\":\"ntfs\"," P_TAIL
#define P_CONVERT(to) P_HEAD("convert") "\"from\":\"gpt\",\"to\":\"" to "\",\"already\":false,\"parts\":[],\"dropped\":[{\"number\":3,\"start\":4194304,\"length\":16777216}]," P_TAIL
#define P_CHECK P_HEAD("check") P_PART "\"surface\":false,\"repair\":true," P_TAIL
#define E_CHECK(code, text) "{\"event\":\"check\",\"target\":\"E:\",\"repair\":true,\"code\":" code ",\"verdict\":\"x\",\"seconds\":1,\"summary\":[\"" text "\"]}"
#define DRY "{\"event\":\"dry_run\"}"

#define A_MOVE "," PART1 ",\"args\":{\"offset\":3148873728}"
#define A_MOVE_1M "," PART1 ",\"args\":{\"offset\":2097152}"
#define A_SPLIT "," PART1 ",\"args\":{\"folders\":[\"Photos\"],\"label\":\"P\",\"letter\":\"auto\"}"
#define A_MERGE "," PART1 ",\"args\":{\"from\":2,\"from_start\":2147483648}"
#define A_CLUSTER "," PART1 ",\"args\":{\"size\":65536,\"stage\":\"F:\\\\Stage\"}"
#define A_CONVERT ",\"args\":{\"style\":\"mbr\"}"
#define A_FAT "," PART1 ",\"args\":{\"fs\":\"fat32\",\"stage\":\"F:\\\\Stage\",\"accept_loss\":true}"
#define A_NTFS "," PART1 ",\"args\":{\"fs\":\"ntfs\"}"
#define A_REPAIR "," PART1 ",\"args\":{}"

TEST(new_requests) {
    WdReq r;
    CHECK(req_ok(PLAN("format", "," PART ",\"args\":{\"fs\":\"NTFS\",\"label\":\"\",\"full\":false,\"cluster\":65536}"), &r) && r.cluster == 65536);
    CHECK(req_ok(PLAN("format", "," PART ",\"args\":{\"fs\":\"NTFS\",\"label\":\"\",\"full\":false,\"cluster\":0}"), &r) && r.cluster == 0);
    CHECK(req_ok(PLAN("move", A_MOVE), &r) && r.op == DISK_OP_MOVE && r.offset == 3148873728ull);
    CHECK(req_ok(PLAN("split", "," PART1 ",\"args\":{\"folders\":[\"A b\",\"\xc3\xa9\"],\"label\":\"\",\"letter\":\"K\"}"), &r) && r.n_folders == 2 && !strcmp(r.folders[0], "A b") &&
          !strcmp(r.folders[1], "\xc3\xa9") && !strcmp(r.letter, "K"));
    CHECK(req_ok(PLAN("merge", A_MERGE), &r) && r.from == 2 && r.from_start == 2147483648ull);
    CHECK(req_ok(PLAN("cluster", A_CLUSTER), &r) && r.cluster == 65536 && !strcmp(r.stage, "F:\\Stage"));
    CHECK(req_ok(PLAN("convert", A_CONVERT), &r) && !r.has_part && r.style == DISK_MBR);
    CHECK(req_ok(PLAN("convert_fs", A_FAT), &r) && r.accept_loss && !strcmp(r.fs, "fat32") && !strcmp(r.stage, "F:\\Stage"));
    CHECK(req_ok(PLAN("convert_fs", A_NTFS), &r) && !r.accept_loss && !r.stage[0]);
    CHECK(req_ok(PLAN("repair", A_REPAIR), &r) && r.op == DISK_OP_REPAIR);

    BAD(PLAN("format", "," PART ",\"args\":{\"fs\":\"NTFS\",\"label\":\"\",\"full\":false,\"cluster\":3000}"));
    BAD(PLAN("format", "," PART ",\"args\":{\"fs\":\"NTFS\",\"label\":\"\",\"full\":false,\"cluster\":131072}"));
    BAD(PLAN("format", "," PART ",\"args\":{\"fs\":\"NTFS\",\"label\":\"\",\"cluster\":4096}"));                /* full stays necessary */
    BAD(PLAN("move", "," PART1 ",\"args\":{}"));
    BAD(PLAN("move", ",\"args\":{\"offset\":3148873728}"));
    BAD(PLAN("move", "," PART1 ",\"args\":{\"offset\":3148873728,\"to\":1}"));
#define NAMES(list) PLAN("split", "," PART1 ",\"args\":{\"folders\":" list ",\"label\":\"\",\"letter\":\"auto\"}")
    BAD(NAMES("[]"));
    BAD(NAMES("\"Photos\""));
    BAD(NAMES("[1]"));
    BAD(NAMES("[\"--force-system\"]"));
    BAD(NAMES("[\"..\"]"));
    BAD(NAMES("[\"C:\\\\Users\"]"));
    BAD(NAMES("[\"a\\u0000b\"]"));
    BAD(NAMES("[\"a\",\"b\",\"c\",\"d\",\"e\",\"f\",\"g\",\"h\",\"i\",\"j\",\"k\",\"l\",\"m\",\"n\",\"o\",\"p\",\"q\"]"));
    BAD(PLAN("split", "," PART1 ",\"args\":{\"folders\":[\"a\"],\"label\":\"--apply\",\"letter\":\"auto\"}"));
    BAD(PLAN("split", "," PART1 ",\"args\":{\"folders\":[\"a\"],\"label\":\"\",\"letter\":\"k\"}"));
    BAD(PLAN("merge", "," PART1 ",\"args\":{\"from\":1,\"from_start\":2147483648}"));
    BAD(PLAN("merge", "," PART1 ",\"args\":{\"from\":0,\"from_start\":2147483648}"));
    BAD(PLAN("merge", "," PART1 ",\"args\":{\"from\":2}"));                       /* the number alone does not name a partition: Windows counts again after a delete */
    BAD(PLAN("allocate", "," PART1 ",\"args\":{\"from\":2,\"size\":1048576}"));
    BAD(PLAN("cluster", "," PART1 ",\"args\":{\"size\":0,\"stage\":\"F:\\\\Stage\"}"));
    BAD(PLAN("cluster", "," PART1 ",\"args\":{\"size\":4096}"));
    BAD(PLAN("cluster", "," PART1 ",\"args\":{\"size\":4096,\"stage\":\"Stage\"}"));
    BAD(PLAN("cluster", "," PART1 ",\"args\":{\"size\":4096,\"stage\":\"\\\\\\\\server\\\\x\\\\y\"}"));
    BAD(PLAN("cluster", "," PART1 ",\"args\":{\"size\":4096,\"stage\":\"F:\\\\a\\\\..\\\\b\"}"));
    BAD(PLAN("convert", ",\"args\":{\"style\":\"raw\"}"));
    BAD(PLAN("convert", "," PART1 ",\"args\":{\"style\":\"mbr\"}"));
    BAD(PLAN("convert_fs", "," PART1 ",\"args\":{\"fs\":\"exfat\"}"));
    BAD(PLAN("convert_fs", "," PART1 ",\"args\":{\"fs\":\"fat32\"}"));
    BAD(PLAN("convert_fs", "," PART1 ",\"args\":{\"fs\":\"ntfs\",\"accept_loss\":true}"));
    BAD(PLAN("convert_fs", "," PART1 ",\"args\":{\"fs\":\"fat32\",\"stage\":\"F:\\\\Stage\",\"accept_loss\":1}"));
    BAD(PLAN("repair", ",\"args\":{}"));
    BAD(PLAN("repair", "," PART1 ",\"args\":{\"surface\":true}"));
}

TEST(new_command_lines) {
    static WdId id;
    CHECK(make_id(&id, gpt()));
#define DRY_IS(op, args, want) do { const char *c = command(PLAN(op, args), false, &id, NULL, false, false, false); CHECK(!strcmp(c, EXE want)); if (strcmp(c, EXE want)) printf("  %s\n", c); } while (0)
#define RUN_IS(op, args, want, journal) do { const char *c = command(PLAN(op, args), true, &id, NULL, false, false, false); \
        CHECK(!strcmp(c, EXE want journal APPLY)); if (strcmp(c, EXE want journal APPLY)) printf("  %s\n", c); } while (0)
    RUN_IS("format", "," PART ",\"args\":{\"fs\":\"NTFS\",\"label\":\"x\",\"full\":true,\"cluster\":65536}", "format 907 2 --fs ntfs --label x --full --cluster 65536 --json", "");
    DRY_IS("move", A_MOVE, "move 907 1 --to 3148873728 --json" JOURNAL);
    RUN_IS("move", A_MOVE, "move 907 1 --to 3148873728 --json", JOURNAL);
    RUN_IS("split", A_SPLIT, "split 907 1 --dir Photos --label P --json", JOURNAL);
    RUN_IS("split", "," PART1 ",\"args\":{\"folders\":[\"My photos\",\"-b\"],\"label\":\"\",\"letter\":\"none\"}", "split 907 1 --dir \"My photos\" --dir -b --label \"\" --no-letter --json", JOURNAL);
    RUN_IS("split", "," PART1 ",\"args\":{\"folders\":[\"a\"],\"label\":\"\",\"letter\":\"K\"}", "split 907 1 --dir a --label \"\" --letter K --json", JOURNAL);
    RUN_IS("merge", A_MERGE, "merge 907 1 2 --json", JOURNAL);
    RUN_IS("cluster", A_CLUSTER, "recluster 907 1 --cluster 65536 --stage F:\\Stage --json", JOURNAL);
    RUN_IS("convert", A_CONVERT, "convert 907 --to mbr --json", "");
    RUN_IS("convert_fs", A_NTFS, "fsconvert 907 1 --to ntfs --json", "");
    RUN_IS("convert_fs", A_FAT, "fsconvert 907 1 --to fat32 --stage F:\\Stage --accept-loss --json", JOURNAL);
    RUN_IS("repair", A_REPAIR, "check 907 1 --repair --json", "");
    /* the system disk gets its switch only for the change to GPT */
    CHECK(strstr(command(PLAN("convert", ",\"args\":{\"style\":\"gpt\"}"), true, &id, NULL, true, false, false), "--allow-system-disk"));
    static const char *const no[] = { PLAN("convert", A_CONVERT), PLAN("move", A_MOVE), PLAN("split", A_SPLIT), PLAN("merge", A_MERGE), PLAN("cluster", A_CLUSTER), PLAN("convert_fs", A_NTFS),
                                      PLAN("convert_fs", A_FAT), PLAN("repair", A_REPAIR) };
    for (int i = 0; i < 8; i++) {
        const char *c = command(no[i], true, &id, NULL, true, true, true);
        CHECK(c[0] && !strstr(c, "--allow-system-disk") && !strstr(c, "force"));
    }
}

/* The plan of the engine must be the plan of the request, for each new job. */
TEST(new_engine_plans) {
    WdRun r;
#define GOOD(op, args, line, steps_n) do { r = run_of(PLAN(op, args), LINES(line, DRY), true); CHECK(r.has_plan && r.has_dry_run && !r.error.code && r.n_steps == steps_n); \
        if (r.error.code) printf("  %s: %s\n", r.error.code, r.error.text); } while (0)
#define WRONG(op, args, line) do { r = run_of(PLAN(op, args), LINES(line, DRY), true); CHECK(r.error.code && !strcmp(r.error.code, "engine")); wd_run_free(&r); } while (0)
    GOOD("move", A_MOVE_1M, P_MOVE("2097152"), 1);
    CHECK(!strcmp(r.steps.s, "{\"n\":1,\"kind\":\"move\",\"partition\":1,\"from\":1048576,\"to\":2097152,\"length\":1073741824}"));
    wd_run_free(&r);
    WRONG("move", A_MOVE_1M, P_MOVE("3145728"));
    WRONG("move", A_MOVE_1M, P_NTFS);
    GOOD("split", A_SPLIT, P_SPLIT("Photos"), 3);
    CHECK(r.files == 12 && r.bytes == 3456 && strstr(r.steps.s, "\"kind\":\"resize\",\"partition\":1,\"from\":1073741824,\"to\":536870912,\"length\":536870912}"));
    CHECK(strstr(r.steps.s, "\"kind\":\"create\",\"partition\":0,\"from\":537919488,\"to\":537919488,\"length\":536870912}") && strstr(r.steps.s, "\"kind\":\"files\",\"partition\":1,"));
    wd_run_free(&r);
    WRONG("split", A_SPLIT, P_SPLIT("Music"));
    WRONG("split", A_SPLIT, P_MERGE("2"));
    WRONG("split", A_SPLIT, P_MOVE("2097152"));
    GOOD("merge", A_MERGE, P_MERGE("2"), 3);
    CHECK(strstr(r.steps.s, "\"kind\":\"files\",\"partition\":2,") && strstr(r.steps.s, "\"kind\":\"delete\",\"partition\":2,"));
    wd_run_free(&r);
    WRONG("merge", A_MERGE, P_MERGE("3"));
    GOOD("cluster", A_CLUSTER, P_CLUSTER("65536", "F:\\\\Stage"), 3);
    CHECK(strstr(r.steps.s, "\"kind\":\"stage\"") && strstr(r.steps.s, "\"kind\":\"restore\""));
    wd_run_free(&r);
    WRONG("cluster", A_CLUSTER, P_CLUSTER("4096", "F:\\\\Stage"));
    WRONG("cluster", A_CLUSTER, P_CLUSTER("65536", "F:\\\\Other"));
    WRONG("cluster", A_CLUSTER, P_FAT("F:\\\\Stage", "true"));
    GOOD("convert", A_CONVERT, P_CONVERT("mbr"), 2);
    CHECK(strstr(r.steps.s, "\"kind\":\"delete\",\"partition\":3,\"from\":4194304,\"to\":4194304,\"length\":16777216}") && strstr(r.steps.s, "\"kind\":\"convert\",\"partition\":0,"));
    wd_run_free(&r);
    WRONG("convert", A_CONVERT, P_CONVERT("gpt"));
    GOOD("convert_fs", A_FAT, P_FAT("F:\\\\Stage", "true"), 3);
    wd_run_free(&r);
    WRONG("convert_fs", A_FAT, P_FAT("F:\\\\Stage", "false"));                        /* files would go away without the consent, or the reverse */
    WRONG("convert_fs", A_FAT, P_NTFS);
    GOOD("convert_fs", A_NTFS, P_NTFS, 1);
    wd_run_free(&r);
    WRONG("convert_fs", A_NTFS, P_FAT("F:\\\\Stage", "false"));
    GOOD("repair", A_REPAIR, P_CHECK, 1);
    wd_run_free(&r);
    WRONG("repair", A_REPAIR, P_NTFS);
    /* another disk */
    r = run_of(PLAN("repair", A_REPAIR), LINES(P_HEAD("check") P_PART "\"surface\":false,\"repair\":true,\"checks\":[],\"target\":" E_TARGET("SN9", "4294967296", "1048576") "}"), true);
    CHECK(r.error.code && !strcmp(r.error.code, "identity"));
    wd_run_free(&r);
}

/* The engine ends a repair with the code of chkdsk. */
TEST(the_end_of_a_repair) {
    static const struct { const char *line; uint32_t code; bool good; } ends[] = {
        { E_CHECK("0", "ok"), 0, true }, { E_CHECK("1", "fixed"), 1, true }, { E_CHECK("2", "later"), 2, true }, { E_CHECK("3", "no"), 3, false },
        { E_CHECK("50", "no"), 50, false }, { E_CHECK("0", "ok"), 1, false }, { "{\"event\":\"vss\"}", 0, false }, { E_CHECK("null", "?"), 0, false },
    };
    for (int i = 0; i < (int)(sizeof ends / sizeof *ends); i++) {
        WdRun r = { .op = DISK_OP_REPAIR, .id = 5 };
        CHECK(!line_of(&r, ends[i].line)[0]);
        line_of(&r, "{\"event\":\"done\",\"seconds\":2}");
        const char *e = end_of(&r, ends[i].code);
        CHECK(strstr(e, ends[i].good ? "\"event\":\"done\"" : "\"event\":\"error\"") != NULL);
        if (!strstr(e, ends[i].good ? "\"event\":\"done\"" : "\"event\":\"error\"")) printf("  %d: %s\n", i, e);
    }
    WdRun r = { .op = DISK_OP_REPAIR, .id = 5 };
    line_of(&r, E_CHECK("0", "ok"));
    CHECK(strstr(end_of(&r, 0), "\"event\":\"error\""));                             /* no `done`: no success */
    r = (WdRun) { .op = DISK_OP_FORMAT, .id = 5 };
    line_of(&r, "{\"event\":\"done\",\"seconds\":2}");
    CHECK(strstr(end_of(&r, 1), "\"event\":\"error\""));                             /* only a repair has these codes */
    r = (WdRun) { .op = DISK_OP_SPLIT, .id = 5 };
    CHECK(strstr(line_of(&r, "{\"event\":\"progress\",\"step\":3,\"files\":1,\"files_total\":9,\"done\":5,\"total\":10,\"rate\":7}"), "\"phase\":\"files\""));
}

/* ---- journal, tables, health ---------------------------------------------------------------------------------------- */

TEST(journals) {
    WdJournal j;
    const char *move = "disk=5\ndisk_guid=" G_DISK "\npart_id=" G_PART1 "\nold_start=1\nnew_start=2\nlength=1000\nchunk=1\nphase=copy\ndone=250\nend\n";
    CHECK(wd_journal_parse(move, &j) && j.kind == WD_JOURNAL_MOVE && j.disk == 5 && j.done == 250 && j.total == 1000 && !strcmp(j.guid, G_DISK));
    const char *alloc = "kind=alloc\r\ndisk=5\r\ndisk_guid=" G_DISK "\r\nsize=1\r\ndone=1\r\nsteps=3\r\ns0=x\r\nend\n";
    CHECK(wd_journal_parse(alloc, &j) && j.kind == WD_JOURNAL_ALLOC && j.done == 1 && j.total == 3);
    CHECK(wd_journal_parse("kind=other\ndisk=5\ndisk_guid=" G_DISK "\ndone=1\n", &j) && j.kind == WD_JOURNAL_OTHER);
    static const struct { const char *kind; WdJournalKind k; DiskOp op; } files[] = { { "split", WD_JOURNAL_FILES, DISK_OP_SPLIT }, { "merge", WD_JOURNAL_FILES, DISK_OP_MERGE },
        { "recluster", WD_JOURNAL_STAGE, DISK_OP_CLUSTER }, { "fsconvert", WD_JOURNAL_STAGE, DISK_OP_CONVERT_FS } };
    for (int i = 0; i < 4; i++) {
        char b[300];
        snprintf(b, sizeof b, "kind=%s\ndisk=5\ndisk_guid=" G_DISK "\ndone=1\nsteps=3\ns0=x:\nend\n", files[i].kind);
        CHECK(wd_journal_parse(b, &j) && j.kind == files[i].k && j.op == files[i].op && j.done == 1 && j.total == 3);
        b[strlen(b) - 4] = 0;                        /* without its end */
        CHECK(!wd_journal_parse(b, &j) && !wd_journal_renumber(b, 12));
    }
    CHECK(!wd_journal_parse("", &j) && !wd_journal_parse("disk=5\n", &j) && !wd_journal_parse("disk=-5\ndisk_guid=" G_DISK "\ndone=0\nlength=1\n", &j));
    char *t = wd_journal_renumber(move, 12);
    CHECK(t && !strncmp(t, "disk=12\ndisk_guid=", 18) && !strcmp(t + 7, move + 6));
    free(t);
    t = wd_journal_renumber(alloc, 0);
    CHECK(t && !strncmp(t, "kind=alloc\r\ndisk=0\r\ndisk_guid=", 30) && strlen(t) == strlen(alloc));
    free(t);
    CHECK(!wd_journal_renumber("x", 1));
    /* a journal that lost its end is refused, and never written again */
    char cut[512];
    for (size_t n = 0; n < strlen(move); n++) {
        snprintf(cut, sizeof cut, "%.*s", (int)n, move);
        CHECK(!wd_journal_parse(cut, &j) && !wd_journal_renumber(cut, 12));
    }
    CHECK(!wd_journal_parse("kind=alloc\ndisk=5\ndisk_guid=" G_DISK "\nsize=1\ndone=1\nsteps=3\ns0=x\n", &j));
}

TEST(mbr_tables) {
    WdErr e = { 0 };
    size_t n = mbr();
    CHECK(wd_mbr_add(layout, n, 4 * GIB, 512, 2 * GIB, GIB, 0x0C, &e));
    const PARTITION_INFORMATION_EX *p = &L->PartitionEntry[1];
    CHECK(p->Mbr.PartitionType == 0x0C && p->StartingOffset.QuadPart == (LONGLONG)(2 * GIB) && p->PartitionLength.QuadPart == (LONGLONG)GIB && p->RewritePartition);
    CHECK(p->Mbr.HiddenSectors == 2 * GIB / 512 && !p->Mbr.BootIndicator && !L->PartitionEntry[0].RewritePartition && L->Mbr.Signature == 0x1234ABCD);
    CHECK(!wd_mbr_add(layout, n, 4 * GIB, 512, 2 * GIB + 512 * MIB, GIB, 7, &e) && !strcmp(e.code, "check"));     /* over the new one */
    CHECK(!wd_mbr_add(layout, n, 4 * GIB, 512, 512, GIB, 7, &e));                /* over the table */
    CHECK(!wd_mbr_add(layout, n, 4 * GIB, 512, 3 * GIB, 2 * GIB, 7, &e));        /* after the end */
    CHECK(!wd_mbr_add(layout, n, 4 * GIB, 512, 3 * GIB + 100, 100 * MIB, 7, &e));
    CHECK(!wd_mbr_add(layout, n, 4096 * GIB, 512, 2048 * GIB, GIB, 7, &e));      /* after 2 TB */
    CHECK(wd_mbr_add(layout, n, 4 * GIB, 512, 3 * GIB, 100 * MIB, 7, &e) && wd_mbr_add(layout, n, 4 * GIB, 512, 3 * GIB + 100 * MIB, 100 * MIB, 7, &e));
    CHECK(!wd_mbr_add(layout, n, 4 * GIB, 512, 3 * GIB + 200 * MIB, 100 * MIB, 7, &e) && strstr(e.text, "four"));

    n = mbr();
    WdPartRef r = { 1, MIB, GIB, "" }, o = r;
    o.start += 512;
    CHECK(!wd_mbr_remove(layout, n, &o, &e) && !strcmp(e.code, "identity") && L->PartitionEntry[0].Mbr.PartitionType == 7);
    CHECK(wd_mbr_remove(layout, n, &r, &e) && !L->PartitionEntry[0].Mbr.PartitionType && L->PartitionEntry[0].RewritePartition && !L->PartitionEntry[1].RewritePartition);
    /* an extended partition with a logical one */
    n = mbr();
    L->PartitionCount = 8;
    n += 4 * sizeof(PARTITION_INFORMATION_EX);
    PARTITION_INFORMATION_EX *x = &L->PartitionEntry[1];
    x->Mbr.PartitionType = 0x0F;
    x->StartingOffset.QuadPart = (LONGLONG)(2 * GIB);
    x->PartitionLength.QuadPart = (LONGLONG)GIB;
    x = &L->PartitionEntry[4];
    x->PartitionNumber = 2;
    x->Mbr.PartitionType = 7;
    x->StartingOffset.QuadPart = (LONGLONG)(2 * GIB + MIB);
    x->PartitionLength.QuadPart = (LONGLONG)(100 * MIB);
    WdPartRef logical = { 2, 2 * GIB + MIB, 100 * MIB, "" };
    CHECK(!wd_mbr_remove(layout, n, &logical, &e) && !strcmp(e.code, "unsupported"));
    CHECK(!wd_mbr_add(layout, n, 4 * GIB, 512, 2 * GIB + 500 * MIB, 100 * MIB, 7, &e));    /* inside the extended partition */
    CHECK(wd_mbr_add(layout, n, 4 * GIB, 512, 3 * GIB, 100 * MIB, 7, &e) && L->PartitionEntry[2].RewritePartition);
    gpt();
    CHECK(!wd_mbr_add(layout, sizeof layout, 4 * GIB, 512, 3 * GIB, 100 * MIB, 7, &e));   /* never on a GPT table */
    CHECK(!wd_mbr_remove(layout, 20, &r, &e));

    memset(layout, 0xAA, sizeof layout);             /* a table without its four places gets them. A blank disk and a GPT table do not */
    memset(layout, 0, 48);
    CHECK(wd_mbr_places(layout, 48, sizeof layout) == 48 && !L->PartitionCount);
    L->Mbr.Signature = 7;
    CHECK(wd_mbr_places(layout, 48, 100) == 48 && wd_mbr_places(layout, 20, sizeof layout) == 20);
    size_t four = wd_mbr_places(layout, 48, sizeof layout);
    CHECK(four == 48 + 4 * sizeof(PARTITION_INFORMATION_EX) && L->PartitionCount == 4 && wd_mbr_places(layout, four, sizeof layout) == four);
    CHECK(wd_mbr_add(layout, four, 4 * GIB, 512, MIB, GIB, 7, &e) && L->PartitionEntry[0].RewritePartition && !L->PartitionEntry[1].Mbr.PartitionType);
}

static void attribute(uint8_t *b, int slot, int id, int flags, int value, uint64_t raw) {
    uint8_t *p = b + 2 + slot * 12;
    p[0] = (uint8_t)id;
    p[1] = (uint8_t)flags;
    p[3] = p[4] = (uint8_t)value;
    for (int i = 0; i < 6; i++) p[5 + i] = (uint8_t)(raw >> (8 * i));
}
static void sum(uint8_t *b) {
    uint8_t s = 0;
    b[511] = 0;
    for (int i = 0; i < 511; i++) s = (uint8_t)(s + b[i]);
    b[511] = (uint8_t)(0 - s);
}

TEST(smart) {
    uint8_t d[512] = { 0 }, t[512] = { 0 };
    DiskHealth h;
    CHECK(!wd_smart_parse(d, NULL, 0, false, &h));                       /* no attribute */
    attribute(d, 0, 5, 1, 100, 0);
    attribute(d, 1, 9, 0, 90, 12345 | 77ull << 32);
    attribute(d, 2, 194, 0, 64, 36 | 20ull << 16 | 50ull << 32);
    attribute(d, 3, 197, 0, 100, 0);
    attribute(d, 4, 192, 0, 100, 17);
    attribute(d, 5, 241, 0, 100, 2000000000);
    CHECK(!wd_smart_parse(d, NULL, 0, false, &h));                       /* the sum is wrong */
    sum(d);
    CHECK(wd_smart_parse(d, NULL, 0, false, &h));
    CHECK(h.level == DISK_HEALTH_GOOD && h.detailed && h.hours == 12345 && h.celsius == 36 && h.bad_sectors == 0 && h.unsafe_stops == 17 && h.wear_percent == -1);
    CHECK(h.bytes_written == 2000000000ll * 512 && h.media_errors == -1 && !h.reason[0]);
    attribute(d, 0, 5, 1, 90, 8);
    sum(d);
    CHECK(wd_smart_parse(d, NULL, 0, false, &h) && h.level == DISK_HEALTH_WATCH && h.bad_sectors == 8 && strstr(h.reason, "8"));
    CHECK(wd_smart_parse(d, NULL, 0, true, &h) && h.level == DISK_HEALTH_GOOD && h.bad_sectors == 8 && strstr(h.reason, "8 weak blocks"));   /* normal for an SSD */
    attribute(d, 0, 5, 1, 90, 11);
    sum(d);
    CHECK(wd_smart_parse(d, NULL, 0, true, &h) && h.level == DISK_HEALTH_WATCH && !strcmp(h.reason, "The disk replaced 11 bad sectors."));
    attribute(d, 0, 5, 1, 90, 8);
    attribute(d, 3, 197, 0, 100, 3);
    sum(d);
    CHECK(wd_smart_parse(d, NULL, 0, true, &h) && h.level == DISK_HEALTH_WATCH);
    CHECK(wd_smart_parse(d, NULL, 0, false, &h) && h.bad_sectors == 11 && strstr(h.reason, "can't read 3"));
    t[2] = 5; t[3] = 95;                                                 /* the limit of attribute 5 is 95, and its value is 90 */
    sum(t);
    CHECK(wd_smart_parse(d, t, 0, false, &h) && h.level == DISK_HEALTH_FAILING);
    t[3] = 10; sum(t);
    CHECK(wd_smart_parse(d, t, 0, false, &h) && h.level == DISK_HEALTH_WATCH);
    CHECK(wd_smart_parse(d, t, 1, false, &h) && h.level == DISK_HEALTH_FAILING && strstr(h.reason, "fail soon"));
    memset(d, 0, sizeof d);
    attribute(d, 0, 177, 0, 93, 100);
    attribute(d, 1, 241, 0, 99, 5000);
    sum(d);
    CHECK(wd_smart_parse(d, NULL, -1, true, &h) && h.wear_percent == 7 && h.bytes_written == -1 && h.bad_sectors == -1 && h.level == DISK_HEALTH_GOOD);
    CHECK(wd_smart_parse(d, NULL, -1, false, &h) && h.wear_percent == -1);
    attribute(d, 0, 177, 0, 5, 3000);
    sum(d);
    CHECK(wd_smart_parse(d, NULL, -1, true, &h) && h.wear_percent == 95 && h.level == DISK_HEALTH_WATCH);

    WdBuf b = { 0 };
    wd_health_line(&b, 9, &h);
    CHECK(wd_buf_ok(&b) && strstr(b.s, "\"event\":\"health\",\"id\":9,\"level\":\"watch\",\"detailed\":true") && strstr(b.s, "\"celsius\":null") && strstr(b.s, "\"wear_percent\":95"));
    JsonNode *o = b.s ? json_parse(b.s, b.n) : NULL;
    CHECK(o != NULL);
    json_free(o);
    wd_buf_free(&b);
}

TEST(helper_words) {
    ElevJob j = { .op = ELEV_DISKS, .target = L"\\\\.\\pipe\\ConquerorDisks-1" }, back;
    wchar_t *cmd = elev_build(&j);
    CHECK(cmd != NULL);
    if (cmd) CHECK_WSTR(cmd, L"disks \\\\.\\pipe\\ConquerorDisks-1");
    free(cmd);
    const wchar_t *ok[] = { L"disks", L"\\\\.\\pipe\\x" }, *more[] = { L"disks", L"\\\\.\\pipe\\x", L"--", L"C:\\x" }, *none[] = { L"disks" };
    CHECK(elev_parse(2, ok, &back) && back.op == ELEV_DISKS && back.count == 0);
    elev_free(&back);
    CHECK(!elev_parse(4, more, &back) && !elev_parse(1, none, &back));
}

/* ---- part 2: the helper as a normal process -------------------------------------------------------------------------- */

static wchar_t dir[MAX_PATH * 2];

static void put(const wchar_t *name, const char *text) {
    wchar_t p[MAX_PATH * 2];
    swprintf(p, MAX_PATH * 2, L"h\\%ls", name);
    fx_file(p, text);
}

static char *text_file(const wchar_t *name) {
    static char b[4][65536];
    static int k;
    char *t = b[k++ & 3];
    wchar_t p[MAX_PATH * 3];
    swprintf(p, MAX_PATH * 3, L"%ls\\%ls", dir, name);
    FILE *f = _wfopen(p, L"rb");
    size_t n = f ? fread(t, 1, 65535, f) : 0;
    if (f) fclose(f);
    t[n] = 0;
    return t;
}

static void remove_file(const wchar_t *name) {
    wchar_t p[MAX_PATH * 3];
    swprintf(p, MAX_PATH * 3, L"%ls\\%ls", dir, name);
    DeleteFileW(p);
}

#define F_PARTS "{\"number\":1,\"start\":1048576,\"length\":1073741824,\"guid\":\"" G_PART1 "\",\"type\":\"" G_DATA "\",\"fs\":\"NTFS\",\"mount\":\"E:\"}," \
                "{\"number\":2,\"start\":2147483648,\"length\":1073741824,\"guid\":\"" G_PART2 "\",\"type\":\"" G_DATA "\",\"fs\":\"NTFS\",\"mount\":\"\"}"
#define F_GPT(serial, system) "{" F_GPT_IN(serial, system)
#define F_GPT_IN(serial, system) "\"number\":907,\"serial\":\"" serial "\",\"model\":\"Test Disk\",\"size\":4294967296,\"sector\":512,\"guid\":\"" G_DISK "\",\"style\":\"gpt\",\"bus\":\"usb\"," \
                      "\"system\":" system ",\"parts\":[" F_PARTS "]}"
#define F_USED "{\"number\":908,\"serial\":\"SN2\",\"model\":\"Test Disk\",\"size\":8589934592,\"sector\":512,\"guid\":\"99999999-2222-3333-4444-555555555555\",\"style\":\"gpt\",\"bus\":\"usb\"," \
               "\"parts\":[{\"number\":1,\"start\":1048576,\"length\":1073741824,\"guid\":\"aaaaaaaa-0000-0000-0000-000000000009\",\"type\":\"" G_DATA "\",\"fs\":\"NTFS\"}]}"
#define F_BLANK "{\"number\":909,\"serial\":\"\",\"model\":\"No Name\",\"size\":4294967296,\"sector\":512,\"style\":\"blank\",\"bus\":\"usb\"}"
#define F_MBR(type) "{" F_MBR_IN(type)
#define F_MBR_IN(type) "\"number\":910,\"serial\":\"SN4\",\"model\":\"Old Disk\",\"size\":4294967296,\"sector\":512,\"style\":\"mbr\",\"bus\":\"usb\"," \
              "\"parts\":[{\"number\":1,\"start\":1048576,\"length\":1073741824,\"type\":\"" type "\",\"fs\":\"NTFS\",\"mount\":\"F:\"}]}"
#define F_ALL "{\"disks\":[" F_GPT("SN1", "false") "," F_USED "," F_BLANK "," F_MBR("0x07") "]}"
#define D_BLANK "\"disk\":{\"number\":909,\"serial\":\"\",\"model\":\"No Name\",\"size\":4294967296,\"guid\":null,\"style\":\"blank\"}"
#define D_MBR "\"disk\":{\"number\":910,\"serial\":\"SN4\",\"model\":\"Old Disk\",\"size\":4294967296,\"guid\":null,\"style\":\"mbr\"}"
#define P_MBR "\"part\":{\"number\":1,\"start\":1048576,\"length\":1073741824,\"guid\":null}"
#define T_USED "{\"number\":908,\"serial\":\"SN2\",\"model\":\"Test Disk\",\"size\":8589934592,\"guid\":\"99999999-2222-3333-4444-555555555555\",\"style\":\"gpt\"}"
#define REQ(id, op, disk, rest) "{\"v\":1,\"id\":" id ",\"req\":\"plan\",\"op\":\"" op "\"," disk rest "}"
#define FORMAT(id) REQ(id, "format", DISK, "," PART1 ",\"args\":{\"fs\":\"NTFS\",\"label\":\"New\",\"full\":false}")

static PlatDiskSession *s;
static char got[70000];

/* The next line with this id (0: any). */
static const char *next(int id) {
    char want[32];
    snprintf(want, sizeof want, "\"id\":%d,", id);
    for (uint64_t until = plat_ticks_ms() + 20000; plat_ticks_ms() < until;) {
        int r = plat_disks_receive(s, got, sizeof got, 100);
        if (r < 0) return "ended";
        if (r > 0 && (!id || strstr(got, want))) return got;
    }
    return "nothing";
}
static bool has(const char *line, const char *what) {
    bool ok = strstr(line, what) != NULL;
    if (!ok) printf("  got: %s\n  want: %s\n", line, what);
    return ok;
}
static const char *ask(const char *line, int id) { return plat_disks_send(s, line) ? next(id) : "not sent"; }

static void fresh(void) {
    put(L"disks.json", F_ALL);
    put(L"plan.txt", E_FORMAT(E_SAME) "\n{\"event\":\"dry_run\"}\n");
    put(L"apply.txt", "{\"event\":\"progress\",\"phase\":\"format\",\"done\":50,\"total\":100}\n{\"event\":\"done\",\"seconds\":3}\n");
    remove_file(L"calls.log");
    remove_file(L"disks.json.log");
    remove_file(L"partmove.journal");
}

static bool begin(void) {
    fresh();
    uint32_t err = 0;
    s = plat_disks_session(NULL, &err);
    CHECK(s != NULL);
    if (!s) { printf("  error %u\n", err); return false; }
    const char *ready = next(0);
    CHECK(has(ready, "{\"event\":\"ready\",\"v\":1,") && has(ready, "\"clone\"") && has(ready, "\"setup\""));
    return true;
}

/* Ends the helper of this test at once: the process with this folder's ConquerorAdmin.exe whose parent is this process. */
static bool kill_helper(void) {
    wchar_t want[MAX_PATH * 3], path[MAX_PATH * 3];
    swprintf(want, MAX_PATH * 3, L"%ls\\ConquerorAdmin.exe", dir);
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W p = { sizeof p };
    bool killed = false;
    for (BOOL ok = Process32FirstW(snap, &p); ok; ok = Process32NextW(snap, &p)) {
        if (p.th32ParentProcessID != GetCurrentProcessId() || _wcsicmp(p.szExeFile, L"ConquerorAdmin.exe")) continue;
        HANDLE h = OpenProcess(PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, p.th32ProcessID);
        DWORD n = MAX_PATH * 3;
        if (h && QueryFullProcessImageNameW(h, 0, path, &n) && !_wcsicmp(path, want) && TerminateProcess(h, 1)) killed = WaitForSingleObject(h, 10000) == 0;
        if (h) CloseHandle(h);
    }
    CloseHandle(snap);
    return killed;
}

static void end(void) {
    if (s) plat_disks_send(s, "{\"v\":1,\"id\":9999,\"req\":\"close\"}");
    plat_disks_close(s);
    s = NULL;
}

TEST(session_format) {
    if (!begin()) return;
    CHECK(has(ask(FORMAT("1"), 1), "{\"event\":\"plan\",\"id\":1,\"plan\":1,\"op\":\"format\",\"loses_data\":true,\"can_apply\":true,"));
    CHECK(!strstr(text_file(L"calls.log"), "--apply"));
    CHECK(has(ask("{\"v\":1,\"id\":2,\"req\":\"apply\",\"plan\":1}", 2), "\"event\":\"progress\"") && has(next(2), "{\"event\":\"done\",\"id\":2,\"seconds\":3}"));
    const char *calls = text_file(L"calls.log");
    CHECK(has(calls, "partmove.exe [format] [907] [1] [--fs] [ntfs] [--label] [New] [--json]\n"));
    CHECK(has(calls, "[--apply] [--yes] [--stdin-stop]") && has(calls, "[--expect-device] [" EXPECT "]") && has(calls, "env lang=en root=yes leak=no") && !strstr(calls, "leak=yes"));
    /* a plan works one time */
    CHECK(has(ask("{\"v\":1,\"id\":3,\"req\":\"apply\",\"plan\":1}", 3), "\"code\":\"protocol\""));
    /* only the newest plan works */
    remove_file(L"calls.log");
    CHECK(has(ask(FORMAT("4"), 4), "\"plan\":2,") && has(ask(FORMAT("5"), 5), "\"plan\":3,"));
    CHECK(has(ask("{\"v\":1,\"id\":6,\"req\":\"apply\",\"plan\":2}", 6), "\"code\":\"protocol\""));
    /* a plan that fails takes the plan before it away */
    CHECK(has(ask(FORMAT("7"), 7), "\"plan\":4,"));
    CHECK(has(ask(REQ("8", "format", "\"disk\":{\"number\":907,\"serial\":\"OTHER\",\"model\":\"Test Disk\",\"size\":4294967296,\"guid\":\"" G_DISK "\",\"style\":\"gpt\"}",
                      "," PART1 ",\"args\":{\"fs\":\"NTFS\",\"label\":\"New\",\"full\":false}"), 8), "\"code\":\"identity\""));
    CHECK(has(ask("{\"v\":1,\"id\":9,\"req\":\"apply\",\"plan\":4}", 9), "\"code\":\"protocol\""));
    CHECK(has(ask("{\"v\":1,\"id\":10,\"req\":\"resume\",\"plan\":4}", 10), "\"code\":\"protocol\""));
    CHECK(!strstr(text_file(L"calls.log"), "--apply"));
    end();
}

/* Windows refuses a full NTFS format on a disk that takes its space when it needs it. The plan tells it. */
TEST(session_thin) {
    if (!begin()) return;
#define FULL(id, disk, part, fs, full) REQ(id, "format", disk, "," part ",\"args\":{\"fs\":\"" fs "\",\"label\":\"New\",\"full\":" full "}")
    CHECK(has(ask(FULL("1", DISK, PART1, "NTFS", "true"), 1), "\"can_apply\":true") && !strstr(got, "\"id\":\"full\""));
    put(L"disks.json", "{\"disks\":[{\"thin\":true," F_GPT_IN("SN1", "false") ",{\"thin\":true," F_MBR_IN("0x07") "]}");
    CHECK(has(ask(FULL("2", DISK, PART1, "NTFS", "true"), 2), "\"can_apply\":false") && has(got, "\"id\":\"full\",\"status\":\"fail\""));
    CHECK(has(ask(FULL("3", DISK, PART1, "NTFS", "false"), 3), "\"can_apply\":true"));
    CHECK(has(ask(FULL("4", D_MBR, P_MBR, "NTFS", "true"), 4), "\"can_apply\":false"));
    CHECK(has(ask(FULL("5", D_MBR, P_MBR, "exFAT", "true"), 5), "\"can_apply\":true"));
    end();
}

/* A stick with one volume and no partition table: it can get a setup and a format, and no change of a table that is not there. */
TEST(session_no_table) {
    if (!begin()) return;
#define P_ALL "\"part\":{\"number\":1,\"start\":0,\"length\":4294967296,\"guid\":null}"
    put(L"disks.json", "{\"disks\":[{\"number\":910,\"serial\":\"SN4\",\"model\":\"Old Disk\",\"size\":4294967296,\"sector\":512,\"style\":\"mbr\",\"bus\":\"usb\","
        "\"parts\":[{\"number\":1,\"start\":0,\"length\":4294967296,\"type\":\"0x04\"}]}]}");
    CHECK(has(ask(REQ("1", "delete", D_MBR, "," P_ALL ",\"args\":{}"), 1), "\"can_apply\":false") && has(got, "\"id\":\"part\",\"status\":\"fail\""));
    CHECK(has(ask(REQ("2", "resize", D_MBR, "," P_ALL ",\"args\":{\"size\":1073741824}"), 2), "\"can_apply\":false"));
    CHECK(has(ask(REQ("3", "create", D_MBR, ",\"args\":{\"offset\":1048576,\"size\":104857600,\"fs\":\"NTFS\",\"label\":\"\",\"letter\":\"none\"}"), 3), "\"can_apply\":false"));
    CHECK(has(ask(REQ("4", "format", D_MBR, "," P_ALL ",\"args\":{\"fs\":\"FAT32\",\"label\":\"New\",\"full\":false}"), 4), "\"can_apply\":true"));
    CHECK(has(ask(REQ("5", "setup", D_MBR, ",\"args\":{\"style\":\"gpt\",\"fs\":\"NTFS\",\"label\":\"\"}"), 5), "\"can_apply\":true"));
    end();
}

/* The disk with the number of the plan is another disk at the apply: no write, and the engine gets no apply. */
TEST(session_swapped) {
    if (!begin()) return;
    static const char *const other[] = {
        "{\"disks\":[" F_GPT("SN9", "false") "]}", "{\"disks\":[" F_BLANK "]}", "{\"disks\":[" F_GPT("SN1", "true") "]}",
        "{\"disks\":[{\"number\":907,\"serial\":\"SN1\",\"model\":\"Test Disk\",\"size\":4294967296,\"sector\":512,\"guid\":\"" G_DISK "\",\"style\":\"gpt\",\"bus\":\"usb\",\"parts\":["
            "{\"number\":1,\"start\":1048576,\"length\":1073741824,\"guid\":\"" G_PART1 "\",\"type\":\"" G_DATA "\",\"fs\":\"NTFS\"}]}]}",
        "{\"disks\":[" F_GPT("SN1", "false") ",{\"number\":911,\"serial\":\"SN1\",\"model\":\"Test Disk\",\"size\":4294967296,\"guid\":\"" G_DISK "\",\"style\":\"gpt\"}]}" };
    for (int i = 0; i < 5; i++) {
        char line[128], want[32];
        put(L"disks.json", F_ALL);
        CHECK(has(ask(FORMAT("1"), 1), "\"can_apply\":true"));
        put(L"disks.json", other[i]);
        snprintf(line, sizeof line, "{\"v\":1,\"id\":%d,\"req\":\"apply\",\"plan\":%d}", 20 + i, i + 1);
        snprintf(want, sizeof want, "\"code\":\"%s\"", i == 2 ? "check" : "identity");
        CHECK(has(ask(line, 20 + i), want));
    }
    /* the same for a write that this process does itself */
    put(L"disks.json", F_ALL);
    CHECK(has(ask(REQ("30", "delete", D_MBR, "," P_MBR ",\"args\":{}"), 30), "\"can_apply\":true"));
    put(L"disks.json", "{\"disks\":[" F_MBR("0x0b") "]}");
    CHECK(has(ask("{\"v\":1,\"id\":31,\"req\":\"apply\",\"plan\":6}", 31), "\"code\":\"identity\""));
    CHECK(!strstr(text_file(L"calls.log"), "--apply") && !text_file(L"disks.json.log")[0]);
    end();
}

/* Shadow copies: only what needs no rights. Real ones need an administrator. */
TEST(shadow_requests) {
    CHECK(wd_shadow_id(L"{0A1B2C3D-0000-4000-8000-0123456789ab}"));
    CHECK(!wd_shadow_id(L"") && !wd_shadow_id(L"{0A1B2C3D-0000-4000-8000-0123456789ab") && !wd_shadow_id(L"{0A1B2C3D-0000-4000-8000-0123456789\"b}"));
    static const struct { const char *json; int n; } t[] = {
        { "[\"C:\"]", 1 }, { "[\"c:\",\"C:\",\"D:\"]", 2 }, { "[]", 0 }, { "[\"C\"]", 0 }, { "[\"C:\\\\\"]", 0 }, { "[\"1:\"]", 0 }, { "[7]", 0 }, { "\"C:\"", 0 }, { "[\"C:\",\"\\\\\\\\x\"]", 0 } };
    for (int i = 0; i < 9; i++) {
        char l[26];
        JsonNode *o = json_parse(t[i].json, strlen(t[i].json));
        CHECK(wd_shadow_letters(o, l) == t[i].n);
        json_free(o);
    }
    CHECK(!wd_shadow_letters(NULL, (char[26]){ 0 }));
}

TEST(session_shadow) {
    if (plat_is_elevated() || !begin()) return;       /* with rights it would make real ones */
    CHECK(has(ask("{\"v\":1,\"id\":1,\"req\":\"read\",\"op\":\"shadow\",\"args\":{\"volumes\":[\"C:\"]}}", 1), "\"event\":\"error\",\"id\":1,\"code\":\"denied\""));
    CHECK(has(ask("{\"v\":1,\"id\":2,\"req\":\"read\",\"op\":\"shadow\",\"args\":{\"volumes\":[\"x\"]}}", 2), "\"code\":\"protocol\""));
    CHECK(has(ask("{\"v\":1,\"id\":3,\"req\":\"status\"}", 3), "\"event\":\"status\""));       /* the refused reads left nothing in work */
    end();
}

#define T_OTHER "{\"number\":908,\"serial\":\"SN9\",\"model\":\"Test Disk\",\"size\":8589934592,\"guid\":\"99999999-2222-3333-4444-555555555555\",\"style\":\"gpt\"}"

/* ---- the care of a disk (disks_care.c) ---- */

static WdCare care_one;
static const char *care_code(const char *line) {
    static WdErr e;
    memset(&e, 0, sizeof e);
    JsonNode *o = json_parse(line, strlen(line));
    bool ok = o && wd_care_read(o, &care_one, &e);
    json_free(o);
    return ok ? "" : e.code ? e.code : "?";
}
#define CARE(id, disk, rest, args) "{\"v\":1,\"id\":" id ",\"req\":\"read\",\"op\":\"care\"," disk rest ",\"args\":{" args "}}"
#define FOLDER(f) CARE("1", DISK, "," PART1, "\"do\":\"folder\",\"on\":true,\"folder\":\"" f "\"")

TEST(care_requests) {
    CHECK(!*care_code(CARE("1", DISK, "", "\"do\":\"state\",\"offline\":true")) && care_one.what == WD_CARE_STATE && care_one.offline == 1 && care_one.read_only == -1 && care_one.disk.number == 907);
    CHECK(!*care_code(CARE("1", DISK, "", "\"do\":\"state\",\"read_only\":false")) && care_one.offline == -1 && care_one.read_only == 0);
    CHECK(!*care_code(CARE("1", DISK, "", "\"do\":\"power\"")) && care_one.apm == -1 && care_one.aam == -1);
    CHECK(!*care_code(CARE("1", DISK, "", "\"do\":\"power\",\"apm\":128,\"aam\":0")) && care_one.apm == 128 && care_one.aam == 0);
    CHECK(!*care_code(CARE("1", DISK, "", "\"do\":\"sleep\"")) && !*care_code(CARE("1", DISK, "," PART1, "\"do\":\"trim\"")) && care_one.part.start == 1048576);
    CHECK(!*care_code(FOLDER("D:\\\\Drives\\\\Photos")) && !strcmp(care_one.folder, "D:\\Drives\\Photos") && care_one.on == 1);
    CHECK(!strcmp(care_code(CARE("1", DISK, "", "\"do\":\"erase\"")), "unsupported"));
    static const char *const bad[] = {
        CARE("1", DISK, "", "\"do\":\"state\""), CARE("1", DISK, "", "\"do\":\"state\",\"offline\":1"), CARE("1", DISK, "", "\"do\":\"state\",\"offline\":true,\"force\":true"),
        CARE("1", DISK, "", "\"do\":\"trim\""), CARE("1", DISK, "", "\"do\":\"power\",\"apm\":255"), CARE("1", DISK, "", "\"do\":\"power\",\"apm\":-1"), CARE("1", DISK, "", "\"do\":\"power\",\"aam\":1.5"),
        CARE("1", DISK, "", "\"do\":\"sleep\",\"apm\":1"), "{\"v\":1,\"id\":1,\"req\":\"read\",\"op\":\"care\",\"args\":{\"do\":\"sleep\"}}",
        FOLDER("D:\\\\"), FOLDER("Photos"), FOLDER("D:\\\\a\\\\..\\\\b"), FOLDER("D:\\\\a\\\\"), FOLDER("\\\\\\\\pc\\\\share\\\\a"), FOLDER("D:\\\\a b."), FOLDER("D:/a/b"), FOLDER("D:\\\\a:b"),
        FOLDER("\\\\\\\\?\\\\D:\\\\a"),
    };
    for (int i = 0; i < (int)(sizeof bad / sizeof *bad); i++) CHECK(!strcmp(care_code(bad[i]), "protocol"));

    uint8_t id[512] = { 0 };
    int apm, aam;
    wd_care_levels(id, &apm, &aam);
    CHECK(apm == -1 && aam == -1);
    id[83 * 2 + 1] = 0x42; id[83 * 2] = 0x08;            /* both are there */
    wd_care_levels(id, &apm, &aam);
    CHECK(apm == 0 && aam == 0);
    id[86 * 2] = 0x08; id[86 * 2 + 1] = 0x02;            /* and on */
    id[91 * 2] = 128; id[94 * 2] = 254; id[94 * 2 + 1] = 0x80;
    wd_care_levels(id, &apm, &aam);
    CHECK(apm == 128 && aam == 254);
}

TEST(care_new_requests) {
    CHECK(!*care_code(CARE("1", DISK, "," PART1, "\"do\":\"defrag\"")) && care_one.what == WD_CARE_DEFRAG && care_one.part.number == 1);
    CHECK(!*care_code(CARE("1", DISK, "", "\"do\":\"cache\"")) && care_one.what == WD_CARE_CACHE && care_one.on == -1);
    CHECK(!*care_code(CARE("1", DISK, "", "\"do\":\"cache\",\"on\":false")) && care_one.on == 0);
    CHECK(!*care_code(CARE("1", DISK, "", "\"do\":\"hibernate\",\"on\":true")) && care_one.what == WD_CARE_HIBERNATE && care_one.on == 1);
    CHECK(!*care_code(CARE("1", DISK, "", "\"do\":\"keeps\"")) && care_one.what == WD_CARE_KEEPS);
    CHECK(!*care_code(CARE("1", DISK, "," PART1, "\"do\":\"devdrive\",\"label\":\"Dev_1\"")) && !strcmp(care_one.label, "Dev_1"));
    static const char *const bad[] = {
        CARE("1", DISK, "", "\"do\":\"defrag\""), CARE("1", DISK, "," PART1, "\"do\":\"defrag\",\"force\":true"), CARE("1", DISK, "", "\"do\":\"hibernate\""),
        CARE("1", DISK, "", "\"do\":\"cache\",\"on\":1"), CARE("1", DISK, "", "\"do\":\"keeps\",\"on\":true"), CARE("1", DISK, "", "\"do\":\"devdrive\",\"label\":\"A\""),
        CARE("1", DISK, "," PART1, "\"do\":\"devdrive\""), CARE("1", DISK, "," PART1, "\"do\":\"devdrive\",\"label\":\"\""),
        CARE("1", DISK, "," PART1, "\"do\":\"devdrive\",\"label\":\"a\\\" /q\""), CARE("1", DISK, "," PART1, "\"do\":\"devdrive\",\"label\":\"a&b\""),
    };
    for (int i = 0; i < (int)(sizeof bad / sizeof bad[0]); i++) CHECK(!strcmp(care_code(bad[i]), "protocol"));
}

/* A made-up drive with BitLocker. It writes down each method that changes something. */
#define BL_KEY L"000011-000022-000033-000044-000055-000066-000077-720885"
static struct {
    uint32_t conversion, fail;
    const wchar_t *fail_at, *late_at;                        /* the method fails; it does its work, and only the answer is lost */
    bool locked, test, blind, no_aes128;                     /* blind: no state can be read after a change; no_aes128: a company chose another method */
    const wchar_t *key;                                      /* NULL: BL_KEY */
    uint32_t kind[8];
    int next, other;                                         /* other: another program adds a recovery key in this place, at the end of "prepare" */
    char log[400];
    wchar_t pass[64];
} bl;
static uint32_t bl_call(WdBlVol *v, const wchar_t *m, WdBlArg *a, int n) {
    if (bl.fail_at && !wcscmp(m, bl.fail_at)) return bl.fail;
    if (bl.blind && bl.log[0] && !wcsncmp(m, L"Get", 3)) return 0x800706BA;
    if (!wcscmp(m, L"GetLockStatus")) { a[0].number = bl.locked; return 0; }
    if (!wcscmp(m, L"GetProtectionStatus")) { a[0].number = bl.conversion == 1; return 0; }
    if (!wcscmp(m, L"GetHardwareTestStatus")) { a[0].number = bl.test ? 2 : 0; return 0; }
    if (!wcscmp(m, L"GetConversionStatus")) { a[1].number = bl.conversion; a[2].number = bl.conversion == 1 ? 100 : 0; return bl.locked ? 0x80310000 : 0; }
    if (!wcscmp(m, L"GetKeyProtectors")) {
        a[1].number = 0;
        for (int i = 0; i < 8; i++) if (bl.kind[i] && (!a[0].number || bl.kind[i] == a[0].number)) swprintf(a[1].list[a[1].number++], WD_BL_ID, L"{K%d}", i);
        return 0;
    }
    if (!wcscmp(m, L"GetKeyProtectorNumericalPassword")) {
        wcscpy(a[1].text, bl.key ? bl.key : BL_KEY);
        if (bl.other) bl.kind[bl.other - 1] = 3;
        return 0;
    }
    size_t k = strlen(bl.log);
    snprintf(bl.log + k, sizeof bl.log - k, "%ls;", m);
    if (!wcscmp(m, L"Encrypt") && bl.no_aes128 && a[0].number) return 0x80070057;
    if (!wcscmp(m, L"DeleteKeyProtectors")) memset(bl.kind, 0, sizeof bl.kind);
    if (!wcscmp(m, L"DeleteKeyProtector")) bl.kind[_wtoi(a[0].text + 2)] = 0;
    uint32_t kind = !wcscmp(m, L"ProtectKeyWithNumericalPassword") ? 3 : !wcscmp(m, L"ProtectKeyWithPassphrase") ? 8 : !wcscmp(m, L"ProtectKeyWithTPM") ? 1 : 0;
    if (kind) { bl.kind[bl.next] = kind; swprintf(a[n - 1].text, WD_BL_ID, L"{K%d}", bl.next++); }
    if (!wcscmp(m, L"Encrypt")) { bl.conversion = 2; snprintf(bl.log + strlen(bl.log), 20, "%u,%u;", a[0].number, a[1].number); }
    if (!wcscmp(m, L"EncryptAfterHardwareTest")) bl.test = true;
    if (!wcscmp(m, L"Decrypt")) bl.conversion = 3;
    if (!wcscmp(m, L"Lock")) { if (a[0].number) return 1; bl.locked = true; }
    if (!wcscmp(m, L"UnlockWithPassphrase") || !wcscmp(m, L"UnlockWithNumericalPassword")) { if (wcscmp(a[0].text, bl.pass)) return 0x80310027; bl.locked = false; }
    if (!wcscmp(m, L"DisableKeyProtectors")) snprintf(bl.log + strlen(bl.log), 20, "%d;", n);
    (void)v;
    return bl.late_at && !wcscmp(m, bl.late_at) ? 0x800706BE : 0;
}
static WdBl bl_b;
static const char *bl_do(int type, WdBlStep step, const char *secret, const char *id) {
    static WdErr e;
    WdBlVol v = { NULL, type, bl_call };
    memset(&e, 0, sizeof e);
    memset(&bl_b, 0, sizeof bl_b);
    bl_b.step = step;
    snprintf(bl_b.secret, sizeof bl_b.secret, "%s", secret);
    snprintf(bl_b.want, sizeof bl_b.want, "%s", id);
    bl.log[0] = 0;
    bool ok = wd_bl_work(&v, &bl_b, &e);
    CHECK(ok == !e.code && !bl_b.secret[0] && !(secret[0] && strstr(e.text, secret)));      /* no error text has the password */
    return ok ? "" : e.code;
}

TEST(bitlocker_requests) {
    #define BL(args) CARE("1", DISK, "," PART1, "\"do\":\"bitlocker\"," args)
    CHECK(!*care_code(BL("\"step\":\"read\"")) && care_one.what == WD_CARE_BITLOCKER && care_one.bl.step == WD_BL_READ);
    CHECK(!*care_code(BL("\"step\":\"unlock\",\"secret\":\"abc\"")) && !strcmp(care_one.bl.secret, "abc"));
    CHECK(!*care_code(BL("\"step\":\"encrypt\",\"id\":\"{K0}\",\"full\":true")) && care_one.bl.full && !strcmp(care_one.bl.want, "{K0}"));
    static const char *const bad[] = { BL("\"step\":\"wipe\""), BL("\"full\":true"), BL("\"step\":\"unlock\""), BL("\"step\":\"unlock\",\"secret\":\"\""), BL("\"step\":\"lock\",\"secret\":\"a\""),
        BL("\"step\":\"encrypt\",\"secret\":\"abcdefgh\""), BL("\"step\":\"decrypt\",\"id\":\"{K0}\""), BL("\"step\":\"read\",\"force\":true"), CARE("1", DISK, "", "\"do\":\"bitlocker\",\"step\":\"read\"") };
    for (int i = 0; i < (int)(sizeof bad / sizeof *bad); i++) CHECK(!strcmp(care_code(bad[i]), "protocol"));
}

TEST(bitlocker_key_text) {
    char out[56];
    CHECK(wd_bl_numbers("000011-000022-000033-000044-000055-000066-000077-720885", out) == 1 && !strcmp(out, "000011-000022-000033-000044-000055-000066-000077-720885"));
    CHECK(wd_bl_numbers("000011000022000033000044000055000066000077 720885", out) == 1 && !strcmp(out + 49, "720885"));
    CHECK(wd_bl_numbers("000012-000022-000033-000044-000055-000066-000077-720885", out) == -1 && !out[0]);      /* not a multiple of 11 */
    CHECK(wd_bl_numbers("000011-000022-000033-000044-000055-000066-000077-720896", out) == -1);
    CHECK(!wd_bl_numbers("12345678", out) && !wd_bl_numbers("", out) && !wd_bl_numbers("my password", out) && !wd_bl_numbers("0000110000220000330000440000550000660000777208850", out));
}

TEST(bitlocker_encrypts) {
    memset(&bl, 0, sizeof bl);
    CHECK(!strcmp(bl_do(1, WD_BL_ENCRYPT, "long password", "{K0}"), "changed") && !bl.log[0]);                 /* no recovery key, no encryption */
    CHECK(!*bl_do(1, WD_BL_PREPARE, "", "") && !strcmp(bl.log, "ProtectKeyWithNumericalPassword;") && bl_b.n_keys == 1 && !wcscmp(bl_b.key[0], BL_KEY) && !wcscmp(bl_b.id[0], L"{K0}"));
    CHECK(!strcmp(bl_do(1, WD_BL_ENCRYPT, "long password", "{K7}"), "changed") && !bl.log[0]);                 /* another key than the saved one */
    CHECK(!strcmp(bl_do(1, WD_BL_ENCRYPT, "", "{K0}"), "protocol") && !strcmp(bl_do(0, WD_BL_ENCRYPT, "long password", "{K0}"), "protocol") && !bl.log[0]);
    bl.fail_at = L"Encrypt"; bl.fail = 0x80310015;
    CHECK(!strcmp(bl_do(1, WD_BL_ENCRYPT, "long password", "{K0}"), "unsupported") && strstr(bl.log, "DeleteKeyProtector;") && bl.kind[0] == 3 && !bl.kind[1]);      /* only its own key goes */
    bl.fail_at = L"ProtectKeyWithPassphrase"; bl.fail = 0x80310080;
    CHECK(!strcmp(bl_do(1, WD_BL_ENCRYPT, "short", "{K0}"), "weak") && !strstr(bl.log, "Encrypt") && !bl.conversion);
    bl.fail_at = NULL;
    CHECK(!*bl_do(2, WD_BL_ENCRYPT, "long password", "{K0}") && !strcmp(bl.log, "ProtectKeyWithPassphrase;Encrypt;3,1;") && bl_b.conversion == 2 && bl_b.password);
    CHECK(!strcmp(bl_do(2, WD_BL_CANCEL, "", ""), "changed") && !bl.log[0] && !strcmp(bl_do(2, WD_BL_PREPARE, "", ""), "changed") && !bl.log[0]);      /* the keys of an encrypted drive never go */
    CHECK(!strcmp(bl_do(2, WD_BL_LOCK, "", ""), "changed"));
    /* a start that the user left */
    memset(&bl, 0, sizeof bl);
    bl_do(1, WD_BL_PREPARE, "", "");
    CHECK(!*bl_do(1, WD_BL_PREPARE, "", "") && !strcmp(bl.log, "DeleteKeyProtectors;ProtectKeyWithNumericalPassword;") && bl_b.n_keys == 1);
    CHECK(!*bl_do(1, WD_BL_CANCEL, "", "") && !strcmp(bl.log, "DeleteKeyProtectors;") && !bl_b.n_keys);
    /* the drive of Windows: the TPM, and a restart first */
    memset(&bl, 0, sizeof bl);
    bl_do(0, WD_BL_PREPARE, "", "");
    CHECK(!*bl_do(0, WD_BL_ENCRYPT, "", "{K0}") && !strcmp(bl.log, "ProtectKeyWithTPM;EncryptAfterHardwareTest;") && bl_b.restart && bl_b.tpm && !bl_b.conversion);
    CHECK(!strcmp(bl_do(0, WD_BL_PREPARE, "", ""), "changed") && !*bl_do(0, WD_BL_CANCEL, "", "") && !strcmp(bl.log, "DeleteKeyProtectors;"));
}

TEST(bitlocker_locks) {
    memset(&bl, 0, sizeof bl);
    bl.conversion = 1;
    bl.kind[0] = 2;                                          /* only a key file: nobody could type something here */
    CHECK(!strcmp(bl_do(1, WD_BL_LOCK, "", ""), "check") && !bl.log[0]);
    bl.kind[1] = 8;
    CHECK(!strcmp(bl_do(0, WD_BL_LOCK, "", ""), "check") && !bl.log[0]);
    CHECK(!*bl_do(1, WD_BL_LOCK, "", "") && bl.locked && bl_b.locked);
    wcscpy(bl.pass, L"P\u00e4ss word");
    CHECK(!strcmp(bl_do(1, WD_BL_UNLOCK, "wrong word", ""), "password") && bl.locked);
    CHECK(!strcmp(bl_do(1, WD_BL_KEY, "", ""), "locked") && !strcmp(bl_do(1, WD_BL_DECRYPT, "", ""), "locked") && !bl.log[0]);
    CHECK(!*bl_do(1, WD_BL_UNLOCK, "P\xC3\xA4ss word", "") && !bl.locked && !strcmp(bl.log, "UnlockWithPassphrase;"));
    bl.locked = true;
    wcscpy(bl.pass, L"000011-000022-000033-000044-000055-000066-000077-720885");
    CHECK(!*bl_do(1, WD_BL_UNLOCK, "000011000022000033000044000055000066000077720885", "") && !strcmp(bl.log, "UnlockWithNumericalPassword;"));
    CHECK(!*bl_do(1, WD_BL_DECRYPT, "", "") && bl.conversion == 3 && !*bl_do(1, WD_BL_DECRYPT, "", "") && !bl.log[0]);
    WdBuf o = { 0 };
    bl.kind[2] = 3;
    bl.conversion = 1;
    bl_do(1, WD_BL_KEY, "", "");
    wd_bl_answer(&o, &bl_b);
    CHECK(has(o.s, "\"state\":\"on\"") && has(o.s, "\"keys\":[{\"id\":\"{K2}\",\"key\":\"000011-000022-000033-000044-000055-000066-000077-720885\"}]") && has(o.s, "\"drive\":\"fixed\""));
    wd_buf_free(&o);
}

/* An error in the middle must not take the only password of a drive that Windows already encrypts. */
TEST(bitlocker_breaks) {
    memset(&bl, 0, sizeof bl);
    bl_do(1, WD_BL_PREPARE, "", "");
    bl.late_at = L"Encrypt";
    CHECK(!*bl_do(1, WD_BL_ENCRYPT, "long password", "{K0}") && bl_b.conversion == 2 && bl.kind[1] == 8 && !strstr(bl.log, "DeleteKeyProtector"));
    memset(&bl, 0, sizeof bl);
    bl_do(0, WD_BL_PREPARE, "", "");
    bl.late_at = L"EncryptAfterHardwareTest";
    CHECK(!*bl_do(0, WD_BL_ENCRYPT, "", "{K0}") && bl_b.restart && bl.kind[1] == 1);
    memset(&bl, 0, sizeof bl);                               /* Windows does not tell if it started: the password stays */
    bl_do(1, WD_BL_PREPARE, "", "");
    bl.late_at = L"Encrypt";
    bl.blind = true;
    CHECK(!strcmp(bl_do(1, WD_BL_ENCRYPT, "long password", "{K0}"), "engine") && bl.kind[1] == 8);
    memset(&bl, 0, sizeof bl);
    bl_do(2, WD_BL_PREPARE, "", "");
    bl.no_aes128 = true;
    CHECK(!*bl_do(2, WD_BL_ENCRYPT, "long password", "{K0}") && bl.conversion == 2 && bl.kind[1] == 8);
}

/* The drive gets only the keys that the user knows, and the key on the screen is the key of its ID. */
TEST(bitlocker_only_known_keys) {
    static const wchar_t *const odd[] = { L"", L"000011-000022", L"000012-000022-000033-000044-000055-000066-000077-720885" };
    for (int i = 0; i < 3; i++) {
        memset(&bl, 0, sizeof bl);
        bl.key = odd[i];
        CHECK(!strcmp(bl_do(1, WD_BL_PREPARE, "", ""), "engine") && !bl.kind[0]);
    }
    memset(&bl, 0, sizeof bl);
    bl.next = 3;
    bl.other = 1;                                            /* {K0} is new, and now the first in the list */
    CHECK(!strcmp(bl_do(1, WD_BL_PREPARE, "", ""), "changed") && !bl_b.key[0][0] && !bl_b.key[1][0]);
    CHECK(!strcmp(bl_do(1, WD_BL_ENCRYPT, "long password", "{K3}"), "changed") && !bl.log[0]);      /* a second recovery key that the user never saw */
    memset(&bl, 0, sizeof bl);
    bl_do(1, WD_BL_PREPARE, "", "");
    bl.kind[1] = 8;                                          /* a password of another program */
    CHECK(!strcmp(bl_do(1, WD_BL_ENCRYPT, "long password", "{K0}"), "changed") && !bl.log[0]);
    bl.kind[1] = 7;                                          /* the recovery agent of a company comes by itself */
    bl.next = 2;
    CHECK(!*bl_do(1, WD_BL_ENCRYPT, "long password", "{K0}"));
    /* a list of keys that can't be read is not an empty list */
    memset(&bl, 0, sizeof bl);
    bl.fail_at = L"GetKeyProtectors"; bl.fail = 0x800706BA;
    CHECK(!strcmp(bl_do(1, WD_BL_READ, "", ""), "engine") && !strcmp(bl_do(1, WD_BL_PREPARE, "", ""), "engine") && !bl.log[0]);
    bl.fail = 0x80310008;                                    /* FVE_E_NOT_ACTIVATED: it has none */
    CHECK(!*bl_do(1, WD_BL_READ, "", "") && !bl_b.n_all);
    bl.fail = 0x800706BA;
    bl.locked = true;                                        /* the keys are only a help here: the unlock must work */
    wcscpy(bl.pass, L"long password");
    CHECK(!strcmp(bl_do(1, WD_BL_UNLOCK, "another password", ""), "password") && bl.locked);
}

TEST(bitlocker_pauses) {
    memset(&bl, 0, sizeof bl);
    bl.conversion = 1;
    bl.kind[0] = 1;
    CHECK(!strcmp(bl_do(0, WD_BL_RESUME, "", ""), "check") && !bl.log[0]);      /* a new main board, and nobody opens this drive */
    bl.kind[1] = 3;
    CHECK(!*bl_do(0, WD_BL_RESUME, "", "") && !strcmp(bl.log, "EnableKeyProtectors;"));
    CHECK(!*bl_do(0, WD_BL_PAUSE, "", "") && !strcmp(bl.log, "DisableKeyProtectors;1;"));
    CHECK(!*bl_do(1, WD_BL_PAUSE, "", "") && !strcmp(bl.log, "DisableKeyProtectors;0;"));      /* a count is only for the drive of Windows */
    bl.kind[1] = 2;
    CHECK(!*bl_do(0, WD_BL_RESUME, "", ""));                 /* a key file */
    bl.locked = true;
    CHECK(!strcmp(bl_do(1, WD_BL_RESUME, "", ""), "locked"));
}

TEST(bitlocker_error_codes) {
    static const uint32_t none[] = { 0x80284008, 0x8031003F, 0x80310023, 0x8028400F };
    for (int i = 0; i < 4; i++) {
        memset(&bl, 0, sizeof bl);
        bl_do(0, WD_BL_PREPARE, "", "");
        bl.fail_at = L"ProtectKeyWithTPM"; bl.fail = none[i];
        CHECK(!strcmp(bl_do(0, WD_BL_ENCRYPT, "", "{K0}"), "unsupported") && !bl.conversion && !bl.test);
    }
    /* a drive without a password, or a text that is too short for one: the user typed the wrong thing */
    static const uint32_t wrong[] = { 0x80310033, 0x80310080, 0x80310081, 0x803100A4 };
    memset(&bl, 0, sizeof bl);
    bl.locked = true;
    bl.fail_at = L"UnlockWithPassphrase";
    for (int i = 0; i < 4; i++) { bl.fail = wrong[i]; CHECK(!strcmp(bl_do(1, WD_BL_UNLOCK, "abc", ""), "password")); }
}

TEST(care_rules) {
    DiskPartInfo p = { .number = 1, .length = 60ull * GIB, .kind = DISK_PART_DATA };
    strcpy(p.fs, "NTFS");
    DiskInfo d = { .bus = DISK_BUS_SATA, .parts = &p, .n_parts = 1 };
    CHECK(!wd_defrag_why(&d, &p, 1) && wd_defrag_why(&d, &p, 0) && wd_defrag_why(&d, &p, -1));
    d.bus = DISK_BUS_USB;
    CHECK(!wd_defrag_why(&d, &p, 1) && wd_defrag_why(&d, &p, -1));      /* a hard disk in a USB case is a hard disk */
    d.removable = true;
    CHECK(wd_defrag_why(&d, &p, 1) != NULL);
    d.removable = false;
    d.bus = DISK_BUS_NVME;
    CHECK(wd_defrag_why(&d, &p, 1) != NULL);
    d.bus = DISK_BUS_SATA;
    d.health.level = DISK_HEALTH_FAILING;
    CHECK(wd_defrag_why(&d, &p, 1) && wd_devdrive_why(&d, &p));
    d.health.level = DISK_HEALTH_GOOD;
    CHECK(!wd_devdrive_why(&d, &p));
    p.length = 50ull * GIB - 1;
    CHECK(wd_devdrive_why(&d, &p) != NULL);
    p.length = 50ull * GIB;
    p.locked = true;
    CHECK(wd_devdrive_why(&d, &p) && wd_defrag_why(&d, &p, 1));
    p.locked = false;
    p.system = true;
    CHECK(wd_devdrive_why(&d, &p) != NULL);
    p.system = false;
    d.read_only = true;
    CHECK(wd_devdrive_why(&d, &p) && wd_defrag_why(&d, &p, 1));
    CHECK(wd_drive_label_ok("Dev Drive") && !wd_drive_label_ok("") && !wd_drive_label_ok(" x") && !wd_drive_label_ok("x|y") && !wd_drive_label_ok("123456789012345678901234567890123"));
    wchar_t exe[MAX_PATH], cmd[MAX_PATH * 2];
    WdCare c = { .what = WD_CARE_DEFRAG };
    CHECK(wd_care_command(&c, 'F', L"C:\\Windows\\System32", exe, cmd, MAX_PATH) && !wcscmp(cmd, L"\"C:\\Windows\\System32\\Defrag.exe\" F: /O /U"));
    CHECK(!wd_care_command(&c, '"', L"C:\\Windows\\System32", exe, cmd, MAX_PATH));
    c.what = WD_CARE_HIBERNATE;
    c.on = 1;
    CHECK(wd_care_command(&c, 0, L"C:\\W", exe, cmd, MAX_PATH) && !wcscmp(cmd, L"\"C:\\W\\powercfg.exe\" /hibernate on") && !wcscmp(exe, L"C:\\W\\powercfg.exe"));
    c.what = WD_CARE_DEVDRIVE;
    strcpy(c.label, "My code");
    CHECK(wd_care_command(&c, 'F', L"C:\\W", exe, cmd, MAX_PATH) && !wcscmp(cmd, L"\"C:\\W\\format.com\" F: /DevDrv /Q /V:\"My code\" /Y"));
    c.what = WD_CARE_STATE;
    CHECK(!wd_care_command(&c, 'F', L"C:\\W", exe, cmd, MAX_PATH));
    CHECK(wd_defrag_percent("\t\tDefragmentation:  12% complete...\r\n") == 12 && wd_defrag_percent("Retrim: 5% complete\r        100% complete") == 100);
    CHECK(wd_defrag_percent("Total fragmented space          = 3%\r\n") == -1 && wd_defrag_percent("no number %") == -1 && wd_defrag_percent("") == -1);
}

static char tool_text[4000];
static void tool_part(const char *text, void *user) {
    (void)user;
    size_t n = strlen(tool_text);
    snprintf(tool_text + n, sizeof tool_text - n, "%s", text);
}

/* The runner of the programs of Windows, with the command processor and ping in their place. */
TEST(care_programs) {
    wchar_t sys[MAX_PATH], exe[MAX_PATH + 20], cmd[MAX_PATH + 100];
    GetSystemDirectoryW(sys, MAX_PATH);
    uint32_t code = 9;
    WdErr e = { 0 };
    swprintf(exe, MAX_PATH + 20, L"%ls\\cmd.exe", sys);
    swprintf(cmd, MAX_PATH + 100, L"\"%ls\" /c echo 40%% complete& exit 3", exe);
    tool_text[0] = 0;
    CHECK(wd_tool_run(exe, cmd, NULL, tool_part, NULL, &code, &e) && code == 3 && wd_defrag_percent(tool_text) == 40);
    /* a stop ends it, long before it would end */
    swprintf(exe, MAX_PATH + 20, L"%ls\\PING.EXE", sys);
    swprintf(cmd, MAX_PATH + 100, L"\"%ls\" -n 120 127.0.0.1", exe);
    HANDLE stop = CreateEventW(NULL, TRUE, TRUE, NULL);
    DWORD from = GetTickCount();
    CHECK(!wd_tool_run(exe, cmd, stop, NULL, NULL, &code, &e) && !strcmp(e.code, "stopped") && GetTickCount() - from < 15000);      /* Ctrl+C did it: a kill comes after 20 seconds */
    CloseHandle(stop);
    swprintf(exe, MAX_PATH + 20, L"%ls\\not-there.exe", sys);
    CHECK(!wd_tool_run(exe, exe, NULL, NULL, NULL, &code, &e) && !strcmp(e.code, "engine"));
}


TEST(session_care) {
    if (!begin()) return;
    remove_file(L"disks.json.log");
    CHECK(has(ask(CARE("1", DISK, "", "\"do\":\"state\",\"offline\":true"), 1), "{\"id\":1,\"event\":\"done\"}"));
    CHECK(!strcmp(text_file(L"disks.json.log"), "state 907 1 -1\n"));
    remove_file(L"disks.json.log");
    CHECK(has(ask(CARE("2", DISK, "," PART1, "\"do\":\"folder\",\"on\":true,\"folder\":\"D:\\\\a\""), 2), "\"event\":\"done\""));
    CHECK(!strcmp(text_file(L"disks.json.log"), "volume 907 1\n"));
    /* another partition, another disk, the disk of Windows */
    CHECK(has(ask(CARE("3", DISK, ",\"part\":{\"number\":1,\"start\":1048576,\"length\":4096}", "\"do\":\"trim\""), 3), "\"code\":\"identity\""));
    CHECK(has(ask(CARE("4", "\"disk\":" T_OTHER, "", "\"do\":\"state\",\"offline\":true"), 4), "\"code\":\"identity\""));
    put(L"disks.json", "{\"disks\":[" F_GPT("SN1", "true") "]}");
    remove_file(L"disks.json.log");
    CHECK(has(ask(CARE("5", DISK, "", "\"do\":\"state\",\"read_only\":true"), 5), "\"code\":\"check\"") && has(ask(CARE("6", DISK, "", "\"do\":\"sleep\""), 6), "\"code\":\"check\""));
    const char *log = text_file(L"disks.json.log");
    CHECK(!log || !*log);
    CHECK(has(ask("{\"v\":1,\"id\":7,\"req\":\"status\"}", 7), "\"event\":\"status\""));
    end();
}

#define F_ONE(more, part) "{\"disks\":[{" more "\"number\":907,\"serial\":\"SN1\",\"model\":\"Test Disk\",\"size\":4294967296,\"sector\":512,\"guid\":\"" G_DISK "\",\"bus\":\"usb\",\"parts\":[" \
    "{" part "\"number\":1,\"start\":1048576,\"length\":1073741824,\"guid\":\"" G_PART1 "\",\"type\":\"" G_DATA "\",\"fs\":\"NTFS\",\"mount\":\"E:\"}]}]}"
#define FOLDER_AT(id, on) CARE(id, DISK, "," PART1, "\"do\":\"folder\",\"on\":" on ",\"folder\":\"D:\\\\a\"")

/* What the care must not touch: a disk while a job is in work, a disk that belongs to a pool, and a partition that is not of the user. */
TEST(session_care_rules) {
    if (!begin()) return;
    wchar_t p[MAX_PATH * 3];
    swprintf(p, MAX_PATH * 3, L"%ls\\job.lock", dir);
    HANDLE job = CreateFileW(p, GENERIC_READ, 0, NULL, OPEN_ALWAYS, 0, NULL);        /* a job of another window */
    CHECK(job != INVALID_HANDLE_VALUE);
    CHECK(has(ask(CARE("1", DISK, "", "\"do\":\"state\",\"offline\":true"), 1), "\"code\":\"busy\""));
    CHECK(has(ask(FOLDER_AT("2", "true"), 2), "\"code\":\"busy\"") && has(ask(CARE("3", DISK, "", "\"do\":\"sleep\""), 3), "\"code\":\"busy\""));
    CHECK(has(ask(CARE("4", DISK, "", "\"do\":\"power\",\"apm\":1"), 4), "\"code\":\"busy\""));
    CHECK(has(ask(CARE("5", DISK, "", "\"do\":\"power\""), 5), "\"code\":\"unsupported\""));      /* this one only reads */
    CloseHandle(job);
    CHECK(!text_file(L"disks.json.log")[0]);

    put(L"disks.json", F_ONE("\"style\":\"other\",", ""));
#define DISK_POOL "\"disk\":{\"number\":907,\"serial\":\"SN1\",\"model\":\"Test Disk\",\"size\":4294967296,\"guid\":\"" G_DISK "\",\"style\":\"other\"}"
    CHECK(has(ask(CARE("6", DISK_POOL, "", "\"do\":\"state\",\"offline\":true"), 6), "\"code\":\"unsupported\""));
    CHECK(has(ask(CARE("7", DISK_POOL, "", "\"do\":\"state\",\"offline\":false,\"read_only\":true"), 7), "\"code\":\"unsupported\""));
    CHECK(!text_file(L"disks.json.log")[0]);
    CHECK(has(ask(CARE("8", DISK_POOL, "", "\"do\":\"state\",\"offline\":false,\"read_only\":false"), 8), "\"event\":\"done\""));      /* the way back stays open */

    put(L"disks.json", F_ONE("\"style\":\"gpt\",", "\"kind\":\"efi\","));
    remove_file(L"disks.json.log");
    CHECK(has(ask(FOLDER_AT("9", "true"), 9), "\"code\":\"check\"") && !text_file(L"disks.json.log")[0]);
    CHECK(has(ask(FOLDER_AT("10", "false"), 10), "\"event\":\"done\""));
    put(L"disks.json", F_ONE("\"style\":\"gpt\",", "\"locked\":true,"));
    CHECK(has(ask(FOLDER_AT("11", "true"), 11), "\"code\":\"locked\""));

    /* the program of Windows gets nothing of the environment of the user. The test disk has no TRIM, so the helper only writes a note */
    fresh();
    CHECK(has(ask(CARE("12", DISK, "," PART1, "\"do\":\"trim\""), 12), "\"event\":\"done\"") && !strcmp(text_file(L"disks.json.log"), "run Defrag.exe E: /L\n"));
    end();
}

/* The disks of the new care: a hard disk on SATA with a drive, and one with a partition of 60 GB. */
#define F_HDD(extra) "{\"disks\":[{\"number\":907,\"serial\":\"SN1\",\"model\":\"Test Disk\",\"size\":4294967296,\"sector\":512,\"guid\":\"" G_DISK "\",\"style\":\"gpt\",\"bus\":\"sata\"" \
    extra ",\"parts\":[" F_PARTS "]}]}"
#define G60 "64424509440"
#define F_DEV(extra) "{\"disks\":[{\"number\":907,\"serial\":\"SN1\",\"model\":\"Test Disk\",\"size\":214748364800,\"sector\":512,\"guid\":\"" G_DISK "\",\"style\":\"gpt\",\"bus\":\"sata\"" \
    extra ",\"parts\":[{\"number\":1,\"start\":1048576,\"length\":" G60 ",\"guid\":\"" G_PART1 "\",\"type\":\"" G_DATA "\",\"fs\":\"NTFS\",\"mount\":\"E:\"}]}]}"
#define D_BIG "\"disk\":{\"number\":907,\"serial\":\"SN1\",\"model\":\"Test Disk\",\"size\":214748364800,\"guid\":\"" G_DISK "\",\"style\":\"gpt\"}"
#define P_BIG "\"part\":{\"number\":1,\"start\":1048576,\"length\":" G60 ",\"guid\":\"" G_PART1 "\"}"

static void care_log(const char *want) {
    const char *log = text_file(L"disks.json.log");
    CHECK(log && !strcmp(log, want));
    if (log && strcmp(log, want)) printf("  log: %s", log);
    remove_file(L"disks.json.log");
}

TEST(session_care_tools) {
    if (!begin()) return;
    remove_file(L"disks.json.log");
    const char *defrag = CARE("1", DISK, "," PART1, "\"do\":\"defrag\"");
    /* a stick, an SSD, an unknown kind, a removable disk and a failing disk get no defragmentation */
    CHECK(has(ask(defrag, 1), "\"code\":\"check\""));
    put(L"disks.json", F_HDD(",\"seek\":false"));
    CHECK(has(ask(defrag, 1), "\"code\":\"check\""));
    put(L"disks.json", F_HDD(""));
    CHECK(has(ask(defrag, 1), "\"code\":\"check\"") && has(got, "what kind of disk"));
    put(L"disks.json", F_HDD(",\"seek\":true,\"removable\":true"));
    CHECK(has(ask(defrag, 1), "\"code\":\"check\""));
    put(L"disks.json", F_HDD(",\"seek\":true,\"failing\":true"));
    CHECK(has(ask(defrag, 1), "\"code\":\"check\"") && has(got, "failing"));
    const char *log = text_file(L"disks.json.log");
    CHECK(!log || !*log);
    put(L"disks.json", F_HDD(",\"seek\":true"));
    CHECK(has(ask(defrag, 1), "{\"id\":1,\"event\":\"done\"}"));
    care_log("run Defrag.exe E: /O /U\n");
    CHECK(has(ask(CARE("2", DISK, "," PART1, "\"do\":\"trim\""), 2), "\"event\":\"done\""));
    care_log("run Defrag.exe E: /L\n");
    CHECK(has(ask(CARE("3", DISK, "", "\"do\":\"cache\""), 3), "\"on\":true"));
    care_log("cache 907 -1\n");
    CHECK(has(ask(CARE("4", DISK, "", "\"do\":\"cache\",\"on\":false"), 4), "\"on\":false"));
    care_log("cache 907 0\n");
    CHECK(has(ask(CARE("5", DISK, "", "\"do\":\"hibernate\",\"on\":false"), 5), "\"event\":\"done\""));
    care_log("run powercfg.exe /hibernate off\n");
    CHECK(has(ask(CARE("6", DISK, "", "\"do\":\"keeps\""), 6), "\"used\":5000000000,\"most\":20000000000"));
    care_log("keeps\n");

    /* a Dev Drive erases: only a partition of 50 GB or more, on a disk without Windows that stays in the PC */
    const char *dev = CARE("7", D_BIG, "," P_BIG, "\"do\":\"devdrive\",\"label\":\"My code\"");
    put(L"disks.json", F_DEV(""));
    CHECK(has(ask(dev, 7), "\"event\":\"done\""));
    care_log("ready 907 1 E\nrun format.com E: /DevDrv /Q /V:\"My code\" /Y\n");
    static const char *const refused[] = { F_DEV(",\"system\":true"), F_DEV(",\"failing\":true"), F_DEV(",\"read_only\":true"), F_DEV(",\"removable\":true") };
    for (int i = 0; i < 4; i++) {
        put(L"disks.json", refused[i]);
        CHECK(has(ask(dev, 7), "\"code\":\"check\""));
    }
    put(L"disks.json", F_HDD(""));
    CHECK(has(ask(CARE("8", DISK, "," PART1, "\"do\":\"devdrive\",\"label\":\"D\""), 8), "50 GB"));
    CHECK(has(ask(CARE("9", "\"disk\":" T_OTHER, "," PART1, "\"do\":\"devdrive\",\"label\":\"D\""), 9), "\"code\":\"identity\""));
    log = text_file(L"disks.json.log");
    CHECK(!log || !*log);
    end();
}

#define JOURNAL_TEXT(disk, guid) "kind=alloc\ndisk=" disk "\ndisk_guid=" guid "\nsize=1048576\ntarget=" G_PART1 "\ndonor=" G_PART2 "\ndone=1\nsteps=2\ns0=a:b\ns1=c:d\nend\n"

static HANDLE lock_try(void) {
    wchar_t p[MAX_PATH * 3];
    swprintf(p, MAX_PATH * 3, L"%ls\\job.lock", dir);
    return CreateFileW(p, GENERIC_READ, 0, NULL, OPEN_ALWAYS, 0, NULL);
}

/* The end of the job of a helper that has no session any more. */
static bool lock_free(void) {
    for (int i = 0; i < 200; i++) {
        HANDLE h = lock_try();
        if (h != INVALID_HANDLE_VALUE) { CloseHandle(h); return true; }
        plat_sleep(100);
    }
    return false;
}

/* ---- clones and restores through ConquerorDiskWrite (disks_writer.c), with the stub in its place ---- */

#define LAYOUT "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
#define W_HASH "fedcba9876543210fedcba9876543210fedcba9876543210fedcba9876543210"
#define SEEN(serial, size, guid) "{\"event\":\"done\",\"serials\":[\"" serial " \",\"" serial "\"],\"model\":\"Test Disk\",\"size\":" size ",\"sector\":512,\"guid\":\"" guid "\",\"style\":\"gpt\",\"layout\":\"" LAYOUT "\"}\n"
#define G_USED "99999999-2222-3333-4444-555555555555"
#define W_REF "{\"number\":907,\"serial\":\"SN1\",\"model\":\"Test Disk\",\"size\":4294967296,\"guid\":\"" G_DISK "\",\"style\":\"gpt\"}"
#define W_PLAN_IN(id, op, source, targets, rest) "{\"v\":1,\"id\":" id ",\"req\":\"read\",\"op\":\"write_plan\",\"args\":{\"op\":\"" op "\",\"source\":" source ",\"targets\":[" targets "]" rest "}}"
#define W_PLAN(id) W_PLAN_IN(id, "clone", "{\"disk\":" W_REF "}", T_USED, ",\"options\":{\"mode\":\"used\",\"check\":true}")
#define W_APPLY(id, plan) "{\"v\":1,\"id\":" id ",\"req\":\"read\",\"op\":\"write_apply\",\"args\":{\"write\":" plan "}}"
#define W_READY(can, checks) "{\"event\":\"plan\",\"plan\":\"" W_HASH "\",\"loses_data\":true,\"can_apply\":" can ",\"min\":1048576,\"parts\":[],\"steps\":[],\"checks\":[" checks "]}\n"

static void writer_files(void) {
    remove_file(L"writer.log");
    put(L"identify-907.txt", SEEN("SN1", "4294967296", G_DISK));
    put(L"identify-908.txt", SEEN("SN2", "8589934592", G_USED));
    put(L"write_plan.txt", W_READY("true", "{\"id\":\"target\",\"status\":\"warn\",\"detail\":\"x\"}"));
    put(L"write_apply.txt", "{\"event\":\"progress\",\"phase\":\"copy\",\"done\":1,\"total\":4}\n{\"event\":\"warning\",\"message\":\"One bad sector.\"}\n{\"event\":\"done\",\"targets\":[{\"n\":1,\"ok\":true}]}\n");
}

TEST(session_writer) {
    if (!begin()) return;
    writer_files();
    CHECK(has(ask(W_PLAN("1"), 1), "{\"event\":\"done\",\"id\":1,\"write\":1,\"can_apply\":true,") && has(got, "\"plan\":{\"event\":\"plan\",\"plan\":\"" W_HASH "\""));
    const char *log = text_file(L"writer.log");
    CHECK(has(log, "{\"v\":1,\"do\":\"identify\",\"path\":\"\\\\\\\\.\\\\PhysicalDrive907\"}\n"));
#define W_BODY "\"op\":\"clone\",\"source\":{\"path\":\"\\\\\\\\.\\\\PhysicalDrive907\",\"expect\":{\"serial\":\"SN1\",\"model\":\"Test Disk\",\"size\":4294967296,\"sector\":512,\"guid\":\"" G_DISK \
        "\",\"style\":\"gpt\",\"layout\":\"" LAYOUT "\"},\"numbers\":[{\"number\":1,\"start\":1048576},{\"number\":2,\"start\":2147483648}]},\"targets\":[{\"path\":\"\\\\\\\\.\\\\PhysicalDrive908\",\"expect\":{\"serial\":\"SN2\",\"model\":\"Test Disk\",\"size\":8589934592,\"sector\":512,\"guid\":\"" G_USED \
        "\",\"style\":\"gpt\",\"layout\":\"" LAYOUT "\"}}],\"options\":{\"mode\":\"used\",\"check\":true}}\n"
    CHECK(has(log, "{\"v\":1,\"do\":\"plan\"," W_BODY) && !strstr(log, "\"do\":\"apply\""));
    CHECK(has(ask(W_APPLY("2", "1"), 2), "{\"id\":2,\"event\":\"progress\",\"phase\":\"copy\",\"done\":1,\"total\":4}"));
    CHECK(has(next(2), "{\"event\":\"row\",\"id\":2,\"warning\":\"One bad sector.\"}"));
    CHECK(has(next(2), "{\"event\":\"done\",\"id\":2,\"seconds\":") && has(got, "\"result\":{\"event\":\"done\",\"targets\":[{\"n\":1,\"ok\":true}]}}"));
    CHECK(has(text_file(L"writer.log"), "{\"v\":1,\"do\":\"apply\",\"plan\":\"" W_HASH "\"," W_BODY));
    CHECK(lock_free());
    /* a plan works one time, and only the newest one */
    CHECK(has(ask(W_APPLY("3", "1"), 3), "\"code\":\"protocol\""));
    remove_file(L"writer.log");
    CHECK(has(ask(W_PLAN("4"), 4), "\"write\":2,") && has(ask(W_PLAN("5"), 5), "\"write\":3,") && has(ask(W_APPLY("6", "2"), 6), "\"code\":\"protocol\""));
    /* a plan that fails takes the plan before it away */
    CHECK(has(ask(W_PLAN_IN("7", "erase", "{}", T_USED, ""), 7), "\"code\":\"protocol\"") && has(ask(W_APPLY("8", "3"), 8), "\"code\":\"protocol\""));
    CHECK(!strstr(text_file(L"writer.log"), "\"do\":\"apply\""));
    end();
}

/* The copy of an MBR disk becomes a GPT disk: `style` and `efi` go to the program, and other values of them do not. */
TEST(session_writer_style) {
    if (!begin()) return;
    writer_files();
#define W_STYLE(id, options) W_PLAN_IN(id, "clone", "{\"disk\":" W_REF "}", T_USED, ",\"options\":{\"mode\":\"used\"" options "}")
    static const char *const bad[] = { W_STYLE("1", ",\"style\":\"mbr\""), W_STYLE("1", ",\"style\":true"), W_STYLE("1", ",\"efi\":1048576"), W_STYLE("1", ",\"style\":\"gpt\",\"efi\":-1"), W_STYLE("1", ",\"style\":\"gpt\",\"efi\":\"1\"") };
    for (int i = 0; i < 5; i++) CHECK(has(ask(bad[i], 1), "\"code\":\"protocol\""));
    CHECK(!text_file(L"writer.log")[0]);
    CHECK(has(ask(W_STYLE("2", ",\"style\":\"gpt\",\"efi\":272629760"), 2), "\"can_apply\":true"));
    CHECK(has(text_file(L"writer.log"), ",\"options\":{\"mode\":\"used\",\"style\":\"gpt\",\"efi\":272629760}}"));
    end();
}

/* The changes without a source: their members go to the program, and nothing else. The disk of Windows, a second disk and a wrong member stop them. */
TEST(session_writer_change) {
    if (!begin()) return;
    writer_files();
    put(L"write_apply.txt", "{\"event\":\"done\",\"targets\":[{\"path\":\"x\",\"parts\":[{\"from\":0,\"number\":1,\"start\":1048576,\"length\":1073741824,\"fs\":\"ntfs\",\"fs_size\":536870912}]}]}\n");
#define CHANGE(id, op, targets, rest) "{\"v\":1,\"id\":" id ",\"req\":\"read\",\"op\":\"write_plan\",\"args\":{\"op\":\"" op "\",\"targets\":[" targets "]" rest "}}"
#define EDITS ",\"edits\":[{\"number\":1,\"start\":1048576,\"name\":\"A \\\"b\\\"\",\"hidden\":true,\"attributes\":{\"set\":[\"read_only\"],\"clear\":[]}}]"
    CHECK(has(ask(CHANGE("1", "edit", T_USED, EDITS), 1), "\"write\":1,\"can_apply\":true"));
    const char *log = text_file(L"writer.log");
    CHECK(has(log, "{\"v\":1,\"do\":\"plan\",\"op\":\"edit\",\"targets\":[{\"path\":\"\\\\\\\\.\\\\PhysicalDrive908\"") && has(log, "}]" EDITS "}") && !strstr(log, "\"source\""));
    remove_file(L"disks.json.log");
    ask(W_APPLY("2", "1"), 2);
    for (int i = 0; i < 9 && !strstr(got, "\"event\":\"done\""); i++) next(2);
    CHECK(has(got, "\"event\":\"done\",\"id\":2,"));
    log = text_file(L"disks.json.log");
    CHECK(!log || !strstr(log, "grow"));                    /* a change is no clone */
    CHECK(has(ask(CHANGE("3", "layout", T_USED, ",\"style\":\"gpt\",\"parts\":[{\"type\":\"data\"}]"), 3), "\"write\":2,"));
    CHECK(has(ask(CHANGE("4", "clear", T_USED, ",\"style\":\"gpt\",\"force\":true"), 4), "\"code\":\"protocol\""));
    CHECK(has(ask(CHANGE("5", "clear", "", ",\"style\":\"gpt\""), 5), "\"code\":\"protocol\""));
    CHECK(has(ask(CHANGE("6", "serial", T_USED "," W_REF, ",\"number\":1,\"start\":1048576,\"serial\":\"new\""), 6), "\"code\":\"protocol\""));
    CHECK(has(ask(CHANGE("7", "clear", T_OTHER, ",\"style\":\"gpt\""), 7), "\"code\":\"identity\""));
    CHECK(has(ask(CHANGE("8", "layout", T_USED, ",\"from_table\":\"t.json\""), 8), "\"code\":\"protocol\""));
    CHECK(has(ask(CHANGE("9", "serial", T_USED, ",\"number\":1,\"serial\":\"new\""), 9), "\"code\":\"protocol\""));       /* the start is necessary */
    CHECK(has(ask(CHANGE("11", "format_fat32", T_USED, ",\"number\":1,\"start\":2097152"), 11), "\"code\":\"identity\""));
    CHECK(has(ask(CHANGE("12", "format_fat32", T_USED, ",\"number\":2,\"start\":1048576"), 12), "\"code\":\"identity\""));
    CHECK(has(ask(CHANGE("13", "edit", T_USED, ",\"edits\":[]"), 13), "\"code\":\"protocol\""));
    CHECK(has(ask(CHANGE("14", "format_fat32", T_USED, ",\"number\":1,\"start\":1048576,\"label\":\"X\""), 14), "\"can_apply\":true"));
    /* erases and start media */
    CHECK(has(ask(CHANGE("20", "erase", T_USED, ",\"what\":\"disk\",\"method\":\"zeros\",\"passes\":1,\"verify\":\"sample\""), 20), "\"can_apply\":true"));
    CHECK(has(text_file(L"writer.log"), "}],\"what\":\"disk\",\"method\":\"zeros\",\"passes\":1,\"verify\":\"sample\"}"));
    CHECK(has(ask(CHANGE("21", "erase", T_USED, ",\"what\":\"partition\",\"method\":\"zeros\",\"passes\":1,\"verify\":\"none\",\"number\":1"), 21), "\"code\":\"protocol\""));
    CHECK(has(ask(CHANGE("22", "erase", T_USED, ",\"what\":\"partition\",\"method\":\"zeros\",\"passes\":1,\"verify\":\"none\",\"number\":1,\"start\":2097152"), 22), "\"code\":\"identity\""));
    CHECK(has(ask(CHANGE("23", "erase", T_USED, ",\"what\":\"disk\",\"method\":\"zeros\",\"passes\":1,\"verify\":\"none\",\"number\":1,\"start\":1048576"), 23), "\"code\":\"protocol\""));
    CHECK(has(ask(CHANGE("24", "erase", T_USED "," W_REF, ",\"what\":\"gaps\",\"method\":\"zeros\",\"passes\":1,\"verify\":\"none\""), 24), "\"code\":\"protocol\""));
    CHECK(has(ask(CHANGE("25", "purge", T_USED, ",\"what\":\"disk\",\"method\":\"auto\",\"passes\":1"), 25), "\"code\":\"protocol\""));
    CHECK(has(ask(CHANGE("30", "purge", T_USED, ",\"method\":\"bitlocker_key\""), 30), "\"code\":\"protocol\""));       /* the keys of which partition? */
    CHECK(has(ask(CHANGE("31", "purge", T_USED, ",\"method\":\"auto\",\"number\":1,\"start\":1048576"), 31), "\"code\":\"protocol\""));
    CHECK(has(ask(CHANGE("33", "gpt_repair", T_USED, ""), 33), "\"code\":\"protocol\""));                                  /* no place for the old sectors */
    CHECK(has(ask(CHANGE("34", "gpt_repair", T_USED, ",\"undo\":\"r.json\""), 34), "\"code\":\"protocol\""));
    CHECK(has(ask(CHANGE("35", "boot_repair", T_USED, ",\"undo\":\"C:\\\\r.json\",\"from\":\"backup\""), 35), "\"code\":\"protocol\""));    /* which partition? */
    CHECK(has(ask(CHANGE("36", "boot_repair", T_USED, ",\"undo\":\"C:\\\\r.json\",\"from\":\"backup\",\"number\":1,\"start\":2097152"), 36), "\"code\":\"identity\""));
    CHECK(has(ask(CHANGE("37", "undo", T_USED, ""), 37), "\"code\":\"protocol\""));
    CHECK(has(ask(CHANGE("43", "to_basic", T_USED, ",\"undo\":\"C:\\\\r.json\""), 43), "\"code\":\"unsupported\""));        /* a basic disk */
    CHECK(has(ask(CHANGE("44", "to_basic", T_USED, ",\"style\":\"gpt\""), 44), "\"code\":\"protocol\""));
    /* a dynamic disk that is online: Windows still uses its volumes, also those that it doesn't show */
#define F_DYN(more) "{\"disks\":[{" more "\"number\":908,\"serial\":\"SN2\",\"model\":\"Test Disk\",\"size\":8589934592,\"sector\":512,\"guid\":\"99999999-2222-3333-4444-555555555555\",\"style\":\"other\",\"bus\":\"usb\"," \
    "\"parts\":[{\"number\":1,\"start\":32256,\"length\":1073741824,\"type\":\"0x42\"}]}]}"
#define T_DYN "{\"number\":908,\"serial\":\"SN2\",\"model\":\"Test Disk\",\"size\":8589934592,\"guid\":\"99999999-2222-3333-4444-555555555555\",\"style\":\"other\"}"
    char *disks = _strdup(text_file(L"disks.json"));
    put(L"disks.json", F_DYN(""));
    CHECK(has(ask(CHANGE("45", "to_basic", T_DYN, ",\"undo\":\"C:\\\\r.json\""), 45), "\"code\":\"check\"") && has(got, "offline first"));
    put(L"disks.json", F_DYN("\"offline\":true,"));      /* these two go on to the program, which sees another table in this test */
    CHECK(has(ask(CHANGE("46", "to_basic", T_DYN, ",\"undo\":\"C:\\\\r.json\""), 46), "\"code\":\"identity\""));
    CHECK(has(ask(CHANGE("47", "undo", T_DYN, ",\"file\":\"C:\\\\r.json\""), 47), "\"code\":\"identity\""));
    put(L"disks.json", disks);
    free(disks);
    /* a primary partition and a logical one: the start is necessary, and it needs no file for the old sectors */
    CHECK(has(ask(CHANGE("38", "logical", T_USED, ",\"number\":1,\"start\":1048576,\"to\":\"logical\""), 38), "\"can_apply\":true"));
    CHECK(has(text_file(L"writer.log"), "\"op\":\"logical\",\"targets\":[{") && has(text_file(L"writer.log"), "}],\"number\":1,\"start\":1048576,\"to\":\"logical\"}"));
    CHECK(has(ask(CHANGE("39", "logical", T_USED, ",\"number\":1,\"to\":\"primary\""), 39), "\"code\":\"protocol\""));
    CHECK(has(ask(CHANGE("40", "logical", T_USED, ",\"number\":1,\"start\":2097152,\"to\":\"primary\""), 40), "\"code\":\"identity\""));
    CHECK(has(ask(CHANGE("41", "logical", T_USED, ",\"number\":1,\"start\":1048576,\"to\":\"primary\",\"undo\":\"C:\\\\r.json\""), 41), "\"code\":\"protocol\""));
    CHECK(has(ask(CHANGE("42", "logical", T_USED "," W_REF, ",\"number\":1,\"start\":1048576,\"to\":\"logical\""), 42), "\"code\":\"protocol\""));
    CHECK(has(ask(CHANGE("32", "purge", T_USED, ",\"method\":\"bitlocker_key\",\"number\":1,\"start\":2097152"), 32), "\"code\":\"identity\""));
    CHECK(has(ask(CHANGE("26", "media_windows", T_USED, ",\"file\":\"C:\\\\i\\\\w.iso\",\"label\":\"WIN\",\"scheme\":\"gpt\""), 26), "\"can_apply\":true"));
    CHECK(has(text_file(L"writer.log"), "\"op\":\"media_windows\"") && has(text_file(L"writer.log"), "}],\"file\":\"C:\\\\i\\\\w.iso\",\"label\":\"WIN\",\"scheme\":\"gpt\"}"));
    CHECK(has(ask(CHANGE("27", "media_raw", T_USED, ",\"file\":\"w.iso\""), 27), "\"code\":\"protocol\""));
    CHECK(has(ask(CHANGE("28", "media_raw", T_USED, ",\"file\":\"\\\\\\\\.\\\\PhysicalDrive0\""), 28), "\"code\":\"protocol\""));
    CHECK(has(ask(CHANGE("29", "media_pi", T_USED, ",\"file\":\"C:\\\\i\\\\p.img\",\"root\":true"), 29), "\"code\":\"protocol\""));
    /* a stick with several systems, and Windows on a USB disk */
    CHECK(has(ask(CHANGE("43", "media_multi", T_USED, ",\"items\":[{\"file\":\"C:\\\\i\\\\u.iso\",\"persist\":4294967296},{\"file\":\"C:\\\\i\\\\w.iso\"}]"), 43), "\"can_apply\":true"));
    CHECK(has(text_file(L"writer.log"), "}],\"items\":[{\"file\":\"C:\\\\i\\\\u.iso\",\"persist\":4294967296},{\"file\":\"C:\\\\i\\\\w.iso\"}]}"));
    CHECK(has(ask(CHANGE("44", "media_multi", T_USED, ""), 44), "\"code\":\"protocol\""));
    CHECK(has(ask(CHANGE("45", "media_multi", T_USED, ",\"items\":[]"), 45), "\"code\":\"protocol\""));
    CHECK(has(ask(CHANGE("46", "media_multi", T_USED, ",\"items\":[{\"file\":\"u.iso\"}]"), 46), "\"code\":\"protocol\""));
    CHECK(has(ask(CHANGE("47", "media_multi", T_USED, ",\"items\":[{\"file\":\"C:\\\\i\\\\u.iso\"},{\"file\":\"\\\\\\\\.\\\\PhysicalDrive0\"}]"), 47), "\"code\":\"protocol\""));
    CHECK(has(ask(CHANGE("48", "media_multi", T_USED, ",\"items\":[{\"file\":\"C:\\\\i\\\\u.iso\",\"menu\":\"x\"}]"), 48), "\"code\":\"protocol\""));
    CHECK(has(ask(CHANGE("49", "win_usb", T_USED, ",\"file\":\"C:\\\\i\\\\w.iso\",\"index\":6"), 49), "\"can_apply\":true"));
    CHECK(has(text_file(L"writer.log"), "\"op\":\"win_usb\"") && has(text_file(L"writer.log"), "}],\"file\":\"C:\\\\i\\\\w.iso\",\"index\":6}"));
    CHECK(has(ask(CHANGE("50", "win_usb", T_USED "," W_REF, ",\"file\":\"C:\\\\i\\\\w.iso\",\"index\":6"), 50), "\"code\":\"protocol\""));
    CHECK(has(ask(CHANGE("51", "win_usb", T_USED, ",\"file\":\"w.iso\",\"index\":6"), 51), "\"code\":\"protocol\""));
    CHECK(has(ask(CHANGE("52", "win_usb", T_USED, ",\"file\":\"C:\\\\i\\\\w.iso\",\"index\":6,\"answers\":\"x\""), 52), "\"code\":\"protocol\""));
    put(L"disks.json", "{\"disks\":[" F_GPT("SN1", "true") "]}");
    CHECK(has(ask(CHANGE("53", "win_usb", W_REF, ",\"file\":\"C:\\\\i\\\\w.iso\",\"index\":6"), 53), "\"code\":\"check\""));      /* the running Windows */
    CHECK(has(ask(CHANGE("30", "erase", W_REF, ",\"what\":\"disk\",\"method\":\"zeros\",\"passes\":1,\"verify\":\"none\""), 30), "\"code\":\"check\""));      /* the running Windows */
    CHECK(has(ask(CHANGE("10", "edit", W_REF, EDITS), 10), "\"code\":\"check\""));
    CHECK(has(ask(CHANGE("10", "logical", W_REF, ",\"number\":1,\"start\":1048576,\"to\":\"logical\""), 10), "\"code\":\"check\""));
    /* the helper itself keeps the partitions that are not of the user, and the disks that must not get a write */
    static const struct { const char *disk, *code; } kept[] = { { F_ONE("\"style\":\"gpt\",", "\"kind\":\"efi\","), "check" }, { F_ONE("\"style\":\"gpt\",", "\"kind\":\"recovery\","), "check" },
        { F_ONE("\"style\":\"gpt\",", "\"locked\":true,"), "locked" }, { F_ONE("\"style\":\"gpt\",\"failing\":true,", ""), "check" }, { F_ONE("\"style\":\"gpt\",\"read_only\":true,", ""), "check" } };
    for (int i = 0; i < 5; i++) {
        char want[40];
        snprintf(want, sizeof want, "\"code\":\"%s\"", kept[i].code);
        put(L"disks.json", kept[i].disk);
        CHECK(has(ask(CHANGE("20", "format_fat32", W_REF, ",\"number\":1,\"start\":1048576,\"label\":\"X\""), 20), want));
        CHECK(has(ask(CHANGE("21", "serial", W_REF, ",\"number\":1,\"start\":1048576,\"serial\":\"new\""), 21), want));
    }
    end();
}

/* After a clone, an NTFS that is smaller than its new partition grows. Other file systems, full partitions and a failed target stay as they are. */
TEST(session_writer_start) {
    if (!begin()) return;
    writer_files();
#define START(id, args) "{\"v\":1,\"id\":" id ",\"req\":\"read\",\"op\":\"write_plan\",\"args\":{" args "}}"
#define ENTRIES(change) START("1", "\"op\":\"start_entries\",\"change\":" change ",\"undo\":\"C:\\\\u.json\"")
    /* no disk: no identify, and no `targets` */
    CHECK(has(ask(ENTRIES("{\"order\":[1,0]}"), 1), "\"can_apply\":true"));
    CHECK(has(text_file(L"writer.log"), "{\"v\":1,\"do\":\"plan\",\"op\":\"start_entries\",\"change\":{\"order\":[1,0]},\"undo\":\"C:\\\\u.json\"}\n"));
    CHECK(!strstr(text_file(L"writer.log"), "identify"));
    CHECK(has(ask(W_APPLY("2", "1"), 2), "{\"id\":2,\"event\":\"progress\""));
    CHECK(has(text_file(L"writer.log"), "{\"v\":1,\"do\":\"apply\",\"plan\":\"" W_HASH "\",\"op\":\"start_entries\""));
    next(2);
    next(2);
    static const char *const good[] = {
        ENTRIES("{\"next\":null}"), ENTRIES("{\"next\":65535}"), ENTRIES("{\"active\":[1,false]}"), ENTRIES("{\"rename\":[1,\"a b\"]}"), ENTRIES("{\"remove\":1}"),
        ENTRIES("{\"add\":{\"name\":\"n\",\"partition\":\"g\",\"file\":\"\\\\EFI\\\\a.efi\"}}"),
        START("1", "\"op\":\"start_entries\",\"restore\":\"C:\\\\u.json\""),
    };
    for (int i = 0; i < (int)(sizeof good / sizeof *good); i++) CHECK(has(ask(good[i], 1), "\"can_apply\":true"));
    remove_file(L"writer.log");
    static const char *const bad[] = {
        ENTRIES("{}"), ENTRIES("{\"next\":65536}"), ENTRIES("{\"next\":1,\"remove\":1}"), ENTRIES("{\"order\":[1,-1]}"), ENTRIES("{\"active\":[1,1]}"),
        ENTRIES("{\"rename\":[1,\"\"]}"), ENTRIES("{\"add\":{\"name\":\"n\",\"partition\":\"g\"}}"), ENTRIES("{\"delete\":1}"),
        START("1", "\"op\":\"start_entries\",\"change\":{\"next\":1}"),
        START("1", "\"op\":\"start_entries\",\"change\":{\"next\":1},\"undo\":\"u.json\""),
        START("1", "\"op\":\"start_entries\",\"restore\":\"\\\\\\\\.\\\\PhysicalDrive0\""),
        START("1", "\"op\":\"start_entries\",\"change\":{\"next\":1},\"undo\":\"C:\\\\u\",\"targets\":[]"),
    };
    for (int i = 0; i < (int)(sizeof bad / sizeof *bad); i++) CHECK(has(ask(bad[i], 1), "\"code\":\"protocol\""));
    CHECK(!text_file(L"writer.log")[0]);

    /* the start files of Windows: one disk, its identity, and the partition by its place */
#define WIN(folder, firmware, more) START("1", "\"op\":\"win_start\",\"targets\":[" W_REF "],\"number\":1,\"start\":1048576,\"windows\":\"" folder "\",\"firmware\":\"" firmware "\"" more)
#define COPY ",\"undo\":\"C:\\\\copy\""
    CHECK(has(ask(WIN("D:\\\\Windows", "UEFI", COPY), 1), "\"can_apply\":true"));
    const char *log = text_file(L"writer.log");
    CHECK(has(log, "\"do\":\"identify\",\"path\":\"\\\\\\\\.\\\\PhysicalDrive907\""));
    CHECK(has(log, "\"op\":\"win_start\",\"targets\":[{\"path\":") && has(log, "}],\"number\":1,\"start\":1048576,\"windows\":\"D:\\\\Windows\",\"firmware\":\"UEFI\",\"undo\":\"C:\\\\copy\"}"));
    remove_file(L"writer.log");
    CHECK(has(ask(WIN("D:\\\\Windows", "uefi", COPY), 1), "\"code\":\"protocol\""));
    CHECK(has(ask(WIN("Windows", "UEFI", COPY), 1), "\"code\":\"protocol\""));
    CHECK(has(ask(WIN("D:\\\\Windows", "UEFI", ""), 1), "\"code\":\"protocol\""));
    CHECK(has(ask(WIN("D:\\\\Windows", "UEFI", COPY ",\"force\":true"), 1), "\"code\":\"protocol\""));
    CHECK(!text_file(L"writer.log")[0]);

    /* the disk drivers of a restored Windows: the file for the old values goes to the program too */
#define NEWPC(more) START("1", "\"op\":\"newpc\",\"targets\":[" W_REF "],\"number\":1,\"start\":1048576" more)
    CHECK(has(ask(NEWPC(",\"undo\":\"C:\\\\s\\\\SYSTEM.saved\",\"drivers\":\"D:\\\\d\""), 1), "\"can_apply\":true"));
    CHECK(has(text_file(L"writer.log"), "}],\"number\":1,\"start\":1048576,\"undo\":\"C:\\\\s\\\\SYSTEM.saved\",\"drivers\":\"D:\\\\d\""));
    remove_file(L"writer.log");
    CHECK(has(ask(NEWPC(""), 1), "\"code\":\"protocol\""));
    CHECK(!text_file(L"writer.log")[0]);
    end();
}
TEST(session_writer_grow) {
    if (!begin()) return;
    writer_files();
    remove_file(L"disks.json.log");
    put(L"write_apply.txt", "{\"event\":\"done\",\"targets\":[{\"path\":\"x\",\"parts\":["
        "{\"from\":1,\"number\":1,\"start\":1048576,\"length\":1073741824,\"fs\":\"ntfs\",\"fs_size\":536870912},"
        "{\"from\":2,\"number\":2,\"start\":1074790400,\"length\":1073741824,\"fs\":\"ntfs\",\"fs_size\":1073741312},"
        "{\"from\":3,\"number\":3,\"start\":2148532224,\"length\":1073741824,\"fs\":\"fat32\",\"fs_size\":536870912},"
        "{\"from\":4,\"number\":4,\"start\":3222274048,\"length\":1073741824,\"fs\":null,\"fs_size\":null}]}]}\n");
    CHECK(has(ask(W_PLAN("1"), 1), "\"write\":1,") && has(ask(W_APPLY("2", "1"), 2), "\"event\":\"done\",\"id\":2,"));
    CHECK(!strcmp(text_file(L"disks.json.log"), "grow 908 1048576 1073741824\n"));
    put(L"write_apply.txt", "{\"event\":\"done\",\"targets\":[{\"path\":\"x\",\"failed\":{\"code\":\"io\",\"message\":\"m\"}}]}\n");
    remove_file(L"disks.json.log");
    CHECK(has(ask(W_PLAN("3"), 3), "\"write\":2,") && has(ask(W_APPLY("4", "2"), 4), "\"event\":\"done\",\"id\":4,"));
    const char *log = text_file(L"disks.json.log");
    CHECK(!log || !strstr(log, "grow"));
    end();
}

/* Pause and resume go to the program, a stop closes its input, and nothing else touches a disk while it works. */
TEST(session_writer_work) {
    if (!begin()) return;
    writer_files();
    put(L"write_apply.txt", "{\"event\":\"progress\",\"done\":1,\"total\":4}\n@line\n@line\n{\"event\":\"progress\",\"done\":2,\"total\":4}\n@wait\n{\"event\":\"stopped\"}\n@exit 3\n");
    CHECK(has(ask(W_PLAN("1"), 1), "\"write\":1,") && has(ask(W_APPLY("2", "1"), 2), "\"done\":1,"));
    CHECK(lock_try() == INVALID_HANDLE_VALUE);        /* another Conqueror starts no job */
    CHECK(has(ask(FORMAT("3"), 3), "\"code\":\"busy\"") && has(ask(W_PLAN("4"), 4), "\"code\":\"busy\""));
    CHECK(has(ask("{\"v\":1,\"id\":5,\"req\":\"read\",\"op\":\"users\"," DISK "}", 5), "\"code\":\"busy\""));
    CHECK(plat_disks_send(s, "{\"v\":1,\"id\":2,\"req\":\"read_say\",\"word\":\"erase\"}"));     /* not a word for the program */
    CHECK(plat_disks_send(s, "{\"v\":1,\"id\":2,\"req\":\"read_say\",\"word\":\"pause\",\"value\":0}"));
    CHECK(has(ask("{\"v\":1,\"id\":2,\"req\":\"read_say\",\"word\":\"resume\"}", 2), "\"done\":2,"));
    CHECK(has(text_file(L"writer.log"), "\npause\nresume\n") && !strstr(text_file(L"writer.log"), "erase"));
    CHECK(has(ask("{\"v\":1,\"id\":2,\"req\":\"read_stop\"}", 2), "{\"id\":2,\"event\":\"stopped\"}") && lock_free());
    put(L"plan.txt", E_FORMAT(E_SAME) "\n{\"event\":\"dry_run\"}\n");
    CHECK(has(ask(FORMAT("6"), 6), "\"can_apply\":true"));
    /* the end of the session stops the program in the same way */
    CHECK(has(ask(W_PLAN("7"), 7), "\"write\":2,") && has(ask(W_APPLY("8", "2"), 8), "\"done\":1,"));
    end();
    CHECK(lock_free());
}

TEST(session_writer_rules) {
    if (!begin()) return;
    writer_files();
#define W_SYS "{\"number\":907,\"serial\":\"SN1\",\"model\":\"Test Disk\",\"size\":4294967296,\"guid\":\"" G_DISK "\",\"style\":\"gpt\"}"
#define W_SRC(ref) "{\"disk\":" ref "}"
#define W_OPT ",\"options\":{\"mode\":\"used\"}"
    static const struct { const char *line, *code; } no[] = {
        { W_PLAN_IN("1", "clone", W_SRC(W_REF), W_REF, W_OPT), "check" },                                      /* the source is the target */
        { W_PLAN_IN("1", "clone", W_SRC(W_REF), T_USED "," T_USED, W_OPT), "protocol" },
        { W_PLAN_IN("1", "clone", W_SRC(W_REF), "", W_OPT), "protocol" },
        { W_PLAN_IN("1", "clone", W_SRC(W_REF), "{\"number\":908,\"serial\":\"OLD\",\"model\":\"Test Disk\",\"size\":8589934592,\"guid\":\"" G_USED "\",\"style\":\"gpt\"}", W_OPT), "identity" },
        { W_PLAN_IN("1", "clone", W_SRC(W_REF), "{\"number\":909,\"serial\":\"\",\"model\":\"No Name\",\"size\":4294967296,\"guid\":null,\"style\":\"blank\"}", W_OPT), "identity" },      /* nothing tells who it is */
        { W_PLAN_IN("1", "clone", W_SRC(W_REF), T_USED, ""), "protocol" },
        { W_PLAN_IN("1", "clone", W_SRC(W_REF), T_USED, W_OPT ",\"force\":true"), "protocol" },
        { W_PLAN_IN("1", "clone", W_SRC(W_REF), T_USED, ",\"options\":{\"mode\":\"used\",\"force\":true}"), "protocol" },
        { W_PLAN_IN("1", "clone", W_SRC(W_REF), T_USED, ",\"options\":{\"mode\":\"used\",\"check\":1}"), "protocol" },
        { W_PLAN_IN("1", "clone", W_SRC(W_REF), T_USED, W_OPT ",\"parts\":[{\"from\":1,\"start\":-1,\"length\":5}]"), "protocol" },
        { W_PLAN_IN("1", "clone", W_SRC(W_REF), T_USED, W_OPT ",\"volumes\":[{\"number\":1,\"path\":\"\\\\\\\\.\\\\PhysicalDrive0\"}]"), "protocol" },
        { W_PLAN_IN("1", "restore", W_SRC(W_REF), T_USED, W_OPT), "protocol" },
        { W_PLAN_IN("1", "restore", "{\"image\":{\"path\":\"\\\\\\\\.\\\\PhysicalDrive0\"}}", T_USED, W_OPT), "protocol" },
        { W_PLAN_IN("1", "restore", "{\"image\":{\"path\":\"a.vhdx\"}}", T_USED, W_OPT), "protocol" },
        { W_PLAN_IN("1", "clone", "{\"image\":{\"path\":\"C:\\\\a.vhdx\"}}", T_USED, W_OPT), "protocol" },
        { W_PLAN_IN("1", "table_write", "{\"table\":\"C:\\\\Windows\\\\win.ini\"}", T_USED, W_OPT), "format" },
        { W_PLAN_IN("1", "table_write", W_SRC(W_REF), T_USED, W_OPT), "protocol" },
    };
    for (int i = 0; i < (int)(sizeof no / sizeof *no); i++) {
        char want[40];
        snprintf(want, sizeof want, "\"code\":\"%s\"", no[i].code);
        CHECK(has(ask(no[i].line, 1), want));
    }
    CHECK(!text_file(L"writer.log")[0]);              /* the program did not even start */
    CHECK(has(ask(W_PLAN_IN("2", "restore", "{\"image\":{\"path\":\"C:\\\\a b.vhdx\",\"password\":\"p\\\"w\"}}", T_USED, W_OPT), 2), "\"can_apply\":true"));
    CHECK(has(text_file(L"writer.log"), "\"source\":{\"image\":{\"path\":\"C:\\\\a b.vhdx\",\"password\":\"p\\\"w\"}},\"targets\":[{\"path\":"));
    CHECK(has(ask(W_PLAN_IN("3", "clone", W_SRC(W_REF), T_USED, W_OPT ",\"volumes\":[{\"number\":1,\"path\":\"\\\\\\\\?\\\\GLOBALROOT\\\\Device\\\\HarddiskVolumeShadowCopy12\"}],\"parts\":[{\"from\":1,\"start\":1048576,\"length\":0}],\"grow\":1"), 3), "\"can_apply\":true"));
    CHECK(has(text_file(L"writer.log"), "\"volumes\":[{\"number\":1,\"path\":\"\\\\\\\\?\\\\GLOBALROOT\\\\Device\\\\HarddiskVolumeShadowCopy12\"}]},\"targets\"") &&
          has(text_file(L"writer.log"), ",\"parts\":[{\"from\":1,\"start\":1048576,\"length\":0}],\"grow\":1,\"options\""));

    /* the program sees another disk, has a failed check, gives no plan, or ends early */
    put(L"identify-908.txt", SEEN("SN3", "8589934592", G_USED));
    CHECK(has(ask(W_PLAN("4"), 4), "\"code\":\"identity\""));
    put(L"identify-908.txt", SEEN("SN2", "8589934592", G_DISK));
    CHECK(has(ask(W_PLAN("5"), 5), "\"code\":\"identity\""));
    writer_files();
    put(L"write_plan.txt", W_READY("true", "{\"id\":\"fit\",\"status\":\"fail\",\"detail\":\"x\"}"));
    CHECK(has(ask(W_PLAN("6"), 6), "\"can_apply\":false") && has(ask(W_APPLY("7", "3"), 7), "\"code\":\"check\""));
    put(L"write_plan.txt", "{\"event\":\"plan\",\"plan\":\"\",\"can_apply\":true,\"checks\":[]}\n");
    CHECK(has(ask(W_PLAN("8"), 8), "\"code\":\"engine\""));
    put(L"write_plan.txt", "@exit 4\n");
    CHECK(has(ask(W_PLAN("9"), 9), "\"code\":\"engine\""));
    put(L"write_plan.txt", "{\"event\":\"error\",\"code\":\"changed\",\"message\":\"no\"}\n@exit 1\n");
    CHECK(has(ask(W_PLAN("114"), 114), "\"code\":\"changed\""));
    put(L"write_plan.txt", "{\"event\":\"error\",\"code\":\"unsupported\",\"message\":\"no\"}\n@exit 1\n");
    CHECK(has(ask(W_PLAN("10"), 10), "\"code\":\"unsupported\""));
    writer_files();
    put(L"write_apply.txt", "{\"event\":\"progress\",\"done\":1,\"total\":4}\n@exit 9\n");
    CHECK(has(ask(W_PLAN("11"), 11), "\"write\":4,") && has(ask(W_APPLY("12", "4"), 12), "\"progress\"") && has(next(12), "\"code\":\"engine\""));
    /* another disk between the plan and the apply; the running Windows; an interrupted job */
    remove_file(L"writer.log");
    CHECK(has(ask(W_PLAN("13"), 13), "\"write\":5,"));
    put(L"disks.json", "{\"disks\":[" F_GPT("SN1", "false") "," F_GPT("SN2", "false") "]}");
    CHECK(has(ask(W_APPLY("14", "5"), 14), "\"code\":\"identity\"") && !strstr(text_file(L"writer.log"), "\"do\":\"apply\""));
    put(L"disks.json", "{\"disks\":[" F_GPT("SN1", "true") "," F_USED "]}");
    CHECK(has(ask(W_PLAN("15"), 15), "\"can_apply\":true"));                                              /* as the source it is in order */
    CHECK(has(ask(W_PLAN_IN("16", "clone", W_SRC(T_USED), W_SYS, W_OPT), 16), "\"code\":\"check\""));
    /* a comparison only reads, so the disk of the running Windows can be the target */
    CHECK(has(ask(W_PLAN_IN("18", "compare", W_SRC(T_USED), W_SYS, W_OPT), 18), "\"can_apply\":true"));
    put(L"partmove.journal", JOURNAL_TEXT("908", G_USED));
    CHECK(has(ask(W_PLAN("17"), 17), "\"code\":\"busy\""));
    remove_file(L"partmove.journal");
    end();
}

/* Nothing here is attached: each request has a fault, or a file that is no virtual disk. */
TEST(session_vdisk) {
    static char line[2000], path[1400];
    if (!begin()) return;
    static const char *const no[] = { "{}", "{\"path\":\"\",\"attach\":true}", "{\"path\":\"C:\\\\a.vhdx\"}", "{\"path\":\"C:\\\\a.vhdx\",\"attach\":1}" };
    for (int i = 0; i < 4; i++) {
        snprintf(line, sizeof line, "{\"v\":1,\"id\":%d,\"req\":\"read\",\"op\":\"vdisk_attach\",\"args\":%s}", i + 1, no[i]);
        CHECK(has(ask(line, i + 1), "\"code\":\"protocol\""));
    }
    static const char *const bad[] = { "\\\\\\\\.\\\\PhysicalDrive900.vhdx", "\\\\\\\\?\\\\C:\\\\a.vhdx", "a.vhdx", "C:\\\\Windows", "C:\\\\there is no such file.vhdx", "C:\\\\Windows\\\\win.ini" };
    for (int i = 0; i < 6; i++) {
        snprintf(line, sizeof line, "{\"v\":1,\"id\":%d,\"req\":\"read\",\"op\":\"vdisk_attach\",\"args\":{\"path\":\"%s\",\"attach\":%s}}", 10 + i, bad[i], i & 1 ? "false" : "true");
        CHECK(has(ask(line, 10 + i), "\"code\":\"format\""));
    }
    put(L"x.vhdx", "this is no virtual disk");
    wchar_t w[MAX_PATH * 2];
    char u[1200] = "";
    fx_path(w, L"x.vhdx");
    WideCharToMultiByte(CP_UTF8, 0, w, -1, u, sizeof u, NULL, NULL);
    size_t n = 0;
    for (const char *c = u; *c && n < sizeof path - 3; c++) { if (*c == '\\') path[n++] = '\\'; path[n++] = *c; }
    path[n] = 0;
    snprintf(line, sizeof line, "{\"v\":1,\"id\":20,\"req\":\"read\",\"op\":\"vdisk_attach\",\"args\":{\"path\":\"%s\",\"attach\":true}}", path);
    CHECK(has(ask(line, 20), "\"event\":\"error\",\"id\":20,"));
    printf("     %s\n", got);
    CHECK(has(ask("{\"v\":1,\"id\":21,\"req\":\"status\"}", 21), "\"event\":\"status\""));
    end();
}

TEST(session_rules) {
    if (!begin()) return;
    put(L"disks.json", "{\"disks\":[" F_GPT("SN1", "true") "," F_USED "]}");
    static const char *const no[] = {
        FORMAT("1"), REQ("1", "delete", DISK, "," PART1 ",\"args\":{}"), REQ("1", "setup", DISK, ",\"args\":{\"style\":\"gpt\",\"fs\":\"NTFS\",\"label\":\"\"}"),
        REQ("1", "letter", DISK, "," PART1 ",\"args\":{\"letter\":\"K\"}"), REQ("1", "resize", DISK, "," PART1 ",\"args\":{}"),
        REQ("1", "create", DISK, ",\"args\":{\"offset\":3221225472,\"size\":104857600,\"fs\":\"NTFS\",\"label\":\"\",\"letter\":\"auto\"}"),
        REQ("1", "clone", "\"disk\":" T_USED, ",\"args\":{\"target\":{\"number\":907,\"serial\":\"SN1\",\"model\":\"Test Disk\",\"size\":4294967296,\"guid\":\"" G_DISK "\",\"style\":\"gpt\"},\"grow\":false}") };
    for (int i = 0; i < 7; i++) CHECK(has(ask(no[i], 1), "\"event\":\"error\",\"id\":1,\"code\":\"check\""));
    CHECK(!text_file(L"calls.log")[0]);              /* the engine did not even start */
    /* a name is permitted there, and an allocate gets its switch */
    CHECK(has(ask(REQ("2", "label", DISK, "," PART1 ",\"args\":{\"label\":\"Win\"}"), 2), "\"can_apply\":true"));
    put(L"plan.txt", "{\"event\":\"plan\",\"from\":2,\"to\":1,\"size\":1048576,\"steps\":[],\"checks\":[],\"target\":" E_SAME "}\n{\"event\":\"dry_run\"}\n");
    CHECK(has(ask(REQ("3", "allocate", DISK, "," PART1 ",\"args\":{\"from\":2,\"from_start\":2147483648,\"size\":1048576}"), 3), "\"can_apply\":true") && has(text_file(L"calls.log"), "[--allow-system-disk]"));

    fresh();
    /* values that the shared model refuses, unknown lines, and requests in the wrong order */
    CHECK(has(ask(REQ("4", "create", DISK, ",\"args\":{\"offset\":1048576,\"size\":104857600,\"fs\":\"NTFS\",\"label\":\"\",\"letter\":\"auto\"}"), 4), "\"code\":\"check\""));
    CHECK(has(ask(REQ("5", "format", DISK, "," PART ",\"args\":{\"fs\":\"NTFS\",\"label\":\"\",\"full\":false}"), 5), "\"code\":\"identity\""));
    CHECK(has(ask("hello", 0), "\"code\":\"protocol\""));
    CHECK(has(ask("{\"v\":1,\"id\":6,\"req\":\"apply\",\"plan\":2}", 6), "\"code\":\"protocol\""));      /* taken away by the plans that failed */
    CHECK(has(ask("{\"v\":1,\"id\":7,\"req\":\"status\"}", 7), "{\"event\":\"status\",\"id\":7,\"job\":null}"));
    CHECK(has(ask("{\"v\":1,\"id\":8,\"req\":\"health\"," DISK "}", 8), "\"event\":\"health\",\"id\":8,\"level\":\"good\""));
    /* the engine refuses, ends early, or makes a plan for another disk */
    put(L"plan.txt", E_FORMAT(E_SAME) "\n{\"event\":\"error\",\"message\":\"no way\"}\n@exit 1\n");
    CHECK(has(ask(FORMAT("9"), 9), "\"can_apply\":false") && has(got, "{\"id\":\"engine\",\"status\":\"fail\",\"detail\":\"no way\""));
    CHECK(has(ask("{\"v\":1,\"id\":10,\"req\":\"apply\",\"plan\":3}", 10), "\"code\":\"check\""));
    put(L"plan.txt", E_FORMAT(E_SAME) "\n@exit 5\n");
    CHECK(has(ask(FORMAT("11"), 11), "\"can_apply\":false"));
    put(L"plan.txt", "@exit 5\n");
    CHECK(has(ask(FORMAT("12"), 12), "\"code\":\"engine\""));
    put(L"plan.txt", E_FORMAT(E_TARGET("SN7", "4294967296", "1048576")) "\n{\"event\":\"dry_run\"}\n");
    CHECK(has(ask(FORMAT("13"), 13), "\"code\":\"identity\""));
    CHECK(!strstr(text_file(L"calls.log"), "--apply"));
    end();
}

TEST(session_native) {
    if (!begin()) return;
    CHECK(has(ask(REQ("1", "setup", D_BLANK, ",\"args\":{\"style\":\"gpt\",\"fs\":\"exFAT\",\"label\":\"Stick\"}"), 1), "\"loses_data\":true,\"can_apply\":true") && has(got, "\"kind\":\"erase\""));
    CHECK(has(ask("{\"v\":1,\"id\":2,\"req\":\"apply\",\"plan\":1}", 2), "\"event\":\"done\""));
    CHECK(has(text_file(L"disks.json.log"), "erase 909 gpt\nsetup 909 exFAT Stick\n"));
    CHECK(has(ask(REQ("3", "label", DISK, "," PART1 ",\"args\":{\"label\":\"Name\"}"), 3), "\"loses_data\":false,\"can_apply\":true"));
    CHECK(has(ask("{\"v\":1,\"id\":4,\"req\":\"apply\",\"plan\":2}", 4), "\"event\":\"done\"") && has(text_file(L"disks.json.log"), "label 907 1 Name\n"));
    CHECK(has(ask(REQ("5", "letter", DISK, "," PART1 ",\"args\":{\"letter\":\"C\"}"), 5), "\"can_apply\":false") && has(got, "\"id\":\"letter\",\"status\":\"fail\""));
    CHECK(has(ask(REQ("6", "letter", DISK, "," PART1 ",\"args\":{\"letter\":null}"), 6), "\"can_apply\":true"));
    CHECK(has(ask("{\"v\":1,\"id\":7,\"req\":\"apply\",\"plan\":4}", 7), "\"event\":\"done\"") && has(text_file(L"disks.json.log"), "letter 907 1 none\n"));
    /* MBR: all through this process */
    CHECK(has(ask(REQ("8", "format", D_MBR, "," P_MBR ",\"args\":{\"fs\":\"FAT32\",\"label\":\"OLD\",\"full\":false}"), 8), "\"can_apply\":true"));
    CHECK(has(ask("{\"v\":1,\"id\":9,\"req\":\"apply\",\"plan\":5}", 9), "\"event\":\"progress\"") && has(next(9), "\"event\":\"done\""));
    CHECK(has(ask(REQ("10", "create", D_MBR, ",\"args\":{\"offset\":2147483648,\"size\":104857600,\"fs\":\"NTFS\",\"label\":\"B\",\"letter\":\"none\"}"), 10), "\"can_apply\":true"));
    CHECK(has(ask("{\"v\":1,\"id\":11,\"req\":\"apply\",\"plan\":6}", 11), "\"event\":\"done\""));
    CHECK(has(ask(REQ("12", "resize", D_MBR, "," P_MBR ",\"args\":{}"), 12), "\"can_apply\":false") && has(got, "\"min\":536870912,\"max\":2147483648}"));
    CHECK(has(ask(REQ("13", "resize", D_MBR, "," P_MBR ",\"args\":{\"size\":209715200}"), 13), "\"can_apply\":false"));
    CHECK(has(ask(REQ("14", "resize", D_MBR, "," P_MBR ",\"args\":{\"size\":629145600}"), 14), "\"can_apply\":true"));
    CHECK(has(ask("{\"v\":1,\"id\":15,\"req\":\"apply\",\"plan\":9}", 15), "\"event\":\"done\""));
    CHECK(has(ask(REQ("16", "delete", D_MBR, "," P_MBR ",\"args\":{}"), 16), "\"loses_data\":true,\"can_apply\":true"));
    CHECK(has(ask("{\"v\":1,\"id\":17,\"req\":\"apply\",\"plan\":10}", 17), "\"event\":\"done\""));
    const char *l = text_file(L"disks.json.log");
    CHECK(has(l, "format 910 1 FAT32 OLD\ncreate 910 2147483648 104857600 NTFS B none\nresize 910 1 629145600\ndelete 910 1\n"));
    CHECK(has(ask(REQ("18", "backup", D_MBR, "," P_MBR ",\"args\":{\"file\":\"D:\\\\x.pmimg\"}"), 18), "\"code\":\"unsupported\""));
    CHECK(!text_file(L"calls.log")[0]);
    end();
}

TEST(session_clone) {
    if (!begin()) return;
#define E_USED "{\"number\":908,\"serial\":\"SN2\",\"size\":8589934592,\"disk_guid\":\"99999999-2222-3333-4444-555555555555\",\"parts\":[{\"number\":1,\"start\":1048576,\"length\":1073741824," \
               "\"id\":\"aaaaaaaa-0000-0000-0000-000000000009\"}]}"
    put(L"plan.txt", "{\"event\":\"plan\",\"source\":" E_SAME ",\"target\":" E_USED ",\"partitions\":[{\"index\":1,\"length\":1073741824,\"offset\":1048576,\"target_offset\":1048576}]}\n{\"event\":\"dry_run\"}\n");
    put(L"apply.txt", "{\"event\":\"progress\",\"partition\":1,\"done\":1,\"total\":2,\"overall_done\":3,\"overall_total\":4,\"rate\":5}\n@wait\n{\"event\":\"stopped\",\"resumable\":false}\n@exit 98\n");
    CHECK(has(ask(REQ("1", "clone", DISK, ",\"args\":{\"target\":" T_USED ",\"grow\":false}"), 1), "\"loses_data\":true,\"can_apply\":true") &&
          has(got, "\"id\":\"target\",\"status\":\"warn\"") && has(got, "\"kind\":\"copy\""));
    CHECK(has(text_file(L"calls.log"), "ssdclone.exe [clone] [907] [908] [--plan-used-target] [--json]\n") && !text_file(L"disks.json.log")[0]);
    CHECK(has(ask("{\"v\":1,\"id\":2,\"req\":\"apply\",\"plan\":1}", 2), "\"done\":3,\"total\":4,\"rate\":5}"));
    CHECK(has(text_file(L"disks.json.log"), "erase 908 gpt\n"));
    /* while it works: other requests are busy, and the status has it */
    CHECK(has(ask(FORMAT("3"), 3), "\"code\":\"busy\"") && has(ask("{\"v\":1,\"id\":4,\"req\":\"status\"}", 4), "\"job\":{\"op\":\"clone\",\"disk\":907,"));
    CHECK(plat_disks_send(s, "{\"v\":1,\"id\":999,\"req\":\"stop\"}"));       /* the id of another job: no effect */
    CHECK(has(ask("{\"v\":1,\"id\":5,\"req\":\"status\"}", 5), "\"op\":\"clone\""));
    CHECK(has(ask("{\"v\":1,\"id\":2,\"req\":\"stop\"}", 2), "{\"event\":\"stopped\",\"id\":2,\"resumable\":false}"));
    CHECK(has(text_file(L"calls.log"), "[--expect-device] [v2:8589934592:534e32:") && has(text_file(L"calls.log"), "[--expect-source] [" EXPECT "]"));
    /* the next request works at once */
    put(L"plan.txt", E_FORMAT(E_SAME) "\n{\"event\":\"dry_run\"}\n");
    CHECK(has(ask(FORMAT("6"), 6), "\"can_apply\":true"));
    end();
}


TEST(session_resume) {
    if (!begin()) return;
    CHECK(has(ask(REQ("1", "resume", DISK, ",\"args\":{}"), 1), "\"code\":\"check\""));               /* no journal */
    put(L"partmove.journal", JOURNAL_TEXT("5", G_DISK));                                            /* the disk was number 5 */
    CHECK(has(ask(FORMAT("2"), 2), "\"code\":\"busy\""));
    CHECK(has(ask("{\"v\":1,\"id\":3,\"req\":\"status\"}", 3), "\"job\":{\"op\":\"allocate\",\"disk\":5,\"part\":null,\"done\":1,\"total\":2,\"error\":\"interrupted\"}"));
    CHECK(!strncmp(text_file(L"partmove.journal"), "kind=alloc\ndisk=5\n", 18));                     /* no change until the resume */
    put(L"plan.txt", "{\"event\":\"plan\",\"disk\":907,\"from\":2,\"to\":1,\"size\":1048576,\"steps\":[{\"n\":1,\"kind\":\"shrink\",\"partition\":2,\"from_length\":2,\"new_length\":1}],"
                     "\"checks\":[],\"target\":" E_SAME ",\"apply\":false,\"resume\":true,\"done_steps\":1}\n{\"event\":\"dry_run\"}\n");
    put(L"apply.txt", "@delete-journal\n{\"event\":\"done\",\"seconds\":4}\n");
    CHECK(has(ask(REQ("4", "resume", DISK, ",\"args\":{}"), 4), "\"op\":\"resume\",\"loses_data\":false,\"can_apply\":true"));
    CHECK(!strcmp(text_file(L"partmove.journal"), JOURNAL_TEXT("907", G_DISK)));
    CHECK(has(ask("{\"v\":1,\"id\":5,\"req\":\"apply\",\"plan\":1}", 5), "\"code\":\"protocol\""));     /* it needs the word resume */
    CHECK(has(ask(REQ("6", "resume", DISK, ",\"args\":{}"), 6), "\"plan\":2"));
    CHECK(has(ask("{\"v\":1,\"id\":7,\"req\":\"resume\",\"plan\":2}", 7), "{\"event\":\"done\",\"id\":7,\"seconds\":4}"));
    CHECK(has(ask(FORMAT("8"), 8), "\"can_apply\":false"));                                          /* the engine planned something else */
    /* a journal of another disk stops a second allocate, but not a format */
    put(L"partmove.journal", JOURNAL_TEXT("5", "77777777-2222-3333-4444-555555555555"));
    CHECK(has(ask(REQ("9", "allocate", DISK, "," PART1 ",\"args\":{\"from\":2,\"from_start\":2147483648,\"size\":1048576}"), 9), "\"code\":\"busy\""));
    CHECK(has(ask(REQ("10", "resume", DISK, ",\"args\":{}"), 10), "\"code\":\"identity\""));
    put(L"plan.txt", E_FORMAT(E_SAME) "\n{\"event\":\"dry_run\"}\n");
    CHECK(has(ask(FORMAT("11"), 11), "\"can_apply\":true"));
    put(L"partmove.journal", "rubbish");
    CHECK(has(ask(FORMAT("12"), 12), "\"code\":\"busy\"") && has(ask("{\"v\":1,\"id\":13,\"req\":\"status\"}", 13), "unreadable"));
    end();
}

/* A backup never replaces a file, also not one that came after the plan. */
TEST(session_backup) {
    if (!begin()) return;
    char line[2000], file[MAX_PATH * 4], *o = file;
    for (const wchar_t *p = dir; *p; p++) { if (*p == L'\\') *o++ = '\\'; *o++ = (char)*p; }
    strcpy(o, "\\\\b.pmimg");
    put(L"plan.txt", "{\"event\":\"plan\",\"op\":\"backup\",\"partition\":1,\"part_id\":\"" G_PART1 "\",\"start\":1048576,\"length\":1073741824,\"checks\":[],\"source\":" E_SAME "}\n{\"event\":\"dry_run\"}\n");
    snprintf(line, sizeof line, REQ("%d", "backup", DISK, "," PART1 ",\"args\":{\"file\":\"%s\"}"), 1, file);
    CHECK(has(ask(line, 1), "\"loses_data\":false,\"can_apply\":true"));
    put(L"b.pmimg", "mine");
    CHECK(has(ask("{\"v\":1,\"id\":2,\"req\":\"apply\",\"plan\":1}", 2), "\"code\":\"check\""));
    snprintf(line, sizeof line, REQ("%d", "backup", DISK, "," PART1 ",\"args\":{\"file\":\"%s\"}"), 3, file);
    CHECK(has(ask(line, 3), "\"can_apply\":false") && has(got, "\"id\":\"file\""));
    CHECK(!strstr(text_file(L"calls.log"), "--apply") && !strcmp(text_file(L"b.pmimg"), "mine"));
    end();
}

/* The end of the session: a dry run dies, a job gets its stop and is not killed. */
TEST(session_ends) {
    if (!begin()) return;
    put(L"plan.txt", "@sleep 60000\n");
    CHECK(plat_disks_send(s, FORMAT("1")));
    plat_sleep(500);
    uint64_t t = plat_ticks_ms();
    put(L"plan2.txt", "");
    CHECK(has(ask("{\"v\":1,\"id\":2,\"req\":\"status\"}", 2), "\"job\":null"));                      /* a status has no wait */
    /* a newer plan ends the dry run of the older one */
    put(L"plan.txt", E_FORMAT(E_SAME) "\n{\"event\":\"dry_run\"}\n");
    CHECK(has(ask(FORMAT("3"), 3), "\"can_apply\":true") && plat_ticks_ms() - t < 15000);
    put(L"apply.txt", "{\"event\":\"progress\",\"phase\":\"copy\",\"done\":1,\"total\":9}\n@wait\n@sleep 700\n@delete-journal\n{\"event\":\"stopped\",\"resumable\":true}\n@exit 98\n");
    put(L"plan.txt", "{\"event\":\"plan\",\"from\":2,\"to\":1,\"size\":1048576,\"steps\":[],\"checks\":[],\"target\":" E_SAME "}\n{\"event\":\"dry_run\"}\n");
    CHECK(has(ask(REQ("4", "allocate", DISK, "," PART1 ",\"args\":{\"from\":2,\"from_start\":2147483648,\"size\":1048576}"), 4), "\"plan\":2"));
    CHECK(has(ask("{\"v\":1,\"id\":5,\"req\":\"apply\",\"plan\":2}", 5), "\"event\":\"progress\""));
    put(L"partmove.journal", "x");                   /* the stub deletes it in the last step before its end */
    /* a second session: the job of the first one has the lock */
    PlatDiskSession *first = s;
    uint32_t err = 0;
    s = plat_disks_session(NULL, &err);
    CHECK(s != NULL);
    if (s) {
        remove_file(L"partmove.journal");
        next(0);
        CHECK(has(ask(REQ("6", "label", DISK, "," PART1 ",\"args\":{\"label\":\"N\"}"), 6), "\"plan\":1"));
        CHECK(has(ask("{\"v\":1,\"id\":7,\"req\":\"apply\",\"plan\":1}", 7), "\"code\":\"busy\""));
        put(L"partmove.journal", "x");
    }
    end();
    plat_disks_close(first);                         /* as when Conqueror goes away in the middle of a job */
    bool gone = false;
    for (int i = 0; i < 100 && !gone; i++) { plat_sleep(100); gone = !text_file(L"partmove.journal")[0]; }
    CHECK(gone);
}

/* The job client of the Disks view with the real helper: both sides of the protocol. */
TEST(client_and_helper) {
    fresh();
    DiskPartInfo parts[2] = { { .number = 1, .start = MIB, .length = GIB, .kind = DISK_PART_DATA, .guid = G_PART1, .fs = "NTFS", .mount = "E:" },
                              { .number = 2, .start = 2 * GIB, .length = GIB, .kind = DISK_PART_DATA, .guid = G_PART2, .fs = "NTFS" } };
    DiskInfo d = { .number = 907, .path = "\\\\.\\PhysicalDrive907", .model = "Test Disk", .serial = "SN1", .guid = G_DISK, .size = 4 * GIB, .sector = 512,
                   .bus = DISK_BUS_USB, .style = DISK_GPT, .usable_start = 17408, .usable_end = 4 * GIB - 17408, .parts = parts, .n_parts = 2 };
    DisksJob *j = disks_job_new(NULL);
    DiskRequest r = { .op = DISK_OP_FORMAT, .disk = &d, .part = &parts[0], .fs = "NTFS", .label = "New" };
#define UNTIL(cond) do { for (int i_ = 0; i_ < 200; i_++) { disk_view_free(&v); disks_job_view(j, &v); if ((cond) || v.state == DISK_JOB_FAILED) break; plat_sleep(50); } } while (0)
    DiskJobView v = { 0 };
    CHECK(disks_job_plan(j, &r, NULL));
    UNTIL(v.state == DISK_JOB_PLANNED);
    CHECK(v.state == DISK_JOB_PLANNED && v.can_apply && v.loses_data && v.n_checks == 2 && v.n_steps == 1);
    CHECK(disks_job_apply(j));
    UNTIL(v.state == DISK_JOB_DONE);
    CHECK(v.state == DISK_JOB_DONE);
    if (v.state == DISK_JOB_FAILED) printf("  %s: %s\n", v.code, v.message ? v.message : "");
    r = (DiskRequest) { .op = DISK_OP_LABEL, .disk = &d, .part = &parts[1], .label = "Zwei" };
    CHECK(disks_job_plan(j, &r, NULL));
    UNTIL(v.state == DISK_JOB_PLANNED);
    CHECK(v.state == DISK_JOB_PLANNED && disks_job_apply(j));
    UNTIL(v.state == DISK_JOB_DONE);
    CHECK(v.state == DISK_JOB_DONE && strstr(text_file(L"disks.json.log"), "label 907 2 Zwei"));
    put(L"plan.txt", "{\"event\":\"plan\",\"from\":2,\"to\":1,\"size\":1048576,\"steps\":[],\"checks\":[],\"target\":" E_SAME "}\n{\"event\":\"dry_run\"}\n");
    put(L"apply.txt", "{\"event\":\"progress\",\"phase\":\"copy\",\"done\":1,\"total\":9}\n@wait\n{\"event\":\"stopped\",\"resumable\":true}\n@exit 98\n");
    r = (DiskRequest) { .op = DISK_OP_ALLOCATE, .disk = &d, .part = &parts[0], .from = 2, .size = MIB };
    CHECK(disks_job_plan(j, &r, NULL));
    UNTIL(v.state == DISK_JOB_PLANNED);
    CHECK(disks_job_apply(j));
    UNTIL(v.total == 9);
    CHECK(disks_job_busy(j) && disks_job_stop(j));
    UNTIL(v.state == DISK_JOB_STOPPED);
    CHECK(v.state == DISK_JOB_STOPPED && v.resumable);
    DiskHealth h = { 0 };
    CHECK(disks_job_health(j, &d, NULL));
    bool have = false;
    for (int i = 0; i < 200 && !have; i++) { have = disks_job_health_result(j, &h); plat_sleep(20); }
    CHECK(have && h.level == DISK_HEALTH_GOOD && h.celsius == 30);
    disk_view_free(&v);
    disks_job_free(j, 10000);
}

static bool sha256(const wchar_t *path, uint8_t out[32]) {
    static uint8_t b[1 << 20];
    FILE *f = _wfopen(path, L"rb");
    size_t n = f ? fread(b, 1, sizeof b, f) : 0;
    if (f) fclose(f);
    PlatHash *h = plat_hash_new(PLAT_HASH_SHA256);
    bool ok = n && n < sizeof b && h && plat_hash_add(h, b, n) && plat_hash_finish(h, out, 32) == 32;
    plat_hash_free(h);
    return ok;
}

/* The helper of the tests accepts the stub in the place of the two engines. */
static bool hash_variable(const wchar_t *path) {
    uint8_t h[32];
    wchar_t hex[65];
    if (!sha256(path, h)) return false;
    for (int i = 0; i < 32; i++) swprintf(hex + 2 * i, 3, L"%02x", h[i]);
    return SetEnvironmentVariableW(L"CONQUEROR_DISKS_HASH", hex) != 0;
}

/* Only the file with the hash of the build starts, and nobody can change it while it is open. */
TEST(engine_file) {
    wchar_t bin[MAX_PATH], from[MAX_PATH * 2], exe[MAX_PATH * 3], other[MAX_PATH * 3], run[1200];
    uint8_t want[32];
    GetModuleFileNameW(NULL, bin, MAX_PATH);
    wcsrchr(bin, L'\\')[0] = 0;
    swprintf(from, MAX_PATH * 2, L"%ls\\disks_engine_stub.exe", bin);
    fx_dir(L"e");
    fx_path(exe, L"e\\partmove.exe");
    fx_path(other, L"e\\other.exe");
    CHECK(CopyFileW(from, exe, FALSE) && sha256(exe, want));
    WdErr e = { 0 };
    HANDLE h = wd_engine_open(exe, want, run, 1200, &e);
    CHECK(h && !e.code && !wcsncmp(run, L"\\\\?\\", 4) && wcsstr(run, L"\\e\\partmove.exe"));
    /* no write, no removal, no rename of the file or of its folder */
    CHECK(CreateFileW(exe, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL) == INVALID_HANDLE_VALUE);
    CHECK(!DeleteFileW(exe) && !MoveFileExW(exe, other, MOVEFILE_REPLACE_EXISTING));
    wchar_t folder[MAX_PATH * 2], moved[MAX_PATH * 2];
    fx_path(folder, L"e");
    fx_path(moved, L"e2");
    CHECK(!MoveFileW(folder, moved));
    /* a program starts while the handle is open */
    STARTUPINFOW si = { sizeof si };
    PROCESS_INFORMATION pi;
    bool started = CreateProcessW(run, NULL, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi) != 0;
    CHECK(started);
    if (started) { WaitForSingleObject(pi.hProcess, 20000); CloseHandle(pi.hProcess); CloseHandle(pi.hThread); }
    if (h) CloseHandle(h);
    /* one more byte at the end */
    FILE *f = _wfopen(exe, L"ab");
    CHECK(f && fputc('x', f) != EOF);
    if (f) fclose(f);
    CHECK(!wd_engine_open(exe, want, run, 1200, &e) && !strcmp(e.code, "engine") && strstr(e.text, "partmove.exe isn't the file"));
    CHECK(DeleteFileW(exe) && !wd_engine_open(exe, want, run, 1200, &e) && strstr(e.text, "can't be opened"));
}

/* What each answer of Windows about a volume means. Only a proof that it is on another disk lets a job continue. */
TEST(volume_places) {
    CHECK(wd_volume_where(0, 0, 0, 0, 0, 3) == WD_VOLUME_PLACED);
    CHECK(wd_volume_where(ERROR_ACCESS_DENIED, 0, 0, 0, 0, 3) == WD_VOLUME_UNKNOWN);
    CHECK(wd_volume_where(ERROR_FILE_NOT_FOUND, 0, 0, 0, 0, 3) == WD_VOLUME_UNKNOWN);
    CHECK(wd_volume_where(0, ERROR_INVALID_FUNCTION, 0, FILE_DEVICE_CD_ROM, 0, 0) == WD_VOLUME_ELSEWHERE);
    CHECK(wd_volume_where(0, ERROR_NOT_READY, 0, FILE_DEVICE_DISK, 4, 3) == WD_VOLUME_ELSEWHERE);
    CHECK(wd_volume_where(0, ERROR_NOT_READY, 0, FILE_DEVICE_DISK, 3, 3) == WD_VOLUME_UNKNOWN);
    CHECK(wd_volume_where(0, ERROR_IO_DEVICE, ERROR_IO_DEVICE, 0, 0, 3) == WD_VOLUME_UNKNOWN);
    CHECK(wd_volume_where(0, ERROR_MORE_DATA, ERROR_INVALID_FUNCTION, 0, 0, 3) == WD_VOLUME_UNKNOWN);
    CHECK(wd_volume_where(0, ERROR_INVALID_FUNCTION, 0, FILE_DEVICE_VIRTUAL_DISK, 9, 3) == WD_VOLUME_UNKNOWN);
    /* a name that the mount manager kept, and its device is gone */
    wchar_t link[64], old[80], win[64];
    swprintf(link, 64, L"Volume{00000000-0000-4000-8000-%012lx}", GetCurrentProcessId());
    swprintf(old, 80, L"\\\\?\\%ls\\", link);
    CHECK(!wd_volume_gone(old));                             /* no link: not sure */
    CHECK(DefineDosDeviceW(DDD_RAW_TARGET_PATH, link, L"\\Device\\HarddiskVolume999983"));
    CHECK(wd_volume_gone(old));
    DefineDosDeviceW(DDD_RAW_TARGET_PATH | DDD_REMOVE_DEFINITION, link, L"\\Device\\HarddiskVolume999983");
    CHECK(GetVolumeNameForVolumeMountPointW(L"C:\\", win, 64) && !wd_volume_gone(win));
    /* the volumes of this PC: this disk does not exist, so there are none on it, or an error says why it is not known */
    WdErr e = { 0 };
    int n = wd_volume_count(0x7ffffff0, &e);
    CHECK(n == 0 || (n == -1 && e.code));
    if (n) printf("  volumes: %s\n", e.text);
}

/* A disk without a serial number: another disk with the same GUID, size and model, or a disk whose place is not known. */
#define F_NOSERIAL(number, extra) "{\"number\":" number ",\"serial\":\"\",\"model\":\"Test Disk\",\"size\":4294967296,\"guid\":\"" G_DISK "\",\"style\":\"gpt\",\"bus\":\"usb\"" \
    extra ",\"parts\":[" F_PARTS "]}"
#define D_NOSERIAL "\"disk\":{\"number\":907,\"serial\":\"\",\"model\":\"Test Disk\",\"size\":4294967296,\"guid\":\"" G_DISK "\",\"style\":\"gpt\"}"
TEST(session_no_serial) {
    if (!begin()) return;
    const char *label = REQ("1", "label", D_NOSERIAL, "," PART1 ",\"args\":{\"label\":\"N\"}");
    put(L"disks.json", "{\"disks\":[" F_NOSERIAL("907", "") "]}");
    CHECK(has(ask(label, 1), "\"can_apply\":true"));
    put(L"disks.json", "{\"disks\":[" F_NOSERIAL("907", "") "," F_NOSERIAL("911", "") "]}");
    CHECK(has(ask(label, 1), "\"code\":\"identity\"") && has(got, "Two disks have the same GUID, size and model"));
    put(L"disks.json", "{\"disks\":[" F_NOSERIAL("907", ",\"place\":\"\"") "]}");           /* the GUID is enough */
    CHECK(has(ask(label, 1), "\"can_apply\":true"));
    /* an MBR disk without a serial number: only its place tells which one it is */
#define F_BARE(place) "{\"disks\":[{\"number\":912,\"serial\":\"\",\"model\":\"Stick\",\"size\":4294967296,\"style\":\"mbr\",\"bus\":\"usb\",\"place\":\"" place "\"," \
        "\"parts\":[{\"number\":1,\"start\":1048576,\"length\":1073741824,\"type\":\"0x07\",\"fs\":\"NTFS\",\"mount\":\"F:\"}]}]}"
    const char *bare = REQ("2", "label", "\"disk\":{\"number\":912,\"serial\":\"\",\"model\":\"Stick\",\"size\":4294967296,\"guid\":null,\"style\":\"mbr\"}",
                           "," P_MBR ",\"args\":{\"label\":\"N\"}");
    put(L"disks.json", F_BARE(""));
    CHECK(has(ask(bare, 2), "\"code\":\"identity\""));
    /* two new sticks of one type: nothing tells them apart */
#define F_NEW(number) "{\"number\":" number ",\"serial\":\"\",\"model\":\"Stick\",\"size\":4294967296,\"style\":\"blank\",\"bus\":\"usb\"}"
    const char *fresh = REQ("3", "setup", "\"disk\":{\"number\":913,\"serial\":\"\",\"model\":\"Stick\",\"size\":4294967296,\"guid\":null,\"style\":\"blank\"}",
                            ",\"args\":{\"style\":\"gpt\",\"fs\":\"NTFS\",\"label\":\"N\"}");
    put(L"disks.json", "{\"disks\":[" F_NEW("913") "]}");
    CHECK(has(ask(fresh, 3), "\"can_apply\":true"));
    put(L"disks.json", "{\"disks\":[" F_NEW("913") "," F_NEW("914") "]}");
    CHECK(has(ask(fresh, 3), "\"code\":\"identity\"") && has(got, "Two disks have the same size and model, and no serial number or GUID."));
    end();
}

/* A stop, or the end of Conqueror, while the apply examines the disk: nothing is written, also no erase before a clone. */
TEST(session_early_stop) {
    static const char *const clone_plan = "{\"event\":\"plan\",\"source\":" E_SAME ",\"target\":" E_USED ",\"partitions\":[]}\n{\"event\":\"dry_run\"}\n";
#define SLOW "{\"delay\":1500,\"disks\":[" F_GPT("SN1", "false") "," F_USED "," F_BLANK "," F_MBR("0x07") "]}"
    for (int i = 0; i < 6; i++) {
        if (!begin()) return;
        put(L"plan.txt", i % 3 == 1 ? clone_plan : E_FORMAT(E_SAME) "\n{\"event\":\"dry_run\"}\n");
        const char *plan = i % 3 == 0 ? FORMAT("1") : i % 3 == 1 ? REQ("1", "clone", DISK, ",\"args\":{\"target\":" T_USED ",\"grow\":false}")
                                                                 : REQ("1", "delete", D_MBR, "," P_MBR ",\"args\":{}");
        CHECK(has(ask(plan, 1), "\"can_apply\":true"));
        put(L"disks.json", SLOW);
        CHECK(plat_disks_send(s, "{\"v\":1,\"id\":2,\"req\":\"apply\",\"plan\":1}"));
        plat_sleep(300);
        if (i < 3) {
            CHECK(has(ask("{\"v\":1,\"id\":2,\"req\":\"stop\"}", 2), "{\"event\":\"stopped\",\"id\":2,\"resumable\":false}"));
            end();
        } else {
            plat_disks_close(s);
            s = NULL;
            plat_sleep(300);
            CHECK(lock_free());
        }
        CHECK(!text_file(L"disks.json.log")[0] && !strstr(text_file(L"calls.log"), "--apply"));
    }
}

/* A changed engine does not start, also when it changes between the plan and the apply. */
TEST(session_changed_engine) {
    if (!begin()) return;
    CHECK(has(ask(FORMAT("1"), 1), "\"can_apply\":true"));
    wchar_t exe[MAX_PATH * 3];
    swprintf(exe, MAX_PATH * 3, L"%ls\\partmove.exe", dir);
    FILE *f = NULL;
    for (int i = 0; i < 50 && !f; i++) { f = _wfopen(exe, L"ab"); if (!f) plat_sleep(50); }      /* the dry run closes its file */
    CHECK(f && fputc('x', f) != EOF);
    if (f) fclose(f);
    CHECK(has(ask("{\"v\":1,\"id\":2,\"req\":\"apply\",\"plan\":1}", 2), "\"code\":\"engine\"") && has(got, "isn't the file"));
    CHECK(has(ask(FORMAT("3"), 3), "\"code\":\"engine\""));
    CHECK(!strstr(text_file(L"calls.log"), "--apply"));
    end();
    f = _wfopen(exe, L"rb+");
    CHECK(f && !fseek(f, -1, SEEK_END) && !_chsize_s(_fileno(f), ftell(f)));
    if (f) fclose(f);
}

/* The helper dies in the middle of a job: the engine still works, so the lock is still there. A resume changes the number in the
 * journal only with the lock. */
TEST(session_dead_helper) {
    if (!begin()) return;
    put(L"apply.txt", "{\"event\":\"progress\",\"phase\":\"copy\",\"done\":1,\"total\":9}\n@wait\n@sleep 2500\n{\"event\":\"progress\",\"phase\":\"copy\",\"done\":2,\"total\":9}\n@exit 98\n");
    put(L"plan.txt", "{\"event\":\"plan\",\"from\":2,\"to\":1,\"size\":1048576,\"steps\":[],\"checks\":[],\"target\":" E_SAME "}\n{\"event\":\"dry_run\"}\n");
    CHECK(has(ask(REQ("1", "allocate", DISK, "," PART1 ",\"args\":{\"from\":2,\"from_start\":2147483648,\"size\":1048576}"), 1), "\"can_apply\":true"));
    CHECK(has(ask("{\"v\":1,\"id\":2,\"req\":\"apply\",\"plan\":1}", 2), "\"event\":\"progress\""));
    CHECK(kill_helper());
    plat_sleep(300);
    HANDLE h = lock_try();
    CHECK(h == INVALID_HANDLE_VALUE && GetLastError() == ERROR_SHARING_VIOLATION);
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    plat_disks_close(s);
    s = NULL;
    /* the resume of a journal with an old number waits for the lock */
    uint32_t err = 0;
    put(L"partmove.journal", JOURNAL_TEXT("5", G_DISK));
    s = plat_disks_session(NULL, &err);
    CHECK(s != NULL);
    if (s) {
        next(0);
        CHECK(has(ask(REQ("3", "resume", DISK, ",\"args\":{}"), 3), "\"code\":\"busy\""));
        CHECK(!strcmp(text_file(L"partmove.journal"), JOURNAL_TEXT("5", G_DISK)));
    }
    CHECK(lock_free());
    end();
}

static bool prepare(void) {
    wchar_t bin[MAX_PATH], from[MAX_PATH * 2], to[MAX_PATH * 3];
    GetModuleFileNameW(NULL, bin, MAX_PATH);
    wcsrchr(bin, L'\\')[0] = 0;
    fx_dir(L"h");
    fx_path(dir, L"h");
    swprintf(from, MAX_PATH * 2, L"%ls\\disks_engine_stub.exe", bin);
    if (!hash_variable(from)) return false;
    static const wchar_t *const files[][2] = { { L"ConquerorAdmin.exe", L"ConquerorAdmin.exe" }, { L"disks_engine_stub.exe", L"partmove.exe" }, { L"disks_engine_stub.exe", L"ssdclone.exe" }, { L"disks_engine_stub.exe", L"ConquerorDiskWrite.exe" } };
    for (int i = 0; i < 4; i++) {
        swprintf(from, MAX_PATH * 2, L"%ls\\%ls", bin, files[i][0]);
        swprintf(to, MAX_PATH * 3, L"%ls\\%ls", dir, files[i][1]);
        if (!CopyFileW(from, to, FALSE)) return false;
    }
    swprintf(to, MAX_PATH * 3, L"%ls\\ConquerorAdmin.exe", dir);
    SetEnvironmentVariableW(L"CONQUEROR_DISKS_PLAIN", L"1");
    SetEnvironmentVariableW(L"CONQUEROR_DISKS_ADMIN", to);
    SetEnvironmentVariableW(L"CONQUEROR_DISKS_DIR", dir);
    swprintf(to, MAX_PATH * 3, L"%ls\\disks.json", dir);
    SetEnvironmentVariableW(L"CONQUEROR_DISKS_FIXTURE", to);
    return true;
}

/* ---- who uses a volume -------------------------------------------------------------------------------------------- */

static HANDLE busy_folder(const wchar_t *path) {
    return CreateFileW(path, FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
}
static DWORD WINAPI wait_for_change(void *h) {
    uint8_t b[1024];
    DWORD n;
    ReadDirectoryChangesW(h, b, sizeof b, FALSE, FILE_NOTIFY_CHANGE_FILE_NAME, &n, NULL, NULL);
    return 0;
}

/* This program again: it holds one file or folder until its standard input ends. A folder of the test is in the place of a volume. */
static int hold(int argc, wchar_t **argv) {
    if (argc != 4) return 2;
    const wchar_t *kind = argv[2], *path = argv[3];
    DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
    HANDLE h = !wcscmp(kind, L"write-folder") ? CreateFileW(path, FILE_ADD_FILE, share, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL)
             : !wcscmp(kind, L"watch-folder") || !wcscmp(kind, L"busy-folder") ? CreateFileW(path, FILE_LIST_DIRECTORY, share, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL)
                                              : CreateFileW(path, GENERIC_READ, share, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return 3;
    if (!wcscmp(kind, L"map")) {                  /* only the view stays */
        HANDLE m = CreateFileMappingW(h, NULL, PAGE_READONLY, 0, 0, NULL);
        if (!m || !MapViewOfFile(m, FILE_MAP_READ, 0, 0, 0)) return 4;
        CloseHandle(m);
        CloseHandle(h);
    }
    if (!wcsncmp(kind, L"busy", 4)) {             /* a synchronous call that waits: the name of this handle does not come */
        for (int i = 0; i < 100; i++) CloseHandle(CreateThread(NULL, 65536, wait_for_change, busy_folder(path), STACK_SIZE_PARAM_IS_A_RESERVATION, NULL));
        Sleep(300);
    }
    putchar('r');
    fflush(stdout);
    getchar();
    return 0;
}

static bool users_while(const wchar_t *kind, const wchar_t *path, const wchar_t *volume, WdUsers *u) {
    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
    HANDLE in_r, in_w, out_r, out_w;
    if (!CreatePipe(&in_r, &in_w, &sa, 0) || !CreatePipe(&out_r, &out_w, &sa, 0)) return false;
    SetHandleInformation(in_w, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);
    wchar_t exe[MAX_PATH], cmd[2000];
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    swprintf(cmd, 2000, L"\"%ls\" --hold %ls \"%ls\"", exe, kind, path);
    STARTUPINFOW si = { .cb = sizeof si, .dwFlags = STARTF_USESTDHANDLES, .hStdInput = in_r, .hStdOutput = out_w, .hStdError = out_w };
    PROCESS_INFORMATION pi;
    bool ok = CreateProcessW(exe, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi) != 0;
    CloseHandle(in_r);
    CloseHandle(out_w);
    char c = 0;
    DWORD n = 0;
    if (ok) {
        ok = ReadFile(out_r, &c, 1, &n, NULL) && n == 1 && c == 'r' && wd_volume_users(volume, u);
        CloseHandle(in_w);
        WaitForSingleObject(pi.hProcess, 10000);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    } else CloseHandle(in_w);
    CloseHandle(out_r);
    return ok;
}

TEST(volume_users) {
    wchar_t folder[MAX_PATH * 2], file[MAX_PATH * 3], near_file[MAX_PATH * 3], volume[MAX_PATH * 2];
    fx_dir(L"vol");
    fx_dir(L"vol2");
    fx_path(folder, L"vol");
    fx_path(file, L"vol\\a.bin");
    fx_path(near_file, L"vol2\\a.bin");
    HANDLE h = CreateFileW(file, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    DWORD n = 0;
    CHECK(h != INVALID_HANDLE_VALUE && WriteFile(h, "0123456789", 10, &n, NULL));
    CloseHandle(h);
    CHECK(CopyFileW(file, near_file, FALSE));
    h = CreateFileW(folder, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    n = GetFinalPathNameByHandleW(h, volume, MAX_PATH * 2, VOLUME_NAME_NT);
    CloseHandle(h);
    CHECK(n && n < MAX_PATH * 2);
    WdUsers u;
    uint64_t t0 = GetTickCount64();
    CHECK(wd_volume_users(volume, &u) && !u.files && !u.watchers && !u.who[0]);
    printf("  all handles and mapped files: %llu ms\n", (unsigned long long)(GetTickCount64() - t0));
    CHECK(users_while(L"read", file, volume, &u) && u.files == 1 && !strcmp(u.who, "test_disks_admin.exe"));
    CHECK(users_while(L"map", file, volume, &u) && u.files == 1 && !strcmp(u.who, "test_disks_admin.exe"));
    CHECK(users_while(L"watch-folder", folder, volume, &u) && !u.files && u.watchers == 1 && !u.who[0]);
    CHECK(users_while(L"write-folder", folder, volume, &u) && u.files == 1);
    /* services wait for changes of 100 folders: the answer comes as fast as before, and it is complete */
    t0 = GetTickCount64();
    CHECK(users_while(L"busy-folder", folder, volume, &u) && !u.files && u.watchers == 101);
    CHECK(GetTickCount64() - t0 < 15000);
    printf("  with 100 busy folders: %llu ms\n", (unsigned long long)(GetTickCount64() - t0));
    CHECK(users_while(L"read", near_file, volume, &u) && !u.files && !u.watchers);     /* a longer name is another volume */
    CHECK(!wd_volume_users(L"", &u));
    CHECK(!wd_volume_number(L"\\\\?\\Volume{00000000-0000-0000-0000-000000000000}\\"));
    WdErr e = { 0 };
    CHECK(!wd_release_volume(1000000, 907, &e) && !strcmp(e.code, "locked"));          /* no such volume: nothing happens */
}

/* The standard output of a program that ends by itself. */
static bool output_of(const wchar_t *exe, wchar_t *cmd, char *out, DWORD cap) {
    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
    HANDLE r, w;
    if (!CreatePipe(&r, &w, &sa, 0)) return false;
    SetHandleInformation(r, HANDLE_FLAG_INHERIT, 0);
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, NULL);
    STARTUPINFOW si = { .cb = sizeof si, .dwFlags = STARTF_USESTDHANDLES, .hStdInput = nul, .hStdOutput = w, .hStdError = nul };
    PROCESS_INFORMATION pi;
    bool ok = CreateProcessW(exe, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi) != 0;
    CloseHandle(w);
    CloseHandle(nul);
    DWORD n = 0, more = 0;
    while (ok && n < cap - 1 && ReadFile(r, out + n, cap - 1 - n, &more, NULL) && more) n += more;
    out[n] = 0;
    CloseHandle(r);
    if (!ok) return false;
    WaitForSingleObject(pi.hProcess, 10000);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

#ifdef CONQUEROR_DEV_TOOLS
#define STAGE_DISK "{\"number\":908,\"serial\":\"SN2\",\"model\":\"Test Disk\",\"size\":8589934592,\"sector\":512,\"guid\":\"99999999-2222-3333-4444-555555555555\",\"style\":\"gpt\",\"bus\":\"usb\"," \
    "\"parts\":[{\"number\":1,\"start\":1048576,\"length\":1073741824,\"guid\":\"aaaaaaaa-0000-0000-0000-000000000009\",\"type\":\"" G_DATA "\",\"fs\":\"NTFS\",\"mount\":\"F:\"}]}"
#define FOLDERS(files) "\"folders\":[{\"disk\":907,\"part\":1,\"path\":\"Photos\"},{\"disk\":908,\"part\":1,\"path\":\"F:\\\\Stage\",\"files\":" files "}," \
    "{\"disk\":907,\"part\":2,\"path\":\"G:\\\\Stage\"}]"
#define F_JOBS(files) "{\"disks\":[" F_GPT("SN1", "false") "," STAGE_DISK "," F_MBR("0x07") "]," FOLDERS(files) "}"
#define OTHER_GUID "77777777-2222-3333-4444-555555555555"
#define JOB_JOURNAL(kind, guid) "kind=" kind "\ndisk=5\ndisk_guid=" guid "\ndone=1\nsteps=2\ns0=a:b\ns1=c:d\nend\n"
#define GO(id, plan) ask("{\"v\":1,\"id\":" id ",\"req\":\"apply\",\"plan\":" plan "}", atoi(id))

/* Each new job from its request to its end, with a program in the place of the engine. */
TEST(session_new_jobs) {
    if (!begin()) return;
    CHECK(has(got, "\"move\",\"split\",\"merge\",\"cluster\",\"convert\",\"convert_fs\",\"repair\""));
    static const struct { const char *op, *args, *plan, *call; bool loses; } jobs[] = {
        { "move", A_MOVE_1M, P_MOVE("2097152"), "[move] [907] [1] [--to] [2097152] [--json] [--journal]", false },
        { "merge", A_MERGE, P_MERGE("2"), "[merge] [907] [1] [2] [--json] [--journal]", false },
        { "cluster", A_CLUSTER, P_CLUSTER("65536", "F:\\\\Stage"), "[recluster] [907] [1] [--cluster] [65536] [--stage] [F:\\Stage] [--json] [--journal]", false },
        { "convert", A_CONVERT, P_CONVERT("mbr"), "[convert] [907] [--to] [mbr] [--json]", false },
        { "convert_fs", A_FAT, P_FAT("F:\\\\Stage", "true"), "[fsconvert] [907] [1] [--to] [fat32] [--stage] [F:\\Stage] [--accept-loss] [--json] [--journal]", true },
    };
    int plan = 0;
    for (int i = 0; i < 5; i++) {
        char b[3000];
        put(L"disks.json", F_JOBS("0"));
        snprintf(b, sizeof b, "%s\n" DRY "\n", jobs[i].plan);
        put(L"plan.txt", b);
        put(L"apply.txt", "{\"event\":\"step\",\"n\":1,\"of\":3,\"kind\":\"move\",\"state\":\"start\"}\n{\"event\":\"progress\",\"step\":1,\"done\":1,\"total\":2,\"rate\":3}\n@wait\n{\"event\":\"stopped\",\"resumable\":true}\n@exit 98\n");
        remove_file(L"calls.log");
        int id = 100 + i * 10;
        snprintf(b, sizeof b, "{\"v\":1,\"id\":%d,\"req\":\"plan\",\"op\":\"%s\"," DISK "%s}", id, jobs[i].op, jobs[i].args);
        CHECK(has(ask(b, id), "\"can_apply\":true") && has(got, jobs[i].loses ? "\"loses_data\":true" : "\"loses_data\":false"));
        snprintf(b, sizeof b, "\"op\":\"%s\"", jobs[i].op);
        CHECK(has(got, b));
        plan++;
        CHECK(has(text_file(L"calls.log"), jobs[i].call) && !strstr(text_file(L"calls.log"), "--apply"));
        /* the apply, and a stop at a safe place */
        snprintf(b, sizeof b, "{\"v\":1,\"id\":%d,\"req\":\"apply\",\"plan\":%d}", id + 1, plan);
        CHECK(has(ask(b, id + 1), "\"event\":\"progress\""));
        CHECK(has(text_file(L"calls.log"), "[--apply] [--yes] [--stdin-stop]") && has(text_file(L"calls.log"), "[--expect-device] [" EXPECT "]"));
        snprintf(b, sizeof b, "{\"v\":1,\"id\":%d,\"req\":\"stop\"}", id + 1);
        CHECK(has(ask(b, id + 1), "\"event\":\"stopped\"") && has(got, "\"resumable\":true"));
    }
    end();
}

/* A split needs more than the 1 GB of the other tests. */
#define BIG "\"start\":1048576,\"length\":2146435072,"
#define PART_BIG "\"part\":{\"number\":1," BIG "\"guid\":\"" G_PART1 "\"}"
#define F_BIG "{\"disks\":[{\"number\":907,\"serial\":\"SN1\",\"model\":\"Test Disk\",\"size\":4294967296,\"sector\":512,\"guid\":\"" G_DISK "\",\"style\":\"gpt\",\"bus\":\"usb\"," \
    "\"parts\":[{\"number\":1," BIG "\"guid\":\"" G_PART1 "\",\"type\":\"" G_DATA "\",\"fs\":\"NTFS\",\"mount\":\"E:\"}]}," STAGE_DISK "]," FOLDERS("0") "}"
#define E_BIG "{\"number\":907,\"model\":\"Test Disk\",\"serial\":\"SN1\",\"size\":4294967296,\"disk_guid\":\"" G_DISK "\"," \
    "\"parts\":[{\"number\":1," BIG "\"kind\":\"data\",\"id\":\"" G_PART1 "\",\"mount\":\"E:\"}]}"
#define SPLIT_BIG(id, names, letter) REQ(id, "split", DISK, "," PART_BIG ",\"args\":{\"folders\":[" names "],\"label\":\"P\",\"letter\":\"" letter "\"}")
/* Windows counts the partitions again when another program deletes one. Then the number of the request is another partition. */
TEST(session_second_partition) {
    if (!begin()) return;
#define F_THREE(parts) "{\"disks\":[{\"number\":907,\"serial\":\"SN1\",\"model\":\"Test Disk\",\"size\":4294967296,\"sector\":512,\"guid\":\"" G_DISK "\",\"style\":\"gpt\",\"bus\":\"usb\",\"parts\":[" \
    "{\"number\":1,\"start\":1048576,\"length\":1073741824,\"guid\":\"" G_PART1 "\",\"type\":\"" G_DATA "\",\"fs\":\"NTFS\",\"mount\":\"E:\"}," parts "]}]}"
#define F_THIRD(number) "{\"number\":" number ",\"start\":3221225472,\"length\":536870912,\"guid\":\"aaaaaaaa-0000-0000-0000-000000000003\",\"type\":\"" G_DATA "\",\"fs\":\"NTFS\"}"
    put(L"disks.json", F_THREE(F_THIRD("2")));               /* the second one of the picture is gone, and the third one has its number */
    CHECK(has(ask(REQ("1", "merge", DISK, A_MERGE), 1), "\"code\":\"identity\""));
    CHECK(has(ask(REQ("2", "allocate", DISK, "," PART1 ",\"args\":{\"from\":2,\"from_start\":2147483648,\"size\":1048576}"), 2), "\"code\":\"identity\""));
    CHECK(!text_file(L"calls.log")[0]);
    end();
}

TEST(session_split) {
    if (!begin()) return;
    put(L"disks.json", F_BIG);
    CHECK(has(ask(SPLIT_BIG("1", "\"Photos\",\"Music\"", "auto"), 1), "\"code\":\"check\"") && has(got, "Music"));
    CHECK(has(ask(SPLIT_BIG("2", "\"Photos\"", "C"), 2), "\"code\":\"check\"") && has(got, "C: is in use"));
    CHECK(!text_file(L"calls.log")[0]);
    put(L"plan.txt", P_HEAD("split") "\"steps\":[{\"n\":1,\"kind\":\"resize\",\"partition\":1,\"part_id\":\"" G_PART1 "\",\"new_length\":1072693248},"
                     "{\"n\":2,\"kind\":\"create\",\"partition\":null,\"start\":1073741824,\"length\":1073741824},"
                     "{\"n\":3,\"kind\":\"move\",\"partition\":1,\"src\":\"Photos\",\"to_partition\":null,\"dst\":\"Photos\"}],\"files\":12,\"bytes\":3456,"
                     "\"checks\":[],\"target\":" E_BIG "}\n" DRY "\n");
    put(L"apply.txt", "{\"event\":\"step\",\"n\":3,\"of\":3,\"kind\":\"move\",\"state\":\"start\"}\n{\"event\":\"progress\",\"step\":3,\"files\":1,\"files_total\":2,\"done\":1,\"total\":2,\"rate\":3}\n"
                      "@wait\n{\"event\":\"stopped\",\"resumable\":true}\n@exit 98\n");
    CHECK(has(ask(SPLIT_BIG("3", "\"Photos\"", "auto"), 3), "\"loses_data\":false,\"can_apply\":true") && has(got, "\"files\":12,\"bytes\":3456"));
    CHECK(has(text_file(L"calls.log"), "[split] [907] [1] [--dir] [Photos] [--label] [P] [--json] [--journal]"));
    CHECK(has(GO("4", "1"), "\"phase\":\"files\",\"step\":3,\"steps\":3,\"done\":1,\"total\":2,\"rate\":3}"));
    CHECK(has(ask("{\"v\":1,\"id\":4,\"req\":\"stop\"}", 4), "{\"event\":\"stopped\",\"id\":4,\"resumable\":true}"));
    put(L"partmove.journal", JOB_JOURNAL("split", OTHER_GUID));
    CHECK(has(ask(SPLIT_BIG("5", "\"Photos\"", "auto"), 5), "\"code\":\"busy\""));
    end();
}

/* The folders of a request: there, on the correct volume, and empty when the engine wants an empty one. */
TEST(session_folders) {
    if (!begin()) return;
    put(L"disks.json", F_JOBS("0"));
    CHECK(has(ask(REQ("3", "cluster", DISK, "," PART1 ",\"args\":{\"size\":65536,\"stage\":\"E:\\\\Stage\"}"), 3), "\"code\":\"check\""));                    /* on itself */
    CHECK(has(ask(REQ("4", "cluster", DISK, "," PART1 ",\"args\":{\"size\":65536,\"stage\":\"Q:\\\\Stage\"}"), 4), "\"code\":\"check\""));                    /* on no disk */
    CHECK(has(ask(REQ("5", "cluster", DISK, "," PART1 ",\"args\":{\"size\":65536,\"stage\":\"F:\\\\Other\"}"), 5), "\"code\":\"check\""));
    put(L"disks.json", F_JOBS("3"));
    CHECK(has(ask(REQ("6", "cluster", DISK, A_CLUSTER), 6), "\"code\":\"check\"") && has(got, "empty"));
    CHECK(has(ask(REQ("7", "convert_fs", DISK, A_FAT), 7), "\"code\":\"check\""));
    CHECK(!text_file(L"calls.log")[0]);
    /* the folder gets a file after the plan: the apply examines it again */
    put(L"disks.json", F_JOBS("0"));
    put(L"plan.txt", P_CLUSTER("65536", "F:\\\\Stage") "\n" DRY "\n");
    CHECK(has(ask(REQ("8", "cluster", DISK, A_CLUSTER), 8), "\"can_apply\":true"));
    put(L"disks.json", F_JOBS("1"));
    CHECK(has(GO("9", "1"), "\"code\":\"check\"") && !strstr(text_file(L"calls.log"), "--apply"));
    end();
}

TEST(session_job_journals) {
    if (!begin()) return;
    put(L"disks.json", F_JOBS("0"));
    /* a split of this disk: it can continue, and its disk waits */
    static const struct { const char *kind, *word; } kinds[] = { { "split", "split" }, { "merge", "merge" }, { "recluster", "cluster" }, { "fsconvert", "convert_fs" } };
    for (int i = 0; i < 4; i++) {
        char b[600], want[80];
        snprintf(b, sizeof b, "kind=%s\ndisk=5\ndisk_guid=" G_DISK "\ndone=1\nsteps=2\ns0=a:b\ns1=c:d\nend\n", kinds[i].kind);
        put(L"partmove.journal", b);
        snprintf(want, sizeof want, "\"job\":{\"op\":\"%s\",\"disk\":5,\"part\":null,\"done\":1,\"total\":2,", kinds[i].word);
        CHECK(has(ask("{\"v\":1,\"id\":1,\"req\":\"status\"}", 1), want));
        CHECK(has(ask(FORMAT("2"), 2), "\"code\":\"busy\""));
        CHECK(has(ask(REQ("3", "repair", DISK, A_REPAIR), 3), "\"code\":\"busy\""));
        put(L"plan.txt", P_HEAD("split") "\"steps\":[{\"n\":1,\"kind\":\"resize\",\"partition\":1,\"part_id\":\"" G_PART1 "\",\"new_length\":5}],\"files\":1,\"bytes\":2,"
                         "\"problems\":[],\"checks\":[],\"apply\":false,\"resume\":true,\"done_steps\":1,\"target\":" E_SAME "}\n" DRY "\n");
        CHECK(has(ask(REQ("4", "resume", DISK, ",\"args\":{}"), 4), "\"op\":\"resume\"") && has(got, "\"can_apply\":true"));
        CHECK(strstr(text_file(L"partmove.journal"), "\ndisk=907\n") != NULL);
    }
    /* of another disk: jobs with a journal wait. A job with a folder for the files stops all disks, because that folder can be on any of them */
#define D_TWO "\"disk\":" T_USED
#define FORMAT_TWO(id) REQ(id, "format", D_TWO, ",\"part\":{\"number\":1,\"start\":1048576,\"length\":1073741824,\"guid\":\"aaaaaaaa-0000-0000-0000-000000000009\"},\"args\":{\"fs\":\"NTFS\",\"label\":\"New\",\"full\":false}")
    put(L"plan.txt", E_FORMAT(E_SAME) "\n" DRY "\n");
    put(L"partmove.journal", JOB_JOURNAL("split", OTHER_GUID));
    CHECK(has(ask(FORMAT("11"), 11), "\"can_apply\":true"));
    CHECK(has(ask(REQ("12", "move", DISK, A_MOVE_1M), 12), "\"code\":\"busy\""));
    CHECK(has(ask(REQ("14", "merge", DISK, A_MERGE), 14), "\"code\":\"busy\"") && has(ask(REQ("15", "cluster", DISK, A_CLUSTER), 15), "\"code\":\"busy\""));
    CHECK(has(ask(REQ("16", "convert_fs", DISK, A_FAT), 16), "\"code\":\"busy\"") && has(ask(REQ("17", "resume", DISK, ",\"args\":{}"), 17), "\"code\":\"identity\""));
    put(L"partmove.journal", JOB_JOURNAL("recluster", OTHER_GUID));
    CHECK(has(ask(FORMAT("18"), 18), "\"code\":\"busy\"") && has(ask(FORMAT_TWO("19"), 19), "\"code\":\"busy\""));
    CHECK(has(ask(REQ("20", "label", DISK, "," PART1 ",\"args\":{\"label\":\"x\"}"), 20), "\"code\":\"busy\""));
    CHECK(!strstr(text_file(L"calls.log"), "--apply"));
    end();
}

/* The system disk: only the change from MBR to GPT. */
TEST(session_system_disk) {
    if (!begin()) return;
    put(L"disks.json", "{\"disks\":[" F_GPT("SN1", "true") "," STAGE_DISK "]," FOLDERS("0") "}");
    static const char *const no[] = { REQ("1", "move", DISK, A_MOVE_1M), REQ("1", "split", DISK, A_SPLIT), REQ("1", "merge", DISK, A_MERGE), REQ("1", "cluster", DISK, A_CLUSTER),
                                      REQ("1", "convert", DISK, A_CONVERT), REQ("1", "convert_fs", DISK, A_FAT), REQ("1", "repair", DISK, A_REPAIR) };
    for (int i = 0; i < 7; i++) CHECK(has(ask(no[i], 1), "\"event\":\"error\",\"id\":1,\"code\":\"check\""));
    put(L"partmove.journal", JOB_JOURNAL("split", G_DISK));
    CHECK(has(ask(REQ("2", "resume", DISK, ",\"args\":{}"), 2), "\"code\":\"check\""));
    CHECK(!text_file(L"calls.log")[0]);
    end();
}

TEST(session_repair) {
    if (!begin()) return;
    put(L"disks.json", F_JOBS("0"));
    put(L"plan.txt", P_CHECK "\n" DRY "\n");
#define LOOK(code) "{\"event\":\"plan\",\"op\":\"check\",\"disk\":907," P_PART "\"surface\":false,\"repair\":false," P_TAIL "\n" E_CHECK(code, "12 KB in bad sectors.") "\n{\"event\":\"done\",\"seconds\":1}\n@exit " code "\n"
    put(L"check.txt", LOOK("0"));
    CHECK(has(ask(REQ("1", "repair", DISK, A_REPAIR), 1), "\"loses_data\":false,\"can_apply\":true") && has(got, "{\"id\":\"errors\",\"status\":\"ok\""));
    CHECK(has(text_file(L"calls.log"), "[check] [907] [1] [--repair] [--json]\n") && has(text_file(L"calls.log"), "[check] [907] [1] [--json]\n"));
    put(L"check.txt", LOOK("3"));
    CHECK(has(ask(REQ("2", "repair", DISK, A_REPAIR), 2), "\"can_apply\":true") && has(got, "{\"id\":\"errors\",\"status\":\"warn\"") && has(got, "bad sectors"));
    put(L"apply.txt", E_CHECK("1", "fixed") "\n{\"event\":\"done\",\"seconds\":7}\n@exit 1\n");
    CHECK(has(GO("3", "2"), "{\"event\":\"done\",\"id\":3,\"seconds\":7}"));
    CHECK(has(ask(REQ("4", "repair", DISK, A_REPAIR), 4), "\"plan\":3"));
    put(L"apply.txt", E_CHECK("3", "no") "\n{\"event\":\"done\",\"seconds\":7}\n@exit 3\n");
    CHECK(has(GO("5", "3"), "\"code\":\"engine\""));
    put(L"check.txt", "@exit 5\n");                                                  /* the check did not run */
    CHECK(has(ask(REQ("6", "repair", DISK, A_REPAIR), 6), "\"can_apply\":false"));
    /* an MBR disk: chkdsk of Windows from this process, here from the fixture */
    remove_file(L"calls.log");
    CHECK(has(ask(REQ("7", "repair", D_MBR, "," P_MBR ",\"args\":{}"), 7), "\"plan\":5") && has(got, "\"can_apply\":true"));
    CHECK(has(GO("8", "5"), "\"phase\":\"repair\"") && has(next(8), "\"event\":\"done\"") && has(text_file(L"disks.json.log"), "chkdsk 910 1\nchkdsk 910 1 repair\n"));
    put(L"disks.json", "{\"disks\":[" F_MBR("0x07") "],\"chkdsk\":3,\"chkdsk_repair\":3}");
    CHECK(has(ask(REQ("9", "repair", D_MBR, "," P_MBR ",\"args\":{}"), 9), "\"can_apply\":true") && has(got, "{\"id\":\"errors\",\"status\":\"warn\""));
    CHECK(has(GO("10", "6"), "\"phase\":\"repair\"") && has(next(10), "\"code\":\"engine\""));
    CHECK(!text_file(L"calls.log")[0]);
    end();
}

/* The cluster size: the engine on GPT, this process on MBR. */
TEST(session_cluster_of_a_format) {
    if (!begin()) return;
    CHECK(has(ask(REQ("1", "format", DISK, "," PART1 ",\"args\":{\"fs\":\"NTFS\",\"label\":\"New\",\"full\":false,\"cluster\":65536}"), 1), "\"can_apply\":true"));
    CHECK(has(text_file(L"calls.log"), "[--label] [New] [--cluster] [65536] [--json]\n"));
    CHECK(has(ask(REQ("2", "format", D_MBR, "," P_MBR ",\"args\":{\"fs\":\"NTFS\",\"label\":\"OLD\",\"full\":true,\"cluster\":4096}"), 2), "\"can_apply\":true"));
    CHECK(has(GO("3", "2"), "\"event\":\"progress\"") && has(next(3), "\"event\":\"done\"") && has(text_file(L"disks.json.log"), "format 910 1 NTFS OLD 4096\n"));
    CHECK(has(ask(REQ("4", "format", DISK, "," PART1 ",\"args\":{\"fs\":\"FAT32\",\"label\":\"New\",\"full\":false,\"cluster\":65536}"), 4), "\"code\":\"check\""));    /* too few clusters */
    end();
}
#endif

/* The real engines read each command line up to the disk, and no PC has the disk 907. A stub accepts all arguments, so only this
 * test finds a value that the engine does not know. */
TEST(real_engine_arguments) {
    wchar_t engines[MAX_PATH];
    if (!GetEnvironmentVariableW(L"CONQUEROR_TEST_ENGINES", engines, MAX_PATH)) { printf("the real engines are not tested: no CONQUEROR_TEST_ENGINES\n"); return; }
    static WdId id;
    CHECK(make_id(&id, gpt()));
    wchar_t journal[MAX_PATH * 2], log[MAX_PATH * 2];
    fx_path(journal, L"no.journal");
    fx_path(log, L"engine-args.log");
    static const char *const all[] = {
        PLAN("format", "," PART ",\"args\":{\"fs\":\"NTFS\",\"label\":\"a b\",\"full\":false}"),
        PLAN("format", "," PART ",\"args\":{\"fs\":\"exFAT\",\"label\":\"\",\"full\":true}"),
        PLAN("format", "," PART ",\"args\":{\"fs\":\"FAT32\",\"label\":\"\",\"full\":true}"),
        PLAN("create", ",\"args\":{\"offset\":2097152,\"size\":10485760,\"fs\":\"NTFS\",\"label\":\"New\",\"letter\":\"K\"}"),
        PLAN("create", ",\"args\":{\"offset\":2097152,\"size\":10485760,\"fs\":\"exFAT\",\"label\":\"\",\"letter\":\"none\"}"),
        PLAN("create", ",\"args\":{\"offset\":2097152,\"size\":10485760,\"fs\":\"FAT32\",\"label\":\"\",\"letter\":\"auto\"}"),
        PLAN("delete", "," PART ",\"args\":{}"),
        PLAN("resize", "," PART ",\"args\":{\"size\":536870912}"),
        PLAN("allocate", "," PART ",\"args\":{\"from\":3,\"from_start\":3221225472,\"size\":1048576}"),
        PLAN("format", "," PART ",\"args\":{\"fs\":\"NTFS\",\"label\":\"x\",\"full\":true,\"cluster\":65536}"),
        PLAN("move", A_MOVE), PLAN("split", A_SPLIT), PLAN("merge", A_MERGE), PLAN("cluster", A_CLUSTER), PLAN("convert", A_CONVERT), PLAN("convert_fs", A_NTFS),
        PLAN("convert_fs", A_FAT), PLAN("repair", A_REPAIR),
    };
    for (int i = 0; i < (int)(sizeof all / sizeof *all); i++) {
        for (int apply = 0; apply < 2; apply++) {
            WdReq r;
            WdErr e = { 0 };
            if (!wd_parse_request(all[i], &r, &e)) { printf("request %d: %s\n", i, e.text); CHECK(!"the request is good"); continue; }
            if (!strcmp(r.letter, "K"))           /* the engine wants a letter that is free on this PC */
                for (char c = 'Z'; c > 'D' && !wd_letter_free(r.letter[0]); c--) r.letter[0] = c;
            wchar_t exe[MAX_PATH * 2];
            swprintf(exe, MAX_PATH * 2, L"%ls\\partmove.exe", engines);
            WdPaths p = { exe, journal, log };
            wchar_t *cmd = wd_command(&r, &p, apply != 0, &id, NULL, false, false, false);
            char out[4096] = { 0 };
            CHECK(cmd && output_of(exe, cmd, out, sizeof out));
            free(cmd);
            if (!strstr(out, "PhysicalDrive907") && !strstr(out, "disk 907")) { printf("request %d apply %d: %s\n", i, apply, out); CHECK(!"the engine knows all arguments"); }
        }
    }
}

int wmain(int argc, wchar_t **argv) {
    if (argc > 1 && !wcscmp(argv[1], L"--hold")) return hold(argc, argv);
    fx_begin(L"disks-admin");
    RUN(shadow_requests);
    RUN(care_requests);
    RUN(care_new_requests);
    RUN(bitlocker_requests);
    RUN(bitlocker_key_text);
    RUN(bitlocker_encrypts);
    RUN(bitlocker_locks);
    RUN(bitlocker_breaks);
    RUN(bitlocker_only_known_keys);
    RUN(bitlocker_pauses);
    RUN(bitlocker_error_codes);
    RUN(care_rules);
    RUN(care_programs);
    RUN(requests_ok);
    RUN(requests_refused);
    RUN(identity);
    RUN(command_lines);
    RUN(engine_plans);
    RUN(engine_jobs);
    RUN(new_requests);
    RUN(new_command_lines);
    RUN(new_engine_plans);
    RUN(the_end_of_a_repair);
    RUN(journals);
    RUN(mbr_tables);
    RUN(smart);
    RUN(helper_words);
    RUN(engine_file);
    RUN(volume_places);
    RUN(volume_users);
    RUN(real_engine_arguments);
#ifdef CONQUEROR_DEV_TOOLS                              /* without it, the helper reads no disks of a test */
    if (plat_is_elevated()) printf("the helper is not tested: this process has administrator rights, so the helper would work with real disks\n");
    else if (!prepare()) CHECK(!"the programs are not there");
    else {
        RUN(session_format);
        RUN(session_swapped);
        RUN(session_rules);
        RUN(session_new_jobs);
        RUN(session_split);
        RUN(session_folders);
        RUN(session_job_journals);
        RUN(session_system_disk);
        RUN(session_repair);
        RUN(session_cluster_of_a_format);
        RUN(session_shadow);
        RUN(session_care);
        RUN(session_care_rules);
        RUN(session_second_partition);
        RUN(session_care_tools);
        RUN(session_vdisk);
        RUN(session_writer);
        RUN(session_writer_style);
        RUN(session_writer_change);
        RUN(session_writer_grow);
        RUN(session_writer_start);
        RUN(session_writer_work);
        RUN(session_writer_rules);
        RUN(session_native);
        RUN(session_clone);
        RUN(session_resume);
        RUN(session_backup);
        RUN(session_no_serial);
        RUN(session_early_stop);
        RUN(session_changed_engine);
        RUN(session_dead_helper);
        RUN(session_ends);
        RUN(client_and_helper);
    }
#endif
    plat_sleep(500);                                 /* the last helper closes its files */
    fx_end();
    return TEST_EXIT();
}
