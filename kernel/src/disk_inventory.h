#ifndef NEXUS_DISK_INVENTORY_H
#define NEXUS_DISK_INVENTORY_H

#include "blockdev.h"

#include <stdbool.h>
#include <stdint.h>

#define NEXUS_DISK_INVENTORY_MAX_PARTITIONS 16U

enum nexus_disk_layout {
    NEXUS_DISK_LAYOUT_EMPTY = 0,
    NEXUS_DISK_LAYOUT_MBR,
    NEXUS_DISK_LAYOUT_MBR_DAMAGED,
    NEXUS_DISK_LAYOUT_GPT,
    NEXUS_DISK_LAYOUT_GPT_DAMAGED,
    NEXUS_DISK_LAYOUT_UNRECOGNIZED_DATA,
    NEXUS_DISK_LAYOUT_READ_ERROR
};

enum nexus_disk_filesystem {
    NEXUS_DISK_FS_UNKNOWN = 0,
    NEXUS_DISK_FS_FAT12,
    NEXUS_DISK_FS_FAT16,
    NEXUS_DISK_FS_FAT32,
    NEXUS_DISK_FS_EXFAT,
    NEXUS_DISK_FS_NTFS,
    NEXUS_DISK_FS_REFS,
    NEXUS_DISK_FS_EXT,
    NEXUS_DISK_FS_HFS,
    NEXUS_DISK_FS_APFS,
    NEXUS_DISK_FS_BITLOCKER,
    NEXUS_DISK_FS_LUKS,
    NEXUS_DISK_FS_XFS,
    NEXUS_DISK_FS_OTHER
};

struct nexus_disk_partition_inventory {
    uint64_t first_lba;
    uint64_t last_lba;
    uint8_t mbr_type;
    enum nexus_disk_filesystem filesystem;
};

struct nexus_disk_inventory {
    enum nexus_disk_layout layout;
    uint32_t partition_count;
    bool has_existing_data;
    bool truncated;
    struct nexus_disk_partition_inventory
        partitions[NEXUS_DISK_INVENTORY_MAX_PARTITIONS];
};

/* Read-only metadata inspection. Unsupported and unrecognized data do not
 * make a registered physical drive disappear from the device registry.
 */
bool disk_inventory_scan(const struct nexus_block_device *device,
                         struct nexus_disk_inventory *inventory);
const char *disk_inventory_layout_label(enum nexus_disk_layout layout);
const char *disk_inventory_filesystem_label(enum nexus_disk_filesystem fs);

#endif
