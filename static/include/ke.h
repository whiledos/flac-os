/* Ke - kernel core: boot info, diagnostics output, bugchecks. */
#ifndef KE_H
#define KE_H

#include "types.h"
#include "hal.h"

typedef struct KE_BOOT_INFO {
    uint64_t    hhdm_offset;
    uint64_t    kernel_phys_base;
    uint64_t    kernel_virt_base;
    uint32_t    firmware;           /* 0 = BIOS, 1 = EFI32, 2 = EFI64 */
    int64_t     boot_unix_time;
    uint64_t    rsdp;
    char        loader[64];
    bool        has_fb;
    HAL_FB_INFO fb;
} KE_BOOT_INFO;

extern KE_BOOT_INFO KeBoot;

/* Bugcheck codes (the "STOP" codes of this system). */
#define BC_KERNEL_PANIC     0x00000001
#define BC_CPU_EXCEPTION    0x00000002
#define BC_RUST_PANIC       0x00000003
#define BC_INIT_FAILURE     0x00000004
#define BC_OUT_OF_MEMORY    0x00000005
#define BC_MANUALLY_INITIATED 0x000000E2

void KeDebugWrite(const char *s, size_t n);       /* serial + screen + log */
void KePrint(const char *fmt, ...) PRINTF_FMT(1, 2);
void KeLog(const char *subsystem, const char *fmt, ...) PRINTF_FMT(2, 3);
size_t KeReadLog(char *buf, size_t cap);           /* copies the log tail */

NORETURN void KeBugCheck(uint32_t code, const char *msg, const TRAPFRAME *tf);
NORETURN void KeRustPanic(const char *msg, size_t len);

void KiTrapDispatch(TRAPFRAME *tf);                /* called from isr.S */
void KiInitializeSystem(void);                     /* called from entry.S */

#define KE_ASSERT(c) do { if (!(c)) KeBugCheck(BC_KERNEL_PANIC, "assertion failed: " #c, 0); } while (0)

#endif
