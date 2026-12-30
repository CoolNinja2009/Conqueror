/* games.c: the list of installed games and the parsers for the files of the launchers (see games.h). */
#include "games.h"
#include "json.h"
#include "util.h"
#include "plat/plat.h"
#include "plat/plat_hash.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *games_store_name(GameStore s) {
    static const char *const names[GAME_STORES] = { "Steam", "Epic Games", "GOG", "Xbox", "Game folder" };
    return s >= 0 && s < GAME_STORES ? names[s] : "";
}

/* ---- the list ---------------------------------------------------------------------------------------------- */

void games_free_one(Game *g) {
    free(g->id); free(g->name); free(g->dir); free(g->picture); free(g->exe); free(g->mods); free(g->saves);
    free(g->play); free(g->play_args); free(g->remove);
    memset(g, 0, sizeof *g);
}

void games_free(GameList *l) {
    if (!l) return;
    for (int i = 0; i < l->n; i++) games_free_one(&l->v[i]);
    free(l->v);
    free(l);
}

int games_find(const GameList *l, GameStore store, const char *id) {
    if (l && id)
        for (int i = 0; i < l->n; i++)
            if (l->v[i].store == store && !strcmp(l->v[i].id, id)) return i;
    return -1;
}

bool games_add(GameList *l, Game *g) {
    if (!g->id || !g->name || !g->dir || games_find(l, g->store, g->id) >= 0) { games_free_one(g); return false; }
    if (l->n == l->cap) {
        int cap = l->cap ? l->cap * 2 : 32;
        Game *v = realloc(l->v, (size_t)cap * sizeof *v);
        if (!v) { games_free_one(g); return false; }
        l->v = v;
        l->cap = cap;
    }
    l->v[l->n++] = *g;
    memset(g, 0, sizeof *g);
    return true;
}

static char *dup8(const char *s) {
    size_t n = s ? strlen(s) + 1 : 0;
    char *d = s ? malloc(n) : NULL;
    if (d) memcpy(d, s, n);
    return d;
}

GameList *games_copy(const GameList *l) {
    GameList *c = calloc(1, sizeof *c);
    if (!c) return NULL;
    for (int i = 0; l && i < l->n; i++) {
        const Game *a = &l->v[i];
        Game g = *a;   /* the numbers; each string is a new copy */
        g.id = dup8(a->id);
        g.name = dup8(a->name);
        g.picture = dup8(a->picture);
        g.dir = a->dir ? w_dup(a->dir) : NULL;
        g.exe = a->exe ? w_dup(a->exe) : NULL;
        g.mods = a->mods ? w_dup(a->mods) : NULL;
        g.saves = a->saves ? w_dup(a->saves) : NULL;
        g.play = a->play ? w_dup(a->play) : NULL;
        g.play_args = a->play_args ? w_dup(a->play_args) : NULL;
        g.remove = a->remove ? w_dup(a->remove) : NULL;
        games_add(c, &g);
    }
    return c;
}

/* ---- the order and the totals -------------------------------------------------------------------------------- */

static int cmp_name(const Game *a, const Game *b) {
    wchar_t wa[260], wb[260];
    int na = w_from_u8(wa, countof(wa), a->name, -1), nb = w_from_u8(wb, countof(wb), b->name, -1);
    int c = plat_cmp_ci(wa, na, wb, nb);
    return c ? c : a->store != b->store ? (a->store < b->store ? -1 : 1) : strcmp(a->id, b->id);
}

static int cmp_games(const Game *a, const Game *b, GameSort sort) {
    uint64_t x = 0, y = 0;
    if (sort == GAME_SORT_SIZE) { x = a->size_known ? a->size + 1 : 0; y = b->size_known ? b->size + 1 : 0; }
    else if (sort == GAME_SORT_PLAYED) { x = a->played; y = b->played; }
    else if (sort == GAME_SORT_TIME) { x = a->minutes; y = b->minutes; }
    return x > y ? -1 : x < y ? 1 : cmp_name(a, b);
}

static bool matches(const Game *g, const char *filter) {
    const char *store = games_store_name(g->store);
    while (filter && *filter) {
        while (*filter == ' ') filter++;
        int n = (int)strcspn(filter, " ");
        if (n && !u8_contains_ci(g->name, (int)strlen(g->name), filter, n) &&
            !u8_contains_ci(store, (int)strlen(store), filter, n)) return false;
        filter += n;
    }
    return true;
}

int games_order(const GameList *l, GameSort sort, const char *filter, const wchar_t *drive, int *out) {
    int n = 0;
    for (int i = 0; l && i < l->n; i++)
        if (matches(&l->v[i], filter) && (!drive || !drive[0] || !plat_path_cmp(l->v[i].drive, drive))) out[n++] = i;
    for (int gap = n / 2; gap > 0; gap /= 2)          /* a Shell sort: qsort has no argument for the list */
        for (int i = gap; i < n; i++) {
            int x = out[i], k = i;
            for (; k >= gap && cmp_games(&l->v[x], &l->v[out[k - gap]], sort) < 0; k -= gap) out[k] = out[k - gap];
            out[k] = x;
        }
    return n;
}

int games_drives(const GameList *l, GameDrive *out, int max) {
    int n = 0;
    for (int i = 0; l && i < l->n; i++) {
        const Game *g = &l->v[i];
        int k = 0;
        while (k < n && plat_path_cmp(out[k].root, g->drive)) k++;
        if (k == n) {
            if (n == max) continue;
            while (k > 0 && plat_path_cmp(g->drive, out[k - 1].root) < 0) { out[k] = out[k - 1]; k--; }
            memset(&out[k], 0, sizeof out[k]);
            wcscpy(out[k].root, g->drive);
            out[k].offline = g->offline;
            n++;
        }
        out[k].count++;
        if (g->size_known) out[k].bytes += g->size;
        else out[k].unknown++;
    }
    return n;
}

