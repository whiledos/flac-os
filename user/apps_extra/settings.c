/*
 * settings - the Settings app. Pages: System, Personalization, Display, Time & language, Apps, About.
 * Everything is stored in ini files under ~/.config; the window manager and the apps are told to reload.
 */
#include "gui.h"

#define NAV_W 232

enum { P_SYSTEM, P_PERSONAL, P_DISPLAY, P_TIME, P_APPS, P_ABOUT, NPAGES };

static const struct { const char *label; int icon; } Pages[NPAGES] = {
    { "System", ICON_DISPLAY }, { "Personalization", ICON_BRUSH }, { "Display", ICON_DISPLAY },
    { "Time & language", ICON_G_CLOCK }, { "Apps", ICON_G_APPS }, { "About", ICON_INFO },
};

typedef struct HOT { int x, y, w, h, id; } HOT;

static GUI_WINDOW *Win;
static int Page = P_PERSONAL;
static HOT Hots[160];
static int NHots, HoverId = -1;
static int Scroll;
static uint32_t PrevButtons;
static ABI_SYSINFO Info;
static ABI_PCI Pci[16];
static int NPci;

static const struct { int w, h; } Modes[] = { { 1024, 768 }, { 1280, 720 }, { 1280, 800 }, { 1366, 768 }, { 1600, 900 }, { 1920, 1080 } };
#define NMODES ((int)(sizeof(Modes) / sizeof(Modes[0])))
static const char *const WallNames[4] = { "Bloom", "Gradient", "Waves", "Solid" };
static const char *const SchemeNames[4] = { "FlacOS", "Campbell", "One Dark", "Solarized" };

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

static int AppInt(const char *file, const char *key, int def)
{
    CFG c;
    char path[64];
    RtlFormat(path, sizeof(path), "%s/%s.ini", theme_config_dir(), file);
    cfg_load(&c, path);
    return cfg_geti(&c, key, def);
}

static void SetApp(const char *file, const char *key, int v)
{
    CFG c;
    char path[64];
    RtlFormat(path, sizeof(path), "%s/%s.ini", theme_config_dir(), file);
    cfg_load(&c, path);
    cfg_seti(&c, key, v);
    cfg_save(&c, path);
}

static void Changed(void)
{
    theme_apply();
    theme_save();
    gui_notify_reload();
}

/* ---- row helpers ------------------------------------------------------------------------------------------ */

static int RowY;                                   /* running y of the next row */

static void Header(const char *title)
{
    CANVAS *c = &Win->cv;
    gfx_text_f(c, gfx_font(FONT_UI_H), NAV_W + 28, 20 - Scroll, title, Th.text, 255);
    RowY = 70 - Scroll;
}

static void Label(const char *t)
{
    gfx_text_f(&Win->cv, gfx_font(FONT_UI_B), NAV_W + 32, RowY + 6, t, Th.text, 255);
    RowY += 34;
}

static int CardX(void) { return NAV_W + 24; }
static int CardW(void) { return Win->w - NAV_W - 48; }

/* a card row: title, description, and a toggle at the right */
static void ToggleRow(const char *title, const char *desc, bool on, int id)
{
    CANVAS *c = &Win->cv;
    FONT *f = gfx_font(FONT_UI), *fs = gfx_font(FONT_UI_S);
    int h = 60, x = CardX(), w = CardW();
    ui_card(c, x, RowY, w, h);
    gfx_text_f(c, f, x + 20, RowY + 11, title, Th.text, 255);
    gfx_text_f(c, fs, x + 20, RowY + 33, desc, Th.text2, 255);
    ui_toggle(c, x + w - 62, RowY + 20, on, HoverId == id ? UI_HOVER : UI_NORMAL);
    Reg(id, x, RowY, w, h);
    RowY += h + 8;
}

/* a card row with a row of radio options */
static void ChoiceRow(const char *title, const char *const *opts, int n, int cur, int base_id)
{
    CANVAS *c = &Win->cv;
    FONT *f = gfx_font(FONT_UI), *fs = gfx_font(FONT_UI_S);
    int x = CardX(), w = CardW();
    ui_card(c, x, RowY, w, 84);
    gfx_text_f(c, f, x + 20, RowY + 10, title, Th.text, 255);
    int ox = x + 20;
    for (int i = 0; i < n; i++) {
        int tw = gfx_text_wf(fs, opts[i]) + 34;
        ui_radio(c, ox, RowY + 44, i == cur);
        gfx_text_f(c, fs, ox + 26, RowY + 46, opts[i], Th.text, 255);
        Reg(base_id + i, ox - 4, RowY + 38, tw, 30);
        ox += tw + 14;
    }
    RowY += 92;
}

