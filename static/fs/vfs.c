/*
 * Vfs: a single POSIX-style tree built from a mount table.
 *
 * Block volumes found under \Device are probed by the file system drivers; the
 * one that holds /boot becomes "/", the rest go to /mnt/<name>. Path
 * operations pick the mount with the longest matching prefix and hand the
 * remainder to its driver.
 */
#include "fs.h"
#include "ke.h"
#include "mm.h"
#include "rtl.h"

#define MAX_MOUNTS 12

static VOLUME Mounts[MAX_MOUNTS];
static int    MountCount;

static const FS_DRIVER *const BlockFsds[] = { &Fat32Fsd };
static const FS_DRIVER *const AllFsds[]   = { &Fat32Fsd };

static int32_t BlkRead(void *ctx, uint64_t lba, uint32_t n, void *buf)
{
    return IoSectors(ctx, false, lba, n, buf);
}

static int32_t BlkWrite(void *ctx, uint64_t lba, uint32_t n, const void *buf)
{
    return IoSectors(ctx, true, lba, n, (void *)buf);
}

/* ---- device naming ("sda", "sda1") ---------------------------------------------- */

static int ParseTrailingInt(const char *s)
{
    int v = 0;
    while (*s && !RtlIsDigit(*s)) s++;
    while (RtlIsDigit(*s)) v = v * 10 + (*s++ - '0');
    return v;
}

bool DevNameOf(const DEVICE_OBJECT *dev, char *out, size_t cap)
{
    if ((dev->dev_type != DEV_DISK && dev->dev_type != DEV_PARTITION) || !dev->hdr.parent) return false;
    int disk = ParseTrailingInt(dev->hdr.parent->name);
    int part = ParseTrailingInt(dev->hdr.name);
    if (part == 0) RtlFormat(out, cap, "hd%d", disk);
    else           RtlFormat(out, cap, "hd%dp%d", disk, part);
    return true;
}

/* ---- mounting --------------------------------------------------------------------- */

typedef struct CANDIDATE { DEVICE_OBJECT *dev; const FS_DRIVER *fsd; void *ctx; VOLUME_INFO info; } CANDIDATE;
static CANDIDATE Cands[MAX_MOUNTS];
static int CandCount;

static void TryMount(OBJECT *o, int depth, void *unused)
{
    (void)depth; (void)unused;
    if (o->type != OB_TYPE_DEVICE || CandCount >= MAX_MOUNTS) return;
    DEVICE_OBJECT *dev = (DEVICE_OBJECT *)o;
    if (dev->dev_type != DEV_PARTITION || dev->vol) return;

    BLOCK_OPS ops = { dev, BlkRead, BlkWrite, dev->sector_size, dev->sector_count };
    for (size_t i = 0; i < ARRAY_SIZE(BlockFsds); i++) {
        void *ctx = 0;
        if (BlockFsds[i]->mount(&ops, &ctx) != ST_OK) continue;
        CANDIDATE *c = &Cands[CandCount++];
        c->dev = dev; c->fsd = BlockFsds[i]; c->ctx = ctx;
        BlockFsds[i]->info(ctx, &c->info);
        return;
    }
}

static VOLUME *AddMount(const char *path, const FS_DRIVER *fsd, void *ctx, DEVICE_OBJECT *dev,
                        const char *devname, const VOLUME_INFO *info)
{
    if (MountCount >= MAX_MOUNTS) return 0;
    VOLUME *v = &Mounts[MountCount++];
    memset(v, 0, sizeof(*v));
    v->dev = dev; v->fsd = fsd; v->ctx = ctx;
    strlcpy(v->mountpoint, path, sizeof(v->mountpoint));
    strlcpy(v->devname, devname, sizeof(v->devname));
    if (info) v->info = *info;
    if (dev) dev->vol = v;
    return v;
}

static void RegisterFsDrivers(void)
{
    for (size_t i = 0; i < ARRAY_SIZE(AllFsds); i++) {
        DRIVER_OBJECT *d = IoCreateDriver(AllFsds[i]->name, "File system driver");
        if (!d) continue;
        OB_SYMLINK *l = ObAllocObject(OB_TYPE_SYMLINK, sizeof(OB_SYMLINK), 0);
        if (!l) continue;
        char path[OB_PATH_MAX];
        RtlFormat(path, sizeof(path), "\\FileSystem\\%s", AllFsds[i]->name);
        RtlFormat(l->target, sizeof(l->target), "\\Driver\\%s", AllFsds[i]->name);
        if (!ST_SUCCESS(ObInsertAt(path, &l->hdr))) ExFreePool(l);
    }
}

