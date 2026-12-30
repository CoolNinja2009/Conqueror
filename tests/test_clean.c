/* test_clean.c: the model of the Clean screen (clean.h): the line parser, the rows, the marks, the list for
 * `ravager clean --from`, the apply of a clean run and the texts. No process and no Windows call. The lines have
 * the shape of a real `ravager scan --json` of a fixture, with the folder prefix C:\fx. */
#include "test.h"
#include "clean.h"
#include "words.h"

#include <limits.h>
#include <stdint.h>
#include <stdlib.h>

/* The prefix C:\fx\ as it is in a JSON text. */
#define P "C:\\\\fx\\\\"

static const char HELLO[] =
    "{\"v\":1,\"type\":\"hello\",\"tool\":\"ravager\",\"version\":\"0.1.0\",\"rules\":\"2026.12.6\","
    "\"models\":\"nn-20261219+gb-20261219\",\"os\":\"windows\"}";
static const char DONE7[] =
    "{\"v\":1,\"type\":\"done\",\"candidates\":7,\"bytes_safe\":1050,\"bytes_review\":9010,\"bytes_blocked\":50,"
    "\"elapsed_ms\":207,\"skipped\":2}";

/* One candidate line in the shape of a real scan. `blocked` is the JSON text of the list, for example "\"a.exe\"". */
static void cand(char *out, size_t cap, const char *id, const char *tail, unsigned long long size, const char *group,
                 const char *category, const char *blocked) {
    snprintf(out, cap,
             "{\"v\":1,\"type\":\"candidate\",\"id\":\"%s\",\"path\":\"" P "%s\",\"kind\":\"dir\",\"size\":%llu,"
             "\"files\":3,\"group\":\"%s\",\"category\":\"%s\",\"app\":\"Node.js\",\"rule\":\"node\","
             "\"regenerable\":true,\"reasons\":[\"detector\",\"regenerable\",\"age_days:3\"],"
             "\"text\":\"Build output. Made again by the next build.\",\"newest_write\":\"2026-12-17T03:35:52Z\","
             "\"score_safe\":0.97,\"score_want\":0.14,\"blocked_by\":[%s],\"future_field\":{\"a\":[1,2]}}",
             id, tail, size, group, category, blocked);
}

static void feed_line(CleanModel *m, const char *line) {
    clean_feed(m, line, strlen(line));
    clean_feed(m, "\n", 1);
}

/* The scan of the fixture of these tests: 5 safe items (one blocked) and 2 review items. */
static char scan_lines[7][1024];
static void make_scan(CleanModel *m) {
    cand(scan_lines[0], sizeof scan_lines[0], "c1", "s\\\\one", 500, "safe", "shader", "");
    cand(scan_lines[1], sizeof scan_lines[1], "c2", "s\\\\two", 100, "safe", "shader", "");
    cand(scan_lines[2], sizeof scan_lines[2], "c3", "b\\\\bb", 200, "safe", "build", "");
    cand(scan_lines[3], sizeof scan_lines[3], "c4", "b\\\\aa", 200, "safe", "build", "");
    cand(scan_lines[4], sizeof scan_lines[4], "c5", "a\\\\blk", 50, "safe", "appcache", "\"chrome.exe\"");
    cand(scan_lines[5], sizeof scan_lines[5], "c6", "r\\\\one", 9000, "review", "leftover", "");
    cand(scan_lines[6], sizeof scan_lines[6], "c7", "r\\\\two", 10, "review", "build", "");
    feed_line(m, HELLO);
    for (int i = 0; i < 7; i++) feed_line(m, scan_lines[i]);
    feed_line(m, DONE7);
}

TEST(all_line_types) {
    CleanModel m;
    clean_init(&m);
    feed_line(&m, HELLO);
    CHECK(m.hello && !m.wrong_version);
    CHECK(strcmp(m.tool_version, "0.1.0") == 0 && strcmp(m.rules_version, "2026.12.6") == 0);
    feed_line(&m, "{\"v\":1,\"type\":\"progress\",\"dirs\":1200,\"files\":48211,\"bytes\":9120331222,"
                  "\"path\":\"C:\\\\Users\\\\u\\\\AppData\"}");
    CHECK(m.dirs == 1200 && m.files_seen == 48211 && m.bytes_seen == 9120331222ULL);
    CHECK(m.progress_path && strcmp(m.progress_path, "C:\\Users\\u\\AppData") == 0);
    feed_line(&m, "{\"v\":1,\"type\":\"skipped\",\"path\":\"C:\\\\x\",\"why\":\"reparse\"}");
    feed_line(&m, "{\"v\":1,\"type\":\"skipped\",\"path\":\"C:\\\\y\",\"why\":\"denied\"}");
    CHECK(m.skipped == 2 && m.unread == 1);
    char l[1024];
    cand(l, sizeof l, "caaa", "x", 42, "safe", "shader", "");
    feed_line(&m, l);
    CHECK(m.n_items == 1);
    const CleanItem *it = m.items[0];
    CHECK(strcmp(it->id, "caaa") == 0 && strcmp(it->path, "C:\\fx\\x") == 0);
    CHECK(it->is_dir && it->size == 42 && it->files == 3 && it->group == CLEAN_SAFE);
    CHECK(strcmp(it->category, "shader") == 0 && strcmp(it->app, "Node.js") == 0 && strcmp(it->rule, "node") == 0);
    CHECK(strcmp(it->text, "Build output. Made again by the next build.") == 0);
    CHECK(it->n_reasons == 3 && strcmp(it->reasons[2], "age_days:3") == 0 && it->n_blocked == 0);
    CHECK(it->score_want > 0.13 && it->score_want < 0.15);
    CHECK(strcmp(it->raw, l) == 0);
    CHECK(!m.scan_done);
    feed_line(&m, "{\"v\":1,\"type\":\"done\",\"candidates\":1,\"bytes_safe\":42,\"bytes_review\":0,"
                  "\"bytes_blocked\":0,\"elapsed_ms\":9,\"skipped\":2}");
    CHECK(m.scan_done && m.done_candidates == 1 && m.done_bytes_safe == 42 && m.done_elapsed_ms == 9);
    feed_line(&m, "{\"v\":1,\"type\":\"feedback\",\"decision\":\"keep\",\"path\":\"C:\\\\k\",\"rule\":\"\",\"app\":\"\","
                  "\"category\":\"\",\"group\":\"\"}");
    CHECK(strcmp(m.feedback_decision, "keep") == 0 && strcmp(m.feedback_path, "C:\\k") == 0);
    feed_line(&m, "{\"v\":1,\"type\":\"exclude\",\"path\":\"C:\\\\Work\\\\old\",\"time\":\"2026-12-19T10:11:12Z\"}");
    CHECK(m.n_excludes == 1 && strcmp(m.excludes[0].path, "C:\\Work\\old") == 0);
    feed_line(&m, "{\"v\":1,\"type\":\"part\",\"n\":2,\"path\":\"C:\\\\c\\\\aaa\",\"result\":\"restored\"}");
    feed_line(&m, "{\"v\":1,\"type\":\"part\",\"n\":1,\"path\":\"C:\\\\c\\\\x\",\"result\":\"kept\",\"why\":\"exists\","
                  "\"error\":\"e\"}");
    CHECK(m.n_parts == 2 && m.parts[0].n == 2 && strcmp(m.parts[1].why, "exists") == 0);
    feed_line(&m, "{\"v\":1,\"type\":\"done\",\"path\":\"C:\\\\c\",\"parts\":2,\"restored\":1,\"kept\":1,\"in_place\":0,"
                  "\"removed\":false,\"elapsed_ms\":3}");
    CHECK(m.unfold_done && m.unfold_restored == 1 && m.unfold_kept == 1 && !m.unfold_removed);
    feed_line(&m, "{\"v\":1,\"type\":\"explain\",\"path\":\"C:\\\\z\"}");   /* an unknown type */
    feed_line(&m, "{\"v\":1,\"type\":\"rules\",\"rules\":\"x\"}");
    CHECK(m.bad_lines == 0 && m.n_items == 1);
    clean_free(&m);
}

TEST(chunks_and_line_ends) {
    CleanModel a, b, c;
    clean_init(&a);
    clean_init(&b);
    clean_init(&c);
    make_scan(&a);
    /* the same text, one byte at a time */
    char all[8192];
    size_t n = 0;
    n += (size_t)snprintf(all + n, sizeof all - n, "%s\n", HELLO);
    for (int i = 0; i < 7; i++) n += (size_t)snprintf(all + n, sizeof all - n, "%s\n", scan_lines[i]);
    n += (size_t)snprintf(all + n, sizeof all - n, "%s\n", DONE7);
    for (size_t i = 0; i < n; i++) clean_feed(&b, all + i, 1);
    CHECK(b.n_items == 7 && b.scan_done && b.bad_lines == 0);
    for (int i = 0; i < 7; i++) CHECK(strcmp(a.items[i]->raw, b.items[i]->raw) == 0);
    /* one line in two chunks */
    clean_feed(&c, scan_lines[0], 100);
    CHECK(c.n_items == 0);
    clean_feed(&c, scan_lines[0] + 100, strlen(scan_lines[0]) - 100);
    CHECK(c.n_items == 0);
    clean_feed(&c, "\n", 1);
    CHECK(c.n_items == 1);
    clean_free(&a);
    clean_free(&b);
    clean_free(&c);

    /* \r\n, and a last line with no line end */
    CleanModel d;
    clean_init(&d);
    char crlf[4096];
    snprintf(crlf, sizeof crlf, "%s\r\n%s\r\n%s", HELLO, scan_lines[0], scan_lines[1]);
    clean_feed(&d, crlf, strlen(crlf));
    CHECK(d.n_items == 1);
    clean_finish(&d);
    CHECK(d.n_items == 2 && d.bad_lines == 0);
    CHECK(strcmp(d.items[0]->raw, scan_lines[0]) == 0);   /* no \r in the raw line */
    clean_feed(&d, "\n\r\n\n", 4);                        /* empty lines are not errors */
    CHECK(d.bad_lines == 0);
    clean_free(&d);

    /* a BOM at the start of the stream */
    CleanModel e;
    clean_init(&e);
    clean_feed(&e, "\xEF\xBB\xBF", 3);
    feed_line(&e, HELLO);
    CHECK(e.hello && e.bad_lines == 0);
    clean_free(&e);
}

