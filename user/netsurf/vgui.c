/* vgui: see vgui.h. Compiled for Linux (musl) with -DVIVID_FROM_LINUX: the Vivid SDK calls reach the kernel as call numbers 1000 + n. */
#include "vgui.h"
#include "gui.h"
#include "tls.h"

#define TAB_H     32                                                  /* the tab strip above the toolbar */
#define TB_H      48
#define TOP_H     (TAB_H + TB_H)
#define MAX_TABS  8
#define STATUS_H  24

static GUI_WINDOW *Win;
static int ClipX0, ClipY0, ClipX1, ClipY1;                    /* page-relative clip */
static char UrlText[512], Status[200];
static bool UrlFocus, UrlSel, CanBack, CanForward, Loading;
static int ScrollY, ContentH, HoverX = -1, HoverY = -1, HoverBtn = -1;
static unsigned PrevButtons;
static char TabTitle[MAX_TABS][64];
static int NTabs, ActiveTab, HoverTab = -2;                     /* HoverTab: -1 the + button, -2 none */

static const int BtnX[4] = { 8, 46, 84, 122 };

/* ---- window ---------------------------------------------------------------------------------------------------- */

int vgui_open(int w, int h, const char *title)
{
    Win = gui_create(w, h, title);
    if (!Win) return -1;
    gui_set_icon(Win, ICON_BROWSER);
    gui_set_min_size(Win, 420, 260);
    ClipX0 = ClipY0 = 0;
    ClipX1 = vgui_page_w(); ClipY1 = vgui_page_h();
    return 0;
}

void vgui_close(void) { if (Win) gui_destroy(Win); Win = 0; }
void vgui_set_title(const char *t) { if (Win) gui_set_title(Win, t); }
unsigned vgui_ticks(void) { return (unsigned)u_ticks(); }
void vgui_sleep(unsigned ms) { u_sleep(ms); }
int vgui_page_w(void) { return Win ? Win->w : 0; }
int vgui_page_h(void) { return Win ? Win->h - TOP_H - STATUS_H : 0; }

void vgui_set_url(const char *url) { if (!UrlFocus) { strlcpy(UrlText, url, sizeof(UrlText)); UrlSel = false; } }
void vgui_set_status(const char *t) { strlcpy(Status, t ? t : "", sizeof(Status)); }
void vgui_set_buttons(int b, int f, int l) { CanBack = b; CanForward = f; Loading = l; }
void vgui_set_tabs(int n, const char *const *titles, int active)
{
    NTabs = n > MAX_TABS ? MAX_TABS : n;
    ActiveTab = active;
    for (int i = 0; i < NTabs; i++) strlcpy(TabTitle[i], titles[i] && titles[i][0] ? titles[i] : "New tab", sizeof(TabTitle[i]));
}

static int TabW(void)
{
    int w = (Win->w - 52) / (NTabs ? NTabs : 1);
    return w > 220 ? 220 : (w < 70 ? 70 : w);
}

void vgui_set_scroll(int y, int h) { ScrollY = y; ContentH = h; }
void vgui_set_hover(int x, int y) { HoverX = x; HoverY = y; }

/* ---- toolbar, status line, scroll bar --------------------------------------------------------------------------- */