int games_home(const GameList *l, int *out, int max, bool *by_played) {
    *by_played = false;
    for (int i = 0; l && i < l->n; i++) if (l->v[i].played && !l->v[i].offline) *by_played = true;
    int n = 0;
    while (l && n < max) {   /* max is small: select the best one that is not in out */
        int best = -1;
        for (int i = 0; i < l->n; i++) {
            const Game *g = &l->v[i];
            if (g->offline || (*by_played ? !g->played : !g->size_known)) continue;
            bool have = false;
            for (int k = 0; k < n; k++) have |= out[k] == i;
            if (!have && (best < 0 || cmp_games(g, &l->v[best], *by_played ? GAME_SORT_PLAYED : GAME_SORT_SIZE) < 0)) best = i;
        }
        if (best < 0) break;
        out[n++] = best;
    }
    return n;
}

uint64_t games_time(int64_t s) {
    /* Steam writes 0 or 86400 for "never". A time before 2003 (the first Steam) or after 2100 is damaged. */
    if (s < 1041379200 || s > 4102444800) return 0;
    return (uint64_t)s * PLAT_FILETIME_PER_SECOND + PLAT_FILETIME_UNIX_EPOCH;
}

void games_played_text(char *out, int cap, uint64_t played, uint64_t now) {
    if (cap > 0) out[0] = 0;
    uint64_t p, n;
    if (!played || !plat_time_local_ft(played, &p) || !plat_time_local_ft(now, &n)) return;
    const uint64_t day = 864000000000ull;
    int64_t days = (int64_t)(n / day) - (int64_t)(p / day);
    if (days == 0) snprintf(out, (size_t)cap, "Today");
    else if (days == 1) snprintf(out, (size_t)cap, "Yesterday");
    else if (days > 1 && days < 30) snprintf(out, (size_t)cap, "%d days ago", (int)days);
    else {
        PlatDate d;
        if (plat_time_to_local(played, &d)) plat_format_date(out, cap, &d, PLAT_DATE_SHORT);
    }
}

/* ---- text helpers ---------------------------------------------------------------------------------------------- */

static void copy(char *out, size_t cap, const char *s) { snprintf(out, cap, "%s", s ? s : ""); }

static bool digits(const char *s) {
    if (!s || !*s) return false;
    for (; *s; s++) if (*s < '0' || *s > '9') return false;
    return true;
}

static uint64_t number(const char *s) { return digits(s) ? strtoull(s, NULL, 10) : 0; }

/* A relative path that stays in its folder: no root, no drive and no "..". */
static bool inside(const char *s) {
    if (!s || !*s || *s == '/' || *s == '\\' || strchr(s, ':')) return false;
    for (const char *p = s; *p;) {
        size_t n = strcspn(p, "/\\");
        if (n == 2 && p[0] == '.' && p[1] == '.') return false;
        p += n;
        if (*p) p++;
    }
    return true;
}

static void skip_bom(const char **t, size_t *n) {
    if (*n >= 3 && !memcmp(*t, "\xEF\xBB\xBF", 3)) { *t += 3; *n -= 3; }
}

/* ---- VDF: "key" "value" and "key" { ... } -------------------------------------------------------------------- */

typedef struct Vdf Vdf;
struct Vdf { char *key, *value; Vdf *child, *next; };   /* value NULL: a block */
typedef struct VdfIn { const char *p, *end; bool bad; } VdfIn;

static void vdf_free(Vdf *v) {
    while (v) {
        Vdf *next = v->next;
        vdf_free(v->child);
        free(v->key);
        free(v->value);
        free(v);
        v = next;
    }
}

static void vdf_space(VdfIn *in) {
    while (in->p < in->end) {
        char c = *in->p;
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') in->p++;
        else if (c == '/' && in->p + 1 < in->end && in->p[1] == '/') while (in->p < in->end && *in->p != '\n') in->p++;
        else if (c == '[') {   /* a condition, such as [$WIN32] */
            while (in->p < in->end && *in->p != ']' && *in->p != '\n') in->p++;
            if (in->p < in->end) in->p++;
        } else break;
    }
}

/* One text, with or without quotation marks. NULL: there is none, or it is cut (bad). */
static char *vdf_text(VdfIn *in) {
    bool quoted = in->p < in->end && *in->p == '"';
    if (quoted) in->p++;
    const char *s = in->p;
    size_t n = 0;
    while (in->p < in->end) {
        char c = *in->p;
        if (quoted ? c == '"' : (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '"' || c == '{' || c == '}')) break;
        if (quoted && c == '\\' && in->p + 1 < in->end) in->p++;
        in->p++;
        n++;
    }
    if ((quoted && in->p >= in->end) || (!quoted && !n)) { in->bad = true; return NULL; }
    char *out = malloc(n + 1);
    if (!out) { in->bad = true; return NULL; }
    size_t k = 0;
    for (const char *q = s; q < in->p; q++) {
        char c = *q;
        if (quoted && c == '\\' && q + 1 < in->p) { c = *++q; c = c == 'n' ? '\n' : c == 't' ? '\t' : c; }
        out[k++] = c;
    }
    out[k] = 0;
    if (quoted) in->p++;
    return out;
}

static Vdf *vdf_block(VdfIn *in, int depth) {
    Vdf *first = NULL, **last = &first;
    for (;;) {
        vdf_space(in);
        if (in->p >= in->end) { if (depth) in->bad = true; break; }
        if (*in->p == '}') { if (depth) in->p++; else in->bad = true; break; }
        Vdf *v = calloc(1, sizeof *v);
        if (!v) { in->bad = true; break; }
        *last = v;
        last = &v->next;
        v->key = vdf_text(in);
        if (in->bad) break;
        vdf_space(in);
        if (in->p < in->end && *in->p == '{') {
            in->p++;
            if (depth > 30) { in->bad = true; break; }
            v->child = vdf_block(in, depth + 1);
        } else v->value = vdf_text(in);
        if (in->bad) break;
    }
    return first;
}

