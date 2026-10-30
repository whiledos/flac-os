/*
 * Ke: system initialization (the analogue of KiSystemStartup/Phase 0-1).
 *
 *   boot loader (Limine) -> KiSystemStartup (entry.S) -> KiInitializeSystem
 *     HAL (serial, framebuffer, GDT/IDT) -> Mm -> PIC/PIT -> Ob ->
 *     Io drivers (kbd, uart, console, ata, partmgr) -> Vfs -> console subsystem
 */
#include "ke.h"
#include "mm.h"
#include "ob.h"
#include "io.h"
#include "fs.h"
#include "con.h"
#include "proc.h"
#include "net.h"
#include "rtl.h"
#include "limine.h"

#define REQ __attribute__((used, section(".limine_requests")))

__attribute__((used, section(".limine_requests_start")))
static volatile uint64_t RequestsStart[4] = LIMINE_REQUESTS_START_MARKER;

REQ static volatile uint64_t BaseRevision[3] = LIMINE_BASE_REVISION(3);

REQ static volatile struct limine_hhdm_request HhdmReq = { .id = LIMINE_HHDM_REQUEST_ID };
REQ static volatile struct limine_memmap_request MemmapReq = { .id = LIMINE_MEMMAP_REQUEST_ID };
REQ static volatile struct limine_framebuffer_request FbReq = { .id = LIMINE_FRAMEBUFFER_REQUEST_ID };
REQ static volatile struct limine_bootloader_info_request LoaderReq = { .id = LIMINE_BOOTLOADER_INFO_REQUEST_ID };
REQ static volatile struct limine_firmware_type_request FwReq = { .id = LIMINE_FIRMWARE_TYPE_REQUEST_ID };
REQ static volatile struct limine_rsdp_request RsdpReq = { .id = LIMINE_RSDP_REQUEST_ID };
REQ static volatile struct limine_executable_address_request ExecReq = { .id = LIMINE_EXECUTABLE_ADDRESS_REQUEST_ID };
REQ static volatile struct limine_date_at_boot_request DateReq = { .id = LIMINE_DATE_AT_BOOT_REQUEST_ID };

__attribute__((used, section(".limine_requests_end")))
static volatile uint64_t RequestsEnd[2] = LIMINE_REQUESTS_END_MARKER;

KE_BOOT_INFO KeBoot;

static void CollectBootInfo(void)
{
    KeBoot.hhdm_offset = HhdmReq.response->offset;
    if (LoaderReq.response)
        RtlFormat(KeBoot.loader, sizeof(KeBoot.loader), "%s %s",
                  LoaderReq.response->name, LoaderReq.response->version);
    if (FwReq.response) KeBoot.firmware = (uint32_t)FwReq.response->firmware_type;
    if (RsdpReq.response) KeBoot.rsdp = (uint64_t)RsdpReq.response->address;
    if (DateReq.response) KeBoot.boot_unix_time = DateReq.response->timestamp;
    if (ExecReq.response) {
        KeBoot.kernel_phys_base = ExecReq.response->physical_base;
        KeBoot.kernel_virt_base = ExecReq.response->virtual_base;
    }

    if (FbReq.response && FbReq.response->framebuffer_count > 0) {
        const struct limine_framebuffer *fb = FbReq.response->framebuffers[0];
        KeBoot.has_fb = true;
        KeBoot.fb.addr = fb->address;
        KeBoot.fb.width = (uint32_t)fb->width;
        KeBoot.fb.height = (uint32_t)fb->height;
        KeBoot.fb.pitch = (uint32_t)fb->pitch;
        KeBoot.fb.bpp = (uint8_t)fb->bpp;
        KeBoot.fb.red_shift = fb->red_mask_shift;
        KeBoot.fb.green_shift = fb->green_mask_shift;
        KeBoot.fb.blue_shift = fb->blue_mask_shift;
    }
}

