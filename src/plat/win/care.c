/* care.c: what Windows tells about a disk, its weekly optimization and the space that it keeps, without rights (plat_care.h). */
#define COBJMACROS
#include "win.h"

#include <winioctl.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <taskschd.h>

#include <stdio.h>
#include <string.h>

#include "../plat_care.h"
#include "../plat_sync.h"

int plat_disk_seek(int number) {
    wchar_t path[64];
    swprintf(path, 64, L"\\\\.\\PhysicalDrive%d", number);
    HANDLE h = CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);    /* 0: no rights needed */
    if (h == INVALID_HANDLE_VALUE) return -1;
    STORAGE_PROPERTY_QUERY q = { StorageDeviceSeekPenaltyProperty, PropertyStandardQuery, { 0 } };
    DEVICE_SEEK_PENALTY_DESCRIPTOR d = { 0 };
    DWORD got = 0;
    bool ok = DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof q, &d, sizeof d, &got, NULL) && got >= sizeof d;
    CloseHandle(h);
    return ok ? d.IncursSeekPenalty != 0 : -1;
}

/* ---- the weekly optimization --------------------------------------------------------------------------------------------- */

static int task_on(void) {                  /* \Microsoft\Windows\Defrag\ScheduledDefrag. -1: it can't be read */
    bool com = plat_thread_os_begin(PLAT_APARTMENT_MULTI);
    int on = -1;
    ITaskService *s = NULL;
    ITaskFolder *f = NULL;
    IRegisteredTask *t = NULL;
    VARIANT none;
    VariantInit(&none);
    BSTR folder = SysAllocString(L"\\Microsoft\\Windows\\Defrag"), name = SysAllocString(L"ScheduledDefrag");
    if (folder && name && SUCCEEDED(CoCreateInstance(&CLSID_TaskScheduler, NULL, CLSCTX_INPROC_SERVER, &IID_ITaskService, (void **)&s)) &&
        SUCCEEDED(ITaskService_Connect(s, none, none, none, none)) && SUCCEEDED(ITaskService_GetFolder(s, folder, &f)) &&
        SUCCEEDED(ITaskFolder_GetTask(f, name, &t))) {
        VARIANT_BOOL b;
        if (SUCCEEDED(IRegisteredTask_get_Enabled(t, &b))) on = b != VARIANT_FALSE;
    }
    if (t) IRegisteredTask_Release(t);
    if (f) ITaskFolder_Release(f);
    if (s) ITaskService_Release(s);
    SysFreeString(folder);
    SysFreeString(name);
    if (com) plat_thread_os_end();
    return on;
}

static bool number_at(HKEY k, const wchar_t *name, DWORD *out) {
    DWORD size = sizeof *out;
    return RegGetValueW(k, NULL, name, RRF_RT_REG_DWORD, NULL, out, &size) == ERROR_SUCCESS;
}

/* "Choose drives" of Optimize Drives. Without values of its own, Windows takes all drives. -1: it has values that are not understood. */
static int drive_chosen(const char *mount) {
    HKEY k;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Dfrg\\TaskSettings", 0, KEY_QUERY_VALUE | KEY_WOW64_64KEY, &k) != ERROR_SUCCESS) return 1;
    wchar_t list[8192] = L"", root[8], guid[64] = L"";
    DWORD size = sizeof list - 4, exclude = 0, all = 1;
    bool has_list = RegGetValueW(k, NULL, L"volumes", RRF_RT_REG_SZ | RRF_RT_REG_MULTI_SZ, NULL, list, &size) == ERROR_SUCCESS;
    bool has_exclude = number_at(k, L"fExclude", &exclude), has_all = number_at(k, L"fAllVolumes", &all);
    RegCloseKey(k);
    if (!has_list && !has_exclude && (!has_all || all)) return 1;
    swprintf(root, 8, L"%c:\\", mount[0]);
    if (!has_list || !has_exclude || !GetVolumeNameForVolumeMountPointW(root, guid, 64)) return -1;
    const wchar_t *brace = wcschr(guid, L'{');
    if (!brace) return -1;
    wchar_t id[40] = L"";
    wcsncpy(id, brace, 38);
    bool found = false;
    for (const wchar_t *p = list; *p; p += wcslen(p) + 1) found = found || StrStrIW(p, id) != NULL;
    return exclude ? !found : found;
}

