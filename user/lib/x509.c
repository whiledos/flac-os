/* X.509 / RSA / ECDSA / SHA-2 for the TLS client. See x509.h. Integer math only (no FPU in user programs). */
#include "x509.h"

void *memcpy(void *d, const void *s, size_t n);
void *memset(void *d, int c, size_t n);
int   memcmp(const void *a, const void *b, size_t n);
size_t strlen(const char *s);
void  tls_sha256(const void *data, size_t len, uint8_t out[32]);

#define LOG_FAIL(...) ((void)0)

/* ================================================================================================== */
/* SHA-384 / SHA-512                                                                                   */
/* ================================================================================================== */

#include "sha512_consts.h"

typedef struct { uint64_t h[8]; uint8_t buf[128]; uint64_t total; size_t n; } SHA512;

#define ROR64(x, n) (((x) >> (n)) | ((x) << (64 - (n))))

static void Sha512Block(SHA512 *s, const uint8_t *p)
{
    uint64_t w[80];
    for (int i = 0; i < 16; i++) {
        uint64_t v = 0;
        for (int k = 0; k < 8; k++) v = v << 8 | p[8 * i + k];
        w[i] = v;
    }
    for (int i = 16; i < 80; i++) {
        uint64_t s0 = ROR64(w[i - 15], 1) ^ ROR64(w[i - 15], 8) ^ (w[i - 15] >> 7);
        uint64_t s1 = ROR64(w[i - 2], 19) ^ ROR64(w[i - 2], 61) ^ (w[i - 2] >> 6);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint64_t a = s->h[0], b = s->h[1], c = s->h[2], d = s->h[3], e = s->h[4], f = s->h[5], g = s->h[6], h = s->h[7];
    for (int i = 0; i < 80; i++) {
        uint64_t S1 = ROR64(e, 14) ^ ROR64(e, 18) ^ ROR64(e, 41);
        uint64_t ch = (e & f) ^ (~e & g);
        uint64_t t1 = h + S1 + ch + K512[i] + w[i];
        uint64_t S0 = ROR64(a, 28) ^ ROR64(a, 34) ^ ROR64(a, 39);
        uint64_t mj = (a & b) ^ (a & c) ^ (b & c);
        uint64_t t2 = S0 + mj;
        h = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    s->h[0] += a; s->h[1] += b; s->h[2] += c; s->h[3] += d; s->h[4] += e; s->h[5] += f; s->h[6] += g; s->h[7] += h;
}

static void Sha512(const uint8_t *data, size_t len, uint8_t *out, bool is384)
{
    SHA512 s;
    memset(&s, 0, sizeof(s));
    memcpy(s.h, is384 ? H384_INIT : H512_INIT, 64);
    s.total = len;
    while (len >= 128) { Sha512Block(&s, data); data += 128; len -= 128; }
    memcpy(s.buf, data, len);
    s.buf[len++] = 0x80;
    if (len > 112) { memset(s.buf + len, 0, 128 - len); Sha512Block(&s, s.buf); len = 0; }
    memset(s.buf + len, 0, 128 - len);
    uint64_t bits = s.total * 8;
    for (int k = 0; k < 8; k++) s.buf[127 - k] = (uint8_t)(bits >> (8 * k));
    Sha512Block(&s, s.buf);
    for (int i = 0; i < (is384 ? 6 : 8); i++)
        for (int k = 0; k < 8; k++) out[8 * i + k] = (uint8_t)(s.h[i] >> (56 - 8 * k));
}

void x509_hash(int bits, const void *data, size_t len, uint8_t *out)
{
    if (bits == 256) tls_sha256(data, len, out);
    else Sha512(data, len, out, bits == 384);
}

static int HashLen(int bits) { return bits / 8; }

/* ================================================================================================== */
/* big numbers: little-endian 32-bit limbs, Montgomery multiplication                                  */
/* ================================================================================================== */

#define BN_MAXL 130
typedef uint32_t limb;

typedef struct MONT {
    limb n[BN_MAXL], rr[BN_MAXL], one[BN_MAXL];     /* modulus, R^2 mod n, R mod n (1 in Montgomery form) */
    int  k;
    limb n0;                                         /* -n^-1 mod 2^32 */
} MONT;

static int BnFromBe(limb *o, const uint8_t *b, size_t n)
{
    while (n && !b[0]) { b++; n--; }
    if ((n + 3) / 4 > BN_MAXL - 2) return -1;
    memset(o, 0, sizeof(limb) * BN_MAXL);
    for (size_t i = 0; i < n; i++) o[(n - 1 - i) / 4] |= (limb)b[i] << (8 * ((n - 1 - i) % 4));
    int k = (int)((n + 3) / 4);
    return k ? k : 1;
}

static void BnToBe(uint8_t *out, size_t outlen, const limb *a, int k)
{
    for (size_t i = 0; i < outlen; i++) {
        size_t pos = outlen - 1 - i;                 /* byte index from the least significant end */
        int li = (int)(i / 4);
        out[pos] = li < k ? (uint8_t)(a[li] >> (8 * (i % 4))) : 0;
    }
}

static int BnCmp(const limb *a, const limb *b, int k)
{
    for (int i = k - 1; i >= 0; i--) if (a[i] != b[i]) return a[i] > b[i] ? 1 : -1;
    return 0;
}

static bool BnIsZero(const limb *a, int k) { for (int i = 0; i < k; i++) if (a[i]) return false; return true; }

static limb BnSub(limb *r, const limb *a, const limb *b, int k)
{
    uint64_t borrow = 0;
    for (int i = 0; i < k; i++) {
        uint64_t d = (uint64_t)a[i] - b[i] - borrow;
        r[i] = (limb)d;
        borrow = (d >> 32) & 1;
    }
    return (limb)borrow;
}

static limb BnAdd(limb *r, const limb *a, const limb *b, int k)
{
    uint64_t c = 0;
    for (int i = 0; i < k; i++) { uint64_t s = (uint64_t)a[i] + b[i] + c; r[i] = (limb)s; c = s >> 32; }
    return (limb)c;
}

static bool MontInit(MONT *m, const uint8_t *be, size_t len)
{
    memset(m, 0, sizeof(*m));
    int k = BnFromBe(m->n, be, len);
    if (k < 1 || !(m->n[0] & 1)) return false;
    m->k = k;
    limb inv = m->n[0];                              /* Newton iteration for n^-1 mod 2^32 */
    for (int i = 0; i < 5; i++) inv *= 2 - m->n[0] * inv;
    m->n0 = (limb)(0 - inv);
    /* R mod n: start from 1 and double 32*k times; then R^2 by another 32*k doublings */
    limb t[BN_MAXL];
    memset(t, 0, sizeof(t));
    t[0] = 1;
    for (int step = 0; step < 64 * k; step++) {
        limb carry = 0;
        for (int i = 0; i < k; i++) { limb nc = t[i] >> 31; t[i] = t[i] << 1 | carry; carry = nc; }
        if (carry || BnCmp(t, m->n, k) >= 0) BnSub(t, t, m->n, k);
        if (step == 32 * k - 1) memcpy(m->one, t, sizeof(t));
    }
    memcpy(m->rr, t, sizeof(t));
    return true;
}

/* r = a * b / R mod n (a, b < n). r may alias a or b. */
static void MontMul(const MONT *m, limb *r, const limb *a, const limb *b)
{
    int k = m->k;
    limb t[BN_MAXL + 2];
    memset(t, 0, sizeof(limb) * (size_t)(k + 2));
    for (int i = 0; i < k; i++) {
        uint64_t c = 0;
        for (int j = 0; j < k; j++) { uint64_t s = (uint64_t)t[j] + (uint64_t)a[j] * b[i] + c; t[j] = (limb)s; c = s >> 32; }
        uint64_t s = (uint64_t)t[k] + c;
        t[k] = (limb)s;
        t[k + 1] = (limb)(s >> 32);
        limb mq = t[0] * m->n0;
        c = ((uint64_t)t[0] + (uint64_t)mq * m->n[0]) >> 32;
        for (int j = 1; j < k; j++) { s = (uint64_t)t[j] + (uint64_t)mq * m->n[j] + c; t[j - 1] = (limb)s; c = s >> 32; }
        s = (uint64_t)t[k] + c;
        t[k - 1] = (limb)s;
        t[k] = t[k + 1] + (limb)(s >> 32);
    }
    if (t[k] || BnCmp(t, m->n, k) >= 0) BnSub(t, t, m->n, k);
    memcpy(r, t, sizeof(limb) * (size_t)k);
}

static void ToMont(const MONT *m, limb *r, const limb *a) { MontMul(m, r, a, m->rr); }

static void FromMont(const MONT *m, limb *r, const limb *a)
{
    limb one[BN_MAXL];
    memset(one, 0, sizeof(one));
    one[0] = 1;
    MontMul(m, r, a, one);
}

static void MAdd(const MONT *m, limb *r, const limb *a, const limb *b)
{
    limb c = BnAdd(r, a, b, m->k);
    if (c || BnCmp(r, m->n, m->k) >= 0) BnSub(r, r, m->n, m->k);
}

static void MSub(const MONT *m, limb *r, const limb *a, const limb *b)
{
    if (BnSub(r, a, b, m->k)) BnAdd(r, r, m->n, m->k);
}

/* r = base^exp mod n for base in Montgomery form, exp big-endian bytes. Result in Montgomery form. */
static void MontExp(const MONT *m, limb *r, const limb *base, const uint8_t *exp, size_t elen)
{
    limb acc[BN_MAXL];
    memcpy(acc, m->one, sizeof(acc));
    for (size_t i = 0; i < elen; i++)
        for (int bit = 7; bit >= 0; bit--) {
            MontMul(m, acc, acc, acc);
            if ((exp[i] >> bit) & 1) MontMul(m, acc, acc, base);
        }
    memcpy(r, acc, sizeof(acc));
}

/* ================================================================================================== */
/* elliptic curves (short Weierstrass, a = -3): P-256 and P-384                                        */
/* ================================================================================================== */

typedef struct CURVE {
    MONT    p, n;
    limb    b[BN_MAXL], gx[BN_MAXL], gy[BN_MAXL];    /* Montgomery form modulo p */
    int     bytes;                                    /* field element size */
    bool    ready;
    int     id;
} CURVE;

typedef struct PT { limb x[BN_MAXL], y[BN_MAXL], z[BN_MAXL]; } PT;     /* Jacobian, z == 0 is infinity */

static const char P256_P[] = "FFFFFFFF00000001000000000000000000000000FFFFFFFFFFFFFFFFFFFFFFFF";
static const char P256_N[] = "FFFFFFFF00000000FFFFFFFFFFFFFFFFBCE6FAADA7179E84F3B9CAC2FC632551";
static const char P256_B[] = "5AC635D8AA3A93E7B3EBBD55769886BC651D06B0CC53B0F63BCE3C3E27D2604B";
static const char P256_GX[] = "6B17D1F2E12C4247F8BCE6E563A440F277037D812DEB33A0F4A13945D898C296";
static const char P256_GY[] = "4FE342E2FE1A7F9B8EE7EB4A7C0F9E162BCE33576B315ECECBB6406837BF51F5";
static const char P384_P[] = "FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFEFFFFFFFF0000000000000000FFFFFFFF";
static const char P384_N[] = "FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFC7634D81F4372DDF581A0DB248B0A77AECEC196ACCC52973";
static const char P384_B[] = "B3312FA7E23EE7E4988E056BE3F82D19181D9C6EFE8141120314088F5013875AC656398D8A2ED19D2A85C8EDD3EC2AEF";
static const char P384_GX[] = "AA87CA22BE8B05378EB1C71EF320AD746E1D3B628BA79B9859F741E082542A385502F25DBF55296C3A545E3872760AB7";
static const char P384_GY[] = "3617DE4A96262C6F5D9E98BF9292DC29F8F41DBD289A147CE9DA3113B5F0B8C00A60B1CE1D7E819D7A431D7C90EA0E5F";

static int Hex(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : c - 'a' + 10; }

static size_t HexToBytes(const char *h, uint8_t *out)
{
    size_t n = strlen(h) / 2;
    for (size_t i = 0; i < n; i++) out[i] = (uint8_t)(Hex(h[2 * i]) * 16 + Hex(h[2 * i + 1]));
    return n;
}

static void LoadMontConst(const MONT *m, limb *out, const char *hex)
{
    uint8_t b[64];
    size_t n = HexToBytes(hex, b);
    limb t[BN_MAXL];
    BnFromBe(t, b, n);
    ToMont(m, out, t);
}

static CURVE Curves[2];

static CURVE *GetCurve(int type)                    /* 2 = P-256, 3 = P-384 */
{
    CURVE *c = &Curves[type - 2];
    if (c->ready) return c;
    uint8_t b[64];
    const char *P = type == 2 ? P256_P : P384_P, *N = type == 2 ? P256_N : P384_N;
    size_t n = HexToBytes(P, b);
    if (!MontInit(&c->p, b, n)) return 0;
    c->bytes = (int)n;
    n = HexToBytes(N, b);
    if (!MontInit(&c->n, b, n)) return 0;
    LoadMontConst(&c->p, c->b, type == 2 ? P256_B : P384_B);
    LoadMontConst(&c->p, c->gx, type == 2 ? P256_GX : P384_GX);
    LoadMontConst(&c->p, c->gy, type == 2 ? P256_GY : P384_GY);
    c->id = type;
    c->ready = true;
    return c;
}

static bool PtInf(const CURVE *c, const PT *p) { return BnIsZero(p->z, c->p.k); }

static void EcDouble(const CURVE *c, PT *r, const PT *p)
{
    const MONT *m = &c->p;
    int k = m->k;
    if (PtInf(c, p) || BnIsZero(p->y, k)) { memset(r, 0, sizeof(*r)); return; }
    limb delta[BN_MAXL], gamma[BN_MAXL], beta[BN_MAXL], alpha[BN_MAXL], t1[BN_MAXL], t2[BN_MAXL], x3[BN_MAXL], y3[BN_MAXL], z3[BN_MAXL];
    MontMul(m, delta, p->z, p->z);
    MontMul(m, gamma, p->y, p->y);
    MontMul(m, beta, p->x, gamma);
    MSub(m, t1, p->x, delta);
    MAdd(m, t2, p->x, delta);
    MontMul(m, alpha, t1, t2);
    MAdd(m, t1, alpha, alpha);
    MAdd(m, alpha, t1, alpha);                                   /* 3 (x - delta)(x + delta) */
    MontMul(m, x3, alpha, alpha);
    MAdd(m, t1, beta, beta); MAdd(m, t1, t1, t1); MAdd(m, t1, t1, t1);   /* 8 beta */
    MSub(m, x3, x3, t1);
    MAdd(m, t1, p->y, p->z);
    MontMul(m, z3, t1, t1);
    MSub(m, z3, z3, gamma);
    MSub(m, z3, z3, delta);
    MAdd(m, t1, beta, beta); MAdd(m, t1, t1, t1);                /* 4 beta */
    MSub(m, t1, t1, x3);
    MontMul(m, y3, alpha, t1);
    MontMul(m, t2, gamma, gamma);
    MAdd(m, t2, t2, t2); MAdd(m, t2, t2, t2); MAdd(m, t2, t2, t2);       /* 8 gamma^2 */
    MSub(m, y3, y3, t2);
    memcpy(r->x, x3, sizeof(x3)); memcpy(r->y, y3, sizeof(y3)); memcpy(r->z, z3, sizeof(z3));
}

static void EcAdd(const CURVE *c, PT *r, const PT *p, const PT *q)
{
    const MONT *m = &c->p;
    int k = m->k;
    if (PtInf(c, p)) { *r = *q; return; }
    if (PtInf(c, q)) { *r = *p; return; }
    limb z1z1[BN_MAXL], z2z2[BN_MAXL], u1[BN_MAXL], u2[BN_MAXL], s1[BN_MAXL], s2[BN_MAXL], h[BN_MAXL], rr[BN_MAXL];
    limb i[BN_MAXL], j[BN_MAXL], v[BN_MAXL], t[BN_MAXL], x3[BN_MAXL], y3[BN_MAXL], z3[BN_MAXL];
    MontMul(m, z1z1, p->z, p->z);
    MontMul(m, z2z2, q->z, q->z);
    MontMul(m, u1, p->x, z2z2);
    MontMul(m, u2, q->x, z1z1);
    MontMul(m, t, q->z, z2z2); MontMul(m, s1, p->y, t);
    MontMul(m, t, p->z, z1z1); MontMul(m, s2, q->y, t);
    MSub(m, h, u2, u1);
    MSub(m, rr, s2, s1);
    MAdd(m, rr, rr, rr);
    if (BnIsZero(h, k)) {
        if (BnIsZero(rr, k)) { EcDouble(c, r, p); return; }
        memset(r, 0, sizeof(*r));                                /* P + (-P) */
        return;
    }
    MAdd(m, t, h, h);
    MontMul(m, i, t, t);
    MontMul(m, j, h, i);
    MontMul(m, v, u1, i);
    MontMul(m, x3, rr, rr);
    MSub(m, x3, x3, j);
    MSub(m, x3, x3, v);
    MSub(m, x3, x3, v);
    MSub(m, t, v, x3);
    MontMul(m, y3, rr, t);
    MontMul(m, t, s1, j);
    MAdd(m, t, t, t);
    MSub(m, y3, y3, t);
    MAdd(m, t, p->z, q->z);
    MontMul(m, z3, t, t);
    MSub(m, z3, z3, z1z1);
    MSub(m, z3, z3, z2z2);
    MontMul(m, z3, z3, h);
    memcpy(r->x, x3, sizeof(x3)); memcpy(r->y, y3, sizeof(y3)); memcpy(r->z, z3, sizeof(z3));
}

static void EcMul(const CURVE *c, PT *r, const uint8_t *k, size_t klen, const PT *p)
{
    PT acc;
    memset(&acc, 0, sizeof(acc));
    for (size_t i = 0; i < klen; i++)
        for (int bit = 7; bit >= 0; bit--) {
            EcDouble(c, &acc, &acc);
            if ((k[i] >> bit) & 1) EcAdd(c, &acc, &acc, p);
        }
    *r = acc;
}

static bool OnCurve(const CURVE *c, const limb *x, const limb *y)     /* Montgomery form */
{
    const MONT *m = &c->p;
    limb l[BN_MAXL], r[BN_MAXL], t[BN_MAXL];
    MontMul(m, l, y, y);
    MontMul(m, r, x, x);
    MontMul(m, r, r, x);
    MAdd(m, t, x, x); MAdd(m, t, t, x);                          /* 3x */
    MSub(m, r, r, t);
    MAdd(m, r, r, c->b);
    return BnCmp(l, r, m->k) == 0;
}

static bool PtFromBytes(const CURVE *c, PT *p, const uint8_t *pt, size_t len)
{
    size_t fb = (size_t)c->bytes;
    if (len != 1 + 2 * fb || pt[0] != 4) return false;
    limb x[BN_MAXL], y[BN_MAXL];
    if (BnFromBe(x, pt + 1, fb) < 0 || BnFromBe(y, pt + 1 + fb, fb) < 0) return false;
    if (BnCmp(x, c->p.n, c->p.k) >= 0 || BnCmp(y, c->p.n, c->p.k) >= 0) return false;
    memset(p, 0, sizeof(*p));
    ToMont(&c->p, p->x, x);
    ToMont(&c->p, p->y, y);
    memcpy(p->z, c->p.one, sizeof(p->z));
    return OnCurve(c, p->x, p->y);
}

/* Big-endian affine x of a point, or false for infinity. */
static bool PtAffineX(const CURVE *c, const PT *p, uint8_t *x_out)
{
    const MONT *m = &c->p;
    if (PtInf(c, p)) return false;
    uint8_t pm2[64];
    size_t fb = (size_t)c->bytes;
    BnToBe(pm2, fb, m->n, m->k);
    for (int i = (int)fb - 1; i >= 0; i--) { if (pm2[i] >= 2) { pm2[i] -= 2; break; } pm2[i] = (uint8_t)(pm2[i] + 254); }   /* p - 2 (low byte is >= 2 for both primes' tail) */
    limb zi[BN_MAXL], zi2[BN_MAXL], xa[BN_MAXL];
    MontExp(m, zi, p->z, pm2, fb);
    MontMul(m, zi2, zi, zi);
    MontMul(m, xa, p->x, zi2);
    FromMont(m, xa, xa);
    BnToBe(x_out, fb, xa, m->k);
    return true;
}

/* DER INTEGER content -> big-endian bytes without leading zeros */
static bool DerInt(const uint8_t **p, const uint8_t *end, const uint8_t **v, size_t *vl);

static bool EcdsaVerify(const X509_KEY *key, const uint8_t *hash, size_t hlen, const uint8_t *sig, size_t slen)
{
    CURVE *c = GetCurve(key->type);
    if (!c) return false;
    PT q;
    if (!PtFromBytes(c, &q, key->pt, key->ptlen)) return false;
    /* sig = SEQUENCE { INTEGER r, INTEGER s } */
    const uint8_t *p = sig, *end = sig + slen;
    if (p >= end || *p != 0x30) return false;
    p++;
    size_t sl = 0;
    if (p >= end) return false;
    if (*p & 0x80) { int nb = *p++ & 0x7F; if (nb < 1 || nb > 2 || p + nb > end) return false; for (int i = 0; i < nb; i++) sl = sl << 8 | *p++; }
    else sl = *p++;
    if (p + sl > end) return false;
    end = p + sl;
    const uint8_t *rb, *sb;
    size_t rl, sl2;
    if (!DerInt(&p, end, &rb, &rl) || !DerInt(&p, end, &sb, &sl2)) return false;
    const MONT *nm = &c->n;
    size_t fb = (size_t)c->bytes;
    if (rl > fb || sl2 > fb || !rl || !sl2) return false;
    limb r[BN_MAXL], s[BN_MAXL], e[BN_MAXL];
    BnFromBe(r, rb, rl);
    BnFromBe(s, sb, sl2);
    if (BnIsZero(r, nm->k) || BnIsZero(s, nm->k) || BnCmp(r, nm->n, nm->k) >= 0 || BnCmp(s, nm->n, nm->k) >= 0) return false;
    /* e = leftmost bits of the hash, as wide as the group order */
    size_t take = hlen > fb ? fb : hlen;
    BnFromBe(e, hash, take);
    if (BnCmp(e, nm->n, nm->k) >= 0) BnSub(e, e, nm->n, nm->k);

    /* w = s^-1; u1 = e*w; u2 = r*w (mod n) */
    uint8_t nm2[64];
    BnToBe(nm2, fb, nm->n, nm->k);
    for (int i = (int)fb - 1; i >= 0; i--) { if (nm2[i] >= 2) { nm2[i] -= 2; break; } nm2[i] = (uint8_t)(nm2[i] + 254); }
    limb sm[BN_MAXL], w[BN_MAXL], em[BN_MAXL], rm[BN_MAXL], u1[BN_MAXL], u2[BN_MAXL];
    ToMont(nm, sm, s);
    MontExp(nm, w, sm, nm2, fb);
    ToMont(nm, em, e);
    ToMont(nm, rm, r);
    MontMul(nm, u1, em, w);
    MontMul(nm, u2, rm, w);
    FromMont(nm, u1, u1);
    FromMont(nm, u2, u2);
    uint8_t b1[64], b2[64];
    BnToBe(b1, fb, u1, nm->k);
    BnToBe(b2, fb, u2, nm->k);

    PT g, a, b, sum;
    memset(&g, 0, sizeof(g));
    memcpy(g.x, c->gx, sizeof(g.x)); memcpy(g.y, c->gy, sizeof(g.y)); memcpy(g.z, c->p.one, sizeof(g.z));
    EcMul(c, &a, b1, fb, &g);
    EcMul(c, &b, b2, fb, &q);
    EcAdd(c, &sum, &a, &b);
    uint8_t xb[64];
    if (!PtAffineX(c, &sum, xb)) return false;
    limb xl[BN_MAXL];
    BnFromBe(xl, xb, fb);
    if (BnCmp(xl, nm->n, nm->k) >= 0) BnSub(xl, xl, nm->n, nm->k);
    return BnCmp(xl, r, nm->k) == 0;
}

/* ================================================================================================== */
/* RSA                                                                                                 */
/* ================================================================================================== */

static int BitLen(const uint8_t *b, size_t n)
{
    while (n && !b[0]) { b++; n--; }
    if (!n) return 0;
    int bits = (int)(n - 1) * 8;
    uint8_t v = b[0];
    while (v) { bits++; v >>= 1; }
    return bits;
}

/* em = sig^e mod n, written big-endian into a modulus-sized buffer. */
static bool RsaPublic(const X509_KEY *key, const uint8_t *sig, size_t slen, uint8_t *em, size_t *emlen)
{
    static MONT m;                                   /* big: keep off the stack */
    if (BitLen(key->n, key->nlen) < 1024 || key->elen == 0 || key->elen > 8) return false;
    if (!MontInit(&m, key->n, key->nlen)) return false;
    size_t nb = (size_t)(BitLen(key->n, key->nlen) + 7) / 8;
    if (slen != nb) return false;
    limb s[BN_MAXL], sm[BN_MAXL], r[BN_MAXL];
    if (BnFromBe(s, sig, slen) < 0 || BnCmp(s, m.n, m.k) >= 0) return false;
    ToMont(&m, sm, s);
    MontExp(&m, r, sm, key->e, key->elen);
    FromMont(&m, r, r);
    BnToBe(em, nb, r, m.k);
    *emlen = nb;
    return true;
}

static const uint8_t DI256[] = { 0x30, 0x31, 0x30, 0x0d, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02, 0x01, 0x05, 0x00, 0x04, 0x20 };
static const uint8_t DI384[] = { 0x30, 0x41, 0x30, 0x0d, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02, 0x02, 0x05, 0x00, 0x04, 0x30 };
static const uint8_t DI512[] = { 0x30, 0x51, 0x30, 0x0d, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02, 0x03, 0x05, 0x00, 0x04, 0x40 };

static bool RsaPkcs1(const X509_KEY *key, int bits, const uint8_t *hash, const uint8_t *sig, size_t slen)
{
    static uint8_t em[560];
    size_t emlen;
    if (!RsaPublic(key, sig, slen, em, &emlen)) return false;
    const uint8_t *di = bits == 256 ? DI256 : bits == 384 ? DI384 : DI512;
    size_t dil = bits == 256 ? sizeof(DI256) : bits == 384 ? sizeof(DI384) : sizeof(DI512);
    size_t tl = dil + (size_t)HashLen(bits);
    if (emlen < tl + 11 || em[0] != 0 || em[1] != 1) return false;
    size_t pad = emlen - tl - 3;
    for (size_t i = 0; i < pad; i++) if (em[2 + i] != 0xFF) return false;
    if (em[2 + pad] != 0) return false;
    return !memcmp(em + 3 + pad, di, dil) && !memcmp(em + 3 + pad + dil, hash, (size_t)HashLen(bits));
}

static bool RsaPss(const X509_KEY *key, int bits, const uint8_t *msg_hash, const uint8_t *sig, size_t slen)
{
    static uint8_t emfull[560];
    size_t emlen_full;
    if (!RsaPublic(key, sig, slen, emfull, &emlen_full)) return false;
    int hl = HashLen(bits);
    int modbits = BitLen(key->n, key->nlen), embits = modbits - 1;
    size_t emlen = (size_t)(embits + 7) / 8;
    const uint8_t *em = emfull + (emlen_full - emlen);
    if (emlen_full > emlen && emfull[0] != 0) return false;
    if (emlen < (size_t)hl + 2 || em[emlen - 1] != 0xBC) return false;
    size_t dblen = emlen - (size_t)hl - 1;
    const uint8_t *h = em + dblen;
    static uint8_t db[560], blk[256 + 4];
    int topbits = (int)(8 * emlen) - embits;
    if (em[0] & (uint8_t)(0xFF << (8 - topbits)) && topbits) return false;
    /* MGF1 */
    for (size_t off = 0, ctr = 0; off < dblen; ctr++) {
        uint8_t mg[64];
        memcpy(blk, h, (size_t)hl);
        blk[hl] = (uint8_t)(ctr >> 24); blk[hl + 1] = (uint8_t)(ctr >> 16); blk[hl + 2] = (uint8_t)(ctr >> 8); blk[hl + 3] = (uint8_t)ctr;
        x509_hash(bits, blk, (size_t)hl + 4, mg);
        for (int i = 0; i < hl && off < dblen; i++, off++) db[off] = em[off] ^ mg[i];
    }
    if (topbits) db[0] &= (uint8_t)(0xFF >> topbits);
    size_t i = 0;
    while (i < dblen && db[i] == 0) i++;
    if (i >= dblen || db[i] != 1) return false;
    size_t saltlen = dblen - i - 1;
    uint8_t mp[8 + 64 + 512], hh[64];
    if (saltlen > 512) return false;
    memset(mp, 0, 8);
    memcpy(mp + 8, msg_hash, (size_t)hl);
    memcpy(mp + 8 + hl, db + i + 1, saltlen);
    x509_hash(bits, mp, 8 + (size_t)hl + saltlen, hh);
    return !memcmp(hh, h, (size_t)hl);
}

bool x509_verify_signature(const X509_KEY *key, unsigned scheme, const uint8_t *msg, size_t mlen, const uint8_t *sig, size_t slen)
{
    int bits;
    switch (scheme) {
    case SIG_RSA_PKCS1_SHA256: case SIG_RSA_PSS_SHA256: case SIG_ECDSA_P256_SHA256: bits = 256; break;
    case SIG_RSA_PKCS1_SHA384: case SIG_RSA_PSS_SHA384: case SIG_ECDSA_P384_SHA384: bits = 384; break;
    case SIG_RSA_PKCS1_SHA512: case SIG_RSA_PSS_SHA512: bits = 512; break;
    default: return false;
    }
    uint8_t hash[64];
    x509_hash(bits, msg, mlen, hash);
    bool ecdsa = scheme == SIG_ECDSA_P256_SHA256 || scheme == SIG_ECDSA_P384_SHA384;
    if (ecdsa) {
        if (key->type != 2 && key->type != 3) return false;
        if ((scheme == SIG_ECDSA_P256_SHA256) != (key->type == 2)) return false;
        return EcdsaVerify(key, hash, (size_t)HashLen(bits), sig, slen);
    }
    if (key->type != 1) return false;
    if (scheme == SIG_RSA_PSS_SHA256 || scheme == SIG_RSA_PSS_SHA384 || scheme == SIG_RSA_PSS_SHA512) return RsaPss(key, bits, hash, sig, slen);
    return RsaPkcs1(key, bits, hash, sig, slen);
}

/* ================================================================================================== */
/* DER / X.509                                                                                         */
/* ================================================================================================== */

typedef struct SLICE { const uint8_t *p; size_t n; } SLICE;

/* Reads one TLV at *p. */
static bool DerNext(const uint8_t **p, const uint8_t *end, int *tag, SLICE *val)
{
    const uint8_t *q = *p;
    if (end - q < 2) return false;
    *tag = *q++;
    size_t len = *q++;
    if (len & 0x80) {
        int nb = (int)(len & 0x7F);
        if (nb < 1 || nb > 3 || end - q < nb) return false;
        len = 0;
        for (int i = 0; i < nb; i++) len = len << 8 | *q++;
    }
    if ((size_t)(end - q) < len) return false;
    val->p = q;
    val->n = len;
    *p = q + len;
    return true;
}

static bool DerInt(const uint8_t **p, const uint8_t *end, const uint8_t **v, size_t *vl)
{
    int tag;
    SLICE s;
    if (!DerNext(p, end, &tag, &s) || tag != 0x02 || !s.n) return false;
    const uint8_t *b = s.p;
    size_t n = s.n;
    while (n > 1 && !b[0]) { b++; n--; }
    *v = b;
    *vl = n;
    return true;
}

typedef struct CERT {
    SLICE    der, tbs, issuer, subject, sigalg, sig, spki_alg, spki_params, spki_key, san;
    uint64_t not_before, not_after;
    bool     has_bc, is_ca;
    X509_KEY key;
    unsigned scheme;                                 /* from the signature algorithm; 0 if unsupported */
} CERT;

static const uint8_t OID_RSA[] = { 0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x01, 0x01 };
static const uint8_t OID_EC[] = { 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x02, 0x01 };
static const uint8_t OID_P256[] = { 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x03, 0x01, 0x07 };
static const uint8_t OID_P384[] = { 0x2B, 0x81, 0x04, 0x00, 0x22 };
static const uint8_t OID_SHA256_RSA[] = { 0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x01, 0x0B };
static const uint8_t OID_SHA384_RSA[] = { 0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x01, 0x0C };
static const uint8_t OID_SHA512_RSA[] = { 0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x01, 0x0D };
static const uint8_t OID_ECDSA_SHA256[] = { 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x04, 0x03, 0x02 };
static const uint8_t OID_ECDSA_SHA384[] = { 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x04, 0x03, 0x03 };
static const uint8_t OID_SAN[] = { 0x55, 0x1D, 0x11 };
static const uint8_t OID_BC[] = { 0x55, 0x1D, 0x13 };

static bool OidIs(SLICE s, const uint8_t *oid, size_t n) { return s.n == n && !memcmp(s.p, oid, n); }
#define OID(s, o) OidIs((s), (o), sizeof(o))

static uint64_t ParseTime(int tag, SLICE s)
{
    int digits = tag == 0x17 ? 12 : 14;
    if ((int)s.n < digits) return 0;
    uint64_t v = 0;
    for (int i = 0; i < digits; i++) { if (s.p[i] < '0' || s.p[i] > '9') return 0; v = v * 10 + (uint64_t)(s.p[i] - '0'); }
    if (tag == 0x17) {                               /* YYMMDDhhmmss: 50..99 -> 19xx, 00..49 -> 20xx */
        uint64_t yy = v / 10000000000ULL;
        v += (yy >= 50 ? 1900ULL : 2000ULL) * 10000000000ULL;
    }
    return v;
}

static bool ParseCert(const uint8_t *der, size_t len, CERT *c)
{
    memset(c, 0, sizeof(*c));
    const uint8_t *p = der, *end = der + len;
    int tag;
    SLICE cert, v;
    if (!DerNext(&p, end, &tag, &cert) || tag != 0x30) return false;
    c->der.p = der; c->der.n = (size_t)(p - der);
    const uint8_t *q = cert.p, *qe = cert.p + cert.n;
    const uint8_t *tbs_start = q;
    SLICE tbs;
    if (!DerNext(&q, qe, &tag, &tbs) || tag != 0x30) return false;
    c->tbs.p = tbs_start; c->tbs.n = (size_t)(q - tbs_start);
    SLICE alg;
    if (!DerNext(&q, qe, &tag, &alg) || tag != 0x30) return false;
    { const uint8_t *a = alg.p; SLICE oid; if (!DerNext(&a, alg.p + alg.n, &tag, &oid) || tag != 0x06) return false; c->sigalg = oid; }
    SLICE bits;
    if (!DerNext(&q, qe, &tag, &bits) || tag != 0x03 || bits.n < 2) return false;
    c->sig.p = bits.p + 1; c->sig.n = bits.n - 1;

    const uint8_t *t = tbs.p, *te = tbs.p + tbs.n;
    if (t < te && *t == 0xA0) { if (!DerNext(&t, te, &tag, &v)) return false; }          /* version */
    if (!DerNext(&t, te, &tag, &v) || tag != 0x02) return false;                          /* serial */
    if (!DerNext(&t, te, &tag, &v) || tag != 0x30) return false;                          /* signature algorithm */
    if (!DerNext(&t, te, &tag, &c->issuer) || tag != 0x30) return false;
    SLICE val;
    if (!DerNext(&t, te, &tag, &val) || tag != 0x30) return false;
    { const uint8_t *vp = val.p, *ve = val.p + val.n; SLICE a, b; int ta, tb;
      if (!DerNext(&vp, ve, &ta, &a) || !DerNext(&vp, ve, &tb, &b)) return false;
      c->not_before = ParseTime(ta, a); c->not_after = ParseTime(tb, b); }
    if (!DerNext(&t, te, &tag, &c->subject) || tag != 0x30) return false;
    SLICE spki;
    if (!DerNext(&t, te, &tag, &spki) || tag != 0x30) return false;
    {
        const uint8_t *sp = spki.p, *se = spki.p + spki.n;
        SLICE a, key;
        if (!DerNext(&sp, se, &tag, &a) || tag != 0x30 || !DerNext(&sp, se, &tag, &key) || tag != 0x03 || key.n < 2) return false;
        const uint8_t *ap = a.p, *ae = a.p + a.n;
        SLICE oid, params = { 0, 0 };
        int ptag;
        if (!DerNext(&ap, ae, &tag, &oid) || tag != 0x06) return false;
        if (ap < ae) DerNext(&ap, ae, &ptag, &params);
        c->spki_alg = oid; c->spki_params = params;
        c->spki_key.p = key.p + 1; c->spki_key.n = key.n - 1;
        if (OID(oid, OID_RSA)) {
            const uint8_t *kp = c->spki_key.p, *ke = kp + c->spki_key.n;
            SLICE seq;
            if (!DerNext(&kp, ke, &tag, &seq) || tag != 0x30) return false;
            const uint8_t *sq = seq.p, *sqe = seq.p + seq.n;
            if (!DerInt(&sq, sqe, &c->key.n, &c->key.nlen) || !DerInt(&sq, sqe, &c->key.e, &c->key.elen)) return false;
            c->key.type = 1;
        } else if (OID(oid, OID_EC)) {
            if (OidIs(params, OID_P256, sizeof(OID_P256))) c->key.type = 2;
            else if (OidIs(params, OID_P384, sizeof(OID_P384))) c->key.type = 3;
            c->key.pt = c->spki_key.p; c->key.ptlen = c->spki_key.n;
        }
    }
    /* optional [1], [2], then [3] extensions */
    while (t < te) {
        SLICE ex;
        if (!DerNext(&t, te, &tag, &ex)) return false;
        if (tag != 0xA3) continue;
        const uint8_t *ep = ex.p, *ee = ex.p + ex.n;
        SLICE list;
        if (!DerNext(&ep, ee, &tag, &list) || tag != 0x30) return false;
        const uint8_t *lp = list.p, *le = list.p + list.n;
        while (lp < le) {
            SLICE e1;
            if (!DerNext(&lp, le, &tag, &e1) || tag != 0x30) return false;
            const uint8_t *xp = e1.p, *xe = e1.p + e1.n;
            SLICE oid, octets;
            if (!DerNext(&xp, xe, &tag, &oid) || tag != 0x06) return false;
            if (xp < xe && *xp == 0x01) { SLICE crit; if (!DerNext(&xp, xe, &tag, &crit)) return false; }
            if (!DerNext(&xp, xe, &tag, &octets) || tag != 0x04) return false;
            if (OID(oid, OID_SAN)) c->san = octets;
            else if (OID(oid, OID_BC)) {
                c->has_bc = true;
                const uint8_t *bp = octets.p, *be = octets.p + octets.n;
                SLICE bs;
                if (DerNext(&bp, be, &tag, &bs) && tag == 0x30 && bs.n >= 3 && bs.p[0] == 0x01 && bs.p[2] != 0) c->is_ca = true;
            }
        }
    }
    if (OID(c->sigalg, OID_SHA256_RSA)) c->scheme = SIG_RSA_PKCS1_SHA256;
    else if (OID(c->sigalg, OID_SHA384_RSA)) c->scheme = SIG_RSA_PKCS1_SHA384;
    else if (OID(c->sigalg, OID_SHA512_RSA)) c->scheme = SIG_RSA_PKCS1_SHA512;
    else if (OID(c->sigalg, OID_ECDSA_SHA256)) c->scheme = SIG_ECDSA_P256_SHA256 | 0x10000;   /* the curve comes from the issuer key */
    else if (OID(c->sigalg, OID_ECDSA_SHA384)) c->scheme = SIG_ECDSA_P384_SHA384 | 0x10000;
    return true;
}

/* Is 'cert' signed by 'issuer'? */
static bool SignedBy(const CERT *cert, const CERT *issuer)
{
    unsigned scheme = cert->scheme & 0xFFFF;
    if (!scheme) return false;
    X509_KEY k = issuer->key;
    if (cert->scheme & 0x10000) {                    /* ECDSA certificates: hash from the OID, curve from the issuer's key */
        if (k.type != 2 && k.type != 3) return false;
        uint8_t hash[64];
        int bits = scheme == SIG_ECDSA_P384_SHA384 ? 384 : 256;
        x509_hash(bits, cert->tbs.p, cert->tbs.n, hash);
        return EcdsaVerify(&k, hash, (size_t)HashLen(bits), cert->sig.p, cert->sig.n);
    }
    return x509_verify_signature(&k, scheme, cert->tbs.p, cert->tbs.n, cert->sig.p, cert->sig.n);
}

/* ---- trust store ---- */

#define MAX_ROOTS 256
static struct { const uint8_t *der; size_t len; SLICE subject; } Roots[MAX_ROOTS];
static int NRoots;

bool x509_set_roots(const uint8_t *bundle, size_t len)
{
    NRoots = 0;
    size_t off = 0;
    static CERT c;
    while (off + 4 <= len && NRoots < MAX_ROOTS) {
        size_t n = (size_t)bundle[off] | (size_t)bundle[off + 1] << 8 | (size_t)bundle[off + 2] << 16 | (size_t)bundle[off + 3] << 24;
        off += 4;
        if (n > len - off) break;
        if (ParseCert(bundle + off, n, &c)) {
            Roots[NRoots].der = bundle + off; Roots[NRoots].len = n; Roots[NRoots].subject = c.subject;
            NRoots++;
        }
        off += n;
    }
    return NRoots > 0;
}

int x509_root_count(void) { return NRoots; }

bool x509_root_selfsigned_ok(int i)
{
    static CERT c;
    if (i < 0 || i >= NRoots || !ParseCert(Roots[i].der, Roots[i].len, &c)) return false;
    return SignedBy(&c, &c);
}

/* ---- names ---- */

static char Lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

static bool NameMatches(const char *pattern, size_t plen, const char *host)
{
    size_t hl = strlen(host);
    if (plen > 2 && pattern[0] == '*' && pattern[1] == '.') {          /* *.example.com matches one label */
        const char *dot = host;
        while (*dot && *dot != '.') dot++;
        if (!*dot || dot == host) return false;
        pattern += 1; plen -= 1;
        host = dot; hl = strlen(dot);
    }
    if (plen != hl) return false;
    for (size_t i = 0; i < plen; i++) if (Lower(pattern[i]) != Lower(host[i])) return false;
    return true;
}

static bool HostIsIp(const char *h)
{
    int dots = 0;
    for (; *h; h++) { if (*h == '.') dots++; else if (*h < '0' || *h > '9') return false; }
    return dots == 3;
}

static bool HostMatches(const CERT *c, const char *host)
{
    if (HostIsIp(host)) {                            /* iPAddress entries */
        uint8_t ip[4];
        int idx = 0, v = 0;
        for (const char *h = host;; h++) {
            if (*h == '.' || !*h) { if (idx < 4) ip[idx++] = (uint8_t)v; v = 0; if (!*h) break; }
            else v = v * 10 + (*h - '0');
        }
        const uint8_t *p = c->san.p, *e = c->san.p + c->san.n;
        int tag;
        SLICE seq;
        if (!c->san.n || !DerNext(&p, e, &tag, &seq) || tag != 0x30) return false;
        const uint8_t *q = seq.p, *qe = seq.p + seq.n;
        SLICE gn;
        while (DerNext(&q, qe, &tag, &gn)) if (tag == 0x87 && gn.n == 4 && !memcmp(gn.p, ip, 4)) return true;
        return false;
    }
    bool any_dns = false;
    const uint8_t *p = c->san.p, *e = c->san.p + c->san.n;
    int tag;
    SLICE seq;
    if (c->san.n && DerNext(&p, e, &tag, &seq) && tag == 0x30) {
        const uint8_t *q = seq.p, *qe = seq.p + seq.n;
        SLICE gn;
        while (DerNext(&q, qe, &tag, &gn)) {
            if (tag != 0x82) continue;                                  /* dNSName */
            any_dns = true;
            if (NameMatches((const char *)gn.p, gn.n, host)) return true;
        }
    }
    if (any_dns) return false;
    /* no subjectAltName: fall back to the subject's common name (OID 2.5.4.3) */
    static const uint8_t cn_oid[] = { 0x55, 0x04, 0x03 };
    const uint8_t *sp = c->subject.p, *se = c->subject.p + c->subject.n;
    SLICE rdn;
    while (DerNext(&sp, se, &tag, &rdn)) {
        const uint8_t *rp = rdn.p, *re = rdn.p + rdn.n;
        SLICE atv;
        if (!DerNext(&rp, re, &tag, &atv) || tag != 0x30) continue;
        const uint8_t *ap = atv.p, *ae = atv.p + atv.n;
        SLICE oid, val;
        int vt;
        if (DerNext(&ap, ae, &tag, &oid) && tag == 0x06 && OidIs(oid, cn_oid, 3) && DerNext(&ap, ae, &vt, &val) &&
            NameMatches((const char *)val.p, val.n, host)) return true;
    }
    return false;
}

static void Fail(char *err, size_t cap, const char *msg)
{
    size_t i = 0;
    while (msg[i] && i + 1 < cap) { err[i] = msg[i]; i++; }
    err[i] = 0;
}

bool x509_verify_chain(const uint8_t *body, size_t len, const char *host, uint64_t now, X509_KEY *leaf, char *err, size_t errcap)
{
    enum { MAXC = 8 };
    static CERT chain[MAXC], root;
    int n = 0;
    if (!NRoots) { Fail(err, errcap, "no trusted root certificates are installed"); return false; }
    if (len < 3) { Fail(err, errcap, "empty certificate message"); return false; }
    size_t total = (size_t)body[0] << 16 | (size_t)body[1] << 8 | body[2];
    if (total + 3 > len) { Fail(err, errcap, "truncated certificate message"); return false; }
    const uint8_t *p = body + 3, *end = body + 3 + total;
    while (p + 3 <= end && n < MAXC) {
        size_t cl = (size_t)p[0] << 16 | (size_t)p[1] << 8 | p[2];
        p += 3;
        if (cl > (size_t)(end - p)) { Fail(err, errcap, "truncated certificate"); return false; }
        if (!ParseCert(p, cl, &chain[n])) { Fail(err, errcap, "unreadable certificate"); return false; }
        n++;
        p += cl;
    }
    if (!n) { Fail(err, errcap, "the server sent no certificate"); return false; }
    if (chain[0].key.type == 0) { Fail(err, errcap, "unsupported public key type in the server certificate"); return false; }

    if (!HostMatches(&chain[0], host)) { Fail(err, errcap, "the certificate is not valid for this host name"); return false; }
    for (int i = 0; i < n; i++)
        if (now < chain[i].not_before) { Fail(err, errcap, "a certificate is not valid yet (check the clock)"); return false; }
        else if (now > chain[i].not_after) { Fail(err, errcap, "a certificate has expired"); return false; }

    /* walk up: each certificate must be signed by another one of the chain, or by a trusted root */
    int cur = 0;
    bool used[MAXC] = { false };
    used[0] = true;
    for (int depth = 0; depth < MAXC + 1; depth++) {
        const CERT *c = &chain[cur];
        /* 1. a trusted root with the right name and key */
        for (int r = 0; r < NRoots; r++) {
            if (Roots[r].len == c->der.n && !memcmp(Roots[r].der, c->der.p, c->der.n)) goto trusted;     /* the server sent the root itself */
            if (Roots[r].subject.n != c->issuer.n || memcmp(Roots[r].subject.p, c->issuer.p, c->issuer.n)) continue;
            if (!ParseCert(Roots[r].der, Roots[r].len, &root)) continue;
            if (now < root.not_before || now > root.not_after) continue;
            if (SignedBy(c, &root)) goto trusted;
        }
        /* 2. another certificate from the server that is a CA and signed this one */
        int next = -1;
        for (int i = 0; i < n && next < 0; i++) {
            if (used[i] || chain[i].subject.n != c->issuer.n || memcmp(chain[i].subject.p, c->issuer.p, c->issuer.n)) continue;
            if (!chain[i].is_ca) continue;
            if (SignedBy(c, &chain[i])) next = i;
        }
        if (next < 0) {
            Fail(err, errcap, depth == 0 && n == 1 ? "the certificate is self-signed or its issuer is not trusted" : "the certificate chain does not lead to a trusted root");
            return false;
        }
        used[next] = true;
        cur = next;
    }
    Fail(err, errcap, "the certificate chain is too long");
    return false;
trusted:
    *leaf = chain[0].key;
    return true;
}
