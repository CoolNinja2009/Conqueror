/* journal.c: only NTFS on Windows has a change journal that a normal user can read (plat_journal.h). */
#include "posix.h"
#include "../plat_journal.h"

PlatJournal *plat_journal_open(const PlatChar *root, PlatJournalInfo *info) { (void)root; (void)info; return NULL; }
void plat_journal_close(PlatJournal *j) { (void)j; }
PlatJournalResult plat_journal_read(PlatJournal *j, uint64_t journal, int64_t *at,
                                    bool (*fn)(void *ctx, const PlatJournalChange *c), void *ctx) {
    (void)j; (void)journal; (void)at; (void)fn; (void)ctx;
    return PLAT_JOURNAL_FAILED;
}
PlatFile *plat_journal_folder(PlatJournal *j, uint64_t id) { (void)j; (void)id; return NULL; }
