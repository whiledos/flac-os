/* installer - installs FlacOS on another disk of the computer.
 *
 * It partitions the disk (GPT with one EFI system partition), formats the partition as FAT32, mounts it, copies
 * the running system file by file (boot loader, kernel, programs, settings) and finally creates the user account
 * and applies the language and computer name. Any disk of 64 MB or more works. The disk the system is running from
 * is never written to: the kernel refuses it. */
#include "gui.h"
#include "tls.h"

#define SIDE_W 200
#define CHUNK  128                                  /* sectors per raw transfer */
#define MAXLIST 600

enum { S_WELCOME, S_DISK, S_LANG, S_ACCOUNT, S_READY, S_INSTALL, S_DONE, S_ERROR };
static const char *const StepNames[6] = { "Welcome", "Disk", "Language", "Account", "Install", "Finish" };

typedef struct DISKENT { int index; ABI_DISK d; } DISKENT;
typedef struct ITEM { char path[132]; uint32_t size; bool dir; } ITEM;

static GUI_WINDOW *Win;
static int Step = S_WELCOME;
static DISKENT Disks[8];
static int NDisks, Sel = -1, SysDisk = -1, Hover = -1;
static int Lang;                                    /* 0 English, 1 Russian keyboard layout */
static char User[24] = "admin", Pass[32], Host[28] = "flac";
static int Focus;                                   /* account field with the caret */
static uint32_t Prev;
static int Phase;                                   /* 0 partition+format, 1 list files, 2 copy files, 3 configure */
static ITEM *List;
static int NList, Cur;
static uint64_t BytesTotal, BytesDone;
static char Msg[160], Mount[40];
static bool Configured;
static bool SetupMode;                              /* started by the desktop of a setup disk: a full installer without a system around it */
static uint8_t Buf[CHUNK * 512];

/* ---- helpers --------------------------------------------------------------------------------------------- */

static void Fail(const char *m) { strlcpy(Msg, m, sizeof(Msg)); Step = S_ERROR; }

static void ScanDisks(void)
{
    NDisks = 0; SysDisk = -1; Sel = -1;
    ABI_DISK d;
    for (int i = 0; i < 16 && u_disk_info(i, &d) == 0; i++) {
        if (d.is_system) { SysDisk = i; continue; }
        if (NDisks < 8) { Disks[NDisks].index = i; Disks[NDisks].d = d; NDisks++; }
    }
}

static bool DiskFits(const DISKENT *e) { return e->d.sectors >= 64 * 1024 * 2; }          /* 64 MB: kernel, programs and room to grow */

static uint32_t Crc32(const uint8_t *p, size_t n)
{
    static uint32_t T[256];
    if (!T[1]) for (uint32_t i = 0; i < 256; i++) { uint32_t c = i; for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1; T[i] = c; }
    uint32_t c = 0xFFFFFFFFu;
    while (n--) c = T[(c ^ *p++) & 255] ^ (c >> 8);
    return ~c;
}

static void Put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static void Put64(uint8_t *p, uint64_t v) { Put32(p, (uint32_t)v); Put32(p + 4, (uint32_t)(v >> 32)); }
static void Put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }

static bool WriteZeros(int disk, uint64_t lba, uint64_t count)
{
    memset(Buf, 0, sizeof(Buf));
    while (count) {
        int n = count > CHUNK ? CHUNK : (int)count;
        if (u_disk_write(disk, lba, Buf, n) < 0) return false;
        lba += (uint64_t)n; count -= (uint64_t)n;
    }
    return true;
}

