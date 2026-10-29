/* Image decoders (PNG, baseline JPEG, GIF). See img.h. Integer math only: no FPU in user programs. */
#include "img.h"

void *memcpy(void *d, const void *s, size_t n);
void *memset(void *d, int c, size_t n);
void *malloc(size_t n);
void *calloc(size_t n, size_t m);
void  free(void *p);

static const char *Err = "";

static int memcmp_(const void *a, const void *b, size_t n)
{
    const uint8_t *x = a, *y = b;
    for (size_t i = 0; i < n; i++) if (x[i] != y[i]) return x[i] < y[i] ? -1 : 1;
    return 0;
}
const char *img_error(void) { return Err; }
#define FAIL(msg) do { Err = (msg); goto fail; } while (0)

void img_free(IMG *img)
{
    free(img->px);
    img->px = 0;
    img->w = img->h = 0;
}

static uint32_t Be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint32_t Le16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static uint32_t Argb(int a, int r, int g, int b) { return (uint32_t)a << 24 | (uint32_t)r << 16 | (uint32_t)g << 8 | (uint32_t)b; }
static uint8_t Clamp8(int v) { return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v); }

/* ================================================================================================== */
/* inflate (RFC 1951) / zlib (RFC 1950)                                                                */
/* ================================================================================================== */

typedef struct HUFF { uint16_t count[16]; uint16_t symbol[288]; } HUFF;

typedef struct INF {
    const uint8_t *src, *end;
    uint32_t bits;
    int      nbits;
    uint8_t *out;
    size_t   olen, ocap;
    bool     err;
} INF;

static int GetBits(INF *s, int n)
{
    while (s->nbits < n) {
        if (s->src >= s->end) { s->err = true; return 0; }
        s->bits |= (uint32_t)*s->src++ << s->nbits;
        s->nbits += 8;
    }
    int v = (int)(s->bits & ((1u << n) - 1));
    s->bits >>= n;
    s->nbits -= n;
    return v;
}

static void BuildHuff(HUFF *h, const uint8_t *lens, int n)
{
    memset(h->count, 0, sizeof(h->count));
    for (int i = 0; i < n; i++) h->count[lens[i]]++;
    h->count[0] = 0;
    uint16_t offs[16];
    offs[1] = 0;
    for (int i = 1; i < 15; i++) offs[i + 1] = (uint16_t)(offs[i] + h->count[i]);
    for (int i = 0; i < n; i++) if (lens[i]) h->symbol[offs[lens[i]]++] = (uint16_t)i;
}

