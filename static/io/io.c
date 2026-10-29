/* Io: driver/device objects, IRP dispatch and the small character-device drivers. */
#include "io.h"
#include "ke.h"
#include "mm.h"
#include "rtl.h"

DRIVER_OBJECT *IoCreateDriver(const char *name, const char *description)
{
    DRIVER_OBJECT *d = ObAllocObject(OB_TYPE_DRIVER, sizeof(DRIVER_OBJECT), 0);
    if (!d) return 0;
    d->description = description;
    char path[OB_PATH_MAX];
    RtlFormat(path, sizeof(path), "\\Driver\\%s", name);
    if (!ST_SUCCESS(ObInsertAt(path, &d->hdr))) { ExFreePool(d); return 0; }
    return d;
}

DEVICE_OBJECT *IoCreateDevice(DRIVER_OBJECT *drv, const char *path, uint32_t type, void *ext)
{
    DEVICE_OBJECT *dev = ObAllocObject(OB_TYPE_DEVICE, sizeof(DEVICE_OBJECT), 0);
    if (!dev) return 0;
    dev->driver = drv;
    dev->dev_type = type;
    dev->ext = ext;
    if (!ST_SUCCESS(ObInsertAt(path, &dev->hdr))) { ExFreePool(dev); return 0; }
    return dev;
}

STATUS IoCallDriver(DEVICE_OBJECT *dev, IRP *irp)
{
    if (!dev || !dev->driver || irp->major >= IRP_MJ_MAX) return irp->status = ST_INVALID;
    DRIVER_DISPATCH fn = dev->driver->dispatch[irp->major];
    if (!fn) return irp->status = ST_UNSUPPORTED;
    irp->status = fn(dev, irp);
    return irp->status;
}

STATUS IoReadWrite(DEVICE_OBJECT *dev, uint32_t major, uint64_t offset, void *buf, size_t len)
{
    IRP irp = { .major = major, .offset = offset, .buffer = buf, .length = len };
    return IoCallDriver(dev, &irp);
}

STATUS IoSectors(DEVICE_OBJECT *dev, bool write, uint64_t lba, uint32_t count, void *buf)
{
    return IoReadWrite(dev, write ? IRP_MJ_WRITE : IRP_MJ_READ,
                       lba * dev->sector_size, buf, (size_t)count * dev->sector_size);
}

const char *IoDeviceTypeName(uint32_t type)
{
    switch (type) {
    case DEV_DISK:      return "Disk";
    case DEV_PARTITION: return "Partition";
    case DEV_KEYBOARD:  return "Keyboard";
    case DEV_SERIAL:    return "Serial";
    case DEV_CONSOLE:   return "Console";
    default:            return "Unknown";
    }
}

/* ---- \Driver\Kbd8042 : read returns one int key code, ST_END if none ------ */

static STATUS KbdRead(DEVICE_OBJECT *dev, IRP *irp)
{
    (void)dev;
    if (irp->length < sizeof(int32_t)) return ST_INVALID;
    int k = HalKbdPoll();
    if (k < 0) return ST_END;
    *(int32_t *)irp->buffer = k;
    irp->information = sizeof(int32_t);
    return ST_OK;
}

void KbdDriverInit(void)
{
    DRIVER_OBJECT *d = IoCreateDriver("Kbd8042", "PS/2 keyboard (i8042)");
    d->dispatch[IRP_MJ_READ] = KbdRead;
    IoCreateDevice(d, "\\Device\\Keyboard0", DEV_KEYBOARD, 0);
}

/* ---- \Driver\Uart16550 : read = key code, write = raw bytes ---------------- */

static STATUS SerialRead(DEVICE_OBJECT *dev, IRP *irp)
{
    (void)dev;
    if (irp->length < sizeof(int32_t)) return ST_INVALID;
    int k = HalSerialGetc();
    if (k < 0) return ST_END;
    *(int32_t *)irp->buffer = k;
    irp->information = sizeof(int32_t);
    return ST_OK;
}

static STATUS SerialWrite(DEVICE_OBJECT *dev, IRP *irp)
{
    (void)dev;
    const char *s = irp->buffer;
    for (size_t i = 0; i < irp->length; i++) HalSerialPutc(s[i]);
    irp->information = irp->length;
    return ST_OK;
}

void SerialDriverInit(void)
{
    DRIVER_OBJECT *d = IoCreateDriver("Uart16550", "16550 UART (COM1)");
    d->dispatch[IRP_MJ_READ] = SerialRead;
    d->dispatch[IRP_MJ_WRITE] = SerialWrite;
    IoCreateDevice(d, "\\Device\\Serial0", DEV_SERIAL, 0);
}

/* ---- \Driver\FbCon : write = text to the screen (+ serial + log) ------------ */

static STATUS ConWrite(DEVICE_OBJECT *dev, IRP *irp)
{
    (void)dev;
    KeDebugWrite(irp->buffer, irp->length);
    irp->information = irp->length;
    return ST_OK;
}

void ConDriverInit(void)
{
    DRIVER_OBJECT *d = IoCreateDriver("FbCon", "Framebuffer text console");
    d->dispatch[IRP_MJ_WRITE] = ConWrite;
    IoCreateDevice(d, "\\Device\\Console", DEV_CONSOLE, 0);
}
