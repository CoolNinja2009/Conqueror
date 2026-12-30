/* hashes.c: the hashes of a file on a worker thread, and the check of a pasted hash (see hashes.h). */
#include "hashes.h"
#include "words.h"
#include "util.h"
#include "plat/plat.h"
#include "plat/plat_hash.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *const hash_names[HASH_KINDS] = { "MD5", "SHA-1", "SHA-256" };

#define PART (1u << 20)

static void to_hex(const uint8_t *b, int n, char *out) {
    static const char d[] = "0123456789abcdef";
    for (int i = 0; i < n; i++) { out[2 * i] = d[b[i] >> 4]; out[2 * i + 1] = d[b[i] & 15]; }
    out[2 * n] = 0;
}

static bool open_all(PlatHash *h[HASH_KINDS]) {
    for (int k = 0; k < HASH_KINDS; k++) h[k] = plat_hash_new((PlatHashAlg)k);
    for (int k = 0; k < HASH_KINDS; k++)
        if (!h[k]) { for (int i = 0; i < HASH_KINDS; i++) { plat_hash_free(h[i]); h[i] = NULL; } return false; }
    return true;
}

static bool finish_all(PlatHash *h[HASH_KINDS], char out[HASH_KINDS][65]) {
    bool ok = true;
    for (int k = 0; k < HASH_KINDS; k++) {
        uint8_t b[32];
        int n = plat_hash_finish(h[k], b, (int)sizeof b);
        if (n) to_hex(b, n, out[k]);
        else { out[k][0] = 0; ok = false; }
        plat_hash_free(h[k]);
        h[k] = NULL;
    }
    return ok;
}

bool hashes_of_data(const void *data, size_t n, char out[HASH_KINDS][65]) {
    PlatHash *h[HASH_KINDS];
    if (!open_all(h)) return false;
    bool ok = true;
    for (int k = 0; k < HASH_KINDS; k++) ok = plat_hash_add(h[k], data, n) && ok;
    return finish_all(h, out) && ok;
}

/* ---- the job ------------------------------------------------------------------------------------------------- */

struct HashJob {
    wchar_t *path;
    void (*wake)(void);
    PlatThread *th;
    PlatAtomic state;          /* HashJobState */
    PlatAtomic cancel;
    PlatAtomic64 done, total;
    char hex[HASH_KINDS][65];  /* written before state goes to DONE */
    char error[160];
};

static unsigned job_main(void *arg) {
    HashJob *j = arg;
    HashJobState end = HASH_JOB_FAILED;
    PlatHash *h[HASH_KINDS] = { 0 };
    uint8_t *buf = malloc(PART);
    wchar_t api[32768];
    path_for_api(api, countof(api), j->path);
    PlatFile *f = plat_file_open(api, PLAT_OPEN_READ | PLAT_SHARE_READ | PLAT_SHARE_WRITE | PLAT_SHARE_DELETE |
                                          PLAT_OPEN_SEQUENTIAL);
    uint64_t size = 0;
    if (!buf) snprintf(j->error, sizeof j->error, "There isn't enough memory.");
    else if (!f) snprintf(j->error, sizeof j->error, "Couldn't open the file.");
    else if (!open_all(h)) snprintf(j->error, sizeof j->error, W_OS " couldn't calculate the hashes.");
    else {
        plat_file_size(f, &size);
        plat_atomic_set64(&j->total, (int64_t)size);
        uint64_t done = 0, step = size / 100 > PART ? size / 100 : PART, next_wake = step;
        for (;;) {
            if (plat_atomic_get(&j->cancel)) { end = HASH_JOB_CANCELLED; break; }
            uint32_t got = 0;
            if (!plat_file_read(f, buf, PART, &got)) { snprintf(j->error, sizeof j->error, "Couldn't read the file."); break; }
            if (!got) { end = HASH_JOB_DONE; break; }
            bool ok = true;
            for (int k = 0; k < HASH_KINDS; k++) ok = plat_hash_add(h[k], buf, got) && ok;
            if (!ok) { snprintf(j->error, sizeof j->error, W_OS " couldn't calculate the hashes."); break; }
            done += got;
            plat_atomic_set64(&j->done, (int64_t)done);
            if (done >= next_wake) {
                next_wake = done + step;
                if (j->wake) j->wake();
            }
        }
        if (end == HASH_JOB_DONE) {
            if (done > size) plat_atomic_set64(&j->total, (int64_t)done);   /* the file grew while it was read */
            char hex[HASH_KINDS][65];
            if (finish_all(h, hex)) memcpy(j->hex, hex, sizeof hex);
            else { end = HASH_JOB_FAILED; snprintf(j->error, sizeof j->error, W_OS " couldn't calculate the hashes."); }
        }
    }
    for (int k = 0; k < HASH_KINDS; k++) plat_hash_free(h[k]);
    if (f) plat_file_close(f);
    free(buf);
    plat_atomic_set(&j->state, (long)end);
    if (j->wake) j->wake();
    return 0;
}

