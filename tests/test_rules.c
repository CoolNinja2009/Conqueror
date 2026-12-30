/* test_rules.c: the rule model (src/rules.c): YAML reading, format checks, conditions, placeholders, schedules,
 * hotkeys and the hash. Then the engine (src/rules_engine.c): the rules folder, review, the rules thread, settle,
 * pause, the rate limit, the loop guard, the hooks, the schedule clock and the run log. The engine tests use
 * fixture folders under %TEMP% (CONQUEROR_STATE_DIR and CONQUEROR_RULES_DIR) and delete them at the end.
 *
 * The registry here is a small table, as in test_commands.c. */
#include "test.h"
#ifndef _WIN32
#include <sys/xattr.h>
#endif
#include "../src/cmd.h"
#include "../src/db.h"
#include "../src/rules.h"
#include "../src/rules_engine.h"
#include "../src/plat/plat_hotkey.h"
#include "../src/plat/plat_time.h"

#include <crtdbg.h>
#include <stdio.h>
#include <stdlib.h>

enum { T_COPY = 1, T_MOVE, T_DELETE, T_TAB_NEW, T_NOTIFY, T_RENAME, T_EDIT, T_VIEW, T_GO, T_SELECT, T_PASTE, T_CLEAN, T_CLEAN_SAFE, T_CLEAN_AUTO, T_CLEAN_DEEP };
static const char *const t_levels[] = { "surface", "mid", "deep", "extreme", "all", NULL };

static const char *const how[] = { "permanent", NULL };

static const CmdDef table[] = {
    { T_COPY, "copy", NULL, "Copy to Folder", "Copies.", "", 0, CMD_CHANGES_FILES | CMD_SELECTION | CMD_IN_RULES,
      { { "destination", CMD_ARG_FOLDER, true, false, NULL }, { "items", CMD_ARG_PATH, false, true, NULL } }, 2 },
    { T_MOVE, "move", NULL, "Move to Folder", "Moves.", "", 0, CMD_CHANGES_FILES | CMD_SELECTION | CMD_IN_RULES,
      { { "destination", CMD_ARG_FOLDER, false, false, NULL }, { "items", CMD_ARG_PATH, false, true, NULL } }, 2 },
    { T_DELETE, "delete", NULL, "Delete", "Deletes.", "Del", 0, CMD_CHANGES_FILES | CMD_SELECTION | CMD_IN_RULES,
      { { "how", CMD_ARG_CHOICE, true, false, how }, { "items", CMD_ARG_PATH, false, true, NULL } }, 2 },
    { T_TAB_NEW, "tab", "new", "New tab", "Opens a tab.", "Ctrl+T", 0, CMD_IN_RULES,
      { { "folders", CMD_ARG_FOLDER, true, true, NULL } }, 1 },
    { T_NOTIFY, "notify", NULL, "Notify", "Shows a toast.", "", 0, CMD_IN_RULES,
      { { "text", CMD_ARG_TEXT, false, true, NULL } }, 1 },
    { T_RENAME, "rename", NULL, "Rename", "Renames.", "F2", 0, CMD_CHANGES_FILES | CMD_IN_RULES,
      { { "name", CMD_ARG_NAME, false, false, NULL } }, 1 },
    { T_EDIT, "edit", NULL, "Edit", "Opens the editor.", "", 0, CMD_SELECTION, { { "file", CMD_ARG_PATH, true, false, NULL } }, 1 },
    { T_VIEW, "view", "details", "View as details", "Details.", "Ctrl+Alt+J", 0, 0, { { 0 } }, 0 },
    { T_GO, "go", NULL, "Go to a folder", "Goes.", "", 0, 0, { { "folder", CMD_ARG_FOLDER, false, false, NULL } }, 1 },
    { T_SELECT, "select", "all", "Select all", "Selects.", "Ctrl+A", 0, 0, { { 0 } }, 0 },
    { T_PASTE, "paste", NULL, "Paste", "Pastes.", "Ctrl+V", 0, CMD_CHANGES_FILES, { { 0 } }, 0 },
    /* as in ui_commands.c: the screen is not for rules; `clean safe` changes files with no items */
    { T_CLEAN, "clean", NULL, "Clean", "Finds.", "", 0, 0, { { "folder", CMD_ARG_FOLDER, true, false, NULL } }, 1 },
    { T_CLEAN_SAFE, "clean", "safe", "Clean the safe items", "Cleans.", "", 0, CMD_IN_RULES | CMD_RULE_DRY_RUN | CMD_NO_PALETTE,
      { { "folder", CMD_ARG_FOLDER, true, false, NULL } }, 1 },
    { T_CLEAN_AUTO, "clean", "auto", "Clean the safe items of a level", "Cleans.", "", 0,
      CMD_IN_RULES | CMD_RULE_DRY_RUN | CMD_NO_PALETTE,
      { { "level", CMD_ARG_CHOICE, false, false, t_levels }, { "folder", CMD_ARG_FOLDER, true, false, NULL } }, 2 },
    { T_CLEAN_DEEP, "clean", "deep", "Clean: Deep", "Opens.", "", 0, 0, { { "folder", CMD_ARG_FOLDER, true, false, NULL } }, 1 },
};

/* ---- helpers --------------------------------------------------------------------------------------------------- */

static RuleSet parse(const char *text) {
    RuleSet s;
    memset(&s, 0, sizeof s);
    rules_parse_file(text, strlen(text), "test.yaml", &s);
    return s;
}

static void print_issues(const RuleSet *s) {
    for (int i = 0; i < s->issue_count; i++)
        printf("    %s %d:%d %s%s\n", s->issues[i].file, s->issues[i].line, s->issues[i].column,
               s->issues[i].warning ? "(warning) " : "", s->issues[i].text);
}

static bool has_issue(const RuleSet *s, const char *part, bool warning) {
    for (int i = 0; i < s->issue_count; i++)
        if (s->issues[i].warning == warning && strstr(s->issues[i].text, part)) return true;
    return false;
}

static uint64_t at(int y, int m, int d, int h, int mi) {
    PlatDate pd = { y, m, d, 0, h, mi, 0, 0 };
    uint64_t ft = 0;
    plat_time_from_local(&pd, &ft);
    return ft;
}

static bool local_is(uint64_t ft, int y, int m, int d, int h, int mi) {
    PlatDate p;
    return plat_time_to_local(ft, &p) && p.year == y && p.month == m && p.day == d && p.hour == h && p.minute == mi;
}

#define BASE_HEAD "name: r\non:\n  - folder: \"C:\\\\Watch\"\n"
#define BASE_DO "do:\n  - \":notify hi\"\n"
#define SPEC_BODY \
    "on:\n" \
    "  - folder: \"%USERPROFILE%\\\\Downloads\"\n" \
    "    event: created\n" \
    "if:\n" \
    "  name: \"*invoice*.pdf\"\n" \
    "do:\n" \
    "  - \":move {file} D:\\\\Documents\\\\Invoices\\\\{year}\"\n"
#define SPEC_RULE "name: Sort downloaded invoices\n" SPEC_BODY

static RuleItem item_of(const char *path) {
    RuleItem it;
    memset(&it, 0, sizeof it);
    it.path = path;
    return it;
}

/* ---- the example of the spec ----------------------------------------------------------------------------------- */

TEST(spec_example) {
    RuleSet s = parse(SPEC_RULE);
    if (s.count != 1) print_issues(&s);
    CHECK(s.count == 1);
    CHECK(rules_error_count(&s) == 0);
    if (s.count == 1) {
        Rule *r = &s.rules[0];
        CHECK(!strcmp(r->name, "Sort downloaded invoices"));
        CHECK(r->enabled && r->ntrig == 1 && r->nact == 1);
        CHECK(r->trig[0].kind == RULE_TRIG_FOLDER && r->trig[0].event == RULE_EV_CREATED);
        CHECK(r->trig[0].settle_ms == 2000 && !r->trig[0].subfolders);
        wchar_t prof[MAX_PATH];
        GetEnvironmentVariableW(L"USERPROFILE", prof, MAX_PATH);
        char want[MAX_PATH * 3];
        WideCharToMultiByte(CP_UTF8, 0, prof, -1, want, sizeof want, NULL, NULL);
        strcat(want, "\\Downloads");
        CHECK(r->trig[0].path && !_stricmp(r->trig[0].path, want));
        CHECK(r->changes_files && r->conflict == RULE_CONFLICT_KEEP_BOTH);
        CHECK(r->act[0].kind == RULE_ACT_COMMAND && r->act[0].def->id == T_MOVE && r->act[0].argc == 2);
        CHECK(r->act[0].items_first && r->act[0].batch_word == 0);   /* {file} first: the item, then the folder */

        RuleItem yes = item_of("C:\\Users\\me\\Downloads\\Invoice-03.pdf");
        RuleItem no = item_of("C:\\Users\\me\\Downloads\\notes.txt");
        CHECK(rules_match(r, &yes, at(2026, 5, 17, 12, 0)));
        CHECK(!rules_match(r, &no, at(2026, 5, 17, 12, 0)));

        RuleArgv v;
        char err[200];
        CHECK(rules_expand(r, &r->act[0], &yes, at(2026, 5, 17, 12, 30), &v, err, sizeof err));
        if (v.argc == 2) {
            CHECK(!strcmp(v.argv[0], "C:\\Users\\me\\Downloads\\Invoice-03.pdf"));
            CHECK(!strcmp(v.argv[1], "D:\\Documents\\Invoices\\2026"));
        }
        rules_argv_free(&v);
    }
    rules_free(&s);
}

/* ":move {file} <folder>" (the PRODUCT_SPEC form): {file} is the item also when the folder has item placeholders. */
TEST(items_first) {
    RuleSet s = parse(BASE_HEAD "do:\n  - \":move {file} D:\\\\X\\\\{ext}\"\n  - \":copy {file} {dir}\\\\{year}\"\n"
                      "  - \":move {file} D:\\\\Out\"\n  - \":move D:\\\\{ext} {file}\"\n");
    CHECK(s.count == 1);
    if (s.count == 1) {
        const Rule *r = &s.rules[0];
        CHECK(r->nact == 4);
        CHECK(r->act[0].items_first && r->act[0].batch_word == -1);   /* {ext}: one run for each item */
        CHECK(r->act[1].items_first && r->act[1].batch_word == -1);
        CHECK(r->act[2].items_first && r->act[2].batch_word == 0);    /* all items in one run */
        CHECK(!r->act[3].items_first && r->act[3].batch_word == -1);  /* the registry form */
        RuleItem it = item_of("C:\\Downloads\\a.pdf");
        RuleArgv v;
        char err[200];
        CHECK(rules_expand(r, &r->act[0], &it, at(2026, 1, 2, 3, 4), &v, err, sizeof err));
        CHECK(v.argc == 2 && !strcmp(v.argv[0], "C:\\Downloads\\a.pdf") && !strcmp(v.argv[1], "D:\\X\\pdf"));
        rules_argv_free(&v);
        CHECK(rules_expand(r, &r->act[1], &it, at(2026, 1, 2, 3, 4), &v, err, sizeof err));
        CHECK(v.argc == 2 && !strcmp(v.argv[0], "C:\\Downloads\\a.pdf") && !strcmp(v.argv[1], "C:\\Downloads\\2026"));
        rules_argv_free(&v);
        CHECK(rules_expand(r, &r->act[2], NULL, at(2026, 1, 2, 3, 4), &v, err, sizeof err));
        CHECK(v.argc == 1 && !strcmp(v.argv[0], "D:\\Out"));   /* the items of the run go in `paths` */
        rules_argv_free(&v);
    }
    rules_free(&s);
}

TEST(batch_word) {
    RuleSet s = parse(BASE_HEAD "do:\n  - \":move D:\\\\Out\\\\{year} {file}\"\n  - \":copy D:\\\\Out {file}\"\n  - \":copy D:\\\\{name} {file}\"\n");
    CHECK(s.count == 1);
    if (s.count == 1) {
        CHECK(s.rules[0].act[0].batch_word == 1);
        CHECK(s.rules[0].act[1].batch_word == 1);
        CHECK(s.rules[0].act[2].batch_word == -1);   /* a second item placeholder: one run for each item */
        CHECK(!s.rules[0].act[0].items_first && !s.rules[0].act[1].items_first && !s.rules[0].act[2].items_first);
        RuleArgv v;
        char err[200];
        CHECK(rules_expand(&s.rules[0], &s.rules[0].act[0], NULL, at(2026, 1, 2, 3, 4), &v, err, sizeof err));
        CHECK(v.argc == 1 && !strcmp(v.argv[0], "D:\\Out\\2026"));
        rules_argv_free(&v);
    }
    rules_free(&s);
}

/* ---- triggers -------------------------------------------------------------------------------------------------- */

TEST(triggers) {
    RuleSet s = parse(
        "name: all\n"
        "on:\n"
        "  - folder: C:\\Watch\n"
        "    event: renamed\n"
        "    subfolders: true\n"
        "    settle: 5s\n"
        "  - schedule: every 15m\n"
        "    in: C:\\Scan\n"
        "  - schedule: daily 09:30\n"
        "  - hotkey: Ctrl+Alt+J\n"
        "    in: C:\\Scan\n"
        "  - context: Sort these\n"
        "  - menu: Sort these too\n"
        "  - download: finished\n"
        "  - transfer: received\n"
        "    from: My phone\n"
        "  - peer: Desktop\n"
        "    event: online\n"
        "  - peer: online\n"
        "do: \":notify hi\"\n");
    if (s.count != 1) print_issues(&s);
    CHECK(s.count == 1);
    if (s.count == 1) {
        Rule *r = &s.rules[0];
        CHECK(r->ntrig == 10);
        if (r->ntrig == 10) {
            CHECK(r->trig[0].kind == RULE_TRIG_FOLDER && r->trig[0].event == RULE_EV_RENAMED && r->trig[0].subfolders && r->trig[0].settle_ms == 5000);
            CHECK(r->trig[0].path && !strcmp(r->trig[0].path, "C:\\Watch"));
            CHECK(r->trig[1].kind == RULE_TRIG_SCHEDULE && r->trig[1].sched == RULE_SCHED_EVERY && r->trig[1].interval_s == 900);
            CHECK(r->trig[1].path && !strcmp(r->trig[1].path, "C:\\Scan"));
            CHECK(r->trig[2].sched == RULE_SCHED_DAILY && r->trig[2].hour == 9 && r->trig[2].minute == 30 && !r->trig[2].path);
            CHECK(r->trig[3].kind == RULE_TRIG_HOTKEY && r->trig[3].mods == (PLAT_MOD_CTRL | PLAT_MOD_ALT) && r->trig[3].key == PLAT_KEY_J);
            CHECK(r->trig[4].kind == RULE_TRIG_CONTEXT && !strcmp(r->trig[4].label, "Sort these"));
            CHECK(r->trig[5].kind == RULE_TRIG_CONTEXT && !strcmp(r->trig[5].label, "Sort these too"));
            CHECK(r->trig[6].kind == RULE_TRIG_DOWNLOAD);
            CHECK(r->trig[7].kind == RULE_TRIG_TRANSFER && !strcmp(r->trig[7].peer, "My phone"));
            CHECK(r->trig[8].kind == RULE_TRIG_PEER && !strcmp(r->trig[8].peer, "Desktop"));
            CHECK(r->trig[9].kind == RULE_TRIG_PEER && !r->trig[9].peer);
            char d[200];
            rules_describe(&r->trig[0], d, sizeof d);
            CHECK(!strcmp(d, "When a file is renamed in Watch"));
            rules_describe(&r->trig[2], d, sizeof d);
            CHECK(!strcmp(d, "Every day at 09:30"));
            rules_describe(&r->trig[3], d, sizeof d);
            CHECK(!strcmp(d, "Ctrl+Alt+J"));
            rules_describe(&r->trig[4], d, sizeof d);
            CHECK(!strcmp(d, "In the item menu"));
        }
    }
    rules_free(&s);
}

