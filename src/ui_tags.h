/* ui_tags.h: tags, color labels, the folder filter and smart folders in the window (docs/plans/m14-tags.md).
 * The data is in tags.c. The commands are rows in ui_commands.c: :tag, :untag, :label, :filter, :smart. */
#ifndef CONQUEROR_UI_TAGS_H
#define CONQUEROR_UI_TAGS_H

#include "app.h"
#include "tags.h"

#define IC_TAG 0xE8EC
#define IC_FILTER 0xE71C

/* Runs the commands UC_TAG, UC_UNTAG, UC_LABEL (on paths), UC_FILTER, UC_FILTER_CLEAR, UC_SMART_SAVE,
 * UC_SMART_OPEN and UC_SMART_REMOVE (argv[0]: the text or the name). Called by ui_cmd_run only. */
bool ui_tags_run(int id, Tab *t, const char *const *argv, int argc, const wchar_t *const *paths, int n);

/* The label and the tags of an item of the list. False: none, or the tab is an archive or a remote folder. */
bool ui_tags_of(Tab *t, const FsEntry *e, TagInfo *out);
BareColor ui_tags_color(int label);
void ui_tags_dot(int label, float size);          /* a colored dot, for a row or a tile */
void ui_tags_cell(const char *tags, float width);  /* the Tags column: the tags as small chips */

/* Settings. The Tags column shows in Details when it is on and one or more items have a tag or a label. */
bool ui_tags_column_shown(void);
bool ui_tags_column_on(void);
void ui_tags_set_column(bool on);
bool ui_tags_typing_filters(void);                /* a letter typed in the list opens the folder filter */
void ui_tags_set_typing_filters(bool on);

/* The folder filter bar of a tab, above its list (ui_files.c). ui_tags_type: a letter typed in the list. */
void ui_tags_filter_bar(Tab *t);
void ui_tags_type(Tab *t, char c);
bool ui_tags_field(BareId focused);               /* the id is a filter field: it takes the keys */

/* Column quick filters: the choices of a column (COL_MODIFIED, COL_TYPE, COL_SIZE, COL_TAGS). term is the filter
 * term ("date:today"). ui_tags_filter_has: the filter text has the term. ui_tags_filter_toggle: puts the term in
 * place of a term with the same key, or takes it out when it is there (through the :filter command). */
typedef struct UiTagChoice { char label[72]; char term[96]; int label_color; } UiTagChoice;
bool ui_tags_column_filters(int col);
int  ui_tags_column_choices(Tab *t, int col, UiTagChoice *out, int max);
bool ui_tags_column_active(const Tab *t, int col);
bool ui_tags_filter_has(const Tab *t, const char *term);
void ui_tags_filter_toggle(Tab *t, const char *term);

/* Puts text (":tag ") in the address bar with the caret at its end. ui_tags_tick: once each frame. */
void ui_tags_prompt(const char *text);
void ui_tags_tick(void);

/* The smart folders in the sidebar (ui_side.c). */
void ui_tags_side(void);

/* Menus (ui_context.c): the quick filters of a column (at the place of ui_ctx_place), the actions of a smart
 * folder. */
void ui_ctx_column(int col);
void ui_ctx_smart(const char *name);

#endif
