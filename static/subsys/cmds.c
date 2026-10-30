/*
 * Builtin commands - Linux-flavoured: ls, cat, cp, mv, rm, grep, find, uname, free, df, ...
 * Behaviour and option letters follow their GNU counterparts where it makes sense;
 * the file system layout they work on is FlacOS's own.
 */
#include "shell.h"
#include "users.h"
#include "con.h"
#include "ke.h"
#include "mm.h"
#include "ob.h"
#include "io.h"
#include "rtl.h"
#include "proc.h"
#include "net.h"

/* ==== directory helpers =================================================================== */

static int32_t ListCb(void *ctx, const FILE_INFO *fi, const char *name)
{
    DIR_LIST *l = ctx;
    if (l->n == l->cap) {
        int ncap = l->cap ? l->cap * 2 : 32;
        DIR_ENTRY *ne = ExAllocatePool((size_t)ncap * sizeof(DIR_ENTRY));
        if (!ne) return 1;
        if (l->e) { memcpy(ne, l->e, (size_t)l->n * sizeof(DIR_ENTRY)); ExFreePool(l->e); }
        l->e = ne;
        l->cap = ncap;
    }
    size_t n = strlen(name) + 1;
    char *copy = ExAllocatePool(n);
    if (!copy) return 1;
    memcpy(copy, name, n);
    l->e[l->n].name = copy;
    l->e[l->n].fi = *fi;
    l->n++;
    return 0;
}

STATUS DirRead(const char *abs, DIR_LIST *out)
{
    out->e = 0; out->n = out->cap = 0;
    STATUS st = VfsList(abs, ListCb, out);
    if (!ST_SUCCESS(st)) DirFree(out);
    return st;
}

void DirFree(DIR_LIST *l)
{
    for (int i = 0; i < l->n; i++) ExFreePool(l->e[i].name);
    if (l->e) ExFreePool(l->e);
    l->e = 0; l->n = l->cap = 0;
}

void DirSort(DIR_LIST *l)
{
    for (int i = 1; i < l->n; i++) {                 /* insertion sort: directories are small */
        DIR_ENTRY key = l->e[i];
        int j = i - 1;
        while (j >= 0 && (stricmp(l->e[j].name, key.name) > 0 ||
                          (!stricmp(l->e[j].name, key.name) && strcmp(l->e[j].name, key.name) > 0))) {
            l->e[j + 1] = l->e[j];
            j--;
        }
        l->e[j + 1] = key;
    }
}

bool GlobMatch(const char *p, const char *s)
{
    while (*p) {
        if (*p == '*') {
            while (*p == '*') p++;
            if (!*p) return true;
            for (; *s; s++) if (GlobMatch(p, s)) return true;
            return false;
        }
        if (!*s) return false;
        if (*p == '?') { p++; s++; continue; }
        if (*p == '[') {
            const char *q = p + 1;
            bool neg = false, match = false, first = true;
            if (*q == '!' || *q == '^') { neg = true; q++; }
            while (*q && (*q != ']' || first)) {
                first = false;
                if (q[1] == '-' && q[2] && q[2] != ']') {
                    if (*s >= q[0] && *s <= q[2]) match = true;
                    q += 3;
                } else {
                    if (*s == *q) match = true;
                    q++;
                }
            }
            if (*q == ']') {
                if (match == neg) return false;
                p = q + 1; s++;
                continue;
            }
            if (*s != '[') return false;
            p++; s++;
            continue;
        }
        if (*p == '\\' && p[1]) p++;
        if (*p != *s) return false;
        p++; s++;
    }
    return *s == 0;
}

/* ==== small utilities ======================================================================== */

static void Join(const char *dir, const char *name, char *out)
{
    strlcpy(out, dir, VFS_PATH_MAX);
    if (out[0] && out[strlen(out) - 1] != '/') strlcat(out, "/", VFS_PATH_MAX);
    strlcat(out, name, VFS_PATH_MAX);
}

static const char *BaseName(const char *path)
{
    const char *s = strrchr(path, '/');
    return s ? s + 1 : path;
}

static void Human(uint64_t v, char *out, size_t cap)
{
    static const char units[] = "KMGT";
    if (v < 1024) { RtlFormat(out, cap, "%llu", (unsigned long long)v); return; }
    int u = -1;
    uint64_t rem = 0;
    while (v >= 1024 && u < 3) { rem = v % 1024; v /= 1024; u++; }
    if (v < 10) RtlFormat(out, cap, "%llu.%llu%c", (unsigned long long)v, (unsigned long long)(rem * 10 / 1024), units[u]);
    else        RtlFormat(out, cap, "%llu%c", (unsigned long long)v + (rem ? 1 : 0), units[u]);
}

static const char *const MonthNames[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                          "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
static const char *const DayNames[] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };

static int DayOfWeek(int y, int m, int d)
{
    static const int t[] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
    if (m < 3) y--;
    return (y + y / 4 - y / 100 + y / 400 + t[m - 1] + d) % 7;
}

/* Parses bundled one-letter options. Returns the index of the first operand or -1. */
static int Flags(const char *cmd, int argc, char **argv, const char *valid, unsigned *flags)
{
    *flags = 0;
    int i = 1;
    for (; i < argc; i++) {
        const char *a = argv[i];
        if (a[0] != '-' || !a[1]) break;
        if (a[1] == '-' && !a[2]) { i++; break; }
        for (a++; *a; a++) {
            const char *p = strchr(valid, *a);
            if (!p) { ShMsg("%s: invalid option -- '%c'\n", cmd, *a); return -1; }
            *flags |= 1u << (p - valid);
        }
    }
    return i;
}

static bool Has(const char *valid, unsigned flags, char c)
{
    const char *p = strchr(valid, c);
    return p && (flags & (1u << (p - valid)));
}

static bool ReadAll(const char *abs, char **data, size_t *len, STATUS *err)
{
    size_t cap = 4096, n = 0;
    char *b = ExAllocatePool(cap);
    if (!b) { *err = ST_NO_MEMORY; return false; }
    for (;;) {
        if (n == cap) {
            if (cap >= (4u << 20)) break;
            char *nb = ExAllocatePool(cap * 2);
            if (!nb) { ExFreePool(b); *err = ST_NO_MEMORY; return false; }
            memcpy(nb, b, n);
            ExFreePool(b);
            b = nb;
            cap *= 2;
        }
        size_t got = 0;
        STATUS st = VfsRead(abs, n, b + n, cap - n, &got);
        if (!ST_SUCCESS(st)) { ExFreePool(b); *err = st; return false; }
        if (!got) break;
        n += got;
    }
    *data = b;
    *len = n;
    return true;
}

/* Input of a text filter: file operands, or stdin when there are none. */
typedef struct SRC { const char *name; char *data; size_t len; bool owned; } SRC;

static int GetSources(const char *cmd, int argc, char **argv, int first, SRC *s, int max, int *status)
{
    int n = 0;
    if (first >= argc) {
        if (ShIn.present) { s[0].name = "-"; s[0].data = (char *)ShIn.buf; s[0].len = ShIn.len; s[0].owned = false; return 1; }
        return 0;
    }
    for (int i = first; i < argc && n < max; i++) {
        if (!strcmp(argv[i], "-") && ShIn.present) {
            s[n].name = "-"; s[n].data = (char *)ShIn.buf; s[n].len = ShIn.len; s[n].owned = false;
            n++;
            continue;
        }
        char abs[VFS_PATH_MAX];
        STATUS st = ShResolve(argv[i], abs);
        char *d = 0;
        size_t l = 0;
        if (ST_SUCCESS(st)) {
            FILE_INFO fi;
            st = VfsStat(abs, &fi);
            if (ST_SUCCESS(st) && (fi.attr & FA_DIRECTORY)) st = ST_IS_DIR;
        }
        if (!ST_SUCCESS(st) || !ReadAll(abs, &d, &l, &st)) {
            ShErr(cmd, argv[i], st);
            *status = 1;
            continue;
        }
        s[n].name = argv[i]; s[n].data = d; s[n].len = l; s[n].owned = true;
        n++;
    }
    return n;
}

static void FreeSources(SRC *s, int n)
{
    for (int i = 0; i < n; i++) if (s[i].owned) ExFreePool(s[i].data);
}

static bool NextLine(const char *d, size_t len, size_t *pos, const char **line, size_t *ll)
{
    if (*pos >= len) return false;
    size_t s = *pos, e = s;
    while (e < len && d[e] != '\n') e++;
    *line = d + s;
    *ll = e - s;
    *pos = e < len ? e + 1 : e;
    return true;
}

#define MAX_SRC 8

/* ==== ls ==================================================================================== */

static void ModeString(const FILE_INFO *fi, char *m)
{
    bool dir = fi->attr & FA_DIRECTORY, ro = fi->attr & FA_READONLY;
    m[0] = dir ? 'd' : '-';
    strlcpy(m + 1, ro ? "r-xr-xr-x" : "rwxr-xr-x", 10);
}

static void PrintName(const DIR_ENTRY *e, const char *shown)
{
    if (OutIsTty() && (e->fi.attr & FA_DIRECTORY)) Out("\x1b[1;34m%s\x1b[0m", shown);
    else Out("%s", shown);
}

static void LsPrint(DIR_LIST *l, bool longfmt, bool human, bool one)
{
    HAL_TIME now;
    HalReadRtc(&now);

    if (longfmt) {
        unsigned long long blocks = 0;
        int w = 1;
        char tmp[24];
        for (int i = 0; i < l->n; i++) {
            blocks += (l->e[i].fi.size + 1023) / 1024;
            if (human) Human(l->e[i].fi.size, tmp, sizeof(tmp));
            else RtlFormat(tmp, sizeof(tmp), "%llu", (unsigned long long)l->e[i].fi.size);
            int len = (int)strlen(tmp);
            if (len > w) w = len;
        }
        Out("total %llu\n", blocks);
        for (int i = 0; i < l->n; i++) {
            const FILE_INFO *fi = &l->e[i].fi;
            char mode[11], size[24];
            ModeString(fi, mode);
            if (human) Human(fi->size, size, sizeof(size));
            else RtlFormat(size, sizeof(size), "%llu", (unsigned long long)fi->size);
            int mon = (fi->date >> 5) & 15, day = fi->date & 31, year = 1980 + (fi->date >> 9);
            char when[16];
            if (mon < 1 || mon > 12) { mon = 1; }
            if (year == now.year) RtlFormat(when, sizeof(when), "%s %2d %02u:%02u", MonthNames[mon - 1], day, fi->time >> 11, (fi->time >> 5) & 63);
            else RtlFormat(when, sizeof(when), "%s %2d  %04d", MonthNames[mon - 1], day, year);
            Out("%s %d admin admin %*s %s ", mode, (fi->attr & FA_DIRECTORY) ? 2 : 1, w, size, when);
            PrintName(&l->e[i], l->e[i].name);
            Out("\n");
        }
        return;
    }

    if (one || !OutIsTty() || l->n == 0) {
        for (int i = 0; i < l->n; i++) { PrintName(&l->e[i], l->e[i].name); Out("\n"); }
        return;
    }

    int maxw = 0;
    for (int i = 0; i < l->n; i++) { int n = (int)strlen(l->e[i].name); if (n > maxw) maxw = n; }
    int cols = HalFbReady() ? (int)HalFbCols() : 80;
    int colw = maxw + 2;
    int per = cols / colw;
    if (per < 1) per = 1;
    int rows = (l->n + per - 1) / per;
    for (int r = 0; r < rows; r++) {
        for (int c = 0; c < per; c++) {
            int i = c * rows + r;
            if (i >= l->n) continue;
            PrintName(&l->e[i], l->e[i].name);
            if ((c + 1) * rows + r < l->n) for (int k = (int)strlen(l->e[i].name); k < colw; k++) Out(" ");
        }
        Out("\n");
    }
}

