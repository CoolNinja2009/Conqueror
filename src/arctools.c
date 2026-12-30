/* arctools.c: pure portable archive utilities (arctools.h). Uses only plat_* APIs and standard C. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wctype.h>

#include "arctools.h"
#include "plat/plat.h"

/* ---- CRC-32 (IEEE 802.3) ----------------------------------------------------------------------------- */

static uint32_t crc_table[256];
static bool crc_ready;

static void crc_init(void) {
    if (crc_ready) return;
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++) c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        crc_table[i] = c;
    }
    crc_ready = true;
}

uint32_t arc_crc32_update(uint32_t crc, const void *data, size_t len) {
    crc_init();
    const uint8_t *p = (const uint8_t *)data;
    crc = ~crc;
    for (size_t i = 0; i < len; i++) crc = crc_table[(crc ^ p[i]) & 0xFFu] ^ (crc >> 8);
    return ~crc;
}

uint32_t arc_crc32_bytes(const void *data, size_t len) { return arc_crc32_update(0, data, len); }

/* ---- Wildcard matching ------------------------------------------------------------------------------- */

static bool glob_match_ci(const wchar_t *pat, size_t plen, const wchar_t *str, size_t slen) {
    size_t pi = 0, si = 0, star = (size_t)-1, match = 0;
    while (si < slen) {
        wchar_t sc = str[si] == L'/' ? PLAT_SEP : towlower(str[si]);
        if (pi < plen) {
            wchar_t pc = pat[pi] == L'/' ? PLAT_SEP : towlower(pat[pi]);
            if (pc == L'?') { pi++; si++; continue; }
            if (pc == L'*') { star = pi++; match = si; continue; }
            if (pc == sc) { pi++; si++; continue; }
        }
        if (star != (size_t)-1) {
            pi = star + 1;
            si = ++match;
        } else {
            return false;
        }
    }
    while (pi < plen && pat[pi] == L'*') pi++;
    return pi == plen;
}

bool arc_mask_match(const wchar_t *mask, const wchar_t *path, bool empty_val) {
    if (!mask || !path) return empty_val;
    /* Skip leading whitespace / separators */
    const wchar_t *s = mask;
    while (*s == L' ' || *s == L'\t' || *s == L';') s++;
    if (!*s) return empty_val;

    /* Find leaf name */
    const wchar_t *leaf = path;
    for (const wchar_t *q = path; *q; q++)
        if (plat_is_sep(*q)) leaf = q + 1;
    size_t full_len = wcslen(path);
    size_t leaf_len = wcslen(leaf);

    while (*s) {
        while (*s == L' ' || *s == L'\t' || *s == L';') s++;
        if (!*s) break;
        const wchar_t *end = s;
        bool has_sep = false;
        while (*end && *end != L';') {
            if (plat_is_sep(*end)) has_sep = true;
            end++;
        }
        const wchar_t *pe = end;
        while (pe > s && (pe[-1] == L' ' || pe[-1] == L'\t')) pe--;
        size_t plen = (size_t)(pe - s);
        if (plen > 0) {
            if (has_sep) {
                if (glob_match_ci(s, plen, path, full_len)) return true;
            } else {
                if (glob_match_ci(s, plen, leaf, leaf_len)) return true;
                /* Also check each parent folder component (so "node_modules" skips "a\node_modules\b.js"). */
                const wchar_t *cs = path;
                while (*cs) {
                    const wchar_t *ce = cs;
                    while (*ce && !plat_is_sep(*ce)) ce++;
                    if (ce > cs && glob_match_ci(s, plen, cs, (size_t)(ce - cs))) return true;
                    cs = *ce ? ce + 1 : ce;
                }
            }
        }
        s = *end ? end + 1 : end;
    }
    return false;
}

bool arc_filter_allows(const wchar_t *include_mask, const wchar_t *exclude_mask, const wchar_t *path) {
    if (!arc_mask_match(include_mask, path, true)) return false;
    if (arc_mask_match(exclude_mask, path, false)) return false;
    return true;
}

/* ---- Format table ------------------------------------------------------------------------------------ */

