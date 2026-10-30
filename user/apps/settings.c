/* settings - system settings in the style of macOS: a sidebar of coloured icon tiles and grouped lists on the right. */
#include "gui.h"

#define SIDE_W 232
#define ROW_H  44

enum { P_NETWORK, P_APPEARANCE, P_DESKTOP, P_DISPLAYS, P_KEYBOARD, P_TIME, P_ABOUT, NPAGES };

static const struct { const char *label; int icon; uint32_t color; } Pages[NPAGES] = {
    { "Network",          ICON_G_GLOBE, 0x0A84FF },
    { "Appearance",       ICON_BRUSH,   0x5E5CE6 },
    { "Desktop & Dock",   ICON_GRID,    0x30B0C7 },
    { "Displays",         ICON_DISPLAY, 0x0A84FF },
    { "Keyboard",         ICON_KEYBOARD, 0x8E8E93 },
    { "Date & Time",      ICON_G_CLOCK, 0xFF9F0A },
    { "About",            ICON_INFO,    0x8E8E93 },
};

typedef struct HOT { int x, y, w, h, id; } HOT;

static GUI_WINDOW *Win;
static int Page = P_APPEARANCE;
static HOT Hots[96];
static int NHots, HoverId = -1, Scroll, MaxScroll;
static uint32_t PrevButtons;
static ABI_SYSINFO Info;
static int TogP[64], SelY = -1, Dt = 16;                  /* animation state: switch knobs, the sidebar pill, frame time */
static bool TogInit[64], Animating;
static uint64_t LastDraw, PageT0;

static const struct { int w, h; } Modes[] = { { 1024, 768 }, { 1280, 720 }, { 1280, 800 }, { 1366, 768 }, { 1600, 900 }, { 1920, 1080 }, { 2560, 1440 } };
#define NMODES ((int)(sizeof(Modes) / sizeof(Modes[0])))
static const char *const WallNames[8] = { "Bloom", "Gradient", "Waves", "Solid", "Aurora", "Dunes", "Silk", "Glow" };

static void Reg(int id, int x, int y, int w, int h)
{
    if (NHots < (int)(sizeof(Hots) / sizeof(Hots[0]))) Hots[NHots++] = (HOT){ x, y, w, h, id };
}

static int HitAt(int mx, int my)
{
    for (int i = NHots - 1; i >= 0; i--)
        if (mx >= Hots[i].x && my >= Hots[i].y && mx < Hots[i].x + Hots[i].w && my < Hots[i].y + Hots[i].h) return Hots[i].id;
    return -1;
}

static void Changed(void)
{
    theme_apply();
    theme_save();
    gui_notify_reload();
}

/* ---- layout helpers ---------------------------------------------------------------------------------------- */

static int Y;                                        /* running y of the next block, scroll applied */
static int GX(void) { return SIDE_W + 28; }
static int GW(void) { return Win->w - SIDE_W - 56; }

static struct { int y0, i, n; } G;

static void Heading(const char *t)
{
    gfx_text_f(&Win->cv, gfx_font(FONT_UI_H), GX(), 22 - Scroll, t, Th.text, 255);
    Y = 74 - Scroll;
}

static void Caption(const char *t)
{
    gfx_text_f(&Win->cv, gfx_font(FONT_UI_S), GX() + 6, Y, t, Th.text3, 255);
    Y += 22;
}

static void GroupBegin(int rows)
{
    CANVAS *c = &Win->cv;
    G.y0 = Y; G.i = 0; G.n = rows;
    gfx_glass(c, GX(), Y, GW(), rows * ROW_H, 14, Th.surface, 205);
}

static int RowTop(void)                              /* y of the next row; draws the hairline above it */
{
    int y = G.y0 + G.i * ROW_H;
    if (G.i > 0) gfx_hline(&Win->cv, GX() + 14, y, GW() - 28, Th.border);
    G.i++;
    return y;
}

static void GroupEnd(void) { Y = G.y0 + G.n * ROW_H + 22; }

static void RowText(int y, const char *label, uint32_t col)
{
    FONT *f = gfx_font(FONT_UI);
    gfx_text_f(&Win->cv, f, GX() + 16, y + (ROW_H - font_height(f)) / 2, label, col, 255);
}