static int CmdLs(int argc, char **argv)
{
    static const char valid[] = "al1hA";
    unsigned f;
    int first = Flags("ls", argc, argv, valid, &f);
    if (first < 0) return 2;
    bool all = Has(valid, f, 'a'), almost = Has(valid, f, 'A'), longfmt = Has(valid, f, 'l');
    bool human = Has(valid, f, 'h'), one = Has(valid, f, '1');

    int nops = argc - first;
    char *dot = ".";
    char **ops = nops ? argv + first : &dot;
    if (!nops) nops = 1;
    int status = 0;

    for (int k = 0; k < nops; k++) {
        char abs[VFS_PATH_MAX];
        FILE_INFO fi;
        STATUS st = ShResolve(ops[k], abs);
        if (ST_SUCCESS(st)) st = VfsStat(abs, &fi);
        if (!ST_SUCCESS(st)) { ShErr("ls", ops[k], st); status = 2; continue; }

        if (!(fi.attr & FA_DIRECTORY)) {
            DIR_ENTRY e = { (char *)ops[k], fi };
            DIR_LIST l = { &e, 1, 1 };
            LsPrint(&l, longfmt, human, one);
            continue;
        }
        DIR_LIST l;
        st = DirRead(abs, &l);
        if (!ST_SUCCESS(st)) { ShErr("ls", ops[k], st); status = 2; continue; }
        DirSort(&l);

        int w = 0;                                           /* filter hidden entries in place */
        for (int i = 0; i < l.n; i++) {
            const char *n = l.e[i].name;
            bool dots = !strcmp(n, ".") || !strcmp(n, "..");
            bool hidden = n[0] == '.' || (l.e[i].fi.attr & FA_HIDDEN);
            if ((dots && !all) || (hidden && !dots && !all && !almost)) { ExFreePool(l.e[i].name); continue; }
            l.e[w++] = l.e[i];
        }
        l.n = w;
        if (argc - first > 1) Out("%s%s:\n", k ? "\n" : "", ops[k]);
        LsPrint(&l, longfmt, human, one);
        DirFree(&l);
    }
    return status;
}

/* ==== tree / find ================================================================================ */

typedef struct TREE_STATE { unsigned dirs, files; } TREE_STATE;

static void TreeWalk(const char *abs, const char *prefix, TREE_STATE *ts, int depth)
{
    DIR_LIST l;
    if (depth > 12 || !ST_SUCCESS(DirRead(abs, &l))) return;
    DirSort(&l);
    int w = 0;
    for (int i = 0; i < l.n; i++) {
        const char *n = l.e[i].name;
        if (n[0] == '.') { ExFreePool(l.e[i].name); continue; }
        l.e[w++] = l.e[i];
    }
    l.n = w;
    for (int i = 0; i < l.n; i++) {
        bool last = i == l.n - 1;
        bool dir = l.e[i].fi.attr & FA_DIRECTORY;
        Out("%s%s", prefix, last ? "`-- " : "|-- ");
        PrintName(&l.e[i], l.e[i].name);
        Out("\n");
        if (dir) {
            ts->dirs++;
            char sub[VFS_PATH_MAX], np[128];
            Join(abs, l.e[i].name, sub);
            RtlFormat(np, sizeof(np), "%s%s", prefix, last ? "    " : "|   ");
            TreeWalk(sub, np, ts, depth + 1);
        } else ts->files++;
    }
    DirFree(&l);
}

static int CmdTree(int argc, char **argv)
{
    char abs[VFS_PATH_MAX];
    const char *arg = argc > 1 ? argv[1] : ".";
    STATUS st = ShResolve(arg, abs);
    FILE_INFO fi;
    if (ST_SUCCESS(st)) st = VfsStat(abs, &fi);
    if (!ST_SUCCESS(st)) { ShErr("tree", arg, st); return 2; }
    Out("%s\n", arg);
    TREE_STATE ts = { 0, 0 };
    TreeWalk(abs, "", &ts, 0);
    Out("\n%u directories, %u files\n", ts.dirs, ts.files);
    return 0;
}

typedef struct FIND_OPTS { const char *name; char type; } FIND_OPTS;

static void FindWalk(const char *abs, const char *shown, const FIND_OPTS *o, int depth)
{
    DIR_LIST l;
    if (depth > 16 || !ST_SUCCESS(DirRead(abs, &l))) return;
    DirSort(&l);
    for (int i = 0; i < l.n; i++) {
        const char *n = l.e[i].name;
        if (!strcmp(n, ".") || !strcmp(n, "..")) continue;
        bool dir = l.e[i].fi.attr & FA_DIRECTORY;
        char p[VFS_PATH_MAX], sp[VFS_PATH_MAX];
        Join(abs, n, p);
        Join(shown, n, sp);
        bool ok = (!o->name || GlobMatch(o->name, n)) && (!o->type || (o->type == 'd') == dir);
        if (ok) Out("%s\n", sp);
        if (dir) FindWalk(p, sp, o, depth + 1);
    }
    DirFree(&l);
}

static int CmdFind(int argc, char **argv)
{
    FIND_OPTS o = { 0, 0 };
    const char *roots[8];
    int nr = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-name") && i + 1 < argc) o.name = argv[++i];
        else if (!strcmp(argv[i], "-type") && i + 1 < argc) o.type = argv[++i][0];
        else if (argv[i][0] != '-' && nr < 8) roots[nr++] = argv[i];
        else { ShMsg("find: unknown predicate '%s'\n", argv[i]); return 1; }
    }
    if (!nr) roots[nr++] = ".";
    int status = 0;
    for (int k = 0; k < nr; k++) {
        char abs[VFS_PATH_MAX];
        FILE_INFO fi;
        STATUS st = ShResolve(roots[k], abs);
        if (ST_SUCCESS(st)) st = VfsStat(abs, &fi);
        if (!ST_SUCCESS(st)) { ShErr("find", roots[k], st); status = 1; continue; }
        bool dir = fi.attr & FA_DIRECTORY;
        if ((!o.name || GlobMatch(o.name, BaseName(roots[k]))) && (!o.type || (o.type == 'd') == dir)) Out("%s\n", roots[k]);
        if (dir) FindWalk(abs, roots[k], &o, 0);
    }
    return status;
}

/* ==== navigation ================================================================================== */

static int CmdPwd(int argc, char **argv) { (void)argc; (void)argv; Out("%s\n", ShCwd()); return 0; }

static int CmdCd(int argc, char **argv)
{
    if (argc > 2) { ShMsg("cd: too many arguments\n"); return 1; }
    const char *arg = argc > 1 ? argv[1] : ShGetVar("HOME");
    if (!arg) { ShMsg("cd: HOME not set\n"); return 1; }
    if (!strcmp(arg, "-")) {
        arg = ShGetVar("OLDPWD");
        if (!arg) { ShMsg("cd: OLDPWD not set\n"); return 1; }
        Out("%s\n", arg);
    }
    char abs[VFS_PATH_MAX];
    STATUS st = ShResolve(arg, abs);
    if (ST_SUCCESS(st)) st = ShChdir(abs);
    if (!ST_SUCCESS(st)) {
        ShMsg("cd: %s: %s\n", st == ST_NOT_FOUND ? "no such file or directory" : st == ST_NOT_DIR ? "not a directory" : StrError(st), arg);
        return 1;
    }
    return 0;
}

/* ==== files =============================================================================================== */

static int CmdCat(int argc, char **argv)
{
    static const char valid[] = "n";
    unsigned f;
    int first = Flags("cat", argc, argv, valid, &f);
    if (first < 0) return 1;
    SRC src[MAX_SRC];
    int status = 0, n = GetSources("cat", argc, argv, first, src, MAX_SRC, &status);
    bool number = Has(valid, f, 'n'), tty = OutIsTty();
    unsigned long lineno = 0;
    bool at_start = true;

    for (int i = 0; i < n; i++) {
        for (size_t k = 0; k < src[i].len; k++) {
            unsigned char c = (unsigned char)src[i].data[k];
            if (number && at_start) { Out("%6lu  ", ++lineno); at_start = false; }
            if (tty && c != '\n' && c != '\t' && (c < 0x20 || c >= 0x7F)) { if (c == '\r') continue; c = '.'; }
            OutRaw((const char *)&c, 1);
            if (c == '\n') at_start = true;
        }
    }
    FreeSources(src, n);
    return status;
}

static int CmdEcho(int argc, char **argv)
{
    bool nl = true, esc = false;
    int i = 1;
    for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++) {
        bool ok = true;
        for (const char *c = argv[i] + 1; *c; c++) if (*c != 'n' && *c != 'e') ok = false;
        if (!ok) break;
        for (const char *c = argv[i] + 1; *c; c++) { if (*c == 'n') nl = false; else esc = true; }
    }
    for (; i < argc; i++) {
        const char *s = argv[i];
        if (!esc) OutRaw(s, strlen(s));
        else for (; *s; s++) {
            if (*s == '\\' && s[1]) {
                s++;
                char c = *s == 'n' ? '\n' : *s == 't' ? '\t' : *s == 'e' ? 0x1B : *s;
                OutRaw(&c, 1);
            } else OutRaw(s, 1);
        }
        if (i + 1 < argc) OutRaw(" ", 1);
    }
    if (nl) OutRaw("\n", 1);
    return 0;
}

static int CmdMkdir(int argc, char **argv)
{
    static const char valid[] = "p";
    unsigned f;
    int first = Flags("mkdir", argc, argv, valid, &f);
    if (first < 0) return 1;
    if (first >= argc) { ShMsg("mkdir: missing operand\n"); return 1; }
    bool parents = Has(valid, f, 'p');
    int status = 0;

    for (int i = first; i < argc; i++) {
        char abs[VFS_PATH_MAX];
        STATUS st = ShResolve(argv[i], abs);
        if (!ST_SUCCESS(st)) { ShErr("mkdir", argv[i], st); status = 1; continue; }
        if (parents) {
            char prefix[VFS_PATH_MAX];
            for (size_t k = 1; abs[k - 1]; k++) {
                if (abs[k] != '/' && abs[k] != 0) continue;
                memcpy(prefix, abs, k);
                prefix[k] = 0;
                FILE_INFO fi;
                if (ST_SUCCESS(VfsStat(prefix, &fi))) continue;
                st = VfsCreate(prefix, true);
                if (!ST_SUCCESS(st)) break;
            }
        } else {
            st = VfsCreate(abs, true);
        }
        if (!ST_SUCCESS(st)) {
            ShMsg("mkdir: cannot create directory '%s': %s\n", argv[i], StrError(st));
            status = 1;
        }
    }
    return status;
}

