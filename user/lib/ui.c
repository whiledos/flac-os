#include "ustatic.h"
#include "ui.h"

/* ---- icons ----------------------------------------------------------------------------------------- */

static void Line2(CANVAS *c, int x0, int y0, int x1, int y1, uint32_t col)
{
    gfx_line(c, x0, y0, x1, y1, col, 255);
    gfx_line(c, x0 + 1, y0, x1 + 1, y1, col, 140);
    gfx_line(c, x0, y0 + 1, x1, y1 + 1, col, 140);
}

/* ---- icon pack (Fluent UI System Icons + Fluent Emoji 3D, baked by tools/genicons.py) -------------------------------- */

static uint8_t *Pak;
static uint32_t PakCount;
static bool PakTried;

typedef struct { char name[24]; uint8_t kind, pad; uint16_t size; uint32_t offset; } __attribute__((packed)) PAK_ENTRY;

static void PakLoad(void)
{
    PakTried = true;
    ABI_STAT st;
    if (u_stat("/usr/share/icons/icons.pak", &st) < 0 || st.size < 8) return;
    uint8_t *buf = malloc((size_t)st.size);
    int fd = u_open("/usr/share/icons/icons.pak", OPEN_READ);
    if (!buf || fd < 0) return;
    size_t have = 0;
    long n;
    while (have < st.size && (n = u_read(fd, buf + have, (size_t)st.size - have)) > 0) have += (size_t)n;
    u_close(fd);
    if (have < st.size || memcmp(buf, "ICP1", 4)) return;
    memcpy(&PakCount, buf + 4, 4);
    Pak = buf;
}

static const char *const IconNames[ICON_COUNT] = {
    [ICON_FOLDER] = "app.folder", [ICON_FILE] = "app.file", [ICON_TERMINAL] = "app.terminal", [ICON_NOTEPAD] = "app.notepad",
    [ICON_CHART] = "app.chart", [ICON_CLOCK] = "app.clock", [ICON_GEAR] = "app.gear", [ICON_BROWSER] = "app.globe",
    [ICON_DISPLAY] = "g.display", [ICON_BRUSH] = "g.brush", [ICON_KEYBOARD] = "g.keyboard", [ICON_INFO] = "g.info",
    [ICON_UP] = "g.up", [ICON_REFRESH] = "g.sync", [ICON_PLUS] = "g.add", [ICON_TRASH] = "g.delete", [ICON_SEARCH] = "g.search",
    [ICON_POWER] = "g.power", [ICON_CLOSE] = "g.close", [ICON_MIN] = "g.min", [ICON_MAX] = "g.max", [ICON_RESTORE] = "g.restore",
    [ICON_CHEVRON_R] = "g.chev_r", [ICON_CHEVRON_D] = "g.chev_d", [ICON_CHECK] = "g.check", [ICON_PERSON] = "g.person",
    [ICON_LIST] = "g.list", [ICON_GRID] = "g.grid", [ICON_RENAME] = "g.rename", [ICON_HOME] = "g.home", [ICON_SAVE] = "g.save",
    [ICON_ARROW_L] = "g.left", [ICON_ARROW_R] = "g.right", [ICON_LOCK] = "g.lock", [ICON_RELOAD] = "g.reload", [ICON_STAR] = "g.star",
    [ICON_G_CLOCK] = "g.clock", [ICON_G_APPS] = "g.notepad", [ICON_G_FOLDER] = "g.folder", [ICON_G_FILE] = "g.file",
    [ICON_G_GEAR] = "g.settings", [ICON_G_CHART] = "g.chart", [ICON_G_GLOBE] = "g.globe", [ICON_INSTALL] = "app.desktop", [ICON_CALC] = "app.calc", [ICON_NETSURF] = "app.netsurf",
};

