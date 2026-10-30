/*
 * Linux-ABI smoke test: a static x86-64 program with no libc that talks to the kernel with raw Linux system
 * calls. It is NOT linked against the FlacOS SDK and is built without the FlacOSABI marker, so the kernel
 * runs it through the Linux compatibility layer (static/ke/linux.c). Compiled with SSE on, like real programs.
 */
typedef unsigned long u64;
typedef long i64;

static i64 sc(i64 n, i64 a, i64 b, i64 c, i64 d, i64 e)
{
    i64 r;
    register i64 r10 __asm__("r10") = d;
    register i64 r8 __asm__("r8") = e;
    __asm__ volatile("syscall" : "=a"(r) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8) : "rcx", "r11", "memory");
    return r;
}

static u64 slen(const char *s) { u64 n = 0; while (s[n]) n++; return n; }
static void out(const char *s) { sc(1, 1, (i64)s, (i64)slen(s), 0, 0); }

static void outnum(i64 v)
{
    char b[24];
    int i = 23;
    b[i] = 0;
    int neg = v < 0;
    u64 u = neg ? (u64)-v : (u64)v;
    do { b[--i] = '0' + u % 10; u /= 10; } while (u);
    if (neg) b[--i] = '-';
    out(b + i);
}

static int failures;
static void check(const char *name, int ok)
{
    out(ok ? "  ok   " : "  FAIL ");
    out(name);
    out("\n");
    if (!ok) failures++;
}

static i64 aux(u64 *auxv, u64 type)
{
    for (; auxv[0]; auxv += 2) if (auxv[0] == type) return (i64)auxv[1];
    return -1;
}

void lmain(u64 *sp)
{
    i64 argc = (i64)sp[0];
    char **argv = (char **)(sp + 1);
    char **envp = argv + argc + 1;
    char **e = envp;
    while (*e) e++;
    u64 *auxv = (u64 *)(e + 1);

    out("Hello from a Linux program on FlacOS!\n");
    out("argc = "); outnum(argc); out("\n");
    for (i64 i = 0; i < argc; i++) { out("argv["); outnum(i); out("] = "); out(argv[i]); out("\n"); }
    out("envp[0] = "); out(envp[0] ? envp[0] : "(none)"); out("\n");

    check("stack aligned to 16", ((u64)sp & 15) == 0);
    check("AT_PAGESZ is 4096", aux(auxv, 6) == 4096);
    check("AT_PHDR present", aux(auxv, 3) > 0);
    check("AT_RANDOM present", aux(auxv, 25) > 0);

    /* brk */
    i64 b0 = sc(12, 0, 0, 0, 0, 0);
    i64 b1 = sc(12, b0 + 3 * 4096, 0, 0, 0, 0);
    check("brk grows", b1 == b0 + 3 * 4096);
    if (b1 == b0 + 3 * 4096) {
        volatile char *h = (volatile char *)b0;
        h[0] = 'x'; h[3 * 4096 - 1] = 'y';
        check("brk memory usable", h[0] == 'x' && h[3 * 4096 - 1] == 'y');
    }

    /* mmap / munmap */
    i64 m = sc(9, 0, 8 * 4096, 3, 0x22, -1);
    check("mmap anonymous", m > 0 && (m & 4095) == 0);
    if (m > 0) {
        volatile u64 *q = (volatile u64 *)m;
        check("mmap zero-filled", q[0] == 0 && q[1023] == 0);
        q[7] = 0x1122334455667788UL;
        check("mmap writable", q[7] == 0x1122334455667788UL);
        check("munmap", sc(11, m, 8 * 4096, 0, 0, 0) == 0);
    }

    /* TLS through arch_prctl */
    static u64 tls_block[4] = { 0xABCDEF, 0, 0, 0 };
    tls_block[1] = (u64)tls_block;
    check("arch_prctl(SET_FS)", sc(158, 0x1002, (i64)tls_block, 0, 0, 0) == 0);
    u64 v;
    __asm__ volatile("movq %%fs:0, %0" : "=r"(v));
    check("TLS read through %fs", v == 0xABCDEF);

    /* SSE: the compiler is free to use xmm registers for this */
    volatile double x = 1.5, y = 2.25;
    volatile double z = x * y + 0.125;
    check("SSE double math", (i64)(z * 1000) == 3500);
    sc(24, 0, 0, 0, 0, 0);                                    /* sched_yield: another process runs, SSE state must survive */
    check("SSE state kept across a reschedule", (i64)(z * 1000) == 3500 && (i64)((x + y) * 4) == 15);

    /* identity and time */
    char un[6][65];
    check("uname", sc(63, (i64)un, 0, 0, 0, 0) == 0 && un[0][0] == 'L' && un[4][0] == 'x');
    out("uname: "); out(un[0]); out(" "); out(un[2]); out(" "); out(un[4]); out("\n");
    u64 ts[2] = { 0, 0 };
    check("clock_gettime(REALTIME)", sc(228, 0, (i64)ts, 0, 0, 0) == 0 && ts[0] > 1700000000UL);
    out("unix time: "); outnum((i64)ts[0]); out("\n");
    check("getpid > 0", sc(39, 0, 0, 0, 0, 0) > 0);
    check("unknown syscall gives ENOSYS", sc(9999, 0, 0, 0, 0, 0) == -38);

    /* writev */
    struct { const char *p; u64 n; } iov[2] = { { "writev ", 7 }, { "works\n", 6 } };
    check("writev returns the total", sc(20, 1, (i64)iov, 2, 0, 0) == 13);

    out(failures ? "RESULT: FAILED\n" : "RESULT: ALL OK\n");
    sc(231, failures ? 1 : 0, 0, 0, 0, 0);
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
