#ifndef NEXUS_EXFAT_H
#define NEXUS_EXFAT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "blockdev.h"
#include "gpt.h"

#define NEXUS_EXFAT_MAX_DIRECTORY_ENTRIES 128U
#define NEXUS_EXFAT_MAX_READ_BYTES 4096U
#define NEXUS_EXFAT_NAME_MAX 32U

struct nexus_exfat_entry {
    char name[NEXUS_EXFAT_NAME_MAX];
    uint16_t attributes;
    uint32_t first_cluster;
    uint64_t data_length;
    uint64_t valid_data_length;
    bool no_fat_chain;
};

/* Read-only exFAT mount. Unsupported/corrupt directory entries are never
 * exposed as writable files; the driver never modifies volume metadata. */
bool exfat_mount(const struct nexus_block_device *device,
                 const struct nexus_gpt_partition *partition);
uint32_t exfat_root_cluster(void);
bool exfat_read_directory(uint32_t first_cluster);
bool exfat_read_directory_layout(uint32_t first_cluster, bool no_fat_chain);
size_t exfat_root_entry_count(void);
const struct nexus_exfat_entry *exfat_root_entry_at(size_t index);
bool exfat_read_file(const struct nexus_exfat_entry *entry,
                     uint64_t offset, uint32_t length, void *buffer);

#endif
