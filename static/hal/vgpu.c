/*
 * Hal: virtio-gpu (2D) display driver, virtio 1.0 over PCI.
 *
 * Why: a VGA-class adapter is polled by the emulator on a fixed ~30 ms timer, so no matter how fast the
 * desktop draws, the host window refreshes at ~30 Hz. With virtio-gpu the guest pushes every frame itself
 * (TRANSFER_TO_HOST_2D + RESOURCE_FLUSH), so the host window updates as fast as frames are produced.
 *
 * The scan-out buffer is ordinary RAM that user space maps as its framebuffer; HalVgpuFlush() publishes a
 * rectangle of it. Queue 0 (the control queue) is driven synchronously by polling the used ring.
 */
#include "hal.h"
#include "mm.h"
#include "proc.h"
#include "ke.h"
#include "rtl.h"

typedef struct __attribute__((packed)) { uint32_t type, flags; uint64_t fence; uint32_t ctx, pad; } GHDR;
typedef struct __attribute__((packed)) { uint32_t x, y, w, h; } GRECT;

#define CMD_CREATE_2D   0x0101
#define CMD_FLUSH       0x0104
#define CMD_SET_SCANOUT 0x0103
#define CMD_TRANSFER    0x0105
#define CMD_ATTACH      0x0106
#define RESP_OK_NODATA  0x1100
#define FORMAT_B8G8R8X8 2
#define RES_ID          1
static uint32_t CurRes = RES_ID;

typedef struct { uint64_t addr; uint32_t len; uint16_t flags, next; } VDESC;
#define VF_NEXT  1
#define VF_WRITE 2

static volatile uint8_t *Common;               /* virtio_pci_common_cfg */
static volatile uint8_t *NotifyBase;
static uint32_t NotifyMult;
static uint16_t QSize, QNotifyOff;
static VDESC *Desc;
static volatile uint16_t *Avail, *Used;        /* avail: flags, idx, ring[] ; used: flags, idx, ring[] (id, len) */
static uint16_t AvailIdx, LastUsed;
static uint8_t *Dma;                           /* command / response slots */
static uint64_t DmaPhys;

static bool Active;
static uint32_t Width, Height;
static uint32_t *Backing;
static uint64_t BackingPhys;

#define C8(off)  (*(volatile uint8_t  *)(Common + (off)))
#define C16(off) (*(volatile uint16_t *)(Common + (off)))
#define C32(off) (*(volatile uint32_t *)(Common + (off)))
#define C64(off) (*(volatile uint64_t *)(Common + (off)))

bool HalVgpuActive(void) { return Active; }
uint32_t HalVgpuWidth(void) { return Width; }
uint32_t HalVgpuHeight(void) { return Height; }
uint64_t HalVgpuBackingPhys(void) { return BackingPhys; }
size_t HalVgpuBackingBytes(void) { return (size_t)Width * Height * 4; }

static inline void Barrier(void) { __asm__ volatile("mfence" : : : "memory"); }

/* Queues up to two requests (slot 0 and slot 1: command at slot*512, response at slot*512 + 256) and waits for them. */
static bool Submit(int n, const uint32_t cmd_len[2], uint32_t resp_len)
{
    for (int s = 0; s < n; s++) {
        uint16_t d = (uint16_t)(2 * s);
        Desc[d].addr = DmaPhys + (uint64_t)s * 512; Desc[d].len = cmd_len[s]; Desc[d].flags = VF_NEXT; Desc[d].next = (uint16_t)(d + 1);
        Desc[d + 1].addr = DmaPhys + (uint64_t)s * 512 + 256; Desc[d + 1].len = resp_len; Desc[d + 1].flags = VF_WRITE; Desc[d + 1].next = 0;
        memset(Dma + (size_t)s * 512 + 256, 0, 32);
        ((volatile uint16_t *)Avail)[2 + (AvailIdx % QSize)] = d;
        AvailIdx++;
    }
    Barrier();
    ((volatile uint16_t *)Avail)[1] = AvailIdx;
    Barrier();
    *(volatile uint16_t *)(NotifyBase + (size_t)QNotifyOff * NotifyMult) = 0;

    uint64_t deadline = HalUptimeMs() + 1000;
    uint16_t want = (uint16_t)(LastUsed + n);
    while (((volatile uint16_t *)Used)[1] != want) {
        if (HalUptimeMs() > deadline) return false;
        __asm__ volatile("pause");
        Barrier();
    }
    LastUsed = want;
    for (int s = 0; s < n; s++) {
        const GHDR *r = (const GHDR *)(Dma + (size_t)s * 512 + 256);
        if (r->type != RESP_OK_NODATA) return false;
    }
    return true;
}

