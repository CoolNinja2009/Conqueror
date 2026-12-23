/* ui_storage_int.h: what ui_storage.c and ui_storage_big.c share. */
#ifndef CONQUEROR_UI_STORAGE_INT_H
#define CONQUEROR_UI_STORAGE_INT_H

#include "gitlog.h"
#include "ui_storage.h"
#include "ui_storage_draw.h"

enum { SR_DAY, SR_WEEK, SR_MONTH, SR_3M, SR_6M, SR_YEAR, SR_ALL, SR_COUNT };
extern const char *const sg_range_name[SR_COUNT];

typedef struct SgView {                 /* one graph: the strip, or the large view */
    StoreKind kind;                     /* STORE_NONE: no place yet */
    wchar_t *path;
    StoreInfo in;                       /* in.data: a reference */
    uint64_t rev;
    bool set;                           /* the range was applied to this place */
    TlAxis ax;
    int range;
    bool custom;
    double now, tmin, tmax, first;      /* first: the first point. tmax can be later than now (the forecast) */
    BareRect rect;                      /* the box of the plot, in the last frame */
    float x0, xw, top, base;            /* the time scale and the plot in it */
    bool hover, down, drag, drag_end, kact;
    float down_x, last_x;
    double last_t, still_t;
    double cur;                         /* the time at the cursor, or of the keyboard */
    StBucket hit;                       /* the step at the cursor */
    const StoreData *hit_data;
    StStep hit_step;
    double ymax, ymin;                  /* the scale on the screen: it moves to the one of the view */
    double yhi, ylo;
    SgCanvas cv;
} SgView;

typedef enum SgMenu { SM_NONE, SM_CHOOSE, SM_RANGE, SM_PLOT, SM_MORE, SM_FILE, SM_FOLDER, SM_PERIOD } SgMenu;

extern SgView sg_strip, sg_big;

float  sg_clamp(float v, float a, float b);
int    sg_utc_off(void);
void   sg_place(SgView *v, StoreKind kind, const wchar_t *path);
void   sg_pull(SgView *v);              /* the newest data, and the limits of the time axis */
void   sg_free_view(SgView *v);
void   sg_set_range(SgView *v, int range, float secs);
void   sg_range_text(const SgView *v, char *out, int cap);
void   sg_name(StoreKind kind, const wchar_t *path, char *out, int cap);
double sg_time(const SgView *v, float x);     /* x from the left of the box */
float  sg_x(const SgView *v, double t);
float  sg_y(const SgView *v, double bytes);
BareColor sg_color(const SgView *v);          /* the colour of the total: how full a drive is, else the accent */
BareColor sg_hue(int i);                      /* the fixed colours of the parts, 0 to 7; other: gray */
BareColor sg_grow(void);                      /* growth, and shrinking */
BareColor sg_shrink(void);
void   sg_scale(SgView *v, double lo, double hi);   /* moves the scale to lo..hi */
void   sg_total(SgView *v, float width, bool future);      /* the area and the line of the used space */
void   sg_wheel(SgView *v, BareState s);
void   sg_hit(SgView *v);               /* the step at v->cur */
void   sg_card(SgView *v, float y);     /* the card under or over the graph */
void   sg_labels(SgView *v, float y);
void   sg_step_text(char *out, int cap, int64_t t0, StStep step);      /* "Wed, Dec 23" */
void   sg_count(char *out, int cap, uint64_t n);                       /* "142,508" */
void   sg_delta(char *out, int cap, double d);                         /* "+35 GB" */
bool   sg_chip(BareId id, uint32_t icon, const char *label, bool arrow, bool on, BareRect *rect);
void   sg_menu_open(SgMenu m, float x, float y, SgView *v, const wchar_t *path, int64_t at);
bool   ui_storage_menu_shown(void);
const wchar_t *sg_item(const StScan *s, int i, wchar_t *out, int cap);   /* the path of an item, NULL when it does not fit */

/* ui_storage_big.c */
extern struct SgBig {
    bool on;
    float p;                            /* the motion: 0 closed, 1 open */
    BareRect from;
    bool sel;                           /* a period is selected */
    double t0, t1;
    int form, list, step;               /* step: -1 automatic */
    bool fit, future;
    int type, part;                     /* the filter of the file list, -1 for all */
    int dialog;                         /* 0, SD_NOTE or SD_LIMIT */
    char field[160], err[120];
    bool field_focus;
    int64_t note_at;
} sg_b;
enum { SD_NONE, SD_NOTE, SD_LIMIT };
enum { SF_TOTAL, SF_PARTS, SF_TYPES, SF_CHANGES, SF_CALENDAR, SF_COUNT };
enum { SL_LOG, SL_PARTS, SL_TYPES, SL_FILES, SL_COUNT };
extern const char *const sg_type_name[ST_TYPES];
void sg_big_draw(void);
void sg_big_close(bool now);
void sg_big_go(StoreKind kind, const wchar_t *path);     /* another place, with Back to the last one */
bool sg_big_back(void);
void sg_big_select(double t0, double t1);
void sg_big_form(int form);
void sg_big_list(int list, int type, int part);
void sg_big_keep(void);                 /* saves the forms */
void sg_note(int64_t at);               /* opens the field */
void sg_limit(void);
bool sg_export(SgView *v, const wchar_t *to);    /* to: the folder, or NULL to ask for it */
void sg_copy(SgView *v);
void sg_big_quit(void);

#endif
