/* Watch history: checkpoints across a restart, following a rename, a replaced file, session order, Mark watched,
 * Clear progress, Clear playback history, private playback and the labels. Fixtures and state.db live under
 * %TEMP%. */
#include "test.h"
#include "db.h"
#include "watch.h"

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
    RUN(a_replaced_file_starts_again);
    RUN(new_identity_with_same_fingerprint);
    RUN(an_older_session_loses);
    RUN(end_mark_and_clear);
    RUN(clear_all_and_private);
    db_close();
    watch_free();
    fx_end();
    return TEST_EXIT();
}