TEST(bad_and_missing) {
    CleanModel m;
    clean_init(&m);
    feed_line(&m, "this is not json");
    feed_line(&m, "{\"v\":1,\"type\":\"candidate\",");        /* cut */
    feed_line(&m, "[1,2,3]");
    feed_line(&m, "{\"v\":1}");                               /* no type */
    CHECK(m.bad_lines == 4 && m.n_items == 0);
    /* a candidate with no path, and one with no id, are counted and ignored */
    feed_line(&m, "{\"v\":1,\"type\":\"candidate\",\"id\":\"c1\",\"size\":5}");
    feed_line(&m, "{\"v\":1,\"type\":\"candidate\",\"path\":\"C:\\\\a\"}");
    CHECK(m.bad_lines == 6 && m.n_items == 0);
    /* a candidate with only id and path gets safe defaults: the group review, no size */
    feed_line(&m, "{\"v\":1,\"type\":\"candidate\",\"id\":\"c9\",\"path\":\"C:\\\\fx\\\\min\"}");
    CHECK(m.n_items == 1 && m.bad_lines == 6);
    const CleanItem *it = m.items[0];
    CHECK(it->group == CLEAN_REVIEW && it->size == 0 && it->is_dir && strcmp(it->category, "unknown") == 0);
    CHECK(it->n_reasons == 0 && it->n_blocked == 0 && it->app[0] == 0 && it->project[0] == 0);
    CHECK(strcmp(clean_category_text(it->category), "Other items") == 0);
    /* a valid line after the broken ones still works */
    char l[1024];
    cand(l, sizeof l, "c1", "ok", 7, "safe", "build", "");
    feed_line(&m, l);
    CHECK(m.n_items == 2);
    clean_free(&m);
}

TEST(unicode_paths) {
    CleanModel m;
    clean_init(&m);
    /* the path has the characters of "project" in Japanese: as UTF-8 bytes, and as \u escapes */
    const char *jp = "C:\\fx\\\xe3\x83\x97" "\xe3\x83\xad" "\xe3\x82\xb8" "\xe3\x82\xa7" "\xe3\x82\xaf" "\xe3\x83\x88";
    feed_line(&m, "{\"v\":1,\"type\":\"candidate\",\"id\":\"cj1\",\"path\":\"C:\\\\fx\\\\"
                  "\xe3\x83\x97" "\xe3\x83\xad" "\xe3\x82\xb8" "\xe3\x82\xa7" "\xe3\x82\xaf" "\xe3\x83\x88\"}");
    feed_line(&m, "{\"v\":1,\"type\":\"candidate\",\"id\":\"cj2\",\"path\":\"C:\\\\fx\\\\"
                  "\\u30d7\\u30ed\\u30b8\\u30a7\\u30af\\u30c8\"}");
    CHECK(m.n_items == 2 && m.bad_lines == 0);
    CHECK(strcmp(m.items[0]->path, jp) == 0);
    CHECK(strcmp(m.items[1]->path, jp) == 0);
    /* the raw line keeps the escapes as they were */
    CHECK(strstr(m.items[1]->raw, "\\u30d7") != NULL);
    CHECK(clean_find_path(&m, jp) == 0);
    /* an escaped quote and an escaped backslash in a text */
    feed_line(&m, "{\"v\":1,\"type\":\"candidate\",\"id\":\"cq\",\"path\":\"C:\\\\a\\\"b\",\"text\":\"x\\ny\"}");
    CHECK(m.n_items == 3 && strcmp(m.items[2]->path, "C:\\a\"b") == 0 && strcmp(m.items[2]->text, "x\ny") == 0);
    clean_free(&m);
}

TEST(too_long_line) {
    CleanModel m;
    clean_init(&m);
    size_t n = CLEAN_MAX_LINE + 100;
    char *big = malloc(n + 2);
    memset(big, 'x', n);
    const char *head = "{\"v\":1,\"type\":\"candidate\",\"id\":\"cL\",\"path\":\"";
    memcpy(big, head, strlen(head));
    big[n] = '\n';
    /* in several chunks of 100000 bytes */
    for (size_t off = 0; off < n + 1; off += 100000) {
        size_t k = n + 1 - off < 100000 ? n + 1 - off : 100000;
        clean_feed(&m, big + off, k);
    }
    free(big);
    CHECK(m.long_lines == 1 && m.n_items == 0 && m.bad_lines == 0);
    char l[1024];
    cand(l, sizeof l, "c1", "after", 1, "safe", "build", "");
    feed_line(&m, l);
    CHECK(m.n_items == 1);   /* the next line is read */
    clean_free(&m);
}

TEST(rows_order) {
    CleanModel m;
    clean_init(&m);
    make_scan(&m);
    /* Review starts closed: its heading only */
    CHECK(m.n_rows == 10);
    static const CleanRowKind want[10] = {CLEAN_ROW_GROUP, CLEAN_ROW_CATEGORY, CLEAN_ROW_ITEM, CLEAN_ROW_ITEM,
                                          CLEAN_ROW_CATEGORY, CLEAN_ROW_ITEM, CLEAN_ROW_ITEM, CLEAN_ROW_CATEGORY,
                                          CLEAN_ROW_ITEM, CLEAN_ROW_GROUP};
    for (int i = 0; i < 10 && i < m.n_rows; i++) CHECK(m.rows[i].kind == want[i]);
    CHECK(m.rows[0].group == CLEAN_SAFE && m.rows[9].group == CLEAN_REVIEW);
    /* shader (600) before build (400) before appcache (50); in build: size equal, so path: aa before bb */
    CHECK(strcmp(m.cats[m.rows[1].cat].code, "shader") == 0);
    CHECK(m.rows[2].item == 0 && m.rows[3].item == 1);   /* 500 then 100 */
    CHECK(strcmp(m.cats[m.rows[4].cat].code, "build") == 0);
    CHECK(m.rows[5].item == 3 && m.rows[6].item == 2);   /* aa (c4), then bb (c3) */
    CHECK(strcmp(m.cats[m.rows[7].cat].code, "appcache") == 0 && m.rows[8].item == 4);
    CHECK(m.groups[CLEAN_SAFE].count == 5 && m.groups[CLEAN_SAFE].size == 1050);
    CHECK(m.groups[CLEAN_REVIEW].count == 2 && m.groups[CLEAN_REVIEW].size == 9010);
    CHECK(m.cats[m.rows[1].cat].size == 600 && m.cats[m.rows[4].cat].size == 400);
    /* open Review: leftover (9000) before build (10) */
    clean_group_open(&m, CLEAN_REVIEW, true);
    CHECK(m.n_rows == 14);
    CHECK(m.rows[9].kind == CLEAN_ROW_GROUP && strcmp(m.cats[m.rows[10].cat].code, "leftover") == 0);
    CHECK(m.rows[11].item == 5 && strcmp(m.cats[m.rows[12].cat].code, "build") == 0 && m.rows[13].item == 6);
    CHECK(m.cats[m.rows[12].cat].group == CLEAN_REVIEW);   /* the build category of review is its own */
    /* close the category shader: its items go, its heading stays */
    clean_cat_open(&m, m.rows[1].cat, false);
    CHECK(m.n_rows == 12 && m.rows[1].kind == CLEAN_ROW_CATEGORY && m.rows[2].kind == CLEAN_ROW_CATEGORY);
    /* close Safe: its categories and items go */
    clean_group_open(&m, CLEAN_SAFE, false);
    CHECK(m.rows[0].kind == CLEAN_ROW_GROUP && m.rows[1].kind == CLEAN_ROW_GROUP && m.n_rows == 6);
    clean_free(&m);
}