static int CmdTouch(int argc, char **argv)
{
    if (argc < 2) { ShMsg("touch: missing file operand\n"); return 1; }
    int status = 0;
    for (int i = 1; i < argc; i++) {
        char abs[VFS_PATH_MAX];
        FILE_INFO fi;
        STATUS st = ShResolve(argv[i], abs);
        if (ST_SUCCESS(st) && ST_SUCCESS(VfsStat(abs, &fi))) continue;
        if (ST_SUCCESS(st)) st = VfsCreate(abs, false);
        if (!ST_SUCCESS(st)) { ShMsg("touch: cannot touch '%s': %s\n", argv[i], StrError(st)); status = 1; }
    }
    return status;
}

static STATUS RemoveTree(const char *abs, bool force)
{
    FILE_INFO fi;
    STATUS st = VfsStat(abs, &fi);
    if (!ST_SUCCESS(st)) return st;
    if (fi.attr & FA_DIRECTORY) {
        DIR_LIST l;
        st = DirRead(abs, &l);
        if (!ST_SUCCESS(st)) return st;
        for (int i = 0; i < l.n; i++) {
            if (!strcmp(l.e[i].name, ".") || !strcmp(l.e[i].name, "..")) continue;
            char sub[VFS_PATH_MAX];
            Join(abs, l.e[i].name, sub);
            st = RemoveTree(sub, force);
            if (!ST_SUCCESS(st)) { DirFree(&l); return st; }
        }
        DirFree(&l);
    }
    return VfsRemove(abs);
}

static int CmdRm(int argc, char **argv)
{
    static const char valid[] = "rRfd";
    unsigned f;
    int first = Flags("rm", argc, argv, valid, &f);
    if (first < 0) return 1;
    bool rec = Has(valid, f, 'r') || Has(valid, f, 'R'), force = Has(valid, f, 'f'), dirs = Has(valid, f, 'd');
    if (first >= argc) { if (!force) ShMsg("rm: missing operand\n"); return force ? 0 : 1; }
    int status = 0;

    for (int i = first; i < argc; i++) {
        char abs[VFS_PATH_MAX];
        FILE_INFO fi;
        STATUS st = ShResolve(argv[i], abs);
        if (ST_SUCCESS(st)) st = VfsStat(abs, &fi);
        if (!ST_SUCCESS(st)) {
            if (!force) { ShMsg("rm: cannot remove '%s': %s\n", argv[i], StrError(st)); status = 1; }
            continue;
        }
        if ((fi.attr & FA_DIRECTORY) && !rec && !dirs) {
            ShMsg("rm: cannot remove '%s': Is a directory\n", argv[i]);
            status = 1;
            continue;
        }
        st = rec ? RemoveTree(abs, force) : VfsRemove(abs);
        if (!ST_SUCCESS(st)) { ShMsg("rm: cannot remove '%s': %s\n", argv[i], StrError(st)); status = 1; }
    }
    return status;
}

static int CmdRmdir(int argc, char **argv)
{
    if (argc < 2) { ShMsg("rmdir: missing operand\n"); return 1; }
    int status = 0;
    for (int i = 1; i < argc; i++) {
        char abs[VFS_PATH_MAX];
        FILE_INFO fi;
        STATUS st = ShResolve(argv[i], abs);
        if (ST_SUCCESS(st)) st = VfsStat(abs, &fi);
        if (ST_SUCCESS(st) && !(fi.attr & FA_DIRECTORY)) st = ST_NOT_DIR;
        if (ST_SUCCESS(st)) st = VfsRemove(abs);
        if (!ST_SUCCESS(st)) { ShMsg("rmdir: failed to remove '%s': %s\n", argv[i], StrError(st)); status = 1; }
    }
    return status;
}

static STATUS CopyFile(const char *src, const char *dst)
{
    FILE_INFO di;
    STATUS st;
    if (ST_SUCCESS(VfsStat(dst, &di))) {
        if (di.attr & FA_DIRECTORY) return ST_IS_DIR;
        st = VfsTruncate(dst, 0);
    } else {
        st = VfsCreate(dst, false);
    }
    if (!ST_SUCCESS(st)) return st;

    static uint8_t chunk[8192];
    uint64_t off = 0;
    for (;;) {
        size_t got = 0, put = 0;
        st = VfsRead(src, off, chunk, sizeof(chunk), &got);
        if (!ST_SUCCESS(st)) return st;
        if (!got) return ST_OK;
        st = VfsWrite(dst, off, chunk, got, &put);
        if (!ST_SUCCESS(st)) return st;
        if (put != got) return ST_NO_SPACE;
        off += got;
    }
}

static STATUS CopyTree(const char *src, const char *dst, bool recursive, int depth)
{
    FILE_INFO fi;
    STATUS st = VfsStat(src, &fi);
    if (!ST_SUCCESS(st)) return st;
    if (!(fi.attr & FA_DIRECTORY)) return CopyFile(src, dst);
    if (!recursive) return ST_IS_DIR;
    if (depth > 16) return ST_INVALID;

    FILE_INFO di;
    if (!ST_SUCCESS(VfsStat(dst, &di))) {
        st = VfsCreate(dst, true);
        if (!ST_SUCCESS(st)) return st;
    }
    DIR_LIST l;
    st = DirRead(src, &l);
    if (!ST_SUCCESS(st)) return st;
    for (int i = 0; i < l.n && ST_SUCCESS(st); i++) {
        if (!strcmp(l.e[i].name, ".") || !strcmp(l.e[i].name, "..")) continue;
        char s2[VFS_PATH_MAX], d2[VFS_PATH_MAX];
        Join(src, l.e[i].name, s2);
        Join(dst, l.e[i].name, d2);
        st = CopyTree(s2, d2, true, depth + 1);
    }
    DirFree(&l);
    return st;
}

static bool IsDir(const char *abs)
{
    FILE_INFO fi;
    return ST_SUCCESS(VfsStat(abs, &fi)) && (fi.attr & FA_DIRECTORY);
}

/* shared by cp and mv */
static int CopyMove(const char *cmd, int argc, char **argv, bool move)
{
    static const char valid[] = "rRf";
    unsigned f;
    int first = Flags(cmd, argc, argv, valid, &f);
    if (first < 0) return 1;
    bool rec = Has(valid, f, 'r') || Has(valid, f, 'R') || move;
    if (argc - first < 2) { ShMsg("%s: missing destination file operand\n", cmd); return 1; }

    char dst[VFS_PATH_MAX];
    STATUS st = ShResolve(argv[argc - 1], dst);
    if (!ST_SUCCESS(st)) { ShErr(cmd, argv[argc - 1], st); return 1; }
    bool dst_dir = IsDir(dst);
    if (argc - first > 2 && !dst_dir) { ShMsg("%s: target '%s' is not a directory\n", cmd, argv[argc - 1]); return 1; }

    int status = 0;
    for (int i = first; i < argc - 1; i++) {
        char src[VFS_PATH_MAX], target[VFS_PATH_MAX];
        st = ShResolve(argv[i], src);
        if (ST_SUCCESS(st)) {
            if (dst_dir) Join(dst, BaseName(src), target); else strlcpy(target, dst, sizeof(target));
            if (!strcmp(src, target)) { ShMsg("%s: '%s' and '%s' are the same file\n", cmd, argv[i], argv[argc - 1]); status = 1; continue; }
            size_t sl = strlen(src);
            if (IsDir(src) && !strncmp(target, src, sl) && target[sl] == '/') {
                ShMsg("%s: cannot copy a directory, '%s', into itself, '%s'\n", cmd, argv[i], target);
                status = 1;
                continue;
            }
            if (move) {                                    /* same volume: a cheap directory-entry rename */
                FILE_INFO ti;
                if (ST_SUCCESS(VfsStat(target, &ti)) && !(ti.attr & FA_DIRECTORY)) VfsRemove(target);
                st = VfsRename(src, target);
                if (st != ST_UNSUPPORTED) {
                    if (!ST_SUCCESS(st)) { ShMsg("mv: cannot move '%s': %s\n", argv[i], StrError(st)); status = 1; }
                    continue;
                }
            }
            st = CopyTree(src, target, rec, 0);
            if (ST_SUCCESS(st) && move) st = RemoveTree(src, false);
        }
        if (!ST_SUCCESS(st)) {
            if (st == ST_IS_DIR && !rec) ShMsg("%s: -r not specified; omitting directory '%s'\n", cmd, argv[i]);
            else ShMsg("%s: cannot %s '%s': %s\n", cmd, move ? "move" : "copy", argv[i], StrError(st));
            status = 1;
        }
    }
    return status;
}

static int CmdCp(int argc, char **argv) { return CopyMove("cp", argc, argv, false); }
static int CmdMv(int argc, char **argv) { return CopyMove("mv", argc, argv, true); }

static int CmdStat(int argc, char **argv)
{
    if (argc < 2) { ShMsg("stat: missing operand\n"); return 1; }
    int status = 0;
    for (int i = 1; i < argc; i++) {
        char abs[VFS_PATH_MAX];
        FILE_INFO fi;
        STATUS st = ShResolve(argv[i], abs);
        if (ST_SUCCESS(st)) st = VfsStat(abs, &fi);
        if (!ST_SUCCESS(st)) { ShMsg("stat: cannot stat '%s': %s\n", argv[i], StrError(st)); status = 1; continue; }
        char mode[11];
        ModeString(&fi, mode);
        Out("  File: %s\n  Size: %-12llu Type: %s\nAccess: (%s)\nModify: %04d-%02d-%02d %02d:%02d:%02d\n",
            argv[i], (unsigned long long)fi.size, (fi.attr & FA_DIRECTORY) ? "directory" : "regular file", mode,
            1980 + (fi.date >> 9), (fi.date >> 5) & 15, fi.date & 31, fi.time >> 11, (fi.time >> 5) & 63, (fi.time & 31) * 2);
    }
    return status;
}

static int CmdCmp(int argc, char **argv)
{
    if (argc < 3) { ShMsg("cmp: missing operand\n"); return 2; }
    char a[VFS_PATH_MAX], b[VFS_PATH_MAX];
    STATUS st = ShResolve(argv[1], a);
    if (ST_SUCCESS(st)) st = ShResolve(argv[2], b);
    if (!ST_SUCCESS(st)) { ShErr("cmp", argv[1], st); return 2; }

    static uint8_t ca[4096], cb[4096];
    uint64_t off = 0;
    for (;;) {
        size_t na = 0, nb = 0;
        st = VfsRead(a, off, ca, sizeof(ca), &na);
        if (!ST_SUCCESS(st)) { ShErr("cmp", argv[1], st); return 2; }
        st = VfsRead(b, off, cb, sizeof(cb), &nb);
        if (!ST_SUCCESS(st)) { ShErr("cmp", argv[2], st); return 2; }
        size_t n = na < nb ? na : nb;
        for (size_t i = 0; i < n; i++)
            if (ca[i] != cb[i]) {
                Out("%s %s differ: byte %llu\n", argv[1], argv[2], (unsigned long long)(off + i + 1));
                return 1;
            }
        if (na != nb) { Out("cmp: EOF on %s after byte %llu\n", na < nb ? argv[1] : argv[2], (unsigned long long)(off + n)); return 1; }
        if (!na) return 0;
        off += na;
    }
}

