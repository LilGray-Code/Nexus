#include "exfat.h"

#include "serial.h"

#include <stddef.h>
#include <stdint.h>

#define EXFAT_MAX_SECTOR_SIZE 4096U
#define EXFAT_MAX_CLUSTER_BYTES (16U * 1024U * 1024U)
#define EXFAT_MAX_DIRECTORY_CLUSTERS 256U
#define EXFAT_MAX_FILE_CHAIN_SKIP 65536U
#define EXFAT_MAX_SECONDARIES 20U
#define EXFAT_EOC_MIN 0xFFFFFFF8U
#define EXFAT_BAD_CLUSTER 0xFFFFFFF7U
#define EXFAT_ATTR_DIRECTORY 0x0010U
#define EXFAT_ENTRY_FILE 0x85U
#define EXFAT_ENTRY_STREAM 0xC0U
#define EXFAT_ENTRY_NAME 0xC1U

static struct nexus_exfat_entry entries[NEXUS_EXFAT_MAX_DIRECTORY_ENTRIES];
static struct nexus_exfat_entry entries_backup[NEXUS_EXFAT_MAX_DIRECTORY_ENTRIES];
static size_t entry_count;
static uint8_t sector_buffer[EXFAT_MAX_SECTOR_SIZE];
static uint8_t pending_set[EXFAT_MAX_SECONDARIES + 1U][32U];
static uint8_t pending_expected;
static uint8_t pending_have;
static uint32_t fat_offset;
static uint32_t fat_length;
static uint32_t cluster_heap_offset;
static uint32_t sectors_per_cluster;
static uint32_t cluster_count;
static uint32_t root_cluster;
static uint32_t bytes_per_sector;
static uint64_t volume_length;
static uint64_t partition_start;
static uint64_t partition_sectors;
static uint64_t cluster_bytes;
static const struct nexus_block_device *mounted_device;

static uint16_t exfat_le16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t exfat_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t exfat_le64(const uint8_t *p) {
    return (uint64_t)exfat_le32(p) |
           ((uint64_t)exfat_le32(p + 4U) << 32);
}

static bool exfat_valid_cluster(uint32_t cluster) {
    return cluster >= 2U && (uint64_t)cluster < (uint64_t)cluster_count + 2U;
}

static bool exfat_read_sector(uint64_t relative_lba, uint8_t *buffer) {
    if (mounted_device == NULL || buffer == NULL ||
        relative_lba >= volume_length ||
        relative_lba >= partition_sectors ||
        partition_start > UINT64_MAX - relative_lba) return false;
    return blockdev_read(mounted_device, partition_start + relative_lba,
                         1U, buffer);
}

static bool exfat_boot_checksum_valid(void) {
    uint32_t checksum = 0U;
    for (uint32_t sector = 0U; sector < 11U; ++sector) {
        if (!exfat_read_sector(sector, sector_buffer)) return false;
        for (uint32_t byte = 0U; byte < bytes_per_sector; ++byte) {
            if (sector == 0U &&
                (byte == 106U || byte == 107U || byte == 112U)) continue;
            checksum = (checksum >> 1) | (checksum << 31);
            checksum += sector_buffer[byte];
        }
    }
    if (!exfat_read_sector(11U, sector_buffer)) return false;
    for (uint32_t byte = 0U; byte + 4U <= bytes_per_sector; byte += 4U) {
        if (exfat_le32(sector_buffer + byte) != checksum) return false;
    }
    return true;
}

static bool exfat_fat_next(uint32_t cluster, uint32_t *next) {
    if (!exfat_valid_cluster(cluster) || next == NULL ||
        mounted_device == NULL) return false;
    const uint64_t byte_offset = (uint64_t)cluster * 4U;
    const uint64_t fat_sector = byte_offset / bytes_per_sector;
    if (fat_sector >= fat_length) return false;
    const uint64_t relative = (uint64_t)fat_offset + fat_sector;
    const uint32_t within = (uint32_t)(byte_offset % bytes_per_sector);
    if (within + 4U > bytes_per_sector ||
        !exfat_read_sector(relative, sector_buffer)) return false;
    *next = exfat_le32(sector_buffer + within);
    return true;
}

