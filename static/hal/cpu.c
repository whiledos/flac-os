/* Hal: GDT/TSS/IDT, legacy PIC, PIT timer, RTC, power control. */
#include "hal.h"
#include "rtl.h"

/* ---- descriptor tables -------------------------------------------------- */

typedef struct __attribute__((packed)) { uint16_t limit; uint64_t base; } DESC_PTR;

typedef struct __attribute__((packed)) {
    uint16_t off_lo, selector;
    uint8_t  ist, type;
    uint16_t off_mid;
    uint32_t off_hi, zero;
} IDT_ENTRY;

typedef struct __attribute__((packed)) {
    uint32_t reserved0;
    uint64_t rsp[3];
    uint64_t reserved1;
    uint64_t ist[7];
    uint64_t reserved2;
    uint16_t reserved3, iomap_base;
} TSS64;

#define SEL_KCODE 0x08
#define SEL_KDATA 0x10

static uint64_t Gdt[7] __attribute__((aligned(16)));
static IDT_ENTRY Idt[256] __attribute__((aligned(16)));
static TSS64 Tss;
static uint8_t DoubleFaultStack[16384] __attribute__((aligned(16)));

extern const uint64_t isr_stub_table[48];

static void IdtSet(int v, uint64_t handler, uint8_t ist)
{
    Idt[v].off_lo   = handler & 0xFFFF;
    Idt[v].selector = SEL_KCODE;
    Idt[v].ist      = ist;
    Idt[v].type     = 0x8E;               /* present, ring 0, interrupt gate */
    Idt[v].off_mid  = (handler >> 16) & 0xFFFF;
    Idt[v].off_hi   = (uint32_t)(handler >> 32);
    Idt[v].zero     = 0;
}

void HalInitCpu(void)
{
    Gdt[0] = 0;
    Gdt[1] = 0x00AF9A000000FFFFULL;       /* kernel code (64-bit) */
    Gdt[2] = 0x00CF92000000FFFFULL;       /* kernel data */
    Gdt[3] = 0x00CFF2000000FFFFULL;       /* user data (reserved for ring 3) */
    Gdt[4] = 0x00AFFA000000FFFFULL;       /* user code (reserved for ring 3) */

    Tss.rsp[0]    = (uint64_t)KiBootStackTop;
    Tss.ist[0]    = (uint64_t)(DoubleFaultStack + sizeof(DoubleFaultStack));
    Tss.iomap_base = sizeof(Tss);

    uint64_t base = (uint64_t)&Tss, limit = sizeof(Tss) - 1;
    Gdt[5] = (limit & 0xFFFF) | ((base & 0xFFFFFF) << 16) | (0x89ULL << 40) |
             (((limit >> 16) & 0xF) << 48) | (((base >> 24) & 0xFF) << 56);
    Gdt[6] = base >> 32;

    DESC_PTR gdtr = { sizeof(Gdt) - 1, (uint64_t)Gdt };
    __asm__ volatile(
        "lgdt %0\n\t"
        "pushq $0x08\n\t"
        "lea 1f(%%rip), %%rax\n\t"
        "pushq %%rax\n\t"
        "lretq\n"
        "1:\n\t"
        "mov $0x10, %%ax\n\t"
        "mov %%ax, %%ds\n\t"
        "mov %%ax, %%es\n\t"
        "mov %%ax, %%ss\n\t"
        "xor %%eax, %%eax\n\t"
        "mov %%ax, %%fs\n\t"
        "mov %%ax, %%gs\n\t"
        "mov $0x28, %%ax\n\t"
        "ltr %%ax\n\t"
        : : "m"(gdtr) : "rax", "memory");

    for (int i = 0; i < 48; i++)
        IdtSet(i, isr_stub_table[i], i == 8 ? 1 : 0);

    DESC_PTR idtr = { sizeof(Idt) - 1, (uint64_t)Idt };
    __asm__ volatile("lidt %0" : : "m"(idtr));

    /* SSE for Linux programs (compiled code uses it freely): CR0.EM=0, MP=1; CR4.OSFXSR, OSXMMEXCPT */
    uint64_t cr0, cr4;
    __asm__ volatile("mov %%cr0, %0" : "=r"(cr0));
    __asm__ volatile("mov %%cr4, %0" : "=r"(cr4));
    cr0 = (cr0 & ~4ULL) | 2ULL;
    cr4 |= (1ULL << 9) | (1ULL << 10);
    __asm__ volatile("mov %0, %%cr0" : : "r"(cr0) : "memory");
    __asm__ volatile("mov %0, %%cr4" : : "r"(cr4) : "memory");
}

