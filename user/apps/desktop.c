/*
 * desktop - the FlacOS window manager and compositor (pid 1), Fluent-style.
 *
 * Rounded windows with soft shadows, a centred taskbar with pinned/running apps, a Start menu
 * with search, a quick-settings flyout, resizable/maximisable windows, dark/light themes and
 * an accent colour. Everything is drawn into a back buffer; only damaged rectangles reach
 * the screen.
 */
#include "gui.h"
#include "cursors.h"
#include "tls.h"
#include "img.h"
#include "fileops.h"

#ifndef WM_STATS
#define WM_STATS 0                     /* print frame statistics to the serial log */
#endif
#define MAX_WIN   24
#define TITLE_H   26                   /* compact title bar */
#define BTN_W     38                   /* title bar button width */
#define FRAME     1
#define RADIUS    8
#define TB_H      34                   /* the glass menu bar floats at the top of the screen (a 26 px capsule with a 4 px margin) */
#define DOCK_SLOT 64                   /* the dock slides down from the bar when the pointer touches it */
#define DOCK_H    66
#define ICON_Y0   (TB_H + 10)          /* first desktop icon */
#define EDGE      6

typedef struct WIN {
    bool      used;
    int       id, pid, x, y, cw, ch, shm, icon;
    int       min_cw, min_ch;
    char      title[48];
    uint32_t *px;
    bool      minimized, maximized;
    int       rx, ry, rcw, rch;              /* restore rectangle */
    bool      pending;                       /* waiting for M_RESIZED */
    int       px_x, px_y, px_w, px_h;        /* geometry to apply when it arrives */
    bool      shown;                         /* false until the first M_PRESENT (or a timeout) */
    bool      glass;                         /* the client has translucent pixels (see gfx_fill_t) */
    bool      morph;                         /* maximize / restore: the new frame grows out of the old one */
    int       morph_cx, morph_cy, morph_w;   /* centre and outer width of the old frame */
    uint64_t  created;
    uint64_t  fx_t0; int fx_dur;             /* open / restore animation (fx_* mirror ANIM below) */
    int       fx_s0, fx_a0, fx_dx0, fx_dy0;
} WIN;

typedef struct APP { const char *label, *prog; int icon; } APP;

static const int AnimPercent[3] = { 55, 100, 190 };     /* Settings > Desktop > Animation speed: fast, normal, slow */
#define AD(ms) (Th.animations ? (ms) * AnimPercent[Th.anim_speed] / 100 : 0)      /* animation duration, 0 when effects are off */

static const APP Apps[] = {
    { "Terminal", "terminal", ICON_TERMINAL }, { "Files", "files", ICON_FOLDER }, { "Notepad", "notepad", ICON_NOTEPAD }, { "Calculator", "calculator", ICON_CALC },
    { "Browser", "browser", ICON_BROWSER }, { "NetSurf", "netsurf", ICON_NETSURF }, { "System Monitor", "monitor", ICON_CHART },
    { "Settings", "settings", ICON_GEAR }, { "Install FlacOS", "installer", ICON_INSTALL },
};
#define NAPPS ((int)(sizeof(Apps) / sizeof(Apps[0])))

typedef struct SLOT { int kind, app, icon, top, count; int x; } SLOT;     /* kind: 0 start, 1 app, 2 extra window */

static WIN  Wins[MAX_WIN];
static int  Order[MAX_WIN], NOrder;
static int  NextId = 1;
static bool SetupMode;                           /* session=setup: only the setup program, centred on the wallpaper, no menu bar, dock or icons */

static ABI_FB Fb;
static uint32_t *FbPx;
static int SW, SH, FbStride;
static CANVAS Bb, Bg;

static int Mx, My;
static uint32_t Buttons;
static bool StartOpen, QuickOpen, PowerMenu, RuLayout;
static char Query[40];
static int DragWin = -1, DragDx, DragDy;
static int ResizeWin = -1, ResizeEdges, ResizeX0, ResizeY0, ResizeOx, ResizeOy, ResizeCw, ResizeCh, ResizeNw, ResizeNh, ResizeNx, ResizeNy;
static int GrabWin = -1;
static bool Locked;                                  /* the lock screen is up */
static ABI_USER Accts[8];                            /* the accounts, from the kernel */
static int NAcct, AcctSel;                           /* how many, and the one shown on the lock screen */
static bool LockPw;                                  /* that account has a password */
static char PrevUser[24];                            /* who was signed in before: a different user gets fresh settings and no old windows */
static bool CanLock(void) { return NAcct > 1 || LockPw; }          /* a lock screen makes sense: a password, or somebody else to sign in as */
static uint32_t SelMask;                              /* selected desktop icons (bit i = Apps[i]) */
static bool Marquee; static int MqX0, MqY0;          /* rubber-band selection: anchor, the other corner is the pointer */
static int LastIconIdx = -1; static uint64_t LastIconClick, LastTitleClick; static int LastTitleWin = -1;
static bool PendingMove; static int PendingWin;
static int HoverSlot = -1, HoverWin = -1, HoverPart, HoverStart = -1, HoverQuick = -1;
static SLOT Slots[MAX_WIN + 8]; static int NSlots;
static char Recent[4][64]; static int NRecent;

static bool Dirty;

/* ---- animation state ---------------------------------------------------------------------------------- */

typedef struct ANIM {                    /* interpolates scale (256 = 1.0), alpha (0..255) and an offset */
    uint64_t t0;
    int      dur;                        /* 0 = idle */
    int      s0, s1, a0, a1, dx0, dy0, dx1, dy1;
} ANIM;

typedef struct GHOST {                   /* a frozen picture of a window that is closing or minimising */
    bool     used;
    int      x, y, w, h;
    uint32_t *px;
    ANIM     an;
} GHOST;

static GHOST Ghosts[8];
static ANIM  StartAnim, QuickAnim;
static bool  StartFade, QuickFade;       /* a popup is still fading out after being closed */
static uint32_t *FxBuf; static size_t FxCap;
static uint32_t *PopBuf; static size_t PopCap;
static uint64_t Now;

static void MakeGhost(const WIN *w, bool minimize);
static void StartRestoreFx(WIN *w);
static void ShowWindow(WIN *w);

static int Ease(int t256)                /* ease-out cubic, 0..256 */
{
    int u = 256 - t256;
    return 256 - u * u * u / 65536;
}

static int Lerp(int a, int b, int p256) { return a + (b - a) * p256 / 256; }

static bool AnimProgress(const ANIM *an, int *p)
{
    if (!an->dur) return false;
    int64_t el = (int64_t)(Now - an->t0);
    if (el < 0) el = 0;
    if (el >= an->dur) { *p = 256; return true; }
    *p = Ease((int)(el * 256 / an->dur));
    return true;
}


static int imin(int a, int b) { return a < b ? a : b; }
static int imax(int a, int b) { return a > b ? a : b; }

/* A short list of dirty rectangles instead of one bounding box: a moving pointer in one corner plus the clock
 * ticking in the other must not recompose the whole screen. Overlapping or touching rectangles are merged. */
#define MAXD 12
typedef struct DRECT { int x0, y0, x1, y1; } DRECT;
static DRECT DR[MAXD];
static int NDR;

static int AreaOf(DRECT r) { return (r.x1 - r.x0) * (r.y1 - r.y0); }
static DRECT UnionOf(DRECT a, DRECT b) { return (DRECT){ imin(a.x0, b.x0), imin(a.y0, b.y0), imax(a.x1, b.x1), imax(a.y1, b.y1) }; }

static void Damage(int x, int y, int w, int h)
{
    DRECT n = { imax(x, 0), imax(y, 0), imin(x + w, SW), imin(y + h, SH) };
    if (n.x1 <= n.x0 || n.y1 <= n.y0) return;
    for (bool merged = true; merged;) {
        merged = false;
        for (int i = 0; i < NDR; i++) {
            DRECT r = DR[i];
            if (n.x0 <= r.x1 + 8 && r.x0 <= n.x1 + 8 && n.y0 <= r.y1 + 8 && r.y0 <= n.y1 + 8) {
                n = UnionOf(n, r);
                DR[i] = DR[--NDR];
                merged = true;
                break;
            }
        }
    }
    if (NDR == MAXD) {                                          /* full: fold into the rectangle that grows the least */
        int best = 0, grow = 0x7FFFFFFF;
        for (int i = 0; i < NDR; i++) {
            int g = AreaOf(UnionOf(n, DR[i])) - AreaOf(DR[i]);
            if (g < grow) { grow = g; best = i; }
        }
        n = UnionOf(n, DR[best]);
        DR[best] = DR[--NDR];
    }
    DR[NDR++] = n;
    Dirty = true;
}

static void DamageAll(void) { Damage(0, 0, SW, SH); }
static bool Inside(int px, int py, int x, int y, int w, int h) { return px >= x && py >= y && px < x + w && py < y + h; }

/* ---- geometry ------------------------------------------------------------------------------------ */

static int OuterW(const WIN *w) { return w->cw + 2 * FRAME; }
static int OuterH(const WIN *w) { return w->ch + TITLE_H + FRAME; }
static int ClientX(const WIN *w) { return w->x + FRAME; }
static int ClientY(const WIN *w) { return w->y + TITLE_H; }
static int WinRadius(const WIN *w) { return w->maximized ? 0 : RADIUS; }

static void DamageWin(const WIN *w)
{
    int s = w->maximized ? 0 : 20;
    Damage(w->x - s, w->y - s, OuterW(w) + 2 * s, OuterH(w) + 2 * s + 6);
}

static void DamageTaskbar(void) { Damage(0, 0, SW, TB_H + 16 + DOCK_H); }     /* the bar and the dock below it */

static int TopVisible(void)
{
    for (int i = NOrder - 1; i >= 0; i--) if (!Wins[Order[i]].minimized) return Order[i];
    return -1;
}

static void OrderRemove(int idx)
{
    for (int i = 0; i < NOrder; i++)
        if (Order[i] == idx) { for (int j = i; j + 1 < NOrder; j++) Order[j] = Order[j + 1]; NOrder--; return; }
}

static void SendTo(const WIN *w, uint32_t type, const void *data, size_t n)
{
    ABI_MSG m;
    memset(&m, 0, sizeof(m));
    m.type = type;
    memcpy(m.data, data, n);
    u_msg_send(w->pid, &m);
}

static void SendFocus(int idx, int focused)
{
    if (idx < 0 || !Wins[idx].used) return;
    int32_t d[2] = { Wins[idx].id, focused };
    SendTo(&Wins[idx], M_FOCUS, d, sizeof(d));
}

static void Raise(int idx)
{
    int old = TopVisible();
    bool already = old == idx && Order[NOrder - 1] == idx;
    if (!already) {
        OrderRemove(idx);
        Order[NOrder++] = idx;
    }
    if (Wins[idx].minimized) { Wins[idx].minimized = false; StartRestoreFx(&Wins[idx]); }
    if (old >= 0 && old != idx) { SendFocus(old, 0); DamageWin(&Wins[old]); }
    if (!already) SendFocus(idx, 1);
    DamageWin(&Wins[idx]);
    DamageTaskbar();
}

static void FocusTopAfterRemoval(void)
{
    int top = TopVisible();
    if (top >= 0) { SendFocus(top, 1); DamageWin(&Wins[top]); }
}

static void RemoveWindow(int idx)
{
    WIN *w = &Wins[idx];
    if (!w->minimized) MakeGhost(w, false);
    DamageWin(w);
    DamageTaskbar();
    OrderRemove(idx);
    u_shm_free(w->shm);
    w->used = false;
    if (GrabWin == idx) GrabWin = -1;
    if (DragWin == idx) DragWin = -1;
    if (ResizeWin == idx) ResizeWin = -1;
    FocusTopAfterRemoval();
}

static void Minimize(int idx)
{
    MakeGhost(&Wins[idx], true);
    Wins[idx].minimized = true;
    SendFocus(idx, 0);
    DamageWin(&Wins[idx]);
    DamageTaskbar();
    FocusTopAfterRemoval();
}

static void RequestSize(int idx, int nx, int ny, int cw, int ch)
{
    WIN *w = &Wins[idx];
    cw = imax(cw, w->min_cw); ch = imax(ch, w->min_ch);
    w->pending = true;
    w->px_x = nx; w->px_y = ny; w->px_w = cw; w->px_h = ch;
    MSize s = { w->id, cw, ch };
    SendTo(w, M_RESIZE, &s, sizeof(s));
}

static void MorphGhost(const WIN *w, int nx, int ny, int ncw, int nch);

static void ToggleMaximize(int idx)
{
    WIN *w = &Wins[idx];
    if (w->pending) return;
    int ow = OuterW(w), oh = OuterH(w);
    w->morph = Th.animations; w->morph_cx = w->x + ow / 2; w->morph_cy = w->y + oh / 2; w->morph_w = ow;
    if (w->maximized) {
        w->maximized = false;                         /* the geometry follows when the client answers */
        MorphGhost(w, w->rx, w->ry, w->rcw, w->rch);
        RequestSize(idx, w->rx, w->ry, w->rcw, w->rch);
    } else {
        w->rx = w->x; w->ry = w->y; w->rcw = w->cw; w->rch = w->ch;
        MorphGhost(w, 0, TB_H, SW - 2 * FRAME, SH - TB_H - TITLE_H - FRAME);
        RequestSize(idx, 0, TB_H, SW - 2 * FRAME, SH - TB_H - TITLE_H - FRAME);
        w->maximized = true;
    }
}

/* ---- wallpaper ------------------------------------------------------------------------------------- */

static CANVAS BgBlur;

/* The wallpaper blurred: sampled at 1/8 size, 5-tap box blur twice in each direction, scaled back up bilinearly. */
static void Blur5(const uint32_t *s, uint32_t *d, int w, int h, bool horiz)
{
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            int r = 0, g = 0, b = 0;
            for (int k = -2; k <= 2; k++) {
                int xx = horiz ? x + k : x, yy = horiz ? y : y + k;
                xx = xx < 0 ? 0 : xx >= w ? w - 1 : xx; yy = yy < 0 ? 0 : yy >= h ? h - 1 : yy;
                uint32_t p = s[(size_t)yy * w + xx];
                r += (p >> 16) & 255; g += (p >> 8) & 255; b += p & 255;
            }
            d[(size_t)y * w + x] = (uint32_t)(r / 5) << 16 | (uint32_t)(g / 5) << 8 | (uint32_t)(b / 5);
        }
}

static void BuildBlur(void)
{
    if (BgBlur.w != SW || BgBlur.h != SH) BgBlur = (CANVAS){ u_mmap((size_t)SW * SH * 4), SW, SH, SW };
    if (!BgBlur.px) return;
    int bw = SW / 8 + 2, bh = SH / 8 + 2;
    uint32_t *a = malloc((size_t)bw * bh * 8);
    if (!a) return;
    uint32_t *b = a + (size_t)bw * bh;
    for (int y = 0; y < bh; y++)
        for (int x = 0; x < bw; x++) {
            int sx = x * 8 + 4, sy = y * 8 + 4;
            a[(size_t)y * bw + x] = Bg.px[(size_t)(sy >= SH ? SH - 1 : sy) * Bg.stride + (sx >= SW ? SW - 1 : sx)];
        }
    for (int pass = 0; pass < 2; pass++) { Blur5(a, b, bw, bh, true); Blur5(b, a, bw, bh, false); }
    for (int y = 0; y < SH; y++) {
        int fy = y * 256 / 8, y0 = fy >> 8, ty = fy & 255;
        for (int x = 0; x < SW; x++) {
            int fx = x * 256 / 8, x0 = fx >> 8, tx = fx & 255;
            uint32_t c00 = a[(size_t)y0 * bw + x0], c10 = a[(size_t)y0 * bw + x0 + 1];
            uint32_t c01 = a[(size_t)(y0 + 1) * bw + x0], c11 = a[(size_t)(y0 + 1) * bw + x0 + 1];
            BgBlur.px[(size_t)y * BgBlur.stride + x] = gfx_mix(gfx_mix(c00, c10, tx), gfx_mix(c01, c11, tx), ty);
        }
    }
    free(a);
}

/* The picture wallpapers (modes 4..7): /usr/share/wallpapers/<name>.jpg, scaled to cover the screen (bilinear, centred crop). */
static const char *const WallFiles[4] = { "aurora", "dunes", "silk", "glow" };

