/* profiles.c: the table of the profiles, the rule for more than one profile and the plan of an apply. */
#include "profiles.h"

#include "sidebar.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define __ (-1)
/* Order of the wishes: Everyday, Programmer, Media fan, Creator, Student or office, Gamer, Power user. */
static const ProfileRow rows[PS_COUNT] = {
    /*                                           rule      app base Ev  Pr  Me  Cr  Of  Ga  Po */
    [PS_CONTINUE]    = { "home.continue",      PR_SHARE, 1, 0,  { __, __,  1, __, __, __, __ } },
    [PS_REPOS]       = { "home.repos",         PR_SHARE, 1, 0,  { __,  1, __, __, __, __, __ } },
    [PS_GAMES]       = { "home.games",         PR_SHARE, 1, 0,  { __, __, __, __, __,  1, __ } },
    [PS_TOOLS]       = { "home.tools",         PR_SHARE, 0, 0,  { __,  1,  1,  1,  1,  1,  1 } },
    [PS_RECENT]      = { "home.recent",        PR_SHARE, RECENT_BY_LOOK, RECENT_BY_LOOK,
                                                      { RECENT_ON, __, __, __, RECENT_ON, __, __ } },
    [PS_LIBRARY]     = { "side.library",       PR_SHARE, 1, 0,  { __, __,  1, __, __, __, __ } },
    [PS_TIMELINE]    = { "timeline.show",      PR_SHARE, 1, 0,  { __,  1, __, __, __, __,  1 } },
    [PS_PANE]        = { "pane",               PR_ONE,   PANE_NONE, PANE_NONE,
                                                      { __, __, __, PANE_PREVIEW, PANE_PREVIEW, __, __ } },
    [PS_SPLIT]       = { "startup.split",      PR_SHARE, 0, 0,  { __, __, __, __, __, __,  1 } },
    [PS_TERM_FOLLOW] = { "terminal.follow",    PR_SHARE, 0, 0,  { __,  1, __, __, __, __, __ } },
    [PS_CONTENT]     = { "views.content",      PR_SHARE, 0, 0,  {  1, __,  1,  1, __, __, __ } },
    [PS_ICONS]       = { "icon_size",          PR_ONE,   1, 1,  { __, __, __,  2, __, __, __ } },   /* ICONS_LARGE, ICONS_EXTRA_LARGE */
    [PS_LENGTH]      = { "columns.length",     PR_SHARE, 0, 0,  { __, __,  1, __, __, __, __ } },
    [PS_RATING]      = { "columns.rating",     PR_SHARE, 0, 0,  { __, __, __,  1, __, __, __ } },
    [PS_DIMS]        = { "columns.dimensions", PR_SHARE, 0, 0,  { __, __, __,  1, __, __, __ } },
    [PS_TAKEN]       = { "columns.taken",      PR_SHARE, 0, 0,  { __, __, __,  1, __, __, __ } },
    [PS_HIDDEN]      = { "hidden_items",       PR_SHARE, 0, 0,  { __, __, __, __, __, __,  1 } },
    [PS_SIDE_RECENT]    = { "side.recent",     PR_SHARE, 1, 0,  {  1,  1, __,  1,  1, __,  1 } },
    [PS_SIDE_NETWORK]   = { "side.network",    PR_SHARE, 1, 0,  {  1,  1,  1, __,  1, __,  1 } },
    [PS_SIDE_CLEAN]     = { "side.clean",      PR_SHARE, 1, 0,  {  1,  1, __, __,  1,  1,  1 } },
    [PS_SIDE_DOWNLOADS] = { "side.downloads",  PR_SHARE, 1, 0,  {  1, __,  1, __,  1,  1,  1 } },
    [PS_SIDE_GAMES]     = { "side.games",      PR_SHARE, 1, 0,  { __, __, __, __, __,  1, __ } },
    [PS_SIDE_CODER]     = { "side.coder",      PR_SHARE, 1, 0,  { __,  1, __, __, __, __,  1 } },
    [PS_SIDE_VEDIT]     = { "side.vedit",      PR_SHARE, 1, 0,  { __, __, __,  1, __, __, __ } },
    [PS_SIDE_TERM]      = { "side.terminal",   PR_SHARE, 1, 0,  { __,  1, __, __, __, __,  1 } },
    [PS_SIDE_STORAGE]   = { "side.storage",    PR_SHARE, 1, 0,  { __, __, __,  1, __,  1,  1 } },
    [PS_SIDE_DISKMAP]   = { "side.diskmap",    PR_SHARE, 1, 0,  { __, __, __, __, __, __,  1 } },
    [PS_SIDE_DUPES]     = { "side.duplicates", PR_SHARE, 1, 0,  { __, __, __,  1,  1, __,  1 } },
    [PS_SIDE_RULES]     = { "side.rules",      PR_SHARE, 1, 0,  { __, __, __, __, __, __,  1 } },
    [PS_SIDE_SEEDS]     = { "side.seeds",      PR_SHARE, 1, 0,  { __, __, __, __, __,  1,  1 } },
    [PS_SIDE_DISKS]     = { "side.disks",      PR_SHARE, 1, 0,  { __, __, __, __, __, __,  1 } },
    [PS_EXT]         = { "file_extensions",    PR_SHARE, 1, 1,  { __,  1, __, __, __, __,  1 } },
    [PS_SIZES]       = { "sizes.auto",         PR_SHARE, 1, 1,  { __, __, __, __, __,  1,  1 } },
    [PS_DOCS]        = { "search.documents",   PR_SHARE, 1, 1,  { __, __, __, __,  1, __, __ } },
    [PS_TAGS]        = { "tags.column",        PR_SHARE, 1, 1,  { __, __, __, __,  1, __, __ } },
    [PS_INSTANT]     = { "instant.enabled",    PR_SHARE, 1, 1,  { __, __, __, __, __,  1, __ } },
    [PS_STORAGE]     = { "storage.show",       PR_SHARE, 1, 1,  { __, __, __, __, __,  1,  1 } },
    [PS_GITFIRST]    = { "strip.git_first",    PR_ONE,   1, 0,  { __,  1, __, __, __, __,  0 } },
    [PS_SIDE_SIZE]   = { "side.size",          PR_ONE,   SIDE_MEDIUM, SIDE_MEDIUM,
                                                      { SIDE_MEDIUM, SIDE_WIDE, SIDE_MEDIUM, SIDE_NARROW, SIDE_WIDE, SIDE_NARROW, SIDE_EXTRA_WIDE } },
};
#undef __

