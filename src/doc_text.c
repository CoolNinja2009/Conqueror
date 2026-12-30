/* doc_text.c: the text mode of ConquerorDoc.exe (see doc_text.h). Office and OpenDocument files are ZIP packages of
 * XML. Each part is unpacked in blocks and read by a small tokenizer that knows no entities of the document, no
 * external files and no links, so a hostile file can not make it load or expand anything. */
#include "doc_text.h"
#include "doc_preview.h"
#include "plat/plat.h"
#include "plat/plat_time.h"
#include "plat/plat_worker.h"
#include "plat/plat_doc_pdf.h"
#include "miniz.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    LINE_MAX_BYTES = 64 * 1024,            /* a longer line is cut */
    BLOCK = 64 * 1024,
    TAG_MAX = 16 * 1024,                   /* attributes after this are not read */
    ITEMS_MAX = 65535,                     /* items in one package */
    LIST_MAX = 16384,                      /* sheets, slides and links of one part */
    STRINGS_MAX = 64 << 20,                /* the shared strings of a workbook */
    STYLES_MAX = 65536,                    /* the cell styles of a workbook (Excel allows 64,000) */
};

/* ---- the text ---- */

bool doc_text_more(DocText *t) {
    if (t->status != DOC_TEXT_OK) return false;
    if (t->n + 256 > DOC_TEXT_BYTES) t->status = DOC_TEXT_PARTIAL;
    else if (plat_ticks_ms() > t->deadline) t->status = DOC_TEXT_SLOW;
    return t->status == DOC_TEXT_OK;
}

static void put(DocText *t, const char *s, size_t n) {
    if (t->n + n + 8 > DOC_TEXT_BYTES) {
        if (t->status == DOC_TEXT_OK) t->status = DOC_TEXT_PARTIAL;
        return;
    }
    memcpy(t->p + t->n, s, n);
    t->n += (uint32_t)n;
}

void doc_text_break(DocText *t) {
    if (t->n == t->line) return;
    if (t->n < DOC_TEXT_BYTES) t->p[t->n++] = '\n';
    t->line = t->n;
}

static int utf8(uint32_t c, char out[4]) {
    if (c < 0x80) { out[0] = (char)c; return 1; }
    if (c < 0x800) { out[0] = (char)(0xC0 | c >> 6); out[1] = (char)(0x80 | (c & 63)); return 2; }
    if (c >= 0xD800 && c < 0xE000) return 0;
    if (c < 0x10000) {
        out[0] = (char)(0xE0 | c >> 12); out[1] = (char)(0x80 | ((c >> 6) & 63)); out[2] = (char)(0x80 | (c & 63));
        return 3;
    }
    if (c > 0x10FFFF) return 0;
    out[0] = (char)(0xF0 | c >> 18); out[1] = (char)(0x80 | ((c >> 12) & 63));
    out[2] = (char)(0x80 | ((c >> 6) & 63)); out[3] = (char)(0x80 | (c & 63));
    return 4;
}

void doc_text_rune(DocText *t, uint32_t c) {
    char u[4];
    if (c < 32 || c == 127) c = ' ';
    if (c == ' ' && t->n - t->line > LINE_MAX_BYTES) { doc_text_break(t); return; }
    int n = utf8(c, u);
    if (n) put(t, u, (size_t)n);
}

/* Bytes of the document. A control character becomes a space, so the text can not make a mark. */
static void put_text(DocText *t, const char *s, size_t n) {
    for (size_t i = 0; i < n;) {
        size_t a = i;
        while (i < n && (unsigned char)s[i] > ' ') i++;
        if (i > a) put(t, s + a, i - a);
        if (i < n) { doc_text_rune(t, ' '); i++; }
    }
}

static void mark(DocText *t, char kind, const char *name) {
    char m[2] = { DOC_MARK, kind };
    doc_text_break(t);
    put(t, m, 2);
    put_text(t, name, strlen(name));
    doc_text_break(t);
}

void doc_text_page(DocText *t, unsigned page) {
    char n[16];
    snprintf(n, sizeof n, "%u", page);
    mark(t, DOC_MARK_PAGE, n);
}

/* ---- the package ---- */

typedef struct Link { char id[64], target[256], type[32]; } Link;          /* one relationship */
typedef struct Links { Link *v; int n, cap; } Links;
typedef struct Ref { char name[128], id[64]; } Ref;                        /* a sheet or a slide, in its order */
typedef struct Refs { Ref *v; int n, cap; } Refs;

typedef struct Format { int id; char code[128]; } Format;                   /* a number format of a workbook */

typedef struct Doc {
    DocText *t;
    mz_zip_archive zip;
    uint64_t unpacked;
    char *pool;                            /* shared strings, one after another */
    size_t pool_n, pool_cap;
    uint32_t *at;                          /* the start of each one, and one more for the end */
    int strings, strings_cap;
    Format *formats;                       /* the number formats that the workbook defines */
    int nformats, formats_cap;
    int *styles;                           /* the number format of each cell style */
    int nstyles, styles_cap;
    bool d1904;                            /* the workbook counts days from 1904 */
} Doc;

static bool grow(void **v, int n, int *cap, size_t size, int max) {
    if (n < *cap) return true;
    if (n >= max) return false;
    int want = *cap ? *cap * 2 : 64;
    void *p = realloc(*v, size * (size_t)want);
    if (!p) return false;
    *v = p;
    *cap = want;
    return true;
}

/* ---- XML ---- */

