/* ui_disks_media.c: what the user chooses for an erase and for a stick that starts a PC (docs/plans/m24-disk-suite.md, features 175, 176, 181 to
 * 183, 186 and 188 to 194).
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

static void head(const char *s) { text(s, L.font, L.text, true); }
static void field(const char *id, const char *name, const char *hint, char *buf, size_t cap, float w, bool secret) {
    BareBox b = dk_field_box();
    bare_column(.width = w, .gap = 5) {
        dk_label(name);
        bare_input(buf, cap, .id = bare_id(id), .style = &b, .width = BARE_GROW, .caret = L.accent, .placeholder = hint, .label = name, .password = secret);
    }
}
static int pick(const char *id, const char *name, int n, const char *const *words, int on) {
    int hit = -1;
    bare_column(.width = BARE_GROW, .gap = 6) {
        dk_label(name);
        bare_row(.width = BARE_GROW, .gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = name })
            for (int i = 0; i < n; i++) if (words[i] && dk_chip(BARE_IDI(id, (uint32_t)i), words[i], words[i], i == on, true, 0)) hit = i;
    }
    return hit;
}

/* The disks that can be a target: one or more. sticks: only removable and USB disks, until the user asks for all. */
void dk_disks_choice(WriteAsk *a, bool sticks, bool *all) {
    const DiskList *l = dk_list();
    int hidden = 0, shown = 0;
    bare_column(.width = BARE_GROW, .gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = "Disks" }) for (int i = 0; l && i < l->count; i++) {
        const DiskInfo *d = &l->disks[i];
        char name[200], note[200], z[40];
        const char *no = write_target_no(a, d);
        bool on = write_has_target(a, d), can = on || (!no && a->n_targets < WRITE_TARGETS);
        if (sticks && !on && !d->removable && d->bus != DISK_BUS_USB && !(all && *all)) { hidden++; continue; }
        shown++;
        disk_title(d, name, sizeof name);
        disk_size_text(d->size, note, sizeof note);
        snprintf(z, sizeof z, d->n_parts == 1 ? "1 partition" : d->n_parts ? "%d partitions" : "Empty", d->n_parts);
        dk_join(note, sizeof note, no ? no : z);
        if (dk_choice(BARE_IDI("dm_disk", (uint32_t)i), IC_DRIVE, name, note, on, can)) write_target(a, d, !on);
    }
    if (sticks && !shown) para("No stick is connected. Connect one, and it shows here.", L.muted);
    if (hidden && all && ui_button(BARE_ID("dm_all"), 0, "Show all disks", true, false).clicked) *all = true;
}

/* ---- erase ------------------------------------------------------------------------------------------------------------------------- */

static bool solid(const DiskInfo *d) { return d->bus == DISK_BUS_NVME || d->health.wear_percent >= 0; }