static bool LoadWallpaper(int mode)
{
    if (mode < 4 || mode > 7) return false;
    char path[64];
    RtlFormat(path, sizeof(path), "/usr/share/wallpapers/%s-%s.jpg", WallFiles[mode - 4], Th.dark ? "dark" : "light");     /* the picture follows the theme */
    ABI_STAT st;
    if (u_stat(path, &st) < 0 || st.size < 100) return false;
    uint8_t *buf = malloc((size_t)st.size);
    int fd = u_open(path, OPEN_READ);
    if (!buf || fd < 0) { free(buf); return false; }
    size_t have = 0;
    long n;
    while (have < st.size && (n = u_read(fd, buf + have, (size_t)st.size - have)) > 0) have += (size_t)n;
    u_close(fd);
    IMG im;
    bool ok = have == st.size && img_decode(buf, have, &im);
    free(buf);
    if (!ok) return false;
    int cw = im.w, ch = im.h;                                           /* the part of the picture that is shown */
    if ((int64_t)cw * SH > (int64_t)ch * SW) cw = (int)((int64_t)ch * SW / SH); else ch = (int)((int64_t)cw * SH / SW);
    int ox = (im.w - cw) / 2, oy = (im.h - ch) / 2;
    for (int y = 0; y < SH; y++) {
        int64_t fy = (int64_t)oy * 256 + (int64_t)y * ch * 256 / SH;
        int y0 = (int)(fy >> 8), ty = (int)(fy & 255), y1 = y0 + 1 < im.h ? y0 + 1 : y0;
        for (int x = 0; x < SW; x++) {
            int64_t fx = (int64_t)ox * 256 + (int64_t)x * cw * 256 / SW;
            int x0 = (int)(fx >> 8), tx = (int)(fx & 255), x1 = x0 + 1 < im.w ? x0 + 1 : x0;
            uint32_t c00 = im.px[(size_t)y0 * im.w + x0], c10 = im.px[(size_t)y0 * im.w + x1];
            uint32_t c01 = im.px[(size_t)y1 * im.w + x0], c11 = im.px[(size_t)y1 * im.w + x1];
            Bg.px[(size_t)y * Bg.stride + x] = gfx_mix(gfx_mix(c00, c10, tx), gfx_mix(c01, c11, tx), ty) & 0xFFFFFF;
        }
    }
    img_free(&im);
    return true;
}

static void BuildWallpaperRaw(void)
{
    if (LoadWallpaper(Th.wallpaper)) return;
    if (Th.wallpaper >= 4) Th.wallpaper = 0;                              /* the picture is missing: the built-in one */
    int lw = (SW + 3) / 4 + 1, lh = (SH + 3) / 4 + 1;
    uint32_t *lr = u_mmap((size_t)lw * lh * 4);
    if (!lr) { gfx_fill(&Bg, 0, 0, SW, SH, Th.bg); return; }

    uint32_t base = Th.dark ? 0x0A1412 : 0xE4EEEA;
    uint32_t a1 = Th.accent;
    uint32_t a2 = gfx_mix(Th.accent, Th.dark ? 0xFFFFFF : 0x55AAFF, 70);
    uint32_t a3 = gfx_mix(Th.accent, Th.dark ? 0x3050FF : 0xFFFFFF, 90);
    int mode = Th.wallpaper;

    for (int y = 0; y < lh; y++) {
        for (int x = 0; x < lw; x++) {
            int nx = x * 4 * 1024 / SW, ny = y * 4 * 1024 / SH;          /* 0..1024 */
            uint32_t col = base;
            if (mode == 0) {                                              /* Bloom */
                static const int cx[3] = { 300, 760, 560 }, cy[3] = { 650, 330, 960 }, rr[3] = { 620, 540, 430 }, al[3] = { 235, 200, 170 };
                uint32_t cols[3] = { a1, a2, a3 };
                for (int k = 0; k < 3; k++) {
                    int64_t dx = nx - cx[k], dy = ny - cy[k];
                    int64_t d2 = dx * dx + dy * dy, r2 = (int64_t)rr[k] * rr[k];
                    if (d2 >= r2) continue;
                    int t = (int)((r2 - d2) * 256 / r2);                  /* 0..256 */
                    t = t * t / 256;
                    col = gfx_blend(col, cols[k], t * al[k] / 256 * (Th.dark ? 1 : 1) / 1);
                }
            } else if (mode == 1) {                                       /* Gradient */
                col = gfx_mix(gfx_mix(base, a1, 200), gfx_mix(base, a3, 140), (nx + ny) * 255 / 2048);
            } else if (mode == 2) {                                       /* Waves */
                int v = (nx * 3 + ny * 5) & 1023;
                int tri = v < 512 ? v : 1023 - v;
                col = gfx_blend(gfx_mix(base, a1, 90), a2, tri * 120 / 512);
            } else {
                col = gfx_mix(Th.bg, a1, Th.dark ? 20 : 12);              /* Solid */
            }
            lr[(size_t)y * lw + x] = col;
        }
    }
    for (int y = 0; y < SH; y++) {                                        /* bilinear upscale */
        int fy = y * 256 / 4, y0 = fy >> 8, ty = fy & 255;
        for (int x = 0; x < SW; x++) {
            int fx = x * 256 / 4, x0 = fx >> 8, tx = fx & 255;
            uint32_t c00 = lr[(size_t)y0 * lw + x0], c10 = lr[(size_t)y0 * lw + x0 + 1];
            uint32_t c01 = lr[(size_t)(y0 + 1) * lw + x0], c11 = lr[(size_t)(y0 + 1) * lw + x0 + 1];
            Bg.px[(size_t)y * Bg.stride + x] = gfx_mix(gfx_mix(c00, c10, tx), gfx_mix(c01, c11, tx), ty);
        }
    }
}

static void BuildWallpaper(void) { BuildWallpaperRaw(); BuildBlur(); }

/* ---- taskbar model ------------------------------------------------------------------------------------- */

static void LayoutTaskbar(void)
{
    NSlots = 0;
    Slots[NSlots++] = (SLOT){ 0, -1, ICON_START, -1, 0, 0 };
    for (int a = 0; a < NAPPS; a++) {
        SLOT s = { 1, a, Apps[a].icon, -1, 0, 0 };
        for (int i = 0; i < NOrder; i++) {
            WIN *w = &Wins[Order[i]];
            if (w->icon == Apps[a].icon) { s.count++; s.top = Order[i]; }
        }
        if (s.count) Slots[NSlots++] = s;                       /* the dock lists running applications only */
    }
    for (int i = 0; i < NOrder; i++) {
        WIN *w = &Wins[Order[i]];
        bool pinned = false;
        for (int a = 0; a < NAPPS; a++) if (w->icon == Apps[a].icon) pinned = true;
        if (!pinned) Slots[NSlots++] = (SLOT){ 2, -1, w->icon, Order[i], 1, 0 };
    }
    Slots[0].x = 6;                                           /* the Start button sits at the left end of the bar */
    int total = (NSlots - 1) * DOCK_SLOT;
    int x = (SW - total) / 2;                                 /* the rest are dock slots, centred */
    for (int i = 1; i < NSlots; i++) Slots[i].x = x + (i - 1) * DOCK_SLOT;
}

/* ---- the dock: hidden until the pointer touches the bar, slides down, retreats when the pointer leaves ---- */

static int DockP;                      /* 0 hidden .. 256 fully shown */
static bool DockWant;
static uint64_t DockT;

static int DockY(void) { return TB_H + 8; }
static void DockRect(int *x, int *y, int *w, int *h)
{
    *w = (NSlots - 1) * DOCK_SLOT + 24;
    *x = (SW - *w) / 2;
    *y = DockY();
    *h = DOCK_H;
}

/* ---- the menu bar: [Start mark] FlacOS  Files  Applications  Settings ---- */

static const char *const BarLabels[4] = { "FlacOS", "Files", "Applications", "Settings" };
static int BarX[4], BarW[4], HoverBar = -1, StartMode;      /* StartMode: 0 system menu (FlacOS), 1 applications */
static uint64_t BounceT[ICON_COUNT];
static int DockZoom[ICON_COUNT];
static uint64_t DockForce;                                  /* the dock shows itself until this time when an app opens */
static bool DockHover;

static void BarLayout(void)
{
    FONT *f = gfx_font(FONT_UI), *fb = gfx_font(FONT_UI_B);
    BarX[0] = 14; BarW[0] = 36 + gfx_text_wf(fb, BarLabels[0]) + 10;
    for (int i = 1; i < 4; i++) { BarX[i] = BarX[i - 1] + BarW[i - 1] + 2; BarW[i] = gfx_text_wf(f, BarLabels[i]) + 20; }
}

static int BarAt(int px, int py)
{
    if (py < 0 || py >= TB_H) return -1;
    BarLayout();
    for (int i = 0; i < 4; i++) if (px >= BarX[i] && px < BarX[i] + BarW[i]) return i;
    return -1;
}

static int SlotAt(int px, int py)
{
    if (DockP < 140) return -1;
    for (int i = 1; i < NSlots; i++) if (Inside(px, py, Slots[i].x, DockY() + 4, DOCK_SLOT, DOCK_H - 8)) return i;
    return -1;
}

/* ---- start / quick geometry ---------------------------------------------------------------------------------- */

#define START_W 210
#define START_H (StartMode ? 8 + NAPPS * 30 + 8 : 8 + 3 * 30 + 8)
static int StartX(void) { return imin(BarX[StartMode ? 2 : 0], SW - START_W - 4); }
static int StartY(void) { return TB_H + 6; }
#define QUICK_W 220
#define QUICK_H (8 + 3 * 30 + 12 + 50)
static int QuickX(void) { return SW - QUICK_W - 8; }
static int QuickY(void) { return TB_H + 6; }

/* ---- the context menu: a right click on the desktop, on a window's title bar or on a dock icon -------------------------- */

#define CTX_W 224
enum { CX_TERMINAL = 1, CX_FILES, CX_WALLPAPER, CX_DARK, CX_ICONS, CX_SETTINGS, CX_LOCK, CX_MIN, CX_MAX, CX_CLOSE, CX_OPEN, CX_SHOW,
       CX_REFRESH, CX_NEWDIR, CX_NEWTXT, CX_PASTE, CX_DISPLAY, CX_PERSONALIZE, CX_DESKFILES,
       CX_DOPEN, CX_DCUT, CX_DCOPY, CX_DDELETE, CX_DCONFIRM, CX_DRENAME, CX_DSHOW };
typedef struct CTXITEM { const char *label; int id; bool sep, check, disabled; } CTXITEM;
static CTXITEM CtxItems[16];
static int CtxN, CtxX, CtxY, CtxHover = -1, CtxWin = -1, CtxApp = -1, CtxFile = -1;
static bool CtxOpen;

static int CtxH(void)
{
    int h = 16;
    for (int i = 0; i < CtxN; i++) h += 28 + (CtxItems[i].sep ? 9 : 0);
    return h;
}

static int CtxRowY(int i)                            /* top of row i (a separator lies above the rows that have sep set) */
{
    int y = CtxY + 8;
    for (int k = 0; k <= i; k++) {
        if (CtxItems[k].sep) y += 9;
        if (k < i) y += 28;
    }
    return y;
}

static void CtxClose(void)
{
    if (!CtxOpen) return;
    Damage(CtxX - 30, CtxY - 30, CTX_W + 60, CtxH() + 80);
    CtxOpen = false;
    CtxHover = -1;
}

static void CloseMenus(void)
{
    CtxClose();
    if (StartOpen) { Damage(StartX() - 30, StartY() - 30, START_W + 60, START_H + 80); StartFade = Th.animations; StartAnim.t0 = Now; StartAnim.dur = AD(110); }
    if (QuickOpen) { Damage(QuickX() - 30, QuickY() - 30, QUICK_W + 60, QUICK_H + 80); QuickFade = Th.animations; QuickAnim.t0 = Now; QuickAnim.dur = AD(110); }
    StartOpen = QuickOpen = PowerMenu = false;
    Query[0] = 0;
}

static bool Match(const char *label, const char *q)
{
    if (!*q) return true;
    size_t ql = strlen(q);
    for (const char *p = label; *p; p++) if (!strnicmp(p, q, ql)) return true;
    return false;
}

static int Results(int *out)
{
    int n = 0;
    for (int i = 0; i < NAPPS; i++) if (Match(Apps[i].label, Query)) out[n++] = i;
    return n;
}

static void LoadRecent(void)
{
    NRecent = 0;                    /* the Start menu no longer lists recent files */
}

static void OpenStart(int mode)
{
    CloseMenus();
    StartMode = mode;
    BarLayout();
    StartOpen = true; StartFade = false;
    StartAnim.t0 = Now; StartAnim.dur = AD(200);
    LoadRecent();
    Damage(StartX() - 30, StartY() - 30, START_W + 60, START_H + 80);
    DamageTaskbar();
}

/* ---- drawing -------------------------------------------------------------------------------------------------------- */

static uint32_t AppColor(int icon)
{
    switch (icon) {
    case ICON_FOLDER: return 0xF2C14E;
    case ICON_TERMINAL: return 0x2DD5B7;
    case ICON_NOTEPAD: return Th.accent;
    case ICON_CHART: return Th.accent;
    case ICON_CLOCK: return 0x4F8FBA;
    case ICON_GEAR: return Th.dark ? 0xB8BEC4 : 0x6B7178;
    case ICON_BROWSER: return 0x3A96DD;
    default: return Th.text;
    }
}

/* Frosted panel: the wallpaper blurred (BgBlur, built once per wallpaper), tinted, with a hairline border. */
static void Frosted(CANVAS *v, int ox, int oy, int x, int y, int w, int h, int r, uint32_t tint, int tint_a)
{
    for (int j = 0; j < h; j++) {
        int py = y + j;
        if (py < 0 || py >= v->h) continue;
        int cy2 = j < r ? r - j : (j >= h - r ? j - (h - r - 1) : 0);
        int sy = py + oy;
        sy = sy < 0 ? 0 : sy >= SH ? SH - 1 : sy;
        for (int i = imax(0, -x); i < w && x + i < v->w; i++) {                  /* only the columns that are on the canvas */
            int px = x + i;
            int cx2 = i < r ? r - i : (i >= w - r ? i - (w - r - 1) : 0);
            if (cx2 && cy2 && cx2 * cx2 + cy2 * cy2 > r * r) continue;
            int sx = px + ox;
            sx = sx < 0 ? 0 : sx >= SW ? SW - 1 : sx;
            uint32_t back = BgBlur.px ? BgBlur.px[(size_t)sy * BgBlur.stride + sx] : Th.bg;
            v->px[(size_t)py * v->stride + px] = gfx_mix(back, tint, tint_a);
        }
    }
    gfx_round_outline(v, x, y, w, h, r, gfx_mix(Th.border, Th.dark ? 0xFFFFFF : 0x000000, 30), 150);
}
static void DrawWindow(CANVAS *v, int ox, int oy, const WIN *w, bool active, int hover_part, bool shadow)
{
    int x = w->x - ox, y = w->y - oy, ow = OuterW(w), oh = OuterH(w), r = WinRadius(w);
    FONT *f = gfx_font(FONT_UI), *fs = gfx_font(FONT_UI_S);
    (void)fs;
    if (shadow && !w->maximized) gfx_shadow(v, x, y, ow, oh, r, active ? 14 : 9, 4, active ? 70 : 40);

    uint32_t title_bg = active ? Th.bg : gfx_mix(Th.bg, Th.surface, 140);
    gfx_round_fill(v, x, y, ow, oh, r, title_bg, 255);
    Frosted(v, ox, oy, x, y, ow, TITLE_H + r + 2, r, title_bg, active ? 200 : 235);          /* a translucent title bar */
    /* client area, with the bottom corners trimmed to the window's radius */
    CANVAS src = { w->px, w->cw, w->ch, w->cw };
    gfx_blit_round(v, ClientX(w) - ox, ClientY(w) - oy, &src, r);
    if (w->glass) {                                   /* pixels with a transparency byte show the blurred wallpaper */
        int cx0 = ClientX(w) - ox, cy0 = ClientY(w) - oy;
        for (int j = 0; j < w->ch; j++) {
            int py = cy0 + j;
            if (py < 0 || py >= v->h) continue;
            int sy = py + oy; sy = sy < 0 ? 0 : sy >= SH ? SH - 1 : sy;
            for (int i = 0; i < w->cw; i++) {
                int px = cx0 + i;
                if (px < 0 || px >= v->w) continue;
                uint32_t *d = &v->px[(size_t)py * v->stride + px];
                uint32_t tr = *d >> 24;
                if (!tr) continue;
                int sx = px + ox; sx = sx < 0 ? 0 : sx >= SW ? SW - 1 : sx;
                uint32_t back = BgBlur.px ? BgBlur.px[(size_t)sy * BgBlur.stride + sx] : Th.bg;
                *d = gfx_mix(back, *d & 0xFFFFFF, 255 - (int)tr);
            }
        }
    }
    gfx_round_outline(v, x, y, ow, oh, r, active ? gfx_mix(Th.border, Th.accent, 90) : Th.border, 255);

    ui_icon(v, w->icon, x + 17, y + TITLE_H / 2, 15, AppColor(w->icon));
    char t[64];
    gfx_text_fit(f, w->title, ow - 160, t, sizeof(t));
    gfx_text_f(v, f, x + 32, y + (TITLE_H - font_height(f)) / 2, t, active ? Th.text : Th.text3, 255);

    /* controls on the right: plain glyphs that get a coloured outline under the pointer */
    static const uint32_t rings[3] = { 0xFFB000, 0x28C840, 0xFF453A };            /* minimize, zoom, close */
    for (int b = 0; b < 3; b++) {
        int cx = x + ow - 18 - (2 - b) * 26, cy = y + TITLE_H / 2;
        bool hov = hover_part == 2 + b;
        if (hov) gfx_circle(v, cx, cy, 10, rings[b], 255);                 /* a filled disc, no outline */
        int ic = (b == 1 && w->maximized) ? ICON_RESTORE : (b == 0 ? ICON_MIN : b == 1 ? ICON_MAX : ICON_CLOSE);
        ui_icon(v, ic, cx, cy, 12, hov ? 0xFFFFFF : (active ? Th.text2 : Th.text3));
    }
}

