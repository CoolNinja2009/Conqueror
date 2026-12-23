/* sign.c: ECDSA on P-256 for plugin signatures (plat_hash.h), with mbedTLS. */
#include "posix.h"

#include <mbedtls/ecdsa.h>
#include <mbedtls/ecp.h>
#include <sys/random.h>

#include "../plat_hash.h"

static int random_bytes(void *user, unsigned char *out, size_t n) {
    (void)user;
    while (n) {
        ssize_t k = getrandom(out, n > 256 ? 256 : n, 0);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) return -1;
        out += k;
        n -= (size_t)k;
    }
    return 0;
}
static bool digest(const void *data, size_t n, uint8_t out[32]) {
    PlatHash *h = plat_hash_new(PLAT_HASH_SHA256);
    bool ok = h && plat_hash_add(h, data, n) && plat_hash_finish(h, out, 32) == 32;
    plat_hash_free(h);
    return ok;
}
static int read_point(mbedtls_ecp_group *g, mbedtls_ecp_point *q, const uint8_t pub[64]) {
    uint8_t b[65] = { 4 };
    memcpy(b + 1, pub, 64);
    int e = mbedtls_ecp_point_read_binary(g, q, b, 65);
    return e ? e : mbedtls_ecp_check_pubkey(g, q);
}

bool plat_sig_verify_p256(const uint8_t pub[64], const void *data, size_t n, const uint8_t sig[64]) {
    uint8_t h[32];
    mbedtls_ecp_group g;
    mbedtls_ecp_point q;
    mbedtls_mpi r, s;
    if (!digest(data, n, h)) return false;
    mbedtls_ecp_group_init(&g);
    mbedtls_ecp_point_init(&q);
    mbedtls_mpi_init(&r);
    mbedtls_mpi_init(&s);
    bool ok = !mbedtls_ecp_group_load(&g, MBEDTLS_ECP_DP_SECP256R1) && !read_point(&g, &q, pub) && !mbedtls_mpi_read_binary(&r, sig, 32) &&
              !mbedtls_mpi_read_binary(&s, sig + 32, 32) && !mbedtls_ecdsa_verify(&g, h, 32, &q, &r, &s);
    mbedtls_mpi_free(&r);
    mbedtls_mpi_free(&s);
    mbedtls_ecp_point_free(&q);
    mbedtls_ecp_group_free(&g);
    return ok;
}
bool plat_sig_new_key_p256(uint8_t priv[32], uint8_t pub[64]) {
    mbedtls_ecp_keypair k;
    uint8_t b[65];
    size_t n = 0;
    mbedtls_ecp_keypair_init(&k);
    bool ok = !mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, &k, random_bytes, NULL) && !mbedtls_mpi_write_binary(&k.MBEDTLS_PRIVATE(d), priv, 32) &&
              !mbedtls_ecp_point_write_binary(&k.MBEDTLS_PRIVATE(grp), &k.MBEDTLS_PRIVATE(Q), MBEDTLS_ECP_PF_UNCOMPRESSED, &n, b, 65) && n == 65;
    if (ok) memcpy(pub, b + 1, 64);
    mbedtls_ecp_keypair_free(&k);
    return ok;
}
bool plat_sig_sign_p256(const uint8_t priv[32], const uint8_t pub[64], const void *data, size_t n, uint8_t sig[64]) {
    uint8_t h[32];
    mbedtls_ecp_group g;
    mbedtls_mpi d, r, s;
    (void)pub;
    if (!digest(data, n, h)) return false;
    mbedtls_ecp_group_init(&g);
    mbedtls_mpi_init(&d);
    mbedtls_mpi_init(&r);
    mbedtls_mpi_init(&s);
    bool ok = !mbedtls_ecp_group_load(&g, MBEDTLS_ECP_DP_SECP256R1) && !mbedtls_mpi_read_binary(&d, priv, 32) &&
              !mbedtls_ecdsa_sign(&g, &r, &s, &d, h, 32, random_bytes, NULL) && !mbedtls_mpi_write_binary(&r, sig, 32) && !mbedtls_mpi_write_binary(&s, sig + 32, 32);
    mbedtls_mpi_free(&d);
    mbedtls_mpi_free(&r);
    mbedtls_mpi_free(&s);
    mbedtls_ecp_group_free(&g);
    return ok;
}
