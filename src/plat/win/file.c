/* file.c: files, attributes, identity, folder listing and volumes on Windows (plat_file.h). */
#include "win.h"

#include <aclapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

bool plat_reparse_is_name_surrogate(uint32_t tag) { return IsReparseTagNameSurrogate(tag) != 0; }

uint32_t plat_attrs(const PlatChar *path) { return GetFileAttributesW(path); }

uint64_t plat_file_disk_size(const PlatChar *path, uint64_t size) {
    DWORD hi = 0, lo = GetCompressedFileSizeW(path, &hi);
    if (lo == INVALID_FILE_SIZE && GetLastError() != NO_ERROR) return size;
    uint64_t used = (uint64_t)hi << 32 | lo;
    return used < size ? used : size;
}
bool plat_set_attrs(const PlatChar *path, uint32_t attrs) { return SetFileAttributesW(path, attrs) != 0; }

bool plat_stat(const PlatChar *path, PlatStat *out) {
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (!GetFileAttributesExW(path, GetFileExInfoStandard, &d)) return false;
    out->attrs = d.dwFileAttributes;
    out->size = ((uint64_t)d.nFileSizeHigh << 32) | d.nFileSizeLow;
    out->created = win_ft(d.ftCreationTime);
    out->accessed = win_ft(d.ftLastAccessTime);
    out->written = win_ft(d.ftLastWriteTime);
    return true;
}

/* ---- open files ---------------------------------------------------------------------------------------------- */

PlatFile *win_file(HANDLE h) {
    if (!h || h == INVALID_HANDLE_VALUE) return NULL;
    PlatFile *f = malloc(sizeof *f);
    if (!f) { CloseHandle(h); SetLastError(ERROR_NOT_ENOUGH_MEMORY); return NULL; }
    f->h = h;
    return f;
}

HANDLE win_file_release(PlatFile *f) {
    if (!f) return INVALID_HANDLE_VALUE;
    HANDLE h = f->h;
    free(f);
    return h;
}

PlatFile *plat_file_open(const PlatChar *path, uint32_t flags) {
    DWORD access = 0, share = 0, disp = OPEN_EXISTING, attr = 0;
    if (flags & PLAT_OPEN_READ) access |= GENERIC_READ;
    if (flags & PLAT_OPEN_WRITE) access |= GENERIC_WRITE;
    if (flags & PLAT_OPEN_ATTRS) access |= FILE_READ_ATTRIBUTES;
    if (flags & PLAT_OPEN_LIST) access |= FILE_LIST_DIRECTORY;
    if (flags & PLAT_OPEN_DELETE) access |= DELETE;
    if (flags & PLAT_OPEN_SYNC) access |= SYNCHRONIZE;
    if (flags & PLAT_SHARE_READ) share |= FILE_SHARE_READ;
    if (flags & PLAT_SHARE_WRITE) share |= FILE_SHARE_WRITE;
    if (flags & PLAT_SHARE_DELETE) share |= FILE_SHARE_DELETE;
    if (flags & PLAT_CREATE_NEW) disp = CREATE_NEW;
    else if (flags & PLAT_CREATE_ALWAYS) disp = CREATE_ALWAYS;
    else if (flags & PLAT_OPEN_ALWAYS) disp = OPEN_ALWAYS;
    if (flags & PLAT_OPEN_DIR) attr |= FILE_FLAG_BACKUP_SEMANTICS;
    if (flags & PLAT_OPEN_NO_FOLLOW) attr |= FILE_FLAG_OPEN_REPARSE_POINT;
    if (flags & PLAT_OPEN_SEQUENTIAL) attr |= FILE_FLAG_SEQUENTIAL_SCAN;
    if (flags & PLAT_OPEN_WRITE_THROUGH) attr |= FILE_FLAG_WRITE_THROUGH;
    if (flags & PLAT_OPEN_DELETE_ON_CLOSE) attr |= FILE_FLAG_DELETE_ON_CLOSE;
    if (flags & PLAT_OPEN_ASYNC) attr |= FILE_FLAG_OVERLAPPED;
    if (flags & PLAT_OPEN_ANONYMOUS) attr |= SECURITY_SQOS_PRESENT | SECURITY_ANONYMOUS;
    if (flags & PLAT_NEW_HIDDEN) attr |= FILE_ATTRIBUTE_HIDDEN;
    if (flags & PLAT_NEW_TEMPORARY) attr |= FILE_ATTRIBUTE_TEMPORARY;
    if ((flags & (PLAT_CREATE_NEW | PLAT_CREATE_ALWAYS | PLAT_OPEN_ALWAYS)) && !(attr & 0xFFFF)) attr |= FILE_ATTRIBUTE_NORMAL;
    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
    return win_file(CreateFileW(path, access, share, (flags & PLAT_OPEN_INHERIT) ? &sa : NULL, disp, attr, NULL));
}