HashJob *hash_job_start(const wchar_t *path, void (*wake)(void)) {
    HashJob *j = calloc(1, sizeof *j);
    if (!j) return NULL;
    j->path = w_dup(path);
    j->wake = wake;
    j->state = HASH_JOB_RUNNING;
    if (!j->path || !(j->th = plat_thread_start(job_main, j))) { free(j->path); free(j); return NULL; }
    return j;
}

HashJobState hash_job_state(HashJob *j, uint64_t *done, uint64_t *total) {
    if (done) *done = (uint64_t)plat_atomic_get64(&j->done);
    if (total) *total = (uint64_t)plat_atomic_get64(&j->total);
    return (HashJobState)plat_atomic_get(&j->state);
}

const char *hash_job_hex(HashJob *j, int k) {
    return k >= 0 && k < HASH_KINDS && plat_atomic_get(&j->state) == HASH_JOB_DONE ? j->hex[k] : "";
}

const char *hash_job_error(HashJob *j) { return plat_atomic_get(&j->state) == HASH_JOB_FAILED ? j->error : ""; }

void hash_job_cancel(HashJob *j) { if (j) plat_atomic_set(&j->cancel, 1); }

void hash_job_free(HashJob *j) {
    if (!j) return;
    hash_job_cancel(j);
    plat_thread_join(j->th, PLAT_FOREVER);
    plat_thread_free(j->th);
    free(j->path);
    free(j);
}

/* ---- the check of a pasted hash ---------------------------------------------------------------------------------- */

static bool is_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

/* The hex digits of s[0..len) into out, with ':' and '-' removed. False when another character is in it. */
static bool hex_only(const char *s, int len, char *out, int cap, int *n) {
    int k = 0;
    for (int i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == ':' || c == '-' || is_space((char)c)) continue;
        if (!isxdigit(c)) return false;
        if (k + 1 < cap) out[k++] = (char)tolower(c);
    }
    out[k] = 0;
    *n = k;
    return true;
}

int hash_clean(const char *pasted, char *out, int cap) {
    if (cap <= 0) return 0;
    out[0] = 0;
    const char *s = pasted ? pasted : "";
    while (is_space(*s)) s++;
    /* A prefix such as "sha256:", "SHA-1=" or "MD5:" goes: a word with a letter that is not a hex digit, before
     * ':' or '='. "ab:cd:ef" is a hash with colons, not a prefix. */
    const char *p = s;
    bool letter = false;
    while (*p && (isalnum((unsigned char)*p) || *p == '-')) { if (!isxdigit((unsigned char)*p) && *p != '-') letter = true; p++; }
    if (letter && (*p == ':' || *p == '=')) s = p + 1;
    int n = 0;
    /* all of it, when it is only hex with spaces ("a1 b2 c3 ..." from certutil) */
    bool hex = hex_only(s, (int)strlen(s), out, cap, &n);
    if (hex && (n == 32 || n == 40 || n == 64)) return n;
    /* else the first word that is a hash of a known length ("<hash>  file.iso" from sha256sum; the name can be hex too) */
    for (const char *w = s; *w;) {
        while (is_space(*w)) w++;
        const char *e = w;
        while (*e && !is_space(*e)) e++;
        if (e > w && hex_only(w, (int)(e - w), out, cap, &n) && (n == 32 || n == 40 || n == 64)) return n;
        w = e;
    }
    if (hex && hex_only(s, (int)strlen(s), out, cap, &n) && n) return n;
    out[0] = 0;
    return 0;
}

int hash_check(const char *pasted, const char *const hex[HASH_KINDS]) {
    char clean[160];
    int n = hash_clean(pasted, clean, (int)sizeof clean);
    if (n != 32 && n != 40 && n != 64) return -2;
    for (int k = 0; k < HASH_KINDS; k++)
        if (hex[k] && (int)strlen(hex[k]) == n && strcmp(hex[k], clean) == 0) return k;
    return -1;
}