uint64_t KiSyscallKernelRsp;           /* read by syscall.S */

void HalSetKernelStack(uint64_t top)
{
    Tss.rsp[0] = top;
    KiSyscallKernelRsp = top;
}

/* ---- PIC / PIT ---------------------------------------------------------- */

static volatile uint64_t TickCount;
static HAL_IRQ_HANDLER IrqHandlers[16];

static void TimerIrq(void) { TickCount++; }

void HalInitInterrupts(void)
{
    outb(0x20, 0x11); outb(0xA0, 0x11);   /* ICW1: init, expect ICW4 */
    outb(0x21, 0x20); outb(0xA1, 0x28);   /* ICW2: vector offsets */
    outb(0x21, 0x04); outb(0xA1, 0x02);   /* ICW3: cascade on IRQ2 */
    outb(0x21, 0x01); outb(0xA1, 0x01);   /* ICW4: 8086 mode */
    outb(0x21, 0xFF); outb(0xA1, 0xFF);   /* mask everything */

    uint16_t div = 5966;                   /* 1193182 Hz / 5966 ~= 200 Hz: time comes from the TSC, the PIT only preempts */
    outb(0x43, 0x34);
    outb(0x40, div & 0xFF);
    outb(0x40, div >> 8);

    HalSetIrqHandler(0, TimerIrq);
}

void HalSetIrqHandler(int irq, HAL_IRQ_HANDLER h)
{
    if (irq < 0 || irq > 15) return;
    IrqHandlers[irq] = h;
    if (irq < 8) outb(0x21, inb(0x21) & ~(1 << irq));
    else {
        outb(0x21, inb(0x21) & ~(1 << 2));
        outb(0xA1, inb(0xA1) & ~(1 << (irq - 8)));
    }
}

bool HalIrqIsSpurious(int irq)
{
    if (irq == 7)  { outb(0x20, 0x0B); return !(inb(0x20) & 0x80); }
    if (irq == 15) {
        outb(0xA0, 0x0B);
        if (!(inb(0xA0) & 0x80)) { outb(0x20, 0x20); return true; }
    }
    return false;
}

void HalEndOfInterrupt(int irq)
{
    if (irq >= 8) outb(0xA0, 0x20);
    outb(0x20, 0x20);
}

void HalDispatchIrq(int irq)
{
    if (HalIrqIsSpurious(irq)) return;
    if (IrqHandlers[irq]) IrqHandlers[irq]();
    HalEndOfInterrupt(irq);
}

/*
 * Time base: the TSC, calibrated against PIT channel 2 (whose counter follows real time even
 * when a hypervisor delivers IRQ 0 late). IRQ 0 still drives scheduling, but never the clock.
 */
static uint64_t TscBoot, TscPerMs;

static inline uint64_t Rdtsc(void)
{
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}