TEST(marks_and_totals) {
    CleanModel m;
    clean_init(&m);
    make_scan(&m);
    /* at the end of the scan: the safe items with no blocked_by have a mark, no other item */
    CHECK(m.items[0]->marked && m.items[1]->marked && m.items[2]->marked && m.items[3]->marked);
    CHECK(!m.items[4]->marked && !m.items[5]->marked && !m.items[6]->marked);
    CHECK(m.n_marked == 4 && m.marked_size == 1000);
    CHECK(clean_group_state(&m, CLEAN_SAFE) == CLEAN_MARK_ALL);   /* the blocked item cannot have a mark */
    CHECK(clean_group_state(&m, CLEAN_REVIEW) == CLEAN_MARK_NONE);
    int shader = m.items[0]->cat, build_safe = m.items[2]->cat, appcache = m.items[4]->cat;
    CHECK(clean_cat_state(&m, shader) == CLEAN_MARK_ALL);
    CHECK(clean_cat_state(&m, appcache) == CLEAN_MARK_NONE);
    CHECK(m.cats[build_safe].n_marked == 2 && m.cats[build_safe].marked_size == 400);
    /* clear one item: the heading shows "some" */
    clean_mark_item(&m, 0, false);
    CHECK(m.n_marked == 3 && m.marked_size == 500);
    CHECK(clean_cat_state(&m, shader) == CLEAN_MARK_SOME && clean_group_state(&m, CLEAN_SAFE) == CLEAN_MARK_SOME);
    clean_mark_cat(&m, shader, true);
    CHECK(m.n_marked == 4 && m.marked_size == 1000);
    clean_mark_cat(&m, build_safe, false);
    CHECK(m.n_marked == 2 && clean_cat_state(&m, build_safe) == CLEAN_MARK_NONE);
    /* a blocked item never gets a mark: not by item, category or group */
    clean_mark_item(&m, 4, true);
    CHECK(!m.items[4]->marked);
    clean_mark_cat(&m, appcache, true);
    CHECK(!m.items[4]->marked && m.n_marked == 2);
    clean_mark_group(&m, CLEAN_SAFE, true);
    CHECK(!m.items[4]->marked && m.n_marked == 4 && clean_group_state(&m, CLEAN_SAFE) == CLEAN_MARK_ALL);
    /* the review group */
    CHECK(!clean_marked_has_review(&m));
    clean_mark_group(&m, CLEAN_REVIEW, true);
    CHECK(m.n_marked == 6 && m.marked_size == 1000 + 9010 && clean_marked_has_review(&m));
    clean_mark_group(&m, CLEAN_REVIEW, false);
    CHECK(m.n_marked == 4 && !clean_marked_has_review(&m));
    CHECK(m.groups[CLEAN_SAFE].n_marked == 4 && m.groups[CLEAN_SAFE].marked_size == 1000);
    clean_free(&m);
}

typedef struct Sink { char buf[16384]; size_t len; int calls; int fail_at; } Sink;
static bool sink_cb(const char *d, size_t n, void *u) {
    Sink *s = u;
    if (s->fail_at && ++s->calls >= s->fail_at) return false;
    memcpy(s->buf + s->len, d, n);
    s->len += n;
    s->buf[s->len] = 0;
    return true;
}

TEST(list_output) {
    CleanModel m;
    clean_init(&m);
    make_scan(&m);
    clean_mark_item(&m, 1, false);
    clean_mark_item(&m, 5, true);   /* a review item */
    Sink s = {0};
    CHECK(clean_write_list(&m, sink_cb, &s));
    char want[8192];
    snprintf(want, sizeof want, "%s\n%s\n%s\n%s\n", scan_lines[0], scan_lines[2], scan_lines[3], scan_lines[5]);
    CHECK(strcmp(s.buf, want) == 0);
    size_t len = 0;
    char *mem = clean_write_list_mem(&m, &len);
    CHECK(mem && len == strlen(want) && strcmp(mem, want) == 0);
    free(mem);
    CHECK(clean_marked_has_review(&m));
    Sink f = {0};
    f.fail_at = 2;   /* the callback fails: the write stops with false */
    CHECK(!clean_write_list(&m, sink_cb, &f));
    /* nothing marked: an empty list */
    clean_mark_group(&m, CLEAN_SAFE, false);
    clean_mark_group(&m, CLEAN_REVIEW, false);
    mem = clean_write_list_mem(&m, &len);
    CHECK(mem && len == 0 && mem[0] == 0);
    free(mem);
    clean_free(&m);
}

TEST(apply_clean_run) {
    CleanModel m;
    clean_init(&m);
    make_scan(&m);
    clean_begin_run(&m);
    feed_line(&m, HELLO);
    feed_line(&m, "{\"v\":1,\"type\":\"clean\",\"id\":\"c1\",\"path\":\"" P "s\\\\one\",\"kind\":\"dir\",\"size\":512,"
                  "\"group\":\"safe\",\"rule\":\"node\",\"result\":\"cleaned\",\"bin_path\":\"C:\\\\$Recycle.Bin\\\\S-1\\\\$R1\","
                  "\"folded\":2,\"blocked_by\":[]}");
    CHECK(m.n_items == 6 && clean_find_id(&m, "c1") < 0);
    CHECK(m.n_results == 1 && m.results[0].outcome == CLEAN_CLEANED && m.results[0].size == 512);
    CHECK(strcmp(m.results[0].path, "C:\\fx\\s\\one") == 0);
    CHECK(strcmp(m.results[0].bin_path, "C:\\$Recycle.Bin\\S-1\\$R1") == 0 && m.results[0].folded == 2);
    CHECK(m.n_marked == 3 && m.marked_size == 500);   /* the totals follow the removal */
    /* the rows have no stale item index */
    for (int i = 0; i < m.n_rows; i++) CHECK(m.rows[i].kind != CLEAN_ROW_ITEM || m.rows[i].item < m.n_items);
    /* a dry run result: the item stays and its outcome is set */
    feed_line(&m, "{\"v\":1,\"type\":\"clean\",\"id\":\"c2\",\"path\":\"" P "s\\\\two\",\"kind\":\"dir\",\"size\":100,"
                  "\"group\":\"safe\",\"result\":\"would_clean\",\"folded\":1,\"blocked_by\":[]}");
    int c2 = clean_find_id(&m, "c2");
    CHECK(c2 >= 0 && m.items[c2]->outcome == CLEAN_WOULD_CLEAN && m.n_results == 2);
    /* a kept item: the row stays, with the code and the detail */
    feed_line(&m, "{\"v\":1,\"type\":\"clean\",\"id\":\"c3\",\"path\":\"" P "b\\\\bb\",\"kind\":\"dir\",\"size\":200,"
                  "\"group\":\"safe\",\"result\":\"kept\",\"why\":\"bin_full\",\"error\":\"0x80070070\",\"blocked_by\":[]}");
    int c3 = clean_find_id(&m, "c3");
    CHECK(c3 >= 0 && m.items[c3]->outcome == CLEAN_KEPT && strcmp(m.items[c3]->why, "bin_full") == 0);
    char buf[256];
    clean_item_why(m.items[c3], buf, sizeof buf);
    CHECK(strcmp(buf, "The " W_BIN " of this drive is full.") == 0);   /* the number of Windows helps nobody here */
    /* a kept item that a program blocks: it gets the name, and it loses its mark */
    int c4 = clean_find_id(&m, "c4");
    CHECK(m.items[c4]->marked);
    feed_line(&m, "{\"v\":1,\"type\":\"clean\",\"id\":\"c4\",\"path\":\"" P "b\\\\aa\",\"kind\":\"dir\",\"size\":200,"
                  "\"group\":\"safe\",\"result\":\"kept\",\"why\":\"blocked\",\"blocked_by\":[\"Code.exe\"]}");
    c4 = clean_find_id(&m, "c4");
    CHECK(m.items[c4]->n_blocked == 1 && !m.items[c4]->marked);
    CHECK(m.n_marked == 2 && m.marked_size == 300);   /* the totals lose it too */
    clean_item_why(m.items[c4], buf, sizeof buf);
    CHECK(strcmp(buf, "Code.exe is using it. Close Code.exe, then scan again.") == 0);
    CHECK(m.results[3].app && strcmp(m.results[3].app, "Code.exe") == 0);
    /* a path that is not in the list is recorded, and nothing else happens */
    feed_line(&m, "{\"v\":1,\"type\":\"clean\",\"id\":\"cz\",\"path\":\"C:\\\\other\",\"size\":9,\"result\":\"cleaned\"}");
    CHECK(m.n_items == 6 && m.n_results == 5);
    /* an unknown result is ignored */
    feed_line(&m, "{\"v\":1,\"type\":\"clean\",\"id\":\"cz\",\"result\":\"later\"}");
    CHECK(m.n_results == 5);
    /* the stats for the sheet */
    uint64_t bytes = 0;
    int folded = 0;
    CHECK(clean_result_stats(&m, CLEAN_WOULD_CLEAN, &bytes, &folded) == 1 && bytes == 100 && folded == 1);
    CHECK(clean_result_stats(&m, CLEAN_KEPT, &bytes, NULL) == 2 && bytes == 400);
    /* the error line stops the run */
    CHECK(!m.run_stopped);
    feed_line(&m, "{\"v\":1,\"type\":\"error\",\"path\":\"" P "x\",\"why\":\"after_check\","
                  "\"error\":\"the item is gone, but the Recycle Bin has no record of it\"}");
    CHECK(m.run_stopped && strcmp(m.stop_why, "after_check") == 0 && strcmp(m.stop_path, "C:\\fx\\x") == 0);
    CHECK(strstr(m.stop_error, "no record") != NULL);
    /* the done line of the clean */
    CHECK(!m.clean_done);
    feed_line(&m, "{\"v\":1,\"type\":\"done\",\"dry_run\":false,\"cleaned\":1,\"would_clean\":1,\"kept\":2,"
                  "\"bytes_cleaned\":512,\"bytes_would_clean\":100,\"bytes_kept\":400,\"stopped\":true,\"elapsed_ms\":420}");
    CHECK(m.clean_done && !m.dry_run && m.stopped && m.done_cleaned == 1 && m.done_kept == 2);
    CHECK(m.done_bytes_cleaned == 512 && m.done_bytes_kept == 400 && m.scan_done);
    /* the scan numbers stay: a clean `done` is not a scan `done` */
    CHECK(m.done_candidates == 7);
    /* kept items lose their mark on request */
    clean_unmark_kept(&m);
    CHECK(!m.items[clean_find_id(&m, "c3")]->marked);
    /* a new run clears the results */
    clean_begin_run(&m);
    CHECK(m.n_results == 0 && !m.run_stopped && !m.clean_done && m.items[clean_find_id(&m, "c3")]->outcome == CLEAN_NONE);
    clean_free(&m);
}

