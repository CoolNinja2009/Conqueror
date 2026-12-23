/* ui_disks_guide.c: the guides on the page Tools of the Disks view (docs/plans/m24-disk-suite.md, features 89 and 227).
 *
 * A guide is a list of steps in the order that keeps the files of the user safe. A step tells why it comes now, and its button opens
 * the sheet or the view that does it. The guide itself changes nothing. The marks of the steps stay in the database, because a guide can go
 * over a restart: the user turns the PC off to change the disks. */
#include "ui_disks_int.h"

#include <stdio.h>
#include <string.h>

#include "db.h"
#include "ui_commands.h"
#include "util.h"
#include "words.h"
#include "plat/plat_launch.h"

#define text(...) dk_text(__VA_ARGS__)
#define para(...) dk_para(__VA_ARGS__)

enum { STEPS = 7, ON_NONE = 0, ON_SYSTEM, ON_DRIVE };        /* the disk of the system, or its drive, is the selection for the command */
typedef struct GuideStep { const char *name, *line, *button; int cmd, on; } GuideStep;
typedef struct Guide {
    const char *word, *name, *line;
    uint32_t glyph;
    GuideStep step[STEPS];
} Guide;

#ifdef _WIN32
#define SYS "Windows"
#define SYS_DRIVE "C:"
#else
#define SYS "Linux"
#define SYS_DRIVE "the system drive"
#endif
enum { GO_RESET = -1, GO_NEW_SSD = -2 };                     /* a step without a command */



static const Guide guides[] = {
    { "ssd", "Move " SYS " to a new SSD", "Clone, change the disks, start", IC_COPY, {
        { "Save your most important files on another drive", "The clone only reads this disk. But a copy on a third drive helps when one of the two disks fails today.", "Copy" ELL, UC_DISKS_COPY, ON_NONE },
        { "Connect the new SSD", "Use a free slot in the PC or a USB case. The clone erases everything on the new SSD, so look at what is on it first.", "Show disks", UC_DISKS, ON_NONE },
        { "Look at the health of both disks", "If this disk has bad sectors, use the guide for a failing disk.", "Show health", UC_DISKS_HEALTH, ON_SYSTEM },
        { "Clone the disk of " SYS, "Conqueror shows a plan first. The new SSD can be smaller when your files fit on it.", "Clone" ELL, UC_DISKS_CLONE, ON_SYSTEM },
        { "Turn off the PC and change the disks", "Put the new SSD in the place of the old disk. If both stay connected, select the new SSD in the boot menu of the PC.", NULL, 0, ON_NONE },
        { "Keep the old disk for some weeks", "It is your backup. Erase it only after " SYS " and all your apps work from the new SSD.", NULL, 0, ON_NONE } } },
    { "failing", "Save a failing disk", "Get your files off it, in the right order", 0xEB51, {
        { "Stop all other work on the disk", "Each read and write can be the last one. Don't repair the file system and don't defragment.", NULL, 0, ON_NONE },
        { "Copy the files that you need most", "Start with the folders that you have nowhere else. Conqueror continues after a file that it can't read, and lists it at the end.", "Copy" ELL, UC_DISKS_COPY, ON_NONE },
        { "Rescue the full disk into an image", "Conqueror reads the good areas first and the difficult ones at the end. You can stop and continue, and take files from the image later.", "Rescue" ELL, UC_DISKS_RESCUE, ON_NONE },
        { "Look at its health", "The values tell how much time you have. Do this after the copies, not before.", "Show health", UC_DISKS_HEALTH, ON_NONE },
        { "Replace the disk", "Put your files or the image on a new disk. Don't use the old disk again, also when it seems to work.", "Show images", UC_DISKS_IMAGES, ON_NONE } } },
    { "full", "Make space on " SYS_DRIVE, "From the easy steps to the large ones", IC_DRIVE, {
        { "Find caches and old files", "Conqueror shows them first. What you clean goes to the " W_BIN ".", "Find space", UC_DISKS_CLEAN, ON_DRIVE },
        { "Look at the largest files", "Tree shows what uses the space. Videos and old downloads are often in the first places.", "Open Tree", UC_DISKS_LARGEST, ON_DRIVE },
        { "Empty the " W_BIN, "Files in it still use space.", "Show it", UC_RECYCLE, ON_NONE },
        { "Take space from another partition", "This works when the disk has free space, or a neighbor partition that isn't full.", "Give more space" ELL, UC_DISKS_SPACE, ON_DRIVE },
        { "Move to a larger SSD", "When nothing is left to remove, a larger disk is the lasting way.", "Open the guide", GO_NEW_SSD, ON_NONE } } },
    { "practice", "Practice on a virtual disk", "Learn the tools without your real disks", 0xE7FC, {
        { "Make a virtual disk", "It's a file that behaves like a disk. 10 GB are enough, and the file stays small until you copy something to it.", "New virtual disk" ELL, UC_DISKS_VDISK, ON_NONE },
        { "Open it as a drive", "Open the file on the page Images. The disk then shows in Disks, next to your real ones.", "Show images", UC_DISKS_IMAGES, ON_NONE },
        { "Look at the name before each change", "The virtual disk has its own name and size. Your real disks stay in the list, so select the right one each time.", "Show disks", UC_DISKS, ON_NONE },
        { "Try what you want to learn", "Set it up, make partitions, copy some files to it, then split, move, clone or erase. A virtual disk can't show health, bad sectors or the erase command of a disk.", "Show disks", UC_DISKS, ON_NONE },
        { "Close it and delete the file", "Eject the disk on the page Images. Then nothing of it is left but the file.", "Show images", UC_DISKS_IMAGES, ON_NONE } } },
    { "sale", "Sell or give away this PC", "Keep your files, and leave none behind", 0xE8D7, {
        { "Copy your files to another drive", "Conqueror reads each copy again, so you know that it's complete before the originals go.", "Copy" ELL, UC_DISKS_COPY, ON_NONE },
        { "Save an image of the disk of " SYS, "It helps when you miss a file next month. Keep it on another drive, with a password.", "Save an image" ELL, UC_DISKS_IMAGE, ON_SYSTEM },
        { "Sign out of your accounts", "Do this in your browser, your mail and your games, and remove this PC from your accounts. Some apps count the PCs.", NULL, 0, ON_NONE },
        { "Erase the other disks of the PC", "Conqueror writes over every byte of each disk that isn't the one of " SYS ". You can save a certificate for the buyer.", "Erase" ELL, UC_DISKS_ERASE, ON_NONE },
#ifdef _WIN32
        { "Reset Windows and clean the drive", "Windows can't erase the disk that it runs from. Its own reset can. Choose \"Remove everything\", then turn on \"Clean data\".", "Open Settings", GO_RESET, ON_NONE } } },
#else
        { "Erase the disk of Linux from a stick", "Linux can't erase the disk that it runs from. Start the PC from the rescue stick of Conqueror or an install stick, and erase the disk there.", NULL, 0, ON_NONE } } },
