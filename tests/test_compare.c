/* test_compare.c: folder compare and the sync plan (compare.c), duplicates (dupes.c), the disk map layout
 * (diskmap.c). Fixtures under %TEMP%. */
#include "test.h"
#include <math.h>
#include <stdlib.h>
#include "../src/compare.h"
#include "../src/diskmap.h"
#include "../src/dupes.h"

static void set_time(const wchar_t *rel, int64_t seconds_ago) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, rel);
    HANDLE h = CreateFileW(p, FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    ULARGE_INTEGER u = { .LowPart = now.dwLowDateTime, .HighPart = now.dwHighDateTime };
    u.QuadPart -= (uint64_t)seconds_ago * 10000000ull;
    FILETIME t = { u.LowPart, u.HighPart };
    SetFileTime(h, NULL, NULL, &t);
    CloseHandle(h);
}

static const CmpItem *find(const CmpResult *r, const wchar_t *rel) {
    for (int i = 0; i < r->count; i++)
        if (!_wcsicmp(r->items[i].rel, rel)) return &r->items[i];
    return NULL;
}

static void make_trees(void) {
    fx_dir(L"L");
    fx_dir(L"R");
    fx_file(L"L\\same.txt", "same");
    fx_file(L"R\\same.txt", "same");
    fx_file(L"L\\left_only.txt", "x");
    fx_file(L"R\\right_only.txt", "y");
    fx_file(L"L\\newer.txt", "new text");
    fx_file(L"R\\newer.txt", "old");
    fx_file(L"L\\older.txt", "a");
    fx_file(L"R\\older.txt", "bb");
    fx_file(L"L\\content.txt", "abcd");   /* same size and time, other bytes */
    fx_file(L"R\\content.txt", "abce");
    fx_dir(L"L\\sub");
    fx_dir(L"R\\sub");
    fx_file(L"L\\sub\\deep.txt", "deep");
    fx_dir(L"L\\onlydir");
    fx_file(L"L\\onlydir\\in.txt", "in");
    fx_dir(L"L\\type");
    fx_file(L"R\\type", "file");
    set_time(L"L\\same.txt", 3600);
    set_time(L"R\\same.txt", 3600);
    set_time(L"L\\newer.txt", 10);
    set_time(L"R\\newer.txt", 7200);
    set_time(L"L\\older.txt", 7200);
    set_time(L"R\\older.txt", 10);
    set_time(L"L\\content.txt", 600);
    set_time(L"R\\content.txt", 600);
}

TEST(compare_states) {
    make_trees();
    wchar_t l[MAX_PATH * 2], r[MAX_PATH * 2];
    fx_path(l, L"L");
    fx_path(r, L"R");
    CmpResult res;
    CHECK(cmp_run(l, r, 0, NULL, NULL, NULL, &res));
    const CmpItem *it;
    CHECK((it = find(&res, L"same.txt")) && it->state == CMP_SAME);
    CHECK((it = find(&res, L"left_only.txt")) && it->state == CMP_LEFT_ONLY);
    CHECK((it = find(&res, L"right_only.txt")) && it->state == CMP_RIGHT_ONLY);
    CHECK((it = find(&res, L"newer.txt")) && it->state == CMP_LEFT_NEWER);
    CHECK((it = find(&res, L"older.txt")) && it->state == CMP_RIGHT_NEWER);
    CHECK((it = find(&res, L"content.txt")) && it->state == CMP_SAME);   /* size and time only */
    CHECK((it = find(&res, L"sub\\deep.txt")) && it->state == CMP_LEFT_ONLY);
    CHECK((it = find(&res, L"onlydir")) && it->state == CMP_LEFT_ONLY && it->ldir);
    CHECK(!find(&res, L"onlydir\\in.txt"));   /* a folder on one side is one row */
    CHECK((it = find(&res, L"type")) && it->state == CMP_TYPE);
    CHECK(!find(&res, L"sub"));                /* a folder on both sides has no row */
    cmp_free(&res);

    CHECK(cmp_run(l, r, CMP_CONTENT, NULL, NULL, NULL, &res));
    CHECK((it = find(&res, L"content.txt")) && it->state == CMP_DIFFERENT);
    CHECK((it = find(&res, L"same.txt")) && it->state == CMP_SAME);
    cmp_free(&res);

    wchar_t missing[MAX_PATH * 2];
    fx_path(missing, L"nothing");
    CHECK(!cmp_run(l, missing, 0, NULL, NULL, NULL, &res));
    CHECK(res.count == 0);
}