TEST(wrong_version) {
    CleanModel m;
    clean_init(&m);
    feed_line(&m, "{\"v\":2,\"type\":\"hello\",\"tool\":\"ravager\",\"version\":\"9.0.0\"}");
    CHECK(m.wrong_version);
    char l[1024];
    cand(l, sizeof l, "c1", "x", 1, "safe", "build", "");
    feed_line(&m, l);
    CHECK(m.n_items == 0);   /* the lines after it are ignored */
    clean_free(&m);
    clean_init(&m);
    feed_line(&m, "{\"v\":1,\"type\":\"hello\",\"tool\":\"other\",\"version\":\"1\"}");
    CHECK(m.wrong_version);
    clean_reset(&m);
    CHECK(!m.wrong_version && !m.hello);
    feed_line(&m, "{\"type\":\"hello\",\"tool\":\"ravager\"}");   /* no v */
    CHECK(m.wrong_version);
    clean_free(&m);
}

static bool exists_cb(const char *path, void *user) {
    (void)user;
    return strstr(path, "two") == NULL && strstr(path, "blk") == NULL;
}

TEST(remove_items) {
    CleanModel m;
    clean_init(&m);
    make_scan(&m);
#ifdef _WIN32
    /* ASCII case and the slash do not matter */
    CHECK(clean_remove_path(&m, "c:/FX/s/one") == 1);
#else
    CHECK(clean_remove_path(&m, "/C/FX/s/one") == 0);
    CHECK(clean_remove_path(&m, "/C/fx/s/one") == 1);
#endif
    CHECK(m.n_items == 6 && clean_find_id(&m, "c1") < 0 && m.n_marked == 3);
    CHECK(clean_remove_path(&m, "C:\\fx\\nothing") == 0);
    CHECK(clean_remove_missing(&m, exists_cb, NULL) == 3);   /* c2 and c5 (safe), c7 (review) */
    CHECK(m.n_items == 3 && clean_find_id(&m, "c5") < 0);
    for (int i = 0; i < m.n_rows; i++) CHECK(m.rows[i].kind != CLEAN_ROW_ITEM || m.rows[i].item < m.n_items);
    /* the empty category has no heading */
    CHECK(m.n_rows == 1 + 1 + 2 + 1);   /* Safe, build, c3, c4; then Review */
    clean_free(&m);
}

TEST(why_texts) {
    char buf[256];
    /* each code of DESIGN.md section 7: no code may fall to the generic text */
    static const char *codes[] = {
        "missing", "reparse", "mount", "no_rule", "empty", "too_new", "too_small", "no_proof", "system_folder",
        "rule_inside", "online_only", "no_evidence", "app_installed", "excluded", "contains_excluded", "root",
        "system", "user_work", "contains_protected", "secret", "contains_secret", "game_save", "vm_disk", "git",
        "ai_config", "own_data", "id_mismatch", "inside_other", "not_candidate", "rule_changed", "group_changed",
        "kind_changed", "review_needs_flag", "blocked", "cancelled", "not_fixed_drive", "no_recycle_bin",
        "too_large_for_bin", "bin_full", "bin_unknown", "permanent_delete", "path_too_long", "unexpected_item",
        "no_hold_link", "in_use", "move_failed", "after_check", "partial_move",
    };
    for (size_t i = 0; i < sizeof codes / sizeof codes[0]; i++) {
        clean_why_text(codes[i], "App.exe", buf, sizeof buf);
        CHECK(buf[0] != 0 && strncmp(buf, "It couldn't be cleaned", 22) != 0);
        CHECK(strstr(buf, "{app}") == NULL);
    }
    clean_why_text("missing", NULL, buf, sizeof buf);
    CHECK(strcmp(buf, "It's gone.") == 0);
    clean_why_text("blocked", "Code.exe", buf, sizeof buf);
    CHECK(strcmp(buf, "Code.exe is using it. Close Code.exe, then scan again.") == 0);
    clean_why_text("blocked", "", buf, sizeof buf);
    CHECK(strstr(buf, "{app}") == NULL && strncmp(buf, "An app", 6) == 0);
    clean_why_text("rule_changed", NULL, buf, sizeof buf);
    CHECK(strcmp(buf, "It changed after the scan. Scan again.") == 0);
    clean_why_text("contains_secret", NULL, buf, sizeof buf);
    CHECK(strcmp(buf, "It holds keys or passwords.") == 0);
    clean_why_text("partial_move", NULL, buf, sizeof buf);
    CHECK(strcmp(buf, "A check after the move failed.") == 0);
    clean_why_text("permanent_delete", NULL, buf, sizeof buf);
    CHECK(strcmp(buf, W_OS " didn't let it go to the " W_BIN ".") == 0);
    clean_why_text("own_data", NULL, buf, sizeof buf);
    CHECK(strcmp(buf, "It is a system folder.") == 0);
    clean_why_text("zebra", NULL, buf, sizeof buf);
    CHECK(strcmp(buf, "It couldn't be cleaned (zebra).") == 0);
    clean_why_text(NULL, NULL, buf, sizeof buf);
    CHECK(strcmp(buf, "It couldn't be cleaned ().") == 0);
    char small[12];   /* a small buffer: the text is cut and ends with 0 */
    clean_why_text("bin_full", NULL, small, sizeof small);
    CHECK(strlen(small) == 11);

    CHECK(strcmp(clean_category_text("shader"), "Shader caches") == 0);
    CHECK(strcmp(clean_category_text("appcache"), "App caches") == 0);
    CHECK(strcmp(clean_category_text("pkgcache"), "Package manager caches") == 0);
    CHECK(strcmp(clean_category_text("build"), "Build output") == 0);
    CHECK(strcmp(clean_category_text("ai"), "AI tools") == 0);
    CHECK(strcmp(clean_category_text("leftover"), "Old installers and crash dumps") == 0);
    CHECK(strcmp(clean_category_text("orphan"), "Left by removed apps") == 0);
    CHECK(strcmp(clean_category_text("stale"), "Not used for a long time") == 0);
    CHECK(strcmp(clean_category_text("unknown"), "Other items") == 0);
    CHECK(strcmp(clean_category_text("zebra"), "zebra") == 0);
}

/* A safe item gets its mark when it arrives. The `done` line of the scan does not mark again, so a change of the user
 * during the scan stays. */
TEST(marks_during_scan) {
    CleanModel m;
    clean_init(&m);
    char l[1024];
    feed_line(&m, HELLO);
    cand(l, sizeof l, "c1", "one", 100, "safe", "build", "");
    feed_line(&m, l);
    CHECK(m.n_items == 1 && m.items[0]->marked && m.n_marked == 1);
    cand(l, sizeof l, "c2", "two", 100, "safe", "build", "\"a.exe\"");
    feed_line(&m, l);
    cand(l, sizeof l, "c3", "three", 100, "review", "build", "");
    feed_line(&m, l);
    CHECK(!m.items[1]->marked && !m.items[2]->marked && m.n_marked == 1);
    /* the user changes the marks while the scan works */
    clean_mark_item(&m, 0, false);
    clean_mark_item(&m, 2, true);
    cand(l, sizeof l, "c4", "four", 100, "safe", "build", "");
    feed_line(&m, l);
    feed_line(&m, "{\"v\":1,\"type\":\"done\",\"candidates\":4,\"skipped\":0}");
    CHECK(m.scan_done);
    CHECK(!m.items[0]->marked && !m.items[1]->marked && m.items[2]->marked && m.items[3]->marked);
    CHECK(m.n_marked == 2);
    clean_free(&m);
}

