/* test_arclinks.c: links and permissions in archives (src/arc/engine.c on Linux). It packs a tree with the tar program and with
 * the engine, extracts it, and compares the trees. Then it makes archives whose links try to leave the target folder.
 * Usage: test_arclinks <path of 7z.so> */
#include "test.h"
#include "arc/engine.h"
#include "posix.h"

static char root[PATH_MAX];
static wchar_t journal[PATH_MAX];
static int refused, outside;

static const char *in(const char *rel) {
    static char b[8][PATH_MAX];
    static int k;
    char *p = b[k++ & 7];
    snprintf(p, PATH_MAX, "%s/%s", root, rel);
    return p;
}
static void on_item(void *u, uint32_t i, const wchar_t *p, ArcItemState st, ArcWhy why, uint32_t d) {
    (void)u; (void)i; (void)p; (void)d;
    refused += st == ARC_ITEM_REFUSED;
    outside += st == ARC_ITEM_REFUSED && why == ARC_WHY_OUTSIDE;
}
static bool never(void *u) { (void)u; return false; }

static int shell(const char *text) {
    char cmd[PATH_MAX * 2];
    snprintf(cmd, sizeof cmd, "cd '%s' && { %s; }", root, text);
    return system(cmd);
}
static ArcResult extract(const char *archive, const char *to, ArcRule rule) {
    wchar_t *a = px_wide(in(archive)), *d = px_wide(in(to));
    ArcRequest r = { .op = ARC_OP_EXTRACT, .archive = a, .dest = d, .rule = rule, .journal_dir = journal };
    ArcIO io = { .item = on_item, .cancelled = never };
    ArcResult res;
    refused = outside = 0;
    mkdir(in(to), 0755);
    arc_engine_run(&r, &io, false, &res);
    free(a);
    free(d);
    return res;
}
static bool create(const char *archive, ArcKind kind) {
    wchar_t *a = px_wide(in(archive)), *s = px_wide(in("tree"));
    ArcSource src = { s, L"tree" };
    ArcRequest r = { .op = ARC_OP_CREATE, .archive = a, .kind = kind, .sources = &src, .source_count = 1, .level = 5, .journal_dir = journal };
    ArcIO io = { .item = on_item, .cancelled = never };
    ArcResult res;
    refused = 0;
    arc_engine_run(&r, &io, false, &res);
    free(a);
    free(s);
    if (res.status != ARC_OK) printf("  %s: status %d\n", archive, (int)res.status);
    return res.status == ARC_OK && refused == 0;
}
static bool link_is(const char *path, const char *target) {
    char b[PATH_MAX];
    ssize_t n = readlink(in(path), b, sizeof b - 1);
    if (n < 0) return false;
    b[n] = 0;
    return !strcmp(b, target);
}
static int mode_of(const char *path) {
    struct stat st;
    return lstat(in(path), &st) ? -1 : (int)(st.st_mode & 0777);
}
/* The tree in dir is as make_tree made it. */
static void check_tree(const char *dir) {
    char p[256];
#define P(x) (snprintf(p, sizeof p, "%s/tree/%s", dir, (x)), p)
    CHECK(link_is(P("to file"), "run.sh"));
    CHECK(link_is(P("to folder"), "sub/deep"));
    CHECK(link_is(P("sub/up"), "../run.sh"));
    CHECK(link_is(P("nothing"), "not here \xC3\xBC"));
    CHECK(mode_of(P("run.sh")) == 0755);
    CHECK(mode_of(P("secret")) == 0600);
    CHECK(mode_of(P("sub/plain.txt")) == 0644);
    CHECK(mode_of(P("locked")) == 0444);
}