typedef struct Xml Xml;
struct Xml {
    void (*open)(Xml *x, const char *name);     /* the name without its prefix; attributes with xml_attr */
    void (*close)(Xml *x, const char *name);
    void (*text)(Xml *x, const char *s, size_t n);
    Doc *d;
    DocText *t;
    /* tokenizer */
    enum { X_TEXT, X_TAG, X_COMMENT, X_CDATA, X_ENTITY } in;
    char quote;
    int match;                             /* characters of the end of a comment or a CDATA part */
    int en;
    char ent[12];
    int tn;
    char tag[TAG_MAX];
    /* readers */
    int show, skip;                        /* depth of elements with text, and of elements to leave out */
    int cell;
    char kind;                             /* ODF: 't' text, 's' sheet, 'p' presentation */
    char type[16];                         /* the type of a cell */
    const char *date;                      /* the date format of a cell, or NULL */
    char value[32];
    int vn;
    unsigned count;
    Links *links;
    Refs *refs;
    const char *want;                      /* refs: the element to list */
    bool found;
    struct DocFacts *facts;                /* facts: the target, and the text of the open element */
    bool grab;
    char got[256];
    int ngot;
};

static bool space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

/* Decodes what is between & and ;. 0: not known. */
static uint32_t entity(const char *e) {
    if (e[0] == '#') {
        uint32_t c = (uint32_t)(e[1] == 'x' || e[1] == 'X' ? strtoul(e + 2, NULL, 16) : strtoul(e + 1, NULL, 10));
        return c < 32 ? ' ' : c;
    }
    return !strcmp(e, "amp") ? '&' : !strcmp(e, "lt") ? '<' : !strcmp(e, "gt") ? '>' : !strcmp(e, "quot") ? '"'
         : !strcmp(e, "apos") ? '\'' : 0;
}

/* The value of an attribute of the open tag. ":id" needs a prefix ("r:id"), "id" takes the name with or without one. */
static bool xml_attr(const Xml *x, const char *name, char *out, int cap) {
    const char *p = x->tag;
    bool prefixed = name[0] == ':';
    if (prefixed) name++;
    out[0] = 0;
    while (*p && !space(*p)) p++;
    for (;;) {
        while (space(*p) || *p == '/') p++;
        if (!*p) return false;
        const char *n = p, *colon = NULL;
        while (*p && *p != '=' && !space(*p)) { if (*p == ':') colon = p; p++; }
        const char *local = colon ? colon + 1 : n;
        bool is = (size_t)(p - local) == strlen(name) && !strncmp(local, name, (size_t)(p - local)) && (!prefixed || colon);
        while (space(*p)) p++;
        if (*p != '=') continue;
        p++;
        while (space(*p)) p++;
        char q = *p;
        if (q != '"' && q != '\'') return false;
        const char *end = strchr(++p, q);
        if (!end) return false;
        if (is) {
            int k = 0;
            while (p < end && k < cap - 5) {
                const char *semi;
                if (*p == '&' && (semi = memchr(p, ';', (size_t)(end - p))) != NULL && semi - p < 12) {
                    char e[12] = "";
                    memcpy(e, p + 1, (size_t)(semi - p - 1));
                    uint32_t c = entity(e);
                    if (c) k += utf8(c, out + k);
                    p = semi + 1;
                } else out[k++] = *p++;
            }
            out[k] = 0;
            return true;
        }
        p = end + 1;
    }
}

static void end_tag(Xml *x) {
    x->tag[x->tn] = 0;
    if (x->tag[0] == '?' || x->tag[0] == '!' || !x->tn) return;
    bool closing = x->tag[0] == '/', empty = !closing && x->tag[x->tn - 1] == '/';
    const char *s = x->tag + (closing ? 1 : 0);
    size_t n = strcspn(s, " \t\r\n/");
    for (size_t i = 0; i < n; i++) if (s[i] == ':') { s += i + 1; n -= i + 1; break; }
    char name[64];
    if (n >= sizeof name) n = sizeof name - 1;
    memcpy(name, s, n);
    name[n] = 0;
    if (!closing) x->open(x, name);
    if (closing || empty) x->close(x, name);
}

static void xml_feed(Xml *x, const char *s, size_t n) {
    size_t i = 0;
    while (i < n) {
        char c = s[i];
        switch (x->in) {
        case X_TEXT: {
            size_t a = i;
            while (i < n && s[i] != '<' && s[i] != '&') i++;
            if (i > a && x->text) x->text(x, s + a, i - a);
            if (i == n) return;
            if (s[i] == '<') { x->in = X_TAG; x->tn = 0; x->quote = 0; }
            else { x->in = X_ENTITY; x->en = 0; }
            i++;
            break;
        }
        case X_ENTITY:
            i++;
            if (c == ';') {
                char u[4];
                x->ent[x->en] = 0;
                uint32_t e = entity(x->ent);
                int k = e ? utf8(e, u) : 0;
                if (k && x->text) x->text(x, u, (size_t)k);
                x->in = X_TEXT;
            } else if (x->en < (int)sizeof x->ent - 1) x->ent[x->en++] = c;
            else x->in = X_TEXT;           /* not an entity */
            break;
        case X_TAG:
            i++;
            if (x->quote) { if (c == x->quote) x->quote = 0; }
            else if (c == '>') { end_tag(x); x->in = X_TEXT; break; }
            else if ((c == '"' || c == '\'') && x->tag[0] != '?' && x->tag[0] != '!') x->quote = c;
            if (x->tn < TAG_MAX - 1) x->tag[x->tn++] = c;
            if (x->tn == 3 && !memcmp(x->tag, "!--", 3)) { x->in = X_COMMENT; x->match = 0; }
            else if (x->tn == 8 && !memcmp(x->tag, "![CDATA[", 8)) { x->in = X_CDATA; x->match = 0; }
            break;
        case X_COMMENT:
            i++;
            if (c == '>' && x->match >= 2) x->in = X_TEXT;
            else x->match = c == '-' ? x->match + 1 : 0;
            break;
        case X_CDATA:
            i++;
            if (c == '>' && x->match >= 2) { x->in = X_TEXT; break; }
            if (c == ']') { x->match++; break; }
            if (x->text) {
                for (int k = x->match < 64 ? x->match : 64; k > 0; k--) x->text(x, "]", 1);
                x->text(x, &c, 1);
            }
            x->match = 0;
            break;
        }
    }
}

