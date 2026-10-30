/*
 * NetSurf for FlacOS: the frontend. NetSurf (the browser engine: HTML5 parsing, CSS, layout, images) runs as a
 * Linux program on the Linux ABI layer; this file provides what a NetSurf frontend must: a window with a page
 * area, plotters that draw into it, font metrics, bitmaps, timers, and the main loop. The FlacOS side (the window,
 * fonts, network) is in vgui.c; this file never includes a FlacOS header.
 */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "utils/config.h"
#include "utils/errors.h"
#include "utils/log.h"
#include "utils/messages.h"
#include "utils/filepath.h"
#include "utils/file.h"
#include "utils/nsoption.h"
#include "utils/nsurl.h"
#include "netsurf/bitmap.h"
#include "netsurf/browser_window.h"
#include "netsurf/browser.h"
#include "netsurf/content.h"
#include "netsurf/fetch.h"
#include "netsurf/keypress.h"
#include "netsurf/layout.h"
#include "netsurf/misc.h"
#include "netsurf/mouse.h"
#include "netsurf/netsurf.h"
#include "netsurf/plotters.h"
#include "netsurf/plot_style.h"
#include "netsurf/types.h"
#include "netsurf/url_db.h"
#include "netsurf/cookie_db.h"
#include "netsurf/window.h"
#include "desktop/browser_history.h"
#include "desktop/gui_table.h"
#include "content/fetch.h"

#include <stdarg.h>

#include "vgui.h"

#define RES "/usr/share/netsurf/"

nserror vfetch_register(void);
bool vfetch_busy(void);

/* ---- bitmaps ----------------------------------------------------------------------------------------------- */

struct bitmap {
    uint32_t *px;                                /* R, G, B, A bytes in memory */
    int w, h;
    bool opaque;
};

static void *bm_create(int w, int h, enum gui_bitmap_flags flags)
{
    struct bitmap *b = calloc(1, sizeof(*b));
    if (!b) return NULL;
    b->w = w; b->h = h;
    b->opaque = (flags & BITMAP_OPAQUE) != 0;
    b->px = calloc((size_t)w * (size_t)h, 4);
    if (!b->px) { free(b); return NULL; }
    return b;
}
static void bm_destroy(void *bm) { struct bitmap *b = bm; free(b->px); free(b); }
static void bm_set_opaque(void *bm, bool o) { ((struct bitmap *)bm)->opaque = o; }
static bool bm_get_opaque(void *bm) { return ((struct bitmap *)bm)->opaque; }
static unsigned char *bm_get_buffer(void *bm) { return (unsigned char *)((struct bitmap *)bm)->px; }
static size_t bm_get_rowstride(void *bm) { return (size_t)((struct bitmap *)bm)->w * 4; }
static int bm_get_width(void *bm) { return ((struct bitmap *)bm)->w; }
static int bm_get_height(void *bm) { return ((struct bitmap *)bm)->h; }
static void bm_modified(void *bm) { (void)bm; }
static nserror bm_render(struct bitmap *bm, struct hlcache_handle *content) { (void)bm; (void)content; return NSERROR_NOT_IMPLEMENTED; }

static struct gui_bitmap_table bitmap_table = {
    .create = bm_create, .destroy = bm_destroy, .set_opaque = bm_set_opaque, .get_opaque = bm_get_opaque,
    .get_buffer = bm_get_buffer, .get_rowstride = bm_get_rowstride, .get_width = bm_get_width,
    .get_height = bm_get_height, .modified = bm_modified, .render = bm_render,
};

/* ---- fonts ------------------------------------------------------------------------------------------------- */

static int FontOf(const plot_font_style_t *fs)
{
    int px = plot_style_fixed_to_int(fs->size);
    return vgui_font_select(px, fs->weight >= 600, fs->family == PLOT_FONT_FAMILY_MONOSPACE);
}

static nserror lay_width(const plot_font_style_t *fs, const char *s, size_t len, int *width)
{
    *width = vgui_text_width(FontOf(fs), s, len);
    return NSERROR_OK;
}

static nserror lay_position(const plot_font_style_t *fs, const char *s, size_t len, int x, size_t *off, int *actual_x)
{
    *off = vgui_text_position(FontOf(fs), s, len, x, actual_x);
    return NSERROR_OK;
}

/* Where to break a line: at the last space that still fits in x, else at the first space after it. */
static nserror lay_split(const plot_font_style_t *fs, const char *s, size_t len, int x, size_t *off, int *actual_x)
{
    int font = FontOf(fs);
    size_t last_fit = 0;
    int last_fit_x = 0;
    for (size_t i = 0; i < len; i++) {
        if (s[i] != ' ') continue;
        int w = vgui_text_width(font, s, i);
        if (w <= x) { last_fit = i; last_fit_x = w; }
        else {
            if (last_fit) { *off = last_fit; *actual_x = last_fit_x; }
            else { *off = i; *actual_x = w; }
            return NSERROR_OK;
        }
    }
    if (vgui_text_width(font, s, len) <= x || !last_fit) { *off = len; *actual_x = vgui_text_width(font, s, len); }
    else { *off = last_fit; *actual_x = last_fit_x; }
    return NSERROR_OK;
}

static struct gui_layout_table layout_table = { .width = lay_width, .position = lay_position, .split = lay_split };

/* ---- plotters ---------------------------------------------------------------------------------------------- */

#define RGB_OF(c) ((((c) & 0xFF) << 16) | ((c) & 0xFF00) | (((c) >> 16) & 0xFF))      /* NetSurf colour 0xBBGGRR -> 0xRRGGBB */

