/* Ke: trap dispatch - CPU exceptions, page faults, IRQs, preemption of ring-3 code. */
#include "ke.h"
#include "proc.h"

void KiTrapDispatch(TRAPFRAME *tf)
{
    bool user = (tf->cs & 3) != 0;

    if (tf->vector < 32) {
        if (tf->vector == 14 && VmHandlePageFault(HalReadCr2(), tf->error, user)) return;
        if (user) {
            PROCESS *p = ProcCurrent();
            KePrint("\x1b[91m[%s] pid %d: %s at rip=%llx addr=%llx - terminated\x1b[0m\n", p ? p->name : "?", p ? p->pid : -1,
                    tf->vector == 14 ? "page fault" : "CPU exception", (unsigned long long)tf->rip,
                    (unsigned long long)HalReadCr2());
            HalEnableInterrupts();
            if (p) ProcExit(p, 139);
            KeExitThread(139);
        }
        KeBugCheck(BC_CPU_EXCEPTION, 0, tf);
    }

    HalDispatchIrq((int)tf->vector - 32);
    if (tf->vector == 32) KeAfterIrq(user);
}
