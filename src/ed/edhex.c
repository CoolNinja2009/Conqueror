/* edhex.c: the block reader of the hex view (edhex.h). */
#include "edhex.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct HexBlock {
    uint64_t index;                    /* block number; UINT64_MAX: empty */
    uint32_t len;                      /* bytes in the block (fewer at the end of the file) */
    uint64_t used;                     /* the last use, for the choice of the block to drop */
    uint8_t *data;
} HexBlock;

struct EdHex {
    PlatChar *path;
    uint64_t size;
    uint64_t clock;
    HexBlock blocks[ED_HEX_BLOCKS];
};

EdHex *edhex_open(const PlatChar *path) {
    PlatFileInfo info;
    if (!plat_path_info(path, false, &info)) return NULL;
    EdHex *h = calloc(1, sizeof *h);
    size_t n = wcslen(path) + 1;
    if (h) h->path = malloc(n * sizeof(PlatChar));
    if (!h || !h->path) { free(h); plat_set_last_error(PLAT_ERR_NOT_ENOUGH_MEMORY); return NULL; }
    memcpy(h->path, path, n * sizeof(PlatChar));
    h->size = info.size;
    for (int i = 0; i < ED_HEX_BLOCKS; i++) h->blocks[i].index = UINT64_MAX;
    return h;
}

void edhex_close(EdHex *h) {
    if (!h) return;
    for (int i = 0; i < ED_HEX_BLOCKS; i++) free(h->blocks[i].data);
    free(h->path);
    free(h);
}

uint64_t edhex_size(const EdHex *h) { return h ? h->size : 0; }

bool edhex_refresh(EdHex *h) {
    for (int i = 0; i < ED_HEX_BLOCKS; i++) h->blocks[i].index = UINT64_MAX;
    PlatFileInfo info;
    if (!plat_path_info(h->path, false, &info)) return false;
    h->size = info.size;
    return true;
}

/* The block with this number, read when it is not in the cache. NULL when the read failed. */
static HexBlock *block(EdHex *h, uint64_t index) {
    HexBlock *slot = NULL;
    for (int i = 0; i < ED_HEX_BLOCKS; i++) {
        HexBlock *b = &h->blocks[i];
        if (b->index == index) { b->used = ++h->clock; return b; }
    }
    for (int i = 0; i < ED_HEX_BLOCKS; i++) {   /* an empty block, else the block with the oldest use */
        HexBlock *b = &h->blocks[i];
        if (b->index == UINT64_MAX) { slot = b; break; }
        if (!slot || b->used < slot->used) slot = b;
    }
    if (!slot->data && !(slot->data = malloc(ED_HEX_BLOCK))) return NULL;
    slot->index = UINT64_MAX;
    PlatFile *f = plat_file_open(h->path, PLAT_OPEN_READ | PLAT_SHARE_ALL);
    if (!f) return NULL;
    uint32_t got = 0, total = 0;
    bool ok = plat_file_seek(f, (int64_t)(index * ED_HEX_BLOCK), PLAT_SEEK_SET, NULL);
    while (ok && total < ED_HEX_BLOCK) {
        ok = plat_file_read(f, slot->data + total, ED_HEX_BLOCK - total, &got);
        if (!ok || got == 0) break;
        total += got;
    }
    plat_file_close(f);
    if (!ok) return NULL;
    slot->index = index;
    slot->len = total;
    slot->used = ++h->clock;
    return slot;
}

int edhex_read(EdHex *h, uint64_t offset, uint8_t *out, int n) {
    int done = 0;
    while (done < n && offset < h->size) {
        HexBlock *b = block(h, offset / ED_HEX_BLOCK);
        if (!b) return -1;
        uint32_t at = (uint32_t)(offset % ED_HEX_BLOCK);
        if (at >= b->len) break;                  /* the file became shorter */
        uint32_t k = b->len - at;
        if (k > (uint32_t)(n - done)) k = (uint32_t)(n - done);
        if (offset + k > h->size) k = (uint32_t)(h->size - offset);
        memcpy(out + done, b->data + at, k);
        done += (int)k;
        offset += k;
    }
    return done;
}

int edhex_row(EdHex *h, uint64_t offset, char *out, int cap) {
    if (cap < ED_HEX_ROW_TEXT) return -1;
    uint8_t b[ED_HEX_ROW];
    int got = edhex_read(h, offset, b, ED_HEX_ROW);
    if (got < 0) return -1;
    static const char hex[] = "0123456789abcdef";
    int n = h->size > 0xFFFFFFFFull ? snprintf(out, (size_t)cap, "%012llx  ", (unsigned long long)offset)
                                    : snprintf(out, (size_t)cap, "%08llx  ", (unsigned long long)offset);
    for (int i = 0; i < ED_HEX_ROW; i++) {
        if (i < got) { out[n++] = hex[b[i] >> 4]; out[n++] = hex[b[i] & 15]; }
        else { out[n++] = ' '; out[n++] = ' '; }
        out[n++] = ' ';
        if (i == 7) out[n++] = ' ';
    }
    out[n++] = ' ';
    for (int i = 0; i < got; i++) out[n++] = b[i] >= 0x20 && b[i] < 0x7F ? (char)b[i] : '.';
    out[n] = 0;
    return n;
}
