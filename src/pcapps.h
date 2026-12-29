/* pcapps.h: the installed apps, the startup apps and the disk files of WSL and Docker, for the pages of the Clean screen
 * (docs/plans/m16-clean-screen.md, "The other pages"). The model here has no Windows call. The reads and the two changes (the start of the own
 * uninstaller of an app, and the switch of a startup app) are in plat/plat_pcapps.h. All strings are UTF-8. */
#ifndef CONQUEROR_PCAPPS_H
#define CONQUEROR_PCAPPS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <wchar.h>

/* ---- installed apps ---- */

typedef struct PcApp {
    char *id;                              /* the place of the entry: "user:<key>", "pc:<key>" or "pc32:<key>" */
    char *name, *version, *publisher, *folder, *uninstall;   /* "" when the entry has none */
    char *program;                         /* the path of its program (DisplayIcon), or "" */
    uint64_t size;                         /* bytes, 0: not known */
    int64_t installed, last_used;          /* seconds since 1970, 0: not known */
    bool msi;                              /* Windows Installer */
    bool system;                           /* for all users */
} PcApp;
void pc_apps_free(PcApp *a, int n);
typedef enum PcSort { PC_BY_SIZE = 0, PC_BY_NAME, PC_BY_USED } PcSort;   /* the largest first; A to Z; the longest time not used first, not known last */
#define PC_SORTS 3
void pc_apps_sort(PcApp *a, int n, PcSort by);
bool pc_app_matches(const PcApp *a, const char *text);   /* a part of the name or the publisher, no case; "": all */

/* The program and the arguments of an uninstall command. A path with spaces and without quotes is read as Windows does it: the shortest part that is a
 * file. A Windows Installer entry gives `msiexec.exe /x {product}` (its command often opens the repair in place of the uninstall). key: the name of
 * the entry. False when the command names no file. */
bool pc_uninstall_split(const char *cmd, bool msi, const char *key, bool (*is_file)(const char *path, void *user), void *user,
                        char *exe, size_t exe_cap, char *args, size_t args_cap);
/* The folder of an app is good for a measurement: at least two folders below a drive, and not the folder of Windows. */
bool pc_folder_ok(const char *folder, const char *windows);

/* One value of the key UserAssist of Explorer: its name is a path in ROT13, and bytes 60 to 67 have the time of the last start. False when it has no
 * time. path keeps a known folder as "{GUID}\...". */
bool pc_used_parse(const wchar_t *name, const uint8_t *data, size_t n, wchar_t *path, size_t cap, int64_t *when);
/* The entry was started from this path: it is the program of the app, or a file in its folder. */
bool pc_app_owns(const PcApp *a, const char *path);

/* ---- startup apps ---- */

typedef enum PcStartKind { PC_START_USER = 0, PC_START_PC, PC_START_PC32, PC_START_FOLDER, PC_START_FOLDER_ALL } PcStartKind;
typedef struct PcStart {
    PcStartKind kind;
    char *key;                             /* the name of the registry value or of the file */
    char *name;                            /* what the page shows */
    char *command;
    bool on;
    bool mine;                             /* only for this user: Conqueror can change it with no administrator */
} PcStart;
void pc_starts_free(PcStart *s, int n);
void pc_starts_sort(PcStart *s, int n);    /* A to Z */
const char *pc_start_place(PcStartKind k);
/* The value that Task Manager keeps for the switch: 12 bytes. Bit 0 of the first byte means off, and then a file time tells when. No value: on. */
bool pc_start_on(const uint8_t *data, size_t n);
void pc_start_bytes(bool on, uint64_t now, uint8_t out[12]);

/* ---- the disk files of WSL and Docker ---- */

typedef struct PcDisk {
    bool docker;
    char *name;                            /* the distribution, or "Docker Desktop" */
    char *path;
    uint64_t bytes;                        /* the space that the file takes */
} PcDisk;
void pc_disks_free(PcDisk *d, int n);
const char *pc_disk_help(bool docker);
const char *pc_disk_url(bool docker);      /* the instructions of the maker */

#endif
