#ifndef NEXUS_UEFI_BOOT_H
#define NEXUS_UEFI_BOOT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct nexus_uefi_boot_partition {
    uint32_t partition_number;
    uint64_t first_lba;
    uint64_t block_count;
    const uint8_t *unique_guid;
};

/* Narrow variable-service interface so the load-option and BootOrder code can
 * be exercised by host tests without pretending to provide UEFI firmware. */
struct nexus_uefi_variable_services {
    void *context;
    uint64_t (*get_variable)(void *context, const uint16_t *name,
                             const uint8_t vendor_guid[16],
                             uint32_t *attributes, size_t *data_size,
                             void *data);
    uint64_t (*set_variable)(void *context, const uint16_t *name,
                             const uint8_t vendor_guid[16],
                             uint32_t attributes, size_t data_size,
                             const void *data);
};

enum nexus_uefi_boot_result {
    NEXUS_UEFI_BOOT_REGISTERED = 0,
    NEXUS_UEFI_BOOT_UNAVAILABLE,
    NEXUS_UEFI_BOOT_INVALID,
    NEXUS_UEFI_BOOT_VARIABLE_READ_FAILED,
    NEXUS_UEFI_BOOT_VARIABLE_WRITE_FAILED,
    NEXUS_UEFI_BOOT_NO_FREE_NUMBER
};

bool nexus_uefi_boot_init(const void *efi_system_table, uint64_t hhdm_offset);
enum nexus_uefi_boot_result nexus_uefi_boot_register(
    const struct nexus_uefi_boot_partition *partition);
enum nexus_uefi_boot_result nexus_uefi_boot_register_with_services(
    const struct nexus_uefi_variable_services *services,
    const struct nexus_uefi_boot_partition *partition);
bool nexus_uefi_boot_build_load_option(
    const struct nexus_uefi_boot_partition *partition,
    uint8_t *output, size_t capacity, size_t *output_size);

#endif