static bool exfat_cluster_sector(uint32_t cluster, uint32_t sector_index,
                                 uint64_t *relative_lba) {
    if (!exfat_valid_cluster(cluster) || sector_index >= sectors_per_cluster ||
        relative_lba == NULL) return false;
    const uint64_t relative = (uint64_t)cluster_heap_offset +
        (uint64_t)(cluster - 2U) * sectors_per_cluster + sector_index;
    if (relative >= volume_length ||
        (uint64_t)cluster_heap_offset +
            (uint64_t)cluster_count * sectors_per_cluster > volume_length)
        return false;
    *relative_lba = relative;
    return true;
}

static bool exfat_append_utf8(uint32_t codepoint, char *name, size_t *used) {
    if (name == NULL || used == NULL || codepoint == 0U ||
        codepoint < 0x20U || codepoint == '/' || codepoint == '\\' ||
        codepoint > 0x10FFFFU) return false;
    if (codepoint <= 0x7FU) {
        if (*used + 1U >= NEXUS_EXFAT_NAME_MAX) return false;
        name[(*used)++] = (char)codepoint;
    } else if (codepoint <= 0x7FFU) {
        if (*used + 2U >= NEXUS_EXFAT_NAME_MAX) return false;
        name[(*used)++] = (char)(0xC0U | (codepoint >> 6));
        name[(*used)++] = (char)(0x80U | (codepoint & 0x3FU));
    } else if (codepoint <= 0xFFFFU) {
        if (codepoint >= 0xD800U && codepoint <= 0xDFFFU) return false;
        if (*used + 3U >= NEXUS_EXFAT_NAME_MAX) return false;
        name[(*used)++] = (char)(0xE0U | (codepoint >> 12));
        name[(*used)++] = (char)(0x80U | ((codepoint >> 6) & 0x3FU));
        name[(*used)++] = (char)(0x80U | (codepoint & 0x3FU));
    } else {
        if (*used + 4U >= NEXUS_EXFAT_NAME_MAX) return false;
        name[(*used)++] = (char)(0xF0U | (codepoint >> 18));
        name[(*used)++] = (char)(0x80U | ((codepoint >> 12) & 0x3FU));
        name[(*used)++] = (char)(0x80U | ((codepoint >> 6) & 0x3FU));
        name[(*used)++] = (char)(0x80U | (codepoint & 0x3FU));
    }
    return true;
}

static bool exfat_decode_name(const uint16_t *units, size_t count,
                              char output[NEXUS_EXFAT_NAME_MAX]) {
    if (units == NULL || output == NULL || count == 0U || count > 255U)
        return false;
    size_t used = 0U;
    for (size_t i = 0U; i < count; ++i) {
        uint32_t codepoint = units[i];
        if (codepoint >= 0xD800U && codepoint <= 0xDBFFU) {
            if (i + 1U >= count || units[i + 1U] < 0xDC00U ||
                units[i + 1U] > 0xDFFFU) return false;
            const uint32_t high_surrogate =
                (uint32_t)units[i] - 0xD800U;
            const uint32_t low_surrogate =
                (uint32_t)units[i + 1U] - 0xDC00U;
            ++i;
            codepoint = 0x10000U + (high_surrogate << 10) +
                        low_surrogate;
        } else if (codepoint >= 0xDC00U && codepoint <= 0xDFFFU) {
            return false;
        }
        if (!exfat_append_utf8(codepoint, output, &used)) return false;
    }
    if (used == 0U) return false;
    output[used] = '\0';
    return true;
}

