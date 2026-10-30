/*
 * Fs - file system driver interface and the virtual file system layer.
 *
 * The VFS presents one tree with '/' separators ("/usr/bin"). The system
 * volume is "/"; other volumes appear under "/mnt/<name>". The directory
 * layout itself is FlacOS's own (see docs/ARCHITECTURE.md). A file system driver (FSD) is a
 * table of operations over an opaque context; any operation may be NULL.
 * The FAT32 driver is written in Rust - its entry points (fat32_*) have exactly
 * the C ABI declared here, so the table points straight into Rust.
 */
#ifndef FS_H
#define FS_H

#include "types.h"
#include "io.h"

#define FA_READONLY   0x01
#define FA_HIDDEN     0x02
#define FA_SYSTEM     0x04
#define FA_VOLUME     0x08
#define FA_DIRECTORY  0x10
#define FA_ARCHIVE    0x20

typedef struct FILE_INFO {
    uint64_t size;
    uint32_t attr;
    uint16_t date;               /* FAT-packed modification date */
    uint16_t time;               /* FAT-packed modification time */
} FILE_INFO;

typedef struct VOLUME_INFO {
    char     label[12];
    char     fs_name[8];
    uint32_t cluster_bytes;
    uint32_t total_clusters;
    uint32_t free_clusters;
    uint32_t serial;
} VOLUME_INFO;

/* Block device handed to a file system driver at mount time. */
typedef struct BLOCK_OPS {
    void    *ctx;
    int32_t (*read)(void *ctx, uint64_t lba, uint32_t count, void *buf);
    int32_t (*write)(void *ctx, uint64_t lba, uint32_t count, const void *buf);
    uint32_t sector_size;
    uint64_t sector_count;
} BLOCK_OPS;

/* Return non-zero to stop the enumeration. */
typedef int32_t (*FS_DIR_CB)(void *cbctx, const FILE_INFO *fi, const char *name);

typedef struct FS_DRIVER {
    const char *name;            /* driver object name, e.g. "Fat32" */
    const char *type;            /* /proc/mounts type, e.g. "fat32" */
    bool        read_only;
    int32_t (*mount)(const BLOCK_OPS *ops, void **ctx);
    int32_t (*stat)(void *ctx, const char *path, FILE_INFO *out);
    int32_t (*list)(void *ctx, const char *path, FS_DIR_CB cb, void *cbctx);
    int32_t (*read)(void *ctx, const char *path, uint64_t off, void *buf, size_t len, size_t *done);
    int32_t (*write)(void *ctx, const char *path, uint64_t off, const void *buf, size_t len, size_t *done);
    int32_t (*create)(void *ctx, const char *path, int32_t is_dir);
    int32_t (*remove)(void *ctx, const char *path);
    int32_t (*truncate)(void *ctx, const char *path, uint64_t size);
    int32_t (*rename)(void *ctx, const char *from, const char *to);
    int32_t (*info)(void *ctx, VOLUME_INFO *out);
    void    (*set_clock)(uint16_t date, uint16_t time);
} FS_DRIVER;

extern const FS_DRIVER Fat32Fsd;

typedef struct VOLUME {
    DEVICE_OBJECT   *dev;            /* NULL for pseudo file systems */
    const FS_DRIVER *fsd;
    void            *ctx;
    char             mountpoint[64];
    char             devname[24];    /* "hd0p1" */
    VOLUME_INFO      info;
} VOLUME;

/* ---- VFS --------------------------------------------------------------- */
#define VFS_PATH_MAX 256

STATUS  VfsInitialize(void);
int     VfsRescan(void);                    /* mounts volumes that appeared after boot (e.g. a freshly installed disk); returns how many */
int     VfsMountCount(void);
VOLUME *VfsMountAt(int index);                 /* NULL past the end */
VOLUME *VfsFindMount(const char *abs);         /* mount that serves this path */
void    VfsNowFat(uint16_t *date, uint16_t *time);

/* Builds an absolute normalized path ("/a/b") from a possibly relative input. */
STATUS  VfsFullPath(const char *cwd, const char *in, char *out, size_t cap);

STATUS  VfsStat(const char *abs, FILE_INFO *fi);
STATUS  VfsList(const char *abs, FS_DIR_CB cb, void *cbctx);
STATUS  VfsRead(const char *abs, uint64_t off, void *buf, size_t len, size_t *done);
STATUS  VfsWrite(const char *abs, uint64_t off, const void *buf, size_t len, size_t *done);
STATUS  VfsCreate(const char *abs, bool dir);
STATUS  VfsRemove(const char *abs);
STATUS  VfsTruncate(const char *abs, uint64_t size);
STATUS  VfsRename(const char *from, const char *to);     /* same volume only; ST_UNSUPPORTED otherwise */

/* Short user-visible name of a disk or partition device: "hd0", "hd0p1". */
bool    DevNameOf(const DEVICE_OBJECT *dev, char *out, size_t cap);

/* Rust FAT32 driver entry points (fat32rs). */
int32_t fat32_mount(const BLOCK_OPS *ops, void **ctx);
int32_t fat32_stat(void *ctx, const char *path, FILE_INFO *out);
int32_t fat32_list(void *ctx, const char *path, FS_DIR_CB cb, void *cbctx);
int32_t fat32_read(void *ctx, const char *path, uint64_t off, void *buf, size_t len, size_t *done);
int32_t fat32_write(void *ctx, const char *path, uint64_t off, const void *buf, size_t len, size_t *done);
int32_t fat32_create(void *ctx, const char *path, int32_t is_dir);
int32_t fat32_remove(void *ctx, const char *path);
int32_t fat32_truncate(void *ctx, const char *path, uint64_t size);
int32_t fat32_rename(void *ctx, const char *from, const char *to);
int32_t fat32_info(void *ctx, VOLUME_INFO *out);
void    fat32_set_clock(uint16_t date, uint16_t time);

#endif
