/* vis_script.c: the sandbox and the drawing functions of a .cqvis file (vis_script.h).
 *
 * All Lua work is in protected calls. The work of a call is counted: 1 for each instruction, and 1 for each 16 bytes of new memory, because one
 * instruction can copy much text. So the limit is the same on a slow and on a fast PC. A function of C that can run without an end is not in the
 * sandbox. After an error the script never runs again. */
#include "vis_script.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lauxlib.h"
#include "lua.h"
#include "lualib.h"
#include "plat_time.h"

enum { HOOK_EVERY = 1000, FRAME_WORK = 5000000, START_WORK = 50000000, MEMORY = 32 * 1024 * 1024, GUARD_MS = 2000, STACK = 32, REPEAT_MAX = 65536,
       POINTS_MAX = 8192 };
#define PI_F 3.14159265f

typedef struct Turn { float s, c, n, x, y; } Turn;   /* the scale, the cosine, the sine and the place of the drawing */

struct VisScript {
    lua_State *L;
    size_t memory;
    int64_t work, work_max;
    uint64_t start_ms;
    bool stop;                           /* the work is more than the limit */
    bool dead, declared, drawing;
    char error[512];
    char name[64], author[64];
    int bands;
    VisSetting set[VIS_SCRIPT_SETTINGS];
    int nset;
    const struct Source *source;         /* only in vis_script_new */
    const VisScriptIn *in;
    VisScene scene;
    VisShape shapes[VIS_SCRIPT_SHAPES];
    VisText texts[VIS_SCRIPT_TEXTS];
    Turn turn, saved[STACK];
    int nsaved;
    bool add;
    float points[POINTS_MAX * 2];
};

static float clamp01(float x) { return x < 0 ? 0 : x > 1 ? 1 : x; }

static VisScript *script_of(lua_State *L) {
    void *ud = NULL;
    lua_getallocf(L, &ud);
    return ud;
}

/* ---- the limits ------------------------------------------------------------------------------------------------------ */

static void *limit_alloc(void *ud, void *ptr, size_t osize, size_t nsize) {
    VisScript *s = ud;
    size_t old = ptr ? osize : 0;
    if (!nsize) {
        free(ptr);
        s->memory -= old;
        return NULL;
    }
    if (nsize > old) {
        s->work += (int64_t)(nsize / 16);
        if (s->work_max && s->work > s->work_max) { s->stop = true; return NULL; }
        if (s->memory - old + nsize > MEMORY) return NULL;   /* Lua then frees what nothing uses, and asks again */
    }
    void *p = realloc(ptr, nsize);
    if (p) s->memory = s->memory - old + nsize;
    return p;
}

static void on_count(lua_State *L, lua_Debug *ar) {
    VisScript *s = script_of(L);
    s->work += HOOK_EVERY;
    if (s->work > s->work_max || plat_ticks_ms() - s->start_ms > GUARD_MS) s->stop = true;
    if (!s->stop) return;
    lua_getinfo(L, "Sl", ar);
    lua_pushfstring(L, "%s:%d: This visualizer needs too much time.", ar->short_src, ar->currentline);
    lua_error(L);
}

/* fn(s) in a protected call. False after an error, which then is in s->error. */
static bool run(VisScript *s, lua_CFunction fn, int64_t work) {
    if (s->dead) return false;
    s->work = 0;
    s->work_max = work;
    s->start_ms = plat_ticks_ms();
    s->stop = false;
    lua_settop(s->L, 0);
    lua_pushcfunction(s->L, fn);
    int status = lua_pcall(s->L, 0, 0, 0);
    if (status == LUA_OK) return true;
    const char *why = lua_type(s->L, -1) == LUA_TSTRING ? lua_tostring(s->L, -1) : NULL;
    if (status == LUA_ERRMEM) why = s->stop ? "This visualizer needs too much time." : "This visualizer needs too much memory.";
    snprintf(s->error, sizeof s->error, "%s", why && why[0] ? why : "The visualizer stopped with an error that has no text.");
    for (char *c = s->error; *c; c++) if ((unsigned char)*c < ' ') *c = ' ';
    s->dead = true;
    return false;
}

/* ---- colours ----------------------------------------------------------------------------------------------------------- */

static const struct { const char *name; uint32_t value; } COLOURS[] = {
    { "Default", 0 }, { "Cover art", 0 }, { "Red", 0xFF4D4DFF }, { "Orange", 0xFF9A3DFF }, { "Yellow", 0xFFD84DFF }, { "Green", 0x4DFF88FF },
    { "Cyan", 0x4DE8FFFF }, { "Blue", 0x4D8BFFFF }, { "Violet", 0x9A5CFFFF }, { "Pink", 0xFF5CB8FF }, { "White", 0xFFFFFFFF },
};
enum { NCOLOURS = sizeof COLOURS / sizeof COLOURS[0] };
const char *vis_colour_name(int i) { return i >= 0 && i < NCOLOURS ? COLOURS[i].name : NULL; }
uint32_t vis_colour_value(int i) { return i >= 0 && i < NCOLOURS ? COLOURS[i].value : 0xFFFFFFFF; }

static uint32_t pack(float r, float g, float b, float a) {
    float v[4] = { r, g, b, a };
    uint32_t out = 0;
    for (int i = 0; i < 4; i++) out = out << 8 | (uint32_t)(clamp01(v[i] == v[i] ? v[i] : 0) * 255.0f + 0.5f);
    return out;
}
static void unpack(uint32_t v, float out[4]) {
    for (int i = 0; i < 4; i++) out[i] = (float)(v >> (24 - 8 * i) & 255) / 255.0f;
}

static bool parse_colour(const char *t, uint32_t *out) {
    size_t n = strlen(t);
    if (t[0] != '#' || (n != 4 && n != 7 && n != 9)) return false;
    uint32_t v = 0;
    for (size_t i = 1; i < n; i++) {
        char c = t[i];
        uint32_t d = c >= '0' && c <= '9' ? (uint32_t)(c - '0') : c >= 'a' && c <= 'f' ? (uint32_t)(c - 'a' + 10) : c >= 'A' && c <= 'F' ? (uint32_t)(c - 'A' + 10) : 99;
        if (d == 99) return false;
        v = n == 4 ? v << 8 | d * 17 : v << 4 | d;
    }
    *out = n == 9 ? v : v << 8 | 255;
    return true;
}

static uint32_t colour_at(lua_State *L, int i) {
    uint32_t v = 0;
    if (lua_type(L, i) == LUA_TSTRING) {
        if (parse_colour(lua_tostring(L, i), &v)) return v;
        luaL_error(L, "\"%s\" isn't a color. Write \"#RRGGBB\" or \"#RRGGBBAA\".", lua_tostring(L, i));
    }
    if (!lua_isinteger(L, i)) luaL_error(L, "value %d must be a color, such as \"#FF8800\" or hsv(0.1, 1, 1)", i);
    return (uint32_t)lua_tointeger(L, i);
}

