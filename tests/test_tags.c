/* Tags and color labels: tags across a restart, a rename on the volume, a file saved through a new file, removal,
 * the lookup by path for search, the tag: and label: search terms, and smart folders. Fixtures and state.db are
 * under %TEMP%. */
#include "test.h"
#include "db.h"
#include "query.h"
#include "tags.h"

static void key_of(const wchar_t *rel, TagKey *k) {
    wchar_t p[MAX_PATH * 2];
    fx_path(p, rel);
    if (!tags_identify(p, k)) { memset(k, 0, sizeof *k); wcscpy(k->path, p); }
}

static void restart(void) {
    db_close();
    tags_free();
    db_open();
    tags_load();
}

/* query_match on a fixture item, as the search worker calls it */
static bool matches(const char *text, const wchar_t *rel, bool dir) {
    char err[200];
    Query *q = query_parse(text, 0, err, sizeof err);
    if (!q) return false;
    wchar_t full[MAX_PATH * 2];
    fx_path(full, rel);
    const wchar_t *name = wcsrchr(full, L'\\') + 1;
    int nl = (int)wcslen(name);
    QueryItem it = { name, nl, name, nl, dir ? 0x10u : 0x20u, 3, 0, full, (int)(name - full - 1) };
    bool m = query_match(q, &it, NULL);
    query_free(q);
    return m;
}

TEST(label_names) {
    CHECK(tags_label_parse("red") == TAG_LABEL_RED);
    CHECK(tags_label_parse("Gray") == TAG_LABEL_GRAY);
    CHECK(tags_label_parse("grey") == TAG_LABEL_GRAY);
    CHECK(tags_label_parse("none") == TAG_LABEL_NONE);
    CHECK(tags_label_parse("pink") == -1);
    CHECK(!strcmp(tags_label_name(TAG_LABEL_BLUE), "blue"));
    CHECK(!strcmp(tags_label_title(TAG_LABEL_PURPLE), "Purple"));
}

TEST(tags_survive_a_restart) {
    fx_file(L"report.pdf", "abc");
    TagKey k;
    key_of(L"report.pdf", &k);
    CHECK(k.has_id);
    TagInfo info;
    CHECK(!tags_find(&k, &info));
    tags_add(&k, "Work, urgent ;work");
    tags_set_label(&k, TAG_LABEL_RED);
    CHECK(tags_find(&k, &info));
    CHECK(!strcmp(info.tags, "Work;urgent"));   /* "work" a second time: the first spelling stays */
    CHECK(info.label == TAG_LABEL_RED);
    CHECK(tags_has(info.tags, "WORK"));
    CHECK(!tags_has(info.tags, "wor"));
    restart();
    CHECK(tags_find(&k, &info) && !strcmp(info.tags, "Work;urgent") && info.label == TAG_LABEL_RED);
    CHECK(tags_count() == 1);
}

TEST(a_rename_keeps_tags) {
    fx_file(L"old.txt", "x");
    TagKey a, b;
    key_of(L"old.txt", &a);
    tags_add(&a, "draft");
    wchar_t from[MAX_PATH * 2], to[MAX_PATH * 2];
    fx_path(from, L"old.txt");
    fx_dir(L"sub");
    fx_path(to, L"sub\\New.txt");
    CHECK(MoveFileW(from, to));
    key_of(L"sub\\New.txt", &b);
    CHECK(b.file_id == a.file_id);
    TagInfo info;
    CHECK(tags_find(&b, &info) && tags_has(info.tags, "draft"));
    /* the row has the new path now: a search finds it there, and not at the old path */
    CHECK(matches("tag:draft", L"sub\\New.txt", false));
    CHECK(!matches("tag:draft", L"old.txt", false));
    restart();
#ifdef _WIN32
    CHECK(matches("tag:draft", L"sub\\new.TXT", false));
#else
    CHECK(matches("tag:draft", L"sub\\New.txt", false) && !matches("tag:draft", L"sub\\new.TXT", false));
#endif
}

TEST(saved_through_a_new_file) {
    fx_file(L"doc.txt", "one");
    TagKey a, b;
    key_of(L"doc.txt", &a);
    tags_add(&a, "keep");
    /* an editor writes a new file and puts it in place of the old one: a new file ID, the same path */
    fx_file(L"doc.tmp", "two");
    wchar_t tmp[MAX_PATH * 2], doc[MAX_PATH * 2];
    fx_path(tmp, L"doc.tmp");
    fx_path(doc, L"doc.txt");
    CHECK(DeleteFileW(doc));
    CHECK(MoveFileW(tmp, doc));
    key_of(L"doc.txt", &b);
    CHECK(b.file_id != a.file_id);
    TagInfo info;
    CHECK(tags_find(&b, &info) && tags_has(info.tags, "keep"));
    restart();
    CHECK(tags_find(&b, &info) && tags_has(info.tags, "keep"));   /* the new ID was saved */
}