TEST(trigger_defaults_and_one_mapping) {
    RuleSet s = parse("name: one\non:\n  folder: C:\\Watch\ndo: \":notify hi\"\n");
    CHECK(s.count == 1);
    if (s.count == 1) {
        CHECK(s.rules[0].ntrig == 1 && s.rules[0].trig[0].event == RULE_EV_CREATED && s.rules[0].trig[0].settle_ms == 2000);
        CHECK(!s.rules[0].cond);
    }
    rules_free(&s);
    /* "on" in quotes is the same key */
    s = parse("name: q\n\"on\":\n  - hotkey: Win+Shift+F12\ndo: notify hi\n");
    CHECK(s.count == 1);
    if (s.count == 1) CHECK(s.rules[0].trig[0].mods == (PLAT_MOD_WIN | PLAT_MOD_SHIFT) && s.rules[0].trig[0].key == PLAT_KEY_F12);
    rules_free(&s);
}

TEST(schedule_grammar) {
    static const struct { const char *text; bool ok; } cases[] = {
        { "every 1m", true }, { "every 90s", true }, { "every 1h30m", true }, { "every 30s", false }, { "every", false },
        { "hourly", true }, { "hourly 5", false }, { "daily 09:00", true }, { "daily 9:05", true }, { "daily 24:00", false },
        { "daily 09:60", false }, { "daily", false }, { "weekdays 18:00", true }, { "weekly mon,fri 18:00", true },
        { "weekly sun 20:00", true }, { "weekly monday 08:00", true }, { "weekly xyz 08:00", false }, { "weekly 08:00", false },
        { "monthly 1 09:00", true }, { "monthly 28 09:00", true }, { "monthly 29 09:00", false }, { "monthly 0 09:00", false },
        { "yearly", false },
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        char y[200];
        snprintf(y, sizeof y, "name: s\non:\n  - schedule: %s\ndo: notify hi\n", cases[i].text);
        RuleSet s = parse(y);
        if ((s.count == 1) != cases[i].ok) printf("  schedule case \"%s\"\n", cases[i].text);
        CHECK((s.count == 1) == cases[i].ok);
        rules_free(&s);
    }
}

TEST(hotkey_grammar) {
    uint32_t m, k;
    char err[200];
    CHECK(rules_hotkey_parse("ctrl+alt+i", &m, &k, err, sizeof err) && m == (PLAT_MOD_CTRL | PLAT_MOD_ALT) && k == PLAT_KEY_I);
    CHECK(rules_hotkey_parse("Ctrl + Shift + F24", &m, &k, err, sizeof err) && k == PLAT_KEY_F24);
    CHECK(rules_hotkey_parse("Alt+PageDown", &m, &k, err, sizeof err) && k == PLAT_KEY_PAGE_DOWN);
    CHECK(rules_hotkey_parse("Win+Space", &m, &k, err, sizeof err) && k == PLAT_KEY_SPACE);
    CHECK(rules_hotkey_parse("Ctrl+0", &m, &k, err, sizeof err) && k == PLAT_KEY_0);
    CHECK(!rules_hotkey_parse("J", &m, &k, err, sizeof err));            /* no Ctrl, Alt or Win */
    CHECK(!rules_hotkey_parse("Shift+J", &m, &k, err, sizeof err));
    CHECK(!rules_hotkey_parse("Ctrl+Alt", &m, &k, err, sizeof err));     /* no key */
    CHECK(!rules_hotkey_parse("Ctrl+Ctrl+J", &m, &k, err, sizeof err));
    CHECK(!rules_hotkey_parse("Ctrl+J+K", &m, &k, err, sizeof err));
    CHECK(!rules_hotkey_parse("Ctrl+F25", &m, &k, err, sizeof err));
    CHECK(!rules_hotkey_parse("Ctrl+Nope", &m, &k, err, sizeof err));
    CHECK(!rules_hotkey_parse("", &m, &k, err, sizeof err));
    char t[64];
    rules_hotkey_text(PLAT_MOD_WIN | PLAT_MOD_SHIFT | PLAT_MOD_CTRL, PLAT_KEY_F3, t, sizeof t);
    CHECK(!strcmp(t, "Ctrl+Shift+Win+F3"));
    /* the keys text of a registry command is a warning */
    RuleSet s = parse("name: h\non:\n  - hotkey: Ctrl+Alt+J\ndo: notify hi\n");
    CHECK(s.count == 1 && has_issue(&s, "shortcut", true));
    rules_free(&s);
}

/* ---- conditions ------------------------------------------------------------------------------------------------ */

static bool cond_match(const char *cond, const RuleItem *it, uint64_t now) {
    char y[2048];
    snprintf(y, sizeof y, BASE_HEAD "if:\n%s\n" BASE_DO, cond);
    RuleSet s = parse(y);
    bool r = false;
    if (s.count == 1) r = rules_match(&s.rules[0], it, now);
    else { printf("  condition did not load:\n%s\n", cond); print_issues(&s); test_failures++; }
    rules_free(&s);
    return r;
}

TEST(conditions) {
    uint64_t now = at(2026, 6, 1, 12, 0);
    uint64_t day = 86400ull * PLAT_FILETIME_PER_SECOND;
    RuleItem f = item_of("C:\\Data\\Reports\\Q2 Report.PDF");
    f.size = 5 * 1000 * 1000;
    f.modified = now - 40 * day;
    f.created = now - 2 * day;
    RuleItem dir = item_of("C:\\Data\\Reports\\Archive");
    dir.is_dir = true;

    CHECK(cond_match("  name: \"*report*.pdf\"", &f, now));            /* case is not important */
    CHECK(!cond_match("  name: \"*.txt\"", &f, now));
    CHECK(cond_match("  name: [\"*.txt\", \"q? report.*\"]", &f, now));   /* any of them */
    CHECK(cond_match("  path: \"c:\\\\data\\\\*\"", &f, now));
    CHECK(!cond_match("  path: \"c:\\\\other\\\\*\"", &f, now));
    CHECK(cond_match("  type: file", &f, now) && !cond_match("  type: folder", &f, now));
    CHECK(cond_match("  type: folder", &dir, now) && !cond_match("  type: file", &dir, now));
    CHECK(cond_match("  type: document", &f, now) && !cond_match("  type: video", &f, now));
    RuleItem v = item_of("C:\\Movies\\clip.MKV");
    CHECK(cond_match("  type: video", &v, now) && !cond_match("  type: image", &v, now));
    RuleItem img = item_of("C:\\Pics\\a.jpg"), aud = item_of("C:\\Music\\a.flac"), arc = item_of("C:\\a.7z");
    CHECK(cond_match("  type: image", &img, now) && cond_match("  type: audio", &aud, now) && cond_match("  type: archive", &arc, now));
    CHECK(cond_match("  type: [pdf, docx]", &f, now) && !cond_match("  type: [docx]", &f, now));
    CHECK(cond_match("  ext: [\".PDF\", txt]", &f, now) && !cond_match("  ext: pdf", &dir, now));
    CHECK(cond_match("  size: \"> 4 MB\"", &f, now) && !cond_match("  size: \"> 5 MB\"", &f, now));
    CHECK(cond_match("  size: \">= 5 MB\"", &f, now) && cond_match("  size: \"< 1 GB\"", &f, now));
    CHECK(cond_match("  size: \"1 MB..10 MB\"", &f, now) && !cond_match("  size: \"6 MB..10 MB\"", &f, now));
    CHECK(cond_match("  size: \"< 5 MiB\"", &f, now) && !cond_match("  size: \"> 5 MiB\"", &f, now));   /* 5 MB is 4.77 MiB */
    CHECK(cond_match("  size: \"> 4mb\"", &f, now));
    CHECK(!cond_match("  size: \"> 1 B\"", &dir, now));              /* a folder has no size */
    CHECK(cond_match("  modified: \"older than 30d\"", &f, now) && !cond_match("  modified: \"older than 60d\"", &f, now));
    CHECK(cond_match("  modified: \"older 5w\"", &f, now) && !cond_match("  modified: \"newer than 2h\"", &f, now));
    CHECK(cond_match("  created: \"newer than 3d\"", &f, now) && !cond_match("  created: \"newer than 1d\"", &f, now));
    CHECK(cond_match("  modified: \"before 2026-06-01\"", &f, now) && !cond_match("  modified: \"after 2026-06-01\"", &f, now));
    CHECK(cond_match("  created: \"after 2026-05-30\"", &f, now) && !cond_match("  created: \"before 2026-05-30\"", &f, now));
    CHECK(cond_match("  folder: \"c:\\\\data\\\\reports\"", &f, now) && !cond_match("  folder: \"c:\\\\data\"", &f, now));
    /* two keys: all must match */
    CHECK(cond_match("  name: \"*.pdf\"\n  size: \"> 1 MB\"", &f, now) && !cond_match("  name: \"*.pdf\"\n  size: \"> 1 GB\"", &f, now));
    /* any and not */
    CHECK(cond_match("  any:\n    - name: \"*.txt\"\n    - ext: pdf", &f, now));
    CHECK(!cond_match("  any:\n    - name: \"*.txt\"\n    - ext: doc", &f, now));
    CHECK(cond_match("  not:\n    name: \"*.txt\"", &f, now) && !cond_match("  not:\n    ext: pdf", &f, now));
    CHECK(cond_match("  any:\n    - type: folder\n    - name: \"*.pdf\"\n      size: \"> 1 MB\"", &f, now));
    /* peers and tags: nothing until they exist */
    RuleItem p = item_of("C:\\a.txt");
    p.peer = "My phone";
    CHECK(cond_match("  from: my phone", &p, now) && !cond_match("  from: Laptop", &p, now) && !cond_match("  from: my phone", &f, now));
    CHECK(cond_match("  peer: My phone", &p, now));
    CHECK(!cond_match("  tags: red", &f, now));
    RuleSet s = parse(BASE_HEAD "if:\n  tags: [red, blue]\n" BASE_DO);
    CHECK(s.count == 1 && has_issue(&s, "Tags come in a later version", true));
    rules_free(&s);
    /* a folder condition is the folder of a schedule that has no "in" */
    s = parse("name: f\non:\n  - schedule: daily 03:00\nif:\n  folder: C:\\Scan\ndo: notify hi\n");
    CHECK(s.count == 1 && s.rules[0].trig[0].path && !strcmp(s.rules[0].trig[0].path, "C:\\Scan"));
    rules_free(&s);
}

/* ---- errors ---------------------------------------------------------------------------------------------------- */

static void expect_error(const char *label, const char *yaml, const char *part, RuleIssueKind kind, int loaded) {
    RuleSet s = parse(yaml);
    bool found = false;
    for (int i = 0; i < s.issue_count; i++)
        if (!s.issues[i].warning && strstr(s.issues[i].text, part)) {
            found = true;
            if (s.issues[i].kind != kind) { printf("  %s: wrong kind %d\n", label, (int)s.issues[i].kind); test_failures++; }
            if (s.issues[i].line <= 0 && kind != RULE_ISSUE_YAML) { printf("  %s: no line\n", label); test_failures++; }
        }
    test_checks++;
    if (!found || s.count != loaded) {
        test_failures++;
        printf("  FAIL %s: want \"%s\", loaded %d (want %d)\n", label, part, s.count, loaded);
        print_issues(&s);
    }
    rules_free(&s);
}

