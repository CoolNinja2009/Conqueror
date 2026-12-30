/* The media library: the groups (libgroup.c), and the scan, the cache and the updates (library.c), in disposable folders. */
#include "test.h"
#include "library.h"
#include "db.h"
#include "util.h"
#include <stdlib.h>

#define MIN 60000LL

static void wake(void) {}

/* ---- groups ---- */

static LibItem *all[64];
static int      n_all;

static void video(const wchar_t *rel, int64_t ms, uint64_t mtime) {
    wchar_t p[512] = L"V:" FX_SEP L"Lib" FX_SEP;
    wcscat(p, rel);
    LibItem *it = lib_item_new(p, 6, false, 1, mtime, 0, NULL, ms, true);
    if (it) all[n_all++] = it;
}

static void song(const wchar_t *rel, const char *artist, const char *album_artist, const char *album, const char *title, int track, int year) {
    wchar_t p[512] = L"V:" FX_SEP L"Lib" FX_SEP;
    wcscat(p, rel);
    LibTags t = { .track = track, .year = year };
    strcpy(t.artist, artist), strcpy(t.album_artist, album_artist), strcpy(t.album, album), strcpy(t.title, title);
    LibItem *it = lib_item_new(p, 6, true, 1, (uint64_t)track, 0, &t, 3 * MIN, true);
    if (it) all[n_all++] = it;
}

static LibSnap *snap(void) {
    LibSnap *s = lib_snap_new(all, n_all);
    for (int i = 0; i < n_all; i++) lib_item_drop(all[i]);   /* the snapshot has its own references */
    n_all = 0;
    CHECK(s != NULL);
    return s;
}

#define STR(a, b) do { const char *a_ = (a); CHECK(!strcmp(a_, (b))); if (strcmp(a_, (b))) printf("    \"%s\" is not \"%s\"\n", a_, (b)); } while (0)

TEST(films_and_clips) {
    video(L"The Zebra Line (2011).mkv", 90 * MIN, 5);
    video(L"Alpha.Road.2015.1080p.mkv", -1, 9);
    video(L"Movie 10.mkv", 80 * MIN, 1);                  /* a plain name, long */
    video(L"Movie 2.mkv", 80 * MIN, 2);
    video(L"VID_20240611_181500.mp4", 1 * MIN, 3);
    video(L"song video 1080p.mp4", 4 * MIN, 4);           /* a tag, but short */
    video(L"unknown length.mp4", -1, 6);
    video(L"Alpha.Road.2015-trailer.mp4", 2 * MIN, 7);    /* not for the library */
    CHECK(n_all == 7);
    LibSnap *s = snap();
    CHECK(s->film_count == 4 && s->clip_count == 3 && s->episode_count == 0);
    STR(s->films[0]->title, "Alpha Road");
    STR(s->films[1]->title, "Movie 2");                   /* 2 before 10 */
    STR(s->films[2]->title, "Movie 10");
    STR(s->films[3]->title, "The Zebra Line");            /* "the" does not count */
    CHECK(s->films_new[0] == 0 && s->films_new[1] == 3);
    lib_snap_drop(s);
}

TEST(series_and_seasons) {
    video(L"Night Desk" FX_SEP L"Season 2" FX_SEP L"Night Desk S02E01.mkv", 20 * MIN, 1);
    video(L"Night Desk" FX_SEP L"Season 1" FX_SEP L"night.desk.s01e10.mkv", 20 * MIN, 1);
    video(L"Night Desk" FX_SEP L"Season 1" FX_SEP L"Night Desk S01E02.mkv", 20 * MIN, 1);
    video(L"Night Desk" FX_SEP L"Specials" FX_SEP L"Night Desk S00E01.mkv", 20 * MIN, 8);
    video(L"Orbit 1978 S01E01.mkv", 20 * MIN, 1);         /* one name, two years */
    video(L"Orbit 2003 S01E01.mkv", 20 * MIN, 1);
    video(L"Tide (2015)" FX_SEP L"Season 1" FX_SEP L"Tide S01E01.mkv", 20 * MIN, 1);
    video(L"other" FX_SEP L"Tide S01E02.mkv", 20 * MIN, 1);   /* no year: the same series */
    LibSnap *s = snap();
    CHECK(s->series_count == 4 && s->episode_count == 8 && s->film_count == 0 && s->clip_count == 0);
    const LibSeries *a = &s->series[0];
    STR(a->title, "Night Desk");                          /* the spelling of most files */
    CHECK(a->seasons == 3 && a->count == 4 && s->series_new[0] == 0);
    CHECK(s->seasons[a->first_season].number == 1 && s->seasons[a->first_season].count == 2);
    CHECK(s->seasons[a->first_season + 1].number == 2 && s->seasons[a->first_season + 2].number == 0);
    CHECK(s->episodes[a->first]->episode == 2 && s->episodes[a->first + 1]->episode == 10);
    CHECK(s->series[1].year == 1978 && s->series[2].year == 2003);
    CHECK(s->series[3].count == 2 && s->series[3].year == 2015);
    lib_snap_drop(s);
}

