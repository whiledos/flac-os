#include "ustatic.h"
#include "gfx.h"
#include "font_data.h"

static inline int imin(int a, int b) { return a < b ? a : b; }
static inline int imax(int a, int b) { return a > b ? a : b; }
static inline int iclamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

/* ---- basics ---------------------------------------------------------------------------------- */

void gfx_fill(CANVAS *c, int x, int y, int w, int h, uint32_t color)
{
    int x0 = imax(x, 0), y0 = imax(y, 0), x1 = imin(x + w, c->w), y1 = imin(y + h, c->h);
    for (int j = y0; j < y1; j++) {
        uint32_t *row = c->px + (size_t)j * c->stride;
        for (int i = x0; i < x1; i++) row[i] = color;
    }
}

void gfx_hline(CANVAS *c, int x, int y, int w, uint32_t color) { gfx_fill(c, x, y, w, 1, color); }
void gfx_vline(CANVAS *c, int x, int y, int h, uint32_t color) { gfx_fill(c, x, y, 1, h, color); }

void gfx_rect(CANVAS *c, int x, int y, int w, int h, uint32_t color)
{
    gfx_hline(c, x, y, w, color);
    gfx_hline(c, x, y + h - 1, w, color);
    gfx_vline(c, x, y, h, color);
    gfx_vline(c, x + w - 1, y, h, color);
}

void gfx_blit(CANVAS *dst, int dx, int dy, const CANVAS *src, int sx, int sy, int w, int h)
{
    if (sx < 0) { dx -= sx; w += sx; sx = 0; }
    if (sy < 0) { dy -= sy; h += sy; sy = 0; }
    if (dx < 0) { sx -= dx; w += dx; dx = 0; }
    if (dy < 0) { sy -= dy; h += dy; dy = 0; }
    w = imin(w, imin(src->w - sx, dst->w - dx));
    h = imin(h, imin(src->h - sy, dst->h - dy));
    if (w <= 0 || h <= 0) return;
    for (int j = 0; j < h; j++)
        memcpy(dst->px + (size_t)(dy + j) * dst->stride + dx, src->px + (size_t)(sy + j) * src->stride + sx, (size_t)w * 4);
}

uint32_t gfx_blend(uint32_t d, uint32_t s, int a)
{
    if (a >= 255) return s;
    if (a <= 0) return d;
    uint32_t ia = (uint32_t)(255 - a), ua = (uint32_t)a;
    uint32_t r = (((d >> 16) & 255) * ia + ((s >> 16) & 255) * ua + 127) / 255;
    uint32_t g = (((d >> 8) & 255) * ia + ((s >> 8) & 255) * ua + 127) / 255;
    uint32_t b = ((d & 255) * ia + (s & 255) * ua + 127) / 255;
    return (r << 16) | (g << 8) | b;
}

uint32_t gfx_mix(uint32_t a, uint32_t b, int t) { return gfx_blend(a, b, iclamp(t, 0, 255)); }

void gfx_gradient_h(CANVAS *c, int x, int y, int w, int h, uint32_t c1, uint32_t c2)
{
    for (int i = 0; i < w; i++) gfx_vline(c, x + i, y, h, gfx_mix(c1, c2, w > 1 ? i * 255 / (w - 1) : 0));
}

void gfx_gradient_v(CANVAS *c, int x, int y, int w, int h, uint32_t c1, uint32_t c2)
{
    for (int j = 0; j < h; j++) gfx_hline(c, x, y + j, w, gfx_mix(c1, c2, h > 1 ? j * 255 / (h - 1) : 0));
}

void gfx_fill_a(CANVAS *c, int x, int y, int w, int h, uint32_t color, int alpha)
{
    int x0 = imax(x, 0), y0 = imax(y, 0), x1 = imin(x + w, c->w), y1 = imin(y + h, c->h);
    for (int j = y0; j < y1; j++) {
        uint32_t *row = c->px + (size_t)j * c->stride;
        for (int i = x0; i < x1; i++) row[i] = gfx_blend(row[i], color, alpha);
    }
}

/* ---- anti-aliased shapes ------------------------------------------------------------------------ */

