#include "firmware.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define TEST_TABLE_PHYSICAL 0x1000U
#define TEST_TABLE_CAPACITY 1024U

static uint8_t table_storage[TEST_TABLE_CAPACITY];

void *memory_phys_to_virt(uint64_t physical_address) {
    if (physical_address < TEST_TABLE_PHYSICAL) return NULL;
    const uint64_t offset = physical_address - TEST_TABLE_PHYSICAL;
    if (offset >= sizeof(table_storage)) return NULL;
    return &table_storage[(size_t)offset];
}

static void finish_checksum(uint8_t *bytes, size_t length,
                            size_t checksum_offset) {
    bytes[checksum_offset] = 0U;
    uint8_t sum = 0U;
    for (size_t i = 0U; i < length; ++i)
        sum = (uint8_t)(sum + bytes[i]);
    bytes[checksum_offset] = (uint8_t)(0U - sum);
}

static void make_rsdp_v2(uint8_t rsdp[36]) {
    memset(rsdp, 0, 36U);
    memcpy(rsdp, "RSD PTR ", 8U);
    memcpy(rsdp + 9U, "NEXUS ", 6U);
    rsdp[15] = 2U;
    rsdp[20] = 36U;
    finish_checksum(rsdp, 20U, 8U);
    finish_checksum(rsdp, 36U, 32U);
}

static size_t append_string_set(uint8_t *table, size_t offset,
                                const char *const *strings, size_t count) {
    for (size_t i = 0U; i < count; ++i) {
        const size_t length = strlen(strings[i]) + 1U;
        memcpy(table + offset, strings[i], length);
        offset += length;
    }
    table[offset++] = 0U;
    return offset;
}

static size_t append_empty_string_set(uint8_t *table, size_t offset) {
    table[offset++] = 0U;
    table[offset++] = 0U;
    return offset;
}

static size_t make_end_marker(uint8_t *table) {
    memset(table, 0, 6U);
    table[0] = 127U;
    table[1] = 4U;
    table[2] = 0xFFU;
    table[3] = 0xFFU;
    return 6U;
}

static size_t make_machine_smbios_table(uint8_t *table) {
    memset(table, 0, TEST_TABLE_CAPACITY);
    size_t offset = 0U;

    static const char *const bios_strings[] = {
        "Nexus Firmware Labs", "Nexus UEFI 4.2", "12/02/2026"
    };
    uint8_t *record = table + offset;
    record[0] = 0U;
    record[1] = 18U;
    record[4] = 1U;
    record[5] = 2U;
    record[8] = 3U;
    offset += 18U;
    offset = append_string_set(table, offset, bios_strings, 3U);

    static const char *const system_strings[] = {
        "Example Systems", "Nexus Reference Workstation", "Revision A",
        "NX-2026", "Workstation"
    };
    record = table + offset;
    memset(record, 0, 27U);
    record[0] = 1U;
    record[1] = 27U;
    record[4] = 1U;
    record[5] = 2U;
    record[6] = 3U;
    record[25] = 4U;
    record[26] = 5U;
    offset += 27U;
    offset = append_string_set(table, offset, system_strings, 5U);

    /* One memory array with four DIMM slots and a 64 GiB limit. */
    record = table + offset;
    memset(record, 0, 23U);
    record[0] = 16U;
    record[1] = 23U;
    record[4] = 3U;
    record[5] = 3U;
    const uint32_t extended_marker = 0x80000000U;
    const uint16_t memory_slots = 4U;
    const uint64_t maximum_memory = 64ULL * 1024ULL * 1024ULL * 1024ULL;
    memcpy(record + 7U, &extended_marker, sizeof(extended_marker));
    memcpy(record + 13U, &memory_slots, sizeof(memory_slots));
    memcpy(record + 15U, &maximum_memory, sizeof(maximum_memory));
    offset += 23U;
    offset = append_empty_string_set(table, offset);

    /* Two populated 8 GiB DDR4 DIMMs, each rated/configured at 3200 MHz. */
    static const char *const dimm_a_strings[] = {"DIMM_A1", "BANK_A"};
    record = table + offset;
    memset(record, 0, 34U);
    record[0] = 17U;
    record[1] = 34U;
    const uint16_t dimm_size_mib = 8192U;
    const uint16_t dimm_speed_mhz = 3200U;
    memcpy(record + 12U, &dimm_size_mib, sizeof(dimm_size_mib));
    record[14] = 9U;
    record[16] = 1U;
    record[17] = 2U;
    record[18] = 26U;
    memcpy(record + 21U, &dimm_speed_mhz, sizeof(dimm_speed_mhz));
    memcpy(record + 32U, &dimm_speed_mhz, sizeof(dimm_speed_mhz));
    offset += 34U;
    offset = append_string_set(table, offset, dimm_a_strings, 2U);

    static const char *const dimm_b_strings[] = {"DIMM_B1", "BANK_B"};
    record = table + offset;
    memset(record, 0, 92U);
    record[0] = 17U;
    record[1] = 92U;
    memcpy(record + 12U, &dimm_size_mib, sizeof(dimm_size_mib));
    record[14] = 9U;
    record[16] = 1U;
    record[17] = 2U;
    record[18] = 26U;
    const uint16_t extended_speed_marker = UINT16_MAX;
    const uint32_t extended_speed_mt_s = 7200U;
    const uint32_t extended_configured_speed_mt_s = 6800U;
    memcpy(record + 21U, &extended_speed_marker,
           sizeof(extended_speed_marker));
    memcpy(record + 32U, &extended_speed_marker,
           sizeof(extended_speed_marker));
    memcpy(record + 84U, &extended_speed_mt_s,
           sizeof(extended_speed_mt_s));
    memcpy(record + 88U, &extended_configured_speed_mt_s,
           sizeof(extended_configured_speed_mt_s));
    offset += 92U;
    offset = append_string_set(table, offset, dimm_b_strings, 2U);

    static const char *const board_strings[] = {
        "Example Board Co.", "NX-Board 9000", "Board Rev 2"
    };
    record = table + offset;
    memset(record, 0, 15U);
    record[0] = 2U;
    record[1] = 15U;
    record[4] = 1U;
    record[5] = 2U;
    record[6] = 3U;
    offset += 15U;
    offset = append_string_set(table, offset, board_strings, 3U);

    static const char *const chassis_strings[] = {
        "Example Systems", "Tower Chassis"
    };
    record = table + offset;
    memset(record, 0, 21U);
    record[0] = 3U;
    record[1] = 21U;
    record[4] = 1U;
    record[5] = 7U;
    record[6] = 2U;
    offset += 21U;
    offset = append_string_set(table, offset, chassis_strings, 2U);

    offset += make_end_marker(table + offset);
    return offset;
}

