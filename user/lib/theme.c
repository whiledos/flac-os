#include "ustatic.h"
#include "gfx.h"
#include "theme.h"

bool cfg_load(CFG *c, const char *path)
{
    c->n = 0;
    int fd = u_open(path, OPEN_READ);
    if (fd < 0) return false;
    char buf[2048];
    long n = u_read(fd, buf, sizeof(buf) - 1);
    u_close(fd);
    if (n <= 0) return true;
    buf[n] = 0;
    for (char *line = buf; *line;) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        char *eq = strchr(line, '=');
        if (eq && line[0] != '#' && line[0] != ';') {
            *eq = 0;
            size_t l = strlen(eq + 1);
            if (l && eq[l] == '\r') eq[l] = 0;
            cfg_set(c, line, eq + 1);
        }
        if (!nl) break;
        line = nl + 1;
    }
    return true;
}

const char *cfg_get(const CFG *c, const char *key, const char *def)
{
    for (int i = 0; i < c->n; i++) if (!strcmp(c->key[i], key)) return c->val[i];
    return def;
}

int cfg_geti(const CFG *c, const char *key, int def)
{
    const char *v = cfg_get(c, key, 0);
    if (!v || !*v) return def;
    int sign = 1, r = 0;
    if (*v == '-') { sign = -1; v++; }
    while (*v >= '0' && *v <= '9') r = r * 10 + (*v++ - '0');
    return sign * r;
}

void cfg_set(CFG *c, const char *key, const char *val)
{
    for (int i = 0; i < c->n; i++)
        if (!strcmp(c->key[i], key)) { strlcpy(c->val[i], val, sizeof(c->val[i])); return; }
    if (c->n >= 40) return;
    strlcpy(c->key[c->n], key, sizeof(c->key[0]));
    strlcpy(c->val[c->n], val, sizeof(c->val[0]));
    c->n++;
}

void cfg_seti(CFG *c, const char *key, int v)
{
    char t[16];
    RtlFormat(t, sizeof(t), "%d", v);
    cfg_set(c, key, t);
}

bool cfg_save(const CFG *c, const char *path)
{
    u_mkdir(theme_config_dir());
    int fd = u_open(path, OPEN_WRITE);
    if (fd < 0) return false;
    for (int i = 0; i < c->n; i++) {
        char line[120];
        int n = RtlFormat(line, sizeof(line), "%s=%s\n", c->key[i], c->val[i]);
        u_write(fd, line, (size_t)n);
    }
    u_close(fd);
    return true;
}

/* ---- theme ------------------------------------------------------------------------------------- */

const uint32_t AccentPresets[ACCENT_COUNT] = {
    0x1E9E80, 0x007AFF, 0x6C5CE7, 0x8764B8, 0xC239B3, 0xD13438, 0xF7630C, 0xC19C00,
};
const char *const AccentNames[ACCENT_COUNT] = { "Jade", "Blue", "Indigo", "Purple", "Pink", "Red", "Orange", "Gold" };

THEME Th;

static ABI_USER Me;
static bool MeKnown;

void theme_user_refresh(void)
{
    MeKnown = u_user_info(&Me, -1) == 0;
    if (!MeKnown) { strlcpy(Me.name, "admin", sizeof(Me.name)); strlcpy(Me.home, "/home/admin", sizeof(Me.home)); }
}

const char *theme_home(void)
{
    if (!Me.home[0]) theme_user_refresh();
    return Me.home;
}

const char *theme_config_dir(void)
{
    static char dir[96];
    RtlFormat(dir, sizeof(dir), "%s/.config", theme_home());
    return dir;
}

const char *cfg_path(const char *file)
{
    static char path[128];
    RtlFormat(path, sizeof(path), "%s/.config/%s", theme_home(), file);
    return path;
}

