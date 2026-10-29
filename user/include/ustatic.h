/* Vivid user SDK: system calls, a small libc subset, allocation. */
#ifndef USTATIC_H
#define USTATIC_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdarg.h>
#include "abi.h"
#include "rtl.h"

/* A Linux program (the ported NetSurf) reaches the Vivid system calls as Linux call numbers 1000 + n. */
#ifdef VIVID_FROM_LINUX
#define VIVID_SYS_BASE 1000
#else
#define VIVID_SYS_BASE 0
#endif

static inline int64_t sys6(uint64_t n, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e)
{
    int64_t r;
    register uint64_t r10 __asm__("r10") = d;
    register uint64_t r8 __asm__("r8") = e;
    __asm__ volatile("syscall" : "=a"(r) : "a"(n + VIVID_SYS_BASE), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8) : "rcx", "r11", "memory");
    return r;
}

#define SYS(n, ...) sys6(n, ##__VA_ARGS__)

static inline int64_t sys0(uint64_t n) { return sys6(n, 0, 0, 0, 0, 0); }
static inline int64_t sys1(uint64_t n, uint64_t a) { return sys6(n, a, 0, 0, 0, 0); }
static inline int64_t sys2(uint64_t n, uint64_t a, uint64_t b) { return sys6(n, a, b, 0, 0, 0); }
static inline int64_t sys3(uint64_t n, uint64_t a, uint64_t b, uint64_t c) { return sys6(n, a, b, c, 0, 0); }

#define U(x) ((uint64_t)(x))