static void make_smbios3_entry(uint8_t entry[24], uint32_t table_size) {
    memset(entry, 0, 24U);
    memcpy(entry, "_SM3_", 5U);
    entry[6] = 24U;
    entry[7] = 3U;
    entry[8] = 6U;
    entry[9] = 1U;
    entry[10] = 1U;
    memcpy(entry + 12U, &table_size, sizeof(table_size));
    const uint64_t table_address = TEST_TABLE_PHYSICAL;
    memcpy(entry + 16U, &table_address, sizeof(table_address));
    finish_checksum(entry, 24U, 5U);
}

static void test_smbios3_machine_identity_inventory(void) {
    uint8_t rsdp[36];
    make_rsdp_v2(rsdp);
    const size_t table_size = make_machine_smbios_table(table_storage);
    assert(table_size < UINT32_MAX);

    uint8_t entry[24];
    make_smbios3_entry(entry, (uint32_t)table_size);
    assert(nexus_firmware_init(2U, NULL, entry, rsdp));

    const struct nexus_firmware_info *info = nexus_firmware_get_info();
    assert(info->acpi_present && info->acpi_revision == 2U);
    assert(strcmp(info->acpi_oem_id, "NEXUS") == 0);
    assert(info->smbios_present && info->smbios_64bit);
    assert(info->smbios_major == 3U && info->smbios_minor == 6U);
    assert(info->smbios_doc_revision == 1U);
    assert(info->smbios_table_present && info->smbios_table_valid);
    assert(info->smbios_table_size == table_size);
    assert(info->smbios_structure_count == 7U);
    assert(strcmp(info->bios_vendor, "Nexus Firmware Labs") == 0);
    assert(strcmp(info->bios_version, "Nexus UEFI 4.2") == 0);
    assert(strcmp(info->bios_release_date, "12/02/2026") == 0);
    assert(strcmp(info->system_manufacturer, "Example Systems") == 0);
    assert(strcmp(info->system_product_name,
                  "Nexus Reference Workstation") == 0);
    assert(strcmp(info->system_version, "Revision A") == 0);
    assert(strcmp(info->system_sku, "NX-2026") == 0);
    assert(strcmp(info->system_family, "Workstation") == 0);
    assert(strcmp(info->board_manufacturer, "Example Board Co.") == 0);
    assert(strcmp(info->board_product_name, "NX-Board 9000") == 0);
    assert(strcmp(info->board_version, "Board Rev 2") == 0);
    assert(strcmp(info->chassis_manufacturer, "Example Systems") == 0);
    assert(info->chassis_type == 7U);
    assert(strcmp(info->chassis_version, "Tower Chassis") == 0);
    assert(info->memory_array_count == 1U);
    assert(info->memory_device_slots == 4U);
    assert(info->memory_devices_present == 2U);
    assert(info->memory_installed_capacity_bytes ==
           16ULL * 1024ULL * 1024ULL * 1024ULL);
    assert(info->memory_array_max_capacity_bytes ==
           64ULL * 1024ULL * 1024ULL * 1024ULL);
    assert(info->memory_speed_mt_s == 7200U);
    assert(info->memory_configured_speed_mt_s == 6800U);
    assert(strcmp(nexus_firmware_type_label(), "UEFI 64-BIT") == 0);
    assert(nexus_firmware_is_uefi());
    assert(!nexus_firmware_is_legacy_bios());

    /* Reinitialization must clear stale inventory instead of retaining it. */
    memset(entry, 0, sizeof(entry));
    assert(nexus_firmware_init(0U, NULL, NULL, NULL));
    info = nexus_firmware_get_info();
    assert(!info->smbios_present && info->system_product_name[0] == '\0');
    assert(nexus_firmware_is_legacy_bios());
    assert(!nexus_firmware_is_uefi());
}

