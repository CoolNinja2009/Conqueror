/* theme.c: see theme.h. */
#include "theme.h"
#include "command_icons.h"
#include "json.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))

static const char *const colour_names[TC_COUNT] = {
#define X(id, name) name,
    THEME_COLOURS(X)
#undef X
};
static const struct { const char *name; float lo, hi; } numbers[TN_COUNT] = {
#define X(id, name, lo, hi) { name, (float)(lo), (float)(hi) },
    THEME_NUMBERS(X)
#undef X
};
static const struct { const char *name, *choices; } parts[TP_COUNT] = {
#define X(id, name, choices) { name, choices },
    THEME_PARTS(X)
#undef X
};
static const char *const bases[] = { "liquid", "normal", "nexus" };
static const char *const modes[] = { "both", "dark", "light" };
static const struct { const char *name; uint32_t code; } icon_names[] = {
    { "back", IC_BACK }, { "forward", IC_FORWARD }, { "up", IC_UP }, { "refresh", IC_REFRESH }, { "search", IC_SEARCH },
    { "home", IC_HOME }, { "add", IC_ADD }, { "cut", IC_CUT }, { "copy", IC_COPY }, { "paste", IC_PASTE },
    { "rename", IC_RENAME }, { "share", IC_SHARE }, { "delete", IC_DELETE }, { "sort", IC_SORT }, { "view", IC_VIEW },
    { "more", IC_MORE }, { "arrow_right", IC_CHEVRON_R }, { "arrow_down", IC_CHEVRON_D }, { "close", IC_CLOSE },
    { "pin", IC_PIN }, { "folder", IC_FOLDER }, { "document", IC_DOC }, { "drive", IC_DRIVE }, { "pc", IC_PC },
    { "network", IC_NETWORK }, { "list", IC_LIST }, { "tiles", IC_TILES }, { "preview", IC_PREVIEW },
    { "terminal", IC_CMD }, { "info", IC_INFO }, { "warning", IC_WARN }, { "lock", IC_LOCK }, { "check", IC_CHECK },
    { "desktop", IC_DESKTOP }, { "download", IC_DOWNLOAD }, { "pictures", IC_PICTURES }, { "music", IC_MUSIC },
    { "video", IC_VIDEO }, { "eye", IC_EYE }, { "link", IC_LINK }, { "open", IC_OPEN }, { "star", IC_STAR },
    { "play", IC_PLAY }, { "history", IC_HISTORY }, { "settings", IC_SETTINGS }, { "archive", IC_ZIP },
};

uint32_t theme_icon_code(const char *name) {
    for (int i = 0; name && i < COUNT(icon_names); i++) if (!strcmp(name, icon_names[i].name)) return icon_names[i].code;
    return 0;
}

void theme_init(Theme *t) {
    memset(t, 0, sizeof *t);
    for (int i = 0; i < TP_COUNT; i++) t->part[i] = -1;
}

void theme_issue(ThemeIssues *is, bool error, const char *where, const char *fmt, ...) {
    if (!is) return;
    if (error) is->errors++;
    ThemeIssue *i = NULL;
    if (is->count < COUNT(is->at)) i = &is->at[is->count++];
    else for (int k = COUNT(is->at) - 1; error && !i && k >= 0; k--) if (!is->at[k].error) i = &is->at[k];   /* an error goes before a warning */
    if (!i) return;
    i->error = error;
    snprintf(i->where, sizeof i->where, "%s", where);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(i->text, sizeof i->text, fmt, ap);
    va_end(ap);
}

const char *theme_part_name(ThemePartId id) { return parts[id].name; }

int theme_part_choice(ThemePartId id, int n, char *out, size_t cap) {
    int count = 0;
    if (cap) out[0] = 0;
    for (const char *p = parts[id].choices;; count++) {
        const char *bar = strchr(p, '|');
        size_t len = bar ? (size_t)(bar - p) : strlen(p);
        if (count == n && len < cap) { memcpy(out, p, len); out[len] = 0; }
        if (!bar) return count + 1;
        p = bar + 1;
    }
}

bool theme_id_ok(const char *id) {
    size_t n = id ? strlen(id) : 0;
    if (n < 2 || n >= THEME_ID_MAX || id[0] == '-') return false;
    return strspn(id, "abcdefghijklmnopqrstuvwxyz0123456789-") == n;
}

