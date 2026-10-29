/* \Driver\Partmgr - splits a disk into partition devices (GPT, MBR, or a bare FAT volume). */
#include "io.h"
#include "ke.h"
#include "mm.h"
#include "rtl.h"

typedef struct PART_EXT {
    DEVICE_OBJECT *disk;
    uint64_t       first_lba;
} PART_EXT;

static DRIVER_OBJECT *PartDriver;

static STATUS PartDispatch(DEVICE_OBJECT *dev, IRP *irp)
{
    PART_EXT *p = dev->ext;
    if (irp->major == IRP_MJ_FLUSH) return ST_OK;
    uint64_t ss = dev->sector_size;
    if (irp->offset + irp->length > dev->sector_count * ss) return ST_INVALID;

    IRP fwd = *irp;
    fwd.offset = irp->offset + p->first_lba * ss;
    STATUS st = IoCallDriver(p->disk, &fwd);
    irp->information = fwd.information;
    return st;
}

static void AddPartition(DEVICE_OBJECT *disk, int disk_no, int part_no,
                         uint64_t first, uint64_t count, const char *label)
{
    PART_EXT *e = ExAllocateZeroPool(sizeof(*e));
    if (!e) return;
    e->disk = disk;
    e->first_lba = first;

    char path[OB_PATH_MAX];
    RtlFormat(path, sizeof(path), "\\Device\\Harddisk%d\\Partition%d", disk_no, part_no);
    DEVICE_OBJECT *dev = IoCreateDevice(PartDriver, path, DEV_PARTITION, e);
    if (!dev) return;
    dev->sector_size = disk->sector_size;
    dev->sector_count = count;
    strlcpy(dev->info, label, sizeof(dev->info));
    KeLog("partmgr", "Harddisk%d\\Partition%d: %s, start LBA %llu, %llu MiB", disk_no, part_no, label,
          (unsigned long long)first, (unsigned long long)(count / 2048));
}

static uint32_t Le32(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }
static uint64_t Le64(const uint8_t *p) { return Le32(p) | ((uint64_t)Le32(p + 4) << 32); }

static bool ScanGpt(DEVICE_OBJECT *disk, int disk_no)
{
    uint8_t sec[512];
    if (!ST_SUCCESS(IoSectors(disk, false, 1, 1, sec))) return false;
    if (memcmp(sec, "EFI PART", 8) != 0) return false;

    uint64_t entries_lba = Le64(sec + 72);
    uint32_t n = Le32(sec + 80), esize = Le32(sec + 84);
    if (esize < 128 || esize > 512 || n > 128) return false;

    int found = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint64_t byte = (uint64_t)i * esize;
        if (!ST_SUCCESS(IoSectors(disk, false, entries_lba + byte / 512, 1, sec))) break;
        const uint8_t *e = sec + (byte % 512);
        bool empty = true;
        for (int k = 0; k < 16; k++) if (e[k]) empty = false;
        if (empty) continue;
        uint64_t first = Le64(e + 32), last = Le64(e + 40);
        if (last < first) continue;
        AddPartition(disk, disk_no, (int)i + 1, first, last - first + 1, "GPT");
        found++;
    }
    return found > 0;
}

static bool ScanMbr(DEVICE_OBJECT *disk, int disk_no)
{
    uint8_t sec[512];
    if (!ST_SUCCESS(IoSectors(disk, false, 0, 1, sec))) return false;
    if (sec[510] != 0x55 || sec[511] != 0xAA) return false;

    int found = 0;
    for (int i = 0; i < 4; i++) {
        const uint8_t *e = sec + 446 + i * 16;
        uint32_t start = Le32(e + 8), size = Le32(e + 12);
        if (!e[4] || !size) continue;
        AddPartition(disk, disk_no, i + 1, start, size, "MBR");
        found++;
    }
    return found > 0;
}

void PartmgrScanDisk(DEVICE_OBJECT *disk, int disk_no)
{
    if (ScanGpt(disk, disk_no)) return;

    uint8_t sec[512];
    bool is_bare_fat = ST_SUCCESS(IoSectors(disk, false, 0, 1, sec)) &&
                       sec[510] == 0x55 && sec[511] == 0xAA && !memcmp(sec + 82, "FAT32", 5);
    if (!is_bare_fat && ScanMbr(disk, disk_no)) return;

    AddPartition(disk, disk_no, 1, 0, disk->sector_count, "whole disk");
}

void PartmgrDriverInit(void)
{
    PartDriver = IoCreateDriver("Partmgr", "Partition manager");
    PartDriver->dispatch[IRP_MJ_READ]  = PartDispatch;
    PartDriver->dispatch[IRP_MJ_WRITE] = PartDispatch;
    PartDriver->dispatch[IRP_MJ_FLUSH] = PartDispatch;
}
