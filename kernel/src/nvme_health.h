#ifndef NEXUS_NVME_HEALTH_H
#define NEXUS_NVME_HEALTH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NEXUS_NVME_HEALTH_LOG_BYTES 512U

/* Decoded from NVMe SMART / Health Information Log page (LID 02h).
 * 128-bit counters retain both halves; no low-half truncation is hidden.
 */
struct nexus_nvme_health_info {
    bool valid;
    uint8_t critical_warning;
    bool temperature_valid;
    uint16_t temperature_kelvin;
    int32_t temperature_celsius;
    bool spare_valid;
    uint8_t available_spare_percent;
    uint8_t available_spare_threshold_percent;
    uint8_t percentage_used;
    uint64_t data_units_read_low;
    uint64_t data_units_read_high;
    uint64_t data_units_written_low;
    uint64_t data_units_written_high;
    uint64_t host_read_commands_low;
    uint64_t host_read_commands_high;
    uint64_t host_write_commands_low;
    uint64_t host_write_commands_high;
    uint64_t controller_busy_minutes_low;
    uint64_t controller_busy_minutes_high;
    uint64_t power_cycles_low;
    uint64_t power_cycles_high;
    uint64_t power_on_hours_low;
    uint64_t power_on_hours_high;
    uint64_t unsafe_shutdowns_low;
    uint64_t unsafe_shutdowns_high;
    uint64_t media_errors_low;
    uint64_t media_errors_high;
    uint64_t error_log_entries_low;
    uint64_t error_log_entries_high;
};

/* Pure parser for the 512-byte NVMe SMART/Health log payload. */
bool nexus_nvme_health_parse(
    const volatile uint8_t *log_page, size_t length,
    struct nexus_nvme_health_info *info);

#endif