/* GPT with one EFI system partition and a FAT32 file system on it. Mirrors tools/mkimage.py. */
static bool FormatDisk(int disk, uint64_t total)
{
    const uint64_t part_start = 2048, part_sectors = total - part_start - 34;
    const uint32_t spc = part_sectors > 600000 ? 8 : 1, reserved = 32;
    uint8_t guid_disk[16], guid_part[16];
    u_entropy(guid_disk, 16); u_entropy(guid_part, 16);

    /* the front of the disk: protective MBR, GPT header, entries (zeroed, then entry 0 written) */
    if (!WriteZeros(disk, 0, part_start)) return false;
    uint8_t *e = Buf; memset(Buf, 0, sizeof(Buf));
    static const uint8_t esp[16] = { 0x28, 0x73, 0x2A, 0xC1, 0x1F, 0xF8, 0xD2, 0x11, 0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B };
    memcpy(e, esp, 16); memcpy(e + 16, guid_part, 16);
    Put64(e + 32, part_start); Put64(e + 40, part_start + part_sectors - 1);
    static const char nm[] = "FLACOS";
    for (int i = 0; nm[i]; i++) e[56 + 2 * i] = (uint8_t)nm[i];
    static uint8_t entries[128 * 128];
    memset(entries, 0, sizeof(entries));
    memcpy(entries, e, 128);
    uint32_t ecrc = Crc32(entries, sizeof(entries));

    uint8_t mbr[512];
    memset(mbr, 0, sizeof(mbr));
    mbr[446 + 4] = 0xEE; mbr[446 + 1] = 0; mbr[446 + 2] = 2; mbr[446 + 5] = 0xFF; mbr[446 + 6] = 0xFF; mbr[446 + 7] = 0xFF;
    Put32(mbr + 446 + 8, 1); Put32(mbr + 446 + 12, total - 1 > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)(total - 1));
    mbr[510] = 0x55; mbr[511] = 0xAA;
    if (u_disk_write(disk, 0, mbr, 1) < 0) return false;

    for (int pass = 0; pass < 2; pass++) {
        uint8_t h[512];
        memset(h, 0, sizeof(h));
        memcpy(h, "EFI PART", 8); Put32(h + 8, 0x00010000); Put32(h + 12, 92);
        Put64(h + 24, pass ? total - 1 : 1); Put64(h + 32, pass ? 1 : total - 1);
        Put64(h + 40, 34); Put64(h + 48, total - 34); memcpy(h + 56, guid_disk, 16);
        Put64(h + 72, pass ? total - 33 : 2); Put32(h + 80, 128); Put32(h + 84, 128); Put32(h + 88, ecrc);
        Put32(h + 16, Crc32(h, 92));
        if (u_disk_write(disk, pass ? total - 1 : 1, h, 1) < 0) return false;
        for (int s = 0; s < 32; s += 16) if (u_disk_write(disk, (pass ? total - 33 : 2) + (uint64_t)s, entries + s * 512, 16) < 0) return false;
    }

    /* FAT32: geometry exactly as the host-side tool computes it */
    uint32_t fat = 1, clusters;
    for (;;) {
        clusters = (uint32_t)((part_sectors - reserved - 2 * (uint64_t)fat) / spc);
        uint32_t need = (clusters + 2) * 4 / 512 + (((clusters + 2) * 4) % 512 ? 1 : 0);
        if (need <= fat) break;
        fat = need;
    }
    uint8_t boot[512];
    memset(boot, 0, sizeof(boot));
    boot[0] = 0xEB; boot[1] = 0x58; boot[2] = 0x90; memcpy(boot + 3, "FLACOSFS", 8);
    Put16(boot + 11, 512); boot[13] = (uint8_t)spc; Put16(boot + 14, reserved); boot[16] = 2; boot[21] = 0xF8;
    Put16(boot + 24, 63); Put16(boot + 26, 255); Put32(boot + 28, (uint32_t)part_start); Put32(boot + 32, (uint32_t)part_sectors);
    Put32(boot + 36, fat); Put32(boot + 44, 2); Put16(boot + 48, 1); Put16(boot + 50, 6);
    boot[64] = 0x80; boot[66] = 0x29; Put32(boot + 67, Crc32(guid_disk, 16));
    memcpy(boot + 71, "FLACOS     ", 11); memcpy(boot + 82, "FAT32   ", 8);
    boot[510] = 0x55; boot[511] = 0xAA;
    uint8_t fsi[512];
    memset(fsi, 0, sizeof(fsi));
    Put32(fsi, 0x41615252); Put32(fsi + 484, 0x61417272); Put32(fsi + 488, clusters - 1); Put32(fsi + 492, 3); Put32(fsi + 508, 0xAA550000);

    uint64_t p = part_start;
    if (!WriteZeros(disk, p, reserved + 2 * (uint64_t)fat + spc)) return false;            /* headers, both FATs and the root directory */
    if (u_disk_write(disk, p, boot, 1) < 0 || u_disk_write(disk, p + 1, fsi, 1) < 0) return false;
    if (u_disk_write(disk, p + 6, boot, 1) < 0 || u_disk_write(disk, p + 7, fsi, 1) < 0) return false;
    uint8_t first[512];
    memset(first, 0, sizeof(first));
    Put32(first, 0x0FFFFFF8); Put32(first + 4, 0x0FFFFFFF); Put32(first + 8, 0x0FFFFFFF);  /* media, end mark, root directory chain */
    for (int k = 0; k < 2; k++) if (u_disk_write(disk, p + reserved + (uint64_t)k * fat, first, 1) < 0) return false;
    return true;
}