#endif
};

static struct { const Guide *g; int done; double at; } G;
static int marks[5] = { -1, -1, -1, -1, -1 };                    /* the saved marks, read once */
typedef char marks_fit[countof(guides) == countof(marks) ? 1 : -1];

static void key_of(const Guide *g, char *k, size_t cap) { snprintf(k, cap, "disks.guide.%s", g->word); }
static int steps_of(const Guide *g) { int n = 0; while (n < STEPS && g->step[n].name) n++; return n; }
static int count_of(int done, int n) { int k = 0; for (int i = 0; i < n; i++) k += done >> i & 1; return k; }
static int marks_of(const Guide *g) {
    char k[64];
    int *m = &marks[g - guides];
    key_of(g, k, sizeof k);
    if (*m < 0) *m = dk_sample() ? 0 : (int)db_get_int(k, 0) & ((1 << steps_of(g)) - 1);
    return *m;
}
static void marks_set(int done) {
    char k[64];
    key_of(G.g, k, sizeof k);
    G.done = marks[G.g - guides] = done;
    if (!dk_sample()) db_set_int(k, done);
}

bool dk_guide_open(void) { return G.g != NULL; }
void dk_guide_show(const char *word) {
    for (int i = 0; i < countof(guides); i++) if (word && !strcmp(guides[i].word, word)) {
        G.g = &guides[i];
        G.done = marks_of(G.g);
        G.at = bare_time();
        if (count_of(G.done, steps_of(G.g)) == steps_of(G.g)) marks_set(0);      /* a guide that was finished starts again */
    }
}

/* Selects the disk of the system, so the command of the step works on it. */
static void select_system(void) {
    const DiskList *l = dk_list();
    for (int i = 0; l && i < l->count; i++) {
        const DiskInfo *d = &l->disks[i];
        if (!d->system) continue;
        const DiskPartInfo *best = NULL;
        for (int k = 0; k < d->n_parts; k++) if (d->parts[k].system && d->parts[k].mount[0] && (!best || d->parts[k].length > best->length)) best = &d->parts[k];
        for (int k = 0; !best && k < d->n_parts; k++) if (d->parts[k].mount[0]) best = &d->parts[k];
        dk_pick(i, best ? best->start : 0);
        return;
    }
}