void vgui_draw_chrome(void)
{
    if (!Win) return;
    CANVAS *wc = &Win->cv;
    FONT *f = gfx_font(FONT_UI), *fs = gfx_font(FONT_UI_S);
    gfx_fill(wc, 0, 0, Win->w, TAB_H, Th.layer);
    int tabw = TabW();
    for (int i = 0; i < NTabs; i++) {
        int x = 8 + i * tabw;
        if (i == ActiveTab) gfx_round_fill(wc, x, 4, tabw - 4, TAB_H - 4, 8, Th.bg, 255);
        else if (HoverTab == i) gfx_round_fill(wc, x, 4, tabw - 4, TAB_H - 4, 8, Th.hover, 255);
        char fit[80];
        gfx_text_fit(fs, TabTitle[i], tabw - 44, fit, sizeof(fit));
        gfx_text_f(wc, fs, x + 12, 4 + (TAB_H - 4 - font_height(fs)) / 2, fit, i == ActiveTab ? Th.text : Th.text2, 255);
        ui_icon(wc, ICON_CLOSE, x + tabw - 18, TAB_H / 2 + 2, 12, Th.text3);
    }
    if (NTabs < MAX_TABS) {
        int x = 8 + NTabs * tabw;
        if (HoverTab == -1) gfx_round_fill(wc, x, 4, 28, TAB_H - 4, 8, Th.hover, 255);
        ui_icon(wc, ICON_PLUS, x + 14, TAB_H / 2 + 2, 14, Th.text2);
    }
    CANVAS tbc = *wc;                                                 /* the toolbar: a canvas over the rows below the tab strip */
    tbc.px = wc->px + (size_t)TAB_H * (size_t)wc->stride;
    tbc.h = TB_H;
    CANVAS *c = &tbc;
    gfx_fill(c, 0, 0, Win->w, TB_H, Th.bg);
    gfx_hline(c, 0, TB_H - 1, Win->w, Th.border);
    int icons[4] = { ICON_ARROW_L, ICON_ARROW_R, Loading ? ICON_CLOSE : ICON_RELOAD, ICON_HOME };
    bool enabled[4] = { CanBack, CanForward, true, true };
    for (int i = 0; i < 4; i++) {
        if (HoverBtn == i && enabled[i]) gfx_round_fill(c, BtnX[i], 8, 34, 32, 4, Th.hover, 255);
        ui_icon(c, icons[i], BtnX[i] + 17, 24, 18, enabled[i] ? Th.text : Th.text3);
    }
    int fx = 164, fw = Win->w - fx - 12;
    gfx_round_fill(c, fx, 7, fw, 34, 17, Th.surface, 255);
    gfx_round_outline(c, fx, 7, fw, 34, 17, UrlFocus ? Th.accent : Th.border, 255);
    ui_icon(c, ICON_G_GLOBE, fx + 20, 24, 16, Th.text2);
    int tx = fx + 38, tw = fw - 54;
    if (UrlSel && UrlFocus) {
        int w = gfx_text_wf(f, UrlText);
        if (w > tw) w = tw;
        gfx_round_fill(c, tx - 2, 13, w + 4, 22, 3, Th.accent, 90);
    }
    const char *show = UrlText;
    char fit[512];
    if (gfx_text_wf(f, show) > tw) {
        if (UrlFocus) {
            size_t l = strlen(UrlText), s = 0;
            while (s < l && gfx_text_wf(f, UrlText + s) > tw) s++;
            show = UrlText + s;
        } else { gfx_text_fit(f, UrlText, tw, fit, sizeof(fit)); show = fit; }
    }
    int adv = gfx_text_f(c, f, tx, 24 - font_height(f) / 2, show, Th.text, 255);
    if (UrlFocus && !UrlSel) gfx_fill(c, tx + (adv > 0 && adv < tw ? adv : gfx_text_wf(f, show)) + 1, 14, 2, 20, Th.accent);
    if (Loading) {
        int span = Win->w / 3;
        int pos = (int)((u_ticks() * 2) % (uint64_t)(Win->w + span)) - span;
        gfx_fill(c, 0, TB_H - 3, Win->w, 2, Th.layer);
        int x0 = pos < 0 ? 0 : pos, x1 = pos + span > Win->w ? Win->w : pos + span;
        if (x1 > x0) gfx_fill(c, x0, TB_H - 3, x1 - x0, 2, Th.accent);
    }
    c = wc;
    gfx_fill(c, 0, Win->h - STATUS_H, Win->w, STATUS_H, Th.bg);
    gfx_hline(c, 0, Win->h - STATUS_H, Win->w, Th.border);
    char sfit[240];
    gfx_text_fit(fs, Status, Win->w - 28, sfit, sizeof(sfit));
    gfx_text_f(c, fs, 14, Win->h - STATUS_H + (STATUS_H - font_height(fs)) / 2, sfit, Th.text2, 255);
    ui_scrollbar(c, Win->w - 8, TOP_H + 4, vgui_page_h() - 8, ScrollY, vgui_page_h(), ContentH > 0 ? ContentH : vgui_page_h());
}

