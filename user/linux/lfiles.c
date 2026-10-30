/*
 * Linux-ABI file and stdin test (no libc, raw system calls). See lhello.c for the build notes.
 *   lfiles          file system calls under /tmp/lt
 *   lfiles stdin    copies standard input to standard output ("echo hi | lfiles stdin")
 */
typedef unsigned long u64;
typedef long i64;

static i64 sc(i64 n, i64 a, i64 b, i64 c, i64 d, i64 e, i64 f)
{
    i64 r;
    register i64 r10 __asm__("r10") = d;
    register i64 r8 __asm__("r8") = e;
    register i64 r9 __asm__("r9") = f;
    __asm__ volatile("syscall" : "=a"(r) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9) : "rcx", "r11", "memory");
    return r;
}

#define SYS(n, a, b, c, d, e, f) sc((n), (i64)(a), (i64)(b), (i64)(c), (i64)(d), (i64)(e), (i64)(f))

static u64 slen(const char *s) { u64 n = 0; while (s[n]) n++; return n; }
static void out(const char *s) { SYS(1, 1, s, slen(s), 0, 0, 0); }
static int seq(const char *a, const char *b, u64 n) { for (u64 i = 0; i < n; i++) if (a[i] != b[i]) return 0; return 1; }

static int failures;
static void check(const char *name, int ok)
{
    out(ok ? "  ok   " : "  FAIL ");
    out(name);
    out("\n");
    if (!ok) failures++;
}

struct st { u64 dev, ino, nlink; unsigned mode, uid, gid, pad; u64 rdev; i64 size, blksize, blocks; u64 t[6]; i64 un[3]; };

#define O_RDONLY 0
#define O_WRONLY 1
#define O_CREAT  0x40
#define O_TRUNC  0x200
#define O_APPEND 0x400
#define O_DIRECTORY 0x10000
#define AT_FDCWD (-100)

static i64 fsize(const char *path)
{
    struct st s;
    if (SYS(4, path, &s, 0, 0, 0, 0) < 0) return -1;
    return s.size;
}

static void run_stdin(void)
{
    char b[256];
    i64 n, total = 0;
    out("stdin: ");
    while ((n = SYS(0, 0, b, sizeof(b), 0, 0, 0)) > 0) { SYS(1, 1, b, n, 0, 0, 0); total += n; }
    out(total ? "" : "(empty)\n");
}