static const ArcFormatCaps g_caps[] = {
    /* Compound extensions MUST come before single extensions. */
    { L"tar.gz",   "TAR.GZ",   ARC_KIND_TGZ,   true,  false, false, false, false, false, false, false, true },
    { L"tar.bz2",  "TAR.BZ2",  ARC_KIND_TBZ2,  true,  false, false, false, false, false, false, false, true },
    { L"tar.xz",   "TAR.XZ",   ARC_KIND_TXZ,   true,  false, false, false, false, false, false, false, true },
    { L"tar.zst",  "TAR.ZST",  0,              false, false, false, false, false, false, false, false, true },
    { L"tar.lzma", "TAR.LZMA", 0,              false, false, false, false, false, false, false, false, true },
    { L"zip.001",  "ZIP Split",ARC_KIND_ZIP,   false, false, true,  false, false, true,  false, false, false },
    { L"7z.001",   "7z Split", ARC_KIND_7Z,    false, false, true,  true,  true,  true,  false, false, false },
    { L"tar.001",  "TAR Split",ARC_KIND_TAR,   false, false, false, false, false, true,  false, false, false },
    { L"part1.rar","RAR Split",0,              false, false, true,  true,  true,  true,  false, false, false },
    { L"zip",      "ZIP",      ARC_KIND_ZIP,   true,  true,  true,  false, false, true,  true,  true,  false },
    { L"7z",       "7z",       ARC_KIND_7Z,    true,  true,  true,  true,  true,  true,  false, false, false },
    { L"tar",      "TAR",      ARC_KIND_TAR,   true,  true,  false, false, false, true,  false, false, false },
    { L"tgz",      "TAR.GZ",   ARC_KIND_TGZ,   true,  false, false, false, false, false, false, false, true },
    { L"tbz2",     "TAR.BZ2",  ARC_KIND_TBZ2,  true,  false, false, false, false, false, false, false, true },
    { L"txz",      "TAR.XZ",   ARC_KIND_TXZ,   true,  false, false, false, false, false, false, false, true },
    { L"tzst",     "TAR.ZST",  0,              false, false, false, false, false, false, false, false, true },
    { L"rar",      "RAR",      0,              false, false, true,  true,  true,  true,  false, false, false },
    { L"gz",       "GZip",     ARC_KIND_GZIP,  true,  false, false, false, false, false, false, false, true },
    { L"bz2",      "BZip2",    ARC_KIND_BZIP2, true,  false, false, false, false, false, false, false, true },
    { L"xz",       "XZ",       ARC_KIND_XZ,    true,  false, false, false, false, false, false, false, true },
    { L"zst",      "Zstd",     0,              false, false, false, false, false, false, false, false, true },
    { L"lzma",     "LZMA",     0,              false, false, false, false, false, false, false, false, true },
    { L"wim",      "WIM",      ARC_KIND_WIM,   true,  true,  false, false, false, false, false, false, false },
    { L"swm",      "SWM",      0,              false, false, false, false, false, true,  false, false, false },
    { L"esd",      "ESD",      0,              false, false, false, false, true,  false, false, false, false },
    { L"cab",      "CAB",      0,              false, false, false, false, true,  false, false, false, false },
    { L"iso",      "ISO",      0,              false, false, false, false, false, false, false, false, false },
    { L"udf",      "UDF",      0,              false, false, false, false, false, false, false, false, false },
    { L"dmg",      "DMG",      0,              false, false, false, false, false, false, false, false, false },
    { L"xar",      "XAR",      0,              false, false, false, false, false, false, false, false, false },
    { L"cpio",     "CPIO",     0,              false, false, false, false, false, false, false, false, false },
    { L"ar",       "AR",       0,              false, false, false, false, false, false, false, false, false },
    { L"arj",      "ARJ",      0,              false, false, false, false, false, false, false, false, false },
    { L"lzh",      "LZH",      0,              false, false, false, false, false, false, false, false, false },
    { L"lha",      "LHA",      0,              false, false, false, false, false, false, false, false, false },
    { L"rpm",      "RPM",      0,              false, false, false, false, false, false, false, false, false },
    { L"deb",      "DEB",      0,              false, false, false, false, false, false, false, false, false },
    { L"z",        "Z",        0,              false, false, false, false, false, false, false, false, true },
    { L"chm",      "CHM",      0,              false, false, false, false, false, false, false, false, false },
    { L"jar",      "JAR",      ARC_KIND_ZIP,   false, true,  true,  false, false, false, true,  true,  false },
    { L"apk",      "APK",      0,              false, false, false, false, false, false, false, false, false },
    { L"xpi",      "XPI",      ARC_KIND_ZIP,   false, true,  true,  false, false, false, true,  true,  false },
    { L"epub",     "EPUB",     ARC_KIND_ZIP,   false, true,  false, false, false, false, true,  true,  false },
    { L"whl",      "WHL",      ARC_KIND_ZIP,   false, true,  false, false, false, false, true,  true,  false },
    { L"nupkg",    "NuPkg",    ARC_KIND_ZIP,   false, true,  false, false, false, false, true,  true,  false },
    { L"vhd",      "VHD",      0,              false, false, false, false, false, false, false, false, false },
    { L"vhdx",     "VHDX",     0,              false, false, false, false, false, false, false, false, false },
    { L"vmdk",     "VMDK",     0,              false, false, false, false, false, false, false, false, false },
    { L"vdi",      "VDI",      0,              false, false, false, false, false, false, false, false, false },
    { L"squashfs", "SquashFS", 0,              false, false, false, false, false, false, false, false, false },
    { L"cramfs",   "CramFS",   0,              false, false, false, false, false, false, false, false, false },
    { L"001",      "Split",    0,              false, false, false, false, false, true,  false, false, false },
};

static bool ends_dot_ext(const wchar_t *name, size_t n, const wchar_t *ext) {
    size_t el = wcslen(ext);
    return n > el + 1 && name[n - el - 1] == L'.' && !_wcsnicmp(name + n - el, ext, el);
}

const ArcFormatCaps *arc_caps_for_name(const wchar_t *name) {
    if (!name || !name[0]) return NULL;
    const wchar_t *leaf = name;
    for (const wchar_t *s = name; *s; s++)
        if (plat_is_sep(*s)) leaf = s + 1;
    size_t n = wcslen(leaf);
    if (n < 3) return NULL;
    for (size_t i = 0; i < sizeof g_caps / sizeof g_caps[0]; i++) {
        if (ends_dot_ext(leaf, n, g_caps[i].ext)) return &g_caps[i];
    }
    return NULL;
}

bool arc_is_archive_ext(const wchar_t *name) { return arc_caps_for_name(name) != NULL; }

bool arc_is_split_first(const wchar_t *name) {
    if (!name) return false;
    size_t n = wcslen(name);
    return n > 4 && !_wcsicmp(name + n - 4, L".001");
}

bool arc_is_zip_ext(const wchar_t *name) {
    const ArcFormatCaps *c = arc_caps_for_name(name);
    return c && c->can_comment;
}

void arc_stem_of(const wchar_t *leaf, wchar_t *out, int cap) {
    if (!out || cap <= 0) return;
    out[0] = 0;
    if (!leaf) return;
    for (const wchar_t *s = leaf; *s; s++)
        if (plat_is_sep(*s)) leaf = s + 1;
    size_t n = wcslen(leaf);
    for (size_t i = 0; i < sizeof g_caps / sizeof g_caps[0]; i++) {
        size_t el = wcslen(g_caps[i].ext);
        if (n > el + 1 && leaf[n - el - 1] == L'.' && !_wcsnicmp(leaf + n - el, g_caps[i].ext, el)) {
            n -= el + 1;
            break;
        }
    }
    if ((int)n >= cap) n = (size_t)cap - 1;
    memcpy(out, leaf, n * sizeof(wchar_t));
    out[n] = 0;
}

const wchar_t *arc_kind_ext(ArcKind k) {
    switch (k) {
    case ARC_KIND_ZIP:   return L".zip";
    case ARC_KIND_7Z:    return L".7z";
    case ARC_KIND_TAR:   return L".tar";
    case ARC_KIND_TGZ:   return L".tar.gz";
    case ARC_KIND_TBZ2:  return L".tar.bz2";
    case ARC_KIND_TXZ:   return L".tar.xz";
    case ARC_KIND_WIM:   return L".wim";
    case ARC_KIND_GZIP:  return L".gz";
    case ARC_KIND_BZIP2: return L".bz2";
    case ARC_KIND_XZ:    return L".xz";
    default:             return L".zip";
    }
}

