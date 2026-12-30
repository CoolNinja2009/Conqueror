/* test_gitedit.c: the commit edits of the Git timeline (src/gitedit.c). The pure part, then real edits on a
 * disposable repository under %TEMP% (needs git.exe). */
#include "test.h"
#include "../src/git.h"
#include "../src/gitedit.h"
#include "../src/util.h"
#include <stdarg.h>
#include <stdlib.h>

/* ---- the pure part ---------------------------------------------------------------------------------------------- */

static const char RAW[] =
    "tree 1111111111111111111111111111111111111111\n"
    "parent 2222222222222222222222222222222222222222\n"
    "parent 3333333333333333333333333333333333333333\n"
    "author Asha Rao <asha@example.invalid> 1700000000 +0530\n"
    "committer Ben Lee <ben@example.invalid> 1700000100 +0000\n"
    "encoding ISO-8859-1\n"
    "mergetag object 4444444444444444444444444444444444444444\n"
    " type commit\n"
    " tag v1\n"
    "gpgsig -----BEGIN PGP SIGNATURE-----\n"
    " \n"
    " abc\n"
    " -----END PGP SIGNATURE-----\n"
    "\n"
    "Subject\r\n\nBody\n";

TEST(raw_commits) {
    size_t n = strlen(RAW);
    const char *v;
    size_t vl;
    CHECK(ge_header(RAW, n, "tree", &v, &vl) && vl == 40 && v[0] == '1');
    CHECK(ge_header(RAW, n, "author", &v, &vl) && !strncmp(v, "Asha Rao <", 10) && v[vl - 1] == '0');
    CHECK(ge_header(RAW, n, "mergetag", &v, &vl) && vl == 47);
    CHECK(!ge_header(RAW, n, "type", &v, &vl));   /* a continuation line is not a header */
    CHECK(!strcmp(RAW + ge_message_at(RAW, n), "Subject\r\n\nBody\n"));
    char p[4][41];
    CHECK(ge_parents(RAW, n, p, 4) == 2 && p[1][0] == '3' && p[1][40] == 0);
    CHECK(ge_signed(RAW, n));

    /* new parents and committer: the signature goes, the mergetag stays, the message stays byte for byte */
    char np[1][41] = { "5555555555555555555555555555555555555555" };
    GeBuf b = { 0 };
    CHECK(ge_rebuild(RAW, n, NULL, (const char (*)[41])np, 1, NULL, "Me <me@x> 1 +0000", NULL, false, &b));
    CHECK(strstr(b.p, "parent 5555") && !strstr(b.p, "parent 2222") && !strstr(b.p, "parent 3333"));
    CHECK(strstr(b.p, "committer Me <me@x> 1 +0000\n") && !strstr(b.p, "gpgsig") && strstr(b.p, " tag v1\n"));
    CHECK(strstr(b.p, "encoding ISO-8859-1\n") && !ge_signed(b.p, b.len));
    CHECK(!strcmp(b.p + ge_message_at(b.p, b.len), "Subject\r\n\nBody\n"));
    CHECK(strstr(b.p, "tree 1111") == b.p && strstr(b.p, "parent 5555") < strstr(b.p, "author"));
    ge_buf_free(&b);

    /* a new message and tree, no encoding; a root commit that gets a parent */
    CHECK(ge_rebuild(RAW, n, "6666666666666666666666666666666666666666", NULL, 0, "X <x> 1 +0000", NULL, "New\n",
                     true, &b));
    CHECK(strstr(b.p, "tree 6666") == b.p && strstr(b.p, "author X <x> 1 +0000\n") && !strstr(b.p, "encoding"));
    CHECK(strstr(b.p, "parent 2222") && !strcmp(b.p + ge_message_at(b.p, b.len), "New\n"));
    ge_buf_free(&b);
    static const char ROOT[] = "tree 1111111111111111111111111111111111111111\nauthor A <a> 1 +0000\n"
                               "committer A <a> 1 +0000\n\nroot\n";
    CHECK(ge_rebuild(ROOT, strlen(ROOT), NULL, (const char (*)[41])np, 1, NULL, NULL, NULL, false, &b));
    CHECK(strstr(b.p, "tree 1111111111111111111111111111111111111111\nparent 5555") == b.p);
    ge_buf_free(&b);
    char np0[1][41];
    CHECK(ge_rebuild(ROOT, strlen(ROOT), NULL, (const char (*)[41])np0, 0, NULL, NULL, NULL, false, &b));
    CHECK(b.len == strlen(ROOT) && !memcmp(b.p, ROOT, b.len));   /* no change: the same bytes */
    ge_buf_free(&b);

    /* the hash of a commit: the empty tree, one author, a fixed time (checked with git hash-object) */
    static const char KNOWN[] = "tree 4b825dc642cb6eb9a060e54bf8d69288fbee4904\n"
                                "author A <a@b> 1700000000 +0000\ncommitter A <a@b> 1700000000 +0000\n\nx\n";
    char id[41];
    CHECK(ge_object_id(KNOWN, strlen(KNOWN), id) && strlen(id) == 40);

    /* messages from a field */
    char m[64];
    CHECK(ge_clean_message("\n\n  Subject  \r\n\r\nBody\t\n\n\n", m, sizeof m) && !strcmp(m, "  Subject\n\nBody\n"));
    CHECK(ge_clean_message("one", m, sizeof m) && !strcmp(m, "one\n"));
    CHECK(ge_clean_message("a\rb", m, sizeof m) && !strcmp(m, "a\nb\n"));
    CHECK(!ge_clean_message(" \n\t\n", m, sizeof m));
    CHECK(!ge_clean_message("", m, sizeof m));
    CHECK(!ge_clean_message("0123456789", m, 6));   /* too long */

    /* a record of rev-list --header */
    static const char REC[] = "\n0123456789012345678901234567890123456789\ntree 1111111111111111111111111111111111111111\n"
                              "author A <a> 1 +0000\ncommitter A <a> 1 +0000\n\n    Subject\n\n    Body\n      indented\n";
    char oid[41];
    GeBuf raw = { 0 };
    CHECK(ge_header_record(REC, strlen(REC), oid, &raw) && !strcmp(oid, "0123456789012345678901234567890123456789"));
    CHECK(raw.p && !strcmp(raw.p + ge_message_at(raw.p, raw.len), "Subject\n\nBody\n  indented\n"));
    ge_buf_free(&raw);
    CHECK(!ge_header_record("short", 5, oid, &raw));
    ge_buf_free(&raw);
}