TEST(tar_program) {
    CHECK(shell("mkdir -p tree/sub/deep && echo run > tree/run.sh && echo s > tree/secret && echo p > tree/sub/plain.txt && echo l > tree/locked && "
                "chmod 755 tree/run.sh && chmod 600 tree/secret && chmod 644 tree/sub/plain.txt && chmod 444 tree/locked && ln -s run.sh 'tree/to file' && "
                "ln -s sub/deep 'tree/to folder' && ln -s ../run.sh tree/sub/up && ln -s 'not here \xC3\xBC' tree/nothing && echo d > tree/sub/deep/d.txt") == 0);
    CHECK(shell("cp -a tree hard && ln hard/run.sh hard/second && tar -cf plain.tar tree && tar -czf plain.tar.gz tree && tar -cf hard.tar hard") == 0);
    CHECK(extract("plain.tar", "x1", ARC_RULE_REPLACE).status == ARC_OK);
    check_tree("x1");
    CHECK(shell("diff -r --no-dereference tree x1/tree") == 0);
    CHECK(extract("hard.tar", "x2", ARC_RULE_REPLACE).status == ARC_OK);
    struct stat a, b;
    CHECK(stat(in("x2/hard/run.sh"), &a) == 0 && stat(in("x2/hard/second"), &b) == 0 && a.st_ino == b.st_ino);
}
TEST(own_archives) {
    static const struct { const char *name; ArcKind kind; } K[] = { { "own.zip", ARC_KIND_ZIP }, { "own.7z", ARC_KIND_7Z }, { "own.tar", ARC_KIND_TAR } };
    for (int i = 0; i < 3; i++) {
        char to[32];
        snprintf(to, sizeof to, "own%d", i);
        CHECK(create(K[i].name, K[i].kind));
        CHECK(extract(K[i].name, to, ARC_RULE_REPLACE).status == ARC_OK);
        check_tree(to);
        /* once more: each name is taken */
        ArcResult r = extract(K[i].name, to, ARC_RULE_SKIP);
        CHECK(r.status == ARC_OK && r.skipped == 9);
        CHECK(extract(K[i].name, to, ARC_RULE_REPLACE).status == ARC_OK);
        check_tree(to);
    }
    /* the tar program reads the same links in our file */
    CHECK(shell("mkdir t && tar -xf own.tar -C t && diff -r --no-dereference tree t/tree") == 0);
    if (shell("command -v unzip > /dev/null") == 0) CHECK(shell("mkdir u && unzip -q own.zip -d u && diff -r --no-dereference tree u/tree") == 0);
}
TEST(links_that_leave) {
    CHECK(shell("mkdir evil outside && cd evil && mkdir -p d/e && ln -s /etc/passwd abs && ln -s ../outside up && ln -s d/../../outside mid && ln -s ../../../outside d/e/far && "
                "ln -s ../../ok d/e/fine && echo ok > ok && tar -cf ../evil.tar .") == 0);
    ArcResult r = extract("evil.tar", "x3", ARC_RULE_REPLACE);
    CHECK(r.status == ARC_PARTIAL);
    CHECK(outside == 4);
    CHECK(link_is("x3/d/e/fine", "../../ok"));
    struct stat st;
    CHECK(lstat(in("x3/abs"), &st) && lstat(in("x3/up"), &st) && lstat(in("x3/mid"), &st) && lstat(in("x3/d/e/far"), &st));
    /* a link to ".", then a file and a link through it */
    CHECK(shell("mkdir -p c1 c2/p && ln -s . c1/p && ln -s ../outside c2/p/l && echo bad > c2/p/f && tar -cf chain.tar -C c1 p && tar -rf chain.tar -C ../$(basename $PWD)/c2 p/l p/f") == 0);
    r = extract("chain.tar", "x4", ARC_RULE_REPLACE);
    CHECK(lstat(in("x4/l"), &st) != 0);
    /* a link to outside, then a file through it */
    CHECK(shell("mkdir -p c3 && ln -s ../outside c3/p && tar -cf through.tar -C c3 p && tar -rf through.tar -C c2 p/f") == 0);
    r = extract("through.tar", "x5", ARC_RULE_REPLACE);
    CHECK(lstat(in("outside/f"), &st) != 0);
    CHECK(shell("test -z \"$(ls outside)\"") == 0);
    /* a hard link to a file outside, by a name of the archive */
    CHECK(shell("echo secret > hidden && mkdir -p h && ln hidden h/x && tar -cPf hl.tar --transform 's,^hidden,../hidden,' hidden h/x") == 0);
    r = extract("hl.tar", "x6", ARC_RULE_REPLACE);
    CHECK(lstat(in("x6/h/x"), &st) != 0);
}

int main(int argc, char **argv) {
    wchar_t *lib = argc > 1 ? px_wide(argv[1]) : NULL;
    if (!lib || !arc_engine_load(lib)) { printf("7z.so did not load\n"); return 77; }
    fx_begin(L"arclinks");
    char *r = px_u8(fixture_root);
    snprintf(root, sizeof root, "%s", r);
    free(r);
    fx_path(journal, L"journal");
    umask(022);
    RUN(tar_program);
    RUN(own_archives);
    RUN(links_that_leave);
    fx_end();
    return TEST_EXIT();
}
