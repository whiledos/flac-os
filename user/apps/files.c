/* files - a small, plain file browser: a translucent sidebar of favourites, Up and New folder, one list.
 * Enter or double click opens a folder, Backspace goes up, N makes a folder, Delete removes the selection. */
#include "gui.h"

#define SIDE_W  176
#define ROW_H   24
#define FOOT_H  30
#define LIST_Y  74
#define MAXENT  512

typedef struct ENT { char name[96]; uint64_t size; bool dir; } ENT;

static GUI_WINDOW *Win;
static char Path[256] = "/home/admin", HomePath[96] = "/home/admin";
static ENT *Ents;
static int NEnts, Sel = -1, Top;
static int Hover = -1;                 /* 0..2 favourites, 10 Up, 11 New folder, 100+i rows */
static uint32_t Prev;
static uint64_t LastClick;
static int LastRow = -1;

static const struct { const char *label, *path; } Favs[3] = { { "Home", HomePath }, { "Root", "/" }, { "System", "/usr" } };

static void Join(char *out, size_t cap, const char *dir, const char *name)
{
    if (!strcmp(dir, "/")) RtlFormat(out, cap, "/%s", name);
    else RtlFormat(out, cap, "%s/%s", dir, name);
}

static int Cmp(const ENT *a, const ENT *b)
{
    if (a->dir != b->dir) return a->dir ? -1 : 1;
    return stricmp(a->name, b->name);
}

static void Load(void)
{
    NEnts = 0; Sel = -1; Top = 0;
    ABI_DIRENT d;
    for (int i = 0; NEnts < MAXENT && u_readdir(Path, i, &d) == 0; i++) {
        if (d.name[0] == '.') continue;
        ENT *e = &Ents[NEnts++];
        strlcpy(e->name, d.name, sizeof(e->name));
        e->size = d.size;
        e->dir = (d.attr & ABI_ATTR_DIR) != 0;
    }
    for (int i = 1; i < NEnts; i++) {                       /* insertion sort: folders first, then by name */
        ENT t = Ents[i];
        int j = i - 1;
        while (j >= 0 && Cmp(&Ents[j], &t) > 0) { Ents[j + 1] = Ents[j]; j--; }
        Ents[j + 1] = t;
    }
}

static void GoUp(void)
{
    if (!strcmp(Path, "/")) return;
    char *s = strrchr(Path, '/');
    if (s == Path) Path[1] = 0; else if (s) *s = 0;
    Load();
}

static void Open(int i)
{
    if (i < 0 || i >= NEnts || !Ents[i].dir) return;
    char p[256];
    Join(p, sizeof(p), Path, Ents[i].name);
    strlcpy(Path, p, sizeof(Path));
    Load();
}

static void NewFolder(void)
{
    char name[40], p[256];
    for (int n = 0; n < 99; n++) {
        if (n) RtlFormat(name, sizeof(name), "untitled folder %d", n + 1); else strlcpy(name, "untitled folder", sizeof(name));
        Join(p, sizeof(p), Path, name);
        ABI_STAT st;
        if (u_stat(p, &st) < 0) { u_mkdir(p); break; }
    }
    Load();
}

static void Delete(void)
{
    if (Sel < 0 || Sel >= NEnts) return;
    char p[256];
    Join(p, sizeof(p), Path, Ents[Sel].name);
    u_unlink(p);
    Load();
}

static int Rows(void) { int r = (Win->h - LIST_Y - FOOT_H) / ROW_H; return r < 1 ? 1 : r; }

static void SizeText(uint64_t n, char *out, size_t cap)
{
    if (n < 1024) RtlFormat(out, cap, "%llu B", (unsigned long long)n);
    else if (n < 1024 * 1024) RtlFormat(out, cap, "%llu KB", (unsigned long long)(n >> 10));
    else RtlFormat(out, cap, "%llu MB", (unsigned long long)(n >> 20));
}

