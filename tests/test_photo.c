/* Ratings, picture sizes and photo dates (src/photo.c): the values from real files, the memory and the saved cache, a
 * change of the file, the two queues and the wait of a search. The pictures are made here, under %TEMP%. */
#include "test.h"
#include "db.h"
#include "photo.h"
#include "jpeghead.h"
#include "query.h"
#include "plat/plat_file.h"
#include "plat/plat_fsinfo.h"
#include "plat/plat_media.h"
#include "plat/plat_quick.h"
#include "plat/plat_sync.h"

#include <stdlib.h>

static void put32(unsigned char *p, int v) { memcpy(p, &v, 4); }

/* A 24-bit BMP of w x h, all gray. */
static void write_bmp(const wchar_t *path, int w, int h) {
    int row = (w * 3 + 3) & ~3, size = 54 + row * h;
    unsigned char *b = malloc((size_t)size);
    if (!b) return;
    memset(b, 128, (size_t)size);
    memset(b, 0, 54);
    b[0] = 'B'; b[1] = 'M';
    put32(b + 2, size);
    put32(b + 10, 54);
    put32(b + 14, 40);
    put32(b + 18, w);
    put32(b + 22, h);
    b[26] = 1;
    b[28] = 24;
    put32(b + 34, row * h);
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    DWORD wr;
    if (f != INVALID_HANDLE_VALUE) { WriteFile(f, b, (DWORD)size, &wr, NULL); CloseHandle(f); }
    free(b);
}

static void make_jpeg(wchar_t *path, const wchar_t *rel, int w, int h, const char *rating, const char *taken) {
    wchar_t bmp[MAX_PATH * 2];
    fx_path(bmp, L"source.bmp");
    fx_path(path, rel);
    write_bmp(bmp, w, h);
    CHECK(plat_image_write(bmp, path, PLAT_IMG_JPEG, w, h, 90));
    DeleteFileW(bmp);
    if (!rating && !taken) return;
    PlatProps *p = plat_props_open(path, true);
    CHECK(p != NULL);
    if (!p) return;
    if (rating) CHECK(plat_props_set(p, "System.Rating", rating));
    if (taken) CHECK(plat_props_set(p, "System.Photo.DateTaken", taken));
    CHECK(plat_props_commit(p));
    plat_props_close(p);
}

/* The key of a file, as the list has it. */
static bool key_of(const wchar_t *path, PhotoKey *k) {
    PlatFile *f = plat_file_open(path, PLAT_OPEN_ATTRS | PLAT_SHARE_ALL);
    PlatFileIndex x = { 0 };
    WIN32_FILE_ATTRIBUTE_DATA a = { 0 };
    bool ok = f && plat_file_index(f, &x) && GetFileAttributesExW(path, GetFileExInfoStandard, &a);
    if (f) plat_file_close(f);
    if (!ok) return false;
    k->vol = x.volume;
    k->id = x.index;
    k->size = (uint64_t)a.nFileSizeHigh << 32 | a.nFileSizeLow;
    k->mtime = (uint64_t)a.ftLastWriteTime.dwHighDateTime << 32 | a.ftLastWriteTime.dwLowDateTime;
    return true;
}

/* The frames of the app, until the file has its values. */
static bool shown(const PhotoKey *k, const wchar_t *path, PhotoInfo *out) {
    for (int i = 0; i < 1000; i++) {
        bool wait = false;
        photo_frame();
        if (photo_show(k, path, FILE_ATTRIBUTE_NORMAL, out) && photo_see(k, out, &wait) && !wait) return true;
        plat_sleep(10);
    }
    return false;
}

static void use_state(const wchar_t *rel) {
    wchar_t dir[MAX_PATH * 2];
    fx_dir(rel);
    fx_path(dir, rel);
    SetEnvironmentVariableW(L"CONQUEROR_STATE_DIR", dir);
}