/* Values out of range, a blocked_by of a wrong type and a NUL in a path. */
TEST(hostile_values) {
    CleanModel m;
    clean_init(&m);
    feed_line(&m, HELLO);
    /* numbers: 1e30 is clamped, a negative number gives 0 */
    feed_line(&m, "{\"v\":1,\"type\":\"candidate\",\"id\":\"h1\",\"path\":\"" P "h1\",\"group\":\"safe\",\"size\":1e30,"
                  "\"files\":-5,\"shared\":-1e30}");
    CHECK(m.n_items == 1 && m.items[0]->size == UINT64_MAX && m.items[0]->files == 0 && m.items[0]->shared == 0);
    feed_line(&m, "{\"v\":1,\"type\":\"done\",\"candidates\":1e30,\"skipped\":-7,\"bytes_safe\":1e300}");
    CHECK(m.done_candidates == INT_MAX && m.done_skipped == 0 && m.done_bytes_safe == UINT64_MAX);
    clean_begin_run(&m);
    feed_line(&m, HELLO);
    feed_line(&m, "{\"v\":1,\"type\":\"clean\",\"id\":\"h1\",\"path\":\"" P "h1\",\"result\":\"would_clean\",\"folded\":1e30}");
    feed_line(&m, "{\"v\":1,\"type\":\"clean\",\"id\":\"hx\",\"path\":\"" P "hx\",\"result\":\"kept\",\"folded\":-4,"
                  "\"size\":-1}");
    CHECK(m.n_results == 2 && m.results[0].folded == INT_MAX && m.results[1].folded == 0 && m.results[1].size == 0);
    feed_line(&m, "{\"v\":1,\"type\":\"done\",\"dry_run\":true,\"cleaned\":-1,\"would_clean\":1e30,\"kept\":3.5}");
    CHECK(m.clean_done && m.done_cleaned == 0 && m.done_would_clean == INT_MAX && m.done_kept == 3);
    clean_free(&m);

    /* blocked_by: a string, a number, an array with a value that is not a string, an empty array */
    clean_init(&m);
    feed_line(&m, HELLO);
    feed_line(&m, "{\"v\":1,\"type\":\"candidate\",\"id\":\"b1\",\"path\":\"" P "b1\",\"group\":\"safe\",\"blocked_by\":\"a.exe\"}");
    feed_line(&m, "{\"v\":1,\"type\":\"candidate\",\"id\":\"b2\",\"path\":\"" P "b2\",\"group\":\"safe\",\"blocked_by\":7}");
    feed_line(&m, "{\"v\":1,\"type\":\"candidate\",\"id\":\"b3\",\"path\":\"" P "b3\",\"group\":\"safe\",\"blocked_by\":[\"a.exe\",1]}");
    feed_line(&m, "{\"v\":1,\"type\":\"candidate\",\"id\":\"b4\",\"path\":\"" P "b4\",\"group\":\"safe\",\"blocked_by\":[]}");
    feed_line(&m, "{\"v\":1,\"type\":\"candidate\",\"id\":\"b5\",\"path\":\"" P "b5\",\"group\":\"safe\",\"blocked_by\":null}");
    CHECK(m.n_items == 5 && m.bad_lines == 0);
    for (int i = 0; i < 3; i++) CHECK(m.items[i]->n_blocked > 0 && !m.items[i]->marked);
    CHECK(m.items[3]->n_blocked == 0 && m.items[3]->marked);
    CHECK(m.items[4]->n_blocked > 0 && !m.items[4]->marked);   /* null is there and is not an array */
    clean_mark_item(&m, 0, true);                              /* a blocked item never gets a mark */
    CHECK(!m.items[0]->marked && m.n_marked == 1);
    char buf[256];
    clean_item_why(m.items[0], buf, sizeof buf);
    printf("  why of a blocked_by that is a string: \"%s\"\n", buf);
    CHECK(strcmp(buf, "An app is using it. Close it, then scan again.") == 0);

    /* a NUL in a path: the candidate, the clean line and the exclude line are refused and counted */
    int bad = m.bad_lines;
    feed_line(&m, "{\"v\":1,\"type\":\"candidate\",\"id\":\"n1\",\"path\":\"C:\\\\fx\\\\a\\u0000b\",\"group\":\"safe\"}");
    CHECK(m.n_items == 5 && m.bad_lines == bad + 1);
    clean_begin_run(&m);
    feed_line(&m, HELLO);
    feed_line(&m, "{\"v\":1,\"type\":\"clean\",\"id\":\"b4\",\"path\":\"" P "b4\\u0000x\",\"result\":\"cleaned\"}");
    feed_line(&m, "{\"v\":1,\"type\":\"clean\",\"id\":\"b4\",\"path\":\"" P "b4\",\"result\":\"cleaned\","
                  "\"bin_path\":\"C:\\\\$Recycle.Bin\\\\S-1\\\\$R1\\u0000\"}");
    CHECK(m.n_results == 0 && m.n_items == 5 && m.bad_lines == bad + 3);
    clean_begin_stream(&m, true);
    feed_line(&m, "{\"v\":1,\"type\":\"exclude\",\"path\":\"C:\\\\a\\u0000\",\"time\":\"2026-12-20T00:00:00Z\"}");
    CHECK(m.n_excludes == 0 && m.bad_lines == bad + 4);
    /* a NUL elsewhere in a line, and a plain escape in a path, are still good */
    feed_line(&m, "{\"v\":1,\"type\":\"exclude\",\"path\":\"C:\\\\a\\u0041\",\"time\":\"x\\u0000y\"}");
    CHECK(m.n_excludes == 1 && strcmp(m.excludes[0].path, "C:\\aA") == 0 && m.bad_lines == bad + 4);
    clean_free(&m);
}

/* Each process starts a new stream: a part of a line, a long line, the BOM check, the hello state and a wrong
 * version of the last process do not stay. */
TEST(stream_reset) {
    CleanModel m;
    clean_init(&m);
    feed_line(&m, "{\"v\":2,\"type\":\"hello\",\"tool\":\"ravager\"}");
    CHECK(m.hello && m.wrong_version);
    clean_feed(&m, "{\"v\":1,\"type\":\"cand", 20);   /* the process ended in the middle of a line */
    clean_begin_stream(&m, false);
    CHECK(!m.hello && !m.wrong_version && m.line_len == 0 && m.first_line && !m.skipping);
    /* the next process has a BOM again, and its lines are read */
    clean_feed(&m, "\xEF\xBB\xBF", 3);
    feed_line(&m, HELLO);
    CHECK(m.hello && !m.wrong_version && m.bad_lines == 0);
    char l[1024];
    cand(l, sizeof l, "c1", "x", 1, "safe", "build", "");
    feed_line(&m, l);
    CHECK(m.n_items == 1);
    /* a line that is too long at the end of a process: the next process is not in the skip state */
    char *big = malloc(CLEAN_MAX_LINE + 10);
    memset(big, 'a', CLEAN_MAX_LINE + 10);
    clean_feed(&m, big, CLEAN_MAX_LINE + 10);
    free(big);
    CHECK(m.skipping);
    clean_begin_stream(&m, true);
    CHECK(!m.skipping && m.other_stream);
    feed_line(&m, HELLO);
    CHECK(m.hello && m.n_items == 1);
    /* an error line of another stream (unfold) is a failure of the process, not a stopped clean */
    feed_line(&m, "{\"v\":1,\"type\":\"error\",\"path\":\"C:\\\\x\",\"why\":\"no_fold\"}");
    CHECK(m.error_line && strcmp(m.error_why, "no_fold") == 0 && !m.run_stopped);
    /* bad_data_dir in a clean stream is not a stopped clean either */
    clean_begin_run(&m);
    CHECK(!m.other_stream && !m.error_line);
    feed_line(&m, "{\"v\":1,\"type\":\"error\",\"why\":\"bad_data_dir\",\"error\":\"not absolute\"}");
    CHECK(m.error_line && !m.run_stopped);
    feed_line(&m, "{\"v\":1,\"type\":\"error\",\"why\":\"after_check\"}");
    CHECK(m.run_stopped);
    clean_free(&m);
}

/* The real clean gets only the marked items that the dry run gave as would_clean. A kept line with size 0 takes the
 * size of the list. */
TEST(confirmed_list) {
    CleanModel m;
    clean_init(&m);
    make_scan(&m);   /* c1 to c4 marked (c5 is blocked; c6 and c7 are review) */
    clean_mark_item(&m, clean_find_id(&m, "c6"), true);
    CHECK(clean_confirmed_count(&m, NULL) == 0);   /* no dry run yet */
    clean_begin_run(&m);
    feed_line(&m, HELLO);
    feed_line(&m, "{\"v\":1,\"type\":\"clean\",\"id\":\"c1\",\"path\":\"" P "s\\\\one\",\"size\":500,\"result\":\"would_clean\"}");
    feed_line(&m, "{\"v\":1,\"type\":\"clean\",\"id\":\"c2\",\"path\":\"" P "s\\\\two\",\"size\":100,\"result\":\"would_clean\"}");
    feed_line(&m, "{\"v\":1,\"type\":\"clean\",\"id\":\"c6\",\"path\":\"" P "r\\\\one\",\"size\":9000,\"result\":\"would_clean\"}");
    feed_line(&m, "{\"v\":1,\"type\":\"clean\",\"id\":\"c3\",\"path\":\"" P "b\\\\bb\",\"size\":0,\"result\":\"kept\",\"why\":\"cancelled\"}");
    CHECK(m.n_results == 4 && m.results[3].outcome == CLEAN_KEPT && m.results[3].size == 200);
    /* the user removes the mark of c2 after the dry run */
    clean_mark_item(&m, clean_find_id(&m, "c2"), false);
    bool review = false;
    CHECK(clean_confirmed_count(&m, &review) == 2 && review);
    static Sink s;
    memset(&s, 0, sizeof s);
    CHECK(clean_write_confirmed(&m, sink_cb, &s));
    char want[4096];
    snprintf(want, sizeof want, "%s\n%s\n", scan_lines[0], scan_lines[5]);
    CHECK(strcmp(s.buf, want) == 0);
    clean_free(&m);
}


