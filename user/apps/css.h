/*
 * css.h - the CSS subset of the FlacOS browser.
 *
 * Selectors: *, tag, .class, #id, any compound of those (div.note#top), comma lists and descendant chains
 * ("ul li a", "ul > li"). Rules with pseudo-classes, attribute selectors or sibling combinators are skipped.
 * Properties: color, background(-color), font-weight, font-size, font-family (monospace or not), text-align,
 * text-decoration (underline / none), display:none, visibility:hidden, margin-left / padding-left (and the
 * margin / padding shorthands) as an indent. Cascade: specificity, then source order, !important wins;
 * inline style="" beats rules; color, font-*, text-* and the link underline inherit.
 * Integer math only (the user programs never touch the FPU).
 */
#ifndef BROWSER_CSS_H
#define BROWSER_CSS_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#define CSS_MAX_RULES 1024
#define CSS_MAX_DECLS 8
#define CSS_MAX_CHAIN 3
#define CSS_MAX_CLS   3
#define CSS_MAX_ELCLS 5

enum { P_COLOR, P_BG, P_BOLD, P_ALIGN, P_HIDDEN, P_MARGINL, P_PADL, P_FSIZE, P_MONO, P_UNDERLINE };

typedef struct CSEL { char tag[12]; char id[24]; char cls[CSS_MAX_CLS][20]; uint8_t ncls; } CSEL;
typedef struct CDECL { uint8_t prop; int32_t val; } CDECL;
typedef struct CRULE {
    CSEL     sel[CSS_MAX_CHAIN];
    uint8_t  nsel, nd;
    uint32_t spec;                  /* specificity; !important adds 1,000,000 */
    uint16_t order;
    CDECL    d[CSS_MAX_DECLS];
} CRULE;

/* computed style of one element; bold / mono / underline are -1 while unset (inherit) */
typedef struct CSTYLE {
    uint32_t color, bg;             /* 0xFFRRGGBB, 0 = unset */
    int8_t   bold, mono, underline;
    uint8_t  align, fs;             /* align 0 left 1 centre 2 right; fs 0 normal 1 small 2 large 3 x-large */
    bool     hidden;
    int16_t  ml, pl;                /* margin-left and padding-left in px; the text is indented by both, a background starts at the margin */
} CSTYLE;

typedef struct CEL {                /* an open element, for selector matching */
    char    tag[12], id[24], cls[CSS_MAX_ELCLS][20];
    uint8_t ncls;
    CSTYLE  st;
    int16_t indent_added;
    bool    bg_open;
} CEL;

static CRULE *CssRules;
static int    CssN, CssExtN, CssSorted;           /* CssExtN: rules that came from external sheets */
static uint16_t CssIdx[CSS_MAX_RULES];

static char CLc(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }
static bool CSpace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }

/* ---- values --------------------------------------------------------------------------------------- */

static const struct { const char *name; uint32_t rgb; } CssColors[] = {
    { "black", 0x000000 }, { "white", 0xFFFFFF }, { "red", 0xFF0000 }, { "green", 0x008000 }, { "blue", 0x0000FF },
    { "yellow", 0xFFFF00 }, { "orange", 0xFFA500 }, { "purple", 0x800080 }, { "gray", 0x808080 }, { "grey", 0x808080 },
    { "silver", 0xC0C0C0 }, { "maroon", 0x800000 }, { "navy", 0x000080 }, { "teal", 0x008080 }, { "olive", 0x808000 },
    { "lime", 0x00FF00 }, { "aqua", 0x00FFFF }, { "cyan", 0x00FFFF }, { "fuchsia", 0xFF00FF }, { "magenta", 0xFF00FF },
    { "brown", 0xA52A2A }, { "pink", 0xFFC0CB }, { "gold", 0xFFD700 }, { "darkgray", 0xA9A9A9 }, { "darkgrey", 0xA9A9A9 },
    { "lightgray", 0xD3D3D3 }, { "lightgrey", 0xD3D3D3 }, { "dimgray", 0x696969 }, { "dimgrey", 0x696969 },
    { "darkblue", 0x00008B }, { "darkred", 0x8B0000 }, { "darkgreen", 0x006400 }, { "lightblue", 0xADD8E6 },
    { "lightgreen", 0x90EE90 }, { "crimson", 0xDC143C }, { "indigo", 0x4B0082 }, { "violet", 0xEE82EE },
    { "coral", 0xFF7F50 }, { "salmon", 0xFA8072 }, { "tan", 0xD2B48C }, { "beige", 0xF5F5DC }, { "ivory", 0xFFFFF0 },
    { "khaki", 0xF0E68C }, { "whitesmoke", 0xF5F5F5 }, { "gainsboro", 0xDCDCDC }, { "steelblue", 0x4682B4 },
    { "royalblue", 0x4169E1 }, { "tomato", 0xFF6347 }, { "orangered", 0xFF4500 }, { "skyblue", 0x87CEEB },
    { "slategray", 0x708090 }, { "slategrey", 0x708090 }, { "firebrick", 0xB22222 }, { "darkorange", 0xFF8C00 },
    { "seagreen", 0x2E8B57 }, { "forestgreen", 0x228B22 }, { "midnightblue", 0x191970 }, { "lavender", 0xE6E6FA },
    { "aliceblue", 0xF0F8FF }, { "snow", 0xFFFAFA }, { "linen", 0xFAF0E6 }, { "wheat", 0xF5DEB3 },
};