static nserror pl_clip(const struct redraw_context *ctx, const struct rect *r)
{
    (void)ctx;
    vgui_clip(r->x0, r->y0, r->x1, r->y1);
    return NSERROR_OK;
}

static nserror pl_arc(const struct redraw_context *ctx, const plot_style_t *st, int x, int y, int radius, int a1, int a2)
{
    (void)ctx; (void)a1; (void)a2;
    if (st->stroke_type != PLOT_OP_TYPE_NONE) vgui_disc(x, y, radius, RGB_OF(st->stroke_colour), 0);
    return NSERROR_OK;
}

static nserror pl_disc(const struct redraw_context *ctx, const plot_style_t *st, int x, int y, int radius)
{
    (void)ctx;
    if (st->fill_type != PLOT_OP_TYPE_NONE && st->fill_colour != NS_TRANSPARENT) vgui_disc(x, y, radius, RGB_OF(st->fill_colour), 1);
    else if (st->stroke_type != PLOT_OP_TYPE_NONE) vgui_disc(x, y, radius, RGB_OF(st->stroke_colour), 0);
    return NSERROR_OK;
}

static nserror pl_line(const struct redraw_context *ctx, const plot_style_t *st, const struct rect *l)
{
    (void)ctx;
    if (st->stroke_type == PLOT_OP_TYPE_NONE || st->stroke_colour == NS_TRANSPARENT) return NSERROR_OK;
    int w = plot_style_fixed_to_int(st->stroke_width);
    vgui_line(l->x0, l->y0, l->x1, l->y1, RGB_OF(st->stroke_colour), w < 1 ? 1 : w, st->stroke_type != PLOT_OP_TYPE_SOLID);
    return NSERROR_OK;
}

static nserror pl_rectangle(const struct redraw_context *ctx, const plot_style_t *st, const struct rect *r)
{
    (void)ctx;
    if (st->fill_type != PLOT_OP_TYPE_NONE && st->fill_colour != NS_TRANSPARENT)
        vgui_fill(r->x0, r->y0, r->x1 - r->x0, r->y1 - r->y0, RGB_OF(st->fill_colour), 255);
    if (st->stroke_type != PLOT_OP_TYPE_NONE && st->stroke_colour != NS_TRANSPARENT) {
        int w = plot_style_fixed_to_int(st->stroke_width);
        if (w < 1) w = 1;
        unsigned c = RGB_OF(st->stroke_colour);
        int dash = st->stroke_type != PLOT_OP_TYPE_SOLID;
        vgui_line(r->x0, r->y0, r->x1 - 1, r->y0, c, w, dash);
        vgui_line(r->x0, r->y1 - w, r->x1 - 1, r->y1 - w, c, w, dash);
        vgui_line(r->x0, r->y0, r->x0, r->y1 - 1, c, w, dash);
        vgui_line(r->x1 - w, r->y0, r->x1 - w, r->y1 - 1, c, w, dash);
    }
    return NSERROR_OK;
}

static nserror pl_polygon(const struct redraw_context *ctx, const plot_style_t *st, const int *p, unsigned n)
{
    (void)ctx;
    if (st->fill_type != PLOT_OP_TYPE_NONE && st->fill_colour != NS_TRANSPARENT) vgui_polygon(p, n, RGB_OF(st->fill_colour));
    return NSERROR_OK;
}

static nserror pl_path(const struct redraw_context *ctx, const plot_style_t *st, const float *p, unsigned n, const float t[6])
{
    (void)ctx;
    /* Flatten the path (move/line/cubic bezier/close, the format of the plotter API) into contours in page coordinates. */
    size_t cap = 256, np = 0;
    float *pts = malloc(cap * 2 * sizeof(float));
    unsigned ncont = 0, ccap = 16;
    unsigned *counts = malloc(ccap * sizeof(unsigned));
    if (!pts || !counts) { free(pts); free(counts); return NSERROR_NOMEM; }
    size_t start = 0;
    float cx = 0, cy = 0;
#define TX(x, y) (t[0] * (x) + t[2] * (y) + t[4])
#define TY(x, y) (t[1] * (x) + t[3] * (y) + t[5])
#define PUSH(px, py) do { if (np == cap) { cap *= 2; pts = realloc(pts, cap * 2 * sizeof(float)); if (!pts) { free(counts); return NSERROR_NOMEM; } } \
                          pts[2 * np] = (px); pts[2 * np + 1] = (py); np++; } while (0)
#define END_CONTOUR() do { if (np > start) { if (ncont == ccap) { ccap *= 2; counts = realloc(counts, ccap * sizeof(unsigned)); if (!counts) { free(pts); return NSERROR_NOMEM; } } \
                                              counts[ncont++] = (unsigned)(np - start); } start = np; } while (0)
    for (unsigned i = 0; i < n;) {
        int cmd = (int)p[i];
        if (cmd == PLOTTER_PATH_MOVE && i + 2 < n + 0) {
            END_CONTOUR();
            cx = p[i + 1]; cy = p[i + 2];
            PUSH(TX(cx, cy), TY(cx, cy));
            i += 3;
        } else if (cmd == PLOTTER_PATH_LINE && i + 2 < n + 0) {
            cx = p[i + 1]; cy = p[i + 2];
            PUSH(TX(cx, cy), TY(cx, cy));
            i += 3;
        } else if (cmd == PLOTTER_PATH_BEZIER && i + 6 < n + 0) {
            float x0 = cx, y0 = cy, x1 = p[i + 1], y1 = p[i + 2], x2 = p[i + 3], y2 = p[i + 4], x3 = p[i + 5], y3 = p[i + 6];
            for (int s = 1; s <= 12; s++) {
                float u = s / 12.0f, v = 1 - u;
                float bx = v * v * v * x0 + 3 * v * v * u * x1 + 3 * v * u * u * x2 + u * u * u * x3;
                float by = v * v * v * y0 + 3 * v * v * u * y1 + 3 * v * u * u * y2 + u * u * u * y3;
                PUSH(TX(bx, by), TY(bx, by));
            }
            cx = x3; cy = y3;
            i += 7;
        } else if (cmd == PLOTTER_PATH_CLOSE) {
            END_CONTOUR();
            i += 1;
        } else break;
    }
    END_CONTOUR();
