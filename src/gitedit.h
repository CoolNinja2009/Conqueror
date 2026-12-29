/* gitedit.h: the commit edits of the Git timeline (docs/plans/m14-git-timeline-strip.md,
 * section "Commit edits").
 *
 * An edit makes the edited commit again, and then each later commit of the branch, with the same tree. Then it
 * moves the branch and saves Undo in one update-ref transaction that checks the old tip. The work
 * tree and the index are never touched, and no hooks run.
 *
 * The new commit objects are made here, byte for byte: the later commits keep all bytes of the old commits but
 * the parents (and a signature, which is no longer correct and is removed). git hash-object writes them from
 * files, and each hash that git gives must be the SHA-1 that this file calculated. The old commits come in bulk
 * from `git rev-list --header`; a commit that this output does not give back exactly (a CR, an old text encoding)
 * is read again with `git cat-file commit`.
 *
 * The old tip of the branch is kept as refs/conqueror/undo/<n> (the last 20), so Undo can move the branch back.
 *
 * The functions run git on the calling thread (git_exec). ge_job_* runs one of them on a thread of its own.
 * tests/test_gitedit.c checks the pure part and real edits on disposable repositories. */
#ifndef CONQUEROR_GITEDIT_H
#define CONQUEROR_GITEDIT_H

#include <stdbool.h>
#include <stddef.h>
#include <wchar.h>

enum { GE_MSG_MAX = 16384, GE_UNDO_KEEP = 20 };

typedef enum GeKind { GE_MESSAGE, GE_AUTHOR, GE_SQUASH, GE_BRANCH, GE_TAG } GeKind;

typedef struct GeRequest {
    GeKind kind;
    char oid[41];               /* the commit to change. A squash joins it with its first parent */
    char message[GE_MSG_MAX];   /* GE_MESSAGE and GE_SQUASH: the new message (UTF-8) */
    wchar_t folder[2048];       /* folder chosen for a historical copy */
    char date[32];              /* optional author date, YYYY-MM-DD HH:MM:SS UTC */
    char name[256], email[256]; /* GE_AUTHOR: the new author */
} GeRequest;

typedef struct GeCheck {
    bool refused;
    char reason[320];           /* when refused: why, in the words of the UI */
    char branch[256];           /* refs/heads/<name> */
    char tip[41];               /* the tip of the branch at the check */
    char base[41];              /* the oldest commit that the edit replaces (the first parent for a squash) */
    char upstream[256];         /* not empty: this remote-tracking branch (origin/main) has base */
    char keep[512];             /* not empty: other branches and tags that have base ("feature-x and v0.14") */
    char committer[600];
    char preview_oid[41], preview_tip[41];
    int signed_n;               /* commits that lose their signature */
    int count;                  /* commits that get a new hash */
} GeCheck;

typedef struct GeResult {
    bool ok;
    char err[320];              /* when not ok: why, in the words of the UI. Nothing changed */
    char branch[256];
    char old_tip[41], new_tip[41];
    char new_oid[41];           /* the new commit of the edited commit (of the squash) */
    char undo_ref[64];          /* refs/conqueror/undo/<n> */
    int count;
} GeResult;

/* ---- pure (tests/test_gitedit.c) ---- */

/* The text of a buffer that grows. */
typedef struct GeBuf { char *p; size_t len, cap; bool failed; } GeBuf;
void ge_buf_add(GeBuf *b, const void *data, size_t n);
void ge_buf_free(GeBuf *b);

/* The value of the first header line `key value` of a raw commit (val is not 0-terminated). */
bool ge_header(const char *raw, size_t len, const char *key, const char **val, size_t *vlen);
/* The offset of the message in a raw commit (after the empty line); len when there is none. */
size_t ge_message_at(const char *raw, size_t len);
/* The parents of a raw commit (40 hex each); returns the count (at most cap are copied). */
int ge_parents(const char *raw, size_t len, char (*out)[41], int cap);
/* True when the raw commit has a signature (gpgsig or gpgsig-sha256). */
bool ge_signed(const char *raw, size_t len);

/* Makes a raw commit again from an old one. tree (40 hex) replaces the tree when not NULL. parents (np of them)
 * replace all parent lines when parents is not NULL. author and committer replace those lines when not NULL
 * ("Name <e-mail> 1700000000 +0100"). message replaces the message when not NULL. drop_encoding removes the
 * encoding header. The signature headers are always removed. All other bytes stay. */
