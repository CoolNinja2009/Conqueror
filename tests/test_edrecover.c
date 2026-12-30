/* The copies of unsaved text (src/ed/edrecover.c): the bytes of a record, damaged records, the store with its jobs,
 * and a process that is killed while it has changes. */
#include "test.h"
#include "edrecover.h"
#include "addr.h"
#include "util.h"
#include "plat/plat.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

static wchar_t dir[ADDR_MAX], self[ADDR_MAX];

static EdRecord *make(const wchar_t *path, const char *text) {
    EdRecord *r = calloc(1, sizeof *r);
    r->path = w_dup(path);
    strcpy(r->name, "a.txt");
    r->len = strlen(text);
    r->text = malloc(r->len + 1);
    strcpy(r->text, text);
    r->info.encoding = ED_ENC_UTF16LE;
    r->info.bom = true;
    r->info.eol = r->info.new_eol = ED_EOL_CRLF;
    r->info.hash = 77;
    r->info.disk.size = 5;
    r->info.disk.id[3] = 9;
    r->line = 2;
    r->col = 4;
    r->time = plat_time_now();
    return r;
}

static void free_all(EdRecord **r, int n) {
    for (int i = 0; i < n; i++) edrecord_free(r[i]);
    free(r);
}

static int files(const wchar_t *end) {
    int n = 0;
    PlatDir *d = plat_dir_open(dir, 0);
    PlatDirEntry e;
    while (d && plat_dir_next(d, &e)) {
        size_t k = wcslen(e.name), m = wcslen(end);
        n += k > m && !wcscmp(e.name + k - m, end);
    }
    if (d) plat_dir_close(d);
    return n;
}

TEST(bytes) {
    EdRecord *r = make(L"C:\\x\\\x00e4.txt", "one\ntwo\n\xC3\xA4"), *b = NULL;
    size_t n = 0;
    uint8_t *p = edrecord_pack(r, &n);
    CHECK(p != NULL);
    b = edrecord_unpack(p, n);
    CHECK(b != NULL);
    if (b) {
        CHECK(!wcscmp(b->path, r->path) && !strcmp(b->name, "a.txt") && !strcmp(b->text, r->text) && b->len == r->len);
        CHECK(b->line == 2 && b->col == 4 && b->time == r->time);
        CHECK(b->info.encoding == ED_ENC_UTF16LE && b->info.bom && b->info.eol == ED_EOL_CRLF && b->info.hash == 77);
        CHECK(b->info.disk.size == 5 && b->info.disk.id[3] == 9 && b->info.kind == ED_KIND_TEXT);
    }
    edrecord_free(b);
    EdRecord *big = make(L"", "x");         /* the UTF-8 text of a UTF-16 file can be over ED_TEXT_MAX */
    free(big->text);
    big->len = (size_t)ED_TEXT_MAX + 5000000;
    big->text = malloc(big->len + 1);
    memset(big->text, 'y', big->len);
    size_t bn = 0;
    uint8_t *bp = edrecord_pack(big, &bn);
    EdRecord *back = edrecord_unpack(bp, bn);
    CHECK(back && back->len == big->len);
    edrecord_free(back);
    edrecord_free(big);
    free(bp);
    for (size_t i = 0; i < n; i++) {   /* each byte counts, and each cut */
        p[i] ^= 0x41;
        b = edrecord_unpack(p, n);
        CHECK(b == NULL);
        edrecord_free(b);
        p[i] ^= 0x41;
        CHECK(edrecord_unpack(p, i) == NULL);
    }
    free(p);
    edrecord_free(r);
}