static uint16_t exfat_entry_set_checksum(
    const uint8_t set[EXFAT_MAX_SECONDARIES + 1U][32U],
    uint8_t count) {
    uint16_t checksum = 0U;
    for (uint8_t entry = 0U; entry <= count; ++entry) {
        for (uint32_t byte = 0U; byte < 32U; ++byte) {
            if (entry == 0U && (byte == 2U || byte == 3U)) continue;
            checksum = (uint16_t)((checksum >> 1) |
                                  (uint16_t)(checksum << 15));
            checksum = (uint16_t)(checksum + set[entry][byte]);
        }
    }
    return checksum;
}

static bool exfat_commit_pending_set(void) {
    if (pending_expected != 0U || pending_have < 3U) return false;
    const uint8_t secondary_count = pending_set[0][1];
    if (secondary_count != pending_have - 1U ||
        exfat_le16(pending_set[0] + 2U) !=
            exfat_entry_set_checksum(pending_set, secondary_count))
        return false;

    bool have_stream = false;
    uint8_t name_entries = 0U;
    uint8_t name_length = 0U;
    uint8_t stream_flags = 0U;
    uint32_t first_cluster = 0U;
    uint64_t data_length = 0U;
    uint64_t valid_data_length = 0U;
    uint16_t name_units[255U];
    for (size_t i = 0U; i < 255U; ++i) name_units[i] = 0U;

    for (uint8_t i = 1U; i <= secondary_count; ++i) {
        const uint8_t *raw = pending_set[i];
        if (raw[0] == EXFAT_ENTRY_STREAM) {
            if (have_stream) return false;
            have_stream = true;
            stream_flags = raw[1];
            name_length = raw[3];
            valid_data_length = exfat_le64(raw + 8U);
            first_cluster = exfat_le32(raw + 20U);
            data_length = exfat_le64(raw + 24U);
        } else if (raw[0] == EXFAT_ENTRY_NAME) {
            for (uint8_t unit = 0U; unit < 15U; ++unit) {
                const size_t position = (size_t)name_entries * 15U + unit;
                if (position < 255U)
                    name_units[position] = exfat_le16(raw + 2U + unit * 2U);
            }
            ++name_entries;
        }
    }

    if (!have_stream || (stream_flags & 0x01U) == 0U ||
        name_length == 0U ||
        name_entries == 0U || (uint16_t)name_entries * 15U < name_length ||
        valid_data_length > data_length ||
        (data_length != 0U && !exfat_valid_cluster(first_cluster)))
        return false;

    /* The current VFS exposes 32-bit file lengths and 31-byte path
     * components. A larger or unrepresentable name is skipped, not treated
     * as corruption of the entire removable volume.
     */
    if (data_length > UINT32_MAX) return true;
    struct nexus_exfat_entry entry = {0};
    if (!exfat_decode_name(name_units, name_length, entry.name)) return true;
    entry.attributes = exfat_le16(pending_set[0] + 4U);
    entry.first_cluster = first_cluster;
    entry.data_length = data_length;
    entry.valid_data_length = valid_data_length;
    entry.no_fat_chain = (stream_flags & 0x02U) != 0U;

    if (entry_count >= NEXUS_EXFAT_MAX_DIRECTORY_ENTRIES) return false;
    entries[entry_count++] = entry;
    return true;
}

/* A directory entry set may cross sector and cluster boundaries. Keep a small
 * bounded pending set until every declared secondary entry has arrived. */
static bool exfat_add_directory_record(const uint8_t *raw, bool *end) {
    if (raw == NULL || end == NULL) return false;
    *end = false;
    if (raw[0] == 0x00U) {
        pending_expected = 0U;
        pending_have = 0U;
        *end = true;
        return true;
    }

    if (pending_expected != 0U) {
        if (pending_have >= EXFAT_MAX_SECONDARIES + 1U) return false;
        for (size_t i = 0U; i < 32U; ++i)
            pending_set[pending_have][i] = raw[i];
        ++pending_have;
        --pending_expected;
        if (pending_expected == 0U) {
            const bool ok = exfat_commit_pending_set();
            pending_have = 0U;
            return ok;
        }
        return true;
    }

    pending_have = 0U;
    if (raw[0] != EXFAT_ENTRY_FILE) return true;
    if (raw[1] < 2U || raw[1] > EXFAT_MAX_SECONDARIES) return false;
    for (size_t i = 0U; i < 32U; ++i) pending_set[0][i] = raw[i];
    pending_have = 1U;
    pending_expected = raw[1];
    return true;
}

