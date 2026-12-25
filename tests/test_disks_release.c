/* test_disks_release.c: the list of the reads for a build that only looks at disks (src/disks_release.h). No disk is read. */
#include "test.h"

#include "disks_release.h"

TEST(reads_pass) {
    static const char *const ok[] = { "facts", "table", "smart", "scan", "users", "fs_list", "fs_read" };
    for (size_t i = 0; i < sizeof ok / sizeof *ok; i++) CHECK(disks_look_op(ok[i]));
}

/* All operations that change a disk or the PC, and words that nobody knows. */
TEST(changes_do_not_pass) {
    static const char *const no[] = { "write_plan", "write_apply", "care", "pool", "pool_plan", "pool_apply", "iscsi", "bitlocker", "vdisk_attach", "image_make",
                                      "wipe_plan", "wipe_files", "wipe_free", "shadow", "rescue", "", "fact", "FACTS", "facts " };
    for (size_t i = 0; i < sizeof no / sizeof *no; i++) CHECK(!disks_look_op(no[i]));
    CHECK(!disks_look_op(NULL));
}

int main(void) {
    RUN(reads_pass);
    RUN(changes_do_not_pass);
    return TEST_EXIT();
}
