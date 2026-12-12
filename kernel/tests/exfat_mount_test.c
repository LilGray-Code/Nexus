#include "exfat.h"
#include "blockdev.h"

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define TEST_SECTORS 160U
#define TEST_PARTITION_START 8U
#define TEST_PARTITION_SECTORS 128U
#define TEST_VOLUME_SECTORS 64U
#define TEST_FAT_OFFSET 24U
#define TEST_FAT_LENGTH 1U
#define TEST_HEAP_OFFSET 25U
#define TEST_CLUSTER_COUNT 32U
#define TEST_ROOT_CLUSTER 2U

static uint8_t disk[TEST_SECTORS][512U];

static void put16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
}
static void put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static void put64(uint8_t *p, uint64_t v) {
    put32(p, (uint32_t)v); put32(p + 4U, (uint32_t)(v >> 32));
}
static uint32_t boot_checksum(void) {
    uint32_t sum = 0U;
    for (uint32_t s = 0U; s < 11U; ++s) {
        for (uint32_t b = 0U; b < 512U; ++b) {
            if (s == 0U && (b == 106U || b == 107U || b == 112U))
                continue;
            sum = (sum >> 1) | (sum << 31);
            sum += disk[TEST_PARTITION_START + s][b];
        }
    }
    return sum;
}
static uint16_t set_checksum(uint8_t set[3U][32U]) {
    uint16_t sum = 0U;
    for (size_t e = 0U; e < 3U; ++e) {
        for (size_t b = 0U; b < 32U; ++b) {
            if (e == 0U && (b == 2U || b == 3U)) continue;
            sum = (uint16_t)((sum >> 1) | (uint16_t)(sum << 15));
            sum = (uint16_t)(sum + set[e][b]);
        }
    }
    return sum;
}
static bool mock_read(void *context, uint64_t lba, uint32_t count,
                      void *buffer) {
    (void)context;
    if (count == 0U || lba >= TEST_SECTORS ||
        count > TEST_SECTORS - lba) return false;
    memcpy(buffer, &disk[lba][0], (size_t)count * 512U);
    return true;
}
bool blockdev_read(const struct nexus_block_device *device,
                   uint64_t lba, uint32_t count, void *buffer) {
    return device != NULL && device->read != NULL &&
           device->read(device->context, lba, count, buffer);
}
void serial_write(const char *text) { (void)text; }
void serial_write_hex(uint64_t value) { (void)value; }

static void format_test_volume(void) {
    memset(disk, 0, sizeof(disk));
    uint8_t *boot = disk[TEST_PARTITION_START];
    memcpy(boot + 3U, "EXFAT   ", 8U);
    put64(boot + 64U, TEST_PARTITION_START);
    put64(boot + 72U, TEST_VOLUME_SECTORS);
    put32(boot + 80U, TEST_FAT_OFFSET);
    put32(boot + 84U, TEST_FAT_LENGTH);
    put32(boot + 88U, TEST_HEAP_OFFSET);
    put32(boot + 92U, TEST_CLUSTER_COUNT);
    put32(boot + 96U, TEST_ROOT_CLUSTER);
    put16(boot + 104U, 0x0100U);
    boot[108U] = 9U;
    boot[109U] = 0U;
    boot[110U] = 1U;
    boot[510U] = 0x55U;
    boot[511U] = 0xAAU;

    uint8_t *fat = disk[TEST_PARTITION_START + TEST_FAT_OFFSET];
    put32(fat + TEST_ROOT_CLUSTER * 4U, 0xFFFFFFFFU);
    put32(fat + 4U * 4U, 0xFFFFFFFFU); /* HELLO.TXT FAT-chain terminator. */

    /* A root allocation-bitmap record followed by HELLO.TXT. */
    uint8_t *root = disk[TEST_PARTITION_START + TEST_HEAP_OFFSET];
    root[0U] = 0x81U;
    root[1U] = 0U;
    put32(root + 20U, 3U);
    put64(root + 24U, 4U);
    uint8_t (*set)[32U] = (uint8_t (*)[32U])(root + 32U);
    set[0][0] = 0x85U;
    set[0][1] = 2U;
    put16(set[0] + 4U, 0x20U);
    set[1][0] = 0xC0U;
    set[1][1] = 0x03U; /* AllocationPossible | NoFatChain. */
    set[1][3] = 9U;
    put64(set[1] + 8U, 5U);
    put32(set[1] + 20U, 4U);
    put64(set[1] + 24U, 5U);
    set[2][0] = 0xC1U;
    const char name[] = "HELLO.TXT";
    for (size_t i = 0U; i < sizeof(name) - 1U; ++i)
        put16(set[2] + 2U + i * 2U, (uint16_t)name[i]);
    put16(set[0] + 2U, set_checksum(set));

    /* A contiguous one-cluster subdirectory tests the NoFatChain directory
     * path as well as the ordinary file entry set above.
     */
    uint8_t (*directory_set)[32U] =
        (uint8_t (*)[32U])(root + 128U);
    directory_set[0][0] = 0x85U;
    directory_set[0][1] = 2U;
    put16(directory_set[0] + 4U, 0x10U);
    directory_set[1][0] = 0xC0U;
    directory_set[1][1] = 0x03U;
    directory_set[1][3] = 3U;
    put64(directory_set[1] + 8U, 512U);
    put32(directory_set[1] + 20U, 5U);
    put64(directory_set[1] + 24U, 512U);
    directory_set[2][0] = 0xC1U;
    put16(directory_set[2] + 2U, 'D');
    put16(directory_set[2] + 4U, 'I');
    put16(directory_set[2] + 6U, 'R');
    put16(directory_set[0] + 2U, set_checksum(directory_set));
    root[224U] = 0U; /* Terminator after both entry sets. */
    disk[TEST_PARTITION_START + TEST_HEAP_OFFSET + 3U][0U] = 0U;

    memcpy(disk[TEST_PARTITION_START + TEST_HEAP_OFFSET + 2U],
           "NEXUS", 5U);
    const uint32_t checksum = boot_checksum();
    for (uint32_t b = 0U; b + 4U <= 512U; b += 4U)
        put32(disk[TEST_PARTITION_START + 11U] + b, checksum);
}