const char *arc_kind_label(ArcKind k) {
    switch (k) {
    case ARC_KIND_ZIP:   return "ZIP";
    case ARC_KIND_7Z:    return "7z";
    case ARC_KIND_TAR:   return "TAR";
    case ARC_KIND_TGZ:   return "tar.gz";
    case ARC_KIND_TBZ2:  return "tar.bz2";
    case ARC_KIND_TXZ:   return "tar.xz";
    case ARC_KIND_WIM:   return "WIM";
    case ARC_KIND_GZIP:  return "GZip";
    case ARC_KIND_BZIP2: return "BZip2";
    case ARC_KIND_XZ:    return "XZ";
    default:             return "ZIP";
    }
}

/* ---- little-endian helpers --------------------------------------------------------------------------- */

static uint16_t rd_u16(const uint8_t *p) { return (uint16_t)p[0] | ((uint16_t)p[1] << 8); }
static uint32_t rd_u32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static void wr_u16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v & 0xFF); p[1] = (uint8_t)((v >> 8) & 0xFF); }
static void wr_u32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFF); p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF); p[3] = (uint8_t)((v >> 24) & 0xFF);
}

static bool write_all(PlatFile *f, const void *buf, uint32_t n) {
    const uint8_t *p = (const uint8_t *)buf;
    while (n) {
        uint32_t w = 0;
        if (!plat_file_write(f, p, n, &w) || !w) return false;
        p += w;
        n -= w;
    }
    return true;
}

static bool copy_range(PlatFile *src, uint64_t off, uint64_t len, PlatFile *dst,
                       bool (*cancelled)(void *user), void *user) {
    uint8_t buf[65536];
    if (!plat_file_seek(src, (int64_t)off, PLAT_SEEK_SET, NULL)) return false;
    while (len) {
        if (cancelled && cancelled(user)) return false;
        uint32_t want = len > sizeof buf ? (uint32_t)sizeof buf : (uint32_t)len, got = 0;
        if (!plat_file_read(src, buf, want, &got) || !got) return false;
        if (!write_all(dst, buf, got)) return false;
        len -= got;
    }
    return true;
}

/* Finds the standard ZIP EOCD signature (PK\x05\x06) near the end of the file. */
static bool find_eocd(PlatFile *f, uint64_t fsz, uint64_t *eocd_off, uint16_t *comment_len) {
    if (fsz < 22) return false;
    uint64_t max_tail = 65535 + 22;
    uint64_t tail_len = fsz < max_tail ? fsz : max_tail;
    uint64_t start = fsz - tail_len;
    uint8_t *buf = malloc((size_t)tail_len);
    if (!buf) return false;
    bool found = false;
    uint32_t got = 0;
    if (plat_file_seek(f, (int64_t)start, PLAT_SEEK_SET, NULL) &&
        plat_file_read(f, buf, (uint32_t)tail_len, &got) && got == (uint32_t)tail_len) {
        for (int64_t i = (int64_t)tail_len - 22; i >= 0; i--) {
            if (buf[i] == 0x50 && buf[i + 1] == 0x4B && buf[i + 2] == 0x05 && buf[i + 3] == 0x06) {
                uint16_t clen = rd_u16(buf + i + 20);
                if ((uint64_t)i + 22 + clen == tail_len) {
                    *eocd_off = start + (uint64_t)i;
                    *comment_len = clen;
                    found = true;
                    break;
                }
            }
        }
    }
    free(buf);
    return found;
}

/* ---- ZIP archive comment ----------------------------------------------------------------------------- */

bool arc_zip_read_comment(const wchar_t *zip_path, wchar_t **out_comment, uint32_t *out_err) {
    if (out_comment) *out_comment = NULL;
    if (out_err) *out_err = 0;
    PlatFile *f = plat_file_open(zip_path, PLAT_OPEN_READ | PLAT_SHARE_READ);
    if (!f) { if (out_err) *out_err = plat_last_error(); return false; }
    uint64_t fsz = 0, eocd_off = 0;
    uint16_t clen = 0;
    bool ok = plat_file_size(f, &fsz) && find_eocd(f, fsz, &eocd_off, &clen);
    if (!ok) {
        plat_file_close(f);
        if (out_err) *out_err = PLAT_ERR_BAD_FORMAT;
        return false;
    }
    if (clen > 0 && out_comment) {
        char *raw = malloc((size_t)clen + 1);
        uint32_t got = 0;
        if (raw && plat_file_seek(f, (int64_t)(eocd_off + 22), PLAT_SEEK_SET, NULL) &&
            plat_file_read(f, raw, clen, &got) && got == clen) {
            raw[clen] = 0;
            int wn = plat_utf8_to_utf16(raw, (int)clen, NULL, 0);
            if (wn > 0) {
                wchar_t *w = malloc(((size_t)wn + 1) * sizeof(wchar_t));
                if (w) {
                    plat_utf8_to_utf16(raw, (int)clen, w, wn);
                    w[wn] = 0;
                    *out_comment = w;
                }
            }
        }
        free(raw);
    }
    plat_file_close(f);
    return true;
}

/* A virus scanner opens a new file for a moment. Then the next step on it must wait, and not fail. */
static bool held_for_a_moment(int *tries) {
    uint32_t e = plat_last_error();
    if ((e != PLAT_ERR_SHARING_VIOLATION && e != PLAT_ERR_LOCK_VIOLATION && e != PLAT_ERR_ACCESS_DENIED) || ++*tries > 20) return false;
    plat_sleep(100);
    return true;
}

