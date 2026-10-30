/* files - the file browser: a translucent sidebar of favourites, Up and New folder, one list, and a context menu like a
 * desktop file manager has: Open, Open with Notepad, Cut, Copy, Paste, Delete (asks first), Rename, Properties, and on an empty
 * place New folder, New text document, Paste, Sort by and Refresh. The same keys work: Ctrl+C, Ctrl+X, Ctrl+V, F2, F5, Delete.
 * The clipboard is a small file (see fileops.c), so Cut here and Paste in another Files window or on the desktop work too. */
#include "gui.h"
#include "fileops.h"

#define SIDE_W  176
#define ROW_H   24
#define FOOT_H  30
#define LIST_Y  74
#define MAXENT  512
#define MENU_W  224

typedef struct ENT { char name[96]; uint64_t size; uint16_t date, time; bool dir; } ENT;

enum { SORT_NAME, SORT_SIZE, SORT_TYPE, SORT_DATE };
enum { MD_NONE, MD_DELETE, MD_PROPS, MD_RENAME };
enum { A_OPEN = 1, A_NOTEPAD, A_CUT, A_COPY, A_PASTE, A_DELETE, A_RENAME, A_PROPS, A_NEWDIR, A_NEWTXT, A_REFRESH, A_SORT_NAME, A_SORT_SIZE, A_SORT_TYPE, A_SORT_DATE, A_TERMINAL };

static GUI_WINDOW *Win;
static char Path[256] = "/home/admin", HomePath[96] = "/home/admin";
static ENT *Ents;
static int NEnts, Sel = -1, Top, Sort = SORT_NAME;
static int Hover = -1;                 /* 0..2 favourites, 10 Up, 11 New folder, 100+i rows */
static uint32_t Prev;
static uint64_t LastClick;
static int LastRow = -1;

static UI_MENU_ITEM Menu[14];          /* the context menu */
static int MenuN, MenuX, MenuY, MenuHover = -1;
static bool MenuOpen;

static int Modal = MD_NONE;
static char RenameBuf[96];
static bool RenameFresh;               /* the name is selected: the first key replaces it */
static char Msg[96];
static uint64_t MsgT;
static char ClipPath[256];             /* what the clipboard holds (shown dimmed while it is cut) */
static bool ClipCut, ClipHas;

static const struct { const char *label, *path; } Favs[3] = { { "Home", HomePath }, { "Root", "/" }, { "System", "/usr" } };

static void Say(const char *m) { strlcpy(Msg, m, sizeof(Msg)); MsgT = u_ticks(); }

static void ClipRefresh(void) { ClipHas = fo_clip_get(ClipPath, sizeof(ClipPath), &ClipCut); }

static int Cmp(const ENT *a, const ENT *b)
{
    if (a->dir != b->dir) return a->dir ? -1 : 1;
    int r = 0;
    if (Sort == SORT_SIZE) r = a->size < b->size ? -1 : a->size > b->size ? 1 : 0;
    else if (Sort == SORT_TYPE) r = stricmp(fo_type(a->name, a->dir), fo_type(b->name, b->dir));
    else if (Sort == SORT_DATE) { uint32_t da = (uint32_t)a->date << 16 | a->time, db = (uint32_t)b->date << 16 | b->time; r = da > db ? -1 : da < db ? 1 : 0; }
    return r ? r : stricmp(a->name, b->name);
}

static void Load(void)
{
    NEnts = 0; Sel = -1; Top = 0;
    ABI_DIRENT d;
    for (int i = 0; NEnts < MAXENT && u_readdir(Path, i, &d) == 0; i++) {
        if (d.name[0] == '.') continue;
        ENT *e = &Ents[NEnts++];
        strlcpy(e->name, d.name, sizeof(e->name));
        e->size = d.size; e->date = d.date; e->time = d.time;
        e->dir = (d.attr & ABI_ATTR_DIR) != 0;
    }
    for (int i = 1; i < NEnts; i++) {                       /* insertion sort: folders first, then by the chosen column */
        ENT t = Ents[i];
        int j = i - 1;
        while (j >= 0 && Cmp(&Ents[j], &t) > 0) { Ents[j + 1] = Ents[j]; j--; }
        Ents[j + 1] = t;
    }
    ClipRefresh();
}

