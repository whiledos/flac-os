/* calculator - a four-function calculator with fixed-point arithmetic (six decimals, no floating point).
 * Mouse or keyboard: digits, + - * /, Enter or =, Backspace, Esc clears. */
#include "gui.h"

#define SCALE 1000000LL

static GUI_WINDOW *Win;
static int64_t Acc;                      /* the left operand */
static char Op;                          /* pending operator or 0 */
static char Entry[24] = "0";             /* the number being typed */
static bool Fresh = true;                /* the next digit starts a new number */
static bool Error;
static int Hover = -1;
static uint32_t Prev;

static const char *const Keys[5][4] = {
    { "C", "<", "%", "/" }, { "7", "8", "9", "*" }, { "4", "5", "6", "-" }, { "1", "2", "3", "+" }, { "+/-", "0", ".", "=" },
};

static int64_t Parse(const char *s)
{
    bool neg = *s == '-';
    if (neg) s++;
    int64_t whole = 0, frac = 0, place = SCALE / 10;
    while (*s >= '0' && *s <= '9') whole = whole * 10 + (*s++ - '0');
    if (*s == '.') for (s++; *s >= '0' && *s <= '9' && place; s++, place /= 10) frac += (*s - '0') * place;
    int64_t v = whole * SCALE + frac;
    return neg ? -v : v;
}

static void Format(int64_t v, char *out, size_t cap)
{
    bool neg = v < 0;
    if (neg) v = -v;
    int64_t whole = v / SCALE, frac = v % SCALE;
    char f[8];
    RtlFormat(f, sizeof(f), "%06lld", (long long)frac);
    int n = 6;
    while (n > 0 && f[n - 1] == '0') n--;
    f[n] = 0;
    if (n) RtlFormat(out, cap, "%s%lld.%s", neg ? "-" : "", (long long)whole, f);
    else RtlFormat(out, cap, "%s%lld", neg ? "-" : "", (long long)whole);
}

static int64_t Mul(int64_t a, int64_t b) { return (a / SCALE) * b + (a % SCALE) * b / SCALE; }
static int64_t Div(int64_t a, int64_t b) { return (a / b) * SCALE + (a % b) * SCALE / b; }

static void Apply(void)
{
    int64_t b = Parse(Entry);
    switch (Op) {
    case '+': Acc += b; break;
    case '-': Acc -= b; break;
    case '*': Acc = Mul(Acc, b); break;
    case '/': if (!b) { Error = true; return; } Acc = Div(Acc, b); break;
    default: Acc = b; break;
    }
}

static void Press(const char *k)
{
    if (Error && strcmp(k, "C")) return;
    size_t l = strlen(Entry);
    if (k[0] >= '0' && k[0] <= '9' && !k[1]) {
        if (Fresh) { Entry[0] = 0; l = 0; Fresh = false; }
        if (l == 1 && Entry[0] == '0') l = 0;
        if (l < 14) { Entry[l] = k[0]; Entry[l + 1] = 0; }
    } else if (!strcmp(k, ".")) {
        if (Fresh) { strlcpy(Entry, "0", sizeof(Entry)); Fresh = false; l = 1; }
        if (!strchr(Entry, '.') && l < 14) { Entry[l] = '.'; Entry[l + 1] = 0; }
    } else if (!strcmp(k, "<")) {
        if (!Fresh && l > 1) Entry[l - 1] = 0; else { strlcpy(Entry, "0", sizeof(Entry)); }
    } else if (!strcmp(k, "C")) {
        Acc = 0; Op = 0; Error = false; Fresh = true; strlcpy(Entry, "0", sizeof(Entry));
    } else if (!strcmp(k, "+/-")) {
        if (Entry[0] == '-') memmove(Entry, Entry + 1, l); else if (strcmp(Entry, "0") && l < 14) { memmove(Entry + 1, Entry, l + 1); Entry[0] = '-'; }
    } else if (!strcmp(k, "%")) {
        Format(Parse(Entry) / 100, Entry, sizeof(Entry)); Fresh = true;
    } else if (!strcmp(k, "=")) {
        if (Op) { Apply(); Op = 0; if (!Error) Format(Acc, Entry, sizeof(Entry)); Fresh = true; }
    } else if (strchr("+-*/", k[0]) && !k[1]) {
        if (Op && !Fresh) Apply(); else if (!Op) Acc = Parse(Entry);
        Op = k[0];
        if (!Error) Format(Acc, Entry, sizeof(Entry));
        Fresh = true;
    }
}

