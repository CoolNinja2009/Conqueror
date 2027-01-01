/* shapes_own.c: see shapes_own.h. The files come from anywhere, so each number and each index is checked. */
#include "shapes_own.h"

#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct Tri { V a, b, c; } Tri;
typedef struct Own {
    char name[80];
    Tri *tri; int ntri;           /* a surface */
    V *dot; int ndot;             /* or points */
    unsigned char *px; int w, h;  /* or a picture */
    float deep;
} Own;
static Own O[OWN_SHAPES];
static int count;

enum { MOST_TRI = 4000000, MOST_DOT = 4000000 };

static bool ends(const char *s, const char *end) {
    size_t a = strlen(s), b = strlen(end);
    if (a <= b) return false;
    for (size_t i = 0; i < b; i++) if (tolower((unsigned char)s[a - b + i]) != end[i]) return false;
    return true;
}
OwnKind own_kind(const char *f) {
    return ends(f, ".obj") ? OWN_OBJ : ends(f, ".stl") ? OWN_STL : ends(f, ".xyz") || ends(f, ".csv") ? OWN_POINTS :
           ends(f, ".png") || ends(f, ".jpg") || ends(f, ".jpeg") || ends(f, ".bmp") ? OWN_PICTURE : !strcmp(f, "words.txt") ? OWN_WORDS : OWN_NONE;
}
void own_clear(void) {
    for (int i = 0; i < count; i++) free(O[i].tri), free(O[i].dot), free(O[i].px);
    memset(O, 0, sizeof O);
    count = 0;
}
int own_count(void) { return count; }
const char *own_name(int i) { return O[i].name; }

static void name_it(Own *o, const char *file, bool is_file) {
    size_t n = 0;
    while (n < sizeof o->name - 1 && file[n]) n++;
    while (n && ((unsigned char)file[n] & 0xC0) == 0x80) n--;      /* not in the middle of a letter */
    memcpy(o->name, file, n);
    o->name[n] = 0;
    char *dot = is_file ? strrchr(o->name, '.') : NULL;
    if (dot && dot > o->name) *dot = 0;
}
static bool fine(V p) { return fabsf(p.x) < 1e9f && fabsf(p.y) < 1e9f && fabsf(p.z) < 1e9f; }
static bool grow_to(void **p, int *cap, int need, size_t one, int most) {
    if (need <= *cap) return true;
    if (need > most) return false;
    int want = need * 2 + 1024;
    void *q = realloc(*p, (size_t)want * one);
    if (!q) return false;
    *p = q, *cap = want;
    return true;
}
static const char *line_end(const char *p, const char *end) { while (p < end && *p != '\n') p++; return p; }

/* The text ends with a 0 (own_add adds it). */
static bool read_obj(Own *o, const char *p, const char *end) {
    V *v = NULL;
    int nv = 0, cv = 0, ct = 0;
    bool ok = true;
    for (const char *e; p < end && ok; p = e + 1) {
        e = line_end(p, end);
        while (p < e && (*p == ' ' || *p == '\t')) p++;
        if (p + 1 >= e || (p[1] != ' ' && p[1] != '\t')) continue;
        char *at = (char *)p + 1, *next;
        if (*p == 'v') {
            V q;
            q.x = strtof(at, &at), q.y = strtof(at, &at), q.z = strtof(at, &at);
            if (at > e || !fine(q)) q = v3(0, 0, 0);
            ok = grow_to((void **)&v, &cv, nv + 1, sizeof *v, MOST_DOT);
            if (ok) v[nv++] = q;
        } else if (*p == 'f') {
            long first = -1, last = -1;
            while (at < e) {
                long i = strtol(at, &next, 10);
                if (next == at || next > e) break;
                i = i < 0 ? nv + i : i - 1;
                for (at = next; at < e && !isspace((unsigned char)*at); at++) {}
                if (i < 0 || i >= nv) continue;
                if (first < 0) first = i;
                else if (last >= 0) {
                    ok = ok && grow_to((void **)&o->tri, &ct, o->ntri + 1, sizeof *o->tri, MOST_TRI);
                    if (ok) o->tri[o->ntri++] = (Tri){ v[first], v[last], v[i] };
                }
                if (i != first) last = i;
            }
        }
    }
    if (!o->ntri && nv) o->dot = v, o->ndot = nv;
    else free(v);
    return ok;
}
static bool read_stl(Own *o, const unsigned char *p, size_t size) {
    uint32_t n = 0;
    if (size >= 84) memcpy(&n, p + 80, 4);
    if (size >= 84 && (uint64_t)n * 50 + 84 <= size && n) {        /* binary */
        if (n > MOST_TRI) n = MOST_TRI;
        o->tri = malloc((size_t)n * sizeof *o->tri);
        if (!o->tri) return false;
        for (uint32_t i = 0; i < n; i++) {
            Tri t;
            memcpy(&t, p + 84 + (size_t)i * 50 + 12, sizeof t);
            if (fine(t.a) && fine(t.b) && fine(t.c)) o->tri[o->ntri++] = t;
        }
    } else {
        const char *q = (const char *)p, *end = q + size;
        int ct = 0, k = 0;
        V c[3];
        while ((q = strstr(q, "vertex")) != NULL && q < end) {
            char *at = (char *)q + 6;
            c[k].x = strtof(at, &at), c[k].y = strtof(at, &at), c[k].z = strtof(at, &at);
            q = at;
            if (!fine(c[k])) c[k] = v3(0, 0, 0);
            if (++k == 3) {
                k = 0;
                if (!grow_to((void **)&o->tri, &ct, o->ntri + 1, sizeof *o->tri, MOST_TRI)) return false;
                o->tri[o->ntri++] = (Tri){ c[0], c[1], c[2] };
            }
        }
    }
    for (int i = 0; i < o->ntri; i++) {                            /* in these files z goes up */
        V *v = &o->tri[i].a;
        for (int k = 0; k < 3; k++) v[k] = v3(v[k].x, v[k].z, -v[k].y);
    }
    return true;
}
static bool read_points(Own *o, const char *p, const char *end) {
    int cap = 0;
    for (const char *e; p < end; p = e + 1) {
        e = line_end(p, end);
        float f[3];
        int n = 0;
        for (char *at = (char *)p, *next; n < 3 && at < e; n++) {
            while (at < e && (isspace((unsigned char)*at) || *at == ',' || *at == ';')) at++;
            if (at >= e) break;
            f[n] = strtof(at, &next);
            if (next == at || next > e) break;
            at = next;
        }
        if (n < 2) continue;
        V q = v3(f[0], f[1], n > 2 ? f[2] : 0);
        if (!fine(q)) continue;
        if (!grow_to((void **)&o->dot, &cap, o->ndot + 1, sizeof *o->dot, MOST_DOT)) return false;
        o->dot[o->ndot++] = q;
    }
    return true;
}