static const char *const ids[PF_COUNT] = { "everyday", "programmer", "media-fan", "creator", "office", "gamer", "power-user" };

const ProfileId profile_order[PF_COUNT] = { PF_PROGRAMMER, PF_MEDIA, PF_GAMER, PF_OFFICE, PF_CREATOR, PF_POWER, PF_EVERYDAY };

const ProfileRow *profile_row(ProfileSetting s) { return &rows[s]; }
const char *profile_id(ProfileId p) { return ids[p]; }

int profile_value(ProfileSet set, ProfileSetting s) {
    const ProfileRow *r = &rows[s];
    if (!(set & PF_ALL)) return r->app;
    int best = -1;
    for (int i = 0; i < PF_COUNT; i++) {
        ProfileId p = profile_order[i];
        if (!(set & PF_BIT(p)) || r->wish[p] < 0) continue;
        if (r->rule == PR_ONE) return r->wish[p];
        if (r->wish[p] > best) best = r->wish[p];
    }
    return best >= 0 ? best : r->base;
}

ProfileSet profile_from(ProfileSet set, ProfileSetting s) {
    int v = profile_value(set, s);
    ProfileSet from = 0;
    for (int p = 0; p < PF_COUNT; p++)
        if ((set & PF_BIT(p)) && rows[s].wish[p] == v) from |= PF_BIT(p);
    return from;
}