static size_t zip_read(void *ctx, mz_uint64 offset, void *dst, size_t n) {
    return plat_file_seek(ctx, (int64_t)offset, PLAT_SEEK_SET, NULL) && plat_file_read_all(ctx, dst, n) ? n : 0;
}

/* Reads one part through x. False when the package does not have it. */
static bool part(Xml *x, const char *name) {
    Doc *d = x->d;
    mz_zip_archive_file_stat st;
    int i = mz_zip_reader_locate_file(&d->zip, name, NULL, 0);
    if (i < 0 || !mz_zip_reader_file_stat(&d->zip, (mz_uint)i, &st)) return false;
    if (st.m_is_encrypted) { d->t->status = DOC_TEXT_PROTECTED; return true; }
    mz_zip_reader_extract_iter_state *it = mz_zip_reader_extract_iter_new(&d->zip, (mz_uint)i, 0);
    static char block[BLOCK];
    size_t got;
    x->in = X_TEXT;
    while (it && doc_text_more(d->t) && (got = mz_zip_reader_extract_iter_read(it, block, sizeof block)) > 0) {
        d->unpacked += got;
        if (d->unpacked > DOC_TEXT_UNPACKED) { d->t->status = DOC_TEXT_PARTIAL; break; }
        xml_feed(x, block, got);
    }
    bool good = it && mz_zip_reader_extract_iter_free(it);
    if (!good && d->t->status == DOC_TEXT_OK) d->t->status = DOC_TEXT_PARTIAL;
    return true;
}

static void nothing(Xml *x, const char *name) { (void)x; (void)name; }

static Xml *reader(Doc *d) {
    Xml *x = calloc(1, sizeof *x);
    if (x) { x->d = d; x->t = d->t; x->open = x->close = nothing; }
    else d->t->status = DOC_TEXT_PARTIAL;
    return x;
}

/* ---- relationships: the links from one part to other parts ---- */

static void link_open(Xml *x, const char *name) {
    Links *l = x->links;
    if (strcmp(name, "Relationship") || !grow((void **)&l->v, l->n, &l->cap, sizeof *l->v, LIST_MAX)) return;
    Link *k = &l->v[l->n];
    char type[256], mode[16];
    if (xml_attr(x, "TargetMode", mode, sizeof mode) && !strcmp(mode, "External")) return;
    if (!xml_attr(x, "Id", k->id, sizeof k->id) || !xml_attr(x, "Target", k->target, sizeof k->target)) return;
    xml_attr(x, "Type", type, sizeof type);
    const char *slash = strrchr(type, '/');
    snprintf(k->type, sizeof k->type, "%.31s", slash ? slash + 1 : type);
    l->n++;
}

/* The links of the part `from` ("" for the package). */
static Links links_of(Doc *d, const char *from) {
    Links l = { 0 };
    char name[640];
    const char *slash = strrchr(from, '/');
    int dir = slash ? (int)(slash - from) + 1 : 0;
    snprintf(name, sizeof name, "%.*s_rels/%s.rels", dir, from, from + dir);
    Xml *x = reader(d);
    if (!x) return l;
    x->links = &l;
    x->open = link_open;
    part(x, name);
    free(x);
    return l;
}

/* The package name of a link's target: from the package root, or from the folder of the part. */
static void resolve(const char *from, const char *target, char *out, size_t cap) {
    out[0] = 0;
    if (target[0] == '/') { snprintf(out, cap, "%s", target + 1); return; }
    const char *slash = strrchr(from, '/');
    int dir = slash ? (int)(slash - from) : 0;
    while (!strncmp(target, "../", 3)) {
        target += 3;
        while (dir > 0 && from[dir - 1] != '/') dir--;
        if (dir > 0) dir--;
    }
    snprintf(out, cap, "%.*s%s%s", dir, from, dir ? "/" : "", target);
}

static const Link *link_id(const Links *l, const char *id) {
    for (int i = 0; i < l->n; i++) if (!strcmp(l->v[i].id, id)) return &l->v[i];
    return NULL;
}

static void ref_open(Xml *x, const char *name) {
    Refs *r = x->refs;
    char v[16];                            /* xml_attr needs 5 bytes more than the value: LibreOffice writes "true" */
    if (!strcmp(name, "workbookPr") && xml_attr(x, "date1904", v, sizeof v)) x->d->d1904 = !strcmp(v, "1") || !strcmp(v, "true");
    if (strcmp(name, x->want) || !grow((void **)&r->v, r->n, &r->cap, sizeof *r->v, LIST_MAX)) return;
    Ref *f = &r->v[r->n];
    xml_attr(x, "name", f->name, sizeof f->name);
    if (xml_attr(x, ":id", f->id, sizeof f->id)) r->n++;
}

static Refs refs_of(Doc *d, const char *from, const char *element) {
    Refs r = { 0 };
    Xml *x = reader(d);
    if (!x) return r;
    x->refs = &r;
    x->want = element;
    x->open = ref_open;
    if (!part(x, from) && d->t->status == DOC_TEXT_OK) d->t->status = DOC_TEXT_DAMAGED;
    free(x);
    return r;
}

/* ---- Word and PowerPoint: paragraphs of text runs ---- */

static void run_open(Xml *x, const char *name) {
    if (!strcmp(name, "t")) x->show++;
    else if (!strcmp(name, "tab") || !strcmp(name, "br") || !strcmp(name, "cr")) doc_text_rune(x->t, ' ');
    else if (!strcmp(name, "noBreakHyphen")) doc_text_rune(x->t, '-');
    else if (!strcmp(name, "Fallback")) x->skip++;       /* the same text again, for older programs */
}

