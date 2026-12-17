/* eddiff.c: the line diff (eddiff.h): prefix and suffix, patience anchors, limited Myers in the gaps. */
#include "eddiff.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

typedef struct Ops {
    EdDiffOp *v;
    int n, cap;
    bool failed;
} Ops;

/* Adds an op. An op that continues the last op of the same kind joins it. */
static void push(Ops *o, int kind, int a, int an, int b, int bn) {
    if (o->failed || (an == 0 && bn == 0)) return;
    if (o->n) {
        EdDiffOp *p = &o->v[o->n - 1];
        if (p->kind == kind && p->a + p->an == a && p->b + p->bn == b) {
            p->an += an;
            p->bn += bn;
            return;
        }
    }
    if (o->n == o->cap) {
        int ncap = o->cap ? o->cap * 2 : 64;
        EdDiffOp *nv = realloc(o->v, (size_t)ncap * sizeof *nv);
        if (!nv) { o->failed = true; return; }
        o->v = nv;
        o->cap = ncap;
    }
    o->v[o->n++] = (EdDiffOp){ kind, a, an, b, bn };
}

/* ---- Myers, with a limit ---------------------------------------------------------------------------------------- */

typedef struct Step { int kind, a, an, b, bn; } Step;

/* Myers' greedy diff of A[a0 .. a0 + n) and B[b0 .. b0 + m), with at most ED_DIFF_STEPS edit steps. Adds the ops
 * and returns true, or returns false (and adds nothing) past the limit or without memory. */
static bool myers(const uint64_t *A, int a0, int n, const uint64_t *B, int b0, int m, Ops *o) {
    int limit = n + m < ED_DIFF_STEPS ? n + m : ED_DIFF_STEPS;
    if (abs(n - m) > limit) return false;
    int off = limit + 1;
    int *V = malloc(sizeof(int) * (size_t)(2 * limit + 3));
    /* The trace: the V of step d (k from -d to d) is at T[d * d + d + k]. */
    size_t tcap = 1024, tlen = 0;
    int *T = malloc(sizeof(int) * tcap);
    if (!V || !T) { free(V); free(T); return false; }
    V[off + 1] = 0;
    int found = -1;
    for (int d = 0; d <= limit && found < 0; d++) {
        for (int k = -d; k <= d; k += 2) {
            int x = (k == -d || (k != d && V[off + k - 1] < V[off + k + 1])) ? V[off + k + 1] : V[off + k - 1] + 1;
            int y = x - k;
            while (x < n && y < m && A[a0 + x] == B[b0 + y]) { x++; y++; }
            V[off + k] = x;
            if (x >= n && y >= m) found = d;
        }
        size_t need = tlen + (size_t)(2 * d + 1);
        if (need > tcap) {
            while (tcap < need) tcap *= 2;
            int *nt = realloc(T, sizeof(int) * tcap);
            if (!nt) { free(V); free(T); return false; }
            T = nt;
        }
        memcpy(T + tlen, V + off - d, sizeof(int) * (size_t)(2 * d + 1));
        tlen = need;
    }
    free(V);
    if (found < 0) { free(T); return false; }

    /* Walk back from (n, m) and keep the steps, last step first. */
    Step *st = malloc(sizeof *st * (size_t)(2 * found + 2));
    if (!st) { free(T); return false; }
    int ns = 0, x = n, y = m;
    for (int d = found; d > 0; d--) {
        const int *P = T + (size_t)(d - 1) * (size_t)(d - 1);   /* step d - 1: k from -(d - 1) */
        int k = x - y;
        int pk = (k == -d || (k != d && P[k - 1 + (d - 1)] < P[k + 1 + (d - 1)])) ? k + 1 : k - 1;
        int px = P[pk + (d - 1)], py = px - pk;
        int mx = pk == k + 1 ? px : px + 1;   /* down (insert from B) or right (delete from A) */
        int my = mx - k;
        if (x > mx) st[ns++] = (Step){ ED_DIFF_SAME, mx, x - mx, my, y - my };
        st[ns++] = pk == k + 1 ? (Step){ ED_DIFF_CHANGE, px, 0, py, 1 } : (Step){ ED_DIFF_CHANGE, px, 1, py, 0 };
        x = px;
        y = py;
    }
    if (x > 0) st[ns++] = (Step){ ED_DIFF_SAME, 0, x, 0, y };
    free(T);
    for (int i = ns - 1; i >= 0; i--) push(o, st[i].kind, a0 + st[i].a, st[i].an, b0 + st[i].b, st[i].bn);
    free(st);
    return true;
}