TEST(artists_and_albums) {
    song(L"a" FX_SEP L"2.mp3", "Marrow Lane", "", "Copper Weather", "Old Wire", 2, 2018);
    song(L"a" FX_SEP L"1.mp3", "Marrow Lane feat. Ines Falk", "", "Copper Weather", "Rain Meter", 1, 2018);
    song(L"b" FX_SEP L"CD 1" FX_SEP L"1.mp3", "marrow lane", "", "Attic", "One", 1, 2012);
    song(L"b" FX_SEP L"CD 2" FX_SEP L"1.mp3", "Marrow Lane", "", "Attic", "Two", 2, 2012);
    song(L"c" FX_SEP L"1.mp3", "Ines Falk", "", "Summer Mix", "x", 1, 0);
    song(L"c" FX_SEP L"2.mp3", "The Boats", "", "Summer Mix", "y", 2, 0);
    song(L"d" FX_SEP L"1.mp3", "Ines Falk; The Boats", "Ines Falk", "Kites", "Up", 1, 2020);
    song(L"loose.mp3", "Ines Falk", "", "", "Loose", 0, 0);
    song(L"plain name.mp3", "", "", "", "", 0, 0);        /* no tags at all */
    LibSnap *s = snap();
    CHECK(s->artist_count == 4 && s->song_count == 9);
    STR(s->artists[0].name, "Ines Falk");
    CHECK(s->artists[0].albums == 2 && s->artists[0].songs == 2);
    STR(s->albums[s->artists[0].first_album].title, "Kites");
    STR(s->albums[s->artists[0].first_album + 1].title, "");   /* songs without an album come last */
    STR(s->artists[1].name, "Marrow Lane");
    CHECK(s->artists[1].albums == 2 && s->artists[1].songs == 4);
    const LibAlbum *attic = &s->albums[s->artists[1].first_album];
    STR(attic->title, "Attic");                           /* 2012 before 2018, and the two discs are one album */
    CHECK(attic->count == 2 && attic->length_ms == 6 * MIN && attic->year == 2012);
    STR(s->songs[attic[1].first]->title, "Rain Meter");   /* by track */
    STR(s->artists[2].name, "Various artists");
    STR(s->artists[3].name, "");
    STR(s->songs[s->albums[s->artists[3].first_album].first]->title, "plain name");
    lib_snap_drop(s);
}

TEST(empty_group) {
    LibSnap *s = snap();
    CHECK(s->count == 0 && s->film_count == 0 && s->artist_count == 0);
    lib_snap_keep(s);
    lib_snap_drop(s);
    lib_snap_drop(s);
    lib_snap_drop(NULL);
}

/* ---- the scan ---- */

static void start(void) {
    wchar_t dir[MAX_PATH * 2];
    fx_path(dir, L"state");
    CreateDirectoryW(dir, NULL);
    SetEnvironmentVariableW(L"CONQUEROR_STATE_DIR", dir);
    db_open();
    library_load(wake);
    library_test_quiet_ms(60);
}
static void stop(void) { library_free(); db_close(); }

/* Waits until the library has this many items, and the worker has nothing to do. */
static LibSnap *wait_count(int count) {
    for (int i = 0; i < 1000; i++) {
        LibSnap *s = library_take();
        LibStatus st = library_status();
        if (s && s->count == count && !st.reading && !st.loading) return s;
        lib_snap_drop(s);
        Sleep(10);
    }
    LibSnap *s = library_take();
    printf("    the library has %d items, not %d\n", s ? s->count : -1, count);
    CHECK(!"the library is ready in 10 seconds");
    return s;
}

static bool has(const LibSnap *s, const wchar_t *leaf) {
    for (int i = 0; s && i < s->count; i++) if (!_wcsicmp(path_leaf(s->items[i]->path), leaf)) return true;
    return false;
}

static void fixture(void) {
    fx_dir(L"media");
    fx_dir(L"media" FX_SEP L"Show");
    fx_dir(L"media" FX_SEP L"Show" FX_SEP L"Season 1");
    fx_file(L"media" FX_SEP L"Show" FX_SEP L"Season 1" FX_SEP L"Show S01E01.mkv", "1");
    fx_file(L"media" FX_SEP L"Show" FX_SEP L"Season 1" FX_SEP L"Show S01E02.mkv", "2");
    fx_file(L"media" FX_SEP L"Film (2001).mp4", "3");
    fx_file(L"media" FX_SEP L"notes.txt", "4");
    fx_file(L"media" FX_SEP L"code.ts", "let a = 1");     /* TypeScript, not a video */
    fx_dir(L"media" FX_SEP L"Sample");
    fx_file(L"media" FX_SEP L"Sample" FX_SEP L"Film (2001).mp4", "5");
    fx_dir(L"music");
    fx_dir(L"music" FX_SEP L"Ana");
    fx_dir(L"music" FX_SEP L"Ana" FX_SEP L"First");
    fx_file(L"music" FX_SEP L"Ana" FX_SEP L"First" FX_SEP L"01 - Song.mp3", "6");
}

