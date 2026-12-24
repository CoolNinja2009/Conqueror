/* ui_disks_edit.c: what the user chooses for a change of the partition table (docs/plans/m24-disk-suite.md, features 134 to 136, 144, 153, 187,
 * 256 to 259): the values of a partition, its serial number, FAT32, a disk without partitions, and a new layout for one or more disks.
 *
 * The sheet itself, the plan, the word of the user and the run are in ui_clone.c, because the disk writer does this work too. The model is
 * disk_write.c. The words are in docs/notes/m24-disks-wording.md. */
#include "ui_disks_int.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "disk_write.h"
#include "ui_commands.h"
#include "util.h"

#define text(...) dk_text(__VA_ARGS__)
#define para(...) dk_para(__VA_ARGS__)

static const struct { int cmd, op; uint32_t glyph; const char *name, *line; } cmds[] = {      /* the group Change on the page Tools */
    { UC_DISKS_VALUES_EDIT, WRITE_EDIT, IC_TAG, "Partition values", "Type, name, hidden, active" },
    { UC_DISKS_SERIAL, WRITE_SERIAL, IC_RENAME, "Serial number", "A new one for a drive" },
    { UC_DISKS_LOGICAL, WRITE_LOGICAL, IC_TILES, "Primary or logical", "For an MBR disk with many partitions" },
    { UC_DISKS_FAT32, WRITE_FAT32, 0xEA99, "Format with FAT32", "Also above 32 GB" },
    { UC_DISKS_LAYOUT, WRITE_LAYOUT, IC_TILES, "New layout", "For one or more disks" },
    { UC_DISKS_CLEAR, WRITE_CLEAR, IC_DELETE, "Remove all partitions", "For one or more disks" },
};
int dk_edit_op(int cmd) { for (int i = 0; i < countof(cmds); i++) if (cmds[i].cmd == cmd) return cmds[i].op; return -1; }
bool dk_edit_can(int cmd, const DiskInfo *d, const DiskPartInfo *p, char *why, size_t cap) {
    int op = dk_edit_op(cmd);
    why[0] = 0;
    if (!d) snprintf(why, cap, "Select a disk first.");
    else if (!dk_edit_part(op)) return true;                 /* the sheet has the choice of the disks */
    else if (!p) snprintf(why, cap, "Select a partition first.");
    else if (!dk_can_write(d, why, cap)) return false;
    else if (disk_queue_is(dk_planned(), d)) snprintf(why, cap, "This disk has planned changes. Run them or clear the list first.");
    else if (op != WRITE_EDIT && op != WRITE_LOGICAL && p->kind != DISK_PART_DATA) snprintf(why, cap, "This partition has no files of yours.");
    else if (op == WRITE_LOGICAL && d->style != DISK_MBR) snprintf(why, cap, "Only an MBR disk has logical partitions. A GPT disk doesn't need them.");
    else if (op == WRITE_SERIAL && (!p->fs[0] || p->locked)) snprintf(why, cap, "This partition has no file system that Conqueror knows.");
    else {
        static WriteAsk a;                                   /* only its operation counts */
        a.op = (WriteOp)op;
        const char *no = write_target_no(&a, d);
        if (no) snprintf(why, cap, "Conqueror can't write to this disk. %s.", no);
    }
    return !why[0];
}
bool dk_edit_part(int op) { return op == WRITE_EDIT || op == WRITE_SERIAL || op == WRITE_FAT32 || op == WRITE_LOGICAL; }

static void head(const char *s) { text(s, L.font, L.text, true); }
static void field(const char *id, const char *name, const char *hint, char *buf, size_t cap, float w) {
    BareBox b = dk_field_box();
    dk_label(name);
    bare_input(buf, cap, .id = bare_id(id), .style = &b, .width = w, .caret = L.accent, .placeholder = hint, .label = name);
}
/* A check box with a line that tells what it does. */
static void option(BareId id, const char *name, const char *line, bool *on) {
    bare_column(.width = BARE_GROW, .gap = 0) {
        dk_check(id, name, on);
        bare_row(.width = BARE_GROW, .pad = { 0, 0, 0, 27 }) bare_text(line, .font = app.font, .size = 12, .color = L.muted);
    }
}

