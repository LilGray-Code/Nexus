#include "uefi_boot.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#define EFI_SUCCESS 0U
#define EFI_ERROR_BIT (1ULL << 63)
#define EFI_BUFFER_TOO_SMALL (EFI_ERROR_BIT | 5U)
#define EFI_NOT_FOUND (EFI_ERROR_BIT | 14U)
#define EFI_VARIABLE_ATTRIBUTES 7U
#define MOCK_VARIABLES 16U
#define MOCK_DATA 512U

struct mock_variable {
    uint16_t name[16];
    uint8_t data[MOCK_DATA];
    size_t size;
    uint32_t attributes;
    bool used;
};

struct mock_firmware {
    struct mock_variable variables[MOCK_VARIABLES];
    bool fail_boot_order_write;
};

static bool name_equal(const uint16_t *a, const uint16_t *b) {
    for (size_t i = 0U; i < 16U; ++i) {
        if (a[i] != b[i]) return false;
        if (a[i] == 0U) return true;
    }
    return true;
}

static bool utf16_equal_ascii(const uint16_t *name, const char *ascii) {
    size_t i = 0U;
    while (ascii[i] != '\0') {
        if (name[i] != (uint8_t)ascii[i]) return false;
        ++i;
    }
    return name[i] == 0U;
}

static struct mock_variable *find_variable(
    struct mock_firmware *firmware, const uint16_t *name) {
    for (size_t i = 0U; i < MOCK_VARIABLES; ++i) {
        if (firmware->variables[i].used &&
            name_equal(firmware->variables[i].name, name))
            return &firmware->variables[i];
    }
    return NULL;
}

static uint64_t mock_get(void *context, const uint16_t *name,
                         const uint8_t vendor_guid[16],
                         uint32_t *attributes, size_t *data_size,
                         void *data) {
    struct mock_firmware *firmware = context;
    (void)vendor_guid;
    struct mock_variable *variable = find_variable(firmware, name);
    if (variable == NULL) return EFI_NOT_FOUND;
    if (attributes != NULL) *attributes = variable->attributes;
    if (data_size == NULL) return EFI_NOT_FOUND;
    if (data == NULL || *data_size < variable->size) {
        *data_size = variable->size;
        return EFI_BUFFER_TOO_SMALL;
    }
    memcpy(data, variable->data, variable->size);
    *data_size = variable->size;
    return EFI_SUCCESS;
}

static uint64_t mock_set(void *context, const uint16_t *name,
                         const uint8_t vendor_guid[16],
                         uint32_t attributes, size_t data_size,
                         const void *data) {
    struct mock_firmware *firmware = context;
    (void)vendor_guid;
    if (utf16_equal_ascii(name, "BootOrder") &&
        firmware->fail_boot_order_write)
        return EFI_ERROR_BIT | 7U;
    struct mock_variable *variable = find_variable(firmware, name);
    if (data_size == 0U && data == NULL) {
        if (variable != NULL) variable->used = false;
        return EFI_SUCCESS;
    }
    if (data == NULL || data_size > MOCK_DATA) return EFI_ERROR_BIT | 2U;
    if (variable == NULL) {
        for (size_t i = 0U; i < MOCK_VARIABLES; ++i) {
            if (!firmware->variables[i].used) {
                variable = &firmware->variables[i];
                memset(variable, 0, sizeof(*variable));
                variable->used = true;
                for (size_t j = 0U; j < 16U && name[j] != 0U; ++j)
                    variable->name[j] = name[j];
                break;
            }
        }
    }
    if (variable == NULL) return EFI_ERROR_BIT | 9U;
    memcpy(variable->data, data, data_size);
    variable->size = data_size;
    variable->attributes = attributes;
    return EFI_SUCCESS;
}

static uint16_t read_le16(const uint8_t *bytes) {
    return (uint16_t)((uint16_t)bytes[0] |
                      ((uint16_t)bytes[1] << 8));
}

static uint32_t read_le32(const uint8_t *bytes) {
    return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) |
           ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

static uint64_t read_le64(const uint8_t *bytes) {
    return (uint64_t)read_le32(bytes) |
           ((uint64_t)read_le32(bytes + 4U) << 32);
}

static void make_boot_name(uint16_t number, uint16_t out[9]) {
    static const char hex[] = "0123456789ABCDEF";
    static const uint16_t prefix[4] = {'B', 'o', 'o', 't'};
    for (size_t i = 0U; i < 4U; ++i) out[i] = prefix[i];
    out[4] = (uint16_t)hex[(number >> 12) & 15U];
    out[5] = (uint16_t)hex[(number >> 8) & 15U];
    out[6] = (uint16_t)hex[(number >> 4) & 15U];
    out[7] = (uint16_t)hex[number & 15U];
    out[8] = 0U;
}

