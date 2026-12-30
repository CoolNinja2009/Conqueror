/* proto.h: the frames between Conqueror (the host, arc.c) and ConquerorArc.exe (the worker, worker.c).
 * A frame is uint32 length (of the payload, at most PROTO_MAX_FRAME), uint32 type, then the payload. Numbers are
 * little-endian; a string is uint32 count and UTF-16 units, with 0xFFFFFFFF for "no string". A request larger
 * than one frame goes as START_PART frames and a last START frame. No frame content is ever logged. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "../plat/plat_base.h"
#include "../plat/plat_file.h"
#include "engine.h"

#define PROTO_MAX_FRAME (1u << 20)
#define PROTO_MAX_REQUEST (256u << 20)
#define PROTO_NO_STRING 0xFFFFFFFFu

enum {
    /* host to worker */
    P_START_PART = 1, P_START = 2, P_PASSWORD = 3, P_ANSWER = 4, P_CANCEL = 5,
    /* worker to host */
    P_ENTRIES = 16, P_PROGRESS = 17, P_ASK_PASSWORD = 18, P_ASK_CONFLICT = 19, P_ITEM = 20, P_DONE = 21,
    P_INFO = 22,
};

/* ---- writing ------------------------------------------------------------------------------------------- */

typedef struct PBuf { uint8_t *p; size_t n, cap; bool bad; } PBuf;

static inline void pb_raw(PBuf *b, const void *d, size_t n) {
    if (b->bad) return;
    if (b->n + n > b->cap) {
        size_t cap = b->cap ? b->cap : 256;
        while (cap < b->n + n) cap *= 2;
        uint8_t *p = realloc(b->p, cap);
        if (!p) { b->bad = true; return; }
        b->p = p;
        b->cap = cap;
    }
    memcpy(b->p + b->n, d, n);
    b->n += n;
}
static inline void pb_u32(PBuf *b, uint32_t v) { pb_raw(b, &v, 4); }
static inline void pb_u64(PBuf *b, uint64_t v) { pb_raw(b, &v, 8); }
static inline void pb_str(PBuf *b, const wchar_t *s) {
    if (!s) { pb_u32(b, PROTO_NO_STRING); return; }
    uint32_t n = (uint32_t)wcslen(s);
    if (n > 32767) n = 32767;   /* the limit of pr_str: a ZIP comment can be longer */
    pb_u32(b, n);
    pb_raw(b, s, n * sizeof(wchar_t));
}
/* Clears and frees the buffer (it can hold a password). */
static inline void pb_free(PBuf *b) {
    if (b->p) plat_secure_zero(b->p, b->cap);
    free(b->p);
    memset(b, 0, sizeof *b);
}

/* ---- reading ------------------------------------------------------------------------------------------- */

typedef struct PRd { const uint8_t *p, *end; bool bad; } PRd;

static inline uint32_t pr_u32(PRd *r) {
    uint32_t v = 0;
    if (r->bad || r->end - r->p < 4) { r->bad = true; return 0; }
    memcpy(&v, r->p, 4);
    r->p += 4;
    return v;
}
static inline uint64_t pr_u64(PRd *r) {
    uint64_t v = 0;
    if (r->bad || r->end - r->p < 8) { r->bad = true; return 0; }
    memcpy(&v, r->p, 8);
    r->p += 8;
    return v;
}
/* A malloc'd string, or NULL for "no string" (and on error, with bad set). */
static inline wchar_t *pr_str(PRd *r) {
    uint32_t n = pr_u32(r);
    if (r->bad || n == PROTO_NO_STRING) return NULL;
    if (n > 32767 || (size_t)(r->end - r->p) < (size_t)n * sizeof(wchar_t)) { r->bad = true; return NULL; }
    wchar_t *s = malloc(((size_t)n + 1) * sizeof *s);
    if (!s) { r->bad = true; return NULL; }
    memcpy(s, r->p, (size_t)n * sizeof(wchar_t));
    s[n] = 0;
    r->p += (size_t)n * sizeof(wchar_t);
    return s;
}
/* Copies src into dst (cut to cap, always NUL-ended). */
static inline void proto_copy(wchar_t *dst, size_t cap, const wchar_t *src) {
    size_t n = 0;
    if (!cap) return;
    while (src && src[n] && n + 1 < cap) { dst[n] = src[n]; n++; }
    dst[n] = 0;
}

/* Reads a string into buf (cut to cap). */
static inline void pr_str_to(PRd *r, wchar_t *buf, size_t cap) {
    wchar_t *s = pr_str(r);
    buf[0] = 0;
    proto_copy(buf, cap, s);
    if (s) plat_secure_zero(s, wcslen(s) * sizeof *s);
    free(s);
}