TEST(kinds_and_texts) {
    CHECK(photo_kind(L"C:\\a\\IMG_1.JPG") == PHOTO_PICTURE && photo_kind(L"x.heic") == PHOTO_PICTURE);
    CHECK(photo_kind(L"x.CR2") == PHOTO_RAW && photo_kind(L"x.cr3") == PHOTO_RAW && photo_kind(L"x.nef") == PHOTO_RAW &&
          photo_kind(L"x.arw") == PHOTO_RAW && photo_kind(L"x.dng") == PHOTO_RAW);
    CHECK(photo_kind(L"x.mp4") == PHOTO_VIDEO && photo_kind(L"x.mp3") == PHOTO_AUDIO);
    CHECK(photo_kind(L"x.txt") == PHOTO_NO && photo_kind(L"jpg") == PHOTO_NO && photo_kind(L"a.jpg\\x") == PHOTO_NO);
    CHECK(photo_kind_u8("Jpeg") == PHOTO_PICTURE && photo_kind_u8("") == PHOTO_NO);
    static const int rating[] = { 0, 1, 12, 13, 25, 37, 38, 50, 62, 63, 75, 87, 88, 99 };
    static const int want[] = { 0, 1, 1, 2, 2, 2, 3, 3, 3, 4, 4, 4, 5, 5 };   /* the ranges of Windows */
    for (int i = 0; i < 14; i++) CHECK(photo_stars(rating[i]) == want[i]);
    char s[64];
    photo_stars_text(1, s, sizeof s);
    CHECK(!strcmp(s, "1 star"));
    photo_stars_text(4, s, sizeof s);
    CHECK(!strcmp(s, "4 stars"));
    photo_stars_text(0, s, sizeof s);
    CHECK(!s[0]);
    PhotoInfo p = { 0 };
    photo_dims_text(&p, s, sizeof s);
    CHECK(!s[0]);
    p.w = 6000, p.h = 4000;
    photo_dims_text(&p, s, sizeof s);
    CHECK(!strcmp(s, "6000 \xC3\x97 4000"));
}

TEST(values_of_a_file) {
    wchar_t jpg[MAX_PATH * 2], plain[MAX_PATH * 2], bad[MAX_PATH * 2];
    make_jpeg(jpg, L"rated.jpg", 64, 48, "75", "2024-07-01 18:30:05");
    make_jpeg(plain, L"plain.jpg", 20, 30, NULL, NULL);
    fx_file(L"bad.jpg", "this is not a picture");
    fx_path(bad, L"bad.jpg");
    PlatPhoto v;
    CHECK(plat_photo_read(jpg, true, false, &v));
    CHECK(photo_stars(v.rating) == 4 && v.w == 64 && v.h == 48);
    SYSTEMTIME st = { 2024, 7, 0, 1, 18, 30, 5, 0 }, utc;   /* the camera has no time zone: it is a local time */
    FILETIME ft = { 0 };
    TzSpecificLocalTimeToSystemTime(NULL, &st, &utc);
    SystemTimeToFileTime(&utc, &ft);
    CHECK(v.taken == ((uint64_t)ft.dwHighDateTime << 32 | ft.dwLowDateTime));
    CHECK(plat_photo_read(plain, true, false, &v));
    CHECK(v.rating == 0 && v.w == 20 && v.h == 30 && v.taken == 0);
    wchar_t turned[2][MAX_PATH * 2];   /* a photo on its side: the size is the one that the user sees */
    make_jpeg(turned[0], L"turned.jpg", 64, 48, NULL, NULL);
    fx_path(turned[1], L"turned.tif");
    CHECK(plat_image_write(turned[0], turned[1], PLAT_IMG_TIFF, 64, 48, 0));
    for (int i = 0; i < 2; i++) {
        PlatProps *p = plat_props_open(turned[i], true);
        bool set = p && plat_props_set(p, "System.Photo.Orientation", "6") && plat_props_commit(p);
        plat_props_close(p);
        if (!set) continue;   /* Linux can't write the orientation */
        CHECK(plat_photo_read(turned[i], true, false, &v) && v.w == 48 && v.h == 64);
    }
    memset(&v, 0xCC, sizeof v);
    plat_photo_read(bad, true, false, &v);
    CHECK(v.rating == 0 && v.w == 0 && v.h == 0 && v.taken == 0);
}

