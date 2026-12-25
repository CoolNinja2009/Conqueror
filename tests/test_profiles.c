/* The profiles: the table, the rule for more than one profile, own values of the user, and the saved forms. */
#include "test.h"
#include "profiles.h"
#include "sidebar.h"

static void app_values(int now[PS_COUNT]) {
    for (int s = 0; s < PS_COUNT; s++) now[s] = profile_row((ProfileSetting)s)->app;
}

/* Applies a set as the app does. */
static ProfilePlan apply(ProfileSet set, int now[PS_COUNT], ProfileMark marks[PS_COUNT], bool force) {
    ProfilePlan plan;
    profile_plan(set, now, marks, force, &plan);
    for (int s = 0; s < PS_COUNT; s++) if (plan.step[s] == PSTEP_CHANGE) now[s] = plan.to[s];
    profile_marks_after(set, &plan, marks);
    return plan;
}

static int place(ProfileSet set, HomeBlock b) {
    HomeBlock o[HB_COUNT];
    profile_home_order(set, o);
    for (int i = 0; i < HB_COUNT; i++) if (o[i] == b) return i;
    return -1;
}

TEST(table_is_complete) {
    for (int s = 0; s < PS_COUNT; s++) {
        const ProfileRow *r = profile_row((ProfileSetting)s);
        CHECK(r->key && *r->key && !strchr(r->key, ' ') && !strchr(r->key, '='));
        CHECK(r->app >= 0 && r->base >= 0);
        int wishes = 0;
        for (int p = 0; p < PF_COUNT; p++) wishes += r->wish[p] >= 0;
        CHECK(wishes > 0);                                  /* a row that no profile uses has no reason to be here */
        for (int o = 0; o < s; o++) CHECK(strcmp(r->key, profile_row((ProfileSetting)o)->key) != 0);
    }
    for (int p = 1; p < PF_COUNT; p++) {                    /* each profile brings something that no profile has not */
        int parts = 0;
        for (int s = 0; s < PS_COUNT; s++) {
            const ProfileRow *r = profile_row((ProfileSetting)s);
            parts += r->wish[p] > r->base;
        }
        CHECK(parts >= 2);
    }
}

TEST(each_profile) {
    CHECK(profile_value(PF_BIT(PF_PROGRAMMER), PS_REPOS) == 1);
    CHECK(profile_value(PF_BIT(PF_PROGRAMMER), PS_TIMELINE) == 1);
    CHECK(profile_value(PF_BIT(PF_PROGRAMMER), PS_CONTINUE) == 0);
    CHECK(profile_value(PF_BIT(PF_MEDIA), PS_CONTINUE) == 1);
    CHECK(profile_value(PF_BIT(PF_MEDIA), PS_LIBRARY) == 1);
    CHECK(profile_value(PF_BIT(PF_MEDIA), PS_LENGTH) == 1);
    CHECK(profile_value(PF_BIT(PF_CREATOR), PS_ICONS) == 2);
    CHECK(profile_value(PF_BIT(PF_CREATOR), PS_RATING) == 1);
    CHECK(profile_value(PF_BIT(PF_CREATOR), PS_PANE) == PANE_PREVIEW);
    CHECK(profile_value(PF_BIT(PF_OFFICE), PS_RECENT) == RECENT_ON);
    CHECK(profile_value(PF_BIT(PF_GAMER), PS_GAMES) == 1);
    CHECK(profile_value(PF_BIT(PF_POWER), PS_SPLIT) == 1);
    CHECK(profile_value(PF_BIT(PF_POWER), PS_HIDDEN) == 1);
    CHECK(profile_value(PF_BIT(PF_EVERYDAY), PS_CONTENT) == 1);
    CHECK(profile_value(PF_BIT(PF_EVERYDAY), PS_REPOS) == 0);
    for (int p = 0; p < PF_COUNT; p++) CHECK(profile_value(PF_BIT(p), PS_EXT) == 1);   /* never hidden: a safety rule */
    for (int s = 0; s < PS_COUNT; s++) CHECK(profile_value(0, (ProfileSetting)s) == profile_row((ProfileSetting)s)->app);
}

/* All sets. A shared setting has the highest wish, and a larger set never takes a part away. A setting with room for one has the
 * wish of the first profile in the order. */
