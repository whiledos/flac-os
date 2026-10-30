/* Ke: bugcheck - the fatal "STOP" screen. */
#include "ke.h"
#include "rtl.h"

static const char *const ExceptionNames[32] = {
    "#DE Divide Error", "#DB Debug", "NMI", "#BP Breakpoint", "#OF Overflow",
    "#BR Bound Range", "#UD Invalid Opcode", "#NM Device Not Available",
    "#DF Double Fault", "Coprocessor Overrun", "#TS Invalid TSS",
    "#NP Segment Not Present", "#SS Stack Fault", "#GP General Protection",
    "#PF Page Fault", "Reserved", "#MF x87 Fault", "#AC Alignment Check",
    "#MC Machine Check", "#XM SIMD Fault", "#VE Virtualization", "#CP Control Protection",
    "Reserved", "Reserved", "Reserved", "Reserved", "Reserved", "Reserved",
    "#HV Hypervisor Injection", "#VC VMM Communication", "#SX Security", "Reserved",
};

static const char *CodeName(uint32_t code)
{
    switch (code) {
    case BC_KERNEL_PANIC:        return "KERNEL_PANIC";
    case BC_CPU_EXCEPTION:       return "CPU_EXCEPTION";
    case BC_RUST_PANIC:          return "RUST_PANIC";
    case BC_INIT_FAILURE:        return "INIT_FAILURE";
    case BC_OUT_OF_MEMORY:       return "OUT_OF_MEMORY";
    case BC_MANUALLY_INITIATED:  return "MANUALLY_INITIATED_BUGCHECK";
    default:                     return "UNKNOWN";
    }
}

extern const char __kernel_start[], __kernel_end[];

static void Backtrace(uint64_t rbp)
{
    KePrint("\nCall trace:\n");
    for (int depth = 0; depth < 12; depth++) {
        if (rbp < (uint64_t)KiBootStack || rbp + 16 > (uint64_t)KiBootStackTop || (rbp & 7)) break;
        uint64_t ret = ((uint64_t *)rbp)[1];
        if (ret < (uint64_t)__kernel_start || ret >= (uint64_t)__kernel_end) break;
        KePrint("  [%016llx]\n", (unsigned long long)ret);
        rbp = ((uint64_t *)rbp)[0];
    }
}

NORETURN void KeBugCheck(uint32_t code, const char *msg, const TRAPFRAME *tf)
{
    HalDisableInterrupts();
    HalVgpuRelease();                                  /* show the firmware framebuffer again: that is where the panic text goes */
    HalFbSuspend(false);

    if (HalFbReady()) {
        HalFbSetColors(0xFFFFFF, 0x0A3A7A);
        HalFbClear();
    }

    KePrint("\n:( FlacOS has stopped to protect your system (kernel: static).\n\n");
    KePrint("*** STOP: 0x%08x (%s)\n", code, CodeName(code));
    if (msg) KePrint("    %s\n", msg);

    uint64_t rbp = (uint64_t)__builtin_frame_address(0);
    if (tf) {
        if (tf->vector < 32)
            KePrint("    Exception %llu: %s, error code 0x%llx\n",
                    (unsigned long long)tf->vector, ExceptionNames[tf->vector],
                    (unsigned long long)tf->error);
        KePrint("\n");
        KePrint("RIP=%016llx  RSP=%016llx  RFLAGS=%08llx\n",
                (unsigned long long)tf->rip, (unsigned long long)tf->rsp, (unsigned long long)tf->rflags);
        KePrint("RAX=%016llx  RBX=%016llx  RCX=%016llx\n",
                (unsigned long long)tf->rax, (unsigned long long)tf->rbx, (unsigned long long)tf->rcx);
        KePrint("RDX=%016llx  RSI=%016llx  RDI=%016llx\n",
                (unsigned long long)tf->rdx, (unsigned long long)tf->rsi, (unsigned long long)tf->rdi);
        KePrint("RBP=%016llx  CR2=%016llx  CR3=%016llx\n",
                (unsigned long long)tf->rbp, (unsigned long long)HalReadCr2(), (unsigned long long)HalReadCr3());
        if (tf->rsp >= 0xFFFF800000000000ULL) {           /* dump the top of the faulting stack */
            const uint64_t *sp = (const uint64_t *)tf->rsp;
            KePrint("STACK: %016llx %016llx %016llx %016llx %016llx\n", (unsigned long long)sp[0], (unsigned long long)sp[1],
                    (unsigned long long)sp[2], (unsigned long long)sp[3], (unsigned long long)sp[4]);
        }
        rbp = tf->rbp;
        if (tf->rip >= (uint64_t)__kernel_start && tf->rip < (uint64_t)__kernel_end)
            KePrint("\nFaulting instruction is inside static.sys (+0x%llx)\n",
                    (unsigned long long)(tf->rip - (uint64_t)__kernel_start));
    }
    Backtrace(rbp);

    KePrint("\nThe system has been halted. Press any key to restart.\n");
    for (;;) {
        if (HalKbdPoll() >= 0 || HalSerialGetc() >= 0) HalReboot();
        __asm__ volatile("pause");
    }
}

NORETURN void KeRustPanic(const char *msg, size_t len)
{
    char tmp[200];
    if (len >= sizeof(tmp)) len = sizeof(tmp) - 1;
    memcpy(tmp, msg, len);
    tmp[len] = 0;
    KeBugCheck(BC_RUST_PANIC, tmp, 0);
}