static void RowValue(const char *label, const char *value)
{
    int y = RowTop();
    FONT *f = gfx_font(FONT_UI);
    RowText(y, label, Th.text);
    char fit[96];
    gfx_text_fit(f, value, GW() - 220, fit, sizeof(fit));
    gfx_text_f(&Win->cv, f, GX() + GW() - 16 - gfx_text_wf(f, fit), y + (ROW_H - font_height(f)) / 2, fit, Th.text2, 255);
}

static void RowToggle(const char *label, bool on, int id)
{
    int y = RowTop();
    RowText(y, label, Th.text);
    int k = id & 63, target = on ? 256 : 0;
    if (!TogInit[k]) { TogInit[k] = true; TogP[k] = target; }
    else if (TogP[k] != target) {                                   /* the knob slides, the track changes colour */
        int step = Dt * 256 / 150;
        if (step < 1) step = 1;
        TogP[k] = target > TogP[k] ? (TogP[k] + step > 256 ? 256 : TogP[k] + step) : (TogP[k] - step < 0 ? 0 : TogP[k] - step);
        Animating = true;
    }
    ui_toggle_p(&Win->cv, GX() + GW() - 16 - 40, y + (ROW_H - 22) / 2, TogP[k], HoverId == id ? UI_HOVER : UI_NORMAL);
    Reg(id, GX(), y, GW(), ROW_H);
}

static void RowChoice(const char *label, bool selected, int id)
{
    int y = RowTop();
    if (HoverId == id) gfx_round_fill(&Win->cv, GX() + 4, y + 3, GW() - 8, ROW_H - 6, 7, Th.hover, 255);
    RowText(y, label, Th.text);
    if (selected) ui_icon(&Win->cv, ICON_CHECK, GX() + GW() - 28, y + ROW_H / 2, 16, Th.accent);
    Reg(id, GX(), y, GW(), ROW_H);
}

/* ---- pages ------------------------------------------------------------------------------------------------------ */

static void IpText(uint32_t ip, char *out, size_t cap) { RtlFormat(out, cap, "%u.%u.%u.%u", ip & 255, (ip >> 8) & 255, (ip >> 16) & 255, ip >> 24); }

static void PageNetwork(void)
{
    Heading("Network");
    ABI_NETINFO n;
    u_net_info(&n);
    char a[24], b[24], c[24], m[24];
    IpText(n.ip, a, sizeof(a)); IpText(n.gw, b, sizeof(b)); IpText(n.dns, c, sizeof(c));
    RtlFormat(m, sizeof(m), "%02x:%02x:%02x:%02x:%02x:%02x", n.mac[0], n.mac[1], n.mac[2], n.mac[3], n.mac[4], n.mac[5]);
    Caption("Ethernet");
    GroupBegin(5);
    RowValue("Status", n.up ? "Connected" : "Not connected");
    RowValue("IP address", a);
    RowValue("Router", b);
    RowValue("DNS server", c);
    RowValue("MAC address", m);
    GroupEnd();
}

static void Mini(CANVAS *c, int x, int y, bool dark, bool selected, const char *label, int id)
{
    uint32_t bg = dark ? 0x1E1E20 : 0xF2F2F4, bar = dark ? 0x3A3A3C : 0xDCDCE0, line = dark ? 0x48484A : 0xC9C9CE;
    if (selected) gfx_round_outline(c, x - 3, y - 3, 126, 86, 10, Th.accent, 255), gfx_round_outline(c, x - 4, y - 4, 128, 88, 11, Th.accent, 255);
    gfx_round_fill(c, x, y, 120, 80, 8, bg, 255);
    gfx_round_outline(c, x, y, 120, 80, 8, Th.border, 255);
    gfx_fill(c, x + 1, y + 1, 118, 10, bar);
    gfx_circle(c, x + 8, y + 6, 2, 0xFF5F57, 255); gfx_circle(c, x + 16, y + 6, 2, 0xFEBC2E, 255); gfx_circle(c, x + 24, y + 6, 2, 0x28C840, 255);
    gfx_round_fill(c, x + 10, y + 22, 60, 8, 3, Th.accent, 255);
    gfx_round_fill(c, x + 10, y + 38, 96, 6, 3, line, 255);
    gfx_round_fill(c, x + 10, y + 50, 80, 6, 3, line, 255);
    gfx_text_c(c, gfx_font(FONT_UI_S), x + 60, y + 90, label, Th.text);
    Reg(id, x - 4, y - 4, 128, 110);
}