/* One gap between two anchors: its own prefix and suffix, then Myers, else one change. */
static void gap(const uint64_t *A, int a0, int a1, const uint64_t *B, int b0, int b1, Ops *o) {
    int p = 0;
    while (a0 + p < a1 && b0 + p < b1 && A[a0 + p] == B[b0 + p]) p++;
    push(o, ED_DIFF_SAME, a0, p, b0, p);
    a0 += p;
    b0 += p;
    int s = 0;
    while (a1 - s > a0 && b1 - s > b0 && A[a1 - 1 - s] == B[b1 - 1 - s]) s++;
    int n = a1 - s - a0, m = b1 - s - b0;
    if (n == 0 || m == 0 || !myers(A, a0, n, B, b0, m, o)) push(o, ED_DIFF_CHANGE, a0, n, b0, m);
    push(o, ED_DIFF_SAME, a1 - s, s, b1 - s, s);
}

/* ---- patience anchors ------------------------------------------------------------------------------------------ */

typedef struct Slot {
    uint64_t key;
    int pa, pb;               /* the last place in A and in B */
    uint8_t ca, cb;           /* counts, at most 2 */
    uint8_t used;
} Slot;

static Slot *slot_of(Slot *t, size_t mask, uint64_t key, bool add) {
    size_t i = (size_t)((key ^ (key >> 31)) * 0x9E3779B97F4A7C15ull >> 16) & mask;
    for (;;) {
        Slot *s = &t[i];
        if (!s->used) {
            if (!add) return NULL;
            s->used = 1;
            s->key = key;
            return s;
        }
        if (s->key == key) return s;
        i = (i + 1) & mask;
    }
}

int eddiff_lines(const uint64_t *a, int an, const uint64_t *b, int bn, EdDiffOp **ops) {
    *ops = NULL;
    if (an < 0 || bn < 0) return -1;
    Ops o = { 0 };
    int p = 0;
    while (p < an && p < bn && a[p] == b[p]) p++;
    int s = 0;
    while (an - s > p && bn - s > p && a[an - 1 - s] == b[bn - 1 - s]) s++;
    push(&o, ED_DIFF_SAME, 0, p, 0, p);
    int a0 = p, a1 = an - s, b0 = p, b1 = bn - s;

    if (a1 > a0 && b1 > b0) {
        /* Count the lines of the middle of A, then look up the lines of B. */
        size_t cap = 64;
        while (cap < (size_t)(a1 - a0) + (size_t)(a1 - a0) / 2 + 1) cap *= 2;
        Slot *t = calloc(cap, sizeof *t);
        int *cand_a = malloc(sizeof(int) * (size_t)(a1 - a0));
        int *cand_b = malloc(sizeof(int) * (size_t)(a1 - a0));
        int *tails = malloc(sizeof(int) * (size_t)(a1 - a0));
        int *prev = malloc(sizeof(int) * (size_t)(a1 - a0));
        if (!t || !cand_a || !cand_b || !tails || !prev) {
            free(t); free(cand_a); free(cand_b); free(tails); free(prev); free(o.v);
            return -1;
        }
        for (int i = a0; i < a1; i++) {
            Slot *e = slot_of(t, cap - 1, a[i], true);
            if (e->ca < 2) e->ca++;
            e->pa = i;
        }
        for (int j = b0; j < b1; j++) {
            Slot *e = slot_of(t, cap - 1, b[j], false);
            if (!e) continue;
            if (e->cb < 2) e->cb++;
            e->pb = j;
        }
        /* The candidates in the order of A; the longest chain that also grows in B (patience sort). */
        int nc = 0;
        for (int i = a0; i < a1; i++) {
            Slot *e = slot_of(t, cap - 1, a[i], false);
            if (e->ca == 1 && e->cb == 1) { cand_a[nc] = i; cand_b[nc] = e->pb; nc++; }
        }
        free(t);
        int len = 0;
        for (int c = 0; c < nc; c++) {
            int lo = 0, hi = len;
            while (lo < hi) {
                int mid = (lo + hi) / 2;
                if (cand_b[tails[mid]] < cand_b[c]) lo = mid + 1;
                else hi = mid;
            }
            prev[c] = lo > 0 ? tails[lo - 1] : -1;
            tails[lo] = c;
            if (lo == len) len++;
        }
        /* The chain, first anchor first (in tails, which is free now). */
        int k = len;
        for (int c = len ? tails[len - 1] : -1; c >= 0; c = prev[c]) tails[--k] = c;
        int pa = a0, pb = b0;
        for (int i = 0; i < len; i++) {
            int c = tails[i];
            gap(a, pa, cand_a[c], b, pb, cand_b[c], &o);
            push(&o, ED_DIFF_SAME, cand_a[c], 1, cand_b[c], 1);
            pa = cand_a[c] + 1;
            pb = cand_b[c] + 1;
        }
        gap(a, pa, a1, b, pb, b1, &o);
        free(cand_a); free(cand_b); free(tails); free(prev);
    } else {
        push(&o, ED_DIFF_CHANGE, a0, a1 - a0, b0, b1 - b0);
    }
    push(&o, ED_DIFF_SAME, an - s, s, bn - s, s);
    if (o.failed) { free(o.v); return -1; }
    *ops = o.v;
    return o.n;
}