static void run_close(Xml *x, const char *name) {
    if (!strcmp(name, "t")) { if (x->show) x->show--; }
    else if (!strcmp(name, "p")) doc_text_break(x->t);
    else if (!strcmp(name, "Fallback")) { if (x->skip) x->skip--; }
}

static void shown_text(Xml *x, const char *s, size_t n) {
    if (x->show && !x->skip) put_text(x->t, s, n);
}

static bool runs(Doc *d, const char *name) {
    Xml *x = reader(d);
    if (!x) return false;
    x->open = run_open;
    x->close = run_close;
    x->text = shown_text;
    bool there = part(x, name);
    doc_text_break(d->t);
    free(x);
    return there;
}

static void word(Doc *d, const char *main_part) {
    static const char *const more[] = { "footnotes", "endnotes", "comments", "header", "footer" };
    if (!runs(d, main_part)) { d->t->status = DOC_TEXT_DAMAGED; return; }
    Links l = links_of(d, main_part);
    for (int i = 0; i < l.n && doc_text_more(d->t); i++)
        for (int k = 0; k < 5; k++) {
            char name[512];
            if (strcmp(l.v[i].type, more[k])) continue;
            resolve(main_part, l.v[i].target, name, sizeof name);
            runs(d, name);
        }
    free(l.v);
}

static void slides(Doc *d, const char *main_part) {
    Links l = links_of(d, main_part);
    Refs r = refs_of(d, main_part, "sldId");
    for (int i = 0; i < r.n && doc_text_more(d->t); i++) {
        const Link *k = link_id(&l, r.v[i].id);
        char name[512], number[16];
        if (!k) continue;
        resolve(main_part, k->target, name, sizeof name);
        snprintf(number, sizeof number, "%d", i + 1);
        mark(d->t, DOC_MARK_SLIDE, number);
        runs(d, name);
        Links s = links_of(d, name);
        for (int j = 0; j < s.n; j++) {
            char notes[512];
            if (strcmp(s.v[j].type, "notesSlide")) continue;
            resolve(name, s.v[j].target, notes, sizeof notes);
            runs(d, notes);
        }
        free(s.v);
    }
    free(l.v);
    free(r.v);
}

/* ---- Excel ---- */

static void string_open(Xml *x, const char *name) {
    Doc *d = x->d;
    if (!strcmp(name, "si")) {
        if (!grow((void **)&d->at, d->strings + 1, &d->strings_cap, sizeof *d->at, STRINGS_MAX)) {
            d->t->status = DOC_TEXT_PARTIAL;
            return;
        }
        d->at[d->strings++] = (uint32_t)d->pool_n;
        d->at[d->strings] = (uint32_t)d->pool_n;
    } else if (!strcmp(name, "t")) x->show++;
    else if (!strcmp(name, "rPh")) x->skip++;            /* how to say the text, not the text */
}

static void string_close(Xml *x, const char *name) {
    if (!strcmp(name, "t")) { if (x->show) x->show--; }
    else if (!strcmp(name, "rPh")) { if (x->skip) x->skip--; }
}

static void string_text(Xml *x, const char *s, size_t n) {
    Doc *d = x->d;
    if (!x->show || x->skip || !d->strings) return;
    if (d->pool_n + n > d->pool_cap) {
        size_t cap = d->pool_cap ? d->pool_cap * 2 : 1 << 16;
        while (cap < d->pool_n + n) cap *= 2;
        char *p = cap <= STRINGS_MAX ? realloc(d->pool, cap) : NULL;
        if (!p) { d->t->status = DOC_TEXT_PARTIAL; return; }
        d->pool = p;
        d->pool_cap = cap;
    }
    memcpy(d->pool + d->pool_n, s, n);
    d->pool_n += n;
    d->at[d->strings] = (uint32_t)d->pool_n;
}

/* ---- Excel: a date is a number in the file, and the number format of its cell says that it is a date ---- */

/* In the styles part: the formats that the workbook defines (numFmts), and the format of each cell style (cellXfs).
 * show: in numFmts. cell: in cellXfs. The other lists with the same element names are left out. */
static void style_open(Xml *x, const char *name) {
    Doc *d = x->d;
    char v[16];
    if (!strcmp(name, "numFmts")) x->show = 1;
    else if (!strcmp(name, "cellXfs")) x->cell = 1;
    else if (!strcmp(name, "numFmt") && x->show &&
             grow((void **)&d->formats, d->nformats, &d->formats_cap, sizeof *d->formats, LIST_MAX)) {
        Format *f = &d->formats[d->nformats];
        if (xml_attr(x, "numFmtId", v, sizeof v) && xml_attr(x, "formatCode", f->code, sizeof f->code)) {
            f->id = atoi(v);
            d->nformats++;
        }
    } else if (!strcmp(name, "xf") && x->cell &&
               grow((void **)&d->styles, d->nstyles, &d->styles_cap, sizeof *d->styles, STYLES_MAX)) {
        d->styles[d->nstyles++] = xml_attr(x, "numFmtId", v, sizeof v) ? atoi(v) : 0;
    }
}

static void style_close(Xml *x, const char *name) {
    if (!strcmp(name, "numFmts")) x->show = 0;
    else if (!strcmp(name, "cellXfs")) x->cell = 0;
}

/* The format of a cell style when it can be a date: the code of the workbook, or the code of a built-in format.
 * \1 is the short date of the user, as Excel shows the built-in format 14. */
static const char *style_format(const Doc *d, unsigned long style) {
    if (style >= (unsigned long)d->nstyles) return NULL;
    int id = d->styles[style];
    for (int i = 0; i < d->nformats; i++) if (d->formats[i].id == id) return d->formats[i].code;
    switch (id) {
    case 14: case 27: case 28: case 29: case 30: case 31: case 36: case 50: case 51: case 52: case 53: case 54:
    case 57: case 58: return "\1";
    case 15: return "d-mmm-yy";
    case 16: return "d-mmm";
    case 17: return "mmm-yy";
    case 18: return "h:mm AM/PM";
    case 19: return "h:mm:ss AM/PM";
    case 20: case 32: case 33: case 34: case 35: case 55: case 56: return "h:mm";
    case 21: return "h:mm:ss";
    case 22: return "\1 h:mm";
    case 45: return "mm:ss";
    case 46: return "[h]:mm:ss";
    case 47: return "mmss.0";
    default: return NULL;
    }
}

