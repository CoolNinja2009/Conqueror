#ifndef CONQUEROR_CATALOG_H
#define CONQUEROR_CATALOG_H

#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>
#include "sqlite3.h"

enum { CATALOG_ROOT_MAX = 32 };

void catalog_start(const wchar_t *state_file, void (*wake)(void));
void catalog_roots(const wchar_t *const *roots, int count, bool paused);
void catalog_reset(bool remove);
void catalog_stop(void);
uint32_t catalog_revision(void);

/* Read-only, on the search worker. NULL when no valid index exists for the current root. */
sqlite3 *catalog_reader(void);
sqlite3_stmt *catalog_paths(sqlite3 *db, const wchar_t *root, int *skipped);

#endif