static int l_rgb(lua_State *L) {
    lua_pushinteger(L, pack((float)luaL_checknumber(L, 1), (float)luaL_checknumber(L, 2), (float)luaL_checknumber(L, 3), (float)luaL_optnumber(L, 4, 1)));
    return 1;
}
static int l_hsv(lua_State *L) {
    double h = luaL_checknumber(L, 1);
    float s = clamp01((float)luaL_checknumber(L, 2)), v = clamp01((float)luaL_checknumber(L, 3)), c[3];
    h -= floor(h);
    for (int i = 0; i < 3; i++) {
        float k = (float)fmod((i == 0 ? 5 : i == 1 ? 3 : 1) + h * 6, 6);
        c[i] = v - v * s * clamp01(fminf(k, 4 - k));
    }
    lua_pushinteger(L, pack(c[0], c[1], c[2], (float)luaL_optnumber(L, 4, 1)));
    return 1;
}
static int l_mix(lua_State *L) {
    float a[4], b[4], t = clamp01((float)luaL_checknumber(L, 3));
    unpack(colour_at(L, 1), a);
    unpack(colour_at(L, 2), b);
    for (int i = 0; i < 4; i++) a[i] += (b[i] - a[i]) * t;
    lua_pushinteger(L, pack(a[0], a[1], a[2], a[3]));
    return 1;
}
static int l_fade(lua_State *L) {
    float a[4];
    unpack(colour_at(L, 1), a);
    lua_pushinteger(L, pack(a[0], a[1], a[2], a[3] * clamp01((float)luaL_checknumber(L, 2))));
    return 1;
}

/* ---- numbers ----------------------------------------------------------------------------------------------------------- */

static int l_clamp(lua_State *L) {
    double v = luaL_checknumber(L, 1), lo = luaL_optnumber(L, 2, 0), hi = luaL_optnumber(L, 3, 1);
    lua_pushnumber(L, v < lo ? lo : v > hi ? hi : v);
    return 1;
}
static int l_lerp(lua_State *L) {
    double a = luaL_checknumber(L, 1), b = luaL_checknumber(L, 2);
    lua_pushnumber(L, a + (b - a) * luaL_checknumber(L, 3));
    return 1;
}
/* follow(now, target, seconds): the same speed at each frame rate. */
static int l_follow(lua_State *L) {
    VisScript *s = script_of(L);
    double now = luaL_checknumber(L, 1), to = luaL_checknumber(L, 2), secs = luaL_checknumber(L, 3);
    lua_pushnumber(L, secs <= 0 || !s->in ? to : now + (to - now) * (1 - exp(-s->in->dt / secs)));
    return 1;
}

static float corner(int x, int y, int z) {
    uint32_t h = (uint32_t)x * 374761393u + (uint32_t)y * 668265263u + (uint32_t)z * 2147483647u;
    h = (h ^ h >> 13) * 1274126177u;
    return (float)((h ^ h >> 16) & 0xFFFFFF) / (float)0x7FFFFF - 1.0f;
}
/* Smooth noise from -1 to 1. */
static int l_noise(lua_State *L) {
    double p[3];
    int i[3];
    float f[3], v = 0;
    for (int k = 0; k < 3; k++) {
        p[k] = luaL_optnumber(L, k + 1, 0);
        if (!isfinite(p[k])) p[k] = 0;
        p[k] = fmod(p[k], 1e6);
        i[k] = (int)floor(p[k]);
        f[k] = (float)(p[k] - i[k]);
        f[k] = f[k] * f[k] * (3 - 2 * f[k]);
    }
    for (int c = 0; c < 8; c++) {
        int x = c & 1, y = c >> 1 & 1, z = c >> 2;
        v += corner(i[0] + x, i[1] + y, i[2] + z) * (x ? f[0] : 1 - f[0]) * (y ? f[1] : 1 - f[1]) * (z ? f[2] : 1 - f[2]);
    }
    lua_pushnumber(L, v);
    return 1;
}

/* ---- shapes ------------------------------------------------------------------------------------------------------------ */

static VisScript *drawing(lua_State *L) {
    VisScript *s = script_of(L);
    if (!s->drawing) luaL_error(L, "Drawing works only in the function draw.");
    return s;
}

static float number(lua_State *L, int i) { return (float)luaL_checknumber(L, i); }

static void place(const VisScript *s, float x, float y, float out[2]) {
    const Turn *t = &s->turn;
    out[0] = t->x + t->s * (t->c * x - t->n * y);
    out[1] = t->y + t->s * (t->n * x + t->c * y);
}

/* The next shape, without a gradient. */
static VisShape *shape(lua_State *L, VisScript *s, VisShapeKind kind, uint32_t colour) {
    if (s->scene.nshapes >= VIS_SCRIPT_SHAPES) luaL_error(L, "A frame can have %d shapes at most.", VIS_SCRIPT_SHAPES);
    VisShape *v = &s->shapes[s->scene.nshapes++];
    memset(v, 0, sizeof *v);
    unpack(colour, v->c1);
    memcpy(v->c2, v->c1, sizeof v->c2);
    v->k[0] = (float)kind;
    v->k[1] = s->add ? 1.0f : 0.0f;
    return v;
}
static void gradient(lua_State *L, VisShape *v, int i, int direction) {
    if (lua_isnoneornil(L, i)) return;
    unpack(colour_at(L, i), v->c2);
    v->k[2] = (float)direction;
}
/* A shape with a value that is not a number (0/0) or is far away is left out: one bad frame must not stop the visualiser. */
static int finish(VisScript *s, const VisShape *v) {
    for (int i = 0; i < 4; i++)
        if (!(fabsf(v->a[i]) < 1e6f) || !(fabsf(v->b[i]) < 1e6f)) { s->scene.nshapes--; break; }
    return 0;
}

static VisShape *box(lua_State *L, VisScript *s, VisShapeKind kind, float x, float y, float w, float h, float radius, uint32_t colour) {
    VisShape *v = shape(L, s, kind, colour);
    float k = s->turn.s;
    place(s, x + w * 0.5f, y + h * 0.5f, v->a);
    v->a[2] = fabsf(w) * 0.5f * k, v->a[3] = fabsf(h) * 0.5f * k;
    v->b[0] = fminf(fmaxf(radius * k, 0), fminf(v->a[2], v->a[3]));
    v->b[2] = s->turn.c, v->b[3] = s->turn.n;
    return v;
}