static void erase_body(WriteAsk *a) {
    static const char *const checks[] = { "None", "Samples", "Everything" }, *const passes[] = { "Once", "3 times", "7 times" };
    static const int times[] = { 1, 3, 7 };
    WriteErase *e = &a->erase;
    const DiskInfo *d = dk_disk();
    const DiskPartInfo *p = dk_part();
    if (a->edit.number) p = NULL;
    for (int i = 0; d && a->edit.number && i < d->n_parts; i++) if (d->parts[i].number == a->edit.number) p = &d->parts[i];
    char part[200] = "";
    if (p) disk_part_title(p, part, sizeof part);
    const char *const what[] = { "Full disk", part[0] ? part : NULL, "Unallocated space" };
    int hit = pick("dm_what", "What to erase", 3, what, (int)e->what);
    if (hit >= 0 && hit != (int)e->what && d) {
        WriteErase keep = *e;
        write_ask_edit(a, WRITE_ERASE, d, hit == ERASE_PART && p ? p->number : 0);
        a->edit.number = p ? p->number : 0;                /* the chip of the partition stays */
        keep.what = (EraseWhat)hit;
        if (keep.what != ERASE_DISK && keep.how == ERASE_OWN) keep.how = ERASE_ZEROS;
        if (keep.what != ERASE_PART && (keep.how == ERASE_BITLOCKER || keep.how == ERASE_LUKS)) keep.how = ERASE_ZEROS;
        *e = keep;
    }
    if (e->what == ERASE_DISK) { head("Disks"); dk_disks_choice(a, false, NULL); }
    else if (a->n_targets) {
        char line[400];
        disk_title(a->target[0], line, sizeof line);
        text(line, 12.5f, L.muted, false);
        dk_bar(a->target[0], e->what == ERASE_PART ? a->place : 0, 0, false, 0);
    }
    bool bits = e->what == ERASE_PART && p && p->encrypted, own = false, ssd = false;
#ifndef _WIN32
    own = e->what == ERASE_DISK;                           /* Windows lets no program send these commands */
#endif
    for (int i = 0; i < a->n_targets; i++) ssd = ssd || solid(a->target[i]);
    bool luks = bits && strstr(p->fs, "LUKS");
    head("How");
    bare_column(.width = BARE_GROW, .gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = "How" }) {
        if (own && dk_choice(BARE_ID("dm_own"), IC_DRIVE, "Command of the disk", "Fast. The disk erases itself, also the areas that no app can reach", e->how == ERASE_OWN, true)) e->how = ERASE_OWN;
        if (luks && dk_choice(BARE_ID("dm_luks"), IC_LOCK, "Remove the key of the encryption", "Takes seconds. Nobody can decrypt the files after it, also not with the password", e->how == ERASE_LUKS, true)) e->how = ERASE_LUKS;
        else if (bits && !luks && dk_choice(BARE_ID("dm_bits"), IC_LOCK, "Remove the BitLocker key", "Takes seconds. Nobody can decrypt the files after it, also not with the recovery key", e->how == ERASE_BITLOCKER, true)) e->how = ERASE_BITLOCKER;
        if (dk_choice(BARE_ID("dm_zero"), IC_DELETE, "Write zeros", "Enough for a disk that you sell or give away", e->how == ERASE_ZEROS, true)) e->how = ERASE_ZEROS;
        if (dk_choice(BARE_ID("dm_rand"), IC_DELETE, "Write random data", "Slower. For a disk that you encrypt later", e->how == ERASE_RANDOM, true)) e->how = ERASE_RANDOM;
        if (e->what == ERASE_DISK && dk_choice(BARE_ID("dm_test"), IC_CHECK, "Erase and test", "Writes a pattern, reads all of it, and lists each bad place", e->how == ERASE_TEST, true)) e->how = ERASE_TEST;
    }
    if (e->how == ERASE_ZEROS || e->how == ERASE_RANDOM) {
        int on = 0;
        for (int i = 0; i < 3; i++) if (times[i] == e->passes) on = i;
        if ((hit = pick("dm_pass", "How often", 3, passes, on)) >= 0) e->passes = times[hit];
        if (e->passes > 1) para("Once is enough for each disk made after 2001. More passes only take longer.", L.muted);
        if ((hit = pick("dm_chk", "Check at the end", 3, checks, (int)e->check)) >= 0) e->check = (EraseCheck)hit;
    }
#ifdef _WIN32
    if (ssd && e->how < ERASE_OWN) para("An SSD keeps some old data in areas that no app can reach. To erase these too, start the PC from the Conqueror rescue stick and use the command of the disk.", L.muted);
#else
    if (ssd && e->how < ERASE_OWN) para("An SSD keeps some old data in areas that no app can reach. The command of the disk erases these too.", L.muted);
#endif
}

/* ---- a stick that starts a PC -------------------------------------------------------------------------------------------------------- */