/* ---- pages ------------------------------------------------------------------------------------------------------ */

static void PageSystem(void)
{
    CANVAS *c = &Win->cv;
    FONT *f = gfx_font(FONT_UI), *fs = gfx_font(FONT_UI_S), *fb = gfx_font(FONT_UI_B);
    Header("System");
    ABI_STATS st;
    u_stats(&st);
    int x = CardX(), w = CardW();
    ui_card(c, x, RowY, w, 96);
    gfx_circle(c, x + 44, RowY + 48, 24, Th.accent, 255);
    ui_icon(c, ICON_PERSON, x + 44, RowY + 48, 26, 0xFFFFFF);
    gfx_text_f(c, gfx_font(FONT_UI_H), x + 84, RowY + 16, "admin@static", Th.text, 255);
    gfx_text_f(c, fs, x + 84, RowY + 52, "FlacOS 0.1.0 (x86-64)  -  static kernel, C + Rust", Th.text2, 255);
    RowY += 108;

    ui_card(c, x, RowY, w, 150);
    gfx_text_f(c, fb, x + 20, RowY + 12, "Memory", Th.text, 255);
    uint64_t used = st.total_kb - st.free_kb;
    int pct = st.total_kb ? (int)(used * 100 / st.total_kb) : 0;
    gfx_round_fill(c, x + 20, RowY + 40, w - 40, 10, 5, Th.surface2, 255);
    gfx_round_fill(c, x + 20, RowY + 40, (w - 40) * pct / 100 + 1, 10, 5, Th.accent, 255);
    char t[96];
    RtlFormat(t, sizeof(t), "%llu MiB used of %llu MiB   (%d%%)", (unsigned long long)(used >> 10), (unsigned long long)(st.total_kb >> 10), pct);
    gfx_text_f(c, fs, x + 20, RowY + 58, t, Th.text2, 255);
    RtlFormat(t, sizeof(t), "Processes %u   Threads %u   Kernel pool %llu KiB", st.nproc, st.nthreads, (unsigned long long)st.pool_used_kb);
    gfx_text_f(c, fs, x + 20, RowY + 82, t, Th.text2, 255);
    uint64_t s = st.uptime_ms / 1000;
    RtlFormat(t, sizeof(t), "Uptime %llu:%02llu:%02llu", (unsigned long long)(s / 3600), (unsigned long long)(s / 60 % 60), (unsigned long long)(s % 60));
    gfx_text_f(c, fs, x + 20, RowY + 106, t, Th.text2, 255);
    RowY += 162;
    (void)f;
}