static void step_go(const GuideStep *s) {
    if (s->cmd == GO_NEW_SSD) { dk_guide_show("ssd"); return; }
#ifdef _WIN32
    if (s->cmd == GO_RESET) { if (!dk_sample() && !plat_launch_open(L"ms-settings:recovery", NULL)) app_toast("Couldn't open Settings."); return; }
#endif
    if (s->on != ON_NONE) select_system();
    G.g = NULL;                                              /* the sheet of the step takes its place. The tile shows how far the guide is */
    if (s->cmd == UC_DISKS) dk_page(DK_DISKS); else ui_cmd(s->cmd, active_tab());
}

void dk_guide_sheet(bool esc) {
    const Guide *g = G.g;
    int n = steps_of(g), now = 0, all = count_of(G.done, n);
    const GuideStep *go = NULL;
    bool close = esc, armed = bare_time() - G.at > 0.25;
    char line[400];
    while (now < n && G.done >> now & 1) now++;
    float most = app.win.y - 220;
    SHEET("dg_sheet", g->name, 640.0f) {
        bare_row(.width = BARE_GROW, .gap = 11, .align = BARE_CENTER) {
            ui_icon(g->glyph, 18, L.accent);
            bare_row(.width = BARE_GROW, .clip = true) text(g->name, 17, L.text, true);
            snprintf(line, sizeof line, "%d of %d", all, n);
            text(line, 12.5f, L.muted, false);
        }
        bare_column(.id = BARE_ID("dg_steps"), .width = BARE_GROW, .gap = 4, .max_height = most < 200 ? 200 : most, .scroll = BARE_SCROLL_Y, .a11y = { .role = BARE_ROLE_LIST, .label = "Steps" }) {
            for (int i = 0; i < n; i++) {
                const GuideStep *s = &g->step[i];
                bool done = G.done >> i & 1, was = done;
                bare_row(.id = BARE_IDI("dg_step", (uint32_t)i), .width = BARE_GROW, .gap = 12, .align = BARE_CENTER, .pad = { 9, 12, 9, 12 }, .radius = L.liquid ? 14.0f : 5.0f, .color = i == now ? L.field : BARE_CLEAR,
                         .animate = L.fast) {
                    bare_column(.width = BARE_GROW, .gap = 3) {
                        dk_check(BARE_IDI("dg_done", (uint32_t)i), s->name, &done);
                        if (!done) bare_row(.width = BARE_GROW, .pad = { 0, 0, 0, 27 }) para(s->line, L.muted);
                    }
                    if (!done && s->button && ui_button(BARE_IDI("dg_go", (uint32_t)i), 0, s->button, true, i == now).clicked && armed) go = s;
                }
                if (done != was) marks_set(done ? G.done | 1 << i : G.done & ~(1 << i));
            }
        }
        bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
            bare_row(.width = BARE_GROW) dk_label(all == n ? "All steps are done." : "Mark each step when it's done. Conqueror remembers the marks.");
            if (ui_button(BARE_ID("dg_close"), 0, all == n ? "Done" : "Close", true, all == n).clicked) close = true;
        }
    }
    if (go) step_go(go); else if (close) G.g = NULL;
}

/* The tiles of the guides, for the page Tools. */
void dk_guide_tiles(float w, int cols) {
    for (int i = 0; i < countof(guides);) bare_row(.width = BARE_GROW, .gap = 8) for (int k = 0; k < cols && i < countof(guides); k++, i++) {
        const Guide *g = &guides[i];
        BareState s = { 0 };
        char line[120], all[400];
        int n = steps_of(g), done = count_of(marks_of(g), n);
        if (done && done < n) snprintf(line, sizeof line, "%d of %d steps are done", done, n); else snprintf(line, sizeof line, "%s", g->line);
        snprintf(all, sizeof all, "%s. %s", g->name, line);
        bare_row(.id = BARE_IDI("dg_tile", (uint32_t)i), .width = w, .height = 58, .pad = { 0, 12, 0, 14 }, .gap = 13, .align = BARE_CENTER, .radius = L.liquid ? 14.0f : 5.0f, .color = L.field, .border = 1,
                 .border_color = app.high_contrast ? L.edge : BARE_CLEAR, .hover = { .color = L.hover }, .focus = { .border_color = L.accent }, .focusable = true, .animate = L.fast,
                 .a11y = { .role = BARE_ROLE_BUTTON, .label = all }) {
            s = bare_this();
            ui_icon(g->glyph, 17, L.accent);
            bare_column(.width = BARE_GROW, .gap = 2, .clip = true) {
                text(g->name, L.font, L.text, true);
                text(line, 12, L.muted, false);
            }
        }
        if (s.clicked || (s.focused && (bare_key_pressed(BARE_KEY_ENTER) || bare_key_pressed(BARE_KEY_SPACE)))) dk_guide_show(g->word);
    }
}