static void Reselect(const char *name)                       /* after a change: keep the item selected */
{
    Load();
    for (int i = 0; i < NEnts; i++) if (!strcmp(Ents[i].name, name)) { Sel = i; return; }
}

static void FullPath(int i, char *out, size_t cap) { fo_join(out, cap, Path, Ents[i].name); }

static void GoUp(void)
{
    if (!strcmp(Path, "/")) return;
    char *s = strrchr(Path, '/');
    if (s == Path) Path[1] = 0; else if (s) *s = 0;
    Load();
}

static void Open(int i)
{
    if (i < 0 || i >= NEnts) return;
    char p[256];
    FullPath(i, p, sizeof(p));
    if (Ents[i].dir) { strlcpy(Path, p, sizeof(Path)); Load(); }
    else u_spawn("notepad", p);
}

static void NewFolder(void)
{
    char p[256];
    if (fo_new_folder(Path, p, sizeof(p))) { Reselect(fo_base(p)); Modal = MD_RENAME; RenameFresh = true; strlcpy(RenameBuf, Ents[Sel].name, sizeof(RenameBuf)); }
    else { Load(); Say("Could not create the folder"); }
}

static void NewText(void)
{
    char p[256];
    if (fo_new_text(Path, p, sizeof(p))) { Reselect(fo_base(p)); Modal = MD_RENAME; RenameFresh = true; strlcpy(RenameBuf, Ents[Sel].name, sizeof(RenameBuf)); }
    else { Load(); Say("Could not create the file"); }
}

static void DoDelete(void)
{
    if (Sel < 0 || Sel >= NEnts) return;
    char p[256];
    FullPath(Sel, p, sizeof(p));
    bool ok = fo_remove(p);
    Load();
    Say(ok ? "Deleted" : "Could not delete it");
}

static void DoClip(bool cut)
{
    if (Sel < 0 || Sel >= NEnts) return;
    char p[256];
    FullPath(Sel, p, sizeof(p));
    fo_clip_set(p, cut);
    ClipRefresh();
    Say(cut ? "Cut: paste it where you want it" : "Copied");
}

static void DoPaste(void)
{
    char out[256];
    ClipRefresh();
    if (!ClipHas) { Say("The clipboard is empty"); return; }
    if (fo_paste(Path, out, sizeof(out))) { Reselect(fo_base(out)); Say("Pasted"); }
    else { Load(); Say("Could not paste here"); }
}

static void CommitRename(void)
{
    Modal = MD_NONE;
    if (Sel < 0 || Sel >= NEnts) return;
    char name[96];
    int n = 0;
    for (const char *s = RenameBuf; *s && n < 90; s++) if (*s != '/' && *s != '\\') name[n++] = *s;
    while (n && name[n - 1] == ' ') n--;
    name[n] = 0;
    if (!n || !strcmp(name, Ents[Sel].name)) return;
    char from[256], to[256];
    FullPath(Sel, from, sizeof(from));
    fo_join(to, sizeof(to), Path, name);
    if (fo_exists(to)) { Say("That name is already taken"); return; }
    if (u_rename(from, to) == 0) { Reselect(name); Say("Renamed"); } else Say("Could not rename it");
}

static int Rows(void) { int r = (Win->h - LIST_Y - FOOT_H) / ROW_H; return r < 1 ? 1 : r; }

static void SizeText(uint64_t n, char *out, size_t cap)
{
    if (n < 1024) RtlFormat(out, cap, "%llu B", (unsigned long long)n);
    else if (n < 1024 * 1024) RtlFormat(out, cap, "%llu.%llu KB", (unsigned long long)(n >> 10), (unsigned long long)(n % 1024 * 10 / 1024));
    else RtlFormat(out, cap, "%llu.%llu MB", (unsigned long long)(n >> 20), (unsigned long long)((n >> 10) % 1024 * 10 / 1024));
}