static void PagePersonal(void)
{
    CANVAS *c = &Win->cv;
    FONT *f = gfx_font(FONT_UI), *fs = gfx_font(FONT_UI_S);
    Header("Personalization");

    /* live preview */
    int x = CardX(), w = CardW();
    int ph = 150;
    gfx_round_fill(c, x, RowY, w, ph, 8, gfx_mix(Th.dark ? 0x0A1412 : 0xE4EEEA, Th.accent, 90), 255);
    gfx_circle(c, x + w / 4, RowY + ph / 2 + 30, 46, Th.accent, 90);
    gfx_round_fill(c, x + w / 2 - 110, RowY + 24, 220, 90, 8, Th.bg, 255);
    gfx_round_outline(c, x + w / 2 - 110, RowY + 24, 220, 90, 8, Th.border, 255);
    gfx_fill(c, x + w / 2 - 109, RowY + 25, 218, 14, Th.bg);
    gfx_text_f(c, fs, x + w / 2 - 100, RowY + 25, "Preview", Th.text2, 255);
    gfx_round_fill(c, x + w / 2 - 94, RowY + 50, 96, 12, 3, Th.accent, 255);
    gfx_round_fill(c, x + w / 2 - 94, RowY + 70, 140, 8, 3, Th.border, 255);
    gfx_round_fill(c, x + w / 2 - 94, RowY + 86, 110, 8, 3, Th.border, 255);
    gfx_round_fill(c, x + w / 2 - 70, RowY + ph - 22, 140, 16, 8, Th.taskbar, 230);
    for (int i = 0; i < 5; i++) gfx_round_fill(c, x + w / 2 - 54 + i * 24, RowY + ph - 18, 14, 8, 2, i == 0 ? Th.accent : Th.text3, 255);
    RowY += ph + 14;

    ToggleRow("Dark mode", "Switch between the dark and the light Fluent theme", Th.dark, 200);

    ui_card(c, x, RowY, w, 112);
    gfx_text_f(c, f, x + 20, RowY + 10, "Accent colour", Th.text, 255);
    gfx_text_f(c, fs, x + 20, RowY + 31, AccentNames[Th.accent_idx], Th.text2, 255);
    for (int i = 0; i < ACCENT_COUNT; i++) {
        int sx = x + 20 + i * 54, sy = RowY + 56;
        if (i == Th.accent_idx) gfx_circle(c, sx + 22, sy + 22, 25, Th.text, 255);
        gfx_circle(c, sx + 22, sy + 22, i == Th.accent_idx ? 22 : 20, AccentPresets[i], 255);
        if (i == Th.accent_idx) ui_icon(c, ICON_CHECK, sx + 22, sy + 22, 20, 0xFFFFFF);
        else if (HoverId == 210 + i) gfx_circle(c, sx + 22, sy + 22, 22, 0xFFFFFF, 40);
        Reg(210 + i, sx - 2, sy - 2, 48, 48);
    }
    RowY += 120;

    ui_card(c, x, RowY, w, 150);
    gfx_text_f(c, f, x + 20, RowY + 10, "Wallpaper", Th.text, 255);
    for (int i = 0; i < 4; i++) {
        int tx = x + 20 + i * ((w - 40) / 4), tw = (w - 40) / 4 - 12;
        uint32_t base = Th.dark ? 0x0A1412 : 0xE4EEEA;
        uint32_t col = i == 3 ? gfx_mix(Th.bg, Th.accent, 20) : gfx_mix(base, Th.accent, i == 0 ? 130 : i == 1 ? 170 : 110);
        gfx_round_fill(c, tx, RowY + 40, tw, 70, 6, col, 255);
        if (i == 0) gfx_circle(c, tx + tw / 3, RowY + 100, 34, Th.accent, 160);
        if (i == 2) for (int k = 0; k < 4; k++) gfx_line(c, tx, RowY + 52 + k * 14, tx + tw, RowY + 80 + k * 6, Th.accent, 160);
        if (i == Th.wallpaper) gfx_round_outline(c, tx - 2, RowY + 38, tw + 4, 74, 8, Th.accent, 255);
        else if (HoverId == 220 + i) gfx_round_outline(c, tx, RowY + 40, tw, 70, 6, Th.text3, 255);
        gfx_text_c(c, fs, tx + tw / 2, RowY + 118, WallNames[i], Th.text);
        Reg(220 + i, tx, RowY + 40, tw, 90);
    }
    RowY += 160;

    ToggleRow("Taskbar alignment: center", "Off places the taskbar icons on the left", Th.align_center, 230);
    ToggleRow("Animation effects", "Windows and menus fade and scale when they open and close", Th.animations, 231);
    ToggleRow("Desktop icons", "Show the application icons on the desktop", Th.desktop_icons, 232);
    ToggleRow("Large mouse pointer", "Draw the pointer 50% bigger", Th.big_cursor, 233);
}