static int CmdHexdump(int argc, char **argv)
{
    size_t limit = 0;
    const char *file = 0;
    for (int i = 1; i < argc; i++) {
        if ((!strcmp(argv[i], "-n") || !strcmp(argv[i], "-l")) && i + 1 < argc) {
            bool ok;
            limit = (size_t)RtlParseU64(argv[++i], 0, &ok);
        } else if (argv[i][0] != '-' || !argv[i][1]) file = argv[i];
    }
    SRC src[1];
    int status = 0;
    char *args[2] = { argv[0], (char *)file };
    int n = GetSources("hexdump", file ? 2 : 1, args, 1, src, 1, &status);
    if (!n) return status ? status : 1;

    size_t len = src[0].len;
    if (limit && limit < len) len = limit;
    const uint8_t *d = (const uint8_t *)src[0].data;
    for (size_t row = 0; row < len; row += 16) {
        Out("%08zx  ", row);
        for (size_t i = 0; i < 16; i++) {
            if (row + i < len) Out("%02x ", d[row + i]); else Out("   ");
            if (i == 7) Out(" ");
        }
        Out(" |");
        for (size_t i = 0; i < 16 && row + i < len; i++) Out("%c", (d[row + i] >= 0x20 && d[row + i] < 0x7F) ? d[row + i] : '.');
        Out("|\n");
    }
    Out("%08zx\n", len);
    FreeSources(src, n);
    return status;
}

/* ==== text filters ============================================================================================ */

static const char *FindStr(const char *h, size_t hn, const char *nd, size_t nn, bool icase)
{
    if (!nn) return h;
    for (size_t i = 0; i + nn <= hn; i++) {
        size_t k = 0;
        while (k < nn && (icase ? RtlToLower(h[i + k]) == RtlToLower(nd[k]) : h[i + k] == nd[k])) k++;
        if (k == nn) return h + i;
    }
    return 0;
}

static int CmdGrep(int argc, char **argv)
{
    static const char valid[] = "ivncEF";
    unsigned f;
    int first = Flags("grep", argc, argv, valid, &f);
    if (first < 0) return 2;
    if (first >= argc) { ShMsg("Usage: grep [-ivnc] PATTERN [FILE]...\n"); return 2; }
    bool icase = Has(valid, f, 'i'), inv = Has(valid, f, 'v'), num = Has(valid, f, 'n'), count = Has(valid, f, 'c');

    const char *pat = argv[first];
    size_t pl = strlen(pat);
    bool bol = pl && pat[0] == '^', eol = pl && pat[pl - 1] == '$';
    if (bol) { pat++; pl--; }
    if (eol && pl) pl--;

    SRC src[MAX_SRC];
    int status = 0, n = GetSources("grep", argc, argv, first + 1, src, MAX_SRC, &status);
    bool many = n > 1;
    bool any = false;

    for (int i = 0; i < n; i++) {
        size_t pos = 0, ll;
        const char *line;
        unsigned long lineno = 0, matches = 0;
        while (NextLine(src[i].data, src[i].len, &pos, &line, &ll)) {
            lineno++;
            const char *hit = FindStr(line, ll, pat, pl, icase);
            bool m = hit != 0;
            if (m && bol && hit != line) m = false;
            if (m && eol && hit + pl != line + ll) m = false;
            if (m == inv) continue;
            matches++;
            any = true;
            if (count) continue;
            if (many) Out("%s:", src[i].name);
            if (num) Out("%lu:", lineno);
            OutRaw(line, ll);
            OutRaw("\n", 1);
        }
        if (count) { if (many) Out("%s:", src[i].name); Out("%lu\n", matches); }
    }
    FreeSources(src, n);
    return status ? 2 : (any ? 0 : 1);
}

static int CmdWc(int argc, char **argv)
{
    static const char valid[] = "lwc";
    unsigned f;
    int first = Flags("wc", argc, argv, valid, &f);
    if (first < 0) return 1;
    bool l = Has(valid, f, 'l'), w = Has(valid, f, 'w'), c = Has(valid, f, 'c');
    if (!l && !w && !c) l = w = c = true;

    SRC src[MAX_SRC];
    int status = 0, n = GetSources("wc", argc, argv, first, src, MAX_SRC, &status);
    unsigned long tl = 0, tw = 0, tc = 0;
    for (int i = 0; i < n; i++) {
        unsigned long lines = 0, words = 0;
        bool in = false;
        for (size_t k = 0; k < src[i].len; k++) {
            char ch = src[i].data[k];
            if (ch == '\n') lines++;
            if (RtlIsSpace(ch)) in = false; else if (!in) { in = true; words++; }
        }
        if (l) Out("%7lu", lines);
        if (w) Out("%7lu", words);
        if (c) Out("%7zu", src[i].len);
        if (strcmp(src[i].name, "-")) Out(" %s", src[i].name);
        Out("\n");
        tl += lines; tw += words; tc += src[i].len;
    }
    if (n > 1) {
        if (l) Out("%7lu", tl);
        if (w) Out("%7lu", tw);
        if (c) Out("%7lu", tc);
        Out(" total\n");
    }
    FreeSources(src, n);
    return status;
}

static bool ParseCount(int *argc, char ***argv, long *out)
{
    /* accepts "-n N", "-nN" and "-N" at the front of the operands */
    char **a = *argv;
    int i = 1;
    while (i < *argc && a[i][0] == '-' && a[i][1]) {
        const char *s = a[i] + 1;
        bool ok;
        if (*s == 'n') {
            const char *num = s[1] ? s + 1 : (i + 1 < *argc ? a[++i] : "");
            *out = (long)RtlParseU64(num, 10, &ok);
            if (!ok) return false;
        } else if (RtlIsDigit(*s)) {
            *out = (long)RtlParseU64(s, 10, &ok);
            if (!ok) return false;
        } else break;
        i++;
    }
    *argc -= i - 1;
    *argv += i - 1;
    return true;
}

static int HeadTail(const char *cmd, int argc, char **argv, bool tail)
{
    long count = 10;
    if (!ParseCount(&argc, &argv, &count)) { ShMsg("%s: invalid number of lines\n", cmd); return 1; }
    SRC src[MAX_SRC];
    int status = 0, n = GetSources(cmd, argc, argv, 1, src, MAX_SRC, &status);

    for (int i = 0; i < n; i++) {
        if (n > 1) Out("%s==> %s <==\n", i ? "\n" : "", src[i].name);
        size_t total = 0, pos = 0, ll;
        const char *line;
        while (NextLine(src[i].data, src[i].len, &pos, &line, &ll)) total++;
        size_t skip = tail ? (total > (size_t)count ? total - (size_t)count : 0) : 0;
        size_t emit = tail ? total - skip : (size_t)count;
        pos = 0;
        size_t idx = 0;
        while (NextLine(src[i].data, src[i].len, &pos, &line, &ll)) {
            if (idx++ < skip) continue;
            if (emit-- == 0) break;
            OutRaw(line, ll);
            OutRaw("\n", 1);
        }
    }
    FreeSources(src, n);
    return status;
}

static int CmdHead(int argc, char **argv) { return HeadTail("head", argc, argv, false); }
static int CmdTail(int argc, char **argv) { return HeadTail("tail", argc, argv, true); }

typedef struct LINEREF { const char *p; size_t n; } LINEREF;

static int CmpLines(const LINEREF *a, const LINEREF *b, bool numeric)
{
    if (numeric) {
        long x = 0, y = 0;
        for (size_t i = 0; i < a->n && RtlIsDigit(a->p[i]); i++) x = x * 10 + (a->p[i] - '0');
        for (size_t i = 0; i < b->n && RtlIsDigit(b->p[i]); i++) y = y * 10 + (b->p[i] - '0');
        if (x != y) return x < y ? -1 : 1;
    }
    size_t n = a->n < b->n ? a->n : b->n;
    int d = memcmp(a->p, b->p, n);
    if (d) return d;
    return a->n == b->n ? 0 : (a->n < b->n ? -1 : 1);
}

static int CmdSort(int argc, char **argv)
{
    static const char valid[] = "rnu";
    unsigned f;
    int first = Flags("sort", argc, argv, valid, &f);
    if (first < 0) return 2;
    bool rev = Has(valid, f, 'r'), num = Has(valid, f, 'n'), uniq = Has(valid, f, 'u');

    SRC src[MAX_SRC];
    int status = 0, n = GetSources("sort", argc, argv, first, src, MAX_SRC, &status);
    size_t cap = 0;
    for (int i = 0; i < n; i++) for (size_t k = 0; k < src[i].len; k++) if (src[i].data[k] == '\n') cap++;
    for (int i = 0; i < n; i++) if (src[i].len && src[i].data[src[i].len - 1] != '\n') cap++;
    LINEREF *refs = ExAllocatePool((cap + 1) * sizeof(LINEREF));
    if (!refs) { FreeSources(src, n); return 2; }

    size_t m = 0;
    for (int i = 0; i < n; i++) {
        size_t pos = 0, ll;
        const char *line;
        while (NextLine(src[i].data, src[i].len, &pos, &line, &ll) && m < cap) { refs[m].p = line; refs[m].n = ll; m++; }
    }
    for (size_t gap = m / 2; gap > 0; gap /= 2)                     /* shell sort */
        for (size_t i = gap; i < m; i++) {
            LINEREF key = refs[i];
            size_t j = i;
            while (j >= gap && (rev ? CmpLines(&refs[j - gap], &key, num) < 0 : CmpLines(&refs[j - gap], &key, num) > 0)) {
                refs[j] = refs[j - gap];
                j -= gap;
            }
            refs[j] = key;
        }
    for (size_t i = 0; i < m; i++) {
        if (uniq && i && !CmpLines(&refs[i - 1], &refs[i], false)) continue;
        OutRaw(refs[i].p, refs[i].n);
        OutRaw("\n", 1);
    }
    ExFreePool(refs);
    FreeSources(src, n);
    return status;
}

static int CmdUniq(int argc, char **argv)
{
    static const char valid[] = "c";
    unsigned f;
    int first = Flags("uniq", argc, argv, valid, &f);
    if (first < 0) return 1;
    SRC src[1];
    int status = 0, n = GetSources("uniq", argc, argv, first, src, 1, &status);
    if (!n) return status;
    const char *prev = 0;
    size_t prevn = 0, pos = 0, ll;
    unsigned run = 0;
    const char *line;
    while (NextLine(src[0].data, src[0].len, &pos, &line, &ll)) {
        if (prev && prevn == ll && !memcmp(prev, line, ll)) { run++; continue; }
        if (prev) { if (Has(valid, f, 'c')) Out("%7u ", run); OutRaw(prev, prevn); OutRaw("\n", 1); }
        prev = line; prevn = ll; run = 1;
    }
    if (prev) { if (Has(valid, f, 'c')) Out("%7u ", run); OutRaw(prev, prevn); OutRaw("\n", 1); }
    FreeSources(src, n);
    return status;
}