#undef TX
#undef TY
#undef PUSH
#undef END_CONTOUR
    if (st->fill_colour != NS_TRANSPARENT && st->fill_type != PLOT_OP_TYPE_NONE)
        vgui_path_fill(pts, counts, ncont, RGB_OF(st->fill_colour));
    if (st->stroke_colour != NS_TRANSPARENT && st->stroke_type != PLOT_OP_TYPE_NONE) {
        int w = plot_style_fixed_to_int(st->stroke_width);
        if (w < 1) w = 1;
        size_t base = 0;
        for (unsigned c = 0; c < ncont; c++) {
            for (unsigned k = 0; k + 1 < counts[c]; k++)
                vgui_line((int)pts[2 * (base + k)], (int)pts[2 * (base + k) + 1], (int)pts[2 * (base + k + 1)], (int)pts[2 * (base + k + 1) + 1], RGB_OF(st->stroke_colour), w, 0);
            base += counts[c];
        }
    }
    free(pts);
    free(counts);
    return NSERROR_OK;
}

static nserror pl_bitmap(const struct redraw_context *ctx, struct bitmap *bm, int x, int y, int w, int h, colour bg, bitmap_flags_t flags)
{
    (void)ctx;
    vgui_blit_rgba(bm->px, bm->w, bm->h, x, y, w, h, RGB_OF(bg), (flags & BITMAPF_REPEAT_X) != 0, (flags & BITMAPF_REPEAT_Y) != 0);
    return NSERROR_OK;
}

static nserror pl_text(const struct redraw_context *ctx, const plot_font_style_t *fs, int x, int y, const char *s, size_t len)
{
    (void)ctx;
    vgui_text(FontOf(fs), x, y, s, len, RGB_OF(fs->foreground));
    return NSERROR_OK;
}

static const struct plotter_table plotters = {
    .clip = pl_clip, .arc = pl_arc, .disc = pl_disc, .line = pl_line, .rectangle = pl_rectangle,
    .polygon = pl_polygon, .path = pl_path, .bitmap = pl_bitmap, .text = pl_text, .option_knockout = true,
};

/* ---- timers ------------------------------------------------------------------------------------------------ */

#define MAX_SCHED 128
static struct { bool used; unsigned due; void (*cb)(void *); void *p; } Sched[MAX_SCHED];

static nserror ns_schedule(int ms, void (*cb)(void *), void *p)
{
    for (int i = 0; i < MAX_SCHED; i++)                      /* replace or cancel an entry for the same callback and argument */
        if (Sched[i].used && Sched[i].cb == cb && Sched[i].p == p) Sched[i].used = false;
    if (ms < 0) return NSERROR_OK;
    for (int i = 0; i < MAX_SCHED; i++)
        if (!Sched[i].used) { Sched[i].used = true; Sched[i].due = vgui_ticks() + (unsigned)ms; Sched[i].cb = cb; Sched[i].p = p; return NSERROR_OK; }
    return NSERROR_NOMEM;
}

/* Runs what is due; returns the milliseconds until the next timer, or -1 if there is none. */
static int sched_run(void)
{
    unsigned now = vgui_ticks();
    for (int i = 0; i < MAX_SCHED; i++) {
        if (Sched[i].used && (int)(Sched[i].due - now) <= 0) {
            void (*cb)(void *) = Sched[i].cb;
            void *p = Sched[i].p;
            Sched[i].used = false;
            cb(p);
            now = vgui_ticks();
        }
    }
    int next = -1;
    for (int i = 0; i < MAX_SCHED; i++) {
        if (!Sched[i].used) continue;
        int d = (int)(Sched[i].due - now);
        if (d < 0) d = 0;
        if (next < 0 || d < next) next = d;
    }
    return next;
}

/* ---- misc and fetch tables --------------------------------------------------------------------------------------- */

static bool Quit;

static void ns_quit(void) { }
static nserror ns_launch_url(struct nsurl *url) { (void)url; return NSERROR_NOT_IMPLEMENTED; }
static nserror ns_login(struct nsurl *url, const char *realm, const char *username, const char *password,
                        nserror (*cb)(struct nsurl *, const char *, const char *, const char *, void *), void *cbpw)
{
    (void)url; (void)realm; (void)username; (void)password; (void)cb; (void)cbpw;
    return NSERROR_NOT_IMPLEMENTED;
}
static nserror ns_present_cookies(const char *term) { (void)term; return NSERROR_NOT_IMPLEMENTED; }

static struct gui_misc_table misc_table = {
    .schedule = ns_schedule, .quit = ns_quit, .launch_url = ns_launch_url, .login = ns_login, .present_cookies = ns_present_cookies,
};

static const char *ns_filetype(const char *path)
{
    static const struct { const char *ext, *mime; } map[] = {
        { "html", "text/html" }, { "htm", "text/html" }, { "css", "text/css" }, { "txt", "text/plain" }, { "png", "image/png" },
        { "jpg", "image/jpeg" }, { "jpeg", "image/jpeg" }, { "gif", "image/gif" }, { "bmp", "image/bmp" }, { "ico", "image/x-icon" },
        { "svg", "image/svg+xml" }, { "js", "text/javascript" },
    };
    const char *dot = strrchr(path, '.');
    if (dot)
        for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++)
            if (!strcasecmp(dot + 1, map[i].ext)) return map[i].mime;
    return "text/plain";
}

