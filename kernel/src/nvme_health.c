#include "nvme_health.h"

static uint16_t load_le16(const volatile uint8_t *bytes) {
    return (uint16_t)((uint16_t)bytes[0] |
                      ((uint16_t)bytes[1] << 8));
}

static uint64_t load_le64(const volatile uint8_t *bytes) {
    uint64_t value = 0U;
    for (size_t i = 0U; i < 8U; ++i)
        value |= (uint64_t)bytes[i] << (i * 8U);
    return value;
}

static void load_le128(const volatile uint8_t *bytes,
                       uint64_t *low, uint64_t *high) {
    *low = load_le64(bytes);
    *high = load_le64(bytes + 8U);
}

bool nexus_nvme_health_parse(
    const volatile uint8_t *log_page, size_t length,
    struct nexus_nvme_health_info *info) {
    if (info == NULL) return false;
    *info = (struct nexus_nvme_health_info){0};
    if (log_page == NULL || length < NEXUS_NVME_HEALTH_LOG_BYTES)
        return false;

    info->critical_warning = log_page[0];
    info->temperature_kelvin = load_le16(log_page + 1U);
    info->temperature_valid =
        info->temperature_kelvin != 0U &&
        info->temperature_kelvin != UINT16_MAX;
    if (info->temperature_valid)
        info->temperature_celsius =
            (int32_t)info->temperature_kelvin - 273;

    info->available_spare_percent = log_page[3U];
    info->available_spare_threshold_percent = log_page[4U];
    info->spare_valid =
        info->available_spare_percent <= 100U &&
        info->available_spare_threshold_percent <= 100U;
    info->percentage_used = log_page[5U];

    load_le128(log_page + 32U,
        &info->data_units_read_low, &info->data_units_read_high);
    load_le128(log_page + 48U,
        &info->data_units_written_low, &info->data_units_written_high);
    load_le128(log_page + 64U,
        &info->host_read_commands_low, &info->host_read_commands_high);
    load_le128(log_page + 80U,
        &info->host_write_commands_low, &info->host_write_commands_high);
    load_le128(log_page + 96U,
        &info->controller_busy_minutes_low,
        &info->controller_busy_minutes_high);
    load_le128(log_page + 112U,
        &info->power_cycles_low, &info->power_cycles_high);
    load_le128(log_page + 128U,
        &info->power_on_hours_low, &info->power_on_hours_high);
    load_le128(log_page + 144U,
        &info->unsafe_shutdowns_low, &info->unsafe_shutdowns_high);
    load_le128(log_page + 160U,
        &info->media_errors_low, &info->media_errors_high);
    load_le128(log_page + 176U,
        &info->error_log_entries_low, &info->error_log_entries_high);

    info->valid = true;
    return true;
}