static int DecodeSym(INF *s, const HUFF *h)
{
    int code = 0, first = 0, index = 0;
    for (int len = 1; len <= 15; len++) {
        code |= GetBits(s, 1);
        if (s->err) return -1;
        int count = h->count[len];
        if (code - count < first) return h->symbol[index + (code - first)];
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    s->err = true;
    return -1;
}

static const uint16_t LenBase[] = { 3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258 };
static const uint8_t  LenExtra[] = { 0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0 };
static const uint16_t DistBase[] = { 1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577 };
static const uint8_t  DistExtra[] = { 0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13 };

static bool InflateCodes(INF *s, const HUFF *lit, const HUFF *dist)
{
    for (;;) {
        int sym = DecodeSym(s, lit);
        if (s->err) return false;
        if (sym < 256) {
            if (s->olen >= s->ocap) return false;
            s->out[s->olen++] = (uint8_t)sym;
        } else if (sym == 256) {
            return true;
        } else {
            sym -= 257;
            if (sym >= 29) return false;
            int len = LenBase[sym] + GetBits(s, LenExtra[sym]);
            int ds = DecodeSym(s, dist);
            if (s->err || ds < 0 || ds >= 30) return false;
            size_t d = (size_t)DistBase[ds] + (size_t)GetBits(s, DistExtra[ds]);
            if (s->err || d > s->olen || s->olen + (size_t)len > s->ocap) return false;
            for (int i = 0; i < len; i++, s->olen++) s->out[s->olen] = s->out[s->olen - d];
        }
    }
}

/* Decompresses a zlib stream into out (capacity cap); returns the number of bytes produced, or -1. */
static long ZlibInflate(const uint8_t *src, size_t n, uint8_t *out, size_t cap)
{
    if (n < 6 || (src[0] & 0x0F) != 8 || ((src[0] << 8) | src[1]) % 31 != 0 || (src[1] & 0x20)) return -1;
    INF s = { src + 2, src + n, 0, 0, out, 0, cap, false };
    static HUFF fixed_lit, fixed_dist;
    static bool fixed_ready;
    int last;
    do {
        last = GetBits(&s, 1);
        int type = GetBits(&s, 2);
        if (s.err) return -1;
        if (type == 0) {
            s.bits = 0; s.nbits = 0;
            if (s.end - s.src < 4) return -1;
            uint32_t len = Le16(s.src), nlen = Le16(s.src + 2);
            s.src += 4;
            if ((len ^ 0xFFFF) != nlen || (size_t)(s.end - s.src) < len || s.olen + len > s.ocap) return -1;
            memcpy(s.out + s.olen, s.src, len);
            s.src += len; s.olen += len;
        } else if (type == 1) {
            if (!fixed_ready) {
                uint8_t l[288];
                int i = 0;
                for (; i < 144; i++) l[i] = 8;
                for (; i < 256; i++) l[i] = 9;
                for (; i < 280; i++) l[i] = 7;
                for (; i < 288; i++) l[i] = 8;
                BuildHuff(&fixed_lit, l, 288);
                for (i = 0; i < 30; i++) l[i] = 5;
                BuildHuff(&fixed_dist, l, 30);
                fixed_ready = true;
            }
            if (!InflateCodes(&s, &fixed_lit, &fixed_dist)) return -1;
        } else if (type == 2) {
            int nlen = GetBits(&s, 5) + 257, ndist = GetBits(&s, 5) + 1, ncode = GetBits(&s, 4) + 4;
            if (s.err || nlen > 286 || ndist > 30) return -1;
            static const uint8_t order[19] = { 16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15 };
            uint8_t lens[320];
            memset(lens, 0, sizeof(lens));
            for (int i = 0; i < ncode; i++) lens[order[i]] = (uint8_t)GetBits(&s, 3);
            HUFF cl;
            BuildHuff(&cl, lens, 19);
            int idx = 0;
            uint8_t all[320];
            memset(all, 0, sizeof(all));
            while (idx < nlen + ndist) {
                int sym = DecodeSym(&s, &cl);
                if (s.err || sym < 0) return -1;
                if (sym < 16) all[idx++] = (uint8_t)sym;
                else {
                    int rep, val = 0;
                    if (sym == 16) { if (!idx) return -1; val = all[idx - 1]; rep = 3 + GetBits(&s, 2); }
                    else if (sym == 17) rep = 3 + GetBits(&s, 3);
                    else rep = 11 + GetBits(&s, 7);
                    if (idx + rep > nlen + ndist) return -1;
                    while (rep--) all[idx++] = (uint8_t)val;
                }
            }
            HUFF lit, dist;
            BuildHuff(&lit, all, nlen);
            BuildHuff(&dist, all + nlen, ndist);
            if (!InflateCodes(&s, &lit, &dist)) return -1;
        } else return -1;
    } while (!last);
    return (long)s.olen;
}

/* ================================================================================================== */
/* PNG                                                                                                 */
/* ================================================================================================== */

static int Paeth(int a, int b, int c)
{
    int p = a + b - c, pa = p > a ? p - a : a - p, pb = p > b ? p - b : b - p, pc = p > c ? p - c : c - p;
    return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
}

typedef struct PNGCTX {
    int      w, h, depth, ctype, channels, bpp_bits;
    uint32_t pal[256];                  /* ARGB */
    bool     has_key;
    uint32_t key[3];
    uint32_t *out;
} PNGCTX;

/* Reads sample 'i' (0-based, within a row of packed samples) at the given depth. */
static uint32_t Sample(const uint8_t *row, int i, int depth)
{
    switch (depth) {
    case 8:  return row[i];
    case 16: return (uint32_t)row[2 * i] << 8 | row[2 * i + 1];
    case 4:  return (row[i >> 1] >> (4 - 4 * (i & 1))) & 15;
    case 2:  return (row[i >> 2] >> (6 - 2 * (i & 3))) & 3;
    default: return (row[i >> 3] >> (7 - (i & 7))) & 1;
    }
}

static void PngPixel(PNGCTX *c, const uint8_t *row, int x, uint32_t *dst)
{
    int d = c->depth, ch = c->channels;
    uint32_t s[4];
    for (int k = 0; k < ch; k++) s[k] = Sample(row, x * ch + k, d);
    #define TO8(v) (d == 16 ? (int)((v) >> 8) : d == 8 ? (int)(v) : (int)((v) * 255 / ((1u << d) - 1)))
    switch (c->ctype) {
    case 0: { int g = TO8(s[0]); *dst = Argb(c->has_key && s[0] == c->key[0] ? 0 : 255, g, g, g); break; }
    case 2: *dst = Argb(c->has_key && s[0] == c->key[0] && s[1] == c->key[1] && s[2] == c->key[2] ? 0 : 255, TO8(s[0]), TO8(s[1]), TO8(s[2])); break;
    case 3: *dst = c->pal[s[0] & 255]; break;
    case 4: { int g = TO8(s[0]); *dst = Argb(TO8(s[1]), g, g, g); break; }
    default: *dst = Argb(TO8(s[3]), TO8(s[0]), TO8(s[1]), TO8(s[2])); break;
    }
    #undef TO8
}

static bool PngDecode(const uint8_t *data, size_t n, IMG *out)
{
    PNGCTX c;
    memset(&c, 0, sizeof(c));
    uint8_t *idat = 0, *raw = 0;
    uint32_t *px = 0;
    size_t idat_len = 0, idat_cap = 0;
    int interlace = 0;
    bool have_hdr = false;

    if (n < 33 || memcmp_(data, "\x89PNG\r\n\x1a\n", 8)) { Err = "not a PNG"; return false; }
    const uint8_t *p = data + 8, *end = data + n;
    while (p + 12 <= end) {
        uint32_t len = Be32(p);
        const uint8_t *type = p + 4, *body = p + 8;
        if (len > (uint32_t)(end - body) || (size_t)(end - body) - len < 4) break;
        if (!memcmp_(type, "IHDR", 4) && len >= 13) {
            c.w = (int)Be32(body); c.h = (int)Be32(body + 4);
            c.depth = body[8]; c.ctype = body[9]; interlace = body[12];
            if (c.w <= 0 || c.h <= 0 || (uint64_t)c.w * (uint64_t)c.h > IMG_MAX_PIXELS) FAIL("image too large");
            if (body[10] != 0 || body[11] != 0 || interlace > 1) FAIL("unsupported PNG variant");
            switch (c.ctype) {
            case 0: c.channels = 1; if (c.depth != 1 && c.depth != 2 && c.depth != 4 && c.depth != 8 && c.depth != 16) FAIL("bad depth"); break;
            case 2: c.channels = 3; if (c.depth != 8 && c.depth != 16) FAIL("bad depth"); break;
            case 3: c.channels = 1; if (c.depth > 8 || c.depth == 16) FAIL("bad depth"); break;
            case 4: c.channels = 2; if (c.depth != 8 && c.depth != 16) FAIL("bad depth"); break;
            case 6: c.channels = 4; if (c.depth != 8 && c.depth != 16) FAIL("bad depth"); break;
            default: FAIL("bad colour type");
            }
            c.bpp_bits = c.depth * c.channels;
            have_hdr = true;
        } else if (!memcmp_(type, "PLTE", 4)) {
            for (uint32_t i = 0; i < len / 3 && i < 256; i++) c.pal[i] = Argb(255, body[3 * i], body[3 * i + 1], body[3 * i + 2]);
        } else if (!memcmp_(type, "tRNS", 4) && have_hdr) {
            if (c.ctype == 3) { for (uint32_t i = 0; i < len && i < 256; i++) c.pal[i] = (c.pal[i] & 0x00FFFFFF) | (uint32_t)body[i] << 24; }
            else if (c.ctype == 0 && len >= 2) { c.has_key = true; c.key[0] = (uint32_t)body[0] << 8 | body[1]; if (c.depth < 16) c.key[0] &= (1u << c.depth) - 1; }
            else if (c.ctype == 2 && len >= 6) {
                c.has_key = true;
                for (int k = 0; k < 3; k++) { c.key[k] = (uint32_t)body[2 * k] << 8 | body[2 * k + 1]; if (c.depth < 16) c.key[k] &= (1u << c.depth) - 1; }
            }
        } else if (!memcmp_(type, "IDAT", 4)) {
            if (idat_len + len > idat_cap) {
                size_t nc = (idat_len + len) * 2 + 4096;
                uint8_t *nb = malloc(nc);
                if (!nb) FAIL("out of memory");
                if (idat) { memcpy(nb, idat, idat_len); free(idat); }
                idat = nb; idat_cap = nc;
            }
            memcpy(idat + idat_len, body, len);
            idat_len += len;
        } else if (!memcmp_(type, "IEND", 4)) break;
        p = body + len + 4;
    }
    if (!have_hdr || !idat_len) FAIL("incomplete PNG");

    /* raw size: every pass has its own scanlines (+1 filter byte each) */
    static const int PX[7] = { 0, 4, 0, 2, 0, 1, 0 }, PY[7] = { 0, 0, 4, 0, 2, 0, 1 };
    static const int DX[7] = { 8, 8, 4, 4, 2, 2, 1 }, DY[7] = { 8, 8, 8, 4, 4, 2, 2 };
    int npass = interlace ? 7 : 1;
    size_t raw_size = 0;
    for (int ps = 0; ps < npass; ps++) {
        int pw = interlace ? (c.w - PX[ps] + DX[ps] - 1) / DX[ps] : c.w, ph = interlace ? (c.h - PY[ps] + DY[ps] - 1) / DY[ps] : c.h;
        if (pw > 0 && ph > 0) raw_size += (size_t)ph * (1 + ((size_t)pw * (size_t)c.bpp_bits + 7) / 8);
    }
    raw = malloc(raw_size ? raw_size : 1);
    px = calloc((size_t)c.w * (size_t)c.h, 4);
    if (!raw || !px) FAIL("out of memory");
    if (ZlibInflate(idat, idat_len, raw, raw_size) < (long)raw_size) FAIL("corrupt image data");

    size_t pos = 0;
    int bpp = (c.bpp_bits + 7) / 8;
    for (int ps = 0; ps < npass; ps++) {
        int pw = interlace ? (c.w - PX[ps] + DX[ps] - 1) / DX[ps] : c.w, ph = interlace ? (c.h - PY[ps] + DY[ps] - 1) / DY[ps] : c.h;
        if (pw <= 0 || ph <= 0) continue;
        size_t stride = ((size_t)pw * (size_t)c.bpp_bits + 7) / 8;
        const uint8_t *prev = 0;
        for (int y = 0; y < ph; y++) {
            uint8_t *row = raw + pos + 1;
            int ft = raw[pos];
            for (size_t i = 0; i < stride; i++) {
                int a = i >= (size_t)bpp ? row[i - bpp] : 0, b = prev ? prev[i] : 0, cc = (prev && i >= (size_t)bpp) ? prev[i - bpp] : 0;
                switch (ft) {
                case 1: row[i] = (uint8_t)(row[i] + a); break;
                case 2: row[i] = (uint8_t)(row[i] + b); break;
                case 3: row[i] = (uint8_t)(row[i] + ((a + b) >> 1)); break;
                case 4: row[i] = (uint8_t)(row[i] + Paeth(a, b, cc)); break;
                case 0: break;
                default: FAIL("bad PNG filter");
                }
            }
            for (int x = 0; x < pw; x++) {
                int ox = interlace ? PX[ps] + x * DX[ps] : x, oy = interlace ? PY[ps] + y * DY[ps] : y;
                PngPixel(&c, row, x, &px[(size_t)oy * (size_t)c.w + (size_t)ox]);
            }
            prev = row;
            pos += 1 + stride;
        }
    }
    free(idat);
    free(raw);
    out->w = c.w; out->h = c.h; out->px = px;
    return true;
fail:
    free(idat); free(raw); free(px);
    return false;
}

/* ================================================================================================== */
/* JPEG (baseline and extended sequential Huffman, 8-bit)                                             */
/* ================================================================================================== */

typedef struct JHUFF {
    uint8_t  bits[17];
    uint8_t  vals[256];
    int32_t  mincode[18], maxcode[18];
    int16_t  valptr[18];
    bool     present;
} JHUFF;

typedef struct JCOMP {
    int id, h, v, tq;
    int td, ta;
    int pred;
    int pw, ph;                         /* plane size in samples (MCU-aligned) */
    uint8_t *plane;
} JCOMP;

typedef struct JCTX {
    const uint8_t *p, *end;
    uint16_t qt[4][64];
    JHUFF dc[4], ac[4];
    JCOMP comp[4];
    int ncomp, w, h, hmax, vmax, restart;
    uint32_t bitbuf;
    int bitcnt;
    bool hit_marker;
} JCTX;

static const uint8_t Zigzag[64] = {
    0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5, 12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63 };

static void JBuild(JHUFF *h)
{
    int code = 0, k = 0;
    for (int l = 1; l <= 16; l++) {
        h->valptr[l] = (int16_t)k;
        h->mincode[l] = code;
        code += h->bits[l];
        k += h->bits[l];
        h->maxcode[l] = h->bits[l] ? code - 1 : -1;
        code <<= 1;
    }
    h->maxcode[17] = 0x7FFFFFFF;
    h->present = true;
}

static void JFill(JCTX *j)
{
    while (j->bitcnt <= 24) {
        int b = 0;
        if (!j->hit_marker && j->p < j->end) {
            b = *j->p++;
            if (b == 0xFF) {
                int b2 = j->p < j->end ? *j->p : 0xD9;
                if (b2 == 0) j->p++;
                else { j->p--; j->hit_marker = true; b = 0; }       /* leave the marker for the caller */
            }
        }
        j->bitbuf |= (uint32_t)b << (24 - j->bitcnt);
        j->bitcnt += 8;
    }
}

static int JBit(JCTX *j)
{
    if (j->bitcnt < 1) JFill(j);
    int b = (int)(j->bitbuf >> 31);
    j->bitbuf <<= 1;
    j->bitcnt--;
    return b;
}

static int JBits(JCTX *j, int n)
{
    if (!n) return 0;
    if (j->bitcnt < n) JFill(j);
    int v = (int)(j->bitbuf >> (32 - n));
    j->bitbuf <<= n;
    j->bitcnt -= n;
    return v;
}

static int JDecode(JCTX *j, const JHUFF *h)
{
    int code = 0;
    for (int l = 1; l <= 16; l++) {
        code = (code << 1) | JBit(j);
        if (h->maxcode[l] >= 0 && code <= h->maxcode[l] && code >= h->mincode[l])
            return h->vals[h->valptr[l] + code - h->mincode[l]];
    }
    return -1;
}

static int JExtend(int v, int t) { return t && v < (1 << (t - 1)) ? v - (1 << t) + 1 : v; }

#define F2F(x) ((int)((x) * 4096 + 0.5))
#define FSH(x) ((x) * 4096)
#define IDCT_1D(s0, s1, s2, s3, s4, s5, s6, s7) \
    int t0, t1, t2, t3, p1, p2, p3, p4, p5, x0, x1, x2, x3; \
    p2 = s2; p3 = s6; \
    p1 = (p2 + p3) * F2F(0.5411961); \
    t2 = p1 + p3 * F2F(-1.847759065); \
    t3 = p1 + p2 * F2F(0.765366865); \
    p2 = s0; p3 = s4; \
    t0 = FSH(p2 + p3); \
    t1 = FSH(p2 - p3); \
    x0 = t0 + t3; x3 = t0 - t3; x1 = t1 + t2; x2 = t1 - t2; \
    t0 = s7; t1 = s5; t2 = s3; t3 = s1; \
    p3 = t0 + t2; p4 = t1 + t3; p1 = t0 + t3; p2 = t1 + t2; \
    p5 = (p3 + p4) * F2F(1.175875602); \
    t0 = t0 * F2F(0.298631336); \
    t1 = t1 * F2F(2.053119869); \
    t2 = t2 * F2F(3.072711026); \
    t3 = t3 * F2F(1.501321110); \
    p1 = p5 + p1 * F2F(-0.899976223); \
    p2 = p5 + p2 * F2F(-2.562915447); \
    p3 = p3 * F2F(-1.961570560); \
    p4 = p4 * F2F(-0.390180644); \
    t3 += p1 + p4; t2 += p2 + p3; t1 += p2 + p4; t0 += p1 + p3;

static void Idct(uint8_t *out, int stride, const int16_t *d)
{
    int val[64], *v = val;
    for (int i = 0; i < 8; i++, d++, v++) {
        if (!d[8] && !d[16] && !d[24] && !d[32] && !d[40] && !d[48] && !d[56]) {
            int dc = d[0] * 4;
            v[0] = v[8] = v[16] = v[24] = v[32] = v[40] = v[48] = v[56] = dc;
        } else {
            IDCT_1D(d[0], d[8], d[16], d[24], d[32], d[40], d[48], d[56])
            x0 += 512; x1 += 512; x2 += 512; x3 += 512;
            v[0] = (x0 + t3) >> 10; v[56] = (x0 - t3) >> 10;
            v[8] = (x1 + t2) >> 10; v[48] = (x1 - t2) >> 10;
            v[16] = (x2 + t1) >> 10; v[40] = (x2 - t1) >> 10;
            v[24] = (x3 + t0) >> 10; v[32] = (x3 - t0) >> 10;
        }
    }
    v = val;
    for (int i = 0; i < 8; i++, v += 8, out += stride) {
        IDCT_1D(v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7])
        x0 += 65536 + (128 << 17); x1 += 65536 + (128 << 17); x2 += 65536 + (128 << 17); x3 += 65536 + (128 << 17);
        out[0] = Clamp8((x0 + t3) >> 17); out[7] = Clamp8((x0 - t3) >> 17);
        out[1] = Clamp8((x1 + t2) >> 17); out[6] = Clamp8((x1 - t2) >> 17);
        out[2] = Clamp8((x2 + t1) >> 17); out[5] = Clamp8((x2 - t1) >> 17);
        out[3] = Clamp8((x3 + t0) >> 17); out[4] = Clamp8((x3 - t0) >> 17);
    }
}