bool arc_zip_set_comment(const wchar_t *zip_path, const wchar_t *comment, uint32_t *out_err) {
    if (out_err) *out_err = 0;
    char *u8 = NULL;
    uint32_t u8_len = 0;
    if (comment && comment[0]) {
        int n = plat_utf16_to_utf8(comment, -1, NULL, 0);
        if (n < 0) n = 0;
        if (n > 65535) { if (out_err) *out_err = PLAT_ERR_INVALID_PARAMETER; return false; }
        u8 = malloc((size_t)n + 1);
        if (!u8) { if (out_err) *out_err = PLAT_ERR_NOT_ENOUGH_MEMORY; return false; }
        plat_utf16_to_utf8(comment, -1, u8, n);
        u8[n] = 0;
        u8_len = (uint32_t)n;
        /* Trim trailing NUL if plat_utf16_to_utf8 counted it */
        while (u8_len > 0 && u8[u8_len - 1] == 0) u8_len--;
    }

    PlatFile *src;
    int tries = 0;
    do src = plat_file_open(zip_path, PLAT_OPEN_READ | PLAT_SHARE_READ);
    while (!src && held_for_a_moment(&tries));
    if (!src) { if (out_err) *out_err = plat_last_error(); free(u8); return false; }
    uint64_t fsz = 0, eocd_off = 0;
    uint16_t old_clen = 0;
    if (!plat_file_size(src, &fsz) || !find_eocd(src, fsz, &eocd_off, &old_clen)) {
        plat_file_close(src);
        free(u8);
        if (out_err) *out_err = PLAT_ERR_BAD_FORMAT;
        return false;
    }

    /* Read EOCD header (22 bytes) */
    uint8_t eocd[22];
    uint32_t got = 0;
    if (!plat_file_seek(src, (int64_t)eocd_off, PLAT_SEEK_SET, NULL) ||
        !plat_file_read(src, eocd, 22, &got) || got != 22) {
        plat_file_close(src);
        free(u8);
        if (out_err) *out_err = plat_last_error();
        return false;
    }
    wr_u16(eocd + 20, (uint16_t)u8_len);

    wchar_t tmp[32768];
    swprintf(tmp, 32768, L"%ls.conq-cmt-%u.tmp", zip_path, (unsigned)plat_ticks_ms());
    PlatFile *dst = plat_file_open(tmp, PLAT_OPEN_WRITE | PLAT_CREATE_NEW | PLAT_NEW_HIDDEN);
    if (!dst) {
        plat_file_close(src);
        free(u8);
        if (out_err) *out_err = plat_last_error();
        return false;
    }

    bool ok = copy_range(src, 0, eocd_off, dst, NULL, NULL) &&
              write_all(dst, eocd, 22) &&
              (!u8_len || write_all(dst, u8, u8_len)) &&
              plat_file_flush(dst);
    uint32_t err = ok ? 0 : plat_last_error();
    plat_file_close(dst);
    plat_file_close(src);
    free(u8);

    if (!ok) {
        plat_delete_file(tmp);
        if (out_err) *out_err = err ? err : PLAT_ERR_WRITE_FAULT;
        return false;
    }
    plat_set_attrs(tmp, PLAT_ATTR_NORMAL);
    tries = 0;
    bool moved;
    do moved = plat_move(tmp, zip_path, PLAT_MOVE_REPLACE | PLAT_MOVE_WRITE_THROUGH);
    while (!moved && held_for_a_moment(&tries));
    if (!moved) {
        err = plat_last_error();
        plat_delete_file(tmp);
        if (out_err) *out_err = err;
        return false;
    }
    return true;
}

/* ---- Safe ZIP repair (Central Directory reconstruction) ---------------------------------------------- */

typedef struct ZipCDEntry {
    uint16_t version_needed, flags, method, mod_time, mod_date;
    uint32_t crc;
    uint64_t comp_size, uncomp_size, local_off;
    uint16_t name_len, extra_len;
    uint8_t *name;              /* the name, then the extra fields that stay */
} ZipCDEntry;

/* The error of a write or a read that failed. A short one leaves no error code. */
static uint32_t io_error(void) {
    uint32_t e = plat_last_error();
    return e ? e : PLAT_ERR_WRITE_FAULT;
}

static uint64_t rd_u64(const uint8_t *p) { return (uint64_t)rd_u32(p) | ((uint64_t)rd_u32(p + 4) << 32); }
static void wr_u64(uint8_t *p, uint64_t v) { wr_u32(p, (uint32_t)v); wr_u32(p + 4, (uint32_t)(v >> 32)); }
static uint32_t clamp32(uint64_t v) { return v >= 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)v; }

/* The first local header, central directory or end record from `from` on; fsz when there is none. */
static uint64_t next_record(PlatFile *f, uint64_t from, uint64_t fsz, bool (*cancelled)(void *user), void *user) {
    uint8_t b[65536];
    while (from + 4 <= fsz) {
        if (cancelled && cancelled(user)) return fsz;
        uint32_t want = fsz - from > sizeof b ? (uint32_t)sizeof b : (uint32_t)(fsz - from), got = 0;
        if (!plat_file_seek(f, (int64_t)from, PLAT_SEEK_SET, NULL) || !plat_file_read(f, b, want, &got) || got < 4) return fsz;
        for (uint32_t i = 0; i + 4 <= got; i++)
            if (b[i] == 0x50 && b[i + 1] == 0x4B && ((b[i + 2] == 3 && b[i + 3] == 4) || (b[i + 2] == 1 && b[i + 3] == 2) ||
                                                     (b[i + 2] == 5 && b[i + 3] == 6))) return from + i;
        from += got - 3;
    }
    return fsz;
}

/* Keeps the extra fields that an entry needs or that stay true: AES, the UTF-8 name and the NTFS times. Reads the
 * sizes of ZIP64. Returns the new length; the fields that stay are at the start of x. */
static uint16_t keep_extra(uint8_t *x, uint16_t n, uint64_t *usz, uint64_t *csz, bool *zip64, bool *aes) {
    uint32_t in = 0, out = 0;
    while (in + 4 <= n) {
        uint16_t id = rd_u16(x + in), len = rd_u16(x + in + 2);
        if (in + 4 + len > n) break;
        if (id == 0x0001) {
            uint32_t at = in + 4, end = at + len;
            *zip64 = true;
            if (*usz == 0xFFFFFFFFu && at + 8 <= end) { *usz = rd_u64(x + at); at += 8; }
            if (*csz == 0xFFFFFFFFu && at + 8 <= end) *csz = rd_u64(x + at);
        } else if (id == 0x9901 || id == 0x7075 || id == 0x000A) {
            if (id == 0x9901) *aes = true;
            memmove(x + out, x + in, 4u + len);
            out += 4u + len;
        }
        in += 4u + len;
    }
    return (uint16_t)out;
}

