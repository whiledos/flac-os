/*
 * Hal: Bochs VGA (the "std" VGA of QEMU/Bochs) - run-time video mode setting through the
 * VBE DISPI registers. Lets the desktop change resolution without a reboot.
 */
#include "hal.h"
#include "ke.h"

#define DISPI_INDEX 0x1CE
#define DISPI_DATA  0x1CF
#define IDX_ID      0
#define IDX_XRES    1
#define IDX_YRES    2
#define IDX_BPP     3
#define IDX_ENABLE  4
#define IDX_VIRT_W  6
#define IDX_VIRT_H  7
#define IDX_XOFF    8
#define IDX_YOFF    9
#define IDX_VRAM64K 10

static bool Present;
static uint32_t VramBytes;

static void W(uint16_t idx, uint16_t v) { outw(DISPI_INDEX, idx); outw(DISPI_DATA, v); }
static uint16_t R(uint16_t idx) { outw(DISPI_INDEX, idx); return inw(DISPI_DATA); }

void HalBgaInit(void)
{
    uint16_t id = R(IDX_ID);
    Present = id >= 0xB0C0 && id <= 0xB0C5;
    if (!Present) return;
    VramBytes = (uint32_t)R(IDX_VRAM64K) * 65536u;
    if (!VramBytes) VramBytes = 16u << 20;
    KeLog("bga", "Bochs VGA, %u MiB video memory", VramBytes >> 20);
}

bool HalBgaPresent(void) { return Present; }

void HalBgaMaxMode(uint16_t *w, uint16_t *h)
{
    uint16_t mw = 1920, mh = 1200;
    while ((uint32_t)mw * mh * 4 > VramBytes && mh > 600) { mw = (uint16_t)(mw * 3 / 4); mh = (uint16_t)(mh * 3 / 4); }
    *w = mw; *h = mh;
}

bool HalBgaSetMode(uint32_t w, uint32_t h)
{
    if (!Present || w < 640 || h < 480 || w > 2560 || h > 1600 || w * h * 4 > VramBytes) return false;
    W(IDX_ENABLE, 0);
    W(IDX_XRES, (uint16_t)w);
    W(IDX_YRES, (uint16_t)h);
    W(IDX_BPP, 32);
    W(IDX_VIRT_W, (uint16_t)w);
    W(IDX_VIRT_H, (uint16_t)h);
    W(IDX_XOFF, 0);
    W(IDX_YOFF, 0);
    W(IDX_ENABLE, 0x01 | 0x40);                        /* enabled + linear framebuffer */
    if (R(IDX_XRES) != w || R(IDX_YRES) != h) return false;
    KeBoot.fb.width = w;
    KeBoot.fb.height = h;
    KeBoot.fb.pitch = w * 4;
    KeBoot.fb.bpp = 32;
    KeLog("bga", "mode set to %ux%u", w, h);
    return true;
}
