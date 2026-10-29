/* \Driver\Ata - legacy IDE/PATA disks, LBA28. Transfers use bus-master DMA through the PIIX IDE controller when it is
 * there (a 64 KiB bounce buffer, one PRD entry per transfer) and fall back to PIO otherwise. */
#include "io.h"
#include "mm.h"
#include "hal.h"
#include "ke.h"
#include "rtl.h"

typedef struct ATA_DRIVE {
    uint16_t io, ctl;
    uint8_t  slave, ch;
    uint64_t sectors;
    char     model[41];
} ATA_DRIVE;

#define MAX_DISKS 4
static ATA_DRIVE Drives[MAX_DISKS];
static DEVICE_OBJECT *Disks[MAX_DISKS];
static int DiskCount;

#define ATA_ERR 0x01
#define ATA_DRQ 0x08
#define ATA_DF  0x20
#define ATA_BSY 0x80

static void Delay400ns(const ATA_DRIVE *d) { for (int i = 0; i < 4; i++) inb(d->ctl); }

static int WaitBusy(const ATA_DRIVE *d)
{
    for (int i = 0; i < 2000000; i++) {
        uint8_t s = inb(d->io + 7);
        if (!(s & ATA_BSY)) return s;
    }
    return -1;
}

static int WaitDrq(const ATA_DRIVE *d)
{
    Delay400ns(d);
    for (int i = 0; i < 2000000; i++) {
        uint8_t s = inb(d->io + 7);
        if (s & (ATA_ERR | ATA_DF)) return -1;
        if (!(s & ATA_BSY) && (s & ATA_DRQ)) return 0;
    }
    return -1;
}

/* ---- bus-master DMA ------------------------------------------------------------------------------------ */

static uint16_t BmBase;                              /* 0 = no DMA controller */
static uint8_t *Bounce;
static uint64_t BouncePhys, PrdPhys;
static volatile uint32_t *Prd;

static void DmaInit(void)
{
    for (int i = 0; i < HalPciCount(); i++) {
        const HAL_PCI_DEV *p = HalPciAt(i);
        if (p->class_code != 1 || p->subclass != 1) continue;
        uint32_t bar4 = HalPciCfgRead(p, 0x20);
        if (!(bar4 & 1)) continue;
        uint64_t raw = MmAllocPages(32), prd = MmAllocPages(1);
        if (!raw || !prd) return;
        BouncePhys = (raw * 1 + 0xFFFF) & ~0xFFFFull;               /* 64 KiB aligned, inside the 128 KiB we got */
        Bounce = MmPhysToVirt(BouncePhys);
        PrdPhys = prd; Prd = MmPhysToVirt(prd);
        HalPciEnableBusMaster(p);
        BmBase = (uint16_t)(bar4 & 0xFFFC);
        KeLog("ata", "bus-master DMA at port %x", BmBase);
        return;
    }
}

static bool DmaChunk(ATA_DRIVE *d, uint64_t lba, uint32_t n, uint8_t *p, bool write)
{
    uint16_t bm = (uint16_t)(BmBase + d->ch * 8);
    if (WaitBusy(d) < 0) return false;
    if (write) memcpy(Bounce, p, (size_t)n * 512);
    Prd[0] = (uint32_t)BouncePhys;
    Prd[1] = (((uint32_t)n * 512) & 0xFFFF) | 0x80000000u;          /* byte count (0 = 64 KiB) and end-of-table */
    outb(bm, 0);
    outb(bm + 2, 0x06);                                              /* clear the interrupt and error flags */
    outl(bm + 4, (uint32_t)PrdPhys);
    outb(bm, write ? 0x00 : 0x08);
    outb(d->io + 6, 0xE0 | (d->slave << 4) | ((lba >> 24) & 0x0F));
    Delay400ns(d);
    outb(d->io + 2, (uint8_t)n);
    outb(d->io + 3, (uint8_t)lba);
    outb(d->io + 4, (uint8_t)(lba >> 8));
    outb(d->io + 5, (uint8_t)(lba >> 16));
    outb(d->io + 7, write ? 0xCA : 0xC8);
    outb(bm, (write ? 0x00 : 0x08) | 0x01);                          /* start */
    bool ok = false;
    uint64_t deadline = HalUptimeMs() + 2000;
    while (HalUptimeMs() < deadline) {
        uint8_t st = inb(bm + 2), a = inb(d->io + 7);
        if (st & 0x02) break;                                        /* DMA error */
        if (!(st & 0x01) && !(a & ATA_BSY)) { ok = !(a & (ATA_ERR | ATA_DF)); break; }
    }
    outb(bm, 0);
    outb(bm + 2, 0x06);
    if (ok && !write) memcpy(p, Bounce, (size_t)n * 512);
    if (ok && write) { outb(d->io + 7, 0xE7); if (WaitBusy(d) < 0) ok = false; }
    return ok;
}

