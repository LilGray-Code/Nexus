#include "firmware.h"

#include "memory.h"

#include <stddef.h>
#include <stdint.h>

#define SMBIOS3_ENTRY_MAX_LENGTH 64U
#define SMBIOS2_ENTRY_MAX_LENGTH 64U
#define ACPI_RSDP_V2_MIN_LENGTH 36U
#define ACPI_RSDP_MAX_LENGTH 4096U
#define SMBIOS_MAX_TABLE_SIZE (16U * 1024U * 1024U)
#define SMBIOS_MAX_STRUCTURES 4096U

static struct nexus_firmware_info firmware_info;

static bool signature_equals(const uint8_t *actual,
                             const char *expected, size_t length) {
    if (actual == NULL || expected == NULL) return false;
    for (size_t i = 0U; i < length; ++i)
        if (actual[i] != (uint8_t)expected[i]) return false;
    return true;
}

static bool checksum_valid(const uint8_t *bytes, size_t length) {
    if (bytes == NULL || length == 0U) return false;
    uint8_t sum = 0U;
    for (size_t i = 0U; i < length; ++i)
        sum = (uint8_t)(sum + bytes[i]);
    return sum == 0U;
}

static uint16_t read_le16(const uint8_t *bytes) {
    return (uint16_t)bytes[0] | (uint16_t)((uint16_t)bytes[1] << 8);
}

static uint32_t read_le32(const uint8_t *bytes) {
    return (uint32_t)bytes[0] |
           ((uint32_t)bytes[1] << 8) |
           ((uint32_t)bytes[2] << 16) |
           ((uint32_t)bytes[3] << 24);
}

static uint64_t read_le64(const uint8_t *bytes) {
    return (uint64_t)read_le32(bytes) |
           ((uint64_t)read_le32(bytes + 4U) << 32);
}

static void copy_sanitized_text(char *destination, size_t capacity,
                                const uint8_t *source, size_t length) {
    if (destination == NULL || capacity == 0U) return;
    size_t used = 0U;
    if (source != NULL) {
        for (size_t i = 0U; i < length && used + 1U < capacity; ++i) {
            const uint8_t value = source[i];
            if (value == 0U) break;
            destination[used++] =
                value >= 0x20U && value <= 0x7EU ? (char)value : '?';
        }
    }
    while (used != 0U && destination[used - 1U] == ' ') --used;
    destination[used] = '\0';
}

static bool text_is_empty(const char *text) {
    return text == NULL || text[0] == '\0';
}

static bool parse_rsdp(const void *address, uint8_t *revision) {
    if (address == NULL || revision == NULL) return false;
    const uint8_t *bytes = (const uint8_t *)address;
    if (!signature_equals(bytes, "RSD PTR ", 8U) ||
        !checksum_valid(bytes, 20U)) return false;

    const uint8_t acpi_revision = bytes[15];
    if (acpi_revision >= 2U) {
        const uint32_t length = read_le32(bytes + 20U);
        if (length < ACPI_RSDP_V2_MIN_LENGTH ||
            length > ACPI_RSDP_MAX_LENGTH ||
            !checksum_valid(bytes, length)) return false;
    }
    copy_sanitized_text(firmware_info.acpi_oem_id,
                        sizeof(firmware_info.acpi_oem_id), bytes + 9U, 6U);
    *revision = acpi_revision;
    return true;
}

/*
 * SMBIOS records contain a formatted section followed by a NUL-terminated
 * string set and a second NUL. Every read is constrained by the firmware
 * table's advertised length; a malformed record stops the scan rather than
 * allowing later structures to be interpreted at an untrusted offset.
 */
static size_t smbios_record_size(const uint8_t *record,
                                 const uint8_t *table_end) {
    if (record == NULL || table_end == NULL || record > table_end ||
        (size_t)(table_end - record) < 4U) return 0U;

    const size_t formatted_length = record[1];
    const size_t remaining = (size_t)(table_end - record);
    if (formatted_length < 4U || formatted_length > remaining) return 0U;

    const uint8_t *cursor = record + formatted_length;
    while (cursor < table_end) {
        /* The second NUL follows the final string's own terminator. */
        if (*cursor == 0U) {
            if ((size_t)(table_end - cursor) < 2U || cursor[1] != 0U)
                return 0U;
            return (size_t)(cursor + 2U - record);
        }
        while (cursor < table_end && *cursor != 0U) ++cursor;
        if (cursor == table_end) return 0U;
        if ((size_t)(table_end - cursor) >= 2U && cursor[1] == 0U)
            return (size_t)(cursor + 2U - record);
        ++cursor;
    }
    return 0U;
}

