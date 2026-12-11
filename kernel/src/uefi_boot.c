#include "uefi_boot.h"

#include <stddef.h>
#include <stdint.h>

#define EFI_SUCCESS 0U
#define EFI_ERROR_BIT (1ULL << 63)
#define EFI_BUFFER_TOO_SMALL (EFI_ERROR_BIT | 5U)
#define EFI_NOT_FOUND (EFI_ERROR_BIT | 14U)
#define EFI_VARIABLE_ATTRIBUTES 7U
#define EFI_LOAD_OPTION_ACTIVE 1U
#define EFI_SYSTEM_TABLE_SIGNATURE 0x5453595320494249ULL
#define EFI_RUNTIME_SERVICES_SIGNATURE 0x56524553544E5552ULL
#define NEXUS_UEFI_BOOTORDER_MAX_ENTRIES 256U
#define NEXUS_UEFI_LOAD_OPTION_MAX_BYTES 512U
#define NEXUS_UEFI_BOOT_NUMBER_MAX 1024U

struct efi_guid {
    uint32_t data1;
    uint16_t data2;
    uint16_t data3;
    uint8_t data4[8];
};

struct efi_table_header {
    uint64_t signature;
    uint32_t revision;
    uint32_t header_size;
    uint32_t crc32;
    uint32_t reserved;
};

typedef uint64_t (__attribute__((ms_abi)) *efi_get_variable_fn)(
    uint16_t *name, struct efi_guid *vendor, uint32_t *attributes,
    size_t *data_size, void *data);
typedef uint64_t (__attribute__((ms_abi)) *efi_set_variable_fn)(
    uint16_t *name, struct efi_guid *vendor, uint32_t attributes,
    size_t data_size, const void *data);

struct efi_runtime_services {
    struct efi_table_header header;
    void *reserved_before_get_variable[6];
    efi_get_variable_fn get_variable;
    void *get_next_variable_name;
    efi_set_variable_fn set_variable;
};

struct efi_system_table {
    struct efi_table_header header;
    uint16_t *firmware_vendor;
    uint32_t firmware_revision;
    uint32_t alignment_padding;
    void *console_in_handle;
    void *con_in;
    void *console_out_handle;
    void *con_out;
    void *standard_error_handle;
    void *std_err;
    struct efi_runtime_services *runtime_services;
    void *boot_services;
    uint64_t number_of_table_entries;
    void *configuration_table;
};

_Static_assert(offsetof(struct efi_system_table, runtime_services) == 88U,
               "UEFI x64 system table RuntimeServices offset");
_Static_assert(offsetof(struct efi_runtime_services, get_variable) == 72U,
               "UEFI x64 GetVariable offset");
_Static_assert(offsetof(struct efi_runtime_services, set_variable) == 88U,
               "UEFI x64 SetVariable offset");

static const uint8_t efi_global_variable_guid[16] = {
    0x61U, 0xDFU, 0xE4U, 0x8BU, 0xCAU, 0x93U, 0xD2U, 0x11U,
    0xAAU, 0x0DU, 0x00U, 0xE0U, 0x98U, 0x03U, 0x2BU, 0x8CU
};
static const struct efi_guid efi_global_variable_guid_struct = {
    0x8BE4DF61U, 0x93CAU, 0x11D2U,
    {0xAAU, 0x0DU, 0x00U, 0xE0U, 0x98U, 0x03U, 0x2BU, 0x8CU}
};

static void put16(uint8_t *p, uint16_t value) {
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
}

static void put32(uint8_t *p, uint32_t value) {
    for (unsigned i = 0U; i < 4U; ++i)
        p[i] = (uint8_t)(value >> (i * 8U));
}

static void put64(uint8_t *p, uint64_t value) {
    for (unsigned i = 0U; i < 8U; ++i)
        p[i] = (uint8_t)(value >> (i * 8U));
}

static uint16_t get16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t get32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t get64(const uint8_t *p) {
    return (uint64_t)get32(p) | ((uint64_t)get32(p + 4U) << 32);
}