static void AddItem(const char *path, bool dir, uint32_t size)
{
    if (NList >= MAXLIST) return;
    strlcpy(List[NList].path, path, sizeof(List[0].path));
    List[NList].dir = dir; List[NList].size = size;
    NList++;
    BytesTotal += size + 4096;
}

static void Walk(const char *path, int depth)
{
    if (depth > 6) return;
    ABI_DIRENT d;
    for (int i = 0; u_readdir(path, i, &d) == 0; i++) {
        char child[132];
        RtlFormat(child, sizeof(child), "%s/%s", strcmp(path, "/") ? path : "", d.name);
        bool dir = (d.attr & ABI_ATTR_DIR) != 0;
        AddItem(child, dir, dir ? 0 : (uint32_t)d.size);
        if (dir) Walk(child, depth + 1);
    }
}

static void CopyFile(const char *src, const char *dst)
{
    int in = u_open(src, OPEN_READ);
    if (in < 0) return;
    int out = u_open(dst, OPEN_WRITE);
    if (out < 0) { u_close(in); return; }
    long n;
    while ((n = u_read(in, Buf, 32768)) > 0) { u_write(out, Buf, (size_t)n); BytesDone += (uint64_t)n; }
    u_close(in);
    u_close(out);
}

static void WriteFile(const char *path, const char *text)
{
    int fd = u_open(path, OPEN_WRITE);
    if (fd < 0) return;
    u_write(fd, text, strlen(text));
    u_close(fd);
}

static void Hex(const uint8_t *b, int n, char *out) { for (int i = 0; i < n; i++) RtlFormat(out + 2 * i, 3, "%02x", b[i]); }

/* Replaces (or adds) one "key=value" line of an ini file. */
static void SetIni(const char *path, const char *key, const char *val)
{
    char old[1024], out[1100];
    size_t got = 0, o = 0, kl = strlen(key);
    int fd = u_open(path, OPEN_READ);
    if (fd >= 0) { long r = u_read(fd, old, sizeof(old) - 1); got = r > 0 ? (size_t)r : 0; u_close(fd); }
    old[got] = 0;
    for (char *line = old; *line;) {
        char *nl = strchr(line, '\n');
        size_t len = nl ? (size_t)(nl - line) + 1 : strlen(line);
        bool skip = !strncmp(line, key, kl) && line[kl] == '=';
        if (!skip && o + len < sizeof(out) - 64) { memcpy(out + o, line, len); o += len; }
        line += len;
    }
    o += (size_t)RtlFormat(out + o, sizeof(out) - o, "%s=%s\n", key, val);
    out[o] = 0;
    WriteFile(path, out);
}

static void Begin(void)
{
    if (!List) List = malloc(sizeof(ITEM) * MAXLIST);
    if (!List) { Fail("Out of memory."); return; }
    NList = 0; Cur = 0; BytesTotal = 0; BytesDone = 0; Phase = 0; Configured = false;
    Step = S_INSTALL;
}

