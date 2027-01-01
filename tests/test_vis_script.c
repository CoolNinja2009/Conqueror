/* test-text: as it is
 * The visualisers of other people (src/play/vis_script.c): the sandbox, the limits, the settings, the shapes, and all built-in files. */
#include "test.h"
#include "vis_script.h"

#include <math.h>
#include <stdlib.h>

#define HEAD "visualizer { api = 1, name = \"Test\" }\n"
static char why[512];

static VisScript *load(const char *text) { return vis_script_new(text, strlen(text), "test.cqvis", why, sizeof why); }
static const VisScene *draw(VisScript *s, float aspect) {
    static VisAudio a;
    a.nbands = 64;
    for (int i = 0; i < 64; i++) a.level[i] = (float)i / 64, a.peak[i] = 1;
    a.bass = 0.5f;
    VisScriptIn in = { .audio = &a, .aspect = aspect, .time = 1, .dt = 1 / 60.0f, .position = 50, .duration = 200, .motion = true, .cover = true, .title = "Song", .artist = "Artist" };
    return vis_script_draw(s, &in);
}
/* The error of the start or of the first frame; "" when there is none. */
static const char *fails(const char *text) {
    VisScript *s = load(text);
    if (!s) return why;
    static char out[512];
    snprintf(out, sizeof out, "%s", draw(s, 1) ? "" : vis_script_error(s));
    if (out[0]) CHECK(!draw(s, 1));   /* it never runs again */
    vis_script_free(s);
    return out;
}
#define HAS(text, part) do { const char *e_ = fails(text); CHECK(strstr(e_, part) != NULL); if (!strstr(e_, part)) printf("    got \"%s\"\n", e_); } while (0)
#define FINE(text) do { const char *e_ = fails(text); CHECK(!e_[0]); if (e_[0]) printf("    got \"%s\"\n", e_); } while (0)
#define BODY(code) HEAD "function draw() " code " end"

TEST(start) {
    HAS("function draw() end", "visualizer {");
    HAS(HEAD, "function draw()");
    HAS("visualizer { api = 2, name = \"x\" }", "newer version");
    HAS("visualizer { api = 1 }", "name must be a text");
    HAS(HEAD HEAD "function draw() end", "one time");
    HAS("x = = 1", "test.cqvis:1:");
    HAS(HEAD "circle(1, 1, 1, \"#fff\")\nfunction draw() end", "only in the function draw");
    HAS("\x1bLua", "attempt to load a binary chunk");
    FINE("\xEF\xBB\xBF" BODY(""));
    HAS(BODY("\n\ncircel(1, 2, 3)"), "test.cqvis:4: attempt to call a nil value (global 'circel')");
    HAS(BODY("circle(1, 2)"), "bad argument #3 to 'circle'");
    HAS(BODY("circle(1, 2, 3, \"red\")"), "isn't a color");
    HAS(BODY("error({})"), "no text");
}

TEST(ball) {
    VisScript *s = load(BODY("ball(100, 200, 300, 4, 2.5, \"#fff\") ball(1, 2, 3, -1, 0, \"#fff\", 2, 70000, 9999) circle(1, 1, 1, \"#fff\")"));
    const VisScene *c = s ? draw(s, 1) : NULL;
    CHECK(c && c->nshapes == 3);
    if (c) {
        const VisShape *a = &c->shapes[0], *b = &c->shapes[1];
        CHECK((int)a->k[0] == VIS_SHAPE_BALL && a->a[0] == 100 && a->a[2] == 300 && a->a[3] == 1);
        CHECK(a->b[0] == 2.5f && a->b[1] == 1 && a->b[3] == VIS_BALL_SIDE);
        CHECK(b->a[3] == 0 && b->b[1] == 2 && b->b[2] == 70000 - 65536 && b->b[3] == VIS_BALL_SIDE);
    }
    vis_script_free(s);
    FINE(BODY("for i = 1, 4 do ball(1, 1, 1, 1, 1, \"#fff\") end"));
    FINE(BODY("ball(0/0, 1, 1, 0/0, 1/0, \"#fff\", 0/0, 0/0, 0/0)"));
    HAS(BODY("for i = 1, 5 do ball(1, 1, 1, 1, 1, \"#fff\") end"), "4 balls at most");
}