static void copy_smbios_string(const uint8_t *record,
                               size_t record_size,
                               uint8_t string_index,
                               char *destination, size_t capacity) {
    if (destination == NULL || capacity == 0U) return;
    destination[0] = '\0';
    if (record == NULL || string_index == 0U ||
        record_size < 6U || record[1] < 4U ||
        record[1] >= record_size) return;

    const uint8_t *cursor = record + record[1];
    const uint8_t *end = record + record_size;
    uint8_t current = 1U;
    while (cursor < end && *cursor != 0U) {
        const uint8_t *start = cursor;
        while (cursor < end && *cursor != 0U) ++cursor;
        if (cursor == end) return;
        if (current == string_index) {
            copy_sanitized_text(destination, capacity, start,
                                (size_t)(cursor - start));
            return;
        }
        ++current;
        ++cursor;
    }
}

static void copy_record_string(const uint8_t *record,
                               size_t record_size,
                               uint8_t string_offset,
                               char *destination, size_t capacity) {
    if (record == NULL || record[1] <= string_offset) return;
    copy_smbios_string(record, record_size, record[string_offset],
                       destination, capacity);
}

static void add_u64_saturating(uint64_t *total, uint64_t value) {
    if (total == NULL) return;
    if (UINT64_MAX - *total < value) *total = UINT64_MAX;
    else *total += value;
}

static void increment_u16_saturating(uint16_t *value) {
    if (value != NULL && *value != UINT16_MAX) ++*value;
}

/* SMBIOS Type 17 Size is KiB when bit 15 is set, otherwise MiB.
   0 and 0xffff mean no module / unknown; 0x7fff selects Extended Size. */
static uint64_t smbios_memory_device_capacity(const uint8_t *record,
                                              uint8_t formatted_length) {
    if (record == NULL || formatted_length < 14U) return 0U;
    const uint16_t size = read_le16(record + 12U);
    if (size == 0U || size == UINT16_MAX) return 0U;

    uint64_t amount = 0U;
    uint64_t multiplier = 0U;
    if (size == 0x7FFFU) {
        if (formatted_length < 32U) return 0U;
        amount = read_le32(record + 28U) & 0x7FFFFFFFU;
        multiplier = 1024ULL * 1024ULL;
    } else if ((size & 0x8000U) != 0U) {
        amount = size & 0x7FFFU;
        multiplier = 1024ULL;
    } else {
        amount = size;
        multiplier = 1024ULL * 1024ULL;
    }
    if (amount > UINT64_MAX / multiplier) return UINT64_MAX;
    return amount * multiplier;
}