/* One slice of work per call, so the window keeps redrawing. */
static void Work(void)
{
    int dst = Disks[Sel].index;
    char root[40];
    RtlFormat(root, sizeof(root), "/mnt/hd%dp1", dst + 8);          /* partitions found after boot are numbered disk + 8 */
    if (Phase == 0) {
        if (!FormatDisk(dst, Disks[Sel].d.sectors)) { Fail("Preparing the disk failed."); return; }
        u_disk_rescan(dst);
        ABI_STAT st;
        if (u_stat(root, &st) < 0) { Fail("The new partition could not be mounted."); return; }
        strlcpy(Mount, root, sizeof(Mount));
        Phase = 1;
    } else if (Phase == 1) {
        static const char *const roots[] = { "/EFI", "/boot", "/bin", "/usr", "/etc", "/var" };
        for (size_t i = 0; i < sizeof(roots) / sizeof(roots[0]); i++) { AddItem(roots[i], true, 0); Walk(roots[i], 0); }
        AddItem("/home", true, 0);                                    /* the new account gets its own home below; nobody else's files are copied */
        AddItem("/limine.conf", false, 2048);
        AddItem("/tmp", true, 0); AddItem("/mnt", true, 0);
        Phase = 2;
    } else if (Phase == 2) {
        for (int k = 0; k < 3 && Cur < NList; k++, Cur++) {
            char d[200];
            RtlFormat(d, sizeof(d), "%s%s", Mount, List[Cur].path);
            if (List[Cur].dir) u_mkdir(d); else CopyFile(List[Cur].path, d);
            BytesDone += 4096 * (List[Cur].dir ? 1 : 0);
        }
        if (Cur >= NList) Phase = 3;
    } else {
        char path[160], text[128], salt[17], hex[65], tmp[96];
        uint8_t h[32], sb[8];
        RtlFormat(path, sizeof(path), "%s/etc/hostname", Mount);
        RtlFormat(text, sizeof(text), "%s\n", Host);
        WriteFile(path, text);
        u_entropy(sb, 8); Hex(sb, 8, salt);
        RtlFormat(tmp, sizeof(tmp), "%s:%s", salt, Pass);
        tls_sha256(tmp, strlen(tmp), h); Hex(h, 32, hex);
        /* the account: a lower-case login name, /etc/flac/users.ini (and the legacy user.ini, /etc/passwd) and its home */
        char acct[24];
        int an = 0;
        for (const char *q = User; *q && an < 23; q++) {
            char ch = (*q >= 'A' && *q <= 'Z') ? (char)(*q + 32) : *q;
            if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9' && an) || ch == '_' || (ch == '-' && an)) acct[an++] = ch;
        }
        if (!an) { strlcpy(acct, "admin", sizeof(acct)); an = 5; }
        acct[an] = 0;
        RtlFormat(path, sizeof(path), "%s/etc/flac/users.ini", Mount);
        RtlFormat(text, sizeof(text), "[%s]\nuid=1000\nsalt=%s\nhash=%s\nhome=/home/%s\n\n", acct, Pass[0] ? salt : "", Pass[0] ? hex : "", acct);
        WriteFile(path, text);
        RtlFormat(path, sizeof(path), "%s/etc/flac/user.ini", Mount);
        RtlFormat(text, sizeof(text), "name=%s\nsalt=%s\nhash=%s\n", acct, Pass[0] ? salt : "", Pass[0] ? hex : "");
        WriteFile(path, text);
        RtlFormat(path, sizeof(path), "%s/etc/passwd", Mount);
        RtlFormat(text, sizeof(text), "%s:x:1000:1000:%s:/home/%s:/bin/zsh\n", acct, acct, acct);
        WriteFile(path, text);
        RtlFormat(path, sizeof(path), "%s/home/%s", Mount, acct); u_mkdir(path);
        RtlFormat(path, sizeof(path), "%s/home/%s/.config", Mount, acct); u_mkdir(path);
        RtlFormat(path, sizeof(path), "%s/home/%s/Documents", Mount, acct); u_mkdir(path);
        RtlFormat(path, sizeof(path), "%s/home/%s/.zshrc", Mount, acct);
        WriteFile(path, "# ~/.zshrc - personal zsh startup (alias, export, PROMPT=...)\n");
        RtlFormat(path, sizeof(path), "%s/home/%s/readme.txt", Mount, acct);
        RtlFormat(text, sizeof(text), "Welcome to FlacOS, %s.\n\nThis is your home directory (/home/%s).\nYour settings are in .config.\n", acct, acct);
        WriteFile(path, text);
        RtlFormat(path, sizeof(path), "%s/home/%s/.config/desktop.ini", Mount, acct);
        SetIni(path, "layout_ru", Lang ? "1" : "0");
        RtlFormat(path, sizeof(path), "%s/etc/flac/system.ini", Mount);
        SetIni(path, "session", "desktop");                           /* the installed system starts the desktop, not the setup program */
        RtlFormat(path, sizeof(path), "%s/etc/flac/installed", Mount);
        WriteFile(path, "installed by the FlacOS installer\n");
        Configured = true;
        Step = S_DONE;
    }
}

