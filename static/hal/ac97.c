/*
 * Hal: Intel AC'97 audio (82801AA, which QEMU emulates as "AC97", and the ICH family). One output stream:
 * 48 kHz, 16-bit, stereo, played through the bus-master DMA engine from a ring of 32 buffers of 8 KiB (about
 * 1.4 s). HalAudioWrite() copies PCM into the ring and sleeps while it is full; when the engine runs dry it
 * stops by itself and the next write restarts it.
 */
#include "hal.h"
#include "ke.h"
#include "mm.h"
#include "rtl.h"

/* mixer (NAM, BAR0) */
#define NAM_RESET       0x00
#define NAM_MASTER      0x02
#define NAM_PCM_OUT     0x18
#define NAM_EXT_ID      0x28
#define NAM_EXT_CTRL    0x2A
#define NAM_DAC_RATE    0x2C

/* bus master (NABM, BAR1) */
#define PO_BDBAR        0x10
#define PO_CIV          0x14
#define PO_LVI          0x15
#define PO_SR           0x16
#define PO_CR           0x1B
#define GLOB_CNT        0x2C
#define GLOB_STA        0x30

#define SR_DCH          0x01                 /* DMA controller halted */
#define CR_RPBM         0x01                 /* run */
#define CR_RR           0x02                 /* reset the register box */

#define NBUF            32
#define BUF_BYTES       8192

typedef struct __attribute__((packed)) { uint32_t addr; uint16_t samples; uint16_t flags; } BDL_ENTRY;

static uint16_t Nam, Nabm;
static bool Ready, Running;
static BDL_ENTRY *Bdl;
static uint64_t BdlPhys, BufPhys;
static uint8_t *Buf;
static int Next;                             /* buffer the next write goes into */
static int Volume = 70;

static const uint16_t KnownIds[] = { 0x2415, 0x2425, 0x2445, 0x2485, 0x24C5, 0x266E, 0x27DE, 0x7195 };

bool HalAudioPresent(void) { return Ready; }
int  HalAudioRate(void) { return 48000; }
int  HalAudioVolume(void) { return Volume; }

void HalAudioSetVolume(int pct)
{
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    Volume = pct;
    if (!Ready) return;
    int attn = (100 - pct) * 31 / 100;       /* 0 = 0 dB .. 31 = -46.5 dB, steps of 1.5 dB */
    outw(Nam + NAM_MASTER, pct == 0 ? 0x8000 : (uint16_t)(attn | attn << 8));
}

bool HalAudioInit(void)
{
    const HAL_PCI_DEV *d = 0;
    for (int i = 0; i < HalPciCount() && !d; i++) {
        const HAL_PCI_DEV *p = HalPciAt(i);
        if (p->vendor != 0x8086) continue;
        for (size_t k = 0; k < ARRAY_SIZE(KnownIds); k++) if (p->device == KnownIds[k]) d = p;
    }
    if (!d || !(d->bar0 & 1) || !(d->bar1 & 1)) return false;
    Nam = (uint16_t)(d->bar0 & 0xFFFC);
    Nabm = (uint16_t)(d->bar1 & 0xFFFC);
    HalPciEnableBusMaster(d);

    outl(Nabm + GLOB_CNT, 0x02);             /* release the AC-link from cold reset */
    for (int i = 0; i < 500 && !(inl(Nabm + GLOB_STA) & 0x100); i++) HalSleepMs(1);   /* primary codec ready */
    if (!(inl(Nabm + GLOB_STA) & 0x100)) { KeLog("ac97", "codec does not answer"); return false; }
    outw(Nam + NAM_RESET, 0);
    HalSleepMs(5);
    outw(Nam + NAM_PCM_OUT, 0x0808);
    if (inw(Nam + NAM_EXT_ID) & 1) {         /* variable rate audio: make sure the DAC runs at 48 kHz */
        outw(Nam + NAM_EXT_CTRL, (uint16_t)(inw(Nam + NAM_EXT_CTRL) | 1));
        outw(Nam + NAM_DAC_RATE, 48000);
    }

    BdlPhys = MmAllocPages(1);
    BufPhys = MmAllocPages(NBUF * BUF_BYTES / PAGE_SIZE);
    if (!BdlPhys || !BufPhys || BdlPhys > 0xFFFFFFFFull || BufPhys + NBUF * BUF_BYTES > 0xFFFFFFFFull) {
        KeLog("ac97", "no DMA memory below 4 GiB");
        return false;
    }
    Bdl = MmPhysToVirt(BdlPhys);
    Buf = MmPhysToVirt(BufPhys);
    memset(Bdl, 0, PAGE_SIZE);
    memset(Buf, 0, NBUF * BUF_BYTES);
    Ready = true;
    HalAudioSetVolume(Volume);
    KeLog("ac97", "%02x:%02x.%x, 48 kHz 16-bit stereo, NAM %x NABM %x", d->bus, d->dev, d->fn, Nam, Nabm);
    return true;
}