static int CmdTee(int argc, char **argv)
{
    static const char valid[] = "a";
    unsigned f;
    int first = Flags("tee", argc, argv, valid, &f);
    if (first < 0) return 1;
    if (ShIn.present) OutRaw(ShIn.buf, ShIn.len);
    int status = 0;
    for (int i = first; i < argc; i++) {
        char abs[VFS_PATH_MAX];
        FILE_INFO fi;
        uint64_t off = 0;
        STATUS st = ShResolve(argv[i], abs);
        if (ST_SUCCESS(st)) {
            if (ST_SUCCESS(VfsStat(abs, &fi))) { if (Has(valid, f, 'a')) off = fi.size; else st = VfsTruncate(abs, 0); }
            else st = VfsCreate(abs, false);
        }
        size_t put = 0;
        if (ST_SUCCESS(st) && ShIn.present && ShIn.len) st = VfsWrite(abs, off, ShIn.buf, ShIn.len, &put);
        if (!ST_SUCCESS(st)) { ShErr("tee", argv[i], st); status = 1; }
    }
    return status;
}

static int CmdSeq(int argc, char **argv)
{
    long a = 1, b;
    bool ok;
    if (argc == 2) b = (long)RtlParseU64(argv[1], 10, &ok);
    else if (argc == 3) { a = (long)RtlParseU64(argv[1], 10, &ok); b = (long)RtlParseU64(argv[2], 10, &ok); }
    else { ShMsg("Usage: seq [FIRST] LAST\n"); return 1; }
    for (long i = a; i <= b; i++) Out("%ld\n", i);
    return 0;
}

/* ==== shell state ================================================================================================ */

static void EnvCb(const char *name, const char *value, bool exported, void *ctx)
{
    (void)ctx;
    if (exported) Out("%s=%s\n", name, value);
}

static void ExportCb(const char *name, const char *value, bool exported, void *ctx)
{
    (void)ctx;
    if (exported) Out("export %s='%s'\n", name, value);
}

static int CmdEnv(int argc, char **argv)
{
    (void)argc; (void)argv;
    ShForEachVar(EnvCb, 0);
    return 0;
}

static int CmdExport(int argc, char **argv)
{
    if (argc == 1) { ShForEachVar(ExportCb, 0); return 0; }
    for (int i = 1; i < argc; i++) {
        const char *eq = strchr(argv[i], '=');
        if (eq) {
            char name[24];
            size_t n = (size_t)(eq - argv[i]);
            if (n >= sizeof(name)) n = sizeof(name) - 1;
            memcpy(name, argv[i], n);
            name[n] = 0;
            ShSetVar(name, eq + 1, true);
        } else {
            const char *v = ShGetVar(argv[i]);
            ShSetVar(argv[i], v ? v : "", true);
        }
    }
    return 0;
}

static int CmdUnset(int argc, char **argv)
{
    for (int i = 1; i < argc; i++) ShUnsetVar(argv[i]);
    return 0;
}

static void AliasCb(const char *name, const char *value, void *ctx) { (void)ctx; Out("%s='%s'\n", name, value); }

static int CmdAlias(int argc, char **argv)
{
    if (argc == 1) { ShForEachAlias(AliasCb, 0); return 0; }
    int status = 0;
    for (int i = 1; i < argc; i++) {
        const char *eq = strchr(argv[i], '=');
        if (eq) {
            char name[24];
            size_t n = (size_t)(eq - argv[i]);
            if (n >= sizeof(name)) n = sizeof(name) - 1;
            memcpy(name, argv[i], n);
            name[n] = 0;
            ShSetAlias(name, eq + 1);
        } else {
            const char *v = ShGetAlias(argv[i]);
            if (v) Out("%s='%s'\n", argv[i], v);
            else { ShMsg("alias: %s: not found\n", argv[i]); status = 1; }
        }
    }
    return status;
}

static int CmdUnalias(int argc, char **argv)
{
    for (int i = 1; i < argc; i++) ShUnsetAlias(argv[i]);
    return 0;
}

static int CmdHistory(int argc, char **argv)
{
    int total = ConHistoryCount();
    int from = 0;
    if (argc > 1) { bool ok; int n = (int)RtlParseU64(argv[1], 10, &ok); if (ok && n < total) from = total - n; }
    for (int i = from; i < total; i++) {
        const char *h = ConHistoryGet(i);
        if (h) Out("%5d  %s\n", i + 1, h);
    }
    return 0;
}

static const BUILTIN *FindBuiltin(const char *name)
{
    for (size_t i = 0; i < ShBuiltinCount; i++) if (!strcmp(ShBuiltins[i].name, name)) return &ShBuiltins[i];
    return 0;
}

static int CmdWhich(int argc, char **argv)
{
    int status = 0;
    for (int i = 1; i < argc; i++) {
        const char *al = ShGetAlias(argv[i]);
        if (al) Out("%s: aliased to %s\n", argv[i], al);
        else if (FindBuiltin(argv[i])) Out("%s: shell built-in command\n", argv[i]);
        else { Out("%s not found\n", argv[i]); status = 1; }
    }
    return status;
}

static int CmdSource(int argc, char **argv)
{
    if (argc < 2) { ShMsg("%s: not enough arguments\n", argv[0]); return 1; }
    char abs[VFS_PATH_MAX];
    FILE_INFO fi;
    STATUS st = ShResolve(argv[1], abs);
    if (ST_SUCCESS(st)) st = VfsStat(abs, &fi);
    if (!ST_SUCCESS(st)) { ShMsg("%s: no such file or directory: %s\n", argv[0], argv[1]); return 1; }
    return ShSource(abs);
}

static int CmdTrue(int argc, char **argv) { (void)argc; (void)argv; return 0; }
static int CmdFalse(int argc, char **argv) { (void)argc; (void)argv; return 1; }

static int CmdVolume(int argc, char **argv)
{
    if (!HalAudioPresent()) { ShMsg("volume: no sound device\n"); return 1; }
    if (argc >= 2) {
        bool ok;
        uint64_t v = RtlParseU64(argv[1], 10, &ok);
        if (!ok || v > 100) { ShMsg("volume: expected a number from 0 to 100\n"); return 1; }
        HalAudioSetVolume((int)v);
    }
    Out("volume %d%%\n", HalAudioVolume());
    return 0;
}

/* beep [hz] [ms]: a sine tone */
static int CmdBeep(int argc, char **argv)
{
    if (!HalAudioPresent()) { ShMsg("beep: no sound device\n"); return 1; }
    uint64_t hz = 440, ms = 300;
    bool ok = true;
    if (argc >= 2) hz = RtlParseU64(argv[1], 10, &ok);
    if (ok && argc >= 3) ms = RtlParseU64(argv[2], 10, &ok);
    if (!ok || hz < 20 || hz > 20000 || ms == 0 || ms > 20000) { ShMsg("usage: beep [20-20000 Hz] [1-20000 ms]\n"); return 1; }
    int16_t blk[2048 * 2];
    uint64_t frames = ms * 48, phase = 0, step = (hz << 10 << 16) / 48000;     /* 16.16 fixed point, 1024 steps per period */
    for (uint64_t done = 0; done < frames; ) {
        int n = frames - done > 2048 ? 2048 : (int)(frames - done);
        for (int i = 0; i < n; i++, phase += step) {
            int s = HalAudioSine((unsigned)(phase >> 16)) / 4;                  /* leave headroom */
            int fade = 1000;                                                    /* 1000-sample fade in and out against clicks */
            uint64_t pos = done + (uint64_t)i;
            int gain = pos < (uint64_t)fade ? (int)pos : (frames - pos) < (uint64_t)fade ? (int)(frames - pos) : fade;
            s = s * gain / fade;
            blk[2 * i] = blk[2 * i + 1] = (int16_t)s;
        }
        if (HalAudioWrite(blk, (size_t)n * 4) < 0) return 1;
        done += (uint64_t)n;
    }
    HalAudioDrain();
    return 0;
}

/* play FILE.wav: PCM WAV files (8 or 16 bit, mono or stereo, any rate) */
static int CmdPlay(int argc, char **argv)
{
    if (argc < 2) { ShMsg("usage: play file.wav\n"); return 1; }
    if (!HalAudioPresent()) { ShMsg("play: no sound device\n"); return 1; }
    char abs[VFS_PATH_MAX];
    if (!ST_SUCCESS(ShResolve(argv[1], abs))) { ShErr("play", argv[1], ST_INVALID); return 1; }
    FILE_INFO fi;
    STATUS st = VfsStat(abs, &fi);
    if (!ST_SUCCESS(st)) { ShErr("play", argv[1], st); return 1; }
    if ((fi.attr & FA_DIRECTORY) || fi.size < 44 || fi.size > (48u << 20)) { ShMsg("play: %s: not a usable WAV file\n", argv[1]); return 1; }
    uint8_t *w = ExAllocatePool((size_t)fi.size);
    if (!w) { ShMsg("play: out of memory\n"); return 1; }
    size_t have = 0;
    while (have < fi.size) {
        size_t got = 0;
        st = VfsRead(abs, have, w + have, (size_t)fi.size - have, &got);
        if (!ST_SUCCESS(st) || !got) break;
        have += got;
    }
    int rc = 1;
    if (have == fi.size && !memcmp(w, "RIFF", 4) && !memcmp(w + 8, "WAVE", 4)) {
        int channels = 0, rate = 0, bits = 0, fmt = 0;
        size_t off = 12;
        while (off + 8 <= have) {
            uint32_t len = (uint32_t)w[off + 4] | (uint32_t)w[off + 5] << 8 | (uint32_t)w[off + 6] << 16 | (uint32_t)w[off + 7] << 24;
            const uint8_t *body = w + off + 8;
            if (!memcmp(w + off, "fmt ", 4) && len >= 16 && off + 8 + 16 <= have) {
                fmt = body[0] | body[1] << 8; channels = body[2] | body[3] << 8;
                rate = (int)((uint32_t)body[4] | (uint32_t)body[5] << 8 | (uint32_t)body[6] << 16 | (uint32_t)body[7] << 24);
                bits = body[14] | body[15] << 8;
            } else if (!memcmp(w + off, "data", 4)) {
                size_t avail = have - (off + 8);
                if (len > avail) len = (uint32_t)avail;
                if (fmt != 1 || (channels != 1 && channels != 2) || (bits != 8 && bits != 16) || rate < 4000) {
                    ShMsg("play: only PCM WAV (8/16-bit, mono/stereo) is supported (format %d, %d ch, %d bit, %d Hz)\n", fmt, channels, bits, rate);
                } else {
                    size_t fsz = (size_t)channels * (size_t)(bits / 8);
                    Out("%d Hz, %d-bit, %s, %u.%u s\n", rate, bits, channels == 1 ? "mono" : "stereo",
                        (unsigned)(len / fsz / (size_t)rate), (unsigned)(len / fsz * 10 / (size_t)rate % 10));
                    if (HalAudioPlayPcm(body, len / fsz, rate, channels, bits) >= 0) { HalAudioDrain(); rc = 0; }
                }
                break;
            }
            off += 8 + len + (len & 1);
        }
    } else ShMsg("play: %s: not a WAV file\n", argv[1]);
    ExFreePool(w);
    return rc;
}

