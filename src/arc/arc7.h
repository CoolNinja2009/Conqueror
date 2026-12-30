/* arc7.h: the narrow C interface to 7z.dll (adapter.cpp, the only C++ file).
 *
 * The adapter has no policy: no path checks, no file names, no conflict rules. It never opens a file itself:
 * every stream is a set of C callbacks that the engine gives. Every string crosses this interface as a copy.
 * The adapter frees all PROPVARIANT and BSTR values. Progress and password callbacks can come from 7-Zip's
 * own threads, so the engine keeps its cancel flag and byte counters atomic. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <wchar.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Results: ARC7_OK, ARC7_ABORT (a callback said stop), or an HRESULT from 7-Zip (negative). */
enum { ARC7_OK = 0, ARC7_FALSE = 1, ARC7_ABORT = (int)0x80004004, ARC7_FAIL = (int)0x80004005 };

/* NExtract::NOperationResult, for the end of each item. */
enum {
    ARC7_RES_OK = 0, ARC7_RES_UNSUPPORTED, ARC7_RES_DATA_ERROR, ARC7_RES_CRC_ERROR, ARC7_RES_UNAVAILABLE,
    ARC7_RES_UNEXPECTED_END, ARC7_RES_DATA_AFTER_END, ARC7_RES_NOT_ARCHIVE, ARC7_RES_HEADERS_ERROR,
    ARC7_RES_WRONG_PASSWORD
};

typedef struct Arc7Format {
    wchar_t name[32];         /* "7z", "zip", "tar", "gzip", "Rar5", "Split" ... */
    wchar_t ext[64];          /* space-separated, without dots */
    uint8_t clsid[16];
    bool update;              /* the handler can write archives */
    uint8_t sig[16];
    int sig_len;
    uint32_t sig_offset;
} Arc7Format;

/* An input stream: read, seek (origin 0 begin, 1 current, 2 end) and size. */
typedef struct Arc7In {
    void *user;
    bool (*read)(void *user, void *data, uint32_t size, uint32_t *got);
    bool (*seek)(void *user, int64_t offset, int origin, uint64_t *pos);
    uint64_t (*size)(void *user);
    void (*close)(void *user);   /* when 7-Zip releases the stream; can be NULL */
} Arc7In;

/* An output stream: write all or fail; seek and set_size for archive output (can be NULL for item data). */
typedef struct Arc7Out {
    void *user;
    bool (*write)(void *user, const void *data, uint32_t size);
    bool (*seek)(void *user, int64_t offset, int origin, uint64_t *pos);
    bool (*set_size)(void *user, uint64_t size);
} Arc7Out;

/* Shared by open, extract and update. password: writes a password (UTF-16, NUL ended) into buf and returns true,
 * or returns false for "no password" (the operation stops). wrong is true after a wrong one. progress: returns
 * false to cancel. */
typedef struct Arc7Common {
    void *user;
    bool (*password)(void *user, bool wrong, wchar_t *buf, int cap);
    bool (*progress)(void *user, uint64_t done, uint64_t total);
    /* Open only: a sibling volume by its leaf name (ZIP .z01, RAR .partN.rar). false: refused or missing. */
    bool (*volume)(void *user, const wchar_t *leaf, Arc7In *in);
    const wchar_t *first_volume;   /* the leaf name of the archive itself, for the volume callback */
} Arc7Common;

typedef struct Arc7Item {
    wchar_t *path;            /* malloc'd copy; NULL when the archive has no name for it */
    wchar_t *comment;         /* malloc'd copy; NULL when none */
    wchar_t *link_target;     /* malloc'd copy; NULL when not a link */
    wchar_t method[32];       /* "LZMA2:24", "Deflate", "AES-256", etc. */
    wchar_t host_os[32];
    bool is_dir, encrypted, link, hard_link, alt_stream, anti;
    bool has_size, has_mtime, has_ctime, has_atime, has_attrib, has_posix, has_crc, has_block;
    uint64_t size, pack_size, block;
    uint64_t mtime, ctime, atime; /* FILETIME */
    uint32_t attrib, posix_mode, crc;
} Arc7Item;