TEST(sandbox) {
    static const char *const gone[] = { "io", "os", "debug", "package", "require", "load", "loadfile", "dofile", "pcall", "xpcall", "coroutine", "collectgarbage", "print",
        "string.find", "string.gsub", "string.match", "string.gmatch", "string.dump", "(\"\").find", "getmetatable(\"\").__index.gsub", "table.move" };
    for (size_t i = 0; i < sizeof gone / sizeof gone[0]; i++) {
        char text[256];
        snprintf(text, sizeof text, BODY("assert(%s == nil, \"there\")"), gone[i]);
        const char *e = fails(text);
        CHECK(!e[0]);
        if (e[0]) printf("    %s: %s\n", gone[i], e);
    }
    FINE(BODY("assert((\"ab\"):rep(2) == \"abab\" and math.floor(2.5) == 2 and #table.pack(1, 2) == 2)"));
    HAS(BODY("setmetatable({}, { __gc = function() end })"), "can't use __gc");
    HAS(BODY("setmetatable({}, { __len = function() return 1e18 end })"), "can't use __len");
    HAS(BODY("local m = {} local t = setmetatable({}, m) m.__len = function() return 1 << 60 end table.insert(t, 1, 1)"), "can't use __len");
}

/* None of these may hang, and each must stop soon. */
TEST(limits) {
    HAS(BODY("while true do end"), "too much time");
    HAS(HEAD "while true do end", "too much time");
    HAS(BODY("local t = {} while true do t[#t + 1] = { 1, 2, 3 } end"), "too much");
    HAS(BODY("local s = (\"x\"):rep(60000) while true do s = s .. s end"), "too much");
    HAS(BODY("local s = (\"x\"):rep(60000) for i = 1, 7 do s = s .. s end while true do local y = s .. \"a\" end"), "too much time");
    HAS(BODY("(\"\"):rep(1 << 60)"), "too long");
    HAS(BODY("(\"abc\"):rep(65536)"), "too long");
    HAS(BODY("local function f() return f() + 1 end f()"), "too much memory");
    HAS(BODY("local x <close> = setmetatable({}, { __close = function() while true do end end }) while true do end"), "too much time");
    HAS(BODY("for i = 1, 30000 do circle(1, 1, 1, \"#fff\") end"), "20000 shapes");
    HAS(BODY("for i = 1, 40 do text(\"a\", 1, 1, 20, \"#fff\") end"), "texts at most");
    HAS(BODY("for i = 1, 40 do push() end"), "no pop");
    HAS(BODY("pop()"), "no push");
    FINE(BODY("for i = 1, 20000 do circle(i, 1, 1, \"#fff\") end"));
}

TEST(settings) {
    const char *text = "visualizer { api = 1, name = \"S\", author = \"A\", bands = 32, settings = {\n"
        "{ id = \"n\", label = \"N\", type = \"number\", min = 1, max = 5, default = 2 },\n"
        "{ id = \"s\", label = \"S\", type = \"switch\", default = true },\n"
        "{ id = \"c\", label = \"C\", type = \"choice\", choices = { \"One\", \"Two words\" } },\n"
        "{ id = \"k\", label = \"K\", type = \"color\", default = \"#102030\" } } }\n"
        "function draw() circle(setting.n, setting.s and 1 or 0, #setting.c, setting.k) end";
    VisScript *s = load(text);
    CHECK(s != NULL);
    if (!s) { printf("    %s\n", why); return; }
    char v[VIS_SCRIPT_VALUES];
    CHECK(!strcmp(vis_script_name(s), "S") && !strcmp(vis_script_author(s), "A") && vis_script_bands(s) == 32 && vis_script_setting_count(s) == 4);
    vis_script_values(s, v, sizeof v);
    CHECK(!v[0]);
    const VisScene *f = draw(s, 1);
    CHECK(f && f->nshapes == 1 && f->shapes[0].a[0] == 2 && f->shapes[0].a[1] == 1 && f->shapes[0].a[2] == 3 && fabsf(f->shapes[0].c1[2] - 48 / 255.0f) < 1e-4f);
    vis_script_set(s, 0, 99), vis_script_set(s, 1, 0), vis_script_set(s, 2, 1), vis_script_set(s, 3, 2), vis_script_set(s, 9, 1);
    vis_script_values(s, v, sizeof v);
    CHECK(!strcmp(v, "n=5\ns=no\nc=Two words\nk=Red\n"));
    f = draw(s, 1);
    CHECK(f && f->shapes[0].a[0] == 5 && f->shapes[0].a[1] == 0 && f->shapes[0].a[2] == 9 && f->shapes[0].c1[0] == 1);
    vis_script_reset(s);
    vis_script_set_values(s, "k=Nothing\nx=1\nn=abc\nn\nc=Two words\r\ns=no\n");
    vis_script_values(s, v, sizeof v);
    CHECK(!strcmp(v, "s=no\nc=Two words\n"));
    vis_script_free(s);
#define SET(one) "visualizer { api = 1, name = \"S\", settings = { { id = \"a\", label = \"A\", " one " } } } function draw() end"
    HAS(SET("type = \"knob\""), "isn't known");
    HAS(SET("type = \"number\", min = 2, max = 1"), "larger than min");
    HAS(SET("type = \"number\", min = 0, max = 1, default = 3"), "from min to max");
    HAS(SET("type = \"choice\", choices = { \"One\" }"), "2 to 8 choices");
    HAS(SET("type = \"choice\", choices = { \"One\", \"Two\" }, default = \"Three\""), "one of its choices");
    HAS(SET("type = \"color\", default = \"red\""), "must be a color");
    HAS("visualizer { api = 1, name = \"S\", settings = { { id = \"A b\", label = \"A\", type = \"switch\" } } }", "can have only");
}