/* One part of a format code. kind: 'y' 'm' 'd' 'h' 's', 'n' minutes, 'H' 'M' 'S' elapsed time, 'f' the fraction of a
 * second, 'a' AM or PM, 'D' the short date, 0 text as it is. */
typedef struct Piece { char kind; uint8_t n; const char *text; } Piece;

static int utf8_length(const char *p) {
    int n = 1;
    while ((p[n] & 0xC0) == 0x80) n++;
    return n;
}

static char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

static bool starts(const char *p, const char *word) {
    for (; *word; p++, word++) if (lower(*p) != *word) return false;
    return true;
}

/* Splits the first section of a format code. Returns the number of parts, 0 when the format is not a date. */
static int date_pieces(const char *p, Piece *v, int max) {
    int n = 0;
    bool date = false, seconds = false;
    while (*p && *p != ';' && n < max) {
        char c = lower(*p);
        Piece q = { 0, 1, p };
        if (c == '"') {
            const char *end = strchr(p + 1, '"');
            if (!end) break;
            q.text = p + 1;
            q.n = (uint8_t)(end - p - 1);
            p = end + 1;
        } else if (c == '\\' || c == '!') {
            if (!p[1]) break;
            q.text = p + 1;
            q.n = (uint8_t)utf8_length(p + 1);
            p += 1 + q.n;
        } else if (c == '_' || c == '*') {             /* a space as wide as the next character, or a fill */
            if (!p[1]) break;
            p += 1 + utf8_length(p + 1);
            if (c == '*') continue;
            q.text = " ";
        } else if (c == '[') {                         /* a colour or a locale, or elapsed hours, minutes, seconds */
            const char *end = strchr(p, ']');
            if (!end) break;
            char k = lower(p[1]);
            const char *a = p + 1;
            while (a < end && lower(*a) == k) a++;
            p = end + 1;
            if (a != end || (k != 'h' && k != 'm' && k != 's')) continue;
            q.kind = (char)(k - 32);
            date = true;
        } else if (c == '\1') {
            q.kind = 'D';
            date = true;
            p++;
        } else if (starts(p, "am/pm")) { q.kind = 'a'; q.n = 2; p += 5; }
        else if (starts(p, "a/p")) { q.kind = 'a'; p += 3; }
        else if (c == 'y' || c == 'm' || c == 'd' || c == 'h' || c == 's') {
            q.kind = c;
            for (q.n = 0; lower(*p) == c && q.n < 8; p++) q.n++;
            date = true;
            if (c == 's') seconds = true;
        } else if (c == '.' && p[1] == '0' && seconds) {
            q.kind = 'f';
            for (p++, q.n = 0; *p == '0' && q.n < 3; p++) q.n++;
        } else if (c == '#' || c == '?' || c == '@' || c == '0') return 0;     /* a number or a text format */
        else { q.n = (uint8_t)utf8_length(p); p += q.n; }
        v[n++] = q;
    }
    if (!date) return 0;
    /* "m" is minutes after hours or before seconds, else the month. */
    for (int i = 0; i < n; i++) {
        if (v[i].kind != 'm' || v[i].n > 2) continue;
        int a = i - 1, b = i + 1;
        while (a >= 0 && (!v[a].kind || v[a].kind == 'a')) a--;
        while (b < n && (!v[b].kind || v[b].kind == 'a')) b++;
        if ((a >= 0 && (v[a].kind == 'h' || v[a].kind == 'H')) || (b < n && (v[b].kind == 's' || v[b].kind == 'S')))
            v[i].kind = 'n';
    }
    return n;
}

/* The date of a day number. Excel counts 1900-02-29, a day that was not there. */
static PlatDate serial_date(int64_t days, bool d1904) {
    PlatDate d = { 0 };
    if (!d1904 && (days == 0 || days == 60)) {
        d.year = 1900;
        d.month = days ? 2 : 1;
        d.day = days ? 29 : 0;
        d.weekday = days ? 3 : 6;
        return d;
    }
    int64_t unix_day = days - (d1904 ? 24107 : days < 60 ? 25568 : 25569);
    int64_t z = unix_day + 719468, era = z / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    d.day = (int)(doy - (153 * mp + 2) / 5 + 1);
    d.month = (int)(mp < 10 ? mp + 3 : mp - 9);
    d.year = (int)(yoe + era * 400) + (d.month <= 2);
    d.weekday = (int)((unix_day % 7 + 11) % 7);
    return d;
}

