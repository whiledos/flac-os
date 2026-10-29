/* Ke: round-robin scheduler over kernel threads. See sched.h for the model. */
#include "sched.h"
#include "ke.h"
#include "mm.h"
#include "rtl.h"
#include "proc.h"

#define MAX_THREADS 48
#define KSTACK_SIZE (128 * 1024)    /* the zsh interpreter runs on these stacks */

static THREAD Threads[MAX_THREADS];
static THREAD *Current;
static int NextId = 1;
static bool Started;
uint64_t KeKernelCr3;

THREAD *KeCurrentThread(void) { return Current; }
bool KeSchedStarted(void) { return Started; }
int KeThreadCount(void) { return MAX_THREADS; }
THREAD *KeThreadAt(int i) { return i >= 0 && i < MAX_THREADS && Threads[i].state != TS_FREE ? &Threads[i] : 0; }

void KeSchedInit(void)
{
    KeKernelCr3 = HalReadCr3();
    THREAD *idle = &Threads[0];
    memset(idle, 0, sizeof(*idle));
    idle->state = TS_RUNNING;
    idle->id = 0;
    strlcpy(idle->name, "idle", sizeof(idle->name));
    idle->kstack_top = (uint64_t)KiBootStackTop;
    Current = idle;
    Started = true;
}

static void ThreadStart(void)
{
    THREAD *t = Current;
    t->entry(t->arg);
    KeExitThread(0);
}

THREAD *KeCreateThread(const char *name, void (*fn)(void *), void *arg, struct PROCESS *proc)
{
    uint64_t flags;
    __asm__ volatile("pushfq; popq %0; cli" : "=r"(flags) : : "memory");

    THREAD *t = 0;
    for (int i = 1; i < MAX_THREADS; i++) if (Threads[i].state == TS_FREE) { t = &Threads[i]; break; }
    uint8_t *stack = t ? ExAllocatePool(KSTACK_SIZE) : 0;
    if (!t || !stack) {
        if (flags & 0x200) HalEnableInterrupts();
        return 0;
    }
    memset(t, 0, sizeof(*t));
    t->kstack = stack;
    t->kstack_top = (uint64_t)stack + KSTACK_SIZE;
    t->id = NextId++;
    t->proc = proc;
    t->entry = fn;
    t->arg = arg;
    strlcpy(t->name, name, sizeof(t->name));

    uint64_t *sp = (uint64_t *)t->kstack_top;
    *--sp = 0;                          /* alignment dummy */
    *--sp = (uint64_t)ThreadStart;      /* 'ret' target */
    *--sp = 0x202;                      /* rflags: IF set */
    for (int i = 0; i < 6; i++) *--sp = 0;   /* rbp rbx r12 r13 r14 r15 */
    t->rsp = (uint64_t)sp;
    t->state = TS_READY;

    if (flags & 0x200) HalEnableInterrupts();
    return t;
}

static void WakeSleepers(void)
{
    uint64_t now = HalTicks();
    for (int i = 0; i < MAX_THREADS; i++) {
        THREAD *t = &Threads[i];
        if ((t->state == TS_SLEEPING || t->state == TS_BLOCKED) && t->wake_tick && now >= t->wake_tick) {
            t->timed_out = t->state == TS_BLOCKED;
            t->wake_tick = 0;
            t->state = TS_READY;
        }
    }
}

void KeSchedule(void)
{
    WakeSleepers();

    THREAD *prev = Current, *next = 0;
    int start = (int)(prev - Threads);
    for (int k = 1; k <= MAX_THREADS; k++) {
        THREAD *t = &Threads[(start + k) % MAX_THREADS];
        if (t != &Threads[0] && t->state == TS_READY) { next = t; break; }
    }
    if (!next) {
        if (prev->state == TS_RUNNING) return;      /* nothing else to run */
        next = &Threads[0];                         /* idle */
        if (next == prev) return;
    }
    if (next == prev) { prev->state = TS_RUNNING; return; }

    if (prev->state == TS_RUNNING) prev->state = TS_READY;
    next->state = TS_RUNNING;
    Current = next;

    HalSetKernelStack(next->kstack_top);
    uint64_t cr3 = next->proc ? ProcCr3(next->proc) : KeKernelCr3;
    if (cr3 != HalReadCr3()) __asm__ volatile("mov %0, %%cr3" : : "r"(cr3) : "memory");

    LinuxContextSwitch(prev, next);
    KiSwitchContext(&prev->rsp, next->rsp);
}