#ifdef _WIN32
/* A link on one side hides its name on both sides: a mirror must not delete the real folder of the other side. */
TEST(compare_links_left_out) {
    fx_dir(L"J");
    fx_dir(L"J\\l");
    fx_dir(L"J\\r");
    fx_dir(L"J\\target");
    fx_dir(L"J\\r\\x");
    fx_file(L"J\\r\\x\\keep.txt", "k");
    wchar_t link[MAX_PATH * 2], target[MAX_PATH * 2], cmd[MAX_PATH * 8];
    fx_path(link, L"J\\l\\x");
    fx_path(target, L"J\\target");
    _snwprintf(cmd, MAX_PATH * 8, L"cmd.exe /d /c mklink /J \"%ls\" \"%ls\" >nul 2>nul", link, target);
    CHECK(_wsystem(cmd) == 0);
    wchar_t l[MAX_PATH * 2], r[MAX_PATH * 2];
    fx_path(l, L"J\\l");
    fx_path(r, L"J\\r");
    CmpResult res;
    CHECK(cmp_run(l, r, 0, NULL, NULL, NULL, &res));
    CHECK(res.count == 0);
    cmp_free(&res);
}
#endif

TEST(compare_modes_and_plan) {
    wchar_t l[MAX_PATH * 2], r[MAX_PATH * 2];
    fx_path(l, L"L");
    fx_path(r, L"R");
    CmpResult res;
    CHECK(cmp_run(l, r, CMP_CONTENT, NULL, NULL, NULL, &res));
    const CmpItem *it = find(&res, L"right_only.txt");
    CHECK(it && cmp_default(it, CMP_UPDATE_RIGHT) == CMP_NONE);
    CHECK(it && cmp_default(it, CMP_MIRROR_RIGHT) == CMP_DEL_RIGHT);
    CHECK(it && cmp_default(it, CMP_TWO_WAYS) == CMP_TO_LEFT);
    CHECK(it && !cmp_allowed(it, CMP_TO_RIGHT) && cmp_allowed(it, CMP_DEL_RIGHT));
    it = find(&res, L"older.txt");
    CHECK(it && cmp_default(it, CMP_UPDATE_RIGHT) == CMP_NONE);
    CHECK(it && cmp_default(it, CMP_MIRROR_RIGHT) == CMP_TO_RIGHT);
    CHECK(it && cmp_default(it, CMP_UPDATE_LEFT) == CMP_TO_LEFT);
    it = find(&res, L"content.txt");
    CHECK(it && cmp_default(it, CMP_TWO_WAYS) == CMP_NONE);
    CHECK(it && cmp_default(it, CMP_MIRROR_LEFT) == CMP_TO_LEFT);

    cmp_set_mode(&res, CMP_MIRROR_RIGHT);
    CmpPlan p;
    CHECK(cmp_plan(&res, l, r, &p));
    /* copies: left_only, newer, older, content, sub\deep, onlydir, type; deletes: right_only */
    CHECK(p.n_copy == 7);
    CHECK(p.deletes == 1);
    CHECK(p.n_recycle == 1 + 4);   /* right_only, and newer, older, content, type are replaced */
    bool deep = false;
    for (int i = 0; i < p.n_copy; i++) {
        if (!wcscmp(p.dst_name[i], L"deep.txt")) {
            wchar_t want[MAX_PATH * 2];
            fx_path(want, L"R\\sub");
            deep = !wcscmp(p.dst_dir[i], want);
        }
    }
    CHECK(deep);
    cmp_plan_free(&p);
    cmp_free(&res);
}