static void parse_smbios_record(const uint8_t *record, size_t record_size) {
    const uint8_t type = record[0];
    const uint8_t formatted_length = record[1];

    switch (type) {
        case 0U: /* BIOS Information */
            if (text_is_empty(firmware_info.bios_vendor))
                copy_record_string(record, record_size, 4U,
                    firmware_info.bios_vendor,
                    sizeof(firmware_info.bios_vendor));
            if (text_is_empty(firmware_info.bios_version))
                copy_record_string(record, record_size, 5U,
                    firmware_info.bios_version,
                    sizeof(firmware_info.bios_version));
            if (text_is_empty(firmware_info.bios_release_date))
                copy_record_string(record, record_size, 8U,
                    firmware_info.bios_release_date,
                    sizeof(firmware_info.bios_release_date));
            break;

        case 1U: /* System Information */
            if (text_is_empty(firmware_info.system_manufacturer))
                copy_record_string(record, record_size, 4U,
                    firmware_info.system_manufacturer,
                    sizeof(firmware_info.system_manufacturer));
            if (text_is_empty(firmware_info.system_product_name))
                copy_record_string(record, record_size, 5U,
                    firmware_info.system_product_name,
                    sizeof(firmware_info.system_product_name));
            if (text_is_empty(firmware_info.system_version))
                copy_record_string(record, record_size, 6U,
                    firmware_info.system_version,
                    sizeof(firmware_info.system_version));
            if (formatted_length > 25U &&
                text_is_empty(firmware_info.system_sku))
                copy_record_string(record, record_size, 25U,
                    firmware_info.system_sku,
                    sizeof(firmware_info.system_sku));
            if (formatted_length > 26U &&
                text_is_empty(firmware_info.system_family))
                copy_record_string(record, record_size, 26U,
                    firmware_info.system_family,
                    sizeof(firmware_info.system_family));
            break;

        case 2U: /* Baseboard Information */
            if (text_is_empty(firmware_info.board_manufacturer))
                copy_record_string(record, record_size, 4U,
                    firmware_info.board_manufacturer,
                    sizeof(firmware_info.board_manufacturer));
            if (text_is_empty(firmware_info.board_product_name))
                copy_record_string(record, record_size, 5U,
                    firmware_info.board_product_name,
                    sizeof(firmware_info.board_product_name));
            if (text_is_empty(firmware_info.board_version))
                copy_record_string(record, record_size, 6U,
                    firmware_info.board_version,
                    sizeof(firmware_info.board_version));
            break;

        case 16U: /* Physical Memory Array */
            if (formatted_length >= 15U) {
                const uint32_t maximum_capacity_kib = read_le32(record + 7U);
                uint64_t maximum_capacity_bytes = 0U;
                if (maximum_capacity_kib == 0x80000000U) {
                    if (formatted_length >= 23U)
                        maximum_capacity_bytes = read_le64(record + 15U);
                } else if (maximum_capacity_kib != 0U) {
                    maximum_capacity_bytes =
                        (uint64_t)maximum_capacity_kib * 1024ULL;
                }
                add_u64_saturating(
                    &firmware_info.memory_array_max_capacity_bytes,
                    maximum_capacity_bytes);
                increment_u16_saturating(&firmware_info.memory_array_count);
                const uint16_t device_slots = read_le16(record + 13U);
                if (device_slots != UINT16_MAX) {
                    if (UINT16_MAX - firmware_info.memory_device_slots <
                        device_slots)
                        firmware_info.memory_device_slots = UINT16_MAX;
                    else
                        firmware_info.memory_device_slots =
                            (uint16_t)(firmware_info.memory_device_slots +
                                       device_slots);
                }
            }
            break;

        case 17U: /* Memory Device */
            if (formatted_length >= 14U) {
                const uint64_t capacity =
                    smbios_memory_device_capacity(record, formatted_length);
                if (capacity != 0U) {
                    add_u64_saturating(
                        &firmware_info.memory_installed_capacity_bytes,
                        capacity);
                    increment_u16_saturating(
                        &firmware_info.memory_devices_present);
                }
            }
            if (formatted_length >= 23U) {
                const uint16_t base_speed = read_le16(record + 21U);
                if (base_speed != 0U && base_speed != UINT16_MAX) {
                    if (base_speed > firmware_info.memory_speed_mt_s)
                        firmware_info.memory_speed_mt_s = base_speed;
                } else if (base_speed == UINT16_MAX &&
                           formatted_length >= 88U) {
                    /* SMBIOS 3.3+ Extended Speed is a 31-bit MT/s value. */
                    const uint32_t extended_speed =
                        read_le32(record + 84U) & 0x7FFFFFFFU;
                    if (extended_speed > firmware_info.memory_speed_mt_s)
                        firmware_info.memory_speed_mt_s = extended_speed;
                }
            }
            if (formatted_length >= 34U) {
                const uint16_t base_configured_speed =
                    read_le16(record + 32U);
                if (base_configured_speed != 0U &&
                    base_configured_speed != UINT16_MAX) {
                    if (base_configured_speed >
                        firmware_info.memory_configured_speed_mt_s)
                        firmware_info.memory_configured_speed_mt_s =
                            base_configured_speed;
                } else if (base_configured_speed == UINT16_MAX &&
                           formatted_length >= 92U) {
                    const uint32_t extended_configured_speed =
                        read_le32(record + 88U) & 0x7FFFFFFFU;
                    if (extended_configured_speed >
                        firmware_info.memory_configured_speed_mt_s)
                        firmware_info.memory_configured_speed_mt_s =
                            extended_configured_speed;
                }
            }
            break;

        case 3U: /* System Enclosure / Chassis */
            if (text_is_empty(firmware_info.chassis_manufacturer))
                copy_record_string(record, record_size, 4U,
                    firmware_info.chassis_manufacturer,
                    sizeof(firmware_info.chassis_manufacturer));
            if (formatted_length > 5U)
                firmware_info.chassis_type =
                    (uint8_t)(record[5] & 0x7FU);
            if (text_is_empty(firmware_info.chassis_version))
                copy_record_string(record, record_size, 6U,
                    firmware_info.chassis_version,
                    sizeof(firmware_info.chassis_version));
            break;

        default:
            break;
    }
}

