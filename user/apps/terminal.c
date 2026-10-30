/* terminal - a text window running the kernel's zsh interpreter. Colour scheme and cursor
 * shape come from ~/.config/terminal.ini (see the Settings app). */
#include "gui.h"

#define MAXCOLS 240
#define MAXLINES 1500
#define PAD 8
#define DEF_FG 16
#define DEF_BG 17

typedef struct CELL { uint32_t cp; uint8_t fg, bg; } CELL;

typedef struct SCHEME { const char *name; uint32_t fg, bg; uint32_t pal[16]; } SCHEME;

static const SCHEME Schemes[4] = {
    { "FlacOS", 0xFFFFFF, 0x202127, { 0x202127, 0xFF6B68, 0x5FD38D, 0xF2C35E, 0x6CB6FF, 0xC792EA, 0x4EC9D4, 0xE6E6E6,
                                      0x5C6370, 0xFF8582, 0x7BE8A6, 0xFFD97A, 0x8CC8FF, 0xD9A8F5, 0x73DCE5, 0xFFFFFF } },
    { "Campbell", 0xCCCCCC, 0x0C0C0C, { 0x0C0C0C, 0xC50F1F, 0x13A10E, 0xC19C00, 0x0037DA, 0x881798, 0x3A96DD, 0xCCCCCC,
                                        0x767676, 0xE74856, 0x16C60C, 0xF9F1A5, 0x3B78FF, 0xB4009E, 0x61D6D6, 0xF2F2F2 } },
    { "One Dark", 0xABB2BF, 0x282C34, { 0x282C34, 0xE06C75, 0x98C379, 0xE5C07B, 0x61AFEF, 0xC678DD, 0x56B6C2, 0xABB2BF,
                                        0x5C6370, 0xE06C75, 0x98C379, 0xE5C07B, 0x61AFEF, 0xC678DD, 0x56B6C2, 0xFFFFFF } },
    { "Solarized Light", 0x657B83, 0xFDF6E3, { 0x073642, 0xDC322F, 0x859900, 0xB58900, 0x268BD2, 0xD33682, 0x2AA198, 0xEEE8D5,
                                               0x002B36, 0xCB4B16, 0x586E75, 0x657B83, 0x839496, 0x6C71C4, 0x93A1A1, 0xFDF6E3 } },
};

static CELL Grid[MAXLINES][MAXCOLS];
static int Base, NLines = 1;
static int Cx, Cy;
static int Cols = 90, Rows = 28;
static uint8_t Fg = DEF_FG, Bg = DEF_BG;
static bool Bold;
static int Esc, NParam, Params[4];
static int Scroll;
static GUI_WINDOW *Win;
static bool Focused = true, Blink = true;
static int Scheme, CursorShape;

static char Line[256];
static int LineLen, LinePos;
static int InCy, InCx, InEndCy, InEndCx;
static char *History[64];
static int NHist, HistPos;

static CELL *LineAt(int i) { return Grid[(Base + i) % MAXLINES]; }

static void LoadConfig(void)
{
    CFG c;
    cfg_load(&c, cfg_path("terminal.ini"));
    Scheme = cfg_geti(&c, "scheme", 0);
    if (Scheme < 0 || Scheme > 3) Scheme = 0;
    CursorShape = cfg_geti(&c, "cursor", 0);
}

static void ClearLine(int i)
{
    CELL *l = LineAt(i);
    for (int c = 0; c < MAXCOLS; c++) { l[c].cp = ' '; l[c].fg = DEF_FG; l[c].bg = DEF_BG; }
}

static void NewLine(void)
{
    Cx = 0;
    if (Cy + 1 < NLines) { Cy++; return; }
    if (NLines == MAXLINES) {
        Base++;
        if (InCy > 0) InCy--;
        if (InEndCy > 0) InEndCy--;
    } else NLines++;
    Cy = NLines - 1;
    ClearLine(Cy);
}

static void ClearAll(void)
{
    Base = 0; NLines = 1; Cx = Cy = 0;
    ClearLine(0);
    Scroll = 0;
}

static void PutCell(uint32_t cp)
{
    if (Cx >= Cols) NewLine();
    CELL *c = &LineAt(Cy)[Cx++];
    c->cp = cp; c->fg = Fg; c->bg = Bg;
}

static void Sgr(int p)
{
    if (p == 0) { Fg = DEF_FG; Bg = DEF_BG; Bold = false; }
    else if (p == 1) Bold = true;
    else if (p == 22) Bold = false;
    else if (p == 39) Fg = DEF_FG;
    else if (p == 49) Bg = DEF_BG;
    else if (p >= 30 && p <= 37) Fg = (uint8_t)(p - 30 + (Bold ? 8 : 0));
    else if (p >= 90 && p <= 97) Fg = (uint8_t)(p - 90 + 8);
    else if (p >= 40 && p <= 47) Bg = (uint8_t)(p - 40);
    else if (p >= 100 && p <= 107) Bg = (uint8_t)(p - 100 + 8);
}