/* ---- drawing -------------------------------------------------------------------------------------------- */

static int CX(void) { return SIDE_W + 36; }
static int CW(void) { return Win->w - SIDE_W - 72; }

static void Title(const char *t, const char *sub)
{
    gfx_text_f(&Win->cv, gfx_font(FONT_UI_H), CX(), 34, t, Th.text, 255);
    if (sub) gfx_text_f(&Win->cv, gfx_font(FONT_UI), CX(), 70, sub, Th.text2, 255);
}

static void Para(int y, const char *text, uint32_t col)
{
    FONT *f = gfx_font(FONT_UI);
    int w = CW();
    char line[160];
    const char *p = text;
    while (*p) {
        int n = 0, last = 0;
        while (p[n] && n < (int)sizeof(line) - 1) {
            line[n] = p[n]; line[n + 1] = 0;
            if (p[n] == ' ') last = n;
            if (gfx_text_wf(f, line) > w) break;
            n++;
        }
        int take = (p[n] && last) ? last : n;
        memcpy(line, p, (size_t)take); line[take] = 0;
        gfx_text_f(&Win->cv, f, CX(), y, line, col, 255);
        y += 22;
        p += take;
        while (*p == ' ') p++;
    }
}

static void Button(int x, int y, int w, const char *label, bool accent, int id)
{
    ui_button(&Win->cv, x, y, w, 34, label, Hover == id ? UI_HOVER : UI_NORMAL, accent);
}

static void SizeText(uint64_t sectors, char *out, size_t cap)
{
    uint64_t mb = sectors * 512 / (1024 * 1024);
    if (mb >= 1024) RtlFormat(out, cap, "%llu.%llu GB", (unsigned long long)(mb / 1024), (unsigned long long)(mb % 1024 * 10 / 1024));
    else RtlFormat(out, cap, "%llu MB", (unsigned long long)mb);
}

static void Field(int y, const char *label, const char *text, bool secret, bool focused, int id)
{
    CANVAS *c = &Win->cv;
    FONT *f = gfx_font(FONT_UI), *fs = gfx_font(FONT_UI_S);
    gfx_text_f(c, fs, CX() + 2, y - 18, label, Th.text3, 255);
    gfx_round_fill(c, CX(), y, CW(), 38, 10, Th.surface2, 255);
    gfx_round_outline(c, CX(), y, CW(), 38, 10, focused ? Th.accent : Th.border, 255);
    char shown[40];
    if (secret) { size_t n = strlen(text); if (n > 30) n = 30; memset(shown, '*', n); shown[n] = 0; } else strlcpy(shown, text, sizeof(shown));
    gfx_text_f(c, f, CX() + 14, y + (38 - font_height(f)) / 2, shown, Th.text, 255);
    if (focused) gfx_fill(c, CX() + 16 + gfx_text_wf(f, shown), y + 9, 2, 20, Th.accent);
    (void)id;
}

