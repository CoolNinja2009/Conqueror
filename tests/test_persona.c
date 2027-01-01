/* test_persona.c: the "What you are" classifier (persona.h, persona_scan.h): the counts of names and commits, the
 * network against the values of tools/persona/train.py, the reasons, the saved form and a scan of a fixture. */
#include "test.h"
#include "persona.h"
#include "persona_scan.h"
#include "persona_vectors.h"
#include "git.h"

#include <math.h>
#include <stdlib.h>

static void fill(double *v, const PVPair *p) {
    for (; p->i >= 0; p++) v[p->i] = p->v;
}

static PersonaRaw *raw_of(const PVCase *c) {
    PersonaRaw *r = persona_raw_new();
    fill(r->gc, c->gc); fill(r->gb, c->gb); fill(r->nw, c->nw);
    fill(r->cw, c->cw); fill(r->ap, c->ap); fill(r->sc, c->sc);
    fill(r->ed, c->ed); fill(r->od, c->od);
    return r;
}

static int top_of(const float *shares) {
    int best = 0;
    for (int t = 1; t < persona_titles(); t++)
        if (shares[t] > shares[best]) best = t;
    return best;
}

/* The C code gives the same title and share as the Python code that trained the network. */
TEST(same_as_training) {
    float *shares = malloc(sizeof(float) * (size_t)persona_titles());
    for (int i = 0; i < (int)(sizeof pv_cases / sizeof pv_cases[0]); i++) {
        PersonaRaw *r = raw_of(&pv_cases[i]);
        persona_classify(r, shares, true);
        int top = top_of(shares);
        if (strcmp(persona_title_id(top), pv_cases[i].title))
            printf("  case %d: %s, not %s\n", i, persona_title_id(top), pv_cases[i].title);
        CHECK(!strcmp(persona_title_id(top), pv_cases[i].title));
        CHECK(fabs(shares[top] - pv_cases[i].share) < 0.01);
        float sum = 0;
        for (int t = 0; t < persona_titles(); t++) sum += shares[t];
        CHECK(fabs(sum - 1.0f) < 0.001f);
        persona_raw_free(r);
    }
    free(shares);
}

TEST(tables) {
    CHECK(persona_titles() >= 60);
    CHECK(persona_title_find("prototyper") >= 0);
    CHECK(persona_title_find("nobody") == -1);
    CHECK(!strcmp(persona_title_name(persona_title_find("bingewatcher")), "Binge watcher"));
    CHECK(persona_title_rude(persona_title_find("gooner")));
    CHECK(!persona_title_rude(persona_title_find("programmer")));
    CHECK(persona_title_blurb(0)[0] != 0);
    CHECK(!strcmp(persona_title_category(persona_title_find("artist")), "Creative work"));
    CHECK(persona_scalar_find("downloads") >= 0);
    CHECK(persona_group_find("Python files") >= 0);
}

static double count(const PersonaRaw *r, const char *label) {
    int g = persona_group_find(label);
    test_checks++;
    if (g < 0) { test_failures++; printf("  FAIL no group \"%s\"\n", label); return -1; }
    return r->gc[g];
}