typedef struct Arc7Info {
    uint32_t error_flags, warning_flags, volumes;
    bool has_error;           /* kpidError text was present */
    bool solid, encrypted_headers, is_volume;
    uint64_t phy_size, headers_size, offset;
    wchar_t format_name[32];
    wchar_t method[96];
    wchar_t *comment;         /* malloc'd copy; free with arc7_info_free */
} Arc7Info;

typedef struct Arc7 Arc7;

/* Loads 7z.dll by full path and reads the format table. */
bool arc7_load(const wchar_t *dll_path);
int arc7_format_count(void);
const Arc7Format *arc7_format(int index);
int arc7_format_by_name(const wchar_t *name);   /* -1: none */

/* Opens an archive of one format. The stream belongs to the archive from now on (close is called once). */
int arc7_open(const Arc7In *in, int format, const Arc7Common *cb, Arc7 **out);
/* Opens the item `index` of an outer archive (a .tar inside a .gz) as an archive, read in sequence. */
int arc7_open_inner(Arc7 *outer, uint32_t index, int format, const Arc7Common *cb, Arc7 **out);
void arc7_close(Arc7 *a);
int arc7_format_of(const Arc7 *a);

uint32_t arc7_count(Arc7 *a);
bool arc7_item(Arc7 *a, uint32_t index, Arc7Item *item);
void arc7_item_free(Arc7Item *item);
void arc7_info(Arc7 *a, Arc7Info *info);
void arc7_info_free(Arc7Info *info);

/* Extract or test. begin: for an item, give a sink (return true) or skip it (false); in test mode the sink is
 * not used. end: the result of the item (ARC7_RES_*). indices NULL: all items. */
typedef struct Arc7Extract {
    Arc7Common common;
    bool (*begin)(void *user, uint32_t index, bool test, Arc7Out *sink);
    void (*end)(void *user, uint32_t index, int result);
} Arc7Extract;
int arc7_extract(Arc7 *a, const uint32_t *indices, uint32_t count, bool test, const Arc7Extract *cb);

/* Archive properties for create and update ("x" = 5, "s" = on, "he" = on, "em" = "AES256", "mt" = 4 ...). */
typedef struct Arc7Prop {
    const wchar_t *name;
    int kind;                 /* 0: number (u), 1: text (s), 2: bool (b) */
    uint32_t u;
    const wchar_t *s;
    bool b;
} Arc7Prop;

/* One item of the output archive. old_index >= 0: take it from the opened archive (new_props: with the new
 * path; new_data must be false). old_index < 0: a new item, its data from open_source. */
typedef struct Arc7UpdateItem {
    bool new_data, new_props;
    int64_t old_index;
    const wchar_t *path;      /* stays valid until the update ends */
    bool is_dir;
    uint64_t size, mtime, ctime, atime;   /* FILETIME values; 0 = none */
    uint32_t attrib;          /* with 0x8000: the high half has the Unix mode and type */
    const wchar_t *link_target;   /* a symbolic link: its target, also the data of the item (UTF-8); else NULL */
} Arc7UpdateItem;

typedef struct Arc7Update {
    Arc7Common common;        /* password: to read encrypted items of the existing archive */
    /* The password for new items: false = no encryption. NULL: no encryption. */
    bool (*new_password)(void *user, wchar_t *buf, int cap);
    uint32_t count;
    void (*item)(void *user, uint32_t index, Arc7UpdateItem *out);
    bool (*open_source)(void *user, uint32_t index, Arc7In *in);   /* only read is used; false stops */
    void (*result)(void *user, int result);                        /* after each item 7-Zip wrote */
} Arc7Update;
/* existing: the opened archive to update, or NULL for a new archive of `format`. */
int arc7_update(Arc7 *existing, int format, const Arc7Prop *props, int prop_count, const Arc7Out *out,
                const Arc7Update *cb);

#ifdef __cplusplus
}
#endif