static void Splash(void);

static bool Cmd1(uint32_t len)
{
    uint32_t l[2] = { len, 0 };
    return Submit(1, l, sizeof(GHDR));
}

static uint32_t CfgDword(const HAL_PCI_DEV *d, int off) { return HalPciCfgRead(d, off); }

bool HalVgpuInit(uint32_t width, uint32_t height)
{
    const HAL_PCI_DEV *d = 0;
    for (int i = 0; i < HalPciCount(); i++) {
        const HAL_PCI_DEV *p = HalPciAt(i);
        if (p->vendor == 0x1AF4 && p->device == 0x1050) { d = p; break; }
    }
    if (!d) return false;
    HalPciEnableBusMaster(d);

    uint64_t common_phys = 0, notify_phys = 0;
    uint32_t common_len = 0, notify_len = 0;
    for (uint32_t ptr = CfgDword(d, 0x34) & 0xFF, guard = 0; ptr && guard < 32; guard++) {
        uint32_t c0 = CfgDword(d, (int)ptr);
        if ((c0 & 0xFF) == 0x09) {                              /* vendor specific: a virtio capability */
            unsigned type = (c0 >> 24) & 0xFF;
            unsigned bar = CfgDword(d, (int)ptr + 4) & 0xFF;
            uint32_t off = CfgDword(d, (int)ptr + 8), len = CfgDword(d, (int)ptr + 12);
            uint32_t bv = CfgDword(d, 0x10 + 4 * (int)bar);
            if (!(bv & 1) && bar < 6) {
                uint64_t base = bv & ~0xFull;
                if ((bv & 6) == 4) base |= (uint64_t)CfgDword(d, 0x14 + 4 * (int)bar) << 32;
                if (type == 1) { common_phys = base + off; common_len = len; }
                if (type == 2) { notify_phys = base + off; notify_len = len; NotifyMult = CfgDword(d, (int)ptr + 16); }
            }
        }
        ptr = (c0 >> 8) & 0xFF;
    }
    if (!common_phys || !notify_phys) { KeLog("vgpu", "virtio capabilities not found"); return false; }
    Common = MmMapMmio(common_phys, common_len < 0x40 ? 0x40 : common_len);
    NotifyBase = MmMapMmio(notify_phys, notify_len < 0x10 ? 0x10 : notify_len);
    if (!Common || !NotifyBase) return false;

    /* device initialisation (virtio 1.0, section 3.1) */
    C8(0x14) = 0;                                               /* reset */
    for (int i = 0; i < 100000 && C8(0x14); i++) { }
    C8(0x14) = 1;                                               /* ACKNOWLEDGE */
    C8(0x14) = 3;                                               /* + DRIVER */
    C32(0x00) = 1;                                              /* feature bits 32..63: need VERSION_1 */
    if (!(C32(0x04) & 1)) { KeLog("vgpu", "legacy device, not supported"); return false; }
    C32(0x08) = 0; C32(0x0C) = 0;
    C32(0x08) = 1; C32(0x0C) = 1;                               /* accept VERSION_1 only */
    C8(0x14) = 0x0B;                                            /* + FEATURES_OK */
    if (!(C8(0x14) & 0x08)) { KeLog("vgpu", "features rejected"); return false; }

    C16(0x16) = 0;                                              /* queue 0: controlq */
    QSize = C16(0x18);
    if (QSize < 4 || QSize > 256) { KeLog("vgpu", "odd queue size %u", QSize); return false; }
    uint64_t q_phys = MmAllocPages(3), dma_phys = MmAllocPages(1);
    if (!q_phys || !dma_phys) return false;
    memset(MmPhysToVirt(q_phys), 0, 3 * PAGE_SIZE);
    memset(MmPhysToVirt(dma_phys), 0, PAGE_SIZE);
    Desc = MmPhysToVirt(q_phys);
    Avail = (volatile uint16_t *)MmPhysToVirt(q_phys + PAGE_SIZE);
    Used = (volatile uint16_t *)MmPhysToVirt(q_phys + 2 * PAGE_SIZE);
    Dma = MmPhysToVirt(dma_phys); DmaPhys = dma_phys;
    C64(0x20) = q_phys; C64(0x28) = q_phys + PAGE_SIZE; C64(0x30) = q_phys + 2 * PAGE_SIZE;
    QNotifyOff = C16(0x1E);
    C16(0x1C) = 1;                                              /* enable the queue */
    C8(0x14) = 0x0F;                                            /* + DRIVER_OK */

    /* the scan-out resource, backed by contiguous RAM */
    Width = width; Height = height;
    size_t pages = ((size_t)width * height * 4 + PAGE_SIZE - 1) / PAGE_SIZE;
    BackingPhys = MmAllocPages(pages);
    if (!BackingPhys) { KeLog("vgpu", "no memory for the %ux%u buffer", width, height); return false; }
    Backing = MmPhysToVirt(BackingPhys);
    memset(Backing, 0, pages * PAGE_SIZE);

    struct __attribute__((packed)) { GHDR h; uint32_t res, format, w, hgt; } *create = (void *)Dma;
    memset(create, 0, sizeof(*create));
    create->h.type = CMD_CREATE_2D; create->res = RES_ID; create->format = FORMAT_B8G8R8X8; create->w = width; create->hgt = height;
    if (!Cmd1(sizeof(*create))) { KeLog("vgpu", "RESOURCE_CREATE_2D failed"); return false; }

    struct __attribute__((packed)) { GHDR h; uint32_t res, n; uint64_t addr; uint32_t len, pad; } *att = (void *)Dma;
    memset(att, 0, sizeof(*att));
    att->h.type = CMD_ATTACH; att->res = CurRes; att->n = 1; att->addr = BackingPhys; att->len = (uint32_t)(width * height * 4);
    if (!Cmd1(sizeof(*att))) { KeLog("vgpu", "RESOURCE_ATTACH_BACKING failed"); return false; }

    struct __attribute__((packed)) { GHDR h; GRECT r; uint32_t scanout, res; } *so = (void *)Dma;
    memset(so, 0, sizeof(*so));
    so->h.type = CMD_SET_SCANOUT; so->r = (GRECT){ 0, 0, width, height }; so->scanout = 0; so->res = RES_ID;
    if (!Cmd1(sizeof(*so))) { KeLog("vgpu", "SET_SCANOUT failed"); return false; }

    Active = true;
    Splash();
    KeLog("vgpu", "virtio-gpu %ux%u, frames are pushed by the guest", width, height);
    return true;
}