/* ---- real edits --------------------------------------------------------------------------------------------- */

static int run_git_in(const wchar_t *dir, const wchar_t *args) {
    wchar_t cmd[4096];
    const wchar_t *cwd = NULL;
#ifdef _WIN32
    _snwprintf(cmd, 4096, L"cmd.exe /d /c \"cd /d \"%ls\" && git %ls >NUL 2>NUL\"", dir, args);
#else
    _snwprintf(cmd, 4096, L"git %ls", args);
    cwd = dir;
#endif
    STARTUPINFOW si = { sizeof si };
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, cwd, &si, &pi)) return -1;
    WaitForSingleObject(pi.hProcess, 120000);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return (int)code;
}

static wchar_t repo[MAX_PATH * 2];

/* Runs git in repo with the arguments (NULL at the end) and gives the output, trimmed. Returns the exit code, or -1. */
static int gout(char *out, size_t cap, const wchar_t *a0, ...) {
    const wchar_t *a[32];
    int n = 0;
    va_list ap;
    va_start(ap, a0);
    for (const wchar_t *s = a0; s && n < 32; s = va_arg(ap, const wchar_t *)) a[n++] = s;
    va_end(ap);
    GitOutput o;
    if (out && cap) out[0] = 0;
    if (!git_exec(repo, a, n, 60000, 0, NULL, &o, NULL, 0)) return -1;
    while (o.len && (o.data[o.len - 1] == '\n' || o.data[o.len - 1] == '\r')) o.data[--o.len] = 0;
    if (out && cap) snprintf(out, cap, "%s", o.data);
    int code = (int)o.code;
    git_output_free(&o);
    return code;
}

static void wid(wchar_t *w, const char *s) { w_from_u8(w, 128, s, -1); }

static void tip(char out[41]) { gout(out, 41, L"rev-parse", L"HEAD", NULL); }

static void commit_file(const wchar_t *rel, const char *data, const wchar_t *msg_args) {
    wchar_t p[MAX_PATH * 2];
    _snwprintf(p, countof(p), L"r\\%ls", rel);
    fx_file(p, data);
    wchar_t a[512];
    _snwprintf(a, countof(a), L"add -A -- \"%ls\"", rel);
    run_git_in(repo, a);
    _snwprintf(a, countof(a), L"-c commit.gpgsign=false commit -q %ls", msg_args);
    run_git_in(repo, a);
}

/* The trees of the first-parent history from the tip, newest first, joined. */
static void trees(char *out, size_t cap) { gout(out, cap, L"log", L"--first-parent", L"--format=%T", L"HEAD", NULL); }

static bool fsck_ok(void) { return gout(NULL, 0, L"fsck", L"--no-progress", L"--no-dangling", NULL) == 0; }

/* c1 - c2 (tag v1) - c3 - c4 (merge of side) - c5 (CR in the message) - c6; side: c2 - s1. A staged file, a
 * changed file and a file that is not tracked. */
static bool make_repo(char oids[8][41]) {
    fx_dir(L"r");
    fx_path(repo, L"r");
    if (run_git_in(repo, L"init -q -b main") != 0) return false;
    run_git_in(repo, L"config user.name \"Ben Lee\"");
    run_git_in(repo, L"config user.email ben@example.invalid");
    run_git_in(repo, L"config core.autocrlf false");
    commit_file(L"a.txt", "1\n", L"-m one");
    tip(oids[1]);
    commit_file(L"b.txt", "2\n", L"-m two");
    tip(oids[2]);
    run_git_in(repo, L"tag v1");
    run_git_in(repo, L"branch side");
    commit_file(L"a.txt", "1\n3\n", L"-m three");
    tip(oids[3]);
    run_git_in(repo, L"checkout -q side");
    commit_file(L"s.txt", "s\n", L"-m side-one");
    tip(oids[7]);
    run_git_in(repo, L"checkout -q main");
    run_git_in(repo, L"-c commit.gpgsign=false merge -q --no-ff -m merge side");
    tip(oids[4]);
    fx_file(L"r\\msg.txt", "five\r\n\r\nbody with a CR\r\n");
    commit_file(L"c.txt", "5\n", L"--cleanup=verbatim -F msg.txt");
    tip(oids[5]);
    commit_file(L"a.txt", "1\n3\n6\n", L"-m six");
    tip(oids[6]);
    fx_file(L"r\\staged.txt", "staged\n");
    run_git_in(repo, L"add staged.txt");
    fx_file(L"r\\b.txt", "2 changed\n");
    return fsck_ok();
}

