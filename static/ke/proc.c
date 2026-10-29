/* Ps: process table, lifetime, IPC mailboxes, shared memory. */
#include "proc.h"
#include "ke.h"
#include "mm.h"
#include "rtl.h"
#include "net.h"

static PROCESS *Procs[PROC_MAX];
static int NextPid = 1;

void ProcInit(void) { memset(Procs, 0, sizeof(Procs)); }

uint64_t ProcCr3(const PROCESS *p) { return p->pml4_phys; }
void ProcThreadExited(THREAD *t) { (void)t; }
bool ProcThreadBusy(const THREAD *t) { (void)t; return false; }

PROCESS *ProcCurrent(void)
{
    THREAD *t = KeCurrentThread();
    return t ? t->proc : 0;
}

PROCESS *ProcFind(int pid)
{
    for (int i = 0; i < PROC_MAX; i++) if (Procs[i] && Procs[i]->pid == pid) return Procs[i];
    return 0;
}

int ProcCount(void)
{
    int n = 0;
    for (int i = 0; i < PROC_MAX; i++) if (Procs[i] && Procs[i]->alive) n++;
    return n;
}

PROCESS *ProcAt(int index)
{
    int n = 0;
    for (int i = 0; i < PROC_MAX; i++) {
        if (!Procs[i]) continue;
        if (n++ == index) return Procs[i];
    }
    return 0;
}

static void ProcFree(PROCESS *p)
{
    for (int i = 0; i < PROC_MAX; i++) if (Procs[i] == p) Procs[i] = 0;
    LinuxFree(p);
    ExFreePool(p);
}

void ProcReap(PROCESS *p) { if (p && !p->alive) ProcFree(p); }

static void UserMain(void *arg)
{
    PROCESS *p = arg;
    if (p->linux_abi) KiEnterUser(p->entry, p->user_sp, 0);
    else KiEnterUser(p->entry, USER_STACK_TOP - 1024, USER_STACK_TOP - 512);
}

static const char *BaseName(const char *path)
{
    const char *s = strrchr(path, '/');
    return s ? s + 1 : path;
}

int ProcSpawn(const char *path, const char *args, int parent, STATUS *err)
{
    (void)parent;
    STATUS dummy;
    if (!err) err = &dummy;

    int slot = -1;
    for (int i = 0; i < PROC_MAX && slot < 0; i++) if (!Procs[i]) slot = i;
    if (slot < 0) {                                         /* recycle an unreaped zombie */
        for (int i = 0; i < PROC_MAX; i++)
            if (Procs[i] && !Procs[i]->alive) { ProcFree(Procs[i]); slot = i; break; }
    }
    if (slot < 0) { *err = ST_NO_MEMORY; return -1; }

    PROCESS *p = ExAllocateZeroPool(sizeof(PROCESS));
    if (!p) { *err = ST_NO_MEMORY; return -1; }
    p->pid = NextPid++;
    strlcpy(p->name, BaseName(path), sizeof(p->name));
    strlcpy(p->exe, path, sizeof(p->exe));
    if (args) strlcpy(p->args, args, sizeof(p->args));
    p->msg_event.auto_reset = true;
    p->mmap_next = USER_MMAP_BASE;
    p->pml4_phys = VmCreateSpace(&p->pml4);
    if (!p->pml4_phys) { ExFreePool(p); *err = ST_NO_MEMORY; return -1; }

    STATUS st = ElfLoad(p, path);
    if (ST_SUCCESS(st) &&
        !VmMapAnon(p->pml4, USER_STACK_TOP - USER_STACK_SIZE, USER_STACK_SIZE / PAGE_SIZE, VM_WRITE | VM_NOEXEC))
        st = ST_NO_MEMORY;
    if (ST_SUCCESS(st)) {
        if (p->linux_abi) {
            if (!LinuxPrepareStack(p)) st = ST_NO_MEMORY;
        } else {
            char a[128];
            strlcpy(a, p->args, sizeof(a));
            VmCopyToUser(p, USER_STACK_TOP - 512, a, strlen(a) + 1);
        }
    }
    if (!ST_SUCCESS(st)) {
        VmDestroySpace(p->pml4, p->pml4_phys);
        LinuxFree(p);
        ExFreePool(p);
        *err = st;
        return -1;
    }

    p->alive = true;
    Procs[slot] = p;
    p->thread = KeCreateThread(p->name, UserMain, p, p);
    if (!p->thread) {
        p->alive = false;
        VmDestroySpace(p->pml4, p->pml4_phys);
        p->pml4 = 0; p->pml4_phys = 0;
        *err = ST_NO_MEMORY;
        return -1;
    }
    KeLog("ps", "pid %d: %s started", p->pid, p->name);
    return p->pid;
}