static int CmdSleep(int argc, char **argv)
{
    if (argc < 2) { ShMsg("sleep: missing operand\n"); return 1; }
    bool ok;
    uint64_t s = RtlParseU64(argv[1], 10, &ok);
    if (!ok) { ShMsg("sleep: invalid time interval '%s'\n", argv[1]); return 1; }
    HalSleepMs((uint32_t)(s * 1000));
    return 0;
}

static int CmdClear(int argc, char **argv) { (void)argc; (void)argv; Out("\x1b[2J\x1b[H"); return 0; }

static int CmdPs(int argc, char **argv)
{
    (void)argc; (void)argv;
    Out("  PID STAT NAME\n");
    for (int i = 0; ProcAt(i); i++) {
        PROCESS *p = ProcAt(i);
        Out("%5d %-4s %s\n", p->pid, p->alive ? "R" : "Z", p->name);
    }
    return 0;
}

static int CmdOpen(int argc, char **argv)
{
    if (argc < 2) { ShMsg("usage: open program [args...]\n"); return 1; }
    char prog[VFS_PATH_MAX], args[128];
    if (!ShResolveProgram(argv[1], prog)) { ShMsg("open: %s: command not found\n", argv[1]); return 127; }
    args[0] = 0;
    for (int i = 2; i < argc; i++) {
        if (i > 2) strlcat(args, " ", sizeof(args));
        strlcat(args, argv[i], sizeof(args));
    }
    return ShRunProgram(prog, args, false);
}

static int CmdHelp(int argc, char **argv)
{
    (void)argc; (void)argv;
    Out("FlacOS zsh - built-in commands:\n\n");
    for (size_t i = 0; i < ShBuiltinCount; i++)
        Out("  %-10s %-22s %s\n", ShBuiltins[i].name, ShBuiltins[i].usage, ShBuiltins[i].help);
    Out("\nTab completes, Up/Down browse history, Ctrl-A/E/U/K/W/L/D edit. Pipes (|), > >> <, && || ;, * ? globs, $VAR, aliases (~/.zshrc).\n");
    return 0;
}

static int CmdExit(int argc, char **argv) { (void)argc; (void)argv; ShRequestExit(); return 0; }

static int CmdZsh(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "--version")) { Out("zsh 5.9 (static-zsh %s, zsh-compatible subset)\n", STATIC_VERSION_STR); return 0; }
    Out("zsh: this is the login shell; use 'exit' to log out\n");
    return 0;
}

/* ==== system information ========================================================================================== */

static int CmdUname(int argc, char **argv)
{
    static const char valid[] = "asnrvmo";
    unsigned f;
    if (Flags("uname", argc, argv, valid, &f) < 0) return 1;
    if (!f) f = 1;
    bool all = Has(valid, f, 'a');
    const char *host = ShGetVar("HOSTNAME");
    bool sp = false;
    if (all || Has(valid, f, 's')) { Out("static"); sp = true; }
    if (all || Has(valid, f, 'n')) { Out("%s%s", sp ? " " : "", host ? host : "static"); sp = true; }
    if (all || Has(valid, f, 'r')) { Out("%s%s", sp ? " " : "", STATIC_VERSION_STR); sp = true; }
    if (all || Has(valid, f, 'v')) { Out("%s#1 %s", sp ? " " : "", __DATE__); sp = true; }
    if (all || Has(valid, f, 'm')) { Out("%sx86_64", sp ? " " : ""); sp = true; }
    if (all || Has(valid, f, 'o')) { Out("%sFlacOS", sp ? " " : ""); }
    Out("\n");
    return 0;
}

static int CmdWhoami(int argc, char **argv) { (void)argc; (void)argv; Out("%s\n", UserCurrent()->name); return 0; }

static int CmdId(int argc, char **argv)
{
    const USER *u = argc >= 2 ? UserFind(argv[1]) : UserCurrent();
    if (!u) { ShMsg("id: %s: no such user\n", argv[1]); return 1; }
    Out("uid=%u(%s) gid=%u(%s) groups=%u(%s)\n", u->uid, u->name, u->uid, u->name, u->uid, u->name);
    return 0;
}

static const char *UserErr(STATUS st)
{
    switch (st) {
    case ST_EXISTS:    return "user already exists";
    case ST_NOT_FOUND: return "no such user";
    case ST_NO_SPACE:  return "too many users";
    case ST_INVALID:   return "invalid user name or request (names: a-z 0-9 _ -, starting with a letter)";
    default:           return StrError(st);
    }
}

static int CmdUsers(int argc, char **argv)
{
    (void)argc; (void)argv;
    for (int i = 0; i < UsersCount(); i++) {
        const USER *u = UserAt(i);
        Out("%-12s uid %-5u %-20s %s%s\n", u->name, u->uid, u->home, UserHasPassword(u) ? "password" : "no password", u == UserCurrent() ? "   <- you" : "");
    }
    return 0;
}

/* useradd NAME [PASSWORD]: creates the account and its home directory (/home/NAME) */
static int CmdUseradd(int argc, char **argv)
{
    if (argc < 2) { ShMsg("usage: useradd name [password]\n"); return 1; }
    STATUS st = UserAdd(argv[1], argc >= 3 ? argv[2] : "", true);
    if (!ST_SUCCESS(st)) { ShMsg("useradd: %s: %s\n", argv[1], UserErr(st)); return 1; }
    Out("created %s, home /home/%s\n", argv[1], argv[1]);
    return 0;
}

/* passwd [-d] [NAME] [PASSWORD]: -d removes the password; without a password argument the console asks for it */
static int CmdPasswd(int argc, char **argv)
{
    bool remove = false;
    int a = 1;
    if (a < argc && !strcmp(argv[a], "-d")) { remove = true; a++; }
    const char *name = UserCurrent()->name, *pw = 0;
    if (a < argc && UserFind(argv[a])) name = argv[a++];
    if (a < argc) pw = argv[a];
    char buf[64];
    if (remove) pw = "";
    else if (!pw) {
        if (!ConInteractive) { ShMsg("passwd: give the new password as an argument\n"); return 1; }
        KePrint("New password: ");
        if (!ShReadSecret(buf, sizeof(buf))) return 1;
        pw = buf;
    }
    STATUS st = UserSetPassword(name, pw);
    if (!ST_SUCCESS(st)) { ShMsg("passwd: %s: %s\n", name, UserErr(st)); return 1; }
    Out("password %s for %s\n", pw[0] ? "changed" : "removed", name);
    return 0;
}

static int CmdUserdel(int argc, char **argv)
{
    bool rm = argc >= 3 && !strcmp(argv[1], "-r");
    if (argc < (rm ? 3 : 2)) { ShMsg("usage: userdel [-r] name\n"); return 1; }
    const char *name = argv[rm ? 2 : 1];
    STATUS st = UserDelete(name, rm);
    if (!ST_SUCCESS(st)) { ShMsg("userdel: %s: %s\n", name, st == ST_INVALID ? "cannot delete the signed-in or the last account" : UserErr(st)); return 1; }
    return 0;
}

/* su NAME [PASSWORD]: signs in as another user (this session, shell and new programs) */
static int CmdSu(int argc, char **argv)
{
    if (argc < 2) { ShMsg("usage: su name [password]\n"); return 1; }
    const USER *u = UserFind(argv[1]);
    if (!u) { ShMsg("su: user %s does not exist\n", argv[1]); return 1; }
    if (u != UserCurrent() && UserHasPassword(u)) {
        char pw[64];
        if (argc >= 3) strlcpy(pw, argv[2], sizeof(pw));
        else if (ConInteractive) { KePrint("Password: "); if (!ShReadSecret(pw, sizeof(pw))) return 1; }
        else { ShMsg("su: password required: su name password\n"); return 1; }
        if (!UserPasswordOk(u, pw)) { ShMsg("su: Authentication failure\n"); return 1; }
    }
    UserLogin(u);
    return 0;
}

static int CmdHostname(int argc, char **argv)
{
    (void)argc; (void)argv;
    Out("%s\n", ShGetVar("HOSTNAME") ? ShGetVar("HOSTNAME") : "static");
    return 0;
}

static int CmdDate(int argc, char **argv)
{
    HAL_TIME t;
    HalReadRtc(&t);
    if (argc > 1 && argv[1][0] == '+') {
        for (const char *p = argv[1] + 1; *p; p++) {
            if (*p != '%' || !p[1]) { OutRaw(p, 1); continue; }
            p++;
            switch (*p) {
            case 'Y': Out("%04u", t.year); break;
            case 'm': Out("%02u", t.month); break;
            case 'd': Out("%02u", t.day); break;
            case 'e': Out("%2u", t.day); break;
            case 'H': Out("%02u", t.hour); break;
            case 'M': Out("%02u", t.minute); break;
            case 'S': Out("%02u", t.second); break;
            case 'F': Out("%04u-%02u-%02u", t.year, t.month, t.day); break;
            case 'T': Out("%02u:%02u:%02u", t.hour, t.minute, t.second); break;
            case 'a': Out("%s", DayNames[DayOfWeek(t.year, t.month, t.day)]); break;
            case 'b': Out("%s", MonthNames[(t.month ? t.month : 1) - 1]); break;
            case 's': Out("%lld", (long long)KeBoot.boot_unix_time + (long long)(HalUptimeMs() / 1000)); break;
            case '%': Out("%%"); break;
            default:  Out("%%%c", *p);
            }
        }
        Out("\n");
        return 0;
    }
    Out("%s %s %2u %02u:%02u:%02u UTC %04u\n", DayNames[DayOfWeek(t.year, t.month, t.day)],
        MonthNames[(t.month ? t.month : 1) - 1], t.day, t.hour, t.minute, t.second, t.year);
    return 0;
}

static int CmdUptime(int argc, char **argv)
{
    (void)argc; (void)argv;
    HAL_TIME t;
    HalReadRtc(&t);
    uint64_t s = HalUptimeMs() / 1000;
    if (s >= 3600) Out(" %02u:%02u:%02u up %llu:%02llu, 1 user, load average: 0.00, 0.00, 0.00\n", t.hour, t.minute, t.second,
                       (unsigned long long)(s / 3600), (unsigned long long)(s / 60 % 60));
    else Out(" %02u:%02u:%02u up %llu min, 1 user, load average: 0.00, 0.00, 0.00\n", t.hour, t.minute, t.second,
             (unsigned long long)(s / 60));
    return 0;
}

static void FreeCol(char *out, size_t cap, uint64_t kib, bool human)
{
    if (human) { Human(kib * 1024, out, cap); }
    else RtlFormat(out, cap, "%llu", (unsigned long long)kib);
}

static int CmdFree(int argc, char **argv)
{
    static const char valid[] = "hmkb";
    unsigned f;
    if (Flags("free", argc, argv, valid, &f) < 0) return 1;
    bool human = Has(valid, f, 'h');
    MM_STATS s;
    MmGetStats(&s);
    uint64_t total = s.total_pages * 4, freek = s.free_pages * 4, used = total - freek;
    if (Has(valid, f, 'm') && !human) { total >>= 10; freek >>= 10; used >>= 10; }
    if (Has(valid, f, 'b') && !human) { total <<= 10; freek <<= 10; used <<= 10; }
    char t[24], u[24], fr[24];
    if (human) {
        Human(s.total_pages * 4096, t, sizeof(t));
        Human((s.total_pages - s.free_pages) * 4096, u, sizeof(u));
        Human(s.free_pages * 4096, fr, sizeof(fr));
    } else {
        FreeCol(t, sizeof(t), total, false);
        FreeCol(u, sizeof(u), used, false);
        FreeCol(fr, sizeof(fr), freek, false);
    }
    Out("               total        used        free   pool-used\n");
    char pool[24];
    if (human) Human(s.pool_used, pool, sizeof(pool));
    else RtlFormat(pool, sizeof(pool), "%llu", (unsigned long long)(s.pool_used >> 10));
    Out("Mem:    %12s%12s%12s%12s\n", t, u, fr, pool);
    return 0;
}