TEST(each_set) {
    for (ProfileSet set = 1; set <= PF_ALL; set++) {
        for (int s = 0; s < PS_COUNT; s++) {
            const ProfileRow *r = profile_row((ProfileSetting)s);
            int v = profile_value(set, (ProfileSetting)s), best = -1;
            ProfileSet want = 0;                            /* the profiles with a wish */
            for (int p = 0; p < PF_COUNT; p++) if ((set & PF_BIT(p)) && r->wish[p] >= 0) want |= PF_BIT(p);
            for (int p = 0; p < PF_COUNT; p++) if ((want & PF_BIT(p)) && r->wish[p] > best) best = r->wish[p];
            if (r->rule == PR_ONE && want) best = r->wish[profile_first(want)];
            CHECK(v == (best < 0 ? r->base : best));
            CHECK((profile_from(set, (ProfileSetting)s) != 0) == (best >= 0));
            CHECK((profile_from(set, (ProfileSetting)s) & ~set) == 0);
            CHECK((profile_from(set, (ProfileSetting)s) | profile_over(set, (ProfileSetting)s)) == (r->rule == PR_ONE ? want : profile_from(set, (ProfileSetting)s)));
            CHECK((profile_from(set, (ProfileSetting)s) & profile_over(set, (ProfileSetting)s)) == 0);
            CHECK(profile_value(set | PF_BIT(PF_EVERYDAY), (ProfileSetting)s) >= v || r->rule == PR_ONE);
            for (int p = 0; p < PF_COUNT && r->rule == PR_SHARE; p++) CHECK(profile_value(set | PF_BIT(p), (ProfileSetting)s) >= v);
        }
        HomeBlock o[HB_COUNT];
        uint32_t seen = 0;
        profile_home_order(set, o);
        for (int i = 0; i < HB_COUNT; i++) seen |= 1u << o[i];
        CHECK(seen == (1u << HB_COUNT) - 1);                /* each block one time */
    }
}

/* Room for one: the strip that a repository shows first. */
TEST(who_goes_first) {
    ProfileSet power = PF_BIT(PF_POWER), code = PF_BIT(PF_PROGRAMMER);
    CHECK(profile_value(power, PS_GITFIRST) == 0 && profile_value(power, PS_TIMELINE) == 1 && profile_value(power, PS_STORAGE) == 1);
    CHECK(profile_value(code, PS_GITFIRST) == 1 && profile_over(code, PS_GITFIRST) == 0);
    CHECK(profile_value(code | power, PS_GITFIRST) == 1);
    CHECK(profile_from(code | power, PS_GITFIRST) == code && profile_over(code | power, PS_GITFIRST) == power);
    CHECK(profile_value(PF_ALL & ~code, PS_GITFIRST) == 0 && profile_value(PF_ALL, PS_GITFIRST) == 1);
    CHECK(profile_over(PF_ALL, PS_HIDDEN) == 0);            /* a shared setting has no loser */
    uint32_t seen = 0;
    for (int i = 0; i < PF_COUNT; i++) seen |= PF_BIT(profile_order[i]);
    CHECK(seen == PF_ALL && profile_first(0) == PF_COUNT && profile_first(PF_ALL) == PF_PROGRAMMER);
    /* Home has the same order: the top block of two profiles is the one of the first */
    for (int i = 0; i < PF_COUNT; i++)
        for (int k = i + 1; k < PF_COUNT; k++) {
            HomeBlock a[HB_COUNT], both[HB_COUNT];
            profile_home_order(PF_BIT(profile_order[i]), a);
            profile_home_order(PF_BIT(profile_order[i]) | PF_BIT(profile_order[k]), both);
            CHECK(a[0] == both[0] || a[0] == HB_QUICK);
        }
}