static void EngineReset(void)
{
    outb(Nabm + PO_CR, CR_RR);
    for (int i = 0; i < 100 && (inb(Nabm + PO_CR) & CR_RR); i++) HalSleepMs(1);
    outl(Nabm + PO_BDBAR, (uint32_t)BdlPhys);
    Next = 0;
}

void HalAudioStop(void)
{
    if (!Ready) return;
    outb(Nabm + PO_CR, 0);
    Running = false;
    EngineReset();
}

/* Waits until everything queued has been played. */
void HalAudioDrain(void)
{
    if (!Ready) return;
    for (int i = 0; Running && i < 3000; i++) {      /* at most ~6 s: the ring holds 1.4 s */
        if (inb(Nabm + PO_SR) & SR_DCH) { Running = false; break; }
        KeSleepMs(2);
    }
}

/* Queues 16-bit stereo 48 kHz PCM; returns the number of bytes accepted (whole frames), or -1. */
long HalAudioWrite(const void *pcm, size_t bytes)
{
    if (!Ready) return -1;
    const uint8_t *p = pcm;
    size_t done = 0;
    while (bytes - done >= 4) {
        size_t chunk = bytes - done > BUF_BYTES ? BUF_BYTES : bytes - done;
        chunk &= ~(size_t)3;
        for (;;) {                                   /* wait for a free buffer */
            if (Running && (inb(Nabm + PO_SR) & SR_DCH)) Running = false;   /* the engine ran dry */
            if (!Running) break;
            int civ = inb(Nabm + PO_CIV) & (NBUF - 1);
            if (((Next - civ) & (NBUF - 1)) < NBUF - 2) break;
            KeSleepMs(2);
        }
        if (!Running) EngineReset();
        memcpy(Buf + (size_t)Next * BUF_BYTES, p + done, chunk);
        Bdl[Next].addr = (uint32_t)(BufPhys + (uint64_t)Next * BUF_BYTES);
        Bdl[Next].samples = (uint16_t)(chunk / 2);
        Bdl[Next].flags = 0;
        outb(Nabm + PO_LVI, (uint8_t)Next);
        if (!Running) { outb(Nabm + PO_CR, CR_RPBM); Running = true; }
        Next = (Next + 1) & (NBUF - 1);
        done += chunk;
    }
    return (long)done;
}

/* Plays PCM of any common format: 8-bit unsigned or 16-bit signed, mono or stereo, any rate - converted to the
 * output format with linear interpolation. Returns the number of input frames consumed, or -1. */
long HalAudioPlayPcm(const void *data, size_t frames, int rate, int channels, int bits)
{
    if (!Ready || rate < 4000 || rate > 192000 || (channels != 1 && channels != 2) || (bits != 8 && bits != 16)) return -1;
    if (rate == 48000 && channels == 2 && bits == 16) return HalAudioWrite(data, frames * 4) / 4;
    int16_t out[4096];                                   /* 2048 frames per block */
    uint64_t total = (uint64_t)frames * 48000 / (uint64_t)rate;
    uint64_t step = ((uint64_t)rate << 16) / 48000, pos = 0;
    const uint8_t *u8 = data;
    const int16_t *s16 = data;
    for (uint64_t o = 0; o < total; ) {
        int n = total - o > 2048 ? 2048 : (int)(total - o);
        for (int i = 0; i < n; i++, pos += step) {
            size_t i0 = (size_t)(pos >> 16);
            if (i0 >= frames) i0 = frames - 1;
            size_t i1 = i0 + 1 < frames ? i0 + 1 : i0;
            int frac = (int)(pos & 0xFFFF);
            for (int c = 0; c < 2; c++) {
                int ch = channels == 1 ? 0 : c;
                int a, b;
                if (bits == 16) { a = s16[i0 * (size_t)channels + (size_t)ch]; b = s16[i1 * (size_t)channels + (size_t)ch]; }
                else { a = ((int)u8[i0 * (size_t)channels + (size_t)ch] - 128) << 8; b = ((int)u8[i1 * (size_t)channels + (size_t)ch] - 128) << 8; }
                out[2 * i + c] = (int16_t)(a + (int)(((int64_t)(b - a) * frac) >> 16));
            }
        }
        if (HalAudioWrite(out, (size_t)n * 4) < 0) return -1;
        o += (uint64_t)n;
    }
    return (long)frames;
}

/* Integer sine: phase 0..1023 is one period, result -32767..32767 (Bhaskara's approximation, error < 0.2 %). */
int HalAudioSine(unsigned phase)
{
    phase &= 1023;
    bool neg = phase >= 512;
    int x = (int)(phase & 511) * 180 / 512;               /* degrees, 0..179 */
    int num = 4 * x * (180 - x), den = 40500 - x * (180 - x);
    int v = (int)((int64_t)32767 * num / den);
    return neg ? -v : v;
}