/* ---- levels and the view ---- */

/* A candidate with a name, an app, a level (NULL: none) and a last_used time (NULL: none). */
static void cand2(char *out, size_t cap, const char *id, const char *tail, unsigned long long size, const char *group,
                  const char *category, const char *app, const char *level, const char *last_used) {
    char lv[64] = "", lu[96] = "";
    if (level) snprintf(lv, sizeof lv, ",\"level\":\"%s\"", level);
    if (last_used) snprintf(lu, sizeof lu, ",\"last_used\":\"%s\"", last_used);
    snprintf(out, cap,
             "{\"v\":1,\"type\":\"candidate\",\"id\":\"%s\",\"path\":\"%s\",\"kind\":\"dir\",\"size\":%llu,"
             "\"files\":1,\"group\":\"%s\",\"category\":\"%s\",\"app\":\"%s\",\"rule\":\"r\",\"reasons\":[],"
             "\"text\":\"t\",\"blocked_by\":[]%s%s}",
             id, tail, size, group, category, app, lv, lu);
}

static int visible_items(const CleanModel *m) {
    int n = 0;
    for (int k = 0; k < m->n_rows; k++) if (m->rows[k].kind == CLEAN_ROW_ITEM) n++;
    return n;
}

TEST(level_words_and_times) {
    CleanLevel l = CLEAN_LEVEL_ALL;
    CHECK(clean_level_parse("surface", &l) && l == CLEAN_LEVEL_SURFACE);
    CHECK(clean_level_parse("DEEP", &l) && l == CLEAN_LEVEL_DEEP);
    CHECK(clean_level_parse("mid-level", &l) && l == CLEAN_LEVEL_MID);
    CHECK(!clean_level_parse("huge", &l) && !clean_level_parse(NULL, &l) && !clean_level_parse("", &l));
    CHECK(!strcmp(clean_level_word(CLEAN_LEVEL_EXTREME), "extreme") && !strcmp(clean_level_text(CLEAN_LEVEL_MID), "Mid-level"));
    CHECK(!strcmp(clean_level_text((CleanLevel)99), "All"));
    CHECK(clean_level_default("shader", "x") == CLEAN_LEVEL_SURFACE && clean_level_default("appcache", NULL) == CLEAN_LEVEL_SURFACE);
    CHECK(clean_level_default("pkgcache", "x") == CLEAN_LEVEL_MID && clean_level_default("leftover", "x") == CLEAN_LEVEL_MID);
    CHECK(clean_level_default("build", "rust-cargo") == CLEAN_LEVEL_DEEP);
    CHECK(clean_level_default("build", "python-env") == CLEAN_LEVEL_EXTREME);   /* a virtual environment */
    CHECK(clean_level_default("ai", "x") == CLEAN_LEVEL_EXTREME && clean_level_default("stale", "x") == CLEAN_LEVEL_EXTREME);
    CHECK(clean_level_default("unknown", "x") == CLEAN_LEVEL_ALL && clean_level_default(NULL, NULL) == CLEAN_LEVEL_ALL);
    CHECK(clean_time_parse("2026-11-21T07:54:16Z") == 1795247656LL);
    CHECK(clean_time_parse("2000-02-29T00:00:00Z") == 951782400LL);
    CHECK(clean_time_parse("2026-11-21") == 1795219200LL);   /* a date with no time: midnight */
    CHECK(clean_time_parse("garbage") == 0 && clean_time_parse(NULL) == 0 && clean_time_parse("2026-13-01T00:00:00Z") == 0);
}

TEST(levels_hide_and_mark) {
    CleanModel m;
    clean_init(&m);
    make_scan(&m);
    /* the levels from the categories: shader and appcache Surface, leftover Mid, build Deep */
    CHECK(m.items[0]->level == CLEAN_LEVEL_SURFACE && m.items[4]->level == CLEAN_LEVEL_SURFACE);
    CHECK(m.items[5]->level == CLEAN_LEVEL_MID && m.items[2]->level == CLEAN_LEVEL_DEEP && m.items[6]->level == CLEAN_LEVEL_DEEP);
    int count[CLEAN_LEVELS];
    uint64_t bytes[CLEAN_LEVELS];
    clean_level_totals(&m, count, bytes);
    CHECK(count[CLEAN_LEVEL_SURFACE] == 3 && bytes[CLEAN_LEVEL_SURFACE] == 650);
    CHECK(count[CLEAN_LEVEL_MID] == 4 && bytes[CLEAN_LEVEL_MID] == 9650);
    CHECK(count[CLEAN_LEVEL_DEEP] == 7 && count[CLEAN_LEVEL_ALL] == 7 && bytes[CLEAN_LEVEL_ALL] == 10060);
    CHECK(m.n_marked == 4);
    /* Surface: the build items go from the rows, the totals and the lists, and they lose their marks */
    clean_set_level(&m, CLEAN_LEVEL_SURFACE);
    CHECK(visible_items(&m) == 3 && m.n_marked == 2 && m.marked_size == 600);
    CHECK(!m.items[2]->marked && !m.items[3]->marked && m.items[2]->hidden);
    CHECK(m.groups[CLEAN_SAFE].count == 3 && m.groups[CLEAN_REVIEW].count == 0);
    Sink s = {0};
    CHECK(clean_write_list(&m, sink_cb, &s));
    CHECK(strstr(s.buf, "\"c1\"") && strstr(s.buf, "\"c2\"") && !strstr(s.buf, "\"c3\"") && !strstr(s.buf, "\"c4\""));
    /* a hidden item keeps no mark: a mark of a group does not reach it */
    clean_mark_group(&m, CLEAN_SAFE, true);
    CHECK(!m.items[2]->marked && m.n_marked == 2);
    /* back to All: the safe build items get their first mark again, the review items stay without one */
    clean_set_level(&m, CLEAN_LEVEL_ALL);
    CHECK(visible_items(&m) == 5 && m.n_marked == 4 && m.items[2]->marked && m.items[3]->marked && !m.items[5]->marked);
    /* the view stays through a new scan (clean_reset) */
    clean_set_level(&m, CLEAN_LEVEL_MID);
    clean_reset(&m);
    CHECK(m.view.level == CLEAN_LEVEL_MID);
    make_scan(&m);
    CHECK(!m.items[2]->marked && m.items[0]->marked && m.n_marked == 2);   /* a build item arrives hidden: no mark */
    clean_free(&m);
}

/* The Clean screen sets view.mark_review: a level marks all that it shows, so the button gives the size of the level. A
 * rule does not set it (the default), and then only the safe items get a first mark. */
TEST(level_marks_all_it_shows) {
    CleanModel m;
    clean_init(&m);
    CHECK(!m.view.mark_review);
    m.view.mark_review = true;
    make_scan(&m);   /* c5 (50 bytes, Surface) is blocked, c6 (9000, Mid) and c7 (10, Deep) are review */
    CHECK(m.n_marked == 6 && m.marked_size == 10010 && !m.items[4]->marked);
    clean_set_level(&m, CLEAN_LEVEL_SURFACE);
    CHECK(m.n_marked == 2 && m.marked_size == 600);
    clean_set_level(&m, CLEAN_LEVEL_MID);
    CHECK(m.n_marked == 3 && m.marked_size == 9600 && m.items[5]->marked);
    clean_set_level(&m, CLEAN_LEVEL_DEEP);
    CHECK(m.n_marked == 6 && m.marked_size == 10010 && m.items[6]->marked);
    /* a mark that the user removed stays away at a deeper level; clean_mark_level gives all of them again */
    clean_mark_item(&m, 5, false);
    clean_set_level(&m, CLEAN_LEVEL_ALL);
    CHECK(!m.items[5]->marked && m.n_marked == 5);
    CHECK(clean_mark_level(&m) == 1 && m.n_marked == 6 && !m.items[4]->marked);
    /* the setting stays through a new scan, and a hidden item arrives with no mark */
    clean_set_level(&m, CLEAN_LEVEL_SURFACE);
    CHECK(clean_mark_level(&m) == 0 && m.n_marked == 2);
    clean_reset(&m);
    make_scan(&m);
    CHECK(m.view.mark_review && m.n_marked == 2 && !m.items[5]->marked);
    clean_free(&m);
}

TEST(level_field_wins) {
    CleanModel m;
    clean_init(&m);
    char a[1024], b[1024];
    cand2(a, sizeof a, "v1", "C:\\\\p\\\\.venv", 4000, "review", "build", "Python", "extreme", NULL);
    cand2(b, sizeof b, "v2", "C:\\\\p\\\\x", 10, "safe", "build", "Python", "bogus", NULL);
    feed_line(&m, HELLO);
    feed_line(&m, a);
    feed_line(&m, b);
    CHECK(m.n_items == 2 && m.items[0]->level == CLEAN_LEVEL_EXTREME);
    CHECK(m.items[1]->level == CLEAN_LEVEL_DEEP);   /* an unknown word: the default of the category */
    clean_set_level(&m, CLEAN_LEVEL_DEEP);
    CHECK(m.items[0]->hidden && !m.items[1]->hidden);
    clean_free(&m);
}