/* ---- frames on a pipe ---------------------------------------------------------------------------------- */

static inline bool proto_write_all(PlatFile *f, const void *p, size_t n) {
    const uint8_t *b = p;
    while (n) {
        uint32_t w = 0, want = n > (1u << 30) ? (1u << 30) : (uint32_t)n;
        if (!plat_file_write(f, b, want, &w) || !w) return false;
        b += w;
        n -= w;
    }
    return true;
}

/* One frame (the payload must be at most PROTO_MAX_FRAME). */
static inline bool proto_send(PlatFile *f, uint32_t type, const void *payload, uint32_t len) {
    uint8_t head[8];
    memcpy(head, &len, 4);
    memcpy(head + 4, &type, 4);
    PBuf b = { 0 };
    pb_raw(&b, head, 8);
    if (len) pb_raw(&b, payload, len);
    bool ok = !b.bad && proto_write_all(f, b.p, b.n);
    pb_free(&b);
    return ok;
}

static inline bool proto_read_all(PlatFile *f, void *p, size_t n) {
    uint8_t *b = p;
    while (n) {
        uint32_t got = 0, want = n > (1u << 30) ? (1u << 30) : (uint32_t)n;
        if (!plat_file_read(f, b, want, &got) || !got) return false;
        b += got;
        n -= got;
    }
    return true;
}

/* Reads one frame. 1: a frame (*payload is malloc'd; free it), 0: the pipe is closed, -1: a protocol error. */
static inline int proto_read(PlatFile *f, uint32_t *type, uint8_t **payload, uint32_t *len) {
    uint8_t head[8];
    *payload = NULL;
    *len = 0;
    if (!proto_read_all(f, head, 8)) return 0;
    uint32_t n;
    memcpy(&n, head, 4);
    memcpy(type, head + 4, 4);
    if (n > PROTO_MAX_FRAME) return -1;
    uint8_t *p = malloc(n ? n : 1);
    if (!p) return -1;
    if (n && !proto_read_all(f, p, n)) { free(p); return 0; }
    *payload = p;
    *len = n;
    return 1;
}

/* ---- the request --------------------------------------------------------------------------------------- */

static inline void proto_put_request(PBuf *b, const ArcRequest *r) {
    pb_u32(b, (uint32_t)r->op);
    pb_u32(b, (uint32_t)r->rule);
    pb_u32(b, (uint32_t)r->kind);
    pb_u32(b, (uint32_t)r->level);
    pb_u32(b, (r->solid ? 1u : 0u) | (r->encrypt_headers ? 2u : 0u) | (r->password ? 4u : 0u) |
              (r->keep_broken ? 8u : 0u) | (r->keep_ctime ? 16u : 0u) | (r->keep_atime ? 32u : 0u));
    pb_u32(b, (uint32_t)r->threads);
    pb_u32(b, (uint32_t)r->method);
    pb_u32(b, (uint32_t)r->dict_log);
    pb_u32(b, (uint32_t)r->enc_mode);
    pb_u32(b, (uint32_t)r->path_mode);
    pb_u32(b, (uint32_t)r->word_size);
    pb_u32(b, r->job_id);
    pb_u64(b, r->byte_limit);
    pb_u64(b, r->volume_size);
    pb_u64(b, r->expect_size);
    pb_u64(b, r->expect_mtime);
    pb_str(b, r->archive);
    pb_str(b, r->dest);
    pb_str(b, r->base);
    pb_str(b, r->journal_dir);
    pb_str(b, r->match_finder);
    pb_str(b, r->solid_block);
    pb_str(b, r->include_mask);
    pb_str(b, r->exclude_mask);
    pb_str(b, r->comment);
    pb_str(b, r->new_password);
    uint32_t ni = r->indices ? r->index_count : 0;
    pb_u32(b, r->indices ? ni : PROTO_NO_STRING);
    for (uint32_t i = 0; i < ni; i++) pb_u32(b, r->indices[i]);
    pb_u32(b, (uint32_t)(r->sources ? r->source_count : 0));
    for (int i = 0; r->sources && i < r->source_count; i++) {
        pb_str(b, r->sources[i].disk);
        pb_str(b, r->sources[i].name);
    }
    pb_u32(b, (uint32_t)(r->edits ? r->edit_count : 0));
    for (int i = 0; r->edits && i < r->edit_count; i++) {
        pb_u32(b, (uint32_t)r->edits[i].edit);
        pb_str(b, r->edits[i].path);
        pb_str(b, r->edits[i].disk);
        pb_str(b, r->edits[i].to);
    }
}

