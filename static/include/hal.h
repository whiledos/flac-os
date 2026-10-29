/*
 * Hal - hardware abstraction layer (x86-64).
 * Everything that touches ports, interrupts, the framebuffer, PS/2, the UART,
 * the PIT and the RTC lives below this line; the rest of the kernel does not
 * execute I/O instructions directly.
 */
#ifndef HAL_H
#define HAL_H

#include "types.h"
#include "sched.h"

/* ---- port I/O ---------------------------------------------------------- */
static inline void outb(uint16_t p, uint8_t v) { __asm__ volatile("outb %0, %1" : : "a"(v), "Nd"(p)); }
static inline void outw(uint16_t p, uint16_t v) { __asm__ volatile("outw %0, %1" : : "a"(v), "Nd"(p)); }
static inline void outl(uint16_t p, uint32_t v) { __asm__ volatile("outl %0, %1" : : "a"(v), "Nd"(p)); }
static inline uint8_t  inb(uint16_t p) { uint8_t v;  __asm__ volatile("inb %1, %0" : "=a"(v) : "Nd"(p)); return v; }
static inline uint16_t inw(uint16_t p) { uint16_t v; __asm__ volatile("inw %1, %0" : "=a"(v) : "Nd"(p)); return v; }
static inline uint32_t inl(uint16_t p) { uint32_t v; __asm__ volatile("inl %1, %0" : "=a"(v) : "Nd"(p)); return v; }
static inline void insw(uint16_t port, void *addr, size_t cnt)
{ __asm__ volatile("rep insw" : "+D"(addr), "+c"(cnt) : "d"(port) : "memory"); }
static inline void outsw(uint16_t port, const void *addr, size_t cnt)
{ __asm__ volatile("rep outsw" : "+S"(addr), "+c"(cnt) : "d"(port) : "memory"); }

static inline void HalDisableInterrupts(void) { __asm__ volatile("cli" : : : "memory"); }
static inline void HalEnableInterrupts(void)  { __asm__ volatile("sti" : : : "memory"); }
static inline uint64_t HalReadCr2(void) { uint64_t v; __asm__ volatile("mov %%cr2, %0" : "=r"(v)); return v; }
static inline uint64_t HalReadCr3(void) { uint64_t v; __asm__ volatile("mov %%cr3, %0" : "=r"(v)); return v; }

/* ---- CPU, interrupts, timer ------------------------------------------- */
typedef struct TRAPFRAME {
    uint64_t r15, r14, r13, r12, r11, r10, r9, r8;
    uint64_t rbp, rdi, rsi, rdx, rcx, rbx, rax;
    uint64_t vector, error;
    uint64_t rip, cs, rflags, rsp, ss;
} TRAPFRAME;

typedef void (*HAL_IRQ_HANDLER)(void);

void     HalInitCpu(void);                 /* GDT, TSS, IDT */
void     HalInitInterrupts(void);          /* PIC remap, PIT @ 1000 Hz (scheduling tick) */
void     HalClockInit(void);               /* TSC time base, calibrated against the PIT */
void     HalSetIrqHandler(int irq, HAL_IRQ_HANDLER h);
void     HalEndOfInterrupt(int irq);
void     HalDispatchIrq(int irq);
bool     HalIrqIsSpurious(int irq);
uint64_t HalTicks(void);                   /* 1000 Hz tick counter (1 tick = 1 ms) */
uint64_t HalUptimeMs(void);
void     HalSleepMs(uint32_t ms);
void     HalIdle(void);                    /* enable interrupts + hlt */
void     HalCpuBrand(char out[49]);
NORETURN void HalHalt(void);
NORETURN void HalReboot(void);
NORETURN void HalShutdown(void);

extern uint8_t KiBootStack[];
extern uint8_t KiBootStackTop[];

/* ---- UART (COM1) ------------------------------------------------------- */
void HalSerialInit(void);
void HalSerialPutc(char c);
int  HalSerialGetc(void);                  /* key code or -1 */

/* ---- keyboard ---------------------------------------------------------- */
#define KEY_UP      0x101
#define KEY_DOWN    0x102
#define KEY_LEFT    0x103
#define KEY_RIGHT   0x104
#define KEY_HOME    0x105
#define KEY_END     0x106
#define KEY_DELETE  0x107
#define KEY_PGUP    0x108
#define KEY_PGDN    0x109
#define KEY_SUPER   0x10A
#define KEY_F1      0x110                  /* F1..F12 = 0x110..0x11B */
#define KEY_F11     (KEY_F1 + 10)
#define KEY_F12     (KEY_F1 + 11)

#define HAL_MOD_SHIFT 1
#define HAL_MOD_CTRL  2
#define HAL_MOD_ALT   4
#define HAL_MOD_SUPER 8