static void PageAppearance(void)
{
    CANVAS *c = &Win->cv;
    Heading("Appearance");
    Caption("Appearance");
    Mini(c, GX() + 6, Y + 4, false, !Th.dark, "Light", 200);
    Mini(c, GX() + 160, Y + 4, true, Th.dark, "Dark", 201);
    Y += 122;

    Caption("Accent colour");
    GroupBegin(1);
    int y = RowTop();
    for (int i = 0; i < ACCENT_COUNT; i++) {
        int cx = GX() + 28 + i * 40, cy = y + ROW_H / 2;
        if (i == Th.accent_idx) gfx_ring(c, cx, cy, 13, 2, Th.text3, 255);
        gfx_circle(c, cx, cy, 9, AccentPresets[i], 255);
        if (i == Th.accent_idx) ui_icon(c, ICON_CHECK, cx, cy, 12, 0xFFFFFF);
        Reg(210 + i, cx - 16, y, 32, ROW_H);
    }
    GroupEnd();

    Caption("Font");
    GroupBegin(FONT_FAMILIES);
    for (int i = 0; i < FONT_FAMILIES; i++) {
        if (gfx_font_family_installed(i)) RowChoice(FontFamilyNames[i], Th.font_family == i, 270 + i);
        else { char t[64]; RtlFormat(t, sizeof(t), "%s  (not installed)", FontFamilyNames[i]); int ry = RowTop(); RowText(ry, t, Th.text3); }
    }
    GroupEnd();
    gfx_text_f(c, gfx_font(FONT_UI_S), GX() + 6, Y - 12, "Applies to windows opened from now on.", Th.text3, 255);
    Y += 12;

    Caption("Wallpaper");
    GroupBegin(1);
    y = RowTop();
    int tw = (GW() - 32) / 4;
    static const uint32_t PicTopD[4] = { 0x070A24, 0x3A1C78, 0x2A3C52, 0x0A0C1C }, PicBotD[4] = { 0x5A2A9A, 0xFF8A64, 0x5A2A52, 0xC4506A };   /* stand-ins for the pictures */
    static const uint32_t PicTopL[4] = { 0xEEF1FF, 0x8CBEFF, 0xC8E8EE, 0xF8F6FC }, PicBotL[4] = { 0xF4A8E0, 0xFFE8C0, 0xF2C8D8, 0xF8B8A0 };
    const uint32_t *PicTop = Th.dark ? PicTopD : PicTopL, *PicBot = Th.dark ? PicBotD : PicBotL;
    for (int row = 0; row < 2; row++) {
        for (int k = 0; k < 4; k++) {
            int i = row * 4 + k;
            int x = GX() + 8 + k * tw, ty = y + 6;
            if (i < 4) {
                uint32_t base = Th.dark ? 0x0A1412 : 0xE4EEEA;
                uint32_t col = i == 3 ? gfx_mix(Th.bg, Th.accent, 20) : gfx_mix(base, Th.accent, i == 0 ? 130 : i == 1 ? 170 : 110);
                gfx_round_fill(c, x, ty, tw - 12, ROW_H - 12, 6, col, 255);
            } else {
                gfx_round_fill(c, x, ty, tw - 12, ROW_H - 12, 6, PicTop[k], 255);
                for (int j = 0; j < ROW_H - 20; j++) gfx_hline(c, x + 4, ty + 4 + j, tw - 20, gfx_mix(PicTop[k], PicBot[k], j * 255 / (ROW_H - 21)));
                gfx_round_outline(c, x, ty, tw - 12, ROW_H - 12, 6, Th.border, 255);
            }
            if (i == Th.wallpaper) gfx_round_outline(c, x - 2, y + 4, tw - 8, ROW_H - 8, 8, Th.accent, 255);
            gfx_text_c(c, gfx_font(FONT_UI_S), x + (tw - 12) / 2, y + (ROW_H - 12) / 2 - 2, WallNames[i], i >= 4 ? (Th.dark ? 0xFFFFFF : 0x20242C) : Th.text);
            Reg(220 + i, x, y, tw - 8, ROW_H);
        }
        if (row == 0) { GroupEnd(); GroupBegin(1); y = RowTop(); }
    }
    GroupEnd();
}