static void PutCp(uint32_t cp)
{
    if (Esc == 1) {
        if (cp == '[') { Esc = 2; NParam = 0; memset(Params, 0, sizeof(Params)); return; }
        Esc = 0;
    } else if (Esc == 2) {
        if (cp >= '0' && cp <= '9') {
            if (!NParam) NParam = 1;
            Params[NParam - 1] = Params[NParam - 1] * 10 + (int)(cp - '0');
            return;
        }
        if (cp == ';') { if (!NParam) NParam = 1; if (NParam < 4) NParam++; return; }
        Esc = 0;
        if (cp == 'm') { for (int i = 0; i < (NParam ? NParam : 1); i++) Sgr(Params[i]); }
        else if (cp == 'J' && Params[0] == 2) ClearAll();
        else if (cp == 'H') Cx = 0;
        else if (cp == 'K') { for (int c = Cx; c < Cols; c++) LineAt(Cy)[c].cp = ' '; }
        return;
    }
    switch (cp) {
    case 0x1B: Esc = 1; return;
    case '\n': NewLine(); return;
    case '\r': Cx = 0; return;
    case '\b': if (Cx > 0) Cx--; return;
    case '\t': { int next = (Cx + 8) & ~7; while (Cx < next && Cx < Cols) PutCell(' '); return; }
    default: if (cp >= 0x20) PutCell(cp);
    }
}

static void PutStr(const char *s, size_t n)
{
    const char *e = s + n;
    while (s < e) PutCp(utf8_next(&s));
}

/* ---- drawing -------------------------------------------------------------------------------------- */

static uint32_t ColorOf(int idx) { const SCHEME *s = &Schemes[Scheme]; return idx == DEF_FG ? s->fg : idx == DEF_BG ? s->bg : s->pal[idx & 15]; }

static FONT *Mono;
static int CW = 8, CH = 16;                 /* cell size: derived from the monospace font */

static void DrawCh(CANVAS *cv, int x, int y, uint32_t cp, uint32_t color)
{
    if (!Mono) { gfx_glyph(cv, x, y, cp, color, -1); return; }
    char s[5] = { 0 };
    utf8_encode(cp, s);
    gfx_text_f(cv, Mono, x, y + 1, s, color, 255);
}

static void Relayout(void)
{
    if (!Mono) {
        Mono = gfx_font(FONT_MONO);
        if (Mono) { CW = gfx_text_wf(Mono, "M"); CH = font_height(Mono) + 2; }
    }
    Cols = (Win->w - 2 * PAD - 8) / CW;
    Rows = (Win->h - 2 * PAD) / CH;
    if (Cols > MAXCOLS) Cols = MAXCOLS;
    if (Cols < 20) Cols = 20;
    if (Rows < 4) Rows = 4;
    if (Scroll > NLines - Rows) Scroll = NLines > Rows ? NLines - Rows : 0;
}

static void Render(void)
{
    CANVAS *cv = &Win->cv;
    const SCHEME *sc = &Schemes[Scheme];
    gfx_fill(cv, 0, 0, cv->w, cv->h, sc->bg);
    int top = NLines - Rows - Scroll;
    if (top < 0) top = 0;
    for (int r = 0; r < Rows && top + r < NLines; r++) {
        CELL *l = LineAt(top + r);
        for (int c = 0; c < Cols; c++) {
            bool cur = top + r == Cy && c == Cx && Focused && Blink && Scroll == 0;
            uint32_t fg = ColorOf(l[c].fg), bg = ColorOf(l[c].bg);
            int px = PAD + c * CW, py = PAD + r * CH;
            if (cur && CursorShape == 0) { gfx_fill(cv, px, py, CW, CH, sc->fg); DrawCh(cv, px, py, l[c].cp, sc->bg); continue; }
            if (l[c].bg != DEF_BG) gfx_fill(cv, px, py, CW, CH, bg);
            if (l[c].cp != ' ') DrawCh(cv, px, py, l[c].cp, fg);
            if (cur && CursorShape == 1) gfx_fill(cv, px, py, 2, CH, sc->fg);
            if (cur && CursorShape == 2) gfx_fill(cv, px, py + CH - 2, CW, 2, sc->fg);
        }
    }
    if (NLines > Rows) ui_scrollbar(cv, cv->w - 7, 4, cv->h - 8, NLines - Rows - Scroll, Rows, NLines);
    gui_present_all(Win);
}

