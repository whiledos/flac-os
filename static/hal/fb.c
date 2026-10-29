/*
 * Hal: framebuffer text console.
 * 8x8 bitmap font scaled up, a shadow cell buffer (for the cursor and scroll),
 * and a minimal ANSI parser: SGR colours, ESC[2J, ESC[H, ESC[K.
 */
#include "hal.h"
#include "rtl.h"
#include "font8x8.h"

#define MAX_COLS 256
#define MAX_ROWS 128
#define MARGIN   8

typedef struct CELL { uint32_t fg, bg; char ch; } CELL;

static struct {
    uint8_t *base;
    uint32_t w, h, pitch;
    uint8_t  rs, gs, bs;
    bool     ready;
    uint32_t scale, cw, ch, cols, rows, cx, cy, top, left;
    uint32_t fg, bg, def_fg, def_bg;
    bool     cursor_on, bold;
    int      esc, nparam;
    int      params[4];
} F;

static CELL Cells[MAX_ROWS][MAX_COLS];

/* Osaka-Jade flavoured palette (0xRRGGBB). */
static const uint32_t Palette[16] = {
    0x0B1613, 0xE0605E, 0x509475, 0xD9B35F, 0x4F8FBA, 0xB07AB8, 0x2DD5B7, 0xC9D6CF,
    0x3E5650, 0xFF7B78, 0x63E2B7, 0xF2D27A, 0x7FB5E0, 0xD39BDA, 0x71E7D0, 0xF2F7F4,
};

static uint32_t Pack(uint32_t rgb)
{
    uint32_t r = (rgb >> 16) & 0xFF, g = (rgb >> 8) & 0xFF, b = rgb & 0xFF;
    return (r << F.rs) | (g << F.gs) | (b << F.bs);
}

static void DrawCell(uint32_t col, uint32_t row)
{
    CELL *c = &Cells[row][col];
    uint32_t fg = Pack(c->fg), bg = Pack(c->bg);
    unsigned char code = (unsigned char)c->ch;
    const unsigned char *glyph = font8x8_basic[code < 0x80 ? code : '?'];
    uint32_t px = F.left + col * F.cw, py = F.top + row * F.ch;

    for (uint32_t y = 0; y < F.ch; y++) {
        uint32_t *line = (uint32_t *)(F.base + (uint64_t)(py + y) * F.pitch) + px;
        uint32_t gy = y / F.scale;
        uint8_t bits = gy < 8 ? glyph[gy] : 0;
        for (uint32_t x = 0; x < F.cw; x++)
            line[x] = ((bits >> (x / F.scale)) & 1) ? fg : bg;
    }
}

static void DrawCursor(uint32_t col, uint32_t row)
{
    uint32_t fg = Pack(Cells[row][col].fg);
    uint32_t px = F.left + col * F.cw, py = F.top + row * F.ch;
    for (uint32_t y = F.ch - 2 * F.scale; y < F.ch; y++) {
        uint32_t *line = (uint32_t *)(F.base + (uint64_t)(py + y) * F.pitch) + px;
        for (uint32_t x = 0; x < F.cw; x++) line[x] = fg;
    }
}

static void HideCursor(void)
{
    if (F.cursor_on && F.cx < F.cols) DrawCell(F.cx, F.cy);
    F.cursor_on = false;
}

static void FillRowCells(uint32_t row, uint32_t from_col)
{
    for (uint32_t c = from_col; c < F.cols; c++) {
        Cells[row][c].ch = ' ';
        Cells[row][c].fg = F.fg;
        Cells[row][c].bg = F.bg;
    }
}

static void Scroll(void)
{
    uint64_t line_bytes = (uint64_t)F.ch * F.pitch;
    memmove(F.base + (uint64_t)F.top * F.pitch,
            F.base + (uint64_t)F.top * F.pitch + line_bytes,
            line_bytes * (F.rows - 1));
    memmove(&Cells[0][0], &Cells[1][0], sizeof(Cells[0]) * (F.rows - 1));

    FillRowCells(F.rows - 1, 0);
    for (uint32_t c = 0; c < F.cols; c++) DrawCell(c, F.rows - 1);
    F.cy = F.rows - 1;
}

static void NewLine(void)
{
    F.cx = 0;
    if (++F.cy >= F.rows) Scroll();
}

static void PutCell(char ch)
{
    if (F.cx >= F.cols) NewLine();
    Cells[F.cy][F.cx].ch = ch;
    Cells[F.cy][F.cx].fg = F.fg;
    Cells[F.cy][F.cx].bg = F.bg;
    DrawCell(F.cx, F.cy);
    F.cx++;
}

void HalFbClear(void)
{
    if (!F.ready) return;
    F.cursor_on = false;
    uint32_t bg = Pack(F.bg);
    for (uint32_t y = 0; y < F.h; y++) {
        uint32_t *line = (uint32_t *)(F.base + (uint64_t)y * F.pitch);
        for (uint32_t x = 0; x < F.w; x++) line[x] = bg;
    }
    for (uint32_t r = 0; r < F.rows; r++) FillRowCells(r, 0);
    F.cx = F.cy = 0;
}