static int CHex(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }

/* Parses a colour at s[0..n); true and *out = 0xFFRRGGBB on success. "transparent", "inherit" etc. fail. */
static bool CssColor(const char *s, int n, uint32_t *out)
{
    while (n > 0 && CSpace(*s)) { s++; n--; }
    while (n > 0 && CSpace(s[n - 1])) n--;
    if (n <= 0) return false;
    if (s[0] == '#') {
        int v[8], k = 0;
        for (int i = 1; i < n && k < 8; i++) { v[k] = CHex(s[i]); if (v[k] < 0) return false; k++; }
        if (k == 3 || k == 4) { *out = 0xFF000000u | (uint32_t)(v[0] * 17) << 16 | (uint32_t)(v[1] * 17) << 8 | (uint32_t)(v[2] * 17); return true; }
        if (k == 6 || k == 8) { *out = 0xFF000000u | (uint32_t)(v[0] * 16 + v[1]) << 16 | (uint32_t)(v[2] * 16 + v[3]) << 8 | (uint32_t)(v[4] * 16 + v[5]); return true; }
        return false;
    }
    if (n > 4 && CLc(s[0]) == 'r' && CLc(s[1]) == 'g' && CLc(s[2]) == 'b') {
        int i = 3;
        if (CLc(s[i]) == 'a') i++;
        if (i >= n || s[i] != '(') return false;
        i++;
        uint32_t c[3];
        for (int k = 0; k < 3; k++) {
            while (i < n && (CSpace(s[i]) || s[i] == ',' || s[i] == '/')) i++;
            int val = 0;
            bool any = false;
            while (i < n && s[i] >= '0' && s[i] <= '9') { val = val * 10 + (s[i++] - '0'); any = true; }
            if (i < n && s[i] == '.') { i++; while (i < n && s[i] >= '0' && s[i] <= '9') i++; }
            if (!any) return false;
            if (i < n && s[i] == '%') { val = val * 255 / 100; i++; }
            c[k] = val > 255 ? 255 : (uint32_t)val;
        }
        *out = 0xFF000000u | c[0] << 16 | c[1] << 8 | c[2];
        return true;
    }
    char name[24];
    if (n >= (int)sizeof(name)) return false;
    for (int i = 0; i < n; i++) name[i] = CLc(s[i]);
    name[n] = 0;
    for (size_t i = 0; i < sizeof(CssColors) / sizeof(CssColors[0]); i++) {
        const char *a = CssColors[i].name, *b = name;
        while (*a && *a == *b) { a++; b++; }
        if (!*a && !*b) { *out = 0xFF000000u | CssColors[i].rgb; return true; }
    }
    return false;
}