static bool PakDraw(CANVAS *c, const char *name, int cx, int cy, int size, uint32_t col)
{
    if (!PakTried) PakLoad();
    if (!Pak) return false;
    const PAK_ENTRY *best = 0;
    const PAK_ENTRY *tab = (const PAK_ENTRY *)(Pak + 8);
    for (uint32_t i = 0; i < PakCount; i++) {
        if (strcmp(tab[i].name, name)) continue;
        if (!best || (tab[i].size >= size && (best->size < size || tab[i].size < best->size)) ||
            (best->size < size && tab[i].size > best->size))
            best = &tab[i];
    }
    if (!best) return false;
    int sz = best->size, x0 = cx - size / 2, y0 = cy - size / 2;
    const uint8_t *d = Pak + best->offset;
    for (int j = 0; j < size; j++) {
        int py = y0 + j;
        if (py < 0 || py >= c->h) continue;
        int sj = j * sz / size;
        uint32_t *row = c->px + (size_t)py * c->stride;
        for (int i = 0; i < size; i++) {
            int px = x0 + i;
            if (px < 0 || px >= c->w) continue;
            int si = i * sz / size;
            if (best->kind == 0) {
                int a = d[sj * sz + si];
                if (a) row[px] = gfx_blend(row[px], col, a);
            } else {
                const uint8_t *s = d + ((size_t)sj * sz + si) * 4;
                if (s[3]) row[px] = gfx_blend(row[px], RGB(s[2], s[1], s[0]), s[3]);
            }
        }
    }
    return true;
}

static void IconVector(CANVAS *c, int icon, int cx, int cy, int size, uint32_t col);

void ui_icon(CANVAS *c, int icon, int cx, int cy, int size, uint32_t col)
{
    const char *name = icon >= 0 && icon < ICON_COUNT ? IconNames[icon] : 0;
    if (name && PakDraw(c, name, cx, cy, size, col)) return;
    IconVector(c, icon, cx, cy, size, col);
}

