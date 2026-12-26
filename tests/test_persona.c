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
    persona_add_commit(r, "feat(ui): add the chip", "Co-Authored-By: Claude <noreply@anthropic.com>", 2, 6, true);
    persona_add_commit(r, "wip", NULL, 14, 2, true);
    persona_add_commit(r, "Merge branch 'main' into work", "", 14, 2, true);
    persona_add_commit(r, "Fix the crash in the parser when a line is empty", "", 14, 2, true);
    persona_add_commit(r, "fix: theirs", "", 14, 2, false);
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
        char lines[6][112];
        int n = persona_evidence(r, top, lines, 6);
        for (int i = 0; i < n; i++) printf("          %s\n", lines[i]);
        shares[top] = -1;
    }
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
    RUN(rude_titles);
    RUN(save_and_load);
    RUN(scan_of_a_fixture);
    return TEST_EXIT();
}