/* A length in 1/100 px: px, em/rem (16 px), pt (4/3 px), unitless 0. Percentages and "auto" fail. */
static bool CssLen(const char *s, int n, int *out100)
{
    while (n > 0 && CSpace(*s)) { s++; n--; }
    int i = 0, sign = 1;
    if (i < n && (s[i] == '-' || s[i] == '+')) { if (s[i] == '-') sign = -1; i++; }
    long v = 0, frac = 0, fd = 1;
    bool any = false;
    while (i < n && s[i] >= '0' && s[i] <= '9') { v = v * 10 + (s[i++] - '0'); any = true; if (v > 100000) v = 100000; }
    if (i < n && s[i] == '.') {
        i++;
        while (i < n && s[i] >= '0' && s[i] <= '9') { if (fd < 100) { frac = frac * 10 + (s[i] - '0'); fd *= 10; } i++; any = true; }
    }
    if (!any) return false;
    while (fd < 100) { frac *= 10; fd *= 10; }
    long base = v * 100 + frac;
    int mult = 0;                                                 /* px per unit, x100 */
    if (i >= n) mult = 100;
    else if (n - i >= 2 && CLc(s[i]) == 'p' && CLc(s[i + 1]) == 'x') mult = 100;
    else if (n - i >= 3 && CLc(s[i]) == 'r' && CLc(s[i + 1]) == 'e' && CLc(s[i + 2]) == 'm') mult = 1600;
    else if (n - i >= 2 && CLc(s[i]) == 'e' && CLc(s[i + 1]) == 'm') mult = 1600;
    else if (n - i >= 2 && CLc(s[i]) == 'p' && CLc(s[i + 1]) == 't') mult = 133;
    else return false;
    *out100 = (int)(sign * (base * mult / 100));
    return true;
}

static bool CssWord(const char *s, int n, const char *w)
{
    while (n > 0 && CSpace(*s)) { s++; n--; }
    while (n > 0 && CSpace(s[n - 1])) n--;
    int l = 0;
    while (w[l]) l++;
    if (l != n) return false;
    for (int i = 0; i < n; i++) if (CLc(s[i]) != w[i]) return false;
    return true;
}

static bool CssHas(const char *s, int n, const char *w)
{
    int l = 0;
    while (w[l]) l++;
    for (int i = 0; i + l <= n; i++) {
        int k = 0;
        while (k < l && CLc(s[i + k]) == w[k]) k++;
        if (k == l) return true;
    }
    return false;
}

static int FsizeBucket(int px100)
{
    int px = px100 / 100;
    return px >= 26 ? 3 : px >= 19 ? 2 : px <= 12 ? 1 : 0;
}

/* ---- declarations --------------------------------------------------------------------------------- */

static void AddDecl(CDECL *out, int *nd, int max, int prop, int32_t val)
{
    if (*nd < max) { out[*nd].prop = (uint8_t)prop; out[*nd].val = val; (*nd)++; }
}

