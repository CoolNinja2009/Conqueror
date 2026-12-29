/* bin.c: puts items into the Recycle Bin with one rename each (PlatBin in plat_fileop.h).
 *
 * The shell engine visits each file below a folder before it moves the folder. The bin needs less: the item goes to
 * "<drive>\$Recycle.Bin\<SID>\$R<name>", and a small record "$I<name>" says where it was. The record of Windows 10 and later:
 *
 *   0   8 bytes   the version, 2
 *   8   8 bytes   the size (a folder: the sum of its files)
 *   16  8 bytes   the time of the delete (FILETIME)
 *   24  4 bytes   the length of the path with its NUL
 *   28            the path, UTF-16
 *
 * A bin that is different in any way stays with the shell engine: another file system, a policy, a folder that is a link or that
 * another user owns, a record of another version, or a bin without space. This code never deletes an older item to make space. */
#include "cloud.h"

#include <aclapi.h>
#include <bcrypt.h>
#include <sddl.h>
#include <shlobj.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../plat_fileop.h"
#include "../plat_safety.h"
#include "../../util.h"

enum { HEAD = 28, TELL_MAX = 64 };

struct PlatBin {
    HANDLE hold;                                                   /* nobody can replace the folder while this is open */
    wchar_t dir[MAX_PATH];                                         /* "C:\$Recycle.Bin\S-1-..." */
    uint64_t used, max;
    int put;
    wchar_t parent[MAX_PATH];                                      /* the folder of the last item */
};

/* The bytes in the bin after the last count. The time of the folder changes with each item that comes or goes. */
static struct { SRWLOCK lock; wchar_t dir[MAX_PATH]; uint64_t time, used; } Last = { .lock = SRWLOCK_INIT };

static bool reg_dword(HKEY root, const wchar_t *key, const wchar_t *name, DWORD *out) {
    DWORD n = sizeof *out;
    return !RegGetValueW(root, key, name, RRF_RT_REG_DWORD, NULL, out, &n);
}

/* The largest size of the bin. false: a policy, "delete at once", or not known. */
static bool bin_limit(const wchar_t *root, uint64_t *max) {
    static const wchar_t policy[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Policies\\Explorer";
    HKEY hive[] = { HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE };
    DWORD v;
    for (int i = 0; i < 2; i++)
        if ((reg_dword(hive[i], policy, L"NoRecycleFiles", &v) && v) || reg_dword(hive[i], policy, L"RecycleBinSize", &v)) return false;
    wchar_t volume[64], key[200];
    if (!GetVolumeNameForVolumeMountPointW(root, volume, 64)) return false;
    wchar_t *a = wcschr(volume, L'{'), *b = wcschr(volume, L'}');
    if (!a || !b) return false;
    b[1] = 0;
    swprintf(key, 200, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\BitBucket\\Volume\\%ls", a);
    if (reg_dword(HKEY_CURRENT_USER, key, L"NukeOnDelete", &v) && v) return false;
    if (!reg_dword(HKEY_CURRENT_USER, key, L"MaxCapacity", &v)) return false;
    *max = (uint64_t)v << 20;
    return true;
}

static bool user_sid(wchar_t *out, int cap, BYTE *sid, DWORD sid_cap) {
    HANDLE t;
    union { TOKEN_USER u; BYTE b[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE]; } x;
    DWORD n;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &t)) return false;
    bool ok = GetTokenInformation(t, TokenUser, &x, sizeof x, &n) && CopySid(sid_cap, sid, x.u.User.Sid);
    CloseHandle(t);
    wchar_t *s = NULL;
    if (!ok || !ConvertSidToStringSidW(sid, &s)) return false;
    ok = (int)wcslen(s) < cap;
    if (ok) wcscpy(out, s);
    LocalFree(s);
    return ok;
}

