/*
 * The kernel <-> user program ABI: syscall numbers and the structures that cross
 * the boundary. Included by the kernel and by the user SDK.
 *
 * Calling convention: rax = number, args in rdi rsi rdx r10 r8 r9, result in rax
 * (negative = -STATUS error). Everything else is preserved.
 */
#ifndef ABI_H
#define ABI_H

#include <stdint.h>

enum {
    SYS_EXIT = 0, SYS_WRITE, SYS_READ, SYS_OPEN, SYS_CLOSE, SYS_STAT, SYS_READDIR,
    SYS_SPAWN, SYS_WAIT, SYS_SLEEP, SYS_YIELD, SYS_TICKS, SYS_MMAP,
    SYS_FB_INFO, SYS_FB_MAP, SYS_INPUT, SYS_MSG_SEND, SYS_MSG_RECV,
    SYS_SHM_CREATE, SYS_SHM_MAP, SYS_GETPID, SYS_SH_EXEC, SYS_SH_PROMPT,
    SYS_SH_COMPLETE, SYS_SH_CWD, SYS_UNLINK, SYS_MKDIR, SYS_POWER,
    SYS_PROCLIST, SYS_STATS, SYS_TIME, SYS_SHM_FREE, SYS_RENAME, SYS_SH_SETCWD,
    SYS_SET_MODE, SYS_PCI, SYS_SYSINFO,
    SYS_NET_INFO, SYS_NET_RESOLVE, SYS_SOCK_CONNECT, SYS_SOCK_SEND, SYS_SOCK_RECV, SYS_SOCK_CLOSE, SYS_PING, SYS_ENTROPY,
    SYS_DISK_INFO, SYS_DISK_IO, SYS_DISK_RESCAN,   /* installer: raw disk access (never the system disk) */
    SYS_FB_FLUSH,                    /* a1..a4: x, y, w, h - publish a rectangle of the framebuffer (virtio-gpu) */
    SYS_AUDIO_INFO,                  /* a1: ABI_AUDIO* */
    SYS_AUDIO_WRITE,                 /* a1 = PCM, a2 = bytes, a3 = rate (0: 48000), a4 = channels (0: 2), a5 = bits (0: 16); blocks while queueing */
    SYS_AUDIO_CTL,                   /* a1 = AUDIO_CTL_*, a2 = argument */
    SYS_USER_INFO,                   /* a1 = ABI_USER*, a2 = account index, or -1 for the signed-in user */
    SYS_USER_CHECK,                  /* a1 = name, a2 = password (or 0), a3 = USER_CHECK_* flags; 0 on success */
};

#define USER_CHECK_LOGIN   1         /* on success the user becomes the session user */
#define USER_CHECK_LOGOUT  2         /* sign out (a1, a2 ignored) */

typedef struct ABI_USER {
    char     name[24];
    char     home[64];
    uint32_t uid;
    uint32_t has_password;
    uint32_t count;                  /* number of accounts */
    uint32_t signed_in;              /* somebody is signed in */
} ABI_USER;

#define AUDIO_CTL_VOLUME 0           /* a2 = 0..100 */
#define AUDIO_CTL_DRAIN  1           /* wait until everything queued has been played */
#define AUDIO_CTL_STOP   2           /* drop what is queued */

typedef struct ABI_AUDIO {
    uint32_t present;                /* an AC97 controller was found */
    uint32_t rate, channels, bits;   /* the native output format: 48000, 2, 16 */
    uint32_t volume;                 /* 0..100 */
} ABI_AUDIO;

typedef struct ABI_DISK {
    uint64_t sectors;
    uint32_t sector_size;
    uint32_t is_system;               /* the disk the running system booted from: read-only for user space */
    char     model[48];
} ABI_DISK;

typedef struct ABI_NETINFO {
    uint8_t  mac[6];
    uint8_t  up, pad;
    uint32_t ip, mask, gw, dns;       /* network byte order */
    uint64_t rx, tx;                  /* frames */
} ABI_NETINFO;

typedef struct ABI_PCI {
    uint8_t  bus, dev, fn, class_code, subclass, prog_if, irq, pad;
    uint16_t vendor, device;
    char     name[40];
} ABI_PCI;

typedef struct ABI_SYSINFO {
    char     cpu[49];
    char     firmware[12];
    char     loader[40];
    uint32_t disks;
    uint64_t disk_bytes;
    uint32_t fb_w, fb_h;
    uint8_t  vmmouse;                 /* 1 if the absolute-pointer driver is active */
    uint8_t  bga;                     /* 1 if the Bochs VGA mode-setting driver is active */
    uint16_t max_w, max_h;
} ABI_SYSINFO;

#define OPEN_READ    0
#define OPEN_WRITE   1      /* create + truncate */
#define OPEN_APPEND  2      /* create, writes go to the end */

#define ABI_ATTR_DIR 0x10

typedef struct ABI_STAT {
    uint64_t size;
    uint32_t attr;
    uint16_t date, time;    /* FAT-packed */
} ABI_STAT;

typedef struct ABI_DIRENT {
    uint64_t size;
    uint32_t attr;
    uint16_t date, time;
    char     name[128];
} ABI_DIRENT;

#define ABI_INPUT_KEY    1
#define ABI_INPUT_MOUSE  2

typedef struct ABI_INPUT {
    uint32_t type;
    int32_t  code;          /* key: ASCII or KEY_* */
    uint32_t mods;          /* 1 shift, 2 ctrl, 4 alt, 8 super */
    int32_t  dx, dy, wheel;
    uint32_t buttons;       /* bit0 left, bit1 right, bit2 middle */
} ABI_INPUT;

typedef struct ABI_FB {
    uint32_t width, height, pitch, bpp;
} ABI_FB;

typedef struct ABI_STATS {
    uint64_t total_kb, free_kb, pool_used_kb, uptime_ms;
    uint32_t nproc, nthreads;
} ABI_STATS;

typedef struct ABI_PROC {
    int32_t pid;
    int32_t alive;
    char    name[24];
} ABI_PROC;

typedef struct ABI_TIME {
    uint16_t year;
    uint8_t  month, day, hour, minute, second, wday;
} ABI_TIME;

typedef struct ABI_MSG {    /* identical layout to MSG in proc.h */
    uint32_t from;
    uint32_t type;
    uint8_t  data[56];
} ABI_MSG;

/* special keys (same values as hal.h) */
#define ABI_KEY_UP     0x101
#define ABI_KEY_DOWN   0x102
#define ABI_KEY_LEFT   0x103
#define ABI_KEY_RIGHT  0x104
#define ABI_KEY_HOME   0x105
#define ABI_KEY_END    0x106
#define ABI_KEY_DELETE 0x107
#define ABI_KEY_PGUP   0x108
#define ABI_KEY_PGDN   0x109
#define ABI_KEY_SUPER  0x10A
#define ABI_KEY_F1     0x110

#endif