static void Draw(void)
{
    CANVAS *c = &Win->cv;
    FONT *f = gfx_font(FONT_UI), *fs = gfx_font(FONT_UI_S);
    gfx_fill(c, 0, 0, Win->w, Win->h, Th.surface);

    gfx_fill_t(c, 0, 0, SIDE_W, Win->h, Th.dark ? 0x2A2A2E : 0xB6B6BB, Th.dark ? 70 : 85);
    ui_flac_mark(c, 36, 44, 30, Th.accent);
    gfx_text_f(c, gfx_font(FONT_UI_B), 60, 34, "FlacOS", Th.text, 255);
    int cur = Step <= S_ACCOUNT ? Step : Step == S_READY || Step == S_INSTALL ? 4 : 5;
    for (int i = 0; i < 6; i++) {
        int y = 92 + i * 34;
        bool now = i == cur, done = i < cur;
        if (now) gfx_round_fill(c, 10, y - 4, SIDE_W - 20, 30, 8, Th.accent, 255);
        gfx_circle(c, 30, y + 11, 9, now ? 0xFFFFFF : done ? Th.accent : Th.text3, now || done ? 255 : 90);
        if (done) ui_icon(c, ICON_CHECK, 30, y + 11, 12, 0xFFFFFF);
        else { char n[4]; RtlFormat(n, sizeof(n), "%d", i + 1); gfx_text_c(c, fs, 30, y + 5, n, now ? Th.accent : 0xFFFFFF); }
        gfx_text_f(c, f, 48, y + (22 - font_height(f)) / 2 + 1, StepNames[i], now ? Th.on_accent : Th.text, 255);
    }

    int bx = Win->w - 36 - 130, by = Win->h - 60;
    switch (Step) {
    case S_WELCOME:
        Title(SetupMode ? "Welcome to FlacOS Setup" : "Install FlacOS", "Set up the system on another disk of this computer.");
        Para(112, "Setup partitions the disk you choose, formats it, copies the system to it and creates your account. Everything on that disk is erased.", Th.text);
        Para(200, SetupMode ? "When it is done, Setup restarts the computer and FlacOS starts from the new disk." : "You can keep using the live system; the installed copy starts on its own when the computer boots from that disk.", Th.text2);
        Button(bx, by, 130, "Continue", true, 1);
        break;
    case S_DISK:
        Title("Choose a disk", "The selected disk will be erased.");
        if (!NDisks) Para(120, "No other disk was found. Attach a second disk to the computer and open the installer again.", Th.text2);
        for (int i = 0; i < NDisks; i++) {
            int y = 108 + i * 56;
            bool sel = i == Sel, fits = DiskFits(&Disks[i]);
            gfx_round_fill(c, CX(), y, CW(), 48, 10, sel ? Th.accent : (Hover == 20 + i ? Th.hover : Th.surface2), 255);
            if (!sel) gfx_round_outline(c, CX(), y, CW(), 48, 10, Th.border, 255);
            ui_icon(c, ICON_DISPLAY, CX() + 28, y + 24, 22, sel ? Th.on_accent : Th.text2);
            char t[96], sz[24];
            SizeText(Disks[i].d.sectors, sz, sizeof(sz));
            RtlFormat(t, sizeof(t), "Disk %d  -  %s", Disks[i].index, Disks[i].d.model[0] ? Disks[i].d.model : "Hard disk");
            gfx_text_f(c, f, CX() + 52, y + 7, t, sel ? Th.on_accent : Th.text, 255);
            gfx_text_f(c, fs, CX() + 52, y + 27, fits ? sz : "too small (needs 64 MB)", sel ? Th.on_accent : (fits ? Th.text3 : 0xE5484D), 255);
        }
        Button(bx - 140, by, 130, "Back", false, 0);
        Button(bx, by, 130, "Continue", Sel >= 0 && DiskFits(&Disks[Sel]), 1);
        break;
    case S_LANG: {
        Title("Language", "Choose the keyboard layout to start with.");
        static const char *const names[2] = { "English (US)", "Russian" };
        for (int i = 0; i < 2; i++) {
            int y = 108 + i * 56;
            bool sel = Lang == i;
            gfx_round_fill(c, CX(), y, CW(), 48, 10, sel ? Th.accent : (Hover == 30 + i ? Th.hover : Th.surface2), 255);
            if (!sel) gfx_round_outline(c, CX(), y, CW(), 48, 10, Th.border, 255);
            gfx_text_f(c, f, CX() + 18, y + (48 - font_height(f)) / 2, names[i], sel ? Th.on_accent : Th.text, 255);
            if (sel) ui_icon(c, ICON_CHECK, CX() + CW() - 28, y + 24, 16, Th.on_accent);
        }
        gfx_text_f(c, fs, CX(), 230, "Ctrl+Space switches the layout at any time.", Th.text3, 255);
        Button(bx - 140, by, 130, "Back", false, 0);
        Button(bx, by, 130, "Continue", true, 1);
        break;
    }
    case S_ACCOUNT:
        Title("Create your account", "Tab moves between the fields.");
        Field(126, "Name", User, false, Focus == 0, 40);
        Field(196, "Password (optional)", Pass, true, Focus == 1, 41);
        Field(266, "Computer name", Host, false, Focus == 2, 42);
        Button(bx - 140, by, 130, "Back", false, 0);
        Button(bx, by, 130, "Continue", User[0] && Host[0], 1);
        break;
    case S_READY: {
        Title("Ready to install", "Review the choices below.");
        char t[128], sz[24];
        SizeText(Disks[Sel].d.sectors, sz, sizeof(sz));
        gfx_round_fill(c, CX(), 108, CW(), 132, 10, Th.surface2, 255);
        gfx_round_outline(c, CX(), 108, CW(), 132, 10, Th.border, 255);
        RtlFormat(t, sizeof(t), "Disk %d (%s)", Disks[Sel].index, sz);
        gfx_text_f(c, fs, CX() + 16, 120, "Install on", Th.text3, 255); gfx_text_f(c, f, CX() + 150, 117, t, Th.text, 255);
        gfx_text_f(c, fs, CX() + 16, 148, "Account", Th.text3, 255); gfx_text_f(c, f, CX() + 150, 145, User, Th.text, 255);
        gfx_text_f(c, fs, CX() + 16, 176, "Computer name", Th.text3, 255); gfx_text_f(c, f, CX() + 150, 173, Host, Th.text, 255);
        gfx_text_f(c, fs, CX() + 16, 204, "Keyboard", Th.text3, 255); gfx_text_f(c, f, CX() + 150, 201, Lang ? "Russian" : "English (US)", Th.text, 255);
        Para(262, "All data on this disk will be erased. This cannot be undone.", 0xE5484D);
        Button(bx - 140, by, 130, "Back", false, 0);
        Button(bx, by, 130, "Install", true, 1);
        break;
    }
    case S_INSTALL: {
        static const char *const what[4] = { "Preparing the disk...", "Reading the system...", "Copying files...", "Creating your account..." };
        Title("Installing FlacOS", what[Phase]);
        int pct = Phase == 0 ? 2 : Phase == 1 ? 4 : Phase == 2 ? (int)(5 + BytesDone * 90 / (BytesTotal ? BytesTotal : 1)) : 97;
        if (pct > 97) pct = 97;
        gfx_round_fill(c, CX(), 130, CW(), 10, 5, Th.hover, 255);
        gfx_round_fill(c, CX(), 130, CW() * pct / 100 + 2, 10, 5, Th.accent, 255);
        char t[120];
        if (Phase == 2 && Cur < NList) RtlFormat(t, sizeof(t), "%d%%   %s", pct, List[Cur].path);
        else RtlFormat(t, sizeof(t), "%d%%", pct);
        char fit[120];
        gfx_text_fit(f, t, CW(), fit, sizeof(fit));
        gfx_text_f(c, f, CX(), 154, fit, Th.text2, 255);
        Para(200, "Do not turn the computer off.", Th.text3);
        break;
    }
    case S_DONE:
        Title("FlacOS is installed", "The system is ready.");
        Para(112, Configured ? "Your account was created and the new system is ready to start." : "The system was copied; some settings could not be applied.", Th.text);
        if (SetupMode) {
            Para(176, "Setup will now restart the computer and start FlacOS from the new disk. Remove the setup disk if the computer boots from it again.", Th.text2);
            Button(bx, by, 130, "Restart now", true, 1);
        } else {
            Para(176, "Shut down, then start the computer from the new disk (run.bat installed).", Th.text2);
            Button(bx - 140, by, 130, "Close", false, 0);
            Button(bx, by, 130, "Shut Down", true, 1);
        }
        break;
    default:
        Title("Installation failed", 0);
        Para(112, Msg, 0xE5484D);
        Button(bx, by, 130, "Close", true, 0);
        break;
    }
    gui_present_all(Win);
}

