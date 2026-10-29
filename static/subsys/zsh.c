/*
 * zsh: the interpreter behind the console - a zsh-flavoured subset.
 *
 *   prompt escapes (%n %m %~ %# %F{..} %B), $VAR ${VAR} $?, ~ expansion,
 *   '..' ".." \ quoting, * ? [] globbing ("no matches found" like zsh),
 *   | pipes, > >> < redirection, ; && || lists, aliases, ~/.zshrc,
 *   persistent history (~/.zsh_history), Tab completion, !!
 *
 * Not implemented: functions, if/for/while, job control, regex.
 *
 * Startup files: /etc/zshrc (system), ~/.zshrc (user).
 */
#include "shell.h"
#include "users.h"
#include "con.h"
#include "ke.h"
#include "mm.h"
#include "rtl.h"
#include "proc.h"

#define LINE_MAX_CHARS 256

/* ---- buffers, stdio -------------------------------------------------------------- */

typedef struct BUF { char *p; size_t len, cap; } BUF;

static void BufAppend(BUF *b, const char *s, size_t n)
{
    if (b->len + n > (4u << 20)) return;
    if (b->len + n > b->cap) {
        size_t ncap = b->cap ? b->cap * 2 : 1024;
        while (ncap < b->len + n) ncap *= 2;
        char *nb = ExAllocatePool(ncap);
        if (!nb) return;
        if (b->p) { memcpy(nb, b->p, b->len); ExFreePool(b->p); }
        b->p = nb;
        b->cap = ncap;
    }
    memcpy(b->p + b->len, s, n);
    b->len += n;
}

static void BufFree(BUF *b)
{
    if (b->p) ExFreePool(b->p);
    b->p = 0;
    b->len = b->cap = 0;
}

static BUF *Sink;               /* NULL = the console */
SH_INPUT ShIn;

void OutRaw(const char *s, size_t n)
{
    if (Sink) BufAppend(Sink, s, n); else KeDebugWrite(s, n);
}

bool OutIsTty(void) { return Sink == 0; }

