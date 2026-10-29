/* Ps: processes (address space + threads + handles), ELF loading, syscalls, IPC. */
#ifndef PROC_H
#define PROC_H

#include "types.h"
#include "sched.h"
#include "fs.h"

#define PROC_MAX        24
#define PROC_MAX_FDS    16
#define MQ_SIZE         64
#define MSG_DATA        56

/* user address-space layout */
#define USER_IMAGE_BASE 0x0000000000400000ULL
#define USER_HEAP_BASE  0x0000000010000000ULL
#define USER_MMAP_BASE  0x0000000040000000ULL
#define USER_STACK_TOP  0x00007FFFFFF00000ULL
#define USER_STACK_SIZE (256 * 1024)
#define USER_LIMIT      0x0000800000000000ULL

typedef struct MSG {                 /* 64 bytes */
    uint32_t from;
    uint32_t type;
    uint8_t  data[MSG_DATA];
} MSG;

typedef struct FD {
    bool     used;
    bool     is_dir;
    uint64_t off;
    char     path[VFS_PATH_MAX];
} FD;

typedef struct PROCESS {
    int       pid;
    char      name[24];
    bool      alive;
    int       exit_code;
    uint64_t  pml4_phys;
    uint64_t *pml4;
    THREAD   *thread;
    KEVENT    exit_event;
    KEVENT    msg_event;
    MSG       mq[MQ_SIZE];
    int       mq_head, mq_tail;
    FD        fds[PROC_MAX_FDS];
    uint64_t  brk;
    uint64_t  mmap_next;
    uint64_t  entry;
    char      args[128];
} PROCESS;

/* ---- scheduler hooks (sched.c) ---- */
uint64_t ProcCr3(const PROCESS *p);
void     ProcThreadExited(THREAD *t);
bool     ProcThreadBusy(const THREAD *t);

/* ---- virtual memory (vm.c) ---- */
#define VM_WRITE   0x2ULL
#define VM_USER    0x4ULL
#define VM_NOEXEC  (1ULL << 63)
#define VM_SHARED  (1ULL << 9)       /* software bit: frame owned elsewhere, never freed with the process */

uint64_t VmCreateSpace(uint64_t **virt_out);                 /* new PML4 with the kernel half shared */
bool     VmMap(uint64_t *pml4, uint64_t va, uint64_t phys, uint64_t flags);
void    *MmMapMmio(uint64_t phys, size_t bytes);
bool     VmMapAnon(uint64_t *pml4, uint64_t va, size_t pages, uint64_t flags);   /* zeroed fresh pages */
uint64_t VmTranslate(uint64_t *pml4, uint64_t va);           /* physical address or 0 */
void     VmDestroySpace(uint64_t *pml4, uint64_t pml4_phys);
bool     VmCopyToUser(PROCESS *p, uint64_t va, const void *src, size_t n);
bool     VmCopyFromUser(PROCESS *p, void *dst, uint64_t va, size_t n);
bool     VmUserStrcpy(PROCESS *p, char *dst, uint64_t va, size_t cap);
bool     VmHandlePageFault(uint64_t addr, uint64_t error, bool from_user);

/* ---- processes (proc.c) ---- */
PROCESS *ProcCurrent(void);                                   /* NULL in kernel threads */
PROCESS *ProcFind(int pid);
int      ProcSpawn(const char *path, const char *args, int parent, STATUS *err);
void     ProcExit(PROCESS *p, int code);
int      ProcCount(void);
PROCESS *ProcAt(int index);
STATUS   ElfLoad(PROCESS *p, const char *path);
void     ProcInit(void);

/* ---- syscalls (syscall.c / syscall.S) ---- */
void     SyscallInit(void);
int64_t  KiSyscall(uint64_t num, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5);
void     KiEnterUser(uint64_t entry, uint64_t user_rsp, uint64_t arg);
void     ProcReap(PROCESS *p);

/* ---- IPC ---- */
bool     MsgSend(int to_pid, const MSG *m);
bool     MsgRecv(PROCESS *p, MSG *out, uint32_t timeout_ms, bool block);

/* ---- shared memory (shm.c) ---- */
int      ShmCreate(size_t bytes);
uint64_t ShmMap(PROCESS *p, int id, size_t *size_out);
void     ShmFree(int id);

/* set by the kernel for the framebuffer syscalls */
typedef struct FB_INFO_USER { uint32_t width, height, pitch, bpp; } FB_INFO_USER;

#endif
