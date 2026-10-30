/* browser - a small web browser for FlacOS: address bar, history, HTTP/1.1 and HTTPS (redirects, chunked bodies),
 * a renderer for a useful subset of HTML, a CSS subset (css.h: colours, fonts, alignment, indents, backgrounds,
 * display:none) and PNG / JPEG / GIF images (img.c). No scripts. Style sheets and images are fetched after the
 * page itself, one at a time, and the page is laid out again as they arrive. */
#include "gui.h"
#include "tls.h"
#include "img.h"
#include "css.h"

#define TOP_H     48
#define STATUS_H  24
#define MAX_ITEMS 30000
#define MAX_LINKS 1500
#define MAX_URL   512
#define MAX_BODY  (3 * 1024 * 1024)
#define MAX_HIST  48

/* ---- document model ----------------------------------------------------------------------------- */

enum { K_WORD, K_BREAK, K_HR, K_BULLET, K_IMG, K_BGBEG, K_BGEND };
enum { S_BOLD = 1, S_MONO = 2, S_LINK = 4, S_NOUL = 8 };

typedef struct ITEM {
    uint8_t  kind, style, level;      /* level: heading size for words, break strength for K_BREAK */
    uint8_t  space;                   /* whitespace before this word in the source */
    int16_t  indent;                  /* pixels */
    int16_t  link;                    /* index into LinkOff, -1 if none */
    uint32_t off;                     /* text in Pool (K_IMG: alt text, 0xFFFFFFFF if none) */
    uint32_t color;                   /* 0xFFRRGGBB from CSS, 0 = default (K_BGBEG: the background) */
    uint8_t  align, fs;               /* text-align 0/1/2; font size class 0 normal 1 small 2 large 3 x-large */
    int16_t  img;                     /* K_IMG: index into Pics, -1 if none */
    uint16_t iw, ih;                  /* K_IMG: width / height attributes */
} ITEM;

typedef struct BOX { int x, y, w, h, item; } BOX;

static ITEM *Items;
static int NItems;
static char *Pool;
static size_t PoolLen, PoolCap;
static uint32_t LinkOff[MAX_LINKS];
static int NLinks;
static BOX *Boxes;
static int NBoxes, DocH;
static char Title[128];

/* ---- style stack, style sheets, pictures ------------------------------------------------------------- */

#define MAX_EL         64
#define MAX_CSS_LINKS  4
#define MAX_PICS       48
#define PIC_BUDGET     (40u << 20)
#define PIC_MAX_W      1100

static CEL El[MAX_EL];
static int ElTop, HideEl = -1;                       /* HideEl: index of the element hidden by CSS, -1 if none */
static CSTYLE StRoot;
static uint32_t PageBg;                              /* body background (0 = theme) */

static char CssLinkUrl[MAX_CSS_LINKS][MAX_URL];
static uint8_t CssLinkState[MAX_CSS_LINKS];          /* 0 pending, 1 loading, 2 done, 3 failed */
static int NCssLinks;
static bool CssDirty;                                /* a sheet arrived: lay the page out again */

typedef struct PIC { char url[MAX_URL]; uint8_t state; bool used, alpha; IMG img; } PIC;   /* state as for sheets */
static PIC *Pics;
static int NPics;
static size_t PicBytes;

typedef struct RECTB { int x, y, w, h; uint32_t color; } RECTB;
static RECTB Rects[256];
static int NRects;

static char InsecureHost[128];                       /* a host the user chose to trust without a valid certificate */
static char FailedHost[128];                         /* the host whose certificate was just rejected */
static bool PageVerified;                            /* the page came over TLS with a verified certificate */

static char *PageHtml;                               /* the page source, kept to lay out again once style sheets are in */
static int PageHtmlLen;

static bool Resolve(const char *base, const char *href, char *out, size_t cap);
static int ParseIntSafe(const char *s)
{
    int v = 0;
    while (*s == ' ') s++;
    while (*s >= '0' && *s <= '9') { v = v * 10 + (*s++ - '0'); if (v > 100000) break; }
    return v;
}
static const CSTYLE *CurStyle(void) { return ElTop ? &El[ElTop - 1].st : &StRoot; }

static int PicAdd(const char *url)
{
    for (int i = 0; i < NPics; i++) if (!strcmp(Pics[i].url, url)) { Pics[i].used = true; return i; }
    if (NPics >= MAX_PICS) return -1;
    PIC *p = &Pics[NPics];
    memset(p, 0, sizeof(*p));
    strlcpy(p->url, url, sizeof(p->url));
    p->used = true;
    return NPics++;
}

/* ---- parser state ------------------------------------------------------------------------------- */

static int Bold, Mono, Pre, Head, LinkCur, Indent, ListDepth, SkipDepth, InTitle;
static int Depth, HideDepth;                          /* element nesting, and the depth of the element that hides its content */
static int ListOrdered[8], ListCount[8];
static int PendingSpace;
static char Word[1024];
static int WordLen;
static char BaseUrl[MAX_URL];

static char *PoolAdd(const char *s, int n)
{
    if (PoolLen + (size_t)n + 1 > PoolCap) return 0;
    char *p = Pool + PoolLen;
    memcpy(p, s, (size_t)n);
    p[n] = 0;
    PoolLen += (size_t)n + 1;
    return p;
}

static ITEM *AddItem(int kind)
{
    if (NItems >= MAX_ITEMS) return 0;
    ITEM *it = &Items[NItems++];
    memset(it, 0, sizeof(*it));
    it->kind = (uint8_t)kind;
    it->link = -1;
    it->img = -1;
    it->indent = (int16_t)Indent;
    it->align = CurStyle()->align;
    return it;
}

static void FlushWord(void)
{
    if (!WordLen) return;
    ITEM *it = AddItem(K_WORD);
    char *p = it ? PoolAdd(Word, WordLen) : 0;
    if (it && p) {
        const CSTYLE *cs = CurStyle();
        it->off = (uint32_t)(p - Pool);
        it->style = (uint8_t)((Bold || Head >= 3 || cs->bold > 0 ? S_BOLD : 0) | (Mono || Pre || cs->mono > 0 ? S_MONO : 0) |
                              (LinkCur >= 0 ? S_LINK : 0) | (cs->underline == 0 ? S_NOUL : 0));
        it->color = cs->color;
        it->fs = cs->fs;
        it->level = (uint8_t)Head;
        it->link = (int16_t)LinkCur;
        it->space = (uint8_t)PendingSpace;
    } else if (it) NItems--;
    PendingSpace = 0;
    WordLen = 0;
}

static void AddBreak(int level, bool force)
{
    FlushWord();
    if (!force) {
        if (NItems == 0) return;
        ITEM *last = &Items[NItems - 1];
        if (last->kind == K_BREAK && last->level != 2) { if (level > last->level) last->level = (uint8_t)level; return; }
    }
    ITEM *it = AddItem(K_BREAK);
    if (it) it->level = (uint8_t)level;                 /* 0 line, 1 paragraph gap, 2 hard (<br>, pre lines) */
    PendingSpace = 0;
}

static void WordPut(uint32_t cp)
{
    char enc[4];
    int n = utf8_encode(cp, enc);
    if (WordLen + n >= (int)sizeof(Word) - 1) FlushWord();
    memcpy(Word + WordLen, enc, (size_t)n);
    WordLen += n;
}

static const struct { const char *name; uint32_t cp; } Entities[] = {
    { "amp", '&' }, { "lt", '<' }, { "gt", '>' }, { "quot", '"' }, { "apos", '\'' }, { "nbsp", 0xA0 },
    { "copy", 0xA9 }, { "reg", 0xAE }, { "mdash", 0x2014 }, { "ndash", 0x2013 }, { "hellip", 0x2026 },
    { "laquo", 0xAB }, { "raquo", 0xBB }, { "lsquo", 0x2018 }, { "rsquo", 0x2019 }, { "ldquo", 0x201C },
    { "rdquo", 0x201D }, { "bull", 0x2022 }, { "middot", 0xB7 }, { "trade", 0x2122 }, { "times", 0xD7 },
    { "euro", 0x20AC }, { "deg", 0xB0 }, { "larr", 0x2190 }, { "rarr", 0x2192 }, { "uarr", 0x2191 },
    { "darr", 0x2193 }, { "para", 0xB6 }, { "sect", 0xA7 }, { "pound", 0xA3 }, { "yen", 0xA5 },
};

/* s points just after '&'. Returns the number of bytes consumed (through ';'), or 0. */
static int Entity(const char *s, int n, uint32_t *cp)
{
    int i = 0;
    while (i < n && i < 12 && s[i] != ';' && s[i] != ' ' && s[i] != '<' && s[i] != '&') i++;
    if (i == 0 || i >= n || s[i] != ';') return 0;
    if (s[0] == '#') {
        uint32_t v = 0;
        int j = 1, base = 10;
        if (s[1] == 'x' || s[1] == 'X') { base = 16; j = 2; }
        if (j >= i) return 0;
        for (; j < i; j++) {
            int d = s[j] >= '0' && s[j] <= '9' ? s[j] - '0' : (s[j] | 32) >= 'a' && (s[j] | 32) <= 'f' ? (s[j] | 32) - 'a' + 10 : 99;
            if (d >= base) return 0;
            v = v * (uint32_t)base + (uint32_t)d;
        }
        *cp = v ? v : '?';
        return i + 1;
    }
    for (size_t e = 0; e < sizeof(Entities) / sizeof(Entities[0]); e++)
        if ((int)strlen(Entities[e].name) == i && !strncmp(Entities[e].name, s, (size_t)i)) { *cp = Entities[e].cp; return i + 1; }
    return 0;
}