static void Draw(void)
{
    CANVAS *c = &Win->cv;
    FONT *f = gfx_font(FONT_UI), *fs = gfx_font(FONT_UI_S);
    gfx_fill(c, 0, 0, Win->w, Win->h, Th.surface);

    /* the sidebar is see-through: the window manager lets the blurred wallpaper show through it */
    gfx_fill_t(c, 0, 0, SIDE_W, Win->h, Th.dark ? 0x2A2A2E : 0xB6B6BB, Th.dark ? 70 : 85);
    gfx_text_f(c, f, 20, 12, "Favorites", Th.text3, 255);
    for (int i = 0; i < 3; i++) {
        bool cur = !strcmp(Path, Favs[i].path);
        int y = 40 + i * 36;
        if (cur) gfx_round_fill(c, 10, y, SIDE_W - 20, 32, 8, Th.accent, 255);
        else if (Hover == i) gfx_round_fill(c, 10, y, SIDE_W - 20, 32, 8, Th.hover, 150);
        gfx_text_f(c, f, 28, y + (32 - font_height(f)) / 2, Favs[i].label, cur ? Th.on_accent : Th.text, 255);
    }

    /* toolbar and path */
    int bx = SIDE_W + 14;
    gfx_round_fill(c, bx, 8, 60, 32, 7, Hover == 10 ? Th.press : Th.hover, 255);
    gfx_text_c(c, f, bx + 30, 8 + (32 - font_height(f)) / 2, "Up", Th.text);
    gfx_round_fill(c, bx + 70, 8, 112, 32, 7, Hover == 11 ? Th.press : Th.hover, 255);
    gfx_text_c(c, f, bx + 70 + 56, 8 + (32 - font_height(f)) / 2, "New folder", Th.text);
    char fit[256];
    gfx_text_fit(f, Path, Win->w - SIDE_W - 40, fit, sizeof(fit));
    gfx_text_f(c, f, bx, 48, fit, Th.accent, 255);

    /* the list */
    int rows = Rows();
    int lx = SIDE_W + 8, lw = Win->w - lx - 8;
    for (int r = 0; r < rows && Top + r < NEnts; r++) {
        ENT *e = &Ents[Top + r];
        int y = LIST_Y + r * ROW_H;
        bool sel = Top + r == Sel;
        if (sel) gfx_fill(c, lx, y, lw, ROW_H, Th.accent);
        else if (Hover == 100 + r) gfx_fill(c, lx, y, lw, ROW_H, Th.hover);
        ui_icon(c, e->dir ? ICON_G_FOLDER : ICON_G_FILE, lx + 16, y + ROW_H / 2, 16, sel ? Th.on_accent : (e->dir ? Th.accent : Th.text2));
        char nm[100];
        gfx_text_fit(f, e->name, lw - 220, nm, sizeof(nm));
        gfx_text_f(c, f, lx + 34, y + (ROW_H - font_height(f)) / 2, nm, sel ? Th.on_accent : Th.text, 255);
        char info[24];
        if (e->dir) strlcpy(info, "directory", sizeof(info)); else SizeText(e->size, info, sizeof(info));
        gfx_text_f(c, f, lx + lw - 20 - gfx_text_wf(f, info), y + (ROW_H - font_height(f)) / 2, info, sel ? Th.on_accent : Th.text3, 255);
    }
    if (!NEnts) gfx_text_f(c, f, lx + 16, LIST_Y + 6, "This folder is empty", Th.text3, 255);

    gfx_text_f(c, fs, lx + 8, Win->h - FOOT_H + 8, "Enter opens / Backspace up / N new", Th.text2, 255);
    gui_present_all(Win);
}

static int HitTest(int x, int y)
{
    for (int i = 0; i < 3; i++) if (x < SIDE_W && y >= 40 + i * 36 && y < 72 + i * 36) return i;
    int bx = SIDE_W + 14;
    if (y >= 8 && y < 40 && x >= bx && x < bx + 60) return 10;
    if (y >= 8 && y < 40 && x >= bx + 70 && x < bx + 182) return 11;
    if (x >= SIDE_W && y >= LIST_Y) {
        int r = (y - LIST_Y) / ROW_H;
        if (r < Rows() && Top + r < NEnts) return 100 + r;
    }
    return -1;
}

int main(const char *args)
{
    Ents = malloc(sizeof(ENT) * MAXENT);
    Win = gui_create(780, 480, "Files");
    if (!Ents || !Win) return 1;
    gui_set_icon(Win, ICON_FOLDER);
    gui_set_translucent(Win);
    gui_set_min_size(Win, 420, 260);
    strlcpy(HomePath, theme_home(), sizeof(HomePath));
    strlcpy(Path, HomePath, sizeof(Path));
    if (args && args[0] == '/') strlcpy(Path, args, sizeof(Path));
    Load();
    Draw();

    for (;;) {
        GUI_EVENT ev;
        if (!gui_next(Win, &ev, 0xFFFFFFFF)) continue;
        if (ev.type == EV_CLOSE) break;
        if (ev.type == EV_MOUSE) {
            Hover = HitTest(ev.x, ev.y);
            if (ev.wheel) { Top -= ev.wheel; if (Top > NEnts - Rows()) Top = NEnts - Rows(); if (Top < 0) Top = 0; }
            if ((ev.buttons & 1) && !(Prev & 1) && Hover >= 0) {
                if (Hover < 3) { strlcpy(Path, Favs[Hover].path, sizeof(Path)); Load(); }
                else if (Hover == 10) GoUp();
                else if (Hover == 11) NewFolder();
                else {
                    int row = Top + Hover - 100;
                    uint64_t now = u_ticks();
                    if (row == LastRow && now - LastClick < 450) { Open(row); LastRow = -1; }
                    else { Sel = row; LastRow = row; LastClick = now; }
                }
            }
            Prev = ev.buttons;
        } else if (ev.type == EV_KEY) {
            if (ev.code == ABI_KEY_DOWN && Sel + 1 < NEnts) Sel++;
            else if (ev.code == ABI_KEY_UP && Sel > 0) Sel--;
            else if (ev.code == '\n') Open(Sel);
            else if (ev.code == '\b') GoUp();
            else if (ev.code == 'n' || ev.code == 'N') NewFolder();
            else if (ev.code == ABI_KEY_DELETE) Delete();
            if (Sel >= 0 && Sel < Top) Top = Sel;
            if (Sel >= Top + Rows()) Top = Sel - Rows() + 1;
        }
        Draw();
    }
    gui_destroy(Win);
    return 0;
}
