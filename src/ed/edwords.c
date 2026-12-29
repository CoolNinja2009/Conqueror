/* edwords.c: the words of the open documents for the completion list (edwords.h). */
#include "edwords.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WORD_MIN 2
#define WORD_MAX 80
#define WORDS_MAX 60000

typedef struct Word { uint32_t at; uint32_t hash; int rank; char kind[16]; } Word;

struct EdWords {
    Word *v;
    int count, cap;
    char *text;                         /* the words, each with a NUL */
    size_t len, text_cap;
    int *slot;                          /* a hash table of indexes + 1 */
    int slots;
};

EdWords *edwords_new(void) { return calloc(1, sizeof(EdWords)); }

void edwords_free(EdWords *w) {
    if (!w) return;
    free(w->v);
    free(w->text);
    free(w->slot);
    free(w);
}

void edwords_clear(EdWords *w) {
    if (!w) return;
    w->count = 0;
    w->len = 0;
    if (w->slot) memset(w->slot, 0, sizeof *w->slot * (size_t)w->slots);
}

int edwords_count(const EdWords *w) { return w ? w->count : 0; }

bool edwords_byte(unsigned char c) {
    return c >= 0x80 || c == '_' || c == '$' || (c >= '0' && c <= '9') || ((c | 32) >= 'a' && (c | 32) <= 'z');
}

int edwords_start(const char *s, int col) {
    while (col > 0 && edwords_byte((unsigned char)s[col - 1])) col--;
    return col;
}

static bool table_grow(EdWords *w) {
    int slots = w->slots ? w->slots * 2 : 1024;
    int *t = calloc((size_t)slots, sizeof *t);
    if (!t) return false;
    for (int i = 0; i < w->count; i++) {
        uint32_t k = w->v[i].hash & (uint32_t)(slots - 1);
        while (t[k]) k = (k + 1) & (uint32_t)(slots - 1);
        t[k] = i + 1;
    }
    free(w->slot);
    w->slot = t;
    w->slots = slots;
    return true;
}

void edwords_put(EdWords *w, const char *word, int len, const char *kind, int rank) {
    if (!w || !word || len < WORD_MIN || len > WORD_MAX || w->count >= WORDS_MAX) return;
    if (word[0] >= '0' && word[0] <= '9') return;
    if (w->count * 2 >= w->slots && !table_grow(w)) return;
    uint32_t h = (uint32_t)ed_hash(ED_HASH_START, word, (size_t)len);
    uint32_t k = h & (uint32_t)(w->slots - 1);
    for (; w->slot[k]; k = (k + 1) & (uint32_t)(w->slots - 1)) {
        Word *o = &w->v[w->slot[k] - 1];
        const char *s = w->text + o->at;
        if (o->hash != h || strncmp(s, word, (size_t)len) != 0 || s[len]) continue;
        if (rank < o->rank) o->rank = rank;
        if (kind && kind[0] && !o->kind[0]) snprintf(o->kind, sizeof o->kind, "%s", kind);
        return;
    }
    if (w->count == w->cap) {
        int cap = w->cap ? w->cap * 2 : 512;
        Word *p = realloc(w->v, sizeof *p * (size_t)cap);
        if (!p) return;
        w->v = p;
        w->cap = cap;
    }
    if (w->len + (size_t)len + 1 > w->text_cap) {
        size_t cap = w->text_cap ? w->text_cap * 2 : 8192;
        char *p = realloc(w->text, cap);
        if (!p) return;
        w->text = p;
        w->text_cap = cap;
    }
    Word *n = &w->v[w->count];
    memset(n, 0, sizeof *n);
    n->at = (uint32_t)w->len;
    n->hash = h;
    n->rank = rank;
    if (kind) snprintf(n->kind, sizeof n->kind, "%s", kind);
    memcpy(w->text + w->len, word, (size_t)len);
    w->text[w->len + (size_t)len] = 0;
    w->len += (size_t)len + 1;
    w->slot[k] = ++w->count;
}