/* Parses "a: b; c: d" into out[]; sets *important when any declaration says !important. */
static int CssParseDecls(const char *s, int n, CDECL *out, int max, bool *important)
{
    int nd = 0;
    int i = 0;
    while (i < n) {
        int e = i;
        int paren = 0;
        while (e < n && (s[e] != ';' || paren)) { if (s[e] == '(') paren++; else if (s[e] == ')' && paren) paren--; e++; }
        int c = i;
        while (c < e && s[c] != ':') c++;
        if (c < e) {
            int ps = i, pe = c;
            while (ps < pe && CSpace(s[ps])) ps++;
            while (pe > ps && CSpace(s[pe - 1])) pe--;
            char prop[28];
            int pl = pe - ps;
            if (pl > 0 && pl < (int)sizeof(prop)) {
                for (int k = 0; k < pl; k++) prop[k] = CLc(s[ps + k]);
                prop[pl] = 0;
                const char *v = s + c + 1;
                int vl = e - c - 1;
                while (vl > 0 && CSpace(*v)) { v++; vl--; }
                while (vl > 0 && CSpace(v[vl - 1])) vl--;
                for (int k = 0; k + 9 <= vl; k++)                       /* !important */
                    if (v[k] == '!' && CssHas(v + k, vl - k, "important")) { if (important) *important = true; vl = k; while (vl > 0 && CSpace(v[vl - 1])) vl--; break; }
                uint32_t col;
                int len;
                #define IS(name) (!strcmp(prop, name))
                if (IS("color")) { if (CssColor(v, vl, &col)) AddDecl(out, &nd, max, P_COLOR, (int32_t)col); }
                else if (IS("background-color") || IS("background")) {
                    int ts = 0;                                          /* the first token that is a colour */
                    for (int k = 0; k <= vl; k++) {
                        if (k == vl || (CSpace(v[k]) && !(k > 0 && v[k - 1] == ','))) {
                            if (k > ts && CssColor(v + ts, k - ts, &col)) { AddDecl(out, &nd, max, P_BG, (int32_t)col); break; }
                            ts = k + 1;
                        }
                    }
                    if (CssWord(v, vl, "none") || CssWord(v, vl, "transparent")) AddDecl(out, &nd, max, P_BG, 0);
                }
                else if (IS("font-weight")) {
                    if (CssWord(v, vl, "bold") || CssWord(v, vl, "bolder")) AddDecl(out, &nd, max, P_BOLD, 1);
                    else if (CssWord(v, vl, "normal") || CssWord(v, vl, "lighter")) AddDecl(out, &nd, max, P_BOLD, 0);
                    else if (CssLen(v, vl, &len)) AddDecl(out, &nd, max, P_BOLD, len >= 60000 ? 1 : 0);
                }
                else if (IS("text-align")) {
                    if (CssWord(v, vl, "center")) AddDecl(out, &nd, max, P_ALIGN, 1);
                    else if (CssWord(v, vl, "right") || CssWord(v, vl, "end")) AddDecl(out, &nd, max, P_ALIGN, 2);
                    else if (CssWord(v, vl, "left") || CssWord(v, vl, "start") || CssWord(v, vl, "justify")) AddDecl(out, &nd, max, P_ALIGN, 0);
                }
                else if (IS("display")) { if (CssWord(v, vl, "none")) AddDecl(out, &nd, max, P_HIDDEN, 1); }
                else if (IS("visibility")) { if (CssWord(v, vl, "hidden") || CssWord(v, vl, "collapse")) AddDecl(out, &nd, max, P_HIDDEN, 1); }
                else if (IS("margin-left") || IS("padding-left")) { if (CssLen(v, vl, &len)) AddDecl(out, &nd, max, IS("margin-left") ? P_MARGINL : P_PADL, len < 0 ? 0 : len / 100 > 240 ? 240 : len / 100); }
                else if (IS("margin") || IS("padding")) {
                    int tok[4], nt = 0, ts = 0;
                    bool okall = true;
                    for (int k = 0; k <= vl && nt < 4; k++)
                        if (k == vl || CSpace(v[k])) {
                            if (k > ts) { if (!CssLen(v + ts, k - ts, &tok[nt])) tok[nt] = -1; if (tok[nt] < 0 && !CssWord(v + ts, k - ts, "0")) okall = false; nt++; }
                            ts = k + 1;
                        }
                    int left = nt == 1 ? tok[0] : nt == 2 ? tok[1] : nt == 3 ? tok[1] : nt == 4 ? tok[3] : -1;
                    if (nt && left >= 0 && okall) AddDecl(out, &nd, max, IS("margin") ? P_MARGINL : P_PADL, left / 100 > 240 ? 240 : left / 100);
                }
                else if (IS("font-size")) {
                    int px100 = -1;
                    if (CssLen(v, vl, &px100)) { }
                    else if (vl > 0 && v[vl - 1] == '%') { int p = 0; for (int k = 0; k < vl - 1 && v[k] >= '0' && v[k] <= '9'; k++) p = p * 10 + (v[k] - '0'); px100 = p * 16; }
                    else if (CssWord(v, vl, "xx-small") || CssWord(v, vl, "x-small") || CssWord(v, vl, "small") || CssWord(v, vl, "smaller")) px100 = 1100;
                    else if (CssWord(v, vl, "medium")) px100 = 1600;
                    else if (CssWord(v, vl, "large") || CssWord(v, vl, "larger")) px100 = 2000;
                    else if (CssWord(v, vl, "x-large") || CssWord(v, vl, "xx-large") || CssWord(v, vl, "xxx-large")) px100 = 2800;
                    if (px100 > 0) AddDecl(out, &nd, max, P_FSIZE, FsizeBucket(px100) + 1);   /* +1: 0 means "not set" */
                }
                else if (IS("font-family")) AddDecl(out, &nd, max, P_MONO, (CssHas(v, vl, "mono") || CssHas(v, vl, "courier") || CssHas(v, vl, "consolas")) ? 1 : 0);
                else if (IS("text-decoration") || IS("text-decoration-line")) {
                    if (CssHas(v, vl, "underline")) AddDecl(out, &nd, max, P_UNDERLINE, 1);
                    else if (CssHas(v, vl, "none")) AddDecl(out, &nd, max, P_UNDERLINE, 0);
                }
                #undef IS
            }
        }
        i = e + 1;
    }
    return nd;
}