/* The open folder is a plain folder at its own place, and this user, an administrator or Windows owns it. */
static bool own_folder(HANDLE h, const wchar_t *dir, PSID user) {
    BY_HANDLE_FILE_INFORMATION f;
    wchar_t at[MAX_PATH + 8];
    if (!GetFileInformationByHandle(h, &f) || !(f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
        (f.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
    DWORD n = GetFinalPathNameByHandleW(h, at, MAX_PATH + 8, VOLUME_NAME_NONE);
    if (!n || n >= MAX_PATH + 8 || _wcsicmp(at, dir + 2)) return false;    /* 2: "C:" */
    PSID owner = NULL;
    PSECURITY_DESCRIPTOR d = NULL;
    if (GetSecurityInfo(h, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION, &owner, NULL, NULL, NULL, &d)) return false;
    bool ok = owner && (EqualSid(owner, user) || IsWellKnownSid(owner, WinLocalSystemSid) || IsWellKnownSid(owner, WinBuiltinAdministratorsSid));
    LocalFree(d);
    return ok;
}

static uint64_t folder_time(HANDLE h) {
    FILETIME t;
    return GetFileTime(h, NULL, NULL, &t) ? win_ft(t) : 0;
}

static bool read_head(const wchar_t *path, uint64_t *version, uint64_t *size) {
    HANDLE h = CreateFileW(path, GENERIC_READ, SHARE_ALL, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    BYTE b[HEAD];
    DWORD n = 0;
    bool ok = ReadFile(h, b, HEAD, &n, NULL) && n == HEAD;
    CloseHandle(h);
    if (ok) { memcpy(version, b, 8); memcpy(size, b + 8, 8); }
    return ok;
}

/* The sizes of files come from the listing. Only a folder needs its record. Windows does not show an item without a record, and
 * does not count it. */
static bool count_bin(const wchar_t *dir, uint64_t *used) {
    wchar_t at[MAX_PATH * 2];
    WIN32_FIND_DATAW f;
    int checked = 0;
    swprintf(at, MAX_PATH * 2, L"%ls\\$R*", dir);
    HANDLE h = FindFirstFileExW(at, FindExInfoBasic, &f, FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND;
    bool ok = true;
    do {
        bool folder = (f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        uint64_t version = 2, size = 0;
        if (folder || checked < 8) {
            swprintf(at, MAX_PATH * 2, L"%ls\\$I%ls", dir, f.cFileName + 2);
            if (read_head(at, &version, &size)) { ok = version == 2; checked++; }
            else folder = true;                                    /* no record: 0 bytes */
        }
        *used += folder ? size : (uint64_t)f.nFileSizeHigh << 32 | f.nFileSizeLow;
    } while (ok && FindNextFileW(h, &f));
    if (ok) ok = GetLastError() == ERROR_NO_MORE_FILES;
    FindClose(h);
    return ok;
}

PlatBin *plat_bin_open(const PlatChar *root) {
    wchar_t fs[16] = L"", sid[200];
    BYTE user[SECURITY_MAX_SID_SIZE];
    if (!root || wcslen(root) != 3 || root[1] != L':' || GetDriveTypeW(root) != DRIVE_FIXED) return NULL;
    if (!GetVolumeInformationW(root, NULL, 0, NULL, NULL, NULL, fs, 16) || _wcsicmp(fs, L"NTFS")) return NULL;
    PlatBin *b = calloc(1, sizeof *b);
    if (!b) return NULL;
    b->hold = INVALID_HANDLE_VALUE;
    bool ok = bin_limit(root, &b->max) && user_sid(sid, 200, user, sizeof user) &&
              _snwprintf(b->dir, MAX_PATH - 1, L"%ls$Recycle.Bin\\%ls", root, sid) > 0;
    if (ok) b->hold = CreateFileW(b->dir, FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES | READ_CONTROL, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                                  OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    ok = b->hold != INVALID_HANDLE_VALUE && own_folder(b->hold, b->dir, user);
    if (ok) {
        AcquireSRWLockExclusive(&Last.lock);
        uint64_t t = folder_time(b->hold);
        if (t && t == Last.time && !_wcsicmp(Last.dir, b->dir)) b->used = Last.used;
        else ok = count_bin(b->dir, &b->used);
        ReleaseSRWLockExclusive(&Last.lock);
    }
    if (!ok) { if (b->hold != INVALID_HANDLE_VALUE) CloseHandle(b->hold); free(b); return NULL; }
    return b;
}

bool plat_bin_fits(const PlatBin *b, uint64_t bytes) { return b->used <= b->max && bytes <= b->max - b->used; }

bool plat_bin_leaves(const PlatChar *dir, bool below) { return cloud_in_root(dir) || (below && cloud_below(dir)); }

/* A free name: "$R" and "$I", six characters, and the extension of the item. */
static HANDLE new_record(const PlatBin *b, const wchar_t *ext, wchar_t *info, wchar_t *item) {
    static const wchar_t set[] = L"0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";
    for (int tries = 0; tries < 16; tries++) {
        BYTE r[6];
        wchar_t id[7] = { 0 };
        if (BCryptGenRandom(NULL, r, sizeof r, BCRYPT_USE_SYSTEM_PREFERRED_RNG)) break;
        for (int i = 0; i < 6; i++) id[i] = set[r[i] % 36];
        if (_snwprintf(info, MAX_PATH - 1, L"%ls\\$I%ls%ls", b->dir, id, ext) < 0) break;
        info[MAX_PATH - 1] = 0;
        wcscpy(item, info);
        item[wcslen(b->dir) + 2] = L'R';
        HANDLE h = CreateFileW(info, GENERIC_WRITE | DELETE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h != INVALID_HANDLE_VALUE || GetLastError() != ERROR_FILE_EXISTS) return h;
    }
    return INVALID_HANDLE_VALUE;
}

uint32_t plat_bin_put(PlatBin *b, const PlatChar *path, uint64_t size, bool folder, PlatChar *now, int cap) {
    wchar_t info[MAX_PATH], item[MAX_PATH];
    size_t len = wcslen(path);
    const wchar_t *leaf = wcsrchr(path, L'\\'), *ext = leaf ? wcsrchr(leaf, L'.') : NULL;
    if (!leaf || len >= MAX_PATH || cap < MAX_PATH || path[1] != L':' || wcslen(b->dir) + 10 + (ext ? wcslen(ext) : 0) >= MAX_PATH)
        return ERROR_INVALID_PARAMETER;
    /* Windows removes a dot or a space at the end of these names too, and `now` must be the name on the disk. */
    wchar_t end[MAX_PATH] = L"";
    if (ext) wcscpy(end, ext);
    for (size_t n = wcslen(end); n && (end[n - 1] == L'.' || end[n - 1] == L' '); n--) end[n - 1] = 0;
    HANDLE h = new_record(b, end, info, item);
    if (h == INVALID_HANDLE_VALUE) return ERROR_WRITE_FAULT;
    BYTE rec[HEAD + MAX_PATH * sizeof(wchar_t)];
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    uint64_t version = 2, time = win_ft(ft);
    uint32_t chars = (uint32_t)len + 1;
    memcpy(rec, &version, 8);
    memcpy(rec + 8, &size, 8);
    memcpy(rec + 16, &time, 8);
    memcpy(rec + 24, &chars, 4);
    memcpy(rec + HEAD, path, chars * sizeof(wchar_t));
    DWORD want = HEAD + chars * (DWORD)sizeof(wchar_t), wrote = 0;
    bool ok = WriteFile(h, rec, want, &wrote, NULL) && wrote == want;
    CloseHandle(h);
    /* The item moves only when its record is there: a virus scanner can take a new file away. */
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (!ok || !GetFileAttributesExW(info, GetFileExInfoStandard, &a) || a.nFileSizeLow != want) { DeleteFileW(info); return ERROR_WRITE_FAULT; }
    wchar_t from[MAX_PATH + 8];
    path_for_api(from, MAX_PATH + 8, path);                        /* a dot or a space at the end stays */
    if (!MoveFileExW(from, item, 0)) {                             /* 0: it never replaces and never copies */
        DWORD e = GetLastError();
        DeleteFileW(info);
        return e ? e : ERROR_GEN_FAILURE;
    }
    wcscpy(now, item);
    b->used += size;
    if (++b->put <= TELL_MAX) SHChangeNotify(folder ? SHCNE_RMDIR : SHCNE_DELETE, SHCNF_PATHW, path, NULL);
    size_t dir = (size_t)(leaf - path);
    if (b->put > TELL_MAX && (wcslen(b->parent) != dir || wcsncmp(b->parent, path, dir))) {
        wmemcpy(b->parent, path, dir);
        b->parent[dir] = 0;
        SHChangeNotify(SHCNE_UPDATEDIR, SHCNF_PATHW, b->parent, NULL);
    }
    return 0;
}

void plat_bin_close(PlatBin *b) {
    if (!b) return;
    AcquireSRWLockExclusive(&Last.lock);
    wcscpy(Last.dir, b->dir);
    Last.used = b->used;
    Last.time = folder_time(b->hold);
    ReleaseSRWLockExclusive(&Last.lock);
    CloseHandle(b->hold);
    if (b->put) {
        if (b->parent[0]) SHChangeNotify(SHCNE_UPDATEDIR, SHCNF_PATHW, b->parent, NULL);
        SHChangeNotify(SHCNE_UPDATEDIR, SHCNF_PATHW, b->dir, NULL);
        plat_recycle_changed();
    }
    free(b);
}

/* ---- a move with one rename ------------------------------------------------------------------------------------ */

/* The next entry of the list that goes to the items of the folder. *i goes on. */
static const ACE_HEADER *handed_down(PACL acl, DWORD *i) {
    void *a;
    while (acl && *i < acl->AceCount && GetAce(acl, (*i)++, &a))
        if (((ACE_HEADER *)a)->AceFlags & (OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE)) return a;
    return NULL;
}

static bool same_list(PACL a, PACL b) {
    if (!a != !b) return false;                                    /* no list: all users have all rights */
    for (DWORD i = 0, k = 0;;) {
        const ACE_HEADER *x = handed_down(a, &i), *y = handed_down(b, &k);
        if (!x || !y) return x == y;
        /* An entry that the folder has from its own parent is the same for the items. */
        if (x->AceType != y->AceType || x->AceSize != y->AceSize || ((x->AceFlags ^ y->AceFlags) & ~INHERITED_ACE) ||
            memcmp(x + 1, y + 1, x->AceSize - sizeof *x)) return false;
    }
}

bool plat_move_same_access(const PlatChar *from_dir, const PlatChar *to_dir) {
    enum { CAP = 32768 };
    const PlatChar *dir[2] = { from_dir, to_dir };
    PACL list[2] = { 0 }, label[2] = { 0 };
    PSECURITY_DESCRIPTOR d[2] = { 0 };
    wchar_t *api = malloc(CAP * sizeof *api);
    bool ok = api != NULL;
    for (int i = 0; ok && i < 2; i++) {
        path_for_api(api, CAP, dir[i]);
        ok = !GetNamedSecurityInfoW(api, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION | LABEL_SECURITY_INFORMATION, NULL, NULL, &list[i], &label[i], &d[i]);
    }
    free(api);
    ok = ok && same_list(list[0], list[1]) && same_list(label[0], label[1]);
    for (int i = 0; i < 2; i++) if (d[i]) LocalFree(d[i]);
    return ok;
}

void plat_move_tell(const PlatChar *from, const PlatChar *to, bool folder) {
    SHChangeNotify(folder ? SHCNE_RENAMEFOLDER : SHCNE_RENAMEITEM, SHCNF_PATHW, from, to);
}