static Vdf *vdf_parse(const char *text, size_t len) {
    skip_bom(&text, &len);
    if (!text || memchr(text, 0, len)) return NULL;   /* a file of zeros after a power loss */
    VdfIn in = { text, text + len, false };
    Vdf *v = vdf_block(&in, 0);
    if (in.bad) { vdf_free(v); return NULL; }
    return v;
}

static bool same(const char *a, const char *b) { return a && b && !_stricmp(a, b); }

static const Vdf *vdf_get(const Vdf *first, const char *key) {
    for (; first; first = first->next) if (same(first->key, key)) return first;
    return NULL;
}
static const Vdf *vdf_in(const Vdf *block, const char *key) { return block ? vdf_get(block->child, key) : NULL; }
static const char *vdf_str(const Vdf *block, const char *key) {
    const Vdf *v = vdf_in(block, key);
    return v ? v->value : NULL;
}

bool steam_libraries(const char *text, size_t len, void (*fn)(const char *, void *), void *user) {
    Vdf *root = vdf_parse(text, len);
    const Vdf *l = vdf_get(root, "libraryfolders");
    for (const Vdf *v = l ? l->child : NULL; v; v = v->next) {
        if (!digits(v->key)) continue;   /* the old form also has TimeNextStatsReport and ContentStatsID */
        const char *path = v->value ? v->value : vdf_str(v, "path");
        if (path && path[0]) fn(path, user);
    }
    vdf_free(root);
    return l != NULL;
}

static bool steam_tool(const char *id, const char *name) {
    return !strcmp(id, "228980") || !strncmp(name, "Proton ", 7) || !strcmp(name, "Proton") ||
           !strncmp(name, "Steam Linux Runtime", 19) || !strncmp(name, "Steamworks Common", 17);
}

bool steam_manifest(const char *text, size_t len, SteamApp *out) {
    memset(out, 0, sizeof *out);
    Vdf *root = vdf_parse(text, len);
    const Vdf *a = vdf_get(root, "AppState");
    const char *id = vdf_str(a, "appid"), *name = vdf_str(a, "name"), *dir = vdf_str(a, "installdir"), *flags = vdf_str(a, "StateFlags");
    bool ok = digits(id) && strlen(id) < sizeof out->id && name && name[0] && inside(dir) && !strpbrk(dir, "/\\") &&
              strcmp(dir, ".") && flags && (number(flags) & 4) && !steam_tool(id, name);
    if (ok) {
        copy(out->id, sizeof out->id, id);
        copy(out->name, sizeof out->name, name);
        copy(out->dir, sizeof out->dir, dir);
        out->size = number(vdf_str(a, "SizeOnDisk"));
        out->played = games_time((int64_t)number(vdf_str(a, "LastPlayed")));
    }
    vdf_free(root);
    return ok;
}

bool steam_played(const char *text, size_t len, void (*fn)(const char *, uint64_t, uint32_t, void *), void *user) {
    Vdf *root = vdf_parse(text, len);
    if (!root) return false;
    static const char *const way[] = { "Software", "Valve", "Steam", "apps" };
    const Vdf *v = vdf_get(root, "UserLocalConfigStore");
    for (int i = 0; i < countof(way); i++) v = vdf_in(v, way[i]);
    for (const Vdf *a = v ? v->child : NULL; a; a = a->next) {
        uint64_t when = digits(a->key) ? games_time((int64_t)number(vdf_str(a, "LastPlayed"))) : 0;
        uint64_t minutes = digits(a->key) ? number(vdf_str(a, "Playtime")) : 0;
        if (when || minutes) fn(a->key, when, minutes < UINT32_MAX ? (uint32_t)minutes : 0, user);
    }
    vdf_free(root);
    return true;
}

/* ---- Epic Games and GOG: JSON ----------------------------------------------------------------------------------- */

static bool put_url(char *out, size_t cap, const char *s) {   /* adds s with percent codes */
    size_t n = strlen(out);
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        bool plain = isalnum(c) || c == '-' || c == '_' || c == '.';
        if (n + 4 > cap) return false;
        n += (size_t)snprintf(out + n, cap - n, plain ? "%c" : "%%%02X", c);
    }
    return true;
}

bool epic_manifest(const char *text, size_t len, EpicApp *out) {
    memset(out, 0, sizeof *out);
    skip_bom(&text, &len);
    JsonNode *r = json_parse(text, len);
    const char *id = json_get_str(r, "AppName"), *name = json_get_str(r, "DisplayName"), *dir = json_get_str(r, "InstallLocation"),
               *main_app = json_get_str(r, "MainGameAppName"), *exe = json_get_str(r, "LaunchExecutable"),
               *ns = json_get_str(r, "CatalogNamespace"), *item = json_get_str(r, "CatalogItemId");
    const JsonNode *part = json_get(r, "bIsIncompleteInstall"), *cats = json_get(r, "AppCategories");
    bool ok = id && id[0] && strlen(id) < sizeof out->id && name && name[0] && dir && dir[0] && strlen(dir) < sizeof out->dir &&
              !(part && part->type == JSON_TRUE) && !(main_app && main_app[0] && strcmp(main_app, id));
    if (ok && cats && cats->type == JSON_ARRAY && cats->count) {
        bool game = false;
        for (const JsonNode *c = cats->child; c; c = c->next) game |= same(json_str(c), "games");
        ok = game;
    }
    if (ok) {
        copy(out->id, sizeof out->id, id);
        copy(out->name, sizeof out->name, name);
        copy(out->dir, sizeof out->dir, dir);
        if (inside(exe) && strlen(exe) < sizeof out->exe) copy(out->exe, sizeof out->exe, exe);
        double size = json_get_num(r, "InstallSize", 0);
        out->size = size > 0 && size < 1e16 ? (uint64_t)size : 0;
        char *u = out->link;
        size_t cap = sizeof out->link;
        copy(u, cap, "com.epicgames.launcher://apps/");
        bool fit = true;
        if (ns && ns[0] && item && item[0]) fit = put_url(u, cap, ns) && put_url(u, cap, ":") && put_url(u, cap, item) && put_url(u, cap, ":");
        fit = fit && put_url(u, cap, id) && strlen(u) + 32 < cap;
        if (fit) strcat(u, "?action=launch&silent=true");
        else u[0] = 0;
    }
    json_free(r);
    return ok;
}