static void PageDisplay(void)
{
    CANVAS *c = &Win->cv;
    FONT *f = gfx_font(FONT_UI), *fs = gfx_font(FONT_UI_S);
    Header("Display");
    int x = CardX(), w = CardW();
    ui_card(c, x, RowY, w, 72);
    ui_icon(c, ICON_DISPLAY, x + 36, RowY + 36, 30, Th.text);
    char t[96];
    RtlFormat(t, sizeof(t), "Current resolution: %d x %d", (int)Info.fb_w, (int)Info.fb_h);
    gfx_text_f(c, f, x + 72, RowY + 14, t, Th.text, 255);
    gfx_text_f(c, fs, x + 72, RowY + 40, Info.bga ? "Bochs VGA: the resolution can be changed at run time" : "This display adapter cannot change the resolution", Th.text2, 255);
    RowY += 84;

    Label("Display resolution");
    for (int i = 0; i < NMODES; i++) {
        bool ok = Info.bga && Modes[i].w <= Info.max_w && Modes[i].h <= Info.max_h;
        bool cur = Info.fb_w == (uint32_t)Modes[i].w && Info.fb_h == (uint32_t)Modes[i].h;
        ui_card(c, x, RowY, w, 44);
        ui_radio(c, x + 20, RowY + 13, cur);
        RtlFormat(t, sizeof(t), "%d x %d", Modes[i].w, Modes[i].h);
        gfx_text_f(c, f, x + 52, RowY + 12, t, ok ? Th.text : Th.text3, 255);
        if (!ok) gfx_text_f(c, fs, x + w - 120, RowY + 14, "not available", Th.text3, 255);
        if (ok) Reg(240 + i, x, RowY, w, 44);
        RowY += 50;
    }
}

static void PageTime(void)
{
    Header("Time & language");
    ToggleRow("24-hour clock", "Show the time as 13:05 instead of 1:05 PM", Th.clock24, 250);
    ToggleRow("Show seconds in the taskbar clock", "The clock redraws every second", Th.show_seconds, 251);
    static const char *const langs[2] = { "English (US)", "Russian" };
    ChoiceRow("Keyboard layout", langs, 2, Th.layout_ru ? 1 : 0, 252);
    gfx_text_f(&Win->cv, gfx_font(FONT_UI_S), CardX() + 4, RowY + 2, "Ctrl+Space switches the layout at any time.", Th.text3, 255);
}

static void PageApps(void)
{
    Header("Apps");
    Label("Terminal");
    ChoiceRow("Colour scheme", SchemeNames, 4, AppInt("terminal", "scheme", 0), 300);
    static const char *const cur[3] = { "Block", "Bar", "Underline" };
    ChoiceRow("Cursor shape", cur, 3, AppInt("terminal", "cursor", 0), 310);
    Label("Notepad");
    ToggleRow("Line numbers", "Show a gutter with line numbers", AppInt("notepad", "line_numbers", 1), 320);
    ToggleRow("Highlight current line", "Tint the line that holds the caret", AppInt("notepad", "highlight", 1), 322);
    ToggleRow("Status bar", "Show line, column and file information", AppInt("notepad", "status", 1), 323);
    static const char *const tabs[3] = { "2 spaces", "4 spaces", "8 spaces" };
    int tw = AppInt("notepad", "tab_width", 4);
    ChoiceRow("Tab width", tabs, 3, tw == 2 ? 0 : tw == 8 ? 2 : 1, 324);
    Label("Files");
    ToggleRow("Show hidden files", "Include names that start with a dot", AppInt("files", "show_hidden", 0), 330);
    static const char *const views[2] = { "Details", "Tiles" };
    ChoiceRow("Default view", views, 2, AppInt("files", "view", 0), 331);
    Label("Clock and monitor");
    static const char *const modes[2] = { "Analog", "Digital" };
    ChoiceRow("Clock style", modes, 2, AppInt("clock", "mode", 0), 340);
    static const char *const rates[3] = { "0.5 s", "1 s", "2 s" };
    int rf = AppInt("monitor", "refresh_ms", 1000);
    ChoiceRow("System monitor refresh", rates, 3, rf <= 500 ? 0 : rf >= 2000 ? 2 : 1, 350);
}