PlatWeekly plat_weekly_optimize(const char *mount) {
    int task = task_on();
    if (task < 0) return PLAT_WEEKLY_UNKNOWN;
    if (!task) return PLAT_WEEKLY_OFF;
    if (!mount || !mount[0] || mount[1] != ':') return PLAT_WEEKLY_ON;
    int drive = drive_chosen(mount);
    return drive < 0 ? PLAT_WEEKLY_UNKNOWN : drive ? PLAT_WEEKLY_ON : PLAT_WEEKLY_NOT_THIS_DRIVE;
}

/* ---- the space that Windows keeps ---------------------------------------------------------------------------------------- */

static uint64_t file_size(wchar_t letter, const wchar_t *name) {      /* also for a file that the system holds */
    wchar_t path[64];
    swprintf(path, 64, L"%c:\\%ls", letter, name);
    WIN32_FIND_DATAW d;
    HANDLE h = FindFirstFileW(path, &d);
    if (h == INVALID_HANDLE_VALUE) return 0;
    FindClose(h);
    return (uint64_t)d.nFileSizeHigh << 32 | d.nFileSizeLow;
}

void plat_kept_space(PlatKept *out) {
    wchar_t win[MAX_PATH] = L"C:\\";
    GetWindowsDirectoryW(win, MAX_PATH);
    out->hibernation = file_size(win[0], L"hiberfil.sys");
    out->page = file_size(win[0], L"pagefile.sys");
    out->swap = file_size(win[0], L"swapfile.sys");
    DWORD on = 0, size = sizeof on;
    out->hibernate_on = RegGetValueW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Power", L"HibernateEnabled", RRF_RT_REG_DWORD, NULL, &on, &size) == ERROR_SUCCESS
                        ? on != 0 : -1;
}

/* powrprof.dll loads only here. minutes < 0: only the read. */
static int disks_sleep(int minutes) {
    static const GUID group = { 0x0012ee47, 0x9041, 0x4b5d, { 0x9b, 0x77, 0x53, 0x5f, 0xba, 0x8b, 0x14, 0x42 } }, timeout = { 0x6738e2c4, 0xe8a5, 0x4a42, { 0xb1, 0x6a, 0xe0, 0x40, 0xe7, 0x69, 0x75, 0x6e } };
    typedef DWORD (WINAPI *Active)(HKEY, GUID **);
    typedef DWORD (WINAPI *Use)(HKEY, const GUID *);
    typedef DWORD (WINAPI *Read)(HKEY, const GUID *, const GUID *, const GUID *, DWORD *);
    typedef DWORD (WINAPI *Write)(HKEY, const GUID *, const GUID *, const GUID *, DWORD);
    HMODULE m = LoadLibraryExW(L"powrprof.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    Active active = m ? (Active)(void (*)(void))GetProcAddress(m, "PowerGetActiveScheme") : NULL;
    Use use = m ? (Use)(void (*)(void))GetProcAddress(m, "PowerSetActiveScheme") : NULL;
    Read read = m ? (Read)(void (*)(void))GetProcAddress(m, "PowerReadACValueIndex") : NULL;
    Write ac = m ? (Write)(void (*)(void))GetProcAddress(m, "PowerWriteACValueIndex") : NULL;
    Write dc = m ? (Write)(void (*)(void))GetProcAddress(m, "PowerWriteDCValueIndex") : NULL;
    GUID *plan = NULL;
    DWORD v = 0;
    int out = -1;
    if (active && use && read && ac && dc && !active(NULL, &plan) && plan) {
        if (minutes < 0) { if (!read(NULL, plan, &group, &timeout, &v)) out = (int)((v + 59) / 60); }
        else if (!ac(NULL, plan, &group, &timeout, (DWORD)minutes * 60) && !dc(NULL, plan, &group, &timeout, (DWORD)minutes * 60) && !use(NULL, plan)) out = minutes;
    }
    LocalFree(plan);
    if (m) FreeLibrary(m);
    return out;
}
int plat_disks_sleep(void) { return disks_sleep(-1); }
bool plat_disks_sleep_set(int minutes) { return minutes >= 0 && minutes <= 24 * 60 && disks_sleep(minutes) == minutes; }

bool plat_care_page(PlatCarePage page) {
    static const wchar_t *const names[] = { L"dfrgui.exe", L"SystemPropertiesProtection.exe", L"SystemPropertiesPerformance.exe" };
    wchar_t path[MAX_PATH + 40];
    UINT n = GetSystemDirectoryW(path, MAX_PATH);
    if (!n || n >= MAX_PATH || (unsigned)page > PLAT_PAGE_PERFORMANCE) return false;
    wcscat(path, L"\\");
    wcscat(path, names[page]);
    return (INT_PTR)ShellExecuteW(NULL, NULL, path, NULL, NULL, SW_SHOWNORMAL) > 32;
}