/* The values of the list come from the fast reader of JPEG files. They must be the values of the system. */
TEST(the_fast_reader_agrees) {
    static const struct { const char *rating, *taken, *turn; } made[] = {
        { NULL, NULL, NULL }, { "1", NULL, NULL }, { "25", "2024-01-15 08:00:00", NULL }, { "50", NULL, "6" }, { "75", "2023-07-15 23:59:59", "8" },
        { "99", "1999-12-31 00:00:00", "3" }, { "60", NULL, "5" } };
    use_state(L"state-fast");
    CHECK(db_open() == DB_OK);
    for (int i = 0; i < (int)(sizeof made / sizeof *made); i++) {
        wchar_t rel[32], path[MAX_PATH * 2];
        _snwprintf(rel, 32, L"fast%d.jpg", i);
        make_jpeg(path, rel, 80, 60, made[i].rating, made[i].taken);
        if (made[i].turn) {
            PlatProps *p = plat_props_open(path, true);
            if (p && plat_props_set(p, "System.Photo.Orientation", made[i].turn)) plat_props_commit(p);
            plat_props_close(p);
        }
        PlatPhoto v;
        PhotoKey k;
        PhotoInfo f = { 0 };
        CHECK(plat_photo_read(path, true, false, &v));
        CHECK(key_of(path, &k) && shown(&k, path, &f));
        CHECK(f.stars == photo_stars(v.rating) && f.w == v.w && f.h == v.h && f.taken == v.taken);
    }
    photo_free();
    db_close();
}

TEST(cache_and_change) {
    use_state(L"state");
    CHECK(db_open() == DB_OK);
    wchar_t jpg[MAX_PATH * 2];
    fx_path(jpg, L"rated.jpg");
    PhotoKey k;
    PhotoInfo p;
    CHECK(key_of(jpg, &k));
    CHECK(shown(&k, jpg, &p) && p.stars == 4 && p.w == 64 && p.h == 48 && p.taken);
    int reads = photo_reads();
    CHECK(reads == 1);
    CHECK(shown(&k, jpg, &p) && photo_reads() == reads);          /* from the memory */

    photo_changed(jpg, photo_identity(jpg), 2);                   /* Conqueror wrote 2 stars: it shows before a read */
    bool wait = false;
    CHECK(photo_see(&k, &p, &wait) && p.stars == 2 && wait);
    CHECK(shown(&k, jpg, &p) && p.stars == 4 && photo_reads() == reads + 1);   /* the file has the last word */

    wchar_t swap[MAX_PATH * 2];                                   /* the write of Windows: a new file takes the place */
    fx_path(swap, L"swap.jpg");
    CopyFileW(jpg, swap, FALSE);
    PhotoKey old = photo_identity(jpg);
    CHECK(old.vol == k.vol && old.id == k.id);
    CHECK(MoveFileExW(swap, jpg, MOVEFILE_REPLACE_EXISTING));
    photo_changed(jpg, old, 5);
    CHECK(photo_see(&k, &p, &wait) && p.stars == 5 && wait);      /* the list still has the old ID */
    CHECK(key_of(jpg, &k) && shown(&k, jpg, &p) && p.stars == 4);
    reads = photo_reads() - 1;

    k.mtime++;                                                    /* another app wrote to the file */
    CHECK(photo_see(&k, &p, &wait) && p.stars == 4 && wait);      /* the old value shows until the read */
    CHECK(shown(&k, jpg, &p) && photo_reads() == reads + 2);
    k.mtime--;
    CHECK(shown(&k, jpg, &p));
    reads = photo_reads();
    photo_free();
    db_close();

    CHECK(db_open() == DB_OK);                                    /* the next run: no read */
    CHECK(shown(&k, jpg, &p) && p.stars == 4 && p.w == 64 && p.taken);
    CHECK(photo_reads() == reads || photo_reads() == 0);
    photo_clear();
    CHECK(photo_count() == 0 && !photo_see(&k, &p, NULL));
    photo_free();
    db_close();
    CHECK(db_open() == DB_OK);
    reads = photo_reads();
    CHECK(shown(&k, jpg, &p) && photo_reads() == reads + 1);      /* Clear thumbnails also cleared the saved values */
    photo_free();
    db_close();
}