/* The words that Windows keeps for devices cannot be a file name, so an id never is one of them. */
static bool device_name(const char *s) {
    static const char *const plain[] = { "con", "prn", "aux", "nul" };
    for (int i = 0; i < COUNT(plain); i++) if (!strcmp(s, plain[i])) return true;
    return (!strncmp(s, "com", 3) || !strncmp(s, "lpt", 3)) && s[3] >= '0' && s[3] <= '9' && !s[4];
}

void theme_id_from_name(const char *name, char *out, size_t cap) {
    size_t n = 0;
    for (const unsigned char *p = (const unsigned char *)name; *p && n + 1 < cap && n + 1 < THEME_ID_MAX; p++) {
        int c = *p >= 'A' && *p <= 'Z' ? *p + 32 : *p;
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) out[n++] = (char)c;
        else if (n && out[n - 1] != '-') out[n++] = '-';
    }
    while (n && out[n - 1] == '-') n--;
    out[n] = 0;
    if (n < 2 || device_name(out)) snprintf(out, cap, "theme");
}

/* ---- read ---------------------------------------------------------------------------------------------------- */

static int hex(char c) {
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* #RGB, #RRGGBB or #RRGGBBAA */
static bool read_colour(const char *s, ThemeColour *c) {
    size_t n = s && s[0] == '#' ? strlen(s + 1) : 0;
    if (n != 3 && n != 6 && n != 8) return false;
    int v[8];
    for (size_t i = 0; i < n; i++) if ((v[i] = hex(s[i + 1])) < 0) return false;
    if (n == 3) *c = (ThemeColour){ (uint8_t)(v[0] * 17), (uint8_t)(v[1] * 17), (uint8_t)(v[2] * 17), 255 };
    else *c = (ThemeColour){ (uint8_t)(v[0] * 16 + v[1]), (uint8_t)(v[2] * 16 + v[3]), (uint8_t)(v[4] * 16 + v[5]),
                             n == 8 ? (uint8_t)(v[6] * 16 + v[7]) : 255 };
    return true;
}

static void where_is(char *out, size_t cap, const char *group, const char *key) { snprintf(out, cap, "%s.%s", group, key); }

static const JsonNode *object(const JsonNode *root, const char *key, ThemeIssues *is) {
    const JsonNode *o = json_get(root, key);
    if (o && o->type != JSON_OBJECT) { theme_issue(is, true, key, "This must be an object: { ... }"); return NULL; }
    return o;
}

static void read_colours(const JsonNode *root, const char *group, ThemeColours *out, ThemeIssues *is) {
    const JsonNode *o = object(root, group, is);
    for (const JsonNode *m = o ? o->child : NULL; m; m = m->next) {
        char where[64];
        where_is(where, sizeof where, group, m->key);
        int id = 0;
        while (id < TC_COUNT && strcmp(m->key, colour_names[id])) id++;
        if (id == TC_COUNT) { theme_issue(is, false, where, "There is no color with this name, so it has no effect."); continue; }
        ThemeColour c;
        if (!read_colour(json_str(m), &c)) { theme_issue(is, true, where, "Write a color as #RRGGBB or #RRGGBBAA."); continue; }
        out->has[id] = true;
        out->c[id] = c;
    }
}

static void read_text(const JsonNode *root, const char *key, char *out, size_t cap, bool needed, ThemeIssues *is) {
    const JsonNode *n = json_get(root, key);
    const char *s = json_str(n);
    if (!s) {
        if (n || needed) theme_issue(is, true, key, n ? "This must be a text." : "This line is missing.");
        return;
    }
    if (strlen(s) >= cap || n->length != strlen(s)) { theme_issue(is, true, key, "This text is too long. The limit is %d bytes.", (int)cap - 1); return; }
    if (needed && !s[0]) theme_issue(is, true, key, "This text is empty.");
    for (const char *p = s; *p; p++) if ((unsigned char)*p < 32) { theme_issue(is, true, key, "This text has a control character."); return; }
    snprintf(out, cap, "%s", s);
}

static int read_word(const JsonNode *root, const char *key, const char *const *words, int n, ThemeIssues *is) {
    const JsonNode *v = json_get(root, key);
    if (!v) return 0;
    const char *s = json_str(v);
    for (int i = 0; s && i < n; i++) if (!strcmp(s, words[i])) return i;
    theme_issue(is, true, key, "Use one of these: %s, %s, %s.", words[0], words[1], words[2]);
    return 0;
}

/* A plain file name with a font extension: a theme never names a folder. */
static bool font_ok(const char *s) {
    size_t n = strlen(s);
    if (!n) return true;
    if (strpbrk(s, "\\/:*?\"<>|") || n < 5) return false;
    const char *e = s + n - 4;
    return !strcmp(e, ".ttf") || !strcmp(e, ".otf") || !strcmp(e, ".ttc");
}

static bool known(const char *key) {
    static const char *const keys[] = { "$schema", "conqueror_theme", "id", "name", "author", "version", "description", "base",
                                        "mode", "colors", "dark", "light", "sizes", "parts", "gradient", "fonts", "icons" };
    for (int i = 0; i < COUNT(keys); i++) if (!strcmp(key, keys[i])) return true;
    return false;
}

bool theme_parse(const char *text, size_t len, Theme *t, ThemeIssues *is) {
    ThemeIssues own = { 0 };
    if (!is) is = &own;
    memset(is, 0, sizeof *is);
    theme_init(t);
    if (len >= 3 && !memcmp(text, "\xEF\xBB\xBF", 3)) { text += 3; len -= 3; }
    if (len > THEME_FILE_MAX) { theme_issue(is, true, "file", "The file is larger than 128 KB."); return false; }
    JsonNode *root = json_parse(text, len);
    if (!root || root->type != JSON_OBJECT) {
        theme_issue(is, true, "file", "This is not correct JSON. Look for a missing comma, quote or bracket.");
        json_free(root);
        return false;
    }
    double format = json_get_num(root, "conqueror_theme", 0);
    if (format < 1 || format != floor(format)) theme_issue(is, true, "conqueror_theme", "Write the format number: \"conqueror_theme\": 1.");
    else if (format > THEME_FORMAT) theme_issue(is, true, "conqueror_theme", "This theme needs a newer Conqueror (format %.0f).", format);
    if (is->errors) { json_free(root); return false; }

    for (const JsonNode *m = root->child; m; m = m->next)
        if (!known(m->key)) theme_issue(is, false, m->key, "There is no part with this name, so it has no effect.");
    read_text(root, "name", t->name, sizeof t->name, true, is);
    read_text(root, "id", t->id, sizeof t->id, false, is);
    read_text(root, "author", t->author, sizeof t->author, false, is);
    read_text(root, "version", t->version, sizeof t->version, false, is);
    read_text(root, "description", t->description, sizeof t->description, false, is);
    if (!t->id[0]) theme_id_from_name(t->name, t->id, sizeof t->id);
    else if (!theme_id_ok(t->id) || device_name(t->id)) theme_issue(is, true, "id", "Use 2 to 40 characters: a-z, 0-9 and -.");
    t->base = (ThemeBase)read_word(root, "base", bases, 3, is);
    t->mode = (ThemeMode)read_word(root, "mode", modes, 3, is);
    read_colours(root, "colors", &t->colours[0], is);
    read_colours(root, "dark", &t->colours[1], is);
    read_colours(root, "light", &t->colours[2], is);

    const JsonNode *o = object(root, "sizes", is);
    for (const JsonNode *m = o ? o->child : NULL; m; m = m->next) {
        char where[64];
        where_is(where, sizeof where, "sizes", m->key);
        int id = 0;
        while (id < TN_COUNT && strcmp(m->key, numbers[id].name)) id++;
        if (id == TN_COUNT) { theme_issue(is, false, where, "There is no size with this name, so it has no effect."); continue; }
        if (m->type != JSON_NUMBER || !(m->number >= numbers[id].lo && m->number <= numbers[id].hi)) {
            theme_issue(is, true, where, "Use a number from %g to %g.", numbers[id].lo, numbers[id].hi);
            continue;
        }
        t->has_num[id] = true;
        t->num[id] = (float)m->number;
    }
    o = object(root, "parts", is);
    for (const JsonNode *m = o ? o->child : NULL; m; m = m->next) {
        char where[64], word[32], list[96];
        where_is(where, sizeof where, "parts", m->key);
        int id = 0;
        while (id < TP_COUNT && strcmp(m->key, parts[id].name)) id++;
        if (id == TP_COUNT) { theme_issue(is, false, where, "There is no part with this name, so it has no effect."); continue; }
        const char *s = json_str(m);
        int n = theme_part_choice((ThemePartId)id, 0, word, sizeof word), used = 0;
        list[0] = 0;
        for (int i = 0; i < n; i++) {
            theme_part_choice((ThemePartId)id, i, word, sizeof word);
            if (s && !strcmp(s, word)) t->part[id] = i;
            used += snprintf(list + used, sizeof list - (size_t)used, "%s%s", i ? ", " : "", word);
        }
        if (t->part[id] < 0) theme_issue(is, true, where, "Use one of these: %s.", list);
    }
    const JsonNode *g = json_get(root, "gradient");
    if (g) {
        bool ok = g->type == JSON_ARRAY && g->count == 4;
        for (int i = 0; ok && i < 4; i++) ok = read_colour(json_str(json_at(g, i)), &t->gradient[i]);
        for (int i = 0; i < 4; i++) t->gradient[i].a = 255;   /* nothing is behind it */
        if (!ok) theme_issue(is, true, "gradient", "Write four colors: top left, top right, bottom left, bottom right.");
        t->has_gradient = ok;
    }
    if (t->part[TP_BACKDROP] == 1 && !g && t->base != THEME_NEXUS)
        theme_issue(is, true, "parts.backdrop", "The backdrop is a gradient, so the file needs \"gradient\" with four colors.");
    if (t->base == THEME_NORMAL)
        for (int i = 0; i < TP_COUNT; i++) {
            char where[64];
            bool works = i == TP_SIDEBAR || i == TP_DRIVES || i == TP_TAB_ICONS || i == TP_CRUMBS || i == TP_TILES || i == TP_PREVIEW ||
                         i == TP_FILE_ICONS || i == TP_SIZE_LINES || i == TP_DRAWING;
            where_is(where, sizeof where, "parts", parts[i].name);
            if (t->part[i] >= 0 && !works) theme_issue(is, false, where, "This has no effect with the base \"normal\".");
        }
    if ((o = object(root, "fonts", is)) != NULL) {
        read_text(o, "text", t->text_font, sizeof t->text_font, false, is);
        read_text(o, "display", t->display_font, sizeof t->display_font, false, is);
        if (!font_ok(t->text_font) || !font_ok(t->display_font))
            theme_issue(is, true, "fonts", "Write the file name of an installed font, for example bahnschrift.ttf.");
    }
    o = object(root, "icons", is);
    for (const JsonNode *m = o ? o->child : NULL; m; m = m->next) {
        char where[64];
        where_is(where, sizeof where, "icons", m->key);
        uint32_t from = theme_icon_code(m->key), to = 0;
        const char *s = json_str(m);
        bool ok = s && strlen(s) == 4;
        for (int i = 0; ok && i < 4; i++) { int h = hex(s[i]); ok = h >= 0; to = to * 16 + (uint32_t)(h & 15); }
        if (!from) { theme_issue(is, false, where, "There is no icon with this name, so it has no effect."); continue; }
        if (!ok || to < 0xE000 || to > 0xF8FF) { theme_issue(is, true, where, "Write the code of an icon in Segoe Fluent Icons, for example E8B7."); continue; }
        if (t->icons < THEME_ICONS_MAX) { t->icon[t->icons].from = from; t->icon[t->icons++].to = to; }
    }
    json_free(root);
    return is->errors == 0;
}

/* ---- write --------------------------------------------------------------------------------------------------- */

typedef struct Out { char *p; size_t cap, n; bool full; } Out;

static void put(Out *o, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = o->full ? -1 : vsnprintf(o->p + o->n, o->cap - o->n, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= o->cap - o->n) o->full = true;
    else o->n += (size_t)n;
}

static void put_text(Out *o, const char *key, const char *s) {
    if (!s[0]) return;
    put(o, ",\n  \"%s\": \"", key);
    for (; *s; s++) put(o, *s == '"' || *s == '\\' ? "\\%c" : "%c", *s);
    put(o, "\"");
}

static void put_colour(Out *o, ThemeColour c) {
    if (c.a == 255) put(o, "\"#%02X%02X%02X\"", c.r, c.g, c.b);
    else put(o, "\"#%02X%02X%02X%02X\"", c.r, c.g, c.b, c.a);
}

static void put_colours(Out *o, const char *group, const ThemeColours *c) {
    int n = 0;
    for (int i = 0; i < TC_COUNT; i++) {
        if (!c->has[i]) continue;
        if (!n++) put(o, ",\n  \"%s\": {", group);
        put(o, "%s\n    \"%s\": ", n > 1 ? "," : "", colour_names[i]);
        put_colour(o, c->c[i]);
    }
    if (n) put(o, "\n  }");
}

bool theme_write(const Theme *t, char *out, size_t cap) {
    Out o = { out, cap, 0, false };
    put(&o, "{\n  \"conqueror_theme\": %d", THEME_FORMAT);
    put_text(&o, "id", t->id);
    put_text(&o, "name", t->name);
    put_text(&o, "author", t->author);
    put_text(&o, "version", t->version);
    put_text(&o, "description", t->description);
    put_text(&o, "base", bases[t->base]);
    put_text(&o, "mode", modes[t->mode]);
    put_colours(&o, "colors", &t->colours[0]);
    put_colours(&o, "dark", &t->colours[1]);
    put_colours(&o, "light", &t->colours[2]);
    int n = 0;
    for (int i = 0; i < TN_COUNT; i++)
        if (t->has_num[i]) put(&o, "%s\n    \"%s\": %g", n++ ? "," : ",\n  \"sizes\": {", numbers[i].name, t->num[i]);
    if (n) put(&o, "\n  }");
    n = 0;
    for (int i = 0; i < TP_COUNT; i++) {
        if (t->part[i] < 0) continue;
        char word[32];
        theme_part_choice((ThemePartId)i, t->part[i], word, sizeof word);
        put(&o, "%s\n    \"%s\": \"%s\"", n++ ? "," : ",\n  \"parts\": {", parts[i].name, word);
    }
    if (n) put(&o, "\n  }");
    if (t->has_gradient) {
        put(&o, ",\n  \"gradient\": [");
        for (int i = 0; i < 4; i++) { put(&o, i ? ", " : ""); put_colour(&o, t->gradient[i]); }
        put(&o, "]");
    }
    if (t->text_font[0] || t->display_font[0]) {
        put(&o, ",\n  \"fonts\": {");
        if (t->text_font[0]) put(&o, " \"text\": \"%s\"%s", t->text_font, t->display_font[0] ? "," : "");
        if (t->display_font[0]) put(&o, " \"display\": \"%s\"", t->display_font);
        put(&o, " }");
    }
    n = 0;
    for (int i = 0; i < t->icons; i++)
        for (int k = 0; k < COUNT(icon_names); k++)
            if (icon_names[k].code == t->icon[i].from) {   /* the first name of a code point */
                put(&o, "%s\n    \"%s\": \"%04X\"", n++ ? "," : ",\n  \"icons\": {", icon_names[k].name, (unsigned)t->icon[i].to);
                break;
            }
    if (n) put(&o, "\n  }");
    put(&o, "\n}\n");
    return !o.full;
}

/* ---- use ----------------------------------------------------------------------------------------------------- */

const ThemeColour *theme_colour(const Theme *t, ThemeColourId id, bool dark) {
    const ThemeColours *own = &t->colours[dark ? 1 : 2];
    if (own->has[id]) return &own->c[id];
    return t->colours[0].has[id] ? &t->colours[0].c[id] : NULL;
}

static double channel(double v) { v /= 255; return v <= 0.03928 ? v / 12.92 : pow((v + 0.055) / 1.055, 2.4); }
static double over(int top, double under, int a) { return under + (top - under) * a / 255.0; }

double theme_contrast(ThemeColour text, ThemeColour surface, ThemeColour under) {
    const uint8_t t[3] = { text.r, text.g, text.b }, s[3] = { surface.r, surface.g, surface.b }, u[3] = { under.r, under.g, under.b };
    static const double w[3] = { 0.2126, 0.7152, 0.0722 };
    double a = 0.05, b = 0.05;
    for (int i = 0; i < 3; i++) {
        double back = over(s[i], u[i], surface.a);
        a += w[i] * channel(over(t[i], back, text.a));
        b += w[i] * channel(back);
    }
    return a > b ? a / b : b / a;
}