/* ---- input line ----------------------------------------------------------------------------------------- */

static void Rewrite(void)
{
    int save_cy = InCy;
    Cy = InCy; Cx = InCx;
    int ey = InEndCy, ex = InEndCx;
    while (Cy < ey || (Cy == ey && Cx < ex)) {
        if (Cx >= Cols) { Cy++; Cx = 0; continue; }
        LineAt(Cy)[Cx].cp = ' '; Cx++;
    }
    Cy = save_cy; Cx = InCx;
    Fg = DEF_FG; Bg = DEF_BG;

    int cur_cy = Cy, cur_cx = Cx;
    for (int i = 0; i <= LineLen;) {
        if (i == LinePos) { cur_cy = Cy; cur_cx = Cx >= Cols ? 0 : Cx; if (Cx >= Cols) cur_cy = Cy + 1; }
        if (i == LineLen) break;
        const char *p = Line + i;
        uint32_t cp = utf8_next(&p);
        i = (int)(p - Line);
        PutCell(cp);
    }
    InEndCy = Cy; InEndCx = Cx;
    if (cur_cy >= NLines) { NewLine(); Cx = 0; cur_cy = Cy; }
    Cy = cur_cy; Cx = cur_cx;
    Scroll = 0;
}

static void ShowPrompt(void)
{
    char prompt[256];
    u_sh_prompt(prompt, sizeof(prompt));
    if (Cx != 0) NewLine();
    PutStr(prompt, strlen(prompt));
    Fg = DEF_FG; Bg = DEF_BG;
    InCy = Cy; InCx = Cx; InEndCy = Cy; InEndCx = Cx;
    LineLen = LinePos = 0;
    Line[0] = 0;
}

static int PrevChar(int pos)
{
    pos--;
    while (pos > 0 && ((uint8_t)Line[pos] & 0xC0) == 0x80) pos--;
    return pos < 0 ? 0 : pos;
}

static int NextChar(int pos)
{
    pos++;
    while (pos < LineLen && ((uint8_t)Line[pos] & 0xC0) == 0x80) pos++;
    return pos > LineLen ? LineLen : pos;
}

static void Insert(const char *s, int n)
{
    if (LineLen + n >= (int)sizeof(Line) - 1) return;
    memmove(Line + LinePos + n, Line + LinePos, (size_t)(LineLen - LinePos + 1));
    memcpy(Line + LinePos, s, (size_t)n);
    LineLen += n; LinePos += n;
}

static void SetLine(const char *s)
{
    strlcpy(Line, s, sizeof(Line));
    LineLen = LinePos = (int)strlen(Line);
}

static void Complete(void)
{
    char cands[2048];
    uint64_t ws = 0;
    char head[256];
    memcpy(head, Line, (size_t)LinePos);
    head[LinePos] = 0;
    int n = u_sh_complete(head, (size_t)LinePos, cands, sizeof(cands), &ws);
    if (n <= 0 || (int)ws > LinePos) return;

    char lcp[256];
    bool first = true;
    for (char *p = cands; *p;) {
        char *e = strchr(p, '\n');
        size_t w = e ? (size_t)(e - p) : strlen(p);
        if (first) { if (w >= sizeof(lcp)) w = sizeof(lcp) - 1; memcpy(lcp, p, w); lcp[w] = 0; first = false; }
        else { size_t i = 0; while (lcp[i] && i < w && lcp[i] == p[i]) i++; lcp[i] = 0; }
        if (!e) break;
        p = e + 1;
    }
    size_t wl = (size_t)LinePos - (size_t)ws;
    if (n == 1) {
        size_t l = strlen(lcp);
        if (l == 0 || lcp[l - 1] != '/') { lcp[l] = ' '; lcp[l + 1] = 0; }
    } else if (strlen(lcp) <= wl) {
        Cy = InEndCy; Cx = InEndCx;
        NewLine();
        for (char *p = cands; *p;) {
            char *e = strchr(p, '\n');
            if (e) *e = 0;
            PutStr(p, strlen(p));
            PutStr("  ", 2);
            if (!e) break;
            p = e + 1;
        }
        NewLine();
        char prompt[256];
        u_sh_prompt(prompt, sizeof(prompt));
        PutStr(prompt, strlen(prompt));
        Fg = DEF_FG; Bg = DEF_BG;
        InCy = Cy; InCx = Cx; InEndCy = Cy; InEndCx = Cx;
        return;
    }
    char tail[256];
    strlcpy(tail, Line + LinePos, sizeof(tail));
    Line[ws] = 0;
    strlcat(Line, lcp, sizeof(Line));
    LinePos = (int)strlen(Line);
    strlcat(Line, tail, sizeof(Line));
    LineLen = (int)strlen(Line);
}