static void parse_smbios_table(uint64_t physical_address, uint32_t table_size,
                               uint16_t expected_structure_count) {
    firmware_info.smbios_table_present = false;
    firmware_info.smbios_table_valid = false;
    firmware_info.smbios_table_size = 0U;
    firmware_info.smbios_structure_count = 0U;
    firmware_info.smbios_expected_structure_count =
        expected_structure_count;

    if (physical_address == 0U || table_size == 0U ||
        table_size > SMBIOS_MAX_TABLE_SIZE ||
        physical_address > UINT64_MAX - (uint64_t)table_size) return;

    const uint8_t *table =
        (const uint8_t *)memory_phys_to_virt(physical_address);
    if (table == NULL) return;

    firmware_info.smbios_table_present = true;
    firmware_info.smbios_table_size = table_size;
    const uint8_t *cursor = table;
    const uint8_t *end = table + table_size;
    bool end_marker_seen = false;

    while (cursor < end &&
           firmware_info.smbios_structure_count < SMBIOS_MAX_STRUCTURES) {
        const size_t record_size = smbios_record_size(cursor, end);
        if (record_size == 0U) break;

        if (cursor[0] == 127U) {
            end_marker_seen = true;
            break;
        }

        parse_smbios_record(cursor, record_size);
        ++firmware_info.smbios_structure_count;
        cursor += record_size;
    }

    firmware_info.smbios_table_valid = end_marker_seen;
}

static bool parse_smbios3(const void *entry_point) {
    if (entry_point == NULL) return false;
    const uint8_t *bytes = (const uint8_t *)entry_point;
    if (!signature_equals(bytes, "_SM3_", 5U)) return false;

    const uint8_t length = bytes[6];
    if (length < 24U || length > SMBIOS3_ENTRY_MAX_LENGTH ||
        !checksum_valid(bytes, length)) return false;

    firmware_info.smbios_major = bytes[7];
    firmware_info.smbios_minor = bytes[8];
    firmware_info.smbios_doc_revision = bytes[9];
    firmware_info.smbios_entry_point_revision = bytes[10];
    firmware_info.smbios_64bit = true;
    firmware_info.smbios_present = true;

    parse_smbios_table(read_le64(bytes + 16U),
                       read_le32(bytes + 12U), 0U);
    return true;
}

static bool parse_smbios2(const void *entry_point) {
    if (entry_point == NULL) return false;
    const uint8_t *bytes = (const uint8_t *)entry_point;
    if (!signature_equals(bytes, "_SM_", 4U)) return false;

    const uint8_t length = bytes[5];
    if (length < 31U || length > SMBIOS2_ENTRY_MAX_LENGTH ||
        !checksum_valid(bytes, length) ||
        !signature_equals(bytes + 16U, "_DMI_", 5U) ||
        !checksum_valid(bytes + 16U, 15U)) return false;

    firmware_info.smbios_major = bytes[6];
    firmware_info.smbios_minor = bytes[7];
    firmware_info.smbios_doc_revision = 0U;
    firmware_info.smbios_entry_point_revision = bytes[10];
    firmware_info.smbios_64bit = false;
    firmware_info.smbios_present = true;

    parse_smbios_table(read_le32(bytes + 24U),
                       read_le16(bytes + 22U), read_le16(bytes + 28U));
    return true;
}

bool nexus_firmware_init(uint64_t firmware_type,
                         const void *smbios_entry_32,
                         const void *smbios_entry_64,
                         const void *rsdp_address) {
    firmware_info = (struct nexus_firmware_info){0};
    firmware_info.firmware_type = firmware_type;
    firmware_info.acpi_present =
        parse_rsdp(rsdp_address, &firmware_info.acpi_revision);

    if (!parse_smbios3(smbios_entry_64)) {
        if (!parse_smbios2(smbios_entry_32))
            (void)parse_smbios3(smbios_entry_32);
    }
    return true;
}

const struct nexus_firmware_info *nexus_firmware_get_info(void) {
    return &firmware_info;
}

const char *nexus_firmware_type_label(void) {
    switch (firmware_info.firmware_type) {
        case 0U: return "LEGACY BIOS";
        case 1U: return "UEFI 32-BIT";
        case 2U: return "UEFI 64-BIT";
        case 3U: return "SBI FIRMWARE";
        default: return "FIRMWARE UNKNOWN";
    }
}

bool nexus_firmware_is_uefi(void) {
    return firmware_info.firmware_type == 1U ||
           firmware_info.firmware_type == 2U;
}

bool nexus_firmware_is_legacy_bios(void) {
    return firmware_info.firmware_type == 0U;
}