/* ---- the files of ~/Desktop, shown as icons next to the applications ------------------------------------------------------- */

typedef struct DFILE { char name[64]; bool dir; } DFILE;
#define MAX_DF 40
static DFILE DFiles[MAX_DF];
static int NDF, DSel = -1, RenIdx = -1, LastDFile = -1;
static uint64_t LastDFileClick;
static char RenBuf[64], DeskDir[160];
static bool RenFresh;                      /* the name is still selected: the first key replaces it */
static uint32_t DHash;

static void DeskPos(int i, int *x, int *y)
{
    int rows = imax(1, (SH - ICON_Y0 - 20) / 92);
    *x = (Th.desktop_icons ? 100 : 12) + (i / rows) * 84;          /* the files stand next to the application icons, or alone when those are hidden */
    *y = ICON_Y0 + (i % rows) * 92;
}

static void DamageDesk(void) { Damage(0, TB_H, imin(SW, 120 + 84 * (NDF / imax(1, (SH - ICON_Y0 - 20) / 92) + 1)), SH - TB_H); }

/* Reads the folder; true when something changed since the last time. */
static bool LoadDesktop(void)
{
    RtlFormat(DeskDir, sizeof(DeskDir), "%s/Desktop", theme_home());
    if (!fo_exists(DeskDir)) u_mkdir(DeskDir);
    DFILE tmp[MAX_DF];
    int n = 0;
    ABI_DIRENT d;
    for (int i = 0; n < MAX_DF && u_readdir(DeskDir, i, &d) == 0; i++) {
        if (d.name[0] == '.') continue;
        strlcpy(tmp[n].name, d.name, sizeof(tmp[n].name));
        tmp[n].dir = (d.attr & ABI_ATTR_DIR) != 0;
        n++;
    }
    for (int i = 1; i < n; i++) {                                          /* folders first, then by name */
        DFILE t = tmp[i];
        int j = i - 1;
        while (j >= 0 && (tmp[j].dir != t.dir ? !tmp[j].dir : stricmp(tmp[j].name, t.name) > 0)) { tmp[j + 1] = tmp[j]; j--; }
        tmp[j + 1] = t;
    }
    uint32_t h = (uint32_t)n * 2654435761u;
    for (int i = 0; i < n; i++) {
        for (const char *s = tmp[i].name; *s; s++) h = h * 31 + (uint8_t)*s;
        h += tmp[i].dir;
    }
    if (h == DHash && n == NDF) return false;
    memcpy(DFiles, tmp, sizeof(DFILE) * (size_t)n);
    NDF = n;
    DHash = h;
    if (DSel >= NDF) DSel = -1;
    if (RenIdx >= NDF) RenIdx = -1;
    return true;
}

static void DeskPath(int i, char *out, size_t cap) { fo_join(out, cap, DeskDir, DFiles[i].name); }

static void DeskOpen(int i)
{
    char p[256];
    DeskPath(i, p, sizeof(p));
    u_spawn(DFiles[i].dir ? "files" : "notepad", p);
}

static void DeskSelectName(const char *name)
{
    DSel = -1;
    for (int i = 0; i < NDF; i++) if (!strcmp(DFiles[i].name, name)) DSel = i;
}

static void DeskRenameStart(int i)
{
    RenIdx = i;
    RenFresh = true;
    strlcpy(RenBuf, DFiles[i].name, sizeof(RenBuf));
    DamageDesk();
}

static void DeskRenameCommit(void)
{
    int i = RenIdx;
    RenIdx = -1;
    DamageDesk();
    if (i < 0 || i >= NDF) return;
    char name[64];
    int n = 0;
    for (const char *s = RenBuf; *s && n < 60; s++) if (*s != '/' && *s != '\\') name[n++] = *s;
    while (n && name[n - 1] == ' ') n--;
    name[n] = 0;
    if (!n || !strcmp(name, DFiles[i].name)) return;
    char from[256], to[256];
    DeskPath(i, from, sizeof(from));
    fo_join(to, sizeof(to), DeskDir, name);
    if (fo_exists(to)) return;
    if (u_rename(from, to) == 0) { LoadDesktop(); DeskSelectName(name); }
}

static int DeskAt(int px, int py)
{
    for (int i = 0; i < NDF; i++) {
        int x, y;
        DeskPos(i, &x, &y);
        if (Inside(px, py, x, y, 76, 84)) return i;
    }
    return -1;
}

static void MarqueeRect(int *x, int *y, int *w, int *h)
{
    *x = imin(MqX0, Mx); *y = imin(MqY0, My);
    *w = imax(MqX0, Mx) - *x + 1; *h = imax(MqY0, My) - *y + 1;
}

static void DrawMarquee(CANVAS *v, int ox, int oy)
{
    if (!Marquee) return;
    int x, y, w, h;
    MarqueeRect(&x, &y, &w, &h);
    if (w < 3 && h < 3) return;
    gfx_fill_a(v, x - ox, y - oy, w, h, Th.accent, 60);
    gfx_round_outline(v, x - ox, y - oy, w, h, 2, Th.accent, 230);
}

static void DrawDesktopIcons(CANVAS *v, int ox, int oy)
{
    FONT *f = gfx_font(FONT_UI_S);
    for (int i = 0; i < (Th.desktop_icons ? NAPPS : 0); i++) {
        int x = 12 - ox, y = ICON_Y0 + i * 92 - oy;
        if (x + 80 <= 0 || x >= v->w || y + 90 <= 0 || y >= v->h) continue;
        if ((SelMask >> i) & 1) {
            gfx_round_fill(v, x, y, 76, 84, 6, Th.accent, 90);
            gfx_round_outline(v, x, y, 76, 84, 6, Th.accent, 160);
        }
        ui_icon(v, Apps[i].icon, x + 38, y + 28, 40, AppColor(Apps[i].icon));
        char t[40];
        gfx_text_fit(f, Apps[i].label, 72, t, sizeof(t));
        int tw = gfx_text_wf(f, t);
        gfx_text_f(v, f, x + 38 - tw / 2 + 1, y + 58 + 1, t, Th.dark ? 0x000000 : 0xFFFFFF, 150);
        gfx_text_f(v, f, x + 38 - tw / 2, y + 58, t, Th.dark ? 0xFFFFFF : 0x101010, 255);
    }
    for (int i = 0; i < NDF; i++) {                                              /* the files of ~/Desktop */
        int dx, dy;
        DeskPos(i, &dx, &dy);
        int x = dx - ox, y = dy - oy;
        if (x + 80 <= 0 || x >= v->w || y + 90 <= 0 || y >= v->h) continue;
        if (DSel == i) {
            gfx_round_fill(v, x, y, 76, 84, 6, Th.accent, 90);
            gfx_round_outline(v, x, y, 76, 84, 6, Th.accent, 160);
        }
        ui_icon(v, DFiles[i].dir ? ICON_FOLDER : ICON_FILE, x + 38, y + 28, 40, AppColor(DFiles[i].dir ? ICON_FOLDER : ICON_FILE));
        if (RenIdx == i) {
            gfx_round_fill(v, x - 2, y + 54, 80, 22, 4, Th.surface, 255);
            gfx_round_outline(v, x - 2, y + 54, 80, 22, 4, Th.accent, 255);
            char t[64];
            gfx_text_fit(f, RenBuf, 70, t, sizeof(t));
            if (RenFresh) gfx_fill_a(v, x + 1, y + 56, imin(gfx_text_wf(f, t) + 2, 76), 16, Th.accent, 110);
            gfx_text_f(v, f, x + 2, y + 58, t, Th.text, 255);
            gfx_fill(v, x + 3 + gfx_text_wf(f, t), y + 58, 2, 14, Th.accent);
            continue;
        }
        char t[64];
        gfx_text_fit(f, DFiles[i].name, 72, t, sizeof(t));
        int tw = gfx_text_wf(f, t);
        gfx_text_f(v, f, x + 38 - tw / 2 + 1, y + 58 + 1, t, Th.dark ? 0x000000 : 0xFFFFFF, 150);
        gfx_text_f(v, f, x + 38 - tw / 2, y + 58, t, Th.dark ? 0xFFFFFF : 0x101010, 255);
    }
    DrawMarquee(v, ox, oy);
}

static void DrawTaskbar(CANVAS *v, int ox, int oy)
{
    if (oy >= TB_H + 16) return;                                        /* the repainted rectangle lies below the bar and its shadow */
    int y = -oy;
    FONT *f = gfx_font(FONT_UI), *fb = gfx_font(FONT_UI_B), *fs = gfx_font(FONT_UI_S);
    gfx_shadow(v, 8 - ox, y + 4, SW - 16, TB_H - 8, 13, 10, 3, 45);
    Frosted(v, ox, oy, 8 - ox, y + 4, SW - 16, TB_H - 8, 13, Th.taskbar, 175);

    /* left: [mark] FlacOS  Files  Applications  Settings */
    BarLayout();
    for (int i = 0; i < 4; i++) {
        bool open = StartOpen && ((i == 0 && StartMode == 0) || (i == 2 && StartMode == 1));
        if (open || HoverBar == i) gfx_round_fill(v, BarX[i] - ox, y + 7, BarW[i], TB_H - 14, 8, open ? Th.hover : Th.layer, open ? 255 : 160);
        if (i == 0) gfx_text_f(v, fb, BarX[0] + 34 - ox, y + (TB_H - font_height(fb)) / 2, BarLabels[0], Th.text, 255);
        else gfx_text_f(v, f, BarX[i] + 10 - ox, y + (TB_H - font_height(f)) / 2, BarLabels[i], Th.text, 255);
    }
    {   /* the Start mark: three diagonals running from bottom-left to top-right, the middle one longest */
        int cx = BarX[0] + 17 - ox, cy = y + TB_H / 2;
        /* smooth round-capped strokes: 4x4 supersampled distance test against each segment (x0 y0 x1 y1, in 1/4 px) */
        static const int L[3][4] = { { -36, 0, 0, -36 }, { -28, 28, 28, -28 }, { 0, 36, 36, 0 } };
        const int HW = 5, R = 12;                               /* half stroke width in 1/4 px, half size of the box in px */
        static uint8_t Cover[2 * 12][2 * 12];                   /* hit counts 0..16, filled on the first use */
        static bool CoverDone;
        if (!CoverDone) {
            CoverDone = true;
            for (int py = -R; py < R; py++)
                for (int px = -R; px < R; px++) {
                    int hit = 0;
                    for (int sy = 0; sy < 4; sy++)
                        for (int sx = 0; sx < 4; sx++) {
                            int X = px * 4 + sx, Y = py * 4 + sy;
                            for (int i = 0; i < 3; i++) {
                                int ax = L[i][0], ay = L[i][1], bx = L[i][2] - ax, by = L[i][3] - ay;
                                int t = (X - ax) * bx + (Y - ay) * by, len2 = bx * bx + by * by;
                                if (t < 0) t = 0; else if (t > len2) t = len2;
                                int qx = ax + bx * t / len2 - X, qy = ay + by * t / len2 - Y;
                                if (qx * qx + qy * qy <= HW * HW) { hit++; break; }
                            }
                        }
                    Cover[py + R][px + R] = (uint8_t)hit;
                }
        }
        for (int py = -R; py < R; py++)
            for (int px = -R; px < R; px++) {
                int hit = Cover[py + R][px + R];
                if (!hit) continue;
                int dx = cx + px, dy = cy + py;
                if (dx < 0 || dy < 0 || dx >= v->w || dy >= v->h) continue;
                uint32_t *d = &v->px[(size_t)dy * v->stride + dx];
                *d = gfx_blend(*d, Th.accent, hit * 255 / 16);
            }
    }
    /* right: layout, date and time */
    ABI_TIME t;
    u_time(&t);
    char clk[24], date[24];
    int hh = t.hour;
    const char *ap = "";
    if (!Th.clock24) { ap = hh >= 12 ? " PM" : " AM"; hh = hh % 12; if (!hh) hh = 12; }
    if (Th.show_seconds) RtlFormat(clk, sizeof(clk), "%d:%02d:%02d%s", hh, t.minute, t.second, ap);
    else RtlFormat(clk, sizeof(clk), "%d:%02d%s", hh, t.minute, ap);
    RtlFormat(date, sizeof(date), "%02d.%02d", t.day, t.month);
    int cw = gfx_text_wf(f, clk), dw = gfx_text_wf(fs, date);
    int rx = SW - 26 - cw - ox;
    if (HoverSlot == -2) gfx_round_fill(v, rx - dw - 62, y + 7, cw + dw + 92, TB_H - 14, 8, Th.layer, 200);
    int ty = y + (TB_H - font_height(f)) / 2;
    gfx_text_f(v, f, rx, ty, clk, Th.text, 255);
    gfx_text_f(v, fs, rx - dw - 12, y + (TB_H - font_height(fs)) / 2, date, Th.text2, 255);
    gfx_text_f(v, fs, rx - dw - 52, y + (TB_H - font_height(fs)) / 2, RuLayout ? "RUS" : "ENG", Th.text, 255);
}

static void DrawDock(CANVAS *v, int ox, int oy)
{
    if (DockP <= 0) return;
    int dx, dy, dw, dh;
    DockRect(&dx, &dy, &dw, &dh);
    if (ox + v->w <= dx - 40 || ox >= dx + dw + 40 || oy + v->h <= 0 || oy >= dy + dh + 50) return;     /* outside the dock and its shadow */
    int off = -(256 - DockP) * (DOCK_H + TB_H + 16) / 256;                  /* slides down out of the bar */
    int x = dx - ox, y = dy + off - oy;
    int al = DockP * 255 / 256;
    gfx_shadow(v, x, y, dw, dh, 22, 16, 6, 60 * DockP / 256);
    Frosted(v, ox, oy, x, y, dw, dh, 22, Th.layer, 160);
    (void)al;
    int top = TopVisible();
    for (int i = 1; i < NSlots; i++) {
        SLOT *s = &Slots[i];
        int zoom = DockZoom[s->icon];                                   /* eased 0..256 while the pointer is over the icon */
        int size = 42 + 14 * zoom / 256;
        int bounce = 0;                                                 /* a new application bounces twice, fading out */
        int64_t bt = (int64_t)(Now - BounceT[s->icon]);
        if (BounceT[s->icon] && bt >= 0 && bt < 900) { int ph = (int)(bt % 450); bounce = 18 * 4 * ph * (450 - ph) / (450 * 450) * (900 - (int)bt) / 900; }
        int cx = s->x + DOCK_SLOT / 2 - ox, cy = y + 6 + 25 - bounce - 4 * zoom / 256;
        ui_icon(v, s->icon, cx, cy, size, AppColor(s->icon));
        if (s->count > 0) {
            bool active = s->top >= 0 && s->top == top && !Wins[s->top].minimized;
            gfx_circle(v, cx, y + dh - 10, 2, active ? Th.accent : Th.text2, 255);
        }
    }
}

