#include "tls.h"
#include "x509.h"

#define TLS_MAX_RECORD 16384
#define RAW_CAP (5 + TLS_MAX_RECORD + 2048)
#define HS_CAP (96 * 1024)

static char Err[128];
static bool CertErr;                                /* the last failure was about the server's certificate */
const char *tls_error(void) { return Err; }
bool tls_cert_failure(void) { return CertErr; }
static void Fail(const char *msg) { strlcpy(Err, msg, sizeof(Err)); }

/* The trust store, read once from /etc/ssl/roots.bin (see tools/mkroots.py). */
static uint8_t *RootsData;
static bool RootsTried;

static void LoadRoots(void)
{
    if (RootsTried) return;
    RootsTried = true;
    ABI_STAT st;
    if (u_stat("/etc/ssl/roots.bin", &st) < 0 || st.size == 0 || st.size > (2u << 20)) return;
    int fd = u_open("/etc/ssl/roots.bin", OPEN_READ);
    if (fd < 0) return;
    uint8_t *buf = malloc((size_t)st.size);
    size_t got = 0;
    while (buf && got < st.size) {
        long n = u_read(fd, buf + got, (size_t)st.size - got);
        if (n <= 0) break;
        got += (size_t)n;
    }
    u_close(fd);
    if (buf && got == st.size && x509_set_roots(buf, got)) RootsData = buf;
    else free(buf);
}

/* ==== SHA-256 / HMAC / PRF ============================================================================ */

typedef struct { uint32_t h[8]; uint8_t buf[64]; uint64_t total; size_t n; } SHA256;