TEST(file_names) {
    PersonaRaw *r = persona_raw_new();
    persona_add_file(r, "Main.PY", 2048, 3, 2, false);
    persona_add_file(r, "test_main.py", 1024, 3, 2, false);
    persona_add_file(r, "CLAUDE.md", 100, 1, 1, false);
    persona_add_file(r, "notes.md", 100, 4000, 1, false);
    persona_add_file(r, "Screenshot 2026-01-02 101500.png", 500000, 10, 1, true);
    persona_add_file(r, "IMG_2041.JPG", 3000000, 900, 3, false);
    persona_add_file(r, "20240131_101500.jpg", 3000000, 900, 3, false);
    persona_add_file(r, "Show.S01E05.1080p.WEB.x264.mkv", 700u * 1048576u, 50, 2, false);
    persona_add_file(r, "report (2).docx", 1000, 50, 0, true);
    persona_add_file(r, "report - Copy.docx", 1000, 50, 0, true);
    persona_add_file(r, "package-lock.json", 1000, 50, 1, false);
    persona_add_file(r, "strange.zzzz", 1000, 50, 1, false);
    CHECK(count(r, "Python files") == 2);
    CHECK(count(r, "instruction files for coding tools") == 1);
    CHECK(count(r, "Markdown notes") == 1);
    CHECK(count(r, "screenshots") == 1);
    CHECK(count(r, "PNG pictures") == 1);
    CHECK(count(r, "pictures from a phone or camera") == 2);
    CHECK(count(r, "photos") == 2);
    CHECK(count(r, "numbered episodes") == 1);
    CHECK(count(r, "videos") == 1);
    CHECK(count(r, "copies of files") == 2);
    CHECK(count(r, "lock files") == 1);
    CHECK(count(r, "configuration files") == 0);   /* the exact name wins over .json */
    persona_finish(r);
    CHECK(r->sc[persona_scalar_find("files")] == 12);
    CHECK(fabs(r->sc[persona_scalar_find("flat")] - 3.0 / 12) < 1e-9);
    CHECK(fabs(r->sc[persona_scalar_find("old")] - 1.0 / 12) < 1e-9);
    CHECK(fabs(r->sc[persona_scalar_find("videomb")] - 700) < 1e-6);
    /* the words of the episode name are the evidence of a binge watcher */
    char lines[8][112];
    int n = persona_evidence(r, persona_title_find("bingewatcher"), lines, 8);
    bool videos = false;
    for (int i = 0; i < n; i++)
        if (!strcmp(lines[i], "1 videos") || !strcmp(lines[i], "1 numbered episodes")) videos = true;
    CHECK(videos);
    persona_raw_free(r);
}

TEST(folders) {
    CHECK(persona_dir_kind("node_modules", "app") == PERSONA_DIR_COUNTED);
    CHECK(persona_dir_kind(".claude", "app") == PERSONA_DIR_COUNTED);
    CHECK(persona_dir_kind("AppData", "me") == PERSONA_DIR_SKIP);
    CHECK(persona_dir_kind("Windows", "") == PERSONA_DIR_SKIP);
    CHECK(persona_dir_kind("$RECYCLE.BIN", "") == PERSONA_DIR_SKIP);
    CHECK(persona_dir_kind("common", "steamapps") == PERSONA_DIR_GAMES);
    CHECK(persona_dir_kind("shadercache", "steamapps") == PERSONA_DIR_SKIP);
    CHECK(persona_dir_kind("workshop", "steamapps") == PERSONA_DIR_READ);
    CHECK(persona_dir_kind("Epic Games", "") == PERSONA_DIR_GAMES);
    CHECK(persona_dir_kind("Documents", "me") == PERSONA_DIR_READ);
    PersonaRaw *r = persona_raw_new();
    persona_add_dir(r, "2024-03 Italy");
    persona_add_dir(r, "Projects");
    persona_add_dir(r, "2024x");
    persona_add_dir(r, "node_modules");
    persona_finish(r);
    CHECK(r->sc[persona_scalar_find("dirs")] == 3);
    CHECK(fabs(r->sc[persona_scalar_find("dated")] - 1.0 / 3) < 1e-9);
    CHECK(count(r, "dependency folders") == 1);
    persona_raw_free(r);
}

TEST(programs) {
    PersonaRaw *r = persona_raw_new();
    persona_add_app(r, "Visual Studio Code", true);
    persona_add_app(r, "FL Studio 21 (64bit)", true);
    persona_add_app(r, "Steam", false);
    persona_add_app(r, "WordPad", true);           /* not "Word" */
    persona_finish(r);
    CHECK(r->sc[persona_scalar_find("apps")] == 3);
    char lines[8][112];
    int n = persona_evidence(r, persona_title_find("beatmaker"), lines, 8);
    CHECK(n == 1 && !strcmp(lines[0], "Programs: FL Studio"));
    n = persona_evidence(r, persona_title_find("gamer"), lines, 8);
    CHECK(n == 1 && !strcmp(lines[0], "Programs: Steam"));
    n = persona_evidence(r, persona_title_find("office"), lines, 8);
    CHECK(n == 0);
    persona_raw_free(r);
}