static void IconVector(CANVAS *c, int icon, int cx, int cy, int size, uint32_t col)
{
    int x0 = cx - size / 2, y0 = cy - size / 2;
#define S(v) ((v) * size / 24)
#define X(v) (x0 + S(v))
#define Y(v) (y0 + S(v))
    switch (icon) {
    case ICON_FOLDER:
        gfx_round_fill(c, X(2), Y(4), S(9), S(6), S(2), gfx_mix(col, 0x000000, 70), 255);
        gfx_round_fill(c, X(2), Y(7), S(20), S(13), S(2), col, 255);
        gfx_fill_a(c, X(3), Y(8), S(18), 1, 0xFFFFFF, 90);
        break;
    case ICON_FILE:
        gfx_round_fill(c, X(5), Y(2), S(14), S(20), S(2), 0xF5F5F5, 255);
        gfx_round_outline(c, X(5), Y(2), S(14), S(20), S(2), 0x9A9A9A, 255);
        for (int i = 0; i < 4; i++) gfx_fill(c, X(8), Y(8 + i * 3), S(8), 1 + size / 24, 0x9A9A9A);
        break;
    case ICON_TERMINAL:
        gfx_round_fill(c, X(2), Y(4), S(20), S(16), S(3), 0x1E1E1E, 255);
        gfx_round_outline(c, X(2), Y(4), S(20), S(16), S(3), 0x555555, 255);
        Line2(c, X(6), Y(8), X(10), Y(12), col);
        Line2(c, X(10), Y(12), X(6), Y(16), col);
        gfx_fill(c, X(12), Y(16), S(6), 2, 0xFFFFFF);
        break;
    case ICON_NOTEPAD:
        gfx_round_fill(c, X(4), Y(3), S(16), S(19), S(2), 0xFAFAFA, 255);
        gfx_round_fill(c, X(4), Y(3), S(16), S(5), S(2), col, 255);
        gfx_fill(c, X(4), Y(6), S(16), S(2), col);
        for (int i = 0; i < 3; i++) gfx_fill(c, X(7), Y(11 + i * 3), S(10), 1 + size / 24, 0xA0A0A0);
        break;
    case ICON_CHART:
        gfx_round_fill(c, X(3), Y(12), S(5), S(9), 1, 0x4FC3F7, 255);
        gfx_round_fill(c, X(10), Y(4), S(5), S(17), 1, col, 255);
        gfx_round_fill(c, X(17), Y(8), S(5), S(13), 1, 0xFFB74D, 255);
        break;
    case ICON_CLOCK:
        gfx_circle(c, cx, cy, S(10), 0xFAFAFA, 255);
        gfx_ring(c, cx, cy, S(10), 2, col, 255);
        Line2(c, cx, cy, cx, cy - S(6), 0x303030);
        Line2(c, cx, cy, cx + S(4), cy + S(2), 0x303030);
        break;
    case ICON_GEAR: {
        gfx_ring(c, cx, cy, S(7), S(3), col, 255);
        static const int dx[8] = { 0, 7, 10, 7, 0, -7, -10, -7 }, dy[8] = { -10, -7, 0, 7, 10, 7, 0, -7 };
        for (int i = 0; i < 8; i++) gfx_round_fill(c, cx + S(dx[i]) - S(2), cy + S(dy[i]) - S(2), S(4), S(4), 1, col, 255);
        gfx_circle(c, cx, cy, S(2), col, 255);
        break;
    }
    case ICON_START:
        gfx_round_fill(c, X(2), Y(2), S(9), S(9), 1, col, 255);
        gfx_round_fill(c, X(13), Y(2), S(9), S(9), 1, col, 255);
        gfx_round_fill(c, X(2), Y(13), S(9), S(9), 1, col, 255);
        gfx_round_fill(c, X(13), Y(13), S(9), S(9), 1, col, 255);
        break;
    case ICON_DISPLAY:
        gfx_round_outline(c, X(2), Y(4), S(20), S(13), S(2), col, 255);
        gfx_round_outline(c, X(3), Y(5), S(18) , S(11), S(2), col, 255);
        gfx_fill(c, X(9), Y(18), S(6), 2, col);
        gfx_fill(c, X(7), Y(20), S(10), 2, col);
        break;
    case ICON_BRUSH:
        gfx_circle(c, cx, cy, S(10), col, 255);
        gfx_circle(c, cx - S(4), cy - S(3), S(2), 0xFFFFFF, 230);
        gfx_circle(c, cx + S(2), cy - S(5), S(2), 0xFFD54F, 255);
        gfx_circle(c, cx + S(5), cy + S(1), S(2), 0x81D4FA, 255);
        gfx_circle(c, cx - S(1), cy + S(5), S(3), 0x303030, 120);
        break;
    case ICON_KEYBOARD:
        gfx_round_outline(c, X(2), Y(6), S(20), S(12), S(2), col, 255);
        for (int r = 0; r < 2; r++) for (int k = 0; k < 5; k++) gfx_fill(c, X(5 + k * 3), Y(9 + r * 3), S(2), S(2), col);
        gfx_fill(c, X(7), Y(15), S(10), 2, col);
        break;
    case ICON_INFO:
        gfx_circle(c, cx, cy, S(10), col, 255);
        gfx_fill(c, cx - 1, cy - S(1), 3, S(7), 0xFFFFFF);
        gfx_fill(c, cx - 1, cy - S(5), 3, 3, 0xFFFFFF);
        break;
    case ICON_UP:
        Line2(c, cx, cy + S(7), cx, cy - S(7), col);
        Line2(c, cx, cy - S(7), cx - S(5), cy - S(2), col);
        Line2(c, cx, cy - S(7), cx + S(5), cy - S(2), col);
        break;
    case ICON_ARROW_L:
        Line2(c, cx + S(7), cy, cx - S(7), cy, col);
        Line2(c, cx - S(7), cy, cx - S(2), cy - S(5), col);
        Line2(c, cx - S(7), cy, cx - S(2), cy + S(5), col);
        break;
    case ICON_ARROW_R:
        Line2(c, cx - S(7), cy, cx + S(7), cy, col);
        Line2(c, cx + S(7), cy, cx + S(2), cy - S(5), col);
        Line2(c, cx + S(7), cy, cx + S(2), cy + S(5), col);
        break;
    case ICON_REFRESH:
        gfx_ring(c, cx, cy, S(8), 2, col, 255);
        Line2(c, cx + S(4), cy - S(8), cx + S(9), cy - S(8), col);
        Line2(c, cx + S(9), cy - S(8), cx + S(9), cy - S(3), col);
        break;
    case ICON_PLUS:
        Line2(c, cx - S(7), cy, cx + S(7), cy, col);
        Line2(c, cx, cy - S(7), cx, cy + S(7), col);
        break;
    case ICON_TRASH:
        gfx_fill(c, X(5), Y(5), S(14), 2, col);
        gfx_fill(c, X(9), Y(3), S(6), 2, col);
        gfx_round_outline(c, X(6), Y(7), S(12), S(14), 2, col, 255);
        gfx_fill(c, X(10), Y(10), 1 + size / 24, S(8), col);
        gfx_fill(c, X(13), Y(10), 1 + size / 24, S(8), col);
        break;
    case ICON_SEARCH:
        gfx_ring(c, cx - S(2), cy - S(2), S(7), 2, col, 255);
        Line2(c, cx + S(3), cy + S(3), cx + S(9), cy + S(9), col);
        break;
    case ICON_POWER:
        gfx_ring(c, cx, cy + 1, S(8), 2, col, 255);
        Line2(c, cx, cy - S(10), cx, cy - S(1), col);
        break;
    case ICON_CLOSE:
        Line2(c, cx - S(5), cy - S(5), cx + S(5), cy + S(5), col);
        Line2(c, cx - S(5), cy + S(5), cx + S(5), cy - S(5), col);
        break;
    case ICON_MIN:
        gfx_fill(c, cx - S(5), cy, S(11), 1, col);
        break;
    case ICON_MAX:
        gfx_rect(c, cx - S(5), cy - S(5), S(11), S(11), col);
        break;
    case ICON_RESTORE:
        gfx_rect(c, cx - S(5), cy - S(2), S(8), S(8), col);
        gfx_hline(c, cx - S(2), cy - S(5), S(8), col);
        gfx_vline(c, cx + S(6), cy - S(5), S(8), col);
        gfx_hline(c, cx + S(3), cy + S(2), S(4), col);
        gfx_vline(c, cx - S(2), cy - S(5), S(3), col);
        break;
    case ICON_CHEVRON_R:
        Line2(c, cx - S(2), cy - S(5), cx + S(3), cy, col);
        Line2(c, cx + S(3), cy, cx - S(2), cy + S(5), col);
        break;
    case ICON_CHEVRON_D:
        Line2(c, cx - S(5), cy - S(2), cx, cy + S(3), col);
        Line2(c, cx, cy + S(3), cx + S(5), cy - S(2), col);
        break;
    case ICON_CHECK:
        Line2(c, cx - S(6), cy, cx - S(2), cy + S(4), col);
        Line2(c, cx - S(2), cy + S(4), cx + S(6), cy - S(5), col);
        break;
    case ICON_PERSON:
        gfx_circle(c, cx, cy - S(4), S(5), col, 255);
        gfx_round_fill(c, cx - S(8), cy + S(3), S(16), S(9), S(4), col, 255);
        break;
    case ICON_LIST:
        for (int i = 0; i < 3; i++) { gfx_fill(c, X(3), Y(5 + i * 6), S(3), 2, col); gfx_fill(c, X(8), Y(5 + i * 6), S(13), 2, col); }
        break;
    case ICON_GRID:
        for (int i = 0; i < 2; i++) for (int j = 0; j < 2; j++) gfx_round_outline(c, X(3 + i * 10), Y(3 + j * 10), S(8), S(8), 1, col, 255);
        break;
    case ICON_RENAME:
        gfx_round_outline(c, X(2), Y(6), S(20), S(12), S(2), col, 255);
        gfx_fill(c, X(6), Y(9), 1 + size / 24, S(6), col);
        gfx_fill(c, X(5), Y(9), S(3), 1, col);
        gfx_fill(c, X(5), Y(14), S(3), 1, col);
        break;
    case ICON_HOME:
        Line2(c, X(3), Y(12), X(12), Y(4), col);
        Line2(c, X(12), Y(4), X(21), Y(12), col);
        gfx_round_outline(c, X(6), Y(11), S(12), S(9), 1, col, 255);
        break;
    case ICON_SAVE:
        gfx_round_outline(c, X(4), Y(4), S(16), S(16), S(2), col, 255);
        gfx_fill(c, X(7), Y(4), S(9), S(5), col);
        gfx_round_outline(c, X(7), Y(13), S(10), S(7), 1, col, 255);
        break;
    }
#undef S
#undef X
#undef Y
}