static bool IsSpace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }
static char Lc(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

static bool PrefixCase(const char *s, int n, const char *lit)
{
    int l = (int)strlen(lit);
    if (n < l) return false;
    for (int i = 0; i < l; i++) if (Lc(s[i]) != lit[i]) return false;
    return true;
}

/* Feeds raw text (outside tags). Entities are decoded, white space collapsed unless inside <pre>. */
static void Text(const char *s, int n)
{
    if (SkipDepth || HideDepth || HideEl >= 0) return;
    for (int i = 0; i < n; i++) {
        char c = s[i];
        uint32_t cp = (uint8_t)c;
        if (c == '&') {
            uint32_t e;
            int used = Entity(s + i + 1, n - i - 1, &e);
            if (used) { i += used; cp = e; if (cp == 0xA0) cp = ' '; goto put; }
        }
        if (InTitle) {                                   /* <title> text goes to the window title only */
            size_t l = strlen(Title);
            if (IsSpace(c)) { if (l && Title[l - 1] != ' ' && l + 1 < sizeof(Title)) { Title[l] = ' '; Title[l + 1] = 0; } }
            else if (l + 5 < sizeof(Title)) { Title[l] = c; Title[l + 1] = 0; }
            continue;
        }
        if (IsSpace(c)) {
            if (Pre) {
                if (c == '\n') AddBreak(2, true);
                else if (c == '\t') { for (int k = 0; k < 4; k++) WordPut(' '); }
                else if (c != '\r') WordPut(' ');
            } else { FlushWord(); PendingSpace = 1; }
            continue;
        }
        if (c < 0) {                                     /* UTF-8 sequence: copy it through */
            const char *p = s + i;
            int need = (uint8_t)c >= 0xF0 ? 4 : (uint8_t)c >= 0xE0 ? 3 : (uint8_t)c >= 0xC0 ? 2 : 1;
            if (i + need > n) need = n - i;
            for (int k = 0; k < need; k++) { if (WordLen >= (int)sizeof(Word) - 2) FlushWord(); Word[WordLen++] = p[k]; }
            i += need - 1;
            continue;
        }
    put:
        if (cp == ' ' && !Pre) { if (WordLen < (int)sizeof(Word) - 2) Word[WordLen++] = ' '; continue; }   /* &nbsp; stays inside the word */
        WordPut(cp);
    }
}

/* ---- tags ---------------------------------------------------------------------------------------- */

/* Copies the value of attribute 'name' from the tag text [a, a+n) into out. */
static bool Attr(const char *a, int n, const char *name, char *out, int cap)
{
    int nl = (int)strlen(name);
    for (int i = 0; i < n; i++) {
        bool boundary = i == 0 || IsSpace(a[i - 1]) || a[i - 1] == '"' || a[i - 1] == '\'';
        if (!boundary || !PrefixCase(a + i, n - i, name)) continue;
        int j = i + nl;
        while (j < n && IsSpace(a[j])) j++;
        if (j >= n || a[j] != '=') continue;
        j++;
        while (j < n && IsSpace(a[j])) j++;
        char q = j < n && (a[j] == '"' || a[j] == '\'') ? a[j++] : 0;
        int o = 0;
        while (j < n && o < cap - 1 && (q ? a[j] != q : !IsSpace(a[j]) && a[j] != '>')) {
            if (a[j] == '&') {
                uint32_t cp;
                int used = Entity(a + j + 1, n - j - 1, &cp);
                if (used && cp < 0x80) { out[o++] = (char)cp; j += used + 1; continue; }
            }
            out[o++] = a[j++];
        }
        out[o] = 0;
        return true;
    }
    return false;
}

static bool NameIs(const char *name, const char *list)
{
    int nl = (int)strlen(name);
    const char *p = list;
    while (*p) {
        const char *e = p;
        while (*e && *e != ' ') e++;
        if ((int)(e - p) == nl && !strncmp(p, name, (size_t)nl)) return true;
        p = *e ? e + 1 : e;
    }
    return false;
}

/* Elements that a page hides itself: style="display:none", the hidden attribute, a "hidden" class, aria-hidden. */
static bool AttrHidden(const char *a, int n)
{
    char v[200];
    if (Attr(a, n, "style", v, sizeof(v))) {
        char c[200];
        int o = 0;
        for (const char *p = v; *p && o < 190; p++) if (*p != ' ') c[o++] = Lc(*p);
        c[o] = 0;
        if (strstr(c, "display:none") || strstr(c, "visibility:hidden")) return true;
    }
    if (Attr(a, n, "aria-hidden", v, sizeof(v)) && !strcmp(v, "true")) return true;
    for (int i = 0; i + 6 <= n; i++)
        if ((i == 0 || IsSpace(a[i - 1]) || a[i - 1] == '"' || a[i - 1] == '\'') && PrefixCase(a + i, n - i, "hidden") &&
            (i + 6 >= n || IsSpace(a[i + 6]) || a[i + 6] == '>' || a[i + 6] == '/' || a[i + 6] == '='  || a[i + 6] == '"')) return true;
    return false;
}

static void PopEl(void)
{
    if (!ElTop) return;
    CEL *e = &El[--ElTop];
    if (HideEl == ElTop) HideEl = -1;
    if (e->indent_added) { Indent -= e->indent_added; if (Indent < 0) Indent = 0; }
    if (e->bg_open) { AddBreak(0, false); AddItem(K_BGEND); }
}

static void StylePop(const char *name)
{
    for (int k = ElTop - 1; k >= 0 && k >= ElTop - 12; k--)
        if (!strcmp(El[k].tag, name)) { while (ElTop > k) PopEl(); return; }
}

/* Opens an element: computes its style (presentational attributes, rules, style="") and applies its effects. */
static void StylePush(const char *name, const char *attrs, int alen)
{
    if (NameIs(name, "p li dt dd tr td th option")) {            /* an unclosed sibling of the same kind ends here */
        for (int k = 0; k < 3 && k < ElTop; k++)
            if (!strcmp(El[ElTop - 1 - k].tag, name)) { int target = ElTop - 1 - k; while (ElTop > target) PopEl(); break; }
    }
    if (ElTop >= MAX_EL) return;
    CEL *e = &El[ElTop];
    memset(e, 0, sizeof(*e));
    strlcpy(e->tag, name, sizeof(e->tag));
    char v[400];
    if (Attr(attrs, alen, "id", v, sizeof(v))) strlcpy(e->id, v, sizeof(e->id));
    if (Attr(attrs, alen, "class", v, sizeof(v))) {
        for (char *c = v; *c && e->ncls < CSS_MAX_ELCLS; ) {
            while (*c == ' ') c++;
            if (!*c) break;
            char *s = c;
            while (*c && *c != ' ') c++;
            if (*c) *c++ = 0;
            strlcpy(e->cls[e->ncls++], s, sizeof(e->cls[0]));
        }
    }
    CSTYLE *st = &e->st;
    *st = *CurStyle();
    st->bg = 0; st->ml = st->pl = 0; st->hidden = false;

    uint32_t col;
    if (!strcmp(name, "center")) st->align = 1;
    if (Attr(attrs, alen, "align", v, sizeof(v))) st->align = (uint8_t)(!strcmp(v, "center") ? 1 : !strcmp(v, "right") ? 2 : 0);
    if (Attr(attrs, alen, "bgcolor", v, sizeof(v)) && CssColor(v, (int)strlen(v), &col)) st->bg = col;
    if ((!strcmp(name, "font") && Attr(attrs, alen, "color", v, sizeof(v))) || (!strcmp(name, "body") && Attr(attrs, alen, "text", v, sizeof(v))))
        if (CssColor(v, (int)strlen(v), &col)) st->color = col;

    ElTop++;
    CssCompute(st, El, ElTop - 1);
    if (Attr(attrs, alen, "style", v, sizeof(v))) {
        CDECL d[CSS_MAX_DECLS];
        CssApply(st, d, CssParseDecls(v, (int)strlen(v), d, CSS_MAX_DECLS, 0));
    }

    if (HideEl >= 0 || HideDepth) return;                        /* inside something hidden: keep the stack, skip the effects */
    if (st->hidden) { HideEl = ElTop - 1; return; }
    int indent = st->ml + st->pl;
    if (indent) { e->indent_added = (int16_t)indent; Indent += indent; }
    if (st->bg) {
        if (!strcmp(name, "body") || !strcmp(name, "html")) PageBg = st->bg;
        else { AddBreak(0, false); ITEM *b = AddItem(K_BGBEG); if (b) { b->color = st->bg; b->indent = (int16_t)(Indent - st->pl); e->bg_open = true; } }
    }
}

static void Tag(const char *name, bool closing, const char *attrs, int alen)
{
    FlushWord();                                  /* a tag ends the current word: styles apply per word */
    if (NameIs(name, "script style noscript svg template")) {
        if (closing) { if (SkipDepth > 0) SkipDepth--; }
        else SkipDepth++;
        return;
    }
    if (SkipDepth) return;

    if (closing) StylePop(name);
    else if (!NameIs(name, "br hr img input meta link area base col embed source track wbr param")) StylePush(name, attrs, alen);

    /* track nesting so that hidden elements can be skipped; tags that may be left unclosed do not count */
    if (!NameIs(name, "br hr img input meta link area base col embed source track wbr param p li dt dd tr td th option body html head thead tbody tfoot")) {
        if (closing) { if (HideDepth && Depth == HideDepth) HideDepth = 0; if (Depth > 0) Depth--; }
        else { Depth++; if (!HideDepth && AttrHidden(attrs, alen)) HideDepth = Depth; }
    } else if (!closing && !HideDepth && AttrHidden(attrs, alen) && !NameIs(name, "body html head")) {
        return;                                         /* a hidden void or optional-close element: just drop it */
    }
    if (HideDepth || HideEl >= 0) return;

    if (!strcmp(name, "title")) { InTitle = !closing; if (!closing) Title[0] = 0; return; }
    if (!strcmp(name, "br")) { AddBreak(2, true); return; }
    if (!strcmp(name, "hr")) {
        AddBreak(0, false);
        AddItem(K_HR);
        AddBreak(0, false);
        return;
    }
    if (name[0] == 'h' && name[1] >= '1' && name[1] <= '6' && !name[2]) {
        AddBreak(1, false);
        Head = closing ? 0 : name[1] - '0';
        return;
    }
    if (!strcmp(name, "p")) { AddBreak(1, false); return; }
    if (NameIs(name, "div section article header footer nav main aside form fieldset table tbody thead tfoot tr dd dt address figure figcaption details summary center body html")) {
        AddBreak(0, false);
        return;
    }
    if (!strcmp(name, "blockquote")) {
        AddBreak(1, false);
        Indent += closing ? -28 : 28;
        if (Indent < 0) Indent = 0;
        return;
    }
    if (!strcmp(name, "ul") || !strcmp(name, "ol")) {
        AddBreak(ListDepth == 0 ? 1 : 0, false);
        if (closing) { if (ListDepth > 0) { ListDepth--; Indent -= 26; if (Indent < 0) Indent = 0; } }
        else if (ListDepth < 8) { ListOrdered[ListDepth] = name[0] == 'o'; ListCount[ListDepth] = 0; ListDepth++; Indent += 26; }
        return;
    }
    if (!strcmp(name, "li")) {
        if (closing) return;
        AddBreak(0, false);
        ITEM *it = AddItem(K_BULLET);
        if (it) {
            char label[16];
            if (ListDepth > 0 && ListOrdered[ListDepth - 1]) RtlFormat(label, sizeof(label), "%d.", ++ListCount[ListDepth - 1]);
            else strlcpy(label, "\xE2\x80\xA2", sizeof(label));
            char *p = PoolAdd(label, (int)strlen(label));
            if (p) it->off = (uint32_t)(p - Pool); else NItems--;
        }
        return;
    }
    if (!strcmp(name, "pre")) {
        AddBreak(1, false);
        Pre = closing ? 0 : 1;
        return;
    }
    if (NameIs(name, "b strong th")) { Bold += closing ? -1 : 1; if (Bold < 0) Bold = 0; if (!closing && name[0] == 't') PendingSpace = 1; return; }
    if (NameIs(name, "code tt kbd samp")) { Mono += closing ? -1 : 1; if (Mono < 0) Mono = 0; return; }
    if (!strcmp(name, "td")) { FlushWord(); PendingSpace = 1; return; }
    if (!strcmp(name, "a")) {
        FlushWord();
        if (closing) { LinkCur = -1; return; }
        char href[MAX_URL];
        if (NLinks < MAX_LINKS && Attr(attrs, alen, "href", href, sizeof(href))) {
            char *p = PoolAdd(href, (int)strlen(href));
            if (p) { LinkOff[NLinks] = (uint32_t)(p - Pool); LinkCur = NLinks++; }
        }
        return;
    }
    if (!strcmp(name, "link") && !closing) {
        char rel[48], href[MAX_URL], media[24];
        if (NCssLinks < MAX_CSS_LINKS && Attr(attrs, alen, "rel", rel, sizeof(rel)) && CssHas(rel, (int)strlen(rel), "stylesheet") &&
            Attr(attrs, alen, "href", href, sizeof(href)) && !(Attr(attrs, alen, "media", media, sizeof(media)) && CssHas(media, (int)strlen(media), "print"))) {
            char full[MAX_URL];
            if (Resolve(BaseUrl, href, full, sizeof(full))) {
                bool known = false;
                for (int i = 0; i < NCssLinks; i++) if (!strcmp(CssLinkUrl[i], full)) known = true;
                if (!known) { strlcpy(CssLinkUrl[NCssLinks], full, MAX_URL); CssLinkState[NCssLinks++] = 0; }
            }
        }
        return;
    }
    if (!strcmp(name, "img") && !closing) {
        char src[MAX_URL], alt[96], dim[16];
        int iw = 0, ih = 0;
        if (Attr(attrs, alen, "width", dim, sizeof(dim))) iw = ParseIntSafe(dim);
        if (Attr(attrs, alen, "height", dim, sizeof(dim))) ih = ParseIntSafe(dim);
        if ((iw > 0 && iw <= 2) || (ih > 0 && ih <= 2)) return;           /* tracking pixels and spacers */
        bool has_alt = Attr(attrs, alen, "alt", alt, sizeof(alt)) && alt[0];
        int pi = -1;
        if (Attr(attrs, alen, "src", src, sizeof(src)) && src[0]) {
            char full[MAX_URL];
            if (Resolve(BaseUrl, src, full, sizeof(full)) && (!strncmp(full, "http://", 7) || !strncmp(full, "https://", 8))) pi = PicAdd(full);
        }
        if (pi < 0 && !has_alt) return;
        FlushWord();
        ITEM *it = AddItem(K_IMG);
        if (it) {
            it->img = (int16_t)pi;
            it->iw = (uint16_t)(iw > 4000 ? 4000 : iw);
            it->ih = (uint16_t)(ih > 4000 ? 4000 : ih);
            it->off = 0xFFFFFFFFu;
            if (has_alt) {
                char label[104];
                RtlFormat(label, sizeof(label), "[%s]", alt);
                char *p = PoolAdd(label, (int)strlen(label));
                if (p) it->off = (uint32_t)(p - Pool);
            }
            it->link = (int16_t)LinkCur;
            it->style = (uint8_t)(LinkCur >= 0 ? S_LINK : 0);
            it->space = (uint8_t)PendingSpace;
            PendingSpace = 0;
        }
        return;
    }
}

static void ParseReset(void)
{
    NItems = 0; PoolLen = 0; NLinks = 0; NBoxes = 0; DocH = 0; NRects = 0;
    Bold = Mono = Pre = Head = Indent = ListDepth = SkipDepth = InTitle = Depth = HideDepth = 0;
    LinkCur = -1; PendingSpace = 0; WordLen = 0;
    Title[0] = 0;
    ElTop = 0; HideEl = -1; PageBg = 0;
    memset(&StRoot, 0, sizeof(StRoot));
    StRoot.bold = StRoot.mono = StRoot.underline = -1;
    CssN = CssExtN; CssSorted = 0;                      /* keep the external sheets, drop the page's own <style> rules */
    for (int i = 0; i < NPics; i++) Pics[i].used = false;
}

static void ParseHtml(const char *h, int n)
{
    if (n >= 3 && (uint8_t)h[0] == 0xEF && (uint8_t)h[1] == 0xBB && (uint8_t)h[2] == 0xBF) { h += 3; n -= 3; }   /* UTF-8 byte order mark */
    ParseReset();
    int i = 0;
    while (i < n && NItems < MAX_ITEMS - 4) {
        if (h[i] != '<') {
            int j = i;
            while (j < n && h[j] != '<') j++;
            Text(h + i, j - i);
            i = j;
            continue;
        }
        if (i + 3 < n && !strncmp(h + i, "<!--", 4)) {
            int j = i + 4;
            while (j + 2 < n && strncmp(h + j, "-->", 3)) j++;
            i = j + 3;
            continue;
        }
        if (i + 1 < n && (h[i + 1] == '!' || h[i + 1] == '?')) {
            while (i < n && h[i] != '>') i++;
            i++;
            continue;
        }
        bool closing = i + 1 < n && h[i + 1] == '/';
        int ns = i + 1 + (closing ? 1 : 0);
        if (ns >= n || !((h[ns] | 32) >= 'a' && (h[ns] | 32) <= 'z')) { Text("<", 1); i++; continue; }
        char name[16];
        int nl = 0, j = ns;
        while (j < n && !IsSpace(h[j]) && h[j] != '>' && h[j] != '/') { if (nl < 15) name[nl++] = Lc(h[j]); j++; }
        name[nl] = 0;
        int as = j;
        char q = 0;
        while (j < n && (q || h[j] != '>')) {              /* find the end of the tag, honouring quotes */
            if (q) { if (h[j] == q) q = 0; }
            else if (h[j] == '"' || h[j] == '\'') q = h[j];
            j++;
        }
        Tag(name, closing, h + as, j - as);
        i = j + 1;
        if (!closing && SkipDepth && NameIs(name, "script style")) {   /* raw text elements: jump to the end tag */
            char endtag[16];
            RtlFormat(endtag, sizeof(endtag), "</%s", name);
            int body_start = i;
            while (i < n && !PrefixCase(h + i, n - i, endtag)) i++;
            if (!strcmp(name, "style") && !HideDepth && HideEl < 0) CssParse(h + body_start, i - body_start);
        }
    }
    FlushWord();
    while (ElTop) PopEl();
    FlushWord();
    if (!PageBg && CssN) PageBg = 0xFFFFFFFFu;                    /* styled pages assume the browser default: black on white */
}

/* ---- layout -------------------------------------------------------------------------------------- */

static GUI_WINDOW *Win;

static FONT *ItemFont(const ITEM *it)
{
    if (it->fs) return gfx_font(it->fs == 1 ? FONT_UI_S : it->fs == 2 ? FONT_UI_H : FONT_UI_XL);
    if (it->level == 1) return gfx_font(FONT_UI_XL);
    if (it->level == 2) return gfx_font(FONT_UI_H);
    if (it->style & S_BOLD) return gfx_font(FONT_UI_B);
    return gfx_font(FONT_UI);
}

static int PageLeft(void)
{
    int w = Win->w - 14;
    return w > 900 ? (w - 860) / 2 : 20;
}
static int PageWidth(void)
{
    int w = Win->w - 14 - 2 * PageLeft();
    return w < 120 ? 120 : w;
}

static int LineStart, LineY, LineH, LineRight, LineAlign, LayoutW;
static bool LineHas;
static int CurX;

static void FinishLine(void)
{
    if (!LineHas) return;
    int shift = LineAlign == 1 ? (LayoutW - LineRight) / 2 : LineAlign == 2 ? LayoutW - LineRight : 0;
    if (shift < 0) shift = 0;
    for (int b = LineStart; b < NBoxes; b++) { Boxes[b].y = LineY + LineH - Boxes[b].h; Boxes[b].x += shift; }
    LineY += LineH;
    LineStart = NBoxes;
    LineH = 0;
    LineHas = false;
}

static void AddBox(int x, int w, int h, int item)
{
    if (NBoxes >= MAX_ITEMS + 2000) return;
    BOX *b = &Boxes[NBoxes++];
    b->x = x; b->w = w; b->h = h; b->item = item; b->y = 0;
    if (h > LineH) LineH = h;
    if (!LineHas) { LineAlign = Items[item].align; LineRight = 0; }
    if (x + w > LineRight) LineRight = x + w;
    LineHas = true;
}

/* Size at which a picture item is shown; false if it takes no room (not loaded, no alt text, no size). */
static bool ImageSize(const ITEM *it, int W, int *pw, int *ph, bool *loaded)
{
    const PIC *pc = it->img >= 0 && it->img < NPics ? &Pics[it->img] : 0;
    int w, h;
    *loaded = false;
    if (pc && pc->state == 2 && pc->img.px && pc->img.w > 0 && pc->img.h > 0) {
        w = pc->img.w; h = pc->img.h;
        if (it->iw && it->ih) { w = it->iw; h = it->ih; }
        else if (it->iw) { h = h * it->iw / w; w = it->iw; }
        else if (it->ih) { w = w * it->ih / h; h = it->ih; }
        int maxw = W - it->indent;
        if (maxw < 40) maxw = 40;
        if (w > maxw) { h = h * maxw / w; w = maxw; }
        if (w < 1) w = 1;
        if (h < 1) h = 1;
        *loaded = true;
    } else if (it->iw && it->ih) {
        w = it->iw; h = it->ih;
        int maxw = W - it->indent;
        if (maxw < 40) maxw = 40;
        if (w > maxw) { h = h * maxw / w; w = maxw; }
    } else if (it->off != 0xFFFFFFFFu) {
        FONT *f = gfx_font(FONT_UI);
        w = gfx_text_wf(f, Pool + it->off);
        h = font_height(f) + 6;
    } else return false;
    *pw = w; *ph = h;
    return true;
}

static void Relayout(void)
{
    NBoxes = 0; NRects = 0;
    LineStart = 0; LineY = 0; LineH = 0; LineHas = false; CurX = 0; LineRight = 0; LineAlign = 0;
    int W = PageWidth();
    LayoutW = W;
    int rect_y[8], rect_x[8], rect_top = 0;
    uint32_t rect_c[8];
    FONT *f0 = gfx_font(FONT_UI);
    bool line_text = false;
    for (int i = 0; i < NItems; i++) {
        ITEM *it = &Items[i];
        switch (it->kind) {
        case K_BREAK:
            if (it->level == 2 && !LineHas) LineY += 22;
            FinishLine();
            if (it->level == 1) LineY += 10;
            CurX = 0; line_text = false;
            break;
        case K_BGBEG:
            FinishLine();
            if (rect_top < 8) { rect_y[rect_top] = LineY; rect_x[rect_top] = it->indent; rect_c[rect_top] = it->color; rect_top++; }
            break;
        case K_BGEND:
            FinishLine();
            if (rect_top > 0) {
                rect_top--;
                if (LineY > rect_y[rect_top] && NRects < 256)
                    Rects[NRects++] = (RECTB){ rect_x[rect_top], rect_y[rect_top] - 3, W - rect_x[rect_top], LineY - rect_y[rect_top] + 6, rect_c[rect_top] };
            }
            break;
        case K_IMG: {
            int w, h;
            bool loaded;
            if (!ImageSize(it, W, &w, &h, &loaded)) break;
            FONT *fs0 = gfx_font(FONT_UI);
            int sp = (it->space && line_text) ? gfx_text_wf(fs0, " ") : 0;
            if (!line_text) CurX = it->indent;
            else if (CurX + sp + w > W && LineHas) { FinishLine(); sp = 0; CurX = it->indent; }
            AddBox(CurX + sp, w, h, i);
            CurX += sp + w;
            line_text = true;
            break;
        }
        case K_HR:
            FinishLine();
            LineY += 8;
            if (NBoxes < MAX_ITEMS + 2000) {
                BOX *b = &Boxes[NBoxes++];
                b->x = it->indent; b->y = LineY; b->w = W - it->indent; b->h = 1; b->item = i;
            }
            LineY += 10;
            LineStart = NBoxes;
            CurX = 0; line_text = false;
            break;
        case K_BULLET: {
            FinishLine();
            int bw = gfx_text_wf(f0, Pool + it->off);
            AddBox(it->indent - bw - 8, bw, 24, i);
            CurX = it->indent; line_text = false;
            break;
        }
        case K_WORD: {
            FONT *f = (it->style & S_MONO) ? 0 : ItemFont(it);
            const char *t = Pool + it->off;
            int w = f ? gfx_text_wf(f, t) : gfx_text_w(t);
            int h = (f ? font_height(f) : FONT_CH_H) + 6;
            int sp = (it->space && line_text) ? (f ? gfx_text_wf(f, " ") : FONT_CH_W) : 0;
            if (!line_text) CurX = it->indent;
            else if (!Pre && CurX + sp + w > W && LineHas) { FinishLine(); sp = 0; CurX = it->indent; line_text = false; }
            if (Pre && !(it->style & S_MONO)) { }
            AddBox(CurX + sp, w, h, i);
            CurX += sp + w;
            line_text = true;
            break;
        }
        }
    }
    FinishLine();
    while (rect_top > 0 && NRects < 256) {                        /* background boxes left open at the end */
        rect_top--;
        if (LineY > rect_y[rect_top]) Rects[NRects++] = (RECTB){ rect_x[rect_top], rect_y[rect_top] - 3, W - rect_x[rect_top], LineY - rect_y[rect_top] + 6, rect_c[rect_top] };
    }
    DocH = LineY + 8;
}

/* ---- scrolling ----------------------------------------------------------------------------------- */

static int Scroll, Target;

static int ViewH(void) { return Win->h - TOP_H - STATUS_H; }
static int MaxScroll(void) { int m = DocH + 24 - ViewH(); return m > 0 ? m : 0; }
static void ClampScroll(void) { if (Target > MaxScroll()) Target = MaxScroll(); if (Target < 0) Target = 0; }

/* ---- URLs ---------------------------------------------------------------------------------------- */

typedef struct URL { char host[128]; int port; char path[MAX_URL]; bool https; } URL;

static bool ParseUrl(const char *s, URL *u)
{
    memset(u, 0, sizeof(*u));
    if (!strncmp(s, "http://", 7)) { s += 7; u->port = 80; }
    else if (!strncmp(s, "https://", 8)) { s += 8; u->port = 443; u->https = true; }
    else return false;
    int i = 0;
    while (*s && *s != '/' && *s != ':' && *s != '?' && *s != '#' && i < (int)sizeof(u->host) - 1) u->host[i++] = *s++;
    u->host[i] = 0;
    if (*s == ':') {
        s++;
        int p = 0;
        while (*s >= '0' && *s <= '9') p = p * 10 + (*s++ - '0');
        if (p > 0 && p < 65536) u->port = p;
    }
    int o = 0;
    if (*s != '/') u->path[o++] = '/';
    while (*s && *s != '#' && o < (int)sizeof(u->path) - 1) u->path[o++] = *s++;
    u->path[o] = 0;
    return u->host[0] != 0;
}

static void BuildUrl(const URL *u, char *out, size_t cap)
{
    int def = u->https ? 443 : 80;
    if (u->port == def) RtlFormat(out, cap, "%s://%s%s", u->https ? "https" : "http", u->host, u->path);
    else RtlFormat(out, cap, "%s://%s:%d%s", u->https ? "https" : "http", u->host, u->port, u->path);
}

static void NormalizePath(char *p)
{
    char out[MAX_URL];
    int o = 0;
    const char *s = p;
    const char *q = strchr(p, '?');
    int plen = q ? (int)(q - p) : (int)strlen(p);
    int i = 0;
    while (i < plen && o < MAX_URL - 2) {
        if (s[i] == '/' && i + 2 < plen + 1 && s[i + 1] == '.' && (i + 2 >= plen || s[i + 2] == '/')) { i += 2; if (i >= plen) out[o++] = '/'; continue; }
        if (s[i] == '/' && s[i + 1] == '.' && s[i + 2] == '.' && (i + 3 >= plen || s[i + 3] == '/')) {
            if (o > 0) o--;
            while (o > 0 && out[o - 1] != '/') o--;
            if (o > 0) o--;
            i += 3;
            if (i >= plen) out[o++] = '/';
            continue;
        }
        out[o++] = s[i++];
    }
    if (o == 0) out[o++] = '/';
    if (q) { int l = (int)strlen(q); if (o + l < MAX_URL) { memcpy(out + o, q, (size_t)l); o += l; } }
    out[o] = 0;
    strlcpy(p, out, MAX_URL);
}

/* Resolves href against base. Returns false for links that go nowhere (fragments, mailto:, javascript:). */
static bool Resolve(const char *base, const char *href, char *out, size_t cap)
{
    while (IsSpace(*href)) href++;
    if (!*href || *href == '#') return false;
    if (PrefixCase(href, (int)strlen(href), "mailto:") || PrefixCase(href, (int)strlen(href), "javascript:") ||
        PrefixCase(href, (int)strlen(href), "tel:") || PrefixCase(href, (int)strlen(href), "data:")) return false;
    URL b;
    if (PrefixCase(href, (int)strlen(href), "http://") || PrefixCase(href, (int)strlen(href), "https://")) {
        URL u;
        if (!ParseUrl(href, &u)) return false;
        NormalizePath(u.path);
        BuildUrl(&u, out, cap);
        return true;
    }
    if (!ParseUrl(base, &b)) return false;
    URL u = b;
    if (href[0] == '/' && href[1] == '/') {
        char tmp[MAX_URL];
        RtlFormat(tmp, sizeof(tmp), "%s:%s", b.https ? "https" : "http", href);
        if (!ParseUrl(tmp, &u)) return false;
    } else if (href[0] == '/') {
        strlcpy(u.path, href, sizeof(u.path));
    } else if (href[0] == '?') {
        char *q = strchr(u.path, '?');
        if (q) *q = 0;
        strlcat(u.path, href, sizeof(u.path));
    } else {
        char dir[MAX_URL];
        strlcpy(dir, b.path, sizeof(dir));
        char *q = strchr(dir, '?');
        if (q) *q = 0;
        char *sl = strrchr(dir, '/');
        if (sl) sl[1] = 0;
        RtlFormat(u.path, sizeof(u.path), "%s%s", dir, href);
    }
    char *hash = strchr(u.path, '#');
    if (hash) *hash = 0;
    NormalizePath(u.path);
    BuildUrl(&u, out, cap);
    return true;
}

/* ---- browser state ------------------------------------------------------------------------------- */

typedef struct HIST { char url[MAX_URL]; int scroll; } HIST;

static HIST History[MAX_HIST];
static int HistN, HistPos = -1;
static char Cur[MAX_URL];
static char UrlText[MAX_URL];
static bool UrlFocus, UrlSel;
static int HoverBtn = -1, HoverLink = -1;
static uint32_t Prev;
static char Status[160];
static bool Loading;

#define SetStatus(...) RtlFormat(Status, sizeof(Status), __VA_ARGS__)

static void SetTitle(void)
{
    char t[160];
    RtlFormat(t, sizeof(t), "%s - Browser", Title[0] ? Title : Cur);
    gui_set_title(Win, t);
}

static const char *HomeHtml =
    "<html><head><title>FlacOS Browser</title></head><body>"
    "<h1>Welcome to FlacOS</h1>"
    "<p>This is the FlacOS web browser. It speaks HTTP and HTTPS (TLS 1.2, X25519 + AES-GCM) over the e1000 "
    "network stack of the <b>static</b> kernel and renders a useful subset of HTML: headings, paragraphs, "
    "lists, links, preformatted text, a CSS subset (colours, fonts, alignment, backgrounds) and PNG, JPEG "
    "and GIF pictures. There is no JavaScript. HTTPS server certificates are checked against the Mozilla root "
    "store; a site with an invalid certificate is blocked unless you choose to continue.</p>"
    "<h2>Pages to try</h2>"
    "<ul>"
    "<li><a href=\"http://example.com/\">example.com</a> - the classic example page</li>"
    "<li><a href=\"http://info.cern.ch/\">info.cern.ch</a> - the first website, as it was</li>"
    "<li><a href=\"http://neverssl.com/\">neverssl.com</a> - a plain HTTP page that is easy to load</li>"
    "<li><a href=\"http://httpforever.com/\">httpforever.com</a> - more plain HTTP</li>"
    "<li><a href=\"http://textfiles.com/\">textfiles.com</a> - old text files</li>"
    "<li><a href=\"https://example.com/\">https://example.com</a> - the same page over TLS</li>"
    "<li><a href=\"https://en.wikipedia.org/wiki/Special:Random\">Wikipedia</a> - a random article over HTTPS</li>"
    "</ul>"
    "<h2>Keys</h2>"
    "<ul><li>Ctrl+L - address bar</li><li>F5 - reload</li><li>Alt+Left / Backspace - back</li>"
    "<li>Up, Down, PgUp, PgDn, Home, End, mouse wheel - scroll</li></ul>"
    "<hr><p>Type an address such as <code>example.com</code> in the bar above and press Enter.</p>"
    "</body></html>";

static void ShowHtml(const char *html, int n)
{
    if (html != PageHtml) {
        char *copy = realloc(PageHtml, (size_t)n + 1);
        if (copy) { memcpy(copy, html, (size_t)n); copy[n] = 0; PageHtml = copy; PageHtmlLen = n; }
        else PageHtmlLen = 0;
    }
    ParseHtml(html, n);
    Relayout();
    Scroll = Target = 0;
    HoverLink = -1;
    SetTitle();
}

static void ShowPlain(const char *text, int n)
{
    ParseReset();
    Pre = 1;
    Text(text, n);
    FlushWord();
    Relayout();
    Scroll = Target = 0;
    HoverLink = -1;
    SetTitle();
}

static void ShowError(const char *head, const char *detail, const char *url)
{
    char html[1024], esc[MAX_URL];
    int o = 0;
    for (const char *p = url; *p && o < (int)sizeof(esc) - 6; p++) {
        if (*p == '<') { memcpy(esc + o, "&lt;", 4); o += 4; }
        else if (*p == '&') { memcpy(esc + o, "&amp;", 5); o += 5; }
        else esc[o++] = *p;
    }
    esc[o] = 0;
    RtlFormat(html, sizeof(html),
              "<html><head><title>%s</title></head><body><h1>%s</h1><p>%s</p><p><code>%s</code></p>"
              "<p><a href=\"about:home\">Go to the start page</a></p>%s</body></html>", head, head, detail, esc,
              FailedHost[0] && !strcmp(head, "Your connection is not private")
                  ? "<p><a href=\"about:trust\">Continue anyway (not safe)</a> - only for sites you know and trust.</p>" : "");
    ShowHtml(html, (int)strlen(html));
    Loading = false;
    SetStatus("%s", head);
}

/* ---- network ------------------------------------------------------------------------------------- */

enum { JOB_NONE, JOB_PAGE, JOB_CSS, JOB_IMG };
static int JobKind = JOB_NONE, JobIdx;

static int Sock = -1;
static TLS *Tls;                    /* set while an https:// resource is being fetched */
static uint8_t *Buf;
static size_t BufLen, BufCap;
static int HdrEnd;                 /* offset of the body, 0 until the headers are complete */
static int Redirects;
static uint64_t LastData;

static void CloseSock(void)
{
    if (Tls) tls_close(Tls);
    Tls = 0;
    if (Sock >= 0) u_sclose(Sock);
    Sock = -1;
}

/* Stops everything: the running transfer and the queued style sheets and pictures. */
static void AbortLoad(void)
{
    CloseSock();
    JobKind = JOB_NONE;
    for (int i = 0; i < NCssLinks; i++) if (CssLinkState[i] <= 1) CssLinkState[i] = 3;
    for (int i = 0; i < NPics; i++) if (Pics[i].state <= 1) Pics[i].state = 3;
    CssDirty = false;
    Loading = false;
}

static void SubresReset(void)
{
    for (int i = 0; i < NPics; i++) img_free(&Pics[i].img);
    memset(Pics, 0, sizeof(PIC) * MAX_PICS);                       /* items of the page still on screen must not find a stale picture */
    NPics = 0; PicBytes = 0; NCssLinks = 0;
    CssN = CssExtN = 0; CssSorted = 0; CssDirty = false;
}

static int FindHeaderEnd(void)
{
    for (size_t i = 3; i < BufLen; i++)
        if (Buf[i] == '\n' && Buf[i - 1] == '\r' && Buf[i - 2] == '\n' && Buf[i - 3] == '\r') return (int)i + 1;
    return 0;
}

/* Value of a response header (case-insensitive name incl. colon), or false. */
static bool HeaderGet(const char *name, char *out, int cap)
{
    int nl = (int)strlen(name);
    int i = 0;
    while (i < HdrEnd) {
        int e = i;
        while (e < HdrEnd && Buf[e] != '\r') e++;
        if (e - i > nl && PrefixCase((const char *)Buf + i, e - i, name)) {
            int j = i + nl;
            while (j < e && (Buf[j] == ' ' || Buf[j] == '\t')) j++;
            int o = 0;
            while (j < e && o < cap - 1) out[o++] = (char)Buf[j++];
            out[o] = 0;
            return true;
        }
        i = e + 2;
    }
    return false;
}

static int ParseInt(const char *s)
{
    int v = 0;
    while (*s == ' ') s++;
    while (*s >= '0' && *s <= '9') v = v * 10 + (*s++ - '0');
    return v;
}

static void StartLoad(const char *url);
static void BeginFetch(const char *url);
static void NextJob(void);
static void Relayout(void);

/* A transfer ended (or failed): the next queued style sheet or picture starts, or the page is done. */
static void JobDone(void)
{
    CloseSock();
    JobKind = JOB_NONE;
    NextJob();
}

/* An error: for the page it becomes an error page, for a style sheet or picture the resource is just skipped. */
static void FetchFail(const char *head, const char *detail, const char *url)
{
    CloseSock();
    if (JobKind == JOB_PAGE) { JobKind = JOB_NONE; ShowError(head, detail, url); return; }
    if (JobKind == JOB_CSS) CssLinkState[JobIdx] = 3;
    else if (JobKind == JOB_IMG) Pics[JobIdx].state = 3;
    JobDone();
}

static void Refetch(const char *url)
{
    if (JobKind == JOB_PAGE) StartLoad(url);
    else BeginFetch(url);
}

static void RebuildPage(void)
{
    if (!PageHtml || !PageHtmlLen) return;
    int keep = Target;
    ParseHtml(PageHtml, PageHtmlLen);
    Relayout();
    Target = keep;
    ClampScroll();
    Scroll = Target;
    SetTitle();
}

/* A picture arrived: decode it (shrinking very wide ones) and lay the page out again. */
static void PictureLoaded(int idx, const uint8_t *data, size_t n, int status)
{
    PIC *pc = &Pics[idx];
    IMG im;
    pc->state = 3;
    if (status >= 200 && status < 300 && PicBytes < PIC_BUDGET && img_decode(data, n, &im)) {
        if (im.w > PIC_MAX_W) {
            IMG sm;
            if (img_scale_down(&im, PIC_MAX_W, im.h * PIC_MAX_W / im.w, &sm)) { img_free(&im); im = sm; }
        }
        pc->alpha = false;
        for (size_t i = 0; i < (size_t)im.w * (size_t)im.h; i++) if ((im.px[i] >> 24) != 255) { pc->alpha = true; break; }
        pc->img = im;
        pc->state = 2;
        PicBytes += (size_t)im.w * (size_t)im.h * 4;
        int keep = Target;
        Relayout();
        Target = keep;
        ClampScroll();
    }
}

static void StartJob(int kind, int idx, const char *url)
{
    JobKind = kind;
    JobIdx = idx;
    Redirects = 0;
    BeginFetch(url);
}

static void NextJob(void)
{
    for (int i = 0; i < NCssLinks; i++)
        if (CssLinkState[i] == 0) { CssLinkState[i] = 1; SetStatus("Loading style sheet %d of %d...", i + 1, NCssLinks); StartJob(JOB_CSS, i, CssLinkUrl[i]); return; }
    if (CssDirty) { CssDirty = false; RebuildPage(); }
    for (int i = 0; i < NPics; i++)
        if (Pics[i].used && Pics[i].state == 0) {
            int total = 0, done = 0;
            for (int k = 0; k < NPics; k++) if (Pics[k].used) { total++; if (Pics[k].state >= 2) done++; }
            Pics[i].state = 1;
            SetStatus("Loading images... %d of %d", done + 1, total);
            StartJob(JOB_IMG, i, Pics[i].url);
            return;
        }
    Loading = false;
    int imgs = 0;
    for (int k = 0; k < NPics; k++) if (Pics[k].state == 2) imgs++;
    if (NPics || NCssLinks) SetStatus("Done  -  %d image(s), %d style sheet(s)", imgs, NCssLinks);
}

static void Finish(void)
{
    CloseSock();
    if (!HdrEnd) HdrEnd = FindHeaderEnd();
    if (!HdrEnd) { FetchFail("Invalid response", "The server did not send a valid HTTP response.", Cur); return; }

    int status = 0;
    if (BufLen > 12 && !strncmp((char *)Buf, "HTTP/", 5)) status = ParseInt((char *)Buf + 9);

    char val[MAX_URL];
    if ((status == 301 || status == 302 || status == 303 || status == 307 || status == 308) && HeaderGet("location:", val, sizeof(val))) {
        char next[MAX_URL];
        const char *base = JobKind == JOB_PAGE ? Cur : JobKind == JOB_CSS ? CssLinkUrl[JobIdx] : Pics[JobIdx].url;
        if (Redirects++ < 6 && Resolve(base, val, next, sizeof(next))) {
            if (JobKind == JOB_PAGE && HistPos >= 0) strlcpy(History[HistPos].url, next, sizeof(History[0].url));
            else if (JobKind == JOB_CSS) strlcpy(CssLinkUrl[JobIdx], next, MAX_URL);
            else if (JobKind == JOB_IMG) strlcpy(Pics[JobIdx].url, next, MAX_URL);
            Refetch(next);
            return;
        }
        FetchFail("Too many redirects", "The page keeps redirecting.", Cur);
        return;
    }

    /* body (chunked or plain) */
    uint8_t *body = Buf + HdrEnd;
    size_t blen = BufLen - (size_t)HdrEnd;
    char te[64] = "";
    HeaderGet("transfer-encoding:", te, sizeof(te));
    if (PrefixCase(te, (int)strlen(te), "chunked")) {
        size_t o = 0, i = 0;
        while (i < blen) {
            size_t sz = 0;
            while (i < blen && Buf[HdrEnd + i] != '\r' && Buf[HdrEnd + i] != ';') {
                char c = (char)Lc((char)Buf[HdrEnd + i]);
                int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
                if (d >= 0) sz = sz * 16 + (size_t)d;
                i++;
            }
            while (i < blen && Buf[HdrEnd + i] != '\n') i++;
            i++;
            if (sz == 0 || i >= blen) break;
            if (i + sz > blen) sz = blen - i;
            memmove(body + o, body + i, sz);
            o += sz;
            i += sz + 2;
        }
        blen = o;
    }

    if (JobKind == JOB_CSS) {                                      /* an external style sheet: its rules go before the page's own */
        if (status >= 200 && status < 300) {
            CssN = CssExtN;
            CssParse((const char *)body, (int)blen);
            CssExtN = CssN;
            CssLinkState[JobIdx] = 2;
            CssDirty = true;
        } else CssLinkState[JobIdx] = 3;
        JobDone();
        return;
    }
    if (JobKind == JOB_IMG) { PictureLoaded(JobIdx, body, blen, status); JobDone(); return; }

    char ctype[96] = "text/html";
    HeaderGet("content-type:", ctype, sizeof(ctype));
    bool html = PrefixCase(ctype, (int)strlen(ctype), "text/html") || PrefixCase(ctype, (int)strlen(ctype), "application/xhtml");
    bool plain = PrefixCase(ctype, (int)strlen(ctype), "text/");
    bool latin = false;
    for (char *p = ctype; *p; p++) *p = Lc(*p);
    if (strstr(ctype, "iso-8859-1") || strstr(ctype, "windows-125")) latin = true;

    if (latin) {                                                   /* widen Latin-1 to UTF-8 so the renderer sees one encoding */
        uint8_t *w = malloc(blen * 2 + 1);
        if (w) {
            size_t o = 0;
            for (size_t i = 0; i < blen; i++) {
                if (body[i] < 0x80) w[o++] = body[i];
                else { w[o++] = (uint8_t)(0xC0 | (body[i] >> 6)); w[o++] = (uint8_t)(0x80 | (body[i] & 0x3F)); }
            }
            free(Buf);
            Buf = w; BufCap = blen * 2 + 1; body = Buf; blen = o;
        }
    }

    strlcpy(BaseUrl, Cur, sizeof(BaseUrl));
    JobKind = JOB_NONE;
    if (html || (plain && blen > 15 && strstr((char *)body, "<html")) ) ShowHtml((char *)body, (int)blen);
    else if (plain) ShowPlain((char *)body, (int)blen);
    else {
        char d[160];
        RtlFormat(d, sizeof(d), "This browser cannot display content of type %s (%d bytes).", ctype, (int)blen);
        ShowError("Cannot display this content", d, Cur);
    }
    if (HistPos >= 0 && History[HistPos].scroll) { Target = Scroll = History[HistPos].scroll; ClampScroll(); Scroll = Target; }
    if (!Title[0]) {
        URL u;
        if (ParseUrl(Cur, &u)) strlcpy(Title, u.host, sizeof(Title));
        SetTitle();
    }
    SetStatus("Done (%d bytes)%s", (int)BufLen, status >= 400 ? "  -  server answered with an error" : "");
    Loading = true;
    NextJob();                                                     /* style sheets and pictures; clears Loading when there are none */
}

static void Draw(void);

/* Opens the connection for the current job (page, style sheet or picture) and sends the request. */
static void BeginFetch(const char *url)
{
    bool page = JobKind == JOB_PAGE;
    URL u;
    if (!ParseUrl(url, &u)) { FetchFail("Invalid address", "Only http:// and https:// addresses can be opened.", url); return; }
    if (page) { SetStatus("Resolving %s...", u.host); Draw(); }
    uint32_t ip = 0;
    if (u_resolve(u.host, &ip) < 0) {
        FetchFail("Cannot find the server", "The host name could not be resolved. Check the address and the network connection.", url);
        return;
    }
    if (page) { SetStatus("Connecting to %s...", u.host); Draw(); }
    Sock = u_connect(ip, u.port);
    if (Sock < 0) { FetchFail("Cannot connect", "The server did not accept the connection.", url); return; }
    if (u.https) {
        if (page) { SetStatus("Securing the connection to %s...", u.host); Draw(); }
        Tls = tls_connect_opt(Sock, u.host, !strcmp(u.host, InsecureHost) ? TLS_INSECURE : 0);
        if (!Tls) {
            char d[260];
            if (tls_cert_failure() && page) {                       /* offer to go on anyway */
                strlcpy(FailedHost, u.host, sizeof(FailedHost));
                RtlFormat(d, sizeof(d), "The identity of %s could not be verified: %s. Someone may be pretending to be this site.", u.host, tls_error());
                FetchFail("Your connection is not private", d, url);
            } else {
                RtlFormat(d, sizeof(d), "The TLS handshake failed: %s.", tls_error());
                FetchFail("Secure connection failed", d, url);
            }
            return;
        }
        if (page) PageVerified = tls_verified(Tls);
    }

    const char *accept = page ? "text/html,text/plain;q=0.9,*/*;q=0.5" : JobKind == JOB_CSS ? "text/css,*/*;q=0.1" : "image/png,image/jpeg,image/gif,image/*;q=0.5,*/*;q=0.1";
    char req[MAX_URL + 500];
    int n = RtlFormat(req, sizeof(req),
                      "GET %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: Mozilla/5.0 (FlacOS) FlacBrowser/0.2\r\n"
                      "Accept: %s\r\nAccept-Encoding: identity\r\n"
                      "Accept-Language: en\r\nConnection: close\r\n\r\n", u.path, u.host, accept);
    if ((Tls ? tls_send(Tls, req, (size_t)n) : u_send(Sock, req, (size_t)n)) < 0) { FetchFail("Connection lost", "The request could not be sent.", url); return; }
    BufLen = 0; HdrEnd = 0;
    LastData = u_ticks();
    if (page) SetStatus("Waiting for %s...", u.host);
}

static void StartLoad(const char *url)
{
    AbortLoad();
    SubresReset();
    strlcpy(Cur, url, sizeof(Cur));
    strlcpy(UrlText, url, sizeof(UrlText));
    UrlSel = false;
    if (!strcmp(url, "about:home")) {
        strlcpy(Cur, "about:home", sizeof(Cur));
        strlcpy(UrlText, "about:home", sizeof(UrlText));
        ShowHtml(HomeHtml, (int)strlen(HomeHtml));
        SetStatus("Start page");
        return;
    }
    URL u;
    if (!ParseUrl(url, &u)) { ShowError("Invalid address", "Only http:// and https:// addresses can be opened.", url); return; }
    Loading = true;
    JobKind = JOB_PAGE;
    JobIdx = 0;
    PageVerified = false;
    BeginFetch(url);
}

static void Step(void)
{
    if (Sock < 0) return;
    if (!Buf) { BufCap = 64 * 1024; Buf = malloc(BufCap); if (!Buf) { FetchFail("Out of memory", "", Cur); return; } }
    uint8_t tmp[4096];
    for (int rounds = 0; rounds < 24; rounds++) {
        long n = Tls ? tls_recv(Tls, tmp, sizeof(tmp), rounds ? 0 : 10) : u_recv(Sock, tmp, sizeof(tmp), rounds ? 0 : 10);
        if (n > 0) {
            if (BufLen + (size_t)n + 1 > BufCap) {
                size_t nc = BufCap * 2;
                if (nc > MAX_BODY + 65536) { Finish(); return; }
                uint8_t *nb = realloc(Buf, nc);
                if (!nb) { Finish(); return; }
                Buf = nb; BufCap = nc;
            }
            memcpy(Buf + BufLen, tmp, (size_t)n);
            BufLen += (size_t)n;
            Buf[BufLen] = 0;
            LastData = u_ticks();
            if (!HdrEnd) HdrEnd = FindHeaderEnd();
            if (HdrEnd) {
                char cl[24];
                char te[32] = "";
                HeaderGet("transfer-encoding:", te, sizeof(te));
                if (!te[0] && HeaderGet("content-length:", cl, sizeof(cl)) && BufLen - (size_t)HdrEnd >= (size_t)ParseInt(cl)) { Finish(); return; }
                if (PrefixCase(te, (int)strlen(te), "chunked") && BufLen >= 5 && !memcmp(Buf + BufLen - 5, "0\r\n\r\n", 5)) { Finish(); return; }
            }
            if (JobKind == JOB_PAGE) SetStatus("Receiving data... %d KB", (int)(BufLen / 1024));
        } else if (n == 0) { Finish(); return; }
        else if (n == ST_END) {
            if (u_ticks() - LastData > 20000) {
                if (BufLen) Finish(); else FetchFail("The server took too long to respond", "No data arrived for 20 seconds.", Cur);
            }
            return;
        } else {
            if (BufLen) Finish(); else FetchFail("Connection error", "The connection was lost.", Cur);
            return;
        }
    }
}

/* ---- navigation ---------------------------------------------------------------------------------- */

static void Go(const char *input, bool push)
{
    char url[MAX_URL];
    int o = 0;
    while (IsSpace(*input)) input++;
    for (; *input && o < (int)sizeof(url) - 2; input++) url[o++] = *input;
    while (o > 0 && IsSpace(url[o - 1])) o--;
    url[o] = 0;
    if (!o) return;
    if (strncmp(url, "about:", 6) && !strstr(url, "://")) {
        char tmp[MAX_URL];
        RtlFormat(tmp, sizeof(tmp), "http://%s", url);
        strlcpy(url, tmp, sizeof(url));
    }
    URL u;
    if (ParseUrl(url, &u)) { NormalizePath(u.path); BuildUrl(&u, url, sizeof(url)); }

    if (!strcmp(url, "about:trust")) {                       /* "continue anyway" after a certificate error */
        if (FailedHost[0] && HistPos >= 0) {
            strlcpy(InsecureHost, FailedHost, sizeof(InsecureHost));
            FailedHost[0] = 0;
            Redirects = 0;
            StartLoad(History[HistPos].url);
        }
        return;
    }
    if (push) {
        if (HistPos >= 0) History[HistPos].scroll = Target;
        HistN = HistPos + 1;
        if (HistN >= MAX_HIST) { memmove(&History[0], &History[1], sizeof(HIST) * (MAX_HIST - 1)); HistN = MAX_HIST - 1; }
        strlcpy(History[HistN].url, url, sizeof(History[0].url));
        History[HistN].scroll = 0;
        HistPos = HistN++;
    }
    Redirects = 0;
    UrlFocus = false;
    StartLoad(url);
}

static void Back(void)
{
    if (HistPos <= 0) return;
    History[HistPos].scroll = Target;
    HistPos--;
    Redirects = 0;
    StartLoad(History[HistPos].url);
}

static void Forward(void)
{
    if (HistPos + 1 >= HistN) return;
    History[HistPos].scroll = Target;
    HistPos++;
    Redirects = 0;
    StartLoad(History[HistPos].url);
}

static void Reload(void)
{
    if (Loading) { AbortLoad(); SetStatus("Stopped"); return; }
    if (HistPos >= 0) { History[HistPos].scroll = Target; Redirects = 0; StartLoad(History[HistPos].url); }
}

/* ---- drawing ------------------------------------------------------------------------------------- */

static const char *LinkUrl(int link, char *out, size_t cap)
{
    if (link < 0) return 0;
    if (!Resolve(BaseUrl, Pool + LinkOff[link], out, cap)) {
        strlcpy(out, Pool + LinkOff[link], cap);
    }
    return out;
}

static int PageTop(void) { return TOP_H + 8; }

static uint32_t DefaultText(void)
{
    if (!PageBg) return Th.text;
    int lum = (int)((PageBg >> 16 & 255) * 30 + (PageBg >> 8 & 255) * 59 + (PageBg & 255) * 11) / 100;
    return lum >= 128 ? 0x202020 : 0xE8E8E8;
}

static int XMap[4096];

/* Draws a decoded picture scaled to w x h at (x, y), clipped to the page view. */
static void DrawPicture(CANVAS *c, const PIC *pc, int x, int y, int w, int h)
{
    int vt = TOP_H, vb = TOP_H + ViewH();
    if (w > 4096) w = 4096;
    int sw = pc->img.w, sh = pc->img.h;
    for (int dx = 0; dx < w; dx++) XMap[dx] = (int)((int64_t)dx * sw / w);
    for (int dy = 0; dy < h; dy++) {
        int py = y + dy;
        if (py < vt || py >= vb || py >= c->h) continue;
        const uint32_t *srow = pc->img.px + (size_t)((int64_t)dy * sh / h) * (size_t)sw;
        uint32_t *drow = c->px + (size_t)py * (size_t)c->stride;
        int x0 = x < 0 ? -x : 0, x1 = x + w > c->w ? c->w - x : w;
        if (!pc->alpha && w == sw) {
            for (int dx = x0; dx < x1; dx++) drow[x + dx] = srow[dx] & 0xFFFFFF;
        } else if (!pc->alpha) {
            for (int dx = x0; dx < x1; dx++) drow[x + dx] = srow[XMap[dx]] & 0xFFFFFF;
        } else {
            for (int dx = x0; dx < x1; dx++) {
                uint32_t s = srow[XMap[dx]];
                int a = (int)(s >> 24);
                if (a == 255) drow[x + dx] = s & 0xFFFFFF;
                else if (a) drow[x + dx] = gfx_blend(drow[x + dx], s & 0xFFFFFF, a);
            }
        }
    }
}

static void DrawPage(CANVAS *c)
{
    int vh = ViewH();
    int left = PageLeft();
    int py = PageTop() - Scroll;
    uint32_t hi = Th.accent, dflt = DefaultText();
    for (int r = 0; r < NRects; r++) {                       /* CSS backgrounds sit under the text */
        int y = py + Rects[r].y;
        if (y + Rects[r].h < TOP_H || y > TOP_H + vh) continue;
        gfx_fill(c, left + Rects[r].x, y, Rects[r].w, Rects[r].h, Rects[r].color & 0xFFFFFF);
    }
    for (int b = 0; b < NBoxes; b++) {
        BOX *bx = &Boxes[b];
        int y = py + bx->y;
        if (y + bx->h < TOP_H || y > TOP_H + vh + 8) continue;
        ITEM *it = &Items[bx->item];
        int x = left + bx->x;
        if (it->kind == K_HR) { gfx_fill(c, x, y, bx->w, 1, PageBg ? 0xC0C0C0 : Th.border); continue; }
        if (it->kind == K_BULLET) { gfx_text_f(c, gfx_font(FONT_UI), x, y + 2, Pool + it->off, it->color ? it->color & 0xFFFFFF : dflt, 255); continue; }
        if (it->kind == K_IMG) {
            const PIC *pc = it->img >= 0 && it->img < NPics ? &Pics[it->img] : 0;
            if (pc && pc->state == 2 && pc->img.px) DrawPicture(c, pc, x, y, bx->w, bx->h);
            else {
                if (it->iw && it->ih) gfx_rect(c, x, y, bx->w, bx->h, Th.border);
                if (it->off != 0xFFFFFFFFu) gfx_text_f(c, gfx_font(FONT_UI), x + 2, y + 3, Pool + it->off, Th.text3, 255);
            }
            if (it->link >= 0 && it->link == HoverLink) gfx_rect(c, x, y, bx->w, bx->h, Th.accent_hover);
            continue;
        }
        if (it->kind != K_WORD) continue;
        const char *t = Pool + it->off;
        bool link = it->link >= 0;
        bool hover = link && it->link == HoverLink;
        uint32_t own = it->color ? it->color & 0xFFFFFF : 0;
        uint32_t col = link ? (hover ? Th.accent_hover : own ? own : hi) : own ? own : dflt;
        if (it->style & S_MONO) {
            if (!link && !own) col = PageBg ? dflt : Th.text2;
            gfx_text(c, x, y + 3, t, col, -1);
        } else {
            FONT *f = ItemFont(it);
            gfx_text_f(c, f, x, y + 3, t, col, 255);
        }
        if (link && !(it->style & S_NOUL)) {                 /* underline, bridging the gap to the next word of the same link */
            int uw = bx->w;
            if (b + 1 < NBoxes && Items[Boxes[b + 1].item].link == it->link && Boxes[b + 1].y == bx->y && Boxes[b + 1].x > bx->x)
                uw = Boxes[b + 1].x - bx->x;
            gfx_fill_a(c, x, y + bx->h - 2, uw, 1, col, hover ? 255 : 120);
        }
    }
}

static const int BtnX[4] = { 8, 46, 84, 122 };

static void DrawToolbar(CANVAS *c)
{
    FONT *f = gfx_font(FONT_UI), *fs = gfx_font(FONT_UI_S);
    gfx_fill(c, 0, 0, Win->w, TOP_H, Th.bg);
    gfx_hline(c, 0, TOP_H - 1, Win->w, Th.border);
    int icons[4] = { ICON_ARROW_L, ICON_ARROW_R, Loading ? ICON_CLOSE : ICON_RELOAD, ICON_HOME };
    bool enabled[4] = { HistPos > 0, HistPos + 1 < HistN, true, true };
    for (int i = 0; i < 4; i++) {
        if (HoverBtn == i && enabled[i]) gfx_round_fill(c, BtnX[i], 8, 34, 32, 4, Th.hover, 255);
        ui_icon(c, icons[i], BtnX[i] + 17, 24, 18, enabled[i] ? Th.text : Th.text3);
    }
    int fx = 164, fw = Win->w - fx - 12;
    gfx_round_fill(c, fx, 7, fw, 34, 17, Th.surface, 255);
    gfx_round_outline(c, fx, 7, fw, 34, 17, UrlFocus ? Th.accent : Th.border, 255);
    ui_icon(c, ICON_G_GLOBE, fx + 20, 24, 16, Th.text2);
    int tx = fx + 38, tw = fw - 54;
    bool plain = !strncmp(Cur, "http://", 7), tls = !strncmp(Cur, "https://", 8);
    if (!UrlFocus && (plain || tls)) {         /* plain HTTP is unencrypted; HTTPS here is encrypted but the server is not verified */
        const char *tag = plain ? "Not secure" : PageVerified ? "Secure" : "Encrypted, not verified";
        int cw = gfx_text_wf(fs, tag);
        gfx_text_f(c, fs, tx, 24 - font_height(fs) / 2, tag, Th.text3, 255);
        gfx_vline(c, tx + cw + 8, 14, 20, Th.border);
        tx += cw + 18; tw -= cw + 18;
    }
    if (UrlSel && UrlFocus) {
        int w = gfx_text_wf(f, UrlText);
        if (w > tw) w = tw;
        gfx_round_fill(c, tx - 2, 13, w + 4, 22, 3, Th.accent, 90);
    }
    const char *show = UrlText;
    char fit[MAX_URL];
    if (gfx_text_wf(f, show) > tw) {                         /* keep the end visible while typing, the start otherwise */
        if (UrlFocus) {
            size_t l = strlen(UrlText), s = 0;
            while (s < l && gfx_text_wf(f, UrlText + s) > tw) s++;
            show = UrlText + s;
        } else { gfx_text_fit(f, UrlText, tw, fit, sizeof(fit)); show = fit; }
    }
    int adv = gfx_text_f(c, f, tx, 24 - font_height(f) / 2, show, Th.text, 255);
    if (UrlFocus && !UrlSel) gfx_fill(c, tx + (adv > 0 && adv < tw ? adv : gfx_text_wf(f, show)) + 1, 14, 2, 20, Th.accent);

    if (Loading) {                                             /* indeterminate progress bar */
        int span = Win->w / 3;
        int pos = (int)((u_ticks() * 2) % (uint64_t)(Win->w + span)) - span;
        gfx_fill(c, 0, TOP_H - 3, Win->w, 2, Th.layer);
        int x0 = pos < 0 ? 0 : pos, x1 = pos + span > Win->w ? Win->w : pos + span;
        if (x1 > x0) gfx_fill(c, x0, TOP_H - 3, x1 - x0, 2, Th.accent);
    }
}

static void DrawStatus(CANVAS *c)
{
    FONT *fs = gfx_font(FONT_UI_S);
    gfx_fill(c, 0, Win->h - STATUS_H, Win->w, STATUS_H, Th.bg);
    gfx_hline(c, 0, Win->h - STATUS_H, Win->w, Th.border);
    char buf[MAX_URL], fit[MAX_URL];
    const char *s = Status;
    if (HoverLink >= 0 && LinkUrl(HoverLink, buf, sizeof(buf))) s = buf;
    gfx_text_fit(fs, s, Win->w - 28, fit, sizeof(fit));
    gfx_text_f(c, fs, 14, Win->h - STATUS_H + (STATUS_H - font_height(fs)) / 2, fit, Th.text2, 255);
}

static void Draw(void)
{
    CANVAS *c = &Win->cv;
    gfx_fill(c, 0, 0, Win->w, Win->h, PageBg ? PageBg & 0xFFFFFF : Th.surface);
    DrawPage(c);
    DrawToolbar(c);
    DrawStatus(c);
    ui_scrollbar(c, Win->w - 8, TOP_H + 4, ViewH() - 8, Scroll, ViewH(), DocH + 24);
    gui_present_all(Win);
}

/* ---- input --------------------------------------------------------------------------------------- */

static int LinkAt(int mx, int my)
{
    int left = PageLeft(), py = PageTop() - Scroll;
    if (my < TOP_H || my >= Win->h - STATUS_H) return -1;
    for (int b = 0; b < NBoxes; b++) {
        BOX *bx = &Boxes[b];
        ITEM *it = &Items[bx->item];
        if ((it->kind != K_WORD && it->kind != K_IMG) || it->link < 0) continue;
        int x = left + bx->x, y = py + bx->y;
        if (mx >= x && mx < x + bx->w && my >= y && my < y + bx->h) return it->link;
    }
    return -1;
}

static void UrlKey(int k, uint32_t mods)
{
    size_t l = strlen(UrlText);
    if (k == '\n' || k == '\r') { Go(UrlText, true); return; }
    if (k == 27) { UrlFocus = false; strlcpy(UrlText, Cur, sizeof(UrlText)); return; }
    if (mods & 2) { if (k == 1) UrlSel = true; return; }                  /* Ctrl+A */
    if (k == '\b') {
        if (UrlSel) { UrlText[0] = 0; UrlSel = false; return; }
        while (l > 0 && ((uint8_t)UrlText[l - 1] & 0xC0) == 0x80) l--;      /* drop one whole UTF-8 character */
        if (l > 0) UrlText[l - 1] = 0;
        return;
    }
    if (k == ABI_KEY_DELETE) { UrlText[0] = 0; UrlSel = false; return; }
    if (k >= 0x20 && k < 0x10000) {
        if (UrlSel) { UrlText[0] = 0; l = 0; UrlSel = false; }
        char enc[4];
        int n = utf8_encode((uint32_t)k, enc);
        if (l + (size_t)n < sizeof(UrlText) - 1) { memcpy(UrlText + l, enc, (size_t)n); UrlText[l + (size_t)n] = 0; }
    }
}

static void PageKey(int k, uint32_t mods)
{
    int vh = ViewH();
    if ((mods & 2) && k == 12) { UrlFocus = true; UrlSel = true; return; }          /* Ctrl+L */
    if ((mods & 2) && k == 18) { Reload(); return; }                                /* Ctrl+R */
    if (k == ABI_KEY_F1 + 4) { Reload(); return; }
    if ((mods & 4) && k == ABI_KEY_LEFT) { Back(); return; }
    if ((mods & 4) && k == ABI_KEY_RIGHT) { Forward(); return; }
    if (k == 27) { if (Loading) Reload(); return; }
    if (k == '\b') { Back(); return; }
    if (k == ABI_KEY_DOWN) Target += 60;
    else if (k == ABI_KEY_UP) Target -= 60;
    else if (k == ABI_KEY_PGDN || k == ' ') Target += vh - 50;
    else if (k == ABI_KEY_PGUP) Target -= vh - 50;
    else if (k == ABI_KEY_HOME) Target = 0;
    else if (k == ABI_KEY_END) Target = MaxScroll();
    else if (k == '/' || k == 'l' ) { }
    ClampScroll();
}

static void MouseEvent(const GUI_EVENT *ev)
{
    HoverBtn = -1;
    if (ev->y < TOP_H) for (int i = 0; i < 4; i++) if (ev->x >= BtnX[i] && ev->x < BtnX[i] + 34 && ev->y >= 8 && ev->y < 40) HoverBtn = i;
    HoverLink = LinkAt(ev->x, ev->y);
    if (ev->wheel) { Target -= ev->wheel * 72; ClampScroll(); }
    if ((ev->buttons & 1) && !(Prev & 1)) {
        if (ev->y < TOP_H) {
            if (HoverBtn == 0) Back();
            else if (HoverBtn == 1) Forward();
            else if (HoverBtn == 2) Reload();
            else if (HoverBtn == 3) Go("about:home", true);
            else if (ev->x >= 164 && ev->y >= 7 && ev->y < 41) { UrlFocus = true; UrlSel = true; }
            else UrlFocus = false;
        } else {
            UrlFocus = false;
            if (HoverLink >= 0) {
                char u[MAX_URL];
                if (Resolve(BaseUrl, Pool + LinkOff[HoverLink], u, sizeof(u))) Go(u, true);
                else if (!strncmp(Pool + LinkOff[HoverLink], "about:", 6)) Go(Pool + LinkOff[HoverLink], true);
            }
        }
    }
    Prev = ev->buttons;
}

int main(const char *args)
{
    Items = calloc(MAX_ITEMS, sizeof(ITEM));
    Boxes = calloc(MAX_ITEMS + 2000, sizeof(BOX));
    PoolCap = 4 * 1024 * 1024;
    Pool = malloc(PoolCap);
    CssRules = calloc(CSS_MAX_RULES, sizeof(CRULE));
    Pics = calloc(MAX_PICS, sizeof(PIC));
    if (!Items || !Boxes || !Pool || !CssRules || !Pics) return 1;
    Win = gui_create(980, 660, "Browser");
    if (!Win) return 1;
    gui_set_icon(Win, ICON_BROWSER);
    gui_set_min_size(Win, 420, 260);

    if (args && args[0]) Go(args, true);
    else Go("about:home", true);
    Draw();

    for (;;) {
        GUI_EVENT ev;
        bool busy = Loading || Scroll != Target;
        int got = gui_next(Win, &ev, busy ? 0 : 600);
        if (got) {
            if (ev.type == EV_CLOSE) break;
            if (ev.type == EV_RESIZE) { Relayout(); ClampScroll(); }
            else if (ev.type == EV_KEY) { if (UrlFocus) UrlKey(ev.code, ev.mods); else PageKey(ev.code, ev.mods); }
            else if (ev.type == EV_MOUSE) MouseEvent(&ev);
        }
        if (Sock >= 0) Step();
        if (Scroll != Target) {                                  /* eased scrolling */
            int d = Target - Scroll;
            int step = d * 38 / 100;
            if (step == 0) step = d > 0 ? 1 : -1;
            Scroll += step;
            if ((d > 0 && Scroll > Target) || (d < 0 && Scroll < Target)) Scroll = Target;
        }
        Draw();
        if (!Loading && Scroll != Target) u_sleep(6);
    }
    AbortLoad();
    gui_destroy(Win);
    return 0;
}