bool gog_info(const char *text, size_t len, GogApp *out) {
    memset(out, 0, sizeof *out);
    skip_bom(&text, &len);
    JsonNode *r = json_parse(text, len);
    const char *id = json_get_str(r, "gameId"), *root = json_get_str(r, "rootGameId"), *name = json_get_str(r, "name");
    bool ok = digits(id) && strlen(id) < sizeof out->id && name && name[0];
    out->addon = ok && root && root[0] && strcmp(root, id);
    ok = ok && !out->addon;
    if (ok) {
        copy(out->id, sizeof out->id, id);
        copy(out->name, sizeof out->name, name);
        const JsonNode *tasks = json_get(r, "playTasks");
        for (const JsonNode *t = tasks && tasks->type == JSON_ARRAY ? tasks->child : NULL; t; t = t->next) {
            const JsonNode *first = json_get(t, "isPrimary");
            const char *path = json_get_str(t, "path");
            if (first && first->type == JSON_TRUE && inside(path) && strlen(path) < sizeof out->exe) copy(out->exe, sizeof out->exe, path);
        }
    }
    json_free(r);
    return ok;
}

/* ---- Xbox --------------------------------------------------------------------------------------------------------- */

static int put_utf8(char *out, uint32_t c) {
    if (c < 0x80) { out[0] = (char)c; return 1; }
    if (c < 0x800) { out[0] = (char)(0xC0 | c >> 6); out[1] = (char)(0x80 | (c & 63)); return 2; }
    if (c < 0x10000) { out[0] = (char)(0xE0 | c >> 12); out[1] = (char)(0x80 | (c >> 6 & 63)); out[2] = (char)(0x80 | (c & 63)); return 3; }
    out[0] = (char)(0xF0 | c >> 18); out[1] = (char)(0x80 | (c >> 12 & 63)); out[2] = (char)(0x80 | (c >> 6 & 63)); out[3] = (char)(0x80 | (c & 63));
    return 4;
}

bool xbox_gaming_root(const void *data, size_t len, char *out, int cap) {
    const unsigned char *b = data;
    if (len < 12 || memcmp(b, "RGBX", 4) || cap < 1) return false;
    int n = 0;
    bool end = false;
    for (size_t i = 8; i + 1 < len; i += 2) {   /* UTF-16, little-endian, with a NUL at the end */
        uint32_t c = (uint32_t)(b[i] | b[i + 1] << 8);
        if (!c) { end = true; break; }
        if (c >= 0xD800 && c < 0xDC00 && i + 3 < len) {
            uint32_t d = (uint32_t)(b[i + 2] | b[i + 3] << 8);
            if (d < 0xDC00 || d > 0xDFFF) return false;
            c = 0x10000 + ((c - 0xD800) << 10) + (d - 0xDC00);
            i += 2;
        } else if (c >= 0xD800 && c < 0xE000) return false;
        if (n + 5 > cap) return false;
        n += put_utf8(out + n, c);
    }
    out[n] = 0;
    return end && inside(out);
}

/* The next start tag from *p: its name and the text of its attributes. Comments, declarations and end tags are not start tags. */
static bool xml_tag(const char **p, const char *end, const char **name, int *name_len, const char **attrs, const char **attrs_end) {
    while (*p < end) {
        const char *s = memchr(*p, '<', (size_t)(end - *p));
        if (!s || s + 1 >= end) return false;
        if (end - s >= 4 && !memcmp(s, "<!--", 4)) {
            const char *q = s + 4;
            while (q + 2 < end && memcmp(q, "-->", 3)) q++;
            if (q + 2 >= end) return false;
            *p = q + 3;
            continue;
        }
        const char *q = s + 1;
        char quote = 0;
        while (q < end && (quote || *q != '>')) {
            if (quote) { if (*q == quote) quote = 0; }
            else if (*q == '"' || *q == '\'') quote = *q;
            q++;
        }
        if (q >= end) return false;
        *p = q + 1;
        if (s[1] == '/' || s[1] == '!' || s[1] == '?') continue;
        const char *n = s + 1;
        while (n < q && !isspace((unsigned char)*n) && *n != '/') n++;
        *name = s + 1;
        *name_len = (int)(n - s - 1);
        *attrs = n;
        *attrs_end = q;
        return true;
    }
    return false;
}

