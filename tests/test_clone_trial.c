/* test_clone_trial.c: the checks and the names of a trial start of a copied disk (src/clone_trial.c). No disk is read. */
#include "test.h"

#include <stdlib.h>

#include "clone_trial.h"

#define GB (1ull << 30)
static DiskPartInfo p[3];
static DiskInfo disk(void) {
    DiskInfo d = { 0 };
    memset(p, 0, sizeof p);
    snprintf(d.model, sizeof d.model, "Samsung SSD: 1TB.");
    d.size = 1000 * GB;
    d.style = DISK_GPT;
    d.parts = p;
    d.n_parts = 2;
    p[0].length = 1 * GB;
    p[1].length = 900 * GB;
    p[1].used = 100 * GB;
    p[1].has_space = true;
    snprintf(p[1].fs, sizeof p[1].fs, "NTFS");
    snprintf(p[1].mount, sizeof p[1].mount, "E:");
    return d;
}

TEST(space) {
    DiskInfo d = disk();
    uint64_t used = 101 * GB;
    CHECK(clone_trial_need(&d) == used + used / 50 + 2 * GB);
    p[1].locked = true;                                   /* not known: all of it */
    CHECK(clone_trial_need(&d) > 900 * GB);
}
TEST(refusals) {
    char why[200];
    DiskInfo d = disk();
    CHECK(!clone_trial_wrong(&d, "C:\\Temp", 500 * GB, why, sizeof why) && !why[0]);
    CHECK(clone_trial_wrong(NULL, "C:\\Temp", 500 * GB, why, sizeof why));
    CHECK(clone_trial_wrong(&d, "", 500 * GB, why, sizeof why));
    /* test-text: off */
    CHECK(clone_trial_wrong(&d, "e:\\Temp", 500 * GB, why, sizeof why));          /* on the copy itself */
    CHECK(clone_trial_wrong(&d, "\\\\.\\PhysicalDrive1", 500 * GB, why, sizeof why));
    /* test-text: on */
    CHECK(clone_trial_wrong(&d, "/dev/sdb", 500 * GB, why, sizeof why));
    snprintf(p[1].mount, sizeof p[1].mount, "/mnt/copy");
    CHECK(clone_trial_wrong(&d, "/mnt/copy/tmp", 500 * GB, why, sizeof why));
    CHECK(!clone_trial_wrong(&d, "/mnt/copy2", 500 * GB, why, sizeof why));
    CHECK(clone_trial_wrong(&d, "C:\\Temp", 50 * GB, why, sizeof why));
    d.system = true;
    CHECK(clone_trial_wrong(&d, "C:\\Temp", 500 * GB, why, sizeof why));
    d = disk(); p[0].system = true;
    CHECK(clone_trial_wrong(&d, "C:\\Temp", 500 * GB, why, sizeof why));
    d = disk(); d.n_parts = 0;
    CHECK(clone_trial_wrong(&d, "C:\\Temp", 500 * GB, why, sizeof why));
    d = disk(); d.size = 4000 * GB;
    CHECK(clone_trial_wrong(&d, "C:\\Temp", 5000 * GB, why, sizeof why));
    d = disk(); snprintf(p[1].mount, sizeof p[1].mount, "/mnt/copy");
    CHECK(clone_trial_wrong(&d, "/mnt/copy/x", 500 * GB, why, sizeof why) && !clone_trial_wrong(&d, "/mnt/copy2", 500 * GB, why, sizeof why));
    /* a folder mount is not the whole drive of its folder */
    d = disk(); snprintf(p[1].mount, sizeof p[1].mount, "C:\\mnt\\copy");
    CHECK(!clone_trial_wrong(&d, "C:\\Temp", 500 * GB, why, sizeof why));
#ifdef _WIN32   /* capital letters count on Linux */
    CHECK(clone_trial_wrong(&d, "c:\\mnt\\copy\\x", 500 * GB, why, sizeof why));
#endif
}
/* The start of a virtual PC takes some seconds before it writes its own note. The file must stay for that time. */
TEST(the_file_stays_until_the_trial_has_its_note) {
    bool given = true;
    CHECK(clone_trial_waits(&given, false, true) && given);
    CHECK(clone_trial_waits(&given, false, true) && given);
    CHECK(!clone_trial_waits(&given, true, true) && !given);       /* the note is there: it protects the file now */
    CHECK(!clone_trial_waits(&given, false, true));                /* the end of the trial */
    given = true;
    CHECK(!clone_trial_waits(&given, false, false) && !given);     /* the start failed */
}
TEST(files) {
    DiskInfo d = disk();
    char name[200], path[300];
    TrialAsk a;
    clone_trial_name(&d, "20261224-101500", name, sizeof name);
    CHECK(!strcmp(name, "Conqueror trial of Samsung SSD  1TB 20261224-101500"));
    snprintf(path, sizeof path, "C:\\Temp\\%s.vhd", name);
    CHECK(clone_trial_file(path) && clone_trial_ask(&d, path, &a) && a.gpt && a.windows && !a.network && !strcmp(a.image, path));
    CHECK(!clone_trial_file("C:\\Temp\\my disk.vhd"));
    CHECK(!clone_trial_file("C:\\Temp\\Conqueror trial of x.vhdx"));
    CHECK(!clone_trial_file("\\\\.\\PhysicalDrive1"));
    CHECK(!clone_trial_file("/dev/sda"));
    CHECK(!clone_trial_file("Conqueror trial of x.vhd"));
    CHECK(!clone_trial_ask(&d, "C:\\Temp\\my disk.vhd", &a) && !a.image[0]);
}

int main(void) {
    RUN(space);
    RUN(refusals);
    RUN(files);
    return TEST_EXIT();
}