static int l_background(lua_State *L) {
    VisScript *s = drawing(L);
    VisShape *v = shape(L, s, VIS_SHAPE_FILL, colour_at(L, 1));
    gradient(L, v, 2, 2);
    return 0;
}
static int l_rect(lua_State *L) {   /* x, y, w, h, colour, radius, colour2 */
    VisScript *s = drawing(L);
    VisShape *v = box(L, s, VIS_SHAPE_BOX, number(L, 1), number(L, 2), number(L, 3), number(L, 4), (float)luaL_optnumber(L, 6, 0), colour_at(L, 5));
    gradient(L, v, 7, 2);
    return finish(s, v);
}
static int l_outline(lua_State *L) {   /* x, y, w, h, line, colour, radius */
    VisScript *s = drawing(L);
    VisShape *v = box(L, s, VIS_SHAPE_BOX, number(L, 1), number(L, 2), number(L, 3), number(L, 4), (float)luaL_optnumber(L, 7, 0), colour_at(L, 6));
    v->b[1] = fmaxf(number(L, 5) * s->turn.s, 0.01f);
    return finish(s, v);
}
static int l_circle(lua_State *L) {   /* x, y, r, colour, colour2 */
    VisScript *s = drawing(L);
    float r = fabsf(number(L, 3));
    VisShape *v = box(L, s, VIS_SHAPE_BOX, number(L, 1) - r, number(L, 2) - r, r * 2, r * 2, r, colour_at(L, 4));
    gradient(L, v, 5, 3);
    return finish(s, v);
}
static int l_ring(lua_State *L) {   /* x, y, r, line, colour */
    VisScript *s = drawing(L);
    float r = fabsf(number(L, 3));
    VisShape *v = box(L, s, VIS_SHAPE_BOX, number(L, 1) - r, number(L, 2) - r, r * 2, r * 2, r, colour_at(L, 5));
    v->b[1] = fmaxf(number(L, 4) * s->turn.s, 0.01f);
    return finish(s, v);
}
static int l_spot(lua_State *L) {   /* x, y, r, colour */
    VisScript *s = drawing(L);
    float r = fabsf(number(L, 3));
    return finish(s, box(L, s, VIS_SHAPE_SOFT, number(L, 1) - r, number(L, 2) - r, r * 2, r * 2, r, colour_at(L, 4)));
}
static int l_ball(lua_State *L) {   /* x, y, r, amount, phase, colour, size of a dot, seed, dots of one side */
    VisScript *s = drawing(L);
    int balls = 0;
    for (int i = 0; i < s->scene.nshapes; i++) balls += s->shapes[i].k[0] == VIS_SHAPE_BALL;
    if (balls >= VIS_SCRIPT_BALLS) luaL_error(L, "A frame can have %d balls at most.", VIS_SCRIPT_BALLS);
    VisShape *v = shape(L, s, VIS_SHAPE_BALL, colour_at(L, 6));
    double seed = luaL_optnumber(L, 8, 0);
    place(s, number(L, 1), number(L, 2), v->a);
    v->a[2] = fabsf(number(L, 3)) * s->turn.s;
    v->a[3] = fminf(fmaxf(number(L, 4), 0), 1);
    v->b[0] = number(L, 5);
    v->b[1] = fminf(fmaxf((float)luaL_optnumber(L, 7, 1), 0), 20);
    v->b[2] = isfinite(seed) ? (float)fmod(fabs(seed), 65536) : 0;
    v->b[3] = fminf(fmaxf((float)luaL_optnumber(L, 9, VIS_BALL_SIDE), 2), VIS_BALL_SIDE);
    return finish(s, v);
}
static int l_arc(lua_State *L) {   /* x, y, r, line, from, to, colour */
    VisScript *s = drawing(L);
    VisShape *v = shape(L, s, VIS_SHAPE_ARC, colour_at(L, 7));
    float from = number(L, 5), to = number(L, 6);
    place(s, number(L, 1), number(L, 2), v->a);
    v->a[2] = fabsf(number(L, 3)) * s->turn.s;
    v->a[3] = fabsf(number(L, 4)) * 0.5f * s->turn.s;
    v->b[0] = (from + to) * 0.5f + atan2f(s->turn.n, s->turn.c);
    v->b[1] = fminf(fabsf(to - from) * 0.5f, PI_F);
    return finish(s, v);
}
static int l_line(lua_State *L) {   /* x1, y1, x2, y2, line, colour, colour2 */
    VisScript *s = drawing(L);
    float p[2], q[2], w = fmaxf(fabsf(number(L, 5)) * s->turn.s, 0.01f);
    place(s, number(L, 1), number(L, 2), p);
    place(s, number(L, 3), number(L, 4), q);
    VisShape *v = shape(L, s, VIS_SHAPE_BOX, colour_at(L, 6));
    float dx = q[0] - p[0], dy = q[1] - p[1], len = sqrtf(dx * dx + dy * dy);
    v->a[0] = (p[0] + q[0]) * 0.5f, v->a[1] = (p[1] + q[1]) * 0.5f;
    v->a[2] = (len + w) * 0.5f, v->a[3] = w * 0.5f;
    v->b[0] = w * 0.5f;
    v->b[2] = len > 1e-4f ? dx / len : 1, v->b[3] = len > 1e-4f ? dy / len : 0;
    gradient(L, v, 7, 1);
    return finish(s, v);
}

static void quad(lua_State *L, VisScript *s, const float p[4][2], uint32_t c1, uint32_t c2, int edges) {
    VisShape *v = shape(L, s, VIS_SHAPE_QUAD, c1);
    memcpy(v->a, p[0], sizeof v->a);
    memcpy(v->b, p[2], sizeof v->b);
    unpack(c2, v->c2);
    v->k[2] = c1 == c2 ? 0.0f : 2.0f;
    v->k[3] = (float)edges;
    finish(s, v);
}

/* The points { x1, y1, x2, y2, ... } at index i, in s->points. A point that is the same as the one before it is left out. */
static int points(lua_State *L, VisScript *s, int i) {
    luaL_checktype(L, i, LUA_TTABLE);
    size_t n = (size_t)lua_rawlen(L, i);
    if (n % 2) luaL_error(L, "The list of points needs an x and a y for each point.");
    if (n / 2 > POINTS_MAX) luaL_error(L, "A shape can have %d points at most.", (int)POINTS_MAX);
    int count = 0;
    for (size_t k = 1; k < n; k += 2) {
        lua_rawgeti(L, i, (lua_Integer)k);
        lua_rawgeti(L, i, (lua_Integer)k + 1);
        if (!lua_isnumber(L, -1) || !lua_isnumber(L, -2)) luaL_error(L, "Point %d isn't two numbers.", (int)(k / 2 + 1));
        float *p = &s->points[count * 2];
        place(s, (float)lua_tonumber(L, -2), (float)lua_tonumber(L, -1), p);
        lua_pop(L, 2);
        if (!(fabsf(p[0]) < 1e6f) || !(fabsf(p[1]) < 1e6f)) continue;
        if (count && fabsf(p[0] - p[-2]) + fabsf(p[1] - p[-1]) < 1e-3f) continue;
        count++;
    }
    return count;
}

static int l_polyline(lua_State *L) {   /* points, line, colour, closed */
    VisScript *s = drawing(L);
    int n = points(L, s, 1);
    float half = fmaxf(fabsf(number(L, 2)) * s->turn.s, 0.01f) * 0.5f;
    uint32_t c = colour_at(L, 3);
    bool closed = lua_toboolean(L, 4) != 0;
    const float *p = s->points;
    if (closed && n > 2 && fabsf(p[0] - p[n * 2 - 2]) + fabsf(p[1] - p[n * 2 - 1]) < 1e-3f) n--;
    if (n < 2) return 0;
    if (n < 3) closed = false;
    float before[2] = { 0, 0 }, side[2], first[2] = { 0, 0 };
    int parts = closed ? n : n - 1;
    for (int i = 0; i <= parts; i++) {   /* the sides of point i: the middle of the two directions there */
        const float *at = &p[(i % n) * 2], *last = &p[((i + n - 1) % n) * 2], *next = &p[((i + 1) % n) * 2];
        float a[2] = { at[0] - last[0], at[1] - last[1] }, b[2] = { next[0] - at[0], next[1] - at[1] };
        if (!closed && i == 0) memcpy(a, b, sizeof a);
        if (!closed && i == n - 1) memcpy(b, a, sizeof b);
        float la = fmaxf(hypotf(a[0], a[1]), 1e-6f), lb = fmaxf(hypotf(b[0], b[1]), 1e-6f);
        float na[2] = { -a[1] / la, a[0] / la }, nb[2] = { -b[1] / lb, b[0] / lb };
        float m[2] = { na[0] + nb[0], na[1] + nb[1] }, lm = hypotf(m[0], m[1]);
        if (lm < 1e-3f) m[0] = nb[0], m[1] = nb[1], lm = 1;
        float len = fminf(1.0f / fmaxf((m[0] * nb[0] + m[1] * nb[1]) / lm, 0.01f), 2.0f);
        side[0] = m[0] / lm * half * len, side[1] = m[1] / lm * half * len;
        if (i == 0) memcpy(first, side, sizeof first);
        if (closed && i == parts) memcpy(side, first, sizeof side);
        if (i) {
            float q[4][2] = { { last[0] - before[0], last[1] - before[1] }, { at[0] - side[0], at[1] - side[1] },
                              { at[0] + side[0], at[1] + side[1] }, { last[0] + before[0], last[1] + before[1] } };
            quad(L, s, q, c, c, 5 | (!closed && i == parts ? 2 : 0) | (!closed && i == 1 ? 8 : 0));
        }
        memcpy(before, side, sizeof before);
    }
    return 0;
}

