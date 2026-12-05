#include "nvme_health.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static void store_le16(uint8_t *bytes, uint16_t value) {
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8);
}

static void store_le64(uint8_t *bytes, uint64_t value) {
    for (size_t i = 0U; i < 8U; ++i)
        bytes[i] = (uint8_t)(value >> (i * 8U));
}

static void store_le128(uint8_t *bytes, uint64_t low, uint64_t high) {
    store_le64(bytes, low);
    store_le64(bytes + 8U, high);
}

int main(void) {
    uint8_t log_page[NEXUS_NVME_HEALTH_LOG_BYTES] = {0};
    struct nexus_nvme_health_info info;

    assert(!nexus_nvme_health_parse(NULL, sizeof(log_page), &info));
    assert(!nexus_nvme_health_parse(log_page, sizeof(log_page) - 1U, &info));
    assert(!nexus_nvme_health_parse(log_page, sizeof(log_page), NULL));

    log_page[0] = 0x05U;
    store_le16(log_page + 1U, 303U);
    log_page[3U] = 99U;
    log_page[4U] = 10U;
    log_page[5U] = 12U;

    store_le128(log_page + 32U, UINT64_C(0x1122334455667788), 1U);
    store_le128(log_page + 48U, UINT64_C(0x8877665544332211), 2U);
    store_le128(log_page + 64U, 1234U, 0U);
    store_le128(log_page + 80U, 5678U, 0U);
    store_le128(log_page + 96U, 900U, 0U);
    store_le128(log_page + 112U, 7U, 0U);
    store_le128(log_page + 128U, 321U, 0U);
    store_le128(log_page + 144U, 2U, 0U);
    store_le128(log_page + 160U, 1U, 0U);
    store_le128(log_page + 176U, 9U, 0U);

    assert(nexus_nvme_health_parse(log_page, sizeof(log_page), &info));
    assert(info.valid);
    assert(info.critical_warning == 0x05U);
    assert(info.temperature_valid);
    assert(info.temperature_kelvin == 303U);
    assert(info.temperature_celsius == 30);
    assert(info.spare_valid);
    assert(info.available_spare_percent == 99U);
    assert(info.available_spare_threshold_percent == 10U);
    assert(info.percentage_used == 12U);
    assert(info.data_units_read_low == UINT64_C(0x1122334455667788));
    assert(info.data_units_read_high == 1U);
    assert(info.data_units_written_low == UINT64_C(0x8877665544332211));
    assert(info.data_units_written_high == 2U);
    assert(info.host_read_commands_low == 1234U);
    assert(info.host_write_commands_low == 5678U);
    assert(info.controller_busy_minutes_low == 900U);
    assert(info.power_cycles_low == 7U);
    assert(info.power_on_hours_low == 321U);
    assert(info.unsafe_shutdowns_low == 2U);
    assert(info.media_errors_low == 1U);
    assert(info.error_log_entries_low == 9U);

    /* Reserved/unavailable temperature and out-of-range spare remain visible
     * as raw values but are not marked as valid measurements.
     */
    store_le16(log_page + 1U, UINT16_MAX);
    log_page[3U] = 101U;
    log_page[4U] = 255U;
    log_page[5U] = 145U; /* Wear can legitimately exceed 100%. */
    assert(nexus_nvme_health_parse(log_page, sizeof(log_page), &info));
    assert(!info.temperature_valid);
    assert(!info.spare_valid);
    assert(info.available_spare_percent == 101U);
    assert(info.percentage_used == 145U);

    memset(log_page, 0, sizeof(log_page));
    assert(nexus_nvme_health_parse(log_page, sizeof(log_page), &info));
    assert(info.valid);
    assert(!info.temperature_valid);
    assert(info.spare_valid);
    assert(info.percentage_used == 0U);

    puts("NEXUS NVME SMART HEALTH PARSER TESTS PASSED");
    return 0;
}
