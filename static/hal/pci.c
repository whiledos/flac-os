/* Hal: PCI bus enumeration through configuration mechanism #1 (ports 0xCF8/0xCFC). */
#include "hal.h"
#include "ke.h"
#include "rtl.h"

#define MAX_PCI 48

static HAL_PCI_DEV Devs[MAX_PCI];
static int NDevs;

static uint32_t CfgRead(int bus, int dev, int fn, int off)
{
    outl(0xCF8, 0x80000000u | ((uint32_t)bus << 16) | ((uint32_t)dev << 11) | ((uint32_t)fn << 8) | (uint32_t)(off & 0xFC));
    return inl(0xCFC);
}

static const char *DeviceName(const HAL_PCI_DEV *d)
{
    static const struct { uint16_t v, d; const char *name; } known[] = {
        { 0x8086, 0x1237, "Intel 440FX host bridge" },    { 0x8086, 0x7000, "Intel PIIX3 ISA bridge" },
        { 0x8086, 0x7010, "Intel PIIX3 IDE controller" }, { 0x8086, 0x7113, "Intel PIIX4 power management" },
        { 0x8086, 0x29C0, "Intel Q35 host bridge" },      { 0x8086, 0x2918, "Intel ICH9 ISA bridge" },
        { 0x8086, 0x2922, "Intel ICH9 AHCI controller" }, { 0x8086, 0x100E, "Intel 82540EM (e1000) network" },
        { 0x1234, 0x1111, "Bochs VGA adapter" },          { 0x10EC, 0x8139, "Realtek RTL8139 network" },
        { 0x1B36, 0x0010, "Red Hat NVMe controller" },    { 0x1AF4, 0x1000, "Virtio network" },
        { 0x1AF4, 0x1001, "Virtio block" },               { 0x1AF4, 0x1050, "Virtio GPU" },
    };
    for (size_t i = 0; i < ARRAY_SIZE(known); i++)
        if (known[i].v == d->vendor && known[i].d == d->device) return known[i].name;
    switch (d->class_code) {
    case 0x01: return "Storage controller";
    case 0x02: return "Network controller";
    case 0x03: return "Display controller";
    case 0x04: return "Multimedia device";
    case 0x06: return d->subclass == 0 ? "Host bridge" : d->subclass == 1 ? "ISA bridge" : "PCI bridge";
    case 0x0C: return "Serial bus controller";
    default:   return "PCI device";
    }
}

void HalPciInit(void)
{
    NDevs = 0;
    for (int bus = 0; bus < 8; bus++)
        for (int dev = 0; dev < 32; dev++) {
            uint32_t id0 = CfgRead(bus, dev, 0, 0);
            if ((id0 & 0xFFFF) == 0xFFFF) continue;
            uint32_t hdr = (CfgRead(bus, dev, 0, 0x0C) >> 16) & 0xFF;
            int nfn = (hdr & 0x80) ? 8 : 1;
            for (int fn = 0; fn < nfn && NDevs < MAX_PCI; fn++) {
                uint32_t id = CfgRead(bus, dev, fn, 0);
                if ((id & 0xFFFF) == 0xFFFF) continue;
                uint32_t cls = CfgRead(bus, dev, fn, 8), irq = CfgRead(bus, dev, fn, 0x3C);
                HAL_PCI_DEV *d = &Devs[NDevs++];
                d->bus = (uint8_t)bus; d->dev = (uint8_t)dev; d->fn = (uint8_t)fn;
                d->vendor = (uint16_t)id; d->device = (uint16_t)(id >> 16);
                d->class_code = (uint8_t)(cls >> 24); d->subclass = (uint8_t)(cls >> 16); d->prog_if = (uint8_t)(cls >> 8);
                d->irq = (uint8_t)irq;
                d->bar0 = CfgRead(bus, dev, fn, 0x10);
                d->bar1 = CfgRead(bus, dev, fn, 0x14);
                strlcpy(d->name, DeviceName(d), sizeof(d->name));
            }
        }
    KeLog("pci", "%d device(s) found", NDevs);
}

uint32_t HalPciCfgRead(const HAL_PCI_DEV *d, int off) { return CfgRead(d->bus, d->dev, d->fn, off); }

void HalPciEnableBusMaster(const HAL_PCI_DEV *d)
{
    uint32_t addr = 0x80000000u | ((uint32_t)d->bus << 16) | ((uint32_t)d->dev << 11) | ((uint32_t)d->fn << 8) | 4;
    outl(0xCF8, addr);
    uint32_t v = inl(0xCFC) & 0xFFFF;                  /* command only: the upper half is write-1-to-clear status */
    outl(0xCF8, addr);
    outl(0xCFC, v | 0x7);
}

uint64_t HalRandom64(void)
{
    static uint64_t state;
    static int has_rdrand = -1;
    uint32_t lo, hi, ok = 0;
    uint64_t r = 0;
    if (has_rdrand < 0) {                               /* CPUID.1:ECX[30] - qemu64 does not have it */
        uint32_t a = 1, b, c, d;
        __asm__ volatile("cpuid" : "+a"(a), "=b"(b), "=c"(c), "=d"(d));
        has_rdrand = (c >> 30) & 1;
    }
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    state ^= ((uint64_t)hi << 32) | lo;
    if (has_rdrand) __asm__ volatile("rdrand %0; setc %b1" : "=r"(r), "=q"(ok) : : "cc");
    state = state * 6364136223846793005ULL + 1442695040888963407ULL;
    return state ^ (ok ? r : 0) ^ (state >> 29);
}

int HalPciCount(void) { return NDevs; }
const HAL_PCI_DEV *HalPciAt(int i) { return i >= 0 && i < NDevs ? &Devs[i] : 0; }