static void Banner(void)
{
    KePrint("\x1b[96m");
    KePrint("   ___ _        _   _\n");
    KePrint("  / __| |_ __ _| |_(_)__\n");
    KePrint("  \\__ \\  _/ _` |  _| / _|\n");
    KePrint("  |___/\\__\\__,_|\\__|_\\__|   kernel %s (%s)\n\x1b[0m\n", STATIC_VERSION_STR, STATIC_ARCH);
}

static void ShellThread(void *arg)
{
    (void)arg;
    ShellMain();
}

bool ConInteractive;

/* /etc/flac/system.ini: "session=desktop" starts the GUI, "session=setup" the GUI in setup mode, anything else the text console. */
static bool DesktopSession(void)
{
    char buf[512];
    size_t got = 0;
    if (!ST_SUCCESS(VfsRead("/etc/flac/system.ini", 0, buf, sizeof(buf) - 1, &got))) return false;
    buf[got] = 0;
    return strstr(buf, "session=desktop") != 0 || strstr(buf, "session=setup") != 0;      /* setup: the desktop starts the installer */
}

void KiInitializeSystem(void)
{
    HalSerialInit();

    if (!LIMINE_BASE_REVISION_SUPPORTED(BaseRevision) || !HhdmReq.response || !MemmapReq.response)
        HalHalt();                                  /* nothing to report with yet */

    CollectBootInfo();
    if (KeBoot.has_fb) HalFbInit(&KeBoot.fb);
    Banner();

    static const char *const fw[] = { "BIOS", "EFI32", "EFI64" };
    KeLog("ke", "booted by %s via %s", KeBoot.loader[0] ? KeBoot.loader : "unknown loader",
          KeBoot.firmware < 3 ? fw[KeBoot.firmware] : "?");
    if (KeBoot.has_fb)
        KeLog("hal", "framebuffer %ux%u, %ux%u text cells", KeBoot.fb.width, KeBoot.fb.height,
              HalFbCols(), HalFbRows());

    HalInitCpu();
    KeLog("hal", "GDT, TSS and IDT loaded");

    MmInitialize(MemmapReq.response, KeBoot.hhdm_offset);
    MM_STATS ms;
    MmGetStats(&ms);
    KeLog("mm", "%llu MiB usable, %llu MiB free, kernel pool %llu MiB",
          (unsigned long long)(ms.total_pages * 4096 >> 20), (unsigned long long)(ms.free_pages * 4096 >> 20),
          (unsigned long long)(ms.pool_bytes >> 20));

    HalInitInterrupts();
    HalClockInit();
    HalEnableInterrupts();
    KeLog("hal", "PIC remapped, PIT tick 200 Hz, TSC clock calibrated");

    if (!ST_SUCCESS(ObInitialize())) KeBugCheck(BC_INIT_FAILURE, "object manager failed to start", 0);
    KeLog("ob", "namespace root created");

    KeSchedInit();
    HalPciInit();
    HalBgaInit();
    if (KeBoot.has_fb) HalVgpuInit(KeBoot.fb.width, KeBoot.fb.height);
    HalInputInit();
    KeLog("ke", "scheduler started; keyboard and mouse on IRQ 1/12");

    ConDriverInit();
    KbdDriverInit();
    SerialDriverInit();
    PartmgrDriverInit();
    AtaDriverInit();
    for (int i = 0; i < AtaDiskCount(); i++) PartmgrScanDisk(AtaDisk(i), i);

    STATUS st = VfsInitialize();
    if (!ST_SUCCESS(st)) KeLog("vfs", "no mountable volume (%s)", StatusName(st));

    ProcInit();
    SyscallInit();
    ConInteractive = !DesktopSession();
    if (ConInteractive) HalVgpuRelease();              /* the text console draws on the firmware framebuffer */
    NetInit();
    HalAudioInit();
    ConInitialize();

    if (DesktopSession()) {
        STATUS err;
        int pid = ProcSpawn("/usr/bin/desktop", "", 0, &err);
        if (pid >= 0) KeIdleLoop();
        KeLog("ke", "cannot start the desktop (%s); falling back to the console", StatusName(err));
    }
    KeCreateThread("zsh", ShellThread, 0, 0);
    KeIdleLoop();
}
