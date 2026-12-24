/* copy.c: the calls of the fast copy engine (plat_copy.h). */
#include "win.h"
#include <winioctl.h>
#include <shlobj.h>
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

typedef struct Run { PlatCopyStep step; void *user; uint64_t told; } Run;

static COPYFILE2_MESSAGE_ACTION CALLBACK on_message(const COPYFILE2_MESSAGE *m, PVOID user) {
    Run *r = user;
    if (m->Type != COPYFILE2_CALLBACK_CHUNK_FINISHED) return COPYFILE2_PROGRESS_CONTINUE;
    uint64_t all = m->Info.ChunkFinished.uliTotalBytesTransferred.QuadPart, more = all > r->told ? all - r->told : 0;
    r->told += more;
    return r->step(r->user, more) ? COPYFILE2_PROGRESS_CONTINUE : COPYFILE2_PROGRESS_CANCEL;   /* CANCEL removes the partial file */
}

uint32_t plat_copy_file(const PlatChar *from, const PlatChar *to, PlatCopyStep step, void *user) {
    Run r = { step, user, 0 };
    COPYFILE2_EXTENDED_PARAMETERS p = { .dwSize = sizeof p, .dwCopyFlags = COPY_FILE_FAIL_IF_EXISTS,
                                        .pProgressRoutine = step ? on_message : NULL, .pvCallbackContext = &r };
    HRESULT hr = CopyFile2(from, to, &p);
    if (SUCCEEDED(hr)) return 0;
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