STATUS VfsInitialize(void)
{
    RegisterFsDrivers();

    OBJECT *devroot;
    if (!ST_SUCCESS(ObLookup("\\Device", &devroot))) return ST_FAIL;
    ObWalk(devroot, TryMount, 0);

    /* The system volume is the one carrying /boot. */
    int root = -1;
    for (int i = 0; i < CandCount && root < 0; i++) {
        FILE_INFO fi;
        if (Cands[i].fsd->stat(Cands[i].ctx, "/boot", &fi) == ST_OK) root = i;
    }
    if (root < 0 && CandCount) root = 0;

    char name[24];
    if (root >= 0) {
        CANDIDATE *c = &Cands[root];
        DevNameOf(c->dev, name, sizeof(name));
        AddMount("/", c->fsd, c->ctx, c->dev, name, &c->info);
        KeLog("vfs", "/ <- %s (%s, \"%s\", %u free clusters)", name, c->fsd->type, c->info.label,
              c->info.free_clusters);
    }

    for (int i = 0; i < CandCount; i++) {
        if (i == root) continue;
        CANDIDATE *c = &Cands[i];
        DevNameOf(c->dev, name, sizeof(name));
        char path[64];
        RtlFormat(path, sizeof(path), "/mnt/%s", name);
        if (root >= 0) {
            VfsCreate("/mnt", true);
            VfsCreate(path, true);
        }
        AddMount(path, c->fsd, c->ctx, c->dev, name, &c->info);
        KeLog("vfs", "%s <- %s (%s)", path, name, c->fsd->type);
    }
    return root >= 0 ? ST_OK : ST_NO_MEDIA;
}

/* Probes block devices that were not mounted yet and mounts the new volumes under /mnt/<name>. */
int VfsRescan(void)
{
    OBJECT *devroot;
    if (!ST_SUCCESS(ObLookup("\\Device", &devroot))) return 0;
    int before = CandCount;
    ObWalk(devroot, TryMount, 0);
    int added = 0;
    for (int i = before; i < CandCount; i++) {
        CANDIDATE *c = &Cands[i];
        char name[24], path[64];
        DevNameOf(c->dev, name, sizeof(name));
        RtlFormat(path, sizeof(path), "/mnt/%s", name);
        VfsCreate("/mnt", true);
        VfsCreate(path, true);
        if (AddMount(path, c->fsd, c->ctx, c->dev, name, &c->info)) { KeLog("vfs", "%s <- %s (%s)", path, name, c->fsd->type); added++; }
    }
    return added;
}

int     VfsMountCount(void) { return MountCount; }
VOLUME *VfsMountAt(int i) { return i >= 0 && i < MountCount ? &Mounts[i] : 0; }

/* ---- paths ---------------------------------------------------------------------------- */

STATUS VfsFullPath(const char *cwd, const char *in, char *out, size_t cap)
{
    char comb[VFS_PATH_MAX * 2];
    comb[0] = 0;
    if (in[0] != '/' && cwd && cwd[0]) strlcpy(comb, cwd, sizeof(comb));
    strlcat(comb, "/", sizeof(comb));
    strlcat(comb, in, sizeof(comb));

    if (cap < 2) return ST_INVALID;
    size_t len = 0;
    out[0] = 0;

    const char *p = comb;
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        const char *e = p;
        while (*e && *e != '/') e++;
        size_t n = (size_t)(e - p);

        if (n == 1 && p[0] == '.') {
            /* skip */
        } else if (n == 2 && p[0] == '.' && p[1] == '.') {
            while (len > 0 && out[len - 1] != '/') len--;
            if (len > 0) len--;
            out[len] = 0;
        } else {
            if (len + 1 + n + 1 > cap || n > 255) return ST_INVALID;
            out[len++] = '/';
            memcpy(out + len, p, n);
            len += n;
            out[len] = 0;
        }
        p = e;
    }
    if (len == 0) { out[0] = '/'; out[1] = 0; }
    return ST_OK;
}