TEST(filter_sort_and_headings) {
    CleanModel m;
    clean_init(&m);
    char l[6][1024];
    cand2(l[0], sizeof l[0], "z", "C:\\\\w\\\\zeta", 900, "safe", "build", "Rust", NULL, "2026-01-01T00:00:00Z");
    cand2(l[1], sizeof l[1], "a", "C:\\\\w\\\\alpha", 10, "safe", "build", "Go", NULL, "2026-12-01T00:00:00Z");
    cand2(l[2], sizeof l[2], "m", "D:\\\\w\\\\mid", 300, "safe", "build", "Rust", NULL, NULL);
    cand2(l[3], sizeof l[3], "s", "D:\\\\cache\\\\Shader", 50, "safe", "shader", "NVIDIA", NULL, "2025-06-01T00:00:00Z");
    cand2(l[4], sizeof l[4], "n", "\\\\\\\\srv\\\\share\\\\obj", 70, "review", "build", "Rust", NULL, NULL);
    feed_line(&m, HELLO);
    for (int i = 0; i < 5; i++) feed_line(&m, l[i]);
    m.groups[CLEAN_REVIEW].open = true;
    clean_rows_build(&m);
    CHECK(visible_items(&m) == 5);
    /* size order in a heading: zeta (900), mid (300), alpha (10) */
    int order[8], n = 0;
    for (int k = 0; k < m.n_rows && n < 8; k++) if (m.rows[k].kind == CLEAN_ROW_ITEM) order[n++] = m.rows[k].item;
    CHECK(order[0] == 0 && order[1] == 2 && order[2] == 1);
    clean_set_sort(&m, CLEAN_SORT_NAME);
    n = 0;
    for (int k = 0; k < m.n_rows && n < 8; k++) if (m.rows[k].kind == CLEAN_ROW_ITEM) order[n++] = m.rows[k].item;
    CHECK(order[0] == 1 && order[1] == 2 && order[2] == 0);   /* alpha, mid, zeta */
    clean_set_sort(&m, CLEAN_SORT_AGE);
    n = 0;
    for (int k = 0; k < m.n_rows && n < 8; k++) if (m.rows[k].kind == CLEAN_ROW_ITEM) order[n++] = m.rows[k].item;
    CHECK(order[0] == 0 && order[1] == 1 && order[2] == 2);   /* the oldest first; no time last */
    /* the search: no case, also the app */
    clean_set_filter(&m, "ALPHA");
    CHECK(visible_items(&m) == 1 && m.n_marked == 1);
    clean_set_filter(&m, "rust");
    CHECK(visible_items(&m) == 3);
    clean_set_filter(&m, "nothing like this");
    CHECK(visible_items(&m) == 0 && m.n_rows == 0 && m.n_marked == 0);
    clean_set_filter(&m, "");
    CHECK(visible_items(&m) == 5 && m.n_marked == 4);
    /* the headings by drive, app and level */
    clean_set_by(&m, CLEAN_BY_DRIVE);
    bool c = false, d = false, net = false;
    for (int k = 0; k < m.n_rows; k++)
        if (m.rows[k].kind == CLEAN_ROW_CATEGORY) {
            const char *t = clean_cat_label(&m, m.rows[k].cat);
            c |= !strcmp(t, "C:");
            d |= !strcmp(t, "D:");
            net |= !strcmp(t, "Network");
        }
#ifdef _WIN32
    CHECK(c && d && net);
#endif
    clean_set_by(&m, CLEAN_BY_APP);
    bool rust = false;
    for (int k = 0; k < m.n_rows; k++)
        if (m.rows[k].kind == CLEAN_ROW_CATEGORY && !strcmp(clean_cat_label(&m, m.rows[k].cat), "Rust")) rust = true;
    CHECK(rust);
    clean_set_by(&m, CLEAN_BY_LEVEL);
    CHECK(m.rows[1].kind == CLEAN_ROW_CATEGORY && !strcmp(clean_cat_label(&m, m.rows[1].cat), "Surface"));   /* Surface first */
    clean_set_by(&m, CLEAN_BY_CATEGORY);
    CHECK(!strcmp(clean_cat_label(&m, m.rows[1].cat), "Build output"));
    /* the marks */
    CHECK(clean_mark_visible(&m, false) == 4 && m.n_marked == 0);
    CHECK(clean_mark_invert(&m) == 5 && m.n_marked == 5);
    CHECK(clean_mark_visible(&m, true) == 0);
    clean_mark_visible(&m, false);
    CHECK(clean_mark_app(&m, "Rust", true) == 3 && m.n_marked == 3);
    CHECK(clean_mark_app(&m, "Rust", false) == 3 && m.n_marked == 0);
    CHECK(clean_mark_app(&m, "", true) == 0);
    /* not used for 180 days on 2026-12-21: zeta (2026-01-01) and Shader (2025-06-01) */
    int64_t now = clean_time_parse("2026-12-21T00:00:00Z");
    CHECK(clean_mark_older(&m, 180, now) == 2 && m.items[0]->marked && m.items[3]->marked && !m.items[1]->marked);
    CHECK(clean_mark_group_safe(&m) == 2 && m.n_marked == 4 && !m.items[4]->marked);
    /* the bytes for each drive */
    char dr[8][CLEAN_DRIVE];
    uint64_t by[8];
    clean_mark_item(&m, 4, true);
    int nd = clean_drive_totals(&m, dr, by, 8);
#ifdef _WIN32
    CHECK(nd == 3);
#else
    CHECK(nd == 1 && !strcmp(dr[0], "/"));
#endif
    uint64_t sum = 0;
    for (int i = 0; i < nd; i++) {
        sum += by[i];
        if (!strcmp(dr[i], "C:")) CHECK(by[i] == 910);
        if (!strcmp(dr[i], "D:")) CHECK(by[i] == 350);
    }
    CHECK(sum == 1330);
    clean_free(&m);
}


TEST(history_text) {
    CleanHist e = { .when = 1795247656, .items = 13, .bytes = 19000, .kind = "clean" };
    snprintf(e.scope, sizeof e.scope, "C:\\Data\tx\ny");   /* a tab and a line break in a path become spaces */
    char *t1 = clean_history_add(NULL, &e, 3);
    CHECK(t1 && !strcmp(t1, "1795247656\t13\t19000\tclean\tC:\\Data x y\n"));
    CleanHist r = { .when = 1795250000, .items = 2, .bytes = 0, .kind = "undo" };
    char *t2 = clean_history_add(t1, &r, 3);
    CleanHist out[8];
    int n = clean_history_parse(t2, out, 8);
    CHECK(n == 2 && !strcmp(out[0].kind, "undo") && out[0].items == 2 && out[1].bytes == 19000 && !strcmp(out[1].scope, "C:\\Data x y"));
    /* at most max_lines lines: the oldest go */
    CleanHist q = { .when = 1795260000, .items = 1, .bytes = 5, .kind = "rule" };
    char *t3 = clean_history_add(t2, &q, 2);
    n = clean_history_parse(t3, out, 8);
    CHECK(n == 2 && !strcmp(out[0].kind, "rule") && !strcmp(out[1].kind, "undo"));
    /* bad lines are skipped */
    n = clean_history_parse("x\t1\t2\tclean\ta\n12\t1\t2\tbogus\ta\n12\t-1\t2\tclean\ta\n\n5\t1\t2\trule\t\n", out, 8);
    CHECK(n == 1 && out[0].when == 5 && out[0].scope[0] == 0);
    CHECK(clean_history_parse(NULL, out, 8) == 0 && clean_history_parse("", out, 8) == 0);
    free(t1);
    free(t2);
    free(t3);
}

/* The number of permanent deletes: a new record, an old record, and what an older version reads. */
TEST(history_deleted) {
    static const char old[] = "100\t4\t50\tclean\tC:\\a\n";
    CleanHist e = { .when = 200, .items = 5, .deleted = 3, .bytes = 70, .kind = "clean" }, out[8];
    char *t = clean_history_add(old, &e, 2);
    /* the line of the clean has its old form; an older version skips the line "gone" as a kind that it does not know */
    CHECK(t && !strcmp(t, "200\t5\t70\tclean\t\n200\t3\t0\tgone\t\n100\t4\t50\tclean\tC:\\a\n"));
    int n = clean_history_parse(t, out, 8);
    CHECK(n == 2 && out[0].items == 5 && out[0].deleted == 3 && !out[0].scope[0]);
    CHECK(out[1].items == 4 && out[1].deleted == 0 && !strcmp(out[1].scope, "C:\\a"));
    CHECK(clean_history_parse(t, out, 1) == 1 && out[0].deleted == 3);
    /* the limit counts cleans, and a number leaves together with its clean */
    CleanHist r = { .when = 300, .items = 1, .bytes = 1, .kind = "rule" };
    char *t2 = clean_history_add(t, &r, 2);
    CHECK(t2 && !strcmp(t2, "300\t1\t1\trule\t\n200\t5\t70\tclean\t\n200\t3\t0\tgone\t\n"));
    char *t3 = clean_history_add(t2, &r, 2);
    CHECK(t3 && !strstr(t3, "gone") && clean_history_parse(t3, out, 8) == 2);
    /* a number without its clean, or larger than its clean */
    CHECK(clean_history_parse("9\t1\t0\tgone\t\n8\t2\t1\tclean\t\n7\t1\t0\tgone\t\n", out, 8) == 1 && out[0].deleted == 0);
    CHECK(clean_history_parse("8\t2\t1\tclean\t\n8\t9\t0\tgone\t\n", out, 8) == 1 && out[0].deleted == 2);
    free(t);
    free(t2);
    free(t3);
    char s[160];
    clean_done_text(3, 0, "2 GB", s, sizeof s);
    CHECK(!strcmp(s, "Moved 3 items (2 GB) to the " W_BIN));
    clean_done_text(3, 3, "2 GB", s, sizeof s);
    CHECK(!strcmp(s, "Deleted 3 items permanently (2 GB)"));
    clean_done_text(3, 2, "2 GB", s, sizeof s);
    CHECK(!strcmp(s, "Moved 1 item to the " W_BIN " and deleted 2 permanently (2 GB)"));
}