static void CssApply(CSTYLE *st, const CDECL *d, int n)
{
    for (int i = 0; i < n; i++) {
        switch (d[i].prop) {
        case P_COLOR: st->color = (uint32_t)d[i].val; break;
        case P_BG: st->bg = (uint32_t)d[i].val; break;
        case P_BOLD: st->bold = (int8_t)d[i].val; break;
        case P_ALIGN: st->align = (uint8_t)d[i].val; break;
        case P_HIDDEN: st->hidden = true; break;
        case P_MARGINL: st->ml = (int16_t)d[i].val; break;
        case P_PADL: st->pl = (int16_t)d[i].val; break;
        case P_FSIZE: st->fs = (uint8_t)(d[i].val - 1); break;
        case P_MONO: st->mono = (int8_t)d[i].val; break;
        case P_UNDERLINE: st->underline = (int8_t)d[i].val; break;
        }
    }
}

/* ---- selectors ------------------------------------------------------------------------------------ */

static bool CssSimple(const char *s, int n, CSEL *c)
{
    memset(c, 0, sizeof(*c));
    int i = 0;
    while (i < n) {
        char k = s[i];
        if (k == '#' || k == '.') {
            int e = i + 1;
            while (e < n && s[e] != '#' && s[e] != '.' && s[e] != ':' && s[e] != '[') e++;
            int l = e - i - 1;
            if (l <= 0) return false;
            if (k == '#') { if (l >= (int)sizeof(c->id)) l = (int)sizeof(c->id) - 1; memcpy(c->id, s + i + 1, (size_t)l); c->id[l] = 0; }
            else {
                if (c->ncls >= CSS_MAX_CLS) return false;
                if (l >= (int)sizeof(c->cls[0])) l = (int)sizeof(c->cls[0]) - 1;
                memcpy(c->cls[c->ncls], s + i + 1, (size_t)l);
                c->cls[c->ncls++][l] = 0;
            }
            i = e;
        } else if (k == '*') { i++; }
        else if ((k >= 'a' && k <= 'z') || (k >= 'A' && k <= 'Z') || (k >= '0' && k <= '9')) {
            if (c->tag[0]) return false;
            int e = i;
            while (e < n && ((s[e] >= 'a' && s[e] <= 'z') || (s[e] >= 'A' && s[e] <= 'Z') || (s[e] >= '0' && s[e] <= '9') || s[e] == '-' || s[e] == '_')) e++;
            int l = e - i;
            if (l >= (int)sizeof(c->tag)) return false;
            for (int q = 0; q < l; q++) c->tag[q] = CLc(s[i + q]);
            c->tag[l] = 0;
            i = e;
        } else return false;                                         /* ':', '[', '+', '~', ... */
    }
    return true;
}

static uint32_t CssSpec(const CSEL *c) { return (c->id[0] ? 10000u : 0) + 100u * c->ncls + (c->tag[0] ? 1u : 0); }

static bool CssAddSelector(const char *s, int n, const CDECL *d, int nd, bool important)
{
    if (CssN >= CSS_MAX_RULES || !nd) return false;
    CRULE *r = &CssRules[CssN];
    memset(r, 0, sizeof(*r));
    int i = 0;
    while (i < n) {
        while (i < n && (CSpace(s[i]) || s[i] == '>')) i++;
        if (i >= n) break;
        int e = i;
        while (e < n && !CSpace(s[e]) && s[e] != '>') e++;
        if (r->nsel == CSS_MAX_CHAIN) {                              /* keep the last three compounds of a long chain */
            memmove(&r->sel[0], &r->sel[1], sizeof(CSEL) * (CSS_MAX_CHAIN - 1));
            r->nsel--;
        }
        if (!CssSimple(s + i, e - i, &r->sel[r->nsel])) return false;
        r->spec += CssSpec(&r->sel[r->nsel]);
        r->nsel++;
        i = e;
    }
    if (!r->nsel) return false;
    if (important) r->spec += 1000000u;
    memcpy(r->d, d, sizeof(CDECL) * (size_t)nd);
    r->nd = (uint8_t)nd;
    r->order = (uint16_t)CssN;
    CssN++;
    CssSorted = 0;
    return true;
}

