/* clone_trial.c: see clone_trial.h. */
#include "clone_trial.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#define PREFIX "Conqueror trial of "
#define ROOM (2ull << 30)                        /* for the writes of the virtual PC and the tables of the file */
#define VHD_MOST (2040ull << 30)

uint64_t clone_trial_need(const DiskInfo *d) {
    uint64_t n = 0;
    for (int i = 0; i < d->n_parts; i++) {
        const DiskPartInfo *p = &d->parts[i];
        n += p->has_space && !p->locked && p->used <= p->length ? p->used : p->length;      /* not known: all of it */
    }
    return n + n / 50 + ROOM;
}
static bool same_start(const char *a, const char *b) {          /* a begins with the drive b: "D:" */
    return b[0] && tolower((unsigned char)a[0]) == tolower((unsigned char)b[0]) && a[1] == ':' && b[1] == ':';
}
/* The folder is a mount of this disk, or is below one. */
static bool on_disk(const DiskInfo *d, const char *folder) {
    for (int i = 0; i < d->n_parts; i++) {
        const char *m = d->parts[i].mount;
        size_t n = strlen(m);
        if (!n) continue;
        if (n > 3 && m[1] == ':') {          /* mounted in a folder: only that folder, not the whole drive of the folder */
            size_t k = 0;
            while (k < n && folder[k] && tolower((unsigned char)folder[k]) == tolower((unsigned char)m[k])) k++;
            if (k == n && (!folder[n] || folder[n] == 0x5C || folder[n] == '/')) return true;
            continue;
        }
        if (same_start(folder, m)) return true;
        if (m[0] == '/' && !strncmp(folder, m, n) && (n == 1 || !folder[n] || folder[n] == '/')) return true;
    }
    return false;
}
bool clone_trial_wrong(const DiskInfo *d, const char *folder, uint64_t avail, char *why, size_t cap) {
    const char *s = NULL;
    bool system = d && d->system;
    for (int i = 0; d && i < d->n_parts; i++) system |= d->parts[i].system;
    if (!d) s = "Choose the disk with the copy.";
    else if (system) s = "This PC runs from this disk. Choose the disk with the copy.";
    else if (d->error || !d->size) s = "This disk can't be read.";
    else if (!d->n_parts) s = "This disk has no partitions, so nothing starts from it.";
    else if (d->size > VHD_MOST) s = "This disk is larger than 2 TB. A virtual PC can't start such a copy here.";
    else if (!folder || !folder[0]) s = "Choose a folder for the temporary file.";
    else if (!strncmp(folder, "\\\\.\\", 4) || !strncmp(folder, "/dev/", 5)) s = "Choose a folder, not a device.";
    else if (on_disk(d, folder)) s = "The folder is on the disk with the copy. Choose a folder on another disk.";
    else if (avail < clone_trial_need(d)) s = "There isn't enough free space in this folder.";
    if (cap) snprintf(why, cap, "%s", s ? s : "");
    return s != NULL;
}
void clone_trial_name(const DiskInfo *d, const char *stamp, char *out, size_t cap) {
    char m[64];
    size_t n = 0;
    for (const char *p = d->model[0] ? d->model : "disk"; *p && n < sizeof m - 1; p++) m[n++] = (unsigned char)*p < 32 || strchr("\\/:*?\"<>|.", *p) ? ' ' : *p;
    while (n && m[n - 1] == ' ') n--;
    m[n] = 0;
    snprintf(out, cap, PREFIX "%s %s", m, stamp);
}
bool clone_trial_file(const char *path) {
    if (!path || !strncmp(path, "\\\\.\\", 4) || !strncmp(path, "/dev/", 5)) return false;
    const char *leaf = path + strlen(path);
    while (leaf > path && leaf[-1] != '/' && leaf[-1] != 0x5C) leaf--;
    size_t n = strlen(leaf);
    return leaf > path && n > sizeof PREFIX + 4 && !strncmp(leaf, PREFIX, sizeof PREFIX - 1) && !strcmp(leaf + n - 4, ".vhd");
}
bool clone_trial_waits(bool *given, bool noted, bool runs) {
    if (noted || !runs) *given = false;
    return *given;
}
bool clone_trial_ask(const DiskInfo *d, const char *path, TrialAsk *out) {
    memset(out, 0, sizeof *out);
    if (!clone_trial_file(path) || strlen(path) >= sizeof out->image) return false;
    snprintf(out->image, sizeof out->image, "%s", path);
    out->gpt = d->style == DISK_GPT;
    for (int i = 0; i < d->n_parts; i++) out->windows |= !strcmp(d->parts[i].fs, "NTFS");
    out->memory_mb = 4096;                       /* no network: a copy of a PC must not act as that PC */
    return true;
}