static bool Execute(void)
{
    Cy = InEndCy; Cx = InEndCx;
    NewLine();
    if (LineLen == 0) return true;
    if (NHist == 0 || strcmp(History[NHist - 1], Line)) {
        if (NHist < 64) History[NHist++] = strdup_(Line);
    }
    if (!strcmp(Line, "exit") || !strcmp(Line, "logout")) return false;

    static char *out;
    if (!out) out = malloc(1 << 17);
    int status = 0;
    long n = u_sh_exec(Line, out, (1 << 17) - 1, &status);
    if (n > 0) PutStr(out, (size_t)n);
    Fg = DEF_FG; Bg = DEF_BG; Bold = false; Esc = 0;
    return true;
}

int main(const char *args)
{
    (void)args;
    LoadConfig();
    Win = gui_create(780, 500, "Terminal");
    if (!Win) return 1;
    gui_set_icon(Win, ICON_TERMINAL);
    gui_set_min_size(Win, 300, 160);
    Relayout();
    ClearLine(0);
    const char *hello = "FlacOS terminal - zsh on the static kernel. Tab completes, Ctrl+Space switches EN/RU.\n";
    PutStr(hello, strlen(hello));
    ShowPrompt();
    Rewrite();
    Render();

    for (;;) {
        GUI_EVENT ev;
        int got = gui_next(Win, &ev, 500);
        if (!got) { Blink = !Blink; Render(); continue; }
        Blink = true;

        if (ev.type == EV_CLOSE) break;
        if (ev.type == EV_FOCUS) { Focused = ev.focused; Render(); continue; }
        if (ev.type == EV_RESIZE) { Relayout(); Render(); continue; }
        if (ev.type == EV_THEME) { LoadConfig(); Render(); continue; }
        if (ev.type == EV_MOUSE) {
            if (ev.wheel) { Scroll -= ev.wheel * 3; if (Scroll < 0) Scroll = 0; if (Scroll > NLines - Rows) Scroll = NLines > Rows ? NLines - Rows : 0; Render(); }
            continue;
        }
        if (ev.type != EV_KEY) continue;

        int k = ev.code;
        if (k == '\n') {
            if (!Execute()) break;
            ShowPrompt();
            HistPos = NHist;
        } else if (k == '\b') {
            if (LinePos > 0) { int p = PrevChar(LinePos); memmove(Line + p, Line + LinePos, (size_t)(LineLen - LinePos + 1)); LineLen -= LinePos - p; LinePos = p; }
        } else if (k == ABI_KEY_DELETE) {
            if (LinePos < LineLen) { int n = NextChar(LinePos); memmove(Line + LinePos, Line + n, (size_t)(LineLen - n + 1)); LineLen -= n - LinePos; }
        } else if (k == ABI_KEY_LEFT) { LinePos = PrevChar(LinePos); }
        else if (k == ABI_KEY_RIGHT) { LinePos = NextChar(LinePos); }
        else if (k == ABI_KEY_HOME || k == 1) { LinePos = 0; }
        else if (k == ABI_KEY_END || k == 5) { LinePos = LineLen; }
        else if (k == 21) { memmove(Line, Line + LinePos, (size_t)(LineLen - LinePos + 1)); LineLen -= LinePos; LinePos = 0; }
        else if (k == 11) { Line[LinePos] = 0; LineLen = LinePos; }
        else if (k == 12) { ClearAll(); ShowPrompt(); }
        else if (k == 3) { Cy = InEndCy; Cx = InEndCx; PutStr("^C", 2); NewLine(); ShowPrompt(); }
        else if (k == '\t') Complete();
        else if (k == ABI_KEY_UP) { if (HistPos > 0) SetLine(History[--HistPos]); }
        else if (k == ABI_KEY_DOWN) { if (HistPos < NHist) { HistPos++; SetLine(HistPos == NHist ? "" : History[HistPos]); } }
        else if (k == ABI_KEY_PGUP) { Scroll += Rows / 2; if (Scroll > NLines - Rows) Scroll = NLines > Rows ? NLines - Rows : 0; Render(); continue; }
        else if (k == ABI_KEY_PGDN) { Scroll -= Rows / 2; if (Scroll < 0) Scroll = 0; Render(); continue; }
        else if (k >= 0x20 && k < 0x10000 && !(ev.mods & 2)) {
            char enc[4];
            int n = utf8_encode((uint32_t)k, enc);
            Insert(enc, n);
        }
        Rewrite();
        Render();
    }
    gui_destroy(Win);
    return 0;
}