/* The sidebar: each profile has its own rows and its width, and a width that the user dragged stays. */
TEST(sidebar) {
    uint32_t seen[PF_COUNT];
    for (int p = 0; p < PF_COUNT; p++) {
        seen[p] = (uint32_t)profile_value(PF_BIT(p), PS_LIBRARY) << 31;
        for (int s = PS_SIDE_RECENT; s <= PS_SIDE_DISKS; s++) seen[p] |= (uint32_t)profile_value(PF_BIT(p), (ProfileSetting)s) << (s - PS_SIDE_RECENT);
        CHECK(seen[p] != 0);
        for (int o = 0; o < p; o++) CHECK(seen[o] != seen[p]);
    }
    for (int s = PS_SIDE_RECENT; s <= PS_SIDE_DISKS; s++) CHECK(profile_value(0, (ProfileSetting)s) == 1);     /* no profile: all rows */
    CHECK(profile_value(PF_BIT(PF_GAMER), PS_SIDE_GAMES) == 1 && profile_value(PF_BIT(PF_OFFICE), PS_SIDE_GAMES) == 0);
    CHECK(profile_value(PF_BIT(PF_GAMER), PS_SIDE_SIZE) == SIDE_NARROW && profile_value(PF_BIT(PF_POWER), PS_SIDE_SIZE) == SIDE_EXTRA_WIDE);
    CHECK(profile_value(PF_BIT(PF_GAMER) | PF_BIT(PF_PROGRAMMER), PS_SIDE_SIZE) == SIDE_WIDE);

    int now[PS_COUNT];
    ProfileMark marks[PS_COUNT] = { 0 };
    app_values(now);
    now[PS_SIDE_SIZE] = SIDE_SIZES;
    ProfilePlan kept = apply(PF_BIT(PF_POWER), now, marks, false);
    CHECK(kept.step[PS_SIDE_SIZE] == PSTEP_KEPT && now[PS_SIDE_SIZE] == SIDE_SIZES);
    apply(PF_BIT(PF_POWER), now, marks, true);
    CHECK(now[PS_SIDE_SIZE] == SIDE_EXTRA_WIDE);
    apply(0, now, marks, false);
    CHECK(now[PS_SIDE_SIZE] == SIDE_SIZES);                 /* without a profile, the dragged width is back */
}

/* The clicks in each order, with an apply after each click, end in the same settings. */
static bool clicks(const int *order, int n, int out[PS_COUNT]) {
    ProfileMark marks[PS_COUNT] = { 0 };
    ProfileSet set = 0;
    app_values(out);
    for (int i = 0; i < n; i++) { set |= PF_BIT(order[i]); if (apply(set, out, marks, false).kept) return false; }
    return true;
}

static int permute(int *a, int n, int k, const int want[PS_COUNT]) {
    if (k == n) {
        int got[PS_COUNT];
        return clicks(a, n, got) && !memcmp(got, want, sizeof got) ? 0 : 1;
    }
    int bad = 0;
    for (int i = k; i < n; i++) {
        int x = a[k]; a[k] = a[i]; a[i] = x;
        bad += permute(a, n, k + 1, want);
        x = a[k]; a[k] = a[i]; a[i] = x;
    }
    return bad;
}

TEST(order_of_clicks) {
    int a[PF_COUNT], want[PS_COUNT];
    for (int i = 0; i < PF_COUNT; i++) a[i] = i;
    for (int s = 0; s < PS_COUNT; s++) want[s] = profile_value(PF_ALL, (ProfileSetting)s);
    CHECK(permute(a, PF_COUNT, 0, want) == 0);              /* 5,040 orders */
    int b[3] = { PF_POWER, PF_MEDIA, PF_CREATOR };
    ProfileSet set = PF_BIT(PF_POWER) | PF_BIT(PF_MEDIA) | PF_BIT(PF_CREATOR);
    for (int s = 0; s < PS_COUNT; s++) want[s] = profile_value(set, (ProfileSetting)s);
    CHECK(permute(b, 3, 0, want) == 0);
}

