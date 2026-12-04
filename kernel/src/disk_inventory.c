#include "disk_inventory.h"

#include "blockdev.h"
#include "gpt.h"

#include <stddef.h>
#include <stdint.h>

#define DISK_SCAN_MAX_BLOCK_SIZE 4096U
#define DISK_PROBE_BYTES 2048U
#define MBR_PARTITION_TABLE_OFFSET 446U
#define MBR_PARTITION_ENTRY_BYTES 16U
#define MBR_SIGNATURE_OFFSET 510U

static uint32_t disk_read_le32(const uint8_t *bytes) {
    return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) |
           ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

static bool disk_block_is_zero(const uint8_t *bytes, size_t length) {
    for (size_t i = 0U; i < length; ++i)
        if (bytes[i] != 0U) return false;
    return true;
}

static bool disk_has_gpt_signature(const uint8_t *sector) {
    static const uint8_t signature[8] =
        {'E','F','I',' ','P','A','R','T'};
    for (size_t i = 0U; i < sizeof(signature); ++i)
        if (sector[i] != signature[i]) return false;
    return true;
}

static bool disk_read_block(const struct nexus_block_device *device,
                            uint64_t lba, uint8_t *buffer) {
    return lba < device->block_count &&
           blockdev_read(device, lba, 1U, buffer);
}

static enum nexus_disk_filesystem disk_detect_filesystem(
    const struct nexus_block_device *device, uint64_t first_lba,
    uint8_t mbr_type) {
    uint8_t probe[DISK_PROBE_BYTES] = {0U};
    if (device == NULL || device->block_size < 512U ||
        device->block_size > DISK_SCAN_MAX_BLOCK_SIZE ||
        first_lba >= device->block_count) return NEXUS_DISK_FS_UNKNOWN;

    const uint32_t blocks_needed =
        (DISK_PROBE_BYTES + device->block_size - 1U) / device->block_size;
    if ((uint64_t)blocks_needed > device->block_count - first_lba)
        return NEXUS_DISK_FS_UNKNOWN;

    for (uint32_t block = 0U; block < blocks_needed; ++block) {
        uint8_t bytes[DISK_SCAN_MAX_BLOCK_SIZE] = {0U};
        if (!disk_read_block(device, first_lba + block, bytes))
            return NEXUS_DISK_FS_UNKNOWN;
        const size_t offset = (size_t)block * device->block_size;
        size_t copy_length = sizeof(probe) - offset;
        if (copy_length > device->block_size)
            copy_length = device->block_size;
        for (size_t i = 0U; i < copy_length; ++i)
            probe[offset + i] = bytes[i];
    }

    if (probe[0] == 'L' && probe[1] == 'U' && probe[2] == 'K' &&
        probe[3] == 'S' && probe[4] == 0xBAU && probe[5] == 0xBEU)
        return NEXUS_DISK_FS_LUKS;
    if (probe[0] == 'X' && probe[1] == 'F' &&
        probe[2] == 'S' && probe[3] == 'B')
        return NEXUS_DISK_FS_XFS;
    if (probe[3] == 'N' && probe[4] == 'T' && probe[5] == 'F' &&
        probe[6] == 'S' && probe[7] == ' ' &&
        probe[8] == ' ' && probe[9] == ' ' && probe[10] == ' ')
        return NEXUS_DISK_FS_NTFS;
    if (probe[3] == 'E' && probe[4] == 'X' && probe[5] == 'F' &&
        probe[6] == 'A' && probe[7] == 'T' && probe[8] == ' ' &&
        probe[9] == ' ' && probe[10] == ' ')
        return NEXUS_DISK_FS_EXFAT;
    if (probe[3] == 'R' && probe[4] == 'e' &&
        probe[5] == 'F' && probe[6] == 'S')
        return NEXUS_DISK_FS_REFS;
    if (probe[3] == '-' && probe[4] == 'F' && probe[5] == 'V' &&
        probe[6] == 'E' && probe[7] == '-' && probe[8] == 'F' &&
        probe[9] == 'S' && probe[10] == '-')
        return NEXUS_DISK_FS_BITLOCKER;
    if (probe[32] == 'N' && probe[33] == 'X' &&
        probe[34] == 'S' && probe[35] == 'B')
        return NEXUS_DISK_FS_APFS;
    if ((probe[1024] == 'H' && probe[1025] == '+') ||
        (probe[1024] == 'H' && probe[1025] == 'X'))
        return NEXUS_DISK_FS_HFS;
    if (probe[1080] == 0x53U && probe[1081] == 0xEFU)
        return NEXUS_DISK_FS_EXT;
    if (probe[82] == 'F' && probe[83] == 'A' &&
        probe[84] == 'T' && probe[85] == '3' && probe[86] == '2')
        return NEXUS_DISK_FS_FAT32;
    if (probe[54] == 'F' && probe[55] == 'A' &&
        probe[56] == 'T' && probe[57] == '1' && probe[58] == '6')
        return NEXUS_DISK_FS_FAT16;
    if (probe[54] == 'F' && probe[55] == 'A' &&
        probe[56] == 'T' && probe[57] == '1' && probe[58] == '2')
        return NEXUS_DISK_FS_FAT12;
    if (mbr_type == 0x0BU || mbr_type == 0x0CU)
        return NEXUS_DISK_FS_FAT32;
    return mbr_type != 0U ? NEXUS_DISK_FS_OTHER : NEXUS_DISK_FS_UNKNOWN;
}