/* ---- input ---------------------------------------------------------------------------------------------- */

static int HitTest(int x, int y)
{
    int bx = Win->w - 36 - 130, by = Win->h - 60;
    if (y >= by && y < by + 34) {
        if (x >= bx && x < bx + 130) return 1;
        if (x >= bx - 140 && x < bx - 10) return 0;
    }
    if (Step == S_DISK)
        for (int i = 0; i < NDisks; i++) if (x >= CX() && x < CX() + CW() && y >= 108 + i * 56 && y < 156 + i * 56) return 20 + i;
    if (Step == S_LANG)
        for (int i = 0; i < 2; i++) if (x >= CX() && x < CX() + CW() && y >= 108 + i * 56 && y < 156 + i * 56) return 30 + i;
    if (Step == S_ACCOUNT)
        for (int i = 0; i < 3; i++) if (x >= CX() && x < CX() + CW() && y >= 126 + i * 70 && y < 164 + i * 70) return 40 + i;
    return -1;
}

static void Next(void)
{
    switch (Step) {
    case S_WELCOME: ScanDisks(); Step = S_DISK; break;
    case S_DISK: if (Sel >= 0 && DiskFits(&Disks[Sel])) Step = S_LANG; break;
    case S_LANG: Step = S_ACCOUNT; break;
    case S_ACCOUNT: if (User[0] && Host[0]) Step = S_READY; break;
    case S_READY: Begin(); break;
    case S_DONE: u_power(SetupMode ? 1 : 0); break;
    default: break;
    }
}

