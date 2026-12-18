/* hashes.h: the MD5, SHA-1 and SHA-256 of a file, on a worker thread, with progress and cancel; and the check of a
 * pasted hash against them. The Hashes sheet (ui_hashes.c) uses it. No Bare, no Windows headers. */
#ifndef CONQUEROR_HASHES_H
#define CONQUEROR_HASHES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <wchar.h>

enum { HASH_MD5, HASH_SHA1, HASH_SHA256, HASH_KINDS };
extern const char *const hash_names[HASH_KINDS];   /* "MD5", "SHA-1", "SHA-256" */

/* The three hashes of data in memory as lower-case hex (out[k]: 65 bytes each). False when the system can't. */
bool hashes_of_data(const void *data, size_t n, char out[HASH_KINDS][65]);

typedef enum HashJobState { HASH_JOB_RUNNING, HASH_JOB_DONE, HASH_JOB_FAILED, HASH_JOB_CANCELLED } HashJobState;

typedef struct HashJob HashJob;
/* Starts the hash of a file on a new thread. wake (can be NULL) runs on that thread when the job ends and after
 * each part of about 1% of the file. NULL when the thread could not start. */
HashJob     *hash_job_start(const wchar_t *path, void (*wake)(void));
/* The state now, and the bytes read so far and the file size (either can be NULL). */
HashJobState hash_job_state(HashJob *j, uint64_t *done, uint64_t *total);
/* After HASH_JOB_DONE: the hash of kind k as lower-case hex. "" before. */
const char  *hash_job_hex(HashJob *j, int k);
/* After HASH_JOB_FAILED: the reason. */
const char  *hash_job_error(HashJob *j);
/* Asks the job to stop. It stops at the next part. */
void         hash_job_cancel(HashJob *j);
/* Cancels the job, waits for its thread and frees it. NULL does nothing. */
void         hash_job_free(HashJob *j);

/* The check of a pasted hash. The text can have spaces, colons, dashes, line breaks, upper-case letters and a
 * prefix such as "sha256:". Returns the kind (HASH_MD5 ...) whose hex is the same, -1 when none is the same, and -2
 * when the text has no hex digits or a length that no hash has. hex[k] can be "" (not known yet). */
int hash_check(const char *pasted, const char *const hex[HASH_KINDS]);
/* The hex digits of a pasted hash, lower case, with the rest removed (prefix, spaces, ...). Returns the length. */
int hash_clean(const char *pasted, char *out, int cap);

#endif