void vgui_present_all(void) { if (Win) gui_present_all(Win); }
void vgui_present_page(int x, int y, int w, int h) { if (Win) gui_present(Win, x, TOP_H + y, w, h); }

/* ---- events ------------------------------------------------------------------------------------------------------ */

static void UrlKey(VEV *out, int k, unsigned mods)
{
    size_t l = strlen(UrlText);
    if (k == '\n' || k == '\r') { out->type = V_TOOLBAR; out->code = VT_GO; strlcpy(out->url, UrlText, sizeof(out->url)); UrlFocus = false; return; }
    if (k == 27) { UrlFocus = false; return; }
    if (mods & 2) { if (k == 1) UrlSel = true; return; }
    if (k == '\b') {
        if (UrlSel) { UrlText[0] = 0; UrlSel = false; return; }
        while (l > 0 && ((uint8_t)UrlText[l - 1] & 0xC0) == 0x80) l--;
        if (l > 0) UrlText[l - 1] = 0;
        return;
    }
    if (k == ABI_KEY_DELETE) { UrlText[0] = 0; UrlSel = false; return; }
    if (k >= 0x20 && k < 0x10000) {
        if (UrlSel) { UrlText[0] = 0; l = 0; UrlSel = false; }
        char enc[4];
        int n = utf8_encode((uint32_t)k, enc);
        if (l + (size_t)n < sizeof(UrlText) - 1) { memcpy(UrlText + l, enc, (size_t)n); UrlText[l + (size_t)n] = 0; }
    }
}

static int MapKey(int code)
{
    switch (code) {
    case ABI_KEY_UP: return VK_UP;
    case ABI_KEY_DOWN: return VK_DOWN;
    case ABI_KEY_LEFT: return VK_LEFT;
    case ABI_KEY_RIGHT: return VK_RIGHT;
    case ABI_KEY_HOME: return VK_HOME;
    case ABI_KEY_END: return VK_END;
    case ABI_KEY_DELETE: return VK_DELETE;
    case ABI_KEY_PGUP: return VK_PGUP;
    case ABI_KEY_PGDN: return VK_PGDN;
    default: return code;
    }
}

