/* copy.c: the calls of the fast copy engine (plat_copy.h). */
#include "win.h"
#include <winioctl.h>
#include <shlobj.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "../plat_copy.h"

bool plat_copy_available(void) { return true; }

int plat_copy_seeks(const PlatChar *root) {
    wchar_t volume[64];                                            /* "\\?\Volume{...}\", also for a volume in a folder */
    if (!root || !GetVolumeNameForVolumeMountPointW(root, volume, 64)) return -1;
    size_t n = wcslen(volume);
    if (n && volume[n - 1] == L'\\') volume[n - 1] = 0;            /* with the last \ it is the root folder, not the volume */
    /* access 0 is sufficient for this question, and it needs no administrator */
    HANDLE h = CreateFileW(volume, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return -1;
    STORAGE_PROPERTY_QUERY q = { StorageDeviceSeekPenaltyProperty, PropertyStandardQuery, { 0 } };
    DEVICE_SEEK_PENALTY_DESCRIPTOR d = { 0 };
    DWORD got = 0;
    bool ok = DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof q, &d, sizeof d, &got, NULL) && got >= sizeof d;
    CloseHandle(h);
    return ok ? d.IncursSeekPenalty != 0 : -1;
}

bool plat_copy_target_ok(const PlatChar *root) {
    wchar_t fs[32] = L"";
    if (!root || !root[0] || !GetVolumeInformationW(root, NULL, 0, NULL, NULL, NULL, fs, 32)) return false;
    return !_wcsicmp(fs, L"NTFS") || !_wcsicmp(fs, L"ReFS");
}

typedef struct Run { PlatCopyStep step; void *user; uint64_t told; bool guarded, stopped; } Run;

/* on: Windows removes the file when its last handle closes. Thus a copy that ends with its process leaves no part of a file with
 * the name and the size of a complete one. The mark is not on the disk, so a power loss can still leave a part. */
static bool go_with_handle(HANDLE h, bool on) {
    FILE_DISPOSITION_INFO_EX d = { on ? FILE_DISPOSITION_FLAG_DELETE | FILE_DISPOSITION_FLAG_IGNORE_READONLY_ATTRIBUTE : FILE_DISPOSITION_FLAG_DO_NOT_DELETE };
    return SetFileInformationByHandle(h, FileDispositionInfoEx, &d, sizeof d) != 0;
}

static COPYFILE2_MESSAGE_ACTION CALLBACK on_message(const COPYFILE2_MESSAGE *m, PVOID user) {
    Run *r = user;
    if (m->Type == COPYFILE2_CALLBACK_STREAM_STARTED && m->Info.StreamStarted.dwStreamNumber == 1)
        r->guarded = go_with_handle(m->Info.StreamStarted.hDestinationFile, true);
    /* This message also comes after a stop and after an error: then the mark stays, and the part goes. For a complete file, the mark
     * goes before the named streams, because Windows can't add one to a file that goes. */
    else if (m->Type == COPYFILE2_CALLBACK_STREAM_FINISHED && m->Info.StreamFinished.dwStreamNumber == 1 && r->guarded && !r->stopped &&
             m->Info.StreamFinished.uliStreamBytesTransferred.QuadPart >= m->Info.StreamFinished.uliStreamSize.QuadPart)
        r->guarded = !go_with_handle(m->Info.StreamFinished.hDestinationFile, false);
    if (m->Type != COPYFILE2_CALLBACK_CHUNK_FINISHED) return COPYFILE2_PROGRESS_CONTINUE;
    uint64_t all = m->Info.ChunkFinished.uliTotalBytesTransferred.QuadPart, more = all > r->told ? all - r->told : 0;
    r->told += more;
    r->stopped = r->step && !r->step(r->user, more);
    return !r->stopped ? COPYFILE2_PROGRESS_CONTINUE : COPYFILE2_PROGRESS_CANCEL;   /* CANCEL removes the partial file */
}