static void DrawStart(CANVAS *v, int ox, int oy)
{
    int x = StartX() - ox, y = StartY() - oy;
    FONT *f = gfx_font(FONT_UI), *fb = gfx_font(FONT_UI_B), *fs = gfx_font(FONT_UI_S);
    (void)fb; (void)fs;
    /* a plain drop-down menu: applications, a separator, then power */
    gfx_shadow(v, x, y, START_W, START_H, 14, 16, 6, 60);
    Frosted(v, ox, oy, x, y, START_W, START_H, 12, Th.layer, 200);
    if (StartMode) {
        for (int i = 0; i < NAPPS; i++) {
            int ry = y + 8 + i * 30;
            bool hov = HoverStart == i;
            if (hov) gfx_round_fill(v, x + 6, ry, START_W - 12, 28, 5, Th.accent, 255);
            ui_icon(v, Apps[i].icon, x + 24, ry + 14, 18, hov ? 0xFFFFFF : AppColor(Apps[i].icon));
            gfx_text_f(v, f, x + 42, ry + (28 - font_height(f)) / 2, Apps[i].label, hov ? Th.on_accent : Th.text, 255);
        }
        return;
    }
    for (int k = 0; k < 3; k++) {
        int ry = y + 8 + k * 30;
        bool hov = HoverStart == 200 + k;
        if (hov) gfx_round_fill(v, x + 6, ry, START_W - 12, 28, 5, Th.accent, 255);
        gfx_text_f(v, f, x + 24, ry + (28 - font_height(f)) / 2, k == 0 ? "Lock Screen" : k == 1 ? "Restart" : "Shut Down", hov ? Th.on_accent : (k == 0 && !CanLock() ? Th.text3 : Th.text), 255);
    }
}

static void DrawQuick(CANVAS *v, int ox, int oy)
{
    int x = QuickX() - ox, y = QuickY() - oy;
    FONT *f = gfx_font(FONT_UI), *fs = gfx_font(FONT_UI_S);
    gfx_shadow(v, x, y, QUICK_W, QUICK_H, 14, 16, 6, 60);
    Frosted(v, ox, oy, x, y, QUICK_W, QUICK_H, 12, Th.layer, 200);

    struct { const char *label; bool on; } rows[3] = {
        { "Dark appearance", Th.dark }, { RuLayout ? "Keyboard: Russian" : "Keyboard: English", RuLayout }, { "24-hour clock", Th.clock24 },
    };
    for (int i = 0; i < 3; i++) {
        int ry = y + 8 + i * 30;
        bool hov = HoverQuick == i;
        if (hov) gfx_round_fill(v, x + 6, ry, QUICK_W - 12, 28, 5, Th.accent, 255);
        if (rows[i].on) ui_icon(v, ICON_CHECK, x + 20, ry + 14, 14, hov ? Th.on_accent : Th.accent);
        gfx_text_f(v, f, x + 36, ry + (28 - font_height(f)) / 2, rows[i].label, hov ? Th.on_accent : Th.text, 255);
    }
    gfx_hline(v, x + 12, y + 8 + 3 * 30 + 4, QUICK_W - 24, Th.border);
    ABI_STATS st;
    u_stats(&st);
    char line[64];
    RtlFormat(line, sizeof(line), "Memory %llu / %llu MiB", (unsigned long long)((st.total_kb - st.free_kb) >> 10), (unsigned long long)(st.total_kb >> 10));
    gfx_text_f(v, fs, x + 18, y + 8 + 3 * 30 + 12, line, Th.text2, 255);
    uint64_t s = st.uptime_ms / 1000;
    RtlFormat(line, sizeof(line), "Up %llu:%02llu:%02llu  %dx%d", (unsigned long long)(s / 3600), (unsigned long long)(s / 60 % 60), (unsigned long long)(s % 60), SW, SH);
    gfx_text_f(v, fs, x + 18, y + 8 + 3 * 30 + 32, line, Th.text3, 255);
}

static void DrawCtx(CANVAS *v, int ox, int oy)
{
    int x = CtxX - ox, y = CtxY - oy, h = CtxH();
    FONT *f = gfx_font(FONT_UI);
    gfx_shadow(v, x, y, CTX_W, h, 12, 16, 6, 60);
    Frosted(v, ox, oy, x, y, CTX_W, h, 12, Th.layer, 205);
    for (int i = 0; i < CtxN; i++) {
        int ry = CtxRowY(i) - oy;
        bool hov = CtxHover == i && !CtxItems[i].disabled;
        if (CtxItems[i].sep) gfx_hline(v, x + 12, ry - 5, CTX_W - 24, Th.border);
        if (hov) gfx_round_fill(v, x + 6, ry, CTX_W - 12, 28, 5, Th.accent, 255);
        if (CtxItems[i].check) ui_icon(v, ICON_CHECK, x + 20, ry + 14, 14, hov ? Th.on_accent : Th.accent);
        gfx_text_f(v, f, x + 36, ry + (28 - font_height(f)) / 2, CtxItems[i].label, hov ? Th.on_accent : (CtxItems[i].disabled ? Th.text3 : Th.text), 255);
    }
}

static int CursorKind;                       /* 0 arrow, 1 horizontal, 2 vertical, 3 diag \, 4 diag / */

/* The MacTahoe cursors, baked by tools/gencursors.py: luminance + alpha per pixel. */
static void DrawCursor(CANVAS *v, int ox, int oy)
{
    bool big = Th.big_cursor;
    int n = big ? CUR_BIG : CUR_NORM;
    const uint16_t *img = big ? CurBig[CursorKind] : CurNorm[CursorKind];
    int hx = big ? CurHotBig[CursorKind][0] : CurHotNorm[CursorKind][0];
    int hy = big ? CurHotBig[CursorKind][1] : CurHotNorm[CursorKind][1];
    for (int j = 0; j < n; j++) {
        int py = My - hy + j - oy;
        if (py < 0 || py >= v->h) continue;
        for (int i = 0; i < n; i++) {
            uint16_t p = img[j * n + i];
            int a = p & 255;
            if (!a) continue;
            int px = Mx - hx + i - ox;
            if (px < 0 || px >= v->w) continue;
            uint32_t lum = p >> 8, *d = &v->px[(size_t)py * v->stride + px];
            *d = a == 255 ? (lum << 16 | lum << 8 | lum) : gfx_blend(*d, lum << 16 | lum << 8 | lum, a);
        }
    }
}
/* ---- animated drawing --------------------------------------------------------------------------------------- */

/* Blits 'src' (W x H) centred at (cx,cy), scaled by s/256 and blended with 'a', onto the view. */
static void BlitFx(CANVAS *v, const uint32_t *src, int W, int H, int cx, int cy, int s, int a)
{
    int dw = W * s / 256, dh = H * s / 256;
    if (dw < 2 || dh < 2 || a <= 0) return;
    int x0 = cx - dw / 2, y0 = cy - dh / 2;
    int i0 = x0 < 0 ? -x0 : 0, i1 = x0 + dw > v->w ? v->w - x0 : dw;
    int j0 = y0 < 0 ? -y0 : 0, j1 = y0 + dh > v->h ? v->h - y0 : dh;
    for (int j = j0; j < j1; j++) {
        uint32_t *row = v->px + (size_t)(y0 + j) * v->stride + x0;
        const uint32_t *srow = src + (size_t)(j * H / dh) * W;
        if (s == 256 && a >= 255) { memcpy(row + i0, srow + i0, (size_t)(i1 - i0) * 4); continue; }
        for (int i = i0; i < i1; i++) row[i] = gfx_blend(row[i], srow[i * W / dw], a);
    }
}

static uint32_t *FxBuffer(size_t px)
{
    if (px > FxCap) { free(FxBuf); FxBuf = malloc(px * 4); FxCap = FxBuf ? px : 0; }
    return FxBuf;
}

/* Renders window 'w' into a private buffer (over the wallpaper, so the rounded corners look right). */
static CANVAS RenderWindowCopy(const WIN *w, uint32_t *buf, bool active)
{
    int W = OuterW(w), H = OuterH(w);
    CANVAS c = { buf, W, H, W };
    for (int j = 0; j < H; j++) {
        int sy = w->y + j;
        for (int i = 0; i < W; i++) {
            int sx = w->x + i;
            buf[(size_t)j * W + i] = (sx >= 0 && sy >= 0 && sx < SW && sy < SH) ? Bg.px[(size_t)sy * Bg.stride + sx] : Th.bg;
        }
    }
    DrawWindow(&c, w->x, w->y, w, active, 0, false);
    return c;
}

static void DrawWindowFx(CANVAS *v, int ox, int oy, const WIN *w, bool active, int hover_part, int s, int a, int dx, int dy)
{
    int W = OuterW(w), H = OuterH(w);
    uint32_t *buf = FxBuffer((size_t)W * H);
    if (!buf) { DrawWindow(v, ox, oy, w, active, hover_part, true); return; }
    CANVAS c = RenderWindowCopy(w, buf, active);
    (void)c;
    int cx = w->x - ox + W / 2 + dx, cy = w->y - oy + H / 2 + dy;
    int dw = W * s / 256, dh = H * s / 256;
    gfx_shadow(v, cx - dw / 2, cy - dh / 2, dw, dh, WinRadius(w), 14, 4, 70 * a / 255);
    BlitFx(v, buf, W, H, cx, cy, s, a);
}

static void DrawGhosts(CANVAS *v, int ox, int oy)
{
    for (int i = 0; i < 8; i++) {
        GHOST *g = &Ghosts[i];
        int p;
        if (!g->used || !AnimProgress(&g->an, &p)) continue;
        int s = Lerp(g->an.s0, g->an.s1, p), a = Lerp(g->an.a0, g->an.a1, p);
        int dx = Lerp(g->an.dx0, g->an.dx1, p), dy = Lerp(g->an.dy0, g->an.dy1, p);
        int cx = g->x - ox + g->w / 2 + dx, cy = g->y - oy + g->h / 2 + dy;
        gfx_shadow(v, cx - g->w * s / 512, cy - g->h * s / 512, g->w * s / 256, g->h * s / 256, RADIUS, 14, 4, 70 * a / 255);
        BlitFx(v, g->px, g->w, g->h, cx, cy, s, a);
    }
}

/* Draws a popup through a private copy so it can fade and slide as a whole (shadow included). */
static void DrawPopupFx(CANVAS *v, int ox, int oy, int px, int py, int pw, int ph, int alpha, int slide,
                        void (*draw)(CANVAS *, int, int))
{
    size_t need = (size_t)v->w * v->h;
    if (need > PopCap) { free(PopBuf); PopBuf = malloc(need * 4); PopCap = PopBuf ? need : 0; }
    if (!PopBuf) { draw(v, ox, oy); return; }
    CANVAS t = { PopBuf, v->w, v->h, v->w };
    for (int j = 0; j < v->h; j++) memcpy(PopBuf + (size_t)j * t.stride, v->px + (size_t)j * v->stride, (size_t)v->w * 4);
    draw(&t, ox, oy - slide);
    int x0 = imax(px - 30 - ox, 0), y0 = imax(py - 30 - oy, 0);
    int x1 = imin(px + pw + 30 - ox, v->w), y1 = imin(py + ph + 50 - oy, v->h);
    for (int j = y0; j < y1; j++)
        for (int i = x0; i < x1; i++) {
            uint32_t *d = &v->px[(size_t)j * v->stride + i];
            uint32_t s = t.px[(size_t)j * t.stride + i];
            if (*d != s) *d = gfx_blend(*d, s, alpha);
        }
}

static int PopupParams(const ANIM *an, bool open, bool fading, int *alpha, int *slide)
{
    int p = 256;
    bool running = AnimProgress(an, &p);
    if (!running) { *alpha = 255; *slide = 0; return 0; }
    if (open) { *alpha = p * 255 / 256; *slide = -(256 - p) * 22 / 256; }          /* menus hang from the top bar: they drop in */
    else { (void)fading; *alpha = (256 - p) * 255 / 256; *slide = -p * 8 / 256; }
    return p < 256;
}

/* ---- the lock screen: a blurred wallpaper, the account and a password field -------------------------------------------- */

static bool Unlocking;
static int LockPhase;                                 /* 0 cover (time and date), 1 the cover slides up, 2 sign-in */
static uint64_t RevealT0;
static char LockName[24], PassBuf[32];
static void SignedIn(void);
static int PassLen;
static uint64_t UnlockT0, ShakeT0;

static void SelectAccount(int i)
{
    AcctSel = i;
    strlcpy(LockName, Accts[i].name, sizeof(LockName));
    LockPw = Accts[i].has_password != 0;
    PassLen = 0; PassBuf[0] = 0;
}

static void LoadUser(void)
{
    NAcct = 0;
    while (NAcct < 8 && u_user_info(&Accts[NAcct], NAcct) == 0) NAcct++;
    ABI_USER me;
    bool signed_in = u_user_info(&me, -1) == 0 && me.signed_in;
    int sel = 0;
    for (int i = 0; i < NAcct; i++) if (signed_in && !strcmp(Accts[i].name, me.name)) sel = i;
    if (NAcct) SelectAccount(sel);
    if (signed_in) strlcpy(PrevUser, me.name, sizeof(PrevUser));
    Locked = NAcct > 0 && !signed_in;             /* somebody has to sign in first (a single account without a password signs in by itself) */
}

static void LockNow(void)
{
    if (!CanLock()) return;
    CloseMenus();
    for (int i = 0; i < NAcct; i++) if (!strcmp(Accts[i].name, PrevUser)) SelectAccount(i);
    Locked = true; Unlocking = false; PassLen = 0; PassBuf[0] = 0; LockPhase = 0;
    DamageAll();
}

static bool PasswordOk(void)
{
    if (u_user_check(LockName, PassBuf, USER_CHECK_LOGIN) != 0) return false;
    SignedIn();
    return true;
}

static void LockKey(int code)
{
    if (Unlocking) return;
    if (LockPhase == 0) { LockPhase = 1; RevealT0 = Now; DamageAll(); return; }          /* any key lifts the cover */
    if (code == '\t' && NAcct > 1) { SelectAccount((AcctSel + 1) % NAcct); DamageAll(); return; }          /* Tab: the next account */
    if (code == '\n') {
        if (PasswordOk()) { Unlocking = true; UnlockT0 = Now; PassLen = 0; PassBuf[0] = 0; }
        else { ShakeT0 = Now; PassLen = 0; PassBuf[0] = 0; }
    } else if (code == '\b') { if (PassLen) PassBuf[--PassLen] = 0; }
    else if (code >= 0x20 && code < 0x7F && PassLen < (int)sizeof(PassBuf) - 2) { PassBuf[PassLen++] = (char)code; PassBuf[PassLen] = 0; }
    DamageAll();
}

/* How far the cover has risen: 0 (down) .. 256 (gone), eased out. */
static int LockReveal(void)
{
    if (LockPhase == 0) return 0;
    if (LockPhase >= 2) return 256;
    int64_t e = (int64_t)(Now - RevealT0);
    if (e >= 480) return 256;
    int t = (int)(e * 256 / 480), r = 256 - t;
    return 256 - r * r / 256 * r / 256;
}

/* Bottom buttons of the sign-in screen (Restart, Shut Down). */
static int LockBtnAt(int px, int py)
{
    if (LockPhase == 0) return -1;
    int cy = SH - 96;
    for (int i = 0; i < 2; i++) {
        int cx = SW / 2 + (i ? 56 : -56), dx = px - cx, dy = py - cy;
        if (dx * dx + dy * dy <= 26 * 26) return i;
    }
    return -1;
}