static void xml_attr(const char *p, const char *end, const char *key, char *out, size_t cap) {
    out[0] = 0;
    size_t kn = strlen(key);
    while (p < end) {
        while (p < end && (isspace((unsigned char)*p) || *p == '/')) p++;
        const char *k = p;
        while (p < end && *p != '=' && !isspace((unsigned char)*p)) p++;
        bool hit = (size_t)(p - k) == kn && !memcmp(k, key, kn);
        while (p < end && *p != '"' && *p != '\'') p++;
        if (p >= end) return;
        char quote = *p++;
        const char *v = p;
        while (p < end && *p != quote) p++;
        const char *ve = p;
        if (p < end) p++;
        if (!hit) continue;
        size_t n = 0;
        while (v < ve && n + 5 < cap) {
            if (*v != '&') { out[n++] = *v++; continue; }
            static const struct { const char *code; char c; } ent[] = {
                { "&amp;", '&' }, { "&lt;", '<' }, { "&gt;", '>' }, { "&quot;", '"' }, { "&apos;", '\'' } };
            bool done = false;
            for (int i = 0; i < countof(ent) && !done; i++) {
                size_t l = strlen(ent[i].code);
                if ((size_t)(ve - v) >= l && !memcmp(v, ent[i].code, l)) { out[n++] = ent[i].c; v += l; done = true; }
            }
            if (!done && ve - v > 3 && v[1] == '#') {
                uint32_t c = 0;
                bool hex = v[2] == 'x';
                const char *d = v + (hex ? 3 : 2);
                for (; d < ve && isxdigit((unsigned char)*d) && c < 0x110000; d++)
                    c = c * (hex ? 16u : 10u) + (uint32_t)(isdigit((unsigned char)*d) ? *d - '0' : (*d | 32) - 'a' + 10);
                if (d < ve && *d == ';' && c >= 32 && c < 0x110000 && (c < 0xD800 || c > 0xDFFF)) { n += (size_t)put_utf8(out + n, c); v = d + 1; done = true; }
            }
            if (!done) out[n++] = *v++;
        }
        out[n] = 0;
        return;
    }
}

bool xbox_family(const char *name, const char *publisher, char *out, int cap) {
    static const char set[] = "0123456789abcdefghjkmnpqrstvwxyz";
    wchar_t w[1024];
    int n = w_from_u8(w, countof(w), publisher, -1);
    unsigned char bytes[2048], sum[32];
    if (!name || !name[0] || n <= 0) return false;
    for (int i = 0; i < n; i++) { bytes[i * 2] = (unsigned char)(w[i] & 255); bytes[i * 2 + 1] = (unsigned char)(w[i] >> 8 & 255); }
    PlatHash *h = plat_hash_new(PLAT_HASH_SHA256);
    if (!h) return false;
    bool ok = plat_hash_add(h, bytes, (size_t)n * 2) && plat_hash_finish(h, sum, sizeof sum) == 32;
    plat_hash_free(h);
    if (!ok) return false;
    uint64_t v = 0;
    for (int i = 0; i < 8; i++) v = v << 8 | sum[i];
    char id[14];   /* 64 bits and one 0 bit: 13 groups of 5 bits */
    for (int i = 0; i < 12; i++) id[i] = set[v >> (59 - 5 * i) & 31];
    id[12] = set[(v & 15) << 1];
    id[13] = 0;
    return snprintf(out, (size_t)cap, "%s_%s", name, id) < cap;
}

bool xbox_config(const char *text, size_t len, XboxApp *out) {
    memset(out, 0, sizeof *out);
    skip_bom(&text, &len);
    const char *p = text, *end = text + len, *name, *a, *ae;
    int nl, logo = 0;
    char publisher[512] = "";
    bool root = false;
    while (xml_tag(&p, end, &name, &nl, &a, &ae)) {
#define TAG(s) (nl == (int)sizeof(s) - 1 && !memcmp(name, s, sizeof(s) - 1))
        if (TAG("Game")) root = true;
        else if (TAG("Identity")) {
            xml_attr(a, ae, "Name", out->package, sizeof out->package);
            xml_attr(a, ae, "Publisher", publisher, sizeof publisher);
        } else if (TAG("Executable") && !out->app[0]) {
            xml_attr(a, ae, "Id", out->app, sizeof out->app);
            if (!out->app[0]) copy(out->app, sizeof out->app, "Game");   /* the default of the file format */
        } else if (TAG("ShellVisuals")) {
            static const char *const logos[] = { "StoreLogo", "Square150x150Logo", "Square480x480Logo" };   /* the largest wins */
            xml_attr(a, ae, "DefaultDisplayName", out->name, sizeof out->name);
            if (!strncmp(out->name, "ms-resource:", 12)) out->name[0] = 0;
            for (int i = 0; i < countof(logos); i++) {
                char l[sizeof out->logo];
                xml_attr(a, ae, logos[i], l, sizeof l);
                if (inside(l) && i >= logo) { copy(out->logo, sizeof out->logo, l); logo = i; }
            }
        }
#undef TAG
    }
    static const char last[] = "</Game>";   /* a cut file does not have it */
    bool whole = false;
    for (const char *q = end - (sizeof last - 1); q >= text && !whole; q--) whole = !memcmp(q, last, sizeof last - 1);
    if (!root || !whole || !out->package[0]) { memset(out, 0, sizeof *out); return false; }
    if (!publisher[0] || !xbox_family(out->package, publisher, out->family, sizeof out->family)) out->family[0] = 0;
    return true;
}

/* ---- mods and saved games ----------------------------------------------------------------------------------------- */

/* The games whose folders are known. Compare the name without spaces, signs and capital letters. NULL: not known, so the common names
 * can still find a folder. Add a row only when you are sure of the folder. */
