/* monitor - memory history graph, processes and uptime. Refresh rate: ~/.config/monitor.ini. */
#include "gui.h"

#define HIST 120

static int imax_(int a, int b) { return a > b ? a : b; }

static GUI_WINDOW *Win;
static uint8_t MemHist[HIST];          /* percent used */
static int NHist, Refresh = 1000;

static void LoadConfig(void)
{
    CFG c;
    cfg_load(&c, CONFIG_DIR "/monitor.ini");
    Refresh = cfg_geti(&c, "refresh_ms", 1000);
    if (Refresh < 250) Refresh = 250;
}

static void Draw(void)
{
    CANVAS *c = &Win->cv;
    FONT *f = gfx_font(FONT_UI), *fb = gfx_font(FONT_UI_B), *fs = gfx_font(FONT_UI_S), *fh = gfx_font(FONT_UI_H);
    int W = Win->w, H = Win->h;
    gfx_fill(c, 0, 0, W, H, Th.bg);

    ABI_STATS st;
    u_stats(&st);
    uint64_t used = st.total_kb - st.free_kb;
    int pct = st.total_kb ? (int)(used * 100 / st.total_kb) : 0;
    if (NHist == HIST) { memmove(MemHist, MemHist + 1, HIST - 1); NHist--; }
    MemHist[NHist++] = (uint8_t)pct;

    int cw = (W - 36) / 2;
    gfx_glass(c, 12, 12, cw, 150, 14, Th.surface, 235);
    gfx_text_f(c, fb, 28, 22, "Memory", Th.text, 255);
    char t[64];
    RtlFormat(t, sizeof(t), "%d%%", pct);
    gfx_text_f(c, fh, 28, 44, t, Th.accent, 255);
    RtlFormat(t, sizeof(t), "%llu / %llu MiB", (unsigned long long)(used >> 10), (unsigned long long)(st.total_kb >> 10));
    gfx_text_f(c, fs, 28, 78, t, Th.text2, 255);
    int gx = 28, gy = 100, gw = cw - 32, gh = 50;
    gfx_round_fill(c, gx, gy, gw, gh, 4, Th.surface2, 255);
    for (int i = 1; i < NHist; i++) {
        int x0 = gx + (i - 1) * gw / HIST, x1 = gx + i * gw / HIST;
        int y1 = gy + gh - 2 - MemHist[i] * (gh - 4) / 100;
        gfx_fill_a(c, x1, y1, imax_(x1 - x0, 1), gy + gh - 2 - y1, Th.accent, 90);
        gfx_line(c, x0, gy + gh - 2 - MemHist[i - 1] * (gh - 4) / 100, x1, y1, Th.accent, 255);
    }

    gfx_glass(c, 24 + cw, 12, cw, 150, 14, Th.surface, 235);
    gfx_text_f(c, fb, 40 + cw, 22, "System", Th.text, 255);
    uint64_t s = st.uptime_ms / 1000;
    RtlFormat(t, sizeof(t), "%llu:%02llu:%02llu", (unsigned long long)(s / 3600), (unsigned long long)(s / 60 % 60), (unsigned long long)(s % 60));
    gfx_text_f(c, fh, 40 + cw, 44, t, Th.accent, 255);
    gfx_text_f(c, fs, 40 + cw, 78, "uptime", Th.text2, 255);
    RtlFormat(t, sizeof(t), "Processes: %u    Threads: %u", st.nproc, st.nthreads);
    gfx_text_f(c, f, 40 + cw, 104, t, Th.text, 255);
    RtlFormat(t, sizeof(t), "Kernel pool: %llu KiB", (unsigned long long)st.pool_used_kb);
    gfx_text_f(c, f, 40 + cw, 126, t, Th.text, 255);

    gfx_glass(c, 12, 174, W - 24, H - 186, 14, Th.surface, 235);
    gfx_text_f(c, fb, 28, 184, "Processes", Th.text, 255);
    gfx_text_f(c, fs, 28, 210, "PID", Th.text3, 255);
    gfx_text_f(c, fs, 90, 210, "Name", Th.text3, 255);
    gfx_text_f(c, fs, W - 140, 210, "Status", Th.text3, 255);
    gfx_hline(c, 13, 230, W - 26, Th.border);
    ABI_PROC p;
    int row = 0, maxrows = (H - 186 - 64) / 28;
    for (int i = 0; u_proclist(i, &p) == 1 && row < maxrows; i++, row++) {
        int y = 236 + row * 28;
        if (row % 2) gfx_fill_a(c, 14, y, W - 28, 28, Th.hover, 120);
        RtlFormat(t, sizeof(t), "%d", p.pid);
        gfx_text_f(c, f, 28, y + 5, t, Th.text, 255);
        gfx_text_f(c, f, 90, y + 5, p.name, Th.text, 255);
        gfx_circle(c, W - 140 + 4, y + 14, 4, p.alive ? 0x2BB673 : Th.text3, 255);
        gfx_text_f(c, fs, W - 128, y + 7, p.alive ? "Running" : "Exited", Th.text2, 255);
    }
    gui_present_all(Win);
}

int main(const char *args)
{
    (void)args;
    LoadConfig();
    Win = gui_create(620, 460, "System Monitor");
    if (!Win) return 1;
    gui_set_icon(Win, ICON_CHART);
    gui_set_min_size(Win, 420, 340);
    Draw();
    for (;;) {
        GUI_EVENT ev;
        if (gui_next(Win, &ev, (uint32_t)Refresh)) {
            if (ev.type == EV_CLOSE) break;
            if (ev.type == EV_THEME) LoadConfig();
        }
        Draw();
    }
    gui_destroy(Win);
    return 0;
}
