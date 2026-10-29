/*
 * Ps: Linux x86-64 compatibility. A program whose ELF header lacks the Vivid OSABI marker (see proc.h) runs
 * with the Linux system call numbers and the System V process start-up layout (argc/argv/envp/auxv on the
 * stack). Only the calls a static C library needs to start and run are implemented; unknown calls return
 * -ENOSYS and are logged once per number so the missing ones are easy to spot.
 *
 * Files are path-based like the rest of the VFS: a descriptor remembers the absolute path and an offset.
 * stdin comes from the shell's pipe/redirect buffer, or from the keyboard in a text-console session.
 */
#include "proc.h"
#include "ke.h"
#include "mm.h"
#include "rtl.h"
#include "shell.h"
#include "con.h"

/* ---- errno ---------------------------------------------------------------------------------- */

enum {
    L_ENOENT = 2, L_EIO = 5, L_EBADF = 9, L_ENOMEM = 12, L_EFAULT = 14, L_EEXIST = 17, L_ENODEV = 19,
    L_ENOTDIR = 20, L_EISDIR = 21, L_EINVAL = 22, L_EMFILE = 24, L_ENOTTY = 25, L_ENOSPC = 28, L_ESPIPE = 29,
    L_ERANGE = 34, L_ENOSYS = 38, L_ENOTEMPTY = 39,
};
#define LERR(e) (-(int64_t)(e))

static int64_t LinuxErrno(STATUS st)
{
    switch (st) {
    case ST_NOT_FOUND:   return LERR(L_ENOENT);
    case ST_EXISTS:      return LERR(L_EEXIST);
    case ST_NOT_DIR:     return LERR(L_ENOTDIR);
    case ST_IS_DIR:      return LERR(L_EISDIR);
    case ST_NOT_EMPTY:   return LERR(L_ENOTEMPTY);
    case ST_NO_SPACE:    return LERR(L_ENOSPC);
    case ST_NO_MEMORY:   return LERR(L_ENOMEM);
    case ST_INVALID:     return LERR(L_EINVAL);
    case ST_NO_MEDIA:    return LERR(L_ENODEV);
    case ST_UNSUPPORTED: return LERR(L_ENOSYS);
    default:             return LERR(L_EIO);
    }
}

/* ---- FPU / TLS state ------------------------------------------------------------------------ */

#define MSR_FS_BASE 0xC0000100

static void WriteMsr(uint32_t msr, uint64_t v)
{
    __asm__ volatile("wrmsr" : : "c"(msr), "a"((uint32_t)v), "d"((uint32_t)(v >> 32)));
}

static uint8_t *FpuArea(PROCESS *p) { return (uint8_t *)(((uintptr_t)p->fpu_raw + 15) & ~(uintptr_t)15); }

static void FpuInit(PROCESS *p)
{
    uint8_t *f = FpuArea(p);
    memset(f, 0, 512);
    f[0] = 0x7F; f[1] = 0x03;                       /* FCW = 0x037F */
    f[24] = 0x80; f[25] = 0x1F;                     /* MXCSR = 0x1F80 */
}

static uint64_t CurrentFsBase;                      /* what the FS_BASE MSR holds right now */

static void SetFsBase(uint64_t v)
{
    if (v == CurrentFsBase) return;
    WriteMsr(MSR_FS_BASE, v);
    CurrentFsBase = v;
}

/* Called by the scheduler with interrupts off, right before the stacks are switched. */
void LinuxContextSwitch(THREAD *prev, THREAD *next)
{
    PROCESS *pp = prev->proc, *np = next->proc;
    if (pp && pp->linux_abi) {
        uint8_t *f = FpuArea(pp);
        __asm__ volatile("fxsave (%0)" : : "r"(f) : "memory");
    }
    if (np && np->linux_abi) {
        uint8_t *f = FpuArea(np);
        __asm__ volatile("fxrstor (%0)" : : "r"(f) : "memory");
        SetFsBase(np->fs_base);
    } else {
        SetFsBase(0);
    }
}

/* ---- per-process state ---------------------------------------------------------------------- */

enum { LF_FREE = 0, LF_STDIN, LF_STDOUT, LF_FILE, LF_DIR, LF_NULL, LF_ZERO, LF_RANDOM };
#define LINUX_MAX_FDS 64

typedef struct LFD {
    uint8_t  kind;
    uint32_t flags;                                 /* open(2) flags */
    uint64_t off;                                   /* file offset, or entries already returned for a directory */
    char     path[VFS_PATH_MAX];
} LFD;

typedef struct LSTATE {
    LFD      fd[LINUX_MAX_FDS];
    char     cwd[VFS_PATH_MAX];
    uint64_t in_off;                                /* position in the shell's stdin buffer (pipe / redirect) */
    char     line[256];                             /* a line typed on the console, handed out piecemeal */
    size_t   line_len, line_pos;
} LSTATE;

static LSTATE *LX(PROCESS *p) { return p->lx; }

void LinuxFree(PROCESS *p)
{
    if (p->lx) ExFreePool(p->lx);
    p->lx = 0;
}

static LFD *GetFd(PROCESS *p, int64_t fd)
{
    if (fd < 0 || fd >= LINUX_MAX_FDS) return 0;
    LFD *f = &LX(p)->fd[fd];
    return f->kind != LF_FREE ? f : 0;
}

static int AllocFd(PROCESS *p, int min)
{
    for (int i = min; i < LINUX_MAX_FDS; i++) if (LX(p)->fd[i].kind == LF_FREE) return i;
    return -1;
}

/* ---- process start-up stack ----------------------------------------------------------------- */

enum { AT_NULL = 0, AT_PHDR = 3, AT_PHENT = 4, AT_PHNUM = 5, AT_PAGESZ = 6, AT_ENTRY = 9, AT_UID = 11, AT_EUID = 12,
       AT_GID = 13, AT_EGID = 14, AT_SECURE = 23, AT_RANDOM = 25, AT_EXECFN = 31 };