/* ---- the context menu ---- */

static void Add(const char *label, int id, bool sep, bool check, bool disabled)
{
    if (MenuN < 14) Menu[MenuN++] = (UI_MENU_ITEM){ label, id, sep, check, disabled };
}

static void ShowMenu(int x, int y, int row)
{
    ClipRefresh();
    MenuN = 0;
    if (row >= 0) {
        bool dir = Ents[row].dir;
        Add(dir ? "Open" : "Open with Notepad", A_OPEN, false, false, false);
        Add("Cut", A_CUT, true, false, false);
        Add("Copy", A_COPY, false, false, false);
        Add("Delete", A_DELETE, true, false, false);
        Add("Rename", A_RENAME, false, false, false);
        Add("Properties", A_PROPS, true, false, false);
    } else {
        Add("Sort by name", A_SORT_NAME, false, Sort == SORT_NAME, false);
        Add("Sort by size", A_SORT_SIZE, false, Sort == SORT_SIZE, false);
        Add("Sort by type", A_SORT_TYPE, false, Sort == SORT_TYPE, false);
        Add("Sort by date", A_SORT_DATE, false, Sort == SORT_DATE, false);
        Add("Refresh", A_REFRESH, true, false, false);
        Add("New folder", A_NEWDIR, true, false, false);
        Add("New text document", A_NEWTXT, false, false, false);
        Add("Paste", A_PASTE, true, false, !ClipHas);
        Add("Open in Terminal", A_TERMINAL, true, false, false);
        Add("Properties", A_PROPS, false, false, false);
    }
    int h = ui_menu_height(Menu, MenuN);
    MenuX = x + MENU_W > Win->w - 4 ? Win->w - MENU_W - 4 : x;
    MenuY = y + h > Win->h - 4 ? Win->h - h - 4 : y;
    if (MenuX < 4) MenuX = 4;
    if (MenuY < 4) MenuY = 4;
    MenuHover = -1;
    MenuOpen = true;
}

static void Run(int id)
{
    switch (id) {
    case A_OPEN: case A_NOTEPAD: Open(Sel); break;
    case A_CUT: DoClip(true); break;
    case A_COPY: DoClip(false); break;
    case A_PASTE: DoPaste(); break;
    case A_DELETE: if (Sel >= 0) Modal = MD_DELETE; break;
    case A_RENAME: if (Sel >= 0) { Modal = MD_RENAME; RenameFresh = true; strlcpy(RenameBuf, Ents[Sel].name, sizeof(RenameBuf)); } break;
    case A_PROPS: Modal = MD_PROPS; break;
    case A_NEWDIR: NewFolder(); break;
    case A_NEWTXT: NewText(); break;
    case A_REFRESH: Load(); Say("Refreshed"); break;
    case A_SORT_NAME: Sort = SORT_NAME; Load(); break;
    case A_SORT_SIZE: Sort = SORT_SIZE; Load(); break;
    case A_SORT_TYPE: Sort = SORT_TYPE; Load(); break;
    case A_SORT_DATE: Sort = SORT_DATE; Load(); break;
    case A_TERMINAL: u_spawn("terminal", ""); break;
    }
}

/* ---- drawing ---- */

static void DrawCard(CANVAS *c, int w, int h, int *ox, int *oy)
{
    gfx_fill_a(c, 0, 0, Win->w, Win->h, 0x000000, 90);
    int x = (Win->w - w) / 2, y = (Win->h - h) / 2;
    gfx_shadow(c, x, y, w, h, 14, 18, 6, 80);
    gfx_round_fill(c, x, y, w, h, 14, Th.surface2, 255);
    gfx_round_outline(c, x, y, w, h, 14, Th.border, 255);
    *ox = x; *oy = y;
}

static void Row(CANVAS *c, FONT *f, int x, int y, const char *k, const char *v, int w)
{
    gfx_text_f(c, f, x, y, k, Th.text3, 255);
    char fit[160];
    gfx_text_fit(f, v, w - 110, fit, sizeof(fit));
    gfx_text_f(c, f, x + 100, y, fit, Th.text, 255);
}