/* Frees what proto_get_request allocated. */
static inline void proto_free_request(ArcRequest *r) {
    free((void *)r->archive);
    free((void *)r->dest);
    free((void *)r->base);
    free((void *)r->journal_dir);
    free((void *)r->match_finder);
    free((void *)r->solid_block);
    free((void *)r->include_mask);
    free((void *)r->exclude_mask);
    free((void *)r->comment);
    if (r->new_password) plat_secure_zero((void *)r->new_password, wcslen(r->new_password) * sizeof(wchar_t));
    free((void *)r->new_password);
    free((void *)r->indices);
    for (int i = 0; r->sources && i < r->source_count; i++) {
        free((void *)r->sources[i].disk);
        free((void *)r->sources[i].name);
    }
    free((void *)r->sources);
    for (int i = 0; r->edits && i < r->edit_count; i++) {
        free((void *)r->edits[i].path);
        free((void *)r->edits[i].disk);
        free((void *)r->edits[i].to);
    }
    free((void *)r->edits);
    memset(r, 0, sizeof *r);
}

static inline bool proto_get_request(PRd *d, ArcRequest *r) {
    memset(r, 0, sizeof *r);
    r->op = (ArcOp)pr_u32(d);
    r->rule = (ArcRule)pr_u32(d);
    r->kind = (ArcKind)pr_u32(d);
    r->level = (int)pr_u32(d);
    uint32_t flags = pr_u32(d);
    r->solid = (flags & 1) != 0;
    r->encrypt_headers = (flags & 2) != 0;
    r->password = (flags & 4) != 0;
    r->keep_broken = (flags & 8) != 0;
    r->keep_ctime = (flags & 16) != 0;
    r->keep_atime = (flags & 32) != 0;
    r->threads = (int)pr_u32(d);
    r->method = (ArcMethod)pr_u32(d);
    r->dict_log = (int)pr_u32(d);
    r->enc_mode = (ArcEncMode)pr_u32(d);
    r->path_mode = (ArcPathMode)pr_u32(d);
    r->word_size = (int)pr_u32(d);
    r->job_id = pr_u32(d);
    r->byte_limit = pr_u64(d);
    r->volume_size = pr_u64(d);
    r->expect_size = pr_u64(d);
    r->expect_mtime = pr_u64(d);
    r->archive = pr_str(d);
    r->dest = pr_str(d);
    r->base = pr_str(d);
    r->journal_dir = pr_str(d);
    r->match_finder = pr_str(d);
    r->solid_block = pr_str(d);
    r->include_mask = pr_str(d);
    r->exclude_mask = pr_str(d);
    r->comment = pr_str(d);
    r->new_password = pr_str(d);
    uint32_t ni = pr_u32(d);
    if (!d->bad && ni != PROTO_NO_STRING) {
        if ((size_t)(d->end - d->p) / 4 < ni) d->bad = true;
        uint32_t *idx = d->bad ? NULL : malloc((size_t)(ni ? ni : 1) * sizeof *idx);
        if (!d->bad && !idx) d->bad = true;
        for (uint32_t i = 0; !d->bad && i < ni; i++) idx[i] = pr_u32(d);
        r->indices = idx;
        r->index_count = ni;
    }
    uint32_t ns = pr_u32(d);
    if (!d->bad && ns) {
        if ((size_t)(d->end - d->p) / 8 < ns) d->bad = true;
        ArcSource *s = d->bad ? NULL : calloc(ns, sizeof *s);
        if (!d->bad && !s) d->bad = true;
        r->sources = s;
        for (uint32_t i = 0; !d->bad && i < ns; i++) {
            s[i].disk = pr_str(d);
            s[i].name = pr_str(d);
            r->source_count = (int)i + 1;
        }
    }
    uint32_t ne = pr_u32(d);
    if (!d->bad && ne) {
        if ((size_t)(d->end - d->p) / 16 < ne) d->bad = true;
        ArcUpdateOp *e = d->bad ? NULL : calloc(ne, sizeof *e);
        if (!d->bad && !e) d->bad = true;
        r->edits = e;
        for (uint32_t i = 0; !d->bad && i < ne; i++) {
            e[i].edit = (ArcEdit)pr_u32(d);
            e[i].path = pr_str(d);
            e[i].disk = pr_str(d);
            e[i].to = pr_str(d);
            r->edit_count = (int)i + 1;
        }
    }
    if (d->bad || d->p != d->end) { proto_free_request(r); return false; }
    return true;
}