static void ApplySgr(int p)
{
    if (p == 0)       { F.fg = F.def_fg; F.bg = F.def_bg; F.bold = false; }
    else if (p == 1)  { F.bold = true; }
    else if (p == 22) { F.bold = false; }
    else if (p == 39) { F.fg = F.def_fg; }
    else if (p == 49) { F.bg = F.def_bg; }
    else if (p >= 30 && p <= 37)   F.fg = Palette[(p - 30) + (F.bold ? 8 : 0)];
    else if (p >= 90 && p <= 97)   F.fg = Palette[(p - 90) + 8];
    else if (p >= 40 && p <= 47)   F.bg = Palette[p - 40];
    else if (p >= 100 && p <= 107) F.bg = Palette[(p - 100) + 8];
}

static void CsiFinal(char f)
{
    int n = F.nparam ? F.nparam : 1;
    switch (f) {
    case 'm':
        for (int i = 0; i < n; i++) ApplySgr(F.params[i]);
        break;
    case 'J':
        if (F.params[0] == 2) HalFbClear();
        break;
    case 'H': {
        uint32_t r = F.params[0] > 0 ? F.params[0] - 1 : 0;
        uint32_t c = F.nparam > 1 && F.params[1] > 0 ? F.params[1] - 1 : 0;
        F.cy = r < F.rows ? r : F.rows - 1;
        F.cx = c < F.cols ? c : F.cols - 1;
        break;
    }
    case 'K':
        for (uint32_t c = F.cx; c < F.cols; c++) {
            Cells[F.cy][c].ch = ' ';
            Cells[F.cy][c].fg = F.fg;
            Cells[F.cy][c].bg = F.bg;
            DrawCell(c, F.cy);
        }
        break;
    }
}

static void PutChar(char ch)
{
    if (F.esc == 1) {
        if (ch == '[') { F.esc = 2; F.nparam = 0; memset(F.params, 0, sizeof(F.params)); return; }
        F.esc = 0;
    } else if (F.esc == 2) {
        if (ch >= '0' && ch <= '9') {
            if (F.nparam == 0) F.nparam = 1;
            F.params[F.nparam - 1] = F.params[F.nparam - 1] * 10 + (ch - '0');
            return;
        }
        if (ch == ';') {
            if (F.nparam == 0) F.nparam = 1;
            if (F.nparam < 4) F.nparam++;
            return;
        }
        F.esc = 0;
        CsiFinal(ch);
        return;
    }

    switch (ch) {
    case 0x1B: F.esc = 1; return;
    case '\n': NewLine(); return;
    case '\r': F.cx = 0; return;
    case '\b':
        if (F.cx > 0) F.cx--;
        else if (F.cy > 0) { F.cy--; F.cx = F.cols - 1; }    /* back across a wrapped line */
        return;
    case '\t': {
        uint32_t next = (F.cx + 8) & ~7u;
        while (F.cx < next && F.cx < F.cols) PutCell(' ');
        return;
    }
    default:
        if ((unsigned char)ch >= 0x20) PutCell((unsigned char)ch < 0x7F ? ch : '?');
    }
}

static bool Suspended;

void HalFbSuspend(bool s) { Suspended = s; }

void HalFbWrite(const char *s, size_t n)
{
    if (!F.ready || Suspended) return;
    HideCursor();
    while (n--) PutChar(*s++);
}

void HalFbShowCursor(bool on)
{
    if (!F.ready || Suspended) return;
    HideCursor();
    if (on && F.cx < F.cols) { DrawCursor(F.cx, F.cy); F.cursor_on = true; }
}

void HalFbSetColors(uint32_t fg_rgb, uint32_t bg_rgb)
{
    F.fg = F.def_fg = fg_rgb;
    F.bg = F.def_bg = bg_rgb;
}

bool     HalFbReady(void)  { return F.ready; }
uint32_t HalFbCols(void)   { return F.cols; }
uint32_t HalFbRows(void)   { return F.rows; }
uint32_t HalFbWidth(void)  { return F.w; }
uint32_t HalFbHeight(void) { return F.h; }

bool HalFbInit(const HAL_FB_INFO *info)
{
    if (!info || !info->addr || info->bpp != 32) return false;

    memset(&F, 0, sizeof(F));
    F.base = info->addr;
    F.w = info->width; F.h = info->height; F.pitch = info->pitch;
    F.rs = info->red_shift; F.gs = info->green_shift; F.bs = info->blue_shift;

    F.scale = (F.w >= 1000) ? 2 : 1;
    F.cw = 8 * F.scale;
    F.ch = 9 * F.scale;
    F.left = F.top = MARGIN;
    F.cols = (F.w - 2 * MARGIN) / F.cw;
    F.rows = (F.h - 2 * MARGIN) / F.ch;
    if (F.cols > MAX_COLS) F.cols = MAX_COLS;
    if (F.rows > MAX_ROWS) F.rows = MAX_ROWS;
    if (F.cols < 20 || F.rows < 5) return false;

    F.def_fg = F.fg = Palette[7];
    F.def_bg = F.bg = Palette[0];
    F.ready = true;
    HalFbClear();
    return true;
}
