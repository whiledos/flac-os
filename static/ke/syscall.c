/* Ps: system call dispatcher (see abi.h for the numbers and structures). */
#include "proc.h"
#include "abi.h"
#include "ke.h"
#include "mm.h"
#include "ob.h"
#include "io.h"
#include "rtl.h"
#include "shell.h"
#include "net.h"
#include "users.h"

extern void KiSyscallEntry(void);

static void Wrmsr(uint32_t msr, uint64_t v)
{
    __asm__ volatile("wrmsr" : : "c"(msr), "a"((uint32_t)v), "d"((uint32_t)(v >> 32)));
}

static uint64_t Rdmsr(uint32_t msr)
{
    uint32_t lo, hi;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return ((uint64_t)hi << 32) | lo;
}

void SyscallInit(void)
{
    Wrmsr(0xC0000080, Rdmsr(0xC0000080) | 1 | (1u << 11));          /* EFER.SCE | NXE */
    /* STAR: sysret base 0x13 (0x10 | RPL 3: real CPUs do not OR the RPL in) -> SS = 0x1B, CS = 0x23; syscall CS = 0x08 */
    Wrmsr(0xC0000081, (0x13ULL << 48) | (0x08ULL << 32));
    Wrmsr(0xC0000082, (uint64_t)KiSyscallEntry);                    /* LSTAR */
    Wrmsr(0xC0000084, 0x200 | 0x100 | 0x400);                       /* FMASK: IF, TF, DF */
}

#define E(st) ((int64_t)(st))

static FD *GetFd(PROCESS *p, int64_t fd)
{
    if (fd < 3 || fd >= 3 + PROC_MAX_FDS) return 0;
    FD *f = &p->fds[fd - 3];
    return f->used ? f : 0;
}

static bool UserPath(PROCESS *p, uint64_t uva, char *abs)
{
    char raw[VFS_PATH_MAX];
    if (!VmUserStrcpy(p, raw, uva, sizeof(raw))) return false;
    return ST_SUCCESS(ShResolve(raw, abs));
}

typedef struct RD_STATE { int idx, want; ABI_DIRENT out; bool found; } RD_STATE;

static int32_t ReaddirCb(void *ctx, const FILE_INFO *fi, const char *name)
{
    RD_STATE *s = ctx;
    if (!strcmp(name, ".") || !strcmp(name, "..")) return 0;
    if (s->idx++ != s->want) return 0;
    s->out.size = fi->size; s->out.attr = fi->attr; s->out.date = fi->date; s->out.time = fi->time;
    strlcpy(s->out.name, name, sizeof(s->out.name));
    s->found = true;
    return 1;
}

static bool InputPoll(PROCESS *p, uint64_t uout, uint32_t *deadline_ms_left)
{
    (void)deadline_ms_left;
    ABI_INPUT in;
    memset(&in, 0, sizeof(in));
    uint32_t mods;
    int k = HalKbdPollEx(&mods);
    if (k < 0) {
        k = HalSerialGetc();                 /* serial console doubles as a keyboard */
        mods = 0;
    }
    if (k >= 0) {
        in.type = ABI_INPUT_KEY; in.code = k; in.mods = mods;
        return VmCopyToUser(p, uout, &in, sizeof(in)) || true;
    }
    HAL_MOUSE_EVENT m;
    if (HalMousePoll(&m)) {
        in.type = ABI_INPUT_MOUSE; in.dx = m.dx; in.dy = m.dy; in.wheel = m.wheel; in.buttons = m.buttons;
        if (m.absolute) {                        /* VMMouse: scale 0..65535 to the screen; bit 8 marks "absolute" */
            in.dx = (int32_t)((uint64_t)m.ax * KeBoot.fb.width / 65536);
            in.dy = (int32_t)((uint64_t)m.ay * KeBoot.fb.height / 65536);
            in.buttons |= 0x100;
        }
        return VmCopyToUser(p, uout, &in, sizeof(in)) || true;
    }
    return false;
}

static int WeekDay(int y, int m, int d)
{
    static const int t[] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
    if (m < 3) y--;
    return (y + y / 4 - y / 100 + y / 400 + t[m - 1] + d) % 7;
}