static bool exfat_read_directory_impl(uint32_t first_cluster,
                                      bool no_fat_chain) {
    if (!exfat_valid_cluster(first_cluster)) return false;
    entry_count = 0U;
    pending_expected = 0U;
    pending_have = 0U;
    uint32_t visited[EXFAT_MAX_DIRECTORY_CLUSTERS];
    size_t visited_count = 0U;
    uint32_t cluster = first_cluster;

    for (size_t chain = 0U; chain < EXFAT_MAX_DIRECTORY_CLUSTERS; ++chain) {
        if (!exfat_valid_cluster(cluster)) return false;
        for (size_t prior = 0U; prior < visited_count; ++prior)
            if (visited[prior] == cluster) return false;
        visited[visited_count++] = cluster;

        for (uint32_t sector = 0U; sector < sectors_per_cluster; ++sector) {
            uint64_t relative = 0U;
            if (!exfat_cluster_sector(cluster, sector, &relative) ||
                !exfat_read_sector(relative, sector_buffer)) return false;
            for (uint32_t offset = 0U;
                 offset + 32U <= bytes_per_sector; offset += 32U) {
                bool end = false;
                if (!exfat_add_directory_record(
                        sector_buffer + offset, &end)) return false;
                if (end) return true;
            }
        }

        if (no_fat_chain) {
            const uint64_t next = (uint64_t)cluster + 1U;
            if (next >= (uint64_t)cluster_count + 2U) return false;
            cluster = (uint32_t)next;
        } else {
            uint32_t next = 0U;
            if (!exfat_fat_next(cluster, &next)) return false;
            if (next >= EXFAT_EOC_MIN) return true;
            if (next == EXFAT_BAD_CLUSTER || !exfat_valid_cluster(next) ||
                next == cluster) return false;
            cluster = next;
        }
    }
    return false;
}