int vgui_next(VEV *ev, unsigned timeout_ms)
{
    memset(ev, 0, sizeof(*ev));
    if (!Win) return 0;
    GUI_EVENT g;
    if (!gui_next(Win, &g, timeout_ms)) return 0;
    switch (g.type) {
    case EV_CLOSE: ev->type = V_CLOSE; return 1;
    case EV_RESIZE: ev->type = V_RESIZE; return 1;
    case EV_THEME: ev->type = V_RESIZE; return 1;
    case EV_KEY:
        if (UrlFocus) { UrlKey(ev, g.code, g.mods); return ev->type != V_NONE; }
        if ((g.mods & 2) && g.code == 12) { UrlFocus = true; UrlSel = true; return 0; }          /* Ctrl+L */
        if ((g.mods & 2) && g.code == 20) { ev->type = V_TOOLBAR; ev->code = VT_TAB_NEW; return 1; }       /* Ctrl+T */
        if ((g.mods & 2) && g.code == 23) { ev->type = V_TOOLBAR; ev->code = VT_TAB_CLOSE; ev->x = ActiveTab; return 1; }   /* Ctrl+W */
        if ((g.mods & 2) && g.code == 18) { ev->type = V_TOOLBAR; ev->code = VT_RELOAD; return 1; }   /* Ctrl+R */
        if ((g.mods & 4) && g.code == ABI_KEY_LEFT) { ev->type = V_TOOLBAR; ev->code = VT_BACK; return 1; }
        if ((g.mods & 4) && g.code == ABI_KEY_RIGHT) { ev->type = V_TOOLBAR; ev->code = VT_FORWARD; return 1; }
        if (g.code == ABI_KEY_F1 + 4) { ev->type = V_TOOLBAR; ev->code = VT_RELOAD; return 1; }        /* F5 */
        ev->type = V_KEY; ev->code = MapKey(g.code); ev->mods = g.mods;
        return 1;
    case EV_MOUSE: {
        HoverBtn = -1;
        HoverTab = -2;
        int ty = g.y - TAB_H;                                             /* y inside the toolbar */
        bool down = (g.buttons & 1) && !(PrevButtons & 1);
        PrevButtons = g.buttons;
        if (g.y < TAB_H) {
            int tw = TabW();
            if (g.x >= 8 && g.x < 8 + NTabs * tw) HoverTab = (g.x - 8) / tw;
            else if (NTabs < MAX_TABS && g.x >= 8 + NTabs * tw && g.x < 8 + NTabs * tw + 28) HoverTab = -1;
            if (down && HoverTab != -2) {
                ev->type = V_TOOLBAR;
                if (HoverTab == -1) ev->code = VT_TAB_NEW;
                else if (g.x >= 8 + HoverTab * tw + tw - 28 || (g.buttons & 4)) { ev->code = VT_TAB_CLOSE; ev->x = HoverTab; }
                else { ev->code = VT_TAB_SELECT; ev->x = HoverTab; UrlFocus = false; }
                return 1;
            }
            return 0;
        }
        if (g.y < TOP_H) for (int i = 0; i < 4; i++) if (g.x >= BtnX[i] && g.x < BtnX[i] + 34 && ty >= 8 && ty < 40) HoverBtn = i;
        if (g.y < TOP_H) {
            if (down) {
                if (HoverBtn >= 0) {
                    static const int codes[4] = { VT_BACK, VT_FORWARD, VT_RELOAD, VT_HOME };
                    ev->type = V_TOOLBAR; ev->code = codes[HoverBtn];
                    return 1;
                }
                UrlFocus = g.x >= 164 && ty >= 7 && ty < 41;
                UrlSel = UrlFocus;
            }
            return 0;
        }
        if (down) UrlFocus = false;
        if (g.y >= Win->h - STATUS_H) return 0;
        ev->type = V_MOUSE; ev->x = g.x; ev->y = g.y - TOP_H; ev->buttons = g.buttons; ev->wheel = g.wheel;
        return 1;
    }
    default:
        return 0;
    }
}

/* ---- drawing ----------------------------------------------------------------------------------------------------- */

void vgui_clip(int x0, int y0, int x1, int y1)
{
    int w = vgui_page_w(), h = vgui_page_h();
    ClipX0 = x0 < 0 ? 0 : x0; ClipY0 = y0 < 0 ? 0 : y0;
    ClipX1 = x1 > w ? w : x1; ClipY1 = y1 > h ? h : y1;
}

/* A canvas over the clip rectangle of the page area: everything drawn on it is clipped for free. */
static bool ClipCanvas(CANVAS *out)
{
    if (!Win || ClipX1 <= ClipX0 || ClipY1 <= ClipY0) return false;
    out->px = Win->cv.px + (size_t)(TOP_H + ClipY0) * (size_t)Win->cv.stride + (size_t)ClipX0;
    out->w = ClipX1 - ClipX0; out->h = ClipY1 - ClipY0; out->stride = Win->cv.stride;
    return true;
}

void vgui_fill(int x, int y, int w, int h, unsigned rgb, int alpha)
{
    CANVAS c;
    if (!ClipCanvas(&c)) return;
    if (alpha >= 255) gfx_fill(&c, x - ClipX0, y - ClipY0, w, h, rgb);
    else gfx_fill_a(&c, x - ClipX0, y - ClipY0, w, h, rgb, alpha);
}

