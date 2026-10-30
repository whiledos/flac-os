/* Settings files (key=value) and the shared Fluent-style theme. */
#ifndef THEME_H
#define THEME_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

/* Settings live in ~/.config of the signed-in user (see the account syscalls). */
const char *theme_home(void);                 /* the signed-in user's home directory */
const char *theme_config_dir(void);           /* <home>/.config */
const char *cfg_path(const char *file);       /* <home>/.config/<file>; valid until the next call */
void theme_user_refresh(void);                /* look up who is signed in again (the desktop calls it after a sign-in) */
#define DESKTOP_INI  cfg_path("desktop.ini")

typedef struct CFG {
    int  n;
    char key[40][24];
    char val[40][72];
} CFG;

bool        cfg_load(CFG *c, const char *path);
const char *cfg_get(const CFG *c, const char *key, const char *def);
int         cfg_geti(const CFG *c, const char *key, int def);
void        cfg_set(CFG *c, const char *key, const char *val);
void        cfg_seti(CFG *c, const char *key, int v);
bool        cfg_save(const CFG *c, const char *path);

#define ACCENT_COUNT 8
extern const uint32_t AccentPresets[ACCENT_COUNT];
extern const char *const AccentNames[ACCENT_COUNT];

typedef struct THEME {
    bool     dark;
    int      accent_idx;
    uint32_t accent, accent_hover, accent_press, on_accent;
    uint32_t bg, surface, surface2, text, text2, text3, border, hover, press, layer, taskbar;
    int      wallpaper;
    bool     align_center, clock24, show_seconds, layout_ru;
    bool     animations, desktop_icons, big_cursor;
    int      anim_speed;      /* 0 fast, 1 normal, 2 slow */
    int      font_family;     /* 0 Inter, 1 Segoe UI, 2 Arial, 3 Calibri, 4 Tahoma (the Windows ones are baked from the fonts of a Windows PC) */
    int      res_w, res_h;
    int      hz;              /* refresh rate of the compositor, 30..240 (60 by default) */
} THEME;

extern THEME Th;

void theme_load(void);      /* reads DESKTOP_INI (defaults if missing) and derives the colours */
void theme_apply(void);     /* recomputes derived colours from dark/accent_idx */
bool theme_save(void);

#endif
