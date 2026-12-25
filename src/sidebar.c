/* sidebar.c: the parts of the sidebar and their saved state (see sidebar.h). */
#include "sidebar.h"

#include "db.h"
#include "words.h"

#include <stdio.h>
#include <string.h>

static const SidePartInfo parts[SIDE_PARTS] = {
    [SIDE_RECENT]    = { "recent",     "Recent",         "The folders you opened last." },
    [SIDE_PINNED]    = { "pinned",     "Pinned",         "The folders you pinned." },
    [SIDE_SMART]     = { "smart",      "Smart folders",  "Your saved searches, when you have some." },
    [SIDE_DEVICES]   = { "devices",    "Devices",        W_PC " and its drives." },
    [SIDE_TOOLS]     = { "tools",      "Tools",          "The tools that you turn on below." },
    [SIDE_NETWORK]   = { "network",    "Network",        "Conqueror network, servers and phones." },
    [SIDE_BIN]       = { "bin",        W_BIN,            "Deleted files, and a place to drop files to delete them." },
    [SIDE_GAUGE]     = { "gauge",      "Drive gauge",    "How full the drive of the open folder is." },
    [SIDE_FILTERS]   = { "filters",    "Tag filters",    "Tags that filter the open folder." },
    [SIDE_CLEAN]     = { "clean",      "Clean",          "Finds caches, build output and old files." },
    [SIDE_DOWNLOADS] = { "downloads",  "Downloads",      "Downloads files, torrents and videos." },
    [SIDE_GAMES]     = { "games",      "Games",          "Your installed games and the space they use." },
    [SIDE_LIBRARY]   = { "library",    "Library",        "The films, series and music in the folders you choose." },
    [SIDE_CODER]     = { "coder",      "Code editor",    "Edits text and code." },
    [SIDE_VEDIT]     = { "vedit",      "Video editor",   "Trims, joins and compresses videos." },
    [SIDE_TERM]      = { "terminal",   "Terminal",       "Opens a terminal below the file list." },
    [SIDE_STORAGE]   = { "storage",    "Storage graph",  "The used space over time." },
    [SIDE_DISKMAP]   = { "diskmap",    "Disk map",       "A folder as rectangles sized by the space they use." },
    [SIDE_DUPES]     = { "duplicates", "Duplicate files", "Finds files with the same content." },
    [SIDE_RULES]     = { "rules",      "Rules",          "Tasks that Conqueror does by itself." },
    [SIDE_SEEDS]     = { "seeds",      "Seeds",          "Files that take no space until you open them." },
    [SIDE_DISKS]     = { "disks",      "Disks",          "Your disks, their partitions and their health." },
};

#define LIST_MAX 2048

const SidePartInfo *side_part(SidePart p) { return &parts[p]; }

static const char *key_of(SidePart p) {
    static char key[40];
    snprintf(key, sizeof key, "side.%s", parts[p].key);
    return key;
}

bool side_on(SidePart p) { return db_get_bool(key_of(p), true); }
void side_set(SidePart p, bool on) { db_set_bool(key_of(p), on); }

/* ---- the lists ------------------------------------------------------------------------------------------------- */

/* The place of the name in the list, NULL when it is not there. */
static const char *find(const char *list, const char *name) {
    size_t n = strlen(name);
    for (const char *p = list; n && *p; ) {
        size_t k = strcspn(p, "\n");
        if (k == n && !memcmp(p, name, n)) return p;
        p += k + (p[k] == '\n');
    }
    return NULL;
}

bool side_list_has(const char *list, const char *name) { return find(list, name) != NULL; }

bool side_list_set(char *list, size_t cap, const char *name, bool in) {
    char *at = (char *)find(list, name);
    size_t len = strlen(list), n = strlen(name);
    if ((at != NULL) == in || !n || strchr(name, '\n')) return true;
    if (!in) {
        char *end = at + n;
        if (*end == '\n') end++;
        else if (at > list) at--;               /* the last name: the line feed before it goes too */
        memmove(at, end, strlen(end) + 1);
        return true;
    }
    if (len + n + 2 > cap) return false;
    snprintf(list + len, cap - len, "%s%s", len ? "\n" : "", name);
    return true;
}

/* The two lists of the settings. */
static struct { const char *key; bool ready; char text[LIST_MAX]; } closed = { "side.closed", false, "" }, hidden = { "side.hidden", false, "" };

static void ready(void) {
    if (closed.ready) return;
    closed.ready = hidden.ready = true;
    /* Before there were other groups, Recent had a setting of its own. */
    if (!db_get_text(closed.key, closed.text, sizeof closed.text) && !db_get_bool("side.recent_open", true))
        snprintf(closed.text, sizeof closed.text, "%s", parts[SIDE_RECENT].key);
    db_get_text(hidden.key, hidden.text, sizeof hidden.text);
}

bool side_open(const char *name) { ready(); return !side_list_has(closed.text, name); }

void side_open_set(const char *name, bool open) {
    ready();
    if (side_list_set(closed.text, sizeof closed.text, name, !open)) db_set_text(closed.key, closed.text);
}

void side_order(SidePart out[SIDE_GROUPS]) {
    char text[256] = "";
    bool in[SIDE_GROUPS] = { false };
    int n = 0;
    db_get_text("side.order", text, sizeof text);
    for (const char *p = text; *p; ) {
        size_t k = strcspn(p, "\n");
        for (int g = 0; g < SIDE_GROUPS; g++)
            if (!in[g] && strlen(parts[g].key) == k && !memcmp(p, parts[g].key, k)) { in[g] = true; out[n++] = (SidePart)g; }
        p += k + (p[k] == '\n');
    }
    for (int g = 0; g < SIDE_GROUPS; g++) {     /* a group that the list does not have goes to its place of the start */
        if (in[g]) continue;
        int at = g < n ? g : n;
        memmove(out + at + 1, out + at, sizeof *out * (size_t)(n - at));
        out[at] = (SidePart)g;
        n++;
    }
}

bool side_move(SidePart group, int step, bool test) {
    SidePart o[SIDE_GROUPS];
    char text[256] = "";
    int at = 0;
    side_order(o);
    while (at < SIDE_GROUPS && o[at] != group) at++;
    int to = at + step;
    while (to >= 0 && to < SIDE_GROUPS && !side_on(o[to])) to += step;
    if (at >= SIDE_GROUPS || to < 0 || to >= SIDE_GROUPS) return false;
    if (test) return true;
    for (int i = at; i != to; i += step) o[i] = o[i + step];
    o[to] = group;
    for (int i = 0; i < SIDE_GROUPS; i++) side_list_set(text, sizeof text, parts[o[i]].key, true);
    db_set_text("side.order", text);
    return true;
}

bool side_label_on(const char *label) { ready(); return !side_list_has(hidden.text, label); }

void side_label_set(const char *label, bool on) {
    ready();
    if (side_list_set(hidden.text, sizeof hidden.text, label, !on)) db_set_text(hidden.key, hidden.text);
}

bool side_any_hidden(void) {
    ready();
    for (int p = 0; p < SIDE_PARTS; p++) if (!side_on((SidePart)p)) return true;
    return hidden.text[0] != 0;
}

void side_show_all(void) {
    ready();
    for (int p = 0; p < SIDE_PARTS; p++) if (!side_on((SidePart)p)) side_set((SidePart)p, true);
    hidden.text[0] = 0;
    db_unset(hidden.key);
}

float side_width(SideSize s, float medium) {
    return s == SIDE_NARROW ? 200.0f : s == SIDE_WIDE ? 268.0f : s == SIDE_EXTRA_WIDE ? 300.0f : medium;
}