static const struct { const char *name, *mods, *saves; } known[] = {
    { "7 Days to Die",                 "{game}\\Mods",                    "{roaming}\\7DaysToDie\\Saves" },
    { "American Truck Simulator",      "{documents}\\American Truck Simulator\\mod", "{documents}\\American Truck Simulator\\profiles" },
    { "Baldur's Gate 3",               "{local}\\Larian Studios\\Baldur's Gate 3\\Mods",
                                       "{local}\\Larian Studios\\Baldur's Gate 3\\PlayerProfiles" },
    { "Cities: Skylines",              "{local}\\Colossal Order\\Cities_Skylines\\Addons\\Mods",
                                       "{local}\\Colossal Order\\Cities_Skylines\\Saves" },
    { "Cities: Skylines II",           "{locallow}\\Colossal Order\\Cities Skylines II\\Mods",
                                       "{locallow}\\Colossal Order\\Cities Skylines II\\Saves" },
    { "Crusader Kings III",            "{documents}\\Paradox Interactive\\Crusader Kings III\\mod",
                                       "{documents}\\Paradox Interactive\\Crusader Kings III\\save games" },
    { "Cyberpunk 2077",                "{game}\\archive\\pc\\mod",        "{saved}\\CD Projekt Red\\Cyberpunk 2077" },
    { "DARK SOULS III",                NULL,                              "{roaming}\\DarkSoulsIII" },
    { "ELDEN RING",                    NULL,                              "{roaming}\\EldenRing" },
    { "Euro Truck Simulator 2",        "{documents}\\Euro Truck Simulator 2\\mod", "{documents}\\Euro Truck Simulator 2\\profiles" },
    { "Europa Universalis IV",         "{documents}\\Paradox Interactive\\Europa Universalis IV\\mod",
                                       "{documents}\\Paradox Interactive\\Europa Universalis IV\\save games" },
    { "Factorio",                      "{roaming}\\Factorio\\mods",       "{roaming}\\Factorio\\saves" },
    { "Fallout 4",                     "{game}\\Data",                    "{documents}\\My Games\\Fallout4\\Saves" },
    { "Fallout: New Vegas",            "{game}\\Data",                    "{documents}\\My Games\\FalloutNV\\Saves" },
    { "Hades",                         NULL,                              "{documents}\\Saved Games\\Hades" },
    { "Hearts of Iron IV",             "{documents}\\Paradox Interactive\\Hearts of Iron IV\\mod",
                                       "{documents}\\Paradox Interactive\\Hearts of Iron IV\\save games" },
    { "Hollow Knight",                 NULL,                              "{locallow}\\Team Cherry\\Hollow Knight" },
    { "Kerbal Space Program",          "{game}\\GameData",                "{game}\\saves" },
    { "Mount & Blade II: Bannerlord",  "{game}\\Modules",                 "{documents}\\Mount and Blade II Bannerlord\\Game Saves" },
    { "No Man's Sky",                  "{game}\\GAMEDATA\\MODS",          "{roaming}\\HelloGames\\NMS" },
    { "Palworld",                      NULL,                              "{local}\\Pal\\Saved\\SaveGames" },
    { "RimWorld",                      "{game}\\Mods",                    "{locallow}\\Ludeon Studios\\RimWorld by Ludeon Studios\\Saves" },
    { "Satisfactory",                  "{game}\\FactoryGame\\Mods",       "{local}\\FactoryGame\\Saved\\SaveGames" },
    { "Sid Meier's Civilization VI",   "{documents}\\My Games\\Sid Meier's Civilization VI\\Mods",
                                       "{documents}\\My Games\\Sid Meier's Civilization VI\\Saves" },
    { "Stardew Valley",                "{game}\\Mods",                    "{roaming}\\StardewValley\\Saves" },
    { "Starfield",                     "{game}\\Data",                    "{documents}\\My Games\\Starfield\\Saves" },
    { "Stellaris",                     "{documents}\\Paradox Interactive\\Stellaris\\mod",
                                       "{documents}\\Paradox Interactive\\Stellaris\\save games" },
    { "Terraria",                      NULL,                              "{documents}\\My Games\\Terraria" },
    { "The Elder Scrolls V: Skyrim",   "{game}\\Data",                    "{documents}\\My Games\\Skyrim\\Saves" },
    { "The Elder Scrolls V: Skyrim Special Edition", "{game}\\Data",      "{documents}\\My Games\\Skyrim Special Edition\\Saves" },
    { "The Sims 4",                    "{documents}\\Electronic Arts\\The Sims 4\\Mods", "{documents}\\Electronic Arts\\The Sims 4\\saves" },
    { "The Witcher 3: Wild Hunt",      "{game}\\Mods",                    "{documents}\\The Witcher 3\\gamesaves" },
    { "tModLoader",                    "{documents}\\My Games\\Terraria\\tModLoader\\Mods", "{documents}\\My Games\\Terraria\\tModLoader" },
    { "Valheim",                       "{game}\\BepInEx\\plugins",        "{locallow}\\IronGate\\Valheim" },
};

static const char *skip_mark(const char *s) {   /* the signs for a trademark, a registered name and copyright */
    for (;;) {
        if (!strncmp(s, "\xE2\x84\xA2", 3)) s += 3;
        else if (!strncmp(s, "\xC2\xAE", 2) || !strncmp(s, "\xC2\xA9", 2)) s += 2;
        else return s;
    }
}

static bool same_game(const char *a, const char *b) {
    for (;;) {
        while (*(a = skip_mark(a)) && (unsigned char)*a < 128 && !isalnum((unsigned char)*a)) a++;
        while (*(b = skip_mark(b)) && (unsigned char)*b < 128 && !isalnum((unsigned char)*b)) b++;
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return false;
        if (!*a) return true;
        a++;
        b++;
    }
}

/* The name as a folder name: without the characters that Windows does not allow. */
static void folder_name(const char *name, char *out, size_t cap) {
    size_t n = 0;
    while (*(name = skip_mark(name)) && n + 1 < cap) {
        if (!strchr("<>:\"/\\|?*", *name) && (unsigned char)*name >= 32) out[n++] = *name;
        name++;
    }
    while (n && (out[n - 1] == ' ' || out[n - 1] == '.')) n--;
    out[n] = 0;
}