bool ge_rebuild(const char *raw, size_t len, const char *tree, const char (*parents)[41], int np,
                const char *author, const char *committer, const char *message, bool drop_encoding, GeBuf *out);
/* The hash of a commit object: SHA-1 of "commit <len>\0" + raw, in hex. */
bool ge_object_id(const char *raw, size_t len, char out[41]);
/* A message from a text field: CR LF and CR become LF, the space at the end of the lines and the empty lines at
 * the end go, and one LF ends it. Gives false when no text is left. */
bool ge_clean_message(const char *in, char *out, size_t cap);
/* One record of `git rev-list --header` (without the NUL): the oid, and the raw commit as git writes it when the
 * message has no CR and ends with one LF. */
bool ge_header_record(const char *rec, size_t n, char oid[41], GeBuf *raw);

/* ---- git (calling thread) ---- */

/* Checks an edit: the refusals and the warnings of the confirm sheet. False when git did not run (out->refused is
 * then true too, with the reason). */
bool ge_check(const wchar_t *root, const GeRequest *rq, GeCheck *out);
/* Does the edit. chk is the result of ge_check: when the tip moved after it, the edit does not run. */
bool ge_run(const wchar_t *root, const GeRequest *rq, const GeCheck *chk, GeResult *out);
/* Moves the branch of an edit back to its old tip, when it is still at the new tip. */
bool ge_undo(const wchar_t *root, const GeResult *edit, char *err, int cap);
bool ge_redo(const wchar_t *root, const GeResult *edit, char *err, int cap);

/* Create a local branch or lightweight tag without a checkout or replacement. */
bool ge_save_blob(const wchar_t *root, const GeRequest *rq, GeResult *out);
bool ge_create_ref(const wchar_t *root, const GeRequest *rq, GeResult *out);

/* ---- one of the above on a thread of its own ---- */

typedef enum GeTool {
    GT_REPORT, GT_REBASE, GT_SPLIT, GT_EDIT, GT_PICK, GT_REVERT, GT_STAGE, GT_UNSTAGE, GT_MERGE,
    GT_REMOTE, GT_STASH, GT_WORKTREE, GT_MODULE, GT_RECOVER, GT_HOST, GT_COUNT
} GeTool;
enum { GE_TEXT_CAP = 2 * 1024 * 1024 + 1 };
typedef struct GePanel {
    GeTool tool;
    bool apply, current;
    char branch[256], work_oid[41];
    char expected_head[41], review_id[16], oid[41], path[1024], value[512], text[GE_TEXT_CAP], sides[3][GE_TEXT_CAP], status[320];
    const volatile long *cancel;   /* stops a fetch or a submodule update. ge_tool_start sets it */
    int stopped;                   /* a long command ended early: 1 the time limit, 2 the user */
} GePanel;
bool ge_tool(const wchar_t *root, GePanel *p);
typedef enum GeJobKind { GE_JOB_TOOL, GE_JOB_CHECK, GE_JOB_RUN, GE_JOB_UNDO, GE_JOB_REDO, GE_JOB_CREATE, GE_JOB_EXPORT,
    GE_JOB_CLONE   /* a shallow copy of rq->oid in rq->folder, an empty folder that the caller made. A failed job removes it */
} GeJobKind;
typedef struct GeJob GeJob;
/* rq for CHECK, CREATE and RUN, chk for RUN, edit for UNDO. The job copies them. NULL when no thread starts. */
GeJob *ge_job_start(GeJobKind kind, const wchar_t *root, const GeRequest *rq, const GeCheck *chk,
                    const GeResult *edit);
GeJob *ge_tool_start(const wchar_t *root, const GePanel *panel);
const GePanel *ge_tool_result(GeJob *job);
bool ge_job_done(GeJob *j);
const wchar_t *ge_job_root(const GeJob *j);
GeJobKind ge_job_kind(const GeJob *j);
const GeRequest *ge_job_request(const GeJob *j);
const GeCheck *ge_job_check(const GeJob *j);     /* CHECK */
const GeResult *ge_job_result(const GeJob *j);   /* RUN; UNDO: ok and err */
void ge_job_cancel(GeJob *j);                    /* stops a clone, a fetch or a submodule update */
void ge_job_free(GeJob *j);                      /* waits for the thread */

#endif