static nsurl *ns_get_resource_url(const char *path)
{
    char buf[256];
    nsurl *url = NULL;
    snprintf(buf, sizeof(buf), RES "%s", path);
    netsurf_path_to_nsurl(buf, &url);
    return url;
}

static struct gui_fetch_table fetch_table = { .filetype = ns_filetype, .get_resource_url = ns_get_resource_url };

/* ---- the window --------------------------------------------------------------------------------------------- */

struct gui_window {
    struct browser_window *bw;
    int sx, sy;                                  /* scroll offset of the page */
    bool dirty;                                  /* the page area needs drawing again */
    bool loading;
    int cw, ch;                                  /* size of the page */
    char title[64], url[512], status[200];       /* what the chrome shows while this tab is in front */
};

#define MAX_TABS 8
static struct gui_window *Tabs[MAX_TABS];
static int NTabs;
static struct gui_window *Gw;                    /* the tab in front */
static unsigned MouseButtons;
static int MouseX, MouseY;

/* ---- bookmarks and history ------------------------------------------------------------------------------------------ */

/* Saved in ~/.config/bookmarks.txt ("address<TAB>title") and history.txt ("date<TAB>address<TAB>title"). The pages that show them are
 * built here and served to NetSurf as flac:bookmarks and flac:history by the "flac" fetcher in ns_fetch.c. */
#define MAX_BM   300
#define MAX_HIST 400
static struct { char url[512], title[96]; } Bm[MAX_BM];
static int NBm;
static struct { char url[512], title[96], when[20]; } Hist[MAX_HIST];     /* oldest first */
static int NHist;

static const char *ConfigFile(const char *name)
{
    static char p[240];
    snprintf(p, sizeof(p), "%s/%s", vgui_config_dir(), name);
    return p;
}

static void Flatten(char *s) { for (; *s; s++) if (*s == '\t' || *s == '\n' || *s == '\r') *s = ' '; }

static void SaveBookmarks(void)
{
    FILE *f = fopen(ConfigFile("bookmarks.txt"), "w");
    if (!f) return;
    for (int i = 0; i < NBm; i++) fprintf(f, "%s\t%s\n", Bm[i].url, Bm[i].title);
    fclose(f);
}

static void SaveHistory(void)
{
    FILE *f = fopen(ConfigFile("history.txt"), "w");
    if (!f) return;
    for (int i = 0; i < NHist; i++) fprintf(f, "%s\t%s\t%s\n", Hist[i].when, Hist[i].url, Hist[i].title);
    fclose(f);
}

static void LoadLists(void)
{
    char line[1200];
    FILE *f = fopen(ConfigFile("bookmarks.txt"), "r");
    if (f) {
        while (NBm < MAX_BM && fgets(line, sizeof(line), f)) {
            line[strcspn(line, "\r\n")] = 0;
            char *tab = strchr(line, '\t');
            if (!tab) continue;
            *tab = 0;
            snprintf(Bm[NBm].url, sizeof(Bm[NBm].url), "%s", line);
            snprintf(Bm[NBm].title, sizeof(Bm[NBm].title), "%s", tab + 1);
            NBm++;
        }
        fclose(f);
    }
    f = fopen(ConfigFile("history.txt"), "r");
    if (f) {
        while (fgets(line, sizeof(line), f)) {
            line[strcspn(line, "\r\n")] = 0;
            char *t1 = strchr(line, '\t'), *t2 = t1 ? strchr(t1 + 1, '\t') : NULL;
            if (!t2) continue;
            *t1 = 0; *t2 = 0;
            if (NHist == MAX_HIST) { memmove(Hist, Hist + 1, sizeof(Hist[0]) * (MAX_HIST - 1)); NHist--; }
            snprintf(Hist[NHist].when, sizeof(Hist[NHist].when), "%s", line);
            snprintf(Hist[NHist].url, sizeof(Hist[NHist].url), "%s", t1 + 1);
            snprintf(Hist[NHist].title, sizeof(Hist[NHist].title), "%s", t2 + 1);
            NHist++;
        }
        fclose(f);
    }
}

static int FindBookmark(const char *url)
{
    for (int i = 0; i < NBm; i++) if (!strcmp(Bm[i].url, url)) return i;
    return -1;
}

static void UpdateStar(void) { vgui_set_bookmarked(Gw && Gw->url[0] && FindBookmark(Gw->url) >= 0); }

static bool Recordable(const char *url) { return url[0] && strncmp(url, "flac:", 5) && strncmp(url, "about:", 6); }

static void AddHistory(const char *url, const char *title)
{
    if (!Recordable(url)) return;
    if (NHist && !strcmp(Hist[NHist - 1].url, url)) return;                  /* a reload is not a new visit */
    if (NHist == MAX_HIST) { memmove(Hist, Hist + 1, sizeof(Hist[0]) * (MAX_HIST - 1)); NHist--; }
    snprintf(Hist[NHist].url, sizeof(Hist[NHist].url), "%s", url);
    snprintf(Hist[NHist].title, sizeof(Hist[NHist].title), "%s", title && title[0] ? title : url);
    vgui_now(Hist[NHist].when, sizeof(Hist[NHist].when));
    Flatten(Hist[NHist].title);
    FILE *f = fopen(ConfigFile("history.txt"), "a");
    if (f) { fprintf(f, "%s\t%s\t%s\n", Hist[NHist].when, Hist[NHist].url, Hist[NHist].title); fclose(f); }
    NHist++;
}