/* Text drawn large: rendered at its normal size into a scratch buffer, then enlarged with bilinear sampling. */
static void DrawBigText(CANVAS *v, FONT *f, const char *s, int cx, int top, int scale256, int alpha)
{
    static uint32_t buf[300 * 64];
    int tw = gfx_text_wf(f, s) + 4, th = font_height(f) + 4;
    if (tw > 300) tw = 300;
    if (th > 64) th = 64;
    CANVAS t = { buf, tw, th, 300 };
    for (int j = 0; j < th; j++) memset(buf + (size_t)j * 300, 0, (size_t)tw * 4);
    gfx_text_f(&t, f, 2, 2, s, 0xFFFFFF, 255);
    int dw = tw * scale256 / 256, dh = th * scale256 / 256, x0 = cx - dw / 2;
    for (int j = 0; j < dh; j++) {
        int py = top + j;
        if (py < 0 || py >= v->h) continue;
        int fy = j * 256 * 256 / scale256, y0 = fy >> 8, ty = fy & 255, y1 = y0 + 1 < th ? y0 + 1 : y0;
        for (int i = 0; i < dw; i++) {
            int px = x0 + i;
            if (px < 0 || px >= v->w) continue;
            int fx = i * 256 * 256 / scale256, xa = fx >> 8, tx = fx & 255, xb = xa + 1 < tw ? xa + 1 : xa;
            int c00 = buf[(size_t)y0 * 300 + xa] & 255, c10 = buf[(size_t)y0 * 300 + xb] & 255;
            int c01 = buf[(size_t)y1 * 300 + xa] & 255, c11 = buf[(size_t)y1 * 300 + xb] & 255;
            int top_ = c00 + (c10 - c00) * tx / 256, bot = c01 + (c11 - c01) * tx / 256;
            int cov = top_ + (bot - top_) * ty / 256;
            if (!cov) continue;
            uint32_t *d = &v->px[(size_t)py * v->stride + px];
            *d = gfx_blend(*d, 0xFFFFFF, cov * alpha / 255);
        }
    }
}

static void DrawLock(CANVAS *v, int ox, int oy)
{
    int a = 255;
    if (Unlocking) { int64_t e = (int64_t)(Now - UnlockT0); a = e >= 320 ? 0 : (int)(255 - 255 * e / 320); }
    int rev = LockReveal();                                   /* 0 = cover, 256 = sign-in */
    for (int j = 0; j < v->h; j++) {                          /* the wallpaper: sharp on the cover, frosted behind the sign-in */
        int sy = j + oy; sy = sy < 0 ? 0 : sy >= SH ? SH - 1 : sy;
        for (int i = 0; i < v->w; i++) {
            int sx = i + ox; sx = sx < 0 ? 0 : sx >= SW ? SW - 1 : sx;
            uint32_t sharp = Bg.px[(size_t)sy * Bg.stride + sx];
            uint32_t back = BgBlur.px ? gfx_mix(sharp, BgBlur.px[(size_t)sy * BgBlur.stride + sx], rev) : sharp;
            uint32_t *d = &v->px[(size_t)j * v->stride + i];
            *d = gfx_blend(*d, gfx_mix(back, 0x000000, 30 + 40 * rev / 256), a);
        }
    }
    static const char *const days[7] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
    static const char *const months[12] = { "January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December" };
    ABI_TIME tm;
    u_time(&tm);
    FONT *f = gfx_font(FONT_UI), *fb = gfx_font(FONT_UI_B), *fh = gfx_font(FONT_UI_H), *xl = gfx_font(FONT_UI_XL), *fs = gfx_font(FONT_UI_S);
    int cx = SW / 2 - ox, base = -oy;

    /* the cover: time and date near the top; it slides up and fades when it is lifted */
    if (rev < 256) {
        int up = (int)((int64_t)rev * (SH * 6 / 10) / 256), ca = a * (256 - rev) / 256;
        char s[48];
        int hh = tm.hour;
        const char *ap = "";
        if (!Th.clock24) { ap = hh >= 12 ? " PM" : " AM"; hh %= 12; if (!hh) hh = 12; }
        RtlFormat(s, sizeof(s), "%d:%02d", hh, tm.minute);
        DrawBigText(v, xl, s, cx, base + 70 - up, 640, ca);
        if (ap[0]) gfx_text_c(v, fb, cx, base + 70 + 128 - up, ap + 1, 0xFFFFFF);
        RtlFormat(s, sizeof(s), "%s, %d %s", days[tm.wday % 7], tm.day, months[(tm.month ? tm.month - 1 : 0) % 12]);
        gfx_text_f(v, fh, cx - gfx_text_wf(fh, s) / 2, base + 70 + 150 - up, s, 0xFFFFFF, ca);
        gfx_text_f(v, fs, cx - gfx_text_wf(fs, "Press Space or click to sign in") / 2, base + SH - 60 + up / 4, "Press Space or click to sign in", 0xFFFFFF, ca * 7 / 10);
    }

    /* the sign-in: avatar, name and the password field rise into place */
    if (rev > 0) {
        int sa = a * rev / 256, slide = (256 - rev) * 48 / 256;
        int ay = base + SH / 2 - 20 + slide;
        int shake = 0;
        int64_t st = (int64_t)(Now - ShakeT0);
        if (ShakeT0 && st >= 0 && st < 420) shake = ((st / 60) & 1 ? 1 : -1) * (int)(16 * (420 - st) / 420);
        gfx_shadow(v, cx - 52, ay - 52, 104, 104, 52, 20, 6, 70 * sa / 255);
        gfx_circle(v, cx, ay, 52, gfx_mix(Th.accent, 0x000000, 30), sa);
        gfx_ring(v, cx, ay, 52, 2, 0xFFFFFF, 90 * sa / 255);
        char ini[2] = { LockName[0] >= 'a' && LockName[0] <= 'z' ? (char)(LockName[0] - 32) : LockName[0], 0 };
        gfx_text_f(v, xl, cx - gfx_text_wf(xl, ini) / 2, ay - font_height(xl) / 2, ini, 0xFFFFFF, sa);
        gfx_text_f(v, fh, cx - gfx_text_wf(fh, LockName) / 2, ay + 68, LockName, 0xFFFFFF, sa);
        if (NAcct > 1) {
            char hint[48];
            RtlFormat(hint, sizeof(hint), "Tab: switch account (%d of %d)", AcctSel + 1, NAcct);
            gfx_text_f(v, fs, cx - gfx_text_wf(fs, hint) / 2, ay + 68 + font_height(fh) + 2, hint, 0xFFFFFF, sa * 6 / 10);
        }

        int fx = cx - 140 + shake, fy = ay + 118;
        gfx_round_fill(v, fx, fy, 280, 40, 8, 0xFFFFFF, 60 * sa / 255);
        gfx_round_outline(v, fx, fy, 280, 40, 8, 0xFFFFFF, 130 * sa / 255);
        for (int i = 0; i < PassLen; i++) gfx_circle(v, fx + 20 + i * 13, fy + 20, 4, 0xFFFFFF, sa);
        if (!PassLen) gfx_text_f(v, f, fx + 16, fy + (40 - font_height(f)) / 2, LockPw ? "Password" : "Press Enter to sign in", 0xFFFFFF, 140 * sa / 255);
        else {
            gfx_round_fill(v, fx + 280 - 36, fy + 6, 30, 28, 6, 0xFFFFFF, 200 * sa / 255);
            gfx_line(v, fx + 280 - 30, fy + 20, fx + 280 - 14, fy + 20, 0x202020, sa);
            gfx_line(v, fx + 280 - 20, fy + 14, fx + 280 - 13, fy + 20, 0x202020, sa);
            gfx_line(v, fx + 280 - 20, fy + 26, fx + 280 - 13, fy + 20, 0x202020, sa);
        }
        if (ShakeT0 && st >= 0 && st < 1800) gfx_text_f(v, fs, cx - gfx_text_wf(fs, "The password is incorrect. Try again.") / 2, fy + 54, "The password is incorrect. Try again.", 0xFFB4B0, sa);

        static const char *const labels[2] = { "Restart", "Shut down" };
        for (int i = 0; i < 2; i++) {
            int bx = cx + (i ? 56 : -56), by = base + SH - 96;
            gfx_circle(v, bx, by, 24, 0xFFFFFF, (LockBtnAt(Mx, My) == i ? 80 : 44) * sa / 255);
            ui_icon(v, i ? ICON_POWER : ICON_RELOAD, bx, by, 20, 0xFFFFFF);
            gfx_text_c(v, fs, bx, by + 34, labels[i], 0xFFFFFF);
        }
    }
}
/* ---- "Keep these display settings?" -------------------------------------------------------------------------------------------- */

#define MODE_ASK_MS 15000
#define MODE_W 440
#define MODE_H 190
static bool ModeAsk;                                   /* the new video mode waits for a confirmation; the old one comes back by itself */
static uint64_t ModeT0;
static int ModePrevW, ModePrevH, ModeSec = -1;

static int ModeBtnX(int k) { return (SW - MODE_W) / 2 + MODE_W - 24 - 120 - k * 132; }     /* k = 0 Keep, 1 Revert */
static int ModeBtnY(void) { return (SH - MODE_H) / 2 + MODE_H - 20 - 36; }
static int ModeBtnAt(int px, int py)
{
    for (int k = 0; k < 2; k++)
        if (Inside(px, py, ModeBtnX(k), ModeBtnY(), 120, 36)) return k;
    return -1;
}
static int ModeSecondsLeft(void)
{
    int64_t left = MODE_ASK_MS - (int64_t)(Now - ModeT0);
    return left <= 0 ? 0 : (int)((left + 999) / 1000);
}
static void DamageModeAsk(void) { Damage((SW - MODE_W) / 2 - 8, (SH - MODE_H) / 2 - 8, MODE_W + 16, MODE_H + 16); }

static void DrawModeAsk(CANVAS *v, int ox, int oy)
{
    FONT *f = gfx_font(FONT_UI), *fh = gfx_font(FONT_UI_B);
    int x = (SW - MODE_W) / 2 - ox, y = (SH - MODE_H) / 2 - oy;
    gfx_fill_a(v, 0, 0, v->w, v->h, 0x000000, 90);
    gfx_glass(v, x, y, MODE_W, MODE_H, 16, Th.surface, 240);
    gfx_round_outline(v, x, y, MODE_W, MODE_H, 16, Th.border, 255);
    gfx_text_f(v, fh, x + 24, y + 22, "Keep these display settings?", Th.text, 255);
    char t[96];
    RtlFormat(t, sizeof(t), "The resolution is now %d x %d.", SW, SH);
    gfx_text_f(v, f, x + 24, y + 56, t, Th.text2, 255);
    int s = ModeSecondsLeft();
    RtlFormat(t, sizeof(t), "Going back to %d x %d in %d second%s.", ModePrevW, ModePrevH, s, s == 1 ? "" : "s");
    gfx_text_f(v, f, x + 24, y + 80, t, Th.text2, 255);
    int hv = ModeBtnAt(Mx, My);
    for (int k = 0; k < 2; k++) {
        int bx = ModeBtnX(k) - ox, by = ModeBtnY() - oy;
        bool keep = k == 0;
        uint32_t fill = keep ? (hv == k ? Th.accent_hover : Th.accent) : (hv == k ? Th.press : Th.hover);
        gfx_round_fill(v, bx, by, 120, 36, 9, fill, 255);
        const char *label = keep ? "Keep" : "Revert";
        gfx_text_f(v, f, bx + (120 - gfx_text_wf(f, label)) / 2, by + (36 - font_height(f)) / 2, label, keep ? Th.on_accent : Th.text, 255);
    }
}

static void Compose(int rx, int ry, int rw, int rh)
{
    CANVAS v = { Bb.px + (size_t)ry * Bb.stride + rx, rw, rh, Bb.stride };
    gfx_blit(&v, 0, 0, &(CANVAS){ Bg.px + (size_t)ry * Bg.stride + rx, rw, rh, Bg.stride }, 0, 0, rw, rh);

    if (!SetupMode) DrawDesktopIcons(&v, rx, ry);

    int top = TopVisible();
    for (int i = 0; i < NOrder; i++) {
        WIN *w = &Wins[Order[i]];
        if (w->minimized || !w->shown) continue;
        int s = w->maximized ? 0 : 24;
        if (!(w->x - s < rx + rw && w->x + OuterW(w) + s > rx && w->y - s < ry + rh && w->y + OuterH(w) + s + 6 > ry)) continue;
        int hp = HoverWin == Order[i] ? HoverPart : 0;
        ANIM an = { w->fx_t0, w->fx_dur, w->fx_s0, 256, w->fx_a0, 255, w->fx_dx0, w->fx_dy0, 0, 0 };
        int p;
        if (w->fx_dur && AnimProgress(&an, &p)) {
            DrawWindowFx(&v, rx, ry, w, Order[i] == top, hp, Lerp(an.s0, 256, p), Lerp(an.a0, 255, p), Lerp(an.dx0, 0, p), Lerp(an.dy0, 0, p));
        } else {
            DrawWindow(&v, rx, ry, w, Order[i] == top, hp, true);
        }
    }
    DrawGhosts(&v, rx, ry);

    if (ResizeWin >= 0) {                                       /* live outline while resizing */
        gfx_round_fill(&v, ResizeNx - rx, ResizeNy - ry, ResizeNw + 2, ResizeNh + TITLE_H + 1, RADIUS, Th.accent, 40);
        gfx_round_outline(&v, ResizeNx - rx, ResizeNy - ry, ResizeNw + 2, ResizeNh + TITLE_H + 1, RADIUS, Th.accent, 255);
    }

    LayoutTaskbar();
    if (!SetupMode) { DrawTaskbar(&v, rx, ry); DrawDock(&v, rx, ry); }
    if (!SetupMode && (StartOpen || StartFade)) {
        int al, sl;
        if (PopupParams(&StartAnim, StartOpen, StartFade, &al, &sl))
            DrawPopupFx(&v, rx, ry, StartX(), StartY(), START_W, START_H, al, sl, DrawStart);
        else if (StartOpen) DrawStart(&v, rx, ry);
    }
    if (!SetupMode && (QuickOpen || QuickFade)) {
        int al, sl;
        if (PopupParams(&QuickAnim, QuickOpen, QuickFade, &al, &sl))
            DrawPopupFx(&v, rx, ry, QuickX(), QuickY(), QUICK_W, QUICK_H, al, sl, DrawQuick);
        else if (QuickOpen) DrawQuick(&v, rx, ry);
    }
    if (!SetupMode && CtxOpen) DrawCtx(&v, rx, ry);
    if (Locked) DrawLock(&v, rx, ry);
    if (ModeAsk) DrawModeAsk(&v, rx, ry);
    DrawCursor(&v, rx, ry);
}

static void Flush(void)
{
    if (!Dirty) return;
    DRECT list[MAXD];
    int n = NDR;
    memcpy(list, DR, sizeof(DRECT) * (size_t)n);
    NDR = 0;
    Dirty = false;
    for (int i = 0; i < n; i++) {
        int x = list[i].x0, y = list[i].y0, w = list[i].x1 - x, h = list[i].y1 - y;
        Compose(x, y, w, h);
        for (int j = 0; j < h; j++)
            memcpy(FbPx + (size_t)(y + j) * FbStride + x, Bb.px + (size_t)(y + j) * Bb.stride + x, (size_t)w * 4);
        u_fb_flush(x, y, w, h);                      /* virtio-gpu: tell the host which part of the screen changed */
    }
}

/* ---- animation control -------------------------------------------------------------------------------------- */

static void SlotCenterFor(const WIN *w, int *cx)
{
    LayoutTaskbar();
    *cx = SW / 2;
    for (int i = 0; i < NSlots; i++)
        if (Slots[i].kind != 0 && Slots[i].icon == w->icon) { *cx = Slots[i].x + DOCK_SLOT / 2; break; }
}

static void MakeGhost(const WIN *w, bool minimize)
{
    int slot = -1;
    for (int i = 0; i < 8 && slot < 0; i++) if (!Ghosts[i].used) slot = i;
    if (slot < 0 || !w->px || !Th.animations) return;
    int W = OuterW(w), H = OuterH(w);
    uint32_t *buf = malloc((size_t)W * H * 4);
    if (!buf) return;
    RenderWindowCopy(w, buf, true);
    GHOST *g = &Ghosts[slot];
    g->used = true; g->x = w->x; g->y = w->y; g->w = W; g->h = H; g->px = buf;
    ANIM *a = &g->an;
    a->t0 = Now; a->s0 = 256; a->a0 = 255; a->dx0 = a->dy0 = 0;
    if (minimize) {
        int cx;
        SlotCenterFor(w, &cx);
        a->dur = 230; a->s1 = 56; a->a1 = 0;
        a->dx1 = cx - (w->x + W / 2); a->dy1 = TB_H + 30 - (w->y + H / 2);
    } else {
        a->dur = 140; a->s1 = 238; a->a1 = 0; a->dx1 = a->dy1 = 0;
    }
}