int main(void) {
    struct nexus_block_device device = {0};
    device.block_count = TEST_SECTORS;
    device.block_size = 512U;
    device.max_blocks_per_request = 1U;
    device.read = mock_read;
    struct nexus_gpt_partition partition = {0};
    partition.first_lba = TEST_PARTITION_START;
    partition.last_lba = TEST_PARTITION_START + TEST_PARTITION_SECTORS - 1U;

    format_test_volume();
    assert(exfat_mount(&device, &partition));
    assert(exfat_root_cluster() == TEST_ROOT_CLUSTER);
    assert(exfat_root_entry_count() == 2U);
    const struct nexus_exfat_entry *entry = exfat_root_entry_at(0U);
    assert(entry != NULL);
    assert(strcmp(entry->name, "HELLO.TXT") == 0);
    assert(entry->data_length == 5U && entry->no_fat_chain);
    uint8_t output[5U] = {0};
    assert(exfat_read_file(entry, 0U, sizeof(output), output));
    assert(memcmp(output, "NEXUS", sizeof(output)) == 0);

    /* The FAT-chain path reads the same file without its NoFatChain flag. */
    struct nexus_exfat_entry chained = *entry;
    chained.no_fat_chain = false;
    memset(output, 0, sizeof(output));
    assert(exfat_read_file(&chained, 0U, sizeof(output), output));
    assert(memcmp(output, "NEXUS", sizeof(output)) == 0);

    /* Directory traversal uses its stream-entry allocation flag; it must
     * not follow an uninitialised FAT entry for a contiguous directory.
     */
    const struct nexus_exfat_entry *directory = exfat_root_entry_at(1U);
    assert(directory != NULL && (directory->attributes & 0x10U) != 0U);
    assert(strcmp(directory->name, "DIR") == 0 && directory->no_fat_chain);
    assert(exfat_read_directory_layout(directory->first_cluster,
                                       directory->no_fat_chain));
    assert(exfat_root_entry_count() == 0U);
    assert(exfat_read_directory(TEST_ROOT_CLUSTER));
    assert(exfat_root_entry_count() == 2U);

    uint8_t zeroed[4U] = {1U,1U,1U,1U};
    struct nexus_exfat_entry sparse = *entry;
    sparse.data_length = 4U;
    sparse.valid_data_length = 2U;
    assert(exfat_read_file(&sparse, 0U, sizeof(zeroed), zeroed));
    assert(zeroed[0] == 'N' && zeroed[1] == 'E');
    assert(zeroed[2] == 0U && zeroed[3] == 0U);

    /* A damaged entry-set checksum must not expose a corrupted file. */
    uint8_t *root = disk[TEST_PARTITION_START + TEST_HEAP_OFFSET];
    root[32U + 2U] ^= 0x01U;
    assert(!exfat_read_directory(TEST_ROOT_CLUSTER));
    root[32U + 2U] ^= 0x01U;

    /* Bad boot-region checksum and out-of-partition geometry fail closed. */
    disk[TEST_PARTITION_START + 11U][0U] ^= 0x01U;
    assert(!exfat_mount(&device, &partition));
    format_test_volume();
    put64(disk[TEST_PARTITION_START] + 72U, TEST_PARTITION_SECTORS + 1U);
    assert(!exfat_mount(&device, &partition));
    return 0;
}
