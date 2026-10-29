/* notepad - a small UTF-8 text editor. Options (line numbers, tab width, line highlight,
 * status bar) come from ~/.config/notepad.ini. Ctrl+S saves. */
#include "gui.h"

#define TOP_H 44
#define STATUS_H 26
#define MAXLINES 20000

typedef struct LINE { uint32_t *c; int len, cap; } LINE;

static GUI_WINDOW *Win;
static LINE *Lines;
static int NLines;
static int Row, Col, TopRow, LeftCol, WantCol;
static bool Modified, Focused = true, Blink = true;
static char Path[256] = "";
static char Note[64];
static int LineNumbers, TabWidth, Highlight, ShowStatus;
static int Hover = -1;
static uint32_t Prev;

static int Gutter(void) { return LineNumbers ? 52 : 12; }
static int EditY(void) { return TOP_H; }
static int EditH(void) { return Win->h - TOP_H - (ShowStatus ? STATUS_H : 0); }
static int ViewRows(void) { return EditH() / FONT_CH_H; }
static int ViewCols(void) { return (Win->w - Gutter() - 14) / FONT_CH_W; }

static void LoadConfig(void)
{
    CFG c;
    cfg_load(&c, cfg_path("notepad.ini"));
    LineNumbers = cfg_geti(&c, "line_numbers", 1);
    TabWidth = cfg_geti(&c, "tab_width", 4);
    if (TabWidth < 1 || TabWidth > 8) TabWidth = 4;
    Highlight = cfg_geti(&c, "highlight", 1);
    ShowStatus = cfg_geti(&c, "status", 1);
}

static void SaveConfig(void)
{
    CFG c;
    cfg_load(&c, cfg_path("notepad.ini"));
    cfg_seti(&c, "line_numbers", LineNumbers); cfg_seti(&c, "tab_width", TabWidth);
    cfg_seti(&c, "highlight", Highlight); cfg_seti(&c, "status", ShowStatus);
    cfg_save(&c, cfg_path("notepad.ini"));
}

static void Reserve(LINE *l, int n)
{
    if (n <= l->cap) return;
    int nc = l->cap ? l->cap * 2 : 32;
    while (nc < n) nc *= 2;
    uint32_t *p = malloc((size_t)nc * 4);
    if (l->len) memcpy(p, l->c, (size_t)l->len * 4);
    free(l->c);
    l->c = p; l->cap = nc;
}

static void InsertLine(int at)
{
    if (NLines >= MAXLINES) return;
    memmove(&Lines[at + 1], &Lines[at], (size_t)(NLines - at) * sizeof(LINE));
    memset(&Lines[at], 0, sizeof(LINE));
    NLines++;
}

static void Title(void)
{
    char t[128];
    const char *name = Path[0] ? strrchr(Path, '/') + 1 : "Untitled";
    RtlFormat(t, sizeof(t), "%s%s - Notepad", Modified ? "*" : "", name);
    gui_set_title(Win, t);
}

static void Load(const char *path)
{
    int fd = u_open(path, OPEN_READ);
    NLines = 1;
    memset(&Lines[0], 0, sizeof(LINE));
    if (fd < 0) { strlcpy(Note, "New file", sizeof(Note)); return; }
    static char buf[4096];
    long n;
    int row = 0;
    char carry[4];
    int ncarry = 0;
    while ((n = u_read(fd, buf, sizeof(buf))) > 0) {
        char tmp[4096 + 4];
        memcpy(tmp, carry, (size_t)ncarry);
        memcpy(tmp + ncarry, buf, (size_t)n);
        size_t total = (size_t)n + (size_t)ncarry, i = 0;
        ncarry = 0;
        while (i < total) {
            uint8_t b = (uint8_t)tmp[i];
            size_t need = b >= 0xF0 ? 4 : b >= 0xE0 ? 3 : b >= 0xC0 ? 2 : 1;
            if (i + need > total && n == (long)sizeof(buf)) { ncarry = (int)(total - i); memcpy(carry, tmp + i, (size_t)ncarry); break; }
            const char *p = tmp + i;
            uint32_t cp = utf8_next(&p);
            i = (size_t)(p - tmp);
            if (cp == '\r') continue;
            if (cp == '\n') { InsertLine(row + 1); row++; continue; }
            if (cp == '\t') { for (int k = 0; k < TabWidth; k++) { Reserve(&Lines[row], Lines[row].len + 1); Lines[row].c[Lines[row].len++] = ' '; } continue; }
            Reserve(&Lines[row], Lines[row].len + 1);
            Lines[row].c[Lines[row].len++] = cp;
        }
    }
    u_close(fd);
    RtlFormat(Note, sizeof(Note), "Opened, %d lines", NLines);
}