static void test_smbios2_inventory_and_checksum_validation(void) {
    memset(table_storage, 0, sizeof(table_storage));
    const size_t table_size = make_end_marker(table_storage);

    uint8_t entry[31] = {0U};
    memcpy(entry, "_SM_", 4U);
    entry[5] = sizeof(entry);
    entry[6] = 2U;
    entry[7] = 8U;
    memcpy(entry + 16U, "_DMI_", 5U);
    const uint16_t length = (uint16_t)table_size;
    const uint32_t address = TEST_TABLE_PHYSICAL;
    const uint16_t structures = 1U;
    memcpy(entry + 22U, &length, sizeof(length));
    memcpy(entry + 24U, &address, sizeof(address));
    memcpy(entry + 28U, &structures, sizeof(structures));
    finish_checksum(entry + 16U, 15U, 5U);
    finish_checksum(entry, sizeof(entry), 4U);

    assert(nexus_firmware_init(0U, entry, NULL, NULL));
    const struct nexus_firmware_info *info = nexus_firmware_get_info();
    assert(info->smbios_present && !info->smbios_64bit);
    assert(info->smbios_major == 2U && info->smbios_minor == 8U);
    assert(info->smbios_table_present && info->smbios_table_valid);
    assert(info->smbios_expected_structure_count == 1U);
    assert(strcmp(nexus_firmware_type_label(), "LEGACY BIOS") == 0);

    entry[4] ^= 0x01U;
    assert(nexus_firmware_init(0U, entry, NULL, NULL));
    assert(!nexus_firmware_get_info()->smbios_present);
}

static void test_malformed_table_is_bounded_and_reported(void) {
    memset(table_storage, 0, sizeof(table_storage));
    table_storage[0] = 0U;
    table_storage[1] = 0U; /* Invalid formatted length. */

    uint8_t entry[24];
    make_smbios3_entry(entry, 32U);
    assert(nexus_firmware_init(2U, NULL, entry, NULL));
    const struct nexus_firmware_info *info = nexus_firmware_get_info();
    assert(info->smbios_present);
    assert(info->smbios_table_present);
    assert(!info->smbios_table_valid);
    assert(info->smbios_structure_count == 0U);

    make_smbios3_entry(entry, 0xFFFFFFFFU);
    assert(nexus_firmware_init(2U, NULL, entry, NULL));
    assert(!nexus_firmware_get_info()->smbios_table_present);
}

static void test_acpi_v1_checksum_and_bad_signature(void) {
    uint8_t rsdp[20] = {0U};
    memcpy(rsdp, "RSD PTR ", 8U);
    rsdp[15] = 0U;
    finish_checksum(rsdp, sizeof(rsdp), 8U);
    assert(nexus_firmware_init(0U, NULL, NULL, rsdp));
    assert(nexus_firmware_get_info()->acpi_present);
    rsdp[0] ^= 1U;
    assert(nexus_firmware_init(0U, NULL, NULL, rsdp));
    assert(!nexus_firmware_get_info()->acpi_present);
}

int main(void) {
    test_smbios3_machine_identity_inventory();
    test_smbios2_inventory_and_checksum_validation();
    test_malformed_table_is_bounded_and_reported();
    test_acpi_v1_checksum_and_bad_signature();
    puts("NEXUS FIRMWARE INVENTORY TESTS PASSED");
    return 0;
}