static bool disk_add_partition(
    struct nexus_disk_inventory *inventory,
    const struct nexus_block_device *device,
    uint64_t first_lba, uint64_t last_lba, uint8_t mbr_type) {
    if (first_lba > last_lba || last_lba >= device->block_count)
        return false;
    if (inventory->partition_count >=
        NEXUS_DISK_INVENTORY_MAX_PARTITIONS) {
        inventory->truncated = true;
        return true;
    }
    struct nexus_disk_partition_inventory *part =
        &inventory->partitions[inventory->partition_count++];
    part->first_lba = first_lba;
    part->last_lba = last_lba;
    part->mbr_type = mbr_type;
    part->filesystem = disk_detect_filesystem(device, first_lba, mbr_type);
    return true;
}

static bool disk_scan_gpt(const struct nexus_block_device *device,
                          struct nexus_disk_inventory *inventory) {
    if (!gpt_scan_device(device)) return false;
    inventory->layout = NEXUS_DISK_LAYOUT_GPT;
    inventory->partition_count = 0U;
    for (size_t i = 0U; i < gpt_partition_count(); ++i) {
        const struct nexus_gpt_partition *source = gpt_partition_at(i);
        if (source == NULL ||
            !disk_add_partition(inventory, device, source->first_lba,
                                source->last_lba, 0U)) {
            inventory->layout = NEXUS_DISK_LAYOUT_GPT_DAMAGED;
            inventory->partition_count = 0U;
            return false;
        }
    }
    inventory->has_existing_data = inventory->partition_count != 0U;
    return true;
}

static bool disk_is_extended_type(uint8_t type) {
    return type == 0x05U || type == 0x0FU || type == 0x85U;
}