static bool changes_job(sqlite3 *db, void *ctx) { *(int *)ctx = sqlite3_total_changes(db); return true; }
static int changes(void) { int n = -1; db_call(changes_job, &n); return n; }

/* Two names of one file on the screen: the row keeps its path, without a write for each frame, until that name is gone. */
TEST(two_names_of_one_file) {
    wchar_t a[MAX_PATH * 2], b[MAX_PATH * 2];
    fx_file(L"name1.txt", "x");
    fx_path(a, L"name1.txt");
    fx_path(b, L"name2.txt");
    CHECK(CreateHardLinkW(b, a, NULL));
    TagKey ka, kb;
    key_of(L"name1.txt", &ka);
    key_of(L"name2.txt", &kb);
    CHECK(ka.has_id && ka.file_id == kb.file_id);
    tags_add(&ka, "both");
    int before = changes();
    TagInfo info;
    for (int i = 0; i < 50; i++) CHECK(tags_find(&kb, &info) && tags_has(info.tags, "both") && tags_find(&ka, NULL));
    CHECK(changes() == before);
    CHECK(matches("tag:both", L"name1.txt", false) && !matches("tag:both", L"name2.txt", false));
    CHECK(DeleteFileW(a));
    Sleep(2100);
    CHECK(tags_find(&kb, NULL));
    CHECK(changes() == before + 1);
    CHECK(matches("tag:both", L"name2.txt", false) && !matches("tag:both", L"name1.txt", false));
    tags_remove(&kb, NULL);
}

static void moved(const wchar_t *from, const wchar_t *to) {
    wchar_t a[MAX_PATH * 2], b[MAX_PATH * 2];
    fx_path(a, from);
    fx_path(b, to);
    const wchar_t *pa = a, *pb = b;
    tags_moved(&pa, &pb, 1);
}

static void tag_path(const wchar_t *rel, const char *tag) {   /* no file and no ID: the path alone */
    TagKey k;
    memset(&k, 0, sizeof k);
    fx_path(k.path, rel);
    tags_add(&k, tag);
}

TEST(moved_with_its_folder) {
    tag_path(L"mv", "mva");
    tag_path(L"mv\\in\\one.txt", "mvb");
    tag_path(L"mv2\\two.txt", "mvc");
    uint64_t rev = tags_revision();
    moved(L"mvx", L"mvy");
    CHECK(tags_revision() == rev);
#ifdef _WIN32
    moved(L"MV", L"Moved");
#else
    moved(L"MV", L"Nowhere");
    CHECK(tags_revision() == rev);
    moved(L"mv", L"Moved");
#endif
    CHECK(tags_revision() != rev);
    for (int pass = 0; pass < 2; pass++) {
        CHECK(matches("tag:mva", L"Moved", true) && !matches("tag:mva", L"mv", true));
        CHECK(matches("tag:mvb", L"Moved\\in\\one.txt", false) && !matches("tag:mvb", L"mv\\in\\one.txt", false));
        CHECK(matches("tag:mvc", L"mv2\\two.txt", false));   /* "mv" is not a folder of "mv2" */
        restart();
    }
}

TEST(moved_in_one_step) {
    tag_path(L"c1", "one");
    tag_path(L"c2", "two");
    tag_path(L"c3", "three");
    wchar_t p[4][MAX_PATH * 2];
    fx_path(p[0], L"c1");
    fx_path(p[1], L"c2");
    fx_path(p[2], L"c3");
    const wchar_t *from[4] = { p[0], p[1], NULL, p[2] }, *to[4] = { p[1], p[0], p[2], NULL };
    CHECK(tags_moved(from, to, 4));   /* two names change places */
    CHECK(matches("tag:one", L"c2", false) && matches("tag:two", L"c1", false) && matches("tag:three", L"c3", false));
    const wchar_t *from2[2] = { p[0], p[1] }, *to2[2] = { p[1], p[2] };
    int count = tags_count();
    CHECK(tags_moved(from2, to2, 2));   /* c1 to c2, c2 to c3. The item that was c3 is replaced */
    for (int pass = 0; pass < 2; pass++) {
        CHECK(matches("tag:two", L"c2", false) && matches("tag:one", L"c3", false));
        CHECK(!matches("tag:three", L"c3", false) && !matches("tag:two", L"c1", false));
        CHECK(tags_count() == count - 1);
        restart();
    }
}