void plat_file_close(PlatFile *f) {
    if (!f) return;
    CloseHandle(f->h);
    free(f);
}

bool plat_file_read(PlatFile *f, void *buf, uint32_t n, uint32_t *got) {
    DWORD k = 0;
    BOOL ok = f && ReadFile(f->h, buf, n, &k, NULL);
    if (got) *got = k;
    return ok != 0;
}

bool plat_file_write(PlatFile *f, const void *buf, uint32_t n, uint32_t *put) {
    DWORD k = 0;
    BOOL ok = f && WriteFile(f->h, buf, n, &k, NULL);
    if (put) *put = k;
    return ok != 0;
}

bool plat_file_read_at(PlatFile *f, uint64_t offset, void *buf, uint32_t n, uint32_t *got) {
    OVERLAPPED o = { .Offset = (DWORD)offset, .OffsetHigh = (DWORD)(offset >> 32) };
    DWORD k = 0;
    BOOL ok = f && ReadFile(f->h, buf, n, &k, &o);
    if (got) *got = k;
    return ok || (f && GetLastError() == ERROR_HANDLE_EOF);
}

bool plat_file_read_all(PlatFile *f, void *buf, size_t n) {
    uint8_t *p = buf;
    while (n) {
        DWORD want = n > 0x40000000 ? 0x40000000 : (DWORD)n, k = 0;
        if (!ReadFile(f->h, p, want, &k, NULL)) return false;
        if (!k) { SetLastError(ERROR_HANDLE_EOF); return false; }
        p += k;
        n -= k;
    }
    return true;
}

bool plat_file_write_all(PlatFile *f, const void *buf, size_t n) {
    const uint8_t *p = buf;
    while (n) {
        DWORD want = n > 0x40000000 ? 0x40000000 : (DWORD)n, k = 0;
        if (!WriteFile(f->h, p, want, &k, NULL)) return false;
        if (!k) { SetLastError(ERROR_WRITE_FAULT); return false; }
        p += k;
        n -= k;
    }
    return true;
}

bool plat_file_size(PlatFile *f, uint64_t *size) {
    LARGE_INTEGER s;
    if (!f || !GetFileSizeEx(f->h, &s)) return false;
    *size = (uint64_t)s.QuadPart;
    return true;
}

bool plat_file_seek(PlatFile *f, int64_t offset, PlatSeek from, uint64_t *pos) {
    LARGE_INTEGER d, now;
    d.QuadPart = offset;
    DWORD how = from == PLAT_SEEK_END ? FILE_END : from == PLAT_SEEK_CUR ? FILE_CURRENT : FILE_BEGIN;
    if (!f || !SetFilePointerEx(f->h, d, &now, how)) return false;
    if (pos) *pos = (uint64_t)now.QuadPart;
    return true;
}

bool plat_file_flush(PlatFile *f) { return f && FlushFileBuffers(f->h); }
bool plat_file_truncate(PlatFile *f) { return f && SetEndOfFile(f->h); }

bool plat_file_set_times(PlatFile *f, uint64_t created, uint64_t accessed, uint64_t written) {
    FILETIME c = win_to_ft(created), a = win_to_ft(accessed), w = win_to_ft(written);
    return f && SetFileTime(f->h, created ? &c : NULL, accessed ? &a : NULL, written ? &w : NULL);
}

void plat_file_cancel_io(PlatFile *f) { if (f) CancelIoEx(f->h, NULL); }

bool plat_file_set_attrs(PlatFile *f, uint32_t attrs) {
    FILE_BASIC_INFO b = { .FileAttributes = attrs ? attrs : FILE_ATTRIBUTE_NORMAL };   /* a time of 0 does not change */
    return f && SetFileInformationByHandle(f->h, FileBasicInfo, &b, sizeof b);
}

bool plat_file_rename(PlatFile *f, const PlatChar *new_path, bool replace) {
    size_t n = wcslen(new_path);
    size_t size = sizeof(FILE_RENAME_INFO) + n * sizeof(wchar_t);
    FILE_RENAME_INFO *info = calloc(1, size);
    if (!info) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return false; }
    info->ReplaceIfExists = replace;
    info->FileNameLength = (DWORD)(n * sizeof(wchar_t));
    memcpy(info->FileName, new_path, n * sizeof(wchar_t));
    BOOL ok = SetFileInformationByHandle(f->h, FileRenameInfo, info, (DWORD)size);
    DWORD err = GetLastError();
    free(info);
    SetLastError(err);
    return ok != 0;
}