static bool disk_scan_extended(
    const struct nexus_block_device *device,
    struct nexus_disk_inventory *inventory,
    uint64_t extended_base) {
    uint64_t current_ebr = extended_base;
    for (size_t hop = 0U;
         hop < NEXUS_DISK_INVENTORY_MAX_PARTITIONS; ++hop) {
        uint8_t ebr[DISK_SCAN_MAX_BLOCK_SIZE] = {0U};
        if (!disk_read_block(device, current_ebr, ebr) ||
            ebr[MBR_SIGNATURE_OFFSET] != 0x55U ||
            ebr[MBR_SIGNATURE_OFFSET + 1U] != 0xAAU) return false;

        const uint8_t *logical = ebr + MBR_PARTITION_TABLE_OFFSET;
        const uint8_t logical_type = logical[4];
        const uint64_t logical_start = disk_read_le32(logical + 8U);
        const uint64_t logical_size = disk_read_le32(logical + 12U);
        if (logical_type != 0U || logical_size != 0U) {
            if (logical_type == 0U || logical_size == 0U ||
                current_ebr > UINT64_MAX - logical_start ||
                logical_size - 1U >
                    UINT64_MAX - (current_ebr + logical_start) ||
                !disk_add_partition(inventory, device,
                    current_ebr + logical_start,
                    current_ebr + logical_start + logical_size - 1U,
                    logical_type)) return false;
        }

        const uint8_t *next = ebr + MBR_PARTITION_TABLE_OFFSET +
                              MBR_PARTITION_ENTRY_BYTES;
        const uint8_t next_type = next[4];
        const uint64_t next_relative = disk_read_le32(next + 8U);
        const uint64_t next_size = disk_read_le32(next + 12U);
        if (next_type == 0U && next_size == 0U) return true;
        if (!disk_is_extended_type(next_type) || next_size == 0U ||
            extended_base > UINT64_MAX - next_relative) return false;
        const uint64_t next_ebr = extended_base + next_relative;
        if (next_ebr <= current_ebr || next_ebr >= device->block_count)
            return false;
        current_ebr = next_ebr;
    }
    inventory->truncated = true;
    return true;
}

const char *disk_inventory_layout_label(enum nexus_disk_layout layout) {
    switch (layout) {
        case NEXUS_DISK_LAYOUT_EMPTY: return "BLANK";
        case NEXUS_DISK_LAYOUT_MBR: return "MBR";
        case NEXUS_DISK_LAYOUT_MBR_DAMAGED: return "MBR - PARTIAL";
        case NEXUS_DISK_LAYOUT_GPT: return "GPT";
        case NEXUS_DISK_LAYOUT_GPT_DAMAGED: return "GPT - PARTIAL";
        case NEXUS_DISK_LAYOUT_UNRECOGNIZED_DATA: return "UNRECOGNIZED DATA";
        case NEXUS_DISK_LAYOUT_READ_ERROR: return "READ ERROR";
        default: return "UNKNOWN";
    }
}

const char *disk_inventory_filesystem_label(enum nexus_disk_filesystem fs) {
    switch (fs) {
        case NEXUS_DISK_FS_FAT12: return "FAT12";
        case NEXUS_DISK_FS_FAT16: return "FAT16";
        case NEXUS_DISK_FS_FAT32: return "FAT32";
        case NEXUS_DISK_FS_EXFAT: return "EXFAT";
        case NEXUS_DISK_FS_NTFS: return "NTFS";
        case NEXUS_DISK_FS_REFS: return "REFS";
        case NEXUS_DISK_FS_EXT: return "EXT";
        case NEXUS_DISK_FS_HFS: return "HFS+";
        case NEXUS_DISK_FS_APFS: return "APFS";
        case NEXUS_DISK_FS_BITLOCKER: return "BITLOCKER";
        case NEXUS_DISK_FS_LUKS: return "LUKS";
        case NEXUS_DISK_FS_XFS: return "XFS";
        case NEXUS_DISK_FS_OTHER: return "OTHER";
        default: return "UNKNOWN";
    }
}