void ProcExit(PROCESS *p, int code)
{
    if (!p->alive) return;
    HalDisableInterrupts();
    p->alive = false;
    p->exit_code = code;
    __asm__ volatile("mov %0, %%cr3" : : "r"(KeKernelCr3) : "memory");
    SockCloseOwner(p->pid);
    VmDestroySpace(p->pml4, p->pml4_phys);
    p->pml4 = 0;
    p->pml4_phys = 0;
    KeLog("ps", "pid %d: %s exited (%d)", p->pid, p->name, code);
    KeSetEvent(&p->exit_event);
}

/* ---- IPC ------------------------------------------------------------------------------------- */

bool MsgSend(int to_pid, const MSG *m)
{
    PROCESS *p = ProcFind(to_pid);
    if (!p || !p->alive) return false;
    int next = (p->mq_head + 1) % MQ_SIZE;
    if (next == p->mq_tail) return false;
    p->mq[p->mq_head] = *m;
    p->mq_head = next;
    KeSetEvent(&p->msg_event);
    KeSetEvent(&HalInputEvent);          /* wakes a process blocked in SYS_INPUT (the window manager) */
    return true;
}

bool MsgRecv(PROCESS *p, MSG *out, uint32_t timeout_ms, bool block)
{
    for (;;) {
        if (p->mq_head != p->mq_tail) {
            *out = p->mq[p->mq_tail];
            p->mq_tail = (p->mq_tail + 1) % MQ_SIZE;
            return true;
        }
        if (!block) return false;
        if (!KeWaitEvent(&p->msg_event, timeout_ms)) return false;
    }
}

/* ---- shared memory ------------------------------------------------------------------------------ */

#define SHM_MAX 48
static struct { bool used; uint64_t phys; size_t pages; } Shm[SHM_MAX];

int ShmCreate(size_t bytes)
{
    size_t pages = (bytes + PAGE_SIZE - 1) / PAGE_SIZE;
    if (!pages) return -1;
    for (int i = 0; i < SHM_MAX; i++) {
        if (Shm[i].used) continue;
        uint64_t phys = MmAllocPages(pages);
        if (!phys) return -1;
        memset(MmPhysToVirt(phys), 0, pages * PAGE_SIZE);
        Shm[i].used = true; Shm[i].phys = phys; Shm[i].pages = pages;
        return i;
    }
    return -1;
}

uint64_t ShmMap(PROCESS *p, int id, size_t *size_out)
{
    if (id < 0 || id >= SHM_MAX || !Shm[id].used) return 0;
    uint64_t va = p->mmap_next;
    for (size_t i = 0; i < Shm[id].pages; i++)
        if (!VmMap(p->pml4, va + i * PAGE_SIZE, Shm[id].phys + i * PAGE_SIZE, VM_USER | VM_WRITE | VM_NOEXEC | VM_SHARED)) return 0;
    p->mmap_next += Shm[id].pages * PAGE_SIZE + PAGE_SIZE;     /* guard page */
    if (size_out) *size_out = Shm[id].pages * PAGE_SIZE;
    return va;
}

void ShmFree(int id)
{
    if (id < 0 || id >= SHM_MAX || !Shm[id].used) return;
    MmFreePages(Shm[id].phys, Shm[id].pages);
    Shm[id].used = false;
}