void vgui_line(int x0, int y0, int x1, int y1, unsigned rgb, int width, int dash)
{
    CANVAS c;
    if (!ClipCanvas(&c)) return;
    if (y0 == y1 || x0 == x1) {                                 /* axis-parallel: thick, optionally dashed, as rectangles */
        if (width < 1) width = 1;
        int step = dash ? 2 * width + 2 : 0;
        if (y0 == y1) {
            if (x1 < x0) { int t = x0; x0 = x1; x1 = t; }
            if (!dash) { gfx_fill(&c, x0 - ClipX0, y0 - ClipY0, x1 - x0 + 1, width, rgb); return; }
            for (int x = x0; x <= x1; x += step) gfx_fill(&c, x - ClipX0, y0 - ClipY0, width + 1 < x1 - x + 1 ? width + 1 : x1 - x + 1, width, rgb);
        } else {
            if (y1 < y0) { int t = y0; y0 = y1; y1 = t; }
            if (!dash) { gfx_fill(&c, x0 - ClipX0, y0 - ClipY0, width, y1 - y0 + 1, rgb); return; }
            for (int y = y0; y <= y1; y += step) gfx_fill(&c, x0 - ClipX0, y - ClipY0, width, width + 1 < y1 - y + 1 ? width + 1 : y1 - y + 1, rgb);
        }
        return;
    }
    gfx_line(&c, x0 - ClipX0, y0 - ClipY0, x1 - ClipX0, y1 - ClipY0, rgb, 255);
}

void vgui_disc(int cx, int cy, int r, unsigned rgb, int fill)
{
    CANVAS c;
    if (!ClipCanvas(&c)) return;
    if (fill) gfx_circle(&c, cx - ClipX0, cy - ClipY0, r, rgb, 255);
    else gfx_ring(&c, cx - ClipX0, cy - ClipY0, r, 1, rgb, 255);
}

/* even-odd scanline fill */
void vgui_polygon(const int *xy, unsigned n, unsigned rgb)
{
    CANVAS c;
    if (n < 3 || !ClipCanvas(&c)) return;
    int ymin = xy[1], ymax = xy[1];
    for (unsigned i = 1; i < n; i++) { if (xy[2 * i + 1] < ymin) ymin = xy[2 * i + 1]; if (xy[2 * i + 1] > ymax) ymax = xy[2 * i + 1]; }
    if (ymin < ClipY0) ymin = ClipY0;
    if (ymax >= ClipY1) ymax = ClipY1 - 1;
    for (int y = ymin; y <= ymax; y++) {
        int xs[64], nx = 0;
        for (unsigned i = 0, j = n - 1; i < n; j = i++) {
            int yi = xy[2 * i + 1], yj = xy[2 * j + 1];
            if ((yi <= y && yj > y) || (yj <= y && yi > y)) {
                int xi = xy[2 * i], xj = xy[2 * j];
                if (nx < 64) xs[nx++] = xi + (int)((int64_t)(y - yi) * (xj - xi) / (yj - yi));
            }
        }
        for (int a = 1; a < nx; a++) { int v = xs[a], b = a - 1; while (b >= 0 && xs[b] > v) { xs[b + 1] = xs[b]; b--; } xs[b + 1] = v; }
        for (int a = 0; a + 1 < nx; a += 2) gfx_fill(&c, xs[a] - ClipX0, y - ClipY0, xs[a + 1] - xs[a] + 1, 1, rgb);
    }
}

/* Anti-aliased even-odd fill of several closed contours (page coordinates, floats): 4 sub-scanlines per pixel row,
 * exact horizontal coverage of the span ends. */
