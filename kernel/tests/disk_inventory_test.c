#include "blockdev.h"
#include "disk_inventory.h"

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define TEST_BLOCK_SIZE 512U
#define TEST_BLOCK_COUNT 64U

struct mock_disk {
    uint8_t bytes[TEST_BLOCK_COUNT][TEST_BLOCK_SIZE];
    bool fail_reads;
    uint32_t read_count;
};

static bool mock_read(void *context, uint64_t lba,
                      uint32_t count, void *buffer) {
    struct mock_disk *disk = (struct mock_disk *)context;
    if (disk == NULL || disk->fail_reads || buffer == NULL ||
        count == 0U || lba >= TEST_BLOCK_COUNT ||
        count > TEST_BLOCK_COUNT - lba) return false;
    ++disk->read_count;
    memcpy(buffer, &disk->bytes[lba][0],
           (size_t)count * TEST_BLOCK_SIZE);
    return true;
}

static struct nexus_block_device make_disk(struct mock_disk *disk) {
    struct nexus_block_device device = {0};
    (void)strncpy(device.name, "mockdisk0", sizeof(device.name) - 1U);
    (void)strncpy(device.stable_id, "TEST-READONLY-001",
                  sizeof(device.stable_id) - 1U);
    (void)strncpy(device.model, "Nexus inventory test",
                  sizeof(device.model) - 1U);
    device.block_count = TEST_BLOCK_COUNT;
    device.block_size = TEST_BLOCK_SIZE;
    device.max_blocks_per_request = 8U;
    device.flags = NEXUS_BLOCKDEV_READ_ONLY;
    device.transport = NEXUS_BLOCKDEV_TRANSPORT_AHCI;
    device.context = disk;
    device.read = mock_read;
    return device;
}

int main(void) {
    struct mock_disk disk = {0};
    struct nexus_block_device device = make_disk(&disk);
    blockdev_init();
    assert(blockdev_register(&device));
    const struct nexus_block_device *registered = blockdev_at(0U);
    assert(registered != NULL);

    struct nexus_disk_inventory inventory;
    assert(disk_inventory_scan(registered, &inventory));
    assert(inventory.layout == NEXUS_DISK_LAYOUT_EMPTY);
    assert(!inventory.has_existing_data);
    assert(inventory.partition_count == 0U);

    /* Two existing MBR partitions stay visible, including both filesystem
     * labels, without any write callback being registered.
     */
    disk.bytes[0][446U + 4U] = 0x07U;
    disk.bytes[0][446U + 8U] = 1U;
    disk.bytes[0][446U + 12U] = 16U;
    disk.bytes[0][462U + 4U] = 0x0CU;
    disk.bytes[0][462U + 8U] = 20U;
    disk.bytes[0][462U + 12U] = 20U;
    disk.bytes[0][510U] = 0x55U;
    disk.bytes[0][511U] = 0xAAU;
    memcpy(&disk.bytes[1][3U], "NTFS    ", 8U);
    memcpy(&disk.bytes[20][82U], "FAT32   ", 8U);
    assert(disk_inventory_scan(registered, &inventory));
    assert(inventory.layout == NEXUS_DISK_LAYOUT_MBR);
    assert(inventory.has_existing_data);
    assert(inventory.partition_count == 2U);
    assert(inventory.partitions[0].first_lba == 1U);
    assert(inventory.partitions[0].last_lba == 16U);
    assert(inventory.partitions[0].filesystem == NEXUS_DISK_FS_NTFS);
    assert(inventory.partitions[1].filesystem == NEXUS_DISK_FS_FAT32);

    /* Raw unknown bytes and damaged GPT metadata are not mistaken for blanks. */
    memset(disk.bytes, 0, sizeof(disk.bytes));
    disk.bytes[0][100U] = 0x5AU;
    disk.bytes[37][20U] = 0x37U;
    assert(disk_inventory_scan(registered, &inventory));
    assert(inventory.layout == NEXUS_DISK_LAYOUT_UNRECOGNIZED_DATA);
    assert(inventory.has_existing_data);

    memset(disk.bytes, 0, sizeof(disk.bytes));
    disk.bytes[0][446U + 4U] = 0xEEU;
    disk.bytes[0][446U + 8U] = 1U;
    disk.bytes[0][446U + 12U] = 63U;
    disk.bytes[0][510U] = 0x55U;
    disk.bytes[0][511U] = 0xAAU;
    memcpy(&disk.bytes[1][0U], "EFI PART", 8U);
    assert(disk_inventory_scan(registered, &inventory));
    assert(inventory.layout == NEXUS_DISK_LAYOUT_GPT_DAMAGED);
    assert(inventory.has_existing_data);

    disk.fail_reads = true;
    assert(!disk_inventory_scan(registered, &inventory));
    assert(inventory.layout == NEXUS_DISK_LAYOUT_READ_ERROR);
    assert(strcmp(disk_inventory_layout_label(
        NEXUS_DISK_LAYOUT_UNRECOGNIZED_DATA), "UNRECOGNIZED DATA") == 0);
    assert(strcmp(disk_inventory_filesystem_label(
        NEXUS_DISK_FS_NTFS), "NTFS") == 0);
    return 0;
}
