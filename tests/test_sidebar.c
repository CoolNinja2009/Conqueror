/* test_sidebar.c: the parts of the sidebar (sidebar.h): the table, the lists of names, the switches, the closed groups, the
 * setting of an older version, and the widths. With a state.db of its own under fixture_root. */
#include "test.h"
#include "sidebar.h"
#include "db.h"

#include <string.h>

static void use_state_dir(const wchar_t *rel) {
    wchar_t dir[MAX_PATH * 2];
    fx_dir(rel);
    fx_path(dir, rel);
    SetEnvironmentVariableW(L"CONQUEROR_STATE_DIR", dir);
}

TEST(table_is_complete) {
    for (int p = 0; p < SIDE_PARTS; p++) {
        const SidePartInfo *i = side_part((SidePart)p);
        CHECK(i->key && i->key[0] && !strchr(i->key, ' ') && !strchr(i->key, '\n'));
        CHECK(i->name && i->name[0] && i->help && i->help[strlen(i->help) - 1] == '.');
        for (int o = 0; o < p; o++) CHECK(strcmp(i->key, side_part((SidePart)o)->key) != 0);
    }
}

TEST(lists) {
    char l[24] = "";
    CHECK(!side_list_has(l, "a") && !side_list_has(l, ""));
    CHECK(side_list_set(l, sizeof l, "tools", true) && !strcmp(l, "tools"));
    CHECK(side_list_set(l, sizeof l, "tools", true) && !strcmp(l, "tools"));        /* one time only */
    CHECK(side_list_set(l, sizeof l, "My tools", true) && !strcmp(l, "tools\nMy tools"));
    CHECK(side_list_has(l, "tools") && side_list_has(l, "My tools") && !side_list_has(l, "tool") && !side_list_has(l, "My"));
    CHECK(!side_list_set(l, sizeof l, "a long name", true) && !strcmp(l, "tools\nMy tools"));     /* no space: no half name */
    CHECK(side_list_set(l, sizeof l, "bin", true));
    CHECK(side_list_set(l, sizeof l, "My tools", false) && !strcmp(l, "tools\nbin"));
    CHECK(side_list_set(l, sizeof l, "bin", false) && !strcmp(l, "tools"));
    CHECK(side_list_set(l, sizeof l, "bin", false) && !strcmp(l, "tools"));
    CHECK(side_list_set(l, sizeof l, "tools", false) && !l[0]);
}

/* The first read of the lists: an older version closed Recent with a setting of its own. */
TEST(older_setting) {
    db_set_bool("side.recent_open", false);
    CHECK(!side_open("recent") && side_open("pinned") && side_open("tools"));
    side_open_set("recent", true);
    CHECK(side_open("recent"));
    char text[64] = "x";
    CHECK(db_get_text("side.closed", text, sizeof text) && !text[0]);               /* open stays open at the next start */
}

TEST(switches) {
    char text[64] = "";
    for (int p = 0; p < SIDE_PARTS; p++) CHECK(side_on((SidePart)p));
    CHECK(!side_any_hidden());
    side_set(SIDE_GAMES, false);
    CHECK(!side_on(SIDE_GAMES) && side_on(SIDE_CLEAN) && side_any_hidden());
    CHECK(db_get_bool("side.games", true) == false);
    side_label_set("Builds", false);
    CHECK(!side_label_on("Builds") && side_label_on("Build"));
    CHECK(db_get_text("side.hidden", text, sizeof text) && !strcmp(text, "Builds"));
    side_open_set("Builds", false);
    side_show_all();
    CHECK(!side_any_hidden() && side_on(SIDE_GAMES) && side_label_on("Builds"));
    CHECK(!side_open("Builds"));                            /* a closed group stays closed */
}

TEST(order) {
    SidePart o[SIDE_GROUPS];
    side_order(o);
    for (int i = 0; i < SIDE_GROUPS; i++) CHECK((int)o[i] == i);
    CHECK(!side_move(SIDE_RECENT, -1, false) && !side_move(SIDE_NETWORK, 1, false));
    side_set(SIDE_DEVICES, false);                          /* a hidden group is no step */
    CHECK(side_move(SIDE_TOOLS, -1, true) && side_move(SIDE_TOOLS, -1, false));
    side_order(o);
    CHECK(o[0] == SIDE_RECENT && o[1] == SIDE_PINNED && o[2] == SIDE_TOOLS && o[3] == SIDE_SMART && o[4] == SIDE_DEVICES && o[5] == SIDE_NETWORK);
    side_set(SIDE_DEVICES, true);
    CHECK(side_move(SIDE_TOOLS, 1, false));
    side_order(o);
    CHECK(o[2] == SIDE_SMART && o[3] == SIDE_TOOLS);
    db_set_text("side.order", "tools\nno such group\ntools");
    side_order(o);
    int seen = 0;
    for (int i = 0; i < SIDE_GROUPS; i++) seen |= 1 << o[i];
    CHECK(seen == (1 << SIDE_GROUPS) - 1);                  /* each group one time */
    db_unset("side.order");
}

TEST(widths) {
    CHECK(side_width(SIDE_MEDIUM, 236) == 236);
    CHECK(side_width(SIDE_NARROW, 236) < 224 && side_width(SIDE_WIDE, 236) > 236 && side_width(SIDE_EXTRA_WIDE, 236) > side_width(SIDE_WIDE, 236));
}

int main(void) {
    fx_begin(L"sidebar");
    use_state_dir(L"state");
    DbStatus st = db_open();
    CHECK(st != DB_CLOSED);
    RUN(table_is_complete);
    RUN(lists);
    RUN(older_setting);
    RUN(switches);
    RUN(order);
    RUN(widths);
    db_close();
    fx_end();
    return TEST_EXIT();
}