static inline void  u_exit(int code)                       { sys1(SYS_EXIT, code); for (;;) { } }
static inline long  u_write(int fd, const void *b, size_t n) { return sys3(SYS_WRITE, fd, U(b), n); }
static inline long  u_read(int fd, void *b, size_t n)      { return sys3(SYS_READ, fd, U(b), n); }
static inline int   u_open(const char *p, int flags)       { return (int)sys2(SYS_OPEN, U(p), flags); }
static inline int   u_close(int fd)                        { return (int)sys1(SYS_CLOSE, fd); }
static inline int   u_stat(const char *p, ABI_STAT *s)     { return (int)sys2(SYS_STAT, U(p), U(s)); }
static inline int   u_readdir(const char *p, int i, ABI_DIRENT *d) { return (int)sys3(SYS_READDIR, U(p), i, U(d)); }
static inline int   u_spawn(const char *p, const char *args) { return (int)sys2(SYS_SPAWN, U(p), U(args)); }
static inline int   u_wait(int pid)                        { return (int)sys1(SYS_WAIT, pid); }
static inline void  u_sleep(uint32_t ms)                   { sys1(SYS_SLEEP, ms); }
static inline void  u_yield(void)                          { sys0(SYS_YIELD); }
/* accounts: index -1 = the signed-in user; returns < 0 past the last account */
static inline int  u_user_info(ABI_USER *u, int index)         { return (int)sys2(SYS_USER_INFO, U(u), (uint64_t)(int64_t)index); }
static inline int  u_user_check(const char *name, const char *password, int flags) { return (int)sys3(SYS_USER_CHECK, U(name), U(password), (uint64_t)flags); }
static inline int  u_audio_info(ABI_AUDIO *a)                { return (int)sys1(SYS_AUDIO_INFO, U(a)); }
/* Plays raw PCM (8-bit unsigned or 16-bit signed, mono or stereo, any rate); returns bytes accepted. Blocks while queueing. */
static inline long u_audio_write(const void *pcm, size_t bytes, int rate, int channels, int bits) { return sys6(SYS_AUDIO_WRITE, U(pcm), bytes, (uint64_t)rate, (uint64_t)channels, (uint64_t)bits); }
static inline int  u_audio_volume(int pct)                    { return (int)sys2(SYS_AUDIO_CTL, AUDIO_CTL_VOLUME, (uint64_t)pct); }
static inline int  u_audio_drain(void)                        { return (int)sys2(SYS_AUDIO_CTL, AUDIO_CTL_DRAIN, 0); }
static inline int  u_audio_stop(void)                         { return (int)sys2(SYS_AUDIO_CTL, AUDIO_CTL_STOP, 0); }
static inline uint64_t u_ticks(void)                       { return (uint64_t)sys0(SYS_TICKS); }
static inline void *u_mmap(size_t n)                       { int64_t r = sys1(SYS_MMAP, n); return r < 0 ? 0 : (void *)r; }
static inline int   u_fb_info(ABI_FB *f)                   { return (int)sys1(SYS_FB_INFO, U(f)); }
static inline void  u_fb_flush(int x, int y, int w, int h) { sys6(SYS_FB_FLUSH, (uint64_t)x, (uint64_t)y, (uint64_t)w, (uint64_t)h, 0); }
static inline void *u_fb_map(void)                         { int64_t r = sys0(SYS_FB_MAP); return r < 0 ? 0 : (void *)r; }
/* timeout_ms: 0 = poll, 0xFFFFFFFF = wait forever. Returns 1 if an event was stored. */
static inline int   u_input(ABI_INPUT *e, uint32_t timeout) { return (int)sys2(SYS_INPUT, U(e), timeout); }
static inline int   u_msg_send(int pid, const ABI_MSG *m)  { return (int)sys2(SYS_MSG_SEND, pid, U(m)); }
static inline int   u_msg_recv(ABI_MSG *m, uint32_t timeout) { return (int)sys2(SYS_MSG_RECV, U(m), timeout); }
static inline int   u_shm_create(size_t n)                 { return (int)sys1(SYS_SHM_CREATE, n); }
static inline void *u_shm_map(int id)                      { int64_t r = sys1(SYS_SHM_MAP, id); return r < 0 ? 0 : (void *)r; }
static inline void  u_shm_free(int id)                     { sys1(SYS_SHM_FREE, id); }
static inline int   u_getpid(void)                         { return (int)sys0(SYS_GETPID); }
static inline int   u_unlink(const char *p)                { return (int)sys1(SYS_UNLINK, U(p)); }
static inline int   u_mkdir(const char *p)                 { return (int)sys1(SYS_MKDIR, U(p)); }
static inline int   u_rename(const char *from, const char *to) { return (int)sys2(SYS_RENAME, U(from), U(to)); }
static inline int   u_set_mode(int w, int h)               { return (int)sys2(SYS_SET_MODE, w, h); }
/* networking: IPv4 addresses are uint32 in network byte order */
static inline int   u_net_info(ABI_NETINFO *n)             { return (int)sys1(SYS_NET_INFO, U(n)); }
static inline int   u_resolve(const char *name, uint32_t *ip) { return (int)sys2(SYS_NET_RESOLVE, U(name), U(ip)); }
static inline int   u_connect(uint32_t ip, int port)       { return (int)sys2(SYS_SOCK_CONNECT, ip, port); }
static inline long  u_send(int h, const void *b, size_t n) { return sys3(SYS_SOCK_SEND, h, U(b), n); }
static inline long  u_recv(int h, void *b, size_t n, uint32_t timeout_ms) { return sys6(SYS_SOCK_RECV, h, U(b), n, timeout_ms, 0); }
static inline void  u_sclose(int h)                        { sys1(SYS_SOCK_CLOSE, h); }
static inline int   u_ping(uint32_t ip, uint32_t timeout)  { return (int)sys2(SYS_PING, ip, timeout); }
static inline int   u_entropy(void *b, size_t n)           { return (int)sys2(SYS_ENTROPY, U(b), n); }
static inline int   u_disk_info(int i, ABI_DISK *d)         { return (int)sys2(SYS_DISK_INFO, (uint64_t)i, U(d)); }
static inline int   u_disk_read(int i, uint64_t lba, void *b, int n)        { return (int)sys6(SYS_DISK_IO, (uint64_t)i, lba, U(b), (uint64_t)n, 0); }
static inline int   u_disk_write(int i, uint64_t lba, const void *b, int n) { return (int)sys6(SYS_DISK_IO, (uint64_t)i | 0x100, lba, U(b), (uint64_t)n, 0); }
static inline int   u_disk_rescan(int i)                  { return (int)sys1(SYS_DISK_RESCAN, (uint64_t)i); }
static inline int   u_pci(int i, ABI_PCI *d)               { return (int)sys2(SYS_PCI, i, U(d)); }
static inline void  u_power(int reboot)                    { sys1(SYS_POWER, reboot); }
static inline int   u_proclist(int i, ABI_PROC *p)         { return (int)sys2(SYS_PROCLIST, i, U(p)); }
static inline int   u_stats(ABI_STATS *s)                  { return (int)sys1(SYS_STATS, U(s)); }
static inline int   u_time(ABI_TIME *t)                    { return (int)sys1(SYS_TIME, U(t)); }
/* Runs a shell command line in the kernel's zsh and captures its output. Returns bytes; *status gets the exit code. */
static inline long  u_sh_exec(const char *line, char *out, size_t cap, int *status)
{
    int64_t r = sys3(SYS_SH_EXEC, U(line), U(out), cap);
    if (r < 0) return r;
    if (status) *status = (int)((r >> 40) & 0xFF);
    return r & 0xFFFFFFFFFFLL;
}
static inline int   u_sh_prompt(char *out, size_t cap)     { return (int)sys2(SYS_SH_PROMPT, U(out), cap); }
static inline int   u_sh_complete(const char *line, size_t pos, char *out, size_t cap, uint64_t *ws)
{ return (int)sys6(SYS_SH_COMPLETE, U(line), pos, U(out), cap, U(ws)); }
static inline int   u_sh_cwd(char *out, size_t cap)        { return (int)sys2(SYS_SH_CWD, U(out), cap); }
static inline int   u_sh_setcwd(const char *p)             { return (int)sys1(SYS_SH_SETCWD, U(p)); }

/* libc-ish */
int   printf(const char *fmt, ...) PRINTF_FMT(1, 2);
void *malloc(size_t n);
void *calloc(size_t n, size_t m);
void *realloc(void *p, size_t n);
void  free(void *p);

static inline char *strdup_(const char *s)
{
    size_t n = strlen(s) + 1;
    char *p = malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

#ifndef VIVID_FROM_LINUX
int main(const char *args);
#endif

#endif