void theme_apply(void)
{
    if (Th.accent_idx < 0 || Th.accent_idx >= ACCENT_COUNT) Th.accent_idx = 0;
    Th.accent = AccentPresets[Th.accent_idx];
    if (Th.dark) {
        Th.bg = 0x202020; Th.surface = 0x2B2B2B; Th.surface2 = 0x333333; Th.layer = 0x1C1C1C;
        Th.text = 0xFFFFFF; Th.text2 = 0xCFCFCF; Th.text3 = 0x8E8E8E;
        Th.border = 0x404040; Th.hover = 0x383838; Th.press = 0x303030; Th.taskbar = 0x1C1C1C;
        Th.accent_hover = gfx_mix(Th.accent, 0xFFFFFF, 36);
        Th.accent_press = gfx_mix(Th.accent, 0x000000, 50);
    } else {
        Th.bg = 0xECECEC; Th.surface = 0xFFFFFF; Th.surface2 = 0xF5F5F7; Th.layer = 0xF2F2F4;
        Th.text = 0x1D1D1F; Th.text2 = 0x515154; Th.text3 = 0x86868B;
        Th.border = 0xD2D2D7; Th.hover = 0xE3E3E8; Th.press = 0xD8D8DE; Th.taskbar = 0xF6F6F8;
        Th.accent_hover = gfx_mix(Th.accent, 0x000000, 30);
        Th.accent_press = gfx_mix(Th.accent, 0x000000, 70);
    }
    Th.on_accent = 0xFFFFFF;
}

void theme_load(void)
{
    CFG c;
    cfg_load(&c, DESKTOP_INI);
    Th.dark = cfg_geti(&c, "dark", 0) != 0;                  /* light, macOS-like by default */
    Th.accent_idx = cfg_geti(&c, "accent", 2);               /* system blue */
    Th.wallpaper = cfg_geti(&c, "wallpaper", 4);
    Th.align_center = cfg_geti(&c, "taskbar_center", 1) != 0;
    Th.clock24 = cfg_geti(&c, "clock24", 1) != 0;
    Th.show_seconds = cfg_geti(&c, "seconds", 0) != 0;
    Th.layout_ru = cfg_geti(&c, "layout_ru", 0) != 0;
    Th.animations = cfg_geti(&c, "animations", 1) != 0;
    Th.anim_speed = cfg_geti(&c, "anim_speed", 1);
    if (Th.anim_speed < 0 || Th.anim_speed > 2) Th.anim_speed = 1;
    Th.font_family = cfg_geti(&c, "font_family", 0);
    if (Th.font_family < 0 || Th.font_family >= FONT_FAMILIES) Th.font_family = 0;
    gfx_set_font_family(Th.font_family);
    Th.desktop_icons = cfg_geti(&c, "desktop_icons", 0) != 0;
    Th.big_cursor = cfg_geti(&c, "big_cursor", 0) != 0;
    Th.res_w = cfg_geti(&c, "res_w", 0);
    Th.res_h = cfg_geti(&c, "res_h", 0);
    Th.hz = cfg_geti(&c, "hz", 60);
    if (Th.hz < 30 || Th.hz > 240) Th.hz = 60;
    theme_apply();
}

bool theme_save(void)
{
    CFG c;
    cfg_load(&c, DESKTOP_INI);
    cfg_seti(&c, "dark", Th.dark);
    cfg_seti(&c, "accent", Th.accent_idx);
    cfg_seti(&c, "wallpaper", Th.wallpaper);
    cfg_seti(&c, "taskbar_center", Th.align_center);
    cfg_seti(&c, "clock24", Th.clock24);
    cfg_seti(&c, "seconds", Th.show_seconds);
    cfg_seti(&c, "layout_ru", Th.layout_ru);
    cfg_seti(&c, "animations", Th.animations);
    cfg_seti(&c, "anim_speed", Th.anim_speed);
    cfg_seti(&c, "font_family", Th.font_family);
    cfg_seti(&c, "desktop_icons", Th.desktop_icons);
    cfg_seti(&c, "big_cursor", Th.big_cursor);
    cfg_seti(&c, "res_w", Th.res_w);
    cfg_seti(&c, "res_h", Th.res_h);
    cfg_seti(&c, "hz", Th.hz);
    return cfg_save(&c, DESKTOP_INI);
}