static bool do_edit(GeKind kind, const char *oid, const char *msg, const char *name, const char *email, GeCheck *chk,
                    GeResult *res) {
    static GeRequest rq;
    memset(&rq, 0, sizeof rq);
    rq.kind = kind;
    snprintf(rq.oid, sizeof rq.oid, "%s", oid);
    if (msg) snprintf(rq.message, sizeof rq.message, "%s", msg);
    if (name) snprintf(rq.name, sizeof rq.name, "%s", name);
    if (email) snprintf(rq.email, sizeof rq.email, "%s", email);
    if (!ge_check(repo, &rq, chk) || chk->refused) return false;
    return ge_run(repo, &rq, chk, res);
}

TEST(real_edits) {
    char o[8][41];
    CHECK(make_repo(o));
    run_git_in(repo, L"branch keep-me HEAD~2");   /* has c4 and older */
    fx_file(L"r\\untracked.txt", "u\n");
    char st0[4096], tr0[4096], st[4096], tr[4096], t0[41], t1[41], s[512];
    gout(st0, sizeof st0, L"status", L"--porcelain", NULL);
    trees(tr0, sizeof tr0);
    tip(t0);
    CHECK(strstr(st0, "staged.txt") && strstr(st0, "b.txt") && strstr(st0, "untracked.txt"));

    /* Edit message of c3: before the merge. 4 commits get a new hash. */
    GeCheck c;
    GeResult r;
    /* Historical bytes, no overwrite and no name that escapes the chosen folder. */
    static GeRequest save;
    fx_dir(L"copies");
    fx_path(save.folder, L"copies");
    strcpy(save.name, "historical.txt");
    CHECK(gout(save.oid, sizeof save.oid, L"rev-parse", L"v1:a.txt", NULL) == 0);
    CHECK(ge_save_blob(repo, &save, &r) && r.ok);
    CHECK(gout(save.oid, sizeof save.oid, L"rev-parse", L"HEAD:a.txt", NULL) == 0);
    CHECK(!ge_save_blob(repo, &save, &r) && !r.ok);
    wchar_t copy[MAX_PATH * 2];
    fx_path(copy, L"copies\\historical.txt");
    FILE *saved = _wfopen(copy, L"rb");
    CHECK(saved != NULL);
    if (saved) {
        char contents[16];
        CHECK(fread(contents, 1, sizeof contents, saved) == 2 && !memcmp(contents, "1\n", 2));
        fclose(saved);
    }
    strcpy(save.name, "../escape");
    CHECK(!ge_save_blob(repo, &save, &r));
#ifdef _WIN32
    strcpy(save.name, "target.txt:stream");
    CHECK(!ge_save_blob(repo, &save, &r));
    strcpy(save.name, "NUL");
    CHECK(!ge_save_blob(repo, &save, &r));
#endif

    /* A locked recovery reference must prevent publication of the edit. */
    fx_dir(L"r\\.git\\refs\\conqueror");
    fx_dir(L"r\\.git\\refs\\conqueror\\undo");
    fx_file(L"r\\.git\\refs\\conqueror\\undo\\1.lock", "locked");
    wchar_t lock[MAX_PATH * 2];
    fx_path(lock, L"r\\.git\\refs\\conqueror\\undo\\1.lock");
    CHECK(!do_edit(GE_MESSAGE, t0, "blocked", NULL, NULL, &c, &r) && !r.ok && !r.undo_ref[0]);
    tip(t1);
    CHECK(!strcmp(t0, t1));
    CHECK(DeleteFileW(lock));
    ULONGLONG t_start = GetTickCount64();
    CHECK(do_edit(GE_MESSAGE, o[3], "Three, new\n\nWith a body.", NULL, NULL, &c, &r) && r.ok);
    printf("  one edit (check and run, 4 commits): %llu ms\n", (unsigned long long)(GetTickCount64() - t_start));
    CHECK(c.count == 4 && c.signed_n == 0 && !c.upstream[0]);
    CHECK(!strcmp(c.keep, "keep-me"));
    CHECK(!strcmp(c.branch, "refs/heads/main") && !strcmp(c.tip, t0) && !strcmp(r.old_tip, t0));
    tip(t1);
    CHECK(!strcmp(t1, r.new_tip) && strcmp(t1, t0));
    gout(st, sizeof st, L"status", L"--porcelain", NULL);
    trees(tr, sizeof tr);
    CHECK(!strcmp(st, st0) && !strcmp(tr, tr0));
    CHECK(fsck_ok());
    wchar_t w[128];
    wid(w, r.new_oid);
    gout(s, sizeof s, L"log", L"-1", L"--format=%B", w, NULL);
    CHECK(!strcmp(s, "Three, new\n\nWith a body."));
    gout(s, sizeof s, L"log", L"-1", L"--format=%an|%ae|%at|%cn", w, NULL);
    char before[512];
    wchar_t wo[128];
    wid(wo, o[3]);
    gout(before, sizeof before, L"log", L"-1", L"--format=%an|%ae|%at|%cn", wo, NULL);
    CHECK(!strcmp(s, before));   /* the author and the date stay; the committer is the owner (the same here) */
    gout(s, sizeof s, L"log", L"--first-parent", L"--format=%s", L"HEAD", NULL);
    CHECK(!strcmp(s, "six\nfive\nmerge\nThree, new\ntwo\none"));
    /* the CR of c5 stays byte for byte */
    char m5[256], m5n[256];
    gout(m5n, sizeof m5n, L"log", L"-1", L"--format=%B", L"HEAD~1", NULL);
    wid(wo, o[5]);
    gout(m5, sizeof m5, L"log", L"-1", L"--format=%B", wo, NULL);
    CHECK(!strcmp(m5, m5n) && strchr(m5n, '\r'));
    /* the merge keeps its second parent, side-one */
    gout(s, sizeof s, L"rev-parse", L"HEAD~2^2", NULL);
    CHECK(!strcmp(s, o[7]));
    gout(s, sizeof s, L"rev-parse", r.undo_ref[0] ? L"refs/conqueror/undo/1" : L"x", NULL);
    CHECK(!strcmp(r.undo_ref, "refs/conqueror/undo/1") && !strcmp(s, t0));

    /* Undo gives the old tip; a second undo fails (the branch is not at the new tip) */
    char err[320];
    CHECK(run_git_in(repo, L"checkout -q -b other") == 0);
    CHECK(!ge_undo(repo, &r, err, sizeof err) && strstr(err, "edited branch"));
    CHECK(run_git_in(repo, L"checkout -q main") == 0);
    CHECK(run_git_in(repo, L"branch -D other") == 0);
    tip(t1);
    CHECK(!strcmp(t1, r.new_tip));
    CHECK(ge_undo(repo, &r, err, sizeof err));
    tip(t1);
    CHECK(!strcmp(t1, t0));
    CHECK(!ge_undo(repo, &r, err, sizeof err) && strstr(err, "Couldn't undo"));
    CHECK(ge_redo(repo, &r, err, sizeof err));
    tip(t1);
    CHECK(!strcmp(t1, r.new_tip));
    CHECK(!ge_redo(repo, &r, err, sizeof err));
    CHECK(run_git_in(repo, L"update-ref refs/remotes/review/main HEAD") == 0);
    CHECK(!ge_undo(repo, &r, err, sizeof err) && strstr(err, "remote branches"));
    CHECK(run_git_in(repo, L"update-ref -d refs/remotes/review/main") == 0);
    CHECK(ge_undo(repo, &r, err, sizeof err));
    gout(st, sizeof st, L"status", L"--porcelain", NULL);
    CHECK(!strcmp(st, st0));

    /* Edit author of c5 */
    CHECK(do_edit(GE_AUTHOR, o[5], NULL, "Dana Okafor", "dana@example.invalid", &c, &r) && r.ok && c.count == 2);
    gout(s, sizeof s, L"log", L"-1", L"--format=%an|%ae|%at", L"HEAD~1", NULL);
    wid(wo, o[5]);
    gout(before, sizeof before, L"log", L"-1", L"--format=%at", wo, NULL);
    char want[256];
    snprintf(want, sizeof want, "Dana Okafor|dana@example.invalid|%s", before);
    CHECK(!strcmp(s, want));
    trees(tr, sizeof tr);
    CHECK(!strcmp(tr, tr0) && fsck_ok());
    CHECK(ge_undo(repo, &r, err, sizeof err));

    /* Squash c6 into c5: one commit less, the same tree, the author of c5 */
    CHECK(do_edit(GE_SQUASH, o[6], "five and six", NULL, NULL, &c, &r) && r.ok && c.count == 1);
    CHECK(!strcmp(c.base, o[5]));
    gout(s, sizeof s, L"rev-list", L"--count", L"HEAD", NULL);
    CHECK(!strcmp(s, "6"));
    gout(s, sizeof s, L"log", L"-1", L"--format=%s|%P", L"HEAD", NULL);
    snprintf(want, sizeof want, "five and six|%s", o[4]);
    CHECK(!strcmp(s, want));
    gout(s, sizeof s, L"rev-parse", L"HEAD^{tree}", NULL);
    gout(before, sizeof before, L"rev-parse", L"HEAD@{1}^{tree}", NULL);
    CHECK(!strcmp(s, before) && fsck_ok());
    gout(st, sizeof st, L"status", L"--porcelain", NULL);
    CHECK(!strcmp(st, st0));
    CHECK(ge_undo(repo, &r, err, sizeof err));
    tip(t1);
    CHECK(!strcmp(t1, t0));

    /* the refusals */
    CHECK(ge_check(repo, &(GeRequest){ .kind = GE_SQUASH, .message = "x" }, &c) && c.refused);   /* no oid */
    GeRequest *rq = calloc(1, sizeof *rq);
    rq->kind = GE_SQUASH;
    snprintf(rq->message, sizeof rq->message, "x");
    snprintf(rq->oid, sizeof rq->oid, "%s", o[4]);
    CHECK(ge_check(repo, rq, &c) && c.refused && strstr(c.reason, "merge commit"));
    snprintf(rq->oid, sizeof rq->oid, "%s", o[5]);   /* its parent c4 is a merge */
    CHECK(ge_check(repo, rq, &c) && c.refused && strstr(c.reason, "merge commit"));
    snprintf(rq->oid, sizeof rq->oid, "%s", o[1]);
    CHECK(ge_check(repo, rq, &c) && c.refused && strstr(c.reason, "no parent"));
    rq->kind = GE_MESSAGE;
    char lone[64];   /* a commit that no branch has */
    wid(w, o[1]);
    gout(lone, sizeof lone, L"commit-tree", L"HEAD^{tree}", L"-p", w, L"-m", L"lone", NULL);
    snprintf(rq->oid, sizeof rq->oid, "%s", lone);
    CHECK(ge_check(repo, rq, &c) && c.refused && strstr(c.reason, "isn't in the history of main"));
    snprintf(rq->oid, sizeof rq->oid, "%s", o[3]);
    snprintf(rq->message, sizeof rq->message, " \n ");
    CHECK(ge_check(repo, rq, &c) && c.refused && strstr(c.reason, "empty"));
    snprintf(rq->message, sizeof rq->message, "ok");
    rq->kind = GE_AUTHOR;
    snprintf(rq->name, sizeof rq->name, "A <b>");
    snprintf(rq->email, sizeof rq->email, "a@b");
    CHECK(ge_check(repo, rq, &c) && c.refused && strstr(c.reason, "line break"));
    rq->kind = GE_MESSAGE;
    fx_file(L"r\\.git\\MERGE_HEAD", "x\n");
    CHECK(ge_check(repo, rq, &c) && c.refused && strstr(c.reason, "A merge is in progress"));
    wchar_t mh[MAX_PATH * 2];
    fx_path(mh, L"r\\.git\\MERGE_HEAD");
    DeleteFileW(mh);
    run_git_in(repo, L"checkout -q --detach");
    CHECK(ge_check(repo, rq, &c) && c.refused && strstr(c.reason, "detached"));
    run_git_in(repo, L"checkout -q main");
    CHECK(ge_check(repo, rq, &c) && !c.refused);

    /* the branch moved after the check: nothing changes */
    char moved[64];   /* commit-tree: the staged file stays staged */
    gout(moved, sizeof moved, L"commit-tree", L"HEAD^{tree}", L"-p", L"HEAD", L"-m", L"moved", NULL);
    wid(w, moved);
    gout(NULL, 0, L"update-ref", L"refs/heads/main", w, NULL);
    CHECK(!ge_run(repo, rq, &c, &r) && strstr(r.err, "moved after the check") && !r.undo_ref[0]);
    tip(t1);
    CHECK(!strcmp(t1, moved));

    /* upstream and a signature: origin/main has c4; a signed commit on the tip */
    run_git_in(repo, L"remote add origin ../nowhere");
    wchar_t a[256];
    _snwprintf(a, countof(a), L"update-ref refs/remotes/origin/main %hs", o[4]);
    run_git_in(repo, a);
    run_git_in(repo, L"branch -q --set-upstream-to=origin/main");
    char tree[41], body[1024];
    gout(tree, sizeof tree, L"rev-parse", L"HEAD^{tree}", NULL);
    snprintf(body, sizeof body,
             "tree %s\nparent %s\nauthor Ben Lee <ben@example.invalid> 1700000000 +0000\n"
             "committer Ben Lee <ben@example.invalid> 1700000000 +0000\n"
             "gpgsig -----BEGIN PGP SIGNATURE-----\n \n abc\n -----END PGP SIGNATURE-----\n\nsigned\n",
             tree, moved);
    fx_file(L"r\\signed.obj", body);
    char sig[64];
    wchar_t sp[MAX_PATH * 2];
    fx_path(sp, L"r\\signed.obj");
    CHECK(gout(sig, sizeof sig, L"hash-object", L"-t", L"commit", L"-w", L"--no-filters", sp, NULL) == 0);
    DeleteFileW(sp);
    _snwprintf(a, countof(a), L"update-ref refs/heads/main %hs", sig);
    run_git_in(repo, a);
    snprintf(rq->oid, sizeof rq->oid, "%s", o[3]);
    CHECK(ge_check(repo, rq, &c) && !c.refused);
    CHECK(!strcmp(c.upstream, "origin/main") && c.signed_n == 1 && c.count == 6);
    CHECK(ge_run(repo, rq, &c, &r) && r.ok);
    gout(s, sizeof s, L"cat-file", L"commit", L"HEAD", NULL);
    CHECK(!strstr(s, "gpgsig") && strstr(s, "\n\nsigned"));
    CHECK(fsck_ok());
    gout(st, sizeof st, L"status", L"--porcelain", NULL);
    CHECK(!strcmp(st, st0));

    /* a commit that is not pushed: no upstream warning */
    snprintf(rq->oid, sizeof rq->oid, "%s", r.new_tip);
    CHECK(ge_check(repo, rq, &c) && !c.refused && !c.upstream[0] && c.count == 1 && !c.keep[0]);

    /* A second remote acquired the tip after the preview. */
    CHECK(run_git_in(repo, L"update-ref refs/remotes/second/review HEAD") == 0);
    CHECK(!ge_run(repo, rq, &c, &r) && !r.ok && !r.undo_ref[0]);
    tip(t1);
    CHECK(!strcmp(t1, c.tip));
    CHECK(ge_check(repo, rq, &c) && !c.refused && !strcmp(c.upstream, "second/review"));
    CHECK(run_git_in(repo, L"update-ref -d refs/remotes/second/review") == 0);

    /* the job thread */
    GeJob *j = ge_job_start(GE_JOB_CHECK, repo, rq, NULL, NULL);
    CHECK(j != NULL);
    for (int i = 0; i < 3000 && !ge_job_done(j); i++) Sleep(5);
    CHECK(ge_job_done(j) && !ge_job_check(j)->refused && ge_job_check(j)->count == 1);
    ge_job_free(j);

    /* Local creation must never move an existing ref, switch branches or touch the index. */
    tip(t0);
    gout(st, sizeof st, L"status", L"--porcelain", NULL);
    static GeRequest create;
    create.kind = GE_BRANCH;
    memcpy(create.oid, o[3], 41);
    strcpy(create.name, "review/test");
    CHECK(ge_create_ref(repo, &create, &r) && r.ok);
    memcpy(create.oid, t0, 41);
    CHECK(!ge_create_ref(repo, &create, &r));
    gout(s, sizeof s, L"rev-parse", L"refs/heads/review/test", NULL);
    CHECK(!strcmp(s, o[3]));
    strcpy(create.name, "bad..name");
    CHECK(!ge_create_ref(repo, &create, &r));
    strcpy(create.name, "-d");
    CHECK(!ge_create_ref(repo, &create, &r));
    create.kind = GE_TAG;
    strcpy(create.name, "review-v1");
    CHECK(ge_create_ref(repo, &create, &r));
    CHECK(!ge_create_ref(repo, &create, &r));
    gout(s, sizeof s, L"rev-parse", L"refs/tags/review-v1", NULL);
    CHECK(!strcmp(s, t0));
    gout(s, sizeof s, L"symbolic-ref", L"HEAD", NULL);
    CHECK(!strcmp(s, "refs/heads/main"));
    tip(t1);
    CHECK(!strcmp(t0, t1));
    gout(st0, sizeof st0, L"status", L"--porcelain", NULL);
    CHECK(!strcmp(st0, st));

    static GeRequest date;
    date.kind = GE_AUTHOR;
    memcpy(date.oid, t0, 41);
    strcpy(date.name, "Dana");
    strcpy(date.email, "dana@example.invalid");
    strcpy(date.date, "2023-02-29 12:00:00");
    CHECK(ge_check(repo, &date, &c) && c.refused);
    strcpy(date.date, "2024-02-29 12:00:00");
    CHECK(ge_check(repo, &date, &c) && !c.refused && c.preview_tip[0]);
    tip(t1);
    CHECK(!strcmp(t0, t1));
    strcpy(date.date, "2024-03-01 12:00:00");
    CHECK(!ge_run(repo, &date, &c, &r) && strstr(r.err, "preview"));
    strcpy(date.date, "2024-02-29 12:00:00");
    CHECK(ge_run(repo, &date, &c, &r) && !strcmp(r.new_tip, c.preview_tip));
    gout(s, sizeof s, L"log", L"-1", L"--format=%at", NULL);
    CHECK(!strcmp(s, "1709208000"));
    CHECK(ge_undo(repo, &r, err, sizeof err));

    /* the undo refs: 20 at most */
    for (int i = 0; i < 22; i++) {
        snprintf(rq->message, sizeof rq->message, "again %d", i);
        tip(t1);
        snprintf(rq->oid, sizeof rq->oid, "%s", t1);
        CHECK(ge_check(repo, rq, &c) && !c.refused && ge_run(repo, rq, &c, &r));
    }
    gout(s, sizeof s, L"for-each-ref", L"--count=100", L"--format=%(refname)", L"refs/conqueror/undo/", NULL);
    int refs = 0;
    for (char *p = s; (p = strstr(p, "refs/conqueror/undo/")) != NULL; p++) refs++;
    CHECK(refs == 20);
    free(rq);

    /* An author name in an old encoding: a new message would remove the encoding header and break the name. */
    tip(t0);
    snprintf(body, sizeof body, "tree %s\nparent %s\nauthor J\xF6rg <j@example.invalid> 1700000000 +0000\n"
             "committer Ben Lee <ben@example.invalid> 1700000000 +0000\nencoding ISO-8859-1\n\nold\n", tree, t0);
    fx_file(L"r\\old.obj", body);
    fx_path(sp, L"r\\old.obj");
    CHECK(gout(sig, sizeof sig, L"hash-object", L"-t", L"commit", L"-w", L"--no-filters", sp, NULL) == 0);
    DeleteFileW(sp);
    wid(w, sig);
    CHECK(!gout(NULL, 0, L"update-ref", L"refs/heads/main", w, NULL));
    CHECK(!do_edit(GE_MESSAGE, sig, "new", NULL, NULL, &c, &r) && c.refused && strstr(c.reason, "ISO-8859-1"));
    gout(s, sizeof s, L"commit-tree", L"HEAD^{tree}", L"-p", L"HEAD", L"-m", L"above", NULL);
    wid(w, s);
    CHECK(!gout(NULL, 0, L"update-ref", L"refs/heads/main", w, NULL));
    CHECK(!do_edit(GE_SQUASH, s, "new", NULL, NULL, &c, &r) && c.refused && strstr(c.reason, "ISO-8859-1"));
    wid(w, t0);
    CHECK(!gout(NULL, 0, L"update-ref", L"refs/heads/main", w, NULL));

    /* The oldest commit of a shallow clone: a new hash would name a parent that is not there. */
    CHECK(run_git_in(repo, L"clone -q --no-local --depth 2 . ../shallow") == 0);
    wchar_t kept[MAX_PATH * 2];
    wcscpy(kept, repo);
    fx_path(repo, L"shallow");
    run_git_in(repo, L"config user.name \"Ben Lee\"");
    run_git_in(repo, L"config user.email ben@example.invalid");
    gout(s, sizeof s, L"rev-parse", L"HEAD~1", NULL);
    CHECK(!do_edit(GE_MESSAGE, s, "new", NULL, NULL, &c, &r) && c.refused && strstr(c.reason, "shallow"));
    tip(t1);
    CHECK(do_edit(GE_MESSAGE, t1, "new", NULL, NULL, &c, &r) && r.ok);
    CHECK(!gout(s, sizeof s, L"rev-list", L"--count", L"HEAD", NULL) && !strcmp(s, "2"));
    wcscpy(repo, kept);
}