int main(void) {
    assert(EFI_BUFFER_TOO_SMALL == 0x8000000000000005ULL);
    assert(EFI_NOT_FOUND == 0x800000000000000EULL);
    static const uint16_t boot_order_name[10] =
        {'B','o','o','t','O','r','d','e','r',0U};
    struct mock_firmware firmware = {0};
    const struct nexus_uefi_variable_services services = {
        .context = &firmware,
        .get_variable = mock_get,
        .set_variable = mock_set
    };
    const uint8_t guid[16] = {
        0xA1U,0xB2U,0xC3U,0xD4U,0x11U,0x22U,0x33U,0x44U,
        0x55U,0x66U,0x77U,0x88U,0x99U,0xAAU,0xBBU,0xCCU
    };
    const struct nexus_uefi_boot_partition partition = {
        .partition_number = 1U,
        .first_lba = 2048U,
        .block_count = 1048576U,
        .unique_guid = guid
    };
    uint8_t load_option[MOCK_DATA];
    size_t load_option_size = 0U;
    assert(nexus_uefi_boot_build_load_option(&partition, load_option,
        sizeof(load_option), &load_option_size));
    assert(read_le32(load_option) == 1U);
    const uint16_t path_length = read_le16(load_option + 4U);
    assert(path_length == load_option_size - 6U - 18U);
    const size_t path_offset = 6U + 18U;
    assert(load_option[path_offset] == 4U);
    assert(load_option[path_offset + 1U] == 1U);
    assert(read_le16(load_option + path_offset + 2U) == 42U);
    assert(read_le32(load_option + path_offset + 4U) == 1U);
    assert(read_le64(load_option + path_offset + 8U) == 2048U);
    assert(read_le64(load_option + path_offset + 16U) == 1048576U);
    assert(memcmp(load_option + path_offset + 24U, guid, 16U) == 0);
    assert(load_option[path_offset + 40U] == 2U);
    assert(load_option[path_offset + 41U] == 2U);
    const size_t file_path_offset = path_offset + 42U;
    assert(load_option[file_path_offset] == 4U);
    assert(load_option[file_path_offset + 1U] == 4U);
    assert(read_le16(load_option + file_path_offset + 2U) == 48U);
    static const char expected_path[] = "\\EFI\\BOOT\\BOOTX64.EFI";
    for (size_t i = 0U; i < sizeof(expected_path); ++i)
        assert(read_le16(load_option + file_path_offset + 4U + i * 2U) ==
               (uint8_t)expected_path[i]);
    const size_t end_offset = file_path_offset + 48U;
    assert(load_option[end_offset] == 0x7FU);
    assert(load_option[end_offset + 1U] == 0xFFU);
    assert(read_le16(load_option + end_offset + 2U) == 4U);

    const uint16_t old_entry_name[9] =
        {'B','o','o','t','0','0','0','7',0U};
    const uint8_t old_entry_data[4] = {0U,0U,0U,0U};
    assert(mock_set(&firmware, old_entry_name, NULL,
        EFI_VARIABLE_ATTRIBUTES, sizeof(old_entry_data), old_entry_data) ==
        EFI_SUCCESS);
    const uint16_t old_order[1] = {7U};
    assert(mock_set(&firmware, boot_order_name, NULL,
        EFI_VARIABLE_ATTRIBUTES, sizeof(old_order), old_order) == EFI_SUCCESS);

    assert(nexus_uefi_boot_register_with_services(&services, &partition) ==
           NEXUS_UEFI_BOOT_REGISTERED);
    struct mock_variable *order = find_variable(&firmware, boot_order_name);
    assert(order != NULL && order->size == 4U);
    assert(read_le16(order->data) == 0U);
    assert(read_le16(order->data + 2U) == 7U);

    uint16_t new_name[9];
    make_boot_name(0U, new_name);
    struct mock_variable *new_entry = find_variable(&firmware, new_name);
    assert(new_entry != NULL);
    assert(new_entry->size == load_option_size);
    assert(memcmp(new_entry->data, load_option, load_option_size) == 0);

    /* Registering the same ESP a second time updates the same Boot#### entry
     * and does not add a duplicate number to BootOrder. */
    assert(nexus_uefi_boot_register_with_services(&services, &partition) ==
           NEXUS_UEFI_BOOT_REGISTERED);
    order = find_variable(&firmware, boot_order_name);
    assert(order != NULL && order->size == 4U);
    assert(read_le16(order->data) == 0U);
    assert(read_le16(order->data + 2U) == 7U);

    struct mock_firmware failing = {0};
    failing.fail_boot_order_write = true;
    const struct nexus_uefi_variable_services failing_services = {
        .context = &failing,
        .get_variable = mock_get,
        .set_variable = mock_set
    };
    assert(nexus_uefi_boot_register_with_services(
        &failing_services, &partition) ==
        NEXUS_UEFI_BOOT_VARIABLE_WRITE_FAILED);
    make_boot_name(0U, new_name);
    assert(find_variable(&failing, new_name) == NULL);

    puts("NEXUS UEFI BOOT OPTION TESTS PASSED");
    return 0;
}
