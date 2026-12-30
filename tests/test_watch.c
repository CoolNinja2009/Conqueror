/* Watch history: checkpoints across a restart, following a rename, a replaced file, session order, Mark watched,
 * Clear progress, Clear playback history, private playback and the labels. Fixtures and state.db live under
 * %TEMP%. */
#include "test.h"
#include "db.h"
#include "watch.h"
#include "recheck.h"
#include "util.h"

static void key_of(const wchar_t *rel, WatchKey *k) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, rel);
    if (!watch_identify(p, k)) { memset(k, 0, sizeof *k); wcscpy(k->path, p); }
}

static void restart(void) {
    db_close();
    watch_free();
    db_open();
    watch_load();
}

TEST(videos_by_extension) {
    CHECK(watch_is_video("mp4", 3));
    CHECK(watch_is_video("MKV", 3));
    CHECK(watch_is_video("webm", 4));
    CHECK(!watch_is_video("txt", 3));
    CHECK(!watch_is_video("", 0));
}

TEST(checkpoints_survive_a_restart) {
    fx_file(L"film.mp4", "0123456789");
    WatchKey k;
    key_of(L"film.mp4", &k);
    CHECK(k.has_id);
    WatchInfo w;
    CHECK(!watch_find(&k, &w));
    int64_t s = watch_begin(&k, "mpv");
    CHECK(s > 0);
    watch_checkpoint(s, &k, 24 * 60000, 90 * 60000, WATCH_PROGRESS);
    CHECK(watch_find(&k, &w) && w.position_ms == 24 * 60000 && w.duration_ms == 90 * 60000 && !w.completed);
    char label[64];
    watch_label(&w, label, sizeof label);
    CHECK(!strcmp(label, "24 of 90 minutes"));
    CHECK(watch_fraction(&w) > 0.26f && watch_fraction(&w) < 0.27f);
    restart();
    CHECK(watch_find(&k, &w) && w.position_ms == 24 * 60000);
    CHECK(watch_resume_ms(&w) == 24 * 60000);
    CHECK(watch_count() == 1);
}

TEST(a_rename_keeps_progress) {
    fx_file(L"old name.mkv", "abc");
    WatchKey a, b;
    key_of(L"old name.mkv", &a);
    int64_t s = watch_begin(&a, "vlc");
    watch_checkpoint(s, &a, 5000, 0, WATCH_PROGRESS);
    wchar_t from[MAX_PATH * 2], to[MAX_PATH * 2];
    fx_path(from, L"old name.mkv");
    fx_dir(L"moved");
    fx_path(to, L"moved\\New Name.mkv");
    CHECK(MoveFileW(from, to));
    key_of(L"moved\\New Name.mkv", &b);
    WatchInfo w;
    CHECK(watch_find(&b, &w) && w.position_ms == 5000 && w.duration_ms == -1);
    char label[64];
    watch_label(&w, label, sizeof label);
    CHECK(!strcmp(label, "5 seconds in"));
    /* the new path is what's kept: a search result (no ID) finds it there after a restart */
    restart();
    WatchKey byname = b;
    byname.has_id = false;
    byname.file_id = 0;
    CHECK(watch_find(&byname, &w) && w.position_ms == 5000);
}

static bool changes_job(sqlite3 *db, void *ctx) { *(int *)ctx = sqlite3_total_changes(db); return true; }
static int changes(void) { int n = -1; db_call(changes_job, &n); return n; }

/* Two names of one file on the screen: the row keeps its path, without a write for each frame, until that name is gone. */
TEST(two_names_of_one_file) {
    wchar_t a[MAX_PATH * 2], b[MAX_PATH * 2];
    fx_file(L"name1.mkv", "x");
    fx_path(a, L"name1.mkv");
    fx_path(b, L"name2.mkv");
    CHECK(CreateHardLinkW(b, a, NULL));
    WatchKey ka, kb;
    key_of(L"name1.mkv", &ka);
    key_of(L"name2.mkv", &kb);
    CHECK(ka.has_id && ka.file_id == kb.file_id);
    watch_checkpoint(watch_begin(&ka, "mpv"), &ka, 7000, 0, WATCH_PROGRESS);
    int before = changes();
    WatchInfo w;
    for (int i = 0; i < 50; i++) CHECK(watch_find(&kb, &w) && w.position_ms == 7000 && watch_find(&ka, NULL));
    CHECK(changes() == before);
    WatchKey only = kb;                                        /* by the path alone */
    only.has_id = false;
    only.file_id = 0;
    CHECK(!watch_find(&only, NULL));
    CHECK(DeleteFileW(a));
    Sleep(2100);
    CHECK(watch_find(&kb, NULL));
    CHECK(changes() == before + 1);
    CHECK(watch_find(&only, &w) && w.position_ms == 7000);
}

