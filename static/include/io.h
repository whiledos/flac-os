/*
 * Io - I/O manager: drivers, devices and request packets.
 *
 * A driver publishes DEVICE_OBJECTs in the object namespace; callers talk to
 * them with IRPs (simplified I/O request packets) via IoCallDriver().
 */
#ifndef IO_H
#define IO_H

#include "types.h"
#include "ob.h"

enum { IRP_MJ_READ = 0, IRP_MJ_WRITE, IRP_MJ_IOCTL, IRP_MJ_FLUSH, IRP_MJ_MAX };

enum {
    DEV_UNKNOWN = 0, DEV_DISK, DEV_PARTITION, DEV_KEYBOARD, DEV_SERIAL, DEV_CONSOLE,
};

typedef struct IRP {
    uint32_t major;
    uint32_t ioctl;            /* IRP_MJ_IOCTL control code */
    uint64_t offset;           /* byte offset for block devices */
    void    *buffer;
    size_t   length;           /* bytes requested */
    STATUS   status;           /* filled by the driver */
    size_t   information;      /* bytes transferred */
} IRP;

struct DEVICE_OBJECT;
typedef STATUS (*DRIVER_DISPATCH)(struct DEVICE_OBJECT *dev, IRP *irp);

typedef struct DRIVER_OBJECT {
    OBJECT          hdr;
    const char     *description;
    DRIVER_DISPATCH dispatch[IRP_MJ_MAX];
} DRIVER_OBJECT;

typedef struct DEVICE_OBJECT {
    OBJECT                hdr;
    DRIVER_OBJECT        *driver;
    uint32_t              dev_type;
    uint32_t              sector_size;
    uint64_t              sector_count;
    void                 *ext;           /* driver-private "device extension" */
    struct VOLUME        *vol;           /* mounted file system, if any */
    char                  info[64];      /* human-readable model / label */
} DEVICE_OBJECT;

DRIVER_OBJECT *IoCreateDriver(const char *name, const char *description);
DEVICE_OBJECT *IoCreateDevice(DRIVER_OBJECT *drv, const char *path, uint32_t type, void *ext);
STATUS         IoCallDriver(DEVICE_OBJECT *dev, IRP *irp);
STATUS         IoReadWrite(DEVICE_OBJECT *dev, uint32_t major, uint64_t offset, void *buf, size_t len);
STATUS         IoSectors(DEVICE_OBJECT *dev, bool write, uint64_t lba, uint32_t count, void *buf);
const char    *IoDeviceTypeName(uint32_t type);

/* Individual drivers - each publishes its devices from its init routine. */
void AtaDriverInit(void);          /* \Driver\Ata       -> \Device\HarddiskN\Partition0 (raw disk) */
void PartmgrDriverInit(void);      /* \Driver\Partmgr   -> \Device\HarddiskN\PartitionM */
void KbdDriverInit(void);          /* \Driver\Kbd8042   -> \Device\Keyboard0          */
void SerialDriverInit(void);       /* \Driver\Uart16550 -> \Device\Serial0            */
void ConDriverInit(void);          /* \Driver\FbCon     -> \Device\Console            */
void PartmgrScanDisk(DEVICE_OBJECT *disk, int disk_no);
int  AtaDiskCount(void);
DEVICE_OBJECT *AtaDisk(int index);

#endif
