/* fsinfo.c: file identity by handle and fast folder reads on Windows (plat_fsinfo.h). */
#include "win.h"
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

bool plat_dir_read_ids(PlatFile *dir, void *buf, uint32_t size, bool restart) {
    if (!dir) { SetLastError(ERROR_INVALID_HANDLE); return false; }
    return GetFileInformationByHandleEx(dir->h, restart ? FileIdBothDirectoryRestartInfo : FileIdBothDirectoryInfo,
                                        buf, size) != 0;
}

bool plat_dir_next_id(const void *buf, size_t *pos, PlatDirIdEntry *out) {
    if (*pos == SIZE_MAX) return false;
    const FILE_ID_BOTH_DIR_INFO *d = (const FILE_ID_BOTH_DIR_INFO *)((const char *)buf + *pos);
    out->name = d->FileName;
    out->name_len = (int)(d->FileNameLength / sizeof(WCHAR));
    out->attrs = d->FileAttributes;
    out->size = (uint64_t)d->EndOfFile.QuadPart;
    out->written = (uint64_t)d->LastWriteTime.QuadPart;
    out->id = (uint64_t)d->FileId.QuadPart;
    *pos = d->NextEntryOffset ? *pos + d->NextEntryOffset : SIZE_MAX;
    return true;
}
