/* ui_disks_fix.c: repairs of the first sectors of a disk or of a drive (docs/plans/m24-disk-suite.md, features 164 to 166 and 248 to 252): what
 * the user chooses. Each repair uses a copy that the disk has of itself. The old sectors go into a file on another disk first, and
 * "Take back a repair" puts them back. The sheet, the plan and the run are in ui_clone.c, the model is disk_write.c, the work is in
 * disk/src/write/repair.rs. The words are in docs/notes/m24-disks-wording.md. */
#include "ui_disks_int.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "disk_write.h"
#include "plat/plat_file.h"
#include "plat/plat_time.h"
#include "ui_commands.h"
#include "util.h"

#define text(...) dk_text(__VA_ARGS__)
#define para(...) dk_para(__VA_ARGS__)

static const struct { WriteFix what; const char *name, *sign, *work; } fixes[] = {        /* sign: what the user sees when this part is damaged */
    { FIX_GPT, "Partition table", "The disk shows as empty", "A GPT disk has a second table at its end. Conqueror makes the damaged one again from the good one." },
    { FIX_BOOT, "Boot sector", "The drive shows as RAW", "The drive has a copy of its first sector. Conqueror checks the copy, then puts it back." },
    { FIX_BOOT_NEW, "New boot sector", "RAW, and its copy is damaged too", "Conqueror calculates the first sector from the files on the drive. Try \"Boot sector\" first." },
    { FIX_MFT, "Start of the NTFS file table", "The drive doesn't open", "NTFS keeps a second copy of the first records of its file table. Conqueror puts them back." },
    { FIX_FAT, "FAT table", "Files on a stick have wrong content", "The drive has two tables that say where its files are. Conqueror uses the second one when the first is damaged." },
    { FIX_EXT4, "Superblock of ext4", "A Linux drive doesn't mount", "The drive has copies of its first block. Conqueror uses the newest good one." },
    { FIX_MBR_CODE, "Start code of an MBR disk", "An old PC doesn't start from it", "Conqueror writes new start code. The partitions stay as they are." },
    { FIX_BACK, "Take back a repair", "Puts the old sectors back", "Choose the file that Conqueror saved before the repair." },
};

/* "<state>/tables/repair-20261224-013355 Model.json". The disk of the system can't be a target, so this is another disk. */
void dk_fix_undo_file(WriteAsk *a) {
    wchar_t dir[ADDR_MAX];
    char title[200], name[300];
    PlatDate t;
    a->fix.undo[0] = 0;
    if (!a->n_targets || !dk_tables_folder(dir, ADDR_MAX)) return;
    plat_make_dirs(dir);
    if (plat_attrs(dir) == PLAT_ATTR_INVALID) return;
    char *u = u8_dup_w(dir);
    disk_title(a->target[0], title, sizeof title);
    plat_date_now(&t);
    snprintf(name, sizeof name, "repair-%04d%02d%02d-%02d%02d%02d %.100s.json", t.year, t.month, t.day, t.hour, t.minute, t.second, title);
    for (char *c = name; *c; c++) if ((unsigned char)*c < 0x20 || strchr("\\/:*?\"<>|", *c)) *c = '_';
    if (u) snprintf(a->fix.undo, sizeof a->fix.undo, "%s%c%s", u, PLAT_SEPC, name);
    free(u);
}

bool dk_fix_start(WriteAsk *a, const DiskInfo *d, const DiskPartInfo *p) {
    bool raw = p && (!p->fs[0] || !strcmp(p->fs, "RAW"));
    WriteFix what = raw ? FIX_BOOT : d->style == DISK_MBR && !p ? FIX_MBR_CODE : FIX_GPT;
    for (int i = 0; write_fix_no(what, d, p) && i < countof(fixes); i++) what = fixes[i].what;
    write_ask_fix(a, what, d, p ? p->number : 0);
    a->edit.number = p ? p->number : 0;                    /* the partition of the other choices */
    dk_fix_undo_file(a);
    return a->n_targets > 0;
}

bool dk_fix_basic(WriteAsk *a, const DiskInfo *d) {
    write_ask_fix(a, FIX_BASIC, d, 0);
    dk_fix_undo_file(a);
    return a->n_targets > 0;
}

void dk_fix_confirm(const WriteAsk *a) {
    char line[1400], where[400] = "";
    const char *name = "Put the lost partition back into the table";
    if (!a->n_targets) return;
    for (int i = 0; i < countof(fixes); i++) if (fixes[i].what == a->fix.what) name = fixes[i].name;
    if (a->fix.what == FIX_BASIC) name = a->fix.gpt ? "Make it a basic disk with a GPT" : "Make it a basic disk";
    disk_title(a->target[0], where, sizeof where);
    for (int i = 0; i < a->target[0]->n_parts; i++) if (write_fix_part(a->fix.what) && a->target[0]->parts[i].number == a->into) {
        char part[200];
        disk_part_title(&a->target[0]->parts[i], part, sizeof part);
        dk_join(where, sizeof where, part);
    }
    text(name, L.font, L.text, true);
    text(where, 12.5f, L.muted, false);
    if (a->fix.what == FIX_BACK) snprintf(line, sizeof line, "The old sectors come from %s.", a->file);
    else snprintf(line, sizeof line, "The old sectors go into %s.", a->fix.undo);
    para(line, L.muted);
}