/* Switches to a new resolution: a fresh resource and buffer become the scan-out. The old buffer stays allocated
 * (user space still maps it until it re-maps), which costs a few MiB per change. */
bool HalVgpuSetMode(uint32_t width, uint32_t height)
{
    static uint32_t NextRes = RES_ID + 1;
    if (!Active || width < 640 || height < 480 || width > 2560 || height > 1600) return false;
    size_t pages = ((size_t)width * height * 4 + PAGE_SIZE - 1) / PAGE_SIZE;
    uint64_t phys = MmAllocPages(pages);
    if (!phys) return false;
    memset(MmPhysToVirt(phys), 0, pages * PAGE_SIZE);
    uint32_t res = NextRes++;

    struct __attribute__((packed)) { GHDR h; uint32_t res, format, w, hgt; } *create = (void *)Dma;
    memset(create, 0, sizeof(*create));
    create->h.type = CMD_CREATE_2D; create->res = res; create->format = FORMAT_B8G8R8X8; create->w = width; create->hgt = height;
    if (!Cmd1(sizeof(*create))) return false;
    struct __attribute__((packed)) { GHDR h; uint32_t res, n; uint64_t addr; uint32_t len, pad; } *att = (void *)Dma;
    memset(att, 0, sizeof(*att));
    att->h.type = CMD_ATTACH; att->res = res; att->n = 1; att->addr = phys; att->len = (uint32_t)(width * height * 4);
    if (!Cmd1(sizeof(*att))) return false;
    struct __attribute__((packed)) { GHDR h; GRECT r; uint32_t scanout, res; } *so = (void *)Dma;
    memset(so, 0, sizeof(*so));
    so->h.type = CMD_SET_SCANOUT; so->r = (GRECT){ 0, 0, width, height }; so->scanout = 0; so->res = res;
    if (!Cmd1(sizeof(*so))) return false;

    CurRes = res; Width = width; Height = height; Backing = MmPhysToVirt(phys); BackingPhys = phys;
    KeBoot.fb.width = width; KeBoot.fb.height = height; KeBoot.fb.pitch = width * 4;
    KeLog("vgpu", "mode set to %ux%u", width, height);
    return true;
}

