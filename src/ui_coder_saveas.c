/* ui_coder_saveas.c: the Save as sheet of the code editor. It asks for a path, and asks again before it replaces a
 * file. ui_coder.c writes the file (coder_save_to), with the safe save of the editor. */
#include "ui_coder.h"
#include "ops.h"
#include "picker.h"
#include "words.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static struct {
    bool on;
    uint32_t doc;
    int then;                       /* what continues after the save */
    char path[ADDR_MAX];
    char seen[ADDR_MAX];            /* the path of the last frame: a change removes the note */
    char note[400];
    bool replace;                   /* the note asks if the file at the path can go */
    wchar_t allowed[ADDR_MAX];      /* the user said yes to this file in the file picker */
    int frames;
    uint32_t seq;
} V;

bool coder_saveas_shown(void) { return V.on; }

/* The folder of the document, else the folder of the tab, else Documents. */
static void start_folder(const CoderDoc *d, wchar_t *out) {
    out[0] = 0;
    if (d->path[0] && !d->copy && path_parent(d->path, out, ADDR_MAX)) return;
    Tab *t = active_tab();
    if (t && t->kind == LOC_DIR && t->path && !t->arc && wcslen(t->path) < ADDR_MAX) { wcscpy(out, t->path); return; }
    wchar_t *w = plat_known_folder(PLAT_FOLDER_DOCUMENTS, 0);
    if (w && wcslen(w) < ADDR_MAX) wcscpy(out, w);
    free(w);
}

void coder_saveas_open(uint32_t uid, int then) {
    CoderDoc d;
    if (!coder_doc(uid, &d) || !d.doc) return;
    wchar_t dir[ADDR_MAX], full[ADDR_MAX], leaf[NAME_MAX_U8];
    coder_show(uid);
    start_folder(&d, dir);
    char name[NAME_MAX_U8 + 8];
    snprintf(name, sizeof name, "%s", d.name);
    if (d.compare) snprintf(name, sizeof name, "Comparison.diff");
    else if (d.untitled && !strrchr(d.name, '.')) snprintf(name, sizeof name, "%s.txt", d.name);
    w_from_u8(leaf, countof(leaf), name, -1);
    if (!path_join(full, ADDR_MAX, dir, leaf)) wcscpy(full, leaf);
    V.on = true;
    V.doc = uid;
    V.then = then;
    u8_from_w(V.path, sizeof V.path, full, -1);
    snprintf(V.seen, sizeof V.seen, "%s", V.path);
    V.note[0] = 0;
    V.replace = false;
    V.allowed[0] = 0;
    V.frames = 0;
    V.seq++;
    app.menu = MENU_NONE;
    bare_focus(0);
}

static void close_sheet(void) {
    V.on = false;
    coder_focus_text();
}

static void note(bool replace, const char *text) {
    V.replace = replace;
    snprintf(V.note, sizeof V.note, "%s", text);
    bare_announce(V.note, true);
}

/* Checks the path of the field, asks before a replace, and saves. */
static void go(void) {
    CoderDoc d;
    if (!coder_doc(V.doc, &d) || !d.doc) { close_sheet(); return; }
    wchar_t typed[ADDR_MAX], joined[ADDR_MAX], full[ADDR_MAX], dir[ADDR_MAX];
    w_from_u8(typed, ADDR_MAX, V.path, -1);
    wchar_t *w = typed;
    size_t n = wcslen(w);
    if (n > 1 && w[0] == L'"' && w[n - 1] == L'"') { w[n - 1] = 0; w++; }
    if (!w[0]) { note(false, "Enter a path."); return; }
    if (plat_has_root(w)) wcscpy(joined, w);
    else {   /* a name: next to the document */
        start_folder(&d, dir);
        if (!dir[0] || !path_join(joined, ADDR_MAX, dir, w)) { note(false, "Enter a full path."); return; }
    }
    if (!path_normalize(full, ADDR_MAX, joined)) { note(false, "That isn't a path."); return; }
    if (ops_check_name(path_leaf(full)) != OPS_NAME_OK) { note(false, W_OS " can't use this file name."); return; }
    char name[NAME_MAX_U8], text[NAME_MAX_U8 + 96];
    u8_from_w(name, sizeof name, path_leaf(full), -1);
    uint32_t a = plat_attrs(full);
    if (a != PLAT_ATTR_INVALID && (a & PLAT_ATTR_DIRECTORY)) {
        snprintf(text, sizeof text, "\"%s\" is a folder. Add a file name.", name);
        note(false, text);
        return;
    }
    if (!path_parent(full, dir, ADDR_MAX) || plat_attrs(dir) == PLAT_ATTR_INVALID) { note(false, "That folder doesn't exist."); return; }
    bool own = d.path[0] && !d.copy && !plat_path_cmp(d.path, full);
    if (a != PLAT_ATTR_INVALID && !own && !V.replace && plat_path_cmp(V.allowed, full) != 0) {
        snprintf(text, sizeof text, "\"%s\" is already in this folder. Replace it?", name);
        note(true, text);
        return;
    }
    int then = V.then;
    uint32_t uid = V.doc;
    V.on = false;   /* the save can open a sheet of its own */
    if (coder_save_to(uid, full, then) != SAVE_DONE) { coder_focus_text(); return; }
    coder_saveas_then(uid, then);
}