TEST(error_messages) {
    expect_error("anchor", "name: &a r\non:\n  - folder: C:\\W\ndo: notify hi\n", "anchors, aliases or tags", RULE_ISSUE_YAML, 0);
    expect_error("alias", "x: &a hi\nname: *a\n", "anchors, aliases or tags", RULE_ISSUE_YAML, 0);
    expect_error("tag", "name: !!str r\non:\n  - folder: C:\\W\ndo: notify hi\n", "anchors, aliases or tags", RULE_ISSUE_YAML, 0);
    expect_error("depth", "name: r\nx: [[[[[[[[[1]]]]]]]]]\n", "deeper than 8", RULE_ISSUE_YAML, 0);
    expect_error("syntax", "name: [unclosed\non: x\n", "", RULE_ISSUE_YAML, 0);
    expect_error("unknown key", BASE_HEAD BASE_DO "bogus: 1\n", "Unknown key \"bogus\"", RULE_ISSUE_FORMAT, 0);
    expect_error("unknown trigger key", "name: r\non:\n  - folder: C:\\W\n    nope: 1\ndo: notify hi\n", "Unknown key \"nope\"", RULE_ISSUE_FORMAT, 0);
    expect_error("unknown cond key", BASE_HEAD "if:\n  colour: red\n" BASE_DO, "Unknown key \"colour\"", RULE_ISSUE_FORMAT, 0);
    expect_error("no name", "on:\n  - folder: C:\\W\n" BASE_DO, "needs a name", RULE_ISSUE_FORMAT, 0);
    expect_error("no on", "name: r\n" BASE_DO, "needs \"on\"", RULE_ISSUE_FORMAT, 0);
    expect_error("no do", BASE_HEAD, "needs \"do\"", RULE_ISSUE_FORMAT, 0);
    expect_error("placeholder", BASE_HEAD "do:\n  - \":notify {nope}\"\n", "no placeholder {nope}", RULE_ISSUE_FORMAT, 0);
    expect_error("open brace", BASE_HEAD "do:\n  - \":notify {file\"\n", "has no }", RULE_ISSUE_FORMAT, 0);
    expect_error("clip", BASE_HEAD "do:\n  - \":notify {clip}\"\n", "{clip} can't be used in a rule", RULE_ISSUE_COMMAND, 0);
    expect_error("sel", BASE_HEAD "do:\n  - \":notify {sel}\"\n", "{sel} can't be used in a rule", RULE_ISSUE_COMMAND, 0);
    expect_error("semicolon", BASE_HEAD "do:\n  - \":notify a; notify b\"\n", "Put each command on its own line", RULE_ISSUE_FORMAT, 0);
    expect_error("line break", BASE_HEAD "do:\n  - \"notify a\\nnotify b\"\n", "Put each command on its own line", RULE_ISSUE_FORMAT, 0);
    expect_error("permanent", BASE_HEAD "do:\n  - \":delete permanent {file}\"\n", "can't delete items permanently", RULE_ISSUE_FORMAT, 0);
    expect_error("not in rules", BASE_HEAD "do:\n  - \":edit C:\\\\a.txt\"\n", "can't run in a rule", RULE_ISSUE_COMMAND, 0);
    expect_error("not in rules, paste", BASE_HEAD "do:\n  - \":paste\"\n", "can't run in a rule", RULE_ISSUE_COMMAND, 0);
    expect_error("unknown command", BASE_HEAD "do:\n  - \":frobnicate\"\n", "no command :frobnicate", RULE_ISSUE_COMMAND, 0);
    expect_error("peer suffix", BASE_HEAD "do:\n  - \":notify hi @laptop\"\n", "paired", RULE_ISSUE_COMMAND, 0);
    expect_error("relative action path", BASE_HEAD "do:\n  - \":move out\\\\x C:\\\\a.txt\"\n", "must be a full path", RULE_ISSUE_FORMAT, 0);
    {   /* a script action parses, and its rule changes files (the dry run applies) */
        RuleSet s = parse(BASE_HEAD "do:\n  - script: sort.lua\n");
        CHECK(s.count == 1 && s.issue_count == 0);
        if (s.count == 1) {
            CHECK(s.rules[0].nact == 1 && s.rules[0].act[0].kind == RULE_ACT_SCRIPT);
            CHECK(s.rules[0].act[0].script && !strcmp(s.rules[0].act[0].script, "sort.lua"));
            CHECK(s.rules[0].changes_files);
        }
        rules_free(&s);
    }
    {   /* `clean safe` (with or without a folder) parses, and its rule gets the dry run, also with no items */
        RuleSet s = parse(BASE_HEAD "do:\n  - \":clean safe C:\\\\Data\"\n  - \":clean safe\"\n");
        CHECK(s.count == 1 && s.issue_count == 0);
        if (s.count == 1) {
            CHECK(s.rules[0].nact == 2 && s.rules[0].act[0].def && s.rules[0].act[0].def->id == T_CLEAN_SAFE);
            CHECK(s.rules[0].act[0].argc == 1 && !strcmp(s.rules[0].act[0].argv[0], "C:\\Data"));
            CHECK(s.rules[0].act[1].def && s.rules[0].act[1].def->id == T_CLEAN_SAFE && s.rules[0].act[1].argc == 0);
            CHECK(s.rules[0].changes_files);
        }
        rules_free(&s);
    }
    {   /* `clean auto <level> [folder]`: the level is a word of the list; the rule gets the dry run */
        RuleSet s = parse(BASE_HEAD "do:\n  - \":clean auto deep C:\\\\Data\"\n  - \":clean auto surface\"\n");
        CHECK(s.count == 1 && s.issue_count == 0);
        if (s.count == 1) {
            CHECK(s.rules[0].nact == 2 && s.rules[0].act[0].def && s.rules[0].act[0].def->id == T_CLEAN_AUTO);
            CHECK(s.rules[0].act[0].argc == 2 && !strcmp(s.rules[0].act[0].argv[0], "deep"));
            CHECK(s.rules[0].act[1].argc == 1 && !strcmp(s.rules[0].act[1].argv[0], "surface"));
            CHECK(s.rules[0].changes_files);
        }
        rules_free(&s);
    }
    expect_error("clean auto no level", BASE_HEAD "do:\n  - \":clean auto\"\n", "level", RULE_ISSUE_FORMAT, 0);
    expect_error("clean auto bad level", BASE_HEAD "do:\n  - \":clean auto huge\"\n", "huge", RULE_ISSUE_FORMAT, 0);
    expect_error("clean deep screen", BASE_HEAD "do:\n  - \":clean deep C:\\\\Data\"\n", "can't run in a rule", RULE_ISSUE_COMMAND, 0);
    expect_error("clean screen", BASE_HEAD "do:\n  - \":clean C:\\\\Data\"\n", "can't run in a rule", RULE_ISSUE_COMMAND, 0);
    expect_error("clean safe relative", BASE_HEAD "do:\n  - \":clean safe Data\"\n", "must be a full path", RULE_ISSUE_FORMAT, 0);
    static const char *const script_err = "A script must be a .lua file in the rules folder, such as sort.lua.";
    expect_error("script up", BASE_HEAD "do:\n  - script: ..\\x.lua\n", script_err, RULE_ISSUE_FORMAT, 0);
    expect_error("script folder", BASE_HEAD "do:\n  - script: a\\b.lua\n", script_err, RULE_ISSUE_FORMAT, 0);
    expect_error("script slash", BASE_HEAD "do:\n  - script: a/b.lua\n", script_err, RULE_ISSUE_FORMAT, 0);
    expect_error("script drive", BASE_HEAD "do:\n  - script: 'C:x.lua'\n", script_err, RULE_ISSUE_FORMAT, 0);
    expect_error("script ext", BASE_HEAD "do:\n  - script: x.txt\n", script_err, RULE_ISSUE_FORMAT, 0);
    expect_error("script only ext", BASE_HEAD "do:\n  - script: .lua\n", script_err, RULE_ISSUE_FORMAT, 0);
    CHECK(rules_script_name_ok("sort.lua") && rules_script_name_ok("Sort (2).LUA") && rules_script_name_ok("\xd0\x9f.lua"));
    {
        char longname[128];
        memset(longname, 'a', 96);
        memcpy(longname + 96, ".lua", 5);   /* 100 characters */
        CHECK(rules_script_name_ok(longname));
        memset(longname, 'a', 97);
        memcpy(longname + 97, ".lua", 5);   /* 101 characters */
        CHECK(!rules_script_name_ok(longname));
    }
    expect_error("relative folder", "name: r\non:\n  - folder: Downloads\n" BASE_DO, "must be a full path", RULE_ISSUE_FORMAT, 0);
    expect_error("bad event", "name: r\non:\n  - folder: C:\\W\n    event: sometimes\n" BASE_DO, "\"event\" must be", RULE_ISSUE_FORMAT, 0);
    expect_error("bad settle", "name: r\non:\n  - folder: C:\\W\n    settle: 11m\n" BASE_DO, "\"settle\"", RULE_ISSUE_FORMAT, 0);
    expect_error("bad schedule", "name: r\non:\n  - schedule: sometimes\n" BASE_DO, "isn't a schedule", RULE_ISSUE_FORMAT, 0);
    expect_error("bad hotkey", "name: r\non:\n  - hotkey: J\n" BASE_DO, "needs Ctrl, Alt or Win", RULE_ISSUE_FORMAT, 0);
    expect_error("bad hotkey key", "name: r\non:\n  - hotkey: Ctrl+Nope\n" BASE_DO, "isn't a key", RULE_ISSUE_FORMAT, 0);
    expect_error("two triggers", "name: r\non:\n  - folder: C:\\W\n    hotkey: Ctrl+J\n" BASE_DO, "only one of", RULE_ISSUE_FORMAT, 0);
    expect_error("no trigger kind", "name: r\non:\n  - event: created\n" BASE_DO, "needs one of", RULE_ISSUE_FORMAT, 0);
    expect_error("bad size", BASE_HEAD "if:\n  size: lots\n" BASE_DO, "isn't a size", RULE_ISSUE_FORMAT, 0);
    expect_error("bad time", BASE_HEAD "if:\n  modified: sometime\n" BASE_DO, "isn't a time condition", RULE_ISSUE_FORMAT, 0);
    expect_error("bad type", BASE_HEAD "if:\n  type: thing\n" BASE_DO, "isn't a type", RULE_ISSUE_FORMAT, 0);
    expect_error("bad conflict", BASE_HEAD BASE_DO "conflict: maybe\n", "\"conflict\" must be", RULE_ISSUE_FORMAT, 0);
    expect_error("bad bool", "name: r\nenabled: perhaps\non:\n  - folder: C:\\W\n" BASE_DO, "true or false", RULE_ISSUE_FORMAT, 0);
    expect_error("two same names", BASE_HEAD BASE_DO "---\n" BASE_HEAD BASE_DO, "Another rule in this file has the name", RULE_ISSUE_FORMAT, 1);
    expect_error("two same hotkeys",
                 "name: a\non:\n  - hotkey: Ctrl+Alt+Q\n" BASE_DO "---\nname: b\non:\n  - hotkey: ctrl+alt+q\n" BASE_DO,
                 "uses the hotkey Ctrl+Alt+Q", RULE_ISSUE_FORMAT, 1);
    /* one bad rule does not stop the others in the same file or in the same list */
    expect_error("other rules stay", "- name: bad\n  on:\n    - folder: x\n  do: notify hi\n- name: good\n  on:\n    - folder: C:\\W\n  do: notify hi\n",
                 "must be a full path", RULE_ISSUE_FORMAT, 1);
    expect_error("a value that is not a rule", "- just text\n- name: good\n  on:\n    - folder: C:\\W\n  do: notify hi\n",
                 "group of keys", RULE_ISSUE_FORMAT, 1);
}

TEST(limits) {
    /* a file of more than 256 KB */
    size_t big = 260 * 1024;
    char *text = malloc(big + 1);
    if (text) {
        memset(text, '#', big);
        text[big] = 0;
        expect_error("file size", text, "256 KB", RULE_ISSUE_YAML, 0);
        free(text);
    }
    /* a scalar of more than 4096 bytes */
    char *sc = malloc(5200);
    if (sc) {
        strcpy(sc, "name: ");
        memset(sc + 6, 'x', 4200);
        strcpy(sc + 6 + 4200, "\n");
        expect_error("scalar size", sc, "4096 bytes", RULE_ISSUE_YAML, 0);
        free(sc);
    }
    /* 101 rules in a file: 100 load */
    size_t cap = 200 * 120 + 64;
    char *many = malloc(cap);
    if (many) {
        size_t n = 0;
        for (int i = 0; i < 101; i++)
            n += (size_t)snprintf(many + n, cap - n, "---\nname: r%d\non:\n  - folder: C:\\W\ndo: notify hi\n", i);
        RuleSet s;
        memset(&s, 0, sizeof s);
        int added = rules_parse_file(many, n, "many.yaml", &s);
        CHECK(added == 100 && s.count == 100 && has_issue(&s, "100 rules at most", false));
        /* 500 in all: four more files of 100 fill the set, the next rule is an error */
        for (int f = 0; f < 4; f++) {
            char fn[32];
            snprintf(fn, sizeof fn, "f%d.yaml", f);
            n = 0;
            for (int i = 0; i < 100; i++)
                n += (size_t)snprintf(many + n, cap - n, "---\nname: r%d\non:\n  - folder: C:\\W\ndo: notify hi\n", i);
            rules_parse_file(many, n, fn, &s);
        }
        CHECK(s.count == 500);
        const char *one = "name: extra\non:\n  - folder: C:\\W\ndo: notify hi\n";
        CHECK(rules_parse_file(one, strlen(one), "extra.yaml", &s) == 0 && s.count == 500 && has_issue(&s, "500 rules at most", false));
        rules_free(&s);
        free(many);
    }
}

/* ---- placeholders ---------------------------------------------------------------------------------------------- */

TEST(placeholders_keep_one_word) {
    RuleSet s = parse(BASE_HEAD "do:\n  - \":notify {name}\"\n  - \":rename {name}\"\n  - \":notify {dir} {stem} {ext} {date} {time} {rule}\"\n");
    CHECK(s.count == 1);
    if (s.count == 1) {
        Rule *r = &s.rules[0];
        RuleItem it = item_of("C:\\Users\\me\\a; delete b {x}.txt");
        RuleArgv v;
        char err[200];
        CHECK(rules_expand(r, &r->act[0], &it, at(2026, 3, 4, 5, 6), &v, err, sizeof err));
        CHECK(v.argc == 1 && !strcmp(v.argv[0], "a; delete b {x}.txt"));
        rules_argv_free(&v);
        CHECK(rules_expand(r, &r->act[1], &it, at(2026, 3, 4, 5, 6), &v, err, sizeof err));
        CHECK(v.argc == 1 && !strcmp(v.argv[0], "a; delete b {x}.txt"));
        rules_argv_free(&v);
        CHECK(rules_expand(r, &r->act[2], &it, at(2026, 3, 4, 5, 6), &v, err, sizeof err));
        CHECK(v.argc == 6);
        if (v.argc == 6) {
            CHECK(!strcmp(v.argv[0], "C:\\Users\\me") && !strcmp(v.argv[1], "a; delete b {x}") && !strcmp(v.argv[2], "txt"));
            CHECK(!strcmp(v.argv[3], "2026-03-04") && !strcmp(v.argv[4], "05-06") && !strcmp(v.argv[5], "r"));
        }
        rules_argv_free(&v);
        /* a name with a path separator can't be a name */
        RuleItem bad = item_of("C:\\x\\ok.txt");
        CHECK(rules_expand(r, &r->act[1], &bad, 0, &v, err, sizeof err));
        rules_argv_free(&v);
        /* an item placeholder with no item */
        CHECK(!rules_expand(r, &r->act[0], NULL, 0, &v, err, sizeof err) && strstr(err, "no item"));
        /* the dir of a file in a root */
        RuleItem root = item_of("C:\\top.txt");
        CHECK(rules_expand(r, &r->act[2], &root, 0, &v, err, sizeof err) && !strcmp(v.argv[0], "C:\\"));
        rules_argv_free(&v);
    }
    rules_free(&s);
    /* a path word must be a full path after the expansion, and a quote in a file name is only a character */
    s = parse(BASE_HEAD "do:\n  - \":move {name} C:\\\\a.txt\"\n  - \":move \\\"C:\\\\Out Folder\\\\{stem}\\\" {file}\"\n");
    CHECK(s.count == 1);
    if (s.count == 1) {
        RuleItem it = item_of("C:\\x\\q\"uote; a.txt");
        RuleArgv v;
        char err[200];
        CHECK(!rules_expand(&s.rules[0], &s.rules[0].act[0], &it, 0, &v, err, sizeof err) && strstr(err, "full path"));
        CHECK(rules_expand(&s.rules[0], &s.rules[0].act[1], &it, 0, &v, err, sizeof err));
        CHECK(v.argc == 2 && !strcmp(v.argv[0], "C:\\Out Folder\\q\"uote; a") && !strcmp(v.argv[1], it.path));
        rules_argv_free(&v);
    }
    rules_free(&s);
    /* the environment is expanded in a path word, and not in the hash */
    s = parse(BASE_HEAD "do:\n  - \":tab new %USERPROFILE%\\\\Pictures\"\n");
    CHECK(s.count == 1 && s.rules[0].act[0].argc == 1 && s.rules[0].act[0].argv[0][0] != '%');
    rules_free(&s);
}