bool plat_file_delete_on_close(PlatFile *f, bool del) {
    FILE_DISPOSITION_INFO d = { del };
    return f && SetFileInformationByHandle(f->h, FileDispositionInfo, &d, sizeof d);
}

static bool path_of_file(PlatFile *f, PlatChar *out, int cap, DWORD how) {
    if (cap <= 0) return false;
    out[0] = 0;
    DWORD n = f ? GetFinalPathNameByHandleW(f->h, out, (DWORD)cap, how) : 0;
    if (!n || n >= (DWORD)cap) { out[0] = 0; return false; }
    return true;
}

bool plat_file_final_path(PlatFile *f, PlatChar *out, int cap) { return path_of_file(f, out, cap, FILE_NAME_NORMALIZED); }
bool plat_file_opened_path(PlatFile *f, PlatChar *out, int cap) { return path_of_file(f, out, cap, FILE_NAME_OPENED); }

bool plat_file_info(PlatFile *f, PlatFileInfo *out) {
    BY_HANDLE_FILE_INFORMATION bh;
    memset(out, 0, sizeof *out);
    if (!f || !GetFileInformationByHandle(f->h, &bh)) return false;
    out->volume = bh.dwVolumeSerialNumber;
    uint64_t index = ((uint64_t)bh.nFileIndexHigh << 32) | bh.nFileIndexLow;
    memcpy(out->id, &index, sizeof index);
    FILE_ID_INFO id;
    if (GetFileInformationByHandleEx(f->h, FileIdInfo, &id, sizeof id)) {
        out->volume = id.VolumeSerialNumber;
        memcpy(out->id, id.FileId.Identifier, sizeof out->id);
    }
    out->links = bh.nNumberOfLinks;
    out->attrs = bh.dwFileAttributes;
    out->size = ((uint64_t)bh.nFileSizeHigh << 32) | bh.nFileSizeLow;
    out->created = win_ft(bh.ftCreationTime);
    out->accessed = win_ft(bh.ftLastAccessTime);
    out->written = win_ft(bh.ftLastWriteTime);
    if (bh.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
        FILE_ATTRIBUTE_TAG_INFO tag;
        if (GetFileInformationByHandleEx(f->h, FileAttributeTagInfo, &tag, sizeof tag)) out->reparse_tag = tag.ReparseTag;
    }
    return true;
}

bool plat_path_info(const PlatChar *path, bool no_follow, PlatFileInfo *out) {
    PlatFile *f = plat_file_open(path, PLAT_OPEN_ATTRS | PLAT_SHARE_ALL | PLAT_OPEN_DIR | (no_follow ? PLAT_OPEN_NO_FOLLOW : 0));
    if (!f) { memset(out, 0, sizeof *out); return false; }
    bool ok = plat_file_info(f, out);
    DWORD err = GetLastError();
    plat_file_close(f);
    SetLastError(err);
    return ok;
}

bool plat_same_file(const PlatFileInfo *a, const PlatFileInfo *b) {
    return a->volume == b->volume && !memcmp(a->id, b->id, sizeof a->id);
}

