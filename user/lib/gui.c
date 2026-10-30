#include "gui.h"

static GUI_WINDOW *MapBuffer(GUI_WINDOW *win, int w, int h, int *shm_out)
{
    int shm = u_shm_create((size_t)w * h * 4);
    if (shm < 0) return 0;
    uint32_t *px = u_shm_map(shm);
    if (!px) return 0;
    /* Apps draw into a private buffer: the window manager may compose at any moment (we can be preempted
     * mid-draw), and a half-painted shared buffer is what shows up as flicker. */
    uint32_t *back = calloc((size_t)w * h, 4);
    if (!back) return 0;
    free(win->cv.px);
    win->shm_px = px;
    win->cv.px = back; win->cv.w = w; win->cv.h = h; win->cv.stride = w;
    win->w = w; win->h = h;
    *shm_out = shm;
    return win;
}

GUI_WINDOW *gui_create(int w, int h, const char *title)
{
    theme_load();
    GUI_WINDOW *win = calloc(1, sizeof(*win));
    if (!win || !MapBuffer(win, w, h, &win->shm)) return 0;

    ABI_MSG m;
    memset(&m, 0, sizeof(m));
    m.type = M_CREATE;
    MCreate *c = (MCreate *)m.data;
    c->w = w; c->h = h; c->shm = win->shm;
    strlcpy(c->title, title, sizeof(c->title));
    if (u_msg_send(WM_PID, &m) < 0) return 0;

    int id = -1;
    for (int tries = 0; tries < 20; tries++) {
        if (u_msg_recv(&m, 500) == 1 && m.type == M_CREATED) { id = *(int32_t *)m.data; break; }
    }
    if (id < 0) return 0;
    win->id = id;
    return win;
}

void gui_present(GUI_WINDOW *win, int x, int y, int w, int h)
{
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > win->w) w = win->w - x;
    if (y + h > win->h) h = win->h - y;
    if (w <= 0 || h <= 0) return;
    for (int j = 0; j < h; j++)
        memcpy(win->shm_px + (size_t)(y + j) * win->w + x, win->cv.px + (size_t)(y + j) * win->cv.stride + x, (size_t)w * 4);
    ABI_MSG m;
    memset(&m, 0, sizeof(m));
    m.type = M_PRESENT;
    MPresent *p = (MPresent *)m.data;
    p->win = win->id; p->x = x; p->y = y; p->w = w; p->h = h;
    u_msg_send(WM_PID, &m);
}

void gui_present_all(GUI_WINDOW *win) { gui_present(win, 0, 0, win->w, win->h); }

void gui_set_title(GUI_WINDOW *win, const char *title)
{
    ABI_MSG m;
    memset(&m, 0, sizeof(m));
    m.type = M_TITLE;
    *(int32_t *)m.data = win->id;
    strlcpy((char *)m.data + 4, title, 48);
    u_msg_send(WM_PID, &m);
}

void gui_set_icon(GUI_WINDOW *win, int icon)
{
    ABI_MSG m;
    memset(&m, 0, sizeof(m));
    m.type = M_ICON;
    ((int32_t *)m.data)[0] = win->id;
    ((int32_t *)m.data)[1] = icon;
    u_msg_send(WM_PID, &m);
}

void gui_set_translucent(GUI_WINDOW *win)
{
    ABI_MSG m;
    memset(&m, 0, sizeof(m));
    m.type = M_GLASS;
    *(int32_t *)m.data = win->id;
    u_msg_send(WM_PID, &m);
}

void gui_set_min_size(GUI_WINDOW *win, int w, int h)
{
    ABI_MSG m;
    memset(&m, 0, sizeof(m));
    m.type = M_MINSIZE;
    MSize *s = (MSize *)m.data;
    s->win = win->id; s->w = w; s->h = h;
    u_msg_send(WM_PID, &m);
}

void gui_notify_reload(void)
{
    ABI_MSG m;
    memset(&m, 0, sizeof(m));
    m.type = M_RELOAD;
    u_msg_send(WM_PID, &m);
}

void gui_set_mode(int w, int h)
{
    ABI_MSG m;
    memset(&m, 0, sizeof(m));
    m.type = M_SETMODE;
    ((int32_t *)m.data)[0] = w;
    ((int32_t *)m.data)[1] = h;
    u_msg_send(WM_PID, &m);
}

void gui_destroy(GUI_WINDOW *win)
{
    ABI_MSG m;
    memset(&m, 0, sizeof(m));
    m.type = M_DESTROY;
    *(int32_t *)m.data = win->id;
    u_msg_send(WM_PID, &m);
}

int gui_next(GUI_WINDOW *win, GUI_EVENT *ev, uint32_t timeout_ms)
{
    ABI_MSG m;
    for (;;) {
        if (u_msg_recv(&m, timeout_ms) != 1) return 0;
        memset(ev, 0, sizeof(*ev));
        switch (m.type) {
        case M_KEY: {
            MKey *k = (MKey *)m.data;
            ev->type = EV_KEY; ev->code = k->code; ev->mods = k->mods;
            return 1;
        }
        case M_MOUSE: {
            MMouse *k = (MMouse *)m.data;
            ev->type = EV_MOUSE; ev->x = k->x; ev->y = k->y; ev->buttons = k->buttons; ev->wheel = k->wheel;
            return 1;
        }
        case M_CLOSE: ev->type = EV_CLOSE; return 1;
        case M_FOCUS: ev->type = EV_FOCUS; ev->focused = ((int32_t *)m.data)[1]; return 1;
        case M_THEME: theme_load(); ev->type = EV_THEME; return 1;
        case M_RESIZE: {
            MSize *s = (MSize *)m.data;
            if (s->w == win->w && s->h == win->h) continue;
            int shm;
            if (!MapBuffer(win, s->w, s->h, &shm)) continue;
            ABI_MSG r;
            memset(&r, 0, sizeof(r));
            r.type = M_RESIZED;
            MResized *rr = (MResized *)r.data;
            rr->win = win->id; rr->shm = shm; rr->w = s->w; rr->h = s->h;
            win->shm = shm;
            u_msg_send(WM_PID, &r);
            ev->type = EV_RESIZE; ev->x = s->w; ev->y = s->h;
            return 1;
        }
        default: break;
        }
    }
}
