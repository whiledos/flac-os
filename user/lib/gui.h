/* Window protocol between applications and the window manager (the "desktop" process, pid 1)
 * plus the client-side API. Windows are shared-memory pixel buffers; the WM draws frames,
 * shadows and the title bar. Windows can be resized: the WM asks, the client reallocates. */
#ifndef GUI_H
#define GUI_H

#include "gfx.h"
#include "theme.h"
#include "ui.h"
#include "ustatic.h"

#define WM_PID 1

enum {
    M_CREATE = 1,      /* app -> WM  MCreate */
    M_CREATED,         /* WM -> app  int32 win id (or -1) */
    M_PRESENT,         /* app -> WM  MPresent */
    M_TITLE,           /* app -> WM  int32 win, char title[] */
    M_DESTROY,         /* app -> WM  int32 win */
    M_KEY,             /* WM -> app  MKey */
    M_MOUSE,           /* WM -> app  MMouse */
    M_CLOSE,           /* WM -> app  int32 win (close button / Alt+F4) */
    M_FOCUS,           /* WM -> app  int32 win, int32 focused */
    M_RESIZE,          /* WM -> app  MSize: please switch to this client size */
    M_RESIZED,         /* app -> WM  MResized: new buffer is ready */
    M_THEME,           /* WM -> app  settings changed, reload the theme */
    M_RELOAD,          /* settings -> WM  re-read desktop.ini (and the video mode) */
    M_MINSIZE,         /* app -> WM  MSize: minimum client size */
    M_ICON,            /* app -> WM  int32 win, int32 icon id (taskbar / title bar) */
    M_GLASS,           /* app -> WM  int32 win: the client uses translucent pixels (top byte = transparency) */
    M_SETMODE,         /* app -> WM  int32 w, h: switch the video mode and ask the user to keep it (reverts after 15 s) */
};

typedef struct { int32_t w, h, shm; char title[40]; } MCreate;
typedef struct { int32_t win, x, y, w, h; } MPresent;
typedef struct { int32_t win, code; uint32_t mods; } MKey;          /* code: Unicode or ABI_KEY_* */
typedef struct { int32_t win, x, y; uint32_t buttons; int32_t wheel; } MMouse;
typedef struct { int32_t win, w, h; } MSize;
typedef struct { int32_t win, shm, w, h; } MResized;

#define EV_NONE   0
#define EV_KEY    1
#define EV_MOUSE  2
#define EV_CLOSE  3
#define EV_FOCUS  4
#define EV_RESIZE 5       /* window->w/h/cv already updated: re-layout and redraw */
#define EV_THEME  6       /* Th already reloaded: redraw */

typedef struct GUI_EVENT {
    int      type;
    int      code;          /* EV_KEY */
    uint32_t mods;
    int      x, y;          /* EV_MOUSE: client coordinates */
    uint32_t buttons;
    int      wheel;
    int      focused;       /* EV_FOCUS */
} GUI_EVENT;

typedef struct GUI_WINDOW {
    int    id;
    int    w, h;
    int    shm;
    CANVAS cv;              /* private back buffer: draw here, then gui_present() copies the rectangle to the window */
    uint32_t *shm_px;       /* the shared buffer the window manager composes from */
} GUI_WINDOW;

GUI_WINDOW *gui_create(int w, int h, const char *title);
void gui_present(GUI_WINDOW *win, int x, int y, int w, int h);
void gui_present_all(GUI_WINDOW *win);
void gui_set_title(GUI_WINDOW *win, const char *title);
void gui_set_icon(GUI_WINDOW *win, int icon);
void gui_set_translucent(GUI_WINDOW *win);          /* pixels written with gfx_fill_t show the blurred wallpaper through the window */
void gui_set_min_size(GUI_WINDOW *win, int w, int h);
void gui_notify_reload(void);                       /* tells the WM that desktop.ini changed */
void gui_set_mode(int w, int h);                    /* asks the WM to change the resolution; the user confirms or it reverts */
void gui_destroy(GUI_WINDOW *win);
/* Returns 1 with an event, 0 on timeout (0 = poll, 0xFFFFFFFF = forever). */
int  gui_next(GUI_WINDOW *win, GUI_EVENT *ev, uint32_t timeout_ms);

#endif