bool exfat_mount(const struct nexus_block_device *device,
                 const struct nexus_gpt_partition *partition) {
    mounted_device = NULL;
    entry_count = 0U;
    pending_expected = 0U;
    pending_have = 0U;
    volume_length = 0U;

    if (device == NULL || partition == NULL || device->read == NULL ||
        (device->block_size != 512U && device->block_size != 1024U &&
         device->block_size != 2048U && device->block_size != 4096U) ||
        partition->first_lba > partition->last_lba ||
        partition->last_lba >= device->block_count) return false;

    mounted_device = device;
    partition_start = partition->first_lba;
    partition_sectors = partition->last_lba - partition->first_lba + 1U;
    if (!blockdev_read(device, partition_start, 1U, sector_buffer))
        goto fail;
    if (sector_buffer[510U] != 0x55U || sector_buffer[511U] != 0xAAU ||
        sector_buffer[3U] != 'E' || sector_buffer[4U] != 'X' ||
        sector_buffer[5U] != 'F' || sector_buffer[6U] != 'A' ||
        sector_buffer[7U] != 'T' || sector_buffer[8U] != ' ' ||
        sector_buffer[9U] != ' ' || sector_buffer[10U] != ' ')
        goto fail;

    const uint64_t advertised_volume_length = exfat_le64(sector_buffer + 72U);
    const uint32_t new_fat_offset = exfat_le32(sector_buffer + 80U);
    const uint32_t new_fat_length = exfat_le32(sector_buffer + 84U);
    const uint32_t new_heap_offset = exfat_le32(sector_buffer + 88U);
    const uint32_t new_cluster_count = exfat_le32(sector_buffer + 92U);
    const uint32_t new_root_cluster = exfat_le32(sector_buffer + 96U);
    const uint16_t revision = exfat_le16(sector_buffer + 104U);
    const uint16_t volume_flags = exfat_le16(sector_buffer + 106U);
    const uint8_t sector_shift = sector_buffer[108U];
    const uint8_t cluster_shift = sector_buffer[109U];
    const uint8_t fats = sector_buffer[110U];

    const uint32_t active_fat = (uint32_t)(volume_flags & 0x0001U);
    if (sector_shift < 9U || sector_shift > 12U ||
        (1U << sector_shift) != device->block_size ||
        cluster_shift > 25U || fats == 0U || fats > 2U ||
        revision < 0x0100U || new_fat_offset < 24U ||
        new_fat_length == 0U || new_cluster_count == 0U ||
        active_fat >= fats ||
        new_root_cluster < 2U ||
        (uint64_t)new_root_cluster >= (uint64_t)new_cluster_count + 2U ||
        advertised_volume_length < 24U ||
        advertised_volume_length > partition_sectors ||
        new_fat_offset >= advertised_volume_length ||
        (uint64_t)new_fat_offset +
            (uint64_t)new_fat_length * fats > new_heap_offset ||
        new_heap_offset >= advertised_volume_length ||
        (uint64_t)new_heap_offset +
            ((uint64_t)new_cluster_count << cluster_shift) >
            advertised_volume_length ||
        (uint64_t)new_fat_length * device->block_size / 4U <
            (uint64_t)new_cluster_count + 2U) goto fail;

    bytes_per_sector = 1U << sector_shift;
    sectors_per_cluster = 1U << cluster_shift;
    cluster_bytes = (uint64_t)bytes_per_sector * sectors_per_cluster;
    if (cluster_bytes == 0U || cluster_bytes > EXFAT_MAX_CLUSTER_BYTES)
        goto fail;

    volume_length = advertised_volume_length;
    const uint64_t selected_fat_offset =
        (uint64_t)new_fat_offset + (uint64_t)active_fat * new_fat_length;
    if (selected_fat_offset > UINT32_MAX) goto fail;
    fat_offset = (uint32_t)selected_fat_offset;
    fat_length = new_fat_length;
    cluster_heap_offset = new_heap_offset;
    cluster_count = new_cluster_count;
    root_cluster = new_root_cluster;

    if (!exfat_boot_checksum_valid()) goto fail;
    if (!exfat_read_directory_impl(root_cluster, false)) goto fail;

    serial_write("EXFAT: read-only volume mounted sectors/clusters/entries=");
    serial_write_hex(volume_length);
    serial_write("/");
    serial_write_hex(cluster_count);
    serial_write("/");
    serial_write_hex(entry_count);
    serial_write("\r\n");
    return true;

fail:
    serial_write("EXFAT: mount rejected (invalid boot region, geometry, or root directory)\r\n");
    mounted_device = NULL;
    entry_count = 0U;
    volume_length = 0U;
    return false;
}

uint32_t exfat_root_cluster(void) {
    return mounted_device == NULL ? 0U : root_cluster;
}

bool exfat_read_directory_layout(uint32_t first_cluster,
                                 bool no_fat_chain) {
    const size_t old_count = entry_count;
    for (size_t i = 0U; i < old_count; ++i) entries_backup[i] = entries[i];
    if (exfat_read_directory_impl(first_cluster, no_fat_chain)) return true;

    entry_count = old_count;
    for (size_t i = 0U; i < old_count; ++i) entries[i] = entries_backup[i];
    pending_expected = 0U;
    pending_have = 0U;
    return false;
}

bool exfat_read_directory(uint32_t first_cluster) {
    return exfat_read_directory_layout(first_cluster, false);
}

size_t exfat_root_entry_count(void) {
    return entry_count;
}

const struct nexus_exfat_entry *exfat_root_entry_at(size_t index) {
    if (mounted_device == NULL || index >= entry_count) return NULL;
    return &entries[index];
}