/* The number as the format shows it, with English names of months and days. False: not a date. */
static bool format_date(const char *code, double serial, bool d1904, char *out, size_t cap) {
    static const char *const months[] = { "January", "February", "March", "April", "May", "June", "July",
                                          "August", "September", "October", "November", "December" };
    static const char *const days[] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
    Piece v[48];
    int n = date_pieces(code, v, 48);
    if (!n || !(serial >= 0) || serial >= 2958466) return false;    /* after 9999-12-31 */
    bool fraction = false, half = false;
    for (int i = 0; i < n; i++) { fraction |= v[i].kind == 'f'; half |= v[i].kind == 'a'; }
    int64_t ms = fraction ? llround(serial * 86400000.0) : llround(serial * 86400.0) * 1000;
    int64_t tod = ms % 86400000;
    PlatDate d = serial_date(ms / 86400000, d1904);
    d.hour = (int)(tod / 3600000);
    d.minute = (int)(tod / 60000 % 60);
    d.second = (int)(tod / 1000 % 60);
    size_t k = 0;
    out[0] = 0;
    for (int i = 0; i < n && k + 1 < cap; i++) {
        const Piece *q = &v[i];
        char s[140];
        int width = q->n > 1 ? 2 : 1;
        s[0] = 0;
        switch (q->kind) {
        case 'y': snprintf(s, sizeof s, "%0*d", q->n <= 2 ? 2 : 4, q->n <= 2 ? d.year % 100 : d.year); break;
        case 'm':
            if (q->n <= 2) snprintf(s, sizeof s, "%0*d", width, d.month);
            else snprintf(s, sizeof s, q->n == 3 ? "%.3s" : q->n == 5 ? "%.1s" : "%s", months[d.month - 1]);
            break;
        case 'd':
            if (q->n <= 2) snprintf(s, sizeof s, "%0*d", width, d.day);
            else snprintf(s, sizeof s, q->n == 3 ? "%.3s" : "%s", days[d.weekday]);
            break;
        case 'h': snprintf(s, sizeof s, "%0*d", width, !half ? d.hour : d.hour % 12 ? d.hour % 12 : 12); break;
        case 'n': snprintf(s, sizeof s, "%0*d", width, d.minute); break;
        case 's': snprintf(s, sizeof s, "%0*d", width, d.second); break;
        case 'H': snprintf(s, sizeof s, "%lld", (long long)(ms / 3600000)); break;
        case 'M': snprintf(s, sizeof s, "%lld", (long long)(ms / 60000)); break;
        case 'S': snprintf(s, sizeof s, "%lld", (long long)(ms / 1000)); break;
        case 'f': snprintf(s, sizeof s, ".%03d", (int)(tod % 1000)); s[1 + q->n] = 0; break;
        case 'a': snprintf(s, sizeof s, "%.*s", q->n, d.hour < 12 ? "AM" : "PM"); break;
        case 'D':
            if (!plat_format_date(s, sizeof s, &d, PLAT_DATE_SHORT))
                snprintf(s, sizeof s, "%04d-%02d-%02d", d.year, d.month, d.day);
            break;
        default: snprintf(s, sizeof s, "%.*s", q->n, q->text); break;
        }
        int w = snprintf(out + k, cap - k, "%s", s);
        k += w < 0 ? 0 : (size_t)w < cap - k ? (size_t)w : cap - k - 1;
    }
    return true;
}

static void sheet_open(Xml *x, const char *name) {
    if (!strcmp(name, "c")) {
        char style[16];
        xml_attr(x, "t", x->type, sizeof x->type);
        x->date = NULL;
        if (!x->type[0] || !strcmp(x->type, "n"))
            x->date = style_format(x->d, xml_attr(x, "s", style, sizeof style) ? strtoul(style, NULL, 10) : 0);
    }
    else if (!strcmp(name, "v")) { x->show = 1; x->vn = 0; }
    else if (!strcmp(name, "t")) x->show = 1;
    else if (!strcmp(name, "rPh")) x->skip++;
}

static void sheet_close(Xml *x, const char *name) {
    if (!strcmp(name, "v")) {
        Doc *d = x->d;
        x->show = 0;
        x->value[x->vn] = 0;
        if (!strcmp(x->type, "s") && x->vn) {
            unsigned long i = strtoul(x->value, NULL, 10);
            if (i < (unsigned long)d->strings) put_text(x->t, d->pool + d->at[i], d->at[i + 1] - d->at[i]);
        } else if (x->date && x->vn) {
            char date[256], *end;
            double serial = strtod(x->value, &end);
            if (!*end && format_date(x->date, serial, d->d1904, date, sizeof date)) put_text(x->t, date, strlen(date));
            else put_text(x->t, x->value, (size_t)x->vn);
        }
        x->vn = 0;
    } else if (!strcmp(name, "t")) x->show = 0;
    else if (!strcmp(name, "rPh")) { if (x->skip) x->skip--; }
    else if (!strcmp(name, "c")) { x->date = NULL; if (x->t->n > x->t->line) doc_text_rune(x->t, ' '); }
    else if (!strcmp(name, "row")) doc_text_break(x->t);
}

static void sheet_text(Xml *x, const char *s, size_t n) {
    if (!x->show || x->skip) return;
    if (strcmp(x->type, "s") && !x->date) { put_text(x->t, s, n); return; }
    for (size_t i = 0; i < n && x->vn < (int)sizeof x->value - 1; i++) x->value[x->vn++] = s[i];
}

static void sheets(Doc *d, const char *main_part) {
    Links l = links_of(d, main_part);
    Refs r = refs_of(d, main_part, "sheet");
    Xml *x = reader(d);
    for (int i = 0; x && i < l.n; i++) {
        char name[512];
        if (strcmp(l.v[i].type, "sharedStrings")) continue;
        x->open = string_open;
        x->close = string_close;
        x->text = string_text;
        resolve(main_part, l.v[i].target, name, sizeof name);
        part(x, name);
        break;
    }
    free(x);
    for (int i = 0; i < l.n && doc_text_more(d->t); i++) {
        char name[512];
        if (strcmp(l.v[i].type, "styles") || !(x = reader(d))) continue;
        x->open = style_open;
        x->close = style_close;
        resolve(main_part, l.v[i].target, name, sizeof name);
        part(x, name);
        free(x);
        break;
    }
    for (int i = 0; i < r.n && doc_text_more(d->t); i++) {
        const Link *k = link_id(&l, r.v[i].id);
        char name[512];
        if (!k) continue;
        mark(d->t, DOC_MARK_SHEET, r.v[i].name);
        put_text(d->t, r.v[i].name, strlen(r.v[i].name));   /* the name is text that you can search too */
        doc_text_break(d->t);
        resolve(main_part, k->target, name, sizeof name);
        x = reader(d);
        if (!x) break;
        x->open = sheet_open;
        x->close = sheet_close;
        x->text = sheet_text;
        part(x, name);
        doc_text_break(d->t);
        free(x);
    }
    free(l.v);
    free(r.v);
}

