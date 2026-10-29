/*
 * Certificate validation for the TLS client: X.509 (DER) parsing, chain building up to a trust store,
 * validity dates, host names (subjectAltName with wildcards), RSA PKCS#1 v1.5 / RSA-PSS and ECDSA (P-256,
 * P-384) signatures with SHA-256/384/512. Integer math only. No revocation checking, no name constraints.
 */
#ifndef X509_H
#define X509_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

typedef struct X509_KEY {
    int            type;                        /* 0 none, 1 RSA, 2 EC P-256, 3 EC P-384 */
    const uint8_t *n, *e;                       /* RSA modulus / exponent (big-endian, no leading zero) */
    size_t         nlen, elen;
    const uint8_t *pt;                          /* EC: 0x04 || X || Y */
    size_t         ptlen;
} X509_KEY;

/* TLS SignatureScheme values we understand (RFC 8446 section 4.2.3). */
enum {
    SIG_RSA_PKCS1_SHA256 = 0x0401, SIG_RSA_PKCS1_SHA384 = 0x0501, SIG_RSA_PKCS1_SHA512 = 0x0601,
    SIG_ECDSA_P256_SHA256 = 0x0403, SIG_ECDSA_P384_SHA384 = 0x0503,
    SIG_RSA_PSS_SHA256 = 0x0804, SIG_RSA_PSS_SHA384 = 0x0805, SIG_RSA_PSS_SHA512 = 0x0806,
};

/* The trust store: a sequence of [uint32 little-endian length][DER certificate]. The data must stay valid. */
bool x509_set_roots(const uint8_t *bundle, size_t len);
int  x509_root_count(void);
bool x509_root_selfsigned_ok(int index);        /* does root #index verify against its own key? (self test) */

/*
 * Validates the Certificate handshake message body (3-byte list length, then 3-byte length + DER per
 * certificate, leaf first): chain up to a trusted root, validity at 'now' (YYYYMMDDhhmmss), and that the leaf
 * matches 'host'. On success the leaf's key (pointing into 'body') is returned. On failure 'err' says why.
 */
bool x509_verify_chain(const uint8_t *body, size_t len, const char *host, uint64_t now,
                       X509_KEY *leaf, char *err, size_t errcap);

/* Verifies sig over msg with a TLS signature scheme (the leaf key's type must match). */
bool x509_verify_signature(const X509_KEY *key, unsigned scheme, const uint8_t *msg, size_t mlen,
                           const uint8_t *sig, size_t slen);

/* For tests */
void x509_hash(int bits, const void *data, size_t len, uint8_t *out);     /* bits = 256, 384 or 512 */

#endif