bool exfat_read_file(const struct nexus_exfat_entry *entry,
                     uint64_t offset, uint32_t length, void *buffer) {
    if (mounted_device == NULL || entry == NULL ||
        (entry->attributes & EXFAT_ATTR_DIRECTORY) != 0U ||
        (length != 0U && buffer == NULL) ||
        length > NEXUS_EXFAT_MAX_READ_BYTES ||
        offset > entry->data_length ||
        length > entry->data_length - offset ||
        entry->valid_data_length > entry->data_length) return false;
    if (length == 0U) return true;
    if (entry->data_length == 0U) return false;
    if (!exfat_valid_cluster(entry->first_cluster)) return false;

    uint64_t cluster_index = offset / cluster_bytes;
    uint32_t in_cluster_offset = (uint32_t)(offset % cluster_bytes);
    if (cluster_index > cluster_count) return false;
    uint32_t cluster = entry->first_cluster;

    if (entry->no_fat_chain) {
        const uint64_t contiguous = (uint64_t)entry->first_cluster +
                                    cluster_index;
        if (contiguous >= (uint64_t)cluster_count + 2U) return false;
        cluster = (uint32_t)contiguous;
    } else {
        if (cluster_index > EXFAT_MAX_FILE_CHAIN_SKIP) return false;
        for (uint64_t skipped = 0U; skipped < cluster_index; ++skipped) {
            uint32_t next = 0U;
            if (!exfat_fat_next(cluster, &next) || next >= EXFAT_EOC_MIN ||
                next == EXFAT_BAD_CLUSTER || !exfat_valid_cluster(next) ||
                next == cluster) return false;
            cluster = next;
        }
    }

    uint8_t *out = (uint8_t *)buffer;
    uint32_t copied = 0U;
    uint32_t visited[10U];
    size_t visited_count = 0U;
    while (copied < length && visited_count < 10U) {
        if (!exfat_valid_cluster(cluster)) return false;
        if (!entry->no_fat_chain) {
            for (size_t prior = 0U; prior < visited_count; ++prior)
                if (visited[prior] == cluster) return false;
        }
        visited[visited_count++] = cluster;

        const uint32_t first_sector_index =
            in_cluster_offset / bytes_per_sector;
        uint32_t sector_offset = in_cluster_offset % bytes_per_sector;
        for (uint32_t sector = first_sector_index;
             sector < sectors_per_cluster && copied < length; ++sector) {
            uint64_t relative = 0U;
            if (!exfat_cluster_sector(cluster, sector, &relative)) return false;

            uint32_t amount = bytes_per_sector - sector_offset;
            if (amount > length - copied) amount = length - copied;
            const uint64_t file_position = offset + copied;
            if (file_position >= entry->valid_data_length) {
                for (uint32_t i = 0U; i < amount; ++i)
                    out[copied + i] = 0U;
            } else {
                uint32_t valid_amount = amount;
                const uint64_t valid_remaining =
                    entry->valid_data_length - file_position;
                if (valid_remaining < valid_amount)
                    valid_amount = (uint32_t)valid_remaining;
                if (!exfat_read_sector(relative, sector_buffer)) return false;
                for (uint32_t i = 0U; i < valid_amount; ++i)
                    out[copied + i] = sector_buffer[sector_offset + i];
                for (uint32_t i = valid_amount; i < amount; ++i)
                    out[copied + i] = 0U;
            }
            copied += amount;
            sector_offset = 0U;
        }
        in_cluster_offset = 0U;
        if (copied < length && !entry->no_fat_chain) {
            uint32_t next = 0U;
            if (!exfat_fat_next(cluster, &next) || next >= EXFAT_EOC_MIN ||
                next == EXFAT_BAD_CLUSTER || !exfat_valid_cluster(next) ||
                next == cluster) return false;
            cluster = next;
        } else if (copied < length) {
            const uint64_t next =
                (uint64_t)cluster + 1U;
            if (next >= (uint64_t)cluster_count + 2U) return false;
            cluster = (uint32_t)next;
        }
    }
    return copied == length;
}