/* Adds every rule of a stylesheet. */
static void CssParse(const char *s, int n)
{
    int i = 0;
    while (i < n) {
        while (i < n && CSpace(s[i])) i++;
        if (i + 1 < n && s[i] == '/' && s[i + 1] == '*') { i += 2; while (i + 1 < n && !(s[i] == '*' && s[i + 1] == '/')) i++; i += 2; continue; }
        if (i >= n) break;
        if (s[i] == '<' || s[i] == '-') { i++; continue; }           /* <!-- --> around old-style inline sheets */
        if (s[i] == '@') {
            int e = i;
            while (e < n && s[e] != '{' && s[e] != ';') e++;
            if (e < n && s[e] == '{') {                              /* skip the whole block (@media, @font-face, @keyframes) */
                int depth = 0;
                for (; e < n; e++) { if (s[e] == '{') depth++; else if (s[e] == '}' && --depth == 0) break; }
            }
            i = e + 1;
            continue;
        }
        int sel_s = i, e = i;
        while (e < n && s[e] != '{') e++;
        if (e >= n) break;
        int sel_e = e;
        int body = e + 1, be = body;
        while (be < n && s[be] != '}') be++;
        CDECL d[CSS_MAX_DECLS];
        bool important = false;
        int nd = CssParseDecls(s + body, be - body, d, CSS_MAX_DECLS, &important);
        int a = sel_s;
        for (int k = sel_s; k <= sel_e; k++)
            if (k == sel_e || s[k] == ',') { if (k > a) CssAddSelector(s + a, k - a, d, nd, important); a = k + 1; }
        i = be + 1;
    }
}

static void CssSort(void)
{
    for (int i = 0; i < CssN; i++) CssIdx[i] = (uint16_t)i;
    for (int i = 1; i < CssN; i++) {                                 /* insertion sort by (specificity, order) */
        uint16_t v = CssIdx[i];
        int j = i - 1;
        while (j >= 0 && (CssRules[CssIdx[j]].spec > CssRules[v].spec ||
                          (CssRules[CssIdx[j]].spec == CssRules[v].spec && CssIdx[j] > v))) { CssIdx[j + 1] = CssIdx[j]; j--; }
        CssIdx[j + 1] = v;
    }
    CssSorted = 1;
}

static bool CssMatchOne(const CSEL *c, const CEL *e)
{
    if (c->tag[0]) { const char *a = c->tag, *b = e->tag; while (*a && *a == *b) { a++; b++; } if (*a || *b) return false; }
    if (c->id[0]) { const char *a = c->id, *b = e->id; while (*a && *a == *b) { a++; b++; } if (*a || *b) return false; }
    for (int k = 0; k < c->ncls; k++) {
        bool found = false;
        for (int q = 0; q < e->ncls && !found; q++) {
            const char *a = c->cls[k], *b = e->cls[q];
            while (*a && *a == *b) { a++; b++; }
            found = !*a && !*b;
        }
        if (!found) return false;
    }
    return true;
}

/* Does rule r match the element at stack[top] (ancestors below it)? */
static bool CssMatch(const CRULE *r, const CEL *stack, int top)
{
    int si = r->nsel - 1;
    if (!CssMatchOne(&r->sel[si], &stack[top])) return false;
    int ei = top - 1;
    for (si--; si >= 0; si--) {
        while (ei >= 0 && !CssMatchOne(&r->sel[si], &stack[ei])) ei--;
        if (ei < 0) return false;
        ei--;
    }
    return true;
}

/* Applies every matching rule, weakest first, to st. */
static void CssCompute(CSTYLE *st, const CEL *stack, int top)
{
    if (!CssSorted) CssSort();
    for (int i = 0; i < CssN; i++) {
        const CRULE *r = &CssRules[CssIdx[i]];
        if (CssMatch(r, stack, top)) CssApply(st, r->d, r->nd);
    }
}

#endif