static bool JBlock(JCTX *j, JCOMP *c, int bx, int by)
{
    int16_t coef[64];
    memset(coef, 0, sizeof(coef));
    const uint16_t *q = j->qt[c->tq];
    int t = JDecode(j, &j->dc[c->td]);
    if (t < 0 || t > 16) return false;
    c->pred += JExtend(JBits(j, t), t);
    coef[0] = (int16_t)(c->pred * q[0]);
    for (int k = 1; k < 64; ) {
        int rs = JDecode(j, &j->ac[c->ta]);
        if (rs < 0) return false;
        int r = rs >> 4, s = rs & 15;
        if (!s) { if (r == 15) { k += 16; continue; } break; }
        k += r;
        if (k > 63) return false;
        coef[Zigzag[k]] = (int16_t)(JExtend(JBits(j, s), s) * q[k]);
        k++;
    }
    Idct(c->plane + (size_t)by * 8 * (size_t)c->pw + (size_t)bx * 8, c->pw, coef);
    return true;
}

static bool JpegDecode(const uint8_t *data, size_t n, IMG *out)
{
    JCTX *j = calloc(1, sizeof(JCTX));
    uint32_t *px = 0;
    if (!j) { Err = "out of memory"; return false; }
    j->p = data + 2; j->end = data + n;
    bool got_sof = false, done = false;

    while (!done && j->p + 4 <= j->end) {
        if (*j->p != 0xFF) { j->p++; continue; }
        int m = j->p[1];
        j->p += 2;
        if (m == 0xFF || m == 0 || (m >= 0xD0 && m <= 0xD7) || m == 0x01) { if (m == 0xFF) j->p--; continue; }
        if (m == 0xD9) break;
        if (j->p + 2 > j->end) break;
        uint32_t len = (uint32_t)j->p[0] << 8 | j->p[1];
        const uint8_t *seg = j->p + 2, *seg_end = j->p + len;
        if (len < 2 || seg_end > j->end) FAIL("truncated JPEG");
        if (m == 0xDB) {
            while (seg < seg_end) {
                int pq = *seg >> 4, tq = *seg & 15;
                seg++;
                if (tq > 3) FAIL("bad quantisation table");
                for (int i = 0; i < 64; i++) {
                    if (pq) { if (seg + 2 > seg_end) FAIL("bad DQT"); j->qt[tq][i] = (uint16_t)(seg[0] << 8 | seg[1]); seg += 2; }
                    else { if (seg >= seg_end) FAIL("bad DQT"); j->qt[tq][i] = *seg++; }
                }
            }
        } else if (m == 0xC0 || m == 0xC1) {
            if (len < 8 || seg[0] != 8) FAIL("only 8-bit JPEG is supported");
            j->h = seg[1] << 8 | seg[2]; j->w = seg[3] << 8 | seg[4]; j->ncomp = seg[5];
            if (j->w <= 0 || j->h <= 0 || (uint64_t)j->w * (uint64_t)j->h > IMG_MAX_PIXELS) FAIL("image too large");
            if ((j->ncomp != 1 && j->ncomp != 3) || len < (uint32_t)(8 + 3 * j->ncomp)) FAIL("unsupported JPEG components");
            for (int i = 0; i < j->ncomp; i++) {
                JCOMP *c = &j->comp[i];
                c->id = seg[6 + 3 * i]; c->h = seg[7 + 3 * i] >> 4; c->v = seg[7 + 3 * i] & 15; c->tq = seg[8 + 3 * i] & 3;
                if (c->h < 1 || c->h > 4 || c->v < 1 || c->v > 4) FAIL("bad sampling factors");
                if (c->h > j->hmax) j->hmax = c->h;
                if (c->v > j->vmax) j->vmax = c->v;
            }
            got_sof = true;
        } else if (m == 0xC2 || m == 0xC3 || (m >= 0xC5 && m <= 0xCF && m != 0xC8 && m != 0xCC)) {
            FAIL("progressive and lossless JPEG are not supported");
        } else if (m == 0xC4) {
            while (seg + 17 <= seg_end) {
                int tc = *seg >> 4, th = *seg & 15;
                JHUFF *h = tc ? &j->ac[th & 3] : &j->dc[th & 3];
                memset(h, 0, sizeof(*h));
                int total = 0;
                for (int i = 1; i <= 16; i++) { h->bits[i] = seg[i]; total += seg[i]; }
                seg += 17;
                if (total > 256 || seg + total > seg_end) FAIL("bad DHT");
                memcpy(h->vals, seg, (size_t)total);
                seg += total;
                JBuild(h);
            }
        } else if (m == 0xDD) {
            if (len >= 4) j->restart = seg[0] << 8 | seg[1];
        } else if (m == 0xDA) {
            if (!got_sof) FAIL("scan before frame header");
            int ns = seg[0];
            if (ns != j->ncomp) FAIL("only interleaved scans are supported");
            for (int i = 0; i < ns; i++) {
                int cid = seg[1 + 2 * i], tbl = seg[2 + 2 * i];
                int k = 0;
                while (k < j->ncomp && j->comp[k].id != cid) k++;
                if (k == j->ncomp) FAIL("bad scan component");
                j->comp[k].td = (tbl >> 4) & 3; j->comp[k].ta = tbl & 3;
            }
            j->p = seg_end;
            int mcux = (j->w + 8 * j->hmax - 1) / (8 * j->hmax), mcuy = (j->h + 8 * j->vmax - 1) / (8 * j->vmax);
            for (int i = 0; i < j->ncomp; i++) {
                JCOMP *c = &j->comp[i];
                c->pw = mcux * c->h * 8; c->ph = mcuy * c->v * 8;
                c->plane = malloc((size_t)c->pw * (size_t)c->ph);
                if (!c->plane) FAIL("out of memory");
                c->pred = 0;
                if (!j->dc[c->td].present || !j->ac[c->ta].present) FAIL("missing Huffman table");
            }
            j->bitbuf = 0; j->bitcnt = 0; j->hit_marker = false;
            int count = 0;
            for (int my = 0; my < mcuy; my++) {
                for (int mx = 0; mx < mcux; mx++) {
                    if (j->restart && count && count % j->restart == 0) {
                        j->bitbuf = 0; j->bitcnt = 0;
                        while (j->p + 1 < j->end && !(j->p[0] == 0xFF && j->p[1] >= 0xD0 && j->p[1] <= 0xD7)) j->p++;
                        if (j->p + 1 < j->end) j->p += 2;
                        j->hit_marker = false;
                        for (int i = 0; i < j->ncomp; i++) j->comp[i].pred = 0;
                    }
                    for (int i = 0; i < j->ncomp; i++) {
                        JCOMP *c = &j->comp[i];
                        for (int by = 0; by < c->v; by++)
                            for (int bx = 0; bx < c->h; bx++)
                                if (!JBlock(j, c, mx * c->h + bx, my * c->v + by)) FAIL("corrupt JPEG data");
                    }
                    count++;
                }
            }
            done = true;
            continue;
        }
        j->p = seg_end;
    }
    if (!done) FAIL("no image data");

    px = malloc((size_t)j->w * (size_t)j->h * 4);
    if (!px) FAIL("out of memory");
    for (int y = 0; y < j->h; y++) {
        for (int x = 0; x < j->w; x++) {
            int comp[3];
            for (int i = 0; i < j->ncomp; i++) {
                JCOMP *c = &j->comp[i];
                comp[i] = c->plane[(size_t)(y * c->v / j->vmax) * (size_t)c->pw + (size_t)(x * c->h / j->hmax)];
            }
            uint32_t *d = &px[(size_t)y * (size_t)j->w + (size_t)x];
            if (j->ncomp == 1) *d = Argb(255, comp[0], comp[0], comp[0]);
            else {
                int Y = comp[0], cb = comp[1] - 128, cr = comp[2] - 128;
                *d = Argb(255, Clamp8(Y + ((91881 * cr) >> 16)), Clamp8(Y - ((22554 * cb + 46802 * cr) >> 16)), Clamp8(Y + ((116130 * cb) >> 16)));
            }
        }
    }
    out->w = j->w; out->h = j->h; out->px = px;
    for (int i = 0; i < j->ncomp; i++) free(j->comp[i].plane);
    free(j);
    return true;
fail:
    for (int i = 0; i < 4; i++) free(j->comp[i].plane);
    free(j);
    free(px);
    return false;
}