ProfileSet profile_over(ProfileSet set, ProfileSetting s) {
    int v = profile_value(set, s);
    ProfileSet over = 0;
    for (int p = 0; p < PF_COUNT; p++)
        if ((set & PF_BIT(p)) && rows[s].rule == PR_ONE && rows[s].wish[p] >= 0 && rows[s].wish[p] != v) over |= PF_BIT(p);
    return over;
}

ProfileId profile_first(ProfileSet set) {
    for (int i = 0; i < PF_COUNT; i++) if (set & PF_BIT(profile_order[i])) return profile_order[i];
    return PF_COUNT;
}

/* ---- the apply ---------------------------------------------------------------------------------- */

void profile_plan(ProfileSet set, const int now[PS_COUNT], const ProfileMark marks[PS_COUNT], bool force, ProfilePlan *out) {
    bool none = !(set & PF_ALL);
    memset(out, 0, sizeof *out);
    for (int s = 0; s < PS_COUNT; s++) {
        const ProfileMark *m = &marks[s];
        bool own = m->has ? now[s] != m->set : now[s] != rows[s].app;
        out->from[s] = now[s];
        out->to[s] = !none ? profile_value(set, (ProfileSetting)s) : m->has ? m->before : now[s];
        if (out->to[s] == now[s]) out->step[s] = PSTEP_SAME;
        else if (own && !force) { out->step[s] = PSTEP_KEPT; out->kept++; }
        else { out->step[s] = PSTEP_CHANGE; out->changes++; }
    }
}

void profile_marks_after(ProfileSet set, const ProfilePlan *plan, ProfileMark marks[PS_COUNT]) {
    if (!(set & PF_ALL)) { memset(marks, 0, PS_COUNT * sizeof *marks); return; }
    for (int s = 0; s < PS_COUNT; s++) {
        ProfileMark *m = &marks[s];
        /* The user changed this value back, and no profile wants another one now: the value belongs to the user again. */
        if (m->has && plan->step[s] == PSTEP_SAME && plan->from[s] != m->set && !profile_from(set, (ProfileSetting)s)) *m = (ProfileMark){ 0 };
        if (plan->step[s] != PSTEP_CHANGE) continue;
        /* A forced change replaces a value of the user: that value is then the one to go back to. */
        bool ours = m->has && plan->from[s] == m->set;
        *m = (ProfileMark){ true, ours ? m->before : plan->from[s], plan->to[s] };
        if (m->set == m->before && m->set == rows[s].app) *m = (ProfileMark){ 0 };
    }
}

/* ---- the saved forms ---------------------------------------------------------------------------- */

static int find(const char *word, size_t n) {
    static const struct { const char *word; ProfileId p; } more[] = { { "student", PF_OFFICE }, { "gaming", PF_GAMER } };
    for (int p = 0; p < PF_COUNT; p++)
        if (n >= 3 && n <= strlen(ids[p]) && !strncmp(ids[p], word, n)) return p;
    for (size_t i = 0; i < sizeof more / sizeof *more; i++)
        if (n == strlen(more[i].word) && !strncmp(more[i].word, word, n)) return more[i].p;
    return -1;
}

static bool parse(const char *text, ProfileSet *set, char *bad, size_t cap) {
    static const char *const fill[] = { "fan", "user", "or", "and" };   /* "Media fan", "Student or office" */
    bool good = true;
    *set = 0;
    if (bad && cap) *bad = 0;
    for (const char *p = text ? text : ""; *p; ) {
        while (*p == ' ' || *p == ',' || *p == '\t' || *p == '+') p++;
        char w[64];
        size_t n = 0, all = 0;
        for (; p[all] && !strchr(" ,\t+", p[all]); all++)
            if (n + 1 < sizeof w) w[n++] = (char)tolower((unsigned char)p[all]);
        w[n] = 0;
        p += all;
        if (!n) continue;
        int id = all < sizeof w ? find(w, n) : -1;
        if (id >= 0) { *set |= PF_BIT(id); continue; }
        bool skip = false;
        for (size_t i = 0; i < sizeof fill / sizeof *fill; i++) skip = skip || !strcmp(fill[i], w);
        if (skip) continue;
        if (good && bad && cap) snprintf(bad, cap, "%s", w);
        good = false;
    }
    return good;
}

