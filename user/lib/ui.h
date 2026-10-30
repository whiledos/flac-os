/* Fluent-style widgets and vector icons, drawn with the current theme (Th). */
#ifndef UI_H
#define UI_H

#include "gfx.h"
#include "theme.h"

enum {
    ICON_FOLDER, ICON_FILE, ICON_TERMINAL, ICON_NOTEPAD, ICON_CHART, ICON_CLOCK, ICON_GEAR, ICON_START,
    ICON_DISPLAY, ICON_BRUSH, ICON_KEYBOARD, ICON_INFO, ICON_UP, ICON_REFRESH, ICON_PLUS, ICON_TRASH,
    ICON_SEARCH, ICON_POWER, ICON_CLOSE, ICON_MIN, ICON_MAX, ICON_RESTORE, ICON_CHEVRON_R, ICON_CHEVRON_D,
    ICON_CHECK, ICON_PERSON, ICON_LIST, ICON_GRID, ICON_RENAME, ICON_HOME, ICON_SAVE, ICON_ARROW_L, ICON_ARROW_R,
    ICON_BROWSER, ICON_LOCK, ICON_RELOAD, ICON_STAR,
    /* monochrome glyph versions of the app icons (navigation lists, menus) */
    ICON_G_CLOCK, ICON_G_APPS, ICON_G_FOLDER, ICON_G_FILE, ICON_G_GEAR, ICON_G_CHART, ICON_G_GLOBE, ICON_INSTALL, ICON_CALC, ICON_NETSURF,
    ICON_COUNT,
};

/* draws an icon centred at (cx,cy); 'color' is the main colour (app icons use their own palette) */
void ui_icon(CANVAS *c, int icon, int cx, int cy, int size, uint32_t color);

enum { UI_NORMAL = 0, UI_HOVER = 1, UI_PRESSED = 2, UI_DISABLED = 3 };

void ui_card(CANVAS *c, int x, int y, int w, int h);
void ui_button(CANVAS *c, int x, int y, int w, int h, const char *label, int state, bool accent);
void ui_icon_button(CANVAS *c, int x, int y, int w, int h, int icon, const char *label, int state);
void ui_toggle(CANVAS *c, int x, int y, bool on, int state);                   /* 40x20 */
void ui_flac_mark(CANVAS *c, int cx, int cy, int size, uint32_t color);      /* the three-diagonal FlacOS logo */
void ui_toggle_p(CANVAS *c, int x, int y, int p256, int state);               /* animated, 40x22 */
void ui_checkbox(CANVAS *c, int x, int y, bool on);                             /* 18x18 */
void ui_radio(CANVAS *c, int x, int y, bool on);                                /* 18x18 */
void ui_scrollbar(CANVAS *c, int x, int y, int h, int pos, int view, int total);
void ui_field(CANVAS *c, int x, int y, int w, int h, const char *text, bool focused);
void ui_nav_item(CANVAS *c, int x, int y, int w, int h, int icon, const char *label, bool selected, bool hover);

/* a popup menu drawn inside the window: rows of 28 px, separators of 9 px above the rows that have sep set */
typedef struct UI_MENU_ITEM { const char *label; int id; bool sep, check, disabled; } UI_MENU_ITEM;
int  ui_menu_height(const UI_MENU_ITEM *it, int n);
void ui_menu_draw(CANVAS *c, const UI_MENU_ITEM *it, int n, int x, int y, int w, int hover);
int  ui_menu_hit(const UI_MENU_ITEM *it, int n, int x, int y, int w, int mx, int my);      /* the row under (mx, my), or -1 */

#endif
