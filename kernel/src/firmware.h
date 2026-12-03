#ifndef NEXUS_FIRMWARE_H
#define NEXUS_FIRMWARE_H

#include <stdbool.h>
#include <stdint.h>

#define NEXUS_FIRMWARE_TEXT_MAX 64U

struct nexus_firmware_info {
    uint64_t firmware_type;
    bool acpi_present;
    uint8_t acpi_revision;
    char acpi_oem_id[7];

    bool smbios_present;
    bool smbios_64bit;
    uint8_t smbios_major;
    uint8_t smbios_minor;
    uint8_t smbios_doc_revision;
    uint8_t smbios_entry_point_revision;

    bool smbios_table_present;
    bool smbios_table_valid;
    uint32_t smbios_table_size;
    uint32_t smbios_structure_count;
    uint16_t smbios_expected_structure_count;

    char bios_vendor[NEXUS_FIRMWARE_TEXT_MAX];
    char bios_version[NEXUS_FIRMWARE_TEXT_MAX];
    char bios_release_date[NEXUS_FIRMWARE_TEXT_MAX];

    char system_manufacturer[NEXUS_FIRMWARE_TEXT_MAX];
    char system_product_name[NEXUS_FIRMWARE_TEXT_MAX];
    char system_version[NEXUS_FIRMWARE_TEXT_MAX];
    char system_sku[NEXUS_FIRMWARE_TEXT_MAX];
    char system_family[NEXUS_FIRMWARE_TEXT_MAX];

    char board_manufacturer[NEXUS_FIRMWARE_TEXT_MAX];
    char board_product_name[NEXUS_FIRMWARE_TEXT_MAX];
    char board_version[NEXUS_FIRMWARE_TEXT_MAX];

    char chassis_manufacturer[NEXUS_FIRMWARE_TEXT_MAX];
    uint8_t chassis_type;
    char chassis_version[NEXUS_FIRMWARE_TEXT_MAX];

    uint64_t memory_array_max_capacity_bytes;
    uint64_t memory_installed_capacity_bytes;
    uint16_t memory_array_count;
    uint16_t memory_device_slots;
    uint16_t memory_devices_present;
    uint32_t memory_speed_mt_s;
    uint32_t memory_configured_speed_mt_s;
};

bool nexus_firmware_init(uint64_t firmware_type,
                         const void *smbios_entry_32,
                         const void *smbios_entry_64,
                         const void *rsdp_address);
const struct nexus_firmware_info *nexus_firmware_get_info(void);
const char *nexus_firmware_type_label(void);
bool nexus_firmware_is_uefi(void);
bool nexus_firmware_is_legacy_bios(void);

#endif