/* ---- the hash -------------------------------------------------------------------------------------------------- */

static void hash_of(const char *yaml, uint8_t out[32]) {
    RuleSet s = parse(yaml);
    memset(out, 0, 32);
    if (s.count == 1) rules_hash(&s.rules[0], out);
    else { printf("  hash: rule did not load\n"); print_issues(&s); test_failures++; }
    rules_free(&s);
}

TEST(hash) {
    uint8_t a[32], b[32], c[32], d[32], e[32], f[32];
    hash_of(SPEC_RULE, a);
    char hex[65];
    rules_hash_hex(a, hex);
    CHECK(strlen(hex) == 64);
    hash_of("# a comment\n" SPEC_RULE "# another\n", b);
    CHECK(!memcmp(a, b, 32));
    hash_of("name:   Sort downloaded invoices   # same\non:\n    -   folder:   \"%USERPROFILE%\\\\Downloads\"\n        event: created\nif: {name: \"*invoice*.pdf\"}\n"
            "do: [ \"move   {file}   D:\\\\Documents\\\\Invoices\\\\{year}\" ]\nconflict: keep-both\n", c);
    CHECK(!memcmp(a, c, 32));   /* the same rule in other YAML forms and with the defaults written out */
    hash_of("name: Renamed\n" SPEC_BODY, d);
    CHECK(!memcmp(a, d, 32));   /* the name is not part of the hash */
    hash_of("name: Sort downloaded invoices\non:\n  - folder: \"%USERPROFILE%\\\\Downloads\"\n    event: created\nif:\n  name: \"*invoice*.pdf\"\n"
            "do:\n  - \":move {file} D:\\\\Documents\\\\Other\\\\{year}\"\n", e);
    CHECK(memcmp(a, e, 32) != 0);   /* a new action */
    hash_of("name: Sort downloaded invoices\non:\n  - folder: \"%USERPROFILE%\\\\Downloads\"\n    event: created\nif:\n  name: \"*invoice*.pdf\"\n"
            "do:\n  - \":move {file} D:\\\\Documents\\\\Invoices\\\\{year}\"\nconflict: replace\n", f);
    CHECK(memcmp(a, f, 32) != 0);   /* a new conflict rule */
    hash_of("name: Sort downloaded invoices\non:\n  - folder: \"%USERPROFILE%\\\\Downloads\"\n    event: created\nif:\n  name: \"*invoice*.png\"\n"
            "do:\n  - \":move {file} D:\\\\Documents\\\\Invoices\\\\{year}\"\n", f);
    CHECK(memcmp(a, f, 32) != 0);   /* a new condition */
    /* text that could run two fields together must not give the same hash */
    uint8_t g[32], h[32];
    hash_of(BASE_HEAD "do:\n  - \":notify a b\"\n", g);
    hash_of(BASE_HEAD "do:\n  - \":notify \\\"a b\\\"\"\n", h);
    CHECK(memcmp(g, h, 32) != 0);
    /* a change at the end of a long pattern is a change */
    char x[1600], y[2048];
    memset(x, 'a', sizeof x);
    x[sizeof x - 1] = 0;
    snprintf(y, sizeof y, BASE_HEAD "if:\n  name: \"%s1\"\n" BASE_DO, x);
    hash_of(y, g);
    snprintf(y, sizeof y, BASE_HEAD "if:\n  name: \"%s2\"\n" BASE_DO, x);
    hash_of(y, h);
    CHECK(memcmp(g, h, 32) != 0);
}

TEST(label_and_time_text) {
    char y[1024], label[200] = "";
    for (int i = 0; i < 60; i++) strcat(label, "\xD0\x96");   /* 60 characters, 120 bytes */
    snprintf(y, sizeof y, "name: l\non:\n  - context: \"%s\"\ndo: notify hi\n", label);
    RuleSet s = parse(y);
    CHECK(s.count == 1 && !s.issue_count);
    rules_free(&s);
    snprintf(y, sizeof y, "name: l\non:\n  - context: \"%s!\"\ndo: notify hi\n", label);
    s = parse(y);
    CHECK(s.issue_count > 0);
    rules_free(&s);
    s = parse(BASE_HEAD "if:\n  modified: before 2026-01-01 10:00pm\n" BASE_DO);
    CHECK(s.issue_count > 0);
    rules_free(&s);
}

/* ---- schedules ------------------------------------------------------------------------------------------------- */

static RuleTrigger sched_of(const char *text) {
    static RuleSet sets[16];
    static int n;
    RuleSet *s = &sets[n++ % 16];
    rules_free(s);
    char y[200];
    snprintf(y, sizeof y, "name: s\non:\n  - schedule: %s\ndo: notify hi\n", text);
    rules_parse_file(y, strlen(y), "t.yaml", s);
    RuleTrigger t;
    memset(&t, 0, sizeof t);
    if (s->count == 1) t = s->rules[0].trig[0];
    else { printf("  schedule did not load: %s\n", text); test_failures++; }
    return t;
}

TEST(next_time) {
    RuleTrigger t;
    uint64_t n;
    t = sched_of("every 15m");
    CHECK(rules_next_time(&t, 1000) == 1000 + 900 * PLAT_FILETIME_PER_SECOND);
    t = sched_of("hourly");
    n = rules_next_time(&t, at(2026, 12, 31, 23, 30));
    CHECK(local_is(n, 2027, 1, 1, 0, 0));
    t = sched_of("daily 09:00");
    CHECK(local_is(rules_next_time(&t, at(2026, 1, 31, 10, 0)), 2026, 2, 1, 9, 0));            /* across a month end */
    CHECK(local_is(rules_next_time(&t, at(2026, 1, 31, 8, 0)), 2026, 1, 31, 9, 0));
    CHECK(local_is(rules_next_time(&t, at(2026, 1, 31, 9, 0)), 2026, 2, 1, 9, 0));             /* the time itself is past */
    CHECK(local_is(rules_next_time(&t, at(2026, 12, 31, 9, 1)), 2027, 1, 1, 9, 0));            /* across a year end */
    t = sched_of("weekdays 18:00");
    CHECK(local_is(rules_next_time(&t, at(2026, 1, 30, 19, 0)), 2026, 2, 2, 18, 0));           /* Friday evening to Monday */
    t = sched_of("weekly mon,fri 18:00");
    CHECK(local_is(rules_next_time(&t, at(2026, 12, 31, 19, 0)), 2027, 1, 1, 18, 0));          /* Thursday to Friday, across the year */
    CHECK(local_is(rules_next_time(&t, at(2027, 1, 1, 18, 0)), 2027, 1, 4, 18, 0));
    t = sched_of("weekly sun 20:00");
    CHECK(local_is(rules_next_time(&t, at(2026, 2, 25, 8, 0)), 2026, 3, 1, 20, 0));            /* Sunday 1 March 2026 */
    t = sched_of("monthly 28 09:00");
    CHECK(local_is(rules_next_time(&t, at(2026, 2, 28, 10, 0)), 2026, 3, 28, 9, 0));
    CHECK(local_is(rules_next_time(&t, at(2026, 12, 28, 10, 0)), 2027, 1, 28, 9, 0));
    t = sched_of("monthly 1 00:30");
    CHECK(local_is(rules_next_time(&t, at(2026, 1, 31, 23, 59)), 2026, 2, 1, 0, 30));
    /* the trigger that is not a schedule */
    RuleTrigger f;
    memset(&f, 0, sizeof f);
    CHECK(rules_next_time(&f, 100) == 0);

    /* each day of 2026: the same local time, whatever the daylight-saving changes of this computer are */
    t = sched_of("daily 09:00");
    uint64_t cur = at(2026, 1, 1, 0, 0);
    int y = 2026, m = 1, d = 1;
    bool all_ok = true;
    for (int i = 0; i < 365; i++) {
        uint64_t nx = rules_next_time(&t, cur);
        if (!(nx > cur) || !local_is(nx, y, m, d, 9, 0)) { all_ok = false; printf("  daily: day %d is wrong\n", i); break; }
        PlatDate p;
        plat_time_to_local(nx + 86400ull * PLAT_FILETIME_PER_SECOND, &p);   /* the next day, near the same time */
        cur = nx;
        y = p.year; m = p.month; d = p.day;
    }
    CHECK(all_ok);
    /* hourly across the whole year: each step is one local hour, at minute 00, and never goes back */
    t = sched_of("hourly");
    cur = at(2026, 1, 1, 0, 0);
    bool hours_ok = true;
    for (int i = 0; i < 24 * 365 && hours_ok; i++) {
        uint64_t nx = rules_next_time(&t, cur);
        PlatDate p;
        if (!(nx > cur) || nx - cur > 2 * 3600ull * PLAT_FILETIME_PER_SECOND || !plat_time_to_local(nx, &p) || p.minute != 0) {
            hours_ok = false;
            printf("  hourly: step %d is wrong\n", i);
        }
        cur = nx;
    }
    CHECK(hours_ok);
    /* a computer that sleeps for two days gets one next time, not a list of missed times */
    t = sched_of("daily 09:00");
    CHECK(local_is(rules_next_time(&t, at(2026, 3, 10, 9, 30) + 2 * 86400ull * PLAT_FILETIME_PER_SECOND), 2026, 3, 13, 9, 0));
}

/* ---- random damage --------------------------------------------------------------------------------------------- */

static unsigned long long rng_state = 88172645463325252ull;
static unsigned rnd(void) {
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 7;
    rng_state ^= rng_state << 17;
    return (unsigned)(rng_state >> 16);
}

static const char *const fuzz_seed =
    SPEC_RULE
    "---\n"
    "name: Many things\nenabled: true\non:\n  - schedule: weekly mon,fri 18:00\n    in: C:\\Scan\n  - hotkey: Ctrl+Alt+F11\n  - menu: Do it\n"
    "  - transfer: received\n    from: Phone\nif:\n  any:\n    - name: [\"*.pdf\", \"a?c*\"]\n    - type: [png, jpg]\n"
    "  not:\n    size: \"< 10 KB\"\n  modified: older than 30d\ndo:\n  - \":copy D:\\\\Out\\\\{year}-{month} {file}\"\n  - notify {name} {stem}\n"
    "  - script: a.lua\nconflict: skip\n";

TEST(random_damage) {
    size_t len = strlen(fuzz_seed);
    char *buf = malloc(len + 64);
    CHECK(buf != NULL);
    if (!buf) return;
    int loaded = 0;
#ifdef _DEBUG
    _CrtMemState before, after, diff;
#endif
    for (int round = 0; round < 2002; round++) {
#ifdef _DEBUG
        if (round == 2) _CrtMemCheckpoint(&before);
#endif   /* after two rounds, so one-time allocations are not counted */
        size_t n = len;
        memcpy(buf, fuzz_seed, len);
        int edits = 1 + (int)(rnd() % 4);
        for (int e = 0; e < edits; e++) {
            unsigned kind = rnd() % 4;
            size_t pos = n ? rnd() % n : 0;
            if (kind == 0) buf[pos] = (char)rnd();
            else if (kind == 1 && n > 1) { memmove(buf + pos, buf + pos + 1, n - pos - 1); n--; }
            else if (kind == 2 && n + 1 < len + 64) { memmove(buf + pos + 1, buf + pos, n - pos); buf[pos] = (char)rnd(); n++; }
            else { static const char pool[] = "&*!{}[]:-#\n\"'%;|>\t "; buf[pos] = pool[rnd() % (sizeof pool - 1)]; }
        }
        RuleSet s;
        memset(&s, 0, sizeof s);
        rules_parse_file(buf, n, "fuzz.yaml", &s);
        loaded += s.count;
        for (int i = 0; i < s.count; i++) {   /* the parts that use a rule must not crash on a rule that loaded */
            RuleItem it = item_of("C:\\Data\\file name.pdf");
            uint8_t h[32];
            rules_match(&s.rules[i], &it, at(2026, 1, 1, 0, 0));
            rules_hash(&s.rules[i], h);
            for (int a = 0; a < s.rules[i].nact; a++) {
                RuleArgv v;
                char err[200];
                if (s.rules[i].act[a].kind == RULE_ACT_COMMAND &&
                    rules_expand(&s.rules[i], &s.rules[i].act[a], &it, at(2026, 1, 1, 0, 0), &v, err, sizeof err))
                    rules_argv_free(&v);
            }
            for (int t = 0; t < s.rules[i].ntrig; t++) rules_next_time(&s.rules[i].trig[t], at(2026, 1, 1, 0, 0));
        }
        rules_free(&s);
    }
#ifdef _DEBUG
    _CrtMemCheckpoint(&after);
#endif
    CHECK(loaded > 0);   /* some of the damaged files still have rules: the loop does reach the deep code */
#ifdef _DEBUG
    CHECK(!_CrtMemDifference(&diff, &before, &after));
    if (diff.lSizes[_NORMAL_BLOCK]) printf("  leak: %ld bytes in normal blocks\n", (long)diff.lSizes[_NORMAL_BLOCK]);
#endif
    free(buf);
}