typedef struct HAL_MOUSE_EVENT {
    int16_t  dx, dy;                       /* relative: dy positive = down */
    int8_t   wheel;
    uint8_t  buttons;                      /* bit0 left, bit1 right, bit2 middle */
    bool     absolute;                     /* VMMouse: ax/ay hold the position, 0..65535 */
    uint16_t ax, ay;
} HAL_MOUSE_EVENT;

extern KEVENT HalInputEvent;               /* signalled on any key / mouse byte */
void HalInputInit(void);                   /* i8042: keyboard + mouse, IRQ 1 and 12 */
int  HalKbdPoll(void);                     /* key code or -1 */
int  HalKbdPollEx(uint32_t *mods);         /* key code or -1, plus HAL_MOD_* */
bool HalMousePoll(HAL_MOUSE_EVENT *out);
void HalSetKernelStack(uint64_t top);      /* TSS.rsp0 + syscall entry stack */

/* ---- framebuffer text console ----------------------------------------- */
typedef struct HAL_FB_INFO {
    void    *addr;
    uint32_t width, height, pitch;
    uint8_t  bpp;
    uint8_t  red_shift, green_shift, blue_shift;
} HAL_FB_INFO;

bool     HalFbInit(const HAL_FB_INFO *info);
bool     HalFbReady(void);
void     HalFbWrite(const char *s, size_t n);
void     HalFbClear(void);
void     HalFbSuspend(bool suspended);           /* a GUI owns the screen: ignore text output */
void     HalFbSetColors(uint32_t fg_rgb, uint32_t bg_rgb);
void     HalFbShowCursor(bool on);
uint32_t HalFbCols(void);
uint32_t HalFbRows(void);
uint32_t HalFbWidth(void);
uint32_t HalFbHeight(void);

/* ---- PCI ---------------------------------------------------------------- */
typedef struct HAL_PCI_DEV {
    uint8_t  bus, dev, fn, class_code, subclass, prog_if, irq;
    uint16_t vendor, device;
    uint32_t bar0, bar1;
    char     name[40];
} HAL_PCI_DEV;

void HalPciInit(void);
int  HalPciCount(void);
const HAL_PCI_DEV *HalPciAt(int index);
void HalPciEnableBusMaster(const HAL_PCI_DEV *d);              /* I/O + memory decode + DMA */
/* ---- audio (AC97) ----------------------------------------------------- */
bool HalAudioInit(void);
bool HalAudioPresent(void);
int  HalAudioRate(void);                                         /* sample rate of the output stream (48000) */
int  HalAudioVolume(void);
void HalAudioSetVolume(int pct);                                 /* 0..100 */
long HalAudioWrite(const void *pcm, size_t bytes);               /* 16-bit stereo PCM at HalAudioRate(); blocks while the ring is full */
void HalAudioDrain(void);
void HalAudioStop(void);
long HalAudioPlayPcm(const void *data, size_t frames, int rate, int channels, int bits);   /* converts to 48 kHz stereo */
int  HalAudioSine(unsigned phase);                               /* phase 0..1023 = one period */
uint64_t HalRandom64(void);                                     /* RDTSC / RDRAND mixed entropy */

/* ---- Bochs VGA (video mode setting) --------------------------------------- */
uint32_t HalPciCfgRead(const HAL_PCI_DEV *d, int off);          /* 32-bit PCI configuration read */

/* virtio-gpu: guest-driven display updates (hal/vgpu.c) */
bool     HalVgpuInit(uint32_t width, uint32_t height);
bool     HalVgpuActive(void);
uint32_t HalVgpuWidth(void);
uint32_t HalVgpuHeight(void);
uint64_t HalVgpuBackingPhys(void);
size_t   HalVgpuBackingBytes(void);
void     HalVgpuFlush(uint32_t x, uint32_t y, uint32_t w, uint32_t h);
bool     HalVgpuSetMode(uint32_t width, uint32_t height);
void     HalVgpuRelease(void);                  /* detach the scan-out: the firmware framebuffer (kernel console, panic screen) is visible again */
uint32_t HalVgpuBenchmark(uint32_t ms);

void HalBgaInit(void);
bool HalBgaPresent(void);
void HalBgaMaxMode(uint16_t *w, uint16_t *h);
bool HalBgaSetMode(uint32_t w, uint32_t h);

/* ---- VMMouse (absolute pointer through the VMware backdoor) ------------------ */
bool HalVmmouseActive(void);

/* ---- real-time clock --------------------------------------------------- */
typedef struct HAL_TIME {
    uint16_t year;
    uint8_t  month, day, hour, minute, second;
} HAL_TIME;

void HalReadRtc(HAL_TIME *t);

#endif