static STATUS AtaTransfer(ATA_DRIVE *d, uint64_t lba, uint32_t count, void *buf, bool write)
{
    if (lba + count > d->sectors || lba >= (1u << 28)) return ST_INVALID;
    uint8_t *p = buf;

    while (count) {
        uint32_t n = count > 128 ? 128 : count;
        if (BmBase && DmaChunk(d, lba, n, p, write)) { p += (size_t)n * 512; lba += n; count -= n; continue; }
        if (WaitBusy(d) < 0) return ST_IO_ERROR;
        outb(d->io + 6, 0xE0 | (d->slave << 4) | ((lba >> 24) & 0x0F));
        Delay400ns(d);
        outb(d->io + 2, (uint8_t)n);
        outb(d->io + 3, (uint8_t)lba);
        outb(d->io + 4, (uint8_t)(lba >> 8));
        outb(d->io + 5, (uint8_t)(lba >> 16));
        outb(d->io + 7, write ? 0x30 : 0x20);

        for (uint32_t i = 0; i < n; i++) {
            if (WaitDrq(d) < 0) return ST_IO_ERROR;
            if (write) outsw(d->io, p, 256); else insw(d->io, p, 256);
            p += 512;
        }
        if (write) {
            outb(d->io + 7, 0xE7);            /* flush cache */
            if (WaitBusy(d) < 0) return ST_IO_ERROR;
        }
        lba += n;
        count -= n;
    }
    return ST_OK;
}

static STATUS AtaDispatch(DEVICE_OBJECT *dev, IRP *irp)
{
    ATA_DRIVE *d = dev->ext;
    if (irp->major == IRP_MJ_FLUSH) return ST_OK;
    if ((irp->offset | irp->length) & 511) return ST_INVALID;
    STATUS st = AtaTransfer(d, irp->offset / 512, (uint32_t)(irp->length / 512),
                            irp->buffer, irp->major == IRP_MJ_WRITE);
    if (ST_SUCCESS(st)) irp->information = irp->length;
    return st;
}

static bool Identify(ATA_DRIVE *d)
{
    outb(d->ctl, 0x02);                        /* nIEN: no interrupts */
    outb(d->io + 6, 0xA0 | (d->slave << 4));
    Delay400ns(d);
    outb(d->io + 2, 0); outb(d->io + 3, 0); outb(d->io + 4, 0); outb(d->io + 5, 0);
    outb(d->io + 7, 0xEC);

    uint8_t s = inb(d->io + 7);
    if (s == 0 || s == 0xFF) return false;
    if (WaitBusy(d) < 0) return false;
    if (inb(d->io + 4) || inb(d->io + 5)) return false;   /* ATAPI / SATA signature */
    if (WaitDrq(d) < 0) return false;

    uint16_t id[256];
    insw(d->io, id, 256);
    d->sectors = (uint32_t)id[60] | ((uint32_t)id[61] << 16);
    if (!d->sectors) return false;
    for (int i = 0; i < 20; i++) {
        d->model[i * 2]     = (char)(id[27 + i] >> 8);
        d->model[i * 2 + 1] = (char)(id[27 + i] & 0xFF);
    }
    d->model[40] = 0;
    for (int i = 39; i >= 0 && d->model[i] == ' '; i--) d->model[i] = 0;
    return true;
}

int AtaDiskCount(void) { return DiskCount; }
DEVICE_OBJECT *AtaDisk(int index) { return index >= 0 && index < DiskCount ? Disks[index] : 0; }

void AtaDriverInit(void)
{
    DRIVER_OBJECT *drv = IoCreateDriver("Ata", "IDE/PATA disk driver (PIO)");
    drv->dispatch[IRP_MJ_READ]  = AtaDispatch;
    drv->dispatch[IRP_MJ_WRITE] = AtaDispatch;
    drv->dispatch[IRP_MJ_FLUSH] = AtaDispatch;

    DmaInit();
    static const struct { uint16_t io, ctl; } channels[2] = { { 0x1F0, 0x3F6 }, { 0x170, 0x376 } };

    for (int ch = 0; ch < 2; ch++) {
        for (int sl = 0; sl < 2 && DiskCount < MAX_DISKS; sl++) {
            ATA_DRIVE *d = &Drives[DiskCount];
            d->io = channels[ch].io; d->ctl = channels[ch].ctl; d->slave = (uint8_t)sl; d->ch = (uint8_t)ch;
            if (!Identify(d)) continue;

            char path[OB_PATH_MAX];
            RtlFormat(path, sizeof(path), "\\Device\\Harddisk%d\\Partition0", DiskCount);
            DEVICE_OBJECT *dev = IoCreateDevice(drv, path, DEV_DISK, d);
            if (!dev) continue;
            dev->sector_size = 512;
            dev->sector_count = d->sectors;
            strlcpy(dev->info, d->model, sizeof(dev->info));
            Disks[DiskCount] = dev;
            KeLog("ata", "Harddisk%d: %s, %llu MiB", DiskCount, d->model,
                  (unsigned long long)(d->sectors / 2048));
            DiskCount++;
        }
    }
}