TEST(commits) {
    PersonaRaw *r = persona_raw_new();
    persona_add_repo(r);
    persona_add_commit(r, "feat(ui): add the chip", "Co-Authored-By: Claude <noreply@anthropic.com>", 2, 6, true, 3);
    persona_add_commit(r, "wip", NULL, 14, 2, true, 3);
    persona_add_commit(r, "Merge branch 'main' into work", "", 14, 2, true, 3);
    persona_add_commit(r, "Fix the crash in the parser when a line is empty", "", 14, 2, true, 3);
    persona_add_commit(r, "fix: theirs", "", 14, 2, false, 3);
    persona_finish(r);
    double four = 4;
    CHECK(r->sc[persona_scalar_find("repos")] == 1);
    CHECK(r->sc[persona_scalar_find("commits")] == 4);
    CHECK(fabs(r->sc[persona_scalar_find("own")] - 4.0 / 5) < 1e-9);
    CHECK(fabs(r->sc[persona_scalar_find("ai")] - 1 / four) < 1e-9);
    CHECK(fabs(r->sc[persona_scalar_find("conv")] - 1 / four) < 1e-9);
    CHECK(fabs(r->sc[persona_scalar_find("merge")] - 1 / four) < 1e-9);
    CHECK(fabs(r->sc[persona_scalar_find("lazy")] - 1 / four) < 1e-9);
    CHECK(fabs(r->sc[persona_scalar_find("night")] - 1 / four) < 1e-9);
    CHECK(fabs(r->sc[persona_scalar_find("weekend")] - 1 / four) < 1e-9);
    char lines[8][112];
    int n = persona_evidence(r, persona_title_find("prototyper"), lines, 8);
    bool ai = false;
    for (int i = 0; i < n; i++)
        if (!strcmp(lines[i], "25% of the commits name a coding tool as co-author")) ai = true;
    CHECK(ai);
    persona_raw_free(r);
}

/* Days count, not files: a pack is one day, and a day on which a backup opened all files is no day. */
TEST(days_of_work) {
    PersonaRaw *r = persona_raw_new();
    int wav = persona_group_find("WAV sounds"), daw = persona_group_find("music projects"), c = persona_group_find("C and C++ files");
    for (int i = 0; i < 3000; i++) {
        if (persona_add_file(r, "kick.wav", 1000, 100, 2, false) != wav) CHECK(false);
        persona_add_use(r, wav, 100.4, 40.2);          /* one download, and one day of a backup */
    }
    for (int i = 0; i < 20; i++) persona_add_use(r, c, i * 3 + 0.5, i < 5 ? i + 0.5 : -1);
    persona_add_use(r, c, 0.9, -1);                    /* the same day as 0.5 */
    persona_add_use(r, c, 500, 400);                   /* not in the last year */
    persona_add_use(r, -1, 3, 3);
    persona_add_use(r, wav, -1, -1);
    persona_add_open(r, "My Beat.FLP", 12);
    persona_add_open(r, "folder", 12);
    persona_finish(r);
    CHECK(r->ed[wav] == 1);
    CHECK(r->od[wav] == 0);
    CHECK(r->ed[c] == 20);
    CHECK(r->od[c] == 5);
    CHECK(r->od[daw] == 1);
    CHECK(r->sc[persona_scalar_find("codedays")] == 20);
    persona_raw_free(r);
}

static double app(const PersonaRaw *r, const char *title) {   /* the largest value of a program, through the reasons */
    char lines[8][112];
    int n = persona_evidence(r, persona_title_find(title), lines, 8);
    for (int i = 0; i < n; i++)
        if (!strncmp(lines[i], "Programs: ", 10)) return 1;
    return 0;
}

TEST(installed_is_not_used) {
    PersonaRaw *r = persona_raw_new();
    persona_add_app(r, "FL Studio 2025", true);
    persona_add_app(r, "Visual Studio Code", true);
    persona_add_app(r, "Steam", true);
    persona_use_app(r, "FL Studio 2025 Installer.exe", 2);        /* the setup program is no use of the program */
    persona_use_app(r, "Microsoft.VisualStudioCode", 1);          /* an app ID */
    persona_use_app(r, "Steam", 200);
    persona_finish(r);
    CHECK(app(r, "beatmaker") == 0);
    CHECK(app(r, "programmer") == 1);
    CHECK(app(r, "gamer") == 1);
    double sum = 0;
    for (int i = 0; i < persona_apps(); i++) sum += r->ap[i];
    CHECK(fabs(sum - (0.25 + 1 + 1 + 0.6)) < 1e-9);               /* "visual studio" is a part of "visual studio code" */
    persona_raw_free(r);
}