/* ================================================================================================== */
/* GIF (first frame)                                                                                   */
/* ================================================================================================== */

static bool GifDecode(const uint8_t *data, size_t n, IMG *out)
{
    uint32_t *px = 0, gpal[256], lpal[256];
    uint8_t *idx = 0;
    if (n < 14) { Err = "truncated GIF"; return false; }
    int sw = (int)Le16(data + 6), sh = (int)Le16(data + 8), flags = data[10], bg = data[11];
    (void)bg;
    if (sw <= 0 || sh <= 0 || (uint64_t)sw * (uint64_t)sh > IMG_MAX_PIXELS) { Err = "image too large"; return false; }
    const uint8_t *p = data + 13, *end = data + n;
    int gn = 0;
    if (flags & 0x80) {
        gn = 2 << (flags & 7);
        if (p + 3 * gn > end) { Err = "truncated GIF"; return false; }
        for (int i = 0; i < gn; i++) gpal[i] = Argb(255, p[3 * i], p[3 * i + 1], p[3 * i + 2]);
        p += 3 * gn;
    }
    int transparent = -1;
    px = calloc((size_t)sw * (size_t)sh, 4);
    if (!px) { Err = "out of memory"; return false; }
    while (p < end) {
        if (*p == 0x21 && p + 2 <= end) {                              /* extension */
            if (p[1] == 0xF9 && p + 8 <= end && p[2] >= 4 && (p[3] & 1)) transparent = p[6];
            p += 2;
            while (p < end && *p) p += *p + 1;
            p++;
        } else if (*p == 0x2C && p + 10 <= end) {                      /* image descriptor */
            int ix = (int)Le16(p + 1), iy = (int)Le16(p + 3), iw = (int)Le16(p + 5), ih = (int)Le16(p + 7), lf = p[9];
            p += 10;
            const uint32_t *pal = gpal;
            int pn = gn;
            if (lf & 0x80) {
                pn = 2 << (lf & 7);
                if (p + 3 * pn > end) goto bad;
                for (int i = 0; i < pn; i++) lpal[i] = Argb(255, p[3 * i], p[3 * i + 1], p[3 * i + 2]);
                p += 3 * pn;
                pal = lpal;
            }
            if (!pn || iw <= 0 || ih <= 0 || p >= end) goto bad;
            int min_code = *p++;
            if (min_code < 2 || min_code > 8) goto bad;
            idx = calloc((size_t)iw * (size_t)ih, 1);
            if (!idx) { Err = "out of memory"; goto bad_msg; }
            /* LZW */
            static uint16_t prefix[4096];
            static uint8_t suffix[4096], stack[4097];
            int clear = 1 << min_code, eoi = clear + 1, next = clear + 2, size = min_code + 1, prev = -1;
            uint32_t acc = 0;
            int nb = 0;
            size_t o = 0, total = (size_t)iw * (size_t)ih;
            for (int i = 0; i < clear; i++) { prefix[i] = 0xFFFF; suffix[i] = (uint8_t)i; }
            while (p < end && *p && o < total) {                       /* sub-blocks */
                int blen = *p++;
                if (p + blen > end) blen = (int)(end - p);
                for (int bi = 0; bi < blen && o < total; ) {
                    while (nb < size && bi < blen) { acc |= (uint32_t)p[bi++] << nb; nb += 8; }
                    if (nb < size) break;
                    int code = (int)(acc & ((1u << size) - 1));
                    acc >>= size; nb -= size;
                    if (code == clear) { next = clear + 2; size = min_code + 1; prev = -1; continue; }
                    if (code == eoi) { o = total; break; }
                    int sp = 0, cur = code;
                    if (prev < 0) { if (code >= clear) goto bad; idx[o++] = (uint8_t)code; prev = code; continue; }
                    if (code >= next) {
                        if (code > next) goto bad;
                        int c2 = prev;
                        while (prefix[c2] != 0xFFFF) c2 = prefix[c2];
                        stack[sp++] = suffix[c2];
                        cur = prev;
                    }
                    while (cur >= clear && sp < 4096) { stack[sp++] = suffix[cur]; cur = prefix[cur]; }
                    stack[sp++] = suffix[cur];
                    uint8_t first = stack[sp - 1];
                    while (sp && o < total) idx[o++] = stack[--sp];
                    if (next < 4096) {
                        prefix[next] = (uint16_t)prev; suffix[next] = first; next++;
                        if (next == (1 << size) && size < 12) size++;
                    }
                    prev = code;
                }
                p += blen;
            }
            /* place the frame, de-interlacing if needed */
            bool inter = lf & 0x40;
            int row_map[4] = { 0, 4, 2, 1 }, row_step[4] = { 8, 8, 4, 2 };
            int y = 0, pass = 0;
            for (int r = 0; r < ih; r++) {
                int dy = inter ? y : r;
                for (int x = 0; x < iw; x++) {
                    int ci = idx[(size_t)r * (size_t)iw + (size_t)x];
                    int X = ix + x, Y = iy + dy;
                    if (X < sw && Y < sh && ci < pn && ci != transparent) px[(size_t)Y * (size_t)sw + (size_t)X] = pal[ci];
                }
                if (inter) {
                    y += row_step[pass];
                    while (y >= ih && pass < 3) { pass++; y = row_map[pass]; }
                }
            }
            free(idx);
            out->w = sw; out->h = sh; out->px = px;
            return true;
        } else if (*p == 0x3B) break;
        else p++;
    }
bad:
    Err = "corrupt GIF";
bad_msg:
    free(idx);
    free(px);
    return false;
}

