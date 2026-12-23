/* ui_disks_saved.c: a copy of the partition table before each change of it (feature 229). The disk reader gives the table as a file that
 * the disk writer can put back: "Partition table" on the page Tools, Restore. The read starts when the user sees the plan, and the file
 * is written when the change starts. The files are in the folder "tables" of the state folder, with the date first in their names. The
 * newest KEEP files stay. A copy that fails does not stop a change; the log of the job tells it. */
#include "ui_disks_int.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "db.h"
#include "json.h"
#include "plat/plat_file.h"
#include "plat/plat_time.h"

enum { KEEP = 60, AT_ONCE = 9 };

static struct { DiskRead *read; DiskInfo *disk; char *table; double at; } W[AT_ONCE];

bool dk_tables_folder(wchar_t *out, int cap) {
    wchar_t dir[ADDR_MAX];
    db_state_dir(dir, ADDR_MAX);
    int n = dir[0] ? swprintf(out, (size_t)cap, L"%ls%lctables", dir, (wint_t)PLAT_SEPC) : -1;
    return n > 0 && n < cap;
}

/* Only the oldest of our own names: "20261224-013355 Model.json". */
static void prune(const wchar_t *dir) {
    for (int guard = 0; guard < 20; guard++) {
        wchar_t old[300] = L"", path[ADDR_MAX];
        int n = 0;
        PlatDir *d = plat_dir_open(dir, 0);
        PlatDirEntry e;
        while (d && plat_dir_next(d, &e)) {
            size_t len = wcslen(e.name);
            if ((e.attrs & PLAT_ATTR_DIRECTORY) || len < 21 || len >= countof(old) || e.name[8] != L'-' || e.name[15] != L' ' || wcscmp(e.name + len - 5, L".json")) continue;
            n++;
            if (!old[0] || wcscmp(e.name, old) < 0) wcscpy(old, e.name);
        }
        if (d) plat_dir_close(d);
        if (n <= KEEP) return;
        if (swprintf(path, ADDR_MAX, L"%ls%lc%ls", dir, (wint_t)PLAT_SEPC, old) < 0 || !plat_delete_file(path)) return;
    }
}

static void write_one(const DiskInfo *d, const char *table, char *line, size_t cap) {
    char title[200], name[300];
    wchar_t dir[ADDR_MAX], path[ADDR_MAX], w[300];
    PlatDate t;
    disk_title(d, title, sizeof title);
    plat_date_now(&t);
    snprintf(name, sizeof name, "%04d%02d%02d-%02d%02d%02d %.100s %.40s.json", t.year, t.month, t.day, t.hour, t.minute, t.second, title, d->serial);
    for (char *c = name; *c; c++) if ((unsigned char)*c < 0x20 || strchr("\\/:*?\"<>|", *c)) *c = '_';
    bool ok = false;
    if (table && dk_tables_folder(dir, ADDR_MAX) && w_from_u8(w, countof(w), name, -1) > 0 && swprintf(path, ADDR_MAX, L"%ls%lc%ls", dir, (wint_t)PLAT_SEPC, w) > 0) {
        plat_make_dirs(dir);
        PlatFile *f = plat_file_open(path, PLAT_OPEN_WRITE | PLAT_SHARE_READ | PLAT_CREATE_ALWAYS);
        ok = f && plat_file_write_all(f, table, strlen(table)) && plat_file_flush(f);
        if (f) plat_file_close(f);
        if (f && !ok) plat_delete_file(path);
        if (ok) prune(dir);
    }
    snprintf(line, cap, ok ? "Saved the partition table as %s" : "Couldn't save the partition table of %s", ok ? name : title);
}

void dk_table_forget(void) {
    for (int i = 0; i < AT_ONCE; i++) {
        disk_read_free(W[i].read);
        disk_info_free(W[i].disk);
        free(W[i].table);
        memset(&W[i], 0, sizeof W[i]);
    }
}

void dk_table_read(const DiskInfo *d) {
    if (!d || (d->style != DISK_GPT && d->style != DISK_MBR) || dk_sample() || !dk_rights()) return;
    for (int i = 0; i < AT_ONCE; i++) if (!W[i].disk) {
        if ((W[i].disk = disk_info_copy(d)) == NULL) return;
        W[i].read = dk_read("table", W[i].disk, NULL, NULL, true);
        W[i].at = bare_time();
        return;
    }
}

bool dk_table_waits(void) {
    bool waits = false;
    for (int i = 0; i < AT_ONCE; i++) {
        if (!W[i].read) continue;
        DiskReadInfo v = { 0 };
        JsonNode *o;
        while ((o = disk_read_row(W[i].read)) != NULL) json_free(o);
        disk_read_info(W[i].read, &v);
        if (v.state < DISK_READ_DONE && bare_time() - W[i].at < 15) { waits = true; bare_wake_in(0.05f); continue; }
        const char *s = v.state == DISK_READ_DONE ? json_get_str(disk_read_result(W[i].read), "saved") : NULL;
        if (s && s[0] && (W[i].table = malloc(strlen(s) + 1)) != NULL) strcpy(W[i].table, s);
        disk_read_free(W[i].read);
        W[i].read = NULL;
    }
    return waits;
}

void dk_table_write(char *out, size_t cap) {
    if (cap) out[0] = 0;
    for (int i = 0; i < AT_ONCE; i++) if (W[i].disk) {
        char line[600];
        size_t n = strlen(out);
        write_one(W[i].disk, W[i].table, line, sizeof line);
        if (n < cap) snprintf(out + n, cap - n, "\n%s", line);
    }
    dk_table_forget();
}