TEST(a_replaced_file_starts_again) {
    fx_file(L"ep1.mp4", "first");
    WatchKey k;
    key_of(L"ep1.mp4", &k);
    int64_t s = watch_begin(&k, "mpv");
    watch_checkpoint(s, &k, 60000, 120000, WATCH_PROGRESS);
    Sleep(20);
    fx_file(L"ep1.mp4", "a different, longer file");   /* same name, new contents */
    WatchKey k2;
    key_of(L"ep1.mp4", &k2);
    CHECK(!watch_find(&k2, NULL));
    s = watch_begin(&k2, "mpv");
    WatchInfo w;
    CHECK(watch_find(&k2, &w) && w.position_ms == 0);
}

TEST(an_older_session_loses) {
    fx_file(L"two players.mp4", "xy");
    WatchKey k;
    key_of(L"two players.mp4", &k);
    int64_t old = watch_begin(&k, "vlc");
    int64_t now = watch_begin(&k, "mpv");
    CHECK(now > old);
    watch_checkpoint(now, &k, 30000, 100000, WATCH_PROGRESS);
    watch_checkpoint(old, &k, 90000, 100000, WATCH_PROGRESS);   /* the old player closing late */
    WatchInfo w;
    CHECK(watch_find(&k, &w) && w.position_ms == 30000);
    watch_checkpoint(now, &k, 10000, 100000, WATCH_PROGRESS);   /* going back on purpose moves the bar back */
    CHECK(watch_find(&k, &w) && w.position_ms == 10000);
    restart();
    CHECK(watch_find(&k, &w) && w.position_ms == 10000);
    int64_t later = watch_begin(&k, "mpv");
    CHECK(later > now);   /* session numbers keep rising across a restart */
}