void HalClockInit(void)
{
    uint8_t gate = inb(0x61) & 0xFC;
    outb(0x61, gate);                                   /* gate low, speaker off */
    outb(0x43, 0xB0);                                   /* channel 2, lobyte/hibyte, mode 0 */
    outb(0x42, 59659 & 0xFF);
    outb(0x42, 59659 >> 8);                             /* 59659 / 1193182 Hz = 50 ms */
    uint64_t t0 = Rdtsc();
    outb(0x61, gate | 1);                               /* gate high: start counting */
    for (int i = 0; i < 100000000 && !(inb(0x61) & 0x20); i++) { }
    uint64_t t1 = Rdtsc();
    outb(0x61, gate);
    TscPerMs = (t1 - t0) / 50;
    if (TscPerMs < 100000) TscPerMs = 2000000;          /* implausible: assume 2 GHz */
    TscBoot = Rdtsc();
}

uint64_t HalUptimeMs(void) { return TscPerMs ? (Rdtsc() - TscBoot) / TscPerMs : TickCount; }
uint64_t HalTicks(void) { return HalUptimeMs(); }       /* milliseconds */

void HalIdle(void) { __asm__ volatile("sti; hlt" : : : "memory"); }

void HalSleepMs(uint32_t ms)
{
    if (KeSchedStarted()) { KeSleepMs(ms); return; }
    uint64_t end = HalUptimeMs() + ms;
    while (HalUptimeMs() < end) HalIdle();
}

NORETURN void HalHalt(void)
{
    for (;;) __asm__ volatile("cli; hlt");
}

NORETURN void HalReboot(void)
{
    HalDisableInterrupts();
    for (int i = 0; i < 100000; i++) {
        if (!(inb(0x64) & 2)) break;
    }
    outb(0x64, 0xFE);                      /* pulse the reset line */
    DESC_PTR empty = { 0, 0 };
    __asm__ volatile("lidt %0; int3" : : "m"(empty));   /* triple fault */
    HalHalt();
}

NORETURN void HalShutdown(void)
{
    HalDisableInterrupts();
    outw(0x604, 0x2000);                   /* QEMU (i440fx / q35) ACPI */
    outw(0xB004, 0x2000);                  /* older QEMU / Bochs */
    outw(0x4004, 0x3400);                  /* VirtualBox */
    HalHalt();
}

void HalCpuBrand(char out[49])
{
    uint32_t r[12];
    uint32_t max;
    __asm__ volatile("cpuid" : "=a"(max) : "a"(0x80000000) : "ebx", "ecx", "edx");
    if (max < 0x80000004) { strlcpy(out, "unknown x86-64 CPU", 49); return; }
    for (uint32_t i = 0; i < 3; i++)
        __asm__ volatile("cpuid" : "=a"(r[i*4]), "=b"(r[i*4+1]), "=c"(r[i*4+2]), "=d"(r[i*4+3])
                                 : "a"(0x80000002 + i));
    memcpy(out, r, 48);
    out[48] = 0;
    char *p = out;
    while (*p == ' ') p++;
    if (p != out) memmove(out, p, strlen(p) + 1);
}

/* ---- RTC ---------------------------------------------------------------- */

static uint8_t Cmos(uint8_t reg) { outb(0x70, reg); return inb(0x71); }
static uint8_t Bcd(uint8_t v) { return (v & 0x0F) + (v >> 4) * 10; }

void HalReadRtc(HAL_TIME *t)
{
    for (int i = 0; i < 100000 && (Cmos(0x0A) & 0x80); i++) { }
    uint8_t sec = Cmos(0x00), min = Cmos(0x02), hour = Cmos(0x04);
    uint8_t day = Cmos(0x07), mon = Cmos(0x08), year = Cmos(0x09);
    uint8_t regb = Cmos(0x0B);
    bool pm = hour & 0x80;
    hour &= 0x7F;
    if (!(regb & 4)) {
        sec = Bcd(sec); min = Bcd(min); hour = Bcd(hour);
        day = Bcd(day); mon = Bcd(mon); year = Bcd(year);
    }
    if (!(regb & 2)) {                      /* 12-hour mode */
        hour %= 12;
        if (pm) hour += 12;
    }
    t->year = 2000 + year;
    t->month = mon; t->day = day;
    t->hour = hour; t->minute = min; t->second = sec;
}