static void ToggleBookmark(void)
{
    if (!Gw || !Recordable(Gw->url)) return;
    int at = FindBookmark(Gw->url);
    if (at >= 0) {
        memmove(Bm + at, Bm + at + 1, sizeof(Bm[0]) * (size_t)(NBm - at - 1));
        NBm--;
        vgui_set_status("Bookmark removed");
    } else if (NBm < MAX_BM) {
        snprintf(Bm[NBm].url, sizeof(Bm[NBm].url), "%s", Gw->url);
        snprintf(Bm[NBm].title, sizeof(Bm[NBm].title), "%s", Gw->title[0] ? Gw->title : Gw->url);
        Flatten(Bm[NBm].title);
        NBm++;
        vgui_set_status("Bookmark added");
    }
    SaveBookmarks();
    UpdateStar();
    Gw->dirty = true;                                               /* redraw the chrome: the star changed */
}

struct Out { char *p; size_t n, cap; };

static void Put(struct Out *o, const char *fmt, ...)
{
    for (;;) {
        va_list ap;
        va_start(ap, fmt);
        int w = vsnprintf(o->p ? o->p + o->n : NULL, o->cap - o->n, fmt, ap);
        va_end(ap);
        if (w < 0) return;
        if (o->p && (size_t)w < o->cap - o->n) { o->n += (size_t)w; return; }
        o->cap = o->cap ? o->cap * 2 : 4096;
        while (o->cap - o->n <= (size_t)w) o->cap *= 2;
        char *np = realloc(o->p, o->cap);
        if (!np) return;
        o->p = np;
    }
}

static void Esc(struct Out *o, const char *s)
{
    for (; *s; s++) {
        if (*s == '<') Put(o, "&lt;");
        else if (*s == '>') Put(o, "&gt;");
        else if (*s == '&') Put(o, "&amp;");
        else if (*s == '"') Put(o, "&quot;");
        else Put(o, "%c", *s);
    }
}

static void PageHead(struct Out *o, const char *title, const char *which)
{
    bool dark = vgui_dark();
    Put(o, "<!doctype html><html><head><meta charset=\"utf-8\"><title>%s</title><style>"
           "body{font-family:sans-serif;max-width:760px;margin:28px auto;padding:0 18px;background:%s;color:%s}"
           "h1{font-size:28px;margin:0 0 6px}a{color:%s;text-decoration:none}"
           ".nav{margin:0 0 22px;padding:0 0 12px;border-bottom:1px solid %s}.nav a{margin-right:18px;font-size:15px}"
           ".sel{font-weight:bold;color:%s}.row{padding:9px 0;border-bottom:1px solid %s}"
           ".t{font-size:16px}.u{font-size:12px;color:%s}.w{font-size:12px;color:%s;float:right;margin-left:12px}"
           ".none{color:%s;padding:24px 0}</style></head><body>",
        title, dark ? "#1e1e20" : "#ffffff", dark ? "#eeeeee" : "#222222", dark ? "#8ab4ff" : "#0b57d0",
        dark ? "#3a3a3c" : "#dddddd", dark ? "#ffffff" : "#000000", dark ? "#2e2e30" : "#eeeeee",
        dark ? "#8a8a8e" : "#777777", dark ? "#8a8a8e" : "#777777", dark ? "#8a8a8e" : "#777777");
    Put(o, "<h1>%s</h1><p class=\"nav\"><a class=\"%s\" href=\"flac:bookmarks\">Bookmarks</a><a class=\"%s\" href=\"flac:history\">History</a></p>",
        title, !strcmp(which, "b") ? "sel" : "", !strcmp(which, "h") ? "sel" : "");
}

/* The pages of the flac: scheme. Returns the HTML (malloc), or NULL with *redirect set to where the browser goes next. */
char *ns_flac_page(const char *what, const char **redirect)
{
    static struct Out o;
    *redirect = NULL;
    if (!strncmp(what, "remove-bookmark?", 16)) {
        int i = atoi(what + 16);
        if (i >= 0 && i < NBm) { memmove(Bm + i, Bm + i + 1, sizeof(Bm[0]) * (size_t)(NBm - i - 1)); NBm--; SaveBookmarks(); UpdateStar(); }
        *redirect = "flac:bookmarks";
        return NULL;
    }
    if (!strncmp(what, "clear-history", 13)) {
        NHist = 0;
        SaveHistory();
        *redirect = "flac:history";
        return NULL;
    }
    o.n = 0;
    if (!strncmp(what, "history", 7)) {
        PageHead(&o, "History", "h");
        if (!NHist) Put(&o, "<p class=\"none\">No pages visited yet.</p>");
        else {
            Put(&o, "<p><a href=\"flac:clear-history\">Clear history</a></p>");
            for (int i = NHist - 1; i >= 0; i--) {
                Put(&o, "<div class=\"row\"><span class=\"w\">%s</span><a class=\"t\" href=\"", Hist[i].when);
                Esc(&o, Hist[i].url);
                Put(&o, "\">");
                Esc(&o, Hist[i].title);
                Put(&o, "</a><br><span class=\"u\">");
                Esc(&o, Hist[i].url);
                Put(&o, "</span></div>");
            }
        }
    } else {
        PageHead(&o, "Bookmarks", "b");
        if (!NBm) Put(&o, "<p class=\"none\">No bookmarks yet. Press the star in the address bar (Ctrl+D) to add the page you are on.</p>");
        for (int i = 0; i < NBm; i++) {
            Put(&o, "<div class=\"row\"><span class=\"w\"><a href=\"flac:remove-bookmark?%d\">Remove</a></span><a class=\"t\" href=\"", i);
            Esc(&o, Bm[i].url);
            Put(&o, "\">");
            Esc(&o, Bm[i].title);
            Put(&o, "</a><br><span class=\"u\">");
            Esc(&o, Bm[i].url);
            Put(&o, "</span></div>");
        }
    }
    Put(&o, "</body></html>");
    return o.p ? strdup(o.p) : strdup("");
}