/* ================================================================================================== */

bool img_decode(const uint8_t *data, size_t n, IMG *out)
{
    out->w = out->h = 0;
    out->px = 0;
    Err = "unknown image format";
    if (n > 8 && data[0] == 0x89 && data[1] == 'P') return PngDecode(data, n, out);
    if (n > 4 && data[0] == 0xFF && data[1] == 0xD8) return JpegDecode(data, n, out);
    if (n > 6 && data[0] == 'G' && data[1] == 'I' && data[2] == 'F') return GifDecode(data, n, out);
    return false;
}

bool img_scale_down(const IMG *src, int w, int h, IMG *out)
{
    out->w = out->h = 0;
    out->px = 0;
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    uint32_t *px = malloc((size_t)w * (size_t)h * 4);
    if (!px) return false;
    for (int y = 0; y < h; y++) {
        int y0 = (int)((int64_t)y * src->h / h), y1 = (int)((int64_t)(y + 1) * src->h / h);
        if (y1 <= y0) y1 = y0 + 1;
        for (int x = 0; x < w; x++) {
            int x0 = (int)((int64_t)x * src->w / w), x1 = (int)((int64_t)(x + 1) * src->w / w);
            if (x1 <= x0) x1 = x0 + 1;
            uint32_t a = 0, r = 0, g = 0, b = 0, cnt = 0;
            for (int yy = y0; yy < y1 && yy < src->h; yy++)
                for (int xx = x0; xx < x1 && xx < src->w; xx++) {
                    uint32_t s = src->px[(size_t)yy * (size_t)src->w + (size_t)xx], sa = s >> 24;
                    a += sa; r += ((s >> 16) & 255) * sa; g += ((s >> 8) & 255) * sa; b += (s & 255) * sa; cnt++;
                }
            uint32_t av = cnt ? a / cnt : 0;
            if (a) { r /= a; g /= a; b /= a; }
            px[(size_t)y * (size_t)w + (size_t)x] = av << 24 | r << 16 | g << 8 | b;
        }
    }
    out->w = w; out->h = h; out->px = px;
    return true;
}
