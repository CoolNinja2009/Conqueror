/* test-text: as it is
 * Shapes from files of the user: correct files, damaged files and random bytes. */
#include "shapes_own.h"
#include "test.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static bool add(const char *name, const char *text) { return own_add(name, text, strlen(text)); }
static bool make(int own, float *wide) {
    Cloud c;
    if (!shapes_make(shapes_built() + own, &c)) return false;
    bool ok = c.n >= 20000;
    *wide = 0;
    for (int i = 0; i < c.n; i++) {
        const float *p = &c.p[i].x;
        for (int k = 0; k < 8; k++) ok = ok && isfinite(p[k]);
        *wide = fmaxf(*wide, fabsf(p[0]));
    }
    shapes_free(&c);
    return ok && *wide > 0.3f && *wide < 3.2f;
}
TEST(kinds) {
    CHECK(own_kind("a.OBJ") == OWN_OBJ && own_kind("b.stl") == OWN_STL && own_kind("c.csv") == OWN_POINTS && own_kind("d.JPG") == OWN_PICTURE && own_kind("words.txt") == OWN_WORDS);
    CHECK(own_kind(".obj") == OWN_NONE && own_kind("song.mp3") == OWN_NONE && own_kind("") == OWN_NONE);
}
TEST(files) {
    float w;
    int built = shapes_count(), first, n;
    CHECK(built == shapes_built());
    CHECK(add("My cube.obj", "# x\nv 0 0 0\r\nv 1 0 0\nv 1 1 0\nv 0 1 0\nv 0 0 1\nv 1 0 1\nv 1 1 1\nv 0 1 1\nvn 0 0 1\nvt 0 0\nf 1/1/1 2/1/1 3/1/1 4/1/1\nf -4//1 -3//1 -2//1 -1//1\nf 1 2 6 5\n  f 4 3 7 8"));
    CHECK(!strcmp(own_name(0), "My cube") && make(0, &w));
    CHECK(add("dots.obj", "v 0 0 0\nv 1 2 3\nv 2 1 0") && make(1, &w));
    CHECK(add("t.stl", "solid t\nfacet normal 0 0 1\nouter loop\nvertex 0 0 0\nvertex 1 0 0\nvertex 0 1 1\nendloop\nendfacet\nendsolid") && make(2, &w));
    unsigned char bin[84 + 100] = { 0 };
    bin[80] = 2;
    float tri[9] = { 0, 0, 0, 1, 0, 0, 0, 1, 1 };
    memcpy(bin + 84 + 12, tri, sizeof tri), memcpy(bin + 134 + 12, tri, sizeof tri);
    CHECK(own_add("bin.stl", bin, sizeof bin) && make(3, &w));
    CHECK(add("p.csv", "x,y,z\n1,2,3\n4;5;6\n7 8 9\n-1,0\nno") && make(4, &w));
    unsigned char px[64 * 32];
    for (int i = 0; i < 64 * 32; i++) px[i] = (unsigned char)(i % 64 < 32 ? 255 : 0);
    CHECK(own_add_pixels("sun.png", px, 64, 32, 0.3f) && !strcmp(own_name(5), "sun") && make(5, &w));
    CHECK(own_add_pixels("Hello. World", px, 64, 32, 0.05f) && !strcmp(own_name(6), "Hello. World"));
    CHECK(shapes_count() == built + 7 && !strcmp(shapes_name(built + 6), "Hello. World"));
    shapes_group(shapes_groups() - 1, &first, &n);
    CHECK(first == built && n == 7);
    own_clear();
    CHECK(shapes_count() == built);
    Cloud c;
    CHECK(!shapes_make(built, &c));
}
TEST(damaged) {
    CHECK(!add("a.obj", "") && !add("a.obj", "hello") && !add("a.obj", "f 1 2 3") && !add("a.obj", "v 0 0 0\nv 0 0 0\nv 0 0 0\nf 1 2 3"));
    float w;
    CHECK(add("a.obj", "v nan inf 1e99\nv 1\nf 1 2 99999999999999999999 -5 0") && make(0, &w));      /* two points are left */
    CHECK(!add("a.stl", "solid") && !add("a.stl", "vertex vertex vertex 1") && !add("a.csv", ",,,\n;;") && !add("a.bin", "v 1 2 3"));
    unsigned char head[90] = { 0 };
    memset(head + 80, 255, 4);
    CHECK(!own_add("huge.stl", head, sizeof head));                   /* more triangles than bytes */
    unsigned char dark[16] = { 0 };
    CHECK(!own_add_pixels("dark", dark, 4, 4, 1) && !own_add_pixels("none", dark, 0, 4, 1));
    srand(3);
    static char junk[4000];
    static const char SOME[] = "vf 0123456789.-+e/\n\n,; xnaif";
    for (int k = 0; k < 600; k++) {
        size_t n = (size_t)(rand() % (int)sizeof junk) + 1;
        for (size_t i = 0; i < n; i++) junk[i] = k % 3 ? SOME[rand() % (sizeof SOME - 1)] : (char)rand();
        const char *name = k % 4 == 0 ? "r.obj" : k % 4 == 1 ? "r.stl" : k % 4 == 2 ? "r.csv" : "r.obj";
        if (own_add(name, junk, n) && k % 20 == 0) {
            Cloud c;
            if (shapes_make(shapes_count() - 1, &c)) {
                int bad = 0;
                for (int i = 0; i < c.n; i++) bad += !isfinite(c.p[i].x) || !isfinite(c.p[i].y) || !isfinite(c.p[i].z);
                CHECK(!bad);
                shapes_free(&c);
            }
        }
        if (own_count() > 250) own_clear();
    }
    own_clear();
}
int main(void) { RUN(kinds); RUN(files); RUN(damaged); return TEST_EXIT(); }