static void Draw(void)
{
    CANVAS *c = &Win->cv;
    FONT *f = gfx_font(FONT_UI), *fs = gfx_font(FONT_UI_S), *xl = gfx_font(FONT_UI_XL);
    gfx_fill(c, 0, 0, Win->w, Win->h, Th.bg);
    int pad = 12, top = 120, bw = (Win->w - pad * 5) / 4, bh = (Win->h - top - pad * 6) / 5;

    gfx_round_fill(c, pad, pad, Win->w - 2 * pad, top - pad - 8, 14, Th.surface, 255);
    if (Op) { char s[40]; RtlFormat(s, sizeof(s), "%c", Op); gfx_text_f(c, fs, pad + 16, pad + 10, s, Th.text3, 255); }
    char show[32];
    strlcpy(show, Error ? "Error" : Entry, sizeof(show));
    FONT *df = strlen(show) > 11 ? f : xl;
    gfx_text_f(c, df, Win->w - pad - 20 - gfx_text_wf(df, show), pad + (top - pad - 8 - font_height(df)) / 2 + 4, show, Th.text, 255);

    for (int r = 0; r < 5; r++)
        for (int k = 0; k < 4; k++) {
            int x = pad + k * (bw + pad), y = top + r * (bh + pad);
            const char *label = Keys[r][k];
            bool op = k == 3, clr = r == 0 && k < 3;
            uint32_t bg = op ? Th.accent : clr ? Th.hover : Th.surface;
            if (Hover == r * 4 + k) bg = op ? Th.accent_hover : Th.press;
            gfx_round_fill(c, x, y, bw, bh, 12, bg, 255);
            if (!op) gfx_round_outline(c, x, y, bw, bh, 12, Th.border, 255);
            gfx_text_c(c, f, x + bw / 2, y + (bh - font_height(f)) / 2, label, op ? Th.on_accent : Th.text);
        }
    gui_present_all(Win);
}

static int HitTest(int mx, int my)
{
    int pad = 12, top = 120, bw = (Win->w - pad * 5) / 4, bh = (Win->h - top - pad * 6) / 5;
    for (int r = 0; r < 5; r++)
        for (int k = 0; k < 4; k++) {
            int x = pad + k * (bw + pad), y = top + r * (bh + pad);
            if (mx >= x && mx < x + bw && my >= y && my < y + bh) return r * 4 + k;
        }
    return -1;
}

int main(const char *args)
{
    (void)args;
    Win = gui_create(320, 470, "Calculator");
    if (!Win) return 1;
    gui_set_icon(Win, ICON_CALC);
    gui_set_min_size(Win, 260, 380);
    Draw();
    for (;;) {
        GUI_EVENT ev;
        if (!gui_next(Win, &ev, 0xFFFFFFFF)) continue;
        if (ev.type == EV_CLOSE) break;
        if (ev.type == EV_MOUSE) {
            Hover = HitTest(ev.x, ev.y);
            if ((ev.buttons & 1) && !(Prev & 1) && Hover >= 0) Press(Keys[Hover / 4][Hover % 4]);
            Prev = ev.buttons;
        } else if (ev.type == EV_KEY) {
            char k[2] = { (char)ev.code, 0 };
            if (ev.code == '\n') Press("=");
            else if (ev.code == '\b') Press("<");
            else if (ev.code == 27) Press("C");
            else if (ev.code == 'x' || ev.code == 'X') Press("*");
            else if (ev.code == ',') Press(".");
            else if (ev.code < 128 && strchr("0123456789.+-*/%=", ev.code)) Press(k);
        }
        Draw();
    }
    gui_destroy(Win);
    return 0;
}