#define STK_STAGE 2048

bool LinuxPrepareStack(PROCESS *p)
{
    static const char *const env[] = {
        "PATH=/bin:/usr/bin", "HOME=/home/admin", "USER=admin", "LOGNAME=admin", "TERM=xterm", "PWD=/",
    };
    enum { MAX_ARGS = 24, MAX_ENV = 6 };

    LSTATE *s = ExAllocateZeroPool(sizeof(LSTATE));
    if (!s) return false;
    p->lx = s;
    s->fd[0].kind = LF_STDIN;
    s->fd[1].kind = s->fd[2].kind = LF_STDOUT;
    strlcpy(s->cwd, ShCwd(), sizeof(s->cwd));

    uint8_t buf[STK_STAGE];
    size_t off = STK_STAGE;                         /* buf[off..] is the part of the stack already filled */
    memset(buf, 0, sizeof(buf));
    uint64_t base = USER_STACK_TOP - STK_STAGE;     /* user address of buf[0] */

    /* strings: random bytes, executable name, argv, envp */
    uint64_t rnd_va, exe_va, argv_va[MAX_ARGS + 1], env_va[MAX_ENV];
    int argc = 0;

#define PUSH(src, n, va_out) do { \
        size_t _n = (n); \
        if (_n > off) return false; \
        off -= _n; memcpy(buf + off, (src), _n); (va_out) = base + off; } while (0)

    uint64_t r[2] = { HalRandom64(), HalRandom64() };
    PUSH(r, 16, rnd_va);
    PUSH(p->exe, strlen(p->exe) + 1, exe_va);

    /* argv[0] = executable path; the rest is p->args split on spaces (the shell passes one string) */
    char a[128];
    strlcpy(a, p->args, sizeof(a));
    char *words[MAX_ARGS];
    int nw = 0;
    for (char *c = a; *c && nw < MAX_ARGS - 1; ) {
        while (*c == ' ') c++;
        if (!*c) break;
        words[nw++] = c;
        while (*c && *c != ' ') c++;
        if (*c) *c++ = 0;
    }
    for (int i = nw - 1; i >= 0; i--) PUSH(words[i], strlen(words[i]) + 1, argv_va[i + 1]);
    PUSH(p->exe, strlen(p->exe) + 1, argv_va[0]);
    argc = nw + 1;
    for (int i = MAX_ENV - 1; i >= 0; i--) PUSH(env[i], strlen(env[i]) + 1, env_va[i]);

    /* auxv, envp[], argv[], argc - 16-byte aligned at argc */
    uint64_t aux[][2] = {
        { AT_PHDR, p->phdr_va }, { AT_PHENT, p->phent }, { AT_PHNUM, p->phnum }, { AT_PAGESZ, PAGE_SIZE },
        { AT_ENTRY, p->entry }, { AT_UID, 0 }, { AT_EUID, 0 }, { AT_GID, 0 }, { AT_EGID, 0 }, { AT_SECURE, 0 },
        { AT_RANDOM, rnd_va }, { AT_EXECFN, exe_va }, { AT_NULL, 0 },
    };
    size_t naux = ARRAY_SIZE(aux);
    size_t words64 = 1 + (size_t)argc + 1 + MAX_ENV + 1 + naux * 2;
    off &= ~(size_t)15;
    if (words64 * 8 > off) return false;
    off -= words64 * 8;
    off &= ~(size_t)15;
    uint64_t *w = (uint64_t *)(buf + off);
    size_t k = 0;
    w[k++] = (uint64_t)argc;
    for (int i = 0; i < argc; i++) w[k++] = argv_va[i];
    w[k++] = 0;
    for (int i = 0; i < MAX_ENV; i++) w[k++] = env_va[i];
    w[k++] = 0;
    for (size_t i = 0; i < naux; i++) { w[k++] = aux[i][0]; w[k++] = aux[i][1]; }
#undef PUSH

    if (!VmCopyToUser(p, base + off, buf + off, STK_STAGE - off)) return false;
    p->user_sp = base + off;
    FpuInit(p);
    return true;
}

/* ---- system call numbers -------------------------------------------------------------------- */

enum {
    LX_READ = 0, LX_WRITE = 1, LX_OPEN = 2, LX_CLOSE = 3, LX_STAT = 4, LX_FSTAT = 5, LX_LSTAT = 6, LX_LSEEK = 8,
    LX_MMAP = 9, LX_MPROTECT = 10, LX_MUNMAP = 11, LX_BRK = 12, LX_RT_SIGACTION = 13, LX_RT_SIGPROCMASK = 14,
    LX_IOCTL = 16, LX_PREAD64 = 17, LX_PWRITE64 = 18, LX_READV = 19, LX_WRITEV = 20, LX_ACCESS = 21,
    LX_SCHED_YIELD = 24, LX_MADVISE = 28, LX_DUP = 32, LX_DUP2 = 33, LX_NANOSLEEP = 35, LX_GETPID = 39, LX_EXIT = 60,
    LX_UNAME = 63, LX_FCNTL = 72, LX_FLOCK = 73, LX_FSYNC = 74, LX_FDATASYNC = 75, LX_TRUNCATE = 76,
    LX_FTRUNCATE = 77, LX_GETCWD = 79, LX_CHDIR = 80, LX_RENAME = 82, LX_MKDIR = 83, LX_RMDIR = 84, LX_UNLINK = 87,
    LX_READLINK = 89, LX_CHMOD = 90, LX_FCHMOD = 91, LX_CHOWN = 92, LX_FCHOWN = 93, LX_UMASK = 95,
    LX_GETTIMEOFDAY = 96, LX_GETUID = 102, LX_GETGID = 104, LX_GETEUID = 107, LX_GETEGID = 108, LX_GETPPID = 110,
    LX_SIGALTSTACK = 131, LX_ARCH_PRCTL = 158, LX_GETTID = 186, LX_TIME = 201, LX_FUTEX = 202,
    LX_GETDENTS64 = 217, LX_SET_TID_ADDRESS = 218, LX_CLOCK_GETTIME = 228, LX_EXIT_GROUP = 231,
    LX_OPENAT = 257, LX_MKDIRAT = 258, LX_NEWFSTATAT = 262, LX_UNLINKAT = 263, LX_RENAMEAT = 264,
    LX_READLINKAT = 267, LX_FCHMODAT = 268, LX_FACCESSAT = 269, LX_SET_ROBUST_LIST = 273, LX_DUP3 = 292,
    LX_RENAMEAT2 = 316, LX_GETRANDOM = 318, LX_FACCESSAT2 = 439,
};

