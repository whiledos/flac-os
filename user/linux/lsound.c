/*
 * Linux-ABI sound test (no libc, raw system calls): plays 0.5 s of 660 Hz and then 0.5 s of 880 Hz through
 * the OSS device /dev/dsp (16-bit stereo, 44.1 kHz), which the kernel converts to its 48 kHz output.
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

static int sine(unsigned phase)                      /* 0..1023 -> -16000..16000, parabolic approximation */
{
    phase &= 1023;
    int neg = phase >= 512;
    int x = (int)(phase & 511) * 180 / 512;
    int v = 16000 * 4 * x * (180 - x) / (40500 - x * (180 - x));
    return neg ? -v : v;
}

void lmain(u64 *sp)
{
    (void)sp;
    int fd = (int)sc(2, (i64)"/dev/dsp", 1, 0);                  /* open(O_WRONLY) */
    if (fd < 0) { out("FAIL: cannot open /dev/dsp\n"); sc(231, 1, 0, 0); }
    int fmt = 0x10, ch = 2, rate = 44100;
    int ok = sc(16, fd, 0xC0045005, (i64)&fmt) == 0 && fmt == 0x10 &&
             sc(16, fd, 0xC0045006, (i64)&ch) == 0 && ch == 2 &&
             sc(16, fd, 0xC0045002, (i64)&rate) == 0 && rate == 44100;
    out(ok ? "  ok   OSS format set up: S16_LE stereo 44100 Hz\n" : "  FAIL OSS ioctls\n");
    static short pcm[44100 / 2 * 2];
    int total = 0;
    for (int tone = 0; tone < 2; tone++) {
        unsigned freq = tone ? 880 : 660;
        unsigned long long phase = 0, step = ((unsigned long long)freq << 10 << 16) / 44100;
        for (int i = 0; i < 44100 / 2; i++, phase += step) { short v = (short)sine((unsigned)(phase >> 16)); pcm[2 * i] = v; pcm[2 * i + 1] = v; }
        i64 w = sc(1, fd, (i64)pcm, sizeof(pcm));
        total += (int)w;
        if (w != (i64)sizeof(pcm)) ok = 0;
    }
    out(total == 2 * (int)sizeof(pcm) ? "  ok   wrote 1 second of audio\n" : "  FAIL short write\n");
    sc(16, fd, 0x5001, 0);                                       /* SNDCTL_DSP_SYNC: wait until it has been played */
    sc(3, fd, 0, 0);
    out(ok ? "RESULT: ALL OK\n" : "RESULT: FAILED\n");
    sc(231, ok ? 0 : 1, 0, 0);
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