TEST(duplicates) {
    fx_dir(L"D");
    fx_dir(L"D\\x");
    fx_file(L"D\\a.txt", "hello world");
    fx_file(L"D\\x\\b.txt", "hello world");
    fx_file(L"D\\c.txt", "hello worle");   /* same size, other bytes */
    fx_file(L"D\\empty1.txt", "");
    fx_file(L"D\\empty2.txt", "");
    /* two large files that differ only at the end (past the first 64 KiB) */
    char *big = malloc(200001);
    for (int i = 0; i < 200000; i++) big[i] = (char)('a' + i % 26);
    big[200000] = 0;
    fx_file(L"D\\big1.bin", big);
    fx_file(L"D\\x\\big2.bin", big);
    big[199999] = 'Z';
    fx_file(L"D\\big3.bin", big);
    free(big);
    wchar_t p[MAX_PATH * 2], link[MAX_PATH * 2];
    fx_path(p, L"D\\a.txt");
    fx_path(link, L"D\\a_link.txt");
    CreateHardLinkW(link, p, NULL);   /* a second name of a.txt: not a duplicate */
    set_time(L"D\\x\\b.txt", 9000);

    wchar_t root[MAX_PATH * 2];
    fx_path(root, L"D");
    const wchar_t *roots[] = { root };
    DupResult r;
    CHECK(dup_run(roots, 1, 1, NULL, NULL, NULL, &r));
    CHECK(r.ngroups == 2);
    if (r.ngroups == 2) {
        DupGroup *g0 = &r.groups[0], *g1 = &r.groups[1];
        CHECK(g0->size == 200000 && g0->count == 2);   /* the largest waste first */
        CHECK(g1->size == 11 && g1->count == 2);
        CHECK(wcsstr(r.files[g1->first].path, L"b.txt") != NULL);   /* the oldest first */
        CHECK(r.waste == 200000 + 11);
    }
    dup_free(&r);

    uint64_t h1[2], h2[2];
    dup_hash("abc", 3, h1);
    dup_hash("abd", 3, h2);
    CHECK(h1[0] != h2[0] && h1[1] != h2[1]);
}

TEST(map_layout) {
    uint64_t sizes[] = { 600, 300, 60, 30, 10, 0 };
    MapRect out[6];
    MapRect area = { 10, 20, 400, 300 };
    diskmap_layout(sizes, 6, area, out);
    double total = 0;
    for (int i = 0; i < 6; i++) {
        double a = (double)out[i].w * out[i].h;
        total += a;
        CHECK(out[i].x >= area.x - 0.01f && out[i].y >= area.y - 0.01f);
        CHECK(out[i].x + out[i].w <= area.x + area.w + 0.01f && out[i].y + out[i].h <= area.y + area.h + 0.01f);
        if (i < 5) CHECK(fabs(a - 120000.0 * (double)sizes[i] / 1000.0) < 120000.0 * 0.01);
    }
    CHECK(out[5].w * out[5].h == 0);
    CHECK(fabs(total - 120000.0) < 1.0);
    for (int i = 0; i < 5; i++)   /* no overlap */
        for (int j = i + 1; j < 5; j++) {
            float ox = fminf(out[i].x + out[i].w, out[j].x + out[j].w) - fmaxf(out[i].x, out[j].x);
            float oy = fminf(out[i].y + out[i].h, out[j].y + out[j].h) - fmaxf(out[i].y, out[j].y);
            CHECK(ox <= 0.01f || oy <= 0.01f);
        }
}

/* The walks of compare and duplicates leave the bin of a volume out, but not a folder with that name deeper down. */
static void bins(void) {
#ifdef _WIN32
    CHECK(dupes_is_bin(L"C:\\", L"$RECYCLE.BIN"));
    CHECK(dupes_is_bin(L"C:\\", L"System Volume Information"));
    CHECK(!dupes_is_bin(L"C:\\data", L"$Recycle.Bin"));
    CHECK(!dupes_is_bin(L"C:\\", L"Photos"));
#else
    CHECK(dupes_is_bin(L"/", L".Trash-1000"));
    CHECK(!dupes_is_bin(L"/tmp/data", L".Trash"));
    CHECK(dupes_is_bin(L"/home/me/.local/share", L"Trash"));
    CHECK(!dupes_is_bin(L"/home/me", L"Trash"));
#endif
}

int main(void) {
    fx_begin(L"compare");
    RUN(compare_states);
    RUN(compare_modes_and_plan);
#ifdef _WIN32
    RUN(compare_links_left_out);
#endif
    RUN(duplicates);
    RUN(map_layout);
    RUN(bins);
    fx_end();
    return TEST_EXIT();
}