bool own_add(const char *file, const void *data, size_t size) {
    if (count >= OWN_SHAPES || !size) return false;
    Own *o = &O[count];
    memset(o, 0, sizeof *o);
    name_it(o, file, true);
    char *text = malloc(size + 1);                                 /* strtof stops at the 0 */
    if (!text) return false;
    memcpy(text, data, size);
    text[size] = 0;
    OwnKind kind = own_kind(file);
    bool ok = kind == OWN_OBJ ? read_obj(o, text, text + size) : kind == OWN_STL ? read_stl(o, (unsigned char *)text, size) : kind == OWN_POINTS && read_points(o, text, text + size);
    free(text);
    double area = 0;
    for (int i = 0; i < o->ntri; i++) area += v_len(v_cross(v_sub(o->tri[i].b, o->tri[i].a), v_sub(o->tri[i].c, o->tri[i].a)));
    if (ok && (o->ndot > 1 || (area > 0 && area < 1e30))) { count++; return true; }
    free(o->tri), free(o->dot);
    memset(o, 0, sizeof *o);
    return false;
}
bool own_add_pixels(const char *name, const unsigned char *cover, int w, int h, float deep) {
    if (count >= OWN_SHAPES || w < 1 || h < 1) return false;
    long long sum = 0, all = (long long)w * h;
    for (long long i = 0; i < all; i++) sum += cover[i] > 24 ? cover[i] : 0;
    Own *o = &O[count];
    if (!sum) return false;
    memset(o, 0, sizeof *o);
    o->px = malloc((size_t)all);
    if (!o->px) return false;
    memcpy(o->px, cover, (size_t)all);
    o->w = w, o->h = h, o->deep = deep;
    name_it(o, name, own_kind(name) == OWN_PICTURE);
    count++;
    return true;
}

static int find(const double *upto, int n, double x) {
    int a = 0, b = n - 1;
    while (a < b) { int m = (a + b) / 2; if (upto[m] < x) a = m + 1; else b = m; }
    return a;
}
void own_make(Kit *k, int i) {
    const Own *o = &O[i];
    k->size = 1.9f;
    if (o->ndot) {
        for (int n = 0; n < k->cap && (n < o->ndot || n < SHAPE_POINTS); n++) {
            V p = o->dot[o->ndot > k->cap ? (int)((long long)n * o->ndot / k->cap) : n % o->ndot];
            dot(k, p, v_unit(p), -1);
        }
        return;
    }
    int n = o->ntri ? o->ntri : o->w * o->h;
    double *upto = malloc((size_t)n * sizeof *upto), sum = 0;
    if (!upto) return;
    for (int t = 0; t < n; t++) {
        if (o->ntri) sum += v_len(v_cross(v_sub(o->tri[t].b, o->tri[t].a), v_sub(o->tri[t].c, o->tri[t].a)));
        else sum += o->px[t] > 24 ? o->px[t] : 0;
        upto[t] = sum;
    }
    for (int j = 0; j < SHAPE_POINTS && sum > 0; j++) {
        int t = find(upto, n, (j + (double)kit_rnd(k)) / SHAPE_POINTS * sum);
        if (o->ntri) {
            const Tri *q = &o->tri[t];
            float u = sqrtf(kit_rnd(k)), v = kit_rnd(k);
            V p = v_add(v_mul(q->a, 1 - u), v_add(v_mul(q->b, u * (1 - v)), v_mul(q->c, u * v)));
            dot(k, p, v_unit(v_cross(v_sub(q->b, q->a), v_sub(q->c, q->a))), -1);
        } else {
            float big = 1.0f / (float)(o->w > o->h ? o->w : o->h), light = (float)o->px[t] / 255, side = kit_rnd(k) < 0.5f ? -1.0f : 1.0f;
            V p = v3(((float)(t % o->w) + kit_rnd(k) - (float)o->w * 0.5f) * big, ((float)o->h * 0.5f - (float)(t / o->w) - kit_rnd(k)) * big, side * (0.015f + o->deep * light) * sqrtf(kit_rnd(k)));
            dot(k, p, v3(0, 0, side), (float)(t % o->w) / (float)o->w);
        }
    }
    if (!o->ntri) k->flat = true, k->pitch = 0.08f, k->size = 2.1f;
    free(upto);
}