static void DrawModal(CANVAS *c)
{
    FONT *f = gfx_font(FONT_UI), *fb = gfx_font(FONT_UI_B);
    int x, y;
    if (Modal == MD_DELETE && Sel >= 0 && Sel < NEnts) {
        DrawCard(c, 380, 170, &x, &y);
        gfx_text_f(c, fb, x + 24, y + 22, "Delete this item?", Th.text, 255);
        char nm[120];
        gfx_text_fit(f, Ents[Sel].name, 330, nm, sizeof(nm));
        gfx_text_f(c, f, x + 24, y + 56, nm, Th.accent, 255);
        gfx_text_f(c, f, x + 24, y + 80, Ents[Sel].dir ? "The folder and everything in it will be removed." : "It will be removed for good.", Th.text2, 255);
        ui_button(c, x + 380 - 24 - 110 - 10 - 90, y + 170 - 56, 90, 34, "Cancel", Hover == 202 ? UI_HOVER : UI_NORMAL, false);
        ui_button(c, x + 380 - 24 - 110, y + 170 - 56, 110, 34, "Delete", Hover == 201 ? UI_HOVER : UI_NORMAL, true);
    } else if (Modal == MD_PROPS) {
        bool here = Sel < 0 || Sel >= NEnts;                   /* no selection: the folder itself */
        char p[256], line[96];
        if (here) strlcpy(p, Path, sizeof(p)); else FullPath(Sel, p, sizeof(p));
        ABI_STAT st;
        u_stat(p, &st);
        bool dir = here ? true : Ents[Sel].dir;
        DrawCard(c, 420, 270, &x, &y);
        ui_icon(c, dir ? ICON_FOLDER : ICON_FILE, x + 46, y + 50, 44, Th.accent);
        char nm[120];
        gfx_text_fit(fb, here ? (strcmp(Path, "/") ? fo_base(Path) : "Root") : Ents[Sel].name, 300, nm, sizeof(nm));
        gfx_text_f(c, fb, x + 84, y + 34, nm, Th.text, 255);
        gfx_hline(c, x + 24, y + 86, 372, Th.border);
        int files = 0, dirs = 0;
        uint64_t total = dir ? fo_size(p, &files, &dirs) : st.size;
        Row(c, f, x + 24, y + 102, "Type", fo_type(here ? "" : Ents[Sel].name, dir), 372);
        char loc[256];
        strlcpy(loc, p, sizeof(loc));
        if (!here || strcmp(Path, "/")) { char *s = strrchr(loc, '/'); if (s == loc) loc[1] = 0; else if (s) *s = 0; }
        Row(c, f, x + 24, y + 128, "Location", loc, 372);
        char sz[40];
        SizeText(total, sz, sizeof(sz));
        if (dir) RtlFormat(line, sizeof(line), "%s  (%d files, %d folders)", sz, files, dirs);
        else RtlFormat(line, sizeof(line), "%s  (%llu bytes)", sz, (unsigned long long)st.size);
        Row(c, f, x + 24, y + 154, "Size", line, 372);
        fo_date(st.date, st.time, line, sizeof(line));
        Row(c, f, x + 24, y + 180, "Modified", line, 372);
        ui_button(c, x + 420 - 24 - 90, y + 270 - 56, 90, 34, "OK", Hover == 203 ? UI_HOVER : UI_NORMAL, true);
    }
}

