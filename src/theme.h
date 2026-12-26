/* theme.h: the theme file (.cqtheme, docs/theme-sdk/README.md): read, check and write. No Bare, no Win32.
 *
 * A theme starts from a built-in appearance (its base) and changes only what it names: colours for both modes or for
 * dark or light only, sizes, the glass, the picture behind the window, fonts, icons, and the form of the parts of the
 * window. look.c puts these values over the ones of the base. A theme holds data only, never code. */
#ifndef CONQUEROR_THEME_H
#define CONQUEROR_THEME_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define THEME_FORMAT 1
#define THEME_FILE_MAX (128 * 1024)
#define THEME_ID_MAX 41
#define THEME_ICONS_MAX 48

typedef enum ThemeBase { THEME_LIQUID, THEME_NORMAL, THEME_NEXUS } ThemeBase;       /* the order of Appearance */
typedef enum ThemeMode { THEME_MODE_ANY, THEME_MODE_DARK, THEME_MODE_LIGHT } ThemeMode;

/* X(token, name in the file) */
#define THEME_COLOURS(X) \
    X(TEXT, "text") X(MUTED, "muted") X(FAINT, "faint") X(ACCENT, "accent") X(ON_ACCENT, "on_accent") \
    X(WINDOW, "window") X(CHROME, "tab_strip") X(BAR, "toolbar") X(PANEL, "panel") X(SIDE, "sidebar") \
    X(FIELD, "field") X(FIELD_BORDER, "field_border") X(HAIRLINE, "line") X(HOVER, "hover") X(PRESS, "press") \
    X(SEL, "selection") X(SEL_HOVER, "selection_hover") X(SEL_BORDER, "selection_border") \
    X(CARD, "card") X(CARD_HOVER, "card_hover") X(CARD_BORDER, "card_border") X(ACCENT_SOFT, "accent_soft") \
    X(RAIL, "marker") X(TRACK, "meter_track") X(DANGER, "danger") X(WARN, "warning") X(GOOD, "good") \
    X(GLASS, "glass") X(MENU, "menu") X(SEARCH_GLOW, "search_glow") X(SEL_GLOW, "selection_glow") \
    X(DESKTOP, "place_desktop") X(DOWNLOADS, "place_downloads") X(DOCUMENTS, "place_documents") \
    X(PICTURES, "place_pictures") X(MUSIC, "place_music") X(VIDEOS, "place_videos")
typedef enum ThemeColourId {
#define X(id, name) TC_##id,
    THEME_COLOURS(X)
#undef X
    TC_COUNT
} ThemeColourId;

/* X(token, name, smallest, largest) */
#define THEME_NUMBERS(X) \
    X(RADIUS, "panel_radius", 0, 28) X(R_CARD, "card_radius", 0, 24) X(R_CONTROL, "control_radius", 0, 18) \
    X(R_CHIP, "chip_radius", 0, 14) X(ROW, "row_height", 20, 56) X(SIDE_ROW, "sidebar_row_height", 20, 56) \
    X(FONT, "text_size", 10, 18) X(CAPTION, "caption_size", 10, 16) X(TITLE, "title_size", 14, 32) \
    X(SHADOW, "shadow", 0, 2) X(BLUR, "glass_blur", 0, 40) X(REFRACTION, "glass_refraction", 0, 1) \
    X(DISPERSION, "glass_dispersion", 0, 1) X(SHINE, "glass_shine", 0, 2) X(SPEED, "motion_speed", 0.5, 2) \
    X(CORNERS, "corner_limit", 0, 28)
typedef enum ThemeNumberId {
#define X(id, name, lo, hi) TN_##id,
    THEME_NUMBERS(X)
#undef X
    TN_COUNT
} ThemeNumberId;

/* X(token, name, the choices with | between them). Choice 0 is the form of Liquid. */
#define THEME_PARTS(X) \
    X(SIDEBAR, "sidebar", "left|right") X(DRIVES, "drives", "meter|gauge") X(BRAND, "app_name", "show|hide") \
    X(TABS, "tab_shape", "round|square") X(TAB_ICONS, "tab_icons", "pictures|lines") \
    X(HEADER, "header", "title|path") X(CRUMBS, "path_marks", "arrows|nodes") X(TILES, "tiles", "icons|cards") \
    X(DOCK, "dock", "full|short|hide") X(STATUS, "status_line", "hide|show") X(PREVIEW, "preview", "plain|inspect") \
    X(BACKDROP, "backdrop", "desktop|gradient|solid") X(RAIL, "icon_rail", "hide|show") \
    X(DENSITY, "density", "normal|compact") X(SURFACES, "surfaces", "panels|sheet") \
    X(FILE_ICONS, "file_icons", "pictures|lines") X(SIZE_LINES, "size_lines", "hide|show") \
    X(DRAWING, "drawing", "card|processor")
typedef enum ThemePartId {
#define X(id, name, choices) TP_##id,
    THEME_PARTS(X)
#undef X
    TP_COUNT
} ThemePartId;

typedef struct ThemeColour { uint8_t r, g, b, a; } ThemeColour;
typedef struct ThemeColours { bool has[TC_COUNT]; ThemeColour c[TC_COUNT]; } ThemeColours;

typedef struct Theme {
    char id[THEME_ID_MAX], name[81], author[81], version[25], description[301];
    ThemeBase base;
    ThemeMode mode;                           /* DARK or LIGHT: the theme has this mode only */
    ThemeColours colours[3];                  /* [0] both modes, [1] dark, [2] light */
    bool has_num[TN_COUNT];
    float num[TN_COUNT];
    int part[TP_COUNT];                       /* a choice, or -1: as in the base */
    bool has_gradient;
    ThemeColour gradient[4];                  /* top left, top right, bottom left, bottom right */
    char text_font[64], display_font[64];     /* a file name in the fonts folder of the system, or "" */
    struct { uint32_t from, to; } icon[THEME_ICONS_MAX];   /* code points of the icon font */
    int icons;
} Theme;

typedef struct ThemeIssue { bool error; char where[64], text[160]; } ThemeIssue;
typedef struct ThemeIssues { ThemeIssue at[24]; int count, errors; } ThemeIssues;

void theme_init(Theme *t);                    /* Liquid with no change */
/* Reads a file. False when it has an error: *t is then not usable. Warnings (an unknown name) do not stop it. */
bool theme_parse(const char *text, size_t len, Theme *t, ThemeIssues *issues);
/* The file text of a theme, NUL-terminated. False: it does not fit. */
bool theme_write(const Theme *t, char *out, size_t cap);
void theme_issue(ThemeIssues *issues, bool error, const char *where, const char *fmt, ...);

/* The colour of a token in a mode: the mode's own one, else the one for both. NULL: the theme does not name it. */
const ThemeColour *theme_colour(const Theme *t, ThemeColourId id, bool dark);
/* "My theme!" -> "my-theme". Never empty. */
void theme_id_from_name(const char *name, char *out, size_t cap);
bool theme_id_ok(const char *id);
const char *theme_part_name(ThemePartId id);
int  theme_part_choice(ThemePartId id, int n, char *out, size_t cap);   /* the word of choice n; returns the number of choices */
/* The WCAG contrast of a text on a surface that is on a solid colour (1 to 21). */
double theme_contrast(ThemeColour text, ThemeColour surface, ThemeColour under);
/* The code point of an icon name ("folder"), or 0. */
uint32_t theme_icon_code(const char *name);

#endif