/* ---- widgets ----------------------------------------------------------------------------------------- */

void ui_card(CANVAS *c, int x, int y, int w, int h)
{
    gfx_round_fill(c, x, y, w, h, 6, Th.surface, 255);
    gfx_round_outline(c, x, y, w, h, 6, Th.border, 255);
}

void ui_button(CANVAS *c, int x, int y, int w, int h, const char *label, int state, bool accent)
{
    FONT *f = gfx_font(FONT_UI);
    uint32_t bg, fg;
    if (accent) {
        bg = state == UI_PRESSED ? Th.accent_press : state == UI_HOVER ? Th.accent_hover : Th.accent;
        fg = Th.on_accent;
    } else {
        bg = state == UI_PRESSED ? Th.press : state == UI_HOVER ? Th.hover : Th.surface2;
        fg = state == UI_DISABLED ? Th.text3 : Th.text;
    }
    gfx_round_fill(c, x, y, w, h, 4, bg, 255);
    if (!accent) gfx_round_outline(c, x, y, w, h, 4, Th.border, 255);
    gfx_text_c(c, f, x + w / 2, y + (h - font_height(f)) / 2, label, fg);
}

void ui_icon_button(CANVAS *c, int x, int y, int w, int h, int icon, const char *label, int state)
{
    FONT *f = gfx_font(FONT_UI);
    if (state != UI_NORMAL) gfx_round_fill(c, x, y, w, h, 4, state == UI_PRESSED ? Th.press : Th.hover, 255);
    uint32_t col = state == UI_DISABLED ? Th.text3 : Th.text;
    ui_icon(c, icon, x + 16, y + h / 2, 18, col);
    if (label && *label) gfx_text_f(c, f, x + 30, y + (h - font_height(f)) / 2, label, col, 255);
}