TEST(jobs) {
    EdRecover *e = edrecover_start(dir);
    CHECK(e != NULL);
    for (int i = 0; i < 50; i++) edrecover_put(e, 1, make(L"C:\\a.txt", i == 49 ? "last" : "early"));
    edrecover_put(e, 2, make(L"", "new document"));
    edrecover_put(e, 3, make(L"C:\\c.txt", "saved later"));
    CHECK(edrecover_flush(e, 5000));
    CHECK(files(L".cqr") == 3 && files(L".tmp") == 0);
    edrecover_drop(e, 3);
    CHECK(edrecover_flush(e, 5000));
    CHECK(files(L".cqr") == 2);
    EdRecover *o = edrecover_start(dir);   /* a second window: the copies of the first one are not free */
    EdRecord **r = NULL;
    CHECK(edrecover_take(o, &r) == 0);
    edrecover_stop(e, true);               /* the end of the session of the system: the copies stay */
    int n = edrecover_take(o, &r);
    CHECK(n == 2);
    CHECK(n == 2 && !strcmp(r[0]->text, "new document") && !strcmp(r[1]->text, "last"));
    EdRecover *o2 = edrecover_start(dir);  /* the files have an owner now */
    EdRecord **r2 = NULL;
    CHECK(edrecover_take(o2, &r2) == 0);
    edrecover_stop(o2, false);
    if (n == 2) {
        EdRecord *again = make(L"C:\\a.txt", "last");   /* the document takes over the file */
        again->file = w_dup(r[1]->file);
        edrecover_put(o, 7, again);
        CHECK(edrecover_flush(o, 5000));
        CHECK(files(L".cqr") == 2);
        edrecover_drop(o, 7);
    }
    free_all(r, n);
    edrecover_stop(o, false);              /* the record that nobody used stays */
    CHECK(files(L".cqr") == 1 && files(L".lock") == 1);
    o = edrecover_start(dir);
    n = edrecover_take(o, &r);
    CHECK(n == 1 && !strcmp(r[0]->text, "new document"));
    if (n) edrecover_forget(o, r[0]);
    free_all(r, n);
    edrecover_stop(o, false);
    CHECK(files(L".cqr") == 0);
    o = edrecover_start(dir);              /* the empty lock of a run that ended goes */
    CHECK(edrecover_take(o, &r) == 0);
    edrecover_stop(o, false);
    CHECK(files(L".lock") == 0);
}

TEST(drop_after_put_with_file) {
    EdRecover *e = edrecover_start(dir);
    edrecover_put(e, 1, make(L"", "x"));
    edrecover_flush(e, 5000);
    edrecover_stop(e, true);
    e = edrecover_start(dir);
    EdRecord **r = NULL;
    int n = edrecover_take(e, &r);
    CHECK(n == 1);
    for (int i = 0; i < 20 && n; i++) {    /* the delete can come before the write or after it: the file goes always */
        EdRecord *a = make(L"", "x");
        if (!i) a->file = w_dup(r[0]->file);
        edrecover_put(e, 1, a);
    }
    edrecover_drop(e, 1);
    CHECK(edrecover_flush(e, 5000));
    CHECK(files(L".cqr") == 0);
    free_all(r, n);
    edrecover_stop(e, false);
}

/* The first copy that replaces a file of an earlier run can't be written: the old file stays, and goes with the next one. */
TEST(failed_put_keeps_then_removes_old_file) {
    EdRecover *e = edrecover_start(dir);
    edrecover_put(e, 1, make(L"", "x"));
    edrecover_flush(e, 5000);
    edrecover_stop(e, true);
    e = edrecover_start(dir);
    EdRecord **r = NULL;
    int n = edrecover_take(e, &r);
    CHECK(n == 1);
    wchar_t block[ADDR_MAX];                /* a folder with the name of the temporary file stops the write */
    if (n) {
        wcscpy(block, r[0]->file);
        wchar_t *end = wcsrchr(block, L'-');
        wcscpy(end, L"-5.tmp");
        CHECK(plat_make_dirs(block) == PLAT_ERR_SUCCESS);
        EdRecord *a = make(L"", "x");
        a->file = w_dup(r[0]->file);
        edrecover_put(e, 5, a);
        CHECK(edrecover_flush(e, 5000) && edrecover_failed(e) && files(L".cqr") == 1);
        CHECK(plat_remove_dir(block));
        edrecover_put(e, 5, make(L"", "x2"));
        CHECK(edrecover_flush(e, 5000) && !edrecover_failed(e) && files(L".cqr") == 1);
        edrecover_drop(e, 5);
        CHECK(edrecover_flush(e, 5000) && files(L".cqr") == 0);
    }
    free_all(r, n);
    edrecover_stop(e, false);
}