TEST(folders_of_the_library) {
    wchar_t media[MAX_PATH * 2], season[MAX_PATH * 2], root[MAX_PATH * 2], got[LIB_PATH];
    fx_path(media, L"media"), fx_path(season, L"media" FX_SEP L"Show");
    wcscpy(root, media);
    *wcsrchr(root, FX_SEP[0]) = 0;
    start();
    CHECK(library_folders() == 0);
    library_open();
    CHECK(!library_status().loading);                     /* no folder: nothing to wait for */
    CHECK(library_add_folder(season) == LIB_ADD_OK);
    CHECK(library_add_folder(season) == LIB_ADD_THERE);
    CHECK(library_add_folder(media) == LIB_ADD_OK);       /* it contains the first one */
    CHECK(library_folders() == 1);
    CHECK(library_add_folder(season) == LIB_ADD_THERE);
    CHECK(library_add_folder(L"") == LIB_ADD_BAD);
    CHECK(library_add_folder(L"sftp://server/films") == LIB_ADD_BAD);
    CHECK(library_folder(0, got, NULL) && !wcscmp(got, media));
    lib_snap_drop(wait_count(3));
    library_remove_folder(0);
    CHECK(library_folders() == 0);
    lib_snap_drop(wait_count(0));
    stop();
}

TEST(scan_and_updates) {
    wchar_t media[MAX_PATH * 2], music[MAX_PATH * 2], a[MAX_PATH * 2], b[MAX_PATH * 2];
    fx_path(media, L"media"), fx_path(music, L"music");
    int before = library_test_reads();
    start();
    library_add_folder(media);
    library_add_folder(music);
    LibSnap *s = wait_count(4);
    CHECK(s->film_count == 1 && s->series_count == 1 && s->episode_count == 2 && s->song_count == 1 && s->clip_count == 0);
    STR(s->artists[0].name, "Ana");                       /* a file without tags: the folders tell it */
    STR(s->albums[0].title, "First");
    lib_snap_drop(s);
    int reads = library_test_reads();
    CHECK(reads == before + 4);

    fx_file(L"media" FX_SEP L"New Film (2020).mkv", "new");
    s = wait_count(5);
    CHECK(s->film_count == 2);
    lib_snap_drop(s);
    CHECK(library_test_reads() == reads + 1);             /* only the new file */

    fx_path(a, L"media" FX_SEP L"Show"), fx_path(b, L"media" FX_SEP L"Other Show");
    CHECK(MoveFileW(a, b));
    for (int i = 0; i < 500; i++) {                       /* the same number of items */
        s = library_take();
        if (s->count == 5 && wcsstr(s->episodes[0]->path, L"Other Show")) break;
        lib_snap_drop(s);
        s = NULL;
        Sleep(10);
    }
    CHECK(s && s->episode_count == 2);
    lib_snap_drop(s);

    fx_path(a, L"media" FX_SEP L"Other Show" FX_SEP L"Season 1" FX_SEP L"Show S01E01.mkv");
    DeleteFileW(a);
    s = wait_count(4);
    CHECK(!has(s, L"Show S01E01.mkv") && has(s, L"Show S01E02.mkv"));
    lib_snap_drop(s);

    fx_path(a, L"media" FX_SEP L"Other Show");
    fx_remove_tree(a);
    s = wait_count(2 + 0 + 1);
    CHECK(s->series_count == 0);
    lib_snap_drop(s);
    stop();
}

#ifdef _WIN32
/* "Free up space" changes only the attributes. The item must know it, or the UI opens the file and downloads it. */
TEST(file_becomes_online_only) {
    wchar_t dir[MAX_PATH * 2], p[MAX_PATH * 2];
    fx_dir(L"cloud");
    fx_file(L"cloud" FX_SEP L"Away (2001).mp4", "1");
    fx_path(dir, L"cloud"), fx_path(p, L"cloud" FX_SEP L"Away (2001).mp4");
    start();
    library_add_folder(dir);                              /* the tests before left 3 files */
    lib_snap_drop(wait_count(3 + 1));
    CHECK(SetFileAttributesW(p, FILE_ATTRIBUTE_OFFLINE));
    fx_file(L"cloud" FX_SEP L"New (2004).mp4", "2");
    lib_snap_drop(wait_count(3 + 2));
    library_rescan();
    bool offline = false;
    for (int i = 0; i < 500 && !offline; i++) {
        LibSnap *s = library_take();
        for (int k = 0; s && k < s->count; k++) offline |= !wcscmp(s->items[k]->path, p) && (s->items[k]->attrs & FILE_ATTRIBUTE_OFFLINE);
        lib_snap_drop(s);
        Sleep(10);
    }
    CHECK(offline);
    library_remove_folder(library_folders() - 1);
    lib_snap_drop(wait_count(3));
    stop();
}
#endif

