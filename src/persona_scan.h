/* persona_scan.h: the scan for the "What you are" classifier, on one worker thread. It reads the names, sizes and
 * dates of the files of the user (never the contents), the names of the installed programs, the commit subjects of
 * the user in the Git repositories that it finds, and the totals of the watch history. The result is a PersonaRaw
 * (persona.h). Nothing leaves the computer.
 *
 * What it reads: the profile folder of the user (without AppData and the tool folders that start with a dot) and
 * each fixed drive (without Windows, Program Files and the profiles of other users). It does not follow links, and
 * it does not read dependency folders (node_modules), program folders or game folders: it counts them. */
#ifndef CONQUEROR_PERSONA_SCAN_H
#define CONQUEROR_PERSONA_SCAN_H

#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>
#include "persona.h"

typedef enum PersonaScanState { PERSONA_SCAN_RUNNING, PERSONA_SCAN_DONE, PERSONA_SCAN_FAILED, PERSONA_SCAN_CANCELLED } PersonaScanState;
typedef enum PersonaScanPhase { PERSONA_PHASE_FILES, PERSONA_PHASE_PROGRAMS, PERSONA_PHASE_GIT } PersonaScanPhase;

typedef struct PersonaScanOpts {
    /* NULL: the profile folder and the fixed drives, the programs and the watch history. Not NULL: only these
     * folders (tests and fixtures), with their Git repositories. */
    const wchar_t *const *roots;
    int n_roots;
    bool quiet;              /* run with background priority: slower, but a game does not feel it */
    void (*wake)(void);      /* runs on the worker thread when the scan ends (can be NULL) */
} PersonaScanOpts;

typedef struct PersonaScan PersonaScan;
/* Starts the scan. NULL when the thread could not start. */
PersonaScan     *persona_scan_start(const PersonaScanOpts *opts);
/* The state now, the files counted so far and the phase (either can be NULL). */
PersonaScanState persona_scan_state(PersonaScan *s, uint64_t *files, PersonaScanPhase *phase);
/* After PERSONA_SCAN_DONE: the finished profile. The scan keeps it: do not free it. NULL before. */
const PersonaRaw *persona_scan_raw(PersonaScan *s);
void             persona_scan_cancel(PersonaScan *s);
/* Cancels the scan, waits for its thread and frees it and its profile. NULL does nothing. */
void             persona_scan_free(PersonaScan *s);

#endif