/* A person who writes code installs two music programs with their packs. The title stays. */
TEST(a_pack_makes_no_title) {
    int beat = persona_title_find("beatmaker"), coder = persona_title_find("prototyper");
    float *shares = malloc(sizeof(float) * (size_t)persona_titles()), *applies = malloc(sizeof(float) * (size_t)persona_titles());
    PersonaRaw *r = raw_of(&pv_cases[0]);
    for (int i = 0; i < (int)(sizeof pv_cases / sizeof pv_cases[0]); i++)
        if (!strcmp(pv_cases[i].title, "prototyper")) { persona_raw_free(r); r = raw_of(&pv_cases[i]); }
    static const struct { const char *group; double n, mb, days; } pack[] = {
        { "WAV sounds", 9000, 3600, 3 }, { "MIDI files and synth presets", 9000, 300, 2 }, { "music projects", 160, 160, 2 },
    };
    for (int i = 0; i < 3; i++) {
        int g = persona_group_find(pack[i].group);
        r->gc[g] += pack[i].n; r->gb[g] += pack[i].mb; r->ed[g] += pack[i].days;
        r->sc[persona_scalar_find("files")] += pack[i].n;
        r->sc[persona_scalar_find("bytes")] += pack[i].mb;
    }
    persona_classify_all(r, shares, applies, true);
    printf("  with the packs: %s, beat maker %.1f%%\n", persona_title_name(top_of(shares)), shares[beat] * 100);
    CHECK(top_of(shares) == coder);
    CHECK(applies[beat] < 0.5f);
    free(shares);
    free(applies);
    persona_raw_free(r);
}

TEST(rude_titles) {
    int gooner = persona_title_find("gooner");
    float *shares = malloc(sizeof(float) * (size_t)persona_titles());
    for (int i = 0; i < (int)(sizeof pv_cases / sizeof pv_cases[0]); i++) {
        if (strcmp(pv_cases[i].title, "gooner")) continue;
        PersonaRaw *r = raw_of(&pv_cases[i]);
        persona_classify(r, shares, true);
        CHECK(top_of(shares) == gooner);
        float *applies = malloc(sizeof(float) * (size_t)persona_titles());
        persona_classify_all(r, shares, applies, true);
        CHECK(applies[gooner] >= 0.5f);
        persona_classify_all(r, shares, applies, false);
        CHECK(applies[gooner] == 0);
        free(applies);
        persona_classify(r, shares, false);
        CHECK(shares[gooner] == 0);
        CHECK(!persona_title_rude(top_of(shares)));
        float sum = 0;
        for (int t = 0; t < persona_titles(); t++) sum += shares[t];
        CHECK(fabs(sum - 1.0f) < 0.001f);
        persona_raw_free(r);
    }
    free(shares);
}

TEST(save_and_load) {
    PersonaRaw *a = raw_of(&pv_cases[0]), *b = persona_raw_new();
    char *text = persona_raw_save(a);
    CHECK(text != NULL);
    CHECK(persona_raw_load(b, text));
    float *sa = malloc(sizeof(float) * (size_t)persona_titles()), *sb = malloc(sizeof(float) * (size_t)persona_titles());
    persona_classify(a, sa, true);
    persona_classify(b, sb, true);
    CHECK(top_of(sa) == top_of(sb));
    CHECK(fabs(sa[top_of(sa)] - sb[top_of(sb)]) < 0.001);
    CHECK(!persona_raw_load(b, "persona 1 00000000\ngc 0:1\n"));   /* other tables */
    CHECK(!persona_raw_load(b, "nothing"));
    CHECK(!persona_raw_load(b, NULL));
    free(text); free(sa); free(sb);
    persona_raw_free(a);
    persona_raw_free(b);
}