bool disk_inventory_scan(const struct nexus_block_device *device,
                         struct nexus_disk_inventory *inventory) {
    if (inventory == NULL) return false;
    *inventory = (struct nexus_disk_inventory){0};
    if (device == NULL || device->read == NULL || device->block_count == 0U ||
        device->block_size < 512U ||
        device->block_size > DISK_SCAN_MAX_BLOCK_SIZE) {
        inventory->layout = NEXUS_DISK_LAYOUT_READ_ERROR;
        return false;
    }

    uint8_t mbr[DISK_SCAN_MAX_BLOCK_SIZE] = {0U};
    if (!disk_read_block(device, 0U, mbr)) {
        inventory->layout = NEXUS_DISK_LAYOUT_READ_ERROR;
        return false;
    }
    const bool mbr_signature =
        mbr[MBR_SIGNATURE_OFFSET] == 0x55U &&
        mbr[MBR_SIGNATURE_OFFSET + 1U] == 0xAAU;
    bool protective = false;
    bool has_mbr_entries = false;
    for (size_t i = 0U; i < 4U; ++i) {
        const uint8_t *entry = mbr + MBR_PARTITION_TABLE_OFFSET +
                               i * MBR_PARTITION_ENTRY_BYTES;
        if (entry[4] == 0xEEU) protective = true;
        if (entry[4] != 0U || disk_read_le32(entry + 12U) != 0U)
            has_mbr_entries = true;
    }

    uint8_t gpt_header[DISK_SCAN_MAX_BLOCK_SIZE] = {0U};
    const bool gpt_signature_present = device->block_count > 1U &&
        disk_read_block(device, 1U, gpt_header) &&
        disk_has_gpt_signature(gpt_header);
    if (protective || gpt_signature_present) {
        if (disk_scan_gpt(device, inventory)) return true;
        inventory->layout = NEXUS_DISK_LAYOUT_GPT_DAMAGED;
        inventory->has_existing_data = true;
        return true;
    }

    if (mbr_signature && has_mbr_entries) {
        inventory->layout = NEXUS_DISK_LAYOUT_MBR;
        inventory->has_existing_data = true;
        bool valid = true;
        for (size_t i = 0U; i < 4U; ++i) {
            const uint8_t *entry = mbr + MBR_PARTITION_TABLE_OFFSET +
                                   i * MBR_PARTITION_ENTRY_BYTES;
            const uint8_t type = entry[4];
            const uint64_t first = disk_read_le32(entry + 8U);
            const uint64_t sectors = disk_read_le32(entry + 12U);
            if (type == 0U && sectors == 0U) continue;
            if (type == 0U || sectors == 0U ||
                first >= device->block_count ||
                sectors > device->block_count - first) {
                valid = false;
                continue;
            }
            if (disk_is_extended_type(type)) {
                if (!disk_scan_extended(device, inventory, first))
                    valid = false;
                continue;
            }
            if (!disk_add_partition(inventory, device, first,
                    first + sectors - 1U, type)) valid = false;
        }
        if (!valid) inventory->layout = NEXUS_DISK_LAYOUT_MBR_DAMAGED;
        return true;
    }

    /* Arbitrary bytes, unsupported maps, encryption metadata, or raw data
     * remain visible even when the OS cannot recognize a filesystem.
     */
    bool has_data = !disk_block_is_zero(mbr, device->block_size);
    const uint64_t samples[] = {
        1U, 2U, 7U, device->block_count / 2U,
        device->block_count > 2U ? device->block_count - 2U : 0U,
        device->block_count - 1U
    };
    for (size_t i = 0U; i < sizeof(samples) / sizeof(samples[0]) &&
         !has_data; ++i) {
        if (samples[i] == 0U || samples[i] >= device->block_count) continue;
        uint8_t sample[DISK_SCAN_MAX_BLOCK_SIZE] = {0U};
        if (!disk_read_block(device, samples[i], sample)) {
            inventory->layout = NEXUS_DISK_LAYOUT_READ_ERROR;
            return false;
        }
        has_data = !disk_block_is_zero(sample, device->block_size);
    }
    inventory->has_existing_data = has_data;
    inventory->layout = has_data ? NEXUS_DISK_LAYOUT_UNRECOGNIZED_DATA
                                  : NEXUS_DISK_LAYOUT_EMPTY;
    return true;
}