TEST(online_only_files_are_not_read) {
    use_state(L"state-online");
    CHECK(db_open() == DB_OK);
    wchar_t jpg[MAX_PATH * 2];
    fx_path(jpg, L"rated.jpg");
    /* another app holds the file with no sharing: a read of it fails, and its values would not come */
    PhotoKey k;
    PhotoInfo p;
    CHECK(key_of(jpg, &k));
    for (int i = 0; i < 500; i++) {
        bool wait = true;
        photo_frame();
        photo_show(&k, jpg, FILE_ATTRIBUTE_OFFLINE, &p);
        if (photo_see(&k, &p, &wait) && !wait) break;
        plat_sleep(10);
    }
    CHECK(photo_see(&k, &p, NULL));                               /* it is known to have nothing more to read */
    photo_free();
    db_close();
}

TEST(a_folder_and_a_search) {
    use_state(L"state-many");
    CHECK(db_open() == DB_OK);
    enum { N = 60 };
    static wchar_t path[N][MAX_PATH * 2];
    static PhotoKey k[N];
    fx_dir(L"many");
    for (int i = 0; i < N; i++) {
        wchar_t rel[64], first[MAX_PATH * 2];
        _snwprintf(rel, 64, L"many\\p%02d.jpg", i);
        fx_path(path[i], rel);
        fx_path(first, i % 2 ? L"rated.jpg" : L"plain.jpg");
        CopyFileW(first, path[i], FALSE);
        CHECK(key_of(path[i], &k[i]));
    }
    photo_keep(7);
    for (int i = 0; i < N; i++) photo_bulk(7, &k[i], path[i], FILE_ATTRIBUTE_NORMAL);
    PhotoInfo p;
    for (int i = 0; i < 1000 && photo_waiting(); i++) { photo_frame(); photo_keep(7); plat_sleep(10); }
    int good = 0;
    for (int i = 0; i < N; i++) good += photo_see(&k[i], &p, NULL) && p.stars == (i % 2 ? 4 : 0) && p.w == (i % 2 ? 64 : 20);
    CHECK(good == N);

    int reads = photo_reads();
    CHECK(photo_wait(path[1], k[1].size, k[1].mtime, FILE_ATTRIBUTE_NORMAL, &p) && p.stars == 4);
    CHECK(photo_reads() == reads);                                /* a search uses what the folder read */
    wchar_t dir[MAX_PATH * 2];
    fx_path(dir, L"many");
    QueryItem it = { L"p03.jpg", 7, L"p03.jpg", 7, FILE_ATTRIBUTE_NORMAL, k[3].size, k[3].mtime, dir, (int)wcslen(dir) };
    CHECK(photo_query_stars(&it) == 4);
    it.name = it.rel = L"p03.txt";
    CHECK(photo_query_stars(&it) == -1);

    /* a tab that is gone: its files leave the queue */
    photo_clear();
    for (int i = 0; i < N; i++) photo_bulk(8, &k[i], path[i], FILE_ATTRIBUTE_NORMAL);
    for (int i = 0; i < 200 && photo_waiting(); i++) { photo_frame(); plat_sleep(10); }
    CHECK(photo_waiting() == 0);
    photo_free();
    db_close();
}

int main(void) {
    fx_begin(L"photo");
    bool os = plat_thread_os_begin(PLAT_APARTMENT_SINGLE);
    RUN(kinds_and_texts);
    RUN(values_of_a_file);
    RUN(the_fast_reader_agrees);
    RUN(cache_and_change);
    RUN(online_only_files_are_not_read);
    RUN(a_folder_and_a_search);
    if (os) plat_thread_os_end();
    fx_end();
    return TEST_EXIT();
}