static int l_polygon(lua_State *L) {   /* points, colour: triangles around the middle */
    VisScript *s = drawing(L);
    int n = points(L, s, 1);
    uint32_t c = colour_at(L, 2);
    if (n < 3) return 0;
    const float *p = s->points;
    float mid[2] = { 0, 0 };
    for (int i = 0; i < n; i++) mid[0] += p[i * 2] / (float)n, mid[1] += p[i * 2 + 1] / (float)n;
    for (int i = 0; i < n; i++) {
        const float *a = &p[i * 2], *b = &p[(i + 1) % n * 2];
        float q[4][2] = { { a[0], a[1] }, { b[0], b[1] }, { mid[0], mid[1] }, { mid[0], mid[1] } };
        quad(L, s, q, c, c, 1);
    }
    return 0;
}

static int l_area(lua_State *L) {   /* points, y of the base, colour, colour at the base */
    VisScript *s = drawing(L);
    float base = number(L, 2);
    uint32_t c = colour_at(L, 3), c2 = lua_isnoneornil(L, 4) ? c : colour_at(L, 4);
    Turn t = s->turn;
    s->turn = (Turn){ 1, 1, 0, 0, 0 };   /* the base is below each point before the turn */
    int n = points(L, s, 1);
    s->turn = t;
    for (int i = 0; i + 1 < n; i++) {
        const float *a = &s->points[i * 2], *b = a + 2;
        float q[4][2];
        place(s, a[0], a[1], q[0]);
        place(s, b[0], b[1], q[1]);
        place(s, b[0], base, q[2]);
        place(s, a[0], base, q[3]);
        quad(L, s, q, c, c2, 1);
    }
    return 0;
}

static int l_text(lua_State *L) {   /* text, x, y, size, colour, align, max width */
    VisScript *s = drawing(L);
    lua_settop(L, 7);
    static const char *const aligns[] = { "left", "center", "right", NULL };
    int align = luaL_checkoption(L, 6, "left", aligns) - 1;
    uint32_t c = colour_at(L, 5);
    float size = number(L, 4) * s->turn.s, x = number(L, 2), y = number(L, 3);
    if (s->scene.ntexts >= VIS_SCRIPT_TEXTS) return luaL_error(L, "A frame can have %d texts at most.", (int)VIS_SCRIPT_TEXTS);
    size_t n;
    const char *t = luaL_tolstring(L, 1, &n);
    if (!n || !(size > 0.5f && size < 5000)) return 0;
    VisShape *v = shape(L, s, VIS_SHAPE_TEXT, c);
    place(s, x, y, v->a);
    v->b[2] = s->turn.c, v->b[3] = s->turn.n;
    int now = s->scene.nshapes;
    finish(s, v);
    if (s->scene.nshapes != now) return 0;
    VisText *o = &s->texts[s->scene.ntexts++];
    if (n > sizeof o->text - 1) {
        n = sizeof o->text - 1;
        while (n && ((unsigned char)t[n] & 0xC0) == 0x80) n--;
    }
    for (size_t i = 0; i < n; i++) o->text[i] = (unsigned char)t[i] < ' ' ? ' ' : t[i];
    o->text[n] = 0;
    o->size = size;
    o->max_width = (float)luaL_optnumber(L, 7, 0) * s->turn.s;
    o->align = align;
    o->shape = now - 1;
    return 0;
}

static int l_picture(lua_State *L) {   /* "cover", x, y, w, h, radius, opacity */
    VisScript *s = drawing(L);
    const char *which = luaL_checkstring(L, 1);
    if (strcmp(which, "cover")) return luaL_error(L, "There is no picture \"%s\". The only picture is \"cover\".", which);
    if (s->in->cover) finish(s, box(L, s, VIS_SHAPE_PICTURE, number(L, 2), number(L, 3), number(L, 4), number(L, 5), (float)luaL_optnumber(L, 6, 0),
                                    pack(1, 1, 1, (float)luaL_optnumber(L, 7, 1))));
    lua_pushboolean(L, s->in->cover);
    return 1;
}

/* ---- the state of the drawing ------------------------------------------------------------------------------------------ */

static int l_push(lua_State *L) {
    VisScript *s = drawing(L);
    if (s->nsaved >= STACK) return luaL_error(L, "push has no pop.");
    s->saved[s->nsaved++] = s->turn;
    return 0;
}
static int l_pop(lua_State *L) {
    VisScript *s = drawing(L);
    if (!s->nsaved) return luaL_error(L, "pop has no push before it.");
    s->turn = s->saved[--s->nsaved];
    return 0;
}
static int l_move(lua_State *L) {
    VisScript *s = drawing(L);
    float p[2];
    place(s, number(L, 1), number(L, 2), p);
    s->turn.x = p[0], s->turn.y = p[1];
    return 0;
}
static int l_rotate(lua_State *L) {
    VisScript *s = drawing(L);
    float a = number(L, 1), c = cosf(a), n = sinf(a);
    Turn t = s->turn;
    s->turn.c = t.c * c - t.n * n, s->turn.n = t.n * c + t.c * n;
    return 0;
}
static int l_scale(lua_State *L) {
    VisScript *s = drawing(L);
    s->turn.s *= fabsf(number(L, 1));
    return 0;
}
static int l_blend(lua_State *L) {
    static const char *const how[] = { "normal", "add", NULL };
    drawing(L)->add = luaL_checkoption(L, 1, NULL, how) == 1;
    return 0;
}
static int l_glow(lua_State *L) {
    drawing(L)->scene.glow = fminf(fmaxf(number(L, 1), 0), 2);
    return 0;
}
static float field(lua_State *L, const char *name, double def, double lo, double hi) {
    lua_getfield(L, 1, name);
    if (!lua_isnil(L, -1) && !lua_isnumber(L, -1)) luaL_error(L, "%s must be a number.", name);
    double v = lua_isnil(L, -1) ? def : lua_tonumber(L, -1);
    lua_pop(L, 1);
    return (float)(v >= lo ? v <= hi ? v : hi : lo);
}
/* The values of the file are for 1/60 second, so the trail is the same at each frame rate. */
static int l_trail(lua_State *L) {
    VisScript *s = drawing(L);
    luaL_checktype(L, 1, LUA_TTABLE);
    float f = s->in->dt * 60;
    s->scene.trail = true;
    s->scene.keep = powf(field(L, "keep", 0.9, 0, 0.995), f);
    s->scene.zoom = powf(field(L, "zoom", 1, 0.5, 2), f);
    s->scene.turn = field(L, "turn", 0, -1, 1) * f;
    s->scene.move_x = field(L, "x", 0, -500, 500) * f;
    s->scene.move_y = field(L, "y", 0, -500, 500) * f;
    return 0;
}