/* A beat maker's folder: the scan counts it and the network names it. */
TEST(scan_of_a_fixture) {
    fx_begin(L"persona");
    fx_dir(L"Beats");
    fx_dir(L"Beats\\Samples");
    fx_dir(L"Beats\\node_modules");
    fx_file(L"Beats\\node_modules\\ignored.js", "x");
    fx_dir(L"Tool");
    fx_file(L"Tool\\tool.exe", "x"); fx_file(L"Tool\\a.dll", "x"); fx_file(L"Tool\\b.dll", "x"); fx_file(L"Tool\\c.dll", "x");
    fx_file(L"Tool\\data.json", "x");
    for (int i = 0; i < 40; i++) {
        wchar_t rel[128];
        _snwprintf(rel, 128, L"Beats\\beat %d mix master.flp", i);
        fx_file(rel, "project");
        for (int k = 0; k < 12; k++) {
            _snwprintf(rel, 128, L"Beats\\Samples\\kick snare 808 loop %d-%d.wav", i, k);
            fx_file(rel, "sound");
        }
    }
    const wchar_t *roots[1] = { fixture_root };
    PersonaScan *s = persona_scan_start(&(PersonaScanOpts){ .roots = roots, .n_roots = 1 });
    CHECK(s != NULL);
    for (int i = 0; s && i < 3000 && persona_scan_state(s, NULL, NULL) == PERSONA_SCAN_RUNNING; i++) Sleep(10);
    const PersonaRaw *r = s ? persona_scan_raw(s) : NULL;
    CHECK(r != NULL);
    if (r) {
        CHECK(count(r, "music projects") == 40);
        CHECK(count(r, "WAV sounds") == 480);
        CHECK(count(r, "dependency folders") == 1);
        CHECK(count(r, "JavaScript and TypeScript files") == 0);   /* node_modules is not read */
        CHECK(count(r, "program folders") == 1);
        CHECK(count(r, "configuration files") == 0);                /* a program folder is not read */
        CHECK(r->sc[persona_scalar_find("files")] == 520);
        float *shares = malloc(sizeof(float) * (size_t)persona_titles());
        float *applies = malloc(sizeof(float) * (size_t)persona_titles());
        persona_classify_all(r, shares, applies, true);
        printf("  the fixture is a %s (%.0f%%)\n", persona_title_name(top_of(shares)), shares[top_of(shares)] * 100);
        CHECK(top_of(shares) == persona_title_find("beatmaker"));
        CHECK(applies[persona_title_find("beatmaker")] >= 0.5f);
        CHECK(applies[persona_title_find("accountant")] < 0.5f);
        free(applies);
        free(shares);
    }
    persona_scan_free(s);
    fx_end();
}

static void git_in(const wchar_t *root, const wchar_t *const *args, int argc) {
    GitOutput out = { 0 };
    char err[160] = "";
    CHECK(git_exec(root, args, argc, 15000, 1u << 20, NULL, &out, err, sizeof err) && out.code == 0);
    git_output_free(&out);
}

#define GIT(root, ...) do { const wchar_t *const a_[] = { __VA_ARGS__ }; git_in(root, a_, (int)(sizeof a_ / sizeof a_[0])); } while (0)

/* A repository of the user counts. A clone, a build folder and a second work tree do not. */
TEST(clones_and_builds) {
    git_init(NULL);
    if (!git_available()) { printf("  no Git: skipped\n"); return; }
    fx_begin(L"personagit");
    fx_dir(L"mine"); fx_dir(L"mine\\out"); fx_dir(L"theirs");
    fx_file(L"mine\\a.c", "x");
    fx_file(L"mine\\out\\CMakeCache.txt", "x"); fx_file(L"mine\\out\\made.c", "x");
    fx_file(L"theirs\\b.py", "x"); fx_file(L"theirs\\c.py", "x");
    wchar_t mine[600], theirs[600], clone[600], tree[600];
    _snwprintf(mine, 600, L"%ls\\mine", fixture_root);
    _snwprintf(theirs, 600, L"%ls\\theirs", fixture_root);
    _snwprintf(clone, 600, L"%ls\\clone", fixture_root);
    _snwprintf(tree, 600, L"%ls\\tree", fixture_root);
    const wchar_t *const both[] = { mine, theirs };
    for (int i = 0; i < 2; i++) {
        GIT(both[i], L"init", L"-q");
        GIT(both[i], L"config", L"user.email", i ? L"other@example.com" : L"me@example.com");
        GIT(both[i], L"config", L"user.name", L"Test");
        GIT(both[i], L"add", i ? L"b.py" : L"a.c");
        GIT(both[i], L"commit", L"-q", L"--no-gpg-sign", L"-m", L"Add the first file");
    }
    GIT(mine, L"worktree", L"add", L"-q", L"-b", L"second", tree);
    GIT(theirs, L"clone", L"-q", theirs, clone);
    GIT(clone, L"config", L"user.email", L"me@example.com");
    wchar_t gone[600];
    _snwprintf(gone, 600, L"%ls\\.git", theirs);
    fx_remove_tree(gone);                     /* only the clone stays as a repository */
    const wchar_t *roots[1] = { fixture_root };
    PersonaScan *s = persona_scan_start(&(PersonaScanOpts){ .roots = roots, .n_roots = 1 });
    for (int i = 0; s && i < 3000 && persona_scan_state(s, NULL, NULL) == PERSONA_SCAN_RUNNING; i++) Sleep(10);
    const PersonaRaw *r = s ? persona_scan_raw(s) : NULL;
    CHECK(r != NULL);
    if (r) {
        CHECK(r->sc[persona_scalar_find("repos")] == 1);
        CHECK(r->sc[persona_scalar_find("projects")] == 1);
        CHECK(r->sc[persona_scalar_find("commits")] == 1);
        CHECK(r->sc[persona_scalar_find("commitdays")] == 1);
        CHECK(count(r, "C and C++ files") == 1);      /* not the build folder, not the second work tree */
        CHECK(count(r, "Python files") == 2);         /* the plain folder, not the clone */
        CHECK(r->ed[persona_group_find("C and C++ files")] == 1);
    }
    persona_scan_free(s);
    git_quit();
    fx_end();
}