static void Save(void)
{
    if (!Path[0]) RtlFormat(Path, sizeof(Path), "%s/untitled.txt", theme_home());
    int fd = u_open(Path, OPEN_WRITE);
    if (fd < 0) { strlcpy(Note, "Cannot save!", sizeof(Note)); return; }
    char out[1024];
    int o = 0;
    for (int r = 0; r < NLines; r++) {
        for (int i = 0; i <= Lines[r].len; i++) {
            char enc[4];
            int n;
            if (i == Lines[r].len) { if (r + 1 == NLines) break; enc[0] = '\n'; n = 1; }
            else n = utf8_encode(Lines[r].c[i], enc);
            if (o + n > (int)sizeof(out)) { u_write(fd, out, (size_t)o); o = 0; }
            memcpy(out + o, enc, (size_t)n);
            o += n;
        }
    }
    if (o) u_write(fd, out, (size_t)o);
    u_close(fd);
    Modified = false;
    RtlFormat(Note, sizeof(Note), "Saved");
    Title();
}

static void Clamp(void)
{
    if (Row < 0) Row = 0;
    if (Row >= NLines) Row = NLines - 1;
    if (Col > Lines[Row].len) Col = Lines[Row].len;
    if (Col < 0) Col = 0;
    int vr = ViewRows() > 0 ? ViewRows() : 1, vc = ViewCols() > 2 ? ViewCols() : 3;
    if (Row < TopRow) TopRow = Row;
    if (Row >= TopRow + vr) TopRow = Row - vr + 1;
    if (Col < LeftCol) LeftCol = Col;
    if (Col >= LeftCol + vc - 1) LeftCol = Col - vc + 2;
}

/* a rounded toolbar button, the same look as in Files */
static void Pill(CANVAS *c, int x, int w, const char *label, bool hover)
{
    FONT *f = gfx_font(FONT_UI);
    gfx_round_fill(c, x, 7, w, 30, 8, hover ? Th.press : Th.hover, 255);
    gfx_text_c(c, f, x + w / 2, 7 + (30 - font_height(f)) / 2, label, Th.text);
}

static void Draw(void)
{
    CANVAS *c = &Win->cv;
    FONT *f = gfx_font(FONT_UI), *fs = gfx_font(FONT_UI_S);
    gfx_fill(c, 0, 0, Win->w, Win->h, Th.bg);
    gfx_round_fill(c, 6, TOP_H, Win->w - 12, EditH() - 4, 10, Th.surface, 255);                 /* the page sits on a rounded sheet */

    /* command row */
    Pill(c, 8, 84, "Save", Hover == 0);
    Pill(c, 104, 96, LineNumbers ? "Lines: on" : "Lines: off", Hover == 1);
    char tw[24];
    RtlFormat(tw, sizeof(tw), "Tab: %d", TabWidth);
    Pill(c, 204, 84, tw, Hover == 2);

    /* editor surface */
    int ey = EditY(), eh = EditH();
    gfx_fill(c, 0, ey, Win->w, eh, Th.surface);
    gfx_hline(c, 0, ey, Win->w, Th.border);
    if (LineNumbers) gfx_fill(c, 0, ey + 1, Gutter() - 6, eh - 1, Th.surface2);
    for (int r = 0; r < ViewRows() && TopRow + r < NLines; r++) {
        int y = ey + 2 + r * FONT_CH_H;
        bool cur_line = TopRow + r == Row;
        if (Highlight && cur_line && Focused) gfx_fill_a(c, LineNumbers ? Gutter() - 6 : 0, y, Win->w, FONT_CH_H, Th.accent, 28);
        if (LineNumbers) {
            char n[12];
            RtlFormat(n, sizeof(n), "%d", TopRow + r + 1);
            gfx_text(c, Gutter() - 14 - (int)strlen(n) * FONT_CH_W, y, n, cur_line ? Th.text : Th.text3, -1);
        }
        LINE *l = &Lines[TopRow + r];
        for (int i = 0; i < ViewCols(); i++) {
            int ci = LeftCol + i;
            int x = Gutter() + i * FONT_CH_W;
            if (ci < l->len && l->c[ci] != ' ') gfx_glyph(c, x, y, l->c[ci], Th.text, -1);
            if (cur_line && ci == Col && Focused && Blink) gfx_fill(c, x, y, 2, FONT_CH_H, Th.accent);
        }
    }

    if (ShowStatus) {
        gfx_fill(c, 0, Win->h - STATUS_H, Win->w, STATUS_H, Th.bg);
        gfx_hline(c, 0, Win->h - STATUS_H, Win->w, Th.border);
        char st[160];
        RtlFormat(st, sizeof(st), "Ln %d, Col %d      %d lines      UTF-8      %s", Row + 1, Col + 1, NLines, Note);
        gfx_text_f(c, fs, 14, Win->h - STATUS_H + 5, st, Th.text2, 255);
    }
    (void)f;
    gui_present_all(Win);
}

static void TypeChar(uint32_t cp)
{
    LINE *l = &Lines[Row];
    Reserve(l, l->len + 1);
    memmove(l->c + Col + 1, l->c + Col, (size_t)(l->len - Col) * 4);
    l->c[Col++] = cp;
    l->len++;
    Modified = true;
}