TEST(new_identity_with_same_fingerprint) {
    fx_file(L"replace by identity.mp4", "same length");
    fx_file(L"replacement.mp4", "new content");
    WatchKey original, replacement;
    key_of(L"replace by identity.mp4", &original);
    CHECK(original.has_id);
    int64_t s = watch_begin(&original, "mpv");
    uint64_t revision = watch_revision();
    watch_checkpoint(s, &original, 1400, 5000, WATCH_PROGRESS);
    CHECK(watch_revision() != revision);
    wchar_t source[MAX_PATH * 2], target[MAX_PATH * 2];
    fx_path(source, L"replacement.mp4");
    fx_path(target, L"replace by identity.mp4");
    HANDLE h = CreateFileW(source, FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    CHECK(h != INVALID_HANDLE_VALUE);
    if (h == INVALID_HANDLE_VALUE) return;
    FILETIME stamp = { (DWORD)original.mtime, (DWORD)(original.mtime >> 32) };
    CHECK(SetFileTime(h, NULL, NULL, &stamp));
    CloseHandle(h);
    CHECK(MoveFileExW(source, target, MOVEFILE_REPLACE_EXISTING));
    key_of(L"replace by identity.mp4", &replacement);
    CHECK(replacement.has_id && replacement.file_id != original.file_id);
    CHECK(replacement.size == original.size && replacement.mtime == original.mtime);
    CHECK(!watch_find(&replacement, NULL));
}

TEST(end_mark_and_clear) {
    fx_file(L"done.mp4", "123");
    WatchKey k;
    key_of(L"done.mp4", &k);
    int64_t s = watch_begin(&k, "mpv");
    watch_checkpoint(s, &k, 99000, 100000, WATCH_ENDED);
    WatchInfo w;
    CHECK(watch_find(&k, &w) && w.completed && w.position_ms == 100000);
    CHECK(watch_resume_ms(&w) == 0);   /* a watched video starts at the beginning */
    char label[64];
    watch_label(&w, label, sizeof label);
    CHECK(!strcmp(label, "Watched"));
    watch_clear(&k);
    CHECK(watch_find(&k, &w) && !watch_has_progress(&w));
    watch_checkpoint(s, &k, 50000, 100000, WATCH_PROGRESS);   /* the player still open can't undo Clear */
    CHECK(watch_find(&k, &w) && !watch_has_progress(&w));
    fx_file(L"never played.mp4", "4567");
    WatchKey m;
    key_of(L"never played.mp4", &m);
    watch_mark(&m);
    CHECK(watch_find(&m, &w) && w.completed && watch_fraction(&w) == 1);
    restart();
    CHECK(watch_find(&m, &w) && w.completed);
    CHECK(watch_find(&k, &w) && !watch_has_progress(&w));
}

TEST(clear_all_and_private) {
    fx_file(L"a.mp4", "a");
    WatchKey k;
    key_of(L"a.mp4", &k);
    int64_t s = watch_begin(&k, "mpv");
    watch_checkpoint(s, &k, 1000, 2000, WATCH_PROGRESS);
    CHECK(watch_count() > 0);
    watch_clear_all();
    CHECK(watch_count() == 0);
    watch_checkpoint(s, &k, 1500, 2000, WATCH_PROGRESS);   /* a session from before the clear */
    CHECK(!watch_find(&k, NULL));
    restart();
    CHECK(watch_count() == 0);
    watch_set_private(true);
    CHECK(watch_begin(&k, "mpv") == 0);
    watch_checkpoint(0, &k, 1000, 2000, WATCH_PROGRESS);
    CHECK(!watch_find(&k, NULL));
    restart();
    CHECK(watch_private());
    watch_set_private(false);
}

static int64_t play_to(const wchar_t *rel, int64_t at_s, int64_t len_s) {
    WatchKey k;
    key_of(rel, &k);
    int64_t s = watch_begin(&k, "mpv");
    watch_checkpoint(s, &k, at_s * 1000, len_s * 1000, WATCH_PROGRESS);
    Sleep(3);   /* the next one gets a later time */
    return s;
}

TEST(unfinished_for_home) {
    watch_clear_all();
    static WatchItem it[8];
    CHECK(watch_unfinished(it, 8) == 0);
    fx_file(L"First Film.mkv", "one");
    fx_file(L"second.mp4", "two");
    fx_file(L"short look.mp4", "three");
    fx_file(L"credits.mp4", "four");
    fx_file(L"clip.mp4", "five");
    play_to(L"First Film.mkv", 1200, 5400);
    play_to(L"second.mp4", 600, 5400);
    play_to(L"short look.mp4", 10, 5400);    /* less than 30 seconds and less than 5% */
    play_to(L"credits.mp4", 5200, 5400);     /* more than 95% */
    play_to(L"clip.mp4", 6, 60);             /* 10% of a short clip */
    int n = watch_unfinished(it, 8);
    CHECK(n == 3);
    CHECK(n == 3 && wcsstr(it[0].key.path, L"clip.mp4") && wcsstr(it[1].key.path, L"second.mp4"));
    CHECK(n == 3 && it[1].info.position_ms == 600000 && it[1].info.duration_ms == 5400000);
    CHECK(watch_unfinished(it, 2) == 2 && wcsstr(it[0].key.path, L"clip.mp4") && wcsstr(it[1].key.path, L"second.mp4"));

    /* Remove: the position stays, a restart keeps it removed, and a new playback brings it back */
    WatchKey second;
    WatchInfo w;
    key_of(L"second.mp4", &second);
    watch_hide(it[1].id);
    CHECK(watch_unfinished(it, 8) == 2);
    CHECK(watch_find(&second, &w) && w.position_ms == 600000);
    restart();
    CHECK(watch_unfinished(it, 8) == 2);
    int64_t s = play_to(L"second.mp4", 700, 5400);
    CHECK(watch_unfinished(it, 8) == 3 && wcsstr(it[0].key.path, L"second.mp4"));
    watch_hide(it[0].id);   /* while it plays: the next checkpoint of the same playback does not bring it back */
    watch_checkpoint(s, &second, 710000, 5400000, WATCH_PROGRESS);
    CHECK(watch_unfinished(it, 8) == 2);

    watch_clear_all();
    CHECK(watch_unfinished(it, 8) == 0);
    restart();
    CHECK(watch_unfinished(it, 8) == 0 && !db_has("watch.hidden"));
}

static void settle(int n) {   /* waits for all the results */
    static RecheckResult r[RECHECK_MAX];
    for (int ms = 0; ms < 5000; ms += 10) {
        int left = 0, got = recheck_results(r, RECHECK_MAX);
        for (int i = 0; i < got; i++) left += r[i].state == RECHECK_WAITS;
        if (got == n && !left) return;
        Sleep(10);
    }
}

TEST(recheck_finds_and_misses) {
    watch_clear_all();
    fx_dir(L"Season One");
    fx_file(L"Season One\\My Film.MKV", "abcdef");
    fx_file(L"gone.mp4", "x");
    fx_file(L"moves.mp4", "moving");
    play_to(L"Season One\\My Film.MKV", 100, 1000);
    play_to(L"gone.mp4", 100, 1000);
    play_to(L"moves.mp4", 100, 1000);
    wchar_t a[MAX_PATH * 2], b[MAX_PATH * 2];
    fx_path(a, L"gone.mp4");
    CHECK(DeleteFileW(a));
    fx_path(a, L"moves.mp4");
    fx_path(b, L"Season One\\Moved.mp4");
    CHECK(MoveFileW(a, b));
    static WatchItem it[8];
    static RecheckResult r[RECHECK_MAX];
    int n = watch_unfinished(it, 7);
    CHECK(n == 3);
    memset(&it[n], 0, sizeof it[n]);     /* a drive that is not there */
    it[n].id = 999;
    wcscpy(it[n].key.path, L"q:\\films\\away.mkv");
    recheck_ask(it, ++n);
    settle(n);
    CHECK(recheck_results(r, RECHECK_MAX) == 4);
    for (int i = 0; i < 4; i++) {
        const wchar_t *leaf = wcsrchr(it[i].key.path, FX_SEP[0]);
        CHECK(leaf && r[i].id == it[i].id);
        if (!leaf) continue;
        if (!_wcsicmp(leaf + 1, L"my film.mkv")) {
            CHECK(r[i].state == RECHECK_THERE);
            CHECK(wcsstr(r[i].key.path, L"Season One") && wcsstr(r[i].key.path, L"My Film.MKV"));   /* as the disk has it */
            CHECK(watch_find(&r[i].key, NULL));
        } else if (!_wcsicmp(leaf + 1, L"moves.mp4")) {
#ifdef _WIN32
            CHECK(r[i].state == RECHECK_THERE && wcsstr(r[i].key.path, L"Moved.mp4"));
#endif
        } else CHECK(r[i].state == RECHECK_GONE);
    }
    /* one file before it plays */
    WatchKey k;
    bool there = false, done = false;
    CHECK(recheck_one(&it[n - 1].key));
    for (int i = 0; i < 500 && !(done = recheck_one_done(&k, &there)); i++) Sleep(10);
    CHECK(done && !there);
    CHECK(!recheck_one_done(&k, &there));   /* one time only */
    recheck_stop();
}

/* A count of 1 takes the singular word. */
TEST(labels_of_one) {
    static const struct { int64_t pos, dur; const char *want; } c[] = {
        { 0, 1000, "0 of 1 second" }, { 1000, 30000, "1 of 30 seconds" }, { 30000, 90000, "0 of 1 minute" },
        { 70000, 150000, "1 of 2 minutes" }, { 1000, 0, "1 second in" }, { 61000, 0, "1 minute in" }, { 121000, 0, "2 minutes in" },
    };
    for (int i = 0; i < (int)countof(c); i++) {
        WatchInfo w = { .position_ms = c[i].pos, .duration_ms = c[i].dur };
        char label[48];
        watch_label(&w, label, sizeof label);
        CHECK(!strcmp(label, c[i].want));
    }
}

TEST(a_rename_over_a_watched_path_leaves_one_video) {
    watch_clear_all();
    fx_file(L"one.mkv", "the first video");
    fx_file(L"two.mkv", "the second video, longer");
    play_to(L"one.mkv", 600, 5400);
    play_to(L"two.mkv", 900, 5400);
    wchar_t one[MAX_PATH * 2], two[MAX_PATH * 2];
    fx_path(one, L"one.mkv");
    fx_path(two, L"two.mkv");
    CHECK(DeleteFileW(one) && MoveFileW(two, one));
    WatchKey k;
    key_of(L"one.mkv", &k);
    WatchInfo w;
    CHECK(watch_find(&k, &w) && w.position_ms == 900000);
    static WatchItem it[8];
    restart();
    CHECK(watch_unfinished(it, 8) == 1 && it[0].info.position_ms == 900000);
    watch_clear_all();
}

int main(void) {
    fx_begin(L"watch");
    fx_dir(L"state");
    wchar_t dir[MAX_PATH * 2];
    fx_path(dir, L"state");
    SetEnvironmentVariableW(L"CONQUEROR_STATE_DIR", dir);
    CHECK(db_open() == DB_OK);
    watch_load();
    RUN(videos_by_extension);
    RUN(checkpoints_survive_a_restart);
    RUN(a_rename_keeps_progress);
    RUN(two_names_of_one_file);
    RUN(a_replaced_file_starts_again);
    RUN(new_identity_with_same_fingerprint);
    RUN(an_older_session_loses);
    RUN(end_mark_and_clear);
    RUN(clear_all_and_private);
    RUN(unfinished_for_home);
    RUN(recheck_finds_and_misses);
    RUN(labels_of_one);
    RUN(a_rename_over_a_watched_path_leaves_one_video);
    db_close();
    watch_free();
    fx_end();
    return TEST_EXIT();
}
