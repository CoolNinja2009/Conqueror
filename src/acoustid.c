/* acoustid.c: see acoustid.h. */
#include "acoustid.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "json.h"
#include "webget.h"
#include "plat/plat_proc.h"
#include "plat/plat_text.h"

#ifndef CONQUEROR_ACOUSTID_KEY
#define CONQUEROR_ACOUSTID_KEY ""
#endif

bool acoustid_key_ok(const char *key) {
    size_t n = strlen(key);
    if (n < 4 || n >= ACOUSTID_KEY) return false;
    for (const char *c = key; *c; c++) if (!isalnum((unsigned char)*c) && *c != '-' && *c != '_') return false;
    return true;
}

const char *acoustid_app_key(void) {
    static char key[ACOUSTID_KEY];   /* each thread writes the same text */
    if (CONQUEROR_ACOUSTID_KEY[0]) return acoustid_key_ok(CONQUEROR_ACOUSTID_KEY) ? CONQUEROR_ACOUSTID_KEY : "";
    wchar_t w[ACOUSTID_KEY];
    char now[ACOUSTID_KEY];
    int n = plat_env_get(L"CONQUEROR_ACOUSTID_KEY", w, ACOUSTID_KEY);
    if (n <= 0 || n >= ACOUSTID_KEY || plat_utf16_to_utf8(w, -1, now, sizeof now) <= 0 || !acoustid_key_ok(now)) return "";
    if (strcmp(key, now)) memcpy(key, now, sizeof key);
    return key;
}

bool acoustid_body(double length, const char *print, char *out, size_t cap) {
    size_t n = strlen(print);
    if (length < 1 || length > 32767 || n < 200) return false;   /* a short fingerprint has almost no sound in it */
    int k = snprintf(out, cap, "format=json&meta=recordings&duration=%d&fingerprint=", (int)(length + 0.5));
    if (k < 0 || (size_t)k + n * 3 + 8 > cap) return false;
    web_encode(print, out + k, cap - (size_t)k);
    return true;
}

/* The root of an answer, and what it says. NULL with every other value than AID_OK. */
static JsonNode *open_answer(const char *json, size_t len, AidAnswer *a) {
    JsonNode *root = json_parse(json, len);
    const char *status = json_get_str(root, "status");
    *a = AID_NOTHING;
    if (status && !strcmp(status, "ok")) { *a = AID_OK; return root; }
    if (status) {
        const JsonNode *e = json_get(root, "error");
        int code = (int)json_get_num(e, "code", 0);
        const char *text = json_get_str(e, "message");
        /* 14 and 21 are in the documentation, the other numbers are not: the text helps */
        if (code == 14) *a = AID_BUSY;
        else if (code == 21) *a = AID_NEEDS_USER;
        else if (code == 4 || code == 6 || (text && strstr(text, "API key"))) *a = AID_BAD_KEY;
    }
    json_free(root);
    return NULL;
}

static bool copy(char *out, size_t cap, const char *in) {
    size_t n = in ? strlen(in) : 0;
    if (!n || n >= cap) return false;
    memcpy(out, in, n + 1);
    return true;
}

/* "A & B" with the words between them when the answer has them. */
static bool artists(const JsonNode *r, char *out, size_t cap) {
    size_t n = 0;
    out[0] = 0;
    for (const JsonNode *a = json_get(r, "artists") ? json_get(r, "artists")->child : NULL; a; a = a->next) {
        const char *name = json_get_str(a, "name"), *join = json_get_str(a, "joinphrase");
        if (!name || !name[0]) return false;
        int k = snprintf(out + n, cap - n, "%s%s", name, a->next ? join && join[0] ? join : ", " : "");
        if (k < 0 || (size_t)k >= cap - n) return false;
        n += (size_t)k;
    }
    return n > 0;
}

#define NAMES 32
typedef struct Name { char title[256], artist[256]; int votes; bool fits; } Name;

