/* gitedit.h: the commit edits of the Git timeline (docs/superpowers/specs/2026-12-19-git-timeline-design.md,
 * section "Commit edits").
 *
 * An edit makes the edited commit again, and then each later commit of the branch, with the same tree. Then it
 * moves the branch with `git update-ref <branch> <new> <old>`, which git refuses when the branch moved. The work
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

typedef enum GeKind { GE_MESSAGE, GE_AUTHOR, GE_SQUASH } GeKind;

typedef struct GeRequest {
    GeKind kind;
    char oid[41];               /* the commit to change. A squash joins it with its first parent */
    char message[GE_MSG_MAX];   /* GE_MESSAGE and GE_SQUASH: the new message (UTF-8) */
    char name[256], email[256]; /* GE_AUTHOR: the new author */
} GeRequest;

typedef struct GeCheck {
    bool refused;
    char reason[320];           /* when refused: why, in the words of the UI */
    char branch[256];           /* refs/heads/<name> */
    char tip[41];               /* the tip of the branch at the check */
    char base[41];              /* the oldest commit that the edit replaces (the first parent for a squash) */
    char upstream[256];         /* not empty: this upstream branch (origin/main) has base */
    char keep[512];             /* not empty: other branches and tags that have base ("feature-x and v0.14") */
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

/* ---- one of the above on a thread of its own ---- */

typedef enum GeJobKind { GE_JOB_CHECK, GE_JOB_RUN, GE_JOB_UNDO } GeJobKind;
typedef struct GeJob GeJob;
/* rq for CHECK and RUN, chk for RUN, edit for UNDO. The job copies them. NULL when no thread starts. */
GeJob *ge_job_start(GeJobKind kind, const wchar_t *root, const GeRequest *rq, const GeCheck *chk,
                    const GeResult *edit);
bool ge_job_done(GeJob *j);
GeJobKind ge_job_kind(const GeJob *j);
const GeRequest *ge_job_request(const GeJob *j);
const GeCheck *ge_job_check(const GeJob *j);     /* CHECK */
const GeResult *ge_job_result(const GeJob *j);   /* RUN; UNDO: ok and err */
void ge_job_free(GeJob *j);                      /* waits for the thread */

#endif