static void values_body(WriteAsk *a, float w) {
    WriteEdit *e = &a->edit;
    const char *t, *n;
    int on = -1, all = 0;
    if (!e->known) { para("Conqueror reads the values of the partition first.", L.text); return; }
    for (; write_type_at(all, e->mbr, &t, &n); all++) if (strlen(t) == strlen(e->now.type) && u8_starts_with_ci(t, e->now.type)) on = all;
    bare_column(.width = BARE_GROW, .gap = 7) {
        head("What it's for");
        bare_column(.width = BARE_GROW, .gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = "What it's for" }) {
            float x = 0;
            for (int i = 0; i < all;) { x = 0; bare_row(.width = BARE_GROW, .gap = 6) for (; i < all; i++) {
                write_type_at(i, e->mbr, &t, &n);
                float cw = bare_text_width(n, &(BareTextStyle){ .font = app.font, .size = L.font, .weight = BARE_SEMIBOLD }) + 36;
                if (x > 0 && x + cw > w) break;
                x += cw;
                if (dk_chip(BARE_IDI("de_type", (uint32_t)i), n, n, i == on, true, 0)) snprintf(e->now.type, sizeof e->now.type, "%s", t);
            } }
        }
        field("de_code", "Type code", e->mbr ? "0x07" : "", e->now.type, sizeof e->now.type, e->mbr ? 110.0f : 340.0f);
    }
    if (!e->mbr) bare_column(.width = BARE_GROW, .gap = 5) field("de_name", "Name in the partition table", "No name", e->now.name, sizeof e->now.name, 340);
    bare_column(.width = BARE_GROW, .gap = 7) {
        option(BARE_ID("de_hide"), "Hidden", "The partition gets no drive letter when the disk connects.", &e->now.hidden);
        if (e->mbr) option(BARE_ID("de_act"), "Active", "An older PC starts from this partition. Only one partition can have this.", &e->now.active);
        else {
            option(BARE_ID("de_ro"), "Read-only", "Windows doesn't write to it. Other systems may not follow this.", &e->now.read_only);
            option(BARE_ID("de_req"), "Needed by the PC", "Tools of the system don't delete it.", &e->now.required);
            option(BARE_ID("de_id"), "New partition ID", "For a partition that has the same ID as its copy.", &e->new_guid);
        }
    }
}

static void serial_body(WriteAsk *a) {
    bool own = a->edit.serial[0] != 0;
    para("The files don't change. Two drives with the same serial number can disturb each other, for example after a clone.", L.muted);
    bare_column(.width = BARE_GROW, .gap = 5) field("de_serial", "New serial number", "Conqueror makes one", a->edit.serial, sizeof a->edit.serial, 340);
    if (own) para("Some apps know a drive by this number and can ask for their license again.", L.muted);
}

static void label_field(WriteAsk *a, const char *name) {
    bare_column(.width = BARE_GROW, .gap = 5) field("de_label", name, "No name", a->edit.label, 12, 200);      /* FAT32: 11 characters */
}
static void fat32_body(WriteAsk *a) {
    static const int size[] = { 0, 4096, 8192, 16384, 32768, 65536 };
    static const char *const names[] = { "Automatic", "4 KB", "8 KB", "16 KB", "32 KB", "64 KB" };
    para("FAT32 works in cameras, consoles, cars and TVs. A file on it can have at most 4 GB. Windows itself makes it only up to 32 GB; Conqueror goes up to 2 TB.", L.muted);
    label_field(a, "Name");
    bare_column(.width = BARE_GROW, .gap = 6) {
        dk_label("Cluster size");
        bare_row(.width = BARE_GROW, .gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = "Cluster size" })
            for (int i = 0; i < countof(size); i++) if (dk_chip(BARE_IDI("de_cl", (uint32_t)i), names[i], names[i], a->edit.cluster == size[i], true, 0)) a->edit.cluster = size[i];
    }
    option(BARE_ID("de_full"), "Write zeros to all of it", "It takes much longer. The old files can't come back.", &a->edit.full);
}

static void style_chips(WriteAsk *a, bool with_none) {
    WriteEdit *e = &a->edit;
    bare_column(.width = BARE_GROW, .gap = 6) {
        dk_label("Partition table");
        bare_row(.width = BARE_GROW, .gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = "Partition table" }) {
            if (dk_chip(BARE_ID("de_gpt"), "GPT", "GPT", !e->mbr && !e->none, true, 0)) e->mbr = e->none = false;
            if (dk_chip(BARE_ID("de_mbr"), "MBR, for older devices", "MBR, for older devices", e->mbr && !e->none, true, 0)) { e->mbr = true; e->none = false; }
            if (with_none && dk_chip(BARE_ID("de_none"), "None", "None", e->none, true, 0)) e->none = true;
        }
    }
}

static void disks_body(WriteAsk *a) { head("Disks"); dk_disks_choice(a, false, NULL); }