ArcRepairResult arc_zip_repair(const wchar_t *src_zip, const wchar_t *dst_zip,
                               void (*progress)(void *user, uint64_t done, uint64_t total),
                               bool (*cancelled)(void *user), void *user) {
    ArcRepairResult res = { 0 };
    PlatFile *src = plat_file_open(src_zip, PLAT_OPEN_READ | PLAT_SHARE_READ);
    if (!src) { res.error = plat_last_error(); return res; }
    uint64_t fsz = 0;
    if (!plat_file_size(src, &fsz) || fsz < 30) {
        plat_file_close(src);
        res.error = PLAT_ERR_BAD_FORMAT;
        return res;
    }

    /* A new file next to the output, so a repair that fails leaves a file with that name as it was. */
    wchar_t tmp[32768];
    swprintf(tmp, 32768, L"%ls.conq-fix-%u.tmp", dst_zip, (unsigned)plat_ticks_ms());
    PlatFile *dst = plat_file_open(tmp, PLAT_OPEN_WRITE | PLAT_CREATE_NEW | PLAT_NEW_HIDDEN);
    if (!dst) {
        res.error = plat_last_error();
        plat_file_close(src);
        return res;
    }

    ZipCDEntry *cd = NULL;
    uint32_t cd_n = 0, cd_cap = 0;
    uint64_t pos = 0, out_pos = 0;
    uint64_t last_prog = 0;

    while (pos + 30 <= fsz) {
        if (cancelled && cancelled(user)) { res.error = PLAT_ERR_OPERATION_ABORTED; break; }
        uint64_t now = plat_ticks_ms();
        if (progress && now - last_prog >= 100) { last_prog = now; progress(user, pos, fsz); }

        uint8_t lh[30];
        uint32_t got = 0;
        if (!plat_file_seek(src, (int64_t)pos, PLAT_SEEK_SET, NULL) ||
            !plat_file_read(src, lh, 30, &got) || got != 30) break;

        if (lh[0] != 0x50 || lh[1] != 0x4B || lh[2] != 0x03 || lh[3] != 0x04) {
            /* The central directory is the end. In other bytes, look for the next record. */
            if (lh[0] == 0x50 && lh[1] == 0x4B && lh[2] == 0x01 && lh[3] == 0x02) break;
            if (lh[0] == 0x50 && lh[1] == 0x4B && lh[2] == 0x05 && lh[3] == 0x06) break;
            pos = next_record(src, pos + 1, fsz, cancelled, user);
            continue;
        }

        uint16_t ver = rd_u16(lh + 4);
        uint16_t flags = rd_u16(lh + 6);
        uint16_t method = rd_u16(lh + 8);
        uint16_t mtime = rd_u16(lh + 10);
        uint16_t mdate = rd_u16(lh + 12);
        uint32_t crc = rd_u32(lh + 14);
        uint64_t csz = rd_u32(lh + 18);
        uint64_t usz = rd_u32(lh + 22);
        uint16_t nlen = rd_u16(lh + 26);
        uint16_t elen = rd_u16(lh + 28);

        if (nlen == 0 || pos + 30 + nlen + elen > fsz) { res.skipped++; pos += 4; continue; }

        uint8_t *name = malloc((size_t)nlen + elen);
        if (!name) { res.error = PLAT_ERR_NOT_ENOUGH_MEMORY; break; }
        if (!plat_file_read(src, name, (uint32_t)nlen + elen, &got) || got != (uint32_t)nlen + elen) {
            free(name);
            res.skipped++;
            break;
        }
        bool zip64 = false, aes = false;
        uint64_t data_off = pos + 30 + nlen + elen;
        elen = keep_extra(name + nlen, elen, &usz, &csz, &zip64, &aes);
        uint64_t data_len = csz;

        /* If data descriptor flag (bit 3) is set and csz == 0, scan for next PK signature */
        if ((flags & 0x0008u) && csz == 0) {
            uint64_t scan = data_off;
            uint8_t sb[65536];
            bool found_end = false;
            while (scan < fsz && !found_end) {
                if (cancelled && cancelled(user)) break;
                uint32_t want = (fsz - scan) > sizeof sb ? (uint32_t)sizeof sb : (uint32_t)(fsz - scan);
                if (!plat_file_seek(src, (int64_t)scan, PLAT_SEEK_SET, NULL) ||
                    !plat_file_read(src, sb, want, &got) || got < 4) break;
                for (uint32_t i = 0; i + 4 <= got; i++) {
                    if (sb[i] == 0x50 && sb[i + 1] == 0x4B) {
                        uint32_t dd = zip64 ? 24 : 16;
                        if ((sb[i + 2] == 0x07 && sb[i + 3] == 0x08 && i + dd <= got)) {
                            uint64_t n = zip64 ? rd_u64(sb + i + 8) : rd_u32(sb + i + 8);
                            if (data_off + n == scan + i) {
                                crc = rd_u32(sb + i + 4);
                                usz = zip64 ? rd_u64(sb + i + 16) : rd_u32(sb + i + 12);
                                data_len = n;
                                found_end = true;
                                break;
                            }
                        }
                        if ((sb[i + 2] == 0x03 && sb[i + 3] == 0x04) ||
                            (sb[i + 2] == 0x01 && sb[i + 3] == 0x02) ||
                            (sb[i + 2] == 0x05 && sb[i + 3] == 0x06)) {
                            data_len = (scan + i) - data_off;
                            /* A descriptor can be there without its signature. Its size tells if it is one. */
                            uint32_t bare = zip64 ? 20 : 12;
                            uint8_t d[20];
                            uint32_t dn = 0;
                            if (data_len >= bare && plat_file_seek(src, (int64_t)(scan + i - bare), PLAT_SEEK_SET, NULL) &&
                                plat_file_read(src, d, bare, &dn) && dn == bare &&
                                (zip64 ? rd_u64(d + 4) : rd_u32(d + 4)) == data_len - bare) {
                                crc = rd_u32(d);
                                usz = zip64 ? rd_u64(d + 12) : rd_u32(d + 8);
                                data_len -= bare;
                            }
                            found_end = true;
                            break;
                        }
                    }
                }
                if (got < sizeof sb) break;
                scan += got - 24;
            }
            if (!found_end) { free(name); res.skipped++; pos += 4; continue; }
            csz = data_len;
        }

        if (data_len > fsz - data_off) {
            /* Truncated final entry: skip it cleanly */
            free(name);
            res.skipped++;
            break;
        }

        /* Write a local header with the sizes, and the data. The password check of ZipCrypto uses the time when bit 3 is
         * set, and else the CRC. So such an entry keeps bit 3 and its descriptor. */
        bool descriptor = (flags & 0x0009u) == 0x0009u && !aes;
        if (!descriptor) flags &= 0xFFF7u;
        bool big = usz >= 0xFFFFFFFFu || csz >= 0xFFFFFFFFu;
        if (big && ver < 45) ver = 45;
        uint8_t out_lh[30], x64[20], dd[24];
        memcpy(out_lh, lh, 30);
        wr_u16(out_lh + 4, ver);
        wr_u16(out_lh + 6, flags);
        wr_u32(out_lh + 14, crc);
        wr_u32(out_lh + 18, big ? 0xFFFFFFFFu : (uint32_t)csz);
        wr_u32(out_lh + 22, big ? 0xFFFFFFFFu : (uint32_t)usz);
        wr_u16(out_lh + 28, (uint16_t)(elen + (big ? 20 : 0)));
        wr_u16(x64, 1);
        wr_u16(x64 + 2, 16);
        wr_u64(x64 + 4, usz);
        wr_u64(x64 + 12, csz);
        wr_u32(dd, 0x08074B50u);
        wr_u32(dd + 4, crc);
        if (big) { wr_u64(dd + 8, csz); wr_u64(dd + 16, usz); }
        else { wr_u32(dd + 8, (uint32_t)csz); wr_u32(dd + 12, (uint32_t)usz); }

        uint64_t entry_off = out_pos;
        if (!write_all(dst, out_lh, 30) || !write_all(dst, name, (uint32_t)nlen + elen) || (big && !write_all(dst, x64, 20)) ||
            !copy_range(src, data_off, data_len, dst, cancelled, user) || (descriptor && !write_all(dst, dd, big ? 24 : 16))) {
            free(name);
            res.error = cancelled && cancelled(user) ? PLAT_ERR_OPERATION_ABORTED : io_error();
            break;
        }
        out_pos += 30u + nlen + elen + (big ? 20u : 0u) + data_len + (descriptor ? big ? 24u : 16u : 0u);

        if (cd_n == cd_cap) {
            uint32_t ncap = cd_cap ? cd_cap * 2 : 64;
            ZipCDEntry *nc = realloc(cd, ncap * sizeof *nc);
            if (!nc) { free(name); res.error = PLAT_ERR_NOT_ENOUGH_MEMORY; break; }
            cd = nc;
            cd_cap = ncap;
        }
        ZipCDEntry *ce = &cd[cd_n++];
        ce->version_needed = ver;
        ce->flags = flags;
        ce->method = method;
        ce->mod_time = mtime;
        ce->mod_date = mdate;
        ce->crc = crc;
        ce->comp_size = csz;
        ce->uncomp_size = usz;
        ce->local_off = entry_off;
        ce->name_len = nlen;
        ce->extra_len = elen;
        ce->name = name;
        res.recovered++;

        pos = data_off + data_len;
        /* Skip optional data descriptor if original had bit 3 */
        if (pos + 4 <= fsz) {
            uint8_t sig[4];
            if (plat_file_seek(src, (int64_t)pos, PLAT_SEEK_SET, NULL) &&
                plat_file_read(src, sig, 4, &got) && got == 4 &&
                sig[0] == 0x50 && sig[1] == 0x4B && sig[2] == 0x07 && sig[3] == 0x08) {
                pos += zip64 ? 24 : 16;
            }
        }
    }
    if (!res.error && cancelled && cancelled(user)) res.error = PLAT_ERR_OPERATION_ABORTED;

    if (!res.error && res.recovered > 0) {
        uint64_t cd_off = out_pos;
        uint64_t cd_size = 0;
        for (uint32_t i = 0; i < cd_n; i++) {
            ZipCDEntry *ce = &cd[i];
            uint8_t x[28];   /* ZIP64: only the values that do not fit below */
            uint16_t xn = 4;
            if (ce->uncomp_size >= 0xFFFFFFFFu) { wr_u64(x + xn, ce->uncomp_size); xn += 8; }
            if (ce->comp_size >= 0xFFFFFFFFu) { wr_u64(x + xn, ce->comp_size); xn += 8; }
            if (ce->local_off >= 0xFFFFFFFFu) { wr_u64(x + xn, ce->local_off); xn += 8; }
            wr_u16(x, 1);
            wr_u16(x + 2, (uint16_t)(xn - 4));
            if (xn == 4) xn = 0;
            uint8_t ch[46] = { 0 };
            ch[0] = 0x50; ch[1] = 0x4B; ch[2] = 0x01; ch[3] = 0x02;
            wr_u16(ch + 4, xn ? 45 : 20);
            wr_u16(ch + 6, xn && ce->version_needed < 45 ? 45 : ce->version_needed);
            wr_u16(ch + 8, ce->flags);
            wr_u16(ch + 10, ce->method);
            wr_u16(ch + 12, ce->mod_time);
            wr_u16(ch + 14, ce->mod_date);
            wr_u32(ch + 16, ce->crc);
            wr_u32(ch + 20, clamp32(ce->comp_size));
            wr_u32(ch + 24, clamp32(ce->uncomp_size));
            wr_u16(ch + 28, ce->name_len);
            wr_u16(ch + 30, (uint16_t)(ce->extra_len + xn));
            wr_u32(ch + 42, clamp32(ce->local_off));
            if (!write_all(dst, ch, 46) || !write_all(dst, ce->name, (uint32_t)ce->name_len + ce->extra_len) || !write_all(dst, x, xn)) {
                res.error = io_error();
                break;
            }
            cd_size += 46u + ce->name_len + ce->extra_len + xn;
        }
        if (!res.error) {
            uint8_t z[76] = { 0 };   /* the end record of ZIP64 and its locator */
            uint32_t zn = 0;
            if (cd_n >= 0xFFFFu || cd_size >= 0xFFFFFFFFu || cd_off >= 0xFFFFFFFFu) {
                zn = 76;
                wr_u32(z, 0x06064B50u);
                wr_u64(z + 4, 44);
                wr_u16(z + 12, 45);
                wr_u16(z + 14, 45);
                wr_u64(z + 24, cd_n);
                wr_u64(z + 32, cd_n);
                wr_u64(z + 40, cd_size);
                wr_u64(z + 48, cd_off);
                wr_u32(z + 56, 0x07064B50u);
                wr_u64(z + 64, cd_off + cd_size);
                wr_u32(z + 72, 1);
            }
            uint8_t eocd[22] = { 0 };
            eocd[0] = 0x50; eocd[1] = 0x4B; eocd[2] = 0x05; eocd[3] = 0x06;
            wr_u16(eocd + 8, (uint16_t)(cd_n > 0xFFFFu ? 0xFFFFu : cd_n));
            wr_u16(eocd + 10, (uint16_t)(cd_n > 0xFFFFu ? 0xFFFFu : cd_n));
            wr_u32(eocd + 12, clamp32(cd_size));
            wr_u32(eocd + 16, clamp32(cd_off));
            if (!write_all(dst, z, zn) || !write_all(dst, eocd, 22) || !plat_file_flush(dst))
                res.error = io_error();
            out_pos += cd_size + zn + 22;
        }
    }

    for (uint32_t i = 0; i < cd_n; i++) free(cd[i].name);
    free(cd);
    plat_file_close(dst);
    if (!res.error && res.recovered == 0) res.error = PLAT_ERR_FILE_CORRUPT;
    if (!res.error) {   /* the source is still open, so it can't be the output */
        plat_set_attrs(tmp, PLAT_ATTR_NORMAL);
        int tries = 0;
        bool moved;
        do moved = plat_move(tmp, dst_zip, PLAT_MOVE_REPLACE | PLAT_MOVE_WRITE_THROUGH);
        while (!moved && held_for_a_moment(&tries));
        if (!moved) res.error = io_error();
    }
    plat_file_close(src);
    if (res.error) {
        plat_delete_file(tmp);
    } else {
        res.ok = true;
        res.bytes_out = out_pos;
    }
    if (progress) progress(user, fsz, fsz);
    return res;
}