static const VisShape *one(const char *code, float aspect) {   /* the last shape of a frame */
    static VisShape v;
    char text[1024];
    snprintf(text, sizeof text, BODY("%s"), code);
    VisScript *s = load(text);
    const VisScene *f = s ? draw(s, aspect) : NULL;
    memset(&v, 0, sizeof v);
    v.k[0] = -1;
    if (!f) printf("    %s\n", s ? vis_script_error(s) : why);
    else if (f->nshapes) v = f->shapes[f->nshapes - 1];
    vis_script_free(s);
    return &v;
}
#define CLOSE(a, b) CHECK(fabs((double)(a) - (b)) < 1e-2)

TEST(shapes) {
    const VisShape *v = one("circle(width, height, 10, \"#fff\")", 2);
    CLOSE(v->a[0], 2000); CLOSE(v->a[1], 1000);
    v = one("circle(width, height, 10, \"#fff\")", 0.5f);
    CLOSE(v->a[0], 1000); CLOSE(v->a[1], 2000);
    v = one("rect(10, 20, 100, 40, \"#fff\", 90)", 1);
    CLOSE(v->a[0], 60); CLOSE(v->a[1], 40); CLOSE(v->a[2], 50); CLOSE(v->a[3], 20); CLOSE(v->b[0], 20);
    v = one("move(100, 100) rotate(math.pi / 2) scale(2) circle(10, 0, 5, \"#fff\")", 1);
    CLOSE(v->a[0], 100); CLOSE(v->a[1], 120); CLOSE(v->a[2], 10);
    v = one("push() move(5, 5) pop() circle(1, 1, 5, \"#fff\")", 1);
    CLOSE(v->a[0], 1);
    v = one("blend(\"add\") line(0, 0, 0, 100, 10, \"#ff000080\", \"#0000ff\")", 1);
    CLOSE(v->a[2], 55); CLOSE(v->a[3], 5); CLOSE(v->b[3], 1); CLOSE(v->k[1], 1); CLOSE(v->k[2], 1); CLOSE(v->c1[3], 128 / 255.0); CLOSE(v->c2[2], 1);
    CHECK(one("circle(0 / 0, 1, 1, \"#fff\")", 1)->k[0] == -1);
    CHECK(one("circle(math.huge, 1, 1, \"#fff\")", 1)->k[0] == -1);
    CHECK(one("text(\"a\", 0 / 0, 1, 20, \"#fff\")", 1)->k[0] == -1);
    CHECK(one("polyline({ 1, 1 }, 5, \"#fff\")", 1)->k[0] == -1);
    CHECK(one("polyline({ 1, 1, 1, 1, 1, 1 }, 5, \"#fff\", true)", 1)->k[0] == -1);
    v = one("polyline({ 0, 0, 100, 0 }, 10, \"#fff\")", 1);
    CHECK((int)v->k[0] == VIS_SHAPE_QUAD && (int)v->k[3] == 15);
    CLOSE(v->a[1], -5); CLOSE(v->a[2], 100); CLOSE(v->b[1], 5);
    v = one("area({ 0, 10, 50, 20 }, 100, \"#fff\", \"#000\")", 1);
    CLOSE(v->a[1], 10); CLOSE(v->a[3], 20); CLOSE(v->b[1], 100); CLOSE(v->c2[0], 0);
    HAS(BODY("polyline({ 1, 2, 3 }, 5, \"#fff\")"), "an x and a y");
    HAS(BODY("polyline({ 1, {}, 3, 4 }, 5, \"#fff\")"), "isn't two numbers");
    HAS(BODY("picture(\"dog\", 1, 1, 1, 1)"), "only picture");
    FINE(BODY("assert(audio.bands[1] == 0 and audio.bands[64] > 0.9 and #audio.wave == 512 and audio.bass == 0.5)"));
    FINE(BODY("assert(song.title == \"Song\" and song.progress == 0.25 and cover.found and motion)"));
    FINE(BODY("assert(hsv(0, 1, 1) == rgb(1, 0, 0) and hsv(1 / 3, 1, 1) == rgb(0, 1, 0) and hsv(-1 / 3, 1, 1) == rgb(0, 0, 1))"));
    FINE(BODY("assert(mix(\"#000\", \"#fff\", 1) == rgb(1, 1, 1) and fade(\"#fff\", 0) == 0xFFFFFF00 and clamp(3) == 1 and lerp(2, 4, 0.5) == 3)"));
    FINE(BODY("audio = nil song = nil width = nil"));
    /* the same trail at each frame rate */
    VisScript *s = load(BODY("trail { keep = 0.81, zoom = 1.21, x = 4 }"));
    VisScriptIn in = { .aspect = 1, .dt = 1 / 120.0f };
    const VisScene *f = vis_script_draw(s, &in);
    CHECK(f && f->trail);
    if (f) { CLOSE(f->keep, 0.9); CLOSE(f->zoom, 1.1); CLOSE(f->move_x, 2); }
    vis_script_free(s);
}