/* Not a test: with CONQUEROR_PERSONA_REAL=<file> the program scans the real disk of the user, prints the first titles
 * with their reasons and writes the profile (counts only) to the file. It is the tool that shows how the network does
 * on a real disk. */
static int real_disk(const char *out_path) {
    git_init(NULL);
    PersonaScan *s = persona_scan_start(&(PersonaScanOpts){ 0 });
    if (!s) return 1;
    uint64_t files = 0;
    DWORD t0 = GetTickCount();
    while (persona_scan_state(s, &files, NULL) == PERSONA_SCAN_RUNNING) Sleep(200);
    const PersonaRaw *r = persona_scan_raw(s);
    if (!r) return 1;
    printf("%llu files in %.1f s\n", (unsigned long long)files, (GetTickCount() - t0) / 1000.0);
    float *shares = malloc(sizeof(float) * (size_t)persona_titles());
    float *applies = malloc(sizeof(float) * (size_t)persona_titles());
    persona_classify_all(r, shares, applies, true);
    printf("applies:");
    for (int t = 0; t < persona_titles(); t++)
        if (applies[t] >= 0.5f) printf(" %s (%.2f, share %.1f%%);", persona_title_name(t), applies[t], shares[t] * 100);
    printf("\naudiophile: applies %.2f, share %.1f%%\n", applies[persona_title_find("audiophile")],
           shares[persona_title_find("audiophile")] * 100);
    free(applies);
    for (int k = 0; k < 8; k++) {
        int top = top_of(shares);
        printf("%5.1f%%  %s\n", shares[top] * 100, persona_title_name(top));
        char lines[8][112];
        int n = persona_evidence(r, top, lines, 8);
        for (int i = 0; i < n; i++) printf("          %s\n", lines[i]);
        shares[top] = -1;
    }
    printf("projects %.0f, repositories %.0f, days with code %.0f, with commits %.0f\n", r->sc[persona_scalar_find("projects")],
           r->sc[persona_scalar_find("repos")], r->sc[persona_scalar_find("codedays")], r->sc[persona_scalar_find("commitdays")]);
    for (int g = 0; g < persona_groups(); g++)
        if (r->gc[g] > 0) printf("%s: %.0f, changed on %.0f days, opened on %.0f\n", persona_group_label(g), r->gc[g], r->ed[g], r->od[g]);
    char *text = persona_raw_save(r);
    FILE *f = fopen(out_path, "wb");
    if (f && text) { fputs(text, f); fclose(f); }
    free(text);
    free(shares);
    persona_scan_free(s);
    git_quit();
    return 0;
}

int main(void) {
    const char *real = getenv("CONQUEROR_PERSONA_REAL");
    if (real && real[0]) return real_disk(real);
    RUN(same_as_training);
    RUN(tables);
    RUN(file_names);
    RUN(folders);
    RUN(programs);
    RUN(commits);
    RUN(days_of_work);
    RUN(installed_is_not_used);
    RUN(a_pack_makes_no_title);
    RUN(rude_titles);
    RUN(clones_and_builds);
    RUN(save_and_load);
    RUN(scan_of_a_fixture);
    return TEST_EXIT();
}
