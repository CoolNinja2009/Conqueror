/* ui_details.c: the Details pane, as in Explorer (View > Show > Details pane, Alt+Shift+P). It sits where the preview
 * pane sits (ui_preview in ui_panels.c) and the two exclude each other. It shows the properties of the selected item:
 * a large icon or picture, the name, the type, and rows of label and value.
 *
 * Most values come from the listing (size, modified time, attributes). The facts of a file (its creation time, the size
 * of a picture, the camera, the length, the pages) come from facts.c and doc_preview.c, which read on a worker. The UI
 * thread never waits: until the facts are there, their rows are not there. The size of a folder comes from sizes.c, from
 * memory. */
#include "app.h"
#include "facts.h"
#include "icons.h"
#include "rpath.h"
#include "sizes.h"
#include "ui_quick.h"
#include "ui_seeds.h"
#include "util.h"
#include "plat/plat_file.h"
#include "pics.h"
#include "ui_pics.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- the rows ------------------------------------------------------------------------------------------- */

static void row(const char *k, const char *v) {
    if (!v || !v[0]) return;
    bare_row(.width = BARE_GROW, .gap = 10) {
        bare_column(.width = 92) {
            bare_text(k, .font = app.font, .size = 12, .color = L.faint, .shadow = L.text_shadow);
        }
        bare_column(.width = BARE_GROW) {
            bare_text(v, .font = app.font, .size = L.font, .color = L.text, .shadow = L.text_shadow);
        }
    }
}

static bool ext_in(const char *x, const char *const *list) {
    for (; *list; list++)
        if (_stricmp(x, *list) == 0) return true;
    return false;
}

static void fact_rows(const Facts *f) {
    for (int i = 0; f && i < f->n; i++) row(f->row[i].label, f->row[i].value);
}

static void attr_text(char *out, int cap, uint32_t a) {
    out[0] = 0;
    int k = 0;
    if (a & FS_ATTR_READONLY) k += snprintf(out + k, (size_t)(cap - k), "Read-only");
    if ((a & FS_ATTR_HIDDEN) && k < cap) k += snprintf(out + k, (size_t)(cap - k), "%sHidden", k ? ", " : "");
    if ((a & FS_ATTR_SYSTEM) && k < cap) k += snprintf(out + k, (size_t)(cap - k), "%sSystem", k ? ", " : "");
    if (!k) snprintf(out, (size_t)cap, "Normal");
}

/* The pane's content, in a column of width w: the item e of tab t (the focus), or the selection, or the folder. */
void ui_details_draw(Tab *t, const FsEntry *e, float w) {
    ui_details_draw_path(t, e, NULL, w);
}