static void PageDesktop(void)
{
    Heading("Desktop & Dock");
    Caption("Desktop");
    GroupBegin(2);
    RowToggle("Show icons on the desktop", Th.desktop_icons, 230);
    RowToggle("Large mouse pointer", Th.big_cursor, 231);
    GroupEnd();
    Caption("Effects");
    GroupBegin(1);
    RowToggle("Animation effects", Th.animations, 232);
    GroupEnd();
    gfx_text_f(&Win->cv, gfx_font(FONT_UI_S), GX() + 6, Y - 12, "Windows, menus and the Dock fade, scale and bounce.", Th.text3, 255);
    Y += 8;
    if (Th.animations) {
        Caption("Animation speed");
        GroupBegin(3);
        RowChoice("Fast", Th.anim_speed == 0, 233);
        RowChoice("Normal", Th.anim_speed == 1, 234);
        RowChoice("Slow", Th.anim_speed == 2, 235);
        GroupEnd();
    }
}

static char SizeBuf[2][8];                           /* the custom width and height being typed */
static int SizeFocus;                                /* 0 none, 1 width, 2 height */

static int ParseNum(const char *s) { int v = 0; while (*s >= '0' && *s <= '9') v = v * 10 + (*s++ - '0'); return v; }

static bool SizeValid(int *w, int *h)
{
    *w = ParseNum(SizeBuf[0]); *h = ParseNum(SizeBuf[1]);
    return Info.bga && *w >= 640 && *h >= 480 && *w <= (int)Info.max_w && *h <= (int)Info.max_h;
}

static void RowField(const char *label, int k, int id)
{
    int y = RowTop();
    RowText(y, label, Th.text);
    int fw = 120, fx = GX() + GW() - 16 - fw, fy = y + 7;
    gfx_round_fill(&Win->cv, fx, fy, fw, ROW_H - 14, 8, Th.bg, 255);
    gfx_round_outline(&Win->cv, fx, fy, fw, ROW_H - 14, 8, SizeFocus == k + 1 ? Th.accent : Th.border, 255);
    FONT *f = gfx_font(FONT_UI);
    char t[12];
    RtlFormat(t, sizeof(t), "%s%s", SizeBuf[k], SizeFocus == k + 1 ? "|" : "");
    gfx_text_f(&Win->cv, f, fx + 12, fy + (ROW_H - 14 - font_height(f)) / 2, t, Th.text, 255);
    Reg(id, GX(), y, GW(), ROW_H);
}

static void ApplySize(void)
{
    int w, h;
    if (SizeValid(&w, &h)) gui_set_mode(w, h);
}

static const int Rates[] = { 30, 60, 75, 120, 144 };
#define NRATES ((int)(sizeof(Rates) / sizeof(Rates[0])))

