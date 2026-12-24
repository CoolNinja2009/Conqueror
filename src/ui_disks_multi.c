/* ui_disks_multi.c: what the user chooses for a stick with several systems, and for Windows on a USB disk (docs/plans/m24-disk-suite.md,
 * features 192, 268, 270 and 271). The sheet itself, the plan, the word of the user and the run are in ui_clone.c. The model is disk_multi.c.
 * The words are in docs/notes/m24-disks-wording.md. */
#include "ui_disks_int.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "disk_images.h"
#include "disk_multi.h"
#include "disk_write.h"
#include "util.h"

#define text(...) dk_text(__VA_ARGS__)
#define para(...) dk_para(__VA_ARGS__)

static void head(const char *s) { text(s, L.font, L.text, true); }
static const char *leaf_of(const char *path) {
    const char *leaf = path;
    for (const char *c = path; *c; c++) if (*c == '/' || *c == 0x5C) leaf = c + 1;
    return leaf;
}

/* A file that came with the command or from the file dialog. */
void dk_multi_file(WriteAsk *a, const char *file) {
    if (a->op == WRITE_USB_WINDOWS) {
        snprintf(a->file, sizeof a->file, "%s", file);
        memset(&a->usb, 0, sizeof a->usb);
        a->multi.at = 0;
    } else if (multi_add(&a->multi, file) < 0) app_toast("A stick can have up to %d systems.", MULTI_MOST);
}

/* The arguments of the read `media_info` for the next file that nobody read yet. NULL: none. malloc */
char *dk_multi_args(WriteAsk *a) {
    const char *file = NULL;
    if (a->op == WRITE_USB_WINDOWS) file = a->file[0] && !a->usb.known ? a->file : NULL;
    else { int i = multi_next(&a->multi); if (i >= 0) file = a->multi.item[i].file; }
    char *q = file ? image_quote(file) : NULL, *args = q ? malloc(strlen(q) + 16) : NULL;
    if (args) sprintf(args, "{\"file\":%s}", q);
    free(q);
    return args;
}
void dk_multi_info(WriteAsk *a, const JsonNode *done) { if (a->op == WRITE_USB_WINDOWS) usbwin_info(&a->usb, done); else multi_info(&a->multi, done); }

static void files_pick(WriteAsk *a) {
    wchar_t **v = NULL;
    int n = shell_pick_files(NULL, a->op == WRITE_USB_WINDOWS ? L"Choose the ISO file of Windows" : L"Choose ISO files", &v);
    for (int i = 0; i < n; i++) {
        char *f = i && a->op == WRITE_USB_WINDOWS ? NULL : u8_dup_w(v[i]);
        if (f) dk_multi_file(a, f);
        free(f);
        free(v[i]);
    }
    free(v);
}

static void sticks_body(WriteAsk *a, bool *all) {
    static const int gb[] = { 0, 4, 8, 16, 32 };
    static const char *const sizes[] = { "None", "4 GB", "8 GB", "16 GB", "32 GB" };
    WriteMulti *m = &a->multi;
    int gone = -1;
    char line[400], z[32];
    head("Systems");
    if (!m->n) para("Add the ISO files of Windows and Linux. The stick shows a menu with all of them.", L.muted);
    bare_column(.width = BARE_GROW, .gap = 8, .a11y = { .role = BARE_ROLE_GROUP, .label = "Systems" }) for (int i = 0; i < m->n; i++) {
        MultiItem *x = &m->item[i];
        const char *no = multi_item_no(m, i);
        bare_column(.id = BARE_IDI("mu_item", (uint32_t)i), .width = BARE_GROW, .padding = 11, .gap = 8, .radius = L.liquid ? 13.0f : 5.0f, .color = L.field, .border = app.high_contrast ? 1.0f : 0, .border_color = L.edge) {
            bare_row(.width = BARE_GROW, .gap = 9, .align = BARE_CENTER) {
                ui_icon(no ? IC_WARN : IC_DOC, 14, no ? L.warn : L.muted);
                bare_column(.width = BARE_GROW, .gap = 2, .clip = true) {
                    text(x->known && x->name[0] ? x->name : leaf_of(x->file), L.font, L.text, false);
                    if (!x->known) snprintf(line, sizeof line, "Reading the file" ELL);
                    else if (no) snprintf(line, sizeof line, "%s", no);
                    else {
                        disk_size_text(x->size, z, sizeof z);
                        snprintf(line, sizeof line, "%.200s", leaf_of(x->file));
                        dk_join(line, sizeof line, z);
                        if (!x->secure) dk_join(line, sizeof line, "Doesn't start with Secure Boot");
                    }
                    dk_label(line);
                }
                if (ui_button(BARE_IDI("mu_gone", (uint32_t)i), 0, "Remove", true, false).clicked) gone = i;
            }
            if (x->known && !no && x->keeps) bare_column(.width = BARE_GROW, .gap = 6) {
                dk_label("Space that keeps your files and settings");
                bare_row(.width = BARE_GROW, .gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = "Space that keeps your files and settings" })
                    for (int k = 0; k < countof(gb); k++) if (dk_chip(BARE_IDI("mu_keep", (uint32_t)(i * 16 + k)), sizes[k], sizes[k], x->keep_gb == gb[k], true, 0)) x->keep_gb = gb[k];
            }
        }
    }
    if (ui_button(BARE_ID("mu_add"), IC_ADD, "Add files" ELL, m->n < MULTI_MOST, false).clicked) files_pick(a);
    if (gone >= 0) multi_remove(m, gone);
    head("Sticks");
    dk_disks_choice(a, true, all);
    if (m->n) {
        disk_size_text(multi_size(m), z, sizeof z);
        snprintf(line, sizeof line, "The stick needs about %s. It starts PCs with UEFI.", z);
        para(line, L.muted);
    }
}

static void windows_body(WriteAsk *a, bool reading) {
    WriteUsbWin *u = &a->usb;
    char z[32];
    head("File");
    bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
        bare_column(.width = BARE_GROW, .gap = 2, .clip = true) {
            text(a->file[0] ? leaf_of(a->file) : "The ISO file of Windows from Microsoft", L.font, a->file[0] ? L.text : L.muted, false);
            if (reading) dk_label("Reading the file" ELL);
        }
        if (ui_button(BARE_ID("mu_file"), IC_DOC, "Choose file" ELL, !reading, false).clicked) files_pick(a);
    }
    if (!u->windows) return;
    head("Edition");
    bare_column(.width = BARE_GROW, .gap = 6, .a11y = { .role = BARE_ROLE_GROUP, .label = "Edition" }) for (int i = 0; i < u->n; i++) {
        disk_size_text(u->edition[i].size, z, sizeof z);
        if (dk_choice(BARE_IDI("mu_ed", (uint32_t)i), IC_DRIVE, u->edition[i].name, u->edition[i].size ? z : "", u->on == i, true)) u->on = i;
    }
    head("USB disk");
    dk_disks_choice(a, true, NULL);
    para("This Windows starts from the disk on each PC with UEFI. It doesn't open the disks in the PC, so your files there stay as they are.", L.muted);
    para("Use an SSD in a USB case. Windows is very slow on a usual stick. Windows needs a license on each PC.", L.muted);
}

void dk_multi_body(WriteAsk *a, bool reading, bool *all) { if (a->op == WRITE_USB_WINDOWS) windows_body(a, reading); else sticks_body(a, all); }