static void utf16_copy_ascii(uint8_t *out, const char *text) {
    size_t i = 0U;
    while (text[i] != '\0') {
        put16(out + i * 2U, (uint8_t)text[i]);
        ++i;
    }
    put16(out + i * 2U, 0U);
}

static void make_boot_name(uint16_t number, uint16_t name[9]) {
    static const char hex[] = "0123456789ABCDEF";
    static const uint16_t prefix[4] = {'B', 'o', 'o', 't'};
    for (size_t i = 0U; i < 4U; ++i) name[i] = prefix[i];
    name[4] = (uint16_t)hex[(number >> 12) & 0xFU];
    name[5] = (uint16_t)hex[(number >> 8) & 0xFU];
    name[6] = (uint16_t)hex[(number >> 4) & 0xFU];
    name[7] = (uint16_t)hex[number & 0xFU];
    name[8] = 0U;
}

static bool valid_partition(const struct nexus_uefi_boot_partition *partition) {
    if (partition == NULL || partition->partition_number == 0U ||
        partition->block_count == 0U || partition->unique_guid == NULL ||
        partition->first_lba > UINT64_MAX - partition->block_count)
        return false;
    uint8_t any = 0U;
    for (size_t i = 0U; i < 16U; ++i) any |= partition->unique_guid[i];
    return any != 0U;
}

bool nexus_uefi_boot_build_load_option(
    const struct nexus_uefi_boot_partition *partition,
    uint8_t *output, size_t capacity, size_t *output_size) {
    static const char description[] = "Nexus OS";
    static const uint16_t fallback_path[] = {
        '\\', 'E', 'F', 'I', '\\', 'B', 'O', 'O', 'T', '\\',
        'B', 'O', 'O', 'T', 'X', '6', '4', '.', 'E', 'F', 'I', 0U
    };
    const size_t description_bytes = sizeof(description);
    const size_t hard_drive_node_bytes = 42U;
    const size_t file_path_node_bytes = 4U + sizeof(fallback_path);
    const size_t end_node_bytes = 4U;
    const size_t path_list_bytes = hard_drive_node_bytes +
                                   file_path_node_bytes + end_node_bytes;
    const size_t total_bytes = 6U + description_bytes * 2U + path_list_bytes;

    if (!valid_partition(partition) || output == NULL ||
        output_size == NULL || capacity < total_bytes ||
        path_list_bytes > UINT16_MAX) return false;

    put32(output, EFI_LOAD_OPTION_ACTIVE);
    put16(output + 4U, (uint16_t)path_list_bytes);
    utf16_copy_ascii(output + 6U, description);
    size_t offset = 6U + description_bytes * 2U;

    /* Short-form GPT Hard Drive Media Device Path. Firmware matches this
     * node against the unique GUID and geometry of the installed ESP. */
    output[offset] = 4U;                 /* MEDIA_DEVICE_PATH */
    output[offset + 1U] = 1U;            /* MEDIA_HARDDRIVE_DP */
    put16(output + offset + 2U, 42U);
    put32(output + offset + 4U, partition->partition_number);
    put64(output + offset + 8U, partition->first_lba);
    put64(output + offset + 16U, partition->block_count);
    for (size_t i = 0U; i < 16U; ++i)
        output[offset + 24U + i] = partition->unique_guid[i];
    output[offset + 40U] = 2U;            /* GPT */
    output[offset + 41U] = 2U;            /* GUID signature */
    offset += hard_drive_node_bytes;

    output[offset] = 4U;                  /* MEDIA_DEVICE_PATH */
    output[offset + 1U] = 4U;             /* MEDIA_FILEPATH_DP */
    put16(output + offset + 2U, (uint16_t)file_path_node_bytes);
    for (size_t i = 0U; i < sizeof(fallback_path) / sizeof(fallback_path[0]); ++i)
        put16(output + offset + 4U + i * 2U, fallback_path[i]);
    offset += file_path_node_bytes;

    output[offset] = 0x7FU;               /* END_DEVICE_PATH_TYPE */
    output[offset + 1U] = 0xFFU;          /* END_ENTIRE_DEVICE_PATH_SUBTYPE */
    put16(output + offset + 2U, 4U);
    offset += end_node_bytes;

    *output_size = offset;
    return offset == total_bytes;
}