static void UpdateExtent(struct gui_window *gw)
{
    int w = 0, h = 0;
    if (gw->bw && browser_window_get_extents(gw->bw, true, &w, &h) == NSERROR_OK) { gw->cw = w; gw->ch = h; }
    int maxy = gw->ch - vgui_page_h();
    if (maxy < 0) maxy = 0;
    if (gw->sy > maxy) gw->sy = maxy;
    if (gw->sy < 0) gw->sy = 0;
    int maxx = gw->cw - vgui_page_w();
    if (maxx < 0) maxx = 0;
    if (gw->sx > maxx) gw->sx = maxx;
    if (gw->sx < 0) gw->sx = 0;
    if (gw == Gw) vgui_set_scroll(gw->sy, gw->ch);
}

static void RefreshTabs(void)
{
    const char *titles[MAX_TABS];
    int active = 0;
    for (int i = 0; i < NTabs; i++) { titles[i] = Tabs[i]->title; if (Tabs[i] == Gw) active = i; }
    if (vgui_set_tabs(NTabs, titles, active)) {                   /* the tab bar appeared or went away: the pages get a new height */
        for (int i = 0; i < NTabs; i++) { browser_window_set_dimensions(Tabs[i]->bw, vgui_page_w() - 10, vgui_page_h()); UpdateExtent(Tabs[i]); Tabs[i]->dirty = true; }
    }
}

/* Shows a tab: its address, title, status and scroll position in the chrome. */
static void Front(struct gui_window *gw)
{
    Gw = gw;
    gw->dirty = true;
    vgui_set_url(gw->url);
    vgui_set_status(gw->status);
    char buf[200];
    snprintf(buf, sizeof(buf), "%s - NetSurf", gw->title[0] ? gw->title : "NetSurf");
    vgui_set_title(buf);
    vgui_set_scroll(gw->sy, gw->ch);
    RefreshTabs();
    UpdateStar();
}

static struct gui_window *gw_create(struct browser_window *bw, struct gui_window *existing, gui_window_create_flags flags)
{
    (void)existing; (void)flags;
    if (NTabs == MAX_TABS) return NULL;
    struct gui_window *gw = calloc(1, sizeof(*gw));
    if (!gw) return NULL;
    gw->bw = bw;
    gw->dirty = true;
    Tabs[NTabs++] = gw;
    Front(gw);                                   /* a new tab (also one opened by a link) comes to the front */
    return gw;
}

static void gw_destroy(struct gui_window *gw)
{
    int at = -1;
    for (int i = 0; i < NTabs; i++) if (Tabs[i] == gw) at = i;
    if (at >= 0) {
        for (int i = at; i + 1 < NTabs; i++) Tabs[i] = Tabs[i + 1];
        NTabs--;
    }
    if (gw == Gw) {
        Gw = NULL;
        if (NTabs) Front(Tabs[at < NTabs ? at : NTabs - 1]);
    } else RefreshTabs();
    if (!NTabs) Quit = true;
    free(gw);
}
static nserror gw_invalidate(struct gui_window *gw, const struct rect *r) { (void)r; gw->dirty = true; return NSERROR_OK; }
static bool gw_get_scroll(struct gui_window *gw, int *sx, int *sy) { *sx = gw->sx; *sy = gw->sy; return true; }

static nserror gw_set_scroll(struct gui_window *gw, const struct rect *r)
{
    gw->sx = r->x0; gw->sy = r->y0;
    UpdateExtent(gw);
    gw->dirty = true;
    return NSERROR_OK;
}

static nserror gw_get_dimensions(struct gui_window *gw, int *w, int *h)
{
    (void)gw;
    *w = vgui_page_w() - 10;                     /* room for the scroll bar */
    *h = vgui_page_h();
    return NSERROR_OK;
}

static nserror gw_event(struct gui_window *gw, enum gui_window_event ev)
{
    switch (ev) {
    case GW_EVENT_START_THROBBER: gw->loading = true; break;
    case GW_EVENT_STOP_THROBBER: gw->loading = false; AddHistory(gw->url, gw->title); break;
    case GW_EVENT_UPDATE_EXTENT: UpdateExtent(gw); gw->dirty = true; break;
    case GW_EVENT_NEW_CONTENT: gw->sx = gw->sy = 0; gw->cw = gw->ch = 0; gw->dirty = true; break;
    default: break;
    }
    return NSERROR_OK;
}

static void gw_set_title(struct gui_window *gw, const char *title)
{
    snprintf(gw->title, sizeof(gw->title), "%s", title ? title : "");
    if (gw != Gw) { RefreshTabs(); return; }
    char buf[200];
    snprintf(buf, sizeof(buf), "%s - NetSurf", gw->title[0] ? gw->title : "NetSurf");
    vgui_set_title(buf);
    RefreshTabs();
}

static nserror gw_set_url(struct gui_window *gw, struct nsurl *url)
{
    snprintf(gw->url, sizeof(gw->url), "%s", nsurl_access(url));
    if (gw == Gw) { vgui_set_url(gw->url); UpdateStar(); }
    return NSERROR_OK;
}

static void gw_set_status(struct gui_window *gw, const char *text)
{
    snprintf(gw->status, sizeof(gw->status), "%s", text ? text : "");
    if (gw == Gw) vgui_set_status(gw->status);
}
static void gw_set_pointer(struct gui_window *gw, enum gui_pointer_shape shape) { (void)gw; (void)shape; }