static void layout_body(WriteAsk *a) {
    static const struct { const char *name, *line; } t[LAYOUTS] = {
        { "One partition", "All of the disk, with FAT32" }, { "Equal partitions", "Two or more of the same size" },
        { "Start partition and files", "512 MB to start a PC, and the rest for files" }, { "From a file", "A layout that you saved in Partition table" },
    };
    WriteEdit *e = &a->edit;
    head("Layout");
    bare_column(.width = BARE_GROW, .gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = "Layout" })
        for (int i = 0; i < LAYOUTS; i++) if (dk_choice(BARE_IDI("de_lay", (uint32_t)i), i == LAYOUT_SAVED ? IC_DOC : IC_TILES, t[i].name, t[i].line, (int)e->layout == i, true)) e->layout = (WriteLayout)i;
    if (e->layout == LAYOUT_SAVED) {
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
            bare_row(.width = BARE_GROW, .clip = true) text(a->file[0] ? a->file : "No file yet", L.font, a->file[0] ? L.text : L.muted, false);
            if (ui_button(BARE_ID("de_file"), IC_DOC, "Choose file" ELL, true, false).clicked) {
                wchar_t **v = NULL;
                int n = shell_pick_files(NULL, L"Choose a saved layout", &v);
                char *f = n > 0 ? u8_dup_w(v[0]) : NULL;
                if (f) snprintf(a->file, sizeof a->file, "%s", f);
                for (int i = 0; i < n; i++) free(v[i]);
                free(v);
                free(f);
            }
        }
        return;
    }
    if (e->layout == LAYOUT_EQUAL) bare_column(.width = BARE_GROW, .gap = 6) {
        dk_label("How many");
        bare_row(.width = BARE_GROW, .gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = "How many" }) for (int i = 2; i <= (e->mbr ? 4 : 8); i++) {
            char n[8];
            snprintf(n, sizeof n, "%d", i);
            if (dk_chip(BARE_IDI("de_n", (uint32_t)i), n, n, e->count == i, true, 0)) e->count = i;
        }
    }
    style_chips(a, false);
    if (!e->plain) label_field(a, "Name of the drive");
    option(BARE_ID("de_plain"), "Leave the partitions without a file system", "You format each one later, for example with NTFS or exFAT.", &e->plain);
}

void dk_edit_body(WriteAsk *a, float w) {
    if (dk_edit_part(a->op) && a->n_targets) {
        const DiskInfo *d = a->target[0];
        char line[400], part[200];
        disk_title(d, line, sizeof line);
        for (int i = 0; i < d->n_parts; i++) if (d->parts[i].number == a->edit.number) { disk_part_title(&d->parts[i], part, sizeof part); dk_join(line, sizeof line, part); }
        text(line, 12.5f, L.muted, false);
        dk_bar(d, a->place, 0, false, 0);
    }
    switch (a->op) {
    case WRITE_EDIT: values_body(a, w); break;
    case WRITE_SERIAL: serial_body(a); break;
    case WRITE_FAT32: fat32_body(a); break;
    case WRITE_LOGICAL:
        para(a->edit.to_logical ? "This partition is a primary one. An MBR disk can have only 4 of them. As a logical partition, it makes room for more." : "This partition is a logical one. As a primary partition, an older PC can start from it.", L.text);
        para("The files stay where they are. The number of the partition changes, so a Linux system that uses the number can fail to start.", L.muted);
        break;
    case WRITE_CLEAR: disks_body(a); style_chips(a, true); break;
    default: disks_body(a); layout_body(a); break;
    }
}

static const struct { int cmd; uint32_t glyph; const char *name, *line; } own[] = {      /* these have a sheet of their own, and not the one of ui_clone.c, or they are repairs */
    { UC_DISKS_BASIC, IC_REFRESH, "Dynamic to basic", "The files stay" },
    { UC_DISKS_SPACES, IC_TILES, "Storage pools", "Some disks as one" },
    { UC_DISKS_ISCSI, IC_LINK, "Network disks", "iSCSI of a server or a NAS" },
};
void dk_change_tiles(float w, int cols) {
    const DiskInfo *d = dk_disk();
    int mine[countof(own)], n_mine = 0;
    for (int i = 0; i < countof(own); i++) if (ui_cmd_here(own[i].cmd)) mine[n_mine++] = i;
    int more = dk_more_tiles(), old = more + countof(cmds), all = old + n_mine;
    for (int i = 0; i < all;) bare_row(.width = BARE_GROW, .gap = 8) for (int k = 0; k < cols && i < all; k++, i++) {
        if (i < more) { dk_more_tile_run(i, w); continue; }
        char why[300] = "";
        if (i >= old) {
            int k2 = mine[i - old];
            if (own[k2].cmd == UC_DISKS_BASIC && !disk_is_dynamic(d)) snprintf(why, sizeof why, "%s", d ? "This isn't a dynamic disk of Windows." : "Select a disk first.");
            if (dk_tile(BARE_IDI("de_own", (uint32_t)k2), own[k2].glyph, own[k2].name, own[k2].line, why, !dk_write_rights(), w)) ui_cmd(own[k2].cmd, active_tab());
            continue;
        }
        int n = i - more;
        dk_edit_can(cmds[n].cmd, d, dk_part(), why, sizeof why);
        if (dk_tile(BARE_IDI("de_tile", (uint32_t)n), cmds[n].glyph, cmds[n].name, cmds[n].line, why, !dk_write_rights(), w)) ui_cmd(cmds[n].cmd, active_tab());
    }
}