/* ---- OpenDocument ---- */

static void odf_open(Xml *x, const char *name) {
    char v[128];
    if (!strcmp(name, "p") || !strcmp(name, "h")) x->show++;
    else if (!strcmp(name, "s") || !strcmp(name, "tab") || !strcmp(name, "line-break")) {
        if (x->show && !x->skip) doc_text_rune(x->t, ' ');
    } else if (!strcmp(name, "tracked-changes")) x->skip++;        /* text that a person removed */
    else if (!strcmp(name, "table-cell")) x->cell++;
    else if (!strcmp(name, "table") && x->kind == 's' && !x->cell && xml_attr(x, "name", v, sizeof v)) {
        mark(x->t, DOC_MARK_SHEET, v);
        put_text(x->t, v, strlen(v));
        doc_text_break(x->t);
    } else if (!strcmp(name, "page") && x->kind == 'p') {
        snprintf(v, sizeof v, "%u", ++x->count);
        mark(x->t, DOC_MARK_SLIDE, v);
    }
}

static void odf_close(Xml *x, const char *name) {
    if (!strcmp(name, "p") || !strcmp(name, "h")) {
        if (x->show) x->show--;
        if (!x->cell) doc_text_break(x->t);
        else if (x->t->n > x->t->line) doc_text_rune(x->t, ' ');
    } else if (!strcmp(name, "tracked-changes")) { if (x->skip) x->skip--; }
    else if (!strcmp(name, "table-cell")) { if (x->cell) x->cell--; }
    else if (!strcmp(name, "table-row")) doc_text_break(x->t);
}

static void manifest_open(Xml *x, const char *name) {
    if (!strcmp(name, "encryption-data")) x->found = true;
}

static void odf(Doc *d, char kind) {
    Xml *x = reader(d);
    if (!x) return;
    x->open = manifest_open;
    part(x, "META-INF/manifest.xml");
    bool secret = x->found;
    free(x);
    if (secret) { d->t->status = DOC_TEXT_PROTECTED; return; }
    x = reader(d);
    if (!x) return;
    x->kind = kind;
    x->open = odf_open;
    x->close = odf_close;
    x->text = shown_text;
    if (!part(x, "content.xml")) d->t->status = DOC_TEXT_DAMAGED;
    doc_text_break(d->t);
    free(x);
}

/* ---- one document ---- */

static void find_main(Doc *d, wchar_t k, char *out, size_t cap) {
    snprintf(out, cap, "%s", k == 'd' ? "word/document.xml" : k == 'x' ? "xl/workbook.xml" : "ppt/presentation.xml");
    Links l = links_of(d, "");
    for (int i = 0; i < l.n; i++)
        if (!strcmp(l.v[i].type, "officeDocument")) { resolve("", l.v[i].target, out, cap); break; }
    free(l.v);
}

static void package(PlatFile *file, uint64_t size, const wchar_t *ext, DocText *t) {
    static const unsigned char cfb[8] = { 0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1 };
    unsigned char head[8];
    if (size < 22 || !plat_file_read_all(file, head, 8)) { t->status = DOC_TEXT_DAMAGED; return; }
    if (!memcmp(head, cfb, 8)) { t->status = DOC_TEXT_PROTECTED; return; }   /* Office keeps an encrypted file so */
    Doc *d = calloc(1, sizeof *d);
    if (!d) { t->status = DOC_TEXT_PARTIAL; return; }
    d->t = t;
    d->zip.m_pRead = zip_read;
    d->zip.m_pIO_opaque = file;
    if (!mz_zip_reader_init(&d->zip, size, 0)) { t->status = DOC_TEXT_DAMAGED; free(d); return; }
    if (mz_zip_reader_get_num_files(&d->zip) > ITEMS_MAX) t->status = DOC_TEXT_DAMAGED;
    else if (!_wcsnicmp(ext, L".od", 3)) odf(d, (char)towlower(ext[3]));
    else {
        wchar_t k = (wchar_t)towlower(ext[1]);
        char main_part[512];
        find_main(d, k, main_part, sizeof main_part);
        if (t->status != DOC_TEXT_OK) {}
        else if (k == 'd') word(d, main_part);
        else if (k == 'x') sheets(d, main_part);
        else slides(d, main_part);
    }
    mz_zip_reader_end(&d->zip);
    free(d->pool);
    free(d->at);
    free(d->formats);
    free(d->styles);
    free(d);
}

static void read_document(const wchar_t *path, uint32_t flags, DocText *t) {
    PlatStat st;
    t->status = DOC_TEXT_UNREAD;
    if (!plat_stat(path, &st) || (st.attrs & PLAT_ATTR_DIRECTORY)) return;
    if ((st.attrs & (PLAT_ATTR_OFFLINE | PLAT_ATTR_RECALL_ON_OPEN | PLAT_ATTR_RECALL_ON_DATA_ACCESS)) &&
        !(flags & DOC_ASK_ONLINE)) return;
    const wchar_t *ext = wcsrchr(path, L'.');
    PlatFile *file = ext && wcslen(ext) >= 4 ? plat_file_open(path, PLAT_OPEN_READ | PLAT_SHARE_ALL) : NULL;
    if (!file) return;
    t->status = DOC_TEXT_OK;
    if (!_wcsicmp(ext, L".pdf")) plat_pdf_text(file, st.size, t);
    else package(file, st.size, ext, t);
    plat_file_close(file);
}

/* ---- the facts of a document ---- */