bool coder_saveas_run(uint32_t uid, const wchar_t *to) {
    coder_saveas_open(uid, 0);
    if (!V.on) return false;
    u8_from_w(V.path, sizeof V.path, to, -1);
    snprintf(V.seen, sizeof V.seen, "%s", V.path);
    go();
    return true;
}

static void browse(void) {
    wchar_t start[ADDR_MAX], **got = NULL;
    w_from_u8(start, ADDR_MAX, V.path, -1);
    int n = picker_run(L"save", start, L"Save As", NULL, &got);
    if (n < 0) { note(false, "The file picker didn't open. Enter a path here."); return; }
    if (n > 0) {   /* the picker asked before it gave a file that is there */
        u8_from_w(V.path, sizeof V.path, got[0], -1);
        snprintf(V.seen, sizeof V.seen, "%s", V.path);
        if (wcslen(got[0]) < ADDR_MAX) wcscpy(V.allowed, got[0]);
        V.note[0] = 0;
        V.replace = false;
    }
    for (int i = 0; i < n; i++) free(got[i]);
    free(got);
    if (n > 0) go();
}

void coder_saveas_sheet(bool top) {
    CoderDoc d;
    if (!coder_doc(V.doc, &d)) { V.on = false; return; }
    if (top && coder_escape()) { close_sheet(); return; }
    V.frames++;
    if (strcmp(V.path, V.seen) != 0) {
        snprintf(V.seen, sizeof V.seen, "%s", V.path);
        V.note[0] = 0;
        V.replace = false;
    }
    char title[NAME_MAX_U8 + 32];
    snprintf(title, sizeof title, "Save \"%s\" as", d.name);
    int pressed = 0;
    bare_stack(.id = BARE_ID("csa_scrim"), .position = BARE_ABSOLUTE, .width = BARE_GROW, .height = BARE_GROW,
               .a11y = { .role = BARE_ROLE_DIALOG, .label = title }, .align = BARE_CENTER,
               .color = BARE_RGBA(0, 0, 0, L.liquid ? 60 : 110)) {
        bare_column(.id = BARE_IDI("csa_sheet", V.seq), .width = 560, .padding = 22, .gap = 14, .radius = L.liquid ? 26.0f : 8.0f,
                    .glass = L.liquid ? L.glass_menu : (BareGlass){ 0 }, .color = L.liquid ? BARE_CLEAR : L.bar,
                    .border = 1, .border_color = L.edge, .shadow = L.float_shadow, .animate = L.ui) {
            bare_text(title, .font = app.font, .size = 16, .weight = BARE_SEMIBOLD, .color = L.text, .shadow = L.text_shadow);
            bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
                if (V.frames == 2) {   
                    bare_focus(BARE_ID("csa_path"));
                    bare_edit(BARE_ID("csa_path"), BARE_EDIT_SELECT_ALL);
                }
                BareTextStyle ts = { .font = app.font, .size = L.font, .color = L.text };
                BareState f = bare_input(V.path, sizeof V.path, .id = BARE_ID("csa_path"), .text_style = &ts,
                                         .width = BARE_GROW, .caret = L.accent, .label = "Path of the file");
                if (f.submitted && top) pressed = 1;
                if (ui_button(BARE_ID("csa_browse"), IC_FOLDER, "Browse" ELL, true, false).clicked) pressed = 3;
            }
            if (V.note[0]) {
                bare_row(.width = BARE_GROW, .gap = 8, .align = BARE_CENTER) {
                    ui_icon(V.replace ? IC_WARN : IC_INFO, 14, V.replace ? L.warn : L.muted);
                    bare_column(.width = BARE_GROW) {
                        bare_text(V.note, .font = app.font, .size = L.font, .color = L.text, .shadow = L.text_shadow);
                    }
                }
            }
            bare_row(.width = BARE_GROW, .gap = 8, .justify = BARE_END) {
                if (ui_button(BARE_ID("csa_cancel"), 0, "Cancel", true, false).clicked) pressed = 2;
                if (ui_button(BARE_ID("csa_save"), 0, V.replace ? "Replace" : "Save", V.path[0] != 0, true).clicked) pressed = 1;
            }
        }
    }
    if (pressed == 1) go();
    else if (pressed == 2) close_sheet();
    else if (pressed == 3) browse();
}