static void Draw(void)
{
    CANVAS *c = &Win->cv;
    FONT *f = gfx_font(FONT_UI), *fs = gfx_font(FONT_UI_S);
    gfx_fill(c, 0, 0, Win->w, Win->h, Th.surface);

    /* the sidebar is see-through: the window manager lets the blurred wallpaper show through it */
    gfx_fill_t(c, 0, 0, SIDE_W, Win->h, Th.dark ? 0x2A2A2E : 0xB6B6BB, Th.dark ? 70 : 85);
    gfx_text_f(c, f, 20, 12, "Favorites", Th.text3, 255);
    for (int i = 0; i < 3; i++) {
        bool cur = !strcmp(Path, Favs[i].path);
        int y = 40 + i * 36;
        if (cur) gfx_round_fill(c, 10, y, SIDE_W - 20, 32, 8, Th.accent, 255);
        else if (Hover == i) gfx_round_fill(c, 10, y, SIDE_W - 20, 32, 8, Th.hover, 150);
        gfx_text_f(c, f, 28, y + (32 - font_height(f)) / 2, Favs[i].label, cur ? Th.on_accent : Th.text, 255);
    }

    /* toolbar and path */
    int bx = SIDE_W + 14;
    gfx_round_fill(c, bx, 8, 60, 32, 7, Hover == 10 ? Th.press : Th.hover, 255);
    gfx_text_c(c, f, bx + 30, 8 + (32 - font_height(f)) / 2, "Up", Th.text);
    gfx_round_fill(c, bx + 70, 8, 112, 32, 7, Hover == 11 ? Th.press : Th.hover, 255);
    gfx_text_c(c, f, bx + 70 + 56, 8 + (32 - font_height(f)) / 2, "New folder", Th.text);
    char fit[256];
    gfx_text_fit(f, Path, Win->w - SIDE_W - 40, fit, sizeof(fit));
    gfx_text_f(c, f, bx, 48, fit, Th.accent, 255);

    /* the list */
    int rows = Rows();
    int lx = SIDE_W + 8, lw = Win->w - lx - 8;
    for (int r = 0; r < rows && Top + r < NEnts; r++) {
        ENT *e = &Ents[Top + r];
        int y = LIST_Y + r * ROW_H;
        bool sel = Top + r == Sel;
        char full[256];
        fo_join(full, sizeof(full), Path, e->name);
        bool cut = ClipHas && ClipCut && !strcmp(full, ClipPath);
        if (sel) gfx_fill(c, lx, y, lw, ROW_H, Th.accent);
        else if (Hover == 100 + r) gfx_fill(c, lx, y, lw, ROW_H, Th.hover);
        ui_icon(c, e->dir ? ICON_G_FOLDER : ICON_G_FILE, lx + 16, y + ROW_H / 2, 16, sel ? Th.on_accent : (cut ? Th.text3 : e->dir ? Th.accent : Th.text2));
        uint32_t tc = sel ? Th.on_accent : (cut ? Th.text3 : Th.text);
        if (sel && Modal == MD_RENAME) {                                       /* the name becomes a text field */
            gfx_round_fill(c, lx + 30, y + 1, lw - 250, ROW_H - 2, 4, Th.surface, 255);
            gfx_round_outline(c, lx + 30, y + 1, lw - 250, ROW_H - 2, 4, Th.accent, 255);
            if (RenameFresh) gfx_fill_a(c, lx + 34, y + 3, gfx_text_wf(f, RenameBuf) + 4, ROW_H - 6, Th.accent, 110);
            gfx_text_f(c, f, lx + 36, y + (ROW_H - font_height(f)) / 2, RenameBuf, Th.text, 255);
            gfx_fill(c, lx + 37 + gfx_text_wf(f, RenameBuf), y + 4, 2, ROW_H - 8, Th.accent);
        } else {
            char nm[100];
            gfx_text_fit(f, e->name, lw - 300, nm, sizeof(nm));
            gfx_text_f(c, f, lx + 34, y + (ROW_H - font_height(f)) / 2, nm, tc, 255);
        }
        char info[24], when[24];
        if (e->dir) info[0] = 0; else SizeText(e->size, info, sizeof(info));
        gfx_text_f(c, f, lx + lw - 20 - gfx_text_wf(f, info), y + (ROW_H - font_height(f)) / 2, info, sel ? Th.on_accent : Th.text3, 255);
        fo_date(e->date, e->time, when, sizeof(when));
        gfx_text_f(c, fs, lx + lw - 196, y + (ROW_H - font_height(fs)) / 2, when, sel ? Th.on_accent : Th.text3, 255);
    }
    if (!NEnts) gfx_text_f(c, f, lx + 16, LIST_Y + 6, "This folder is empty", Th.text3, 255);

    char foot[160];
    if (Msg[0] && u_ticks() - MsgT < 4000) strlcpy(foot, Msg, sizeof(foot));
    else {
        Msg[0] = 0;
        RtlFormat(foot, sizeof(foot), "%d item%s     right click for more, Ctrl+C / X / V, F2 rename, Del delete", NEnts, NEnts == 1 ? "" : "s");
    }
    gfx_text_f(c, fs, lx + 8, Win->h - FOOT_H + 8, foot, Th.text2, 255);

    if (Modal == MD_DELETE || Modal == MD_PROPS) DrawModal(c);
    if (MenuOpen) ui_menu_draw(c, Menu, MenuN, MenuX, MenuY, MENU_W, MenuHover);
    gui_present_all(Win);
}