void Out(const char *fmt, ...)
{
    char tmp[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = RtlVFormat(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n >= (int)sizeof(tmp)) n = sizeof(tmp) - 1;
    OutRaw(tmp, (size_t)n);
}

static BUF *TermSink;           /* set while a desktop terminal captures a command */

void ShMsg(const char *fmt, ...)
{
    char tmp[512];
    va_list ap;
    va_start(ap, fmt);
    int n = RtlVFormat(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n >= (int)sizeof(tmp)) n = sizeof(tmp) - 1;
    if (TermSink) BufAppend(TermSink, tmp, (size_t)n);
    else KeDebugWrite(tmp, (size_t)n);
}

void ShStdoutWrite(const char *s, size_t n)
{
    if (Sink) BufAppend(Sink, s, n);
    else if (TermSink) BufAppend(TermSink, s, n);
    else KeDebugWrite(s, n);
}

const char *StrError(STATUS st)
{
    switch (st) {
    case ST_NOT_FOUND:   return "No such file or directory";
    case ST_EXISTS:      return "File exists";
    case ST_NOT_DIR:     return "Not a directory";
    case ST_IS_DIR:      return "Is a directory";
    case ST_NOT_EMPTY:   return "Directory not empty";
    case ST_NO_SPACE:    return "No space left on device";
    case ST_IO_ERROR:    return "Input/output error";
    case ST_INVALID:     return "Invalid argument";
    case ST_UNSUPPORTED: return "Operation not supported";
    case ST_NO_MEMORY:   return "Cannot allocate memory";
    case ST_NO_MEDIA:    return "No such device";
    case ST_BAD_FS:      return "Structure needs cleaning";
    default:             return StatusName(st);
    }
}

void ShErr(const char *cmd, const char *what, STATUS st)
{
    if (what) ShMsg("%s: %s: %s\n", cmd, what, StrError(st));
    else      ShMsg("%s: %s\n", cmd, StrError(st));
}

/* ---- variables and aliases ------------------------------------------------------------ */

#define MAX_VARS 48
#define MAX_ALIASES 32

typedef struct VAR { bool used, exported; char name[24]; char value[128]; } VAR;
typedef struct ALIAS { bool used; char name[24]; char value[128]; } ALIAS;

static VAR Vars[MAX_VARS];
static ALIAS Aliases[MAX_ALIASES];
static int LastStatus;
static bool ExitRequested;

const char *ShGetVar(const char *name)
{
    for (int i = 0; i < MAX_VARS; i++)
        if (Vars[i].used && !strcmp(Vars[i].name, name)) return Vars[i].value;
    return 0;
}

void ShSetVar(const char *name, const char *value, bool exported)
{
    VAR *slot = 0;
    for (int i = 0; i < MAX_VARS; i++) {
        if (Vars[i].used && !strcmp(Vars[i].name, name)) { slot = &Vars[i]; break; }
        if (!Vars[i].used && !slot) slot = &Vars[i];
    }
    if (!slot) return;
    if (!slot->used) { slot->exported = exported; strlcpy(slot->name, name, sizeof(slot->name)); }
    else if (exported) slot->exported = true;
    slot->used = true;
    strlcpy(slot->value, value, sizeof(slot->value));
}

void ShUnsetVar(const char *name)
{
    for (int i = 0; i < MAX_VARS; i++)
        if (Vars[i].used && !strcmp(Vars[i].name, name)) Vars[i].used = false;
}

void ShForEachVar(void (*cb)(const char *, const char *, bool, void *), void *ctx)
{
    for (int i = 0; i < MAX_VARS; i++)
        if (Vars[i].used) cb(Vars[i].name, Vars[i].value, Vars[i].exported, ctx);
}

const char *ShGetAlias(const char *name)
{
    for (int i = 0; i < MAX_ALIASES; i++)
        if (Aliases[i].used && !strcmp(Aliases[i].name, name)) return Aliases[i].value;
    return 0;
}

void ShSetAlias(const char *name, const char *value)
{
    ALIAS *slot = 0;
    for (int i = 0; i < MAX_ALIASES; i++) {
        if (Aliases[i].used && !strcmp(Aliases[i].name, name)) { slot = &Aliases[i]; break; }
        if (!Aliases[i].used && !slot) slot = &Aliases[i];
    }
    if (!slot) return;
    slot->used = true;
    strlcpy(slot->name, name, sizeof(slot->name));
    strlcpy(slot->value, value, sizeof(slot->value));
}

void ShUnsetAlias(const char *name)
{
    for (int i = 0; i < MAX_ALIASES; i++)
        if (Aliases[i].used && !strcmp(Aliases[i].name, name)) Aliases[i].used = false;
}

void ShForEachAlias(void (*cb)(const char *, const char *, void *), void *ctx)
{
    for (int i = 0; i < MAX_ALIASES; i++)
        if (Aliases[i].used) cb(Aliases[i].name, Aliases[i].value, ctx);
}

void ShRequestExit(void) { ExitRequested = true; }

/* ---- working directory -------------------------------------------------------------------- */

static char Cwd[VFS_PATH_MAX] = "/";

const char *ShCwd(void) { return Cwd; }

STATUS ShResolve(const char *arg, char *out)
{
    char tmp[VFS_PATH_MAX * 2];
    const char *home = ShGetVar("HOME");
    if (arg[0] == '~' && (arg[1] == 0 || arg[1] == '/') && home) {
        strlcpy(tmp, home, sizeof(tmp));
        strlcat(tmp, arg + 1, sizeof(tmp));
        arg = tmp;
    }
    return VfsFullPath(Cwd, arg, out, VFS_PATH_MAX);
}

STATUS ShChdir(const char *abs)
{
    FILE_INFO fi;
    STATUS st = VfsStat(abs, &fi);
    if (!ST_SUCCESS(st)) return st;
    if (!(fi.attr & FA_DIRECTORY)) return ST_NOT_DIR;
    ShSetVar("OLDPWD", Cwd, true);
    strlcpy(Cwd, abs, sizeof(Cwd));
    ShSetVar("PWD", Cwd, true);
    return ST_OK;
}

/* ---- lexer --------------------------------------------------------------------------------------- */

typedef struct WORD { const char *s; bool glob; } WORD;
enum { T_WORD, T_PIPE, T_AND, T_OR, T_SEMI, T_OUT, T_APP, T_IN };
typedef struct TOK { int type; WORD w; } TOK;

#define MAX_TOKS 96
typedef struct LEX { TOK t[MAX_TOKS]; int n; char pool[2560]; size_t used; } LEX;

typedef struct WB { char *dst; size_t n, cap; } WB;

static bool WPut(WB *w, char c)
{
    if (w->n + 1 >= w->cap) return false;
    w->dst[w->n++] = c;
    return true;
}

static bool WPuts(WB *w, const char *s)
{
    while (*s) if (!WPut(w, *s++)) return false;
    return true;
}

static bool IsOpChar(char c) { return c == '|' || c == '&' || c == ';' || c == '>' || c == '<'; }
static bool IdentStart(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
static bool IdentChar(char c) { return IdentStart(c) || RtlIsDigit(c); }

/* Expands a $-reference at *pp (which points at '$'). */
static bool ExpandVar(const char **pp, WB *w)
{
    const char *p = *pp + 1;
    char name[24];
    size_t n = 0;

    if (*p == '?') {
        char tmp[16];
        RtlFormat(tmp, sizeof(tmp), "%d", LastStatus);
        *pp = p + 1;
        return WPuts(w, tmp);
    }
    if (*p == '{') {
        p++;
        while (*p && *p != '}' && n + 1 < sizeof(name)) name[n++] = *p++;
        if (*p == '}') p++;
    } else if (IdentStart(*p)) {
        while (IdentChar(*p) && n + 1 < sizeof(name)) name[n++] = *p++;
    } else {
        *pp = p;
        return WPut(w, '$');
    }
    name[n] = 0;
    *pp = p;
    const char *v = ShGetVar(name);
    return v ? WPuts(w, v) : true;
}

static bool Lex(const char *line, LEX *lx)
{
    lx->n = 0;
    lx->used = 0;
    const char *p = line;

    while (*p) {
        while (RtlIsSpace(*p)) p++;
        if (!*p || *p == '#') break;
        if (lx->n >= MAX_TOKS - 1) return false;
        TOK *t = &lx->t[lx->n];

        if (IsOpChar(*p)) {
            switch (*p) {
            case '|': if (p[1] == '|') { t->type = T_OR; p += 2; } else { t->type = T_PIPE; p++; } break;
            case '&': if (p[1] == '&') { t->type = T_AND; p += 2; } else { t->type = T_SEMI; p++; } break;
            case ';': t->type = T_SEMI; p++; break;
            case '>': if (p[1] == '>') { t->type = T_APP; p += 2; } else { t->type = T_OUT; p++; } break;
            default:  t->type = T_IN; p++; break;
            }
            lx->n++;
            continue;
        }

        WB w = { lx->pool + lx->used, 0, sizeof(lx->pool) - lx->used };
        bool glob = false;
        const char *wstart = p;
        const char *home = ShGetVar("HOME");

        while (*p && !RtlIsSpace(*p) && !IsOpChar(*p)) {
            char c = *p;
            if (c == '\\') {
                p++;
                if (*p && !WPut(&w, *p++)) return false;
            } else if (c == '\'') {
                p++;
                while (*p && *p != '\'') if (!WPut(&w, *p++)) return false;
                if (*p) p++;
            } else if (c == '"') {
                p++;
                while (*p && *p != '"') {
                    if (*p == '\\' && (p[1] == '"' || p[1] == '\\' || p[1] == '$')) {
                        p++;
                        if (!WPut(&w, *p++)) return false;
                    } else if (*p == '$') {
                        if (!ExpandVar(&p, &w)) return false;
                    } else if (!WPut(&w, *p++)) return false;
                }
                if (*p) p++;
            } else if (c == '$') {
                if (!ExpandVar(&p, &w)) return false;
            } else if (c == '~' && p == wstart && home && (p[1] == 0 || p[1] == '/' || RtlIsSpace(p[1]) || IsOpChar(p[1]))) {
                if (!WPuts(&w, home)) return false;
                p++;
            } else {
                if (c == '*' || c == '?' || c == '[') glob = true;
                if (!WPut(&w, c)) return false;
                p++;
            }
        }
        if (!WPut(&w, 0)) return false;
        t->type = T_WORD;
        t->w.s = lx->pool + lx->used;
        t->w.glob = glob;
        lx->used += w.n;
        lx->n++;
    }
    return true;
}

/* ---- globbing ----------------------------------------------------------------------------------------- */

static bool ExpandGlob(const char *pat, char **argv, int *argc, int max, char *pool, size_t *pu, size_t pcap)
{
    const char *slash = strrchr(pat, '/');
    char dirpart[VFS_PATH_MAX];
    const char *namepat = pat;
    dirpart[0] = 0;
    if (slash) {
        size_t n = (size_t)(slash - pat) + 1;
        if (n >= sizeof(dirpart)) n = sizeof(dirpart) - 1;
        memcpy(dirpart, pat, n);
        dirpart[n] = 0;
        namepat = slash + 1;
    }
    for (const char *c = dirpart; *c; c++)
        if (*c == '*' || *c == '?' || *c == '[') {                 /* wildcard in a directory part: leave literal */
            argv[(*argc)++] = (char *)pat;
            return true;
        }

    char abs[VFS_PATH_MAX];
    DIR_LIST l = { 0, 0, 0 };
    if (!ST_SUCCESS(ShResolve(dirpart[0] ? dirpart : ".", abs)) || !ST_SUCCESS(DirRead(abs, &l))) goto nomatch;
    DirSort(&l);

    int found = 0;
    for (int i = 0; i < l.n && *argc < max; i++) {
        const char *name = l.e[i].name;
        if (!strcmp(name, ".") || !strcmp(name, "..")) continue;
        if (name[0] == '.' && namepat[0] != '.') continue;
        if (!GlobMatch(namepat, name)) continue;
        size_t need = strlen(dirpart) + strlen(name) + 1;
        if (*pu + need > pcap) break;
        char *dst = pool + *pu;
        strlcpy(dst, dirpart, pcap - *pu);
        strlcat(dst, name, pcap - *pu);
        *pu += need;
        argv[(*argc)++] = dst;
        found++;
    }
    DirFree(&l);
    if (found) return true;
nomatch:
    DirFree(&l);
    ShMsg("zsh: no matches found: %s\n", pat);
    return false;
}

/* ---- execution --------------------------------------------------------------------------------------------- */

#define MAX_STAGE_WORDS 40
#define MAX_ARGV 64
#define MAX_STAGES 6

typedef struct STAGE {
    WORD        w[MAX_STAGE_WORDS];
    int         nw;
    const char *in_file, *out_file;
    bool        append;
} STAGE;

static bool IsAssignment(const char *s)
{
    if (!IdentStart(*s)) return false;
    while (IdentChar(*s)) s++;
    return *s == '=';
}

/* Finds an executable file for 'name': an explicit path, or /bin, /usr/bin. */
bool ShResolveProgram(const char *name, char *abs)
{
    FILE_INFO fi;
    if (strchr(name, '/')) {
        return ST_SUCCESS(ShResolve(name, abs)) && ST_SUCCESS(VfsStat(abs, &fi)) && !(fi.attr & FA_DIRECTORY);
    }
    static const char *const dirs[] = { "/bin/", "/usr/bin/" };
    for (int i = 0; i < 2; i++) {
        RtlFormat(abs, VFS_PATH_MAX, "%s%s", dirs[i], name);
        if (ST_SUCCESS(VfsStat(abs, &fi)) && !(fi.attr & FA_DIRECTORY)) return true;
    }
    return false;
}

int ShRunProgram(const char *abs, const char *args, bool wait)
{
    STATUS err = ST_OK;
    int pid = ProcSpawn(abs, args, 0, &err);
    if (pid < 0) {
        ShMsg("zsh: cannot execute %s: %s\n", abs, err == ST_INVALID ? "Exec format error" : StrError(err));
        return 126;
    }
    if (!wait) return 0;
    PROCESS *p = ProcFind(pid);
    if (!p) return 0;
    KeWaitEvent(&p->exit_event, 0);
    int code = p->exit_code;
    ProcReap(p);
    return code;
}

static int RunStage(STAGE *s)
{
    if (s->nw == 0) return 0;

    LEX alx;
    WORD merged[MAX_STAGE_WORDS + 16];
    const WORD *words = s->w;
    int nw = s->nw;

    const char *alias = ShGetAlias(words[0].s);
    if (alias && Lex(alias, &alx)) {
        int m = 0;
        for (int k = 0; k < alx.n && m < 16; k++)
            if (alx.t[k].type == T_WORD) merged[m++] = alx.t[k].w;
        for (int k = 1; k < s->nw && m < MAX_STAGE_WORDS + 16; k++) merged[m++] = s->w[k];
        words = merged;
        nw = m;
        if (nw == 0) return 0;
    }

    bool all_assign = true;
    for (int i = 0; i < nw; i++) if (!IsAssignment(words[i].s)) all_assign = false;
    if (all_assign) {
        for (int i = 0; i < nw; i++) {
            char name[24];
            const char *eq = strchr(words[i].s, '=');
            size_t n = (size_t)(eq - words[i].s);
            if (n >= sizeof(name)) n = sizeof(name) - 1;
            memcpy(name, words[i].s, n);
            name[n] = 0;
            ShSetVar(name, eq + 1, false);
        }
        return 0;
    }

    char *argv[MAX_ARGV + 1];
    int argc = 0;
    char gpool[2048];
    size_t gu = 0;
    for (int i = 0; i < nw && argc < MAX_ARGV; i++) {
        if (words[i].glob) {
            if (!ExpandGlob(words[i].s, argv, &argc, MAX_ARGV, gpool, &gu, sizeof(gpool))) return 1;
        } else {
            argv[argc++] = (char *)words[i].s;
        }
    }
    argv[argc] = 0;

    for (size_t i = 0; i < ShBuiltinCount; i++)
        if (!strcmp(ShBuiltins[i].name, argv[0])) return ShBuiltins[i].fn(argc, argv);

    char prog[VFS_PATH_MAX];
    if (ShResolveProgram(argv[0], prog)) {
        char args[128];
        args[0] = 0;
        for (int i = 1; i < argc; i++) {
            if (i > 1) strlcat(args, " ", sizeof(args));
            strlcat(args, argv[i], sizeof(args));
        }
        return ShRunProgram(prog, args, true);
    }
    if (strchr(argv[0], '/')) {
        ShMsg("zsh: no such file or directory: %s\n", argv[0]);
        return 127;
    }
    ShMsg("zsh: command not found: %s\n", argv[0]);
    return 127;
}

static bool LoadFile(const char *abs, BUF *out)
{
    static char chunk[4096];
    uint64_t off = 0;
    for (;;) {
        size_t got = 0;
        STATUS st = VfsRead(abs, off, chunk, sizeof(chunk), &got);
        if (!ST_SUCCESS(st)) return false;
        if (!got) return true;
        BufAppend(out, chunk, got);
        off += got;
        if (off > (1u << 20)) return true;
    }
}

static void StoreFile(const char *name, const char *abs, const BUF *data, bool append)
{
    FILE_INFO fi;
    uint64_t off = 0;
    STATUS st;
    if (ST_SUCCESS(VfsStat(abs, &fi))) {
        if (fi.attr & FA_DIRECTORY) { ShErr("zsh", name, ST_IS_DIR); return; }
        if (append) off = fi.size;
        else {
            st = VfsTruncate(abs, 0);
            if (!ST_SUCCESS(st) && st != ST_UNSUPPORTED) { ShErr("zsh", name, st); return; }
        }
    } else {
        st = VfsCreate(abs, false);
        if (!ST_SUCCESS(st)) { ShErr("zsh", name, st); return; }
    }
    if (data->len) {
        size_t put = 0;
        st = VfsWrite(abs, off, data->p, data->len, &put);
        if (!ST_SUCCESS(st)) ShErr("zsh", name, st);
    }
}

typedef struct PIPELINE { STAGE st[MAX_STAGES]; int ns; } PIPELINE;

static int RunPipeline(PIPELINE *pl)
{
    BUF *outer_sink = Sink;
    SH_INPUT outer_in = ShIn;
    BUF carry = { 0, 0, 0 };
    bool have_in = false;
    int status = 0;

    for (int k = 0; k < pl->ns; k++) {
        STAGE *s = &pl->st[k];
        BUF out = { 0, 0, 0 }, infile = { 0, 0, 0 };
        char abs[VFS_PATH_MAX];

        ShIn.present = have_in;
        ShIn.buf = carry.p;
        ShIn.len = carry.len;
        bool ok = true;

        if (s->in_file) {
            if (!ST_SUCCESS(ShResolve(s->in_file, abs)) || !LoadFile(abs, &infile)) {
                ShErr("zsh", s->in_file, ST_NOT_FOUND);
                ok = false;
            } else {
                ShIn.present = true;
                ShIn.buf = infile.p;
                ShIn.len = infile.len;
            }
        }

        bool capture = s->out_file || k < pl->ns - 1;
        Sink = capture ? &out : outer_sink;
        status = ok ? RunStage(s) : 1;
        Sink = outer_sink;

        if (ok && s->out_file) {
            if (ST_SUCCESS(ShResolve(s->out_file, abs))) StoreFile(s->out_file, abs, &out, s->append);
            BufFree(&out);
        }
        BufFree(&carry);
        BufFree(&infile);
        have_in = false;
        if (capture && !s->out_file) { carry = out; have_in = true; }
    }
    BufFree(&carry);
    ShIn = outer_in;
    Sink = outer_sink;
    return status;
}

static int RunLex(LEX *lx)
{
    int i = 0, status = LastStatus, pending = T_SEMI;

    while (i < lx->n && !ExitRequested) {
        PIPELINE pl;
        memset(&pl, 0, sizeof(pl));
        pl.ns = 1;
        STAGE *cur = &pl.st[0];
        int endop = T_SEMI;
        bool bad = false;

        for (; i < lx->n; i++) {
            TOK *t = &lx->t[i];
            if (t->type == T_WORD) {
                if (cur->nw < MAX_STAGE_WORDS) cur->w[cur->nw++] = t->w;
            } else if (t->type == T_OUT || t->type == T_APP || t->type == T_IN) {
                if (i + 1 >= lx->n || lx->t[i + 1].type != T_WORD) { bad = true; break; }
                const char *target = lx->t[++i].w.s;
                if (t->type == T_IN) cur->in_file = target;
                else { cur->out_file = target; cur->append = t->type == T_APP; }
            } else if (t->type == T_PIPE) {
                if (pl.ns >= MAX_STAGES || (cur->nw == 0 && !cur->in_file && !cur->out_file)) { bad = true; break; }
                cur = &pl.st[pl.ns++];
            } else {
                endop = t->type;
                i++;
                break;
            }
        }
        if (bad) {
            ShMsg("zsh: parse error\n");
            return LastStatus = 1;
        }

        bool empty = pl.ns == 1 && cur->nw == 0 && !cur->in_file && !cur->out_file;
        bool run = !(pending == T_AND && status != 0) && !(pending == T_OR && status == 0);
        if (run && !empty) {
            status = RunPipeline(&pl);
            LastStatus = status;
        }
        pending = endop;
    }
    return status;
}

int ShRunLine(const char *line)
{
    LEX lx;
    if (!Lex(line, &lx)) {
        ShMsg("zsh: command line too long\n");
        return LastStatus = 1;
    }
    return RunLex(&lx);
}

int ShSource(const char *abs)
{
    BUF f = { 0, 0, 0 };
    if (!LoadFile(abs, &f)) { BufFree(&f); return 1; }
    BufAppend(&f, "\n", 1);

    int status = 0;
    size_t start = 0;
    for (size_t i = 0; i < f.len && !ExitRequested; i++) {
        if (f.p[i] != '\n') continue;
        char line[LINE_MAX_CHARS];
        size_t n = i - start;
        if (n >= sizeof(line)) n = sizeof(line) - 1;
        memcpy(line, f.p + start, n);
        if (n && line[n - 1] == '\r') n--;
        line[n] = 0;
        start = i + 1;
        status = ShRunLine(line);
    }
    BufFree(&f);
    return status;
}

/* ---- prompt ---------------------------------------------------------------------------------------------------- */

static int ColorCode(const char *name, size_t n)
{
    static const char *const names[] = { "black", "red", "green", "yellow", "blue", "magenta", "cyan", "white" };
    for (int i = 0; i < 8; i++)
        if (strlen(names[i]) == n && !strncmp(names[i], name, n)) return 30 + i;
    int v = 0;
    for (size_t i = 0; i < n; i++) if (RtlIsDigit(name[i])) v = v * 10 + (name[i] - '0');
    return v < 8 ? 30 + v : 90 + (v - 8) % 8;
}

static void ExpandPrompt(const char *fmt, char *out, size_t cap)
{
    WB w = { out, 0, cap };
    const char *user = ShGetVar("USER"), *host = ShGetVar("HOSTNAME");
    if (!user) user = "user";
    if (!host) host = "static";

    for (const char *p = fmt; *p; p++) {
        if (*p != '%') { WPut(&w, *p); continue; }
        p++;
        char tmp[VFS_PATH_MAX];
        switch (*p) {
        case 'n': WPuts(&w, user); break;
        case 'm': WPuts(&w, host); break;
        case '/': WPuts(&w, Cwd); break;
        case '~': {
            const char *home = ShGetVar("HOME");
            size_t hl = home ? strlen(home) : 0;
            if (hl > 1 && !strncmp(Cwd, home, hl) && (Cwd[hl] == 0 || Cwd[hl] == '/')) {
                WPut(&w, '~');
                WPuts(&w, Cwd + hl);
            } else {
                WPuts(&w, Cwd);
            }
            break;
        }
        case '#': WPut(&w, !strcmp(user, "root") ? '#' : '%'); break;
        case '?': RtlFormat(tmp, sizeof(tmp), "%d", LastStatus); WPuts(&w, tmp); break;
        case 'B': WPuts(&w, "\x1b[1m"); break;
        case 'b': WPuts(&w, "\x1b[22m"); break;
        case 'f': WPuts(&w, "\x1b[39m"); break;
        case 'F':
            if (p[1] == '{') {
                const char *e = strchr(p + 2, '}');
                if (e) {
                    RtlFormat(tmp, sizeof(tmp), "\x1b[%dm", ColorCode(p + 2, (size_t)(e - p - 2)));
                    WPuts(&w, tmp);
                    p = e;
                }
            }
            break;
        case '%': WPut(&w, '%'); break;
        case 0:   p--; break;
        default:  WPut(&w, '%'); WPut(&w, *p); break;
        }
    }
    out[w.n < cap ? w.n : cap - 1] = 0;
}

/* ---- completion ------------------------------------------------------------------------------------------------ */

static char CandPool[8192];
static size_t CandUsed;
static const char *Cand[128];
static int NCand;

static size_t Escape(const char *s, char *out, size_t cap)
{
    size_t n = 0;
    for (; *s && n + 2 < cap; s++) {
        if (strchr(" \t'\"\\$&;|<>*?[]#()!", *s)) out[n++] = '\\';
        out[n++] = *s;
    }
    out[n] = 0;
    return n;
}

static void AddCand(const char *raw, bool slash)
{
    char esc[VFS_PATH_MAX];
    size_t n = raw[0] == '$' ? strlcpy(esc, raw, sizeof(esc)) : Escape(raw, esc, sizeof(esc));   /* $VAR stays literal */
    if (slash && n + 1 < sizeof(esc)) { esc[n++] = '/'; esc[n] = 0; }
    for (int i = 0; i < NCand; i++) if (!strcmp(Cand[i], esc)) return;
    if (NCand >= 128 || CandUsed + n + 1 > sizeof(CandPool)) return;
    memcpy(CandPool + CandUsed, esc, n + 1);
    Cand[NCand++] = CandPool + CandUsed;
    CandUsed += n + 1;
}

static void VarCandCb(const char *name, const char *value, bool exp, void *ctx)
{
    (void)value; (void)exp;
    const char *prefix = ctx;
    if (!strncmp(name, prefix, strlen(prefix))) {
        char full[40];
        RtlFormat(full, sizeof(full), "$%s", name);
        AddCand(full, false);
    }
}

static void AliasCandCb(const char *name, const char *value, void *ctx)
{
    (void)value;
    const char *prefix = ctx;
    if (!strncmp(name, prefix, strlen(prefix))) AddCand(name, false);
}

static int ZshComplete(const char *line, size_t pos, char *out, size_t cap, size_t *ws_out)
{
    size_t ws = 0;
    bool in_s = false, in_d = false;
    for (size_t i = 0; i < pos; i++) {
        char c = line[i];
        if (c == '\\' && !in_s && i + 1 < pos) { i++; continue; }
        if (in_s) { if (c == '\'') in_s = false; continue; }
        if (in_d) { if (c == '"') in_d = false; continue; }
        if (c == '\'') in_s = true;
        else if (c == '"') in_d = true;
        else if (c == ' ' || c == '\t' || IsOpChar(c)) ws = i + 1;
    }
    if (in_s || in_d) return 0;

    size_t j = ws;
    while (j > 0 && line[j - 1] == ' ') j--;
    bool cmdpos = j == 0 || strchr("|;&", line[j - 1]);

    char pre[LINE_MAX_CHARS];
    size_t pn = 0;
    for (size_t k = ws; k < pos && pn + 1 < sizeof(pre); k++) {
        if (line[k] == '\\' && k + 1 < pos) k++;
        pre[pn++] = line[k];
    }
    pre[pn] = 0;

    NCand = 0;
    CandUsed = 0;

    if (pre[0] == '$') {
        ShForEachVar(VarCandCb, pre + 1);
    } else if (cmdpos && !strchr(pre, '/')) {
        for (size_t i = 0; i < ShBuiltinCount; i++)
            if (!strncmp(ShBuiltins[i].name, pre, pn)) AddCand(ShBuiltins[i].name, false);
        ShForEachAlias(AliasCandCb, pre);
    } else if (!strcmp(pre, "~")) {
        AddCand("~", true);
    } else {
        char dirpart[VFS_PATH_MAX];
        const char *np = pre;
        const char *slash = strrchr(pre, '/');
        dirpart[0] = 0;
        if (slash) {
            size_t n = (size_t)(slash - pre) + 1;
            memcpy(dirpart, pre, n);
            dirpart[n] = 0;
            np = slash + 1;
        }
        char abs[VFS_PATH_MAX];
        DIR_LIST l = { 0, 0, 0 };
        if (ST_SUCCESS(ShResolve(dirpart[0] ? dirpart : ".", abs)) && ST_SUCCESS(DirRead(abs, &l))) {
            size_t nl = strlen(np);
            for (int i = 0; i < l.n; i++) {
                const char *name = l.e[i].name;
                if (!strcmp(name, ".") || !strcmp(name, "..")) continue;
                if (name[0] == '.' && np[0] != '.') continue;
                if (strncmp(name, np, nl)) continue;
                char full[VFS_PATH_MAX];
                strlcpy(full, dirpart, sizeof(full));
                strlcat(full, name, sizeof(full));
                AddCand(full, l.e[i].fi.attr & FA_DIRECTORY);
            }
        }
        DirFree(&l);
    }

    for (int i = 1; i < NCand; i++) {                    /* insertion sort */
        const char *key = Cand[i];
        int k = i - 1;
        while (k >= 0 && strcmp(Cand[k], key) > 0) { Cand[k + 1] = Cand[k]; k--; }
        Cand[k + 1] = key;
    }

    size_t n = 0;
    for (int i = 0; i < NCand; i++) {
        size_t l = strlen(Cand[i]);
        if (n + l + 2 > cap) break;
        memcpy(out + n, Cand[i], l);
        n += l;
        out[n++] = '\n';
    }
    if (n) n--;
    out[n] = 0;
    *ws_out = ws;
    return NCand;
}

/* ---- session ------------------------------------------------------------------------------------------------------- */

static void InitEnv(void)
{
    memset(Vars, 0, sizeof(Vars));
    const USER *me = UserCurrent();
    ShSetVar("USER", me->name, true);
    ShSetVar("LOGNAME", me->name, true);
    ShSetVar("HOME", me->home, true);
    ShSetVar("SHELL", "zsh", true);
    ShSetVar("PATH", "/bin:/usr/bin", true);
    ShSetVar("TERM", "linux", true);
    ShSetVar("LANG", "en_US.UTF-8", true);
    char hist[96];
    RtlFormat(hist, sizeof(hist), "%s/.zsh_history", me->home);
    ShSetVar("HISTFILE", hist, false);
    ShSetVar("PROMPT", "%B%F{green}%n@%m%f%b %F{cyan}%~%f %# ", false);

    char host[64] = "static";
    BUF f = { 0, 0, 0 };
    if (LoadFile("/etc/hostname", &f) && f.len) {
        size_t n = f.len < sizeof(host) - 1 ? f.len : sizeof(host) - 1;
        memcpy(host, f.p, n);
        host[n] = 0;
        for (size_t i = 0; i < n; i++) if (host[i] == '\n' || host[i] == '\r') { host[i] = 0; break; }
    }
    BufFree(&f);
    ShSetVar("HOSTNAME", host, true);
    memset(Aliases, 0, sizeof(Aliases));
}

static void LoadHistory(void)
{
    const char *hf = ShGetVar("HISTFILE");
    BUF f = { 0, 0, 0 };
    if (!hf || !LoadFile(hf, &f)) { BufFree(&f); return; }
    size_t start = 0;
    for (size_t i = 0; i < f.len; i++) {
        if (f.p[i] != '\n') continue;
        char line[LINE_MAX_CHARS];
        size_t n = i - start;
        if (n >= sizeof(line)) n = sizeof(line) - 1;
        memcpy(line, f.p + start, n);
        line[n] = 0;
        start = i + 1;
        ConHistoryAdd(line);
    }
    BufFree(&f);
}

static void AppendHistory(const char *line)
{
    const char *hf = ShGetVar("HISTFILE");
    if (!hf) return;
    FILE_INFO fi;
    uint64_t off = 0;
    if (ST_SUCCESS(VfsStat(hf, &fi))) off = fi.size;
    else if (!ST_SUCCESS(VfsCreate(hf, false))) return;
    char tmp[LINE_MAX_CHARS + 2];
    size_t n = (size_t)RtlFormat(tmp, sizeof(tmp), "%s\n", line);
    size_t put;
    VfsWrite(hf, off, tmp, n < sizeof(tmp) ? n : sizeof(tmp) - 1, &put);
}

static bool EnvReady;

static void SessionInit(void)
{
    InitEnv();
    const char *home = ShGetVar("HOME");
    FILE_INFO fi;
    strlcpy(Cwd, "/", sizeof(Cwd));
    if (home && ST_SUCCESS(VfsStat(home, &fi))) ShChdir(home);
    ShSetVar("PWD", Cwd, true);

    ShSource("/etc/zshrc");
    char rc[VFS_PATH_MAX];
    if (home) {
        RtlFormat(rc, sizeof(rc), "%s/.zshrc", home);
        ShSource(rc);
    }
    EnvReady = true;
}

static void EnsureInit(void) { if (!EnvReady) SessionInit(); }

int ShExecCapture(const char *line, char *out, size_t cap, size_t *outlen)
{
    EnsureInit();
    BUF b = { 0, 0, 0 };
    BUF *saved_term = TermSink, *saved_sink = Sink;
    TermSink = &b;
    Sink = &b;
    ExitRequested = false;
    int st = ShRunLine(line);
    Sink = saved_sink;
    TermSink = saved_term;
    size_t n = b.len < cap ? b.len : cap;
    if (n) memcpy(out, b.p, n);
    *outlen = n;
    BufFree(&b);
    return st;
}

void ShPromptString(char *out, size_t cap)
{
    EnsureInit();
    const char *ps = ShGetVar("PROMPT");
    ExpandPrompt(ps ? ps : "%# ", out, cap);
}

int ShComplete(const char *line, size_t pos, char *out, size_t cap, size_t *ws)
{
    EnsureInit();
    return ZshComplete(line, pos, out, cap, ws);
}

static void Session(bool first)
{
    SessionInit();
    if (first) LoadHistory();

    BUF motd = { 0, 0, 0 };
    if (LoadFile("/etc/motd", &motd)) { KeDebugWrite(motd.p, motd.len); }
    BufFree(&motd);
    KePrint("\n");

    char line[LINE_MAX_CHARS], prompt[256];
    while (!ExitRequested) {
        const char *ps = ShGetVar("PROMPT");
        ExpandPrompt(ps ? ps : "%# ", prompt, sizeof(prompt));
        int n = ConReadLine(prompt, line, sizeof(line));
        if (n < 0) break;                                   /* Ctrl-D */
        if (n == 0) continue;

        if (line[0] == '!' && line[1] == '!') {             /* history expansion */
            const char *prev = ConHistoryGet(ConHistoryCount() - 2);
            if (!prev) { ShMsg("zsh: event not found: !!\n"); continue; }
            char expanded[LINE_MAX_CHARS];
            RtlFormat(expanded, sizeof(expanded), "%s%s", prev, line + 2);
            KePrint("%s\n", expanded);
            strlcpy(line, expanded, sizeof(line));
            ConHistoryReplaceLast(line);
        }
        ShRunLine(line);
        AppendHistory(line);
    }
}

/* Reads a line without echoing it (passwords). */
bool ShReadSecret(char *out, size_t cap)
{
    size_t len = 0;
    for (;;) {
        int k = ConReadKey();
        if (k == '\n' || k == '\r') break;
        if (k == 4 && !len) { out[0] = 0; return false; }                 /* Ctrl-D */
        if ((k == '\b' || k == 127) && len) len--;
        else if (k >= 32 && k < 127 && len + 1 < cap) out[len++] = (char)k;
    }
    out[len] = 0;
    KePrint("\n");
    return true;
}

static void ConsoleLogin(void)
{
    char name[32], pass[64];
    for (;;) {
        int n = ConReadLine("login: ", name, sizeof(name));
        if (n <= 0) continue;
        const USER *u = UserFind(name);
        pass[0] = 0;
        if (u && UserHasPassword(u)) {
            KePrint("Password: ");
            if (!ShReadSecret(pass, sizeof(pass))) continue;
        } else if (!u) {                                                 /* same delay and prompt as for a real account */
            KePrint("Password: ");
            ShReadSecret(pass, sizeof(pass));
        }
        if (u && UserPasswordOk(u, pass)) { UserLogin(u); return; }
        KePrint("Login incorrect\n\n");
    }
}

NORETURN void ShellMain(void)
{
    ConSetCompleter(ZshComplete);
    bool first = true;
    for (;;) {
        if (!UserSignedIn()) ConsoleLogin();
        ExitRequested = false;
        Session(first);
        first = false;
        KePrint("logout\n\n");
        if (UsersNeedLogin()) UserLogout();                              /* the next person signs in */
    }
}