static uint32_t Isqrt(uint64_t v)
{
    uint64_t r = 0, bit = 1ULL << 62;
    while (bit > v) bit >>= 2;
    while (bit) {
        if (v >= r + bit) { v -= r + bit; r = (r >> 1) + bit; } else r >>= 1;
        bit >>= 2;
    }
    return (uint32_t)r;
}

/* Coverage (0..255) of pixel (px,py) inside a w x h rounded rectangle with corner radius r. */
static int RRCov(int px, int py, int w, int h, int r)
{
    if (px < 0 || py < 0 || px >= w || py >= h) return 0;
    if (r <= 0) return 255;
    int cx = px < r ? r : (px >= w - r ? w - r : -1);
    int cy = py < r ? r : (py >= h - r ? h - r : -1);
    if (cx < 0 || cy < 0) return 255;
    /* distance from the corner circle's centre, in 1/16 px */
    int64_t dx = (int64_t)(px * 2 + 1 - cx * 2) * 8, dy = (int64_t)(py * 2 + 1 - cy * 2) * 8;
    int64_t dist = Isqrt((uint64_t)(dx * dx + dy * dy));          /* = 8 * |d| in half-px = 16 * |d| in px */
    int64_t diff = (int64_t)r * 16 - dist;
    return (int)iclamp((int)((diff + 8) * 255 / 16), 0, 255);
}

static void Px(CANVAS *c, int x, int y, uint32_t color, int a)
{
    if (a <= 0 || x < 0 || y < 0 || x >= c->w || y >= c->h) return;
    uint32_t *p = c->px + (size_t)y * c->stride + x;
    *p = gfx_blend(*p, color, a);
}

void gfx_round_fill(CANVAS *c, int x, int y, int w, int h, int r, uint32_t color, int alpha)
{
    if (w <= 0 || h <= 0) return;
    r = imin(r, imin(w, h) / 2);
    for (int j = 0; j < h; j++) {
        int py = y + j;
        if (py < 0 || py >= c->h) continue;
        bool edge_row = j < r || j >= h - r;
        int mid0 = r, mid1 = w - r;
        if (!edge_row) { mid0 = 0; mid1 = w; }
        /* flat middle span */
        int sx0 = imax(x + mid0, 0), sx1 = imin(x + mid1, c->w);
        uint32_t *row = c->px + (size_t)py * c->stride;
        for (int i = sx0; i < sx1; i++) row[i] = gfx_blend(row[i], color, alpha);
        if (edge_row) {
            for (int i = 0; i < mid0; i++) Px(c, x + i, py, color, RRCov(i, j, w, h, r) * alpha / 255);
            for (int i = mid1; i < w; i++) Px(c, x + i, py, color, RRCov(i, j, w, h, r) * alpha / 255);
        }
    }
}

void gfx_round_outline(CANVAS *c, int x, int y, int w, int h, int r, uint32_t color, int alpha)
{
    if (w < 3 || h < 3) return;
    r = imin(r, imin(w, h) / 2);
    int ri = imax(r - 1, 0);
    int i_lo = imax(0, -x), i_hi = imin(w, c->w - x);                 /* only the columns that are on the canvas */
    for (int j = 0; j < h; j++) {
        if (y + j < 0 || y + j >= c->h) continue;
        bool edge_row = j == 0 || j == h - 1 || j < r || j >= h - r;
        for (int i = i_lo; i < i_hi; i++) {
            bool edge_col = i == 0 || i == w - 1 || i < r || i >= w - r;
            if (!edge_row && !edge_col) { i = w - r - 1 >= i ? w - r - 1 : i; continue; }
            int outer = RRCov(i, j, w, h, r), inner = RRCov(i - 1, j - 1, w - 2, h - 2, ri);
            int cov = outer - inner;
            if (cov > 0) Px(c, x + i, y + j, color, cov * alpha / 255);
        }
    }
}

void gfx_circle(CANVAS *c, int cx, int cy, int r, uint32_t color, int alpha)
{
    gfx_round_fill(c, cx - r, cy - r, 2 * r, 2 * r, r, color, alpha);
}

