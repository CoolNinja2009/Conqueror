/* fsinfo.c: file identity by handle and fast folder reads on Windows (plat_fsinfo.h). */
#include "win.h"
#include <winioctl.h>
#include "../plat_fsinfo.h"

#include <string.h>

bool plat_file_index(PlatFile *f, PlatFileIndex *out) {
    BY_HANDLE_FILE_INFORMATION fi;
    if (!f || !GetFileInformationByHandle(f->h, &fi)) return false;
    out->volume = fi.dwVolumeSerialNumber;
    out->index = ((uint64_t)fi.nFileIndexHigh << 32) | fi.nFileIndexLow;
    out->attrs = fi.dwFileAttributes;
    out->size = ((uint64_t)fi.nFileSizeHigh << 32) | fi.nFileSizeLow;
    out->written = win_ft(fi.ftLastWriteTime);
    return true;
}

bool plat_file_ids_stable(PlatFile *f) {
    wchar_t fs[16];
    return f && GetVolumeInformationByHandleW(f->h, NULL, 0, NULL, NULL, NULL, fs, 16) &&
           (!_wcsicmp(fs, L"NTFS") || !_wcsicmp(fs, L"ReFS"));
}

bool plat_file_id128(PlatFile *f, uint64_t *volume, uint8_t id[16]) {
    FILE_ID_INFO info;
    if (!f || !GetFileInformationByHandleEx(f->h, FileIdInfo, &info, sizeof info)) return false;
    *volume = info.VolumeSerialNumber;
    memcpy(id, info.FileId.Identifier, 16);
    return true;
}

bool plat_file_attr_tag(PlatFile *f, uint32_t *attrs, uint32_t *tag) {
    FILE_ATTRIBUTE_TAG_INFO info;
    if (!f || !GetFileInformationByHandleEx(f->h, FileAttributeTagInfo, &info, sizeof info)) return false;
    if (attrs) *attrs = info.FileAttributes;
    if (tag) *tag = info.ReparseTag;
    return true;
}

/* The first PLAT_DIR_HEAD bytes of buf tell which call filled it. FileIdExtdDirectoryInfo has no 8.3 names, so NTFS answers it about 20%
 * faster. File systems without it get FileIdBothDirectoryInfo. */
typedef struct DirHead { uint32_t extended, pad[3]; } DirHead;
_Static_assert(sizeof(DirHead) == PLAT_DIR_HEAD, "the head of a folder buffer");

bool plat_dir_read_ids(PlatFile *dir, void *buf, uint32_t size, bool restart) {
    if (!dir) { SetLastError(ERROR_INVALID_HANDLE); return false; }
    /* The root of a volume has no "." item, so an empty one gives "not found" for its first item. */
    DirHead *head = buf;
    void *data = (char *)buf + sizeof *head;
    size -= sizeof *head;
    if (restart) {
        head->extended = 1;
        if (GetFileInformationByHandleEx(dir->h, FileIdExtdDirectoryRestartInfo, data, size)) return true;
        DWORD e = GetLastError();
        if (e == ERROR_FILE_NOT_FOUND) SetLastError(ERROR_NO_MORE_FILES);
        if (e != ERROR_INVALID_PARAMETER && e != ERROR_NOT_SUPPORTED && e != ERROR_INVALID_FUNCTION && e != ERROR_INVALID_LEVEL) return false;
        head->extended = 0;
        if (GetFileInformationByHandleEx(dir->h, FileIdBothDirectoryRestartInfo, data, size)) return true;
        if (GetLastError() == ERROR_FILE_NOT_FOUND) SetLastError(ERROR_NO_MORE_FILES);
        return false;
    }
    return GetFileInformationByHandleEx(dir->h, head->extended ? FileIdExtdDirectoryInfo : FileIdBothDirectoryInfo, data, size) != 0;
}

bool plat_dir_next_id(const void *buf, size_t *pos, PlatDirIdEntry *out) {
    if (*pos == SIZE_MAX) return false;
    const char *at = (const char *)buf + sizeof(DirHead) + *pos;
    ULONG next;
    if (((const DirHead *)buf)->extended) {
        const FILE_ID_EXTD_DIR_INFO *d = (const FILE_ID_EXTD_DIR_INFO *)at;
        out->name = d->FileName;
        out->name_len = (int)(d->FileNameLength / sizeof(WCHAR));
        out->attrs = d->FileAttributes;
        out->size = (uint64_t)d->EndOfFile.QuadPart;
        out->written = (uint64_t)d->LastWriteTime.QuadPart;
        memcpy(&out->id, d->FileId.Identifier, sizeof out->id);   /* on NTFS the upper half is 0 */
        out->reparse_tag = (d->FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ? d->ReparsePointTag : 0;
        next = d->NextEntryOffset;
    } else {
        const FILE_ID_BOTH_DIR_INFO *d = (const FILE_ID_BOTH_DIR_INFO *)at;
        out->name = d->FileName;
        out->name_len = (int)(d->FileNameLength / sizeof(WCHAR));
        out->attrs = d->FileAttributes;
        out->size = (uint64_t)d->EndOfFile.QuadPart;
        out->written = (uint64_t)d->LastWriteTime.QuadPart;
        out->id = (uint64_t)d->FileId.QuadPart;
        /* for a reparse point, this class gives the tag in the place of the size of the extended attributes */
        out->reparse_tag = (d->FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ? d->EaSize : 0;
        next = d->NextEntryOffset;
    }
    *pos = next ? *pos + next : SIZE_MAX;
    return true;
}

bool plat_drive_bytes(const PlatChar *root, uint64_t *rd, uint64_t *wr) {
    WCHAR path[] = L"\\\\.\\A:";
    path[4] = root[0];
    /* no access rights: the counters need none, so a normal user can read them */
    HANDLE h = CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    DISK_PERFORMANCE p = { 0 };
    DWORD got = 0;
    BOOL ok = DeviceIoControl(h, IOCTL_DISK_PERFORMANCE, NULL, 0, &p, sizeof p, &got, NULL);
    CloseHandle(h);
    if (!ok) return false;
    *rd = (uint64_t)p.BytesRead.QuadPart;
    *wr = (uint64_t)p.BytesWritten.QuadPart;
    return true;
}
