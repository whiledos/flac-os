/* clock - analog or digital clock (mode in ~/.config/clock.ini; 12/24 h and seconds follow the desktop settings). */
#include "gui.h"

static int imin_(int a, int b) { return a < b ? a : b; }

static GUI_WINDOW *Win;
static int Mode;                       /* 0 analog, 1 digital */

static int Sin60(int i)
{
    static const int q[16] = { 0, 105, 208, 309, 407, 500, 588, 669, 743, 809, 866, 914, 951, 978, 995, 1000 };
    i = ((i % 60) + 60) % 60;
    int quad = i / 15, k = i % 15;
    switch (quad) {
    case 0: return q[k];
    case 1: return q[15 - k];
    case 2: return -q[k];
    default: return -q[15 - k];
    }
}

static int Cos60(int i) { return Sin60(i + 15); }

static void Hand(CANVAS *c, int cx, int cy, int pos60, int len, uint32_t col, int thick)
{
    int x = cx + Sin60(pos60) * len / 1000, y = cy - Cos60(pos60) * len / 1000;
    for (int d = -thick / 2; d <= thick / 2; d++) {
        gfx_line(c, cx + d, cy, x + d, y, col, 255);
        gfx_line(c, cx, cy + d, x, y + d, col, 255);
    }
}

static void LoadConfig(void)
{
    CFG c;
    cfg_load(&c, CONFIG_DIR "/clock.ini");
    Mode = cfg_geti(&c, "mode", 0);
}

static void Draw(void)
{
    static const char *const days[] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
    static const char *const months[] = { "January", "February", "March", "April", "May", "June", "July", "August",
                                          "September", "October", "November", "December" };
    CANVAS *c = &Win->cv;
    int W = Win->w, H = Win->h;
    FONT *f = gfx_font(FONT_UI), *fb = gfx_font(FONT_UI_B), *fxl = gfx_font(FONT_UI_XL), *fs = gfx_font(FONT_UI_S);
    ABI_TIME t;
    u_time(&t);
    gfx_fill(c, 0, 0, W, H, Th.bg);

    char s[64];
    int hh = t.hour;
    const char *ap = "";
    if (!Th.clock24) { ap = hh >= 12 ? " PM" : " AM"; hh %= 12; if (!hh) hh = 12; }

    int text_h = 76;
    if (Mode == 0) {
        int r = (imin_(W, H - text_h) - 40) / 2;
        if (r < 40) r = 40;
        int cx = W / 2, cy = (H - text_h) / 2 + 8;
        gfx_circle(c, cx, cy, r + 4, Th.border, 255);
        gfx_circle(c, cx, cy, r + 2, Th.surface, 255);
        for (int i = 0; i < 60; i++) {
            bool major = i % 5 == 0;
            int len = major ? r / 8 : r / 20;
            int x0 = cx + Sin60(i) * (r - 4) / 1000, y0 = cy - Cos60(i) * (r - 4) / 1000;
            int x1 = cx + Sin60(i) * (r - 4 - len) / 1000, y1 = cy - Cos60(i) * (r - 4 - len) / 1000;
            gfx_line(c, x0, y0, x1, y1, major ? Th.text : Th.text3, 255);
        }
        Hand(c, cx, cy, (t.hour % 12) * 5 + t.minute / 12, r * 5 / 10, Th.text, 3);
        Hand(c, cx, cy, t.minute, r * 75 / 100, Th.text, 2);
        if (Th.show_seconds) Hand(c, cx, cy, t.second, r * 85 / 100, Th.accent, 1);
        gfx_circle(c, cx, cy, 5, Th.accent, 255);
    } else {
        RtlFormat(s, sizeof(s), Th.show_seconds ? "%d:%02d:%02d" : "%d:%02d", hh, t.minute, t.second);
        gfx_text_c(c, fxl, W / 2, (H - text_h) / 2 - 20, s, Th.text);
        if (*ap) gfx_text_c(c, fb, W / 2, (H - text_h) / 2 + 40, ap + 1, Th.accent);
    }
    RtlFormat(s, sizeof(s), "%s, %d %s %d", days[t.wday % 7], t.day, months[(t.month ? t.month : 1) - 1], t.year);
    gfx_text_c(c, f, W / 2, H - 52, s, Th.text);
    gfx_text_c(c, fs, W / 2, H - 28, "RTC (UTC)", Th.text3);
    gui_present_all(Win);
}

int main(const char *args)
{
    (void)args;
    LoadConfig();
    Win = gui_create(360, 440, "Clock");
    if (!Win) return 1;
    gui_set_icon(Win, ICON_CLOCK);
    gui_set_min_size(Win, 240, 300);
    Draw();
    for (;;) {
        GUI_EVENT ev;
        if (gui_next(Win, &ev, 1000)) {
            if (ev.type == EV_CLOSE) break;
            if (ev.type == EV_THEME) LoadConfig();
            static uint32_t prev;
            bool press = ev.type == EV_MOUSE && (ev.buttons & 1) && !(prev & 1);
            if (ev.type == EV_MOUSE) prev = ev.buttons;
            if (press) {
                Mode = !Mode;
                CFG c; cfg_load(&c, CONFIG_DIR "/clock.ini"); cfg_seti(&c, "mode", Mode); cfg_save(&c, CONFIG_DIR "/clock.ini");
            }
        }
        Draw();
    }
    gui_destroy(Win);
    return 0;
}