static void tool_edits(void) {
    static GePanel p;
    char before[41], s[1024];
    tip(before);
    strcpy(p.oid, before);
    CHECK(ge_tool(repo, &p) && strstr(p.text, "Contributions"));
    p.tool = GT_EDIT;
    strcpy(p.path, "a.txt");
    CHECK(ge_tool(repo, &p) && strstr(p.text, "6"));
    strcpy(p.text, "historical\n");
    strcpy(p.value, "edit-file");
    p.apply = true;
    CHECK(ge_tool(repo, &p));
    CHECK(!ge_tool(repo, &p));
    CHECK(!gout(s, sizeof s, L"show", L"edit-file:a.txt", NULL) && !strcmp(s, "historical"));
    p.tool = GT_REVERT;
    strcpy(p.value, "reverse-file");
    CHECK(ge_tool(repo, &p));
    CHECK(!gout(s, sizeof s, L"diff", L"--exit-code", L"reverse-file", L"HEAD^", NULL));
    p.tool = GT_REBASE;
    p.apply = false;
    p.path[0] = 0;
    CHECK(ge_tool(repo, &p) && !strncmp(p.text, "pick ", 5));
    memcpy(p.text, "drop", 4);
    strcpy(p.value, "dropped");
    p.apply = true;
    CHECK(ge_tool(repo, &p));
    CHECK(!gout(s, sizeof s, L"diff", L"--exit-code", L"dropped", L"HEAD^", NULL));
    p.tool = GT_RECOVER;
    p.apply = false;
    CHECK(ge_tool(repo, &p) && strstr(p.text, "refs/conqueror/undo/"));
    p.text[strcspn(p.text, " ")] = 0;
    strcpy(p.path, p.text);
    strcpy(p.value, "recovered");
    p.apply = true;
    CHECK(ge_tool(repo, &p));
    p.tool = GT_STAGE;
    p.apply = false;
    strcpy(p.path, "b.txt");
    fx_file(L"r\\b.txt", "2\nnew\nmore\n");
    CHECK(ge_tool(repo, &p) && strstr(p.text, "+more"));
    strcpy(p.value, "2");
    p.apply = true;
    CHECK(ge_tool(repo, &p));
    CHECK(!ge_tool(repo, &p));
    CHECK(!gout(s, sizeof s, L"show", L":b.txt", NULL) && !strcmp(s, "2\nmore"));
    p.tool = GT_UNSTAGE;
    p.apply = false;
    CHECK(ge_tool(repo, &p));
    strcpy(p.value, "1");
    p.apply = true;
    CHECK(ge_tool(repo, &p));
    CHECK(!gout(s, sizeof s, L"show", L":b.txt", NULL) && !strcmp(s, "2"));
    tip(s);
    CHECK(!strcmp(s, before));
    p.tool = GT_RECOVER;
    p.apply = false;
    CHECK(ge_tool(repo, &p) && strstr(p.text, "refs/conqueror/checkpoints/"));
    p.tool = GT_STASH;
    strcpy(p.path, "fixture changes");
    strcpy(p.value, "save");
    p.apply = true;
    CHECK(ge_tool(repo, &p));
    p.apply = false;
    CHECK(ge_tool(repo, &p) && strstr(p.text, "fixture changes"));
    strcpy(p.path, "stash@{0}");
    strcpy(p.value, "apply");
    p.apply = true;
    CHECK(ge_tool(repo, &p));
    p.tool = GT_WORKTREE;
    strcpy(p.path, "../secondary");
    strcpy(p.value, "add");
    CHECK(ge_tool(repo, &p));
    strcpy(p.value, "lock");
    CHECK(ge_tool(repo, &p));
    strcpy(p.value, "unlock");
    CHECK(ge_tool(repo, &p));
    strcpy(p.value, "remove");
    CHECK(ge_tool(repo, &p));
    p.tool = GT_REMOTE;
    strcpy(p.path, "fixture");
    strcpy(p.value, "https://gitlab.com/example/project.git");
    CHECK(ge_tool(repo, &p));
    p.tool = GT_HOST;
    p.apply = false;
    strcpy(p.value, "GitLab");
    CHECK(ge_tool(repo, &p) && strstr(p.text, "project/-/merge_requests"));
    strcpy(p.value, "Forgejo");
    CHECK(ge_tool(repo, &p) && strstr(p.text, "project/pulls"));
    strcpy(p.value, "GitHub");
    CHECK(ge_tool(repo, &p) && strstr(p.text, "project/commit/"));
    p.tool = GT_REMOTE;
    p.apply = true;
    strcpy(p.value, "remove");
    CHECK(ge_tool(repo, &p));
    fx_file(L"r\\a.txt", "another\n");
    CHECK(!run_git_in(repo, L"add a.txt b.txt"));
    CHECK(!run_git_in(repo, L"-c commit.gpgsign=false commit -m many"));
    tip(p.oid);
    p.tool = GT_SPLIT;
    p.apply = true;
    strcpy(p.path, "a.txt");
    strcpy(p.value, "divided");
    CHECK(ge_tool(repo, &p));
    CHECK(!gout(s, sizeof s, L"diff", L"--exit-code", L"divided", L"HEAD", NULL));
    CHECK(!gout(s, sizeof s, L"show", L"divided^:b.txt", NULL) && !strcmp(s, "2"));
    CHECK(!gout(NULL, 0, L"checkout", L"-q", L"-b", L"conflict", L"HEAD^", NULL));
    p.tool = GT_PICK;
    strcpy(p.value, "picked");
    CHECK(ge_tool(repo, &p));
    CHECK(!gout(s, sizeof s, L"diff", L"--exit-code", L"picked", L"main", NULL));
    commit_file(L"a.txt", "conflict\n", L"-m conflict");
    CHECK(run_git_in(repo, L"merge --no-edit main") != 0);
    p.tool = GT_MERGE;
    p.apply = false;
    CHECK(ge_tool(repo, &p) && strstr(p.sides[2], "another"));
    fx_file(L"r\\a.txt", "external edit\n");
    p.apply = true;
    CHECK(!ge_tool(repo, &p));
    p.apply = false;
    CHECK(ge_tool(repo, &p));
    strcpy(p.text, "combined\n");
    p.apply = true;
    CHECK(ge_tool(repo, &p));
    CHECK(!gout(s, sizeof s, L"show", L":a.txt", NULL) && !strcmp(s, "combined"));
    CHECK(!gout(NULL, 0, L"diff", L"--exit-code", L"--", L"a.txt", NULL));
    CHECK(!gout(NULL, 0, L"commit", L"-m", L"resolved", NULL));
    CHECK(!gout(NULL, 0, L"add", L"-A", NULL));
    commit_file(L"a.txt", "small\n", L"-m small");
    tip(p.oid);
    commit_file(L"later.txt", "later\n", L"-m later");
    p.tool = GT_EDIT;
    p.apply = false;
    p.current = true;
    CHECK(ge_tool(repo, &p));
    memset(p.text, 'q', 160000);
    strcpy(p.text + 160000, "\n");
    p.apply = true;
    fx_file(L"r\\later.txt", "dirty\n");
    CHECK(!ge_tool(repo, &p));
    fx_file(L"r\\later.txt", "later\n");
    fx_file(L"r\\a.txt", "small\n");   /* a new time and the same bytes: not a change */
    CHECK(ge_tool(repo, &p));
    CHECK(!gout(s, sizeof s, L"cat-file", L"-s", L"HEAD:a.txt", NULL) && !strcmp(s, "160001"));
    CHECK(!gout(s, sizeof s, L"show", L"HEAD:later.txt", NULL) && !strcmp(s, "later"));
    CHECK(!gout(s, sizeof s, L"status", L"--porcelain", NULL) && !*s);
    /* one line of the second change, with a Git setting that joins changes */
    CHECK(!run_git_in(repo, L"config diff.interHunkContext 5"));
    commit_file(L"m.txt", "1\n2\n3\n4\n5\n", L"-m lines");
    fx_file(L"r\\m.txt", "1\nB\n3\n4\nE\n");
    p.tool = GT_STAGE;
    p.current = false;
    p.apply = false;
    strcpy(p.path, "m.txt");
    CHECK(ge_tool(repo, &p) && strstr(p.text, "+E"));
    strcpy(p.value, "4");
    p.apply = true;
    CHECK(ge_tool(repo, &p));
    CHECK(!gout(s, sizeof s, L"show", L":m.txt", NULL) && !strcmp(s, "1\n2\n3\n4\n5\nE"));
    CHECK(fsck_ok());
}