static bool load_option_matches_partition(
    const uint8_t *option, size_t option_size,
    const struct nexus_uefi_boot_partition *partition) {
    if (option == NULL || partition == NULL || option_size < 6U)
        return false;
    const uint16_t path_size = get16(option + 4U);
    size_t description_end = 6U;
    while (description_end + 1U < option_size &&
           get16(option + description_end) != 0U)
        description_end += 2U;
    if (description_end + 2U > option_size ||
        (size_t)path_size > option_size - (description_end + 2U))
        return false;
    const uint8_t *path = option + description_end + 2U;
    if (path_size < 42U || path[0] != 4U || path[1] != 1U ||
        get16(path + 2U) != 42U ||
        get32(path + 4U) != partition->partition_number ||
        get64(path + 8U) != partition->first_lba ||
        get64(path + 16U) != partition->block_count ||
        path[40] != 2U || path[41] != 2U)
        return false;
    for (size_t i = 0U; i < 16U; ++i)
        if (path[24U + i] != partition->unique_guid[i]) return false;
    return true;
}

static uint64_t read_variable(
    const struct nexus_uefi_variable_services *services,
    const uint16_t *name, uint32_t *attributes,
    size_t *size, void *data) {
    return services->get_variable(services->context, name,
        efi_global_variable_guid, attributes, size, data);
}

static uint64_t write_variable(
    const struct nexus_uefi_variable_services *services,
    const uint16_t *name, uint32_t attributes,
    size_t size, const void *data) {
    return services->set_variable(services->context, name,
        efi_global_variable_guid, attributes, size, data);
}

static bool read_boot_option(
    const struct nexus_uefi_variable_services *services,
    uint16_t number, uint8_t *buffer, size_t capacity, size_t *size_out) {
    uint16_t name[9];
    uint32_t attributes = 0U;
    size_t size = capacity;
    make_boot_name(number, name);
    const uint64_t status = read_variable(services, name, &attributes,
                                          &size, buffer);
    if (status != EFI_SUCCESS || size > capacity) return false;
    *size_out = size;
    return true;
}