TEST(own_values_stay) {
    int now[PS_COUNT];
    ProfileMark marks[PS_COUNT] = { 0 };
    app_values(now);
    now[PS_HIDDEN] = 1;                                     /* before the first profile */
    ProfilePlan p = apply(PF_BIT(PF_PROGRAMMER), now, marks, false);
    CHECK(p.step[PS_HIDDEN] == PSTEP_KEPT && p.kept == 1 && now[PS_HIDDEN] == 1);
    CHECK(now[PS_CONTINUE] == 0 && now[PS_REPOS] == 1);
    now[PS_CONTINUE] = 1;                                   /* by hand, between two profiles */
    p = apply(PF_BIT(PF_PROGRAMMER) | PF_BIT(PF_OFFICE), now, marks, false);
    CHECK(p.step[PS_CONTINUE] == PSTEP_KEPT && now[PS_CONTINUE] == 1);
    p = apply(PF_BIT(PF_MEDIA), now, marks, false);         /* the profile wants the same value */
    CHECK(p.step[PS_CONTINUE] == PSTEP_SAME);
    p = apply(PF_BIT(PF_GAMER), now, marks, false);         /* and when it goes, the value still is the user's */
    CHECK(p.step[PS_CONTINUE] == PSTEP_KEPT && now[PS_CONTINUE] == 1);
    now[PS_TOOLS] = 0;                                      /* off by hand stays off for each profile */
    p = apply(PF_BIT(PF_POWER), now, marks, false);
    CHECK(p.step[PS_TOOLS] == PSTEP_KEPT && now[PS_TOOLS] == 0);
    CHECK(p.step[PS_HIDDEN] == PSTEP_SAME);
    apply(0, now, marks, false);
    CHECK(now[PS_HIDDEN] == 1 && now[PS_CONTINUE] == 1 && now[PS_TOOLS] == 0);
}

TEST(go_back) {
    int start[PS_COUNT], now[PS_COUNT];
    ProfileMark marks[PS_COUNT] = { 0 };
    app_values(start);
    start[PS_ICONS] = 0;                                    /* medium thumbnails, chosen by the user */
    start[PS_TAGS] = 0;
    memcpy(now, start, sizeof now);
    for (ProfileSet set = 1; set <= PF_ALL; set += 5) apply(set, now, marks, false);
    CHECK(memcmp(now, start, sizeof now) != 0);
    apply(0, now, marks, false);
    CHECK(!memcmp(now, start, sizeof now));
    for (int s = 0; s < PS_COUNT; s++) CHECK(!marks[s].has);
    ProfilePlan p = apply(0, now, marks, false);            /* again: nothing to do */
    CHECK(p.changes == 0 && p.kept == 0);
}

/* The user turns off what a profile turned on, removes that profile, and later turns it on by hand: it then stays. */
TEST(changed_and_removed) {
    int now[PS_COUNT];
    ProfileMark marks[PS_COUNT] = { 0 };
    app_values(now);
    apply(PF_BIT(PF_POWER), now, marks, false);
    CHECK(now[PS_HIDDEN] == 1);
    now[PS_HIDDEN] = 0;
    apply(PF_BIT(PF_POWER) | PF_BIT(PF_MEDIA), now, marks, false);
    CHECK(now[PS_HIDDEN] == 0 && marks[PS_HIDDEN].has);     /* a profile still wants it: the choice of the user stays */
    apply(PF_BIT(PF_MEDIA), now, marks, false);
    CHECK(now[PS_HIDDEN] == 0 && !marks[PS_HIDDEN].has);
    now[PS_HIDDEN] = 1;
    apply(0, now, marks, false);
    CHECK(now[PS_HIDDEN] == 1);
}

TEST(force) {
    int now[PS_COUNT];
    ProfileMark marks[PS_COUNT] = { 0 };
    app_values(now);
    now[PS_ICONS] = 0;
    now[PS_EXT] = 0;
    ProfileSet set = PF_BIT(PF_CREATOR) | PF_BIT(PF_PROGRAMMER);
    ProfilePlan p = apply(set, now, marks, false);
    CHECK(p.kept == 2 && now[PS_ICONS] == 0 && now[PS_EXT] == 0);
    p = apply(set, now, marks, true);
    CHECK(p.changes == 2 && p.kept == 0 && now[PS_ICONS] == 2 && now[PS_EXT] == 1);
    apply(0, now, marks, false);
    CHECK(now[PS_ICONS] == 0 && now[PS_EXT] == 0);          /* the values of the user come back */
}

