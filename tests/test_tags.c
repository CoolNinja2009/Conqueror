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
    RUN(remove_and_labels);
    RUN(search_terms);
    RUN(smart_folders);
    db_close();
    tags_free();
    fx_end();
    return TEST_EXIT();
}