bool plat_path_from_id(const PlatChar *on_volume, const uint8_t id[16], PlatChar *out, int cap) {
    if (cap <= 0 || !on_volume || !id) { SetLastError(ERROR_INVALID_PARAMETER); return false; }
    out[0] = 0;
    HANDLE vol = CreateFileW(on_volume, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                             NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (vol == INVALID_HANDLE_VALUE) return false;
    FILE_ID_DESCRIPTOR d;
    memset(&d, 0, sizeof d);
    d.dwSize = sizeof d;
    d.Type = ExtendedFileIdType;
    memcpy(d.ExtendedFileId.Identifier, id, sizeof d.ExtendedFileId.Identifier);
    HANDLE h = OpenFileById(vol, &d, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            NULL, FILE_FLAG_BACKUP_SEMANTICS);
    DWORD err = GetLastError();
    CloseHandle(vol);
    if (h == INVALID_HANDLE_VALUE) { SetLastError(err); return false; }
    /* A file that is deleted but still open somewhere has no real path any more. */
    FILE_STANDARD_INFO st;
    bool ok = !GetFileInformationByHandleEx(h, FileStandardInfo, &st, sizeof st) || !st.DeletePending;
    DWORD n = ok ? GetFinalPathNameByHandleW(h, out, (DWORD)cap, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS) : 0;
    err = ok ? GetLastError() : ERROR_FILE_NOT_FOUND;
    CloseHandle(h);
    if (!n || n >= (DWORD)cap) {
        out[0] = 0;
        SetLastError(n >= (DWORD)cap ? ERROR_INSUFFICIENT_BUFFER : err);
        return false;
    }
    return true;
}

int plat_zone_id(const PlatChar *path) {
    static const wchar_t suffix[] = L":Zone.Identifier";
    size_t n = path ? wcslen(path) : 0;
    if (!n) { SetLastError(ERROR_INVALID_PARAMETER); return -1; }
    wchar_t *stream = malloc((n + sizeof suffix / sizeof suffix[0]) * sizeof(wchar_t));
    if (!stream) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return -1; }
    memcpy(stream, path, n * sizeof(wchar_t));
    memcpy(stream + n, suffix, sizeof suffix);
    HANDLE h = CreateFileW(stream, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD err = GetLastError();
    free(stream);
    if (h == INVALID_HANDLE_VALUE) { SetLastError(err); return -1; }
    unsigned char buf[4096];
    DWORD got = 0;
    BOOL ok = ReadFile(h, buf, sizeof buf, &got, NULL);
    CloseHandle(h);
    if (!ok) got = 0;
    /* The stream is ANSI or UTF-8 text, or UTF-16 text from some tools: keep the low byte of each UTF-16 unit. */
    size_t len = got, start = 0;
    if (len >= 2 && buf[0] == 0xFF && buf[1] == 0xFE) {
        size_t k = 0;
        for (size_t i = 2; i + 1 < len; i += 2) buf[k++] = buf[i + 1] ? '?' : buf[i];
        len = k;
    } else if (len >= 3 && buf[0] == 0xEF && buf[1] == 0xBB && buf[2] == 0xBF) {
        start = 3;
    }
    /* Find a line "ZoneId=<number>" (the key in any case, spaces allowed around '='). */
    for (size_t i = start; i < len;) {
        size_t end = i;
        while (end < len && buf[end] != '\n' && buf[end] != '\r') end++;
        size_t p = i;
        while (p < end && (buf[p] == ' ' || buf[p] == '\t')) p++;
        if (end - p >= 6 && _strnicmp((const char *)buf + p, "ZoneId", 6) == 0) {
            p += 6;
            while (p < end && (buf[p] == ' ' || buf[p] == '\t')) p++;
            if (p < end && buf[p] == '=') {
                p++;
                while (p < end && (buf[p] == ' ' || buf[p] == '\t')) p++;
                int v = 0, digits = 0;
                while (p < end && buf[p] >= '0' && buf[p] <= '9' && digits < 6) v = v * 10 + (buf[p++] - '0'), digits++;
                if (digits) return v;
            }
        }
        i = end;
        while (i < len && (buf[i] == '\n' || buf[i] == '\r')) i++;
    }
    return 3;
}

/* ---- items by path ------------------------------------------------------------------------------------------- */

bool plat_delete_file(const PlatChar *path) { return DeleteFileW(path) != 0; }
bool plat_make_private(const PlatChar *path) { (void)path; return true; }
bool plat_make_dir(const PlatChar *path) { return CreateDirectoryW(path, NULL) != 0; }
bool plat_remove_dir(const PlatChar *path) { return RemoveDirectoryW(path) != 0; }

bool plat_move(const PlatChar *from, const PlatChar *to, uint32_t flags) {
    DWORD f = 0;
    if (flags & PLAT_MOVE_REPLACE) f |= MOVEFILE_REPLACE_EXISTING;
    if (flags & PLAT_MOVE_COPY_ALLOWED) f |= MOVEFILE_COPY_ALLOWED;
    if (flags & PLAT_MOVE_WRITE_THROUGH) f |= MOVEFILE_WRITE_THROUGH;
    return MoveFileExW(from, to, f) != 0;
}

/* Copies one alternate data stream (":name:$DATA") of from to to. A stream that to has already stays. */
static bool copy_stream(const wchar_t *from, const wchar_t *to, const wchar_t *stream) {
    size_t a = wcslen(from), b = wcslen(to), s = wcslen(stream);
    wchar_t *pf = malloc((a + s + 1) * sizeof *pf), *pt = malloc((b + s + 1) * sizeof *pt);
    bool ok = false;
    if (pf && pt) {
        wmemcpy(pf, from, a);
        wmemcpy(pf + a, stream, s + 1);
        wmemcpy(pt, to, b);
        wmemcpy(pt + b, stream, s + 1);
        HANDLE in = CreateFileW(pf, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                                OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
        HANDLE out = INVALID_HANDLE_VALUE;
        if (in != INVALID_HANDLE_VALUE) {
            out = CreateFileW(pt, GENERIC_WRITE, 0, NULL, CREATE_NEW, 0, NULL);
            if (out == INVALID_HANDLE_VALUE) ok = GetLastError() == ERROR_FILE_EXISTS;
            else ok = true;
        }
        char local[8192];
        while (ok && out != INVALID_HANDLE_VALUE) {
            DWORD got = 0, put = 0;
            if (!ReadFile(in, local, sizeof local, &got, NULL)) { ok = false; break; }
            if (!got) break;
            if (!WriteFile(out, local, got, &put, NULL) || put != got) ok = false;
        }
        if (out != INVALID_HANDLE_VALUE) CloseHandle(out);
        if (in != INVALID_HANDLE_VALUE) CloseHandle(in);
    }
    free(pf);
    free(pt);
    return ok;
}

/* Gives the replacement (h, path replacement) what ReplaceFileW keeps of the target: the alternate data streams,
 * the attributes, the creation time and an ACL that is not only inherited. False: a step failed, or the target has
 * data that this cannot copy (compression, encryption). */
static bool take_identity(HANDLE h, const wchar_t *target, const wchar_t *replacement) {
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (!GetFileAttributesExW(target, GetFileExInfoStandard, &a)) return false;
    if (a.dwFileAttributes & (FILE_ATTRIBUTE_COMPRESSED | FILE_ATTRIBUTE_ENCRYPTED | FILE_ATTRIBUTE_DIRECTORY))
        return false;
    WIN32_FIND_STREAM_DATA st;
    HANDLE fs = FindFirstStreamW(target, FindStreamInfoStandard, &st, 0);
    if (fs == INVALID_HANDLE_VALUE) {
        if (GetLastError() != ERROR_HANDLE_EOF) return false;
    } else {
        bool ok = true;
        do {
            if (_wcsicmp(st.cStreamName, L"::$DATA") != 0) ok = copy_stream(target, replacement, st.cStreamName);
        } while (ok && FindNextStreamW(fs, &st));
        if (ok && GetLastError() != ERROR_HANDLE_EOF) ok = false;
        FindClose(fs);
        if (!ok) return false;
    }
    FILE_BASIC_INFO bi = { 0 };   /* 0: no change */
    bi.CreationTime.LowPart = a.ftCreationTime.dwLowDateTime;
    bi.CreationTime.HighPart = (LONG)a.ftCreationTime.dwHighDateTime;
    bi.FileAttributes = (a.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM |
                                               FILE_ATTRIBUTE_NOT_CONTENT_INDEXED)) | FILE_ATTRIBUTE_ARCHIVE;
    if (!SetFileInformationByHandle(h, FileBasicInfo, &bi, sizeof bi)) return false;
    PACL dacl = NULL;
    PSECURITY_DESCRIPTOR sd = NULL;
    if (GetNamedSecurityInfoW(target, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, &dacl, NULL, &sd) !=
        ERROR_SUCCESS)
        return false;
    SECURITY_DESCRIPTOR_CONTROL c = 0;
    DWORD rev = 0;
    bool prot = GetSecurityDescriptorControl(sd, &c, &rev) && (c & SE_DACL_PROTECTED);
    bool own = dacl == NULL;   /* a NULL DACL is not the inherited one */
    for (DWORD i = 0; dacl && !own && i < dacl->AceCount; i++) {
        ACE_HEADER *ace;
        if (GetAce(dacl, i, (void **)&ace) && !(ace->AceFlags & INHERITED_ACE)) own = true;
    }
    DWORD e = ERROR_SUCCESS;   /* an ACL of inherited entries only: the replacement has the same from the folder */
    if (prot || own)
        e = SetSecurityInfo(h, SE_FILE_OBJECT,
                            DACL_SECURITY_INFORMATION |
                                (prot ? PROTECTED_DACL_SECURITY_INFORMATION : UNPROTECTED_DACL_SECURITY_INFORMATION),
                            NULL, NULL, dacl, NULL);
    LocalFree(sd);
    return e == ERROR_SUCCESS;
}

/* ReplaceFileW is not atomic: when another program (a virus scanner) has the target open, it renames the target
 * to "<name>~RF<hex>.TMP" first, then moves the replacement in. A crash between the two leaves no file at the path.
 * So the replacement takes the identity data of the target first, and then one rename with POSIX semantics
 * replaces the target (also while another program has it open with delete sharing). ReplaceFileW is the way only
 * when this fails: the volume cannot do the rename (FAT, some network drives), the identity data cannot be copied,
 * or another program blocks the rename for more than 100 ms. */
PlatErr plat_replace_file(const PlatChar *target, const PlatChar *replacement) {
    HANDLE h = CreateFileW(replacement, DELETE | FILE_WRITE_ATTRIBUTES | READ_CONTROL | WRITE_DAC | SYNCHRONIZE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    if (h != INVALID_HANDLE_VALUE && take_identity(h, target, replacement)) {
        size_t n = wcslen(target);
        DWORD size = (DWORD)(offsetof(FILE_RENAME_INFO, FileName) + (n + 1) * sizeof(wchar_t));
        FILE_RENAME_INFO *ri = calloc(1, size);
        bool done = false;
        if (ri) {
            ri->Flags = FILE_RENAME_FLAG_REPLACE_IF_EXISTS | FILE_RENAME_FLAG_POSIX_SEMANTICS;
            ri->FileNameLength = (DWORD)(n * sizeof(wchar_t));
            wmemcpy(ri->FileName, target, n + 1);
            /* A program that has the target open without delete sharing (for a short time) blocks the rename. */
            for (int tries = 0; tries < 5 && !done; tries++) {
                done = SetFileInformationByHandle(h, FileRenameInfoEx, ri, size) != 0;
                DWORD err = done ? ERROR_SUCCESS : GetLastError();
                if (err != ERROR_SHARING_VIOLATION && err != ERROR_ACCESS_DENIED && err != ERROR_LOCK_VIOLATION) break;
                Sleep(20);
            }
            free(ri);
        }
        if (done) {
            CloseHandle(h);
            return PLAT_ERR_SUCCESS;
        }
    }
    /* The rename failed or the volume cannot do it: ReplaceFileW, as before. It fails, or it works in its way. */
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    if (ReplaceFileW(target, replacement, NULL, 0, NULL, NULL)) return PLAT_ERR_SUCCESS;
    DWORD err = GetLastError();
    /* ERROR_UNABLE_TO_MOVE_REPLACEMENT (without a backup name) and ERROR_UNABLE_TO_MOVE_REPLACEMENT_2: the target
     * went away, and the replacement still has its own name. Give the replacement the target's name, so that the
     * file is not lost. */
    if ((err == ERROR_UNABLE_TO_MOVE_REPLACEMENT || err == ERROR_UNABLE_TO_MOVE_REPLACEMENT_2) &&
        GetFileAttributesW(target) == INVALID_FILE_ATTRIBUTES &&
        MoveFileExW(replacement, target, MOVEFILE_WRITE_THROUGH))
        return PLAT_ERR_SUCCESS;
    SetLastError(err);
    return (PlatErr)err;
}

/* The path in the form for long paths ("\\?\..."), in a new buffer of PLAT_LONG_PATH_MAX characters. NULL and the last error on failure. */
static wchar_t *long_form(const wchar_t *path) {
    wchar_t *out = malloc(PLAT_LONG_PATH_MAX * sizeof *out);
    if (!out) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return NULL; }
    DWORD n = 0;
    if (!wcsncmp(path, L"\\\\?\\", 4)) {
        n = (DWORD)wcslen(path);
        if (n < PLAT_LONG_PATH_MAX) wmemcpy(out, path, n + 1);
    } else {
        n = GetFullPathNameW(path, PLAT_LONG_PATH_MAX - 8, out + 8, NULL);
        if (n && n < PLAT_LONG_PATH_MAX - 8) {
            bool unc = out[8] == L'\\' && out[9] == L'\\';
            const wchar_t *head = unc ? L"\\\\?\\UNC\\" : L"\\\\?\\";
            size_t h = wcslen(head), skip = unc ? 2 : 0;
            wmemmove(out + h, out + 8 + skip, n - skip + 1);
            wmemcpy(out, head, h);
        } else if (n) n = PLAT_LONG_PATH_MAX;
    }
    if (n && n < PLAT_LONG_PATH_MAX) return out;
    if (n) SetLastError(ERROR_FILENAME_EXCED_RANGE);
    free(out);
    return NULL;
}

PlatErr plat_make_dirs(const PlatChar *path) {
    PlatErr e = (PlatErr)SHCreateDirectoryExW(NULL, path, NULL);
    if (e != ERROR_FILENAME_EXCED_RANGE) return e;
    /* The Shell takes 247 characters at most, also in the long form. */
    wchar_t *p = long_form(path);
    if (!p) return (PlatErr)GetLastError();
    e = CreateDirectoryW(p, NULL) ? ERROR_SUCCESS : GetLastError();
    if (e == ERROR_PATH_NOT_FOUND) {
        for (wchar_t *s = p + 4; (s = wcschr(s, L'\\')) != NULL; s++) {
            *s = 0;
            CreateDirectoryW(p, NULL);   /* the last call tells if this worked */
            *s = L'\\';
        }
        e = CreateDirectoryW(p, NULL) ? ERROR_SUCCESS : GetLastError();
        if (e == ERROR_ALREADY_EXISTS && p[wcslen(p) - 1] == L'\\') e = ERROR_SUCCESS;   /* made by the loop */
    }
    free(p);
    return e;
}

static void delete_one(const wchar_t *p, DWORD attrs) {
    if (attrs & FILE_ATTRIBUTE_READONLY) SetFileAttributesW(p, attrs & ~FILE_ATTRIBUTE_READONLY);
    if (attrs & FILE_ATTRIBUTE_DIRECTORY) RemoveDirectoryW(p);
    else DeleteFileW(p);
}

/* p (n characters) has room for PLAT_LONG_PATH_MAX. A link or a junction goes, and what it points to stays. */
static void delete_tree(wchar_t *p, size_t n, int depth) {
    WIN32_FIND_DATAW fd;
    if (n + 3 > PLAT_LONG_PATH_MAX || depth > 1000) return;
    wmemcpy(p + n, L"\\*", 3);
    HANDLE h = FindFirstFileExW(p, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, 0);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            size_t k = wcslen(fd.cFileName);
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..") || n + k + 2 > PLAT_LONG_PATH_MAX) continue;
            wmemcpy(p + n + 1, fd.cFileName, k + 1);
            bool link = (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && IsReparseTagNameSurrogate(fd.dwReserved0);
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !link) delete_tree(p, n + 1 + k, depth + 1);
            delete_one(p, fd.dwFileAttributes);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    p[n] = 0;
}

/* Not SHFileOperationW: it does not take the long form of a path, and it needs almost a second. */
void plat_delete_tree_quiet(const PlatChar *path) {
    wchar_t *p = path && path[0] ? long_form(path) : NULL;
    if (!p) return;
    size_t n = wcslen(p);
    while (n > 4 && p[n - 1] == L'\\') p[--n] = 0;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(p, &fd);   /* also the tag of a link */
    if (h != INVALID_HANDLE_VALUE) {
        FindClose(h);
        bool link = (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && IsReparseTagNameSurrogate(fd.dwReserved0);
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !link) delete_tree(p, n, 0);
        delete_one(p, fd.dwFileAttributes);
    }
    free(p);
}

int plat_full_path(const PlatChar *path, PlatChar *out, int cap) {
    DWORD n = GetFullPathNameW(path, (DWORD)cap, out, NULL);
    if (!n || n >= (DWORD)cap) { if (cap > 0) out[0] = 0; return 0; }
    return (int)n;
}

int plat_current_dir(PlatChar *out, int cap) {
    DWORD n = GetCurrentDirectoryW((DWORD)cap, out);
    if (!n || n >= (DWORD)cap) { if (cap > 0) out[0] = 0; return 0; }
    return (int)n;
}

/* ---- folder listing ------------------------------------------------------------------------------------------ */

struct PlatDir {
    HANDLE h;
    bool have;                        /* fd holds an entry not yet returned (the first one) */
    WIN32_FIND_DATAW fd;
};

PlatDir *plat_dir_open(const PlatChar *path, uint32_t flags) {
    PlatDir *d = calloc(1, sizeof *d);
    wchar_t *pattern = malloc(sizeof(wchar_t) * PLAT_LONG_PATH_MAX);
    if (!d || !pattern) { free(d); free(pattern); SetLastError(ERROR_NOT_ENOUGH_MEMORY); return NULL; }
    if (flags & PLAT_DIR_PATTERN) {
        size_t n = wcslen(path);             /* not wcsncpy: it fills the whole buffer */
        if (n >= PLAT_LONG_PATH_MAX) n = PLAT_LONG_PATH_MAX - 1;
        wmemcpy(pattern, path, n);
        pattern[n] = 0;
    } else {
        size_t n = wcslen(path);
        if (n + 3 > PLAT_LONG_PATH_MAX) { free(d); free(pattern); SetLastError(ERROR_FILENAME_EXCED_RANGE); return NULL; }
        wmemcpy(pattern, path, n);
        if (n && path[n - 1] != L'\\') pattern[n++] = L'\\';
        pattern[n++] = L'*';
        pattern[n] = 0;
    }
    d->h = FindFirstFileExW(pattern, (flags & PLAT_DIR_SHORT_NAMES) ? FindExInfoStandard : FindExInfoBasic, &d->fd,
                            FindExSearchNameMatch, NULL, (flags & PLAT_DIR_LARGE_FETCH) ? FIND_FIRST_EX_LARGE_FETCH : 0);
    DWORD err = GetLastError();
    free(pattern);
    if (d->h == INVALID_HANDLE_VALUE) {
        /* An empty volume: its root has no "." item. A folder that is not there gives ERROR_PATH_NOT_FOUND. */
        if (err == ERROR_FILE_NOT_FOUND && !(flags & PLAT_DIR_PATTERN)) return d;
        free(d);
        SetLastError(err);
        return NULL;
    }
    d->have = true;
    return d;
}

bool plat_dir_next(PlatDir *d, PlatDirEntry *out) {
    if (!d) { SetLastError(ERROR_INVALID_HANDLE); return false; }
    if (d->h == INVALID_HANDLE_VALUE) { SetLastError(ERROR_NO_MORE_FILES); return false; }
    if (!d->have && !FindNextFileW(d->h, &d->fd)) return false;
    d->have = false;
    WIN32_FIND_DATAW *f = &d->fd;
    out->name = f->cFileName;
    out->short_name = f->cAlternateFileName;
    out->attrs = f->dwFileAttributes;
    out->reparse_tag = (f->dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ? f->dwReserved0 : 0;
    out->size = ((uint64_t)f->nFileSizeHigh << 32) | f->nFileSizeLow;
    out->created = win_ft(f->ftCreationTime);
    out->accessed = win_ft(f->ftLastAccessTime);
    out->written = win_ft(f->ftLastWriteTime);
    return true;
}

void plat_dir_close(PlatDir *d) {
    if (!d) return;
    if (d->h != INVALID_HANDLE_VALUE) FindClose(d->h);
    free(d);
}

/* ---- volumes ------------------------------------------------------------------------------------------------- */

PlatDriveType plat_drive_type(const PlatChar *root) {
    switch (GetDriveTypeW(root)) {
    case DRIVE_NO_ROOT_DIR: return PLAT_DRIVE_NONE;
    case DRIVE_REMOVABLE: return PLAT_DRIVE_REMOVABLE;
    case DRIVE_FIXED: return PLAT_DRIVE_FIXED;
    case DRIVE_REMOTE: return PLAT_DRIVE_REMOTE;
    case DRIVE_CDROM: return PLAT_DRIVE_CDROM;
    case DRIVE_RAMDISK: return PLAT_DRIVE_RAMDISK;
    default: return PLAT_DRIVE_UNKNOWN;
    }
}

bool plat_disk_space(const PlatChar *path, uint64_t *avail, uint64_t *total, uint64_t *free_bytes) {
    ULARGE_INTEGER a, t, f;
    if (!GetDiskFreeSpaceExW(path, &a, &t, &f)) return false;
    if (avail) *avail = a.QuadPart;
    if (total) *total = t.QuadPart;
    if (free_bytes) *free_bytes = f.QuadPart;
    return true;
}

bool plat_drive_root(const PlatChar *path, PlatChar *out, int cap) {
    if (cap < 4 || !path || !plat_has_root(path) || path[1] != L':') return false;
    out[0] = path[0]; out[1] = L':'; out[2] = L'\\'; out[3] = 0;
    return true;
}

int plat_drive_roots(PlatChar *out, int cap, int max) {
    uint32_t mask = plat_drive_mask();
    int n = 0;
    for (int i = 0; i < 26 && n < max && cap >= 4; i++) {
        if (!(mask & (1u << i))) continue;
        wchar_t *r = out + (size_t)n++ * (size_t)cap;
        r[0] = (wchar_t)(L'A' + i); r[1] = L':'; r[2] = L'\\'; r[3] = 0;
    }
    return n;
}

uint32_t plat_drive_mask(void) { return GetLogicalDrives(); }

bool plat_volume_root(const PlatChar *path, PlatChar *out, int cap) {
    if (cap <= 0) return false;
    if (!GetVolumePathNameW(path, out, (DWORD)cap)) { out[0] = 0; return false; }
    return true;
}

uint32_t plat_quiet_errors_begin(void) { return SetErrorMode(SEM_FAILCRITICALERRORS); }
void plat_quiet_all_errors(void) { SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX); }
void plat_quiet_errors_end(uint32_t earlier) { SetErrorMode(earlier); }