TEST(names) {
    ProfileSet s;
    char bad[32], text[160];
    CHECK(profile_set_parse("programmer, gamer", &s, bad, sizeof bad) && s == (PF_BIT(PF_PROGRAMMER) | PF_BIT(PF_GAMER)) && !*bad);
    CHECK(profile_set_parse("Media fan Power user", &s, NULL, 0) && s == (PF_BIT(PF_MEDIA) | PF_BIT(PF_POWER)));
    CHECK(profile_set_parse("Student or office", &s, NULL, 0) && s == PF_BIT(PF_OFFICE));
    CHECK(profile_set_parse("  prog+crea ", &s, NULL, 0) && s == (PF_BIT(PF_PROGRAMMER) | PF_BIT(PF_CREATOR)));
    CHECK(profile_set_parse("", &s, NULL, 0) && s == 0);
    CHECK(!profile_set_parse("gamer hacker wizard", &s, bad, sizeof bad) && !strcmp(bad, "hacker") && s == PF_BIT(PF_GAMER));
    CHECK(!profile_set_parse("pr", &s, bad, sizeof bad));   /* too short */
    CHECK(!profile_set_parse("everydayx", &s, NULL, 0));
    for (ProfileSet set = 0; set <= PF_ALL; set++) {
        profile_set_write(set, text, sizeof text);
        CHECK(profile_set_read(text) == set);
    }
    CHECK(profile_set_read("programmer time-traveler gamer") == (PF_BIT(PF_PROGRAMMER) | PF_BIT(PF_GAMER)));
    profile_set_write(PF_ALL, text, 20);                    /* no half name */
    CHECK(!strcmp(text, "everyday programmer"));
}

TEST(marks) {
    ProfileMark m[PS_COUNT] = { 0 }, r[PS_COUNT];
    char text[4096];
    m[PS_CONTINUE] = (ProfileMark){ true, 1, 0 };
    m[PS_ICONS] = (ProfileMark){ true, 0, 2 };
    profile_marks_write(m, text, sizeof text);
    CHECK(!strcmp(text, "home.continue=1>0 icon_size=0>2"));
    profile_marks_read(text, r);
    CHECK(r[PS_CONTINUE].has && r[PS_CONTINUE].before == 1 && r[PS_CONTINUE].set == 0);
    CHECK(r[PS_ICONS].has && r[PS_ICONS].before == 0 && r[PS_ICONS].set == 2 && !r[PS_REPOS].has);
    profile_marks_read("x=1>0 home.repos home.games=1 home.tools=>1 side.library=1>0x icon_size=1>2", r);
    for (int s = 0; s < PS_COUNT; s++) CHECK(r[s].has == (s == PS_ICONS));
    for (int s = 0; s < PS_COUNT; s++) m[s] = (ProfileMark){ true, 10, 10 };
    profile_marks_write(m, text, sizeof text);              /* the full record has space in 4,096 bytes */
    profile_marks_read(text, r);
    for (int s = 0; s < PS_COUNT; s++) CHECK(r[s].has);
}

TEST(home_order) {
    HomeBlock o[HB_COUNT];
    profile_home_order(0, o);                               /* no profile: the order of the versions before */
    for (int i = 0; i < HB_COUNT; i++) CHECK((int)o[i] == i);
    CHECK(place(PF_BIT(PF_PROGRAMMER), HB_REPOS) == 0);
    CHECK(place(PF_BIT(PF_MEDIA), HB_CONTINUE) == 0);
    CHECK(place(PF_BIT(PF_GAMER), HB_GAMES) == 0 && place(PF_BIT(PF_GAMER), HB_DRIVES) == 2);
    CHECK(place(PF_BIT(PF_OFFICE), HB_RECENT) == 0);
    CHECK(place(PF_BIT(PF_CREATOR), HB_TOOLS) == 0);
    CHECK(place(PF_BIT(PF_EVERYDAY), HB_RECENT) < place(PF_BIT(PF_EVERYDAY), HB_DRIVES));
    ProfileSet mix = PF_BIT(PF_GAMER) | PF_BIT(PF_PROGRAMMER) | PF_BIT(PF_MEDIA);
    CHECK(place(mix, HB_REPOS) == 0 && place(mix, HB_CONTINUE) == 1 && place(mix, HB_GAMES) == 2 && place(mix, HB_QUICK) == 3);
}

int main(void) {
    RUN(table_is_complete);
    RUN(each_profile);
    RUN(each_set);
    RUN(who_goes_first);
    RUN(sidebar);
    RUN(order_of_clicks);
    RUN(own_values_stay);
    RUN(go_back);
    RUN(changed_and_removed);
    RUN(force);
    RUN(names);
    RUN(marks);
    RUN(home_order);
    return TEST_EXIT();
}
