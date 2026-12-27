/* journal.c: the USN change journal of NTFS, read as a normal user (plat_journal.h). */
#include "win.h"
#include <winioctl.h>
#include "../plat_journal.h"
#include "../plat_fsinfo.h"

#include <stdlib.h>
#include <string.h>

#ifndef FSCTL_READ_UNPRIVILEGED_USN_JOURNAL
#define FSCTL_READ_UNPRIVILEGED_USN_JOURNAL CTL_CODE(FILE_DEVICE_FILE_SYSTEM, 234, METHOD_NEITHER, FILE_ANY_ACCESS)
#endif

#define NAMES (USN_REASON_FILE_CREATE | USN_REASON_FILE_DELETE | USN_REASON_RENAME_OLD_NAME | USN_REASON_RENAME_NEW_NAME | \
               USN_REASON_HARD_LINK_CHANGE)
#define ATTRS (USN_REASON_BASIC_INFO_CHANGE | USN_REASON_REPARSE_POINT_CHANGE)
enum { READ_BYTES = 1 << 20 };

struct PlatJournal { PlatFile *root; HANDLE volume; USN next; };

PlatJournal *plat_journal_open(const PlatChar *root, PlatJournalInfo *info) {
    WCHAR top[] = L"A:\\", device[] = L"\\\\.\\A:", fs[16] = L"";
    const WCHAR *p = !wcsncmp(root, L"\\\\?\\", 4) ? root + 4 : root;
    if (!p[0] || p[1] != L':') return NULL;
    top[0] = device[4] = p[0];
    if (GetDriveTypeW(top) != DRIVE_FIXED || !GetVolumeInformationW(top, NULL, 0, NULL, NULL, NULL, fs, 16) ||
        wcscmp(fs, L"NTFS")) return NULL;
    PlatJournal *j = calloc(1, sizeof *j);
    if (!j) return NULL;
    j->root = plat_file_open(root, PLAT_OPEN_ATTRS | PLAT_OPEN_DIR | PLAT_SHARE_ALL);
    j->volume = CreateFileW(device, FILE_TRAVERSE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    PlatFileIndex id;
    USN_JOURNAL_DATA_V0 d;
    DWORD got;
    if (!j->root || j->volume == INVALID_HANDLE_VALUE || !plat_file_index(j->root, &id) ||
        !DeviceIoControl(j->volume, FSCTL_QUERY_USN_JOURNAL, NULL, 0, &d, sizeof d, &got, NULL)) {
        plat_journal_close(j);
        return NULL;
    }
    /* a folder where another volume is mounted, or a link to one, is not on this drive */
    DWORD serial = 0;
    if (!GetVolumeInformationW(top, NULL, 0, &serial, NULL, NULL, NULL, 0) || serial != id.volume) { plat_journal_close(j); return NULL; }
    j->next = d.NextUsn;
    *info = (PlatJournalInfo){ d.UsnJournalID, id.index, id.volume, d.FirstUsn > d.LowestValidUsn ? d.FirstUsn : d.LowestValidUsn,
                               d.NextUsn, d.MaximumSize };
    return j;
}

void plat_journal_close(PlatJournal *j) {
    if (!j) return;
    if (j->volume != INVALID_HANDLE_VALUE) CloseHandle(j->volume);
    plat_file_close(j->root);
    free(j);
}

PlatJournalResult plat_journal_read(PlatJournal *j, uint64_t journal, int64_t *at,
                                    bool (*fn)(void *ctx, const PlatJournalChange *c), void *ctx) {
    READ_USN_JOURNAL_DATA_V0 in = { .StartUsn = *at, .ReasonMask = NAMES | ATTRS | USN_REASON_SECURITY_CHANGE, .UsnJournalID = journal };
    char *buf = malloc(READ_BYTES);
    PlatJournalResult result = buf ? PLAT_JOURNAL_OK : PLAT_JOURNAL_FAILED;
    while (result == PLAT_JOURNAL_OK) {
        DWORD got = 0;
        if (!DeviceIoControl(j->volume, FSCTL_READ_UNPRIVILEGED_USN_JOURNAL, &in, sizeof in, buf, READ_BYTES, &got, NULL)) {
            DWORD e = GetLastError();
            /* a position that is not the start of a change gives ERROR_INVALID_PARAMETER */
            result = e == ERROR_JOURNAL_ENTRY_DELETED || e == ERROR_INVALID_PARAMETER || e == ERROR_JOURNAL_NOT_ACTIVE ||
                     e == ERROR_JOURNAL_DELETE_IN_PROGRESS ? PLAT_JOURNAL_LOST : PLAT_JOURNAL_FAILED;
            break;
        }
        if (got < sizeof(USN)) { result = PLAT_JOURNAL_FAILED; break; }
        USN next;
        memcpy(&next, buf, sizeof next);
        for (DWORD pos = sizeof(USN); pos + sizeof(USN_RECORD_V2) <= got;) {
            const USN_RECORD_V2 *r = (const USN_RECORD_V2 *)(buf + pos);
            if (r->RecordLength < sizeof *r || r->RecordLength > got - pos) break;
            pos += r->RecordLength;
            if (r->MajorVersion != 2) continue;
            PlatJournalChange c = { r->FileReferenceNumber, r->ParentFileReferenceNumber,
                                    (r->FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0, (r->Reason & NAMES) != 0,
                                    (r->Reason & USN_REASON_SECURITY_CHANGE) != 0, (r->Reason & ATTRS) != 0 };
            if (!fn(ctx, &c)) { free(buf); return PLAT_JOURNAL_OK; }
        }
        bool end = next <= in.StartUsn || next >= j->next;   /* changes made after the open can wait: a busy drive has no end */
        in.StartUsn = next;
        if (end) { *at = next; break; }
    }
    free(buf);
    return result;
}

PlatFile *plat_journal_folder(PlatJournal *j, uint64_t id) {
    FILE_ID_DESCRIPTOR d = { .dwSize = sizeof d, .Type = FileIdType };
    d.FileId.QuadPart = (LONGLONG)id;
    return win_file(OpenFileById(j->root->h, &d, FILE_LIST_DIRECTORY | SYNCHRONIZE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                                 FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT));
}