void vgui_path_fill(const float *xy, const unsigned *counts, unsigned ncont, unsigned rgb)
{
    if (!Win || !ncont) return;
    float ymin = 1e30f, ymax = -1e30f;
    unsigned total = 0;
    for (unsigned c = 0; c < ncont; c++) total += counts[c];
    for (unsigned i = 0; i < total; i++) { if (xy[2 * i + 1] < ymin) ymin = xy[2 * i + 1]; if (xy[2 * i + 1] > ymax) ymax = xy[2 * i + 1]; }
    int y0 = (int)ymin, y1 = (int)ymax + 1;
    if (y0 < ClipY0) y0 = ClipY0;
    if (y1 > ClipY1) y1 = ClipY1;
    int w = ClipX1 - ClipX0;
    if (w <= 0 || y0 >= y1) return;
    float *cov = malloc(sizeof(float) * (size_t)w);
    float *xs = malloc(sizeof(float) * (total + 2));
    if (!cov || !xs) { free(cov); free(xs); return; }
    for (int y = y0; y < y1; y++) {
        memset(cov, 0, sizeof(float) * (size_t)w);
        bool any = false;
        for (int sub = 0; sub < 4; sub++) {
            float sy = (float)y + (sub + 0.5f) / 4.0f;
            unsigned nx = 0, base = 0;
            for (unsigned c = 0; c < ncont; c++) {
                unsigned n = counts[c];
                for (unsigned i = 0, j = n - 1; i < n; j = i++) {
                    float yi = xy[2 * (base + i) + 1], yj = xy[2 * (base + j) + 1];
                    if ((yi <= sy && yj > sy) || (yj <= sy && yi > sy)) {
                        float xi = xy[2 * (base + i)], xj = xy[2 * (base + j)];
                        xs[nx++] = xi + (sy - yi) * (xj - xi) / (yj - yi);
                    }
                }
                base += n;
            }
            for (unsigned a = 1; a < nx; a++) { float v = xs[a]; unsigned b = a; while (b > 0 && xs[b - 1] > v) { xs[b] = xs[b - 1]; b--; } xs[b] = v; }
            for (unsigned a = 0; a + 1 < nx; a += 2) {
                float l = xs[a] - ClipX0, r = xs[a + 1] - ClipX0;
                if (r <= 0 || l >= w) continue;
                if (l < 0) l = 0;
                if (r > w) r = (float)w;
                int li = (int)l, ri = (int)r;
                any = true;
                if (li == ri) { cov[li] += (r - l) * 0.25f; continue; }
                cov[li] += ((float)(li + 1) - l) * 0.25f;
                for (int x = li + 1; x < ri; x++) cov[x] += 0.25f;
                if (ri < w) cov[ri] += (r - (float)ri) * 0.25f;
            }
        }
        if (!any) continue;
        uint32_t *drow = Win->cv.px + (size_t)(TOP_H + y) * (size_t)Win->cv.stride + ClipX0;
        for (int x = 0; x < w; x++) {
            int a = (int)(cov[x] * 255.0f + 0.5f);
            if (a <= 0) continue;
            drow[x] = a >= 255 ? rgb : gfx_blend(drow[x], rgb, a);
        }
    }
    free(cov);
    free(xs);
}