void dk_fix_body(WriteAsk *a) {
    if (!a->n_targets) return;
    const DiskInfo *d = a->target[0];
    const DiskPartInfo *p = NULL;
    char line[600], z[32];
    for (int i = 0; i < d->n_parts; i++) if (a->edit.number && d->parts[i].number == a->edit.number) p = &d->parts[i];
    disk_title(d, line, sizeof line);
    if (p) { char part[200]; disk_part_title(p, part, sizeof part); dk_join(line, sizeof line, part); }
    text(line, 12.5f, L.muted, false);
    dk_bar(d, a->place, 0, false, 0);
    if (a->fix.what == FIX_TABLE_ADD) {
        disk_size_text(a->room, z, sizeof z);
        snprintf(line, sizeof line, "%s%s%s, %s, goes back into the partition table. Conqueror writes only the table, so the files on it stay as they are.", a->fix.label[0] ? a->fix.label : "The lost partition",
                 a->fix.fs[0] ? ", " : "", a->fix.fs, z);
        para(line, L.text);
        para("Copy the files that you need first, with Recover files. Then this step has less to lose.", L.muted);
        return;
    }
    if (a->fix.what == FIX_BASIC) {
        bool mbr = !d->guid[0];
        para("Each volume of the dynamic disk becomes a usual partition at the same place. Conqueror writes only the partition table, so your files stay.", L.text);
        para("This works only when each volume is in one piece on this disk. Spanned, striped, mirrored and RAID-5 volumes stay as they are.", L.muted);
        if (mbr) {
            static const char *const k[] = { "MBR", "GPT" };
            dk_label("Partition table");
            bare_row(.gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = "Partition table" })
                for (int i = 0; i < 2; i++) if (dk_chip(BARE_IDI("df_style", (uint32_t)i), k[i], k[i], a->fix.gpt == (i == 1), true, 0)) a->fix.gpt = i == 1;
            para(a->fix.gpt ? "A GPT has room for 128 partitions. An old PC with BIOS can't start from it." : "An MBR has room for 4 volumes. With more volumes, choose GPT.", L.muted);
        }
        if (!d->offline) para("Take the disk offline first: open Windows Disk Management, right-click the disk and choose Offline. Then no program uses its volumes.", L.text);
        para("Conqueror saves the old table in a file on another disk first. \"Take back a repair\" makes the disk dynamic again.", L.muted);
        return;
    }
    int hit = -1;
    text("What to repair", L.font, L.text, true);
    bare_column(.width = BARE_GROW, .gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = "What to repair" })
        for (int i = 0; i < countof(fixes); i++) {
            const char *no = write_fix_no(fixes[i].what, d, p);
            if (no && write_fix_part(fixes[i].what) && p) continue;                        /* it isn't for this file system */
            if (dk_choice(BARE_IDI("df_what", (uint32_t)i), fixes[i].what == FIX_BACK ? IC_HISTORY : IC_DRIVE, fixes[i].name, no ? no : fixes[i].sign, a->fix.what == fixes[i].what, !no) && a->fix.what != fixes[i].what) hit = i;
        }
    if (hit >= 0) {
        char undo[sizeof a->fix.undo];
        int number = p ? p->number : 0;
        DiskInfo *disk = disk_info_copy(d);
        snprintf(undo, sizeof undo, "%s", a->fix.undo);
        if (disk) write_ask_fix(a, fixes[hit].what, disk, number);
        disk_info_free(disk);
        a->edit.number = number;
        snprintf(a->fix.undo, sizeof a->fix.undo, "%s", undo);
        return;                                            /* the disk of this body is another object now */
    }
    for (int i = 0; i < countof(fixes); i++) if (fixes[i].what == a->fix.what) para(fixes[i].work, L.text);
    if (a->fix.what == FIX_GPT) {
        static const char *const k[] = { "The good one", "The main table", "The copy" };
        dk_label("If both tables are good but different, keep");
        bare_row(.gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = "Which table to keep" })
            for (int i = 0; i < 3; i++) if (dk_chip(BARE_IDI("df_keep", (uint32_t)i), k[i], k[i], a->fix.keep == i, true, 0)) a->fix.keep = i;
    }
    if (a->fix.what == FIX_BACK) bare_row(.width = BARE_GROW, .gap = 10, .align = BARE_CENTER) {
        bare_row(.width = BARE_GROW, .clip = true) text(a->file[0] ? a->file : "No file yet", L.font, a->file[0] ? L.text : L.muted, false);
        if (ui_button(BARE_ID("df_file"), IC_FOLDER, "Choose file" ELL, true, !a->file[0]).clicked) {
            wchar_t dir[ADDR_MAX] = L"", **v = NULL;
            dk_tables_folder(dir, ADDR_MAX);
            int n = shell_pick_files(dir, L"Choose the saved sectors", &v);
            char *u = n > 0 ? u8_dup_w(v[0]) : NULL;
            if (u) snprintf(a->file, sizeof a->file, "%s", u);
            free(u);
            for (int i = 0; i < n; i++) free(v[i]);
            free(v);
        }
    } else para("Conqueror saves the old sectors in a file on another disk first, so you can take the repair back. Copy files that you have nowhere else before you repair their drive.", L.muted);
}
