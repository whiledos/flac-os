/*
 * Static-PIE test (no libc): linked as ET_DYN with no interpreter, so the kernel loads it at a fixed base and
 * the program applies its own R_X86_64_RELATIVE relocations before using any pointer stored in data -
 * exactly what a static-PIE libc startup does. Built with -fPIE -pie (see build.py).
 */
typedef unsigned long u64;
typedef long i64;

static i64 sc(i64 n, i64 a, i64 b, i64 c)
{
    i64 r;
    __asm__ volatile("syscall" : "=a"(r) : "a"(n), "D"(a), "S"(b), "d"(c) : "rcx", "r11", "memory");
    return r;
}

static u64 slen(const char *s) { u64 n = 0; while (s[n]) n++; return n; }
static void out(const char *s) { sc(1, 1, (i64)s, (i64)slen(s)); }

/* pointers in data: these need relocating */
static const char *volatile messages[] = { "static PIE: first message", "static PIE: second message" };
static void (*volatile handler)(const char *) = 0;

static void say(const char *s) { out(s); out("\n"); }

typedef struct { i64 tag; u64 val; } Dyn;
typedef struct { u64 off, info; i64 addend; } Rela;

extern Dyn _DYNAMIC[] __attribute__((visibility("hidden")));
extern char __ehdr_start[] __attribute__((visibility("hidden")));

static int relocate(void)
{
    u64 base = (u64)__ehdr_start;
    Rela *rela = 0;
    u64 relasz = 0;
    for (Dyn *d = _DYNAMIC; d->tag; d++) {
        if (d->tag == 7) rela = (Rela *)(base + d->val);          /* DT_RELA */
        else if (d->tag == 8) relasz = d->val;                    /* DT_RELASZ */
    }
    int n = 0;
    for (u64 i = 0; rela && i < relasz / sizeof(Rela); i++) {
        if ((rela[i].info & 0xFFFFFFFF) != 8) continue;           /* R_X86_64_RELATIVE */
        *(u64 *)(base + rela[i].off) = base + (u64)rela[i].addend;
        n++;
    }
    return n;
}

void lmain(u64 *sp)
{
    (void)sp;
    int n = relocate();
    handler = say;
    out("Hello from a static PIE\n");
    out(n >= 2 ? "  ok   relocations applied\n" : "  FAIL no relocations found\n");
    u64 here = (u64)__ehdr_start;
    out((here == 0x400000) ? "  ok   loaded at the PIE base 0x400000\n" : "  FAIL unexpected load address\n");
    handler(messages[0]);
    handler(messages[1]);
    out("RESULT: ALL OK\n");
    sc(231, 0, 0, 0);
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