static bool Back(void)
{
    if (Step == S_DISK) Step = S_WELCOME;
    else if (Step == S_LANG) Step = S_DISK;
    else if (Step == S_ACCOUNT) Step = S_LANG;
    else if (Step == S_READY) Step = S_ACCOUNT;
    else return false;
    return true;
}

static void TypeInto(int code)
{
    char *buf = Focus == 0 ? User : Focus == 1 ? Pass : Host;
    size_t cap = Focus == 0 ? 20 : Focus == 1 ? 30 : 24, l = strlen(buf);
    if (code == '\b') { if (l) buf[l - 1] = 0; return; }
    int ch = code;
    if (Focus != 1 && ch >= 'A' && ch <= 'Z') ch += 32;
    bool ok = Focus == 1 ? (ch >= 0x20 && ch < 0x7F) : ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '_');
    if (ok && l < cap) { buf[l] = (char)ch; buf[l + 1] = 0; }
}

int main(const char *args)
{
    SetupMode = args && args[0] == 's';          /* "setup" */
    Win = SetupMode ? gui_create(860, 560, "FlacOS Setup") : gui_create(760, 500, "Install FlacOS");
    if (!Win) return 1;
    gui_set_icon(Win, ICON_INSTALL);
    gui_set_translucent(Win);
    gui_set_min_size(Win, 640, 420);
    Draw();

    for (;;) {
        GUI_EVENT ev;
        bool busy = Step == S_INSTALL;
        int got = gui_next(Win, &ev, busy ? 0 : 0xFFFFFFFF);
        if (got) {
            if (ev.type == EV_CLOSE) { if (!busy && !SetupMode) break; continue; }
            if (ev.type == EV_MOUSE) {
                Hover = HitTest(ev.x, ev.y);
                if ((ev.buttons & 1) && !(Prev & 1) && Hover >= 0 && !busy) {
                    if (Hover >= 40) Focus = Hover - 40;
                    else if (Hover >= 30) Lang = Hover - 30;
                    else if (Hover >= 20) Sel = Hover - 20;
                    else if (Hover == 1) Next();
                    else if (Hover == 0) {
                        if (Step == S_DONE || Step == S_ERROR) { if (SetupMode) u_power(1); break; }
                        Back();
                    }
                }
                Prev = ev.buttons;
            } else if (ev.type == EV_KEY && !busy) {
                if (Step == S_ACCOUNT && ev.code != '\n') {
                    if (ev.code == '\t' || ev.code == ABI_KEY_DOWN) Focus = (Focus + 1) % 3;
                    else if (ev.code == ABI_KEY_UP) Focus = (Focus + 2) % 3;
                    else TypeInto(ev.code);
                } else if (Step == S_DISK && (ev.code == ABI_KEY_DOWN || ev.code == ABI_KEY_UP) && NDisks) {
                    Sel = Sel < 0 ? 0 : (Sel + (ev.code == ABI_KEY_DOWN ? 1 : NDisks - 1)) % NDisks;
                } else if (Step == S_LANG && (ev.code == ABI_KEY_DOWN || ev.code == ABI_KEY_UP)) {
                    Lang = !Lang;
                } else if (ev.code == '\n') {
                    if (Step == S_ACCOUNT && Focus < 2) Focus++; else Next();
                }
            }
        }
        if (busy) Work();
        Draw();
    }
    gui_destroy(Win);
    return 0;
}