/* Writes the path of a pattern. {name} is the folder name. False when a base is not known or the path is too long. */
static bool expand(const char *pattern, const char *name, const GameBases *b, wchar_t *out, int cap) {
    const struct { const char *key; const wchar_t *v; } base[] = {
        { "{game}", b->game }, { "{documents}", b->documents }, { "{saved}", b->saved }, { "{roaming}", b->roaming },
        { "{local}", b->local }, { "{locallow}", b->locallow } };
    for (int i = 0; i < countof(base); i++) {
        size_t n = strlen(base[i].key);
        if (strncmp(pattern, base[i].key, n)) continue;
        if (!base[i].v || !base[i].v[0]) return false;
        char rest[512];
        const char *hole = strstr(pattern + n, "{name}");
        int r = hole ? snprintf(rest, sizeof rest, "%.*s%s%s", (int)(hole - pattern - n - 1), pattern + n + 1, name, hole + 6)
                     : snprintf(rest, sizeof rest, "%s", pattern + n + 1);
        if (r <= 0 || r >= (int)sizeof rest) return false;
        wchar_t w[512];
        w_from_u8(w, countof(w), rest, -1);
        for (wchar_t *c = w; *c; c++) if (*c == L'\\') *c = PLAT_SEP;
        return path_join(out, cap, base[i].v, w);
    }
    return false;
}

static bool from_table(const char *name, bool mods, const GameBases *b, bool (*exists)(const wchar_t *), wchar_t *out, int cap) {
    for (int i = 0; i < countof(known); i++)
        if (same_game(known[i].name, name)) {
            const char *pattern = mods ? known[i].mods : known[i].saves;
            return pattern && expand(pattern, "", b, out, cap) && exists(out);
        }
    return false;
}

bool games_mods_dir(const char *name, const GameBases *b, bool (*exists)(const wchar_t *), wchar_t *out, int cap) {
    static const char *const common[] = { "{game}\\Mods", "{game}\\BepInEx\\plugins" };
    if (from_table(name, true, b, exists, out, cap)) return true;
    for (int i = 0; i < countof(common); i++)
        if (expand(common[i], "", b, out, cap) && exists(out)) return true;
    out[0] = 0;
    return false;
}

bool games_saves_dir(const char *name, const GameBases *b, bool (*exists)(const wchar_t *), wchar_t *out, int cap) {
    static const char *const common[] = { "{saved}\\{name}", "{documents}\\My Games\\{name}", "{local}\\{name}\\Saved\\SaveGames",
                                          "{game}\\Saves", "{game}\\Save", "{game}\\SaveGames" };
    if (from_table(name, false, b, exists, out, cap)) return true;
    char folder[260];
    folder_name(name, folder, sizeof folder);
    int hits = 0;
    wchar_t w[1024];
    for (int i = 0; i < countof(common) && folder[0]; i++)
        if (expand(common[i], folder, b, w, countof(w)) && exists(w)) {
            hits++;
            if ((int)wcslen(w) < cap) wcscpy(out, w);
            else hits = 9;
        }
    if (hits == 1) return true;   /* two places: not sure which one has the saved games */
    out[0] = 0;
    return false;
}

/* ---- a folder with a program ------------------------------------------------------------------------------------- */

static bool name_in(const char *name, const char *const *v, int n) {
    for (int i = 0; i < n; i++) if (!_stricmp(name, v[i])) return true;
    return false;
}

bool games_part_folder(const char *name) {
    static const char *const v[] = { "bin", "bin32", "bin64", "binaries", "win32", "win64", "wingdk", "x64", "x86", "x86_64", "engine", "data",
        "content", "game", "app", "client", "build", "release", "retail", "dist", "system", "system32", "system64", "windows", "runtime", "program",
        "exe", "tools", "tool", "launcher", "mods", "mod", "plugins", "saves", "extras", "bonus", "docs", "manual", "soundtrack", "server",
        "dedicated server", "editor", "sdk", "dosbox", "scummvm", "lib", "jre", "java", "python", "resources", "assets", "locales" };
    return name_in(name, v, countof(v)) || games_skip_folder(name);
}

bool games_skip_folder(const char *name) {
    static const char *const v[] = { "_redist", "redist", "redistributables", "_commonredist", "commonredist", "__redist", "directx", "dotnet",
        "dotnetfx", "vcredist", "__installer", "installer", "installers", "support", "easyanticheat", "easyanticheat_eos", "battleye", "prerequisites",
        "prereqs", "crashreporter", "crashreportclient", "$recycle.bin", "steam", "gog galaxy", "epic online services", "directxredist", "directxredistributable",
        "ubisoft connect", "ubisoft game launcher", "riot client", "rockstar games launcher", "social club", "ea desktop", "ea app",
        "origin", "battle.net" };
    return name_in(name, v, countof(v)) || !strncmp(name, "UE_", 3);   /* UE_5.4: the Unreal Engine */
}

/* Letters and digits only, in small letters. */
static int plain(const char *s, size_t n, char *out, int cap) {
    int k = 0;
    for (size_t i = 0; i < n && s[i] && k + 1 < cap; i++)
        if (isalnum((unsigned char)s[i]) || (unsigned char)s[i] >= 128) out[k++] = (char)tolower((unsigned char)s[i]);
    out[k] = 0;
    return k;
}

static bool ends8(const char *s, const char *with) {
    size_t n = strlen(s), k = strlen(with);
    return n >= k && !_stricmp(s + n - k, with);
}