static void info_text(const WriteMedia *m, char *out, size_t cap) {
    const MediaInfo *i = &m->info;
    char z[32];
    snprintf(out, cap, "%s", i->name[0] ? i->name : i->kind == MEDIA_WINDOWS ? "Windows" : i->kind == MEDIA_LINUX ? "Linux" : i->kind == MEDIA_PI ? "Raspberry Pi OS" : "Disk image");
    if (i->version[0]) dk_join(out, cap, i->version);
    if (i->arch[0]) dk_join(out, cap, i->arch);
    if (i->size) { disk_size_text(i->size, z, sizeof z); dk_join(out, cap, z); }
    if (i->packed) dk_join(out, cap, "Packed");
    if (i->kind != MEDIA_PI) dk_join(out, cap, i->uefi && i->bios ? "Starts on new and old PCs" : i->uefi ? "Starts on PCs with UEFI" : i->bios ? "Starts only on old PCs (BIOS)" : "Conqueror sees nothing that can start");
}

static void media_body(WriteAsk *a, float w, bool reading, bool *all) {
    static const int gb[] = { 0, 4, 8, 16, 32 };
    static const char *const sizes[] = { "None", "4 GB", "8 GB", "16 GB", "32 GB" }, *const tables[] = { "GPT", "MBR, for older PCs" };
    WriteMedia *m = &a->media;
    char line[400];
    int hit;
    bare_column(.width = BARE_GROW, .gap = 6) {
        head("File");
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
            const char *leaf = a->file;
            for (const char *c = a->file; *c; c++) if (*c == '/' || *c == 0x5C) leaf = c + 1;
            bare_column(.width = BARE_GROW, .gap = 2, .clip = true) {
                text(a->file[0] ? leaf : "An ISO file or an image, for example Windows, Linux or Raspberry Pi OS", L.font, a->file[0] ? L.text : L.muted, false);
                if (reading) dk_label("Reading the file" ELL);
                else if (m->known) { info_text(m, line, sizeof line); dk_label(line); }
            }
            if (ui_button(BARE_ID("dm_file"), IC_DOC, "Choose file" ELL, !reading, false).clicked) {
                wchar_t **v = NULL;
                int n = shell_pick_files(NULL, L"Choose an ISO file or an image", &v);
                char *f = n > 0 ? u8_dup_w(v[0]) : NULL;
                if (f) dk_media_file(f);
                for (int i = 0; i < n; i++) free(v[i]);
                free(v);
                free(f);
            }
        }
    }
    if (!m->known) return;
    if (m->info.reason[0] && !m->info.uefi && !m->info.bios && m->info.kind != MEDIA_PI) para(m->info.reason, L.muted);
    head("Sticks");
    dk_disks_choice(a, true, all);
    if (m->info.kind == MEDIA_WINDOWS || m->files) field("dm_label", "Name", "No name", m->label, 12, 200, false);
    if (m->info.kind == MEDIA_WINDOWS) {
        if (m->info.uefi && !m->info.bios) para("The stick starts PCs with UEFI. Each PC for Windows 11 has it.", L.muted);
        if (m->info.bios && (hit = pick("dm_table", "Partition table", 2, tables, m->mbr)) >= 0) m->mbr = hit == 1;
        dk_check(BARE_ID("dm_ans"), "Answer some questions of Windows Setup", &m->answers);
        if (m->answers) bare_column(.width = BARE_GROW, .gap = 8, .pad = { 0, 0, 0, 27 }) {
            dk_check(BARE_ID("dm_local"), "Use an account on the PC, not a Microsoft account", &m->local);
            if (m->local) { field("dm_user", "User name", "", m->user, sizeof m->user, 240, false); dk_label("Windows asks for a password at the first sign-in."); }
            dk_check(BARE_ID("dm_quiet"), "Turn off the optional data for Microsoft", &m->quiet);
            dk_check(BARE_ID("dm_any"), "Let Windows 11 install on a PC without TPM 2.0 or Secure Boot", &m->any_pc);
            if (m->any_pc) dk_label("Microsoft doesn't support these PCs. Some updates can be missing.");
        }
        if (m->info.split) para("One file is larger than FAT32 permits. Conqueror splits it, and Windows Setup knows how to join it.", L.muted);
    } else if (m->info.kind == MEDIA_LINUX) {
        if (m->info.persist[0] && !m->files) {
            int on = 0;
            for (int i = 0; i < countof(gb); i++) if (gb[i] == m->keep_gb) on = i;
            if ((hit = pick("dm_keep", "Space that keeps your files and settings", countof(gb), sizes, on)) >= 0) m->keep_gb = gb[hit];
        }
    } else if (m->info.kind == MEDIA_PI) {
        float half = (w - 12) / 2;
        head("First start");
        bare_row(.width = BARE_GROW, .gap = 12) {
            field("dm_host", "Name of the device", "raspberrypi", m->host, sizeof m->host, half, false);
            field("dm_ctry", "Country", "US", m->country, sizeof m->country, 90, false);
        }
        bare_row(.width = BARE_GROW, .gap = 12) {
            field("dm_user", "User name", "The device asks", m->user, sizeof m->user, half, false);
            field("dm_pass", "Password", "", m->password, sizeof m->password, half, true);
        }
        bare_row(.width = BARE_GROW, .gap = 12) {
            field("dm_ssid", "Wi-Fi network", "None", m->ssid, sizeof m->ssid, half, false);
            field("dm_psk", "Wi-Fi password", "", m->psk, sizeof m->psk, half, true);
        }
        dk_check(BARE_ID("dm_ssh"), "Let other devices sign in with SSH", &m->ssh);
    }
    field("dm_sum", "SHA-256 from the download page (optional)", "Conqueror compares the file with it first", m->sum, sizeof m->sum, BARE_GROW, false);
    if (m->info.sum[0] && !strcmp(m->sum, m->info.sum)) dk_label("From the list of hashes next to the file.");
}