enum nexus_uefi_boot_result nexus_uefi_boot_register_with_services(
    const struct nexus_uefi_variable_services *services,
    const struct nexus_uefi_boot_partition *partition) {
    static const uint16_t boot_order_name[] = {
        'B','o','o','t','O','r','d','e','r',0U
    };
    uint16_t old_order[NEXUS_UEFI_BOOTORDER_MAX_ENTRIES] = {0};
    uint16_t new_order[NEXUS_UEFI_BOOTORDER_MAX_ENTRIES] = {0};
    uint8_t option[NEXUS_UEFI_LOAD_OPTION_MAX_BYTES];
    uint8_t old_option[NEXUS_UEFI_LOAD_OPTION_MAX_BYTES];
    uint8_t boot_order_bytes[NEXUS_UEFI_BOOTORDER_MAX_ENTRIES * 2U];
    uint32_t order_attributes = EFI_VARIABLE_ATTRIBUTES;
    size_t order_size = 0U;
    size_t old_count = 0U;
    bool had_order = false;
    bool reused_existing = false;
    uint16_t boot_number = 0U;
    size_t option_size = 0U;

    if (services == NULL || services->get_variable == NULL ||
        services->set_variable == NULL || !valid_partition(partition))
        return NEXUS_UEFI_BOOT_INVALID;

    const uint64_t order_query = read_variable(services, boot_order_name,
        &order_attributes, &order_size, NULL);
    if (order_query == EFI_BUFFER_TOO_SMALL) {
        if ((order_size & 1U) != 0U ||
            order_size > sizeof(boot_order_bytes) ||
            order_size / 2U > NEXUS_UEFI_BOOTORDER_MAX_ENTRIES)
            return NEXUS_UEFI_BOOT_VARIABLE_READ_FAILED;
        const uint64_t order_read = read_variable(services, boot_order_name,
            &order_attributes, &order_size, boot_order_bytes);
        if (order_read != EFI_SUCCESS || (order_size & 1U) != 0U)
            return NEXUS_UEFI_BOOT_VARIABLE_READ_FAILED;
        old_count = order_size / 2U;
        for (size_t i = 0U; i < old_count; ++i)
            old_order[i] = get16(boot_order_bytes + i * 2U);
        had_order = true;
    } else if (order_query == EFI_NOT_FOUND) {
        order_size = 0U;
        order_attributes = EFI_VARIABLE_ATTRIBUTES;
    } else if (order_query == EFI_SUCCESS && order_size == 0U) {
        had_order = true;
    } else {
        return NEXUS_UEFI_BOOT_VARIABLE_READ_FAILED;
    }

    /* Reuse a Boot#### entry already pointing at this exact ESP. */
    for (size_t i = 0U; i < old_count; ++i) {
        size_t existing_size = 0U;
        if (read_boot_option(services, old_order[i], old_option,
                             sizeof(old_option), &existing_size) &&
            load_option_matches_partition(old_option, existing_size,
                                          partition)) {
            boot_number = old_order[i];
            reused_existing = true;
            break;
        }
    }

    if (!reused_existing) {
        bool found_free = false;
        for (uint16_t candidate = 0U;
             candidate < NEXUS_UEFI_BOOT_NUMBER_MAX; ++candidate) {
            uint16_t name[9];
            uint32_t attributes = 0U;
            size_t probe_size = 0U;
            make_boot_name(candidate, name);
            const uint64_t status = read_variable(services, name,
                &attributes, &probe_size, NULL);
            if (status == EFI_NOT_FOUND) {
                boot_number = candidate;
                found_free = true;
                break;
            }
            if (status != EFI_BUFFER_TOO_SMALL && status != EFI_SUCCESS)
                return NEXUS_UEFI_BOOT_VARIABLE_READ_FAILED;
        }
        if (!found_free) return NEXUS_UEFI_BOOT_NO_FREE_NUMBER;
    }

    if (!nexus_uefi_boot_build_load_option(partition, option,
            sizeof(option), &option_size))
        return NEXUS_UEFI_BOOT_INVALID;

    uint16_t boot_name[9];
    make_boot_name(boot_number, boot_name);
    if (write_variable(services, boot_name, EFI_VARIABLE_ATTRIBUTES,
            option_size, option) != EFI_SUCCESS)
        return NEXUS_UEFI_BOOT_VARIABLE_WRITE_FAILED;

    size_t new_count = 0U;
    new_order[new_count++] = boot_number;
    for (size_t i = 0U; i < old_count; ++i) {
        if (old_order[i] == boot_number) continue;
        if (new_count >= NEXUS_UEFI_BOOTORDER_MAX_ENTRIES) {
            if (!reused_existing)
                (void)write_variable(services, boot_name, 0U, 0U, NULL);
            return NEXUS_UEFI_BOOT_VARIABLE_WRITE_FAILED;
        }
        new_order[new_count++] = old_order[i];
    }
    for (size_t i = 0U; i < new_count; ++i)
        put16(boot_order_bytes + i * 2U, new_order[i]);

    if (write_variable(services, boot_order_name,
            had_order ? order_attributes : EFI_VARIABLE_ATTRIBUTES,
            new_count * 2U, boot_order_bytes) != EFI_SUCCESS) {
        if (!reused_existing)
            (void)write_variable(services, boot_name, 0U, 0U, NULL);
        return NEXUS_UEFI_BOOT_VARIABLE_WRITE_FAILED;
    }
    return NEXUS_UEFI_BOOT_REGISTERED;
}

