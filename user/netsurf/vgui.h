/*
 * vgui - the FlacOS side of the NetSurf port: a window with a toolbar, a page area and a status line, drawing
 * primitives with a clip rectangle, fonts, and the network (sockets and TLS from the FlacOS SDK).
 * This header does not include any NetSurf header, and the NetSurf code does not include any FlacOS header: the
 * two sets of names (rect, colour, ...) would clash.
 */
#ifndef VGUI_H
#define VGUI_H

#include <stddef.h>
#include <stdint.h>

enum { V_NONE = 0, V_KEY = 1, V_MOUSE = 2, V_CLOSE = 3, V_RESIZE = 5, V_TOOLBAR = 100 };
enum { VT_BACK = 1, VT_FORWARD, VT_RELOAD, VT_HOME, VT_GO, VT_TAB_SELECT, VT_TAB_CLOSE, VT_TAB_NEW, VT_BOOKMARK, VT_BOOKMARKS };   /* V_TOOLBAR events: code = button, VT_GO with url, VT_TAB_* with the tab index in x */

/* special keys, as in the FlacOS ABI */
enum { VK_UP = 0x101, VK_DOWN, VK_LEFT, VK_RIGHT, VK_HOME, VK_END, VK_DELETE, VK_PGUP, VK_PGDN };

typedef struct VEV {
    int      type;
    int      code;                  /* V_KEY: Unicode or VK_*; V_TOOLBAR: VT_* */
    unsigned mods;                  /* 1 shift, 2 ctrl, 4 alt */
    int      x, y;                  /* V_MOUSE: relative to the page area */
    unsigned buttons;               /* bit0 left, bit1 right, bit2 middle */
    int      wheel;
    char     url[512];              /* V_TOOLBAR / VT_GO */
} VEV;

/* ---- window ---------------------------------------------------------------------------------------------- */
int      vgui_open(int w, int h, const char *title);              /* 0 on success */
void     vgui_close(void);
void     vgui_set_title(const char *title);
int      vgui_next(VEV *ev, unsigned timeout_ms);                 /* 1 with an event, 0 on timeout */
unsigned vgui_ticks(void);                                        /* milliseconds */
void     vgui_sleep(unsigned ms);

/* the page area: below the toolbar, above the status line */
int      vgui_page_w(void);
int      vgui_page_h(void);

/* chrome state */
void     vgui_set_url(const char *url);
void     vgui_set_status(const char *text);
void     vgui_set_buttons(int can_back, int can_forward, int loading);
int      vgui_set_tabs(int n, const char *const *titles, int active);   /* the tab bar (at most 8 tabs, shown from two); returns 1 when the page area moved */
void     vgui_set_bookmarked(int on);                              /* the star in the address pill */
const char *vgui_config_dir(void);                                /* ~/.config of the signed-in user (created when missing) */
void     vgui_now(char *out, size_t cap);                         /* "YYYY-MM-DD HH:MM" */
int      vgui_dark(void);                                         /* the system theme is dark */
void     vgui_set_scroll(int y, int content_h);                   /* the scroll bar */
void     vgui_set_hover(int x, int y);
void     vgui_draw_chrome(void);                                  /* toolbar, status line, scroll bar */
void     vgui_present_all(void);
void     vgui_present_page(int x, int y, int w, int h);           /* a rectangle of the page area */

/* ---- drawing into the page area (clip and coordinates are page-relative) ------------------------------------ */
void     vgui_clip(int x0, int y0, int x1, int y1);
void     vgui_fill(int x, int y, int w, int h, unsigned rgb, int alpha);
void     vgui_line(int x0, int y0, int x1, int y1, unsigned rgb, int width, int dash);
void     vgui_disc(int cx, int cy, int r, unsigned rgb, int fill);
void     vgui_polygon(const int *xy, unsigned n, unsigned rgb);
/* even-odd fill of several closed contours, anti-aliased; xy holds x, y floats, counts[i] points per contour */
void     vgui_path_fill(const float *xy, const unsigned *counts, unsigned ncont, unsigned rgb);
/* RGBA bytes (R, G, B, A in memory), sw x sh, drawn into dw x dh at (dx, dy); with repeat the image tiles the clip */
void     vgui_blit_rgba(const uint32_t *src, int sw, int sh, int dx, int dy, int dw, int dh, unsigned bg_rgb, int repeat_x, int repeat_y);

/* ---- fonts ------------------------------------------------------------------------------------------------------ */
enum { VF_SMALL, VF_NORMAL, VF_BOLD, VF_LARGE, VF_XLARGE, VF_MONO };
int      vgui_font_select(int px, int bold, int mono);            /* a VF_* for a CSS font */
int      vgui_font_ascent(int font);
int      vgui_font_height(int font);
int      vgui_text_width(int font, const char *utf8, size_t len);
/* the x of the character boundary closest to x, and its byte offset */
size_t   vgui_text_position(int font, const char *utf8, size_t len, int x, int *actual_x);
void     vgui_text(int font, int x, int baseline_y, const char *utf8, size_t len, unsigned rgb);

/* ---- network ---------------------------------------------------------------------------------------------------- */
int      vnet_resolve(const char *host, uint32_t *ip);
int      vnet_connect(uint32_t ip, int port);                     /* a socket handle, or < 0 */
long     vnet_send(int sock, const void *buf, size_t n);
long     vnet_recv(int sock, void *buf, size_t n, unsigned timeout_ms);   /* > 0 data, 0 closed, -12 nothing yet, < 0 error */
void     vnet_close(int sock);
void    *vtls_open(int sock, const char *host, int insecure);     /* NULL on failure; see vtls_error() */
long     vtls_send(void *t, const void *buf, size_t n);
long     vtls_recv(void *t, void *buf, size_t n, unsigned timeout_ms);
void     vtls_close(void *t);
const char *vtls_error(void);
int      vtls_cert_failure(void);
int      vtls_verified(void *t);

#endif