/* ---- visualizer { ... } ------------------------------------------------------------------------------------------------- */

static void text_field(lua_State *L, int t, const char *name, char *out, size_t cap, bool needed) {
    t = lua_absindex(L, t);
    lua_getfield(L, t, name);
    if (lua_type(L, -1) == LUA_TSTRING) {
        size_t n = strlen(lua_tostring(L, -1));
        if (n >= cap) luaL_error(L, "%s is too long.", name);
        memcpy(out, lua_tostring(L, -1), n + 1);
        for (char *c = out; *c; c++) if ((unsigned char)*c < ' ') *c = ' ';
    } else if (needed || !lua_isnil(L, -1)) luaL_error(L, "%s must be a text.", name);
    lua_pop(L, 1);
    if (needed && !out[0]) luaL_error(L, "%s must not be empty.", name);
}
static double number_field(lua_State *L, int t, const char *name, double def, bool needed) {
    t = lua_absindex(L, t);
    lua_getfield(L, t, name);
    if (!lua_isnumber(L, -1) && (needed || !lua_isnil(L, -1))) luaL_error(L, "%s must be a number.", name);
    double v = lua_isnil(L, -1) ? def : lua_tonumber(L, -1);
    if (!isfinite(v)) luaL_error(L, "%s must be a number.", name);
    lua_pop(L, 1);
    return v;
}

static void read_setting(lua_State *L, VisScript *s, int t) {
    VisSetting *v = &s->set[s->nset];
    memset(v, 0, sizeof *v);
    text_field(L, t, "id", v->id, sizeof v->id, true);
    if (v->id[strspn(v->id, "abcdefghijklmnopqrstuvwxyz0123456789_")]) luaL_error(L, "The id \"%s\" can have only a-z, 0-9 and _.", v->id);
    for (int i = 0; i < s->nset; i++) if (!strcmp(s->set[i].id, v->id)) luaL_error(L, "Two settings have the id \"%s\".", v->id);
    text_field(L, t, "label", v->label, sizeof v->label, true);
    char type[16] = "";
    text_field(L, t, "type", type, sizeof type, true);
    if (!strcmp(type, "number")) {
        v->kind = VIS_SET_NUMBER;
        v->min = number_field(L, t, "min", 0, false);
        v->max = number_field(L, t, "max", 1, false);
        if (v->max <= v->min) luaL_error(L, "max of \"%s\" must be larger than min.", v->id);
        v->step = number_field(L, t, "step", (v->max - v->min) / 100, false);
        if (v->step <= 0) luaL_error(L, "step of \"%s\" must be larger than 0.", v->id);
        v->def = number_field(L, t, "default", v->min, false);
        if (v->def < v->min || v->def > v->max) luaL_error(L, "default of \"%s\" must be from min to max.", v->id);
    } else if (!strcmp(type, "switch")) {
        v->kind = VIS_SET_SWITCH;
        lua_getfield(L, t, "default");
        v->def = lua_toboolean(L, -1);
        lua_pop(L, 1);
    } else if (!strcmp(type, "choice")) {
        v->kind = VIS_SET_CHOICE;
        lua_getfield(L, t, "choices");
        if (!lua_istable(L, -1)) luaL_error(L, "\"%s\" needs choices = { \"One\", \"Two\" }.", v->id);
        int n = (int)lua_rawlen(L, -1);
        if (n < 2 || n > VIS_SCRIPT_CHOICES) luaL_error(L, "\"%s\" needs 2 to %d choices.", v->id, (int)VIS_SCRIPT_CHOICES);
        for (int i = 0; i < n; i++) {
            lua_rawgeti(L, -1, i + 1);
            const char *c = lua_type(L, -1) == LUA_TSTRING ? lua_tostring(L, -1) : "";
            if (!c[0] || strlen(c) >= sizeof v->choices[i] || strpbrk(c, "\r\n")) luaL_error(L, "Each choice of \"%s\" must be a text of 1 to 31 bytes.", v->id);
            snprintf(v->choices[i], sizeof v->choices[i], "%s", c);
            lua_pop(L, 1);
        }
        lua_pop(L, 1);
        v->nchoices = n;
        char def[32] = "";
        text_field(L, t, "default", def, sizeof def, false);
        bool found = !def[0];
        for (int i = 0; i < n && !found; i++) if (!strcmp(def, v->choices[i])) v->def = i, found = true;
        if (!found) luaL_error(L, "default of \"%s\" must be one of its choices.", v->id);
    } else if (!strcmp(type, "color")) {
        v->kind = VIS_SET_COLOUR;
        char def[16] = "";
        text_field(L, t, "default", def, sizeof def, true);
        if (!parse_colour(def, &v->colour)) luaL_error(L, "default of \"%s\" must be a color, such as \"#FF8800\".", v->id);
    } else luaL_error(L, "The type \"%s\" isn't known. Use number, switch, choice or color.", type);
    v->value = v->def;
    s->nset++;
}

static int l_visualizer(lua_State *L) {
    VisScript *s = script_of(L);
    if (s->declared || s->drawing) return luaL_error(L, "visualizer { } must be in the file one time.");
    luaL_checktype(L, 1, LUA_TTABLE);
    double api = number_field(L, 1, "api", 0, true);
    if (api > VIS_SCRIPT_API) return luaL_error(L, "This visualizer needs a newer version of Conqueror.");
    if (api != VIS_SCRIPT_API) return luaL_error(L, "api must be 1.");
    text_field(L, 1, "name", s->name, sizeof s->name, true);
    text_field(L, 1, "author", s->author, sizeof s->author, false);
    s->bands = (int)number_field(L, 1, "bands", 64, false);
    if (s->bands < 8 || s->bands > 256) return luaL_error(L, "bands must be from 8 to 256.");
    lua_getfield(L, 1, "settings");
    if (!lua_isnil(L, -1)) {
        luaL_checktype(L, -1, LUA_TTABLE);
        int list = lua_absindex(L, -1), n = (int)lua_rawlen(L, list);
        if (n > VIS_SCRIPT_SETTINGS) return luaL_error(L, "A visualizer can have %d settings at most.", (int)VIS_SCRIPT_SETTINGS);
        for (int i = 1; i <= n; i++) {
            lua_rawgeti(L, list, i);
            if (!lua_istable(L, -1)) return luaL_error(L, "Setting %d must be a table.", i);
            read_setting(L, s, lua_absindex(L, -1));
            lua_pop(L, 1);
        }
    }
    s->declared = true;
    return 0;
}

/* ---- the sandbox ------------------------------------------------------------------------------------------------------- */