#define AT_FDCWD       (-100)
#define AT_REMOVEDIR   0x200
#define AT_EMPTY_PATH  0x1000

#define O_ACCMODE   3
#define O_CREAT     0x40
#define O_EXCL      0x80
#define O_TRUNC     0x200
#define O_APPEND    0x400
#define O_DIRECTORY 0x10000

#define MAP_FIXED      0x10
#define MAP_ANONYMOUS  0x20
#define PROT_EXEC      4
#define MMAP_MAX_PAGES 32768            /* 128 MiB per mapping */

#define IO_CHUNK (32u << 10)

/* ---- paths ---------------------------------------------------------------------------------- */

/* Makes an absolute normalized path from a user string, relative to the cwd or to a directory descriptor. */
static int64_t UserPathAt(PROCESS *p, int64_t dirfd, uint64_t uva, char *out, bool allow_empty)
{
    char raw[VFS_PATH_MAX];
    if (!VmUserStrcpy(p, raw, uva, sizeof(raw))) return LERR(L_EFAULT);
    if (!raw[0]) {
        if (!allow_empty) return LERR(L_ENOENT);
        return 1;                                                /* caller falls back to the descriptor itself */
    }
    const char *base = LX(p)->cwd;
    if (raw[0] != '/' && dirfd != AT_FDCWD) {
        LFD *d = GetFd(p, dirfd);
        if (!d) return LERR(L_EBADF);
        if (d->kind != LF_DIR) return LERR(L_ENOTDIR);
        base = d->path;
    }
    STATUS st = VfsFullPath(base, raw, out, VFS_PATH_MAX);
    return ST_SUCCESS(st) ? 0 : LinuxErrno(st);
}

/* ---- stat ----------------------------------------------------------------------------------- */

typedef struct LSTAT {
    uint64_t dev, ino, nlink;
    uint32_t mode, uid, gid, pad0;
    uint64_t rdev;
    int64_t  size, blksize, blocks;
    uint64_t at, atn, mt, mtn, ct, ctn;
    int64_t  unused[3];
} LSTAT;
_Static_assert(sizeof(LSTAT) == 144, "struct stat must be 144 bytes");