static void PageDisplays(void)
{
    Heading("Displays");
    char t[64];
    static bool SizeInit;
    if (!SizeInit) { SizeInit = true; RtlFormat(SizeBuf[0], sizeof(SizeBuf[0]), "%u", Info.fb_w); RtlFormat(SizeBuf[1], sizeof(SizeBuf[1]), "%u", Info.fb_h); }
    RtlFormat(t, sizeof(t), "%u x %u @ %d Hz", Info.fb_w, Info.fb_h, Th.hz);
    Caption("Built-in display");
    GroupBegin(1);
    RowValue("Current mode", t);
    GroupEnd();
    Caption(Info.bga ? "Resolution" : "Resolution (this display adapter cannot change it)");
    GroupBegin(NMODES);
    for (int i = 0; i < NMODES; i++) {
        bool ok = Info.bga && Modes[i].w <= (int)Info.max_w && Modes[i].h <= (int)Info.max_h;
        bool cur = Info.fb_w == (uint32_t)Modes[i].w && Info.fb_h == (uint32_t)Modes[i].h;
        RtlFormat(t, sizeof(t), "%d x %d", Modes[i].w, Modes[i].h);
        if (ok) RowChoice(t, cur, 240 + i);
        else { int y = RowTop(); RowText(y, t, Th.text3); }
    }
    GroupEnd();

    RtlFormat(t, sizeof(t), "Custom resolution (%d x %d to %u x %u)", 640, 480, Info.max_w, Info.max_h);
    Caption(Info.bga ? t : "Custom resolution (this display adapter cannot change it)");
    GroupBegin(3);
    RowField("Width", 0, 290);
    RowField("Height", 1, 291);
    {
        int y = RowTop(), w, h;
        bool ok = SizeValid(&w, &h);
        if (ok && HoverId == 292) gfx_round_fill(&Win->cv, GX() + 4, y + 3, GW() - 8, ROW_H - 6, 7, Th.hover, 255);
        RowText(y, "Apply (asks to keep the new size for 15 seconds)", ok ? Th.accent : Th.text3);
        if (ok) Reg(292, GX(), y, GW(), ROW_H);
    }
    GroupEnd();

    Caption("Refresh rate");
    GroupBegin(NRATES);
    for (int i = 0; i < NRATES; i++) {
        RtlFormat(t, sizeof(t), "%d Hz", Rates[i]);
        RowChoice(t, Th.hz == Rates[i], 280 + i);
    }
    GroupEnd();
    gfx_text_f(&Win->cv, gfx_font(FONT_UI_S), GX() + 6, Y - 12, "How often the desktop redraws animations and the pointer.", Th.text3, 255);
    Y += 8;
}

static void PageKeyboard(void)
{
    Heading("Keyboard");
    Caption("Input source");
    GroupBegin(2);
    RowChoice("English (US)", !Th.layout_ru, 250);
    RowChoice("Russian", Th.layout_ru, 251);
    GroupEnd();
    gfx_text_f(&Win->cv, gfx_font(FONT_UI_S), GX() + 6, Y - 12, "Ctrl+Space switches the input source anywhere.", Th.text3, 255);
    Y += 8;
}

static void PageTime(void)
{
    Heading("Date & Time");
    Caption("Menu bar clock");
    GroupBegin(2);
    RowToggle("24-hour time", Th.clock24, 260);
    RowToggle("Show seconds", Th.show_seconds, 261);
    GroupEnd();
}

static void PageAbout(void)
{
    CANVAS *c = &Win->cv;
    Heading("About");
    ABI_STATS st;
    u_stats(&st);
    gfx_round_fill(c, GX(), Y, GW(), 88, 10, Th.surface, 255);
    gfx_round_outline(c, GX(), Y, GW(), 88, 10, Th.border, 255);
    gfx_round_fill(c, GX() + 18, Y + 16, 56, 56, 14, Th.accent, 255);
    ui_flac_mark(c, GX() + 46, Y + 44, 36, 0xFFFFFF);
    gfx_text_f(c, gfx_font(FONT_UI_H), GX() + 92, Y + 16, "FlacOS", Th.text, 255);
    gfx_text_f(c, gfx_font(FONT_UI), GX() + 92, Y + 48, "Version 0.1.0", Th.text2, 255);
    Y += 112;
    char b[96];
    Caption("Hardware");
    GroupBegin(5);
    RowValue("Processor", Info.cpu);
    RtlFormat(b, sizeof(b), "%llu MB", (unsigned long long)(st.total_kb >> 10));
    RowValue("Memory", b);
    RtlFormat(b, sizeof(b), "%u disk(s), %llu MB", Info.disks, (unsigned long long)(Info.disk_bytes >> 20));
    RowValue("Storage", b);
    RtlFormat(b, sizeof(b), "%u x %u", Info.fb_w, Info.fb_h);
    RowValue("Display", b);
    RtlFormat(b, sizeof(b), "%s via %s", Info.firmware, Info.loader);
    RowValue("Firmware", b);
    GroupEnd();
    Caption("System");
    GroupBegin(3);
    RowValue("Device name", "flac");
    RowValue("Kernel", "static 0.1.0 (C + Rust, x86-64)");
    uint64_t s = st.uptime_ms / 1000;
    RtlFormat(b, sizeof(b), "%llu:%02llu:%02llu", (unsigned long long)(s / 3600), (unsigned long long)(s / 60 % 60), (unsigned long long)(s % 60));
    RowValue("Uptime", b);
    GroupEnd();
}