VOLUME *VfsFindMount(const char *abs)
{
    VOLUME *best = 0;
    size_t bestlen = 0;
    for (int i = 0; i < MountCount; i++) {
        const char *mp = Mounts[i].mountpoint;
        size_t n = strlen(mp);
        bool match;
        if (n == 1) match = true;                         /* "/" */
        else match = !strncmp(abs, mp, n) && (abs[n] == 0 || abs[n] == '/');
        if (match && (!best || n >= bestlen)) { best = &Mounts[i]; bestlen = n; }
    }
    return best;
}

void VfsNowFat(uint16_t *date, uint16_t *time)
{
    HAL_TIME t;
    HalReadRtc(&t);
    uint16_t year = t.year < 1980 ? 0 : (uint16_t)(t.year - 1980);
    *date = (uint16_t)((year << 9) | (t.month << 5) | t.day);
    *time = (uint16_t)((t.hour << 11) | (t.minute << 5) | (t.second / 2));
}

static STATUS Resolve(const char *abs, VOLUME **vol, const char **rel)
{
    if (abs[0] != '/') return ST_INVALID;
    VOLUME *v = VfsFindMount(abs);
    if (!v) return ST_NO_MEDIA;
    size_t n = strlen(v->mountpoint);
    const char *r = (n == 1) ? abs : abs + n;
    *vol = v;
    *rel = r[0] ? r : "/";
    return ST_OK;
}

static void SyncClock(const VOLUME *v)
{
    if (!v->fsd->set_clock) return;
    uint16_t d, t;
    VfsNowFat(&d, &t);
    v->fsd->set_clock(d, t);
}

#define RESOLVE(abs) VOLUME *v; const char *rel; \
    STATUS rs = Resolve(abs, &v, &rel); if (!ST_SUCCESS(rs)) return rs

STATUS VfsStat(const char *abs, FILE_INFO *fi)
{
    RESOLVE(abs);
    if (!v->fsd->stat) return ST_UNSUPPORTED;
    return v->fsd->stat(v->ctx, rel, fi);
}

STATUS VfsList(const char *abs, FS_DIR_CB cb, void *cbctx)
{
    RESOLVE(abs);
    if (!v->fsd->list) return ST_UNSUPPORTED;
    return v->fsd->list(v->ctx, rel, cb, cbctx);
}

STATUS VfsRead(const char *abs, uint64_t off, void *buf, size_t len, size_t *done)
{
    RESOLVE(abs);
    if (!v->fsd->read) return ST_UNSUPPORTED;
    return v->fsd->read(v->ctx, rel, off, buf, len, done);
}

STATUS VfsWrite(const char *abs, uint64_t off, const void *buf, size_t len, size_t *done)
{
    RESOLVE(abs);
    if (!v->fsd->write) return ST_UNSUPPORTED;
    SyncClock(v);
    return v->fsd->write(v->ctx, rel, off, buf, len, done);
}

STATUS VfsCreate(const char *abs, bool dir)
{
    RESOLVE(abs);
    if (!v->fsd->create) return ST_UNSUPPORTED;
    SyncClock(v);
    return v->fsd->create(v->ctx, rel, dir ? 1 : 0);
}

STATUS VfsRemove(const char *abs)
{
    RESOLVE(abs);
    if (!v->fsd->remove) return ST_UNSUPPORTED;
    SyncClock(v);
    return v->fsd->remove(v->ctx, rel);
}

STATUS VfsRename(const char *from, const char *to)
{
    VOLUME *v1, *v2;
    const char *r1, *r2;
    STATUS st = Resolve(from, &v1, &r1);
    if (ST_SUCCESS(st)) st = Resolve(to, &v2, &r2);
    if (!ST_SUCCESS(st)) return st;
    if (v1 != v2 || !v1->fsd->rename) return ST_UNSUPPORTED;
    SyncClock(v1);
    return v1->fsd->rename(v1->ctx, r1, r2);
}

STATUS VfsTruncate(const char *abs, uint64_t size)
{
    RESOLVE(abs);
    if (!v->fsd->truncate) return ST_UNSUPPORTED;
    SyncClock(v);
    return v->fsd->truncate(v->ctx, rel, size);
}