void ui_details_draw_path(Tab *t, const FsEntry *e, const wchar_t *explicit_path, float w) {
    bool tree_mode = explicit_path != NULL && explicit_path[0] != 0;
    bool lists = tree_mode || (t && tab_lists(t));
    int n = tree_mode ? (e ? 1 : 0) : (lists ? t->sel.count : 0);
    if (!tree_mode && n >= 1 && e && !tab_selected(t, e->id)) e = NULL;
    bare_column(.width = w, .height = BARE_GROW, .scroll = BARE_SCROLL_Y, .padding = 18, .gap = 14) {
        if (!lists) {
            bare_column(.width = BARE_GROW, .height = 300, .align = BARE_CENTER, .justify = BARE_CENTER, .gap = 10) {
                ui_icon(IC_INFO, 30, L.faint);
                bare_text("No item to show", .font = app.font, .size = L.font, .color = L.muted, .align = BARE_CENTER,
                          .shadow = L.text_shadow);
            }
        } else if (n > 1) {
            char line[64], sz[32] = "", files[32], dirs[32];
            snprintf(line, sizeof line, "%d items selected", n);
            if (t->sel_files) fmt_size(sz, sizeof sz, t->sel_bytes);
            snprintf(files, sizeof files, "%d", t->sel_files);
            snprintf(dirs, sizeof dirs, "%d", t->sel_dirs);
            bare_stack(.width = BARE_GROW, .height = 128, .align = BARE_CENTER) { ui_icon(IC_INFO, 48, L.faint); }
            bare_text(line, .font = app.font, .size = 16, .weight = BARE_SEMIBOLD, .color = L.text, .shadow = L.text_shadow);
            row("Size", sz);
            row("Files", t->sel_files ? files : NULL);
            row("Folders", t->sel_dirs ? dirs : NULL);
        } else if (!e) {
            char line[64], title[NAME_MAX_U8], loc[ADDR_MAX * 3];
            if (tree_mode) {
                u8_from_w(title, sizeof title, path_leaf(explicit_path), -1);
                u8_from_w(loc, sizeof loc, explicit_path, -1);
                snprintf(line, sizeof line, "Tree view");
            } else {
                int c = tab_count(t);
                snprintf(title, sizeof title, "%s", t->title);
                snprintf(loc, sizeof loc, "%s", t->path_u8);
                snprintf(line, sizeof line, c == 1 ? "1 item" : "%d items", c);
            }
            bare_stack(.width = BARE_GROW, .height = 128, .align = BARE_CENTER) { ui_icon(IC_INFO, 48, L.faint); }
            bare_text(title, .font = app.font, .size = 16, .weight = BARE_SEMIBOLD, .color = L.text, .shadow = L.text_shadow);
            row("Contents", line);
            row("Location", loc);
        } else {
            bool dir = fs_is_dir(e);
            const char *x = e->name + e->ext;
            wchar_t wp[ADDR_MAX];
            char p[ADDR_MAX * 3];
            const wchar_t *copy = NULL;
            if (tree_mode) { wcsncpy(wp, explicit_path, countof(wp) - 1); wp[countof(wp) - 1] = 0; }
            else tab_entry_path(t, e, wp, countof(wp));
            u8_from_w(p, sizeof p, wp, -1);
            bool disk = wp[0] && (tree_mode || (!t->arc && !rpath_is_remote(wp)));
            /* a file whose bytes are not here (a cloud file, a seed): a look at it must not bring them */
            bool online = disk && (e->attrs & (PLAT_ATTR_OFFLINE | PLAT_ATTR_RECALL_ON_OPEN | PLAT_ATTR_RECALL_ON_DATA_ACCESS)) != 0;
            const Facts *facts = disk ? facts_get(wp, e->size, e->mtime, e->attrs) : NULL;
            /* the large picture: a thumbnail of a picture or a video, else the icon */
            bool thumb = !dir && (ui_pic_class_shows(x) || pics_class(x) == PIC_DOC) && disk;
            if (!tree_mode && t->arc) {
                const wchar_t *c = ui_arc_preview_path(t, e);
                thumb = !dir && ui_pic_class_shows(x) && c;
                copy = c;
            }
            float k = bare_pixel_scale();
            int dw = ((int)(128 * k) + 63) / 64 * 64;
            PicClass pc = pics_class(x);
            bool whole = pc == PIC_MADE || pc == PIC_DOC;
            BareImage img = 0;
            if (thumb && !tree_mode && t->arc) ui_copy_picture(copy, dw, whole ? 0 : dw, &img);
            else if (thumb) ui_file_picture(wp, e->size, e->mtime, e->attrs, dw, whole ? 0 : dw, &img);
            bare_stack(.width = BARE_GROW, .height = 128, .align = BARE_CENTER) {
                if (img && whole) ui_pic_whole(img, 200, 128, x, 3);
                else if (img) bare_box(.width = 128, .height = 128, .radius = L.liquid ? 12.0f : 4.0f, .image = img,
                                  .image_fit = BARE_FIT_COVER);
                else {
                    BareImage big = dir ? (tree_mode ? icons_for_folder(wp, 128) : icons_for_entry(t, e, 128)) : 0;
                    if (!big) big = shell_big_icon(e);
                    if (big) bare_box(.width = 128, .height = 128, .image = big);
                    else if (L.lines) ui_icon(ui_line_icon(e), 48, L.muted);
                }
            }
            bare_text(e->name, .font = app.font, .size = 16, .weight = BARE_SEMIBOLD, .color = L.text, .shadow = L.text_shadow);
            row("Type", shell_type_name(e));
            char buf[160];
            if (dir) {
                SizeInfo si;
                if (disk && sizes_get_path(wp, &si) && si.has_total) {
                    fmt_size(buf, sizeof buf, si.bytes);
                    row("Size", buf);
                    sizes_holds_text(&si, buf, sizeof buf);
                    row("Contains", buf);
                }
            } else {
                fmt_size(buf, sizeof buf, e->size);
                row("Size", buf);
                char seed[NAME_MAX_U8 + 80];
                if (disk && ui_seeds_line(wp, seed, sizeof seed)) row("Content", seed);
            }
#ifdef CONQUEROR_DOC_PREVIEW
            const DocPreview *doc = !dir && disk && !online ? ui_doc_preview(wp, e->size, e->mtime) : NULL;
            if (doc) fact_rows(&doc->facts);
#endif
            fact_rows(facts);
            fmt_time(buf, sizeof buf, e->mtime);
            row("Date modified", buf);
            if (facts && facts->created) {
                fmt_time(buf, sizeof buf, facts->created);
                row("Date created", buf);
            }
            attr_text(buf, sizeof buf, e->attrs);
            row("Attributes", buf);
        }
    }
}