/* ---- Split & Combine --------------------------------------------------------------------------------- */

/* The number of parts, 1 for an empty file. */
static uint64_t part_count(uint64_t total, uint64_t part_size) { return total ? (total - 1) / part_size + 1 : 1; }

bool arc_split_taken(const wchar_t *out_prefix, uint64_t total, uint64_t part_size) {
    if (part_size < 1024) return false;
    uint64_t n = part_count(total, part_size) + 1;   /* a part after the last one would join the others in Combine */
    for (uint32_t k = 1; k <= n && k < 10000; k++) {
        wchar_t path[32768];
        PlatStat st;
        swprintf(path, 32768, L"%ls.%03u", out_prefix, k);
        if (plat_stat(path, &st)) return true;
    }
    return false;
}

ArcSplitResult arc_file_split(const wchar_t *src, const wchar_t *out_prefix, uint64_t part_size, bool replace,
                              void (*progress)(void *user, uint64_t done, uint64_t total),
                              bool (*cancelled)(void *user), void *user) {
    ArcSplitResult r = { 0 };
    if (!src || !out_prefix || part_size < 1024) { r.error = PLAT_ERR_INVALID_PARAMETER; return r; }
    PlatFile *in = plat_file_open(src, PLAT_OPEN_READ | PLAT_SHARE_READ | PLAT_OPEN_SEQUENTIAL);
    if (!in) { r.error = plat_last_error(); return r; }
    uint64_t total = 0;
    if (!plat_file_size(in, &total)) { r.error = plat_last_error(); plat_file_close(in); return r; }
    if (part_count(total, part_size) > 9999) r.error = PLAT_ERR_INVALID_PARAMETER;   /* Combine reads up to .9999 */
    else if (!replace && arc_split_taken(out_prefix, total, part_size)) r.error = PLAT_ERR_ALREADY_EXISTS;
    if (r.error) { plat_file_close(in); return r; }

    uint8_t buf[65536];
    uint64_t done = 0, last_prog = 0;
    uint32_t crc = 0;
    while (done < total || (total == 0 && r.parts == 0)) {
        if (cancelled && cancelled(user)) { r.cancelled = true; break; }
        wchar_t path[32768];
        swprintf(path, 32768, L"%ls.%03u", out_prefix, r.parts + 1);
        if (!plat_path_cmp(path, src)) { r.error = PLAT_ERR_ALREADY_EXISTS; break; }   /* the source is never a part */
        PlatFile *out = plat_file_open(path, PLAT_OPEN_WRITE | PLAT_CREATE_ALWAYS);
        if (!out) { r.error = plat_last_error(); break; }
        r.parts++;   /* only a part that this split made is deleted after an error */
        uint64_t part_written = 0;
        while (part_written < part_size && done < total) {
            if (cancelled && cancelled(user)) { r.cancelled = true; break; }
            uint64_t rem = part_size - part_written;
            if (rem > total - done) rem = total - done;
            uint32_t want = rem > sizeof buf ? (uint32_t)sizeof buf : (uint32_t)rem, got = 0;
            if (!plat_file_read(in, buf, want, &got) || !got) { r.error = io_error(); break; }
            crc = arc_crc32_update(crc, buf, got);
            if (!write_all(out, buf, got)) { r.error = io_error(); break; }
            part_written += got;
            done += got;
            uint64_t now = plat_ticks_ms();
            if (progress && now - last_prog >= 100) { last_prog = now; progress(user, done, total); }
        }
        bool flushed = plat_file_flush(out);
        plat_file_close(out);
        if (!flushed && !r.error && !r.cancelled) r.error = plat_last_error();
        if (r.error || r.cancelled) break;
        if (total == 0) break;
    }
    plat_file_close(in);
    if (r.error || r.cancelled) {
        for (uint32_t i = 1; i <= r.parts; i++) {
            wchar_t path[32768];
            swprintf(path, 32768, L"%ls.%03u", out_prefix, i);
            plat_delete_file(path);
        }
        r.parts = 0;
    } else {
        for (uint32_t k = r.parts + 1; replace && k < 10000; k++) {   /* the last parts of an older, longer split */
            wchar_t path[32768];
            swprintf(path, 32768, L"%ls.%03u", out_prefix, k);
            if (!plat_path_cmp(path, src) || !plat_delete_file(path)) break;
        }
        r.ok = true;
        r.bytes = done;
        r.crc32 = crc;
    }
    if (progress) progress(user, done, total);
    return r;
}