static int call_original(lua_State *L) {
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_insert(L, 1);
    lua_call(L, lua_gettop(L) - 1, LUA_MULTRET);
    return lua_gettop(L);
}
/* A finalizer runs without the limits. With __len, a function of the library table can count to any number. */
static void no_field(lua_State *L, int t, const char *name) {
    lua_pushstring(L, name);
    if (lua_rawget(L, t) != LUA_TNIL) luaL_error(L, "A visualizer can't use %s.", name);
    lua_pop(L, 1);
}
static int safe_setmetatable(lua_State *L) {
    if (lua_istable(L, 2)) no_field(L, 2, "__gc"), no_field(L, 2, "__len");
    return call_original(L);
}
static int safe_table(lua_State *L) {
    if (lua_istable(L, 1) && lua_getmetatable(L, 1)) {
        no_field(L, lua_gettop(L), "__len");
        lua_pop(L, 1);
    }
    return call_original(L);
}
static int safe_rep(lua_State *L) {
    size_t n, sep = 0;
    luaL_checklstring(L, 1, &n);
    lua_Integer k = luaL_checkinteger(L, 2);
    if (!lua_isnoneornil(L, 3)) luaL_checklstring(L, 3, &sep);
    if (k > REPEAT_MAX || (k > 0 && (n + sep) > (size_t)(REPEAT_MAX / k))) return luaL_error(L, "The text of string.rep is too long.");
    return call_original(L);
}
static void wrap(lua_State *L, const char *name, lua_CFunction fn) {   /* in the table at the top */
    lua_getfield(L, -1, name);
    lua_pushcclosure(L, fn, 1);
    lua_setfield(L, -2, name);
}
/* Keeps only these names of the table at the top. */
static void keep(lua_State *L, const char *const *names) {
    lua_newtable(L);
    for (int i = 0; names[i]; i++) {
        lua_getfield(L, -2, names[i]);
        lua_setfield(L, -2, names[i]);
    }
}

static int open_all(lua_State *L) {
    static const char *const base[] = { "assert", "error", "getmetatable", "ipairs", "next", "pairs", "rawequal", "rawget", "rawlen", "rawset", "select", "setmetatable",
                                        "tonumber", "tostring", "type", NULL };
    static const char *const text[] = { "byte", "char", "format", "len", "lower", "rep", "reverse", "sub", "upper", NULL };
    static const char *const table[] = { "concat", "insert", "pack", "remove", "sort", "unpack", NULL };
    static const luaL_Reg own[] = {
        { "visualizer", l_visualizer }, { "rgb", l_rgb }, { "hsv", l_hsv }, { "mix", l_mix }, { "fade", l_fade }, { "clamp", l_clamp }, { "lerp", l_lerp },
        { "follow", l_follow }, { "noise", l_noise }, { "background", l_background }, { "rect", l_rect }, { "outline", l_outline }, { "circle", l_circle },
        { "ring", l_ring }, { "spot", l_spot }, { "ball", l_ball }, { "arc", l_arc }, { "line", l_line }, { "polyline", l_polyline }, { "polygon", l_polygon }, { "area", l_area },
        { "text", l_text }, { "picture", l_picture }, { "push", l_push }, { "pop", l_pop }, { "move", l_move }, { "rotate", l_rotate }, { "scale", l_scale },
        { "blend", l_blend }, { "glow", l_glow }, { "trail", l_trail }, { NULL, NULL },
    };
    luaL_requiref(L, LUA_GNAME, luaopen_base, 0);
    wrap(L, "setmetatable", safe_setmetatable);
    keep(L, base);   /* the new table of globals is at the top */
    lua_pushvalue(L, -1);
    lua_rawseti(L, LUA_REGISTRYINDEX, LUA_RIDX_GLOBALS);
    lua_pushvalue(L, -1);
    lua_setglobal(L, LUA_GNAME);
    luaL_requiref(L, LUA_MATHLIBNAME, luaopen_math, 1);
    lua_getfield(L, -1, "randomseed");   /* the same numbers at each start, so an export is the same too */
    lua_pushinteger(L, 1);
    lua_call(L, 1, 0);
    lua_pop(L, 1);
    luaL_requiref(L, LUA_UTF8LIBNAME, luaopen_utf8, 1);
    lua_pop(L, 1);
    luaL_requiref(L, LUA_STRLIBNAME, luaopen_string, 0);
    wrap(L, "rep", safe_rep);
    keep(L, text);
    lua_pushliteral(L, "");      /* ("x"):rep(3) must find the same functions */
    lua_getmetatable(L, -1);
    lua_pushvalue(L, -3);
    lua_setfield(L, -2, "__index");
    lua_pop(L, 2);
    lua_setglobal(L, LUA_STRLIBNAME);
    lua_pop(L, 1);
    luaL_requiref(L, LUA_TABLIBNAME, luaopen_table, 0);
    for (int i = 0; table[i]; i++) if (strcmp(table[i], "pack")) wrap(L, table[i], safe_table);
    keep(L, table);
    lua_setglobal(L, LUA_TABLIBNAME);
    lua_pop(L, 1);
    lua_pushglobaltable(L);
    luaL_setfuncs(L, own, 0);
    /* The tables of the sound. draw gets them through the registry, so the file can use the names again. */
    static const char *const tables[] = { "audio", "song", "setting", "cover", NULL };
    for (int i = 0; tables[i]; i++) { lua_newtable(L); lua_setfield(L, LUA_REGISTRYINDEX, tables[i]); }
    lua_getfield(L, LUA_REGISTRYINDEX, "audio");
    lua_newtable(L), lua_setfield(L, -2, "bands");
    lua_newtable(L), lua_setfield(L, -2, "peaks");
    lua_newtable(L), lua_setfield(L, -2, "wave");
    return 0;
}

typedef struct Source { const char *text; size_t n; const char *name; } Source;
static int start_file(lua_State *L) {
    VisScript *s = script_of(L);
    const Source *f = s->source;
    char chunk[128];
    snprintf(chunk, sizeof chunk, "=%.50s", f->name);
    if (luaL_loadbufferx(L, f->text, f->n, chunk, "t") != LUA_OK) return lua_error(L);
    lua_call(L, 0, 0);
    if (!s->declared) return luaL_error(L, "The file must have visualizer { api = 1, name = \"My visualizer\" }.");
    if (lua_getglobal(L, "draw") != LUA_TFUNCTION) return luaL_error(L, "The file must have function draw() ... end.");
    return 0;
}

VisScript *vis_script_new(const char *text, size_t n, const char *name, char *error, size_t cap) {
    VisScript *s = calloc(1, sizeof *s);
    if (error && cap) error[0] = 0;
    if (n >= 3 && !memcmp(text, "\xEF\xBB\xBF", 3)) text += 3, n -= 3;
    const char *why = NULL;
    if (!s) why = "There isn't enough memory.";
    else if (n > VIS_SCRIPT_MAX) why = "The file is too large. A visualizer can have 256 KB at most.";
    else if (!(s->L = lua_newstate(limit_alloc, s))) why = "There isn't enough memory.";
    if (!why) {
        Source f = { text, n, name };
        lua_sethook(s->L, on_count, LUA_MASKCOUNT, HOOK_EVERY);
        s->source = &f;
        bool ok = run(s, open_all, START_WORK) && run(s, start_file, START_WORK);
        s->source = NULL;
        if (!ok) why = s->error;
    }
    if (!why) return s;
    if (error && cap) {
        snprintf(error, cap, "%s", why);
    }
    vis_script_free(s);
    return NULL;
}