/* The old frame (a snapshot) stretches to the new frame's rectangle while it fades out. */
static void MorphGhost(const WIN *w, int nx, int ny, int ncw, int nch)
{
    int slot = -1;
    for (int i = 0; i < 8 && slot < 0; i++) if (!Ghosts[i].used) slot = i;
    if (slot < 0 || !w->px || !Th.animations) return;
    int W = OuterW(w), H = OuterH(w);
    int NW = ncw + 2 * FRAME, NH = nch + TITLE_H + FRAME;
    uint32_t *buf = malloc((size_t)W * H * 4);
    if (!buf) return;
    RenderWindowCopy(w, buf, true);
    GHOST *g = &Ghosts[slot];
    g->used = true; g->x = w->x; g->y = w->y; g->w = W; g->h = H; g->px = buf;
    ANIM *a = &g->an;
    a->t0 = Now; a->dur = 280; a->s0 = 256; a->a0 = 255; a->dx0 = a->dy0 = 0;
    a->s1 = 256 * NW / W; a->a1 = 0;
    a->dx1 = (nx + NW / 2) - (w->x + W / 2); a->dy1 = (ny + NH / 2) - (w->y + H / 2);
}

static void StartRestoreFx(WIN *w)
{
    int cx;
    SlotCenterFor(w, &cx);
    w->fx_t0 = Now; w->fx_dur = AD(240); w->fx_s0 = 56; w->fx_a0 = 0;
    w->fx_dx0 = cx - (w->x + OuterW(w) / 2);
    w->fx_dy0 = TB_H + 30 - (w->y + OuterH(w) / 2);
}

/* Advances every running animation: damages what changes and retires finished ones. Returns true while any is active. */
static void ShowWindow(WIN *w)
{
    w->shown = true;
    w->fx_t0 = Now; w->fx_dur = AD(210); w->fx_s0 = 232; w->fx_a0 = 0;      /* open: grow from 90 % and fade in */
    if (Th.animations) { BounceT[w->icon] = Now; DockForce = Now + 1500; }   /* the dock shows itself and the icon bounces */
    w->fx_dx0 = w->fx_dy0 = 0;
    DamageWin(w);
    DamageTaskbar();
}

static uint64_t DockLast;

static bool AnimTick(void)
{
    bool any = false;
    if (Locked && LockPhase == 1) {                                                    /* the cover is rising */
        DamageAll();
        any = true;
        if ((int64_t)(Now - RevealT0) >= 480) LockPhase = 2;
    }
    if (Locked && (Unlocking || (ShakeT0 && (int64_t)(Now - ShakeT0) < 440))) {      /* the lock screen fades away / shakes on a wrong password */
        DamageAll();
        any = true;
        if (Unlocking && (int64_t)(Now - UnlockT0) >= 300) { Locked = Unlocking = false; DamageAll(); }
    }
    {   /* hover zoom of the dock icons eases in and out */
        LayoutTaskbar();
        int dt0 = (int)(Now - DockLast);
        if (dt0 < 1) dt0 = 1;
        if (dt0 > 60) dt0 = 60;
        bool moving = false;
        for (int i = 1; i < NSlots; i++) {
            /* like the macOS Dock: the icon under the pointer grows most, its neighbours grow a little */
            int tgt = 0;
            if (DockP > 128 && My >= TB_H && My < TB_H + DOCK_H + 24) {
                int d = Mx - (Slots[i].x + DOCK_SLOT / 2);
                if (d < 0) d = -d;
                if (d < DOCK_SLOT * 2) tgt = 256 - d * 256 / (DOCK_SLOT * 2);
            }
            int *z = &DockZoom[Slots[i].icon];
            if (*z != tgt) {
                int step = Th.animations ? dt0 * 256 * 100 / (110 * AnimPercent[Th.anim_speed]) : 256;
                *z = tgt ? imin(256, *z + step) : imax(0, *z - step);
                moving = true;
            }
            if (BounceT[Slots[i].icon] && (int64_t)(Now - BounceT[Slots[i].icon]) < 900) moving = true;
        }
        if (moving && DockP > 0) {
            int dx, dy, dw, dh;
            DockRect(&dx, &dy, &dw, &dh);
            Damage(dx - 30, 0, dw + 60, TB_H + DOCK_H + 40);
            any = true;
        }
    }
    {   /* the dock: slides in at once, retreats a moment after the pointer has left */
        bool want = (DockHover && NSlots > 1) || (int64_t)(Now - DockForce) < 0;
        if (want != DockWant) { DockWant = want; DockT = Now; }
        if ((int64_t)(Now - DockForce) < 0) any = true;
        int target = DockWant ? 256 : 0;
        if (DockP != target) {
            any = true;
            int dt = (int)(Now - DockLast);
            if (dt < 1) dt = 1;
            if (dt > 60) dt = 60;
            if (target == 256 || (int64_t)(Now - DockT) > 350) {
                int step = Th.animations ? dt * 256 * 100 / (170 * AnimPercent[Th.anim_speed]) : 256;
                if (step < 1) step = 1;
                DockP = target ? imin(256, DockP + step) : imax(0, DockP - step);
                int dx, dy, dw, dh;
                LayoutTaskbar();
                DockRect(&dx, &dy, &dw, &dh);
                Damage(dx - 30, 0, dw + 60, TB_H + DOCK_H + 40);
            }
        }
        DockLast = Now;
    }
    for (int i = 0; i < MAX_WIN; i++) {
        WIN *w = &Wins[i];
        if (w->used && !w->shown && (int64_t)(Now - w->created) > 700) ShowWindow(w);     /* app never drew: show anyway */
        if (!w->used || !w->fx_dur) continue;
        DamageWin(w);
        if (w->fx_s0 > 256) Damage(0, TB_H, SW, SH - TB_H);         /* restoring from a larger frame */
        if ((int64_t)(Now - w->fx_t0) >= w->fx_dur) w->fx_dur = 0; else any = true;
    }
    for (int i = 0; i < 8; i++) {
        GHOST *g = &Ghosts[i];
        if (!g->used) continue;
        {
            int sw = imax(256, g->an.s1) * g->w / 256, sh = imax(256, g->an.s1) * g->h / 256;        /* the biggest the ghost gets */
            int ex = g->x + g->w / 2 + g->an.dx1 - sw / 2, ey = g->y + g->h / 2 + g->an.dy1 - sh / 2;
            int x0 = imin(g->x, ex) - 30, y0 = imin(g->y, ey) - 30, x1 = imax(g->x + g->w, ex + sw) + 30, y1 = imax(g->y + g->h, ey + sh) + 40;
            Damage(x0, y0, x1 - x0, y1 - y0);
        }
        if ((int64_t)(Now - g->an.t0) >= g->an.dur) { free(g->px); g->used = false; } else any = true;
    }
    if ((StartOpen || StartFade) && StartAnim.dur) {
        Damage(StartX() - 30, StartY() - 30, START_W + 60, START_H + 80);
        if ((int64_t)(Now - StartAnim.t0) >= StartAnim.dur) { StartAnim.dur = 0; StartFade = false; } else any = true;
    }
    if ((QuickOpen || QuickFade) && QuickAnim.dur) {
        Damage(QuickX() - 30, QuickY() - 30, QUICK_W + 60, QUICK_H + 80);
        if ((int64_t)(Now - QuickAnim.t0) >= QuickAnim.dur) { QuickAnim.dur = 0; QuickFade = false; } else any = true;
    }
    return any;
}

/* ---- layout (EN/RU) ------------------------------------------------------------------------------------------------------ */

static uint32_t RuMap(int c)
{
    static const char *const lower = "qwertyuiop[]asdfghjkl;'zxcvbnm,.`";
    static const uint32_t ru[] = { 0x439, 0x446, 0x443, 0x43A, 0x435, 0x43D, 0x433, 0x448, 0x449, 0x437, 0x445, 0x44A,
                                   0x444, 0x44B, 0x432, 0x430, 0x43F, 0x440, 0x43E, 0x43B, 0x434, 0x436, 0x44D,
                                   0x44F, 0x447, 0x441, 0x43C, 0x438, 0x442, 0x44C, 0x431, 0x44E, 0x451 };
    bool upper = (c >= 'A' && c <= 'Z');
    char lc = (char)(upper ? c + 32 : c);
    static const char *const shifted_in = "{}:\"<>~";
    static const char *const shifted_lc = "[];',.`";
    const char *sp = strchr(shifted_in, c);
    if (sp && c) { lc = shifted_lc[sp - shifted_in]; upper = true; }
    const char *p = strchr(lower, lc);
    if (p && lc) {
        uint32_t cp = ru[p - lower];
        return upper ? (cp == 0x451 ? 0x401 : cp - 0x20) : cp;
    }
    if (c == '/') return '.';
    if (c == '?') return ',';
    return (uint32_t)c;
}

/* ---- settings --------------------------------------------------------------------------------------------------------------- */

static void BroadcastTheme(void)
{
    for (int i = 0; i < MAX_WIN; i++) {
        if (!Wins[i].used) continue;
        ABI_MSG m;
        memset(&m, 0, sizeof(m));
        m.type = M_THEME;
        u_msg_send(Wins[i].pid, &m);
    }
}

static void RemapScreen(void)
{
    if (u_fb_info(&Fb) < 0) return;
    int nw = (int)Fb.width, nh = (int)Fb.height;
    if (nw == SW && nh == SH) return;
    FbPx = u_fb_map();
    SW = nw; SH = nh; FbStride = (int)(Fb.pitch / 4);
    Bb = (CANVAS){ u_mmap((size_t)SW * SH * 4), SW, SH, SW };
    Bg = (CANVAS){ u_mmap((size_t)SW * SH * 4), SW, SH, SW };
    for (int i = 0; i < MAX_WIN; i++) {
        WIN *w = &Wins[i];
        if (!w->used) continue;
        if (w->maximized) RequestSize(i, 0, TB_H, SW - 2 * FRAME, SH - TB_H - TITLE_H - FRAME);
        w->x = imax(0, imin(w->x, SW - 100));
        w->y = imax(TB_H, imin(w->y, SH - TITLE_H));
    }
}

static void ApplyScreenChange(void)
{
    RemapScreen();
    BuildWallpaper();
    BroadcastTheme();
    DamageAll();
}

/* Settings asked for a new resolution: switch now, then wait for Keep. Revert, Esc or 15 seconds without an answer bring the old mode back. */
static void ModeBegin(int w, int h)
{
    if (ModeAsk || Locked || (w == SW && h == SH)) return;
    int pw = SW, ph = SH;
    if (u_set_mode(w, h) != 0) return;
    ModePrevW = pw; ModePrevH = ph;
    ModeAsk = true; ModeT0 = Now; ModeSec = -1;
    DragWin = ResizeWin = GrabWin = -1;                         /* nothing is half-dragged while the dialog is up */
    ApplyScreenChange();
    Mx = imin(Mx, SW - 1); My = imin(My, SH - 1);
}

static void ModeRevert(void)
{
    if (!ModeAsk) return;
    ModeAsk = false;
    if (u_set_mode(ModePrevW, ModePrevH) != 0) u_set_mode(Th.res_w >= 640 ? Th.res_w : ModePrevW, Th.res_h >= 480 ? Th.res_h : ModePrevH);
    ApplyScreenChange();
}

static void ModeKeep(void)
{
    if (!ModeAsk) return;
    ModeAsk = false;
    Th.res_w = SW; Th.res_h = SH;
    theme_save();
    DamageAll();
}

static void ReloadSettings(void)
{
    theme_load();
    RuLayout = Th.layout_ru;
    RemapScreen();
    LoadDesktop();
    BuildWallpaper();
    BroadcastTheme();
    DamageAll();
}

/* A user signed in on the lock screen: another user's settings replace the current ones and the old user's windows close. */
static void SignedIn(void)
{
    bool changed = strcmp(PrevUser, LockName) != 0;
    strlcpy(PrevUser, LockName, sizeof(PrevUser));
    theme_user_refresh();
    if (!changed) return;
    for (int i = 0; i < MAX_WIN; i++)
        if (Wins[i].used) { int32_t id = Wins[i].id; SendTo(&Wins[i], M_CLOSE, &id, sizeof(id)); }
    u_mkdir(theme_home());
    u_mkdir(theme_config_dir());
    ReloadSettings();
}

static void QuickToggle(int i)
{
    if (i == 0) Th.dark = !Th.dark;
    else if (i == 1) { RuLayout = !RuLayout; Th.layout_ru = RuLayout; }
    else if (i == 2) Th.clock24 = !Th.clock24;
    theme_apply();
    theme_save();
    BuildWallpaper();
    BroadcastTheme();
    DamageAll();
}

/* ---- input -------------------------------------------------------------------------------------------------------------------- */

static void Launch(const char *prog) { u_spawn(prog, ""); }

static void LaunchApp(int i)
{
    CloseMenus();
    DamageTaskbar();
    Launch(Apps[i].prog);
}

/* part: 1 client, 2..4 title buttons (min,max,close), 5 title bar, 10+ resize edges (bitmask + 10) */
static int HitWin(int px, int py, int *part)
{
    for (int i = NOrder - 1; i >= 0; i--) {
        int idx = Order[i];
        WIN *w = &Wins[idx];
        if (w->minimized || !w->shown) continue;
        int ow = OuterW(w), oh = OuterH(w);
        int pad = w->maximized ? 0 : 5;
        if (!Inside(px, py, w->x - pad, w->y - pad, ow + 2 * pad, oh + 2 * pad)) continue;
        if (Inside(px, py, w->x, w->y, ow, oh)) {
            if (py < w->y + TITLE_H) {
                for (int b = 0; b < 3; b++)                           /* minimize, zoom, close on the right */
                    if (Inside(px, py, w->x + ow - 18 - (2 - b) * 26 - 12, w->y + 2, 24, TITLE_H - 4)) { *part = 2 + b; return idx; }
                int e = 0;
                if (!w->maximized && py < w->y + 4) e |= 4;
                if (!w->maximized && px < w->x + 4) e |= 1;
                if (!w->maximized && px >= w->x + ow - 4) e |= 2;
                if (e) { *part = 10 + e; return idx; }
                *part = 5;
                return idx;
            }
            int e = 0;
            if (!w->maximized) {
                if (px < w->x + EDGE) e |= 1;
                if (px >= w->x + ow - EDGE) e |= 2;
                if (py >= w->y + oh - EDGE) e |= 8;
            }
            if (e) { *part = 10 + e; return idx; }
            *part = 1;
            return idx;
        }
        int e = 0;                                                   /* outside the frame, inside the grab padding */
        if (px < w->x) e |= 1;
        if (px >= w->x + ow) e |= 2;
        if (py < w->y) e |= 4;
        if (py >= w->y + oh) e |= 8;
        *part = 10 + e;
        return idx;
    }
    return -1;
}

static int CursorFor(int part)
{
    if (part < 10) return 0;
    int e = part - 10;
    if ((e & 3) && (e & 12)) return ((e & 1) && (e & 4)) || ((e & 2) && (e & 8)) ? 3 : 4;
    return (e & 3) ? 1 : 2;
}

static void ForwardMouse(int idx, int wheel)
{
    WIN *w = &Wins[idx];
    MMouse m = { w->id, Mx - ClientX(w), My - ClientY(w), Buttons, wheel };
    SendTo(w, M_MOUSE, &m, sizeof(m));
}