static struct gui_window_table window_table = {
    .create = gw_create, .destroy = gw_destroy, .invalidate = gw_invalidate, .get_scroll = gw_get_scroll,
    .set_scroll = gw_set_scroll, .get_dimensions = gw_get_dimensions, .event = gw_event, .set_title = gw_set_title,
    .set_url = gw_set_url, .set_status = gw_set_status, .set_pointer = gw_set_pointer,
};

static void Redraw(struct gui_window *gw)
{
    int w = vgui_page_w(), h = vgui_page_h();
    struct redraw_context ctx = { .interactive = true, .background_images = true, .plot = &plotters };
    struct rect clip = { 0, 0, w, h };
    vgui_clip(0, 0, w, h);
    vgui_fill(0, 0, w, h, 0xFFFFFF, 255);
    if (gw->bw) browser_window_redraw(gw->bw, -gw->sx, -gw->sy, &clip, &ctx);
    gw->dirty = false;
}

/* ---- input ------------------------------------------------------------------------------------------------------- */

static void Navigate(struct gui_window *gw, const char *text)
{
    char buf[600];
    while (*text == ' ') text++;
    if (!*text) return;
    if (strstr(text, "://") || !strncmp(text, "about:", 6) || !strncmp(text, "file:", 5) || !strncmp(text, "flac:", 5)) snprintf(buf, sizeof(buf), "%s", text);
    else if (strchr(text, ' ') || (!strchr(text, '.') && !strchr(text, ':') && strcmp(text, "localhost"))) {      /* words, not an address: search */
        size_t n = (size_t)snprintf(buf, sizeof(buf), "https://html.duckduckgo.com/html/?q=");
        for (const unsigned char *s = (const unsigned char *)text; *s && n + 4 < sizeof(buf); s++) {
            if ((*s >= '0' && *s <= '9') || (*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || *s == '-' || *s == '_' || *s == '.') buf[n++] = (char)*s;
            else if (*s == ' ') buf[n++] = '+';
            else n += (size_t)snprintf(buf + n, sizeof(buf) - n, "%%%02X", *s);
        }
        buf[n] = 0;
    } else snprintf(buf, sizeof(buf), "http://%s", text);
    nsurl *url;
    if (nsurl_create(buf, &url) != NSERROR_OK) return;
    browser_window_navigate(gw->bw, url, NULL, BW_NAVIGATE_HISTORY, NULL, NULL, NULL);
    nsurl_unref(url);
}

static void NewTab(const char *address)
{
    nsurl *url;
    if (nsurl_create(address, &url) != NSERROR_OK) return;
    browser_window_create(BW_CREATE_HISTORY | BW_CREATE_TAB, url, NULL, NULL, NULL);
    nsurl_unref(url);
}

static void ScrollBy(struct gui_window *gw, int dy)
{
    gw->sy += dy;
    UpdateExtent(gw);
    gw->dirty = true;
}

static uint32_t NsKey(int code)
{
    switch (code) {
    case VK_UP: return NS_KEY_UP;
    case VK_DOWN: return NS_KEY_DOWN;
    case VK_LEFT: return NS_KEY_LEFT;
    case VK_RIGHT: return NS_KEY_RIGHT;
    case VK_HOME: return NS_KEY_LINE_START;
    case VK_END: return NS_KEY_LINE_END;
    case VK_DELETE: return NS_KEY_DELETE_RIGHT;
    case VK_PGUP: return NS_KEY_PAGE_UP;
    case VK_PGDN: return NS_KEY_PAGE_DOWN;
    case '\r': return NS_KEY_NL;
    case '\b': return NS_KEY_DELETE_LEFT;
    default: return (uint32_t)code;
    }
}

static void HandleKey(struct gui_window *gw, const VEV *ev)
{
    if (browser_window_key_press(gw->bw, NsKey(ev->code))) { gw->dirty = true; return; }
    int vh = vgui_page_h();
    switch (ev->code) {                          /* not taken by a form field: scroll the page */
    case VK_DOWN: ScrollBy(gw, 60); break;
    case VK_UP: ScrollBy(gw, -60); break;
    case VK_PGDN: case ' ': ScrollBy(gw, vh - 50); break;
    case VK_PGUP: ScrollBy(gw, -(vh - 50)); break;
    case VK_HOME: ScrollBy(gw, -1000000); break;
    case VK_END: ScrollBy(gw, 1000000); break;
    default: break;
    }
}

static void HandleMouse(struct gui_window *gw, const VEV *ev)
{
    int cx = ev->x + gw->sx, cy = ev->y + gw->sy;
    unsigned was = MouseButtons, now = ev->buttons;
    MouseButtons = now;
    MouseX = ev->x; MouseY = ev->y;
    if (ev->wheel) {
        if (!browser_window_scroll_at_point(gw->bw, cx, cy, 0, -ev->wheel * 60)) ScrollBy(gw, -ev->wheel * 72);
        else { UpdateExtent(gw); gw->dirty = true; }
        return;
    }
    browser_mouse_state st = 0;
    if ((now & 1) && !(was & 1)) st |= BROWSER_MOUSE_PRESS_1;
    else if (!(now & 1) && (was & 1)) st |= BROWSER_MOUSE_CLICK_1;
    else if (now & 1) st |= BROWSER_MOUSE_HOLDING_1 | BROWSER_MOUSE_DRAG_ON;
    if ((now & 2) && !(was & 2)) st |= BROWSER_MOUSE_PRESS_2;
    else if (!(now & 2) && (was & 2)) st |= BROWSER_MOUSE_CLICK_2;
    if (st & (BROWSER_MOUSE_PRESS_1 | BROWSER_MOUSE_PRESS_2 | BROWSER_MOUSE_CLICK_1 | BROWSER_MOUSE_CLICK_2)) browser_window_mouse_click(gw->bw, st, cx, cy);
    else browser_window_mouse_track(gw->bw, st, cx, cy);
    gw->dirty = true;
}

/* ---- startup ------------------------------------------------------------------------------------------------------ */

static nserror set_defaults(struct nsoption_s *defaults)
{
    (void)defaults;
    nsoption_setnull_charp(cookie_file, strdup("/tmp/netsurf-cookies"));
    nsoption_setnull_charp(cookie_jar, strdup("/tmp/netsurf-cookies"));
    return NSERROR_OK;
}

int main(int argc, char **argv)
{
    nserror err;
    struct netsurf_table table = {
        .misc = &misc_table, .window = &window_table, .fetch = &fetch_table, .bitmap = &bitmap_table, .layout = &layout_table,
    };
    setbuf(stderr, NULL);
    if (vgui_open(980, 700, "NetSurf") != 0) { fprintf(stderr, "netsurf: cannot open a window\n"); return 1; }

    if (netsurf_register(&table) != NSERROR_OK) { fprintf(stderr, "netsurf: table registration failed\n"); return 1; }
    nslog_init(NULL, &argc, argv);
    if (nsoption_init(set_defaults, &nsoptions, &nsoptions_default) != NSERROR_OK) { fprintf(stderr, "netsurf: options failed\n"); return 1; }
    nsoption_set_bool(enable_javascript, true);
    nsoption_set_int(max_fetchers, 4);
    nsoption_set_int(max_fetchers_per_host, 4);
    err = messages_add_from_file(RES "Messages");
    if (err != NSERROR_OK) fprintf(stderr, "netsurf: no Messages file (%s)\n", RES "Messages");
    err = netsurf_init(NULL);
    if (err != NSERROR_OK) { fprintf(stderr, "netsurf: initialisation failed (%d)\n", (int)err); return 1; }
    err = vfetch_register();
    if (err != NSERROR_OK) fprintf(stderr, "netsurf: the http fetcher failed to register (%d)\n", (int)err);

    const char *start = argc > 1 ? argv[1] : NETSURF_HOMEPAGE;
    nsurl *url;
    char buf[600];
    if (strstr(start, "://") || !strncmp(start, "about:", 6)) snprintf(buf, sizeof(buf), "%s", start);
    else if (start[0] == '/') snprintf(buf, sizeof(buf), "file://%s", start);
    else snprintf(buf, sizeof(buf), "http://%s", start);
    if (nsurl_create(buf, &url) != NSERROR_OK) { fprintf(stderr, "netsurf: bad address\n"); return 1; }
    LoadLists();
    struct browser_window *bw;
    err = browser_window_create(BW_CREATE_HISTORY, url, NULL, NULL, &bw);
    nsurl_unref(url);
    if (err != NSERROR_OK || !Gw) { fprintf(stderr, "netsurf: cannot open the first window (%d)\n", (int)err); return 1; }

    unsigned last_chrome = 0;
    while (!Quit) {
        int next = sched_run();
        VEV ev;
        bool busy = vfetch_busy() || (Gw && Gw->loading);
        unsigned wait = busy ? 5 : 150;
        if (next >= 0 && (unsigned)next < wait) wait = (unsigned)next;
        while (vgui_next(&ev, wait)) {
            wait = 0;
            struct gui_window *gw = Gw;
            if (!gw) break;
            switch (ev.type) {
            case V_CLOSE: Quit = true; break;
            case V_RESIZE:
                for (int i = 0; i < NTabs; i++) { browser_window_set_dimensions(Tabs[i]->bw, vgui_page_w() - 10, vgui_page_h()); UpdateExtent(Tabs[i]); Tabs[i]->dirty = true; }
                break;
            case V_KEY: HandleKey(gw, &ev); break;
            case V_MOUSE: HandleMouse(gw, &ev); break;
            case V_TOOLBAR:
                if (ev.code == VT_GO) Navigate(gw, ev.url);
                else if (ev.code == VT_BACK) browser_window_history_back(gw->bw, false);
                else if (ev.code == VT_FORWARD) browser_window_history_forward(gw->bw, false);
                else if (ev.code == VT_RELOAD) { if (gw->loading) browser_window_stop(gw->bw); else browser_window_reload(gw->bw, true); }
                else if (ev.code == VT_HOME) Navigate(gw, NETSURF_HOMEPAGE);
                else if (ev.code == VT_TAB_SELECT) { if (ev.x >= 0 && ev.x < NTabs && Tabs[ev.x] != Gw) Front(Tabs[ev.x]); }
                else if (ev.code == VT_TAB_CLOSE) { if (ev.x >= 0 && ev.x < NTabs) browser_window_destroy(Tabs[ev.x]->bw); }
                else if (ev.code == VT_TAB_NEW) NewTab(NETSURF_HOMEPAGE);
                else if (ev.code == VT_BOOKMARK) ToggleBookmark();
                else if (ev.code == VT_BOOKMARKS) NewTab("flac:bookmarks");
                break;
            }
            if (Quit) break;
        }
        if (Quit || !Gw) break;
        bool chrome_due = busy && vgui_ticks() - last_chrome > 80;
        if (Gw->dirty || chrome_due) {
            if (Gw->dirty) Redraw(Gw);
            vgui_set_buttons(browser_window_history_back_available(Gw->bw), browser_window_history_forward_available(Gw->bw), Gw->loading);
            vgui_draw_chrome();
            vgui_present_all();
            last_chrome = vgui_ticks();
        }
    }
    while (NTabs) browser_window_destroy(Tabs[0]->bw);
    netsurf_exit();
    vgui_close();
    return 0;
}