void ui_toggle(CANVAS *c, int x, int y, bool on, int state)
{
    if (on) gfx_round_fill(c, x, y, 40, 20, 10, state == UI_HOVER ? Th.accent_hover : Th.accent, 255);
    else {
        gfx_round_fill(c, x, y, 40, 20, 10, Th.surface, 255);
        gfx_round_outline(c, x, y, 40, 20, 10, Th.text2, 255);
    }
    int kx = on ? x + 40 - 14 : x + 4;
    gfx_circle(c, kx + 5, y + 10, state == UI_PRESSED ? 6 : 5, on ? Th.on_accent : Th.text2, 255);
}

/* The FlacOS mark: three diagonals from bottom-left to top-right, the middle one longest. Smooth round-capped
 * strokes by 4x4 supersampling; 'size' is the width of the box in pixels. */
void ui_flac_mark(CANVAS *c, int cx, int cy, int size, uint32_t color)
{
    static const int L[3][4] = { { -36, 0, 0, -36 }, { -28, 28, 28, -28 }, { 0, 36, 36, 0 } };   /* 1/4 px at size 24 */
    int R = size / 2, hw = size * 5 / 24 < 3 ? 3 : size * 5 / 24;
    for (int py = -R; py < R; py++)
        for (int px = -R; px < R; px++) {
            int hit = 0;
            for (int sy = 0; sy < 4; sy++)
                for (int sx = 0; sx < 4; sx++) {
                    int X = px * 4 + sx, Y = py * 4 + sy;
                    for (int i = 0; i < 3; i++) {
                        int ax = L[i][0] * size / 24, ay = L[i][1] * size / 24;
                        int bx = L[i][2] * size / 24 - ax, by = L[i][3] * size / 24 - ay;
                        int t = (X - ax) * bx + (Y - ay) * by, len2 = bx * bx + by * by;
                        if (t < 0) t = 0; else if (t > len2) t = len2;
                        int qx = ax + bx * t / len2 - X, qy = ay + by * t / len2 - Y;
                        if (qx * qx + qy * qy <= hw * hw) { hit++; break; }
                    }
                }
            if (!hit) continue;
            int dx = cx + px, dy = cy + py;
            if (dx < 0 || dy < 0 || dx >= c->w || dy >= c->h) continue;
            uint32_t *d = &c->px[(size_t)dy * c->stride + dx];
            *d = gfx_blend(*d, color, hit * 255 / 16);
        }
}

/* Animated switch: p is the knob position 0 (off) .. 256 (on); the track colour and the knob follow it. */
void ui_toggle_p(CANVAS *c, int x, int y, int p, int state)
{
    uint32_t off = Th.dark ? 0x48484A : 0xD1D1D6;
    uint32_t track = gfx_mix(off, state == UI_HOVER ? Th.accent_hover : Th.accent, p);
    gfx_round_fill(c, x, y, 40, 22, 11, track, 255);
    int kx = x + 3 + 18 * p / 256 + (state == UI_PRESSED ? 0 : 0);
    gfx_shadow(c, kx, y + 3, 16, 16, 8, 3, 1, 60);
    gfx_circle(c, kx + 8, y + 11, 8, 0xFFFFFF, 255);
}