ArcSplitResult arc_file_combine(const wchar_t *first_part, const wchar_t *out_path, bool replace,
                                void (*progress)(void *user, uint64_t done, uint64_t total),
                                bool (*cancelled)(void *user), void *user) {
    ArcSplitResult r = { 0 };
    if (!first_part || !out_path || !arc_is_split_first(first_part)) {
        r.error = PLAT_ERR_INVALID_PARAMETER;
        return r;
    }
    size_t len = wcslen(first_part);
    /* Calculate total size across consecutive .001, .002, ... parts */
    uint64_t total = 0;
    uint32_t count = 0;
    for (uint32_t k = 1; k < 10000; k++) {
        wchar_t path[32768];
        swprintf(path, 32768, L"%.*ls.%03u", (int)(len - 4), first_part, k);
        PlatStat st;
        if (!plat_stat(path, &st) || (st.attrs & PLAT_ATTR_DIRECTORY)) break;
        total += st.size;
        count++;
    }
    if (!count) { r.error = PLAT_ERR_FILE_NOT_FOUND; return r; }
    /* A later part after the first gap: a part is missing. r.parts tells the last part before the gap. */
    for (uint32_t k = count + 2; k < count + 66 && k < 10000; k++) {
        wchar_t path[32768];
        swprintf(path, 32768, L"%.*ls.%03u", (int)(len - 4), first_part, k);
        PlatStat st;
        if (plat_stat(path, &st) && !(st.attrs & PLAT_ATTR_DIRECTORY)) {
            r.error = PLAT_ERR_FILE_NOT_FOUND;
            r.parts = count;
            return r;
        }
    }
    PlatStat old;
    if (!replace && plat_stat(out_path, &old)) { r.error = PLAT_ERR_ALREADY_EXISTS; return r; }

    wchar_t tmp[32768];
    swprintf(tmp, 32768, L"%ls.conq-join-%u.tmp", out_path, (unsigned)plat_ticks_ms());
    PlatFile *out = plat_file_open(tmp, PLAT_OPEN_WRITE | PLAT_CREATE_NEW | PLAT_NEW_HIDDEN);
    if (!out) { r.error = plat_last_error(); return r; }

    uint8_t buf[65536];
    uint64_t done = 0, last_prog = 0;
    uint32_t crc = 0;
    for (uint32_t k = 1; k <= count && !r.error && !r.cancelled; k++) {
        wchar_t path[32768];
        swprintf(path, 32768, L"%.*ls.%03u", (int)(len - 4), first_part, k);
        PlatFile *in = plat_file_open(path, PLAT_OPEN_READ | PLAT_SHARE_READ | PLAT_OPEN_SEQUENTIAL);
        if (!in) { r.error = plat_last_error(); break; }
        for (;;) {
            if (cancelled && cancelled(user)) { r.cancelled = true; break; }
            uint32_t got = 0;
            if (!plat_file_read(in, buf, sizeof buf, &got)) { r.error = plat_last_error(); break; }
            if (!got) break;
            crc = arc_crc32_update(crc, buf, got);
            if (!write_all(out, buf, got)) { r.error = io_error(); break; }
            done += got;
            uint64_t now = plat_ticks_ms();
            if (progress && now - last_prog >= 100) { last_prog = now; progress(user, done, total); }
        }
        plat_file_close(in);
    }
    bool flushed = plat_file_flush(out);
    plat_file_close(out);
    if (!flushed && !r.error && !r.cancelled) r.error = plat_last_error();
    if (r.error || r.cancelled) {
        plat_delete_file(tmp);
    } else {
        plat_set_attrs(tmp, PLAT_ATTR_NORMAL);
        if (!plat_move(tmp, out_path, (replace ? PLAT_MOVE_REPLACE : 0) | PLAT_MOVE_WRITE_THROUGH)) {
            r.error = plat_last_error();
            if (r.error == PLAT_ERR_FILE_EXISTS) r.error = PLAT_ERR_ALREADY_EXISTS;
            plat_delete_file(tmp);
        } else {
            r.ok = true;
            r.parts = count;
            r.bytes = done;
            r.crc32 = crc;
        }
    }
    if (progress) progress(user, done, total);
    return r;
}