/* The child: it has two documents with changes, tells that they are on the disk, and waits for its end. */
static int child(const wchar_t *folder) {
    EdRecover *e = edrecover_start(folder);
    if (!e) return 2;
    edrecover_put(e, 1, make(L"C:\\a.txt", "first text"));
    edrecover_put(e, 2, make(L"", "second text"));
    if (!edrecover_flush(e, 5000)) return 3;
    fputs("ready\n", stdout);
    fflush(stdout);
    for (int i = 0;; i++) {   /* it writes until the kill */
        char t[64];
        snprintf(t, sizeof t, "second text %d", i);
        edrecover_put(e, 2, make(L"", t));
        edrecover_flush(e, 1000);
    }
}

TEST(killed) {
    for (int round = 0; round < 5; round++) {
        PlatFile *rd = NULL, *wr = NULL;
        CHECK(plat_pipe(&rd, &wr, 4096, false, true));
        wchar_t cmd[ADDR_MAX * 2];
        int k = 0;
        cmd[0] = 0;
        win_arg_append(cmd, countof(cmd), &k, self);
        win_arg_append(cmd, countof(cmd), &k, L"--child");
        win_arg_append(cmd, countof(cmd), &k, dir);
        PlatProcSpec spec = { .exe = self, .cmdline = cmd, .flags = PLAT_PROC_NO_WINDOW | PLAT_PROC_INHERIT, .std_out = wr };
        PlatProc *p = plat_proc_start(&spec);
        plat_file_close(wr);
        CHECK(p != NULL);
        if (!p) { plat_file_close(rd); return; }
        char b[8];
        CHECK(plat_file_read_all(rd, b, 5));
        plat_sleep(5 + (uint32_t)round * 7);
        plat_proc_kill_tree(p, 9);
        uint32_t code = 0;
        for (int i = 0; i < 500 && !plat_proc_exit_code(p, &code); i++) plat_sleep(10);
        uint32_t pid = plat_proc_id(p);        /* the exit code comes before the end of the process */
        for (int i = 0; i < 500 && plat_process_alive(pid); i++) plat_sleep(10);
        plat_proc_free(p);
        plat_file_close(rd);
        EdRecover *e = edrecover_start(dir);
        EdRecord **r = NULL;
        int n = edrecover_take(e, &r);
        CHECK(n == 2);
        int one = 0, two = 0;
        for (int i = 0; i < n; i++) {
            one += !strcmp(r[i]->text, "first text");
            two += !strncmp(r[i]->text, "second text", 11);
            edrecover_forget(e, r[i]);
        }
        CHECK(one == 1 && two == 1);
        free_all(r, n);
        edrecover_stop(e, false);
        CHECK(files(L".cqr") == 0 && files(L".tmp") == 0);
    }
}

int main(int argc, char **argv) {
    if (argc == 3 && !strcmp(argv[1], "--child")) {
        wchar_t folder[ADDR_MAX];
        w_from_u8(folder, ADDR_MAX, argv[2], -1);
        return child(folder);
    }
    plat_exe_path(self, ADDR_MAX);
    fx_begin(L"edrecover");
    fx_path(dir, L"recover");
    RUN(bytes);
    RUN(jobs);
    RUN(drop_after_put_with_file);
    RUN(failed_put_keeps_then_removes_old_file);
    RUN(killed);
    fx_end();
    return TEST_EXIT();
}