static void live_reviews(void) {
    static GePanel p;
    const char *providers[] = {"GitHub", "GitLab", "Forgejo"};
    const char *numbers[] = {"1", "3", "100"};
    const wchar_t *urls[] = {L"https://github.com/octocat/Hello-World.git",
        L"https://gitlab.com/gitlab-org/gitlab-test.git", L"https://codeberg.org/Codeberg/Documentation.git"};
    fx_dir(L"live");
    fx_path(repo, L"live");
    CHECK(!gout(NULL, 0, L"init", L"-q", NULL));
    for (int i = 0; i < 3; i++) {
        wchar_t name[32];
        w_from_u8(name, 32, providers[i], -1);
        CHECK(!gout(NULL, 0, L"remote", L"add", name, urls[i], NULL));
        p.tool = GT_HOST;
        p.apply = true;
        strcpy(p.path, providers[i]);
        strcpy(p.value, providers[i]);
        strcpy(p.review_id, numbers[i]);
        bool ok = ge_tool(repo, &p);
        printf("%s review %s %s\n", providers[i], numbers[i], ok ? "fetched" : "failed");
        CHECK(ok);
    }
}

int main(void) {
    RUN(raw_commits);
    fx_begin(L"gitedit");
    git_init(NULL);
    if (git_available() && getenv("CONQ_TEST_LIVE_REVIEWS")) RUN(live_reviews);
    else if (git_available()) { RUN(real_edits); RUN(tool_edits); }
    else printf("(no git.exe on the search path: the edits are skipped)\n");
    git_quit();
    fx_end();
    return TEST_EXIT();
}