/* ---- Session-only in-memory password keyring --------------------------------------------------------- */

static wchar_t *g_vault[ARC_VAULT_MAX];
static int g_vault_n;

static void wipe_str(wchar_t *s) {
    if (!s) return;
    plat_secure_zero(s, wcslen(s) * sizeof(wchar_t));
    free(s);
}

void arc_vault_add(const wchar_t *pw) {
    if (!pw || !pw[0]) return;
    for (int i = 0; i < g_vault_n; i++) {
        if (!wcscmp(g_vault[i], pw)) return;   /* already remembered */
    }
    if (g_vault_n >= ARC_VAULT_MAX) {
        wipe_str(g_vault[0]);
        memmove(g_vault, g_vault + 1, (size_t)(ARC_VAULT_MAX - 1) * sizeof(wchar_t *));
        g_vault_n--;
    }
    size_t n = wcslen(pw) + 1;
    wchar_t *c = malloc(n * sizeof(wchar_t));
    if (!c) return;
    memcpy(c, pw, n * sizeof(wchar_t));
    g_vault[g_vault_n++] = c;
}

void arc_vault_remove(int index) {
    if (index < 0 || index >= g_vault_n) return;
    wipe_str(g_vault[index]);
    for (int i = index; i + 1 < g_vault_n; i++) g_vault[i] = g_vault[i + 1];
    g_vault[--g_vault_n] = NULL;
}

void arc_vault_clear(void) {
    for (int i = 0; i < g_vault_n; i++) { wipe_str(g_vault[i]); g_vault[i] = NULL; }
    g_vault_n = 0;
}

int arc_vault_count(void) { return g_vault_n; }

bool arc_vault_get(int index, wchar_t *buf, int cap) {
    if (index < 0 || index >= g_vault_n || !buf || cap <= 0) return false;
    wcsncpy_s(buf, (size_t)cap, g_vault[index], _TRUNCATE);
    return true;
}

bool arc_vault_label(int index, char *out, int cap) {
    if (index < 0 || index >= g_vault_n || !out || cap <= 0) return false;
    size_t len = wcslen(g_vault[index]);
    snprintf(out, (size_t)cap, "\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2 (%u %s)",
             (unsigned)len, len == 1 ? "character" : "characters");
    return true;
}