static int64_t DaysFromCivil(int64_t y, unsigned m, unsigned d)
{
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

static uint64_t FatEpoch(uint16_t date, uint16_t time)
{
    unsigned y = 1980 + (date >> 9), mo = (date >> 5) & 15, d = date & 31;
    if (!mo) mo = 1;
    if (!d) d = 1;
    int64_t days = DaysFromCivil(y, mo, d);
    return (uint64_t)(days * 86400 + (time >> 11) * 3600 + ((time >> 5) & 63) * 60 + (time & 31) * 2);
}

static uint64_t PathIno(const char *s)
{
    uint64_t h = 1469598103934665603ULL;
    while (*s) { h ^= (uint8_t)*s++; h *= 1099511628211ULL; }
    return h | 1;
}

static void FillStat(LSTAT *st, const char *path, const FILE_INFO *fi)
{
    memset(st, 0, sizeof(*st));
    bool dir = fi->attr & FA_DIRECTORY;
    bool bin = !strncmp(path, "/bin/", 5) || !strncmp(path, "/usr/bin/", 9);
    st->dev = 1;
    st->ino = PathIno(path);
    st->nlink = dir ? 2 : 1;
    st->mode = dir ? 040755 : (bin ? 0100755 : 0100644);
    if (fi->attr & FA_READONLY) st->mode &= ~0222u;
    st->size = dir ? 4096 : (int64_t)fi->size;
    st->blksize = 4096;
    st->blocks = (st->size + 511) / 512;
    st->at = st->mt = st->ct = FatEpoch(fi->date, fi->time);
}

static void FillCharStat(LSTAT *st)
{
    memset(st, 0, sizeof(*st));
    st->dev = 1; st->ino = 2; st->nlink = 1; st->mode = 020620; st->blksize = 1024;
}

static int64_t StatPath(PROCESS *p, const char *path, uint64_t ubuf)
{
    FILE_INFO fi;
    STATUS st = VfsStat(path, &fi);
    if (!ST_SUCCESS(st)) return LinuxErrno(st);
    LSTAT ls;
    FillStat(&ls, path, &fi);
    return VmCopyToUser(p, ubuf, &ls, sizeof(ls)) ? 0 : LERR(L_EFAULT);
}

static int64_t FstatFd(PROCESS *p, int64_t fd, uint64_t ubuf)
{
    LFD *f = GetFd(p, fd);
    if (!f) return LERR(L_EBADF);
    LSTAT ls;
    if (f->kind == LF_FILE || f->kind == LF_DIR) {
        FILE_INFO fi;
        STATUS st = VfsStat(f->path, &fi);
        if (!ST_SUCCESS(st)) return LinuxErrno(st);
        FillStat(&ls, f->path, &fi);
    } else {
        FillCharStat(&ls);
    }
    return VmCopyToUser(p, ubuf, &ls, sizeof(ls)) ? 0 : LERR(L_EFAULT);
}

/* ---- reading and writing -------------------------------------------------------------------- */

static int64_t StdinRead(PROCESS *p, uint64_t uva, uint64_t n)
{
    LSTATE *s = LX(p);
    if (ShIn.present) {                                          /* pipe or redirect set up by the shell */
        uint64_t avail = ShIn.len > s->in_off ? ShIn.len - s->in_off : 0;
        uint64_t c = n < avail ? n : avail;
        if (c && !VmCopyToUser(p, uva, ShIn.buf + s->in_off, (size_t)c)) return LERR(L_EFAULT);
        s->in_off += c;
        return (int64_t)c;
    }
    if (!ConInteractive) return 0;                               /* desktop terminal: no interactive stdin yet */
    if (s->line_pos >= s->line_len) {
        int r = ConReadLine("", s->line, sizeof(s->line) - 1);
        if (r < 0) return 0;                                     /* Ctrl-D */
        s->line[r] = '\n';
        s->line_len = (size_t)r + 1;
        s->line_pos = 0;
    }
    size_t c = s->line_len - s->line_pos;
    if (c > n) c = (size_t)n;
    if (!VmCopyToUser(p, uva, s->line + s->line_pos, c)) return LERR(L_EFAULT);
    s->line_pos += c;
    return (int64_t)c;
}

/* Reads from a file-like descriptor at 'off' (not touching f->off). */
static int64_t ReadAt(PROCESS *p, LFD *f, uint64_t uva, uint64_t n, uint64_t off)
{
    if (f->kind == LF_DIR) return LERR(L_EISDIR);
    if (f->kind == LF_NULL) return 0;
    if (f->kind == LF_ZERO || f->kind == LF_RANDOM) {
        uint8_t tmp[256];
        uint64_t done = 0;
        while (done < n) {
            size_t c = n - done > sizeof(tmp) ? sizeof(tmp) : (size_t)(n - done);
            if (f->kind == LF_ZERO) memset(tmp, 0, c);
            else for (size_t i = 0; i < c; i += 8) { uint64_t r = HalRandom64(); memcpy(tmp + i, &r, c - i < 8 ? c - i : 8); }
            if (!VmCopyToUser(p, uva + done, tmp, c)) return done ? (int64_t)done : LERR(L_EFAULT);
            done += c;
        }
        return (int64_t)done;
    }
    if (f->kind != LF_FILE) return LERR(L_EBADF);
    if ((f->flags & O_ACCMODE) == 1) return LERR(L_EBADF);       /* write-only */

    size_t cap = n > IO_CHUNK ? IO_CHUNK : (size_t)n;
    if (!cap) return 0;
    uint8_t *buf = ExAllocatePool(cap);
    if (!buf) return LERR(L_ENOMEM);
    uint64_t done = 0;
    int64_t r = 0;
    while (done < n) {
        size_t want = n - done > cap ? cap : (size_t)(n - done), got = 0;
        STATUS st = VfsRead(f->path, off + done, buf, want, &got);
        if (!ST_SUCCESS(st)) { r = done ? (int64_t)done : LinuxErrno(st); goto out; }
        if (!got) break;
        if (!VmCopyToUser(p, uva + done, buf, got)) { r = done ? (int64_t)done : LERR(L_EFAULT); goto out; }
        done += got;
        if (got < want) break;
    }
    r = (int64_t)done;
out:
    ExFreePool(buf);
    return r;
}

static int64_t WriteAt(PROCESS *p, LFD *f, uint64_t uva, uint64_t n, uint64_t off)
{
    if (f->kind == LF_STDOUT) {
        char tmp[1024];
        uint64_t done = 0;
        while (done < n) {
            size_t c = n - done > sizeof(tmp) ? sizeof(tmp) : (size_t)(n - done);
            if (!VmCopyFromUser(p, tmp, uva + done, c)) return done ? (int64_t)done : LERR(L_EFAULT);
            ShStdoutWrite(tmp, c);
            done += c;
        }
        return (int64_t)done;
    }
    if (f->kind == LF_NULL || f->kind == LF_ZERO || f->kind == LF_RANDOM) return (int64_t)n;
    if (f->kind == LF_DIR) return LERR(L_EISDIR);
    if (f->kind != LF_FILE || (f->flags & O_ACCMODE) == 0) return LERR(L_EBADF);

    size_t cap = n > IO_CHUNK ? IO_CHUNK : (size_t)n;
    if (!cap) return 0;
    uint8_t *buf = ExAllocatePool(cap);
    if (!buf) return LERR(L_ENOMEM);
    uint64_t done = 0;
    int64_t r = 0;
    while (done < n) {
        size_t want = n - done > cap ? cap : (size_t)(n - done), put = 0;
        if (!VmCopyFromUser(p, buf, uva + done, want)) { r = done ? (int64_t)done : LERR(L_EFAULT); goto out; }
        STATUS st = VfsWrite(f->path, off + done, buf, want, &put);
        if (!ST_SUCCESS(st)) { r = done ? (int64_t)done : LinuxErrno(st); goto out; }
        done += put;
        if (put < want) break;
    }
    r = (int64_t)done;
out:
    ExFreePool(buf);
    return r;
}

static int64_t DoRead(PROCESS *p, int64_t fd, uint64_t uva, uint64_t n)
{
    LFD *f = GetFd(p, fd);
    if (!f) return LERR(L_EBADF);
    if (f->kind == LF_STDIN) return StdinRead(p, uva, n);
    if (f->kind == LF_STDOUT) return LERR(L_EBADF);
    int64_t r = ReadAt(p, f, uva, n, f->off);
    if (r > 0 && f->kind == LF_FILE) f->off += (uint64_t)r;
    return r;
}

static int64_t DoWrite(PROCESS *p, int64_t fd, uint64_t uva, uint64_t n)
{
    LFD *f = GetFd(p, fd);
    if (!f) return LERR(L_EBADF);
    if (f->kind == LF_STDIN) return LERR(L_EBADF);
    if (f->kind == LF_FILE && (f->flags & O_APPEND)) {
        FILE_INFO fi;
        if (ST_SUCCESS(VfsStat(f->path, &fi))) f->off = fi.size;
    }
    int64_t r = WriteAt(p, f, uva, n, f->off);
    if (r > 0 && f->kind == LF_FILE) f->off += (uint64_t)r;
    return r;
}

/* readv / writev share the iovec walk. */
static int64_t DoVec(PROCESS *p, int64_t fd, uint64_t iov_va, uint64_t cnt, bool write)
{
    if (cnt > 1024) return LERR(L_EINVAL);
    int64_t total = 0;
    for (uint64_t i = 0; i < cnt; i++) {
        uint64_t iov[2];
        if (!VmCopyFromUser(p, iov, iov_va + i * 16, 16)) return total ? total : LERR(L_EFAULT);
        if (!iov[1]) continue;
        int64_t r = write ? DoWrite(p, fd, iov[0], iov[1]) : DoRead(p, fd, iov[0], iov[1]);
        if (r < 0) return total ? total : r;
        total += r;
        if ((uint64_t)r < iov[1]) break;
    }
    return total;
}

/* ---- open / close / seek / directories ------------------------------------------------------ */

static int64_t DoOpen(PROCESS *p, const char *path, uint32_t flags)
{
    int fd = AllocFd(p, 0);
    if (fd < 0) return LERR(L_EMFILE);
    LFD *f = &LX(p)->fd[fd];
    memset(f, 0, sizeof(*f));
    f->flags = flags;
    strlcpy(f->path, path, sizeof(f->path));

    if (!strcmp(path, "/dev/null"))                              { f->kind = LF_NULL;   return fd; }
    if (!strcmp(path, "/dev/zero"))                              { f->kind = LF_ZERO;   return fd; }
    if (!strcmp(path, "/dev/urandom") || !strcmp(path, "/dev/random")) { f->kind = LF_RANDOM; return fd; }
    if (!strcmp(path, "/dev/tty") || !strcmp(path, "/dev/console"))    { f->kind = LF_STDOUT; return fd; }

    bool want_write = (flags & O_ACCMODE) != 0;
    FILE_INFO fi;
    STATUS st = VfsStat(path, &fi);
    if (!ST_SUCCESS(st)) {
        if (!(flags & O_CREAT)) return LinuxErrno(st);
        st = VfsCreate(path, false);
        if (!ST_SUCCESS(st)) return LinuxErrno(st);
        f->kind = LF_FILE;
        return fd;
    }
    if ((flags & O_CREAT) && (flags & O_EXCL)) return LERR(L_EEXIST);
    if (fi.attr & FA_DIRECTORY) {
        if (want_write) return LERR(L_EISDIR);
        f->kind = LF_DIR;
        return fd;
    }
    if (flags & O_DIRECTORY) return LERR(L_ENOTDIR);
    if (want_write && (flags & O_TRUNC)) {
        st = VfsTruncate(path, 0);
        if (!ST_SUCCESS(st) && st != ST_UNSUPPORTED) return LinuxErrno(st);
    }
    f->kind = LF_FILE;
    if (flags & O_APPEND) f->off = (flags & O_TRUNC) ? 0 : fi.size;
    return fd;
}

static int64_t DoLseek(PROCESS *p, int64_t fd, int64_t off, uint64_t whence)
{
    LFD *f = GetFd(p, fd);
    if (!f) return LERR(L_EBADF);
    if (f->kind == LF_DIR) {                                     /* only rewinddir() is meaningful */
        if (whence == 0 && off == 0) { f->off = 0; return 0; }
        return LERR(L_EINVAL);
    }
    if (f->kind != LF_FILE) return LERR(L_ESPIPE);
    int64_t base;
    if (whence == 0) base = 0;
    else if (whence == 1) base = (int64_t)f->off;
    else if (whence == 2) {
        FILE_INFO fi;
        STATUS st = VfsStat(f->path, &fi);
        if (!ST_SUCCESS(st)) return LinuxErrno(st);
        base = (int64_t)fi.size;
    } else return LERR(L_EINVAL);
    if (base + off < 0) return LERR(L_EINVAL);
    f->off = (uint64_t)(base + off);
    return (int64_t)f->off;
}

typedef struct DENT_CTX {
    uint8_t *buf;
    size_t   cap, used;
    uint64_t start, idx;
} DENT_CTX;

static int32_t DentCb(void *vctx, const FILE_INFO *fi, const char *name)
{
    DENT_CTX *c = vctx;
    if (c->idx < c->start) { c->idx++; return 0; }
    size_t nl = strlen(name);
    size_t reclen = (19 + nl + 1 + 7) & ~(size_t)7;
    if (c->used + reclen > c->cap) return 1;                     /* does not fit: stop, nothing consumed */
    uint8_t *d = c->buf + c->used;
    memset(d, 0, reclen);
    uint64_t ino = PathIno(name);
    int64_t next = (int64_t)c->idx + 1;
    uint16_t rl = (uint16_t)reclen;
    memcpy(d, &ino, 8);
    memcpy(d + 8, &next, 8);
    memcpy(d + 16, &rl, 2);
    d[18] = (fi->attr & FA_DIRECTORY) ? 4 : 8;                   /* DT_DIR / DT_REG */
    memcpy(d + 19, name, nl);
    c->used += reclen;
    c->idx++;
    return 0;
}

static int64_t DoGetdents(PROCESS *p, int64_t fd, uint64_t uva, uint64_t n)
{
    LFD *f = GetFd(p, fd);
    if (!f) return LERR(L_EBADF);
    if (f->kind != LF_DIR) return LERR(L_ENOTDIR);
    if (n < 32) return LERR(L_EINVAL);
    if (n > 16384) n = 16384;
    uint8_t *buf = ExAllocatePool((size_t)n);
    if (!buf) return LERR(L_ENOMEM);
    DENT_CTX c = { buf, (size_t)n, 0, f->off, 0 };
    STATUS st = VfsList(f->path, DentCb, &c);
    int64_t r;
    if (!ST_SUCCESS(st)) r = LinuxErrno(st);
    else if (!c.used && c.idx > f->off) r = LERR(L_EINVAL);      /* the next entry is larger than the buffer */
    else if (c.used && !VmCopyToUser(p, uva, buf, c.used)) r = LERR(L_EFAULT);
    else { f->off = c.idx; r = (int64_t)c.used; }
    ExFreePool(buf);
    return r;
}

static int64_t DoDup(PROCESS *p, int64_t oldfd, int64_t newfd, bool exact)
{
    LFD *f = GetFd(p, oldfd);
    if (!f) return LERR(L_EBADF);
    if (exact) {
        if (newfd < 0 || newfd >= LINUX_MAX_FDS) return LERR(L_EBADF);
        if (newfd == oldfd) return newfd;
    } else {
        newfd = AllocFd(p, (int)newfd);
        if (newfd < 0) return LERR(L_EMFILE);
    }
    LX(p)->fd[newfd] = *f;                                       /* offset is copied, not shared */
    return newfd;
}

static int64_t DoFcntl(PROCESS *p, int64_t fd, uint64_t cmd, uint64_t arg)
{
    LFD *f = GetFd(p, fd);
    if (!f) return LERR(L_EBADF);
    switch (cmd) {
    case 0: case 1030: return DoDup(p, fd, (int64_t)arg, false);   /* F_DUPFD, F_DUPFD_CLOEXEC */
    case 1: case 2:    return 0;                                   /* F_GETFD / F_SETFD */
    case 3:            return f->flags;                            /* F_GETFL */
    case 4:            return 0;                                   /* F_SETFL */
    default:           return LERR(L_EINVAL);
    }
}

/* ---- memory --------------------------------------------------------------------------------- */

static int64_t DoMmap(PROCESS *p, uint64_t len, uint64_t prot, uint64_t flags, int64_t fd, uint64_t off)
{
    if (flags & MAP_FIXED) return LERR(L_EINVAL);
    size_t pages = (len + PAGE_SIZE - 1) / PAGE_SIZE;
    if (!len || !pages || pages > MMAP_MAX_PAGES) return LERR(L_EINVAL);
    LFD *f = 0;
    if (!(flags & MAP_ANONYMOUS)) {
        f = GetFd(p, fd);
        if (!f) return LERR(L_EBADF);
        if (f->kind != LF_FILE) return LERR(L_ENODEV);
    }
    uint64_t va = p->mmap_next;
    uint64_t fl = VM_WRITE | ((prot & PROT_EXEC) ? 0 : VM_NOEXEC);
    if (!VmMapAnon(p->pml4, va, pages, fl)) { VmUnmap(p->pml4, va, pages); return LERR(L_ENOMEM); }
    if (f) {                                                     /* private copy of the file contents */
        uint8_t *buf = ExAllocatePool(IO_CHUNK);
        if (!buf) { VmUnmap(p->pml4, va, pages); return LERR(L_ENOMEM); }
        for (uint64_t done = 0; done < len; ) {
            size_t want = len - done > IO_CHUNK ? IO_CHUNK : (size_t)(len - done), got = 0;
            if (!ST_SUCCESS(VfsRead(f->path, off + done, buf, want, &got)) || !got) break;
            VmCopyToUser(p, va + done, buf, got);
            done += got;
        }
        ExFreePool(buf);
    }
    p->mmap_next += pages * PAGE_SIZE + PAGE_SIZE;               /* guard page */
    return (int64_t)va;
}

static int64_t DoBrk(PROCESS *p, uint64_t addr)
{
    if (addr < USER_HEAP_BASE || addr > USER_MMAP_BASE - 0x1000000ULL) return (int64_t)p->brk;
    uint64_t need = ALIGN_UP(addr, PAGE_SIZE);
    if (need > p->brk_end) {
        size_t pages = (size_t)((need - p->brk_end) / PAGE_SIZE);
        if (!VmMapAnon(p->pml4, p->brk_end, pages, VM_WRITE | VM_NOEXEC)) return (int64_t)p->brk;
        p->brk_end = need;
    }
    p->brk = addr;
    return (int64_t)addr;
}

/* ---- time and identity ---------------------------------------------------------------------- */

/* Wall clock in ms since the epoch: the RTC is read once, afterwards the monotonic TSC clock advances it. */
static uint64_t RealtimeMs(void)
{
    static uint64_t boot_epoch_ms;
    if (!boot_epoch_ms) {
        HAL_TIME t;
        HalReadRtc(&t);
        int64_t days = DaysFromCivil(t.year, t.month ? t.month : 1, t.day ? t.day : 1);
        int64_t sec = days * 86400 + t.hour * 3600 + t.minute * 60 + t.second;
        boot_epoch_ms = (uint64_t)sec * 1000 - HalUptimeMs();
    }
    return boot_epoch_ms + HalUptimeMs();
}

static int64_t DoUname(PROCESS *p, uint64_t uva)
{
    char u[6][65];
    memset(u, 0, sizeof(u));
    strlcpy(u[0], "Linux", 65);
    strlcpy(u[1], "vivid", 65);
    strlcpy(u[2], "6.1.0-vivid", 65);
    strlcpy(u[3], "#1 Vivid " STATIC_VERSION_STR, 65);
    strlcpy(u[4], "x86_64", 65);
    strlcpy(u[5], "(none)", 65);
    return VmCopyToUser(p, uva, u, sizeof(u)) ? 0 : LERR(L_EFAULT);
}

/* ---- the dispatcher ------------------------------------------------------------------------- */

#define PATH_OR_RET(dirfd, uva, var, empty_ok) \
    char var[VFS_PATH_MAX]; \
    int64_t var##_r = UserPathAt(p, (dirfd), (uva), var, (empty_ok)); \
    if (var##_r < 0) return var##_r

int64_t LinuxSyscall(PROCESS *p, uint64_t num, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6)
{
    switch (num) {
    /* ---- files ---- */
    case LX_READ:   return DoRead(p, (int64_t)a1, a2, a3);
    case LX_WRITE:  return DoWrite(p, (int64_t)a1, a2, a3);
    case LX_READV:  return DoVec(p, (int64_t)a1, a2, a3, false);
    case LX_WRITEV: return DoVec(p, (int64_t)a1, a2, a3, true);

    case LX_PREAD64: case LX_PWRITE64: {
        LFD *f = GetFd(p, (int64_t)a1);
        if (!f) return LERR(L_EBADF);
        if (f->kind != LF_FILE) return LERR(L_ESPIPE);
        return num == LX_PREAD64 ? ReadAt(p, f, a2, a3, a4) : WriteAt(p, f, a2, a3, a4);
    }

    case LX_OPEN: {
        PATH_OR_RET(AT_FDCWD, a1, path, false);
        return DoOpen(p, path, (uint32_t)a2);
    }
    case LX_OPENAT: {
        PATH_OR_RET((int64_t)(int32_t)a1, a2, path, false);
        return DoOpen(p, path, (uint32_t)a3);
    }

    case LX_CLOSE: {
        LFD *f = GetFd(p, (int64_t)a1);
        if (!f) return LERR(L_EBADF);
        f->kind = LF_FREE;
        return 0;
    }

    case LX_LSEEK:
        return DoLseek(p, (int64_t)a1, (int64_t)a2, a3);

    case LX_GETDENTS64:
        return DoGetdents(p, (int64_t)a1, a2, a3);

    case LX_STAT: case LX_LSTAT: {
        PATH_OR_RET(AT_FDCWD, a1, path, false);
        return StatPath(p, path, a2);
    }
    case LX_FSTAT:
        return FstatFd(p, (int64_t)a1, a2);
    case LX_NEWFSTATAT: {
        int64_t dirfd = (int64_t)(int32_t)a1;
        PATH_OR_RET(dirfd, a2, path, (a4 & AT_EMPTY_PATH) != 0);
        if (path_r == 1) return FstatFd(p, dirfd, a3);
        return StatPath(p, path, a3);
    }

    case LX_ACCESS: case LX_FACCESSAT: case LX_FACCESSAT2: {
        int64_t dirfd = num == LX_ACCESS ? AT_FDCWD : (int64_t)(int32_t)a1;
        PATH_OR_RET(dirfd, num == LX_ACCESS ? a1 : a2, path, false);
        FILE_INFO fi;
        STATUS st = VfsStat(path, &fi);
        return ST_SUCCESS(st) ? 0 : LinuxErrno(st);
    }

    case LX_GETCWD: {
        size_t n = strlen(LX(p)->cwd) + 1;
        if (n > a2) return LERR(L_ERANGE);
        return VmCopyToUser(p, a1, LX(p)->cwd, n) ? (int64_t)n : LERR(L_EFAULT);
    }
    case LX_CHDIR: {
        PATH_OR_RET(AT_FDCWD, a1, path, false);
        FILE_INFO fi;
        STATUS st = VfsStat(path, &fi);
        if (!ST_SUCCESS(st)) return LinuxErrno(st);
        if (!(fi.attr & FA_DIRECTORY)) return LERR(L_ENOTDIR);
        strlcpy(LX(p)->cwd, path, sizeof(LX(p)->cwd));
        return 0;
    }

    case LX_MKDIR: case LX_MKDIRAT: {
        PATH_OR_RET(num == LX_MKDIR ? AT_FDCWD : (int64_t)(int32_t)a1, num == LX_MKDIR ? a1 : a2, path, false);
        STATUS st = VfsCreate(path, true);
        return ST_SUCCESS(st) ? 0 : LinuxErrno(st);
    }
    case LX_RMDIR: case LX_UNLINK: {
        PATH_OR_RET(AT_FDCWD, a1, path, false);
        FILE_INFO fi;
        STATUS st = VfsStat(path, &fi);
        if (!ST_SUCCESS(st)) return LinuxErrno(st);
        if (num == LX_RMDIR && !(fi.attr & FA_DIRECTORY)) return LERR(L_ENOTDIR);
        if (num == LX_UNLINK && (fi.attr & FA_DIRECTORY)) return LERR(L_EISDIR);
        st = VfsRemove(path);
        return ST_SUCCESS(st) ? 0 : LinuxErrno(st);
    }
    case LX_UNLINKAT: {
        PATH_OR_RET((int64_t)(int32_t)a1, a2, path, false);
        FILE_INFO fi;
        STATUS st = VfsStat(path, &fi);
        if (!ST_SUCCESS(st)) return LinuxErrno(st);
        bool dir = fi.attr & FA_DIRECTORY;
        if (dir && !(a3 & AT_REMOVEDIR)) return LERR(L_EISDIR);
        if (!dir && (a3 & AT_REMOVEDIR)) return LERR(L_ENOTDIR);
        st = VfsRemove(path);
        return ST_SUCCESS(st) ? 0 : LinuxErrno(st);
    }
    case LX_RENAME: case LX_RENAMEAT: case LX_RENAMEAT2: {
        bool plain = num == LX_RENAME;
        int64_t d1 = plain ? AT_FDCWD : (int64_t)(int32_t)a1, d2 = plain ? AT_FDCWD : (int64_t)(int32_t)a3;
        PATH_OR_RET(d1, plain ? a1 : a2, from, false);
        PATH_OR_RET(d2, plain ? a2 : a4, to, false);
        STATUS st = VfsRename(from, to);
        return ST_SUCCESS(st) ? 0 : LinuxErrno(st);
    }
    case LX_TRUNCATE: {
        PATH_OR_RET(AT_FDCWD, a1, path, false);
        STATUS st = VfsTruncate(path, a2);
        return ST_SUCCESS(st) ? 0 : LinuxErrno(st);
    }
    case LX_FTRUNCATE: {
        LFD *f = GetFd(p, (int64_t)a1);
        if (!f) return LERR(L_EBADF);
        if (f->kind != LF_FILE) return LERR(L_EINVAL);
        STATUS st = VfsTruncate(f->path, a2);
        return ST_SUCCESS(st) ? 0 : LinuxErrno(st);
    }
    case LX_READLINK: case LX_READLINKAT:
        return LERR(L_EINVAL);                                   /* there are no symbolic links */

    case LX_DUP:  return DoDup(p, (int64_t)a1, 0, false);
    case LX_DUP2: return DoDup(p, (int64_t)a1, (int64_t)a2, true);
    case LX_DUP3: return a1 == a2 ? LERR(L_EINVAL) : DoDup(p, (int64_t)a1, (int64_t)a2, true);
    case LX_FCNTL: return DoFcntl(p, (int64_t)a1, a2, a3);

    case LX_CHMOD: case LX_FCHMOD: case LX_CHOWN: case LX_FCHOWN: case LX_FCHMODAT: case LX_FSYNC: case LX_FDATASYNC:
    case LX_FLOCK:
        return 0;
    case LX_UMASK:
        return 022;

    case LX_IOCTL:
        return LERR(L_ENOTTY);                                   /* no terminal attributes: stdio behaves like pipes */

    /* ---- memory ---- */
    case LX_MMAP:
        return DoMmap(p, a2, a3, a4, (int64_t)a5, a6);
    case LX_MUNMAP:
        if ((a1 & 0xFFF) || !a2 || a1 + a2 < a1 || a1 + a2 > USER_LIMIT) return LERR(L_EINVAL);
        VmUnmap(p->pml4, a1, (size_t)((a2 + PAGE_SIZE - 1) / PAGE_SIZE));
        return 0;
    case LX_MPROTECT: case LX_MADVISE:
        return 0;
    case LX_BRK:
        return DoBrk(p, a1);

    /* ---- process, signals, time ---- */
    case LX_RT_SIGACTION: case LX_RT_SIGPROCMASK: case LX_SIGALTSTACK: case LX_SET_ROBUST_LIST: case LX_FUTEX:
        return 0;                                                 /* no signals or threads yet */

    case LX_SCHED_YIELD:
        KeYield();
        return 0;

    case LX_NANOSLEEP: {
        uint64_t ts[2];
        if (!VmCopyFromUser(p, ts, a1, 16)) return LERR(L_EFAULT);
        if (ts[0] > 86400 || ts[1] >= 1000000000ULL) return LERR(L_EINVAL);
        KeSleepMs((uint32_t)(ts[0] * 1000 + ts[1] / 1000000));
        return 0;
    }

    case LX_GETPID: case LX_GETTID: case LX_SET_TID_ADDRESS:
        return p->pid;
    case LX_GETPPID:
        return 1;
    case LX_GETUID: case LX_GETGID: case LX_GETEUID: case LX_GETEGID:
        return 0;

    case LX_UNAME:
        return DoUname(p, a1);

    case LX_ARCH_PRCTL:
        if (a1 == 0x1002) {                                       /* ARCH_SET_FS */
            if (a2 >= USER_LIMIT) return LERR(L_EINVAL);
            p->fs_base = a2;
            SetFsBase(a2);
            return 0;
        }
        if (a1 == 0x1003) return VmCopyToUser(p, a2, &p->fs_base, 8) ? 0 : LERR(L_EFAULT);   /* ARCH_GET_FS */
        return LERR(L_EINVAL);

    case LX_CLOCK_GETTIME: {
        uint64_t ms = (a1 == 0 || a1 == 5 || a1 == 8) ? RealtimeMs() : HalUptimeMs();         /* REALTIME vs monotonic-ish */
        uint64_t ts[2] = { ms / 1000, (ms % 1000) * 1000000ULL };
        return VmCopyToUser(p, a2, ts, 16) ? 0 : LERR(L_EFAULT);
    }

    case LX_GETTIMEOFDAY: {
        if (!a1) return 0;
        uint64_t ms = RealtimeMs();
        uint64_t tv[2] = { ms / 1000, (ms % 1000) * 1000 };
        return VmCopyToUser(p, a1, tv, 16) ? 0 : LERR(L_EFAULT);
    }

    case LX_TIME: {
        uint64_t sec = RealtimeMs() / 1000;
        if (a1 && !VmCopyToUser(p, a1, &sec, 8)) return LERR(L_EFAULT);
        return (int64_t)sec;
    }

    case LX_GETRANDOM: {
        if (a2 > (1u << 20)) a2 = 1u << 20;
        for (uint64_t i = 0; i < a2; i += 8) {
            uint64_t r = HalRandom64();
            if (!VmCopyToUser(p, a1 + i, &r, a2 - i < 8 ? a2 - i : 8)) return LERR(L_EFAULT);
        }
        return (int64_t)a2;
    }

    case LX_EXIT: case LX_EXIT_GROUP:
        HalEnableInterrupts();
        ProcExit(p, (int)(a1 & 0xFF));
        KeExitThread((int)(a1 & 0xFF));

    default: {
        static uint32_t seen[16];                                 /* log each unknown number once */
        if (num < 512) {
            uint32_t bit = 1u << (num & 31);
            if (!(seen[num >> 5] & bit)) {
                seen[num >> 5] |= bit;
                KeLog("linux", "%s: unimplemented syscall %llu", p->name, (unsigned long long)num);
            }
        }
        return LERR(L_ENOSYS);
    }
    }
}
