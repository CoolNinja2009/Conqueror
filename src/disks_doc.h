/* disks_doc.h: a result of the Disks view as a document of headings, facts and tables. One document is the content of a sheet, of the
 * text on the clipboard and of a saved report (text, HTML, JSON). No Bare and no system calls. */
#ifndef CONQUEROR_DISKS_DOC_H
#define CONQUEROR_DISKS_DOC_H

#include "disks.h"
#include "disks_hist.h"
#include "json.h"

enum { DOC_CELLS = 8 };
typedef enum DocKind { DOC_HEAD = 0, DOC_FACT, DOC_NOTE, DOC_COLS, DOC_ROW } DocKind;
typedef enum DocTone { DOC_PLAIN = 0, DOC_GOOD, DOC_WATCH, DOC_BAD, DOC_FAINT } DocTone;
typedef struct DocLine {
    DocKind kind;
    DocTone tone;
    int n;                      /* cells: HEAD 1, NOTE 1, FACT 2 (name, value), COLS and ROW up to DOC_CELLS */
    char *cell[DOC_CELLS];
} DocLine;
typedef struct DiskDoc { DocLine *line; int n, cap; bool failed; } DiskDoc;   /* failed: no memory; the document is not complete */

void doc_head(DiskDoc *d, const char *fmt, ...);
void doc_fact(DiskDoc *d, DocTone tone, const char *name, const char *fmt, ...);
void doc_note(DiskDoc *d, DocTone tone, const char *fmt, ...);
/* n texts. A line of ROW belongs to the COLS before it. NULL is an empty cell. */
void doc_cols(DiskDoc *d, int n, ...);
void doc_row(DiskDoc *d, DocTone tone, int n, ...);
void doc_add(DiskDoc *d, const DiskDoc *from);         /* a copy of all lines at the end */
void doc_clear(DiskDoc *d);

typedef enum DocFormat { DOC_TEXT = 0, DOC_HTML, DOC_JSON } DocFormat;
/* A malloc string. title: the first line. when: the date as the user reads it, or NULL. */
char *doc_export(const DiskDoc *d, const char *title, const char *when, DocFormat f);

/* ---- what the documents say ---- */

/* The facts of a disk that the list knows, with the check of the alignment and of the capacity on the label. */
void doc_disk(DiskDoc *d, const DiskInfo *disk);
void doc_part(DiskDoc *d, const DiskInfo *disk, const DiskPartInfo *p);
void doc_parts(DiskDoc *d, const DiskInfo *disk);      /* a table of all partitions and gaps */
void doc_health(DiskDoc *d, const DiskHealth *h);
/* One `row` and the `done` of a read (docs/notes/disks-read-protocol.md). prev: the row before it, or NULL (a new area gets its heading). */
void doc_answer_row(DiskDoc *d, const char *op, const DiskInfo *disk, const JsonNode *row, const JsonNode *prev);
void doc_answer_end(DiskDoc *d, const char *op, const DiskInfo *disk, const JsonNode *done);

/* The certificate of an erase from the `result` of its `done` (docs/notes/disks-write-protocol.md). It says "Purge" only when the engine says it. */
void doc_erase(DiskDoc *d, const JsonNode *result);

/* The values of a `smart` answer for the history. False: it has none. */
bool disk_point_of(const JsonNode *done, DiskHealthPoint *out);

void disk_number_text(char *out, size_t cap, uint64_t v);      /* 2,310 */

/* The capacity in the name of a model ("Samsung SSD 990 PRO 2TB"), else 0. */
uint64_t disk_label_capacity(const char *model);
/* 0: the start is on a border of the physical sectors and of 1 MiB. 1: only of the physical sectors. 2: not aligned, so writes are slower. */
int disk_alignment(const DiskInfo *disk, const DiskPartInfo *p);
const char *disk_type_name(const DiskPartInfo *p);     /* "Linux LVM", or "" for a type that is not known */
/* A partition that is a part of a pool, a RAID or a dynamic disk, or that is encrypted: what it is, else "". */
const char *disk_pool_name(const DiskPartInfo *p);

#endif