void vis_script_free(VisScript *s) {
    if (!s) return;
    s->work_max = 0;
    if (s->L) lua_close(s->L);
    free(s);
}

const char *vis_script_name(const VisScript *s) { return s->name; }
const char *vis_script_author(const VisScript *s) { return s->author; }
int vis_script_bands(const VisScript *s) { return s->bands; }
const char *vis_script_error(const VisScript *s) { return s->error; }

/* ---- the settings ------------------------------------------------------------------------------------------------------- */

int vis_script_setting_count(const VisScript *s) { return s->nset; }
const VisSetting *vis_script_setting(const VisScript *s, int i) { return i >= 0 && i < s->nset ? &s->set[i] : NULL; }

void vis_script_set(VisScript *s, int i, double value) {
    if (i < 0 || i >= s->nset || !isfinite(value)) return;
    VisSetting *v = &s->set[i];
    double lo = 0, hi = v->kind == VIS_SET_SWITCH ? 1 : v->kind == VIS_SET_CHOICE ? v->nchoices - 1 : NCOLOURS - 1;
    if (v->kind == VIS_SET_NUMBER) lo = v->min, hi = v->max;
    else value = floor(value + 0.5);
    v->value = value < lo ? lo : value > hi ? hi : value;
}
void vis_script_reset(VisScript *s) { for (int i = 0; i < s->nset; i++) s->set[i].value = s->set[i].def; }

static const char *value_text(const VisSetting *v, char buf[40]) {
    if (v->kind == VIS_SET_CHOICE) return v->choices[(int)v->value];
    if (v->kind == VIS_SET_COLOUR) return COLOURS[(int)v->value].name;
    if (v->kind == VIS_SET_SWITCH) return v->value != 0 ? "yes" : "no";
    snprintf(buf, 40, "%.6g", v->value);
    return buf;
}
void vis_script_values(const VisScript *s, char *out, size_t cap) {
    size_t n = 0;
    out[0] = 0;
    for (int i = 0; i < s->nset; i++) {
        const VisSetting *v = &s->set[i];
        char buf[40];
        if (v->value == v->def) continue;
        int w = snprintf(out + n, cap - n, "%s=%s\n", v->id, value_text(v, buf));
        if (w < 0 || (size_t)w >= cap - n) { out[n] = 0; return; }
        n += (size_t)w;
    }
}
void vis_script_set_values(VisScript *s, const char *lines) {
    while (*lines) {
        size_t n = strcspn(lines, "\r\n");
        char line[128];
        if (n < sizeof line) {
            memcpy(line, lines, n);
            line[n] = 0;
            char *eq = strchr(line, '='), buf[40];
            if (eq) *eq++ = 0;
            for (int i = 0; eq && i < s->nset; i++) {
                VisSetting *v = &s->set[i];
                if (strcmp(v->id, line)) continue;
                if (v->kind == VIS_SET_NUMBER) {
                    char *end;
                    double x = strtod(eq, &end);
                    if (end != eq && !*end) vis_script_set(s, i, x);
                } else {
                    double was = v->value;
                    int count = v->kind == VIS_SET_SWITCH ? 2 : v->kind == VIS_SET_CHOICE ? v->nchoices : NCOLOURS, k = 0;
                    for (; k < count; k++) { v->value = k; if (!strcmp(value_text(v, buf), eq)) break; }
                    if (k == count) v->value = was;
                }
            }
        }
        lines += n;
        while (*lines == '\r' || *lines == '\n') lines++;
    }
}

/* ---- a frame ------------------------------------------------------------------------------------------------------------ */

static void set_number(lua_State *L, const char *name, double v) { lua_pushnumber(L, v); lua_setfield(L, -2, name); }
static void set_bool(lua_State *L, const char *name, bool v) { lua_pushboolean(L, v); lua_setfield(L, -2, name); }
static void global_number(lua_State *L, const char *name, double v) { lua_pushnumber(L, v); lua_setglobal(L, name); }

/* The cover colour, bright enough for a dark background. */
static uint32_t cover_colour(const uint8_t c[3]) {
    float v[3], m = 0;
    for (int i = 0; i < 3; i++) v[i] = (float)c[i] / 255.0f, m = fmaxf(m, v[i]);
    float k = m < 0.85f ? 0.85f / fmaxf(m, 0.05f) : 1;
    return pack(v[0] * k, v[1] * k, v[2] * k, 1);
}

static void push_sound(lua_State *L, VisScript *s) {
    const VisScriptIn *in = s->in;
    const VisAudio *a = in->audio;
    double sum[3] = { 0, 0, 0 }, n[3] = { 0, 0, 0 };
    bool sound = a && a->nbands > 0 && !in->idle;
    lua_getfield(L, LUA_REGISTRYINDEX, "audio");
    lua_getfield(L, -1, "bands");
    lua_getfield(L, -2, "peaks");
    for (int i = 0; i < s->bands; i++) {
        float level = 0, peak = 0, f0, f1;
        if (in->idle) {
            float x = (float)i / (float)s->bands;
            level = peak = 0.14f + 0.07f * sinf(x * 9 + (float)fmod(in->time, 1000) * 0.9f) + 0.05f * sinf(x * 21 - (float)fmod(in->time, 1000) * 0.6f);
        } else if (sound) {
            int k = i * a->nbands / s->bands;
            level = a->level[k], peak = a->peak[k];
        }
        vis_band_edges(s->bands, i, &f0, &f1);
        int part = f0 < 250 ? 0 : f0 < 4000 ? 1 : 2;
        sum[part] += level, n[part]++;
        lua_pushnumber(L, level), lua_rawseti(L, -3, i + 1);
        lua_pushnumber(L, peak), lua_rawseti(L, -2, i + 1);
    }
    lua_pop(L, 2);
    /* The wave starts where it goes up through 0, so a steady note stands still. */
    lua_getfield(L, -1, "wave");
    int from = VIS_FFT_N / 2 - VIS_SCRIPT_WAVE, step = 2;
    if (in->samples && sound)
        for (int i = from - 400; i < from + 400; i++) if (in->samples[i] < 0 && in->samples[i + 1] >= 0) { from = i; break; }
    for (int i = 0; i < VIS_SCRIPT_WAVE; i++) {
        float v = in->idle ? 0.06f * sinf((float)i * 0.05f + (float)fmod(in->time, 1000) * 1.3f) : sound && in->samples ? 0.5f * (in->samples[from + i * step] + in->samples[from + i * step + 1]) : 0;
        lua_pushnumber(L, v), lua_rawseti(L, -2, i + 1);
    }
    lua_pop(L, 1);
    set_number(L, "bass", sound ? a->bass : in->idle ? 0.12 : 0);
    set_number(L, "mid", n[1] ? sum[1] / n[1] : 0);
    set_number(L, "treble", n[2] ? sum[2] / n[2] : 0);
    set_number(L, "level", (sum[0] + sum[1] + sum[2]) / s->bands);
    set_number(L, "beat", sound ? a->beat : 0);
    set_number(L, "kick", sound ? a->kick : 0);
    set_bool(L, "beat_now", sound && a->beat_now);
    set_bool(L, "kick_now", sound && a->kick_now);
    lua_setglobal(L, "audio");
}

