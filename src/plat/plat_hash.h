/* plat_hash.h: hashes of data in steps (see plat_base.h). Windows: BCrypt. */
#ifndef CONQUEROR_PLAT_HASH_H
#define CONQUEROR_PLAT_HASH_H

#include "plat_base.h"

typedef enum PlatHashAlg { PLAT_HASH_MD5, PLAT_HASH_SHA1, PLAT_HASH_SHA256, PLAT_HASH_COUNT } PlatHashAlg;

/* The length of the hash in bytes: 16, 20 or 32. */
int plat_hash_len(PlatHashAlg alg);

typedef struct PlatHash PlatHash;
/* NULL when the system can not make this hash. */
PlatHash *plat_hash_new(PlatHashAlg alg);
/* Adds n bytes. False on failure (the hash is then not usable). */
bool      plat_hash_add(PlatHash *h, const void *data, size_t n);
/* Writes the hash to out (cap: at least plat_hash_len). Returns the length, 0 on failure. Do not add data after it. */
int       plat_hash_finish(PlatHash *h, uint8_t *out, int cap);
void      plat_hash_free(PlatHash *h);

/* ECDSA on the curve P-256 with SHA-256 (plugin signatures, docs/plans/m14-workspaces.md, 3.2). A public key is 64
 * bytes: X then Y. A private key is 32 bytes (d). A signature is 64 bytes: r then s (IEEE P1363). The functions hash
 * the data with SHA-256 first. */
bool plat_sig_verify_p256(const uint8_t pub[64], const void *data, size_t n, const uint8_t sig[64]);
/* For tests and tools: a new key pair, and a signature with it. */
bool plat_sig_new_key_p256(uint8_t priv[32], uint8_t pub[64]);
bool plat_sig_sign_p256(const uint8_t priv[32], const uint8_t pub[64], const void *data, size_t n, uint8_t sig[64]);

#endif
