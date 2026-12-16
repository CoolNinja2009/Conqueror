/* journal.h: the recovery journal of archive create and update (no 7-Zip here, so the host can use it too).
 * One file for each job, "conq-<job>.job" in the journal folder. State "writing": the temporary outputs exist and
 * are not verified; recovery deletes them. State "publishing": the outputs were verified; recovery gives them
 * their final names. An empty final path means "delete it" in both states. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <wchar.h>

/* The journal path of a job. */
void arc_journal_path(const wchar_t *journal_dir, uint32_t job_id, wchar_t *out, size_t cap);
/* Writes the journal (through a ".new" file and a rename). finals[i] may be NULL (delete it). */
bool arc_journal_save(const wchar_t *path, bool publishing, const wchar_t *const *temps,
                      const wchar_t *const *finals, int count);
/* The same, for a job in a folder (tests). */
bool arc_journal_write(const wchar_t *journal_dir, uint32_t job_id, bool publishing, const wchar_t *const *temps,
                       const wchar_t *const *finals, int count);

/* Handles every journal in the folder. Returns the number handled. */
int arc_recover(const wchar_t *journal_dir);
/* Handles the journal of one job only (a worker that stopped). Returns 1 when there was one. */
int arc_recover_job(const wchar_t *journal_dir, uint32_t job_id);