static int frame(lua_State *L) {
    VisScript *s = script_of(L);
    const VisScriptIn *in = s->in;
    global_number(L, "width", s->scene.width);
    global_number(L, "height", s->scene.height);
    global_number(L, "time", in->time);
    global_number(L, "dt", in->dt);
    lua_pushboolean(L, in->motion), lua_setglobal(L, "motion");
    push_sound(L, s);

    lua_getfield(L, LUA_REGISTRYINDEX, "song");
    lua_pushstring(L, in->title ? in->title : ""), lua_setfield(L, -2, "title");
    lua_pushstring(L, in->artist ? in->artist : ""), lua_setfield(L, -2, "artist");
    double pos = in->position >= 0 ? in->position : 0, dur = in->duration > 0 ? in->duration : 0;
    set_number(L, "position", pos);
    set_number(L, "duration", dur);
    set_number(L, "progress", dur > 0 ? clamp01((float)(pos / dur)) : 0);
    set_bool(L, "paused", in->paused);
    lua_setglobal(L, "song");

    const VisCoverColours *k = in->colours;
    uint32_t c1 = k && k->found ? cover_colour(k->primary) : 0x4D8BFFFF, c2 = k && k->found ? cover_colour(k->secondary) : 0x4DE8FFFF;
    lua_getfield(L, LUA_REGISTRYINDEX, "cover");
    set_bool(L, "found", in->cover);
    lua_pushinteger(L, c1), lua_setfield(L, -2, "color1");
    lua_pushinteger(L, c2), lua_setfield(L, -2, "color2");
    lua_setglobal(L, "cover");

    lua_getfield(L, LUA_REGISTRYINDEX, "setting");
    for (int i = 0; i < s->nset; i++) {
        const VisSetting *v = &s->set[i];
        if (v->kind == VIS_SET_NUMBER) lua_pushnumber(L, v->value);
        else if (v->kind == VIS_SET_SWITCH) lua_pushboolean(L, v->value != 0);
        else if (v->kind == VIS_SET_CHOICE) lua_pushstring(L, v->choices[(int)v->value]);
        else lua_pushinteger(L, v->value == 0 ? v->colour : v->value == 1 ? c1 : COLOURS[(int)v->value].value);
        lua_setfield(L, -2, v->id);
    }
    lua_setglobal(L, "setting");

    lua_getglobal(L, "draw");
    lua_call(L, 0, 0);
    return 0;
}

const VisScene *vis_script_draw(VisScript *s, const VisScriptIn *in) {
    if (!s || s->dead) return NULL;
    VisScriptIn own = *in;
    if (!(own.dt >= 0)) own.dt = 0;
    if (own.dt > 0.25f) own.dt = 0.25f;
    if (!(own.aspect > 0.05f)) own.aspect = 0.05f;
    if (own.aspect > 20) own.aspect = 20;
    s->in = &own;
    s->scene = (VisScene){ .shapes = s->shapes, .texts = s->texts, .zoom = 1, .glow = 0.6f,
                           .width = own.aspect >= 1 ? 1000 * own.aspect : 1000, .height = own.aspect >= 1 ? 1000 : 1000 / own.aspect };
    s->turn = (Turn){ 1, 1, 0, 0, 0 };
    s->nsaved = 0;
    s->add = false;
    s->drawing = true;
    bool ok = run(s, frame, FRAME_WORK);
    s->drawing = false;
    s->in = NULL;
    return ok ? &s->scene : NULL;
}

/* ---- the check for an author --------------------------------------------------------------------------------------------- */

/* Made-up music with 2 beats in each second. Draws frames frames; the largest number of shapes goes to *most. */
static bool play(VisScript *s, float aspect, int frames, int mode, int *most) {
    static VisAudio a;
    static float samples[VIS_FFT_N];
    static const VisCoverColours colours = { true, { 200, 80, 40 }, { 40, 90, 200 } };
    memset(&a, 0, sizeof a);
    a.nbands = vis_script_bands(s);
    for (int f = 0; f < frames; f++) {
        double t = f / 60.0, hit = fmod(t, 0.5);
        for (int i = 0; i < a.nbands; i++) {
            a.level[i] = mode == 1 ? 0 : clamp01(0.5f + 0.5f * sinf((float)i * 0.3f + (float)t * 3)) * (float)exp(-hit * 3);
            a.peak[i] = mode == 1 ? 0 : fmaxf(a.level[i], a.peak[i] - 0.01f);
        }
        for (int i = 0; i < VIS_FFT_N; i++) samples[i] = mode == 1 ? 0 : 0.8f * sinf((float)i * 0.03f + (float)t * 7);
        a.beat_now = a.kick_now = mode != 1 && f % 30 == 0;
        a.bass = a.beat = a.kick = mode == 1 ? 0 : (float)exp(-hit * 5);
        VisScriptIn in = { .audio = mode == 1 ? NULL : &a, .samples = mode == 1 ? NULL : samples, .aspect = aspect, .time = t, .position = mode ? -1 : t,
                           .duration = mode ? -1 : 200, .dt = 1 / 60.0f, .motion = mode == 0, .cover = mode == 0, .idle = mode == 2, .paused = mode == 2,
                           .title = mode ? "" : "Night Drive", .artist = mode ? NULL : "Made Up", .colours = mode ? NULL : &colours };
        const VisScene *scene = vis_script_draw(s, &in);
        if (!scene) return false;
        if (scene->nshapes > *most) *most = scene->nshapes;
    }
    return true;
}

bool vis_script_check(const char *text, size_t n, const char *name, char *out, size_t cap) {
    static const char *const modes[] = { "with music", "with silence, no cover and no names", "on pause" };
    int most = 0, settings = 1;
    out[0] = 0;
    for (int i = -1; i < settings; i++) {
        /* -1: the usual start. Then each setting with its smallest and its largest value, or with each choice. */
        for (int k = 0; k < (i < 0 ? 3 : VIS_SCRIPT_CHOICES); k++) {
            char why[512];
            VisScript *s = vis_script_new(text, n, name, why, sizeof why);
            if (!s) { snprintf(out, cap, "%s", why); return false; }
            settings = vis_script_setting_count(s);
            const VisSetting *v = vis_script_setting(s, i);
            int values = !v ? 3 : v->kind == VIS_SET_CHOICE ? v->nchoices : 2;
            if (i >= 0 && (!v || k >= values)) { vis_script_free(s); break; }
            if (v) vis_script_set(s, i, v->kind == VIS_SET_NUMBER ? (k ? v->max : v->min) : k);
            bool ok = play(s, 16 / 9.0f, v ? 60 : 240, v ? 0 : k, &most) && play(s, 9 / 16.0f, v ? 30 : 120, v ? 0 : k, &most);
            if (!ok && v) snprintf(out, cap, "%s (with the setting \"%s\")", vis_script_error(s), v->label);
            else if (!ok) snprintf(out, cap, "%s (%s)", vis_script_error(s), modes[k]);
            else snprintf(out, cap, "%s: no errors. \"%s\" has %d %s and draws up to %d shapes in a frame.", name, vis_script_name(s), settings,
                          settings == 1 ? "setting" : "settings", most);
            vis_script_free(s);
            if (!ok) return false;
        }
    }
    return true;
}