int games_program_score(const char *file, uint64_t size, const char *folder, bool unity) {
    static const char *const never[] = { "unins", "uninst", "vcredist", "dxsetup", "dxwebsetup", "dotnet", "ndp4", "oalinst", "crash", "report",
        "helper", "subprocess", "ueprereq", "ue4prereq", "prereq", "easyanticheat", "beservice", "touchup", "cleanup", "createdump",
        "notificationhelper", "redist", "physx", "quicksfv", "7za", "ffmpeg", "ffprobe" };
    static const char *const weak[] = { "setup", "install", "update", "patch", "config", "settings", "server", "editor", "benchmark", "launcher", "tool",
        "language", "register", "dosbox", "python", "test" };
    static const char *const start[] = { "start", "play", "run", "launch" };
    bool script = ends8(file, ".bat") || ends8(file, ".cmd") || ends8(file, ".sh");
    const char *dot = strrchr(file, '.');
#ifdef _WIN32
    if (!dot || dot == file || (!script && _stricmp(dot, ".exe"))) return -1;
#else
    if (!dot || dot == file || (!script && _stricmp(dot, ".exe") && strcmp(dot, ".x86_64") && strcmp(dot, ".x86") && strcmp(dot, ".AppImage"))) return -1;
#endif
    char p[260], f[260];
    int np = plain(file, (size_t)(dot - file), p, sizeof p);
    if (!np) return -1;
    char title[260];
    games_title(folder, title, sizeof title);
    int nf = plain(title, sizeof title, f, sizeof f), score = 100;
    bool fits = nf > 2 && np > 2 && (strstr(p, f) || strstr(f, p));
    for (int i = 0; i < countof(never); i++)      /* CrashBandicoot.exe in "Crash Bandicoot" is the game */
        if (strstr(p, never[i]) && !(fits && strstr(f, never[i]))) return -1;
    if (nf && !strcmp(p, f)) score += 100;
    else if (fits) score += 60;
    else if (script) {   /* a script with a different name: only when it says that it starts something */
        bool ok = false;
        for (int i = 0; i < countof(start); i++) if (!strncmp(p, start[i], strlen(start[i]))) ok = true;
        if (!ok) return -1;
    }
    if (script) score -= 50;
    if (unity) score += 80;
    if (ends8(file, "-Shipping.exe")) score += 30;
    for (int i = 0; i < countof(weak); i++) if (strstr(p, weak[i]) && !strstr(f, weak[i])) { score -= 45; break; }
    for (uint64_t kb = size >> 10; kb > 1 && score < 1000; kb >>= 1) score += 2;   /* 2 points for each doubling: a tie goes to the larger one */
    return score > 0 ? score : 0;
}

void games_title(const char *folder, char *out, int cap) {
    char b[512];
    size_t n = 0;
    bool spaces = strchr(folder, ' ') != NULL;
    int deep = 0;
    for (const char *c = folder; *c && n + 1 < sizeof b; c++) {   /* without "[GOG]" and "(v1.2)" */
        if (*c == '[' || *c == '(') deep++;
        else if ((*c == ']' || *c == ')') && deep) deep--;
        else if (!deep) b[n++] = *c;
    }
    b[n] = 0;
    if (!spaces) {
        char *dash = strrchr(b, '-');   /* "Stone.Path-GRP": the name of a group in capital letters */
        if (dash && dash != b && dash[1] && strpbrk(b, "._")) {
            bool caps = true;
            for (char *c = dash + 1; *c; c++) if (islower((unsigned char)*c) || !isalnum((unsigned char)*c)) caps = false;
            if (caps) *dash = 0;
        }
        for (char *c = b; *c; c++)   /* a dot between two digits is a part of a version number */
            if (*c == '_' || (*c == '.' && !(c > b && isdigit((unsigned char)c[-1]) && isdigit((unsigned char)c[1])))) *c = ' ';
    }
    for (char *c = strchr(b, ' '); c; c = strchr(c + 1, ' '))   /* " v1.2" and all text after it */
        if ((c[1] == 'v' || c[1] == 'V') && isdigit((unsigned char)c[2]) && c != b) { *c = 0; break; }
    n = 0;
    for (char *c = b; *c && (int)n + 1 < cap; c++)   /* one space between two words */
        if (*c != ' ' || (n && out[n - 1] != ' ')) out[n++] = *c;
    while (n && (out[n - 1] == ' ' || out[n - 1] == '-')) n--;
    out[n] = 0;
    if (!n) snprintf(out, (size_t)cap, "%s", folder);
}

void games_key(const Game *g, char *out, int cap) {
    if (g->manual) snprintf(out, (size_t)cap, "%s", g->id);
    else u8_from_w(out, cap, g->dir, -1);
}

void games_time_text(char *out, int cap, uint32_t minutes) {
    uint32_t h = (minutes + 30) / 60;
    if (!minutes) out[0] = 0;
    else if (minutes < 60) snprintf(out, (size_t)cap, minutes == 1 ? "%u minute" : "%u minutes", minutes);
    else snprintf(out, (size_t)cap, h == 1 ? "%u hour" : "%u hours", h);
}

static size_t same_path(const char *line, const char *path) {   /* the length of path when the line starts with it, else 0 */
    size_t n = strlen(path);
#ifdef _WIN32
    bool same = !_strnicmp(line, path, n);
#else
    bool same = !strncmp(line, path, n);
#endif
    return same && (!line[n] || line[n] == '\n' || line[n] == '\t') ? n : 0;
}

const char *games_choice(const char *choices, char kind, const char *path) {
    for (const char *c = choices; c && *c; ) {
        size_t n = *c == kind ? same_path(c + 1, path) : 0;
        if (n) return c + 1 + n + (c[1 + n] == '\t');
        c = strchr(c, '\n');
        if (c) c++;
    }
    return NULL;
}

char *games_choose(const char *choices, char kind, const char *path, const char *program, bool add) {
    size_t cap = (choices ? strlen(choices) : 0) + strlen(path) + (program ? strlen(program) : 0) + 8, n = 0;
    char *out = malloc(cap);
    if (!out) return NULL;
    for (const char *c = choices; c && *c; ) {
        const char *end = strchr(c, '\n');
        size_t k = end ? (size_t)(end - c) + 1 : strlen(c);
        if (*c != kind || !same_path(c + 1, path)) {
            memcpy(out + n, c, k);
            n += k;
            if (!end) out[n++] = '\n';
        }
        c += k;
    }
    out[n] = 0;
    if (add) snprintf(out + n, cap - n, "%c%s%s%s\n", kind, path, program ? "\t" : "", program ? program : "");
    return out;
}