uint32_t plat_copy_file(const PlatChar *from, const PlatChar *to, PlatCopyStep step, void *user) {
    Run r = { step, user, 0 };
    COPYFILE2_EXTENDED_PARAMETERS p = { .dwSize = sizeof p, .dwCopyFlags = COPY_FILE_FAIL_IF_EXISTS,
                                        .pProgressRoutine = on_message, .pvCallbackContext = &r };
    HRESULT hr = CopyFile2(from, to, &p);
    if (SUCCEEDED(hr)) return r.guarded ? ERROR_WRITE_FAULT : 0;       /* the mark stayed, so the file is gone: no false "complete" */
    uint32_t e = HRESULT_FACILITY(hr) == FACILITY_WIN32 ? HRESULT_CODE(hr) : (uint32_t)hr;
    return e == ERROR_REQUEST_ABORTED ? PLAT_ERR_CANCELLED : e == ERROR_ALREADY_EXISTS ? PLAT_ERR_FILE_EXISTS : e;
}

uint32_t plat_copy_folder(const PlatChar *to, uint32_t attrs) {
    if (!CreateDirectoryW(to, NULL)) return GetLastError();
    attrs &= FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_READONLY;
    if (attrs) SetFileAttributesW(to, attrs);                      /* the folder is also good without its marks */
    return 0;
}

void plat_copy_tell(const PlatChar *made, bool folder) {
    if (!wcsncmp(made, L"\\\\?\\", 4) && made[4] && made[5] == L':') made += 4;   /* the shell takes the plain form */
    SHChangeNotify(folder ? SHCNE_MKDIR : SHCNE_CREATE, SHCNF_PATHW, made, NULL);
}

/* ---- notes of the files in work (plat_copy.h) ---------------------------------------------------------------------- */

#define NOTES_MAGIC 0x31434E43u                                    /* "CNC1" */
#define NOTE_PATH 1200                                             /* a longer path gets no note */

typedef struct Note { volatile LONG on; FILETIME at; wchar_t from[NOTE_PATH], to[NOTE_PATH]; } Note;
typedef struct NoteFile { DWORD magic; Note lane[PLAT_COPY_LANES]; } NoteFile;
/* The view keeps what is in it when the process ends, and a write to it costs no call. */
struct PlatCopyNotes { HANDLE file, map; NoteFile *v; };