static void PageAbout(void)
{
    CANVAS *c = &Win->cv;
    FONT *f = gfx_font(FONT_UI), *fs = gfx_font(FONT_UI_S), *fb = gfx_font(FONT_UI_B);
    Header("About");
    int x = CardX(), w = CardW();
    ABI_STATS st;
    u_stats(&st);
    struct { const char *k; char v[96]; } rows[8];
    int n = 0;
    rows[n].k = "Device name"; strlcpy(rows[n].v, "static", sizeof(rows[n].v)); n++;
    rows[n].k = "Processor"; strlcpy(rows[n].v, Info.cpu, sizeof(rows[n].v)); n++;
    rows[n].k = "Installed RAM"; RtlFormat(rows[n].v, sizeof(rows[n].v), "%llu MiB", (unsigned long long)(st.total_kb >> 10)); n++;
    rows[n].k = "System type"; strlcpy(rows[n].v, "64-bit, x86-64", sizeof(rows[n].v)); n++;
    rows[n].k = "Firmware"; RtlFormat(rows[n].v, sizeof(rows[n].v), "%s via %s", Info.firmware, Info.loader); n++;
    rows[n].k = "Storage"; RtlFormat(rows[n].v, sizeof(rows[n].v), "%u disk(s), %llu MiB", Info.disks, (unsigned long long)(Info.disk_bytes >> 20)); n++;
    rows[n].k = "Display"; RtlFormat(rows[n].v, sizeof(rows[n].v), "%u x %u", Info.fb_w, Info.fb_h); n++;
    rows[n].k = "Drivers"; RtlFormat(rows[n].v, sizeof(rows[n].v), "ATA PIO, FAT32 (Rust), PS/2%s%s%s", Info.vmmouse ? ", VMMouse" : "", Info.bga ? ", Bochs VGA" : "", ", PCI"); n++;
    ui_card(c, x, RowY, w, n * 34 + 20);
    for (int i = 0; i < n; i++) {
        gfx_text_f(c, fs, x + 20, RowY + 14 + i * 34, rows[i].k, Th.text2, 255);
        char fit[100];
        gfx_text_fit(f, rows[i].v, w - 200, fit, sizeof(fit));
        gfx_text_f(c, f, x + 180, RowY + 11 + i * 34, fit, Th.text, 255);
    }
    RowY += n * 34 + 32;

    Label("PCI devices");
    ui_card(c, x, RowY, w, (NPci ? NPci : 1) * 30 + 16);
    for (int i = 0; i < NPci; i++) {
        char line[96];
        RtlFormat(line, sizeof(line), "%02x:%02x.%x  %04x:%04x", Pci[i].bus, Pci[i].dev, Pci[i].fn, Pci[i].vendor, Pci[i].device);
        gfx_text_f(c, fs, x + 20, RowY + 10 + i * 30 + 3, line, Th.text3, 255);
        gfx_text_f(c, f, x + 230, RowY + 10 + i * 30, Pci[i].name, Th.text, 255);
    }
    RowY += (NPci ? NPci : 1) * 30 + 28;
    gfx_text_f(c, fb, x + 4, RowY, "FlacOS 0.1.0", Th.text, 255);
    RowY += 28;
}

static void Draw(void)
{
    CANVAS *c = &Win->cv;
    FONT *f = gfx_font(FONT_UI);
    NHots = 0;
    gfx_fill(c, 0, 0, Win->w, Win->h, Th.bg);

    /* page content first (scrolls), then the navigation over it */
    switch (Page) {
    case P_SYSTEM: PageSystem(); break;
    case P_PERSONAL: PagePersonal(); break;
    case P_DISPLAY: PageDisplay(); break;
    case P_TIME: PageTime(); break;
    case P_APPS: PageApps(); break;
    default: PageAbout(); break;
    }
    int content_h = RowY + Scroll + 20;
    int maxscroll = content_h - Win->h;
    if (maxscroll < 0) maxscroll = 0;
    if (Scroll > maxscroll) { Scroll = maxscroll; }
    ui_scrollbar(c, Win->w - 8, 8, Win->h - 16, Scroll, Win->h, content_h);

    gfx_fill(c, 0, 0, NAV_W, Win->h, Th.bg);
    gfx_round_fill(c, 12, 14, NAV_W - 24, 40, 20, Th.surface, 255);
    gfx_round_outline(c, 12, 14, NAV_W - 24, 40, 20, Th.border, 255);
    ui_icon(c, ICON_SEARCH, 36, 34, 16, Th.text2);
    gfx_text_f(c, f, 54, 34 - font_height(f) / 2, "Find a setting", Th.text3, 255);
    for (int i = 0; i < NPAGES; i++) {
        ui_nav_item(c, 12, 70 + i * 44, NAV_W - 24, 40, Pages[i].icon, Pages[i].label, i == Page, HoverId == 100 + i);
        Reg(100 + i, 12, 70 + i * 44, NAV_W - 24, 40);
    }
    gui_present_all(Win);
}