static uintptr_t to_hhdm_address(uintptr_t address, uint64_t hhdm_offset) {
    if (address >= (uintptr_t)0xFFFF800000000000ULL)
        return address;
    if (hhdm_offset == 0U || address > UINTPTR_MAX - (uintptr_t)hhdm_offset)
        return 0U;
    return address + (uintptr_t)hhdm_offset;
}

struct efi_runtime_context {
    efi_get_variable_fn get_variable;
    efi_set_variable_fn set_variable;
};

static uint64_t runtime_get_variable(
    void *context, const uint16_t *name, const uint8_t vendor_guid[16],
    uint32_t *attributes, size_t *data_size, void *data) {
    (void)vendor_guid;
    const struct efi_runtime_context *runtime =
        (const struct efi_runtime_context *)context;
    return runtime->get_variable((uint16_t *)(uintptr_t)name,
        (struct efi_guid *)(uintptr_t)&efi_global_variable_guid_struct,
        attributes, data_size, data);
}

static uint64_t runtime_set_variable(
    void *context, const uint16_t *name, const uint8_t vendor_guid[16],
    uint32_t attributes, size_t data_size, const void *data) {
    (void)vendor_guid;
    const struct efi_runtime_context *runtime =
        (const struct efi_runtime_context *)context;
    return runtime->set_variable((uint16_t *)(uintptr_t)name,
        (struct efi_guid *)(uintptr_t)&efi_global_variable_guid_struct,
        attributes, data_size, data);
}

/* Resolve EFI runtime entry points only when an installation has completed.
 * Do not keep mutable EFI service pointers in persistent kernel BSS, and
 * never rewrite the firmware-owned Runtime Services table. */
enum nexus_uefi_boot_result nexus_uefi_boot_register(
    const void *efi_system_table, uint64_t hhdm_offset,
    const struct nexus_uefi_boot_partition *partition) {
    if (efi_system_table == NULL || partition == NULL)
        return NEXUS_UEFI_BOOT_UNAVAILABLE;

    const uintptr_t system_address = to_hhdm_address(
        (uintptr_t)efi_system_table, hhdm_offset);
    if (system_address == 0U) return NEXUS_UEFI_BOOT_UNAVAILABLE;
    const struct efi_system_table *system =
        (const struct efi_system_table *)system_address;
    if (system->header.signature != EFI_SYSTEM_TABLE_SIGNATURE ||
        system->header.header_size < sizeof(struct efi_system_table))
        return NEXUS_UEFI_BOOT_UNAVAILABLE;

    const uintptr_t runtime_address = to_hhdm_address(
        (uintptr_t)system->runtime_services, hhdm_offset);
    if (runtime_address == 0U) return NEXUS_UEFI_BOOT_UNAVAILABLE;
    const struct efi_runtime_services *runtime =
        (const struct efi_runtime_services *)runtime_address;
    if (runtime->header.signature != EFI_RUNTIME_SERVICES_SIGNATURE ||
        runtime->header.header_size < sizeof(struct efi_runtime_services))
        return NEXUS_UEFI_BOOT_UNAVAILABLE;

    const uintptr_t get_address = to_hhdm_address(
        (uintptr_t)runtime->get_variable, hhdm_offset);
    const uintptr_t set_address = to_hhdm_address(
        (uintptr_t)runtime->set_variable, hhdm_offset);
    if (get_address == 0U || set_address == 0U)
        return NEXUS_UEFI_BOOT_UNAVAILABLE;

    const struct efi_runtime_context runtime_context = {
        .get_variable = (efi_get_variable_fn)get_address,
        .set_variable = (efi_set_variable_fn)set_address
    };
    const struct nexus_uefi_variable_services services = {
        .context = (void *)&runtime_context,
        .get_variable = runtime_get_variable,
        .set_variable = runtime_set_variable
    };
    return nexus_uefi_boot_register_with_services(&services, partition);
}