bool profile_set_parse(const char *text, ProfileSet *set, char *bad, size_t cap) { return parse(text, set, bad, cap); }
ProfileSet profile_set_read(const char *text) { ProfileSet s; parse(text, &s, NULL, 0); return s; }

void profile_set_write(ProfileSet set, char *out, size_t cap) {
    size_t n = 0;
    if (!cap) return;
    *out = 0;
    for (int p = 0; p < PF_COUNT; p++) {
        if (!(set & PF_BIT(p))) continue;
        int k = snprintf(out + n, cap - n, "%s%s", n ? " " : "", ids[p]);
        if (k < 0 || (size_t)k >= cap - n) { out[n] = 0; return; }
        n += (size_t)k;
    }
}

void profile_marks_read(const char *text, ProfileMark marks[PS_COUNT]) {
    memset(marks, 0, PS_COUNT * sizeof *marks);
    for (const char *p = text ? text : ""; *p; ) {
        while (*p == ' ') p++;
        size_t all = strcspn(p, " "), key = strcspn(p, "= ");
        if (key < all) {
            char *end;
            long before = strtol(p + key + 1, &end, 10);
            if (end != p + key + 1 && *end == '>') {
                const char *from = end + 1;
                long now = strtol(from, &end, 10);
                for (int s = 0; end != from && end == p + all && s < PS_COUNT; s++)
                    if (strlen(rows[s].key) == key && !strncmp(rows[s].key, p, key))
                        marks[s] = (ProfileMark){ true, (int)before, (int)now };
            }
        }
        p += all;
    }
}

void profile_marks_write(const ProfileMark marks[PS_COUNT], char *out, size_t cap) {
    size_t n = 0;
    if (!cap) return;
    *out = 0;
    for (int s = 0; s < PS_COUNT; s++) {
        if (!marks[s].has) continue;
        int k = snprintf(out + n, cap - n, "%s%s=%d>%d", n ? " " : "", rows[s].key, marks[s].before, marks[s].set);
        if (k < 0 || (size_t)k >= cap - n) { out[n] = 0; return; }
        n += (size_t)k;
    }
}

/* ---- Home --------------------------------------------------------------------------------------- */

/* The place of each block; 0: the profile has no wish. The lowest wish of the chosen profiles wins, and a wish wins over the
 * base. Two blocks with the same place keep the order of HomeBlock. */
static const struct { int base, wish[PF_COUNT]; } places[HB_COUNT] = {
    /*                      Ev  Pr  Me  Cr  Of  Ga  Po */
    [HB_QUICK]    = { 20, { 0 } },
    [HB_TOOLS]    = { 30, {  0,  0,  0, 15,  0,  0,  0 } },
    [HB_CONTINUE] = { 40, {  0,  0, 11,  0,  0,  0,  0 } },
    [HB_REPOS]    = { 50, {  0, 10,  0,  0,  0,  0,  0 } },
    [HB_GAMES]    = { 60, {  0,  0,  0,  0,  0, 12,  0 } },
    [HB_DRIVES]   = { 70, {  0,  0,  0,  0,  0, 22, 21 } },
    [HB_RECENT]   = { 80, { 65,  0,  0,  0, 14,  0,  0 } },
};

void profile_home_order(ProfileSet set, HomeBlock out[HB_COUNT]) {
    int place[HB_COUNT];
    for (int b = 0; b < HB_COUNT; b++) {
        int at = 0;
        for (int p = 0; p < PF_COUNT; p++) {
            int w = places[b].wish[p];
            if ((set & PF_BIT(p)) && w && (!at || w < at)) at = w;
        }
        place[b] = at ? at : places[b].base;
        int i = b;
        for (; i > 0 && place[out[i - 1]] > place[b]; i--) out[i] = out[i - 1];
        out[i] = (HomeBlock)b;
    }
}