PlatCopyNotes *plat_copy_notes_open(const PlatChar *dir) {
    static volatile LONG runs;
    wchar_t path[MAX_PATH * 2];
    PlatCopyNotes *n = calloc(1, sizeof *n);
    if (!n) return NULL;
    if (_snwprintf(path, MAX_PATH * 2 - 1, L"%ls\\copy-%lu-%ld.notes", dir, GetCurrentProcessId(), InterlockedIncrement(&runs)) < 0) { free(n); return NULL; }
    path[MAX_PATH * 2 - 1] = 0;
    /* no share: plat_copy_notes_clean can't open it before this process ends */
    n->file = CreateFileW(path, GENERIC_READ | GENERIC_WRITE | DELETE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (n->file == INVALID_HANDLE_VALUE) { free(n); return NULL; }
    n->map = CreateFileMappingW(n->file, NULL, PAGE_READWRITE, 0, sizeof(NoteFile), NULL);
    n->v = n->map ? MapViewOfFile(n->map, FILE_MAP_WRITE, 0, 0, sizeof(NoteFile)) : NULL;
    if (!n->v) { plat_copy_notes_close(n); return NULL; }
    n->v->magic = NOTES_MAGIC;
    return n;
}

void plat_copy_note(PlatCopyNotes *n, int lane, const PlatChar *from, const PlatChar *to) {
    if (!n || lane < 0 || lane >= PLAT_COPY_LANES) return;
    Note *e = &n->v->lane[lane];
    InterlockedExchange(&e->on, 0);
    if (!to || wcslen(from) >= NOTE_PATH || wcslen(to) >= NOTE_PATH) return;
    wcscpy(e->from, from);
    wcscpy(e->to, to);
    GetSystemTimeAsFileTime(&e->at);
    InterlockedExchange(&e->on, 1);
}

static void remove_by_handle(HANDLE h) {
    FILE_DISPOSITION_INFO d = { TRUE };
    SetFileInformationByHandle(h, FileDispositionInfo, &d, sizeof d);
}

void plat_copy_notes_close(PlatCopyNotes *n) {
    if (!n) return;
    if (n->v) UnmapViewOfFile(n->v);
    if (n->map) CloseHandle(n->map);                               /* a file with a view can't go */
    remove_by_handle(n->file);
    CloseHandle(n->file);
    free(n);
}

/* No byte except zeros in the target, and the source has more or different bytes. An error gives false. */
static bool blank_part(HANDLE to, HANDLE from, uint64_t to_size, uint64_t from_size) {
    enum { STEP = 1 << 16 };
    if (to_size > from_size || !from_size) return false;
    if (!to_size) return true;
    char *a = malloc(2 * STEP), *b = a ? a + STEP : NULL;
    bool blank = a != NULL, differs = to_size < from_size;
    for (uint64_t at = 0; blank && at < to_size; ) {
        DWORD want = to_size - at < STEP ? (DWORD)(to_size - at) : STEP, x = 0, y = 0;
        if (!ReadFile(to, a, want, &x, NULL) || x != want) { blank = false; break; }
        for (DWORD i = 0; blank && i < want; i++) blank = !a[i];
        if (blank && !differs) {                                   /* the source is only necessary until its first other byte */
            if (!ReadFile(from, b, want, &y, NULL) || y != want) { blank = false; break; }
            differs = memcmp(a, b, want) != 0;
        }
        at += want;
    }
    free(a);
    return blank && differs;
}

static bool remove_blank(const Note *e) {
    const DWORD flags = FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN;
    bool gone = false;
    HANDLE from = CreateFileW(e->from, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, flags, NULL);
    if (from == INVALID_HANDLE_VALUE) return false;
    HANDLE to = CreateFileW(e->to, GENERIC_READ | DELETE, 0, NULL, OPEN_EXISTING, flags, NULL);     /* no share: no program uses it */
    BY_HANDLE_FILE_INFORMATION s, t;
    if (to != INVALID_HANDLE_VALUE && GetFileInformationByHandle(from, &s) && GetFileInformationByHandle(to, &t) &&
        !((s.dwFileAttributes | t.dwFileAttributes) & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) && t.nNumberOfLinks == 1 &&
        CompareFileTime(&t.ftCreationTime, &e->at) >= 0 &&         /* an older file is not from this copy */
        blank_part(to, from, (uint64_t)t.nFileSizeHigh << 32 | t.nFileSizeLow, (uint64_t)s.nFileSizeHigh << 32 | s.nFileSizeLow)) {
        remove_by_handle(to);
        gone = true;
    }
    if (to != INVALID_HANDLE_VALUE) CloseHandle(to);
    CloseHandle(from);
    return gone;
}

int plat_copy_notes_clean(const PlatChar *dir) {
    wchar_t path[MAX_PATH * 2];
    WIN32_FIND_DATAW f;
    int gone = 0;
    if (_snwprintf(path, MAX_PATH * 2 - 1, L"%ls\\copy-*.notes", dir) < 0) return 0;
    path[MAX_PATH * 2 - 1] = 0;
    HANDLE find = FindFirstFileW(path, &f);
    if (find == INVALID_HANDLE_VALUE) return 0;
    NoteFile *v = malloc(sizeof *v);
    do {
        if (!v || _snwprintf(path, MAX_PATH * 2 - 1, L"%ls\\%ls", dir, f.cFileName) < 0) continue;
        HANDLE h = CreateFileW(path, GENERIC_READ | DELETE, 0, NULL, OPEN_EXISTING, 0, NULL);       /* fails while its process lives */
        if (h == INVALID_HANDLE_VALUE) continue;
        DWORD got = 0;
        if (ReadFile(h, v, sizeof *v, &got, NULL) && got == sizeof *v && v->magic == NOTES_MAGIC)
            for (int i = 0; i < PLAT_COPY_LANES; i++) {
                Note *e = &v->lane[i];
                e->from[NOTE_PATH - 1] = e->to[NOTE_PATH - 1] = 0;
                if (e->on == 1 && remove_blank(e)) gone++;
            }
        remove_by_handle(h);
        CloseHandle(h);
    } while (FindNextFileW(find, &f));
    FindClose(find);
    free(v);
    return gone;
}