/* ---- the examples note ----------------------------------------------------------------------------------------- */

#ifdef _WIN32
static char *read_whole(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *b = malloc((size_t)n + 1);
    if (b && fread(b, 1, (size_t)n, f) == (size_t)n) { b[n] = 0; *len = (size_t)n; fclose(f); return b; }
    free(b);
    fclose(f);
    return NULL;
}
#endif

TEST(examples_note) {
#ifndef _WIN32      /* a build folder in the source finds the note, one outside does not */
    printf("  the examples have Windows paths: skipped\n");
#else
    char path[512];
    char *text = NULL;
    size_t len = 0;
    static const char *const up[] = { "", "..\\", "..\\..\\", "..\\..\\..\\", "..\\..\\..\\..\\" };
    for (size_t i = 0; i < sizeof up / sizeof *up && !text; i++) {
        snprintf(path, sizeof path, "%sdocs\\notes\\automation-examples.md", up[i]);
        text = read_whole(path, &len);
    }
    if (!text) { printf("  docs/notes/automation-examples.md not found: skipped\n"); return; }
    int blocks = 0, loaded = 0, hard = 0;
    for (char *p = text; (p = strstr(p, "```yaml")) != NULL;) {   /* a checkout can have \r\n line ends */
        p += 7;
        if (*p == '\r') p++;
        if (*p != '\n') continue;
        p++;
        char *end = strstr(p, "```");
        if (!end) break;
        blocks++;
        RuleSet s;
        memset(&s, 0, sizeof s);
        rules_parse_file(p, (size_t)(end - p), "automation-examples.md", &s);
        loaded += s.count;
        for (int i = 0; i < s.issue_count; i++) {
            const RuleIssue *is = &s.issues[i];
            if (is->warning) continue;
            if (is->kind == RULE_ISSUE_COMMAND) { printf("  example %d, line %d: %s\n", blocks, is->line, is->text); continue; }
            printf("  FAIL example %d, line %d: %s\n", blocks, is->line, is->text);
            hard++;
        }
        rules_free(&s);
        p = end + 3;
    }
    printf("  %d example blocks, %d rules load\n", blocks, loaded);
    CHECK(blocks >= 20);
    CHECK(hard == 0);
    free(text);
#endif
}

/* ---- the engine ------------------------------------------------------------------------------------------------ */

static char root8[MAX_PATH * 3];       /* the fixture folder in UTF-8 */
static wchar_t rules_dir[MAX_PATH * 2];
static volatile LONG wakes;

static void on_wake(void *ctx) { (void)ctx; InterlockedIncrement(&wakes); }

static void rules_write(const char *file, const char *text) {
    wchar_t w[MAX_PATH], p[MAX_PATH * 2];
    MultiByteToWideChar(CP_UTF8, 0, file, -1, w, MAX_PATH);
    _snwprintf(p, MAX_PATH * 2, L"%ls\\%ls", rules_dir, w);
    HANDLE h = CreateFileW(p, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) { printf("  can't write %s\n", file); return; }
    DWORD n;
    WriteFile(h, text, (DWORD)strlen(text), &n, NULL);
    CloseHandle(h);
}

static void rules_remove(const char *file) {
    wchar_t w[MAX_PATH], p[MAX_PATH * 2];
    MultiByteToWideChar(CP_UTF8, 0, file, -1, w, MAX_PATH);
    _snwprintf(p, MAX_PATH * 2, L"%ls\\%ls", rules_dir, w);
    DeleteFileW(p);
}