void ui_checkbox(CANVAS *c, int x, int y, bool on)
{
    if (on) {
        gfx_round_fill(c, x, y, 18, 18, 4, Th.accent, 255);
        ui_icon(c, ICON_CHECK, x + 9, y + 9, 16, Th.on_accent);
    } else {
        gfx_round_fill(c, x, y, 18, 18, 4, Th.surface, 255);
        gfx_round_outline(c, x, y, 18, 18, 4, Th.text2, 255);
    }
}

void ui_radio(CANVAS *c, int x, int y, bool on)
{
    gfx_circle(c, x + 9, y + 9, 9, on ? Th.accent : Th.surface, 255);
    if (!on) gfx_ring(c, x + 9, y + 9, 9, 1, Th.text2, 255);
    else { gfx_circle(c, x + 9, y + 9, 4, Th.on_accent, 255); }
}

void ui_scrollbar(CANVAS *c, int x, int y, int h, int pos, int view, int total)
{
    if (total <= view || total <= 0) return;
    int th = h * view / total;
    if (th < 24) th = 24;
    int ty = y + (h - th) * pos / (total - view);
    gfx_round_fill(c, x, ty, 4, th, 2, Th.text3, 255);
}

void ui_field(CANVAS *c, int x, int y, int w, int h, const char *text, bool focused)
{
    gfx_round_fill(c, x, y, w, h, 4, Th.surface, 255);
    gfx_round_outline(c, x, y, w, h, 4, Th.border, 255);
    if (focused) gfx_fill(c, x + 3, y + h - 2, w - 6, 2, Th.accent);
    FONT *f = gfx_font(FONT_UI);
    char fit[160];
    gfx_text_fit(f, text, w - 16, fit, sizeof(fit));
    gfx_text_f(c, f, x + 8, y + (h - font_height(f)) / 2, fit, Th.text, 255);
}

void ui_nav_item(CANVAS *c, int x, int y, int w, int h, int icon, const char *label, bool selected, bool hover)
{
    FONT *f = gfx_font(FONT_UI);
    if (selected || hover) gfx_round_fill(c, x, y, w, h, 4, selected ? Th.hover : Th.layer, 255);
    if (selected) gfx_round_fill(c, x, y + h / 2 - 8, 3, 16, 2, Th.accent, 255);
    ui_icon(c, icon, x + 22, y + h / 2, 18, Th.text);
    gfx_text_f(c, f, x + 42, y + (h - font_height(f)) / 2, label, Th.text, 255);
}

/* ---- popup menus inside an application window (Files, ...) -------------------------------------------------------------- */

int ui_menu_height(const UI_MENU_ITEM *it, int n)
{
    int h = 16;
    for (int i = 0; i < n; i++) h += 28 + (it[i].sep ? 9 : 0);
    return h;
}

static int MenuRowY(const UI_MENU_ITEM *it, int i, int y)
{
    int ry = y + 8;
    for (int k = 0; k <= i; k++) {
        if (it[k].sep) ry += 9;
        if (k < i) ry += 28;
    }
    return ry;
}

int ui_menu_hit(const UI_MENU_ITEM *it, int n, int x, int y, int w, int mx, int my)
{
    for (int i = 0; i < n; i++) {
        int ry = MenuRowY(it, i, y);
        if (mx >= x + 6 && mx < x + w - 6 && my >= ry && my < ry + 28) return i;
    }
    return -1;
}

void ui_menu_draw(CANVAS *c, const UI_MENU_ITEM *it, int n, int x, int y, int w, int hover)
{
    int h = ui_menu_height(it, n);
    FONT *f = gfx_font(FONT_UI);
    gfx_shadow(c, x, y, w, h, 10, 14, 5, 70);
    gfx_round_fill(c, x, y, w, h, 10, Th.surface2, 255);
    gfx_round_outline(c, x, y, w, h, 10, Th.border, 255);
    for (int i = 0; i < n; i++) {
        int ry = MenuRowY(it, i, y);
        bool hov = hover == i && !it[i].disabled;
        if (it[i].sep) gfx_hline(c, x + 12, ry - 5, w - 24, Th.border);
        if (hov) gfx_round_fill(c, x + 6, ry, w - 12, 28, 5, Th.accent, 255);
        if (it[i].check) ui_icon(c, ICON_CHECK, x + 20, ry + 14, 14, hov ? Th.on_accent : Th.accent);
        gfx_text_f(c, f, x + 36, ry + (28 - font_height(f)) / 2, it[i].label, hov ? Th.on_accent : (it[i].disabled ? Th.text3 : Th.text), 255);
    }
}