static void Key(int k, uint32_t mods)
{
    LINE *l = &Lines[Row];
    if (mods & 2) { if (k == 19) Save(); return; }
    if (k == '\n') {
        InsertLine(Row + 1);
        LINE *n = &Lines[Row + 1];
        l = &Lines[Row];
        int rest = l->len - Col;
        if (rest > 0) { Reserve(n, rest); memcpy(n->c, l->c + Col, (size_t)rest * 4); n->len = rest; l->len = Col; }
        Row++; Col = 0; Modified = true;
    } else if (k == '\b') {
        if (Col > 0) { memmove(l->c + Col - 1, l->c + Col, (size_t)(l->len - Col) * 4); l->len--; Col--; Modified = true; }
        else if (Row > 0) {
            LINE *p = &Lines[Row - 1];
            Reserve(p, p->len + l->len);
            memcpy(p->c + p->len, l->c, (size_t)l->len * 4);
            Col = p->len; p->len += l->len;
            free(l->c);
            memmove(&Lines[Row], &Lines[Row + 1], (size_t)(NLines - Row - 1) * sizeof(LINE));
            NLines--; Row--; Modified = true;
        }
    } else if (k == ABI_KEY_DELETE) {
        if (Col < l->len) { memmove(l->c + Col, l->c + Col + 1, (size_t)(l->len - Col - 1) * 4); l->len--; Modified = true; }
        else if (Row + 1 < NLines) {
            LINE *nx = &Lines[Row + 1];
            Reserve(l, l->len + nx->len);
            memcpy(l->c + l->len, nx->c, (size_t)nx->len * 4);
            l->len += nx->len;
            free(nx->c);
            memmove(&Lines[Row + 1], &Lines[Row + 2], (size_t)(NLines - Row - 2) * sizeof(LINE));
            NLines--; Modified = true;
        }
    } else if (k == ABI_KEY_LEFT) { if (Col > 0) Col--; else if (Row > 0) { Row--; Col = Lines[Row].len; } }
    else if (k == ABI_KEY_RIGHT) { if (Col < l->len) Col++; else if (Row + 1 < NLines) { Row++; Col = 0; } }
    else if (k == ABI_KEY_UP) { Row--; Col = WantCol; Clamp(); return; }
    else if (k == ABI_KEY_DOWN) { Row++; Col = WantCol; Clamp(); return; }
    else if (k == ABI_KEY_HOME) Col = 0;
    else if (k == ABI_KEY_END) Col = l->len;
    else if (k == ABI_KEY_PGUP) { Row -= ViewRows(); Col = WantCol; Clamp(); return; }
    else if (k == ABI_KEY_PGDN) { Row += ViewRows(); Col = WantCol; Clamp(); return; }
    else if (k == '\t') { for (int i = 0; i < TabWidth; i++) TypeChar(' '); }
    else if (k >= 0x20 && k < 0x10000) TypeChar((uint32_t)k);
    else return;
    Clamp();
    WantCol = Col;
}

int main(const char *args)
{
    LoadConfig();
    Lines = calloc(MAXLINES, sizeof(LINE));
    Win = gui_create(780, 520, "Untitled - Notepad");
    if (!Win) return 1;
    gui_set_icon(Win, ICON_NOTEPAD);
    gui_set_min_size(Win, 360, 200);
    NLines = 1;
    if (args && args[0]) { strlcpy(Path, args, sizeof(Path)); Load(Path); }
    Title();
    Draw();

    for (;;) {
        GUI_EVENT ev;
        if (!gui_next(Win, &ev, 500)) { Blink = !Blink; Draw(); continue; }
        Blink = true;
        if (ev.type == EV_CLOSE) break;
        if (ev.type == EV_FOCUS) Focused = ev.focused;
        else if (ev.type == EV_THEME) LoadConfig();
        else if (ev.type == EV_RESIZE) Clamp();
        else if (ev.type == EV_KEY) { Key(ev.code, ev.mods); Title(); }
        else if (ev.type == EV_MOUSE) {
            Hover = -1;
            if (ev.y < TOP_H) { if (ev.x >= 8 && ev.x < 92) Hover = 0; else if (ev.x >= 104 && ev.x < 200) Hover = 1; else if (ev.x >= 204 && ev.x < 288) Hover = 2; }
            if (ev.wheel) { TopRow -= ev.wheel * 3; if (TopRow > NLines - 1) TopRow = NLines - 1; if (TopRow < 0) TopRow = 0; }
            else if ((ev.buttons & 1) && !(Prev & 1)) {
                if (ev.y < TOP_H) {
                    if (Hover == 0) Save();
                    else if (Hover == 1) { LineNumbers = !LineNumbers; SaveConfig(); }
                    else if (Hover == 2) { TabWidth = TabWidth == 2 ? 4 : TabWidth == 4 ? 8 : 2; SaveConfig(); }
                } else {
                    Row = TopRow + (ev.y - EditY() - 2) / FONT_CH_H;
                    Col = LeftCol + (ev.x - Gutter()) / FONT_CH_W;
                    Clamp();
                    WantCol = Col;
                }
            }
            Prev = ev.buttons;
        }
        Draw();
    }
    gui_destroy(Win);
    return 0;
}