/* ---- window ------------------------------------------------------------------------------------------------------- */

static void Draw(void)
{
    CANVAS *c = &Win->cv;
    FONT *f = gfx_font(FONT_UI);
    NHots = 0;
    uint64_t now = u_ticks();
    Dt = LastDraw ? (int)(now - LastDraw) : 16;
    if (Dt < 1) Dt = 1;
    if (Dt > 60) Dt = 60;
    LastDraw = now;
    Animating = false;
    gfx_fill(c, 0, 0, Win->w, Win->h, Th.bg);

    switch (Page) {
    case P_NETWORK: PageNetwork(); break;
    case P_APPEARANCE: PageAppearance(); break;
    case P_DESKTOP: PageDesktop(); break;
    case P_DISPLAYS: PageDisplays(); break;
    case P_KEYBOARD: PageKeyboard(); break;
    case P_TIME: PageTime(); break;
    default: PageAbout(); break;
    }
    if (Th.animations && now - PageT0 < 200) {                     /* a page fades in */
        gfx_fill_a(c, SIDE_W, 0, Win->w - SIDE_W, Win->h, Th.bg, (int)(255 - 255 * (now - PageT0) / 200));
        Animating = true;
    }
    MaxScroll = Y + Scroll + 16 - Win->h;
    if (MaxScroll < 0) MaxScroll = 0;
    if (Scroll > MaxScroll) Scroll = MaxScroll;
    if (MaxScroll) ui_scrollbar(c, Win->w - 8, 8, Win->h - 16, Scroll, Win->h, Win->h + MaxScroll);

    /* the sidebar sits over the scrolled content */
    gfx_fill_t(c, 0, 0, SIDE_W, Win->h, Th.dark ? 0x2A2A2E : 0xB6B6BB, Th.dark ? 70 : 85);   /* see-through sidebar */
    gfx_glass(c, 16, 14, SIDE_W - 32, 30, 15, Th.surface, 120);
    ui_icon(c, ICON_SEARCH, 30, 29, 14, Th.text3);
    gfx_text_f(c, f, 44, 29 - font_height(f) / 2, "Search", Th.text3, 255);
    int pill = 58 + Page * 36;                                        /* the selection pill glides to the new page */
    if (SelY < 0 || !Th.animations) SelY = pill;
    else if (SelY != pill) {
        int d = pill - SelY, step = d * Dt / 70;
        if (step == 0) step = d > 0 ? 1 : -1;
        SelY = (d > 0 && SelY + step > pill) || (d < 0 && SelY + step < pill) ? pill : SelY + step;
        Animating = true;
    }
    gfx_round_fill(c, 10, SelY, SIDE_W - 20, 32, 8, Th.accent, 255);
    for (int i = 0; i < NPAGES; i++) {
        int y = 58 + i * 36;
        bool cur = i == Page;
        if (!cur && HoverId == 100 + i) gfx_round_fill(c, 10, y, SIDE_W - 20, 32, 8, Th.hover, 255);
        gfx_round_fill(c, 18, y + 5, 22, 22, 6, Pages[i].color, 255);
        ui_icon(c, Pages[i].icon, 29, y + 16, 14, 0xFFFFFF);
        gfx_text_f(c, f, 50, y + (32 - font_height(f)) / 2, Pages[i].label, cur ? Th.on_accent : Th.text, 255);
        Reg(100 + i, 10, y, SIDE_W - 20, 32);
    }
    gui_present_all(Win);
}