/* The names of one result, with the votes of its recordings. */
static int names_of(const JsonNode *result, double length, Name *v) {
    int n = 0;
    for (const JsonNode *r = json_get(result, "recordings") ? json_get(result, "recordings")->child : NULL; r; r = r->next) {
        Name x = { .votes = 1 };
        double d = json_get_num(r, "duration", 0);
        if (!copy(x.title, sizeof x.title, json_get_str(r, "title")) || !artists(r, x.artist, sizeof x.artist)) continue;   /* a recording without names */
        x.fits = d > 0 && fabs(d - length) <= 7;
        int k = 0;
        while (k < n && !(tagfind_same(v[k].title, x.title) && tagfind_same(v[k].artist, x.artist))) k++;
        if (k < n) { v[k].votes++; v[k].fits |= x.fits; }
        else if (n < NAMES) v[n++] = x;
    }
    return n;
}

AidAnswer acoustid_read(const char *json, size_t len, double length, const char *title, AidFound *out) {
    AidAnswer a;
    *out = (AidFound){ 0 };
    JsonNode *root = open_answer(json, len, &a);
    if (!root) return a;
    /* the two results with the highest score that have names */
    static const JsonNode *const none = NULL;
    const JsonNode *best = none, *second = none, *list = json_get(root, "results");
    for (const JsonNode *r = list ? list->child : NULL; r; r = r->next) {
        const JsonNode *rec = json_get(r, "recordings");
        if (!rec || !rec->child) continue;
        double s = json_get_num(r, "score", 0);
        if (!best || s > json_get_num(best, "score", 0)) { second = best; best = r; }
        else if (!second || s > json_get_num(second, "score", 0)) second = r;
    }
    double score = json_get_num(best, "score", 0);
    static const double least = 0.70, sure = 0.90;
    Name v[NAMES], other[NAMES];
    int n = best && score >= least ? names_of(best, length, v) : 0;
    if (n) {
        int top = 0;
        bool tie = false;
        for (int i = 1; i < n; i++) {
            if (v[i].votes > v[top].votes) { top = i; tie = false; }
            else if (v[i].votes == v[top].votes) tie = true;
        }
        bool strong = score >= sure && v[top].fits && !tie && !(title[0] && !tagfind_same(title, v[top].title));
        if (strong && second && json_get_num(second, "score", 0) >= score - 0.05) {
            int m = names_of(second, length, other);
            for (int i = 0; i < m; i++) if (!tagfind_same(other[i].title, v[top].title)) strong = false;
        }
        out->match = strong ? TAG_STRONG : TAG_WEAK;
        memcpy(out->title, v[top].title, sizeof out->title);
        memcpy(out->artist, v[top].artist, sizeof out->artist);
    }
    json_free(root);
    return AID_OK;
}

AidAnswer acoustid_link_read(const char *json, size_t len, AidLink *out) {
    AidAnswer a;
    *out = (AidLink){ 0 };
    JsonNode *root = open_answer(json, len, &a);
    if (!root) return a;
    const JsonNode *user = json_get(root, "user"), *link = json_get(user, "link");
    bool ok = copy(out->key, sizeof out->key, json_get_str(user, "apikey")) && acoustid_key_ok(out->key) &&
              copy(out->code, sizeof out->code, json_get_str(link, "code")) && copy(out->url, sizeof out->url, json_get_str(link, "url")) &&
              !strncmp(out->url, "https://acoustid.org/", 21);   /* the player opens it, so no other place */
    for (const char *c = out->url; *c; c++) if (*c <= ' ' || *c == '"' || (unsigned char)*c > 126) ok = false;
    json_free(root);
    if (!ok) *out = (AidLink){ 0 };
    return ok ? AID_OK : AID_NOTHING;
}

AidAnswer acoustid_status_read(const char *json, size_t len, AidState *out) {
    static const struct { const char *name; AidState s; } names[] = { { "pending", AID_PENDING }, { "approved", AID_APPROVED }, { "declined", AID_DECLINED },
        { "revoked", AID_DECLINED }, { "expired", AID_EXPIRED }, { "unknown", AID_UNKNOWN } };
    AidAnswer a;
    JsonNode *root = open_answer(json, len, &a);
    if (!root) return a;
    const char *s = json_get_str(json_get(root, "key"), "state");
    a = AID_NOTHING;
    for (size_t i = 0; s && i < sizeof names / sizeof *names; i++) if (!strcmp(s, names[i].name)) { *out = names[i].s; a = AID_OK; }
    json_free(root);
    return a;
}