void gfx_ring(CANVAS *c, int cx, int cy, int r, int t, uint32_t color, int alpha)
{
    for (int j = -r; j < r; j++)
        for (int i = -r; i < r; i++) {
            int outer = RRCov(i + r, j + r, 2 * r, 2 * r, r);
            if (!outer) continue;
            int inner = RRCov(i + r - t, j + r - t, 2 * (r - t), 2 * (r - t), r - t);
            int cov = outer - inner;
            if (cov > 0) Px(c, cx + i, cy + j, color, cov * alpha / 255);
        }
}

void gfx_shadow(CANVAS *c, int x, int y, int w, int h, int r, int size, int dy, int alpha)
{
    for (int i = size; i >= 1; i--) {                   /* ring layers, faintest outside */
        int a = alpha * (size - i + 1) * (size - i + 1) / (size * size);
        gfx_round_outline(c, x - i, y - i + dy, w + 2 * i, h + 2 * i, r + i, 0x000000, a);
    }
}

void gfx_line(CANVAS *c, int x0, int y0, int x1, int y1, uint32_t color, int alpha)
{
    int dx = x1 > x0 ? x1 - x0 : x0 - x1, dy = -(y1 > y0 ? y1 - y0 : y0 - y1);
    int sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1, err = dx + dy;
    for (;;) {
        Px(c, x0, y0, color, alpha);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

/* Copies 'src' to (dx,dy), trimming the bottom corners to radius r. */
void gfx_blit_round(CANVAS *dst, int dx, int dy, const CANVAS *src, int r)
{
    int h = src->h;
    for (int j = 0; j < h; j++) {
        int inset = 0;
        if (r > 0 && j >= h - r) {
            int k = j - (h - r);                         /* 0..r-1 from the start of the corner */
            int d = r - k;                               /* vertical distance to the arc centre line */
            int span = (int)Isqrt((uint64_t)(r * r - (d - 1) * (d - 1)));
            inset = r - span;
        }
        gfx_blit(dst, dx + inset, dy + j, src, inset, j, src->w - 2 * inset, 1);
    }
}

/* ---- UTF-8 ---------------------------------------------------------------------------------------- */

uint32_t utf8_next(const char **pp)
{
    const uint8_t *p = (const uint8_t *)*pp;
    uint32_t c = *p++;
    if (c < 0x80) { *pp = (const char *)p; return c; }
    int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
    if (!extra) { *pp = (const char *)p; return '?'; }
    c &= 0x3F >> extra;
    for (int i = 0; i < extra; i++) {
        if ((*p & 0xC0) != 0x80) break;
        c = (c << 6) | (*p++ & 0x3F);
    }
    *pp = (const char *)p;
    return c;
}

int utf8_encode(uint32_t cp, char *o)
{
    if (cp < 0x80) { o[0] = (char)cp; return 1; }
    if (cp < 0x800) { o[0] = (char)(0xC0 | (cp >> 6)); o[1] = (char)(0x80 | (cp & 0x3F)); return 2; }
    if (cp < 0x10000) {
        o[0] = (char)(0xE0 | (cp >> 12)); o[1] = (char)(0x80 | ((cp >> 6) & 0x3F)); o[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    o[0] = (char)(0xF0 | (cp >> 18)); o[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    o[2] = (char)(0x80 | ((cp >> 6) & 0x3F)); o[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

/* ---- proportional fonts --------------------------------------------------------------------------------- */

struct FONT {
    uint8_t *data;
    int      ascent, descent, height, count;
    uint8_t *table, *blob;
};

#define ENTRY_SIZE 18

static FONT FontSlots[FONT_COUNT_IDS];
static bool FontTried[FONT_COUNT_IDS];

static FONT *FontLoad(const char *path, FONT *f)
{
    ABI_STAT st;
    if (u_stat(path, &st) < 0 || st.size < 16) return 0;
    uint8_t *buf = malloc((size_t)st.size);
    int fd = u_open(path, OPEN_READ);
    if (!buf || fd < 0) return 0;
    size_t have = 0;
    long n;
    while (have < st.size && (n = u_read(fd, buf + have, (size_t)st.size - have)) > 0) have += (size_t)n;
    u_close(fd);
    if (have < st.size || memcmp(buf, "FNT1", 4)) return 0;
    int16_t asc, desc, hgt;
    uint16_t cnt;
    memcpy(&asc, buf + 4, 2); memcpy(&desc, buf + 6, 2); memcpy(&hgt, buf + 8, 2); memcpy(&cnt, buf + 10, 2);
    f->data = buf; f->ascent = asc; f->descent = desc; f->height = hgt; f->count = cnt;
    f->table = buf + 12;
    f->blob = f->table + (size_t)cnt * ENTRY_SIZE;
    return f;
}

const char *const FontFamilyNames[FONT_FAMILIES] = { "Inter", "Segoe UI", "Arial", "Calibri", "Tahoma" };
static const char *const FontFamilyFiles[FONT_FAMILIES] = { "", "segoe-", "arial-", "calibri-", "tahoma-" };
static int FontFamily;

bool gfx_font_family_installed(int family)
{
    if (family == 0) return true;
    if (family < 0 || family >= FONT_FAMILIES) return false;
    char path[64];
    ABI_STAT st;
    RtlFormat(path, sizeof(path), "/usr/share/fonts/%sui.fnt", FontFamilyFiles[family]);
    return u_stat(path, &st) == 0;
}

void gfx_set_font_family(int family)
{
    if (family < 0 || family >= FONT_FAMILIES || family == FontFamily) return;
    FontFamily = family;
    for (int i = 0; i < FONT_COUNT_IDS; i++) FontTried[i] = false;      /* load again with the new family */
}

FONT *gfx_font(int id)
{
    static const char *const names[] = { "ui", "ui-b", "ui-s", "ui-h", "ui-xl", "mono" };
    if (id < 0 || id >= FONT_COUNT_IDS) return 0;
    if (!FontTried[id]) {
        FontTried[id] = true;
        static FONT Loaded[FONT_COUNT_IDS][FONT_FAMILIES];      /* a slot per family: switching never frees glyph data a window still uses */
        FONT *slot = &Loaded[id][FontFamily];
        char path[64];
        RtlFormat(path, sizeof(path), "/usr/share/fonts/%s%s.fnt", FontFamilyFiles[FontFamily], names[id]);
        if (!slot->data && !FontLoad(path, slot)) {
            slot = &Loaded[id][0];                                                  /* the family has no such file: Inter */
            RtlFormat(path, sizeof(path), "/usr/share/fonts/%s.fnt", names[id]);
            if (!slot->data && !FontLoad(path, slot)) slot->data = 0;
        }
        FontSlots[id] = *slot;
    }
    return FontSlots[id].data ? &FontSlots[id] : 0;
}

int font_height(const FONT *f) { return f ? f->height : FONT_CH_H; }
int font_ascent(const FONT *f) { return f ? f->ascent : 12; }

typedef struct { uint32_t cp; int16_t bx, by; uint16_t w, h, adv; uint32_t off; } __attribute__((packed)) GLYPH;

static bool FindGlyph(const FONT *f, uint32_t cp, GLYPH *g)
{
    int lo = 0, hi = f->count - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        memcpy(g, f->table + (size_t)mid * ENTRY_SIZE, ENTRY_SIZE);
        if (g->cp == cp) return true;
        if (g->cp < cp) lo = mid + 1; else hi = mid - 1;
    }
    return false;
}

int gfx_text_f(CANVAS *c, const FONT *f, int x, int y, const char *s, uint32_t color, int alpha)
{
    if (!f) return gfx_text(c, x, y, s, color, -1);
    int x0 = x;
    while (*s) {
        uint32_t cp = utf8_next(&s);
        GLYPH g;
        if (!FindGlyph(f, cp, &g) && !FindGlyph(f, '?', &g)) continue;
        const uint8_t *a = f->blob + g.off;
        int gx = x + g.bx, gy = y + f->ascent - g.by;
        for (int j = 0; j < g.h; j++) {
            int py = gy + j;
            if (py < 0 || py >= c->h) { a += g.w; continue; }
            uint32_t *row = c->px + (size_t)py * c->stride;
            for (int i = 0; i < g.w; i++) {
                int px = gx + i, cov = a[i];
                if (cov && px >= 0 && px < c->w) row[px] = gfx_blend(row[px], color, cov * alpha / 255);
            }
            a += g.w;
        }
        x += g.adv;
    }
    return x - x0;
}

int gfx_text_wf(const FONT *f, const char *s)
{
    if (!f) return gfx_text_w(s);
    int w = 0;
    while (*s) {
        GLYPH g;
        uint32_t cp = utf8_next(&s);
        if (FindGlyph(f, cp, &g) || FindGlyph(f, '?', &g)) w += g.adv;
    }
    return w;
}

int gfx_text_fit(const FONT *f, const char *s, int max_w, char *out, size_t cap)
{
    if (gfx_text_wf(f, s) <= max_w) { strlcpy(out, s, cap); return gfx_text_wf(f, s); }
    size_t n = 0;
    int w = 0, dots = gfx_text_wf(f, "...");
    const char *p = s;
    while (*p) {
        const char *q = p;
        uint32_t cp = utf8_next(&q);
        char one[5] = { 0 };
        utf8_encode(cp, one);
        int cw = gfx_text_wf(f, one);
        if (w + cw + dots > max_w || n + 8 >= cap) break;
        memcpy(out + n, p, (size_t)(q - p));
        n += (size_t)(q - p);
        w += cw;
        p = q;
    }
    strlcpy(out + n, "...", cap - n);
    return w + dots;
}

int gfx_text_c(CANVAS *c, const FONT *f, int cx, int y, const char *s, uint32_t color)
{
    int w = gfx_text_wf(f, s);
    gfx_text_f(c, f, cx - w / 2, y, s, color, 255);
    return w;
}

/* ---- 8x16 bitmap font ---------------------------------------------------------------------------------------- */

static const uint8_t *Glyph(uint32_t cp)
{
    int lo = 0, hi = FONT_COUNT - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (font_codes[mid] == cp) return font_bits[mid];
        if (font_codes[mid] < cp) lo = mid + 1; else hi = mid - 1;
    }
    return 0;
}

int gfx_glyph(CANVAS *c, int x, int y, uint32_t cp, uint32_t fg, int64_t bg)
{
    const uint8_t *g = Glyph(cp);
    if (!g && cp != ' ') g = Glyph('?');
    if (x + FONT_W <= 0 || y + FONT_H <= 0 || x >= c->w || y >= c->h) return FONT_W;
    for (int j = 0; j < FONT_H; j++) {
        int py = y + j;
        if (py < 0 || py >= c->h) continue;
        uint32_t *row = c->px + (size_t)py * c->stride;
        uint8_t bits = g ? g[j] : 0;
        for (int i = 0; i < FONT_W; i++) {
            int px = x + i;
            if (px < 0 || px >= c->w) continue;
            if (bits & (0x80 >> i)) row[px] = fg;
            else if (bg >= 0) row[px] = (uint32_t)bg;
        }
    }
    return FONT_W;
}

int gfx_text_n(CANVAS *c, int x, int y, const char *s, int max_chars, uint32_t fg, int64_t bg)
{
    int n = 0, x0 = x;
    while (*s && (max_chars < 0 || n < max_chars)) {
        x += gfx_glyph(c, x, y, utf8_next(&s), fg, bg);
        n++;
    }
    return x - x0;
}

int gfx_text(CANVAS *c, int x, int y, const char *s, uint32_t fg, int64_t bg) { return gfx_text_n(c, x, y, s, -1, fg, bg); }

int gfx_text_w(const char *s)
{
    int n = 0;
    while (*s) { utf8_next(&s); n++; }
    return n * FONT_W;
}

/* ---- glass panels for app user interfaces ---------------------------------------------------------------- */

void gfx_glass(CANVAS *c, int x, int y, int w, int h, int r, uint32_t tint, int alpha)
{
    /* a frosted panel for app UIs: a translucent tint over whatever soft colour is behind, a hairline border */
    gfx_round_fill(c, x, y, w, h, r, tint, alpha);
    gfx_round_outline(c, x, y, w, h, r, gfx_mix(0x808080, tint, 160), 120);
}
void gfx_fill_t(CANVAS *c, int x, int y, int w, int h, uint32_t color, int transp)
{
    int x1 = x + w, y1 = y + h;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x1 > c->w) x1 = c->w;
    if (y1 > c->h) y1 = c->h;
    uint32_t px = (color & 0xFFFFFF) | ((uint32_t)(transp < 0 ? 0 : transp > 254 ? 254 : transp) << 24);
    for (int j = y; j < y1; j++) for (int i = x; i < x1; i++) c->px[(size_t)j * c->stride + i] = px;
}