static int CmdDf(int argc, char **argv)
{
    static const char valid[] = "h";
    unsigned f;
    if (Flags("df", argc, argv, valid, &f) < 0) return 1;
    bool human = Has(valid, f, 'h');
    Out("%-12s %8s %8s %8s %5s  %s\n", "Filesystem", human ? "Size" : "1K-blocks", "Used", "Avail", "Use%", "Mounted on");
    for (int i = 0; i < VfsMountCount(); i++) {
        VOLUME *v = VfsMountAt(i);
        uint64_t total = (uint64_t)v->info.total_clusters * v->info.cluster_bytes;
        uint64_t freeb = (uint64_t)v->info.free_clusters * v->info.cluster_bytes;
        if (!v->fsd->info || !total) continue;
        uint64_t used = total - freeb;
        char a[16], b[16], c[16];
        if (human) { Human(total, a, sizeof(a)); Human(used, b, sizeof(b)); Human(freeb, c, sizeof(c)); }
        else {
            RtlFormat(a, sizeof(a), "%llu", (unsigned long long)(total >> 10));
            RtlFormat(b, sizeof(b), "%llu", (unsigned long long)(used >> 10));
            RtlFormat(c, sizeof(c), "%llu", (unsigned long long)(freeb >> 10));
        }
        Out("%-12s %8s %8s %8s %4llu%%  %s\n", v->devname, a, b, c, (unsigned long long)(total ? used * 100 / total : 0), v->mountpoint);
    }
    return 0;
}

static int CmdLspci(int argc, char **argv)
{
    (void)argc; (void)argv;
    for (int i = 0; i < HalPciCount(); i++) {
        const HAL_PCI_DEV *d = HalPciAt(i);
        Out("%02x:%02x.%x %02x%02x: %04x:%04x  %s\n", d->bus, d->dev, d->fn, d->class_code, d->subclass, d->vendor, d->device, d->name);
    }
    Out("pointer: %s    video: %s\n", HalVmmouseActive() ? "VMMouse (absolute)" : "PS/2 (relative)",
        HalBgaPresent() ? "Bochs VGA (mode setting)" : "firmware framebuffer");
    return 0;
}

/* hz: how fast can this machine push frames? Measures the host update rate and the timer resolution. */
static int CmdHz(int argc, char **argv)
{
    (void)argc; (void)argv;
    Out("display : %ux%u, %s\n", KeBoot.fb.width, KeBoot.fb.height, HalVgpuActive() ? "virtio-gpu (frames pushed by the guest)" : HalBgaPresent() ? "Bochs VGA (polled by the host, ~30 Hz)" : "firmware framebuffer");
    if (HalVgpuActive()) {
        uint32_t n = HalVgpuBenchmark(1000);
        Out("updates : the host accepts %u frame updates per second (the window shows at most your monitor's rate)\n", n);
    }
    uint64_t t0 = HalUptimeMs();
    for (int i = 0; i < 20; i++) KeSleepMs(1);
    uint64_t dt = HalUptimeMs() - t0;
    Out("timer   : sleep(1 ms) takes %u.%u ms on average\n", (unsigned)(dt / 20), (unsigned)(dt * 10 / 20 % 10));
    Out("          scheduler tick 200 Hz, time base TSC\n");
    return 0;
}

/* Remembers the resolution in ~/.config/desktop.ini (res_w / res_h) so the desktop restores it at the next boot. */
static void SaveResolution(uint32_t w, uint32_t h)
{
    static const char *ini = "/home/admin/.config/desktop.ini";
    char old[1024], out[1100];
    size_t got = 0, o = 0;
    VfsCreate("/home/admin/.config", true);
    if (ST_SUCCESS(VfsRead(ini, 0, old, sizeof(old) - 1, &got))) {
        old[got] = 0;
        for (char *line = old; *line;) {
            char *nl = strchr(line, '\n');
            size_t len = nl ? (size_t)(nl - line) + 1 : strlen(line);
            bool skip = !strncmp(line, "res_w=", 6) || !strncmp(line, "res_h=", 6);
            if (!skip && o + len < sizeof(out) - 40) { memcpy(out + o, line, len); o += len; }
            line += len;
        }
    }
    o += (size_t)RtlFormat(out + o, sizeof(out) - o, "res_w=%u\nres_h=%u\n", w, h);
    size_t done;
    VfsTruncate(ini, 0);
    if (!ST_SUCCESS(VfsWrite(ini, 0, out, o, &done))) { VfsCreate(ini, false); VfsWrite(ini, 0, out, o, &done); }
}

static int CmdResolution(int argc, char **argv)
{
    uint32_t w = 0, h = 0;
    if (argc >= 2) {
        const char *s = argv[1];
        while (*s >= '0' && *s <= '9') w = w * 10 + (uint32_t)(*s++ - '0');
        if (*s == 'x' || *s == 'X' || *s == ',') s++; else if (argc >= 3) s = argv[2];
        while (*s >= '0' && *s <= '9') h = h * 10 + (uint32_t)(*s++ - '0');
    }
    if (!w || !h) {
        Out("current: %ux%u\nusage  : resolution WIDTHxHEIGHT   (640x480 .. 2560x1600), e.g. 1920x1080, 1600x900, 1366x768, 1280x720\n",
            KeBoot.fb.width, KeBoot.fb.height);
        return argc >= 2 ? 1 : 0;
    }
    bool ok = HalVgpuActive() ? HalVgpuSetMode(w, h) : HalBgaPresent() ? HalBgaSetMode(w, h) : false;
    if (!ok) { ShMsg("resolution: cannot set %ux%u on this display\n", w, h); return 1; }
    MSG m;
    memset(&m, 0, sizeof(m));
    m.type = 13;                                      /* M_RELOAD: the desktop re-reads the screen size */
    MsgSend(1, &m);
    SaveResolution(w, h);
    Out("resolution set to %ux%u (saved)\n", w, h);
    return 0;
}

static void IpText(uint32_t ip, char *out, size_t cap)
{
    RtlFormat(out, cap, "%u.%u.%u.%u", ip & 255, (ip >> 8) & 255, (ip >> 16) & 255, ip >> 24);
}

static int CmdIfconfig(int argc, char **argv)
{
    (void)argc; (void)argv;
    ABI_NETINFO n;
    NetGetInfo(&n);
    char ip[20], mask[20], gw[20], dns[20];
    IpText(n.ip, ip, sizeof(ip)); IpText(n.mask, mask, sizeof(mask)); IpText(n.gw, gw, sizeof(gw)); IpText(n.dns, dns, sizeof(dns));
    Out("eth0: flags=%s\n      inet %s  netmask %s  gateway %s  dns %s\n      ether %02x:%02x:%02x:%02x:%02x:%02x\n      RX frames %llu  TX frames %llu\n",
        n.up ? "UP,RUNNING" : "DOWN", ip, mask, gw, dns, n.mac[0], n.mac[1], n.mac[2], n.mac[3], n.mac[4], n.mac[5],
        (unsigned long long)n.rx, (unsigned long long)n.tx);
    return 0;
}

static int CmdNslookup(int argc, char **argv)
{
    if (argc < 2) { ShMsg("usage: nslookup name\n"); return 1; }
    uint32_t ip;
    STATUS st = NetResolve(argv[1], &ip);
    if (!ST_SUCCESS(st)) { ShMsg("nslookup: can't resolve '%s': %s\n", argv[1], StrError(st)); return 1; }
    char t[20];
    IpText(ip, t, sizeof(t));
    Out("%s has address %s\n", argv[1], t);
    return 0;
}

static int CmdPing(int argc, char **argv)
{
    if (argc < 2) { ShMsg("usage: ping host\n"); return 1; }
    uint32_t ip;
    STATUS st = NetResolve(argv[1], &ip);
    if (!ST_SUCCESS(st)) { ShMsg("ping: %s: %s\n", argv[1], StrError(st)); return 1; }
    char t[20];
    IpText(ip, t, sizeof(t));
    Out("PING %s (%s) 32 bytes of data\n", argv[1], t);
    int got = 0;
    for (int i = 0; i < 4; i++) {
        uint32_t rtt = 0;
        st = NetPing(ip, 1500, &rtt);
        if (ST_SUCCESS(st)) { got++; Out("32 bytes from %s: icmp_seq=%d time=%u ms\n", t, i + 1, rtt); }
        else Out("Request timeout for icmp_seq %d\n", i + 1);
        HalSleepMs(400);
    }
    Out("--- %d packets transmitted, %d received\n", 4, got);
    return got ? 0 : 1;
}

static int CmdMount(int argc, char **argv)
{
    (void)argc; (void)argv;
    for (int i = 0; i < VfsMountCount(); i++) {
        VOLUME *v = VfsMountAt(i);
        Out("%s on %s type %s (%s)\n", v->devname, v->mountpoint, v->fsd->type, v->fsd->write ? "rw" : "ro");
    }
    return 0;
}

static int CmdLsblk(int argc, char **argv)
{
    (void)argc; (void)argv;
    Out("%-10s %8s %-5s %s\n", "NAME", "SIZE", "TYPE", "MOUNTPOINT");
    for (int d = 0; d < AtaDiskCount(); d++) {
        DEVICE_OBJECT *disk = AtaDisk(d);
        char name[24], size[16], path[48];
        DevNameOf(disk, name, sizeof(name));
        Human(disk->sector_count * disk->sector_size, size, sizeof(size));
        Out("%-10s %8s %-5s\n", name, size, "disk");

        RtlFormat(path, sizeof(path), "\\Device\\Harddisk%d", d);
        OBJECT *dir;
        if (!ST_SUCCESS(ObLookup(path, &dir))) continue;
        for (OBJECT *c = dir->first_child; c; c = c->next) {
            if (c->type != OB_TYPE_DEVICE) continue;
            DEVICE_OBJECT *p = (DEVICE_OBJECT *)c;
            if (p->dev_type != DEV_PARTITION) continue;
            char pn[24], ps[16], label[32];
            DevNameOf(p, pn, sizeof(pn));
            Human(p->sector_count * p->sector_size, ps, sizeof(ps));
            RtlFormat(label, sizeof(label), "|-%s", pn);
            Out("%-10s %8s %-5s %s\n", label, ps, "part", p->vol ? p->vol->mountpoint : "");
        }
    }
    return 0;
}