void vgui_blit_rgba(const uint32_t *src, int sw, int sh, int dx, int dy, int dw, int dh, unsigned bg_rgb, int repeat_x, int repeat_y)
{
    (void)bg_rgb;
    if (!Win || sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return;
    int x0 = repeat_x ? ClipX0 : (dx > ClipX0 ? dx : ClipX0), x1 = repeat_x ? ClipX1 : (dx + dw < ClipX1 ? dx + dw : ClipX1);
    int y0 = repeat_y ? ClipY0 : (dy > ClipY0 ? dy : ClipY0), y1 = repeat_y ? ClipY1 : (dy + dh < ClipY1 ? dy + dh : ClipY1);
    for (int y = y0; y < y1; y++) {
        int ty = y - dy;
        if (repeat_y) { ty %= dh; if (ty < 0) ty += dh; }
        const uint32_t *srow = src + (size_t)((int64_t)ty * sh / dh) * (size_t)sw;
        uint32_t *drow = Win->cv.px + (size_t)(TOP_H + y) * (size_t)Win->cv.stride;
        for (int x = x0; x < x1; x++) {
            int tx = x - dx;
            if (repeat_x) { tx %= dw; if (tx < 0) tx += dw; }
            uint32_t p = srow[(int64_t)tx * sw / dw];
            int a = (int)(p >> 24);
            if (!a) continue;
            uint32_t rgb = (p & 255) << 16 | ((p >> 8) & 255) << 8 | ((p >> 16) & 255);
            drow[x] = a == 255 ? rgb : gfx_blend(drow[x], rgb, a);
        }
    }
}

/* ---- fonts ------------------------------------------------------------------------------------------------------- */

static FONT *FontOf(int sel)
{
    switch (sel) {
    case VF_SMALL: return gfx_font(FONT_UI_S);
    case VF_BOLD: return gfx_font(FONT_UI_B);
    case VF_LARGE: return gfx_font(FONT_UI_H);
    case VF_XLARGE: return gfx_font(FONT_UI_XL);
    default: return gfx_font(FONT_UI);
    }
}

int vgui_font_select(int px, int bold, int mono)
{
    if (mono) return VF_MONO;
    if (px <= 12) return VF_SMALL;
    if (px <= 17) return bold ? VF_BOLD : VF_NORMAL;
    if (px <= 23) return VF_LARGE;
    return VF_XLARGE;
}

int vgui_font_height(int sel) { return sel == VF_MONO ? FONT_CH_H : font_height(FontOf(sel)); }
int vgui_font_ascent(int sel) { return sel == VF_MONO ? 13 : font_ascent(FontOf(sel)); }

/* width of one code point, cached for Latin-1 */
static int CharWidth(int sel, uint32_t cp)
{
    if (sel == VF_MONO) return FONT_CH_W;
    static int16_t cache[6][256];
    static bool ready[6];
    if (!ready[sel]) { for (int i = 0; i < 256; i++) cache[sel][i] = -1; ready[sel] = true; }
    if (cp < 256 && cache[sel][cp] >= 0) return cache[sel][cp];
    char enc[8];
    int n = utf8_encode(cp, enc);
    enc[n] = 0;
    int w = gfx_text_wf(FontOf(sel), enc);
    if (cp < 256) cache[sel][cp] = (int16_t)w;
    return w;
}

int vgui_text_width(int sel, const char *s, size_t len)
{
    int w = 0;
    const char *p = s, *end = s + len;
    while (p < end) {
        const char *q = p;
        uint32_t cp = utf8_next(&q);
        if (!cp || q > end) break;
        w += CharWidth(sel, cp);
        p = q;
    }
    return w;
}

size_t vgui_text_position(int sel, const char *s, size_t len, int x, int *actual_x)
{
    int w = 0;
    const char *p = s, *end = s + len;
    while (p < end) {
        const char *q = p;
        uint32_t cp = utf8_next(&q);
        if (!cp || q > end) break;
        int cw = CharWidth(sel, cp);
        if (w + cw / 2 > x) break;                              /* the boundary nearest to x */
        w += cw;
        p = q;
    }
    *actual_x = w;
    return (size_t)(p - s);
}

void vgui_text(int sel, int x, int baseline, const char *s, size_t len, unsigned rgb)
{
    CANVAS c;
    if (!ClipCanvas(&c) || !len) return;
    char buf[1024];
    char *tmp = len < sizeof(buf) ? buf : malloc(len + 1);
    if (!tmp) return;
    memcpy(tmp, s, len);
    tmp[len] = 0;
    int top = baseline - vgui_font_ascent(sel);
    if (sel == VF_MONO) gfx_text(&c, x - ClipX0, top - ClipY0, tmp, rgb, -1);
    else gfx_text_f(&c, FontOf(sel), x - ClipX0, top - ClipY0, tmp, rgb, 255);
    if (tmp != buf) free(tmp);
}

/* ---- network ----------------------------------------------------------------------------------------------------- */

int vnet_resolve(const char *host, uint32_t *ip) { return u_resolve(host, ip); }
int vnet_connect(uint32_t ip, int port) { return u_connect(ip, port); }
long vnet_send(int s, const void *b, size_t n) { return u_send(s, b, n); }
long vnet_recv(int s, void *b, size_t n, unsigned t) { return u_recv(s, b, n, t); }
void vnet_close(int s) { u_sclose(s); }
void *vtls_open(int s, const char *host, int insecure) { return tls_connect_opt(s, host, insecure ? TLS_INSECURE : 0); }
long vtls_send(void *t, const void *b, size_t n) { return tls_send(t, b, n); }
long vtls_recv(void *t, void *b, size_t n, unsigned timeout) { return tls_recv(t, b, n, timeout); }
void vtls_close(void *t) { tls_close(t); }
const char *vtls_error(void) { return tls_error(); }
int vtls_cert_failure(void) { return tls_cert_failure(); }
int vtls_verified(void *t) { return tls_verified(t); }