/* The disk that holds the mounted root volume: its partition and the disk share the same parent directory. */
static bool IsSystemDisk(const DEVICE_OBJECT *d)
{
    VOLUME *root = VfsMountAt(0);
    return root && root->dev && root->dev->hdr.parent && root->dev->hdr.parent == d->hdr.parent;
}

int64_t KiSyscall(uint64_t num, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6)
{
    PROCESS *p = ProcCurrent();
    if (!p) return E(ST_INVALID);
    if (p->linux_abi) return LinuxSyscall(p, num, a1, a2, a3, a4, a5, a6);
    return FlacSyscall(p, num, a1, a2, a3, a4, a5, a6);
}

/* The FlacOS system calls (abi.h). Linux programs reach them as Linux call number 1000 + n, which is how a ported
 * program uses the window system and the network stack through the FlacOS SDK (windows, sockets, shared memory). */
int64_t FlacSyscall(PROCESS *p, uint64_t num, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6)
{
    (void)a6;
    char path[VFS_PATH_MAX];

    switch (num) {
    case SYS_EXIT:
        HalEnableInterrupts();
        ProcExit(p, (int)a1);
        KeExitThread((int)a1);

    case SYS_WRITE: {
        if (a3 > (1u << 20)) a3 = 1u << 20;
        char *buf = ExAllocatePool(a3 ? a3 : 1);
        if (!buf) return E(ST_NO_MEMORY);
        if (!VmCopyFromUser(p, buf, a2, a3)) { ExFreePool(buf); return E(ST_INVALID); }
        int64_t r = (int64_t)a3;
        if (a1 == 1 || a1 == 2) {
            ShStdoutWrite(buf, a3);
        } else {
            FD *f = GetFd(p, (int64_t)a1);
            if (!f) r = E(ST_INVALID);
            else {
                size_t put = 0;
                STATUS st = VfsWrite(f->path, f->off, buf, a3, &put);
                if (!ST_SUCCESS(st)) r = E(st); else { f->off += put; r = (int64_t)put; }
            }
        }
        ExFreePool(buf);
        return r;
    }

    case SYS_READ: {
        FD *f = GetFd(p, (int64_t)a1);
        if (!f) return E(ST_INVALID);
        if (a3 > (1u << 20)) a3 = 1u << 20;
        char *buf = ExAllocatePool(a3 ? a3 : 1);
        if (!buf) return E(ST_NO_MEMORY);
        size_t got = 0;
        STATUS st = VfsRead(f->path, f->off, buf, a3, &got);
        int64_t r;
        if (!ST_SUCCESS(st)) r = E(st);
        else if (!VmCopyToUser(p, a2, buf, got)) r = E(ST_INVALID);
        else { f->off += got; r = (int64_t)got; }
        ExFreePool(buf);
        return r;
    }

    case SYS_OPEN: {
        if (!UserPath(p, a1, path)) return E(ST_INVALID);
        FILE_INFO fi;
        STATUS st = VfsStat(path, &fi);
        if (a2 == OPEN_READ) {
            if (!ST_SUCCESS(st)) return E(st);
            if (fi.attr & FA_DIRECTORY) return E(ST_IS_DIR);
        } else {
            if (ST_SUCCESS(st)) {
                if (fi.attr & FA_DIRECTORY) return E(ST_IS_DIR);
                if (a2 == OPEN_WRITE) { st = VfsTruncate(path, 0); if (!ST_SUCCESS(st) && st != ST_UNSUPPORTED) return E(st); }
            } else {
                st = VfsCreate(path, false);
                if (!ST_SUCCESS(st)) return E(st);
                fi.size = 0;
            }
        }
        for (int i = 0; i < PROC_MAX_FDS; i++) {
            if (p->fds[i].used) continue;
            p->fds[i].used = true;
            p->fds[i].off = a2 == OPEN_APPEND ? fi.size : 0;
            strlcpy(p->fds[i].path, path, sizeof(p->fds[i].path));
            return i + 3;
        }
        return E(ST_NO_MEMORY);
    }

    case SYS_CLOSE: {
        FD *f = GetFd(p, (int64_t)a1);
        if (!f) return E(ST_INVALID);
        f->used = false;
        return 0;
    }

    case SYS_STAT: {
        if (!UserPath(p, a1, path)) return E(ST_INVALID);
        FILE_INFO fi;
        STATUS st = VfsStat(path, &fi);
        if (!ST_SUCCESS(st)) return E(st);
        ABI_STAT s = { fi.size, fi.attr, fi.date, fi.time };
        return VmCopyToUser(p, a2, &s, sizeof(s)) ? 0 : E(ST_INVALID);
    }

    case SYS_READDIR: {
        if (!UserPath(p, a1, path)) return E(ST_INVALID);
        RD_STATE s;
        memset(&s, 0, sizeof(s));
        s.want = (int)a2;
        STATUS st = VfsList(path, ReaddirCb, &s);
        if (!ST_SUCCESS(st)) return E(st);
        if (!s.found) return E(ST_END);
        return VmCopyToUser(p, a3, &s.out, sizeof(s.out)) ? 0 : E(ST_INVALID);
    }

    case SYS_SPAWN: {
        char raw[VFS_PATH_MAX], args[128];
        if (!VmUserStrcpy(p, raw, a1, sizeof(raw))) return E(ST_INVALID);
        args[0] = 0;
        if (a2) VmUserStrcpy(p, args, a2, sizeof(args));
        STATUS err = ST_NOT_FOUND;
        int pid = -1;
        FILE_INFO fi;
        if (!strchr(raw, '/')) {
            static const char *const dirs[] = { "/bin/", "/usr/bin/" };
            for (int i = 0; i < 2 && pid < 0; i++) {
                RtlFormat(path, sizeof(path), "%s%s", dirs[i], raw);
                if (ST_SUCCESS(VfsStat(path, &fi))) pid = ProcSpawn(path, args, p->pid, &err);
            }
        } else if (ST_SUCCESS(ShResolve(raw, path))) {
            pid = ProcSpawn(path, args, p->pid, &err);
        }
        return pid < 0 ? E(err) : pid;
    }

    case SYS_WAIT: {
        PROCESS *c = ProcFind((int)a1);
        if (!c) return E(ST_NOT_FOUND);
        KeWaitEvent(&c->exit_event, 0);
        int code = c->exit_code;
        ProcReap(c);
        return code;
    }

    case SYS_SLEEP:  KeSleepMs((uint32_t)a1); return 0;
    case SYS_YIELD:  KeYield(); return 0;
    case SYS_TICKS:  return (int64_t)HalUptimeMs();
    case SYS_GETPID: return p->pid;

    case SYS_MMAP: {
        size_t pages = (a1 + PAGE_SIZE - 1) / PAGE_SIZE;
        if (!pages || pages > 16384) return E(ST_INVALID);
        uint64_t va = p->mmap_next;
        if (!VmMapAnon(p->pml4, va, pages, VM_WRITE | VM_NOEXEC)) return E(ST_NO_MEMORY);
        p->mmap_next += pages * PAGE_SIZE + PAGE_SIZE;
        return (int64_t)va;
    }

    case SYS_FB_INFO: {
        if (!KeBoot.has_fb) return E(ST_NO_MEDIA);
        ABI_FB f = { KeBoot.fb.width, KeBoot.fb.height, KeBoot.fb.pitch, KeBoot.fb.bpp };
        if (HalVgpuActive()) { f.width = HalVgpuWidth(); f.height = HalVgpuHeight(); f.pitch = HalVgpuWidth() * 4; f.bpp = 32; }
        return VmCopyToUser(p, a1, &f, sizeof(f)) ? 0 : E(ST_INVALID);
    }

    case SYS_DISK_INFO: {
        DEVICE_OBJECT *d = AtaDisk((int)a1);
        if (!d) return E(ST_END);
        ABI_DISK di;
        memset(&di, 0, sizeof(di));
        di.sectors = d->sector_count; di.sector_size = d->sector_size;
        di.is_system = IsSystemDisk(d);
        strlcpy(di.model, d->info, sizeof(di.model));
        return VmCopyToUser(p, a2, &di, sizeof(di)) ? 0 : E(ST_INVALID);
    }

    case SYS_DISK_IO: {                     /* a1 = disk | (write << 8), a2 = lba, a3 = user buffer, a4 = sector count (<= 128) */
        DEVICE_OBJECT *d = AtaDisk((int)(a1 & 0xFF));
        bool write = (a1 >> 8) & 1;
        if (!d || !a4 || a4 > 128 || a2 + a4 > d->sector_count) return E(ST_INVALID);
        if (write && IsSystemDisk(d)) return E(ST_INVALID);   /* never write to the running system */
        size_t bytes = (size_t)a4 * d->sector_size;
        void *buf = ExAllocatePool(bytes);
        if (!buf) return E(ST_NO_MEMORY);
        int64_t r;
        if (write) {
            r = VmCopyFromUser(p, buf, a3, bytes) ? (int64_t)IoSectors(d, true, a2, (uint32_t)a4, buf) : E(ST_INVALID);
        } else {
            r = (int64_t)IoSectors(d, false, a2, (uint32_t)a4, buf);
            if (ST_SUCCESS(r) && !VmCopyToUser(p, a3, buf, bytes)) r = E(ST_INVALID);
        }
        ExFreePool(buf);
        return ST_SUCCESS(r) ? 0 : r;
    }

    case SYS_DISK_RESCAN: {                  /* read the partition table of a disk and mount the volumes found on it */
        DEVICE_OBJECT *d = AtaDisk((int)a1);
        if (!d) return E(ST_END);
        /* A blank disk already has a placeholder "whole disk" partition under its own number, so the real
         * partitions found now are registered under number + 8 (hd9p1 for disk 1) instead of colliding with it. */
        PartmgrScanDisk(d, (int)a1 + 8);
        return VfsRescan();
    }

    case SYS_FB_FLUSH:
        HalVgpuFlush((uint32_t)a1, (uint32_t)a2, (uint32_t)a3, (uint32_t)a4);
        return 0;

    case SYS_USER_INFO: {
        const USER *u = (int64_t)a2 == -1 ? UserCurrent() : UserAt((int)a2);
        if (!u) return E(ST_END);
        ABI_USER au;
        memset(&au, 0, sizeof(au));
        strlcpy(au.name, u->name, sizeof(au.name));
        strlcpy(au.home, u->home, sizeof(au.home));
        au.uid = u->uid; au.has_password = UserHasPassword(u); au.count = (uint32_t)UsersCount(); au.signed_in = UserSignedIn();
        return VmCopyToUser(p, a1, &au, sizeof(au)) ? 0 : E(ST_INVALID);
    }

    case SYS_USER_CHECK: {
        if (a3 & USER_CHECK_LOGOUT) { UserLogout(); return 0; }
        char name[32], pw[64];
        if (!VmUserStrcpy(p, name, a1, sizeof(name))) return E(ST_INVALID);
        pw[0] = 0;
        if (a2 && !VmUserStrcpy(p, pw, a2, sizeof(pw))) return E(ST_INVALID);
        const USER *u = UserFind(name);
        if (!u) return E(ST_NOT_FOUND);
        if (!UserPasswordOk(u, pw)) return E(ST_INVALID);
        if (a3 & USER_CHECK_LOGIN) UserLogin(u);
        return 0;
    }

    case SYS_AUDIO_INFO: {
        ABI_AUDIO ai = { HalAudioPresent(), (uint32_t)HalAudioRate(), 2, 16, (uint32_t)HalAudioVolume() };
        return VmCopyToUser(p, a1, &ai, sizeof(ai)) ? 0 : E(ST_INVALID);
    }

    case SYS_AUDIO_WRITE: {
        if (!HalAudioPresent()) return E(ST_NO_MEDIA);
        int rate = a3 ? (int)a3 : 48000, ch = a4 ? (int)a4 : 2, bits = a5 ? (int)a5 : 16;
        size_t fsz = (size_t)ch * (size_t)(bits / 8);
        if (!fsz || (ch != 1 && ch != 2) || (bits != 8 && bits != 16)) return E(ST_INVALID);
        size_t total = 0, chunk_max = 32768 / fsz * fsz;
        uint8_t *buf = ExAllocatePool(chunk_max);
        if (!buf) return E(ST_NO_MEMORY);
        while (total + fsz <= a2) {
            size_t n = a2 - total > chunk_max ? chunk_max : (size_t)(a2 - total) / fsz * fsz;
            if (!VmCopyFromUser(p, buf, a1 + total, n)) { ExFreePool(buf); return total ? (int64_t)total : E(ST_INVALID); }
            if (HalAudioPlayPcm(buf, n / fsz, rate, ch, bits) < 0) { ExFreePool(buf); return total ? (int64_t)total : E(ST_INVALID); }
            total += n;
        }
        ExFreePool(buf);
        return (int64_t)total;
    }

    case SYS_AUDIO_CTL:
        if (a1 == AUDIO_CTL_VOLUME) { HalAudioSetVolume((int)a2); return 0; }
        if (a1 == AUDIO_CTL_DRAIN) { HalAudioDrain(); return 0; }
        if (a1 == AUDIO_CTL_STOP) { HalAudioStop(); return 0; }
        return E(ST_INVALID);

    case SYS_FB_MAP: {
        if (!KeBoot.has_fb) return E(ST_NO_MEDIA);
        uint64_t phys = HalVgpuActive() ? HalVgpuBackingPhys() : (uint64_t)KeBoot.fb.addr - MmHhdmOffset;
        size_t bytes = HalVgpuActive() ? HalVgpuBackingBytes() : (size_t)KeBoot.fb.pitch * KeBoot.fb.height;
        size_t pages = (bytes + PAGE_SIZE - 1) / PAGE_SIZE;
        uint64_t va = p->mmap_next;
        for (size_t i = 0; i < pages; i++)
            if (!VmMap(p->pml4, va + i * PAGE_SIZE, phys + i * PAGE_SIZE, VM_USER | VM_WRITE | VM_NOEXEC | VM_SHARED))
                return E(ST_NO_MEMORY);
        p->mmap_next += pages * PAGE_SIZE + PAGE_SIZE;
        HalFbSuspend(true);                  /* the kernel console must not scribble over a GUI */
        return (int64_t)va;
    }

    case SYS_INPUT: {
        /* timeout_ms: 0 = poll, 0xFFFFFFFF = wait forever */
        uint32_t timeout = (uint32_t)a2;
        uint64_t end = (timeout && timeout != 0xFFFFFFFFu) ? HalUptimeMs() + timeout : 0;
        for (;;) {
            if (InputPoll(p, a1, 0)) return 1;
            if (!timeout || p->mq_head != p->mq_tail) return 0;     /* poll, or a message is waiting */
            uint32_t slice = 20;
            if (end) {
                uint64_t now = HalUptimeMs();
                if (now >= end) return 0;
                if (end - now < slice) slice = (uint32_t)(end - now);
            }
            KeWaitEvent(&HalInputEvent, slice);
        }
    }

    case SYS_MSG_SEND: {
        MSG m;
        if (!VmCopyFromUser(p, &m, a2, sizeof(m))) return E(ST_INVALID);
        m.from = (uint32_t)p->pid;
        return MsgSend((int)a1, &m) ? 0 : E(ST_NOT_FOUND);
    }

    case SYS_MSG_RECV: {
        /* timeout_ms: 0 = poll, 0xFFFFFFFF = wait forever */
        uint32_t to = (uint32_t)a2;
        MSG m;
        bool got = to == 0 ? MsgRecv(p, &m, 0, false) : MsgRecv(p, &m, to == 0xFFFFFFFFu ? 0 : to, true);
        if (!got) return 0;
        return VmCopyToUser(p, a1, &m, sizeof(m)) ? 1 : E(ST_INVALID);
    }

    case SYS_SHM_CREATE: {
        int id = ShmCreate(a1);
        return id < 0 ? E(ST_NO_MEMORY) : id;
    }

    case SYS_SHM_MAP: {
        uint64_t va = ShmMap(p, (int)a1, 0);
        return va ? (int64_t)va : E(ST_NOT_FOUND);
    }

    case SYS_SHM_FREE:
        ShmFree((int)a1);
        return 0;

    case SYS_SH_EXEC: {
        char line[256];
        if (!VmUserStrcpy(p, line, a1, sizeof(line))) return E(ST_INVALID);
        size_t cap = a3 > (256u << 10) ? (256u << 10) : a3, n = 0;
        char *out = ExAllocatePool(cap ? cap : 1);
        if (!out) return E(ST_NO_MEMORY);
        int status = ShExecCapture(line, out, cap, &n);
        bool ok = VmCopyToUser(p, a2, out, n);
        ExFreePool(out);
        return ok ? (((int64_t)(status & 0xFF)) << 40) | (int64_t)n : E(ST_INVALID);
    }

    case SYS_SH_PROMPT: {
        char tmp[256];
        ShPromptString(tmp, sizeof(tmp));
        size_t n = strlen(tmp) + 1;
        if (n > a2) n = a2;
        return VmCopyToUser(p, a1, tmp, n) ? (int64_t)n : E(ST_INVALID);
    }

    case SYS_SH_COMPLETE: {
        char line[256], out[2048];
        if (!VmUserStrcpy(p, line, a1, sizeof(line))) return E(ST_INVALID);
        size_t ws = 0;
        int n = ShComplete(line, (size_t)a2, out, sizeof(out), &ws);
        size_t len = strlen(out) + 1;
        if (len > a4) len = a4;
        uint64_t ws64 = ws;
        if (!VmCopyToUser(p, a3, out, len) || !VmCopyToUser(p, a5, &ws64, 8)) return E(ST_INVALID);
        return n;
    }

    case SYS_SH_CWD: {
        const char *cwd = ShCwd();
        size_t n = strlen(cwd) + 1;
        if (n > a2) n = a2;
        return VmCopyToUser(p, a1, cwd, n) ? (int64_t)n : E(ST_INVALID);
    }

    case SYS_SH_SETCWD: {
        if (!UserPath(p, a1, path)) return E(ST_INVALID);
        return E(ShChdir(path));
    }

    case SYS_UNLINK: {
        if (!UserPath(p, a1, path)) return E(ST_INVALID);
        return E(VfsRemove(path));
    }

    case SYS_MKDIR: {
        if (!UserPath(p, a1, path)) return E(ST_INVALID);
        return E(VfsCreate(path, true));
    }

    case SYS_POWER:
        if (a1 == 0) HalShutdown();
        HalReboot();

    case SYS_PROCLIST: {
        PROCESS *q = ProcAt((int)a1);
        if (!q) return 0;
        ABI_PROC ap;
        memset(&ap, 0, sizeof(ap));
        ap.pid = q->pid; ap.alive = q->alive;
        strlcpy(ap.name, q->name, sizeof(ap.name));
        return VmCopyToUser(p, a2, &ap, sizeof(ap)) ? 1 : E(ST_INVALID);
    }

    case SYS_STATS: {
        MM_STATS s;
        MmGetStats(&s);
        ABI_STATS st = { s.total_pages * 4, s.free_pages * 4, s.pool_used >> 10, HalUptimeMs(),
                         (uint32_t)ProcCount(), 0 };
        for (int i = 0; i < KeThreadCount(); i++) if (KeThreadAt(i)) st.nthreads++;
        return VmCopyToUser(p, a1, &st, sizeof(st)) ? 0 : E(ST_INVALID);
    }

    case SYS_TIME: {
        HAL_TIME t;
        HalReadRtc(&t);
        ABI_TIME at = { t.year, t.month, t.day, t.hour, t.minute, t.second,
                        (uint8_t)WeekDay(t.year, t.month ? t.month : 1, t.day ? t.day : 1) };
        return VmCopyToUser(p, a1, &at, sizeof(at)) ? 0 : E(ST_INVALID);
    }

    case SYS_RENAME: {
        char from[VFS_PATH_MAX];
        if (!UserPath(p, a1, from) || !UserPath(p, a2, path)) return E(ST_INVALID);
        return E(VfsRename(from, path));
    }

    case SYS_NET_INFO: {
        ABI_NETINFO ni;
        NetGetInfo(&ni);
        return VmCopyToUser(p, a1, &ni, sizeof(ni)) ? 0 : E(ST_INVALID);
    }

    case SYS_NET_RESOLVE: {
        char name[96];
        uint32_t ip = 0;
        if (!VmUserStrcpy(p, name, a1, sizeof(name))) return E(ST_INVALID);
        STATUS st = NetResolve(name, &ip);
        if (!ST_SUCCESS(st)) return E(st);
        return VmCopyToUser(p, a2, &ip, 4) ? 0 : E(ST_INVALID);
    }

    case SYS_SOCK_CONNECT: {
        STATUS err = ST_OK;
        int h = SockConnect((uint32_t)a1, (uint16_t)a2, p->pid, &err);
        return h < 0 ? E(err) : h;
    }

    case SYS_SOCK_SEND: {
        if (a3 > (64u << 10)) a3 = 64u << 10;
        uint8_t *buf = ExAllocatePool(a3 ? a3 : 1);
        if (!buf) return E(ST_NO_MEMORY);
        int64_t r = VmCopyFromUser(p, buf, a2, a3) ? SockSend((int)a1, buf, a3) : E(ST_INVALID);
        ExFreePool(buf);
        return r;
    }

    case SYS_SOCK_RECV: {
        if (a3 > (16u << 10)) a3 = 16u << 10;
        uint8_t *buf = ExAllocatePool(a3 ? a3 : 1);
        if (!buf) return E(ST_NO_MEMORY);
        long r = SockRecv((int)a1, buf, a3, (uint32_t)a4);
        if (r > 0 && !VmCopyToUser(p, a2, buf, (size_t)r)) r = ST_INVALID;
        ExFreePool(buf);
        return r;
    }

    case SYS_SOCK_CLOSE:
        SockClose((int)a1);
        return 0;

    case SYS_PING: {
        uint32_t rtt = 0;
        STATUS st = NetPing((uint32_t)a1, (uint32_t)a2, &rtt);
        return ST_SUCCESS(st) ? (int64_t)rtt : E(st);
    }

    case SYS_ENTROPY: {
        uint8_t tmp[64];
        if (a2 > sizeof(tmp)) a2 = sizeof(tmp);
        for (size_t i = 0; i < a2; i += 8) { uint64_t r = HalRandom64(); memcpy(tmp + i, &r, a2 - i < 8 ? a2 - i : 8); }
        return VmCopyToUser(p, a1, tmp, a2) ? (int64_t)a2 : E(ST_INVALID);
    }

    case SYS_SET_MODE:
        if (HalVgpuActive()) return HalVgpuSetMode((uint32_t)a1, (uint32_t)a2) ? 0 : E(ST_INVALID);
        if (!HalBgaPresent()) return E(ST_UNSUPPORTED);
        return HalBgaSetMode((uint32_t)a1, (uint32_t)a2) ? 0 : E(ST_INVALID);

    case SYS_PCI: {
        const HAL_PCI_DEV *d = HalPciAt((int)a1);
        if (!d) return E(ST_END);
        ABI_PCI ap;
        memset(&ap, 0, sizeof(ap));
        ap.bus = d->bus; ap.dev = d->dev; ap.fn = d->fn; ap.class_code = d->class_code; ap.subclass = d->subclass;
        ap.prog_if = d->prog_if; ap.irq = d->irq; ap.vendor = d->vendor; ap.device = d->device;
        strlcpy(ap.name, d->name, sizeof(ap.name));
        return VmCopyToUser(p, a2, &ap, sizeof(ap)) ? 0 : E(ST_INVALID);
    }

    case SYS_SYSINFO: {
        ABI_SYSINFO si;
        memset(&si, 0, sizeof(si));
        HalCpuBrand(si.cpu);
        static const char *const fw[] = { "BIOS", "EFI32", "EFI64" };
        strlcpy(si.firmware, KeBoot.firmware < 3 ? fw[KeBoot.firmware] : "?", sizeof(si.firmware));
        strlcpy(si.loader, KeBoot.loader, sizeof(si.loader));
        si.disks = (uint32_t)AtaDiskCount();
        for (int i = 0; i < AtaDiskCount(); i++) si.disk_bytes += AtaDisk(i)->sector_count * AtaDisk(i)->sector_size;
        si.fb_w = KeBoot.fb.width; si.fb_h = KeBoot.fb.height;
        si.vmmouse = HalVmmouseActive();
        si.bga = HalBgaPresent() || HalVgpuActive();
        if (HalVgpuActive()) { si.max_w = 2560; si.max_h = 1600; }
        else if (si.bga) HalBgaMaxMode(&si.max_w, &si.max_h);
        return VmCopyToUser(p, a1, &si, sizeof(si)) ? 0 : E(ST_INVALID);
    }

    default:
        return E(ST_UNSUPPORTED);
    }
}