/* A bulk rename of search results: a folder and a folder in it get new names in one step, in each order. */
TEST(moved_folder_in_a_folder) {
    for (int order = 0; order < 2; order++) {
        tag_path(L"out", "nest1");
        tag_path(L"out\\in", "nest2");
        tag_path(L"out\\in\\x.txt", "nest3");
        tag_path(L"out\\y.txt", "nest4");
        wchar_t p[4][MAX_PATH * 2];
        fx_path(p[0], L"out");
        fx_path(p[1], L"new");
        fx_path(p[2], L"out\\in");
        fx_path(p[3], L"new\\deep");
        const wchar_t *from[2] = { p[order ? 2 : 0], p[order ? 0 : 2] }, *to[2] = { p[order ? 3 : 1], p[order ? 1 : 3] };
        CHECK(tags_moved(from, to, 2));
        CHECK(matches("tag:nest1", L"new", true) && matches("tag:nest2", L"new\\deep", true));
        CHECK(matches("tag:nest3", L"new\\deep\\x.txt", false) && matches("tag:nest4", L"new\\y.txt", false));
        CHECK(!matches("tag:nest2", L"new\\in", true) && !matches("tag:nest3", L"new\\in\\x.txt", false));
        CHECK(tags_moved(to, from, 2));   /* Undo */
        CHECK(matches("tag:nest2", L"out\\in", true) && matches("tag:nest3", L"out\\in\\x.txt", false));
    }
}

TEST(moved_with_ids) {
    fx_dir(L"ids");
    fx_file(L"ids\\a.txt", "a");
    TagKey a, b;
    key_of(L"ids\\a.txt", &a);
    tags_add(&a, "ida");
    wchar_t from[MAX_PATH * 2], to[MAX_PATH * 2];
    fx_path(from, L"ids");
    fx_path(to, L"ids2");
    CHECK(MoveFileW(from, to));
    moved(L"ids", L"ids2");
    CHECK(matches("tag:ida", L"ids2\\a.txt", false));
    /* the same volume: the ID still finds the row after a rename that no one told */
    fx_path(from, L"ids2\\a.txt");
    fx_path(to, L"ids2\\b.txt");
    CHECK(MoveFileW(from, to));
    restart();
    key_of(L"ids2\\b.txt", &b);
    TagInfo info;
    CHECK(b.file_id == a.file_id);
    CHECK(tags_find(&b, &info) && !strcmp(info.tags, "ida"));
    /* a copy: the source keeps its tag, and the copy has none */
    fx_file(L"ids2\\copy.txt", "a");
    key_of(L"ids2\\copy.txt", &a);
    CHECK(!tags_find(&a, &info) && tags_find(&b, &info));
}

#ifdef _WIN32
TEST(moved_to_a_different_volume) {
    TagKey k, away, old;
    memset(&k, 0, sizeof k);
    fx_path(k.path, L"vol.txt");
    k.volume = 0x1111;
    k.file_id = 77;
    k.has_id = true;
    tags_add(&k, "vol");
    away = k;
    wcscpy(away.path, L"\\\\?\\Volume{0}\\vol.txt");   /* no such volume: no file call can find that it is the same */
    away.volume = 0x2222;
    away.file_id = 88;
    const wchar_t *pa = k.path, *pb = away.path;
    CHECK(tags_moved(&pa, &pb, 1));
    /* the old volume gives the ID to a new file: that one has no tag */
    old = k;
    fx_path(old.path, L"new.txt");
    TagInfo info;
    CHECK(!tags_find(&old, &info));
    restart();
    CHECK(tags_find(&away, &info) && !strcmp(info.tags, "vol"));   /* by the path, and the row takes the new ID */
    restart();
    fx_path(away.path, L"later.txt");
    CHECK(tags_find(&away, &info) && !strcmp(info.tags, "vol"));   /* by the new ID */
    CHECK(!tags_find(&k, &info));
}
#endif

TEST(remove_and_labels) {
    fx_file(L"a.jpg", "a");
    TagKey k;
    key_of(L"a.jpg", &k);
    int before = tags_count();
    tags_add(&k, "x,y,z");
    TagInfo info;
    tags_remove(&k, "Y");
    CHECK(tags_find(&k, &info) && !strcmp(info.tags, "x;z"));
    tags_remove(&k, "all");
    CHECK(!tags_find(&k, &info));   /* no label and no tag: the row goes */
    CHECK(tags_count() == before);
    tags_set_label(&k, TAG_LABEL_GREEN);
    CHECK(tags_find(&k, &info) && info.label == TAG_LABEL_GREEN && !info.tags[0]);
    tags_set_label(&k, TAG_LABEL_NONE);
    CHECK(!tags_find(&k, &info));
    tags_add(&k, " , ;");   /* no name: nothing is kept */
    CHECK(!tags_find(&k, &info));
    restart();
    CHECK(tags_count() == before);
}

