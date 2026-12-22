#include "test.h"
#include "plat/plat_file.h"
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

static void file_io(void) {
    uint64_t n, space, total;
    char buf[4096];
    CHECK(plat_current_dir(buf,sizeof buf) > 0 && buf[0] == '/');
    CHECK(plat_disk_space(".", &space, &total, NULL) && total > 0 && space <= total);
    CHECK(plat_volume_root(".", buf, sizeof buf) && buf[0] == '/');
    PlatFile *f = plat_file_open("file", PLAT_OPEN_WRITE | PLAT_OPEN_READ | PLAT_CREATE_NEW);
    CHECK(f != NULL);
    if (!f) return;
    CHECK(plat_file_write_all(f,"sample",6) && plat_file_flush(f));
    CHECK(!plat_file_open("file", PLAT_OPEN_WRITE | PLAT_CREATE_NEW));
    CHECK(plat_file_size(f,&n) && n == 6);
    CHECK(plat_file_seek(f,-3,PLAT_SEEK_END,&n) && n == 3 && plat_file_truncate(f));
    CHECK(plat_file_seek(f,0,PLAT_SEEK_SET,NULL) && plat_file_read_all(f,buf,3) && !memcmp(buf,"sam",3));
    CHECK(!plat_file_read_all(f,buf,1) && plat_last_error() == PLAT_ERR_HANDLE_EOF);
    CHECK(plat_move("file","renamed",0));
    PlatFileInfo a,b;
    CHECK(plat_file_info(f,&a) && plat_path_info("renamed",true,&b) && plat_same_file(&a,&b));
    CHECK(plat_file_final_path(f,buf,sizeof buf) && strstr(buf,"/renamed"));
    CHECK(!plat_file_final_path(f,buf,3));
    plat_file_close(f);
    CHECK(plat_delete_file("renamed"));
}

static void multiple_batches(void) {
    CHECK(plat_make_dir("batch"));
    char path[40];
    for (int i = 0; i < 1000; i++) {
        snprintf(path,sizeof path,"batch/item%d",i);
        PlatFile *f = plat_file_open(path,PLAT_CREATE_NEW | PLAT_OPEN_WRITE);
        CHECK(f != NULL);
        plat_file_close(f);
    }
    PlatDir *d = plat_dir_open("batch",PLAT_DIR_LARGE_FETCH);
    PlatDirEntry item;
    int count = 0;
    while (d && plat_dir_next(d,&item)) count++;
    CHECK(count == 1000 && plat_last_error() == PLAT_ERR_NO_MORE_FILES);
    plat_dir_close(d);
    for (int i = 0; i < 1000; i++) {
        snprintf(path,sizeof path,"batch/item%d",i);
        CHECK(plat_delete_file(path));
    }
    CHECK(plat_remove_dir("batch"));
}

int main(int argc, char **argv) {
    char root[] = "conqueror.XXXXXX";
    if (!mkdtemp(root) || chdir(root)) return 1;
    file_io();
    multiple_batches();
    CHECK(plat_make_dir("empty"));
    PlatDir *d = plat_dir_open("empty", 0);
    PlatDirEntry e;
    CHECK(d && !plat_dir_next(d, &e) && plat_last_error() == PLAT_ERR_NO_MORE_FILES);
    plat_dir_close(d);
    CHECK(plat_make_dir("empty/nested"));
    FILE *f = fopen("empty/nested/雪.txt", "wx");
    if (!f) return 1;
    CHECK(fputs("abc", f) >= 0);
    CHECK(!fclose(f));
    CHECK(!link("empty/nested/雪.txt", "Copy"));
    CHECK(!symlink("Copy", "alias"));
    PlatFileInfo a, b, c;
    CHECK(plat_path_info("empty/nested/雪.txt", true, &a));
    CHECK(plat_path_info("Copy", true, &b) && b.links == 2 && plat_same_file(&a, &b));
    CHECK(plat_path_info("alias", false, &c) && plat_same_file(&a, &c));
    CHECK(plat_path_info("alias", true, &c) && !plat_same_file(&a, &c) && c.reparse_tag == PLAT_REPARSE_SYMLINK);
    if (argc == 2) CHECK(plat_path_info("copy", false, &c) == !strcmp(argv[1],"insensitive"));
    CHECK(plat_attrs("missing") == PLAT_ATTR_INVALID && plat_last_error() == PLAT_ERR_FILE_NOT_FOUND);
    d = plat_dir_open("empty/nested", 0);
    CHECK(d && plat_dir_next(d, &e) && !strcmp(e.name,"雪.txt") && e.size == 3 && e.written == a.written);
    plat_dir_close(d);
    d = plat_dir_open(".", 0);
    int count = 0;
    while (d && plat_dir_next(d, &e)) {
        if (!strcmp(e.name,"empty")) CHECK(e.attrs & PLAT_ATTR_DIRECTORY);
        if (!strcmp(e.name,"alias")) CHECK(e.reparse_tag == PLAT_REPARSE_SYMLINK);
        count++;
    }
    CHECK(count == 3 && plat_last_error() == PLAT_ERR_NO_MORE_FILES);
    plat_dir_close(d);
    CHECK(!chmod("empty", 0000));
    if (geteuid()) {
        d = plat_dir_open("empty", 0);
        CHECK(!d && plat_last_error() == PLAT_ERR_ACCESS_DENIED);
        plat_dir_close(d);
    }
    CHECK(!chmod("empty", 0700));
    CHECK(plat_delete_file("alias"));
    CHECK(plat_delete_file("Copy"));
    CHECK(plat_delete_file("empty/nested/雪.txt"));
    CHECK(plat_remove_dir("empty/nested"));
    CHECK(plat_remove_dir("empty"));
    CHECK(!chdir("..") && plat_remove_dir(root));
    return TEST_EXIT();
}
