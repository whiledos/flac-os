/* A small TLS 1.2 client for the browser: ECDHE (X25519) + AES-128-GCM, SHA-256 PRF, extended master secret.
 * Server certificates are NOT verified (no trust store, no RSA/ECDSA code): the connection is encrypted but the
 * peer is unauthenticated. Entropy comes from the kernel (u_entropy). */
#ifndef TLS_H
#define TLS_H

#include "ustatic.h"

typedef struct TLS TLS;

/* Runs the handshake on a connected socket. Returns NULL on failure (see tls_error()). */
TLS        *tls_connect(int sock, const char *host);
long        tls_send(TLS *t, const void *data, size_t len);                 /* bytes sent, or < 0 */
long        tls_recv(TLS *t, void *buf, size_t cap, uint32_t timeout_ms);   /* >0 bytes, 0 closed, ST_END timeout, < 0 error */
void        tls_close(TLS *t);                                              /* does not close the socket */
const char *tls_error(void);
void        tls_sha256(const void *data, size_t len, uint8_t out[32]);          /* also used for password hashes */

#endif
