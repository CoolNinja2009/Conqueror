/* vedit_in.h: the parts that plan.c and graph.c share (text buffers, argument lists and the graph builder). It is private
 * to src/vedit/. */
#ifndef CONQUEROR_VEDIT_IN_H
#define CONQUEROR_VEDIT_IN_H

#include "vedit.h"
#include "util.h"
#include "plat_base.h"
#include "plat_file.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- text and arguments --------------------------------------------------------------------------------------------- */

typedef struct Buf { char *p; size_t n, cap; bool bad; } Buf;

static inline void b_add(Buf *b, const char *s) {
    size_t l = strlen(s);
    if (b->n + l + 1 > b->cap) {
        size_t nc = b->cap ? b->cap * 2 : 256;
        while (nc < b->n + l + 1) nc *= 2;
        char *p = realloc(b->p, nc);
        if (!p) { b->bad = true; return; }
        b->p = p;
        b->cap = nc;
    }
    memcpy(b->p + b->n, s, l + 1);
    b->n += l;
}

static inline void b_fmt(Buf *b, const char *fmt, ...) {
    char t[2600];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(t, sizeof t, fmt, ap);
    va_end(ap);
    b_add(b, t);
}

/* Seconds with 6 decimals, exact. */
static inline void fmt_s(char *out, size_t cap, int64_t us) {
    const char *sign = us < 0 ? "-" : "";
    if (us < 0) us = -us;
    snprintf(out, cap, "%s%lld.%06lld", sign, (long long)(us / 1000000), (long long)(us % 1000000));
}

/* A number with at most 4 decimals and no trailing zeros: "2", "0.5", "-0.25". */
static inline void fmt_num(char *out, size_t cap, double v) {
    char t[64];
    snprintf(t, sizeof t, "%.4f", v);
    size_t n = strlen(t);
    if (strchr(t, '.')) {
        while (n > 0 && t[n - 1] == '0') n--;
        if (n > 0 && t[n - 1] == '.') n--;
    }
    t[n] = 0;
    if (!strcmp(t, "-0")) strcpy(t, "0");
    snprintf(out, cap, "%s", t);
}

typedef struct Args { wchar_t **v; int n, cap; bool bad; } Args;

static inline void a_wide(Args *a, wchar_t *dup) {
    if (!dup) { a->bad = true; return; }
    if (a->n == a->cap) {
        int nc = a->cap ? a->cap * 2 : 48;
        wchar_t **p = realloc(a->v, (size_t)nc * sizeof *p);
        if (!p) { free(dup); a->bad = true; return; }
        a->v = p;
        a->cap = nc;
    }
    a->v[a->n++] = dup;
}
static inline void a_str(Args *a, const char *s) { a_wide(a, w_dup_u8(s)); }
static inline void a_fmt(Args *a, const char *fmt, ...) {
    char t[2600];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(t, sizeof t, fmt, ap);
    va_end(ap);
    a_str(a, t);
}
static inline void a_path(Args *a, const wchar_t *p) {
    wchar_t t[VEDIT_PATH + 8];
    path_for_api(t, (int)(sizeof t / sizeof t[0]), p);
    a_wide(a, w_dup(t));
}
static inline void a_free(Args *a) {
    for (int i = 0; i < a->n; i++) free(a->v[i]);
    free(a->v);
    memset(a, 0, sizeof *a);
}
/* The arguments that all runs begin with. */
static inline void a_common(Args *a) {
    a_str(a, "-nostdin"); a_str(a, "-v"); a_str(a, "error"); a_str(a, "-nostats");
    a_str(a, "-progress"); a_str(a, "pipe:1"); a_str(a, "-n");
}

static inline void cat(char *out, int cap, const char *sep, const char *s) {
    size_t n = strlen(out);
    if (n && sep) snprintf(out + n, (size_t)cap - n, "%s", sep), n = strlen(out);
    snprintf(out + n, (size_t)cap - n, "%s", s);
}


/* ---- the graph (graph.c) ---------------------------------------------------------------------------------------- */

/* A clip with reverse: the files that the first steps made (their numbers in plan->temp_files). */
typedef struct VeditRev { int list, sound; } VeditRev;   /* list: a concat list of the pictures; sound: a WAV file, or -1 */

/* What the graph of an output needs. */
typedef struct VeditGraph {
    const VeditList *l;
    VeditPlan *p;               /* gets the text files of the titles */
    const VeditRev *rev;        /* for each clip; list 0 or less: not reversed */
    bool video, audio;          /* the streams that the output needs */
    bool hwdec;
    int  w, h;                  /* the picture of the output */
    int  fps_num, fps_den;
    int  first;                 /* the number of the first input of the graph (the inputs before it are not for it) */
} VeditGraph;

/* True when the output needs the composed graph: more than one clip with a filter, a transition, a clip in reverse, a
 * title, a picture or music. */
bool vedit_needs_graph(const VeditList *l);
/* Adds the inputs to a and the graph to g, with the labels vout and aout at its ends. False with no memory. */
bool vedit_graph(const VeditGraph *G, Args *a, Buf *g, const char *vout, const char *aout);
/* The end of the options of an input that is a file. */
void vedit_input(Args *a, const VeditSource *s, int64_t from_us, int64_t len_us, bool hwdec);
/* True when the decoder of the graphics card helps: HEVC, AV1 and VP9 are heavy for the processor at all sizes, and
 * H.264 from 4K. ffmpeg decodes on the processor when the card can not decode a stream. */
bool vedit_decode_on_gpu(const VeditSource *s);
/* A new text file of the plan (the export writes it before the steps). Returns its number in temp_files, or -1. It owns
 * the text after success. */
int  vedit_plan_text(VeditPlan *p, char *text);
int  vedit_plan_temp(VeditPlan *p, const wchar_t *name);   /* the number, or -1 */
void vedit_atempo(char *out, size_t cap, double speed);
void vedit_concat_path(Buf *b, const wchar_t *path);       /* a path in a concat list, in quotes */

#endif
