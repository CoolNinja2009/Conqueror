/* quick.h: the rules of Quick look, of the metadata editor and of the batch image convert (docs/plans/m14-quick-look.md).
 *
 * Pure functions: no Bare, no system calls. ui_quick.c draws and runs them; src/plat/plat_quick.h has the system
 * part (the preview handlers, the sound player, the property store and the image codecs). */
#ifndef CONQUEROR_QUICK_H
#define CONQUEROR_QUICK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <wchar.h>

/* ---- the kind of a file -------------------------------------------------------------------------------------- */

typedef enum QkKind {
    QK_OTHER = 0,   /* a preview handler of the system, else the icon */
    QK_FOLDER,
    QK_IMAGE,
    QK_VIDEO,
    QK_AUDIO,
    QK_FONT,
    QK_PDF,
    QK_ARCHIVE,
    QK_TEXT,        /* by the extension; a file of kind QK_OTHER can also be text (quick_looks_text) */
} QkKind;

/* The kind of a file by its name (the extension) and whether it is a folder. */
QkKind quick_kind(const wchar_t *name, bool is_dir);

/* True when the first n bytes of a file look like text: a UTF-8, UTF-16 or UTF-32 BOM, or no NUL byte and few
 * control characters. An empty sample is text. */
bool quick_looks_text(const uint8_t *b, size_t n);

/* ---- metadata fields (EXIF and ID3, through the property handlers of the system) ------------------------------ */

typedef enum QkType {
    QK_T_TEXT,      /* any text */
    QK_T_LIST,      /* words with ";" between them: "beach; family" */
    QK_T_YEAR,      /* 1000 to 9999 */
    QK_T_NUMBER,    /* 1 to 9999 ("3/12" gives 3) */
    QK_T_RATING,    /* 0 to 5 stars; the system keeps 0 to 99 */
    QK_T_DATE,      /* "YYYY-MM-DD" or "YYYY-MM-DD HH:MM[:SS]", local time */
} QkType;

typedef struct QkField {
    const char *name;     /* the word of :meta ("title") */
    const char *label;    /* the label of the sheet ("Title") */
    const char *prop;     /* the canonical name of the system property ("System.Title") */
    QkType type;
    bool image, audio;    /* the kinds that show the field */
} QkField;

/* The kind of metadata that the system can write in the file: QK_IMAGE (JPEG, TIFF, HEIC, JPEG XR), QK_AUDIO (MP3,
 * FLAC, M4A, WMA) or QK_OTHER (none, for example PNG, GIF and WAV). By the extension. */
QkKind quick_meta_kind(const wchar_t *name);
/* The fields of a kind (QK_IMAGE or QK_AUDIO), in the order of the sheet: count, and up to cap pointers into out. */
int quick_fields(QkKind kind, const QkField **out, int cap);
/* A field by its word ("title", "album-artist"), for a kind (QK_OTHER: any kind). NULL when there is none. */
const QkField *quick_field_find(const char *name, QkKind kind);
/* The words of all the fields, for the choices of :meta (ends with NULL). */
extern const char *const quick_field_words[];

/* Checks a value that the user typed and makes the text for the system (out). Empty text clears the field. A
 * rating in stars becomes 0, 1, 25, 50, 75 or 99. False with *why (a sentence for a message) when the value is
 * not correct. */
bool quick_field_value(const QkField *f, const char *in, char *out, int cap, const char **why);
/* The text from the system for the sheet (a rating of 0 to 99 becomes stars). */
void quick_field_show(const QkField *f, const char *raw, char *out, int cap);

/* ---- the batch image convert ---------------------------------------------------------------------------------- */

typedef enum QkFormat { QK_FMT_KEEP = 0, QK_FMT_JPEG, QK_FMT_PNG, QK_FMT_BMP, QK_FMT_TIFF, QK_FMT_GIF } QkFormat;

/* A format by its word ("jpg", "jpeg", "png", ...): QK_FMT_KEEP when it is not known. */
QkFormat quick_format_parse(const char *word);
/* The format of a file by its extension: QK_FMT_KEEP when Conqueror cannot write it. */
QkFormat quick_format_of(const wchar_t *name);
/* The extension of a format without the dot (L"jpg"). */
const wchar_t *quick_format_ext(QkFormat f);
/* The words of the formats, for the choices of :image convert (ends with NULL). */
extern const char *const quick_format_words[];
/* True when the system can decode the file as a picture for the convert (by the extension). */
bool quick_is_image(const wchar_t *name);

typedef enum QkSizeMode { QK_SIZE_NONE = 0, QK_SIZE_PERCENT, QK_SIZE_BOX, QK_SIZE_LONG, QK_SIZE_WIDTH, QK_SIZE_HEIGHT } QkSizeMode;
typedef struct QkSize { QkSizeMode mode; int a, b; } QkSize;

/* Reads a size word: "" or "keep" (no change), "50%", "1920x1080" (fit in the box), "800" (the long side),
 * "800x" (the width), "x600" (the height). False when the word is not correct. */
bool quick_size_parse(const char *s, QkSize *out);
/* The size of a picture of w x h after the size: never larger than w x h, never smaller than 1 x 1, and the
 * same shape (rounded). */
void quick_size_fit(const QkSize *s, int w, int h, int *ow, int *oh);

/* The path of the new file: the folder and the name of src, with the extension of the format (QK_FMT_KEEP: the
 * same extension). When the path is src, or exists(path) is true, the name gets " (2)", " (3)" and so on. False
 * when no name fits in cap. */
bool quick_out_path(const wchar_t *src, QkFormat f, bool (*exists)(const wchar_t *path, void *ctx), void *ctx,
                    wchar_t *out, int cap);

#endif