void doc_facts_utf16(const unsigned short *s, int n, char *out, int cap) {
    int k = 0;
    for (int i = 0; i < n && s[i]; i++) {
        uint32_t c = s[i];
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < n && s[i + 1] >= 0xDC00 && s[i + 1] < 0xE000) c = 0x10000 + ((c - 0xD800) << 10) + (s[++i] - 0xDC00);
        char u[4];
        int len = c >= 0xD800 && c < 0xE000 ? 0 : utf8(c, u);
        if (k + len >= cap) break;
        memcpy(out + k, u, (size_t)len);
        k += len;
    }
    out[k] = 0;
}

static uint32_t count_attr(const Xml *x, const char *name) {
    char v[16];
    return xml_attr(x, name, v, sizeof v) ? (uint32_t)strtoul(v, NULL, 10) : 0;
}

static void facts_open(Xml *x, const char *name) {
    x->grab = true;
    x->ngot = 0;
    if (!strcmp(name, "document-statistic")) {
        x->facts->pages = count_attr(x, "page-count");
        x->facts->words = count_attr(x, "word-count");
        x->facts->sheets = count_attr(x, "table-count");
    }
}

static void facts_text(Xml *x, const char *s, size_t n) {
    if (!x->grab || x->ngot + n >= sizeof x->got) { x->grab = x->grab && !n; return; }     /* a value that is too long ends here */
    memcpy(x->got + x->ngot, s, n);
    x->ngot += (int)n;
}

static void facts_close(Xml *x, const char *name) {
    DocFacts *f = x->facts;
    x->got[x->ngot] = 0;
    if (!strcmp(name, "title")) memcpy(f->title, x->got, sizeof f->title);
    else if (!strcmp(name, "initial-creator") || (!strcmp(name, "creator") && !f->author[0])) memcpy(f->author, x->got, sizeof f->author);
    else if (!strcmp(name, "Pages")) f->pages = (uint32_t)strtoul(x->got, NULL, 10);
    else if (!strcmp(name, "Words")) f->words = (uint32_t)strtoul(x->got, NULL, 10);
    x->grab = false;
    x->ngot = 0;
}

static void facts_part(Doc *d, DocFacts *f, const char *name) {
    Xml *x = reader(d);
    if (!x) return;
    x->facts = f;
    x->open = facts_open;
    x->close = facts_close;
    x->text = facts_text;
    part(x, name);
    free(x);
}

static void slide_open(Xml *x, const char *name) { if (!strcmp(name, "page")) x->count++; }

static void odf_facts(Doc *d, wchar_t kind, DocFacts *f) {
    Xml *x = reader(d);
    if (!x) return;
    x->open = manifest_open;
    part(x, "META-INF/manifest.xml");
    f->secret = x->found;
    free(x);
    if (f->secret) return;
    facts_part(d, f, "meta.xml");
    if (kind != 's') f->sheets = 0;        /* a text document counts its tables */
    if (kind != 't') f->pages = f->words = 0;
    if (kind != 'p' || !(x = reader(d))) return;
    x->open = slide_open;
    part(x, "content.xml");
    if (d->t->status == DOC_TEXT_OK) f->slides = x->count;     /* a limit gives no wrong count */
    free(x);
}

void doc_facts_package(PlatFile *file, uint64_t size, const wchar_t *ext, DocFacts *f) {
    static const unsigned char cfb[8] = { 0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1 };
    unsigned char head[8];
    if (size < 22 || wcslen(ext) < 4 || !plat_file_seek(file, 0, PLAT_SEEK_SET, NULL) || !plat_file_read_all(file, head, 8)) return;
    if (!memcmp(head, cfb, 8)) { f->secret = 1; return; }
    Doc *d = calloc(1, sizeof *d);
    if (!d) return;
    DocText t = { .deadline = plat_ticks_ms() + 2000 };        /* the host waits for 5 s, and the preview comes after this */
    d->t = &t;
    d->zip.m_pRead = zip_read;
    d->zip.m_pIO_opaque = file;
    if (!mz_zip_reader_init(&d->zip, size, 0)) { free(d); return; }
    if (mz_zip_reader_get_num_files(&d->zip) > ITEMS_MAX) {}
    else if (!_wcsnicmp(ext, L".od", 3)) odf_facts(d, (wchar_t)towlower(ext[3]), f);
    else {
        wchar_t k = (wchar_t)towlower(ext[1]);
        facts_part(d, f, "docProps/core.xml");
        if (k == 'd') {
            facts_part(d, f, "docProps/app.xml");
            if (!f->words) f->pages = 0;   /* a program that does not count the words writes "1" for the pages */
        } else {
            char main_part[512];
            find_main(d, k, main_part, sizeof main_part);
            Refs r = refs_of(d, main_part, k == 'x' ? "sheet" : "sldId");
            if (k == 'x') f->sheets = (uint32_t)r.n;
            else f->slides = (uint32_t)r.n;
            free(r.v);
        }
    }
    mz_zip_reader_end(&d->zip);
    free(d);
}

void doc_text_serve(PlatFile *in, PlatFile *out) {
    static wchar_t path[32768];
    DocText t = { .p = malloc(DOC_TEXT_BYTES) };
    DocTextAsk ask;
    if (!t.p || !plat_worker_limit(DOC_TEXT_MEMORY)) return;   /* before the first byte of a document */
    while (plat_file_read_all(in, &ask, sizeof ask) && ask.len && ask.len < 32768 &&
           plat_file_read_all(in, path, ask.len * sizeof *path)) {
        path[ask.len] = 0;
        t.n = t.line = 0;
        t.deadline = plat_ticks_ms() + DOC_TEXT_SOFT_MS;
        read_document(path, ask.flags, &t);
        doc_text_break(&t);
        if (t.status == DOC_TEXT_PROTECTED || t.status == DOC_TEXT_DAMAGED || t.status == DOC_TEXT_UNREAD) t.n = 0;
        DocTextReply r = { t.status, t.n };
        if (!plat_file_write_all(out, &r, sizeof r) || (t.n && !plat_file_write_all(out, t.p, t.n))) break;
    }
    free(t.p);
}
