/* font.c: the files of installed fonts (plat_font.h), through fontconfig, which the app loads at run time. Without it, the
 * app draws only the text that its own fonts have. */
#include "linux.h"

#include "../plat_font.h"

#include <dlfcn.h>
#include <pthread.h>
#include <strings.h>

#ifdef CONQUEROR_ICON_FONT
__asm__(".pushsection .rodata\n.balign 16\napp_icon_font:\n.incbin \"" CONQUEROR_ICON_FONT "\"\napp_icon_font_end:\n.byte 0\n.popsection\n");
extern const unsigned char app_icon_font[], app_icon_font_end[];
#endif

const void *plat_font_icons(int *size) {
#ifdef CONQUEROR_ICON_FONT
    if (size) *size = (int)(app_icon_font_end - app_icon_font);
    return app_icon_font;
#else
    if (size) *size = 0;
    return NULL;
#endif
}

/* The parts of fontconfig.h that this file needs. */
typedef struct Pattern Pattern;
typedef struct CharSet CharSet;
typedef struct FontSet { int n, cap; Pattern **font; } FontSet;
enum { MATCH_PATTERN = 0, RESULT_MATCH = 0 };

static struct {
    void *lib;
    int (*init)(void);
    Pattern *(*pattern)(void);
    int (*add_int)(Pattern *, const char *, int);
    int (*add_bool)(Pattern *, const char *, int);
    int (*add_str)(Pattern *, const char *, const unsigned char *);
    int (*add_set)(Pattern *, const char *, const CharSet *);
    int (*get_str)(const Pattern *, const char *, int, unsigned char **);
    int (*get_set)(const Pattern *, const char *, int, CharSet **);
    int (*substitute)(void *, Pattern *, int);
    void (*defaults)(Pattern *);
    Pattern *(*match)(void *, Pattern *, int *);
    void (*drop)(Pattern *);
    CharSet *(*set_new)(void);
    int (*set_add)(CharSet *, uint32_t);
    int (*set_has)(const CharSet *, uint32_t);
    void (*set_drop)(CharSet *);
    FontSet *(*fonts)(void *, int);
} F;

static void load(void) {
    void *l = dlopen("libfontconfig.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!l) return;
    const struct { const char *name; void *at; } want[] = {
        { "FcInit", &F.init }, { "FcPatternCreate", &F.pattern }, { "FcPatternAddInteger", &F.add_int },
        { "FcPatternAddBool", &F.add_bool }, { "FcPatternAddString", &F.add_str }, { "FcPatternAddCharSet", &F.add_set },
        { "FcPatternGetString", &F.get_str }, { "FcPatternGetCharSet", &F.get_set }, { "FcConfigSubstitute", &F.substitute },
        { "FcDefaultSubstitute", &F.defaults }, { "FcFontMatch", &F.match }, { "FcPatternDestroy", &F.drop },
        { "FcCharSetCreate", &F.set_new }, { "FcCharSetAddChar", &F.set_add }, { "FcCharSetHasChar", &F.set_has },
        { "FcCharSetDestroy", &F.set_drop }, { "FcConfigGetFonts", &F.fonts },
    };
    for (size_t i = 0; i < sizeof want / sizeof *want; i++) {
        void *p = dlsym(l, want[i].name);
        if (!p) { dlclose(l); return; }
        memcpy(want[i].at, &p, sizeof p);
    }
    if (F.init()) F.lib = l;
}

static bool ready(void) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, load);
    return F.lib != NULL;
}

/* The formats that the app can draw: outlines in TrueType or OpenType files. */
static bool usable(const char *file) {
    const char *e = strrchr(file, '.');
    return e && (!strcasecmp(e, ".ttf") || !strcasecmp(e, ".otf") || !strcasecmp(e, ".ttc"));
}

bool plat_font_file(const PlatChar *name, PlatChar *out, int cap) {
    if (!ready() || cap <= 0) return false;
    char *want = px_u8(name);
    FontSet *all = F.fonts(NULL, 0);
    bool found = false;
    for (int i = 0; want && all && i < all->n && !found; i++) {
        unsigned char *file = NULL;
        if (F.get_str(all->font[i], "file", 0, &file) != RESULT_MATCH || !file) continue;
        const char *leaf = strrchr((char *)file, '/');
        if (leaf && !strcasecmp(leaf + 1, want) && usable(leaf)) found = px_wide_into(out, cap, (char *)file) > 0;
    }
    free(want);
    return found;
}

bool plat_font_for_char(uint32_t c, bool bold, PlatChar *out, int cap) {
    if (!ready() || cap <= 0) return false;
    Pattern *p = F.pattern();
    CharSet *set = F.set_new();
    bool found = false;
    if (p && set) {
        F.set_add(set, c);
        F.add_str(p, "family", (const unsigned char *)"sans-serif");
        F.add_set(p, "charset", set);
        F.add_int(p, "weight", bold ? 180 : 80);
        F.add_bool(p, "scalable", 1);
        F.add_bool(p, "color", 0);
        F.substitute(NULL, p, MATCH_PATTERN);
        F.defaults(p);
        int result = 0;
        Pattern *m = F.match(NULL, p, &result);
        unsigned char *file = NULL;
        CharSet *has = NULL;
        if (m && F.get_str(m, "file", 0, &file) == RESULT_MATCH && F.get_set(m, "charset", 0, &has) == RESULT_MATCH &&
            F.set_has(has, c) && usable((char *)file))
            found = px_wide_into(out, cap, (char *)file) > 0;
        if (m) F.drop(m);
    }
    if (set) F.set_drop(set);
    if (p) F.drop(p);
    return found;
}