static void Act(int id)
{
    if (id >= 100 && id < 100 + NPAGES) { Page = id - 100; Scroll = 0; PageT0 = u_ticks(); return; }
    if (id == 200 || id == 201) { Th.dark = id == 201; Changed(); }
    else if (id >= 210 && id < 210 + ACCENT_COUNT) { Th.accent_idx = id - 210; Changed(); }
    else if (id >= 220 && id < 228) { Th.wallpaper = id - 220; Changed(); }
    else if (id == 230) { Th.desktop_icons = !Th.desktop_icons; Changed(); }
    else if (id == 231) { Th.big_cursor = !Th.big_cursor; Changed(); }
    else if (id == 232) { Th.animations = !Th.animations; Changed(); }
    else if (id >= 233 && id <= 235) { Th.anim_speed = id - 233; Changed(); }
    else if (id >= 270 && id < 270 + FONT_FAMILIES) { Th.font_family = id - 270; gfx_set_font_family(Th.font_family); Changed(); }
    else if (id >= 240 && id < 240 + NMODES) {                                  /* the desktop switches and asks to keep it */
        gui_set_mode(Modes[id - 240].w, Modes[id - 240].h);
        RtlFormat(SizeBuf[0], sizeof(SizeBuf[0]), "%d", Modes[id - 240].w);
        RtlFormat(SizeBuf[1], sizeof(SizeBuf[1]), "%d", Modes[id - 240].h);
    }
    else if (id == 290 || id == 291) SizeFocus = id - 289;
    else if (id == 292) ApplySize();
    else if (id >= 280 && id < 280 + NRATES) { Th.hz = Rates[id - 280]; Changed(); }
    else if (id == 250 || id == 251) { Th.layout_ru = id == 251; Changed(); }
    else if (id == 260) { Th.clock24 = !Th.clock24; Changed(); }
    else if (id == 261) { Th.show_seconds = !Th.show_seconds; Changed(); }
}

int main(const char *args)
{
    if (args && !strcmp(args, "displays")) Page = P_DISPLAYS;                 /* opened from the desktop menu */
    else if (args && !strcmp(args, "appearance")) Page = P_APPEARANCE;
    sys1(SYS_SYSINFO, U(&Info));
    Win = gui_create(820, 580, "Settings");
    if (!Win) return 1;
    gui_set_icon(Win, ICON_GEAR);
    gui_set_translucent(Win);
    gui_set_min_size(Win, 640, 420);
    Draw();

    for (;;) {
        GUI_EVENT ev;
        if (!gui_next(Win, &ev, Animating ? 16 : (Page == P_NETWORK || Page == P_ABOUT) ? 1000 : 0xFFFFFFFF)) { Draw(); continue; }
        if (ev.type == EV_CLOSE) break;
        if (ev.type == EV_MOUSE) {
            HoverId = HitAt(ev.x, ev.y);
            if (ev.wheel) { Scroll -= ev.wheel * 40; if (Scroll < 0) Scroll = 0; if (Scroll > MaxScroll) Scroll = MaxScroll; }
            if ((ev.buttons & 1) && !(PrevButtons & 1) && HoverId >= 0) Act(HoverId);
            PrevButtons = ev.buttons;
        } else if (ev.type == EV_THEME) {                                       /* also sent after the desktop changed the video mode */
            ABI_FB fb;
            if (u_fb_info(&fb) == 0) {
                Info.fb_w = fb.width; Info.fb_h = fb.height;
                RtlFormat(SizeBuf[0], sizeof(SizeBuf[0]), "%u", Info.fb_w);
                RtlFormat(SizeBuf[1], sizeof(SizeBuf[1]), "%u", Info.fb_h);
            }
        } else if (ev.type == EV_KEY) {
            if (Page == P_DISPLAYS && SizeFocus) {
                char *b = SizeBuf[SizeFocus - 1];
                size_t l = strlen(b);
                if (ev.code >= '0' && ev.code <= '9' && l < 4) { b[l] = (char)ev.code; b[l + 1] = 0; Draw(); continue; }
                if (ev.code == '\b') { if (l) b[l - 1] = 0; Draw(); continue; }
                if (ev.code == '\t') { SizeFocus = SizeFocus == 1 ? 2 : 1; Draw(); continue; }
                if (ev.code == '\n') { if (SizeFocus == 1) SizeFocus = 2; else ApplySize(); Draw(); continue; }
                if (ev.code == 27) { SizeFocus = 0; Draw(); continue; }
            }
            if (ev.code == ABI_KEY_DOWN) Scroll += 40;
            else if (ev.code == ABI_KEY_UP) Scroll -= 40;
            else if (ev.code == ABI_KEY_PGDN) Scroll += 300;
            else if (ev.code == ABI_KEY_PGUP) Scroll -= 300;
            if (Scroll < 0) Scroll = 0;
            if (Scroll > MaxScroll) Scroll = MaxScroll;
        }
        Draw();
    }
    gui_destroy(Win);
    return 0;
}