void KeYield(void)
{
    uint64_t flags;
    __asm__ volatile("pushfq; popq %0; cli" : "=r"(flags) : : "memory");
    KeSchedule();
    if (flags & 0x200) HalEnableInterrupts();
}

void KeSleepMs(uint32_t ms)
{
    uint64_t flags;
    __asm__ volatile("pushfq; popq %0; cli" : "=r"(flags) : : "memory");
    Current->wake_tick = HalTicks() + ms + 1;
    Current->state = TS_SLEEPING;
    KeSchedule();
    if (flags & 0x200) HalEnableInterrupts();
}

bool KeWaitEvent(KEVENT *ev, uint32_t timeout_ms)
{
    uint64_t flags;
    __asm__ volatile("pushfq; popq %0; cli" : "=r"(flags) : : "memory");
    bool ok = true;
    uint64_t deadline = timeout_ms ? HalTicks() + timeout_ms + 1 : 0;

    while (!ev->signaled) {
        if (deadline && HalTicks() >= deadline) { ok = false; break; }
        Current->state = TS_BLOCKED;
        Current->wait_obj = ev;
        Current->wake_tick = deadline;
        Current->timed_out = false;
        KeSchedule();
        Current->wait_obj = 0;
    }
    if (ok && ev->auto_reset) ev->signaled = false;
    if (flags & 0x200) HalEnableInterrupts();
    return ok;
}

void KeSetEvent(KEVENT *ev)
{
    uint64_t flags;
    __asm__ volatile("pushfq; popq %0; cli" : "=r"(flags) : : "memory");
    ev->signaled = true;
    for (int i = 0; i < MAX_THREADS; i++) {
        THREAD *t = &Threads[i];
        if (t->state == TS_BLOCKED && t->wait_obj == ev) { t->wake_tick = 0; t->state = TS_READY; }
    }
    if (flags & 0x200) HalEnableInterrupts();
}

void KeClearEvent(KEVENT *ev) { ev->signaled = false; }

NORETURN void KeExitThread(int code)
{
    HalDisableInterrupts();
    Current->exit_code = code;
    Current->state = TS_ZOMBIE;
    ProcThreadExited(Current);
    KeSchedule();
    HalHalt();
}

/* Preempt only ring-3 code; the kernel yields cooperatively. */
void KeAfterIrq(bool from_user)
{
    static int slice;
    if (!Started || !from_user) return;
    if (++slice < 1) return;                     /* one 5 ms slice per PIT tick (200 Hz) */
    slice = 0;
    if (Current->state == TS_RUNNING) Current->state = TS_READY;
    KeSchedule();
}

static void ReapZombies(void)
{
    for (int i = 1; i < MAX_THREADS; i++) {
        THREAD *t = &Threads[i];
        if (t->state == TS_ZOMBIE && t != Current && !ProcThreadBusy(t)) {
            ExFreePool(t->kstack);
            t->state = TS_FREE;
        }
    }
}

/* Earliest wake-up time (ms) of any sleeping or waiting thread, 0 if none. */
static uint64_t NextDeadline(void)
{
    uint64_t best = 0;
    for (int i = 0; i < MAX_THREADS; i++) {
        THREAD *t = &Threads[i];
        if ((t->state == TS_SLEEPING || t->state == TS_BLOCKED) && t->wake_tick && (!best || t->wake_tick < best)) best = t->wake_tick;
    }
    return best;
}

/*
 * Idle: halt until the next interrupt - unless a thread is due within a few milliseconds. Hosts such as
 * Windows deliver the emulated PIT in ~15.6 ms steps, so halting would stretch every short sleep (animation
 * frames, 1 ms waits) to 16 ms and make the desktop feel like 10-60 Hz. Near a deadline we poll the TSC clock
 * instead (interrupts stay enabled, so input is still handled immediately).
 */
NORETURN void KeIdleLoop(void)
{
    for (;;) {
        HalDisableInterrupts();
        KeSchedule();
        ReapZombies();
        uint64_t nd = NextDeadline();
        if (nd && nd <= HalTicks() + 17) {
            HalEnableInterrupts();
            for (int i = 0; i < 64; i++) __asm__ volatile("pause" : : : "memory");
            continue;
        }
        __asm__ volatile("sti; hlt" : : : "memory");
    }
}