static int HitTest(int x, int y)
{
    if (Modal == MD_DELETE) {
        int cx = (Win->w - 380) / 2, cy = (Win->h - 170) / 2;
        if (y >= cy + 114 && y < cy + 148) {
            if (x >= cx + 380 - 24 - 110 && x < cx + 380 - 24) return 201;
            if (x >= cx + 380 - 24 - 110 - 10 - 90 && x < cx + 380 - 24 - 110 - 10) return 202;
        }
        return -1;
    }
    if (Modal == MD_PROPS) {
        int cx = (Win->w - 420) / 2, cy = (Win->h - 270) / 2;
        if (y >= cy + 214 && y < cy + 248 && x >= cx + 420 - 24 - 90 && x < cx + 420 - 24) return 203;
        return -1;
    }
    for (int i = 0; i < 3; i++) if (x < SIDE_W && y >= 40 + i * 36 && y < 72 + i * 36) return i;
    int bx = SIDE_W + 14;
    if (y >= 8 && y < 40 && x >= bx && x < bx + 60) return 10;
    if (y >= 8 && y < 40 && x >= bx + 70 && x < bx + 182) return 11;
    if (x >= SIDE_W && y >= LIST_Y) {
        int r = (y - LIST_Y) / ROW_H;
        if (r < Rows() && Top + r < NEnts) return 100 + r;
    }
    return -1;
}

static void TypeRename(int code)
{
    if (RenameFresh && (code == '\b' || (code >= 0x20 && code < 0x10000))) { RenameBuf[0] = 0; RenameFresh = false; if (code == '\b') return; }
    size_t l = strlen(RenameBuf);
    if (code == '\b') { while (l > 0 && ((uint8_t)RenameBuf[l - 1] & 0xC0) == 0x80) l--; if (l > 0) RenameBuf[l - 1] = 0; return; }
    if (code >= 0x20 && code < 0x10000) {
        char enc[4];
        int n = utf8_encode((uint32_t)code, enc);
        if (l + (size_t)n < sizeof(RenameBuf) - 1) { memcpy(RenameBuf + l, enc, (size_t)n); RenameBuf[l + (size_t)n] = 0; }
    }
}