/* ---- for the sheet ------------------------------------------------------------------------------------------------------------------- */

void dk_media_body(WriteAsk *a, float w, bool reading, bool *all) { if (a->op == WRITE_ERASE) erase_body(a); else media_body(a, w, reading, all); }

static const struct { int cmd, op; uint32_t glyph; const char *name, *line; } cmds[] = {
    { UC_DISKS_ERASE, WRITE_ERASE, IC_DELETE, "Erase", "A disk, a partition or free space" },
    { UC_DISKS_STICK, WRITE_MEDIA, IC_DRIVE, "Start stick", "Windows, Linux or Raspberry Pi" },
    { UC_DISKS_STICKS, WRITE_STICKS, IC_DRIVE, "Stick with several systems", "More than one ISO file, with a menu" },
#ifdef _WIN32
    { UC_DISKS_USB_WINDOWS, WRITE_USB_WINDOWS, IC_DRIVE, "Windows on a USB disk", "Starts on each PC, without a setup" },
#endif
    { UC_DISKS_PCSTART, -1, IC_PLAY, "How this PC starts", "Start order, entries, start files" },
#ifndef _WIN32
    { UC_DISKS_VOLUMES, -1, IC_TILES, "RAID and volumes", "RAID, LVM, Btrfs, ZFS, folders" },
#else
    { UC_DISKS_RESCUEMENU, -1, IC_DRIVE, "Rescue on this PC", "In the start menu, without a stick" },
#endif
    { UC_DISKS_NEWPC, -1, IC_DRIVE, "Windows for a new PC", "Disk drivers after a restore" },
};
int dk_media_op(int cmd) { for (int i = 0; i < countof(cmds); i++) if (cmds[i].cmd == cmd) return cmds[i].op; return -1; }
void dk_media_tiles(float w, int cols) {
    for (int i = 0; i < countof(cmds);) bare_row(.width = BARE_GROW, .gap = 8) for (int k = 0; k < cols && i < countof(cmds); k++, i++)
        if (dk_tile(BARE_IDI("dm_tile", (uint32_t)i), cmds[i].glyph, cmds[i].name, cmds[i].line, "", !dk_write_rights(), w)) ui_cmd(cmds[i].cmd, active_tab());
}