/* Two starts of one file give the same frames (an export is the same as what the user saw). */
TEST(same) {
    const char *text = BODY("for i = 1, 50 do circle(math.random() * 100, noise(i * 0.3) * 50, 3, \"#fff\") end");
    VisScript *a = load(text), *b = load(text);
    for (int i = 0; i < 3; i++) {
        const VisScene *x = draw(a, 1), *y = draw(b, 1);
        CHECK(x && y && x->nshapes == 50 && !memcmp(x->shapes, y->shapes, sizeof *x->shapes * 50));
    }
    vis_script_free(a);
    vis_script_free(b);
}

TEST(built_in) {
    static const char *const names[] = { "starter", "halo", "warp", "ridges", "fireflies", "NCS/ncs_ring" };
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
        char path[1024], out[600];
        snprintf(path, sizeof path, VISUALIZERS "/%s.cqvis", names[i]);
        FILE *f = fopen(path, "rb");
        CHECK(f != NULL);
        if (!f) continue;
        static char text[VIS_SCRIPT_MAX];
        size_t n = fread(text, 1, sizeof text, f);
        fclose(f);
        CHECK(vis_script_check(text, n, names[i], out, sizeof out));
        printf("  %s\n", out);
    }
    char out[600];
    const char *bad = BODY("if song.title == \"\" then x() end");
    CHECK(!vis_script_check(bad, strlen(bad), "bad.cqvis", out, sizeof out) && strstr(out, "no cover"));
}

/* The examples of the guide (docs/visualizer-sdk/README.md) are complete files. */
static void guide(void) {
    FILE *f = fopen(VISUALIZERS "/../docs/visualizer-sdk/README.md", "rb");
    CHECK(f != NULL);
    if (!f) return;
    static char text[65536];
    text[fread(text, 1, sizeof text - 1, f)] = 0;
    fclose(f);
    int examples = 0;
    for (char *at = text; (at = strstr(at, "```lua")) != NULL;) {
        at = strchr(at, '\n') + 1;
        char *end = strstr(at, "```"), out[600];
        CHECK(end != NULL);
        if (!end) return;
        bool ok = vis_script_check(at, (size_t)(end - at), "example", out, sizeof out);
        if (!ok) printf("  %s\n", out);
        CHECK(ok);
        examples++;
        at = end + 3;
    }
    CHECK(examples == 3);
}

int main(void) {
    RUN(start);
    RUN(ball);
    RUN(sandbox);
    RUN(limits);
    RUN(settings);
    RUN(shapes);
    RUN(same);
    RUN(built_in);
    RUN(guide);
    return TEST_EXIT();
}
