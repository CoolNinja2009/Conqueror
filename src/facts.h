/* facts.h: what a file says about itself, for the preview pane, the Details pane and Quick look: the pages of a document,
 * the camera of a photo, the bit rate of a song, the version of a program, the lines of a text. No Bare, no Win32.
 *
 * Each fact is a label and a value. A worker reads one file at a time, and the UI thread reads only the memory. The facts
 * of PDF, Office and OpenDocument files come from ConquerorDoc (doc_preview.c), which gives them to facts_of_doc.
 * A file that is not on the disk (a cloud file, a seed) is never opened: it has only its creation time. */
#ifndef CONQUEROR_FACTS_H
#define CONQUEROR_FACTS_H

#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>

enum { FACTS_MAX = 12 };
typedef struct Fact {
    const char *label;             /* "Pages" */
    char value[256];               /* "12" */
    char brief[64];                /* "12 pages": clear without the label, for a line of facts. "" leaves it out. */
} Fact;
typedef struct Facts {
    uint64_t created;              /* file time; 0: not known */
    int n;
    Fact row[FACTS_MAX];
} Facts;

/* The facts of a file, or NULL while the worker reads it. Call it each frame, on the UI thread only. The pointer is
 * good until the next call. attrs: the attributes of the file (PLAT_ATTR_*). */
const Facts *facts_get(const wchar_t *path, uint64_t size, uint64_t mtime, uint32_t attrs);
void facts_set_wake(void (*wake)(void));       /* called on the worker when new facts are there */
/* Reads the facts on the calling thread (the worker, tests). */
void facts_read(const wchar_t *path, uint64_t size, uint32_t attrs, Facts *out);

/* ---- pure ---- */

struct DocFacts;                   /* doc_preview.h */
void facts_of_doc(const struct DocFacts *d, Facts *out);
/* A system property as text, in the forms of plat_props_get. False or "": the file does not have it. */
typedef bool (*FactsProp)(void *ctx, const char *name, char *out, int cap);
void facts_of_image(Facts *f, int w, int h, FactsProp get, void *ctx);
/* ms: the length when the properties have none, or 0. */
void facts_of_video(Facts *f, int64_t ms, FactsProp get, void *ctx);
void facts_of_sound(Facts *f, int64_t ms, FactsProp get, void *ctx);
/* The lines and words of UTF-8 or UTF-16 text. A last line without a line end counts. */
void facts_count_text(const uint8_t *b, size_t n, uint64_t *lines, uint64_t *words);
/* The brief forms with a middle dot between them. */
void facts_line(const Facts *f, char *out, int cap);

#endif
