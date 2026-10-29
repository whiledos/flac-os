/*
 * Linux-ABI process test (no libc, raw system calls): fork, clone, wait4, pipe, dup2, execve, kill.
 * See lhello.c for the build notes.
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
static void _exit_(int c) { SYS(231, c, 0, 0, 0, 0, 0); for (;;) { } }
static i64 fork_(void) { return SYS(57, 0, 0, 0, 0, 0, 0); }
static i64 wait_(i64 pid, int *status) { return SYS(61, pid, status, 0, 0, 0, 0); }

static int failures;
static void check(const char *name, int ok)
{
    out(ok ? "  ok   " : "  FAIL ");
    out(name);
    out("\n");
    if (!ok) failures++;
}

static volatile int g = 1;

void lmain(u64 *sp)
{
    (void)sp;
    int st;
    out("Linux process test\n");

    check("wait4 without children gives ECHILD", wait_(-1, &st) == -10);

    /* fork + wait4 + exit status + memory isolation */
    i64 me = SYS(39, 0, 0, 0, 0, 0, 0);
    volatile double x = 3.5;
    i64 pid = fork_();
    if (pid == 0) {
        g = 2;
        if (SYS(110, 0, 0, 0, 0, 0, 0) != me) _exit_(1);          /* getppid */
        if (x * 2.0 != 7.0) _exit_(2);                               /* SSE state survived the fork */
        out("  .... hello from the child\n");
        _exit_(7);
    }
    check("fork returns a pid", pid > 0 && pid != me);
    int status = 0;
    i64 w = wait_(pid, &status);
    check("wait4 returns the child pid", w == pid);
    check("exit status 7", status == (7 << 8));
    check("child memory is a copy", g == 1);

    /* clone(SIGCHLD) behaves as fork */
    pid = SYS(56, 17, 0, 0, 0, 0, 0);
    if (pid == 0) _exit_(3);
    check("clone(SIGCHLD)", pid > 0 && wait_(pid, &status) == pid && status == (3 << 8));

    /* pipe: child writes, parent reads until EOF */
    int fds[2];
    check("pipe", SYS(22, fds, 0, 0, 0, 0, 0) == 0 && fds[0] >= 3 && fds[1] > fds[0]);
    pid = fork_();
    if (pid == 0) {
        SYS(3, fds[0], 0, 0, 0, 0, 0);
        SYS(1, fds[1], "through the pipe", 16, 0, 0, 0);
        _exit_(0);
    }
    SYS(3, fds[1], 0, 0, 0, 0, 0);
    char buf[64];
    i64 total = 0, n;
    while ((n = SYS(0, fds[0], buf + total, 32, 0, 0, 0)) > 0) total += n;
    check("pipe data arrives, then EOF", total == 16 && n == 0 && seq(buf, "through the pipe", 16));
    wait_(pid, &status);
    SYS(3, fds[0], 0, 0, 0, 0, 0);

    /* EPIPE once the reader is gone */
    SYS(22, fds, 0, 0, 0, 0, 0);
    SYS(3, fds[0], 0, 0, 0, 0, 0);
    check("write to a pipe without readers gives EPIPE", SYS(1, fds[1], "x", 1, 0, 0, 0) == -32);
    SYS(3, fds[1], 0, 0, 0, 0, 0);

    /* a two-process pipeline: producer's stdout -> pipe -> consumer's stdin */
    SYS(22, fds, 0, 0, 0, 0, 0);
    i64 p1 = fork_();
    if (p1 == 0) {
        SYS(33, fds[1], 1, 0, 0, 0, 0);                           /* dup2(w, 1) */
        SYS(3, fds[0], 0, 0, 0, 0, 0);
        SYS(3, fds[1], 0, 0, 0, 0, 0);
        SYS(1, 1, "pipeline works\n", 15, 0, 0, 0);
        _exit_(0);
    }
    i64 p2 = fork_();
    if (p2 == 0) {
        SYS(33, fds[0], 0, 0, 0, 0, 0);                           /* dup2(r, 0) */
        SYS(3, fds[0], 0, 0, 0, 0, 0);
        SYS(3, fds[1], 0, 0, 0, 0, 0);
        char b[32];
        i64 got = 0, k;
        while ((k = SYS(0, 0, b + got, 16, 0, 0, 0)) > 0) got += k;
        out("  .... consumer read: ");
        SYS(1, 1, b, got, 0, 0, 0);
        _exit_(got == 15 ? 0 : 1);
    }
    SYS(3, fds[0], 0, 0, 0, 0, 0);
    SYS(3, fds[1], 0, 0, 0, 0, 0);
    int s1 = -1, s2 = -1;
    wait_(p1, &s1);
    wait_(p2, &s2);
    check("pipeline: both ends exit 0", s1 == 0 && s2 == 0);

    /* execve */
    check("execve of a missing file gives ENOENT", SYS(59, "/no/such/prog", 0, 0, 0, 0, 0) == -2);
    check("execve of a non-ELF file gives ENOEXEC", SYS(59, "/etc/hostname", 0, 0, 0, 0, 0) == -8);
    char *argv[] = { "/bin/lhello", "from-lfork", 0 };
    char *envp[] = { "FOO=bar", 0 };
    pid = fork_();
    if (pid == 0) {
        SYS(59, "/bin/lhello", argv, envp, 0, 0, 0);
        out("  FAIL execve returned\n");
        _exit_(99);
    }
    check("exec'd program ran and exited 0", wait_(pid, &status) == pid && status == 0);

    /* kill */
    pid = fork_();
    if (pid == 0) {
        SYS(62, SYS(39, 0, 0, 0, 0, 0, 0), 9, 0, 0, 0, 0);       /* kill(self, SIGKILL) */
        _exit_(99);
    }
    wait_(pid, &status);
    check("kill(self, SIGKILL) ends the process with status 137", (status >> 8) == 137 || status == (137 << 8) || (status & 0xFF00) == ((137 & 0xFF) << 8));
    check("kill(pid, 0) of a missing process gives ESRCH", SYS(62, 99999, 0, 0, 0, 0, 0) == -3);

    out(failures ? "RESULT: FAILED\n" : "RESULT: ALL OK\n");
    _exit_(failures ? 1 : 0);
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