static const uint32_t K256[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be,
    0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa,
    0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85,
    0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
    0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f,
    0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

#define ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static void ShaBlock(SHA256 *s, const uint8_t *p)
{
    uint32_t w[64], a, b, c, d, e, f, g, h;
    for (int i = 0; i < 16; i++) w[i] = ((uint32_t)p[4 * i] << 24) | ((uint32_t)p[4 * i + 1] << 16) | ((uint32_t)p[4 * i + 2] << 8) | p[4 * i + 3];
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = ROR(w[i - 15], 7) ^ ROR(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = ROR(w[i - 2], 17) ^ ROR(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    a = s->h[0]; b = s->h[1]; c = s->h[2]; d = s->h[3]; e = s->h[4]; f = s->h[5]; g = s->h[6]; h = s->h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t t1 = h + (ROR(e, 6) ^ ROR(e, 11) ^ ROR(e, 25)) + ((e & f) ^ (~e & g)) + K256[i] + w[i];
        uint32_t t2 = (ROR(a, 2) ^ ROR(a, 13) ^ ROR(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        h = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    s->h[0] += a; s->h[1] += b; s->h[2] += c; s->h[3] += d; s->h[4] += e; s->h[5] += f; s->h[6] += g; s->h[7] += h;
}

static void ShaInit(SHA256 *s)
{
    static const uint32_t iv[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
    memcpy(s->h, iv, sizeof(iv));
    s->total = 0; s->n = 0;
}

static void ShaUpdate(SHA256 *s, const void *data, size_t len)
{
    const uint8_t *p = data;
    s->total += len;
    while (len) {
        size_t take = 64 - s->n < len ? 64 - s->n : len;
        memcpy(s->buf + s->n, p, take);
        s->n += take; p += take; len -= take;
        if (s->n == 64) { ShaBlock(s, s->buf); s->n = 0; }
    }
}

static void ShaFinal(SHA256 *s, uint8_t out[32])
{
    uint64_t bits = s->total * 8;
    uint8_t pad = 0x80;
    ShaUpdate(s, &pad, 1);
    pad = 0;
    while (s->n != 56) ShaUpdate(s, &pad, 1);
    uint8_t l[8];
    for (int i = 0; i < 8; i++) l[i] = (uint8_t)(bits >> (56 - 8 * i));
    ShaUpdate(s, l, 8);
    for (int i = 0; i < 8; i++) { out[4 * i] = (uint8_t)(s->h[i] >> 24); out[4 * i + 1] = (uint8_t)(s->h[i] >> 16); out[4 * i + 2] = (uint8_t)(s->h[i] >> 8); out[4 * i + 3] = (uint8_t)s->h[i]; }
}

static void Sha256(const void *data, size_t len, uint8_t out[32])
{
    SHA256 s;
    ShaInit(&s);
    ShaUpdate(&s, data, len);
    ShaFinal(&s, out);
}

static void Hmac(const uint8_t *key, size_t klen, const uint8_t *a, size_t alen, const uint8_t *b, size_t blen, uint8_t out[32])
{
    uint8_t k[64], pad[64], inner[32];
    memset(k, 0, sizeof(k));
    if (klen > 64) Sha256(key, klen, k); else memcpy(k, key, klen);
    SHA256 s;
    for (int i = 0; i < 64; i++) pad[i] = k[i] ^ 0x36;
    ShaInit(&s); ShaUpdate(&s, pad, 64); ShaUpdate(&s, a, alen); if (blen) ShaUpdate(&s, b, blen); ShaFinal(&s, inner);
    for (int i = 0; i < 64; i++) pad[i] = k[i] ^ 0x5c;
    ShaInit(&s); ShaUpdate(&s, pad, 64); ShaUpdate(&s, inner, 32); ShaFinal(&s, out);
}

/* TLS 1.2 PRF: P_SHA256(secret, label || seed) */
static void Prf(const uint8_t *secret, size_t slen, const char *label, const uint8_t *seed, size_t seedlen, uint8_t *out, size_t olen)
{
    uint8_t ls[13 + 64 + 64];
    size_t ll = strlen(label);
    memcpy(ls, label, ll);
    memcpy(ls + ll, seed, seedlen);
    size_t n = ll + seedlen;
    uint8_t a[32], t[32];
    Hmac(secret, slen, ls, n, 0, 0, a);
    for (size_t o = 0; o < olen; o += 32) {
        Hmac(secret, slen, a, 32, ls, n, t);
        size_t take = olen - o < 32 ? olen - o : 32;
        memcpy(out + o, t, take);
        Hmac(secret, slen, a, 32, 0, 0, a);
    }
}

void tls_sha256(const void *data, size_t len, uint8_t out[32]) { Sha256(data, len, out); }

/* ==== AES-128 + GCM ================================================================================== */

static uint8_t Sbox[256];
static bool SboxReady;

static void SboxInit(void)
{
    uint8_t p = 1, q = 1;
    do {
        p = (uint8_t)(p ^ (p << 1) ^ ((p & 0x80) ? 0x1B : 0));
        q ^= (uint8_t)(q << 1); q ^= (uint8_t)(q << 2); q ^= (uint8_t)(q << 4);
        if (q & 0x80) q ^= 0x09;
        uint8_t x = (uint8_t)(q ^ ((q << 1) | (q >> 7)) ^ ((q << 2) | (q >> 6)) ^ ((q << 3) | (q >> 5)) ^ ((q << 4) | (q >> 4)));
        Sbox[p] = (uint8_t)(x ^ 0x63);
    } while (p != 1);
    Sbox[0] = 0x63;
    SboxReady = true;
}

typedef struct { uint8_t rk[176]; } AES;

static void AesKey(AES *a, const uint8_t key[16])
{
    if (!SboxReady) SboxInit();
    memcpy(a->rk, key, 16);
    uint8_t rcon = 1;
    for (int i = 16; i < 176; i += 4) {
        uint8_t t[4];
        memcpy(t, a->rk + i - 4, 4);
        if (i % 16 == 0) {
            uint8_t u = t[0];
            t[0] = (uint8_t)(Sbox[t[1]] ^ rcon); t[1] = Sbox[t[2]]; t[2] = Sbox[t[3]]; t[3] = Sbox[u];
            rcon = (uint8_t)((rcon << 1) ^ ((rcon & 0x80) ? 0x1B : 0));
        }
        for (int k = 0; k < 4; k++) a->rk[i + k] = (uint8_t)(a->rk[i - 16 + k] ^ t[k]);
    }
}

static uint8_t XTime(uint8_t x) { return (uint8_t)((x << 1) ^ ((x & 0x80) ? 0x1B : 0)); }

static void AesEnc(const AES *a, const uint8_t in[16], uint8_t out[16])
{
    uint8_t s[16];
    for (int i = 0; i < 16; i++) s[i] = (uint8_t)(in[i] ^ a->rk[i]);
    for (int round = 1; round <= 10; round++) {
        uint8_t t[16];
        for (int i = 0; i < 16; i++) t[i] = Sbox[s[i]];
        /* ShiftRows (column-major state: byte index = 4*col + row) */
        uint8_t r[16];
        for (int c = 0; c < 4; c++) for (int row = 0; row < 4; row++) r[4 * c + row] = t[4 * ((c + row) & 3) + row];
        if (round < 10) {
            for (int c = 0; c < 4; c++) {
                uint8_t *p = r + 4 * c, b0 = p[0], b1 = p[1], b2 = p[2], b3 = p[3], all = (uint8_t)(b0 ^ b1 ^ b2 ^ b3);
                p[0] = (uint8_t)(b0 ^ all ^ XTime((uint8_t)(b0 ^ b1)));
                p[1] = (uint8_t)(b1 ^ all ^ XTime((uint8_t)(b1 ^ b2)));
                p[2] = (uint8_t)(b2 ^ all ^ XTime((uint8_t)(b2 ^ b3)));
                p[3] = (uint8_t)(b3 ^ all ^ XTime((uint8_t)(b3 ^ b0)));
            }
        }
        for (int i = 0; i < 16; i++) s[i] = (uint8_t)(r[i] ^ a->rk[16 * round + i]);
    }
    memcpy(out, s, 16);
}

/* GHASH multiplication: x = x * h in GF(2^128) */
static void GMul(uint8_t x[16], const uint8_t h[16])
{
    uint8_t z[16], v[16];
    memset(z, 0, 16);
    memcpy(v, h, 16);
    for (int i = 0; i < 128; i++) {
        if ((x[i >> 3] >> (7 - (i & 7))) & 1) for (int k = 0; k < 16; k++) z[k] ^= v[k];
        uint8_t lsb = v[15] & 1;
        for (int k = 15; k > 0; k--) v[k] = (uint8_t)((v[k] >> 1) | (v[k - 1] << 7));
        v[0] >>= 1;
        if (lsb) v[0] ^= 0xE1;
    }
    memcpy(x, z, 16);
}

static void GhashBlocks(uint8_t y[16], const uint8_t h[16], const uint8_t *data, size_t len)
{
    for (size_t o = 0; o < len; o += 16) {
        uint8_t blk[16];
        size_t n = len - o < 16 ? len - o : 16;
        memset(blk, 0, 16);
        memcpy(blk, data + o, n);
        for (int k = 0; k < 16; k++) y[k] ^= blk[k];
        GMul(y, h);
    }
}

static void CtrCrypt(const AES *a, const uint8_t j0[16], const uint8_t *in, uint8_t *out, size_t len)
{
    uint8_t ctr[16], ks[16];
    memcpy(ctr, j0, 16);
    for (size_t o = 0; o < len; o += 16) {
        for (int k = 15; k >= 12; k--) if (++ctr[k]) break;               /* inc32 */
        AesEnc(a, ctr, ks);
        size_t n = len - o < 16 ? len - o : 16;
        for (size_t k = 0; k < n; k++) out[o + k] = (uint8_t)(in[o + k] ^ ks[k]);
    }
}

static void GcmTag(const AES *a, const uint8_t h[16], const uint8_t j0[16], const uint8_t *aad, size_t alen, const uint8_t *ct, size_t clen, uint8_t tag[16])
{
    uint8_t y[16], lens[16], ej[16];
    memset(y, 0, 16);
    GhashBlocks(y, h, aad, alen);
    GhashBlocks(y, h, ct, clen);
    uint64_t ab = (uint64_t)alen * 8, cb = (uint64_t)clen * 8;
    for (int i = 0; i < 8; i++) { lens[i] = (uint8_t)(ab >> (56 - 8 * i)); lens[8 + i] = (uint8_t)(cb >> (56 - 8 * i)); }
    GhashBlocks(y, h, lens, 16);
    AesEnc(a, j0, ej);
    for (int k = 0; k < 16; k++) tag[k] = (uint8_t)(y[k] ^ ej[k]);
}

/* ==== X25519 (TweetNaCl field arithmetic, 16 limbs of 16 bits) ========================================== */

typedef int64_t gf[16];

static void Car(gf o)
{
    for (int i = 0; i < 16; i++) {
        o[i] += (1LL << 16);
        int64_t c = o[i] >> 16;
        o[(i + 1) * (i < 15)] += c - 1 + 37 * (c - 1) * (i == 15);
        o[i] -= c << 16;
    }
}

static void Sel(gf p, gf q, int64_t b)
{
    int64_t c = ~(b - 1);
    for (int i = 0; i < 16; i++) { int64_t t = c & (p[i] ^ q[i]); p[i] ^= t; q[i] ^= t; }
}

static void Pack(uint8_t *o, const gf n)
{
    gf m, t;
    for (int i = 0; i < 16; i++) t[i] = n[i];
    Car(t); Car(t); Car(t);
    for (int j = 0; j < 2; j++) {
        m[0] = t[0] - 0xffed;
        for (int i = 1; i < 15; i++) { m[i] = t[i] - 0xffff - ((m[i - 1] >> 16) & 1); m[i - 1] &= 0xffff; }
        m[15] = t[15] - 0x7fff - ((m[14] >> 16) & 1);
        int64_t b = (m[15] >> 16) & 1;
        m[14] &= 0xffff;
        Sel(t, m, 1 - b);
    }
    for (int i = 0; i < 16; i++) { o[2 * i] = (uint8_t)(t[i] & 0xff); o[2 * i + 1] = (uint8_t)(t[i] >> 8); }
}

static void Unpack(gf o, const uint8_t *n)
{
    for (int i = 0; i < 16; i++) o[i] = n[2 * i] + ((int64_t)n[2 * i + 1] << 8);
    o[15] &= 0x7fff;
}

static void FA(gf o, const gf a, const gf b) { for (int i = 0; i < 16; i++) o[i] = a[i] + b[i]; }
static void FZ(gf o, const gf a, const gf b) { for (int i = 0; i < 16; i++) o[i] = a[i] - b[i]; }

static void FM(gf o, const gf a, const gf b)
{
    int64_t t[31];
    for (int i = 0; i < 31; i++) t[i] = 0;
    for (int i = 0; i < 16; i++) for (int j = 0; j < 16; j++) t[i + j] += a[i] * b[j];
    for (int i = 0; i < 15; i++) t[i] += 38 * t[i + 16];
    for (int i = 0; i < 16; i++) o[i] = t[i];
    Car(o); Car(o);
}

static void FS(gf o, const gf a) { FM(o, a, a); }

static void Inv(gf o, const gf in)
{
    gf c;
    for (int a = 0; a < 16; a++) c[a] = in[a];
    for (int a = 253; a >= 0; a--) {
        FS(c, c);
        if (a != 2 && a != 4) FM(c, c, in);
    }
    for (int a = 0; a < 16; a++) o[a] = c[a];
}

static void X25519(uint8_t q[32], const uint8_t n[32], const uint8_t p[32])
{
    static const gf k121665 = { 0xDB41, 1 };
    uint8_t z[32];
    int64_t x[80];
    gf a, b, c, d, e, f;
    for (int i = 0; i < 31; i++) z[i] = n[i];
    z[31] = (uint8_t)((n[31] & 127) | 64);
    z[0] &= 248;
    Unpack(x, p);
    for (int i = 0; i < 16; i++) { b[i] = x[i]; d[i] = a[i] = c[i] = 0; }
    a[0] = d[0] = 1;
    for (int i = 254; i >= 0; --i) {
        int64_t r = (z[i >> 3] >> (i & 7)) & 1;
        Sel(a, b, r); Sel(c, d, r);
        FA(e, a, c); FZ(a, a, c); FA(c, b, d); FZ(b, b, d);
        FS(d, e); FS(f, a); FM(a, c, a); FM(c, b, e);
        FA(e, a, c); FZ(a, a, c); FS(b, a); FZ(c, d, f);
        FM(a, c, k121665); FA(a, a, d); FM(c, c, a); FM(a, d, f);
        FM(d, b, x); FS(b, e);
        Sel(a, b, r); Sel(c, d, r);
    }
    for (int i = 0; i < 16; i++) { x[i + 16] = a[i]; x[i + 32] = c[i]; x[i + 48] = b[i]; x[i + 64] = d[i]; }
    Inv(x + 32, x + 32);
    FM(x + 16, x + 16, x + 32);
    Pack(q, x + 16);
}

/* ==== NIST P-256 ECDH (Montgomery arithmetic on 8 x 32-bit limbs, Jacobian points) ======================== */

typedef uint32_t fe[8];

static const fe PP = { 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0, 0, 0, 1, 0xFFFFFFFF };
static const uint32_t GX_BE[8] = { 0x6B17D1F2, 0xE12C4247, 0xF8BCE6E5, 0x63A440F2, 0x77037D81, 0x2DEB33A0, 0xF4A13945, 0xD898C296 };
static const uint32_t GY_BE[8] = { 0x4FE342E2, 0xFE1A7F9B, 0x8EE7EB4A, 0x7C0F9E16, 0x2BCE3357, 0x6B315ECE, 0xCBB64068, 0x37BF51F5 };
static fe MontOne, MontR2;
static bool P256Ready;

static int FeCmp(const uint32_t *a, const uint32_t *b)
{
    for (int i = 7; i >= 0; i--) if (a[i] != b[i]) return a[i] > b[i] ? 1 : -1;
    return 0;
}

static uint32_t FeSubRaw(uint32_t *r, const uint32_t *a, const uint32_t *b)
{
    uint64_t borrow = 0;
    for (int i = 0; i < 8; i++) {
        uint64_t d = (uint64_t)a[i] - b[i] - borrow;
        r[i] = (uint32_t)d;
        borrow = (d >> 32) & 1;
    }
    return (uint32_t)borrow;
}

static void FeAdd(fe r, const fe a, const fe b)
{
    uint64_t c = 0;
    uint32_t t[8];
    for (int i = 0; i < 8; i++) { uint64_t s = (uint64_t)a[i] + b[i] + c; t[i] = (uint32_t)s; c = s >> 32; }
    if (c || FeCmp(t, PP) >= 0) FeSubRaw(r, t, PP); else memcpy(r, t, sizeof(t));
}

static void FeSub(fe r, const fe a, const fe b)
{
    uint32_t t[8];
    if (FeSubRaw(t, a, b)) {
        uint64_t c = 0;
        for (int i = 0; i < 8; i++) { uint64_t s = (uint64_t)t[i] + PP[i] + c; t[i] = (uint32_t)s; c = s >> 32; }
    }
    memcpy(r, t, sizeof(t));
}

static void FeMul(fe r, const fe a, const fe b)
{
    uint32_t t[10];
    memset(t, 0, sizeof(t));
    for (int i = 0; i < 8; i++) {
        uint64_t c = 0, s;
        for (int j = 0; j < 8; j++) { s = (uint64_t)t[j] + (uint64_t)a[j] * b[i] + c; t[j] = (uint32_t)s; c = s >> 32; }
        s = (uint64_t)t[8] + c; t[8] = (uint32_t)s; t[9] = (uint32_t)(s >> 32);
        uint32_t m = t[0];                                         /* -p^-1 mod 2^32 == 1 for P-256 */
        c = ((uint64_t)t[0] + (uint64_t)m * PP[0]) >> 32;
        for (int j = 1; j < 8; j++) { s = (uint64_t)t[j] + (uint64_t)m * PP[j] + c; t[j - 1] = (uint32_t)s; c = s >> 32; }
        s = (uint64_t)t[8] + c; t[7] = (uint32_t)s; c = s >> 32;
        t[8] = t[9] + (uint32_t)c;
    }
    if (t[8] || FeCmp(t, PP) >= 0) FeSubRaw(r, t, PP); else memcpy(r, t, 32);
}

static void FeSqr(fe r, const fe a) { FeMul(r, a, a); }

static bool FeIsZero(const fe a) { uint32_t v = 0; for (int i = 0; i < 8; i++) v |= a[i]; return v == 0; }

static void P256Init(void)
{
    fe r;
    memset(r, 0, sizeof(r)); r[0] = 1;
    for (int i = 0; i < 256; i++) FeAdd(r, r, r);                  /* 2^256 mod p */
    memcpy(MontOne, r, sizeof(fe));
    for (int i = 0; i < 256; i++) FeAdd(r, r, r);                  /* 2^512 mod p */
    memcpy(MontR2, r, sizeof(fe));
    P256Ready = true;
}

static void FeFromBytes(fe r, const uint8_t b[32])
{
    uint32_t raw[8];
    for (int i = 0; i < 8; i++) raw[7 - i] = ((uint32_t)b[4 * i] << 24) | ((uint32_t)b[4 * i + 1] << 16) | ((uint32_t)b[4 * i + 2] << 8) | b[4 * i + 3];
    FeMul(r, raw, MontR2);
}

static void FeToBytes(uint8_t b[32], const fe a)
{
    static const fe one = { 1 };
    uint32_t raw[8];
    FeMul(raw, a, one);
    for (int i = 0; i < 8; i++) { uint32_t w = raw[7 - i]; b[4 * i] = (uint8_t)(w >> 24); b[4 * i + 1] = (uint8_t)(w >> 16); b[4 * i + 2] = (uint8_t)(w >> 8); b[4 * i + 3] = (uint8_t)w; }
}

typedef struct { fe x, y, z; bool inf; } JP;

static void PDouble(JP *r, const JP *p)
{
    if (p->inf || FeIsZero(p->y)) { r->inf = true; return; }
    fe delta, gamma, beta, alpha, t1, t2, x3, y3, z3;
    FeSqr(delta, p->z); FeSqr(gamma, p->y); FeMul(beta, p->x, gamma);
    FeSub(t1, p->x, delta); FeAdd(t2, p->x, delta); FeMul(alpha, t1, t2);
    FeAdd(t1, alpha, alpha); FeAdd(alpha, t1, alpha);              /* 3*(X-d)(X+d) */
    FeSqr(x3, alpha);
    FeAdd(t1, beta, beta); FeAdd(t1, t1, t1); FeAdd(t2, t1, t1);   /* t1 = 4*beta, t2 = 8*beta */
    FeSub(x3, x3, t2);
    FeAdd(z3, p->y, p->z); FeSqr(z3, z3); FeSub(z3, z3, gamma); FeSub(z3, z3, delta);
    FeSub(t2, t1, x3); FeMul(y3, alpha, t2);
    FeSqr(t2, gamma); FeAdd(t2, t2, t2); FeAdd(t2, t2, t2); FeAdd(t2, t2, t2);   /* 8*gamma^2 */
    FeSub(y3, y3, t2);
    memcpy(r->x, x3, sizeof(fe)); memcpy(r->y, y3, sizeof(fe)); memcpy(r->z, z3, sizeof(fe)); r->inf = false;
}

/* r = p + (qx, qy) where q is affine (z = 1 in Montgomery form) */
static void PAddAffine(JP *r, const JP *p, const fe qx, const fe qy)
{
    if (p->inf) { memcpy(r->x, qx, sizeof(fe)); memcpy(r->y, qy, sizeof(fe)); memcpy(r->z, MontOne, sizeof(fe)); r->inf = false; return; }
    fe z1z1, u2, s2, h, hh, i, j, rr, v, t, x3, y3, z3;
    FeSqr(z1z1, p->z); FeMul(u2, qx, z1z1); FeMul(t, p->z, z1z1); FeMul(s2, qy, t);
    FeSub(h, u2, p->x);
    FeSub(rr, s2, p->y); FeAdd(rr, rr, rr);
    if (FeIsZero(h)) {
        if (FeIsZero(rr)) { PDouble(r, p); return; }
        r->inf = true; return;
    }
    FeSqr(hh, h); FeAdd(i, hh, hh); FeAdd(i, i, i);
    FeMul(j, h, i); FeMul(v, p->x, i);
    FeSqr(x3, rr); FeSub(x3, x3, j); FeSub(x3, x3, v); FeSub(x3, x3, v);
    FeSub(t, v, x3); FeMul(y3, rr, t);
    FeMul(t, p->y, j); FeAdd(t, t, t); FeSub(y3, y3, t);
    FeAdd(z3, p->z, h); FeSqr(z3, z3); FeSub(z3, z3, z1z1); FeSub(z3, z3, hh);
    memcpy(r->x, x3, sizeof(fe)); memcpy(r->y, y3, sizeof(fe)); memcpy(r->z, z3, sizeof(fe)); r->inf = false;
}

/* out = k * (px, py): all coordinates are big-endian 32-byte strings; returns false for the point at infinity. */
static bool P256Mul(uint8_t ox[32], uint8_t oy[32], const uint8_t k[32], const uint8_t px[32], const uint8_t py[32])
{
    if (!P256Ready) P256Init();
    fe qx, qy;
    FeFromBytes(qx, px); FeFromBytes(qy, py);
    JP r;
    r.inf = true;
    memset(r.x, 0, sizeof(fe)); memset(r.y, 0, sizeof(fe)); memset(r.z, 0, sizeof(fe));
    for (int bit = 255; bit >= 0; bit--) {
        PDouble(&r, &r);
        if ((k[31 - (bit >> 3)] >> (bit & 7)) & 1) PAddAffine(&r, &r, qx, qy);
    }
    if (r.inf) return false;
    fe zi, z2, z3, x, y, e;
    memcpy(zi, MontOne, sizeof(fe));                               /* zi = z^(p-2) */
    memcpy(e, PP, sizeof(fe)); e[0] -= 2;
    for (int bit = 255; bit >= 0; bit--) {
        FeSqr(zi, zi);
        if ((e[bit >> 5] >> (bit & 31)) & 1) FeMul(zi, zi, r.z);
    }
    FeSqr(z2, zi); FeMul(z3, z2, zi);
    FeMul(x, r.x, z2); FeMul(y, r.y, z3);
    FeToBytes(ox, x); FeToBytes(oy, y);
    return true;
}

static void P256Generator(uint8_t gx[32], uint8_t gy[32])
{
    for (int i = 0; i < 8; i++) {
        gx[4 * i] = (uint8_t)(GX_BE[i] >> 24); gx[4 * i + 1] = (uint8_t)(GX_BE[i] >> 16); gx[4 * i + 2] = (uint8_t)(GX_BE[i] >> 8); gx[4 * i + 3] = (uint8_t)GX_BE[i];
        gy[4 * i] = (uint8_t)(GY_BE[i] >> 24); gy[4 * i + 1] = (uint8_t)(GY_BE[i] >> 16); gy[4 * i + 2] = (uint8_t)(GY_BE[i] >> 8); gy[4 * i + 3] = (uint8_t)GY_BE[i];
    }
}

/* ==== the TLS connection =============================================================================== */

struct TLS {
    int      sock;
    bool     enc_tx, enc_rx;
    AES      aes_tx, aes_rx;
    uint8_t  h_tx[16], h_rx[16], iv_tx[4], iv_rx[4];
    uint64_t seq_tx, seq_rx;
    uint8_t *raw; size_t rawn;                  /* bytes received from the socket, not yet consumed */
    uint8_t *pt; size_t ptn, ptoff;             /* decrypted application data */
    bool     closed;
    bool     verified;                          /* the server certificate chain and key exchange signature checked out */
    uint8_t *hs; size_t hsn;                    /* handshake transcript */
};

bool tls_verified(const TLS *t) { return t && t->verified; }

static void Put16(uint8_t *p, unsigned v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }

/* Reads from the socket until 'need' bytes are buffered. 1 = ok, 0 = timeout, -1 = closed/error. */
static int FillRaw(TLS *t, size_t need, uint32_t timeout_ms)
{
    uint64_t end = u_ticks() + timeout_ms;
    while (t->rawn < need) {
        int64_t left = (int64_t)(end - u_ticks());
        if (left < 0) left = 0;
        long n = u_recv(t->sock, t->raw + t->rawn, RAW_CAP - t->rawn, (uint32_t)left);
        if (n > 0) { t->rawn += (size_t)n; continue; }
        if (n == 0) return -1;
        if (n == ST_END) return 0;
        return -1;
    }
    return 1;
}

static void RawConsume(TLS *t, size_t n)
{
    memmove(t->raw, t->raw + n, t->rawn - n);
    t->rawn -= n;
}

static void MakeNonce(const uint8_t iv[4], uint64_t seq, uint8_t nonce[12])
{
    memcpy(nonce, iv, 4);
    for (int i = 0; i < 8; i++) nonce[4 + i] = (uint8_t)(seq >> (56 - 8 * i));
}

static void AadFor(uint64_t seq, uint8_t type, size_t plen, uint8_t aad[13])
{
    for (int i = 0; i < 8; i++) aad[i] = (uint8_t)(seq >> (56 - 8 * i));
    aad[8] = type; aad[9] = 3; aad[10] = 3; Put16(aad + 11, (unsigned)plen);
}

static bool SendRecord(TLS *t, uint8_t type, const uint8_t *data, size_t len)
{
    uint8_t *rec = malloc(5 + 8 + len + 16);
    if (!rec) { Fail("out of memory"); return false; }
    rec[0] = type; rec[1] = 3; rec[2] = 3;
    size_t total;
    if (!t->enc_tx) {
        Put16(rec + 3, (unsigned)len);
        memcpy(rec + 5, data, len);
        total = 5 + len;
    } else {
        uint8_t nonce[12], aad[13], j0[16];
        MakeNonce(t->iv_tx, t->seq_tx, nonce);
        AadFor(t->seq_tx, type, len, aad);
        memcpy(rec + 5, nonce + 4, 8);                                 /* explicit nonce */
        memcpy(j0, nonce, 12); j0[12] = j0[13] = j0[14] = 0; j0[15] = 1;
        CtrCrypt(&t->aes_tx, j0, data, rec + 13, len);
        GcmTag(&t->aes_tx, t->h_tx, j0, aad, 13, rec + 13, len, rec + 13 + len);
        Put16(rec + 3, (unsigned)(8 + len + 16));
        total = 5 + 8 + len + 16;
        t->seq_tx++;
    }
    size_t sent = 0;
    while (sent < total) {
        long n = u_send(t->sock, rec + sent, total - sent);
        if (n <= 0) { free(rec); Fail("send failed"); return false; }
        sent += (size_t)n;
    }
    free(rec);
    return true;
}

/* Reads one record into out (cap TLS_MAX_RECORD + 256). Returns 1 ok, 0 timeout, -1 error/closed. */
static int ReadRecord(TLS *t, uint8_t *type, uint8_t *out, size_t *outlen, uint32_t timeout_ms)
{
    int r = FillRaw(t, 5, timeout_ms);
    if (r <= 0) return r;
    size_t len = ((size_t)t->raw[3] << 8) | t->raw[4];
    if (len > TLS_MAX_RECORD + 2048) { Fail("record too large"); return -1; }
    r = FillRaw(t, 5 + len, timeout_ms);
    if (r <= 0) return r;
    *type = t->raw[0];
    const uint8_t *body = t->raw + 5;
    if (!t->enc_rx) {
        memcpy(out, body, len);
        *outlen = len;
    } else {
        if (len < 8 + 16) { Fail("short encrypted record"); return -1; }
        size_t plen = len - 8 - 16;
        uint8_t nonce[12], aad[13], j0[16], tag[16];
        memcpy(nonce, t->iv_rx, 4);
        memcpy(nonce + 4, body, 8);
        AadFor(t->seq_rx, *type, plen, aad);
        memcpy(j0, nonce, 12); j0[12] = j0[13] = j0[14] = 0; j0[15] = 1;
        GcmTag(&t->aes_rx, t->h_rx, j0, aad, 13, body + 8, plen, tag);
        uint8_t diff = 0;
        for (int i = 0; i < 16; i++) diff |= (uint8_t)(tag[i] ^ body[8 + plen + i]);
        if (diff) { Fail("bad record MAC"); return -1; }
        CtrCrypt(&t->aes_rx, j0, body + 8, out, plen);
        *outlen = plen;
        t->seq_rx++;
    }
    RawConsume(t, 5 + len);
    return 1;
}

static void HsAdd(TLS *t, const uint8_t *msg, size_t len)
{
    if (t->hsn + len <= HS_CAP) { memcpy(t->hs + t->hsn, msg, len); t->hsn += len; }
}

static bool SendHandshake(TLS *t, const uint8_t *msg, size_t len)
{
    HsAdd(t, msg, len);
    return SendRecord(t, 22, msg, len);
}

/* Next handshake message (type, 3-byte length, body) into msg. Messages may span records or share one. */
static uint8_t *HsBuf; static size_t HsBufN;
static bool NextHandshake(TLS *t, uint8_t *msg, size_t cap, size_t *mlen, uint32_t timeout_ms)
{
    for (;;) {
        if (HsBufN >= 4) {
            size_t body = ((size_t)HsBuf[1] << 16) | ((size_t)HsBuf[2] << 8) | HsBuf[3];
            if (4 + body > cap) { Fail("handshake message too large"); return false; }
            if (HsBufN >= 4 + body) {
                memcpy(msg, HsBuf, 4 + body);
                *mlen = 4 + body;
                memmove(HsBuf, HsBuf + 4 + body, HsBufN - 4 - body);
                HsBufN -= 4 + body;
                return true;
            }
        }
        uint8_t type;
        uint8_t rec[TLS_MAX_RECORD + 256];
        size_t rl;
        int r = ReadRecord(t, &type, rec, &rl, timeout_ms);
        if (r == 0) { Fail("handshake timed out"); return false; }
        if (r < 0) { if (!Err[0]) Fail("connection closed during handshake"); return false; }
        if (type == 21) { RtlFormat(Err, sizeof(Err), "server alert %d", rl >= 2 ? rec[1] : -1); return false; }
        if (type == 20) {                                    /* ChangeCipherSpec: the next record is encrypted (we only expect it before Finished) */
            *mlen = 0;
            return true;
        }
        if (type != 22) { Fail("unexpected record during handshake"); return false; }
        if (HsBufN + rl > TLS_MAX_RECORD * 2) { Fail("handshake buffer overflow"); return false; }
        memcpy(HsBuf + HsBufN, rec, rl);
        HsBufN += rl;
    }
}

static void Wipe(TLS *t) { (void)t; }

TLS *tls_connect_opt(int sock, const char *host, int flags)
{
    Err[0] = 0;
    CertErr = false;
    TLS *t = calloc(1, sizeof(TLS));
    if (!t) { Fail("out of memory"); return 0; }
    t->sock = sock;
    t->raw = malloc(RAW_CAP);
    t->pt = malloc(TLS_MAX_RECORD + 256);
    t->hs = malloc(HS_CAP);
    HsBuf = malloc(TLS_MAX_RECORD * 2 + 16);
    HsBufN = 0;
    uint8_t *msg = malloc(HS_CAP);
    if (!t->raw || !t->pt || !t->hs || !HsBuf || !msg) { Fail("out of memory"); goto bad; }

    uint8_t cr[32], sr[32], priv[32], pub[32];
    uint8_t base[32] = { 9 };
    u_entropy(cr, 32);
    u_entropy(priv, 32);

    /* ---- ClientHello ---- */
    {
        uint8_t ch[600];
        size_t o = 0, hl = strlen(host);
        if (hl > 200) { Fail("host name too long"); goto bad; }
        ch[o++] = 1; o += 3;                                        /* length patched below */
        ch[o++] = 3; ch[o++] = 3;
        memcpy(ch + o, cr, 32); o += 32;
        ch[o++] = 0;                                                /* no session id */
        Put16(ch + o, 4); o += 2;
        ch[o++] = 0xC0; ch[o++] = 0x2F;                             /* ECDHE_RSA_WITH_AES_128_GCM_SHA256 */
        ch[o++] = 0xC0; ch[o++] = 0x2B;                             /* ECDHE_ECDSA_WITH_AES_128_GCM_SHA256 */
        ch[o++] = 1; ch[o++] = 0;                                   /* no compression */
        size_t ext_len_at = o; o += 2;
        Put16(ch + o, 0); Put16(ch + o + 2, (unsigned)(hl + 5)); Put16(ch + o + 4, (unsigned)(hl + 3)); ch[o + 6] = 0; Put16(ch + o + 7, (unsigned)hl);
        memcpy(ch + o + 9, host, hl); o += 9 + hl;                  /* server_name */
        static const uint8_t fixed[] = {
            0x00, 0x0a, 0x00, 0x06, 0x00, 0x04, 0x00, 0x1d, 0x00, 0x17,            /* supported_groups: x25519, secp256r1 */
            0x00, 0x0b, 0x00, 0x02, 0x01, 0x00,                                     /* ec_point_formats: uncompressed */
            0x00, 0x0d, 0x00, 0x12, 0x00, 0x10, 0x04, 0x03, 0x05, 0x03, 0x08, 0x04, 0x08, 0x05, 0x08, 0x06, 0x04, 0x01, 0x05, 0x01, 0x06, 0x01, /* signature_algorithms */
            0x00, 0x17, 0x00, 0x00,                                                 /* extended_master_secret */
            0xff, 0x01, 0x00, 0x01, 0x00,                                           /* renegotiation_info */
        };
        memcpy(ch + o, fixed, sizeof(fixed)); o += sizeof(fixed);
        Put16(ch + ext_len_at, (unsigned)(o - ext_len_at - 2));
        ch[1] = 0; Put16(ch + 2, (unsigned)(o - 4));
        if (!SendHandshake(t, ch, o)) goto bad;
    }

    /* ---- ServerHello ... ServerHelloDone ---- */
    bool ems = false;
    uint8_t server_pub[65];
    int curve = 0;                                                  /* 0x1d x25519, 0x17 secp256r1 */
    uint8_t *certs = 0;                                             /* the Certificate message body */
    size_t certs_len = 0;
    unsigned ske_scheme = 0;                                        /* signature over the key exchange parameters */
    uint8_t ske_params[80], ske_sig[600];
    size_t ske_params_len = 0, ske_sig_len = 0;
    for (;;) {
        size_t ml;
        if (!NextHandshake(t, msg, HS_CAP, &ml, 15000)) goto bad;
        if (ml == 0) { Fail("unexpected ChangeCipherSpec"); goto bad; }
        HsAdd(t, msg, ml);
        uint8_t type = msg[0];
        const uint8_t *b = msg + 4;
        size_t bl = ml - 4;
        if (type == 2) {                                            /* ServerHello */
            if (bl < 38 || b[0] != 3 || b[1] != 3) { Fail("server does not speak TLS 1.2"); goto bad; }
            memcpy(sr, b + 2, 32);
            size_t o = 34;
            size_t sid = b[o++];
            o += sid;
            if (o + 3 > bl) { Fail("bad ServerHello"); goto bad; }
            unsigned suite = ((unsigned)b[o] << 8) | b[o + 1];
            o += 3;                                                 /* suite + compression */
            if (suite != 0xC02F && suite != 0xC02B) { Fail("server chose an unsupported cipher suite"); goto bad; }
            if (o + 2 <= bl) {
                size_t el = ((size_t)b[o] << 8) | b[o + 1];
                o += 2;
                for (size_t e = o; e + 4 <= o + el && e + 4 <= bl;) {
                    unsigned et = ((unsigned)b[e] << 8) | b[e + 1];
                    size_t elen = ((size_t)b[e + 2] << 8) | b[e + 3];
                    if (et == 0x0017) ems = true;
                    e += 4 + elen;
                }
            }
        } else if (type == 11) {                                    /* Certificate */
            free(certs);
            certs = malloc(bl ? bl : 1);
            if (!certs) { Fail("out of memory"); goto bad; }
            memcpy(certs, b, bl);
            certs_len = bl;
        } else if (type == 12) {                                    /* ServerKeyExchange */
            if (bl < 4 || b[0] != 3 || b[1] != 0) { Fail("unsupported key exchange"); goto bad; }
            if (b[2] == 0x1d && b[3] == 32 && bl >= 4 + 32) { curve = 0x1d; memcpy(server_pub, b + 4, 32); }
            else if (b[2] == 0x17 && b[3] == 65 && bl >= 4 + 65 && b[4] == 4) { curve = 0x17; memcpy(server_pub, b + 4, 65); }
            else { Fail("server chose an unsupported curve"); goto bad; }
            size_t pl = 4 + (size_t)b[3];                           /* the signed parameters: curve type, curve, point */
            if (pl <= sizeof(ske_params)) memcpy(ske_params, b, pl);
            ske_params_len = pl;
            if (bl >= pl + 4) {
                ske_scheme = ((unsigned)b[pl] << 8) | b[pl + 1];
                size_t sl = ((size_t)b[pl + 2] << 8) | b[pl + 3];
                if (sl <= sizeof(ske_sig) && pl + 4 + sl <= bl) { memcpy(ske_sig, b + pl + 4, sl); ske_sig_len = sl; }
            }
        } else if (type == 13) { Fail("server asks for a client certificate"); goto bad; }
        else if (type == 14) {                                      /* ServerHelloDone: now the server must prove who it is */
            if (!(flags & TLS_INSECURE)) {
                char why[96];
                X509_KEY leaf;
                LoadRoots();
                if (!certs) { Fail("the server sent no certificate"); CertErr = true; goto bad; }
                ABI_TIME tm;
                u_time(&tm);
                uint64_t now = (uint64_t)tm.year * 10000000000ULL + (uint64_t)tm.month * 100000000ULL + (uint64_t)tm.day * 1000000ULL +
                               (uint64_t)tm.hour * 10000ULL + (uint64_t)tm.minute * 100ULL + tm.second;
                if (!x509_verify_chain(certs, certs_len, host, now, &leaf, why, sizeof(why))) {
                    RtlFormat(Err, sizeof(Err), "certificate: %s", why);
                    CertErr = true;
                    goto bad;
                }
                uint8_t signed_data[64 + sizeof(ske_params)];
                if (!ske_sig_len || ske_params_len > sizeof(ske_params)) { Fail("the key exchange is not signed"); CertErr = true; goto bad; }
                memcpy(signed_data, cr, 32);
                memcpy(signed_data + 32, sr, 32);
                memcpy(signed_data + 64, ske_params, ske_params_len);
                if (!x509_verify_signature(&leaf, ske_scheme, signed_data, 64 + ske_params_len, ske_sig, ske_sig_len)) {
                    Fail("the server's key exchange signature is not valid");
                    CertErr = true;
                    goto bad;
                }
                t->verified = true;
            }
            break;
        }
    }
    if (!curve) { Fail("no server key exchange"); goto bad; }

    /* ---- ClientKeyExchange, keys ---- */
    uint8_t pms[32], master[48], kb[40];
    {
        uint8_t cke[4 + 1 + 65];
        size_t pl;
        if (curve == 0x1d) {
            X25519(pub, priv, base);
            X25519(pms, priv, server_pub);
            cke[4] = 32; memcpy(cke + 5, pub, 32); pl = 32;
        } else {
            uint8_t gx[32], gy[32], ox[32], oy[32], sx[32], sy[32];
            priv[0] &= 0x7F; priv[0] |= 0x01;                       /* keep the scalar well below the group order, non-zero */
            P256Generator(gx, gy);
            if (!P256Mul(ox, oy, priv, gx, gy)) { Fail("P-256 key generation failed"); goto bad; }
            if (!P256Mul(sx, sy, priv, server_pub + 1, server_pub + 33)) { Fail("P-256 shared secret failed"); goto bad; }
            memcpy(pms, sx, 32);
            cke[4] = 65; cke[5] = 4; memcpy(cke + 6, ox, 32); memcpy(cke + 38, oy, 32); pl = 65;
        }
        cke[0] = 16; cke[1] = 0; Put16(cke + 2, (unsigned)(1 + pl));
        if (!SendHandshake(t, cke, 4 + 1 + pl)) goto bad;
    }
    uint8_t seed[64];
    if (ems) {
        uint8_t hash[32];
        Sha256(t->hs, t->hsn, hash);
        Prf(pms, 32, "extended master secret", hash, 32, master, 48);
    } else {
        memcpy(seed, cr, 32); memcpy(seed + 32, sr, 32);
        Prf(pms, 32, "master secret", seed, 64, master, 48);
    }
    memcpy(seed, sr, 32); memcpy(seed + 32, cr, 32);
    Prf(master, 48, "key expansion", seed, 64, kb, 40);
    AesKey(&t->aes_tx, kb);      AesKey(&t->aes_rx, kb + 16);
    memcpy(t->iv_tx, kb + 32, 4); memcpy(t->iv_rx, kb + 36, 4);
    { uint8_t zero[16] = { 0 }; AesEnc(&t->aes_tx, zero, t->h_tx); AesEnc(&t->aes_rx, zero, t->h_rx); }

    /* ---- ChangeCipherSpec + Finished ---- */
    {
        uint8_t ccs = 1;
        if (!SendRecord(t, 20, &ccs, 1)) goto bad;
        t->enc_tx = true; t->seq_tx = 0;
        uint8_t hash[32], fin[16];
        Sha256(t->hs, t->hsn, hash);
        fin[0] = 20; fin[1] = 0; fin[2] = 0; fin[3] = 12;
        Prf(master, 48, "client finished", hash, 32, fin + 4, 12);
        if (!SendHandshake(t, fin, sizeof(fin))) goto bad;
    }

    /* ---- server ChangeCipherSpec + Finished ---- */
    for (;;) {
        size_t ml;
        if (!NextHandshake(t, msg, HS_CAP, &ml, 15000)) goto bad;
        if (ml == 0) { t->enc_rx = true; t->seq_rx = 0; break; }
        HsAdd(t, msg, ml);                                          /* NewSessionTicket */
    }
    {
        size_t ml;
        if (!NextHandshake(t, msg, HS_CAP, &ml, 15000)) goto bad;
        uint8_t hash[32], want[12];
        Sha256(t->hs, t->hsn, hash);
        Prf(master, 48, "server finished", hash, 32, want, 12);
        if (ml != 16 || msg[0] != 20 || memcmp(msg + 4, want, 12)) { Fail("server Finished does not match"); goto bad; }
    }

    free(msg); free(certs); free(t->hs); t->hs = 0; free(HsBuf); HsBuf = 0;
    return t;

bad:
    free(msg);
    free(certs);
    tls_close(t);
    (void)Wipe;
    return 0;
}

TLS *tls_connect(int sock, const char *host) { return tls_connect_opt(sock, host, 0); }

long tls_send(TLS *t, const void *data, size_t len)
{
    const uint8_t *p = data;
    size_t sent = 0;
    while (sent < len) {
        size_t chunk = len - sent > 12000 ? 12000 : len - sent;
        if (!SendRecord(t, 23, p + sent, chunk)) return -1;
        sent += chunk;
    }
    return (long)sent;
}

long tls_recv(TLS *t, void *buf, size_t cap, uint32_t timeout_ms)
{
    uint64_t end = u_ticks() + timeout_ms;
    while (t->ptoff >= t->ptn) {
        if (t->closed) return 0;
        uint8_t type;
        size_t rl;
        int64_t left = (int64_t)(end - u_ticks());
        int r = ReadRecord(t, &type, t->pt, &rl, left < 0 ? 0 : (uint32_t)left);
        if (r == 0) return ST_END;
        if (r < 0) { t->closed = true; return Err[0] ? -1 : 0; }
        if (type == 23) { t->ptn = rl; t->ptoff = 0; continue; }
        if (type == 21) { t->closed = true; if (rl >= 2 && t->pt[1] != 0) return -1; return 0; }
        /* handshake records after Finished (e.g. NewSessionTicket) are ignored */
    }
    size_t n = t->ptn - t->ptoff < cap ? t->ptn - t->ptoff : cap;
    memcpy(buf, t->pt + t->ptoff, n);
    t->ptoff += n;
    return (long)n;
}

void tls_close(TLS *t)
{
    if (!t) return;
    free(t->raw); free(t->pt); free(t->hs);
    if (HsBuf) { free(HsBuf); HsBuf = 0; }
    free(t);
}