static size_t add_line(EdWords *w, const EdText *t, int line, int skip_col, int rank) {
    int n;
    const char *s = t->line(t->user, line, &n);
    for (int i = 0; i < n;) {
        if (!edwords_byte((unsigned char)s[i])) { i++; continue; }
        int a = i;
        while (i < n && edwords_byte((unsigned char)s[i])) i++;
        if (skip_col >= a && skip_col <= i) continue;
        edwords_put(w, s + a, i - a, NULL, rank);
    }
    return (size_t)n + 1;
}

size_t edwords_add(EdWords *w, const EdText *t, int near, int skip_line, int skip_col, size_t budget, int rank) {
    if (!w || !t || !t->count) return 0;
    int lines = t->count(t->user);
    if (near >= lines) near = lines - 1;
    if (near < 0) near = 0;
    size_t used = 0;
    for (int up = near, down = near + 1; (up >= 0 || down < lines) && used < budget;) {
        /* 50 lines nearer to the caret are one step of the rank, 40 at most */
        if (up >= 0) {
            int far = (near - up) / 50;
            used += add_line(w, t, up, up == skip_line ? skip_col : -1, rank * 50 + (far > 40 ? 40 : far));
            up--;
        }
        if (down < lines && used < budget) {
            int far = (down - near) / 50;
            used += add_line(w, t, down, down == skip_line ? skip_col : -1, rank * 50 + (far > 40 ? 40 : far));
            down++;
        }
    }
    return used;
}

static char low(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

int edwords_score(const char *word, const char *typed) {
    if (!typed[0]) return 1;
    size_t n = strlen(typed), m = strlen(word);
    if (n > m) return 0;
    int len = m > 60 ? 60 : (int)m;
    if (!strncmp(word, typed, n)) return 1000 - len;
    size_t k = 0;
    while (k < n && low(word[k]) == low(typed[k])) k++;
    if (k == n) return 900 - len;
    /* the starts of the parts of the word; a letter can also go on in the part that it is in */
    k = 0;
    bool in_part = false;
    for (size_t i = 0; i < m && k < n; i++) {
        bool upper = word[i] >= 'A' && word[i] <= 'Z';
        bool start = i == 0 || word[i - 1] == '_' || word[i - 1] == '-' || word[i - 1] == '.' || word[i - 1] == '$' ||
                     (upper && !(word[i - 1] >= 'A' && word[i - 1] <= 'Z'));
        if ((start || in_part) && low(word[i]) == low(typed[k])) { k++; in_part = true; }
        else in_part = false;
    }
    if (k == n) return 600 - len;
    if (low(word[0]) != low(typed[0])) return 0;   /* the first letter must be right: else too many wrong hits */
    k = 0;
    for (size_t i = 0; i < m && k < n; i++)
        if (low(word[i]) == low(typed[k])) k++;
    return k == n ? 300 - len : 0;
}

static int by_score(const void *a, const void *b) {
    const EdWordHit *x = a, *y = b;
    if (x->score != y->score) return y->score - x->score;
    return strcmp(x->word, y->word);
}

int edwords_match(const EdWords *w, const char *typed, EdWordHit *out, int cap) {
    int n = 0;
    if (!w || cap <= 0) return 0;
    for (int i = 0; i < w->count; i++) {
        const char *s = w->text + w->v[i].at;
        int score = edwords_score(s, typed);
        if (!score || !strcmp(s, typed)) continue;
        EdWordHit h = { s, w->v[i].kind, score - w->v[i].rank + (w->v[i].kind[0] ? 8 : 0) };
        if (h.score < 1) h.score = 1;
        if (n < cap) { out[n++] = h; if (n == cap) qsort(out, (size_t)n, sizeof *out, by_score); }
        else if (by_score(&h, &out[cap - 1]) < 0) {   /* full: into its place */
            int k = cap - 1;
            while (k > 0 && by_score(&h, &out[k - 1]) < 0) { out[k] = out[k - 1]; k--; }
            out[k] = h;
        }
    }
    if (n < cap) qsort(out, (size_t)n, sizeof *out, by_score);
    return n;
}
