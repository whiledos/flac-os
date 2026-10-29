/* A small TLS 1.2 client for the browser: ECDHE (X25519 / P-256) + AES-128-GCM, SHA-256 PRF, extended master
 * secret. The server is authenticated: its certificate chain must lead to a root in /etc/ssl/roots.bin, be valid
 * now and for the host name, and the key exchange must be signed with the certificate's key (x509.c). Pass
 * TLS_INSECURE to skip that (the connection is then encrypted but the peer is unauthenticated).
 * Entropy comes from the kernel (u_entropy). */
#ifndef TLS_H
#define TLS_H

#include "ustatic.h"

typedef struct TLS TLS;

#define TLS_INSECURE 1

/* Runs the handshake on a connected socket. Returns NULL on failure (see tls_error()). */
TLS        *tls_connect(int sock, const char *host);
TLS        *tls_connect_opt(int sock, const char *host, int flags);
bool        tls_verified(const TLS *t);                                     /* the server certificate was checked */
bool        tls_cert_failure(void);                                         /* the last failure was a certificate problem */
long        tls_send(TLS *t, const void *data, size_t len);                 /* bytes sent, or < 0 */
long        tls_recv(TLS *t, void *buf, size_t cap, uint32_t timeout_ms);   /* >0 bytes, 0 closed, ST_END timeout, < 0 error */
void        tls_close(TLS *t);                                              /* does not close the socket */
const char *tls_error(void);
void        tls_sha256(const void *data, size_t len, uint8_t out[32]);          /* also used for password hashes */

#endif
