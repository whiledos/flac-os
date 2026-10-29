/*
 * Ke scheduler: kernel threads, sleeping and events.
 *
 * Single CPU. The kernel itself is non-preemptive: a thread runs until it blocks
 * (sleep / wait / yield) or exits. Only ring-3 code is preempted by the timer.
 * That keeps every kernel data structure free of locks.
 */
#ifndef SCHED_H
#define SCHED_H

#include "types.h"

typedef enum THREAD_STATE {
    TS_FREE = 0, TS_READY, TS_RUNNING, TS_SLEEPING, TS_BLOCKED, TS_ZOMBIE,
} THREAD_STATE;

struct PROCESS;

typedef struct THREAD {
    uint64_t        rsp;            /* saved kernel stack pointer - must stay first (switch.S) */
    uint8_t        *kstack;
    uint64_t        kstack_top;
    THREAD_STATE    state;
    uint64_t        wake_tick;      /* 0 = no timeout */
    void           *wait_obj;
    bool            timed_out;
    int             id;
    char            name[24];
    struct PROCESS *proc;           /* NULL for pure kernel threads */
    void          (*entry)(void *);
    void           *arg;
    int             exit_code;
} THREAD;

typedef struct KEVENT {
    volatile bool signaled;
    bool          auto_reset;       /* cleared by the waiter that consumes it */
} KEVENT;

void     KeSchedInit(void);
THREAD  *KeCurrentThread(void);
THREAD  *KeCreateThread(const char *name, void (*fn)(void *), void *arg, struct PROCESS *proc);
void     KeYield(void);
void     KeSleepMs(uint32_t ms);
/* Returns true if signalled, false on timeout. timeout_ms == 0 waits forever. */
bool     KeWaitEvent(KEVENT *ev, uint32_t timeout_ms);
void     KeSetEvent(KEVENT *ev);
void     KeClearEvent(KEVENT *ev);
NORETURN void KeExitThread(int code);
NORETURN void KeIdleLoop(void);
void     KeSchedule(void);          /* interrupts must be disabled */
void     KeTimerTick(void);         /* from the IRQ0 path, after the tick count moved */
int      KeThreadCount(void);
THREAD  *KeThreadAt(int index);
bool     KeSchedStarted(void);
void     KeAfterIrq(bool from_user);   /* preempts ring-3 code at the end of an interrupt */
extern uint64_t KeKernelCr3;

void KiSwitchContext(uint64_t *old_rsp, uint64_t new_rsp);   /* switch.S */

#endif