/* 40 letters of two bytes: the tag is cut to 31 of them, and not in the middle of one */
TEST(a_long_tag_stays_text) {
    fx_file(L"long.txt", "x");
    TagKey k;
    key_of(L"long.txt", &k);
    char tag[81] = "", want[63] = "";
    for (int i = 0; i < 40; i++) strcat(tag, "\xD0\xB6");
    for (int i = 0; i < 31; i++) strcat(want, "\xD0\xB6");
    tags_add(&k, tag);
    TagInfo info;
    CHECK(tags_find(&k, &info) && !strcmp(info.tags, want));
    tags_remove(&k, tag);
    CHECK(!tags_find(&k, &info));
}

TEST(search_terms) {
    fx_file(L"plan.doc", "p");
    fx_dir(L"Project");
    TagKey f, d;
    key_of(L"plan.doc", &f);
    key_of(L"Project", &d);
    CHECK(d.has_id);   /* folders have IDs too */
    tags_add(&f, "Big project");
    tags_set_label(&f, TAG_LABEL_BLUE);
    tags_add(&d, "work");
    CHECK(matches("tag:\"big project\"", L"plan.doc", false));
    CHECK(matches("tag:work", L"Project", true));
    CHECK(!matches("tag:work", L"plan.doc", false));
    CHECK(matches("-tag:work", L"plan.doc", false));
    CHECK(matches("tag:", L"plan.doc", false));
    CHECK(!matches("tag:", L"a.jpg", false));
    CHECK(matches("label:blue", L"plan.doc", false));
    CHECK(matches("label:", L"plan.doc", false));
    CHECK(!matches("label:red", L"plan.doc", false));
    CHECK(!matches("label:", L"Project", true));
    CHECK(matches("plan tag:\"big project\" label:blue", L"plan.doc", false));
    char err[200];
    Query *q = query_parse("label:pink", 0, err, sizeof err);
    CHECK(!q && strstr(err, "label:"));
    q = query_parse("tag:a,b", 0, err, sizeof err);
    CHECK(!q && strstr(err, "tag:"));
    /* goz does not know tags: the term is left out of its query */
    q = query_parse("report tag:work", 0, err, sizeof err);
    char goz[256];
    CHECK(q && query_goz_text(q, goz, sizeof goz) && !strcmp(goz, "\"report\""));
    query_free(q);
    /* the most frequent tags first */
    char names[8][TAG_NAME];
    int counts[8];
    int n = tags_all(names, counts, 8);
    CHECK(n >= 3);
}

TEST(smart_folders) {
    int before = smart_count();
    CHECK(smart_save("Work PDFs", L"C:\\Docs", "tag:work ext:pdf"));
    CHECK(smart_save("Everywhere", L"", "label:red"));
    CHECK(!smart_save("", L"", "x"));
    CHECK(!smart_save("Empty", L"", ""));
    CHECK(smart_count() == before + 2);
    CHECK(smart_save("work pdfs", L"C:\\Docs", "tag:work"));   /* the same name in other capitals: replaced */
    CHECK(smart_count() == before + 2);
    restart();
    int i = smart_find("WORK PDFS");
    SmartFolder f;
    CHECK(i >= 0 && smart_get(i, &f));
    CHECK(!strcmp(f.query, "tag:work") && !wcscmp(f.folder, L"C:\\Docs"));
    i = smart_find("Everywhere");
    CHECK(i >= 0 && smart_get(i, &f) && f.folder[0] == 0);
    CHECK(smart_remove("everywhere"));
    CHECK(!smart_remove("everywhere"));
    restart();
    CHECK(smart_count() == before + 1);
    /* a different case outside A to Z replaces it too, also in the database */
    CHECK(smart_save("\xC3\x9C" "bung", L"", "label:red") && smart_save("\xC3\xBC" "bung", L"", "label:blue"));
    CHECK(smart_count() == before + 2);
    restart();
    CHECK(smart_count() == before + 2);
    CHECK(smart_remove("\xC3\xBC" "bung"));
}

int main(void) {
    fx_begin(L"tags");
    fx_dir(L"state");
    wchar_t dir[MAX_PATH * 2];
    fx_path(dir, L"state");
    SetEnvironmentVariableW(L"CONQUEROR_STATE_DIR", dir);
    CHECK(db_open() == DB_OK);
    tags_load();
    RUN(label_names);
    RUN(tags_survive_a_restart);
    RUN(a_rename_keeps_tags);
    RUN(saved_through_a_new_file);
    RUN(two_names_of_one_file);
    RUN(moved_with_its_folder);
    RUN(moved_in_one_step);
    RUN(moved_with_ids);
#ifdef _WIN32
    RUN(moved_to_a_different_volume);
#endif
    RUN(remove_and_labels);
    RUN(a_long_tag_stays_text);
    RUN(search_terms);
    RUN(smart_folders);
    db_close();
    tags_free();
    fx_end();
    return TEST_EXIT();
}