static void UpdateHover(void)
{
    int nslot = -1, nwin = -1, npart = 0, nstart = -1, nquick = -1;
    LayoutTaskbar();
    nslot = SlotAt(Mx, My);
    if (nslot < 0 && My < TB_H && Mx > SW - 260) nslot = -2;
    bool on_dock;
    {   /* the dock follows the pointer: it opens while the pointer is on the middle of the bar or on the dock itself */
        int dx, dy, dw, dh;
        DockRect(&dx, &dy, &dw, &dh);
        on_dock = DockP > 0 && Inside(Mx, My, dx - 8, TB_H, dw + 16, DOCK_H + 30);
        BarLayout();
        bool on_bar = My < TB_H && Mx > BarX[3] + BarW[3] + 16 && Mx < SW - 260 && !StartOpen && !QuickOpen;
        DockHover = (on_bar || on_dock) && !(DragWin >= 0);
        int nb = BarAt(Mx, My);
        if (nb != HoverBar) { HoverBar = nb; Damage(0, 0, SW, TB_H); }
    }
    nwin = HitWin(Mx, My, &npart);
    if (My < TB_H || on_dock ||
        (StartOpen && Inside(Mx, My, StartX(), StartY(), START_W, START_H)) ||
        (QuickOpen && Inside(Mx, My, QuickX(), QuickY(), QUICK_W, QUICK_H)) ||
        (CtxOpen && Inside(Mx, My, CtxX, CtxY, CTX_W, CtxH()))) { nwin = -1; npart = 0; }
    if (StartOpen) {
        int x = StartX(), y = StartY();
        if (StartMode) { for (int i = 0; i < NAPPS; i++) if (Inside(Mx, My, x + 6, y + 8 + i * 30, START_W - 12, 28)) nstart = i; }
        else for (int k = 0; k < 3; k++) if (Inside(Mx, My, x + 6, y + 8 + k * 30, START_W - 12, 28)) nstart = 200 + k;
    }
    if (QuickOpen) {
        int x = QuickX(), y = QuickY();
        for (int i = 0; i < 3; i++) if (Inside(Mx, My, x + 6, y + 8 + i * 30, QUICK_W - 12, 28)) nquick = i;
    }

    if (nslot != HoverSlot) { HoverSlot = nslot; DamageTaskbar(); }
    if (nwin != HoverWin || npart != HoverPart) {
        if (HoverWin >= 0 && Wins[HoverWin].used) Damage(Wins[HoverWin].x, Wins[HoverWin].y, OuterW(&Wins[HoverWin]), TITLE_H);
        HoverWin = nwin; HoverPart = npart;
        if (nwin >= 0) Damage(Wins[nwin].x, Wins[nwin].y, OuterW(&Wins[nwin]), TITLE_H);
    }
    if (CtxOpen) {
        int nctx = -1;
        for (int i = 0; i < CtxN; i++) if (Inside(Mx, My, CtxX + 6, CtxRowY(i), CTX_W - 12, 28)) nctx = i;
        if (nctx != CtxHover) { CtxHover = nctx; Damage(CtxX, CtxY, CTX_W, CtxH()); }
    }
    if (nstart != HoverStart) { HoverStart = nstart; Damage(StartX(), StartY(), START_W, START_H); }
    if (nquick != HoverQuick) { HoverQuick = nquick; Damage(QuickX(), QuickY(), QUICK_W, QUICK_H); }
    int ck = ResizeWin >= 0 ? CursorKind : CursorFor(npart);
    if (DragWin >= 0) ck = 0;
    if (ck != CursorKind) { CursorKind = ck; Damage(Mx - 40, My - 40, 110, 110); }
}

static void SlotClick(int si)
{
    SLOT *s = &Slots[si];
    if (s->kind == 0) return;
    CloseMenus();
    if (s->count == 0) { if (s->kind == 1) Launch(Apps[s->app].prog); return; }
    int top = TopVisible();
    if (s->top == top) Minimize(s->top); else Raise(s->top);
}

static void CtxAdd(const char *label, int id, bool sep, bool check, bool disabled)
{
    if (CtxN < 16) CtxItems[CtxN++] = (CTXITEM){ label, id, sep, check, disabled };
}

static void CtxShow(int x, int y)
{
    CtxX = imax(4, imin(x, SW - CTX_W - 6));
    CtxY = imax(TB_H, imin(y, SH - CtxH() - 6));
    CtxHover = -1;
    CtxOpen = true;
    Damage(CtxX - 30, CtxY - 30, CTX_W + 60, CtxH() + 80);
}

static void CtxRun(int id)
{
    bool win = CtxWin >= 0 && Wins[CtxWin].used;
    switch (id) {
    case CX_TERMINAL: Launch("terminal"); break;
    case CX_FILES: Launch("files"); break;
    case CX_SETTINGS: Launch("settings"); break;
    case CX_LOCK: LockNow(); break;
    case CX_WALLPAPER:
        Th.wallpaper = (Th.wallpaper + 1) % 8;
        theme_save();
        BuildWallpaper();
        BroadcastTheme();
        DamageAll();
        break;
    case CX_DARK: QuickToggle(0); break;
    case CX_ICONS:
        Th.desktop_icons = !Th.desktop_icons;
        theme_save();
        BroadcastTheme();
        DamageAll();
        break;
    case CX_MIN: if (win) Minimize(CtxWin); break;
    case CX_MAX: if (win) ToggleMaximize(CtxWin); break;
    case CX_SHOW: if (win) Raise(CtxWin); break;
    case CX_CLOSE: if (win) { int32_t wid = Wins[CtxWin].id; SendTo(&Wins[CtxWin], M_CLOSE, &wid, sizeof(wid)); } break;
    case CX_OPEN: if (CtxApp >= 0) Launch(Apps[CtxApp].prog); break;
    case CX_REFRESH: LoadDesktop(); BuildWallpaper(); DamageAll(); break;
    case CX_NEWDIR: case CX_NEWTXT: {
        char p[256];
        if (id == CX_NEWDIR ? fo_new_folder(DeskDir, p, sizeof(p)) : fo_new_text(DeskDir, p, sizeof(p))) {
            LoadDesktop();
            DeskSelectName(fo_base(p));
            if (DSel >= 0) DeskRenameStart(DSel);                                  /* like Windows: the new item asks for its name */
            DamageDesk();
        }
        break;
    }
    case CX_PASTE: {
        char p[256];
        if (fo_paste(DeskDir, p, sizeof(p))) { LoadDesktop(); DeskSelectName(fo_base(p)); DamageDesk(); }
        break;
    }
    case CX_DISPLAY: u_spawn("settings", "displays"); break;
    case CX_PERSONALIZE: u_spawn("settings", "appearance"); break;
    case CX_DESKFILES: u_spawn("files", DeskDir); break;
    case CX_DOPEN: if (CtxFile >= 0 && CtxFile < NDF) DeskOpen(CtxFile); break;
    case CX_DSHOW: u_spawn("files", DeskDir); break;
    case CX_DCUT: case CX_DCOPY:
        if (CtxFile >= 0 && CtxFile < NDF) { char p[256]; DeskPath(CtxFile, p, sizeof(p)); fo_clip_set(p, id == CX_DCUT); }
        break;
    case CX_DRENAME: if (CtxFile >= 0 && CtxFile < NDF) { DSel = CtxFile; DeskRenameStart(CtxFile); } break;
    case CX_DDELETE:                                                               /* asks once more, in the same place */
        CtxN = 0;
        CtxAdd("Delete it for good?", 0, false, false, true);
        CtxAdd("Delete", CX_DCONFIRM, false, false, false);
        CtxAdd("Cancel", 0, false, false, false);
        CtxShow(CtxX, CtxY);
        break;
    case CX_DCONFIRM:
        if (CtxFile >= 0 && CtxFile < NDF) {
            char p[256];
            DeskPath(CtxFile, p, sizeof(p));
            fo_remove(p);
            DSel = -1;
            LoadDesktop();
            DamageDesk();
        }
        break;
    }
}

/* Builds and shows the menu for what is under the pointer; false when the click belongs to somebody else (the application's own window). */
static bool OpenContext(void)
{
    CloseMenus();
    CtxN = 0; CtxWin = -1; CtxApp = -1; CtxFile = -1;
    if (My < TB_H) return false;
    LayoutTaskbar();
    int si = SlotAt(Mx, My);
    if (si >= 0 && Slots[si].kind == 1) {
        SLOT *s = &Slots[si];
        if (s->count > 0 && s->top >= 0) {
            CtxWin = s->top;
            CtxAdd("Show", CX_SHOW, false, false, false);
            CtxAdd("Close window", CX_CLOSE, true, false, false);
        } else {
            CtxApp = s->app;
            CtxAdd("Open", CX_OPEN, false, false, false);
        }
        CtxShow(Mx, My);
        return true;
    }
    int part = 0;
    int idx = HitWin(Mx, My, &part);
    if (idx >= 0) {
        if (part != 5) return false;
        CtxWin = idx;
        CtxAdd("Minimize", CX_MIN, false, false, false);
        CtxAdd(Wins[idx].maximized ? "Restore" : "Maximize", CX_MAX, false, false, false);
        CtxAdd("Close", CX_CLOSE, true, false, false);
        CtxShow(Mx, My);
        return true;
    }
    int df = DeskAt(Mx, My);
    if (df >= 0) {                                                                  /* a file or folder on the desktop */
        CtxFile = df;
        DSel = df;
        DamageDesk();
        CtxAdd(DFiles[df].dir ? "Open" : "Open with Notepad", CX_DOPEN, false, false, false);
        CtxAdd("Show in Files", CX_DSHOW, false, false, false);
        CtxAdd("Cut", CX_DCUT, true, false, false);
        CtxAdd("Copy", CX_DCOPY, false, false, false);
        CtxAdd("Delete", CX_DDELETE, true, false, false);
        CtxAdd("Rename", CX_DRENAME, false, false, false);
        CtxShow(Mx, My);
        return true;
    }
    char clip[256];
    bool has_clip = fo_clip_get(clip, sizeof(clip), 0);
    CtxAdd("Refresh", CX_REFRESH, false, false, false);
    CtxAdd("New folder", CX_NEWDIR, true, false, false);
    CtxAdd("New text document", CX_NEWTXT, false, false, false);
    CtxAdd("Paste", CX_PASTE, true, false, !has_clip);
    CtxAdd("Open in Terminal", CX_TERMINAL, true, false, false);
    CtxAdd("Personalize", CX_PERSONALIZE, false, false, false);
    CtxShow(Mx, My);
    return true;
}

static void MouseButtonsChanged(uint32_t old)
{
    if (ModeAsk) {                                  /* only the confirmation answers */
        if ((Buttons & 1) && !(old & 1)) {
            int b = ModeBtnAt(Mx, My);
            if (b == 0) ModeKeep(); else if (b == 1) ModeRevert();
        }
        return;
    }
    if (Locked) {
        if ((Buttons & 1) && !(old & 1) && !Unlocking) {
            if (LockPhase == 0) { LockPhase = 1; RevealT0 = Now; DamageAll(); }          /* a click lifts the cover too */
            else { int b = LockBtnAt(Mx, My); if (b >= 0) u_power(b == 0 ? 1 : 0); }
        }
        return;
    }
    if ((Buttons & 2) && !(old & 2) && !SetupMode && GrabWin < 0 && ResizeWin < 0 && DragWin < 0) {
        if (OpenContext()) return;
        int rpart = 0, ridx = HitWin(Mx, My, &rpart);
        if (ridx >= 0 && rpart == 1) { Raise(ridx); GrabWin = ridx; ForwardMouse(ridx, 0); return; }      /* a right click inside a window belongs to the application */
    }
    bool down = (Buttons & 1) && !(old & 1);
    bool up = !(Buttons & 1) && (old & 1);

    if (up) {
        if (ResizeWin >= 0 && Wins[ResizeWin].used) {
            WIN *w = &Wins[ResizeWin];
            int idx = ResizeWin;
            ResizeWin = -1;
            Damage(ResizeNx - 4, ResizeNy - 4, ResizeNw + 12, ResizeNh + TITLE_H + 12);
            w->maximized = false;
            RequestSize(idx, ResizeNx, ResizeNy, ResizeNw, ResizeNh);
        }
        DragWin = -1;
        if (Marquee) {
            int x, y, w, h;
            MarqueeRect(&x, &y, &w, &h);
            Damage(x - 2, y - 2, w + 4, h + 4);
            Marquee = false;
        }
        if (GrabWin >= 0 && Wins[GrabWin].used) ForwardMouse(GrabWin, 0);
        GrabWin = -1;
        return;
    }
    if (!down) {
        if (GrabWin >= 0 && Wins[GrabWin].used) ForwardMouse(GrabWin, 0);
        if (!(Buttons & 3)) GrabWin = -1;                                  /* every button is up: the grab ends */
        return;
    }

    if (CtxOpen) {                                  /* a click chooses an item, or closes the menu */
        bool in = Inside(Mx, My, CtxX, CtxY, CTX_W, CtxH());
        int act = in && CtxHover >= 0 && !CtxItems[CtxHover].disabled ? CtxItems[CtxHover].id : 0;
        CtxClose();
        if (in) { if (act) CtxRun(act); return; }
    }
    if (SetupMode) goto setup_hit;                  /* no menus, bar or dock while setting up */
    /* menus first */
    int prev_mode = StartOpen ? StartMode : -1;
    if (StartOpen) {
        if (Inside(Mx, My, StartX(), StartY(), START_W, START_H)) {
            if (HoverStart >= 0 && HoverStart < NAPPS) { LaunchApp(HoverStart); return; }
            if (HoverStart == 200) { CloseMenus(); DamageTaskbar(); LockNow(); return; }
            if (HoverStart == 201) { u_power(1); return; }
            if (HoverStart == 202) { u_power(0); return; }
            return;
        }
        CloseMenus(); DamageTaskbar();
    }
    if (QuickOpen) {
        if (Inside(Mx, My, QuickX(), QuickY(), QUICK_W, QUICK_H)) {
            if (HoverQuick >= 0 && HoverQuick < 3) QuickToggle(HoverQuick);
            return;
        }
        if (!(My < TB_H && Mx > SW - 260)) { CloseMenus(); DamageTaskbar(); }
    }

    int ddx, ddy, ddw, ddh;
    DockRect(&ddx, &ddy, &ddw, &ddh);
    if (My < TB_H || (DockP > 0 && Inside(Mx, My, ddx - 8, TB_H, ddw + 16, DOCK_H + 14))) {
        int bi = BarAt(Mx, My);
        if (bi == 0 || bi == 2) { if (prev_mode != (bi == 2 ? 1 : 0)) OpenStart(bi == 2 ? 1 : 0); return; }
        if (bi == 1) { CloseMenus(); Launch("files"); return; }
        if (bi == 3) { CloseMenus(); Launch("settings"); return; }
        int si = SlotAt(Mx, My);
        if (si >= 0) { SlotClick(si); return; }
        if (Mx > SW - 260) {
            if (QuickOpen) CloseMenus();
            else {
                CloseMenus();
                QuickOpen = true; QuickFade = false;
                QuickAnim.t0 = Now; QuickAnim.dur = AD(200);
                Damage(QuickX() - 30, QuickY() - 30, QUICK_W + 60, QUICK_H + 80);
            }
            DamageTaskbar();
        }
        return;
    }

setup_hit:;
    int part = 0;
    int idx = HitWin(Mx, My, &part);
    if (idx >= 0) {
        WIN *w = &Wins[idx];
        Raise(idx);
        if (part == 4) { int32_t id = w->id; SendTo(w, M_CLOSE, &id, sizeof(id)); }
        else if (part == 2) { if (!SetupMode) Minimize(idx); }
        else if (part == 3) { if (!SetupMode) ToggleMaximize(idx); }
        else if (part >= 10) {
            if (w->pending) return;
            ResizeWin = idx; ResizeEdges = part - 10;
            ResizeX0 = Mx; ResizeY0 = My; ResizeOx = w->x; ResizeOy = w->y; ResizeCw = w->cw; ResizeCh = w->ch;
            ResizeNx = w->x; ResizeNy = w->y; ResizeNw = w->cw; ResizeNh = w->ch;
            CursorKind = CursorFor(part);
        } else if (part == 5) {
            uint64_t now = u_ticks();
            if (LastTitleWin == idx && now - LastTitleClick < 400) { ToggleMaximize(idx); LastTitleWin = -1; return; }
            LastTitleWin = idx; LastTitleClick = now;
            if (!w->maximized) { DragWin = idx; DragDx = Mx - w->x; DragDy = My - w->y; }
        } else if (part == 1) {
            GrabWin = idx;
            ForwardMouse(idx, 0);
        }
        return;
    }

    if (RenIdx >= 0 && DeskAt(Mx, My) != RenIdx) DeskRenameCommit();
    {
        int df = DeskAt(Mx, My);
        if (df >= 0) {
            uint64_t now = u_ticks();
            if (LastDFile == df && now - LastDFileClick < 500) { DeskOpen(df); LastDFile = -1; }
            else { LastDFile = df; LastDFileClick = now; }
            if (DSel != df || SelMask) { DSel = df; SelMask = 0; DamageDesk(); }
            return;
        }
    }
    for (int i = 0; i < NAPPS && Th.desktop_icons; i++) {
        if (!Inside(Mx, My, 12, ICON_Y0 + i * 92, 76, 84)) continue;
        DSel = -1;
        uint64_t now = u_ticks();
        if (LastIconIdx == i && now - LastIconClick < 500) { Launch(Apps[i].prog); LastIconIdx = -1; }
        else { LastIconIdx = i; LastIconClick = now; }
        if (SelMask != (1u << i)) { SelMask = 1u << i; Damage(0, 0, 100, SH); }
        return;
    }
    if (SelMask) { SelMask = 0; Damage(0, 0, 100, SH); }
    if (DSel >= 0) { DSel = -1; DamageDesk(); }
    Marquee = true; MqX0 = Mx; MqY0 = My;                     /* empty desktop: start a rubber-band selection */
}