int main(const char *args)
{
    Ents = malloc(sizeof(ENT) * MAXENT);
    Win = gui_create(780, 480, "Files");
    if (!Ents || !Win) return 1;
    gui_set_icon(Win, ICON_FOLDER);
    gui_set_translucent(Win);
    gui_set_min_size(Win, 420, 260);
    strlcpy(HomePath, theme_home(), sizeof(HomePath));
    strlcpy(Path, HomePath, sizeof(Path));
    if (args && args[0] == '/') strlcpy(Path, args, sizeof(Path));
    Load();
    Draw();

    for (;;) {
        GUI_EVENT ev;
        if (!gui_next(Win, &ev, Msg[0] ? 1000 : 0xFFFFFFFF)) { Draw(); continue; }
        if (ev.type == EV_CLOSE) break;
        if (ev.type == EV_MOUSE) {
            bool left = (ev.buttons & 1) && !(Prev & 1), right = (ev.buttons & 2) && !(Prev & 2);
            Prev = ev.buttons;
            if (MenuOpen) {
                MenuHover = ui_menu_hit(Menu, MenuN, MenuX, MenuY, MENU_W, ev.x, ev.y);
                if (left || right) {
                    int act = MenuHover >= 0 && !Menu[MenuHover].disabled ? Menu[MenuHover].id : 0;
                    bool inside = ev.x >= MenuX && ev.x < MenuX + MENU_W && ev.y >= MenuY && ev.y < MenuY + ui_menu_height(Menu, MenuN);
                    MenuOpen = false;
                    if (act) Run(act);
                    if (inside) { Draw(); continue; }
                }
            }
            Hover = HitTest(ev.x, ev.y);
            if (Modal == MD_DELETE || Modal == MD_PROPS) {
                if (left) {
                    if (Hover == 201) { Modal = MD_NONE; DoDelete(); }
                    else if (Hover == 202 || Hover == 203) Modal = MD_NONE;
                }
                Draw();
                continue;
            }
            if (Modal == MD_RENAME && (left || right)) CommitRename();
            if (ev.wheel) { Top -= ev.wheel; if (Top > NEnts - Rows()) Top = NEnts - Rows(); if (Top < 0) Top = 0; }
            if (right && ev.x >= SIDE_W && ev.y >= LIST_Y) {
                if (Hover >= 100) Sel = Top + Hover - 100; else Sel = -1;
                ShowMenu(ev.x, ev.y, Sel);
            } else if (left && Hover >= 0) {
                if (Hover < 3) { strlcpy(Path, Favs[Hover].path, sizeof(Path)); Load(); }
                else if (Hover == 10) GoUp();
                else if (Hover == 11) NewFolder();
                else {
                    int row = Top + Hover - 100;
                    uint64_t now = u_ticks();
                    if (row == LastRow && now - LastClick < 450) { Open(row); LastRow = -1; }
                    else { Sel = row; LastRow = row; LastClick = now; }
                }
            } else if (left && ev.x >= SIDE_W && ev.y >= LIST_Y) Sel = -1;
        } else if (ev.type == EV_KEY) {
            if (MenuOpen) { if (ev.code == 27) MenuOpen = false; Draw(); continue; }
            if (Modal == MD_RENAME) {
                if (ev.code == '\n') CommitRename();
                else if (ev.code == 27) Modal = MD_NONE;
                else TypeRename(ev.code);
            } else if (Modal != MD_NONE) {
                if (ev.code == '\n') { bool del = Modal == MD_DELETE; Modal = MD_NONE; if (del) DoDelete(); }
                else if (ev.code == 27) Modal = MD_NONE;
            } else if (ev.mods & 2) {                                          /* Ctrl+letter arrives as the control code */
                if (ev.code == 3) DoClip(false);
                else if (ev.code == 24) DoClip(true);
                else if (ev.code == 22) DoPaste();
            } else {
                if (ev.code == ABI_KEY_DOWN && Sel + 1 < NEnts) Sel++;
                else if (ev.code == ABI_KEY_UP && Sel > 0) Sel--;
                else if (ev.code == '\n') Open(Sel);
                else if (ev.code == '\b') GoUp();
                else if (ev.code == ABI_KEY_DELETE && Sel >= 0) Modal = MD_DELETE;
                else if (ev.code == ABI_KEY_F1 + 1 && Sel >= 0) { Modal = MD_RENAME; RenameFresh = true; strlcpy(RenameBuf, Ents[Sel].name, sizeof(RenameBuf)); }
                else if (ev.code == ABI_KEY_F1 + 4) { Load(); Say("Refreshed"); }
                if (Sel >= 0 && Sel < Top) Top = Sel;
                if (Sel >= Top + Rows()) Top = Sel - Rows() + 1;
            }
        }
        Draw();
    }
    gui_destroy(Win);
    return 0;
}