/* Gives the display back to the firmware framebuffer (SET_SCANOUT with resource 0 disables the virtio scan-out). */
void HalVgpuRelease(void)
{
    if (!Active) return;
    struct __attribute__((packed)) { GHDR h; GRECT r; uint32_t scanout, res; } *so = (void *)Dma;
    memset(so, 0, sizeof(*so));
    so->h.type = CMD_SET_SCANOUT; so->scanout = 0; so->res = 0;
    Cmd1(sizeof(*so));
    Active = false;
}

/* Boot splash: the FlacOS mark on a dark gradient, drawn straight into the scan-out buffer. */
static void Splash(void)
{
    static const int L[3][4] = { { -36, 0, 0, -36 }, { -28, 28, 28, -28 }, { 0, 36, 36, 0 } };
    const int size = 120, R = 60, hw = 25;
    for (uint32_t y = 0; y < Height; y++) {
        uint32_t t = y * 255 / Height;
        uint32_t row = ((14 + t * 14 / 255) << 16) | ((15 + t * 14 / 255) << 8) | (20 + t * 26 / 255);
        for (uint32_t x = 0; x < Width; x++) Backing[(size_t)y * Width + x] = row;
    }
    int cx = (int)Width / 2, cy = (int)Height / 2;
    for (int py = -R; py < R; py++)
        for (int px = -R; px < R; px++) {
            int hit = 0;
            for (int sy = 0; sy < 4; sy++)
                for (int sx = 0; sx < 4; sx++) {
                    int X = px * 4 + sx, Y = py * 4 + sy;
                    for (int i = 0; i < 3; i++) {
                        int ax = L[i][0] * size / 24, ay = L[i][1] * size / 24;
                        int bx = L[i][2] * size / 24 - ax, by = L[i][3] * size / 24 - ay;
                        int t = (X - ax) * bx + (Y - ay) * by, len2 = bx * bx + by * by;
                        if (t < 0) t = 0; else if (t > len2) t = len2;
                        int qx = ax + bx * t / len2 - X, qy = ay + by * t / len2 - Y;
                        if (qx * qx + qy * qy <= hw * hw) { hit++; break; }
                    }
                }
            if (!hit) continue;
            uint32_t *d = &Backing[(size_t)(cy + py) * Width + (uint32_t)(cx + px)];
            uint32_t bg = *d, a = (uint32_t)hit * 255 / 16, fg = 0x6C5CE7;
            uint32_t r = (((bg >> 16) & 255) * (255 - a) + ((fg >> 16) & 255) * a) / 255;
            uint32_t g = (((bg >> 8) & 255) * (255 - a) + ((fg >> 8) & 255) * a) / 255;
            uint32_t b = ((bg & 255) * (255 - a) + (fg & 255) * a) / 255;
            *d = (r << 16) | (g << 8) | b;
        }
    HalVgpuFlush(0, 0, Width, Height);
}

/* Number of complete host updates (transfer + flush) the device accepts in 'ms' milliseconds. */
uint32_t HalVgpuBenchmark(uint32_t ms)
{
    if (!Active) return 0;
    uint64_t end = HalUptimeMs() + ms;
    uint32_t n = 0;
    while (HalUptimeMs() < end) { HalVgpuFlush(0, 0, 64, 64); n++; }
    return n;
}

void HalVgpuFlush(uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    if (!Active || x >= Width || y >= Height) return;
    if (x + w > Width) w = Width - x;
    if (y + h > Height) h = Height - y;
    if (!w || !h) return;
    struct __attribute__((packed)) { GHDR h; GRECT r; uint64_t offset; uint32_t res, pad; } *t = (void *)Dma;
    struct __attribute__((packed)) { GHDR h; GRECT r; uint32_t res, pad; } *f = (void *)(Dma + 512);
    memset(t, 0, sizeof(*t)); memset(f, 0, sizeof(*f));
    t->h.type = CMD_TRANSFER; t->r = (GRECT){ x, y, w, h }; t->offset = ((uint64_t)y * Width + x) * 4; t->res = CurRes;
    f->h.type = CMD_FLUSH; f->r = (GRECT){ x, y, w, h }; f->res = CurRes;
    uint32_t l[2] = { sizeof(*t), sizeof(*f) };
    Submit(2, l, sizeof(GHDR));
}
