/*
 * 2D drawing for FlacOS: canvases, alpha blending, anti-aliased rounded shapes, shadows,
 * proportional anti-aliased fonts (Inter, loaded from /usr/share/fonts) and the 8x16 bitmap
 * font (terminal / editor grids). Integer math only: user code never touches the FPU.
 */
#ifndef GFX_H
#define GFX_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

typedef struct CANVAS {
    uint32_t *px;
    int       w, h;
    int       stride;               /* in pixels */
} CANVAS;

#define RGB(r, g, b) (((uint32_t)(r) << 16) | ((uint32_t)(g) << 8) | (uint32_t)(b))

/* ---- basic ---- */
void gfx_fill(CANVAS *c, int x, int y, int w, int h, uint32_t color);
void gfx_hline(CANVAS *c, int x, int y, int w, uint32_t color);
void gfx_vline(CANVAS *c, int x, int y, int h, uint32_t color);
void gfx_rect(CANVAS *c, int x, int y, int w, int h, uint32_t color);          /* 1px outline */
void gfx_blit(CANVAS *dst, int dx, int dy, const CANVAS *src, int sx, int sy, int w, int h);
void gfx_gradient_h(CANVAS *c, int x, int y, int w, int h, uint32_t c1, uint32_t c2);
void gfx_gradient_v(CANVAS *c, int x, int y, int w, int h, uint32_t c1, uint32_t c2);

/* ---- alpha (alpha 0..255) ---- */
uint32_t gfx_blend(uint32_t dst, uint32_t src, int alpha);
uint32_t gfx_mix(uint32_t a, uint32_t b, int t256);                            /* lerp a->b */
/* translucent fill for windows that call gui_set_translucent(): transp 0 = opaque .. 254 = almost see-through */
void gfx_fill_t(CANVAS *c, int x, int y, int w, int h, uint32_t color, int transp);
void gfx_fill_a(CANVAS *c, int x, int y, int w, int h, uint32_t color, int alpha);
void gfx_round_fill(CANVAS *c, int x, int y, int w, int h, int r, uint32_t color, int alpha);
void gfx_round_outline(CANVAS *c, int x, int y, int w, int h, int r, uint32_t color, int alpha);
void gfx_circle(CANVAS *c, int cx, int cy, int r, uint32_t color, int alpha);
void gfx_ring(CANVAS *c, int cx, int cy, int r, int thickness, uint32_t color, int alpha);
void gfx_shadow(CANVAS *c, int x, int y, int w, int h, int r, int size, int dy, int alpha);
void gfx_line(CANVAS *c, int x0, int y0, int x1, int y1, uint32_t color, int alpha);
/* frosted panel for app UIs: a translucent tint with a hairline border */
void gfx_glass(CANVAS *c, int x, int y, int w, int h, int r, uint32_t tint, int alpha);
void gfx_blit_round(CANVAS *dst, int dx, int dy, const CANVAS *src, int r_bottom);   /* clips the bottom corners */

/* ---- proportional fonts ---- */
typedef struct FONT FONT;
enum { FONT_UI, FONT_UI_B, FONT_UI_S, FONT_UI_H, FONT_UI_XL, FONT_MONO, FONT_COUNT_IDS };
#define FONT_FAMILIES 5
extern const char *const FontFamilyNames[FONT_FAMILIES];   /* "Inter", "Segoe UI", "Arial", "Calibri", "Tahoma" */
bool gfx_font_family_installed(int family);               /* the font files of that family are on the disk */
void gfx_set_font_family(int family);                     /* fonts loaded after this call use the family (a missing one falls back to Inter) */
FONT *gfx_font(int id);                                  /* lazily loaded; NULL if the file is missing */
int   font_height(const FONT *f);
int   font_ascent(const FONT *f);
int   gfx_text_f(CANVAS *c, const FONT *f, int x, int y, const char *utf8, uint32_t color, int alpha);   /* y = top of the line */
int   gfx_text_wf(const FONT *f, const char *utf8);
int   gfx_text_fit(const FONT *f, const char *utf8, int max_w, char *out, size_t cap);   /* ellipsis */
int   gfx_text_c(CANVAS *c, const FONT *f, int cx, int y, const char *utf8, uint32_t color);   /* centered at cx */

/* ---- 8x16 bitmap font (monospace grids) ---- */
#define FONT_CH_W 8
#define FONT_CH_H 16
int  gfx_glyph(CANVAS *c, int x, int y, uint32_t cp, uint32_t fg, int64_t bg);   /* returns advance; bg < 0 = transparent */
int  gfx_text(CANVAS *c, int x, int y, const char *utf8, uint32_t fg, int64_t bg);
int  gfx_text_w(const char *utf8);
int  gfx_text_n(CANVAS *c, int x, int y, const char *utf8, int max_chars, uint32_t fg, int64_t bg);

uint32_t utf8_next(const char **p);
int      utf8_encode(uint32_t cp, char *out);

#endif