TEST(project_marks) {
    CleanModel m;
    clean_init(&m);
    char a[1024], b[1024];
    snprintf(a, sizeof a, "{\"v\":1,\"type\":\"candidate\",\"id\":\"p1\",\"path\":\"C:\\\\w\\\\target\",\"size\":5,\"group\":\"review\","
                          "\"category\":\"build\",\"project\":\"C:\\\\w\",\"blocked_by\":[]}");
    snprintf(b, sizeof b, "{\"v\":1,\"type\":\"candidate\",\"id\":\"p2\",\"path\":\"C:\\\\v\\\\target\",\"size\":5,\"group\":\"review\","
                          "\"category\":\"build\",\"project\":\"C:\\\\v\",\"blocked_by\":[]}");
    feed_line(&m, HELLO);
    feed_line(&m, a);
    feed_line(&m, b);
    CHECK(clean_mark_project(&m, "C:\\w", true) == 1 && m.items[0]->marked && !m.items[1]->marked);
    CHECK(clean_mark_project(&m, "", true) == 0 && clean_mark_project(&m, NULL, true) == 0);
    CHECK(clean_mark_project(&m, "C:\\w", false) == 1 && m.n_marked == 0);
    clean_free(&m);
}

static void limit_scan(CleanModel *m) {
    char l[1024];
    feed_line(m, HELLO);
    cand2(l, sizeof l, "a", "C:\\\\w\\\\a", 500, "safe", "appcache", "=1+1", "surface", "2026-01-01T00:00:00Z"); feed_line(m, l);
    cand2(l, sizeof l, "b", "C:\\\\w\\\\b", 50, "safe", "build", "B", "surface", "2026-06-20T00:00:00Z"); feed_line(m, l);
    cand2(l, sizeof l, "c", "C:\\\\w\\\\c \\\"q\\\"", 5, "review", "empty", "", "all", NULL); feed_line(m, l);
}

TEST(size_age_and_category) {
    CleanModel m;
    clean_init(&m);
    m.view.mark_review = true;
    limit_scan(&m);
    int64_t now = clean_time_parse("2026-07-01T00:00:00Z");
    CHECK(m.n_marked == 3);
    clean_set_limits(&m, 50, 0, now, NULL);
    CHECK(m.n_marked == 2 && !m.items[0]->hidden && !m.items[1]->hidden && m.items[2]->hidden);
    size_t len = 0;
    char *list = clean_write_list_mem(&m, &len);   /* a hidden item never moves, and its mark stays */
    CHECK(list && !strstr(list, "\"id\":\"c\"") && m.items[2]->marked);
    free(list);
    clean_set_limits(&m, 0, 30, now, NULL);        /* an unknown time is not old */
    CHECK(!m.items[0]->hidden && m.items[1]->hidden && m.items[2]->hidden && m.n_marked == 1);
    clean_set_limits(&m, 0, 11, now, NULL);
    CHECK(!m.items[0]->hidden && !m.items[1]->hidden);   /* exactly 11 days */
    clean_set_limits(&m, 0, 0, now, "build");
    CHECK(m.items[0]->hidden && !m.items[1]->hidden && m.n_marked == 1 && m.view.only[0]);
    CHECK(clean_mark_visible(&m, false) == 1 && m.items[0]->marked);
    clean_reset(&m);                               /* the filter stays for the next scan */
    limit_scan(&m);
    CHECK(m.items[0]->hidden && !m.items[1]->hidden);
    clean_set_limits(&m, 0, 0, now, "");
    const char *codes[8];
    CHECK(clean_categories(&m, codes, 8) == 3 && !strcmp(codes[0], "appcache") && !strcmp(codes[2], "empty"));
    clean_set_level(&m, CLEAN_LEVEL_SURFACE);
    CHECK(clean_categories(&m, codes, 8) == 2 && clean_categories(&m, codes, 1) == 1);
    CHECK(!strcmp(clean_category_text("empty"), "Empty folders") && !strcmp(clean_category_text("shortcut"), "Broken shortcuts"));
    clean_free(&m);
}

TEST(reports) {
    CleanModel m;
    clean_init(&m);
    m.view.mark_review = true;
    limit_scan(&m);
    int64_t now = clean_time_parse("2026-07-01T10:20:30Z");
    size_t len = 0;
    char *csv = clean_report(&m, CLEAN_CSV, NULL, now, &len);
    CHECK(csv && len == strlen(csv) && !strncmp(csv, "\xEF\xBB\xBFPath,", 8));
    CHECK(csv && strstr(csv, "\"C:\\w\\a\",\"folder\",\"500\",\"1\",\"safe\",\"App caches\",\"Surface\",\"'=1+1\",\"r\",\"2026-01-01T00:00:00Z\",\"\",\"yes\",\"t\"\r\n"));
    CHECK(csv && strstr(csv, "\"C:\\w\\c \"\"q\"\"\""));   /* also the items of a closed heading (Review first) */
    free(csv);
    char *js = clean_report(&m, CLEAN_JSON, "C:\\w", now, &len);
    JsonNode *root = js ? json_parse(js, len) : NULL;
    CHECK(root && !strcmp(json_get_str(root, "created"), "2026-07-01T10:20:30Z") && !strcmp(json_get_str(root, "scope"), "C:\\w"));
    const JsonNode *items = root ? json_get(root, "items") : NULL;
    CHECK(items && items->type == JSON_ARRAY && items->count == 3 && json_get_num(root, "bytes", 0) == 555);
    json_free(root);
    free(js);
    clean_set_limits(&m, 1000, 0, now, NULL);      /* no item */
    js = clean_report(&m, CLEAN_JSON, NULL, now, &len);
    root = js ? json_parse(js, len) : NULL;
    CHECK(root && json_get(root, "items") && json_get(root, "items")->count == 0 && json_get(root, "scope")->type == JSON_NULL);
    json_free(root);
    free(js);
    CHECK((csv = clean_report(&m, CLEAN_CSV, NULL, now, &len)) != NULL && strchr(csv, '\n') == csv + len - 1);
    free(csv);
    clean_free(&m);
}

static void deleted_and_progress(void) {
    CleanModel m;
    clean_init(&m);
    make_scan(&m);
    CHECK(clean_progress(&m) == 0);
    m.work_total = 1000;
    feed_line(&m, "{\"v\":1,\"type\":\"progress\",\"dirs\":0,\"files\":250,\"bytes\":0,\"path\":\"\"}");
    CHECK(clean_progress(&m) == 0.25);   /* the files of an item in work count */
    int c1 = clean_find_id(&m, "c1");
    CHECK(c1 >= 0);
    uint64_t files = m.items[c1]->files;
    feed_line(&m, "{\"v\":1,\"type\":\"clean\",\"id\":\"c1\",\"path\":\"x\",\"kind\":\"dir\",\"size\":7,\"group\":\"safe\","
                  "\"result\":\"cleaned\",\"deleted\":true,\"left\":3,\"blocked_by\":[]}");
    CHECK(clean_find_id(&m, "c1") < 0 && m.n_results == 1);
    CHECK(m.results[0].deleted && m.results[0].left == 3 && !m.results[0].bin_path && m.work_deleted == files);
    m.work_done = 5000;
    CHECK(clean_progress(&m) == 1);
    char names[2][CLEAN_APP_CAP];
    int items = 0;
    uint64_t bytes = 0;
    CHECK(clean_blocking_apps(&m, names, 2, &items, &bytes) >= 1 && items >= 1 && bytes > 0 && names[0][0]);
    clean_free(&m);
}

int main(void) {
    RUN(deleted_and_progress);
    RUN(marks_during_scan);
    RUN(hostile_values);
    RUN(stream_reset);
    RUN(confirmed_list);
    RUN(all_line_types);
    RUN(chunks_and_line_ends);
    RUN(bad_and_missing);
    RUN(unicode_paths);
    RUN(too_long_line);
    RUN(rows_order);
    RUN(marks_and_totals);
    RUN(list_output);
    RUN(apply_clean_run);
    RUN(wrong_version);
    RUN(remove_items);
    RUN(why_texts);
    RUN(level_words_and_times);
    RUN(levels_hide_and_mark);
    RUN(level_marks_all_it_shows);
    RUN(level_field_wins);
    RUN(filter_sort_and_headings);
    RUN(history_text);
    RUN(history_deleted);
    RUN(project_marks);
    RUN(size_age_and_category);
    RUN(reports);
    return TEST_EXIT();
}