static void Act(int id)
{
    if (id >= 100 && id < 100 + NPAGES) { Page = id - 100; Scroll = 0; return; }
    if (id == 200) { Th.dark = !Th.dark; Changed(); }
    else if (id >= 210 && id < 210 + ACCENT_COUNT) { Th.accent_idx = id - 210; Changed(); }
    else if (id >= 220 && id < 224) { Th.wallpaper = id - 220; Changed(); }
    else if (id == 230) { Th.align_center = !Th.align_center; Changed(); }
    else if (id == 231) { Th.animations = !Th.animations; Changed(); }
    else if (id == 232) { Th.desktop_icons = !Th.desktop_icons; Changed(); }
    else if (id == 233) { Th.big_cursor = !Th.big_cursor; Changed(); }
    else if (id >= 240 && id < 240 + NMODES) {
        if (u_set_mode(Modes[id - 240].w, Modes[id - 240].h) == 0) {
            Th.res_w = Modes[id - 240].w; Th.res_h = Modes[id - 240].h;
            Changed();
            u_sleep(300);
            ABI_FB fb;
            u_fb_info(&fb);
            Info.fb_w = fb.width; Info.fb_h = fb.height;
        }
    }
    else if (id == 250) { Th.clock24 = !Th.clock24; Changed(); }
    else if (id == 251) { Th.show_seconds = !Th.show_seconds; Changed(); }
    else if (id == 252 || id == 253) { Th.layout_ru = id == 253; Changed(); }
    else if (id >= 300 && id < 304) { SetApp("terminal", "scheme", id - 300); gui_notify_reload(); }
    else if (id >= 310 && id < 313) { SetApp("terminal", "cursor", id - 310); gui_notify_reload(); }
    else if (id == 320) { SetApp("notepad", "line_numbers", !AppInt("notepad", "line_numbers", 1)); gui_notify_reload(); }
    else if (id == 322) { SetApp("notepad", "highlight", !AppInt("notepad", "highlight", 1)); gui_notify_reload(); }
    else if (id == 323) { SetApp("notepad", "status", !AppInt("notepad", "status", 1)); gui_notify_reload(); }
    else if (id >= 324 && id < 327) { SetApp("notepad", "tab_width", (int[]){ 2, 4, 8 }[id - 324]); gui_notify_reload(); }
    else if (id == 330) { SetApp("files", "show_hidden", !AppInt("files", "show_hidden", 0)); gui_notify_reload(); }
    else if (id == 331 || id == 332) { SetApp("files", "view", id - 331); gui_notify_reload(); }
    else if (id == 340 || id == 341) { SetApp("clock", "mode", id - 340); gui_notify_reload(); }
    else if (id >= 350 && id < 353) { SetApp("monitor", "refresh_ms", (int[]){ 500, 1000, 2000 }[id - 350]); gui_notify_reload(); }
}

int main(const char *args)
{
    (void)args;
    sys1(SYS_SYSINFO, U(&Info));
    for (NPci = 0; NPci < 16 && u_pci(NPci, &Pci[NPci]) == 0; NPci++) { }
    Win = gui_create(940, 640, "Settings");
    if (!Win) return 1;
    gui_set_icon(Win, ICON_GEAR);
    gui_set_min_size(Win, 640, 420);
    Draw();

    for (;;) {
        GUI_EVENT ev;
        if (!gui_next(Win, &ev, Page == P_SYSTEM ? 1000 : 0xFFFFFFFF)) { Draw(); continue; }
        if (ev.type == EV_CLOSE) break;
        if (ev.type == EV_MOUSE) {
            int h = HitAt(ev.x, ev.y);
            if (ev.wheel) Scroll -= ev.wheel * 40;
            if (Scroll < 0) Scroll = 0;
            HoverId = h;
            if ((ev.buttons & 1) && !(PrevButtons & 1) && h >= 0) Act(h);
            PrevButtons = ev.buttons;
        } else if (ev.type == EV_KEY) {
            if (ev.code == ABI_KEY_DOWN) Scroll += 40;
            else if (ev.code == ABI_KEY_UP) Scroll -= 40;
            else if (ev.code == ABI_KEY_PGDN) Scroll += 300;
            else if (ev.code == ABI_KEY_PGUP) Scroll -= 300;
            if (Scroll < 0) Scroll = 0;
        }
        Draw();
    }
    gui_destroy(Win);
    return 0;
}