static void ObjCb(OBJECT *o, int depth, void *ctx)
{
    (void)ctx;
    for (int i = 0; i < depth; i++) Out("  ");
    if (!o->parent) { Out("\\\n"); return; }
    switch (o->type) {
    case OB_TYPE_DIRECTORY: Out("\x1b[1;34m%s\x1b[0m\n", o->name); break;
    case OB_TYPE_SYMLINK:   Out("%s -> %s\n", o->name, ((OB_SYMLINK *)o)->target); break;
    case OB_TYPE_DEVICE: {
        DEVICE_OBJECT *d = (DEVICE_OBJECT *)o;
        Out("%s  [%s%s%s]\n", o->name, IoDeviceTypeName(d->dev_type), d->info[0] ? ": " : "", d->info);
        break;
    }
    case OB_TYPE_DRIVER: Out("%s  [%s]\n", o->name, ((DRIVER_OBJECT *)o)->description); break;
    default: Out("%s\n", o->name);
    }
}

static int CmdLsobj(int argc, char **argv)
{
    OBJECT *o;
    const char *p = argc > 1 ? argv[1] : "\\";
    STATUS st = ObLookup(p, &o);
    if (!ST_SUCCESS(st)) { ShErr("lsobj", p, st); return 1; }
    ObWalk(o, ObjCb, 0);
    return 0;
}

static int CmdDmesg(int argc, char **argv)
{
    (void)argc; (void)argv;
    static char log[16384];
    size_t n = KeReadLog(log, sizeof(log));
    OutRaw(log, n);
    return 0;
}

static int CmdFastfetch(int argc, char **argv)
{
    (void)argc; (void)argv;
    static const char *const logo[] = {
        " _    ___       _     __     ",
        "| |  / (_)   __(_)___/ /     ",
        "| | / / / | / / / __  /      ",
        "| |/ / /| |/ / / /_/ /       ",
        "|___/_/ |___/_/\\__,_/        ",
        "                              ",
    };
    char brand[49], up[32], mem[48], disk[48], res[32], line[10][96];
    HalCpuBrand(brand);
    MM_STATS s;
    MmGetStats(&s);
    uint64_t sec = HalUptimeMs() / 1000;
    RtlFormat(up, sizeof(up), "%llu min %llu s", (unsigned long long)(sec / 60), (unsigned long long)(sec % 60));
    RtlFormat(mem, sizeof(mem), "%llu MiB / %llu MiB", (unsigned long long)((s.total_pages - s.free_pages) * 4 >> 10),
              (unsigned long long)(s.total_pages * 4 >> 10));
    RtlFormat(res, sizeof(res), "%ux%u", KeBoot.fb.width, KeBoot.fb.height);
    disk[0] = 0;
    VOLUME *root = VfsMountAt(0);
    if (root) {
        uint64_t tot = (uint64_t)root->info.total_clusters * root->info.cluster_bytes;
        uint64_t fr = (uint64_t)root->info.free_clusters * root->info.cluster_bytes;
        RtlFormat(disk, sizeof(disk), "%llu MiB / %llu MiB (%s)", (unsigned long long)((tot - fr) >> 20),
                  (unsigned long long)(tot >> 20), root->fsd->type);
    }
    const char *user = ShGetVar("USER"), *host = ShGetVar("HOSTNAME");
    int n = 0;
    RtlFormat(line[n++], 96, "\x1b[1;32m%s@%s\x1b[0m", user ? user : "admin", host ? host : "static");
    RtlFormat(line[n++], 96, "-----------------");
    RtlFormat(line[n++], 96, "\x1b[1;32mOS\x1b[0m: FlacOS %s x86_64", STATIC_VERSION_STR);
    RtlFormat(line[n++], 96, "\x1b[1;32mKernel\x1b[0m: static (C + Rust)");
    RtlFormat(line[n++], 96, "\x1b[1;32mUptime\x1b[0m: %s", up);
    RtlFormat(line[n++], 96, "\x1b[1;32mShell\x1b[0m: zsh (static-zsh)");
    RtlFormat(line[n++], 96, "\x1b[1;32mDisplay\x1b[0m: %s", res);
    RtlFormat(line[n++], 96, "\x1b[1;32mCPU\x1b[0m: %.30s", brand);
    RtlFormat(line[n++], 96, "\x1b[1;32mMemory\x1b[0m: %s", mem);
    RtlFormat(line[n++], 96, "\x1b[1;32mDisk\x1b[0m: %s", disk);
    Out("\n");
    for (int i = 0; i < n; i++) {
        if (i < (int)ARRAY_SIZE(logo)) Out("\x1b[36m%s\x1b[0m", logo[i]); else Out("%30s", "");
        Out("%s\n", line[i]);
    }
    Out("\n");
    return 0;
}

/* ==== power and diagnostics ================================================================================================ */

static int CmdReboot(int argc, char **argv) { (void)argc; (void)argv; KePrint("Restarting system.\n"); HalReboot(); }

static int CmdPoweroff(int argc, char **argv)
{
    (void)argc; (void)argv;
    KePrint("Powering off.\n");
    HalShutdown();
}

static int CmdPanic(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "pf")) { *(volatile int *)0 = 1; }
    if (argc > 1 && !strcmp(argv[1], "ud")) { __asm__ volatile("ud2"); }
    KeBugCheck(BC_MANUALLY_INITIATED, "panic requested from the shell", 0);
}

/* ==== the table =================================================================================================================== */

const BUILTIN ShBuiltins[] = {
    { "ls",        "[-alhA1] [path...]",  "list directory contents",            CmdLs },
    { "cd",        "[dir|-]",             "change the working directory",       CmdCd },
    { "pwd",       "",                    "print the working directory",        CmdPwd },
    { "cat",       "[-n] [file...]",      "print files",                        CmdCat },
    { "echo",      "[-ne] [text...]",     "print text",                         CmdEcho },
    { "mkdir",     "[-p] dir...",         "create directories",                 CmdMkdir },
    { "rmdir",     "dir...",              "remove empty directories",           CmdRmdir },
    { "rm",        "[-rf] path...",       "remove files or directories",        CmdRm },
    { "cp",        "[-r] src... dst",     "copy files",                         CmdCp },
    { "mv",        "src... dst",          "move or rename files",               CmdMv },
    { "touch",     "file...",             "create empty files",                 CmdTouch },
    { "stat",      "path...",             "show file status",                   CmdStat },
    { "tree",      "[dir]",               "show a directory tree",              CmdTree },
    { "find",      "[dir] [-name p] [-type f|d]", "search for files",           CmdFind },
    { "grep",      "[-ivnc] pat [file...]", "print matching lines",             CmdGrep },
    { "wc",        "[-lwc] [file...]",    "count lines, words, bytes",          CmdWc },
    { "head",      "[-n N] [file...]",    "first lines",                        CmdHead },
    { "tail",      "[-n N] [file...]",    "last lines",                         CmdTail },
    { "sort",      "[-rnu] [file...]",    "sort lines",                         CmdSort },
    { "uniq",      "[-c] [file]",         "collapse adjacent duplicates",       CmdUniq },
    { "tee",       "[-a] file...",        "copy stdin to files and stdout",     CmdTee },
    { "seq",       "[first] last",        "print a sequence of numbers",        CmdSeq },
    { "hexdump",   "[-n N] [file]",       "hex dump",                           CmdHexdump },
    { "xxd",       "[-l N] [file]",       "hex dump",                           CmdHexdump },
    { "cmp",       "a b",                 "compare two files",                  CmdCmp },
    { "clear",     "",                    "clear the screen",                   CmdClear },
    { "ps",        "",                    "list user processes",                CmdPs },
    { "open",      "program [args]",      "start a program in the background",  CmdOpen },
    { "uname",     "[-asnrvmo]",          "system information",                CmdUname },
    { "whoami",    "",                    "print the user name",                CmdWhoami },
    { "id",        "",                    "print user identity",                CmdId },
    { "hostname",  "",                    "print the host name",                CmdHostname },
    { "date",      "[+FORMAT]",           "print the date and time",            CmdDate },
    { "uptime",    "",                    "time since boot",                    CmdUptime },
    { "free",      "[-hmkb]",             "memory usage",                       CmdFree },
    { "df",        "[-h]",                "file system usage",                  CmdDf },
    { "mount",     "",                    "list mounted volumes",               CmdMount },
    { "lsblk",     "",                    "list block devices",                 CmdLsblk },
    { "lspci",     "",                    "list PCI devices and input/video drivers", CmdLspci },
    { "hz",        "",                    "measure display refresh capability and timer resolution", CmdHz },
    { "resolution", "[WxH]",              "show or change the screen resolution", CmdResolution },
    { "ifconfig",  "",                    "network interface status",           CmdIfconfig },
    { "ping",      "host",                "send ICMP echo requests",            CmdPing },
    { "nslookup",  "name",                "resolve a host name",                CmdNslookup },
    { "lsobj",     "[\\path]",            "browse the kernel object namespace", CmdLsobj },
    { "dmesg",     "",                    "kernel message log",                 CmdDmesg },
    { "fastfetch", "",                    "system summary",                     CmdFastfetch },
    { "neofetch",  "",                    "system summary",                     CmdFastfetch },
    { "env",       "",                    "print the environment",              CmdEnv },
    { "printenv",  "",                    "print the environment",              CmdEnv },
    { "export",    "[NAME=value...]",     "export variables",                   CmdExport },
    { "unset",     "NAME...",             "remove variables",                   CmdUnset },
    { "alias",     "[name=value...]",     "define or list aliases",             CmdAlias },
    { "unalias",   "name...",             "remove aliases",                     CmdUnalias },
    { "history",   "[N]",                 "command history",                    CmdHistory },
    { "which",     "name...",             "locate a command",                   CmdWhich },
    { "type",      "name...",             "describe a command",                 CmdWhich },
    { "source",    "file",                "run commands from a file",           CmdSource },
    { ".",         "file",                "run commands from a file",           CmdSource },
    { "sleep",     "seconds",             "delay",                              CmdSleep },
    { "users",     "",                    "list the accounts",                  CmdUsers },
    { "useradd",   "name [password]",     "create an account with a home directory", CmdUseradd },
    { "userdel",   "[-r] name",           "delete an account (-r: its empty home)", CmdUserdel },
    { "passwd",    "[-d] [name] [password]", "set or remove a password",        CmdPasswd },
    { "su",        "name [password]",     "sign in as another user",            CmdSu },
    { "beep",      "[hz] [ms]",           "play a tone",                        CmdBeep },
    { "play",      "file.wav",            "play a PCM WAV file",                CmdPlay },
    { "volume",    "[0-100]",             "show or set the output volume",      CmdVolume },
    { "true",      "",                    "do nothing, successfully",           CmdTrue },
    { "false",     "",                    "do nothing, unsuccessfully",         CmdFalse },
    { "zsh",       "[--version]",         "the shell",                          CmdZsh },
    { "help",      "",                    "this list",                          CmdHelp },
    { "exit",      "",                    "log out",                            CmdExit },
    { "logout",    "",                    "log out",                            CmdExit },
    { "reboot",    "",                    "restart the machine",                CmdReboot },
    { "poweroff",  "",                    "power off",                          CmdPoweroff },
    { "shutdown",  "",                    "power off",                          CmdPoweroff },
    { "halt",      "",                    "power off",                          CmdPoweroff },
    { "panic",     "[pf|ud]",             "deliberately crash the kernel",      CmdPanic },
};

const size_t ShBuiltinCount = ARRAY_SIZE(ShBuiltins);
