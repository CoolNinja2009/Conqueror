/* hash.c: MD5, SHA-1 and SHA-256 in steps on Windows (plat_hash.h), through BCrypt's algorithm handles, and ECDSA P-256. */
#include "win.h"
#include "../plat_hash.h"

#include <bcrypt.h>
#include <stdlib.h>
#include <string.h>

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

/* ---- ECDSA P-256 (plat_sig_*) ---- */

static bool sha256_of(const void *data, size_t n, uint8_t out[32]) {
    PlatHash *h = plat_hash_new(PLAT_HASH_SHA256);
    bool ok = h && plat_hash_add(h, data, n) && plat_hash_finish(h, out, 32) == 32;
    plat_hash_free(h);
    return ok;
}

/* A key from its parts: priv NULL gives a public key. */
static BCRYPT_KEY_HANDLE import_key(const uint8_t *priv, const uint8_t pub[64]) {
    uint8_t blob[sizeof(BCRYPT_ECCKEY_BLOB) + 96];
    BCRYPT_ECCKEY_BLOB *hd = (BCRYPT_ECCKEY_BLOB *)blob;
    hd->dwMagic = priv ? BCRYPT_ECDSA_PRIVATE_P256_MAGIC : BCRYPT_ECDSA_PUBLIC_P256_MAGIC;
    hd->cbKey = 32;
    memcpy(blob + sizeof *hd, pub, 64);
    if (priv) memcpy(blob + sizeof *hd + 64, priv, 32);
    BCRYPT_KEY_HANDLE k = NULL;
    if (!BCRYPT_SUCCESS(BCryptImportKeyPair(BCRYPT_ECDSA_P256_ALG_HANDLE, NULL,
                                            priv ? BCRYPT_ECCPRIVATE_BLOB : BCRYPT_ECCPUBLIC_BLOB, &k, blob,
                                            (ULONG)(sizeof *hd + (priv ? 96 : 64)), 0)))
        return NULL;
    return k;
}

bool plat_sig_verify_p256(const uint8_t pub[64], const void *data, size_t n, const uint8_t sig[64]) {
    uint8_t hash[32];
    if (!pub || !sig || !sha256_of(data, n, hash)) return false;
    BCRYPT_KEY_HANDLE k = import_key(NULL, pub);
    if (!k) return false;
    bool ok = BCRYPT_SUCCESS(BCryptVerifySignature(k, NULL, hash, 32, (PUCHAR)sig, 64, 0));
    BCryptDestroyKey(k);
    return ok;
}

bool plat_sig_new_key_p256(uint8_t priv[32], uint8_t pub[64]) {
    BCRYPT_KEY_HANDLE k = NULL;
    if (!BCRYPT_SUCCESS(BCryptGenerateKeyPair(BCRYPT_ECDSA_P256_ALG_HANDLE, &k, 256, 0))) return false;
    uint8_t blob[sizeof(BCRYPT_ECCKEY_BLOB) + 96];
    ULONG got = 0;
    bool ok = BCRYPT_SUCCESS(BCryptFinalizeKeyPair(k, 0)) &&
              BCRYPT_SUCCESS(BCryptExportKey(k, NULL, BCRYPT_ECCPRIVATE_BLOB, blob, sizeof blob, &got, 0)) &&
              got == sizeof blob;
    if (ok) {
        memcpy(pub, blob + sizeof(BCRYPT_ECCKEY_BLOB), 64);
        memcpy(priv, blob + sizeof(BCRYPT_ECCKEY_BLOB) + 64, 32);
    }
    BCryptDestroyKey(k);
    return ok;
}

bool plat_sig_sign_p256(const uint8_t priv[32], const uint8_t pub[64], const void *data, size_t n, uint8_t sig[64]) {
    uint8_t hash[32];
    if (!priv || !pub || !sig || !sha256_of(data, n, hash)) return false;
    BCRYPT_KEY_HANDLE k = import_key(priv, pub);
    if (!k) return false;
    ULONG got = 0;
    bool ok = BCRYPT_SUCCESS(BCryptSignHash(k, NULL, hash, 32, sig, 64, &got, 0)) && got == 64;
    BCryptDestroyKey(k);
    return ok;
}