/* A scan does not go into a hidden folder, so a change below one must not add a file either. */
TEST(change_in_hidden_folder) {
    wchar_t films[MAX_PATH * 2], p[MAX_PATH * 2];
    fx_dir(L"films");
    fx_dir(L"films" FX_SEP L".Trash");
    fx_dir(L"films" FX_SEP L".Trash" FX_SEP L"Deep");
    fx_file(L"films" FX_SEP L"Plain (2001).mp4", "1");
    fx_path(films, L"films"), fx_path(p, L"films" FX_SEP L".Trash");
    SetFileAttributesW(p, FILE_ATTRIBUTE_HIDDEN);         /* Linux: the dot hides it */
    start();
    library_add_folder(films);                            /* the tests before left 3 files */
    lib_snap_drop(wait_count(3 + 1));
    fx_file(L"films" FX_SEP L".Trash" FX_SEP L"Deep" FX_SEP L"Gone (2002).mp4", "2");
    fx_dir(L"films" FX_SEP L".Trash" FX_SEP L"More");
    fx_file(L"films" FX_SEP L".Trash" FX_SEP L"More" FX_SEP L"Also Gone (2003).mp4", "3");
    Sleep(400);                                           /* the first change is read now */
    fx_file(L"films" FX_SEP L"Seen (2004).mp4", "4");
    LibSnap *s = wait_count(3 + 2);
    CHECK(has(s, L"Seen (2004).mp4") && !has(s, L"Gone (2002).mp4") && !has(s, L"Also Gone (2003).mp4"));
    lib_snap_drop(s);
    library_remove_folder(library_folders() - 1);
    lib_snap_drop(wait_count(3));
    stop();
}

TEST(cache_and_damage) {
    wchar_t cache[MAX_PATH * 2], added[MAX_PATH * 2];
    fx_path(cache, L"state" FX_SEP L"library.cache");
    CHECK(GetFileAttributesW(cache) != INVALID_FILE_ATTRIBUTES);
    fx_file(L"media" FX_SEP L"While Closed (1999).avi", "x");
    int reads = library_test_reads();
    start();
    CHECK(library_folders() == 2);
    library_open();
    lib_snap_drop(wait_count(4));
    CHECK(library_test_reads() == reads + 1);             /* the others come from the cache */
    stop();

    HANDLE h = CreateFileW(cache, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    CHECK(h != INVALID_HANDLE_VALUE);
    DWORD w;
    SetFilePointer(h, 40, NULL, FILE_BEGIN);
    WriteFile(h, "\xFF\xFF\xFF\xFF", 4, &w, NULL);
    CloseHandle(h);
    reads = library_test_reads();
    start();
    library_open();
    lib_snap_drop(wait_count(4));
    CHECK(library_test_reads() == reads + 4);             /* a damaged file: all again */
    stop();
    fx_path(added, L"media" FX_SEP L"While Closed (1999).avi");
    DeleteFileW(added);
}

TEST(folder_goes_away) {
    wchar_t music[MAX_PATH * 2], away[MAX_PATH * 2], name[LIB_PATH];
    fx_path(music, L"music"), fx_path(away, L"music away");
    CHECK(MoveFileW(music, away));
    start();
    library_open();
    LibSnap *s = wait_count(2);
    CHECK(s->song_count == 0);
    lib_snap_drop(s);
    bool gone = false;
    CHECK(library_folder(1, name, &gone) && gone);
    int reads = library_test_reads();
    CHECK(MoveFileW(away, music));
    library_open();                                       /* as when the view opens, or a drive comes */
    s = wait_count(3);
    CHECK(s->song_count == 1);
    CHECK(library_test_reads() == reads);                 /* its items stayed in the cache */
    CHECK(library_folder(1, name, &gone) && !gone);
    lib_snap_drop(s);
    stop();
}

int main(void) {
    fx_begin(L"library");
    RUN(films_and_clips);
    RUN(series_and_seasons);
    RUN(artists_and_albums);
    RUN(empty_group);
    fixture();
    RUN(folders_of_the_library);
    RUN(scan_and_updates);
#ifdef _WIN32
    RUN(file_becomes_online_only);
#endif
    RUN(change_in_hidden_folder);
    RUN(cache_and_damage);
    RUN(folder_goes_away);
    fx_end();
    return TEST_EXIT();
}
