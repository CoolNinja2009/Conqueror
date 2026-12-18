/* hash.c: MD5, SHA-1 and SHA-256 in steps on Windows (plat_hash.h), through BCrypt's algorithm handles. */
#include "win.h"
#include "../plat_hash.h"

#include <bcrypt.h>
#include <stdlib.h>

struct PlatHash { BCRYPT_HASH_HANDLE h; PlatHashAlg alg; };

int plat_hash_len(PlatHashAlg alg) { return alg == PLAT_HASH_MD5 ? 16 : alg == PLAT_HASH_SHA1 ? 20 : 32; }

PlatHash *plat_hash_new(PlatHashAlg alg) {
    BCRYPT_ALG_HANDLE a = alg == PLAT_HASH_MD5 ? BCRYPT_MD5_ALG_HANDLE
                        : alg == PLAT_HASH_SHA1 ? BCRYPT_SHA1_ALG_HANDLE : BCRYPT_SHA256_ALG_HANDLE;
    PlatHash *p = calloc(1, sizeof *p);
    if (!p) return NULL;
    p->alg = alg;
    if (!BCRYPT_SUCCESS(BCryptCreateHash(a, &p->h, NULL, 0, NULL, 0, 0))) { free(p); return NULL; }
    return p;
}

bool plat_hash_add(PlatHash *h, const void *data, size_t n) {
    if (!h) return false;
    const uint8_t *p = data;
    while (n) {   /* BCryptHashData takes a ULONG length */
        ULONG part = n > 0x40000000u ? 0x40000000u : (ULONG)n;
        if (!BCRYPT_SUCCESS(BCryptHashData(h->h, (PUCHAR)p, part, 0))) return false;
        p += part;
        n -= part;
    }
    return true;
}

int plat_hash_finish(PlatHash *h, uint8_t *out, int cap) {
    int len = h ? plat_hash_len(h->alg) : 0;
    if (!h || cap < len) return 0;
    return BCRYPT_SUCCESS(BCryptFinishHash(h->h, out, (ULONG)len, 0)) ? len : 0;
}

void plat_hash_free(PlatHash *h) {
    if (!h) return;
    BCryptDestroyHash(h->h);
    free(h);
}
