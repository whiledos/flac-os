/* The FAT32 file system driver is implemented in Rust (fat32rs); this table
 * just wires its C-ABI entry points into the FSD interface. */
#include "fs.h"

const FS_DRIVER Fat32Fsd = {
    .name      = "Fat32",
    .type      = "fat32",
    .mount     = fat32_mount,
    .stat      = fat32_stat,
    .list      = fat32_list,
    .read      = fat32_read,
    .write     = fat32_write,
    .create    = fat32_create,
    .remove    = fat32_remove,
    .truncate  = fat32_truncate,
    .rename    = fat32_rename,
    .info      = fat32_info,
    .set_clock = fat32_set_clock,
};