void lmain(u64 *sp)
{
    i64 argc = (i64)sp[0];
    char **argv = (char **)(sp + 1);
    if (argc > 1 && argv[1][0] == 's') { run_stdin(); SYS(231, 0, 0, 0, 0, 0, 0); }

    out("Linux file system test\n");
    char buf[128];

    /* clean up after a previous run */
    SYS(87, "/tmp/lt/a.txt", 0, 0, 0, 0, 0);
    SYS(87, "/tmp/lt/b.txt", 0, 0, 0, 0, 0);
    SYS(84, "/tmp/lt", 0, 0, 0, 0, 0);

    i64 r = SYS(79, buf, sizeof(buf), 0, 0, 0, 0);
    check("getcwd", r > 1 && buf[0] == '/');
    out("cwd: "); out(buf); out("\n");

    check("mkdir /tmp/lt", SYS(83, "/tmp/lt", 0755, 0, 0, 0, 0) == 0);
    check("mkdir again gives EEXIST", SYS(83, "/tmp/lt", 0755, 0, 0, 0, 0) == -17);

    i64 fd = SYS(2, "/tmp/lt/a.txt", O_WRONLY | O_CREAT | O_TRUNC, 0644, 0, 0, 0);
    check("open(O_CREAT)", fd >= 3);
    check("write", SYS(1, fd, "hello world\n", 12, 0, 0, 0) == 12);
    check("close", SYS(3, fd, 0, 0, 0, 0, 0) == 0);
    check("close twice gives EBADF", SYS(3, fd, 0, 0, 0, 0, 0) == -9);
    check("stat size", fsize("/tmp/lt/a.txt") == 12);

    struct st s;
    check("stat mode is a regular file", SYS(4, "/tmp/lt/a.txt", &s, 0, 0, 0, 0) == 0 && (s.mode & 0170000) == 0100000);
    check("stat mtime is plausible", s.t[2] > 1700000000UL);
    SYS(4, "/tmp/lt", &s, 0, 0, 0, 0);
    check("stat mode is a directory", (s.mode & 0170000) == 040000);

    fd = SYS(2, "/tmp/lt/a.txt", O_RDONLY, 0, 0, 0, 0);
    check("read 5 bytes", SYS(0, fd, buf, 5, 0, 0, 0) == 5 && seq(buf, "hello", 5));
    check("lseek(CUR) = 5", SYS(8, fd, 0, 1, 0, 0, 0) == 5);
    check("pread at 6", SYS(17, fd, buf, 5, 6, 0, 0) == 5 && seq(buf, "world", 5));
    check("pread keeps the offset", SYS(8, fd, 0, 1, 0, 0, 0) == 5);
    check("lseek(END) = 12", SYS(8, fd, 0, 2, 0, 0, 0) == 12);
    check("read at EOF is 0", SYS(0, fd, buf, 5, 0, 0, 0) == 0);
    check("lseek(SET) = 0", SYS(8, fd, 0, 0, 0, 0, 0) == 0);
    check("write on a read-only fd gives EBADF", SYS(1, fd, "x", 1, 0, 0, 0) == -9);
    {
        char b1[3], b2[10];
        struct { void *p; u64 n; } iov[2] = { { b1, 3 }, { b2, 10 } };
        check("readv", SYS(19, fd, iov, 2, 0, 0, 0) == 12 && seq(b1, "hel", 3) && seq(b2, "lo world\n", 9));
    }
    SYS(3, fd, 0, 0, 0, 0, 0);

    fd = SYS(2, "/tmp/lt/a.txt", O_WRONLY | O_APPEND, 0, 0, 0, 0);
    check("append write", SYS(1, fd, "more\n", 5, 0, 0, 0) == 5);
    SYS(3, fd, 0, 0, 0, 0, 0);
    check("size after append is 17", fsize("/tmp/lt/a.txt") == 17);

    check("chdir /tmp/lt", SYS(80, "/tmp/lt", 0, 0, 0, 0, 0) == 0);
    SYS(79, buf, sizeof(buf), 0, 0, 0, 0);
    check("getcwd after chdir", seq(buf, "/tmp/lt", 8));
    fd = SYS(257, AT_FDCWD, "a.txt", O_RDONLY, 0, 0, 0);
    check("openat(AT_FDCWD, relative)", fd >= 3);
    SYS(3, fd, 0, 0, 0, 0, 0);
    check("rename a.txt -> b.txt", SYS(82, "a.txt", "b.txt", 0, 0, 0, 0) == 0);
    check("old name is gone (ENOENT)", SYS(2, "a.txt", O_RDONLY, 0, 0, 0, 0) == -2);
    check("access(b.txt)", SYS(21, "b.txt", 0, 0, 0, 0, 0) == 0);

    fd = SYS(2, "/tmp/lt", O_RDONLY | O_DIRECTORY, 0, 0, 0, 0);
    check("open directory", fd >= 3);
    check("read on a directory gives EISDIR", SYS(0, fd, buf, 8, 0, 0, 0) == -21);
    int found = 0;
    for (;;) {
        i64 n = SYS(217, fd, buf, sizeof(buf), 0, 0, 0);
        if (n <= 0) break;
        for (i64 off = 0; off < n; ) {
            unsigned short rl = *(unsigned short *)(buf + off + 16);
            const char *name = buf + off + 19;
            if (name[0] == 'b' && name[1] == '.' && name[2] == 't') found = 1;
            off += rl;
        }
    }
    check("getdents64 lists b.txt", found);
    SYS(3, fd, 0, 0, 0, 0, 0);

    i64 d = SYS(32, 1, 0, 0, 0, 0, 0);
    check("dup(1)", d >= 3);
    check("write through the dup", SYS(1, d, "  .... dup works\n", 17, 0, 0, 0) == 17);
    check("dup2(1, 9)", SYS(33, 1, 9, 0, 0, 0, 0) == 9);
    SYS(3, d, 0, 0, 0, 0, 0);
    SYS(3, 9, 0, 0, 0, 0, 0);
    check("fcntl(F_GETFL)", SYS(72, 1, 3, 0, 0, 0, 0) >= 0);

    fd = SYS(2, "/dev/null", O_WRONLY, 0, 0, 0, 0);
    check("/dev/null swallows writes", fd >= 3 && SYS(1, fd, "gone", 4, 0, 0, 0) == 4);
    SYS(3, fd, 0, 0, 0, 0, 0);
    fd = SYS(2, "/dev/zero", O_RDONLY, 0, 0, 0, 0);
    buf[0] = 1;
    check("/dev/zero reads zeros", fd >= 3 && SYS(0, fd, buf, 4, 0, 0, 0) == 4 && buf[0] == 0 && buf[3] == 0);
    SYS(3, fd, 0, 0, 0, 0, 0);
    check("fstat(stdout) is a character device", SYS(5, 1, &s, 0, 0, 0, 0) == 0 && (s.mode & 0170000) == 020000);

    /* file-backed mmap: a private copy of /etc/hostname */
    fd = SYS(2, "/etc/hostname", O_RDONLY, 0, 0, 0, 0);
    i64 m = SYS(9, 0, 4096, 1, 2, fd, 0);
    check("mmap of a file", fd >= 3 && m > 0 && seq((const char *)m, "flac\n", 5));
    SYS(3, fd, 0, 0, 0, 0, 0);

    check("open of a missing file gives ENOENT", SYS(2, "/no/such/file", O_RDONLY, 0, 0, 0, 0) == -2);
    SYS(80, "/", 0, 0, 0, 0, 0);
    check("unlink b.txt", SYS(87, "/tmp/lt/b.txt", 0, 0, 0, 0, 0) == 0);
    check("rmdir /tmp/lt", SYS(84, "/tmp/lt", 0, 0, 0, 0, 0) == 0);
    check("stat of the removed dir gives ENOENT", fsize("/tmp/lt") == -1);

    out(failures ? "RESULT: FAILED\n" : "RESULT: ALL OK\n");
    SYS(231, failures ? 1 : 0, 0, 0, 0, 0, 0);
    for (;;) { }
}

__asm__(
    ".globl _start\n"
    "_start:\n"
    "    xorl %ebp, %ebp\n"
    "    movq %rsp, %rdi\n"
    "    andq $-16, %rsp\n"
    "    call lmain\n"
    "1:  hlt\n"
    "    jmp 1b\n");