/* Turns a file on as the review sheet does: with the hash of the bytes that it read. */
static bool review_on(const char *file) {
    wchar_t w[MAX_PATH], p[MAX_PATH * 2];
    MultiByteToWideChar(CP_UTF8, 0, file, -1, w, MAX_PATH);
    _snwprintf(p, MAX_PATH * 2, L"%ls\\%ls", rules_dir, w);
    HANDLE h = CreateFileW(p, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    static char buf[RULES_MAX_FILE_BYTES + 1];
    DWORD got = 0;
    ReadFile(h, buf, sizeof buf, &got, NULL);
    CloseHandle(h);
    char hash[65];
    rules_bytes_hash(buf, got, hash);
    return rules_review(file, hash, true);
}

/* Writes the Mark of the Web of a file. */
static void zone_write(const wchar_t *path, int zone) {
#ifndef _WIN32
    if (zone == 3) CHECK(setxattr(wx(path), "user.xdg.origin.url", "https://example.com/", 20, 0) == 0);
    return;
#endif
    wchar_t p[MAX_PATH * 2];
    _snwprintf(p, MAX_PATH * 2, L"%ls:Zone.Identifier", path);
    HANDLE h = CreateFileW(p, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    char text[64];
    int n = snprintf(text, sizeof text, "[ZoneTransfer]\r\nZoneId=%d\r\n", zone);
    DWORD put;
    WriteFile(h, text, (DWORD)n, &put, NULL);
    CloseHandle(h);
}

static void reload_ready(void) {
    rules_reload();
    CHECK(rules_engine_wait_ready(5000));
}

static int rule_at(const RuleSet *s, const char *file, const char *name) {
    for (int i = 0; s && i < s->count; i++)
        if (!strcmp(s->rules[i].file, file) && !strcmp(s->rules[i].name, name)) return i;
    return -1;
}

static RuleStatus status_of(const char *file, const char *name) {
    const RuleSet *s = rules_acquire();
    int i = rule_at(s, file, name);
    RuleStatus st = i >= 0 ? rules_status(s, i, NULL, 0) : (RuleStatus)-1;
    if (s) rules_release(s);
    return st;
}

static bool needs_dry(const char *file, const char *name) {
    const RuleSet *s = rules_acquire();
    int i = rule_at(s, file, name);
    bool d = i >= 0 && rules_needs_dry_run(s, i);
    if (s) rules_release(s);
    return d;
}

static bool wait_runs(int n, int ms) {
    DWORD end = GetTickCount() + (DWORD)ms;
    while (rules_queue_count() < n) {
        if ((int)(GetTickCount() - end) >= 0) return false;
        Sleep(10);
    }
    return true;
}

/* Takes all runs and ends them as done. Returns the count. */
static int drain(void) {
    RuleRun run;
    int n = 0;
    while (rules_next_run(&run)) { rules_run_done(&run, RULE_OUT_DONE, run.npaths, 0, NULL, NULL, 0); n++; }
    return n;
}

static bool ends_with(const char *s, const char *end) {
    size_t a = strlen(s), b = strlen(end);
    return a >= b && !_stricmp(s + a - b, end);
}

static void fx_path8(char *out, int cap, const char *rel) { snprintf(out, (size_t)cap, "%s\\%s", root8, rel); }

#define FOLDER_RULE(name, dir, settle) \
    "name: " name "\non:\n  - folder: '%s\\" dir "'\n    settle: " settle "\ndo:\n  - \":notify {name}\"\n"

static void write_rule(const char *file, const char *fmt) {
    char text[4096];
    snprintf(text, sizeof text, fmt, root8, root8, root8, root8);
    rules_write(file, text);
}

TEST(engine_folder_settle) {
    write_rule("settle.yaml", FOLDER_RULE("settle", "in1", "1s"));
    reload_ready();
    CHECK(status_of("settle.yaml", "settle") == RULE_STATUS_NEEDS_REVIEW);   /* a new file that Conqueror didn't make */
    RuleNotice nt;
    bool review_notice = false;
    while (rules_take_notice(&nt)) if (nt.kind == RULE_NOTICE_NEEDS_REVIEW && !strcmp(nt.file, "settle.yaml")) review_notice = true;
    CHECK(review_notice);
    CHECK(review_on("settle.yaml"));
    CHECK(rules_engine_wait_ready(5000));
    CHECK(status_of("settle.yaml", "settle") == RULE_STATUS_ON);

    DWORD t0 = GetTickCount();
    fx_file(L"in1\\a.txt", "new");
    Sleep(300);
    CHECK(rules_queue_count() == 0);   /* it waits for settle */
    CHECK(wait_runs(1, 6000));
    DWORD took = GetTickCount() - t0;
    CHECK(took >= 900);
    RuleRun run;
    CHECK(rules_next_run(&run));
    if (run.rule) {
        CHECK(run.trigger == RULE_TRIG_FOLDER && run.npaths == 1 && ends_with(run.paths[0], "\\in1\\a.txt"));
        CHECK(!run.needs_dry_run);   /* notify does not change files */
        CHECK(!strcmp(run.rule->name, "settle"));
        RuleLogItem li = { "notify", run.paths[0], NULL, RULE_ITEM_DONE, 0 };
        rules_run_done(&run, RULE_OUT_DONE, 1, 0, NULL, &li, 1);
    }
    CHECK(wakes > 0);

    /* A partial download gives no run until it gets its real name. */
    fx_file(L"in1\\b.pdf.crdownload", "part");
    Sleep(1600);
    CHECK(rules_queue_count() == 0);
    wchar_t a[MAX_PATH * 2], b[MAX_PATH * 2];
    fx_path(a, L"in1\\b.pdf.crdownload");
    fx_path(b, L"in1\\b.pdf");
    CHECK(MoveFileW(a, b));
    CHECK(wait_runs(1, 6000));
    if (rules_next_run(&run)) {
        CHECK(run.npaths == 1 && ends_with(run.paths[0], "\\in1\\b.pdf"));
        rules_run_done(&run, RULE_OUT_DONE, 1, 0, NULL, NULL, 0);
    }
    Sleep(200);
    CHECK(drain() == 0);

    /* A paused rule, and all rules paused, give no run. */
    CHECK(rules_pause("settle.yaml", "settle", true));
    CHECK(status_of("settle.yaml", "settle") == RULE_STATUS_PAUSED);
    fx_file(L"in1\\c.txt", "paused");
    Sleep(3000);   /* the timers of a virtual machine can be late */
    CHECK(rules_queue_count() == 0);
    CHECK(rules_pause("settle.yaml", "settle", false));
    rules_pause_all(true);
    CHECK(rules_paused_all() && status_of("settle.yaml", "settle") == RULE_STATUS_PAUSED);
    fx_file(L"in1\\d.txt", "paused");
    Sleep(3000);
    CHECK(rules_queue_count() == 0);
    rules_pause_all(false);
    CHECK(status_of("settle.yaml", "settle") == RULE_STATUS_ON);
}

TEST(engine_review) {
    /* A file that nobody reviewed: no run. */
    write_rule("review.yaml", FOLDER_RULE("review", "in2", "0s"));
    reload_ready();
    RuleFileInfo fi;
    CHECK(rules_file_info("review.yaml", &fi) && fi.needs_review && fi.is_new && fi.source == RULE_SRC_LOCAL && fi.zone == -1);
    CHECK(status_of("review.yaml", "review") == RULE_STATUS_NEEDS_REVIEW);
    fx_file(L"in2\\x.txt", "x");
    Sleep(1200);
    CHECK(rules_queue_count() == 0);
    CHECK(!rules_fire("review.yaml", "review", RULE_RUN_MANUAL, NULL, 0));   /* not even by hand */
    rules_remove("review.yaml");

    /* A new file with a zone stream: from the internet. */
    write_rule("zone.yaml", FOLDER_RULE("zone", "in2", "0s"));
    wchar_t p[MAX_PATH * 2];
    _snwprintf(p, MAX_PATH * 2, L"%ls\\zone.yaml", rules_dir);
    zone_write(p, 3);
    reload_ready();
    CHECK(rules_file_info("zone.yaml", &fi) && fi.needs_review && fi.source == RULE_SRC_INTERNET && fi.zone == 3);
    rules_remove("zone.yaml");

    /* A reviewed local file that gets a zone stream later needs review again. */
    write_rule("zone2.yaml", FOLDER_RULE("zone2", "in2", "0s"));
    reload_ready();
    CHECK(review_on("zone2.yaml"));
    CHECK(rules_file_info("zone2.yaml", &fi) && !fi.needs_review && fi.source == RULE_SRC_LOCAL);
    _snwprintf(p, MAX_PATH * 2, L"%ls\\zone2.yaml", rules_dir);
    zone_write(p, 3);
    reload_ready();
    CHECK(rules_file_info("zone2.yaml", &fi) && fi.needs_review && fi.source == RULE_SRC_INTERNET);
    CHECK(status_of("zone2.yaml", "zone2") == RULE_STATUS_NEEDS_REVIEW);
    CHECK(review_on("zone2.yaml"));
    reload_ready();
    CHECK(rules_file_info("zone2.yaml", &fi) && !fi.needs_review);   /* the same bytes: it stays on */
    rules_remove("zone2.yaml");

    /* rules_import copies to a free name and never replaces a file. The copies need review. */
    fx_dir(L"src");
    fx_file(L"src\\imp.yaml", "name: imp\non:\n  - download: finished\ndo:\n  - \":notify {name}\"\n");
    wchar_t src[MAX_PATH * 2];
    fx_path(src, L"src\\imp.yaml");
    char n1[260], n2[260];
    CHECK(rules_import(src, RULE_SRC_DOWNLOAD, n1, sizeof n1) && !strcmp(n1, "imp.yaml"));
    fx_file(L"src\\imp.yaml", "name: imp2\non:\n  - download: finished\ndo:\n  - \":notify {name}\"\n");
    CHECK(rules_import(src, RULE_SRC_ARCHIVE, n2, sizeof n2) && !strcmp(n2, "imp (2).yaml"));
    CHECK(!rules_import(src, RULE_SRC_LOCAL, NULL, 0));
    fx_file(L"src\\imp.txt", "x");
    fx_path(src, L"src\\imp.txt");
    CHECK(!rules_import(src, RULE_SRC_DOWNLOAD, NULL, 0));
    reload_ready();
    CHECK(rules_file_info("imp.yaml", &fi) && fi.needs_review && fi.source == RULE_SRC_DOWNLOAD && !fi.is_new);
    CHECK(rules_file_info("imp (2).yaml", &fi) && fi.needs_review && fi.source == RULE_SRC_ARCHIVE);
    CHECK(status_of("imp.yaml", "imp") == RULE_STATUS_NEEDS_REVIEW);
    CHECK(status_of("imp (2).yaml", "imp2") == RULE_STATUS_NEEDS_REVIEW);   /* the first copy was not replaced */
    wchar_t dl[MAX_PATH * 2];
    fx_path(dl, L"src\\imp.txt");
    rules_on_download_finished(dl, NULL);
    CHECK(rules_queue_count() == 0);
    /* An imported file that the user turned on needs review again when its bytes change. */
    CHECK(review_on("imp.yaml"));
    CHECK(status_of("imp.yaml", "imp") == RULE_STATUS_ON);
    rules_write("imp.yaml", "name: imp\non:\n  - download: finished\ndo:\n  - \":notify {name}\"\n# changed\n");
    reload_ready();
    CHECK(status_of("imp.yaml", "imp") == RULE_STATUS_NEEDS_REVIEW);
    /* Turn on approves only the bytes that the review sheet showed: the hash of the old bytes does not turn on the
     * new bytes. */
    const char *seen = "name: imp\non:\n  - download: finished\ndo:\n  - \":notify {name}\"\n";
    char stale[65];
    rules_bytes_hash(seen, strlen(seen), stale);
    CHECK(!rules_review("imp.yaml", stale, true));
    CHECK(!rules_review("imp.yaml", NULL, true));
    CHECK(status_of("imp.yaml", "imp") == RULE_STATUS_NEEDS_REVIEW);
    CHECK(rules_file_info("imp.yaml", &fi) && fi.needs_review);
    CHECK(review_on("imp.yaml"));
    CHECK(status_of("imp.yaml", "imp") == RULE_STATUS_ON);
    rules_remove("imp.yaml");
    rules_remove("imp (2).yaml");

    /* :rules new marks its file as made here: no review. */
    write_rule("made.yaml", FOLDER_RULE("made", "in2", "0s"));
    CHECK(rules_mark_created("made.yaml"));
    reload_ready();
    CHECK(rules_file_info("made.yaml", &fi) && !fi.needs_review && fi.source == RULE_SRC_CREATED);
    rules_remove("made.yaml");
    reload_ready();
    CHECK(!rules_file_info("made.yaml", &fi));
}

TEST(engine_edit_and_dry_run) {
    write_rule("edit.yaml", "name: edit\non:\n  - download: finished\ndo:\n  - ':move %s\\out {file}'\n");
    reload_ready();
    CHECK(review_on("edit.yaml"));
    CHECK(status_of("edit.yaml", "edit") == RULE_STATUS_ON);
    CHECK(needs_dry("edit.yaml", "edit"));
    fx_file(L"src\\edit-1.txt", "x");
    wchar_t p[MAX_PATH * 2];
    fx_path(p, L"src\\edit-1.txt");
    rules_on_download_finished(p, "https://example.com/edit-1.txt");
    RuleRun run;
    CHECK(rules_next_run(&run));
    if (run.rule) {
        CHECK(run.needs_dry_run && run.trigger == RULE_TRIG_DOWNLOAD);
        CHECK(run.url && !strcmp(run.url, "https://example.com/edit-1.txt"));
        uint8_t ver[32];
        rules_version(run.set, run.rule_index, ver);
        CHECK(!memcmp(ver, run.rule->hash, 32));   /* a rule with no script: its version is its hash */
        CHECK(rules_accept("edit.yaml", "edit", ver));   /* the user chose Run */
        rules_run_done(&run, RULE_OUT_DONE, 1, 0, NULL, NULL, 0);
    }
    CHECK(!needs_dry("edit.yaml", "edit"));

    /* A new comment: the same rule. */
    write_rule("edit.yaml", "# my rule\nname: edit\non:\n  - download: finished   # when it ends\ndo:\n  - ':move %s\\out {file}'\n");
    reload_ready();
    CHECK(status_of("edit.yaml", "edit") == RULE_STATUS_ON);   /* a local file stays on after an edit */
    CHECK(!needs_dry("edit.yaml", "edit"));

    /* A new action: the dry run comes again. */
    write_rule("edit.yaml", "name: edit\non:\n  - download: finished\ndo:\n  - ':copy %s\\out {file}'\n");
    reload_ready();
    CHECK(status_of("edit.yaml", "edit") == RULE_STATUS_ON);
    CHECK(needs_dry("edit.yaml", "edit"));
    rules_on_download_finished(p, NULL);
    CHECK(rules_next_run(&run));
    if (run.rule) {
        CHECK(run.needs_dry_run);
        rules_run_done(&run, RULE_OUT_DECLINED, 0, 0, "Not run: you chose Don't run", NULL, 0);
    }
    rules_remove("edit.yaml");
    reload_ready();
}

TEST(engine_rate_limit) {
    rules_write("rate.yaml", "name: rate\non:\n  - download: finished\ndo:\n  - \":notify {name}\"\n");
    reload_ready();
    CHECK(review_on("rate.yaml"));
    wchar_t p[MAX_PATH * 2];
    fx_file(L"src\\rate.txt", "x");
    fx_path(p, L"src\\rate.txt");
    RuleNotice nt;
    while (rules_take_notice(&nt)) {}
    int runs = 0;
    for (int i = 0; i < 40; i++) {
        rules_on_download_finished(p, NULL);
        runs += drain();
    }
    CHECK(runs == RULES_RATE_RUNS);
    CHECK(status_of("rate.yaml", "rate") == RULE_STATUS_PAUSED);
    bool paused_notice = false;
    while (rules_take_notice(&nt)) if (nt.kind == RULE_NOTICE_RATE_PAUSED && !strcmp(nt.name, "rate")) paused_notice = true;
    CHECK(paused_notice);
    rules_remove("rate.yaml");
    reload_ready();
}

TEST(engine_loop_guard) {
    write_rule("guard.yaml", FOLDER_RULE("guard", "in3", "0s"));
    reload_ready();
    CHECK(review_on("guard.yaml"));
    CHECK(rules_engine_wait_ready(5000));
    char g[MAX_PATH * 3];
    fx_path8(g, sizeof g, "in3\\guard.txt");
    rules_loop_guard_add(g);
    fx_file(L"in3\\guard.txt", "made by a rule");
    Sleep(1000);
    CHECK(rules_queue_count() == 0);
    /* The paths that a run made (rules_run_done) go in the guard too. */
    fx_file(L"src\\g.txt", "x");
    rules_write("guard2.yaml", "name: guard2\non:\n  - download: finished\ndo:\n  - \":notify {name}\"\n");
    reload_ready();
    CHECK(review_on("guard2.yaml"));
    wchar_t p[MAX_PATH * 2];
    fx_path(p, L"src\\g.txt");
    rules_on_download_finished(p, NULL);
    RuleRun run;
    CHECK(rules_next_run(&run));
    char made[MAX_PATH * 3];
    fx_path8(made, sizeof made, "in3\\made.txt");
    if (run.rule) {
        RuleLogItem li = { "move", run.npaths ? run.paths[0] : NULL, made, RULE_ITEM_DONE, 0 };
        rules_run_done(&run, RULE_OUT_DONE, 1, 0, NULL, &li, 1);
    }
    fx_file(L"in3\\made.txt", "made by a rule");
    Sleep(1000);
    CHECK(rules_queue_count() == 0);
    fx_file(L"in3\\other.txt", "not made by a rule");
    CHECK(wait_runs(1, 4000));
    if (rules_next_run(&run)) {
        CHECK(run.npaths == 1 && ends_with(run.paths[0], "\\in3\\other.txt"));
        rules_run_done(&run, RULE_OUT_DONE, 1, 0, NULL, NULL, 0);
    }
    rules_remove("guard.yaml");
    rules_remove("guard2.yaml");
    reload_ready();
}

TEST(engine_hooks) {
    rules_write("hooks.yaml",
                "- name: dl\n  on:\n    - download: finished\n  if:\n    name: '*.zip'\n  do:\n    - \":notify {name}\"\n"
                "- name: tr\n  on:\n    - transfer: received\n      from: Laptop\n  do:\n    - \":notify {name}\"\n"
                "- name: po\n  on:\n    - peer: Laptop\n  do:\n    - \":notify hello\"\n");
    reload_ready();
    CHECK(review_on("hooks.yaml"));
    CHECK(status_of("hooks.yaml", "dl") == RULE_STATUS_ON);      /* the download manager calls its hook */
    CHECK(status_of("hooks.yaml", "tr") == RULE_STATUS_WAITS);
    const RuleSet *s = rules_acquire();
    CHECK(s && rule_at(s, "hooks.yaml", "dl") >= 0 && rule_at(s, "hooks.yaml", "tr") >= 0 && rule_at(s, "hooks.yaml", "po") >= 0);
    if (s && s->issue_count) print_issues(s);
    if (s) rules_release(s);
    fx_dir(L"dl");
    fx_file(L"dl\\file.zip", "zip");
    fx_file(L"dl\\file.txt", "txt");
    wchar_t zip[MAX_PATH * 2], txt[MAX_PATH * 2];
    fx_path(zip, L"dl\\file.zip");
    fx_path(txt, L"dl\\file.txt");

    RuleRun run;
    rules_on_download_finished(zip, "https://example.com/file.zip");
    CHECK(rules_next_run(&run));
    if (run.rule) {
        CHECK(!strcmp(run.rule->name, "dl") && run.trigger == RULE_TRIG_DOWNLOAD && run.npaths == 1);
        CHECK(run.npaths == 1 && ends_with(run.paths[0], "\\dl\\file.zip"));
        CHECK(run.url && !strcmp(run.url, "https://example.com/file.zip") && !run.peer);
        rules_run_done(&run, RULE_OUT_DONE, 1, 0, NULL, NULL, 0);
    }
    rules_on_download_finished(txt, NULL);   /* the condition does not match */
    CHECK(rules_queue_count() == 0);

    const wchar_t *both[] = { zip, txt };
    rules_on_transfer_received(both, 2, "Laptop");
    CHECK(rules_next_run(&run));
    if (run.rule) {
        CHECK(!strcmp(run.rule->name, "tr") && run.trigger == RULE_TRIG_TRANSFER && run.npaths == 2);
        CHECK(run.peer && !strcmp(run.peer, "Laptop"));
        rules_run_done(&run, RULE_OUT_DONE, 2, 0, NULL, NULL, 0);
    }
    rules_on_transfer_received(both, 2, "Desktop");   /* another computer */
    CHECK(rules_queue_count() == 0);

    rules_on_peer_online("laptop");
    CHECK(rules_next_run(&run));
    if (run.rule) {
        CHECK(!strcmp(run.rule->name, "po") && run.trigger == RULE_TRIG_PEER && run.npaths == 0);
        CHECK(run.peer && !strcmp(run.peer, "laptop"));
        rules_run_done(&run, RULE_OUT_DONE, 0, 0, NULL, NULL, 0);
    }
    rules_on_peer_online("Other");
    CHECK(rules_queue_count() == 0);
    rules_remove("hooks.yaml");
    reload_ready();
}

static volatile uint64_t fake_now;
static uint64_t fake_clock(void) { return fake_now; }

TEST(engine_schedule_clock) {
    uint64_t t0 = at(2026, 3, 10, 12, 0);
    fake_now = t0;
    rules_engine_set_clock(fake_clock);
    fx_dir(L"in4");
    fx_file(L"in4\\a.txt", "a");
    fx_file(L"in4\\b.txt", "b");
    fx_file(L"in4\\c.log", "c");
    write_rule("sched.yaml",
               "- name: tick\n  on:\n    - schedule: every 1m\n  do:\n    - \":notify tick\"\n"
               "- name: sweep\n  on:\n    - schedule: every 1m\n      in: '%s\\in4'\n  if:\n    name: '*.txt'\n  do:\n    - \":notify {name}\"\n");
    reload_ready();
    CHECK(review_on("sched.yaml"));
    CHECK(rules_engine_wait_ready(5000));

    fake_now = t0 + 30 * PLAT_FILETIME_PER_SECOND;
    rules_engine_poke();
    Sleep(300);
    CHECK(rules_queue_count() == 0);

    fake_now = t0 + 61 * PLAT_FILETIME_PER_SECOND;
    rules_engine_poke();
    CHECK(wait_runs(2, 3000));
    RuleRun run;
    int tick = 0, sweep = 0;
    while (rules_next_run(&run)) {
        if (!strcmp(run.rule->name, "tick")) { tick++; CHECK(run.npaths == 0 && run.trigger == RULE_TRIG_SCHEDULE); }
        if (!strcmp(run.rule->name, "sweep")) { sweep++; CHECK(run.npaths == 2); }
        CHECK(run.time == fake_now);
        rules_run_done(&run, RULE_OUT_DONE, run.npaths, 0, NULL, NULL, 0);
    }
    CHECK(tick == 1 && sweep == 1);

    /* After a sleep of 10 minutes: one run, not one for each missed minute. */
    fake_now = t0 + 61 * PLAT_FILETIME_PER_SECOND + 10 * 60 * PLAT_FILETIME_PER_SECOND;
    rules_engine_poke();
    CHECK(wait_runs(2, 3000));
    Sleep(300);
    CHECK(drain() == 2);

    /* :run lists the `in` folder on the rules thread. */
    CHECK(rules_fire("sched.yaml", "sweep", RULE_RUN_MANUAL, NULL, 0));
    CHECK(wait_runs(1, 3000));
    if (rules_next_run(&run)) {
        CHECK(run.trigger == RULE_RUN_MANUAL && run.npaths == 2);
        rules_run_done(&run, RULE_OUT_DONE, 2, 0, NULL, NULL, 0);
    }
    rules_engine_set_clock(NULL);
    rules_remove("sched.yaml");
    reload_ready();
}

/* An event is not lost and does not run two times. */
TEST(engine_events) {
    fx_dir(L"in6");
    write_rule("ev.yaml", "name: ev\non:\n  - folder: '%s\\in6'\n    settle: 1500ms\n"
                          "  - folder: '%s\\in6'\n    event: any\n    settle: 1500ms\ndo:\n  - \":notify {name}\"\n");
    reload_ready();
    CHECK(review_on("ev.yaml"));
    CHECK(rules_engine_wait_ready(5000));
    RuleRun run;

    /* A settle time that is longer than the give-up time still ends, and a reload keeps the item that waits.
     * Two triggers for one item give it one time. */
    rules_engine_set_give_up_ms(300);
    fx_file(L"in6\\a.txt", "a");
    Sleep(400);
    reload_ready();
    CHECK(wait_runs(1, 6000));
    CHECK(rules_next_run(&run));
    if (run.rule) {
        CHECK(run.npaths == 1 && ends_with(run.paths[0], "\\in6\\a.txt"));
        rules_run_done(&run, RULE_OUT_DONE, 1, 0, NULL, NULL, 0);
    }
    rules_engine_set_give_up_ms(0);

    /* The event of an item can come before the run that made the item ends. */
    fx_file(L"in6\\made.txt", "b");
    CHECK(wait_runs(1, 6000));
    char g[MAX_PATH * 3];
    fx_path8(g, sizeof g, "in6\\made.txt");
    rules_loop_guard_undo(g);
    CHECK(rules_queue_count() == 1);
    rules_loop_guard_add(g);
    CHECK(!rules_next_run(&run));

    /* A run that waits is dropped when its rule goes off. */
    fx_file(L"in6\\off.txt", "c");
    CHECK(wait_runs(1, 6000));
    write_rule("ev.yaml", "name: ev\nenabled: false\non:\n  - folder: '%s\\in6'\ndo:\n  - \":notify {name}\"\n");
    reload_ready();
    CHECK(!rules_next_run(&run));
    rules_remove("ev.yaml");
    reload_ready();
}

TEST(engine_schedule_changes) {
    uint64_t t0 = at(2026, 3, 10, 12, 0);
    fake_now = t0;
    rules_engine_set_clock(fake_clock);
    fx_dir(L"in7");
    rules_write("none.lua", "print(1)\n");
    write_rule("sch2.yaml", "- name: tick\n  on:\n    - schedule: every 10m\n  do:\n    - \":notify tick\"\n"
                            "- name: scr\n  on:\n    - schedule: every 10m\n      in: '%s\\in7'\n  do:\n    - script: none.lua\n");
    reload_ready();
    CHECK(review_on("sch2.yaml"));
    CHECK(review_on("none.lua"));
    CHECK(rules_engine_wait_ready(5000));

    /* A reload does not start the interval again. The script runs with no items. */
    fake_now = t0 + 6 * 60 * PLAT_FILETIME_PER_SECOND;
    reload_ready();
    fake_now = t0 + 11 * 60 * PLAT_FILETIME_PER_SECOND;
    rules_engine_poke();
    CHECK(wait_runs(2, 3000));
    CHECK(drain() == 2);

    /* The clock goes back 5 hours: the next run is 10 minutes after the new time. */
    fake_now = t0 - 5 * 3600 * PLAT_FILETIME_PER_SECOND;
    rules_engine_poke();
    Sleep(300);
    CHECK(rules_queue_count() == 0);
    fake_now += 11 * 60 * PLAT_FILETIME_PER_SECOND;
    rules_engine_poke();
    CHECK(wait_runs(2, 3000));
    CHECK(drain() == 2);
    rules_engine_set_clock(NULL);
    rules_remove("sch2.yaml");
    rules_remove("none.lua");
    reload_ready();
}

TEST(engine_run_log) {
    db_flush();
    RuleLogRow *rows = calloc(RULES_LOG_RUNS, sizeof *rows);
    if (!rows) return;
    int n = rules_log_read(rows, RULES_LOG_RUNS);
    CHECK(n > 0);
    bool paused = false, declined = false, settle = false;
    for (int i = 0; i < n; i++) {
        if (!strcmp(rows[i].outcome, "paused") && !strcmp(rows[i].message, "Paused: it ran too often.")) paused = true;
        if (!strcmp(rows[i].outcome, "declined") && !strcmp(rows[i].name, "edit")) declined = true;
        if (!strcmp(rows[i].name, "settle") && !strcmp(rows[i].trigger, "folder") && rows[i].items == 1 && !settle) {
            RuleLogItemRow it[4];
            int k = rules_log_items(rows[i].id, it, 4);
            if (k == 1 && !strcmp(it[0].action, "notify") && !strcmp(it[0].outcome, "done") && ends_with(it[0].src, "a.txt"))
                settle = true;
        }
    }
    CHECK(paused && declined && settle);
    for (int i = 1; i < n; i++) CHECK(rows[i].id < rows[i - 1].id);   /* the newest first */
    free(rows);
}

/* ---- scripts, versions and the leftovers of the review (plan m11-lua-scripts 2.2, 2.3, 2.6 b, c, e) -------------- */

typedef struct RowQ { const char *file; int n; } RowQ;

static bool row_count_job(sqlite3 *db, void *ctx) {
    RowQ *q = ctx;
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(db, "SELECT COUNT(*) FROM rule_files WHERE file = ?", -1, &st, NULL) != SQLITE_OK) return true;
    sqlite3_bind_text(st, 1, q->file, -1, SQLITE_STATIC);
    if (sqlite3_step(st) == SQLITE_ROW) q->n = sqlite3_column_int(st, 0);
    sqlite3_finalize(st);
    return true;
}

/* The number of rule_files rows of a file in the database. */
static int file_rows(const char *file) {
    db_flush();
    RowQ q = { file, -1 };
    db_call(row_count_job, &q);
    return q.n;
}

static void version_of_rule(const char *file, const char *name, uint8_t out[32]) {
    memset(out, 0, 32);
    const RuleSet *s = rules_acquire();
    int i = rule_at(s, file, name);
    if (i >= 0) rules_version(s, i, out);
    if (s) rules_release(s);
}

static RuleStatus status_msg(const char *file, const char *name, char *msg, int cap) {
    const RuleSet *s = rules_acquire();
    int i = rule_at(s, file, name);
    RuleStatus st = i >= 0 ? rules_status(s, i, msg, cap) : (RuleStatus)-1;
    if (s) rules_release(s);
    return st;
}

static bool folder_notice_waits(void) {
    RuleNotice nt;
    bool got = false;
    while (rules_take_notice(&nt)) if (nt.kind == RULE_NOTICE_FOLDER_CHANGED) got = true;
    return got;
}

TEST(engine_scripts) {
    RuleNotice nt;
    static const char *const lua1 = "conqueror.log('one')\n";
    static const char *const lua2 = "conqueror.log('two')\n";
    rules_write("sort.lua", lua1);
    rules_write("scr.yaml", "name: scr\non:\n  - download: finished\ndo:\n  - script: sort.lua\n");
    reload_ready();
    RuleFileInfo fi;
    CHECK(rules_file_info("sort.lua", &fi) && fi.script && fi.needs_review && fi.is_new && fi.source == RULE_SRC_LOCAL);
    CHECK(rules_file_info("scr.yaml", &fi) && !fi.script);
    bool lua_notice = false;
    while (rules_take_notice(&nt)) if (nt.kind == RULE_NOTICE_NEEDS_REVIEW && !strcmp(nt.file, "sort.lua")) lua_notice = true;
    CHECK(lua_notice);
    const RuleSet *set = rules_acquire();
    CHECK(set && rule_at(set, "scr.yaml", "scr") >= 0 && rules_error_count(set) == 0);   /* a .lua file is not YAML */
    if (set) rules_release(set);

    /* The rules file is on, but its script needs review: the rule does not run. */
    CHECK(review_on("scr.yaml"));
    CHECK(status_of("scr.yaml", "scr") == RULE_STATUS_NEEDS_REVIEW);
    size_t len = 0;
    CHECK(rules_script_read("sort.lua", &len) == NULL);
    fx_dir(L"src");
    fx_file(L"src\\s.txt", "x");
    wchar_t dl[MAX_PATH * 2];
    fx_path(dl, L"src\\s.txt");
    drain();   /* runs of the tests before this one */
    rules_on_download_finished(dl, NULL);
    CHECK(rules_queue_count() == 0);
    CHECK(review_on("sort.lua"));
    CHECK(status_of("scr.yaml", "scr") == RULE_STATUS_ON);
    char *b = rules_script_read("sort.lua", &len);
    CHECK(b && len == strlen(lua1) && !memcmp(b, lua1, len));
    free(b);
    CHECK(rules_script_read("..\\sort.lua", &len) == NULL);

    /* The version: a script rule has its own version, and the dry run applies. */
    uint8_t v1[32], v2[32];
    version_of_rule("scr.yaml", "scr", v1);
    set = rules_acquire();
    int ri = rule_at(set, "scr.yaml", "scr");
    CHECK(ri >= 0 && memcmp(v1, set->rules[ri].hash, 32) != 0);
    if (set) rules_release(set);
    CHECK(needs_dry("scr.yaml", "scr"));
    CHECK(rules_accept("scr.yaml", "scr", v1));
    CHECK(!needs_dry("scr.yaml", "scr"));

    /* An edit of the script: rules_script_read refuses the new bytes until the reload. */
    while (rules_take_notice(&nt)) {}
    rules_write("sort.lua", lua2);
    CHECK(rules_script_read("sort.lua", &len) == NULL);
    CHECK(folder_notice_waits());   /* it asks for a reload */
    reload_ready();
    CHECK(rules_file_info("sort.lua", &fi) && !fi.needs_review);   /* a local file stays on after an edit */
    CHECK(status_of("scr.yaml", "scr") == RULE_STATUS_ON);
    version_of_rule("scr.yaml", "scr", v2);
    CHECK(memcmp(v1, v2, 32) != 0);
    CHECK(needs_dry("scr.yaml", "scr"));   /* the dry run shows again */
    CHECK(!rules_accept("scr.yaml", "scr", v1));   /* the old version */
    CHECK(needs_dry("scr.yaml", "scr"));
    CHECK(rules_accept("scr.yaml", "scr", v2));
    CHECK(!needs_dry("scr.yaml", "scr"));
    b = rules_script_read("sort.lua", &len);
    CHECK(b && len == strlen(lua2) && !memcmp(b, lua2, len));
    free(b);

    /* A rule with a script does not join waiting runs (its dry run would run the script again). */
    rules_on_download_finished(dl, NULL);
    RuleRun run;
    CHECK(rules_next_run(&run));
    if (run.rule) {
        rules_on_download_finished(dl, NULL);
        int missed = -1;
        CHECK(rules_join_queued(&run, RULES_DRY_RUN_ITEMS, &missed) == 0 && missed == 0);
        CHECK(rules_queue_count() == 1);
        rules_run_done(&run, RULE_OUT_DONE, 0, 0, NULL, NULL, 0);
    }
    drain();

    /* A script with a Mark of the Web, and an imported script, need review. */
    rules_write("web.lua", "return 1\n");
    wchar_t p[MAX_PATH * 2];
    _snwprintf(p, MAX_PATH * 2, L"%ls\\web.lua", rules_dir);
    zone_write(p, 3);
    fx_file(L"src\\imp.lua", "return 2\n");
    wchar_t src[MAX_PATH * 2];
    fx_path(src, L"src\\imp.lua");
    char name[260];
    CHECK(rules_import(src, RULE_SRC_PEER, name, sizeof name) && !strcmp(name, "imp.lua"));
    reload_ready();
    CHECK(rules_file_info("web.lua", &fi) && fi.script && fi.needs_review && fi.source == RULE_SRC_INTERNET && fi.zone == 3);
    CHECK(rules_file_info("imp.lua", &fi) && fi.script && fi.needs_review && fi.source == RULE_SRC_PEER);

    /* A rule with a script that is not in the folder: off, with a message. */
    rules_write("miss.yaml", "name: miss\non:\n  - download: finished\ndo:\n  - script: gone.lua\n");
    reload_ready();
    CHECK(review_on("miss.yaml"));
    char msg[200] = "";
    CHECK(status_msg("miss.yaml", "miss", msg, sizeof msg) == RULE_STATUS_OFF);
    CHECK(!strcmp(msg, "The script gone.lua isn't in the rules folder."));
    CHECK(!rules_fire("miss.yaml", "miss", RULE_RUN_MANUAL, NULL, 0));
    /* When the script comes (and is reviewed), the rule runs. */
    rules_write("gone.lua", "return 3\n");
    reload_ready();
    CHECK(status_of("miss.yaml", "miss") == RULE_STATUS_NEEDS_REVIEW);
    CHECK(review_on("gone.lua"));
    CHECK(status_msg("miss.yaml", "miss", msg, sizeof msg) == RULE_STATUS_ON && !msg[0]);

    /* rules_arrival_begin and rules_arrival_end: an extraction that replaces a reviewed local script takes its trust
     * away, also when a reload in the middle of the extraction read the first files. */
    rules_write("keep.lua", "return 4\n");
    rules_write("own.lua", "return 0\n");
    reload_ready();
    CHECK(review_on("keep.lua"));
    CHECK(review_on("own.lua"));
    while (rules_take_notice(&nt)) {}
    rules_arrival_begin(RULE_SRC_ARCHIVE);
    rules_write("sort.lua", "conqueror.log('from an archive')\n");
    reload_ready();   /* a reload in the middle of the extraction */
    CHECK(rules_file_info("sort.lua", &fi) && fi.needs_review && fi.source == RULE_SRC_ARCHIVE);
    CHECK(rules_file_info("keep.lua", &fi) && !fi.needs_review && fi.source == RULE_SRC_LOCAL);   /* not changed */
    CHECK(status_of("scr.yaml", "scr") == RULE_STATUS_NEEDS_REVIEW);
    CHECK(rules_script_read("sort.lua", &len) == NULL);
    rules_write("keep.lua", "return 5\n");   /* the extraction replaces it after that reload */
    reload_ready();
    CHECK(rules_file_info("keep.lua", &fi) && fi.needs_review && fi.source == RULE_SRC_ARCHIVE);
    CHECK(review_on("keep.lua"));
    rules_write("own.lua", "return 1\n");    /* the last file: no reload reads it before the end */
    rules_arrival_end();
    bool asked = false;
    while (rules_take_notice(&nt)) asked = asked || nt.kind == RULE_NOTICE_FOLDER_CHANGED;
    CHECK(asked);   /* the end asks for one more reload */
    reload_ready();
    CHECK(rules_file_info("own.lua", &fi) && fi.needs_review && fi.source == RULE_SRC_ARCHIVE);
    CHECK(rules_script_read("own.lua", &len) == NULL);
    rules_arrival_end();   /* one end too many: does nothing */
    rules_arrival_begin(RULE_SRC_LOCAL);   /* does nothing */
    /* After the end, a change of a local file keeps its review. */
    rules_write("loc.lua", "return 2\n");
    reload_ready();
    CHECK(review_on("loc.lua"));
    rules_write("loc.lua", "return 3\n");
    reload_ready();
    CHECK(rules_file_info("loc.lua", &fi) && !fi.needs_review && fi.source == RULE_SRC_LOCAL);

    /* rules_arrived (a drop): each reload in the time after the call marks the changes, and a change that a reload
     * read in the time before the call is marked too. A short time for the test. */
    rules_engine_set_arrival_ms(3000);
    rules_write("loc.lua", "return 4\n");
    reload_ready();
    CHECK(rules_file_info("loc.lua", &fi) && !fi.needs_review);
    rules_arrived(RULE_SRC_ARCHIVE);
    asked = false;
    while (rules_take_notice(&nt)) asked = asked || nt.kind == RULE_NOTICE_FOLDER_CHANGED;
    CHECK(asked);
    reload_ready();
    CHECK(rules_file_info("loc.lua", &fi) && fi.needs_review && fi.source == RULE_SRC_ARCHIVE);
    rules_write("drop.lua", "return 5\n");
    reload_ready();   /* uses up nothing */
    CHECK(rules_file_info("drop.lua", &fi) && fi.needs_review && fi.source == RULE_SRC_ARCHIVE);
    CHECK(review_on("drop.lua"));
    rules_write("own2.lua", "return 6\n");
    reload_ready();
    CHECK(review_on("own2.lua"));
    rules_write("own2.lua", "return 7\n");   /* the drop target writes it later */
    reload_ready();
    CHECK(rules_file_info("own2.lua", &fi) && fi.needs_review && fi.source == RULE_SRC_ARCHIVE);
    Sleep(3300);   /* after the time, a change of a local file keeps its review */
    rules_write("loc2.lua", "return 8\n");
    reload_ready();
    CHECK(rules_file_info("loc2.lua", &fi) && fi.source == RULE_SRC_LOCAL);
    CHECK(review_on("loc2.lua"));
    rules_write("loc2.lua", "return 9\n");
    reload_ready();
    CHECK(rules_file_info("loc2.lua", &fi) && !fi.needs_review && fi.source == RULE_SRC_LOCAL);
    rules_engine_set_arrival_ms(0);
    rules_arrived(RULE_SRC_LOCAL);   /* does nothing */

    /* rules_in_folder */
    wchar_t q[MAX_PATH * 2];
    CHECK(rules_in_folder(rules_dir));
    _snwprintf(q, MAX_PATH * 2, L"%ls\\sub\\x.lua", rules_dir);
    CHECK(rules_in_folder(q));
    _snwprintf(q, MAX_PATH * 2, L"%ls2", rules_dir);
    CHECK(!rules_in_folder(q));
    CHECK(!rules_in_folder(fixture_root));

    while (rules_take_notice(&nt)) {}
    static const char *const files[] = { "sort.lua", "scr.yaml", "web.lua", "imp.lua", "miss.yaml", "gone.lua", "keep.lua",
                                         "own.lua", "loc.lua", "drop.lua", "own2.lua", "loc2.lua" };
    for (size_t i = 0; i < sizeof files / sizeof *files; i++) rules_remove(files[i]);
    reload_ready();
}

TEST(engine_stale_file) {
    rules_write("stale.yaml", "name: stale\non:\n  - download: finished\ndo:\n  - \":notify {name}\"\n");
    reload_ready();
    CHECK(review_on("stale.yaml"));
    CHECK(status_of("stale.yaml", "stale") == RULE_STATUS_ON);
    CHECK(file_rows("stale.yaml") == 1);

    /* Another program has the file open with no sharing: the rules and the row stay. */
    wchar_t p[MAX_PATH * 2];
    _snwprintf(p, MAX_PATH * 2, L"%ls\\stale.yaml", rules_dir);
#ifdef _WIN32
    HANDLE h = CreateFileW(p, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
#else
    HANDLE h = CreateFileW(p, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    CHECK(chmod(wx(p), 0) == 0);          /* no lock of a file on Linux: no right to read it */
#endif
    CHECK(h != INVALID_HANDLE_VALUE);
    CHECK(rules_reload() == -1);
    CHECK(rules_engine_wait_ready(5000));
    RuleFileInfo fi;
    CHECK(rules_file_info("stale.yaml", &fi) && fi.stale && !fi.needs_review);
    CHECK(status_of("stale.yaml", "stale") == RULE_STATUS_ON);
    CHECK(file_rows("stale.yaml") == 1);
    CHECK(rules_reload() == -1);   /* still */
    CHECK(status_of("stale.yaml", "stale") == RULE_STATUS_ON);
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
#ifndef _WIN32
    CHECK(chmod(wx(p), 0600) == 0);
#endif

    /* The handle is closed: the file can be read again. */
    CHECK(rules_reload() >= 0);
    CHECK(rules_engine_wait_ready(5000));
    CHECK(rules_file_info("stale.yaml", &fi) && !fi.stale && !fi.needs_review);
    CHECK(status_of("stale.yaml", "stale") == RULE_STATUS_ON);

    /* A file that the listing does not have loses its row. */
    rules_remove("stale.yaml");
    CHECK(rules_reload() >= 0);
    CHECK(!rules_file_info("stale.yaml", &fi));
    CHECK(file_rows("stale.yaml") == 0);
    reload_ready();
}

TEST(engine_give_up) {
    rules_engine_set_give_up_ms(500);
    fx_dir(L"in5");
    write_rule("busy.yaml", FOLDER_RULE("busy", "in5", "1s"));
    reload_ready();
    CHECK(review_on("busy.yaml"));
    CHECK(rules_engine_wait_ready(5000));
    /* The item changes each 100 ms for 2 s: it never settles. */
    for (int i = 0; i < 20; i++) {
        char text[32];
        snprintf(text, sizeof text, "change %d", i);
        fx_file(L"in5\\busy.txt", text);
        Sleep(100);
    }
    Sleep(1500);
    CHECK(rules_queue_count() == 0);
    db_flush();
    RuleLogRow rows[32];
    int n = rules_log_read(rows, 32), missed = 0, other = 0;
    for (int i = 0; i < n; i++) {
        if (strcmp(rows[i].name, "busy")) continue;
        if (!strcmp(rows[i].outcome, "missed") && rows[i].items == 1 && !strncmp(rows[i].message, "Missed: the item changed", 24))
            missed++;
        else
            other++;
    }
    CHECK(missed == 1 && other == 0);
    rules_engine_set_give_up_ms(0);
    rules_remove("busy.yaml");
    reload_ready();
    drain();
}

TEST(engine_join) {
    rules_write("join.yaml", "name: join\non:\n  - download: finished\n  - transfer: received\ndo:\n  - \":notify {name}\"\n");
    reload_ready();
    CHECK(review_on("join.yaml"));
    fx_dir(L"src");
    fx_file(L"src\\j1.txt", "1");
    fx_file(L"src\\j2.txt", "2");
    fx_file(L"src\\j3.txt", "3");
    wchar_t j1[MAX_PATH * 2], j2[MAX_PATH * 2], j3[MAX_PATH * 2], j1u[MAX_PATH * 2];
    fx_path(j1, L"src\\j1.txt");
    fx_path(j2, L"src\\j2.txt");
    fx_path(j3, L"src\\j3.txt");
#ifdef _WIN32
    fx_path(j1u, L"src\\J1.TXT");
#else
    fx_path(j1u, L"src\\j1.txt");
#endif
    char j2u8[MAX_PATH * 3];
    fx_path8(j2u8, sizeof j2u8, "src\\j2.txt");
    drain();

    /* The run that waits for the answer of the dry run takes the new runs of the same rule. */
    rules_on_download_finished(j1, NULL);
    RuleRun run;
    CHECK(rules_next_run(&run));
    if (run.rule) {
        rules_on_download_finished(j2, NULL);
        rules_on_download_finished(j1u, NULL);   /* the same item: no duplicate */
        const wchar_t *two[] = { j3, j2 };
        rules_on_transfer_received(two, 2, NULL);
        const char *hk[] = { j2u8 };
        CHECK(rules_fire("join.yaml", "join", RULE_TRIG_HOTKEY, hk, 1));   /* a person asked: stays a run */
        CHECK(rules_queue_count() == 4);
        int missed = -1;
        CHECK(rules_join_queued(&run, RULES_DRY_RUN_ITEMS, &missed) == 2 && missed == 0);
        CHECK(run.npaths == 3);
        CHECK(run.npaths == 3 && ends_with(run.paths[0], "\\j1.txt") && ends_with(run.paths[1], "\\j2.txt") &&
              ends_with(run.paths[2], "\\j3.txt"));
        CHECK(rules_queue_count() == 1);
        rules_run_done(&run, RULE_OUT_DONE, run.npaths, 0, NULL, NULL, 0);
        RuleRun hot;
        CHECK(rules_next_run(&hot));
        if (hot.rule) {
            CHECK(hot.trigger == RULE_TRIG_HOTKEY && hot.npaths == 1);
            rules_run_done(&hot, RULE_OUT_DONE, 1, 0, NULL, NULL, 0);
        }
    }

    /* More items than max_items: the rest are "missed". */
    rules_on_download_finished(j1, NULL);
    CHECK(rules_next_run(&run));
    if (run.rule) {
        rules_on_download_finished(j2, NULL);
        rules_on_download_finished(j3, NULL);
        int missed = -1;
        CHECK(rules_join_queued(&run, 2, &missed) == 1 && missed == 1);
        CHECK(run.npaths == 2 && rules_queue_count() == 0);
        rules_run_done(&run, RULE_OUT_DONE, run.npaths, 0, NULL, NULL, 0);
    }
    db_flush();
    RuleLogRow rows[16];
    int n = rules_log_read(rows, 16);
    bool missed_row = false;
    for (int i = 0; i < n; i++)
        if (!strcmp(rows[i].name, "join") && !strcmp(rows[i].outcome, "missed") && rows[i].items == 1) missed_row = true;
    CHECK(missed_row);
    rules_remove("join.yaml");
    reload_ready();
}

static bool thread_ended(uint32_t id) {
    HANDLE h = OpenThread(SYNCHRONIZE, FALSE, id);
    if (!h) return true;
    bool ended = WaitForSingleObject(h, 0) == WAIT_OBJECT_0;
    CloseHandle(h);
    return ended;
}

TEST(engine_start_stop) {
    write_rule("cycle.yaml", FOLDER_RULE("cycle", "in1", "1s"));
    reload_ready();
    CHECK(review_on("cycle.yaml"));
    CHECK(rules_engine_wait_ready(5000));
    db_flush();
    uint32_t id = rules_engine_thread_id();
    rules_engine_stop();
    CHECK(!rules_engine_running() && thread_ended(id));
#ifdef _DEBUG
    _CrtMemState before, after, diff;
#endif
    bool all_ended = true;
    for (int i = 0; i < 20; i++) {
#ifdef _DEBUG
        if (i == 2) _CrtMemCheckpoint(&before);
#endif
        CHECK(rules_engine_start(on_wake, NULL));
        rules_reload();
        rules_engine_wait_ready(5000);
        if (i == 0) CHECK(status_of("cycle.yaml", "cycle") == RULE_STATUS_ON);   /* the review was saved */
        rules_fire("cycle.yaml", "cycle", RULE_RUN_MANUAL, NULL, 0);   /* a run that stays in the queue */
        id = rules_engine_thread_id();
        rules_engine_stop();
        if (!thread_ended(id)) all_ended = false;
    }
#ifdef _DEBUG
    _CrtMemCheckpoint(&after);
    CHECK(!_CrtMemDifference(&diff, &before, &after));
    if (diff.lSizes[_NORMAL_BLOCK]) printf("  leak: %ld bytes in normal blocks\n", (long)diff.lSizes[_NORMAL_BLOCK]);
#endif
    CHECK(all_ended);
    CHECK(rules_engine_start(on_wake, NULL));   /* for the end of the engine tests */
}

static void engine_tests(void) {
    fx_begin(L"rules-engine");
    WideCharToMultiByte(CP_UTF8, 0, fixture_root, -1, root8, sizeof root8, NULL, NULL);
    wchar_t state[MAX_PATH * 2];
    fx_path(state, L"state");
    fx_path(rules_dir, L"rules");
    SetEnvironmentVariableW(L"CONQUEROR_STATE_DIR", state);
    SetEnvironmentVariableW(L"CONQUEROR_RULES_DIR", rules_dir);
    fx_dir(L"in1");
    fx_dir(L"in2");
    fx_dir(L"in3");
    fx_dir(L"out");
    db_open();
    CHECK(db_schema_version() == db_schema_latest());
    CHECK(rules_engine_start(on_wake, NULL));
    CHECK(!wcscmp(rules_folder(), rules_dir));
    CHECK(GetFileAttributesW(rules_dir) != INVALID_FILE_ATTRIBUTES);   /* the engine made it */
    RUN(engine_folder_settle);
    RUN(engine_review);
    RUN(engine_edit_and_dry_run);
    RUN(engine_rate_limit);
    RUN(engine_loop_guard);
    RUN(engine_hooks);
    RUN(engine_schedule_clock);
    RUN(engine_scripts);
    RUN(engine_stale_file);
    RUN(engine_give_up);
    RUN(engine_join);
    RUN(engine_events);
    RUN(engine_schedule_changes);
    RUN(engine_run_log);
    RUN(engine_start_stop);
    rules_engine_stop();   /* before db_close */
    db_close();
    SetEnvironmentVariableW(L"CONQUEROR_STATE_DIR", NULL);
    SetEnvironmentVariableW(L"CONQUEROR_RULES_DIR", NULL);
    fx_end();
    CHECK(GetFileAttributesW(fixture_root) == INVALID_FILE_ATTRIBUTES);
}

int main(void) {
    cmd_register(table, (int)(sizeof table / sizeof table[0]));
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
    RUN(spec_example);
    RUN(batch_word);
    RUN(items_first);
    RUN(triggers);
    RUN(trigger_defaults_and_one_mapping);
    RUN(schedule_grammar);
    RUN(hotkey_grammar);
    RUN(conditions);
    RUN(error_messages);
    RUN(limits);
    RUN(placeholders_keep_one_word);
    RUN(hash);
    RUN(label_and_time_text);
    RUN(next_time);
    RUN(random_damage);
    RUN(examples_note);
    engine_tests();
    return TEST_EXIT();
}