/* Called while the pointer moves with a marquee active: selects the icons the rectangle touches. */
static void MarqueeMoved(int ox, int oy)
{
    int x, y, w, h;
    int cx = imin(MqX0, ox), cy = imin(MqY0, oy);
    int cw = imax(MqX0, ox) - cx + 1, ch = imax(MqY0, oy) - cy + 1;        /* the previous rectangle */
    Damage(cx - 2, cy - 2, cw + 4, ch + 4);
    MarqueeRect(&x, &y, &w, &h);
    Damage(x - 2, y - 2, w + 4, h + 4);
    uint32_t mask = 0;
    if (Th.desktop_icons)
        for (int i = 0; i < NAPPS; i++) {
            int ix = 12, iy = ICON_Y0 + i * 92;
            if (x < ix + 76 && x + w > ix && y < iy + 84 && y + h > iy) mask |= 1u << i;
        }
    if (mask != SelMask) { SelMask = mask; Damage(0, 0, 100, SH); }
}

static void OnMouse(const ABI_INPUT *in, bool absolute)
{
    int ox = Mx, oy = My;
    uint32_t old = Buttons;
    if (absolute) { Mx = imax(0, imin(SW - 1, in->dx)); My = imax(0, imin(SH - 1, in->dy)); }
    else { Mx = imax(0, imin(SW - 1, Mx + in->dx)); My = imax(0, imin(SH - 1, My + in->dy)); }
    Buttons = in->buttons;

    if (Mx != ox || My != oy) {
        if (Locked) Damage(SW / 2 - 120, SH - 140, 240, 100);          /* hover on the lock screen power buttons */
        if (ModeAsk) DamageModeAsk();
        Damage(ox - 40, oy - 40, 110, 110);
        Damage(Mx - 40, My - 40, 110, 110);
        if (Marquee) {
            MarqueeMoved(ox, oy);
        } else if (DragWin >= 0) {
            WIN *w = &Wins[DragWin];
            DamageWin(w);
            w->x = Mx - DragDx;
            w->y = imax(TB_H, imin(SH - TITLE_H, My - DragDy));
            DamageWin(w);
        } else if (ResizeWin >= 0) {
            WIN *w = &Wins[ResizeWin];
            int dx = Mx - ResizeX0, dy = My - ResizeY0;
            int nx = ResizeOx, ny = ResizeOy, nw = ResizeCw, nh = ResizeCh;
            if (ResizeEdges & 2) nw = ResizeCw + dx;
            if (ResizeEdges & 1) { nw = ResizeCw - dx; nx = ResizeOx + dx; }
            if (ResizeEdges & 8) nh = ResizeCh + dy;
            if (ResizeEdges & 4) { nh = ResizeCh - dy; ny = ResizeOy + dy; }
            int minw = imax(w->min_cw, 160), minh = imax(w->min_ch, 80);
            if (nw < minw) { if (ResizeEdges & 1) nx -= minw - nw; nw = minw; }
            if (nh < minh) { if (ResizeEdges & 4) ny -= minh - nh; nh = minh; }
            Damage(ResizeNx - 4, ResizeNy - 4, ResizeNw + 12, ResizeNh + TITLE_H + 12);
            ResizeNx = nx; ResizeNy = ny; ResizeNw = nw; ResizeNh = nh;
            Damage(nx - 4, ny - 4, nw + 12, nh + TITLE_H + 12);
        } else if (GrabWin >= 0 && Wins[GrabWin].used) {
            PendingMove = true; PendingWin = GrabWin;
        } else if (!StartOpen && !QuickOpen && !CtxOpen && My >= TB_H) {
            int part = 0;
            int t = HitWin(Mx, My, &part);
            if (t >= 0 && part == 1 && t == TopVisible()) { PendingMove = true; PendingWin = t; }
        }
        UpdateHover();
    }
    if (Buttons != old || in->wheel) {
        MouseButtonsChanged(old);
        int t = GrabWin >= 0 ? GrabWin : TopVisible();
        if (in->wheel && !StartOpen && t >= 0 && Inside(Mx, My, ClientX(&Wins[t]), ClientY(&Wins[t]), Wins[t].cw, Wins[t].ch))
            ForwardMouse(t, in->wheel);
        UpdateHover();
    }
}

static void StartKey(int code)
{
    int i = HoverStart >= 0 && HoverStart < NAPPS ? HoverStart : 0;
    if (code == '\n' && StartMode) LaunchApp(i);
}

static void OnKey(const ABI_INPUT *in)
{
    if (ModeAsk) {
        if (in->code == '\n') ModeKeep();
        else if (in->code == 27) ModeRevert();
        return;
    }
    if (Locked) { LockKey(in->code); return; }
    int code = in->code;
    uint32_t mods = in->mods;

    if (RenIdx >= 0) {                                                               /* typing the new name of a desktop item */
        if (code == '\n') DeskRenameCommit();
        else if (code == 27) { RenIdx = -1; DamageDesk(); }
        else if (code == '\b') {
            if (RenFresh) { RenBuf[0] = 0; RenFresh = false; DamageDesk(); return; }
            size_t l = strlen(RenBuf);
            while (l > 0 && ((uint8_t)RenBuf[l - 1] & 0xC0) == 0x80) l--;
            if (l > 0) RenBuf[l - 1] = 0;
            DamageDesk();
        } else {
            if (RuLayout && code < 0x100) code = (int)RuMap(code);
            if (code >= 0x20 && code < 0x10000) {
                if (RenFresh) { RenBuf[0] = 0; RenFresh = false; }
                size_t l = strlen(RenBuf);
                char enc[4];
                int n = utf8_encode((uint32_t)code, enc);
                if (l + (size_t)n < sizeof(RenBuf) - 1) { memcpy(RenBuf + l, enc, (size_t)n); RenBuf[l + (size_t)n] = 0; }
            }
            DamageDesk();
        }
        return;
    }
    if (code == ABI_KEY_SUPER) { if (StartOpen) { CloseMenus(); DamageTaskbar(); } else OpenStart(1); return; }
    if (code == ' ' && (mods & 2)) { RuLayout = !RuLayout; Th.layout_ru = RuLayout; theme_save(); DamageTaskbar(); return; }
    if (code == '\t' && (mods & 4) && NOrder > 1) { Raise(Order[0]); return; }
    if (code == ABI_KEY_F1 + 3 && (mods & 4)) {
        int t = TopVisible();
        if (t >= 0) { int32_t id = Wins[t].id; SendTo(&Wins[t], M_CLOSE, &id, sizeof(id)); }
        return;
    }
    if (code == 27 && (StartOpen || QuickOpen || CtxOpen)) { CloseMenus(); DamageTaskbar(); return; }
    if (StartOpen) { StartKey(code); return; }

    int t = TopVisible();
    if (t < 0) return;
    if (RuLayout && code < 0x100) code = (int)RuMap(code);
    MKey k = { Wins[t].id, code, mods };
    SendTo(&Wins[t], M_KEY, &k, sizeof(k));
}

/* ---- messages from applications -------------------------------------------------------------------------------------------------- */

static int FindWin(int id) { for (int i = 0; i < MAX_WIN; i++) if (Wins[i].used && Wins[i].id == id) return i; return -1; }

static void OnMessage(const ABI_MSG *m)
{
    if (m->type == M_RELOAD) { ReloadSettings(); return; }
    if (m->type == M_SETMODE) { ModeBegin(((const int32_t *)m->data)[0], ((const int32_t *)m->data)[1]); return; }

    if (m->type == M_CREATE) {
        const MCreate *c = (const MCreate *)m->data;
        int slot = -1;
        for (int i = 0; i < MAX_WIN; i++) if (!Wins[i].used) { slot = i; break; }
        uint32_t *px = slot >= 0 && c->w > 0 && c->h > 0 && c->w <= SW && c->h <= SH ? u_shm_map(c->shm) : 0;
        ABI_MSG r;
        memset(&r, 0, sizeof(r));
        r.type = M_CREATED;
        *(int32_t *)r.data = -1;
        if (px) {
            WIN *w = &Wins[slot];
            memset(w, 0, sizeof(*w));
            w->used = true; w->id = NextId++; w->pid = (int)m->from; w->cw = c->w; w->ch = c->h; w->shm = c->shm; w->px = px;
            w->icon = ICON_FILE; w->min_cw = 200; w->min_ch = 120;
            w->shown = false; w->created = Now;      /* stays hidden until the app has drawn its first frame */
            strlcpy(w->title, c->title, sizeof(w->title));
            int n = NOrder;
            w->x = imin(110 + n * 32, imax(0, SW - OuterW(w)));
            w->y = imin(TB_H + 40 + n * 32, imax(TB_H, SH - OuterH(w)));
            if (SetupMode) { w->x = imax(0, (SW - OuterW(w)) / 2); w->y = imax(0, (SH - OuterH(w)) / 2); }
            int old = TopVisible();
            if (old >= 0) { SendFocus(old, 0); DamageWin(&Wins[old]); }
            Order[NOrder++] = slot;
            *(int32_t *)r.data = w->id;
            u_msg_send((int)m->from, &r);
            SendFocus(slot, 1);
            DamageWin(w);
            DamageTaskbar();
            return;
        }
        u_msg_send((int)m->from, &r);
        return;
    }

    int32_t id = *(const int32_t *)m->data;
    int idx = FindWin(m->type == M_PRESENT ? ((const MPresent *)m->data)->win : id);
    if (idx < 0) return;
    WIN *w = &Wins[idx];
    if (w->pid != (int)m->from) return;

    if (m->type == M_PRESENT && !w->shown) {
        ShowWindow(w);
    } else if (m->type == M_PRESENT && !w->minimized) {
        const MPresent *p = (const MPresent *)m->data;
        Damage(ClientX(w) + p->x, ClientY(w) + p->y, p->w, p->h);
    } else if (m->type == M_TITLE) {
        strlcpy(w->title, (const char *)m->data + 4, sizeof(w->title));
        Damage(w->x, w->y, OuterW(w), TITLE_H);
        DamageTaskbar();
    } else if (m->type == M_GLASS) {
        w->glass = true;
        DamageWin(w);
    } else if (m->type == M_ICON) {
        w->icon = ((const int32_t *)m->data)[1];
        Damage(w->x, w->y, OuterW(w), TITLE_H);
        DamageTaskbar();
    } else if (m->type == M_MINSIZE) {
        const MSize *s = (const MSize *)m->data;
        w->min_cw = s->w; w->min_ch = s->h;
    } else if (m->type == M_DESTROY) {
        RemoveWindow(idx);
    } else if (m->type == M_RESIZED) {
        const MResized *r = (const MResized *)m->data;
        uint32_t *npx = u_shm_map(r->shm);
        if (!npx) return;
        DamageWin(w);
        u_shm_free(w->shm);
        w->shm = r->shm; w->px = npx; w->cw = r->w; w->ch = r->h;
        if (w->pending) { w->x = w->px_x; w->y = w->px_y; w->pending = false; }
        if (w->morph) {                                      /* the new frame starts at the old one's size and position */
            w->morph = false;
            int nw = OuterW(w), nh = OuterH(w);
            w->fx_t0 = Now; w->fx_dur = AD(280); w->fx_s0 = 256 * w->morph_w / nw; w->fx_a0 = 0;
            w->fx_dx0 = w->morph_cx - (w->x + nw / 2); w->fx_dy0 = w->morph_cy - (w->y + nh / 2);
        }
        DamageWin(w);
        DamageTaskbar();
    }
}

static bool PidAlive(int pid)
{
    ABI_PROC p;
    for (int i = 0; u_proclist(i, &p) == 1; i++) if (p.pid == pid) return p.alive != 0;
    return false;
}

int main(const char *args)
{
    (void)args;
    LoadUser();                                   /* first: it tells which home directory the settings come from */
    LoadDesktop();
    theme_user_refresh();
    u_mkdir(theme_config_dir());
    theme_load();
    RuLayout = Th.layout_ru;
    if (Th.res_w >= 640 && Th.res_h >= 480) u_set_mode(Th.res_w, Th.res_h);     /* restore the saved video mode */

    if (u_fb_info(&Fb) < 0) return 1;
    FbPx = u_fb_map();
    if (!FbPx) return 1;
    SW = (int)Fb.width; SH = (int)Fb.height; FbStride = (int)(Fb.pitch / 4);

    Bb = (CANVAS){ u_mmap((size_t)SW * SH * 4), SW, SH, SW };
    Bg = (CANVAS){ u_mmap((size_t)SW * SH * 4), SW, SH, SW };
    if (!Bb.px || !Bg.px) return 1;
    {   /* "session=setup" in /etc/flac/system.ini: this is a setup disk */
        char ini[256];
        int fd = u_open("/etc/flac/system.ini", OPEN_READ);
        long n = fd >= 0 ? u_read(fd, ini, sizeof(ini) - 1) : 0;
        if (fd >= 0) u_close(fd);
        if (n > 0) { ini[n] = 0; for (const char *s = ini; *s; s++) if (!strncmp(s, "session=setup", 13)) SetupMode = true; }
    }
    BuildWallpaper();
    Mx = SW / 2; My = SH / 2;
    DamageAll();
    Flush();
    if (SetupMode) u_spawn("installer", "setup");

    uint64_t last_check = 0, last_frame = 0, stats_t = 0, flush_ms = 0;
    int last_stamp = -1, frames = 0;
    bool animating = false;
    for (;;) {
        ABI_INPUT in;
        Now = u_ticks();
        int wait = 250;                  /* idle: input and messages wake us; this only drives the clock check */
        int frame_ms = Th.hz >= 30 ? 1000 / Th.hz : 16;                  /* the refresh rate chosen in Settings */
        if (ModeAsk) wait = 100;
        if (animating) { int64_t left = frame_ms - (int64_t)(Now - last_frame); wait = left < 1 ? 1 : (int)left; }   /* counted from the start of the last frame */
        int got = u_input(&in, (uint32_t)wait);
        Now = u_ticks();                 /* we may have slept up to 250 ms: animations must start from the real time */
        if (got == 1) {
            do {
                if (in.type == ABI_INPUT_MOUSE) OnMouse(&in, (in.buttons & 0x100) != 0);
                else OnKey(&in);
            } while (u_input(&in, 0) == 1);
        }
        if (PendingMove && PendingWin >= 0 && Wins[PendingWin].used && !StartOpen && !QuickOpen) ForwardMouse(PendingWin, 0);
        PendingMove = false;

        ABI_MSG m;
        Now = u_ticks();
        while (u_msg_recv(&m, 0) == 1) OnMessage(&m);

        if (ModeAsk) {
            if ((int64_t)(Now - ModeT0) >= MODE_ASK_MS) ModeRevert();
            else { int s = ModeSecondsLeft(); if (s != ModeSec) { ModeSec = s; DamageModeAsk(); } }
        }

        uint64_t now = u_ticks();
        if (now - last_check > 400) {
            last_check = now;
            if (RenIdx < 0 && !SetupMode && LoadDesktop()) DamageDesk();                 /* another window changed ~/Desktop */
            for (int i = 0; i < MAX_WIN; i++) if (Wins[i].used && !PidAlive(Wins[i].pid)) RemoveWindow(i);
            ABI_TIME t;
            u_time(&t);
            int stamp = Th.show_seconds ? t.second + 60 * t.minute : t.minute + 60 * t.hour;
            if (stamp != last_stamp) { last_stamp = stamp; Damage(SW - 300, 0, 300, TB_H); if (Locked) DamageAll(); }
        }
        Now = u_ticks();
        animating = AnimTick();
        if (Dirty) {
            uint64_t t0 = u_ticks();
            Flush();
            last_frame = t0;
            frames++;
            flush_ms += u_ticks() - t0;
        }
#if WM_STATS
        if (Now - stats_t >= 3000) {
            if (frames) printf("[wm] %d frames in %llu ms, avg frame %llu ms\n", frames, (unsigned long long)(Now - stats_t), (unsigned long long)(flush_ms / frames));
            stats_t = Now; frames = 0; flush_ms = 0;
        }
#else
        (void)stats_t; (void)flush_ms; (void)frames;
#endif
    }
}
