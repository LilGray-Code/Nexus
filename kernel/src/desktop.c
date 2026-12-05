#include "desktop.h"

#include "acpi.h"
#include "blockdev.h"
#include "storage.h"
#include "gpt.h"
#include "fat32.h"
#include "vfs.h"
#include "file_list.h"
#include "process.h"
#include "usermode.h"
#include "net.h"
#include "net_https.h"
#include "http.h"
#include "browser_url.h"
#include "browser_search.h"
#include "ca_bundle.h"
#include "html_text.h"
#include "browser_history.h"
#include "download.h"
#include "app_store.h"
#include "boot_pack.h"
#include "nxfs.h"

#include "graphics.h"
#include "frame_clock.h"
#include "disk_inventory.h"
#include "settings.h"
#include "display.h"
#include "ac97.h"
#include "gpu.h"
#include "cpu.h"
#include "pci.h"
#include "wifi.h"
#include "wifi_pci.h"
#include "firmware.h"
#include "virtio_gpu.h"
#include "input.h"
#include "serial.h"
#include "memory.h"
#include "paging.h"
#include "timer.h"
#include "text_buffer.h"
#include "partition_plan.h"
#include "installer_runtime.h"
#include "diagnostics.h"
#include "driver_manager.h"
#include "system_monitor.h"
#include "bluetooth_hci.h"
#include "xhci.h"

#include <stddef.h>
#include <stdint.h>

/*
 * Keep the UI in logical pixel coordinates, but rasterize text at 4/3 scale
 * with fractional coverage. This avoids the hard, one-pixel edges produced by
 * drawing the compact 5x7 font directly at 1x on a high-resolution display.
 * All desktop and dedicated-installer text shares this path.
 */
static uint32_t desktop_text_scale_16_16 = 87381U;
#define graphics_draw_text(x, y, text, scale, red, green, blue) \
    graphics_draw_text_aa((x), (y), (text), \
        (uint32_t)(scale) * desktop_text_scale_16_16, \
        (red), (green), (blue))

enum desktop_view {
    DESKTOP_HOME = 0,
    DESKTOP_FILES,
    DESKTOP_BROWSER,
    DESKTOP_SETTINGS,
    DESKTOP_TERMINAL,
    DESKTOP_INSTALLER,
    DESKTOP_STORE,
    DESKTOP_MONITOR
};

static enum desktop_view active_view = DESKTOP_HOME;
enum desktop_settings_page {
    SETTINGS_PERSONAL = 0,
    SETTINGS_DISPLAY,
    SETTINGS_INPUT,
    SETTINGS_ACCESSIBILITY,
    SETTINGS_SYSTEM,
    SETTINGS_DEVICES,
    SETTINGS_NETWORK,
    SETTINGS_STORAGE,
    SETTINGS_POWER,
    SETTINGS_SECURITY,
    SETTINGS_APPS,
    SETTINGS_ABOUT,
    SETTINGS_BLUETOOTH,
    SETTINGS_PAGE_COUNT
};
#define SETTINGS_VISIBLE_TABS 5U
static void desktop_settings_draw_button(uint64_t x, uint64_t y,
    uint64_t width, uint64_t height, const char *label, bool selected);
static void hardware_append_text(char *output, size_t capacity,
                                 size_t *length, const char *text);
static void format_u64(uint64_t value, char output[21]);
#define DESKTOP_BT_VISIBLE_DEVICES 5U
#define DESKTOP_BT_VISIBLE_CLASSIC_DEVICES 3U
struct desktop_bluetooth_row {
    struct nexus_bt_hci_advertisement advertisement;
    char name[32];
};
static struct desktop_bluetooth_row desktop_bt_devices[
    DESKTOP_BT_VISIBLE_DEVICES];
static uint8_t desktop_bt_device_count;
static struct nexus_bt_hci_classic_device desktop_bt_classic_devices[
    DESKTOP_BT_VISIBLE_CLASSIC_DEVICES];
static uint8_t desktop_bt_classic_device_count;
static const char *desktop_bt_status_message =
    "Bluetooth scan results appear here when a USB HCI adapter is available.";

#define DESKTOP_WIFI_VISIBLE_NETWORKS 4U
static size_t desktop_wifi_selected_network;
static bool desktop_wifi_network_selected;
static char desktop_wifi_passphrase[NEXUS_WIFI_PASSPHRASE_MAX + 1U];
static size_t desktop_wifi_passphrase_length;
static bool desktop_wifi_password_focus;
static const char *desktop_wifi_status_message =
    "Scan for nearby networks, then select one to connect.";

static void desktop_bluetooth_refresh_cache(void) {
    struct nexus_bt_hci_advertisement advertisement;
    while (xhci_bluetooth_read_advertisement(&advertisement)) {
        if (advertisement.data_length > NEXUS_BT_HCI_MAX_ADV_DATA)
            continue;
        int found = -1;
        for (uint8_t i = 0U; i < desktop_bt_device_count; ++i) {
            const struct nexus_bt_hci_advertisement *old =
                &desktop_bt_devices[i].advertisement;
            bool same = old->address_type == advertisement.address_type;
            for (size_t j = 0U; j < 6U && same; ++j)
                same = old->address[j] == advertisement.address[j];
            if (same) { found = (int)i; break; }
        }
        uint8_t index = 0U;
        if (found >= 0) {
            index = (uint8_t)found;
        } else if (desktop_bt_device_count < DESKTOP_BT_VISIBLE_DEVICES) {
            index = desktop_bt_device_count++;
        } else {
            for (uint8_t i = 1U; i < DESKTOP_BT_VISIBLE_DEVICES; ++i)
                desktop_bt_devices[i - 1U] = desktop_bt_devices[i];
            index = DESKTOP_BT_VISIBLE_DEVICES - 1U;
        }
        desktop_bt_devices[index].advertisement = advertisement;
        if (!nexus_bt_hci_advertisement_copy_name(&advertisement,
                desktop_bt_devices[index].name,
                sizeof(desktop_bt_devices[index].name)))
            desktop_bt_devices[index].name[0] = '\0';
    }
}

static void desktop_bluetooth_refresh_classic_cache(void) {
    desktop_bt_classic_device_count = 0U;
    const size_t available = xhci_bluetooth_classic_device_count();
    const size_t visible = available < DESKTOP_BT_VISIBLE_CLASSIC_DEVICES
        ? available : DESKTOP_BT_VISIBLE_CLASSIC_DEVICES;
    for (size_t i = 0U; i < visible; ++i) {
        if (xhci_bluetooth_get_classic_device(
                i, &desktop_bt_classic_devices[i]))
            ++desktop_bt_classic_device_count;
    }
}

static void desktop_bluetooth_format_address(
    const uint8_t address[6], char output[18]) {
    static const char digits[] = "0123456789ABCDEF";
    size_t offset = 0U;
    for (size_t i = 0U; i < 6U; ++i) {
        output[offset++] = digits[address[i] >> 4];
        output[offset++] = digits[address[i] & 0x0FU];
        if (i != 5U) output[offset++] = ':';
    }
    output[offset] = '\0';
}

static void desktop_bluetooth_append_number(
    char *output, size_t capacity, size_t *length, uint64_t value) {
    char number[21];
    format_u64(value, number);
    hardware_append_text(output, capacity, length, number);
}

static void desktop_bluetooth_draw(uint64_t x, uint64_t y) {
    struct nexus_bt_runtime_status status = {0};
    (void)xhci_bluetooth_get_status(&status);
    desktop_bluetooth_refresh_cache();
    struct nexus_bt_pairing_request pairing = {0};
    const bool pairing_pending =
        xhci_bluetooth_get_pairing_request(&pairing);

    graphics_draw_text(x, y, "BLUETOOTH LE", 1U, 142U, 174U, 199U);
    char summary[96] = "ADAPTERS ";
    size_t used = 9U;
    desktop_bluetooth_append_number(summary, sizeof(summary), &used,
                                    status.ready_adapters);
    hardware_append_text(summary, sizeof(summary), &used, " READY / ");
    desktop_bluetooth_append_number(summary, sizeof(summary), &used,
                                    status.scanning_adapters);
    hardware_append_text(summary, sizeof(summary), &used, " SCANNING / ");
    desktop_bluetooth_append_number(summary, sizeof(summary), &used,
                                    status.connected_links);
    hardware_append_text(summary, sizeof(summary), &used, " LINKS / ");
    desktop_bluetooth_append_number(summary, sizeof(summary), &used,
                                    status.encrypted_links);
    hardware_append_text(summary, sizeof(summary), &used, " ENCRYPTED / ");
    desktop_bluetooth_append_number(summary, sizeof(summary), &used,
                                    status.hogp_ready_links);
    hardware_append_text(summary, sizeof(summary), &used, " HID READY");
    graphics_draw_text(x, y + 22U, summary, 1U, 108U, 216U, 229U);
    desktop_settings_draw_button(x + 360U, y - 4U, 128U, 27U,
        status.ready_adapters != 0U ? "SCAN BLE" : "NO ADAPTER",
        status.ready_adapters != 0U);

    if (pairing_pending) {
        graphics_draw_text(x, y + 54U,
            pairing.low_energy
                ? "BLE SECURE PAIRING - COMPARE BOTH SIX-DIGIT CODES"
                : "CLASSIC SSP - COMPARE BOTH SIX-DIGIT CODES",
            1U, 239U, 247U, 255U);
        char code[7];
        uint32_t number = pairing.numeric_value % 1000000U;
        uint32_t divisor = 100000U;
        for (size_t i = 0U; i < 6U; ++i) {
            code[i] = (char)('0' + (number / divisor) % 10U);
            divisor /= 10U;
        }
        code[6] = '\0';
        graphics_draw_text(x + 150U, y + 78U, code, 2U,
                           255U, 255U, 255U);
        graphics_draw_text(x, y + 103U,
            "ACCEPT ONLY IF BOTH DEVICES SHOW THIS NUMBER.",
            1U, 231U, 183U, 127U);
        desktop_settings_draw_button(x + 260U, y + 112U,
            104U, 27U, "MATCH", true);
        desktop_settings_draw_button(x + 380U, y + 112U,
            104U, 27U, "REJECT", true);
        graphics_draw_text(x, y + 148U,
            "NO INPUT IS ENABLED UNTIL YOU CONFIRM THE MATCH.",
            1U, 171U, 191U, 211U);
        graphics_draw_text(x, y + 172U, desktop_bt_status_message,
                           1U, 108U, 216U, 229U);
        return;
    }

    for (uint8_t i = 0U; i < desktop_bt_device_count; ++i) {
        const uint64_t row_y = y + 54U + (uint64_t)i * 31U;
        char address[18];
        desktop_bluetooth_format_address(
            desktop_bt_devices[i].advertisement.address, address);
        graphics_draw_text(x, row_y, address, 1U, 239U, 247U, 255U);
        graphics_draw_text(x + 126U, row_y,
            desktop_bt_devices[i].name[0] != '\0'
                ? desktop_bt_devices[i].name : "Unknown BLE device",
            1U, 171U, 191U, 211U);
        char rssi[32] = "RSSI ";
        size_t offset = 5U;
        const int16_t strength =
            desktop_bt_devices[i].advertisement.rssi;
        if (strength < 0) {
            rssi[offset++] = '-';
            const uint16_t magnitude = (uint16_t)(-strength);
            char digits[21];
            format_u64(magnitude, digits);
            for (size_t j = 0U; digits[j] != '\0' && offset + 1U < sizeof(rssi); ++j)
                rssi[offset++] = digits[j];
        } else {
            char digits[21];
            format_u64((uint16_t)strength, digits);
            for (size_t j = 0U; digits[j] != '\0' && offset + 1U < sizeof(rssi); ++j)
                rssi[offset++] = digits[j];
        }
        rssi[offset] = '\0';
        graphics_draw_text(x + 288U, row_y, rssi,
                           1U, 171U, 191U, 211U);
        desktop_settings_draw_button(x + 360U, row_y - 4U,
            128U, 26U, "CONNECT", true);
    }
    if (desktop_bt_device_count == 0U) {
        graphics_draw_text(x, y + 56U, "NO LE ADVERTISEMENTS RECEIVED",
                           1U, 231U, 183U, 127U);
    }
    graphics_draw_text(x, y + 54U + (uint64_t)desktop_bt_device_count * 31U,
        "BLE: NUMERIC COMPARISON FOR MITM-REQUIRING PEERS; NO SAVED BONDS",
        1U, 231U, 183U, 127U);
    graphics_draw_text(x, y + 78U + (uint64_t)desktop_bt_device_count * 31U,
        "BLE HOGP INPUT; CLASSIC HIDP ONLY ON ENCRYPTED BR/EDR LINKS",
        1U, 171U, 191U, 211U);
    graphics_draw_text(x, y + 102U + (uint64_t)desktop_bt_device_count * 31U,
        desktop_bt_status_message, 1U, 108U, 216U, 229U);

    desktop_bluetooth_refresh_classic_cache();
    const uint64_t classic_y =
        y + 132U + (uint64_t)desktop_bt_device_count * 31U;
    graphics_draw_text(x, classic_y, "BLUETOOTH CLASSIC / BR-EDR",
                       1U, 142U, 174U, 199U);
    desktop_settings_draw_button(x + 360U, classic_y - 4U,
        128U, 27U, "SCAN CLASSIC", status.ready_adapters != 0U);
    char classic_summary[96] = "CLASSIC DEVICES ";
    size_t classic_used = 16U;
    desktop_bluetooth_append_number(classic_summary, sizeof(classic_summary),
        &classic_used, xhci_bluetooth_classic_device_count());
    hardware_append_text(classic_summary, sizeof(classic_summary), &classic_used,
        " / HIDP READY ");
    desktop_bluetooth_append_number(classic_summary, sizeof(classic_summary),
        &classic_used, status.classic_hid_ready_links);
    graphics_draw_text(x, classic_y + 25U, classic_summary,
                       1U, 171U, 191U, 211U);
    for (uint8_t i = 0U; i < desktop_bt_classic_device_count; ++i) {
        const uint64_t row_y = classic_y + 51U + (uint64_t)i * 29U;
        char address[18];
        desktop_bluetooth_format_address(
            desktop_bt_classic_devices[i].address, address);
        graphics_draw_text(x, row_y, address, 1U, 239U, 247U, 255U);
        graphics_draw_text(x + 126U, row_y, "BR/EDR device",
                           1U, 171U, 191U, 211U);
        if (desktop_bt_classic_devices[i].rssi_valid) {
            char rssi[32] = "RSSI ";
            size_t offset = 5U;
            const int16_t strength = desktop_bt_classic_devices[i].rssi;
            if (strength < 0) {
                rssi[offset++] = '-';
                const uint16_t magnitude = (uint16_t)(-strength);
                char digits[21];
                format_u64(magnitude, digits);
                for (size_t j = 0U; digits[j] != '\0' &&
                     offset + 1U < sizeof(rssi); ++j)
                    rssi[offset++] = digits[j];
            } else {
                char digits[21];
                format_u64((uint16_t)strength, digits);
                for (size_t j = 0U; digits[j] != '\0' &&
                     offset + 1U < sizeof(rssi); ++j)
                    rssi[offset++] = digits[j];
            }
            rssi[offset] = '\0';
            graphics_draw_text(x + 288U, row_y, rssi,
                               1U, 171U, 191U, 211U);
        }
        desktop_settings_draw_button(x + 360U, row_y - 4U,
            128U, 26U, "CONNECT", true);
    }
    if (desktop_bt_classic_device_count == 0U) {
        graphics_draw_text(x, classic_y + 52U,
            "NO CLASSIC INQUIRY RESULTS", 1U, 231U, 183U, 127U);
    }
    graphics_draw_text(x, classic_y + 55U +
        (uint64_t)desktop_bt_classic_device_count * 29U,
        "CLASSIC HIDP STARTS ONLY ON AN ENCRYPTED LINK.",
        1U, 231U, 183U, 127U);
    graphics_draw_text(x, classic_y + 78U +
        (uint64_t)desktop_bt_classic_device_count * 29U,
        "CLASSIC: NUMERIC COMPARISON FOR MITM; NO SAVED LINK KEYS.",
        1U, 231U, 183U, 127U);
}

static enum desktop_settings_page settings_page = SETTINGS_PERSONAL;
static size_t settings_tab_first_page;

static void desktop_settings_select_page(enum desktop_settings_page page) {
    if (page >= SETTINGS_PAGE_COUNT) return;
    settings_page = page;
    const size_t selected = (size_t)page;
    if (selected < settings_tab_first_page)
        settings_tab_first_page = selected;
    else if (selected >= settings_tab_first_page + SETTINGS_VISIBLE_TABS)
        settings_tab_first_page = selected - SETTINGS_VISIBLE_TABS + 1U;
}
#define DESKTOP_STORE_VISIBLE_ROWS 8U
static size_t store_selected_index;
static size_t store_first_index;
static bool store_installed[NEXUS_STORE_MAX_APPS];
static const char *store_status = "Choose an app, then add its official website shortcut.";
static uint64_t screen_width;
static uint64_t screen_height;
static int64_t pointer_x;
static int64_t pointer_y;
static int64_t pointer_remainder_x;
static int64_t pointer_remainder_y;
#ifdef NEXUS_POINTER_TRACE
static int64_t desktop_cursor_trace_x;
static int64_t desktop_cursor_trace_y;
static bool desktop_cursor_trace_valid;
#endif
#define DESKTOP_CURSOR_SAVE_MAX 64U
static uint32_t desktop_cursor_saved_pixels[
    DESKTOP_CURSOR_SAVE_MAX * DESKTOP_CURSOR_SAVE_MAX];
static struct nexus_graphics_damage desktop_cursor_saved_rect;
static bool desktop_cursor_save_valid;
static struct nexus_graphics_surface desktop_firmware_surface;
static struct nexus_graphics_surface desktop_render_surface;
static bool desktop_virtio_gpu_active;
static bool desktop_virtio_gpu_3d_active;
static uint64_t desktop_virtio_backing_width;
static uint64_t desktop_virtio_backing_height;
static bool desktop_ready;
static bool desktop_frame_clock_active;
static uint64_t desktop_monitor_last_refresh_tick;
static bool desktop_monitor_has_cpu_sample;
static bool desktop_monitor_cpu_load_valid;
static uint64_t desktop_monitor_previous_total_ticks;
static uint64_t desktop_monitor_previous_busy_ticks;
static uint8_t desktop_monitor_cpu_load_percent;
static bool desktop_redraw_pending;
static bool installer_session_mode;
static uint32_t desktop_display_monitor_selection;

static void desktop_virtio_recover_firmware_framebuffer(void) {
    if (!desktop_virtio_gpu_active || virtio_gpu_active()) return;

    desktop_virtio_gpu_active = false;
    gpu_set_virtio_display_active(false);
    gpu_set_firmware_framebuffer_active(false);
    desktop_virtio_backing_width = 0U;
    desktop_virtio_backing_height = 0U;
    (void)nexus_display_register_topology_backend(NULL, NULL);
    (void)nexus_display_register_mode_backend(NULL, NULL);
    desktop_render_surface = desktop_firmware_surface;
    graphics_set_backbuffer_enabled(true);
    if (!graphics_init(&desktop_firmware_surface)) {
        serial_write("DESKTOP: VirtIO scanout recovery failed; firmware framebuffer is unavailable\r\n");
        return;
    }
    (void)nexus_display_recover_firmware_mode(
        desktop_firmware_surface.width, desktop_firmware_surface.height,
        desktop_firmware_surface.pitch,
        desktop_firmware_surface.bits_per_pixel);
    gpu_set_firmware_framebuffer_active(true);

    const struct nexus_display_info *display = nexus_display_get_info();
    if (display != NULL) {
        (void)nexus_display_set_rotation(
            (enum nexus_display_rotation)display->upright_rotation);
        (void)nexus_display_set_scale_percent(display->scale_percent);
        (void)nexus_display_set_brightness_percent(
            display->brightness_percent);
        (void)nexus_display_set_color_temperature(
            display->color_temperature_kelvin);
    }
    screen_width = graphics_width();
    screen_height = graphics_height();
    if (screen_width != 0U && (uint64_t)pointer_x >= screen_width)
        pointer_x = (int64_t)(screen_width - 1U);
    if (screen_height != 0U && (uint64_t)pointer_y >= screen_height)
        pointer_y = (int64_t)(screen_height - 1U);
    serial_write("DESKTOP: VirtIO display command path lost; restored firmware framebuffer desktop\r\n");
}

static const struct nexus_display_monitor *
desktop_virtio_primary_monitor(void) {
    const struct nexus_display_info *display = nexus_display_get_info();
    if (display == NULL) return NULL;
    for (uint32_t i = 0U; i < display->monitor_count; ++i) {
        const struct nexus_display_monitor *monitor = &display->monitors[i];
        if (monitor->id == display->primary_monitor_id &&
            monitor->connected && monitor->enabled) return monitor;
    }
    return NULL;
}

static uint32_t desktop_virtio_active_monitor_count(void) {
    const struct nexus_display_info *display = nexus_display_get_info();
    if (display == NULL) return 0U;
    uint32_t count = 0U;
    for (uint32_t i = 0U; i < display->monitor_count; ++i)
        if (display->monitors[i].connected && display->monitors[i].enabled)
            ++count;
    return count;
}

static bool desktop_virtio_mode_test(
    void *context, const struct nexus_display_mode *mode) {
    (void)context;
    if (!desktop_virtio_gpu_active || !virtio_gpu_active() || mode == NULL ||
        desktop_virtio_active_monitor_count() != 1U ||
        mode->bits_per_pixel != 32U ||
        mode->width == 0U || mode->height == 0U ||
        mode->width > desktop_virtio_backing_width ||
        mode->height > desktop_virtio_backing_height ||
        mode->width > UINT32_MAX || mode->height > UINT32_MAX)
        return false;

    const struct nexus_display_monitor *monitor =
        desktop_virtio_primary_monitor();
    if (monitor == NULL ||
        monitor->matching_edid_refresh_hz == 0U ||
        mode->refresh_hz != monitor->matching_edid_refresh_hz)
        return false;

    bool advertised = false;
    for (uint32_t i = 0U; i < monitor->timing_count; ++i) {
        const struct nexus_display_timing *timing = &monitor->timings[i];
        if (timing->width == mode->width &&
            timing->height == mode->height &&
            timing->refresh_hz == mode->refresh_hz) {
            advertised = true;
            break;
        }
    }
    return advertised;
}

static bool desktop_virtio_rebuild_mode_surface(uint64_t width,
                                                 uint64_t height) {
    if (width == 0U || height == 0U ||
        width > desktop_virtio_backing_width ||
        height > desktop_virtio_backing_height) return false;
    desktop_render_surface.width = width;
    desktop_render_surface.height = height;
    graphics_set_backbuffer_enabled(false);
    if (!graphics_init(&desktop_render_surface)) return false;

    const struct nexus_display_info *display = nexus_display_get_info();
    if (display != NULL) {
        (void)nexus_display_set_rotation(
            (enum nexus_display_rotation)display->upright_rotation);
        (void)nexus_display_set_scale_percent(display->scale_percent);
        (void)nexus_display_set_brightness_percent(
            display->brightness_percent);
        (void)nexus_display_set_color_temperature(
            display->color_temperature_kelvin);
    }
    screen_width = graphics_width();
    screen_height = graphics_height();
    if (screen_width != 0U && (uint64_t)pointer_x >= screen_width)
        pointer_x = (int64_t)(screen_width - 1U);
    if (screen_height != 0U && (uint64_t)pointer_y >= screen_height)
        pointer_y = (int64_t)(screen_height - 1U);
    return true;
}

static bool desktop_virtio_mode_set(
    void *context, const struct nexus_display_mode *mode) {
    (void)context;
    const struct nexus_display_monitor *monitor =
        desktop_virtio_primary_monitor();
    if (monitor == NULL || mode == NULL) return false;

    if (!virtio_gpu_display_set_mode(monitor->id,
            (uint32_t)mode->width, (uint32_t)mode->height) &&
        !virtio_gpu_display_verify_mode(monitor->id,
            (uint32_t)mode->width, (uint32_t)mode->height))
        return false;

    return desktop_virtio_rebuild_mode_surface(mode->width, mode->height);
}

static bool desktop_virtio_mode_restore(
    void *context, const struct nexus_display_mode *mode) {
    (void)context;
    if (mode == NULL) return false;
    const struct nexus_display_monitor *monitor =
        desktop_virtio_primary_monitor();
    if (monitor == NULL) return false;

    if (!virtio_gpu_display_set_mode(monitor->id,
            (uint32_t)mode->width, (uint32_t)mode->height) &&
        !virtio_gpu_display_verify_mode(monitor->id,
            (uint32_t)mode->width, (uint32_t)mode->height)) {
        /* The device did not confirm that the last known-good rectangle was
         * restored. Disable this backend so the caller can use firmware scanout.
         */
        virtio_gpu_stop();
        desktop_virtio_recover_firmware_framebuffer();
        return false;
    }

    if (!desktop_virtio_rebuild_mode_surface(mode->width, mode->height)) {
        virtio_gpu_stop();
        desktop_virtio_recover_firmware_framebuffer();
        return false;
    }
    return true;
}

static bool desktop_virtio_mode_verify(
    void *context, const struct nexus_display_mode *mode) {
    (void)context;
    const struct nexus_display_monitor *monitor =
        desktop_virtio_primary_monitor();
    return monitor != NULL && mode != NULL &&
        virtio_gpu_display_verify_mode(monitor->id,
            (uint32_t)mode->width, (uint32_t)mode->height);
}

static const struct nexus_display_mode_backend
    desktop_virtio_mode_backend = {
        .test_mode = desktop_virtio_mode_test,
        .set_mode = desktop_virtio_mode_set,
        .restore_mode = desktop_virtio_mode_restore,
        .verify_mode = desktop_virtio_mode_verify
    };

static bool desktop_virtio_set_topology(
    void *context, enum nexus_display_topology topology) {
    (void)context;
    const bool changed = virtio_gpu_display_set_topology(
        topology == NEXUS_DISPLAY_TOPOLOGY_MIRRORED
            ? NEXUS_VIRTIO_GPU_TOPOLOGY_MIRRORED
            : NEXUS_VIRTIO_GPU_TOPOLOGY_EXTENDED);
    desktop_virtio_recover_firmware_framebuffer();
    return changed;
}

static bool desktop_virtio_set_primary(void *context, uint32_t monitor_id) {
    (void)context;
    const bool selected = virtio_gpu_display_set_primary(monitor_id);
    desktop_virtio_recover_firmware_framebuffer();
    return selected;
}

static const struct nexus_display_topology_backend
    desktop_virtio_topology_backend = {
        .set_topology = desktop_virtio_set_topology,
        .set_primary_monitor = desktop_virtio_set_primary
    };

static bool start_menu_open;
static char start_menu_query[32];
static size_t start_menu_query_length;
static size_t start_menu_selection;
static bool window_maximized;
static bool window_positioned;
static uint64_t window_position_x;
static uint64_t window_position_y;
static bool window_dragging;
static uint64_t window_drag_offset_x;
static uint64_t window_drag_offset_y;
enum desktop_snap_state {
    DESKTOP_SNAP_NONE = 0,
    DESKTOP_SNAP_LEFT,
    DESKTOP_SNAP_RIGHT
};
static enum desktop_snap_state window_snap_state;
static bool window_custom_size;
static uint64_t window_custom_width;
static uint64_t window_custom_height;
static bool window_resizing;
static int64_t resize_pointer_origin_x;
static int64_t resize_pointer_origin_y;
static uint64_t resize_width_origin;
static uint64_t resize_height_origin;
static bool mouse_left_was_down;
static bool mouse_right_was_down;
static bool mouse_middle_was_down;
static bool mouse_back_was_down;
static bool mouse_forward_was_down;
static bool files_last_click_valid;
static size_t files_last_click_index;
static int64_t files_last_click_x;
static int64_t files_last_click_y;
static uint64_t files_last_click_ticks;

enum desktop_context_menu_kind {
    DESKTOP_CONTEXT_NONE = 0,
    DESKTOP_CONTEXT_DESKTOP,
    DESKTOP_CONTEXT_FILES,
    DESKTOP_CONTEXT_INSTALLER
};
static enum desktop_context_menu_kind desktop_context_menu_kind;
static int64_t desktop_context_menu_x;
static int64_t desktop_context_menu_y;
static size_t desktop_context_menu_selected;
static size_t desktop_context_menu_file_index;
enum desktop_theme_mode {
    DESKTOP_THEME_DARK = 0,
    DESKTOP_THEME_LIGHT
};
static struct nexus_settings desktop_settings = {
    .theme = NEXUS_SETTINGS_THEME_DARK,
    .accent = 0U,
    .wallpaper = 0U,
    .ui_scale_percent = 100U,
    .cursor_size = 1U,
    .mouse_sensitivity_percent = 100U,
    .scroll_speed = 2U,
    .volume_percent = 75U,
    .left_handed_mouse = false,
    .high_contrast = false
};
static const uint8_t desktop_accent_palette[NEXUS_SETTINGS_ACCENT_COUNT][3] = {
    {45U, 177U, 202U},   /* Cyan */
    {117U, 136U, 244U},  /* Violet */
    {82U, 198U, 155U},   /* Emerald */
    {217U, 164U, 83U},   /* Amber */
    {225U, 103U, 137U},  /* Rose */
    {73U, 145U, 235U},   /* Blue */
    {166U, 201U, 95U},   /* Lime */
    {187U, 111U, 224U}   /* Orchid */
};
static bool desktop_preferences_loaded;
static bool desktop_preferences_saved;
static bool desktop_preferences_persistent;
static bool keyboard_left_shift;
static bool keyboard_right_shift;
static bool keyboard_left_control;
static bool keyboard_left_control_down;
static bool keyboard_right_control;
static bool keyboard_alt;
static bool keyboard_left_alt_down;
static bool keyboard_right_alt_down;
static bool keyboard_windows;
static bool keyboard_windows_used;
static bool keyboard_caps_lock;
static bool keyboard_caps_lock_down;
static void draw_pointer(void);
static void desktop_store_refresh(void);
static const char *installer_transport_label(
    const struct nexus_block_device *device);
static void installer_set_status(const char *message);
static void installer_draw_button(uint64_t x, uint64_t y,
                                  uint64_t width, uint64_t height,
                                  const char *label, bool selected,
                                  bool warning);
static char terminal_scancode_char(uint8_t code);
static void scan_files_once(void);
static void refresh_files_listing(void);
static void files_search_rebuild(void);
static bool files_scanned;
static bool files_scan_ok;
static size_t files_partition_count;
static uint64_t files_first_lba;
static uint64_t files_last_lba;
static bool files_vfs_ready;
#define FILES_EDITOR_MAX_BYTES NEXUS_VFS_RAM_MAX_FILE_SIZE
#define FILES_EDITOR_VIEW_BYTES 256U

#define FILES_LISTING_MAX_ENTRIES 128U
#define FILES_LISTING_VISIBLE 6U

static char files_first_name[NEXUS_VFS_NAME_MAX];
static char files_preview[41];
static struct nexus_file_list_item files_listing[FILES_LISTING_MAX_ENTRIES];
static enum nexus_file_sort_mode files_sort_mode = NEXUS_FILE_SORT_NAME;
static size_t files_listing_count;
static size_t files_filtered_indices[FILES_LISTING_MAX_ENTRIES];
static size_t files_filtered_count;
static char files_search_query[NEXUS_VFS_NAME_MAX];
static size_t files_search_query_length;
static bool files_search_focus;
static size_t files_selected_index;
static size_t files_listing_first_index;
static bool files_listing_truncated;
enum files_editor_state {
    FILES_EDITOR_CLOSED = 0,
    FILES_EDITOR_NAME,
    FILES_EDITOR_DIRECTORY_NAME,
    FILES_EDITOR_RENAME,
    FILES_EDITOR_COPY,
    FILES_EDITOR_MOVE,
    FILES_EDITOR_CONTENT
};
static enum files_editor_state files_editor_state;
static char files_edit_name[NEXUS_VFS_NAME_MAX];
static char files_operation_source[NEXUS_VFS_NAME_MAX];
static char files_edit_content[FILES_EDITOR_MAX_BYTES + 1U];
static size_t files_edit_name_length;
static size_t files_edit_content_length;
static size_t files_edit_cursor;
static size_t files_edit_view_offset;
static bool files_edit_follow_end;
static char files_edit_status[64];
static char files_app_status[64];
static char files_run_output[96];
static bool files_run_output_available;
static bool files_run_output_truncated;
static char terminal_input[64];
static size_t terminal_input_length;
static enum nexus_firmware_mode installer_firmware = NEXUS_FIRMWARE_UEFI;
#define INSTALLER_DRIVE_LIST_ROWS 5U
static size_t installer_selected_device;
static size_t installer_drive_list_first_index;
static bool installer_drive_dropdown_open;
static struct nexus_partition_plan installer_plan;
static bool installer_plan_valid;
static struct nexus_disk_inventory installer_disk_inventory;
static bool installer_disk_inventory_valid;
static char terminal_output[256];

enum installer_ui_state {
    INSTALLER_UI_SELECT = 0,
    INSTALLER_UI_CONFIRM_ID,
    INSTALLER_UI_CONFIRM_ERASE,
    INSTALLER_UI_RUNNING,
    INSTALLER_UI_COMPLETE,
    INSTALLER_UI_FAILED
};
static enum installer_ui_state installer_ui_state = INSTALLER_UI_SELECT;
static char installer_confirmed_id[NEXUS_BLOCKDEV_ID_MAX];
static char installer_input[64];
static size_t installer_input_length;
static char installer_status_text[96] = "Select a supported target disk";
/* Destructive installation remains compile-time locked until end-to-end
 * disposable-disk validation is recorded. */

#define NEXUS_BROWSER_LINE_COUNT 48U
#define NEXUS_BROWSER_VISIBLE_LINES 9U
#define NEXUS_BROWSER_LINE_WIDTH 72U
/* A larger bounded response window makes real HTML pages less likely to be
 * clipped at the old 1.5 KiB limit. Buffers live in BSS, not the small kernel
 * stack. TCP itself remains a single-connection, bounded receive transport.
 */
#define NEXUS_BROWSER_BODY_CAPACITY (4U * 1024U * 1024U)
#define NEXUS_BROWSER_RESPONSE_CAPACITY (NEXUS_BROWSER_BODY_CAPACITY + 16384U)
#define NEXUS_BROWSER_DOWNLOAD_TIMEOUT_TICKS 300000U
static uint8_t browser_response_buffer[NEXUS_BROWSER_RESPONSE_CAPACITY];
static uint8_t browser_body_buffer[NEXUS_BROWSER_BODY_CAPACITY];
static uint8_t browser_download_wire_chunk[4096U];
static uint8_t browser_download_decoded_chunk[4096U];
static bool browser_download_ready;
static size_t browser_download_length;
static char browser_download_name[NEXUS_DOWNLOAD_NAME_MAX];
static char browser_text_buffer[NEXUS_BROWSER_RESPONSE_CAPACITY];
static char browser_address[NEXUS_BROWSER_SEARCH_URL_MAX];
static size_t browser_address_length;
static bool browser_address_edited;
static char browser_status[80] = "HTTPS-first browser with live web search";
static char browser_lines[NEXUS_BROWSER_LINE_COUNT][NEXUS_BROWSER_LINE_WIDTH];
static size_t browser_line_count;
static size_t browser_line_scroll;
static bool browser_content_truncated;
static bool browser_search_page;
static size_t browser_search_selected;
static size_t browser_search_result_count;
static struct nexus_browser_search_result
    browser_search_results[NEXUS_BROWSER_SEARCH_MAX_RESULTS];
static struct nexus_browser_history browser_history;
#define NEXUS_BROWSER_CA_FILE "NEXUS.CRT"
#define NEXUS_BROWSER_CA_MAX_BYTES (512U * 1024U)
static unsigned char browser_ca_bundle[NEXUS_BROWSER_CA_MAX_BYTES + 1U];
static const unsigned char *browser_ca_bundle_data;

static uint64_t clamp_min(uint64_t value, uint64_t minimum) {
    return value < minimum ? minimum : value;
}

struct desktop_window_rect {
    uint64_t x;
    uint64_t y;
    uint64_t width;
    uint64_t height;
};

#define DESKTOP_APP_COUNT 7U
struct desktop_app_window_state {
    bool valid;
    bool maximized;
    bool positioned;
    bool custom_size;
    enum desktop_snap_state snap;
    uint64_t x;
    uint64_t y;
    uint64_t width;
    uint64_t height;
};
static struct desktop_app_window_state
    desktop_app_windows[DESKTOP_APP_COUNT];

/* Compute one authoritative app-window rectangle for painting and hit tests.
 * Keeping this in one place prevents controls from drifting away from the
 * visible window after a resize or snap operation.
 */
static struct desktop_window_rect desktop_window_bounds(void) {
    struct desktop_window_rect bounds = {0U, 0U, 1U, 1U};
    const uint64_t top = clamp_min(screen_height / 16U, 34U);
    const uint64_t bottom = clamp_min(screen_height / 11U, 48U);
    const uint64_t usable_width = screen_width > 32U
        ? screen_width - 32U : screen_width;
    const uint64_t usable_height = screen_height > top + bottom + 16U
        ? screen_height - top - bottom - 16U : 1U;

    /* The ISO installer is a separate, undecorated full-screen session. */
    if (installer_session_mode) {
        bounds.x = screen_width > 16U ? 8U : 0U;
        bounds.y = screen_height > 16U ? 8U : 0U;
        bounds.width = screen_width > 16U ? screen_width - 16U : screen_width;
        bounds.height = screen_height > 16U ? screen_height - 16U : screen_height;
        return bounds;
    }

    if (window_maximized) {
        bounds.x = 16U;
        bounds.y = top + 8U;
        bounds.width = usable_width;
        bounds.height = usable_height;
        return bounds;
    }
    if (window_snap_state != DESKTOP_SNAP_NONE) {
        bounds.width = usable_width / 2U;
        bounds.height = usable_height;
        bounds.x = window_snap_state == DESKTOP_SNAP_LEFT
            ? 16U : 16U + bounds.width;
        bounds.y = top + 8U;
        return bounds;
    }

    bounds.width = screen_width * 3U / 4U;
    if (bounds.width > 920U) bounds.width = 920U;
    if (bounds.width > screen_width - 16U)
        bounds.width = screen_width - 16U;
    bounds.height = usable_height < 544U ? usable_height : 544U;

    if (window_custom_size) {
        uint64_t minimum_width = screen_width >= 576U
            ? 560U : (screen_width > 16U ? screen_width - 16U : screen_width);
        uint64_t minimum_height = usable_height >= 420U
            ? 420U : usable_height;
        if (minimum_width > usable_width) minimum_width = usable_width;
        bounds.width = window_custom_width;
        bounds.height = window_custom_height;
        if (bounds.width < minimum_width) bounds.width = minimum_width;
        if (bounds.width > screen_width - 16U)
            bounds.width = screen_width - 16U;
        if (bounds.height < minimum_height)
            bounds.height = minimum_height;
        if (bounds.height > usable_height) bounds.height = usable_height;
    }

    bounds.x = (screen_width - bounds.width) / 2U;
    bounds.y = top +
        (screen_height - top - bottom - bounds.height) / 2U;
    if (window_positioned) {
        const uint64_t maximum_x = screen_width - bounds.width;
        const uint64_t maximum_y = screen_height - bottom - bounds.height;
        bounds.x = window_position_x > maximum_x
            ? maximum_x : window_position_x;
        bounds.y = window_position_y < top ? top : window_position_y;
        if (bounds.y > maximum_y) bounds.y = maximum_y;
    }
    return bounds;
}


static size_t desktop_app_index_for_view(enum desktop_view view) {
    switch (view) {
        case DESKTOP_FILES: return 0U;
        case DESKTOP_BROWSER: return 1U;
        case DESKTOP_SETTINGS: return 2U;
        case DESKTOP_TERMINAL: return 3U;
        case DESKTOP_INSTALLER: return 4U;
        case DESKTOP_STORE: return 5U;
        case DESKTOP_MONITOR: return 6U;
        default: return DESKTOP_APP_COUNT;
    }
}

static void desktop_window_reset(void) {
    window_maximized = false;
    window_positioned = false;
    window_dragging = false;
    window_resizing = false;
    window_snap_state = DESKTOP_SNAP_NONE;
    window_custom_size = false;
    window_position_x = 0U;
    window_position_y = 0U;
    window_custom_width = 0U;
    window_custom_height = 0U;
    window_drag_offset_x = 0U;
    window_drag_offset_y = 0U;
}

static void desktop_window_save_for_view(enum desktop_view view,
                                         bool preserve) {
    const size_t app = desktop_app_index_for_view(view);
    if (app >= DESKTOP_APP_COUNT) return;
    struct desktop_app_window_state *saved = &desktop_app_windows[app];
    saved->valid = preserve;
    if (!preserve) return;
    saved->maximized = window_maximized;
    saved->positioned = window_positioned;
    saved->custom_size = window_custom_size;
    saved->snap = window_snap_state;
    saved->x = window_position_x;
    saved->y = window_position_y;
    saved->width = window_custom_width;
    saved->height = window_custom_height;
}

static void desktop_window_restore_for_view(enum desktop_view view) {
    desktop_window_reset();
    const size_t app = desktop_app_index_for_view(view);
    if (app >= DESKTOP_APP_COUNT || !desktop_app_windows[app].valid) return;
    const struct desktop_app_window_state *saved = &desktop_app_windows[app];
    window_maximized = saved->maximized;
    window_positioned = saved->positioned;
    window_custom_size = saved->custom_size;
    window_snap_state = saved->snap;
    window_position_x = saved->x;
    window_position_y = saved->y;
    window_custom_width = saved->width;
    window_custom_height = saved->height;
}

static bool desktop_theme_is_light(void) {
    return desktop_settings.theme == NEXUS_SETTINGS_THEME_LIGHT;
}

static void desktop_settings_apply(void) {
    /* Logical display scaling transforms the whole renderer. Do not scale
     * the font a second time or text would be multiplied twice.
     */
    desktop_text_scale_16_16 = 87381U;
    if (nexus_display_get_info() != NULL &&
        nexus_display_set_scale_percent(desktop_settings.ui_scale_percent)) {
        screen_width = graphics_width();
        screen_height = graphics_height();
        if (screen_width != 0U && (uint64_t)pointer_x >= screen_width)
            pointer_x = (int64_t)(screen_width - 1U);
        if (screen_height != 0U && (uint64_t)pointer_y >= screen_height)
            pointer_y = (int64_t)(screen_height - 1U);
    }
    if (ac97_is_ready())
        (void)ac97_set_master_volume(desktop_settings.volume_percent);
}

static void desktop_preferences_save(void) {
    uint8_t record[NEXUS_SETTINGS_RECORD_BYTES];
    desktop_settings_apply();
    desktop_preferences_saved =
        nexus_settings_encode(&desktop_settings, record) &&
        vfs_write_root_file("NEXUS.CFG", record, sizeof(record));
    desktop_preferences_persistent =
        desktop_preferences_saved && vfs_nxfs_writable();
    serial_write(desktop_preferences_persistent
        ? "DESKTOP: system settings saved to persistent NXFS\r\n"
        : (desktop_preferences_saved
            ? "DESKTOP: system settings saved to volatile RAM only\r\n"
            : "DESKTOP: system settings save unavailable\r\n"));
}

static void desktop_preferences_load(void) {
    if (desktop_preferences_loaded) return;
    desktop_preferences_loaded = true;
    nexus_settings_defaults(&desktop_settings);

    struct nexus_vfs_file file;
    if (!vfs_open_root_readonly("NEXUS.CFG", &file)) {
        desktop_settings_apply();
        return;
    }
    uint32_t size = 0U;
    size_t bytes = 0U;
    uint8_t record[NEXUS_SETTINGS_RECORD_BYTES] = {0};
    const bool has_size = vfs_file_size(&file, &size);
    const bool size_supported = has_size &&
        (size == NEXUS_SETTINGS_RECORD_BYTES || size == 7U);
    const bool read_ok = size_supported &&
        vfs_read(&file, record, size, &bytes) && bytes == size;
    const bool from_nxfs = file.nxfs_file;
    vfs_close(&file);

    bool valid = false;
    if (read_ok && size == NEXUS_SETTINGS_RECORD_BYTES) {
        valid = nexus_settings_decode(record, sizeof(record),
                                      &desktop_settings);
    } else if (read_ok && size == 7U &&
               record[0] == 'N' && record[1] == 'X' &&
               record[2] == 'P' && record[3] == '1' &&
               record[4] <= DESKTOP_THEME_LIGHT && record[5] < 4U) {
        uint8_t checksum = 0xA7U;
        for (size_t i = 0U; i < 6U; ++i) checksum ^= record[i];
        if (checksum == record[6]) {
            desktop_settings.theme = record[4];
            desktop_settings.accent = record[5];
            valid = true;
        }
    }
    if (!valid) {
        serial_write("DESKTOP: ignored invalid or unsupported system settings record\r\n");
        desktop_settings_apply();
        return;
    }
    desktop_preferences_saved = true;
    desktop_preferences_persistent = from_nxfs;
    desktop_settings_apply();
    serial_write("DESKTOP: system settings loaded from volume root\r\n");
}

static void desktop_draw_accent(uint64_t x, uint64_t y,
                                uint64_t width, uint64_t height) {
    graphics_fill_rect(x, y, width, height,
        desktop_accent_palette[desktop_settings.accent][0],
        desktop_accent_palette[desktop_settings.accent][1],
        desktop_accent_palette[desktop_settings.accent][2]);
}

static void desktop_toggle_theme(void) {
    desktop_settings.theme = desktop_theme_is_light()
        ? DESKTOP_THEME_DARK : DESKTOP_THEME_LIGHT;
    desktop_preferences_save();
}

static void desktop_cycle_accent(void) {
    desktop_settings.accent =
        (uint8_t)((desktop_settings.accent + 1U) %
                  NEXUS_SETTINGS_ACCENT_COUNT);
    desktop_preferences_save();
}

static bool desktop_pointer_inside(uint64_t x, uint64_t y,
                                   uint64_t width, uint64_t height) {
    if (pointer_x < 0 || pointer_y < 0 || width == 0U || height == 0U)
        return false;
    return (uint64_t)pointer_x >= x &&
        (uint64_t)pointer_x < x + width &&
        (uint64_t)pointer_y >= y &&
        (uint64_t)pointer_y < y + height;
}

static void desktop_settings_draw_button(uint64_t x, uint64_t y,
                                         uint64_t width, uint64_t height,
                                         const char *label, bool selected) {
    const bool light = desktop_theme_is_light();
    const bool hovered = desktop_pointer_inside(x, y, width, height);
    const bool emphasized = selected || hovered;
    graphics_blend_round_rect(x, y, width, height, 7U,
        emphasized ? desktop_accent_palette[desktop_settings.accent][0]
                   : (light ? 229U : 27U),
        emphasized ? desktop_accent_palette[desktop_settings.accent][1]
                   : (light ? 236U : 43U),
        emphasized ? desktop_accent_palette[desktop_settings.accent][2]
                   : (light ? 245U : 65U), 246U);
    graphics_round_rect(x, y, width, height, 7U,
        emphasized ? 255U : (light ? 178U : 63U),
        emphasized ? 255U : (light ? 190U : 91U),
        emphasized ? 255U : (light ? 207U : 119U));
    graphics_draw_text(x + 9U, y + height / 2U - 4U, label, 1U,
        emphasized ? 12U : (light ? 43U : 229U),
        emphasized ? 31U : (light ? 59U : 240U),
        emphasized ? 47U : (light ? 78U : 249U));
}

static void desktop_settings_draw_heading(uint64_t x, uint64_t y,
                                          const char *title,
                                          const char *subtitle) {
    graphics_draw_text_aa(x, y, title, 131072U,
        desktop_theme_is_light() ? 34U : 241U,
        desktop_theme_is_light() ? 49U : 248U,
        desktop_theme_is_light() ? 67U : 255U);
    graphics_draw_text(x, y + 24U, subtitle, 1U,
        desktop_theme_is_light() ? 82U : 166U,
        desktop_theme_is_light() ? 99U : 190U,
        desktop_theme_is_light() ? 120U : 211U);
}

static void format_u64(uint64_t value, char output[21]) {
    char reverse[20];
    size_t count = 0;
    do {
        reverse[count++] = (char)('0' + (value % 10U));
        value /= 10U;
    } while (value != 0U && count < sizeof(reverse));
    for (size_t i = 0; i < count; ++i)
        output[i] = reverse[count - i - 1U];
    output[count] = '\0';
}

static void format_labeled_u64(const char *label, uint64_t value,
                                 char output[64]) {
    size_t length = 0U;
    while (label[length] != '\0' && length < 63U) {
        output[length] = label[length];
        ++length;
    }
    char number[21];
    format_u64(value, number);
    for (size_t i = 0; number[i] != '\0' && length < 63U; ++i)
        output[length++] = number[i];
    output[length] = '\0';
}


static void hardware_append_text(char *output, size_t capacity,
                                 size_t *length, const char *text) {
    if (output == NULL || length == NULL || text == NULL || capacity == 0U)
        return;
    while (*text != '\0' && *length + 1U < capacity)
        output[(*length)++] = *text++;
    output[*length] = '\0';
}

static void desktop_wifi_format_scan_result(
    const struct nexus_wifi_network *network, char output[96]) {
    if (network == NULL || output == NULL) return;
    size_t length = 0U;
    output[0] = '\0';
    if (network->band == NEXUS_WIFI_BAND_2GHZ)
        hardware_append_text(output, 96U, &length, "2.4G CH ");
    else if (network->band == NEXUS_WIFI_BAND_5GHZ)
        hardware_append_text(output, 96U, &length, "5G CH ");
    else
        hardware_append_text(output, 96U, &length, "WI-FI CH ");
    char number[21];
    format_u64(network->channel, number);
    hardware_append_text(output, 96U, &length, number);
    hardware_append_text(output, 96U, &length, " ");
    const int signal = (int)network->signal_dbm;
    hardware_append_text(output, 96U, &length, signal < 0 ? "-" : "+");
    format_u64((uint64_t)(signal < 0 ? -signal : signal), number);
    hardware_append_text(output, 96U, &length, number);
    hardware_append_text(output, 96U, &length, "dBm ");
    switch (network->security) {
        case NEXUS_WIFI_SECURITY_OPEN:
            hardware_append_text(output, 96U, &length, "OPEN ");
            break;
        case NEXUS_WIFI_SECURITY_WPA2_PSK:
            hardware_append_text(output, 96U, &length, "WPA2 ");
            break;
        case NEXUS_WIFI_SECURITY_WPA3_SAE:
            hardware_append_text(output, 96U, &length, "WPA3 ");
            break;
        default:
            hardware_append_text(output, 96U, &length, "SECURE ");
            break;
    }
    for (size_t i = 0U; i < network->ssid_length && length + 1U < 96U; ++i) {
        char character[2] = {0U, 0U};
        const uint8_t value = network->ssid[i];
        character[0] = value >= 0x20U && value <= 0x7EU
            ? (char)value : '.';
        hardware_append_text(output, 96U, &length, character);
    }
}

static void desktop_wifi_clear_passphrase(void) {
    volatile char *bytes = desktop_wifi_passphrase;
    for (size_t i = 0U; i < sizeof(desktop_wifi_passphrase); ++i)
        bytes[i] = '\0';
    desktop_wifi_passphrase_length = 0U;
    desktop_wifi_password_focus = false;
}

static bool desktop_wifi_connect_selected(void) {
    struct nexus_wifi_network network;
    if (!desktop_wifi_network_selected ||
        !wifi_scan_result_at(desktop_wifi_selected_network, &network)) {
        desktop_wifi_status_message = "Select a network from the scan results first.";
        return false;
    }
    if (wifi_get_state() == NEXUS_WIFI_CONNECTING) {
        desktop_wifi_status_message = "A Wi-Fi connection request is already active.";
        desktop_wifi_clear_passphrase();
        return false;
    }
    const char *credential = network.security == NEXUS_WIFI_SECURITY_OPEN
        ? NULL : desktop_wifi_passphrase;
    const bool accepted = wifi_connect(&network, credential);
    desktop_wifi_clear_passphrase();
    desktop_wifi_status_message = accepted
        ? "Connection request sent; waiting for the radio and network link."
        : "Connection request rejected; check the password and radio status.";
    return accepted;
}

static void hardware_append_hex(char *output, size_t capacity,
                                size_t *length, uint32_t value,
                                unsigned digits) {
    static const char hex[] = "0123456789ABCDEF";
    if (output == NULL || length == NULL || capacity == 0U) return;
    for (unsigned i = 0U; i < digits && *length + 1U < capacity; ++i) {
        const unsigned shift = (digits - i - 1U) * 4U;
        output[(*length)++] = hex[(value >> shift) & 0x0FU];
    }
    output[*length] = '\0';
}

static void format_hardware_pci_identity(
    uint16_t vendor, uint16_t device, uint8_t revision,
    uint16_t subsystem_vendor, uint16_t subsystem_device,
    uint8_t bus, uint8_t slot, uint8_t function, char output[80]) {
    size_t length = 0U;
    output[0] = '\0';
    hardware_append_text(output, 80U, &length, "PCI ");
    hardware_append_hex(output, 80U, &length, vendor, 4U);
    hardware_append_text(output, 80U, &length, ":");
    hardware_append_hex(output, 80U, &length, device, 4U);
    hardware_append_text(output, 80U, &length, " REV ");
    hardware_append_hex(output, 80U, &length, revision, 2U);
    hardware_append_text(output, 80U, &length, " SUB ");
    hardware_append_hex(output, 80U, &length, subsystem_vendor, 4U);
    hardware_append_text(output, 80U, &length, ":");
    hardware_append_hex(output, 80U, &length, subsystem_device, 4U);
    hardware_append_text(output, 80U, &length, " BDF ");
    hardware_append_hex(output, 80U, &length, bus, 2U);
    hardware_append_text(output, 80U, &length, ":");
    hardware_append_hex(output, 80U, &length, slot, 2U);
    hardware_append_text(output, 80U, &length, ".");
    hardware_append_hex(output, 80U, &length, function, 1U);
}

static void hardware_append_flag(char *output, size_t capacity,
                                 size_t *length, bool enabled,
                                 const char *name) {
    if (enabled) {
        if (*length != 0U) hardware_append_text(output, capacity, length, " ");
        hardware_append_text(output, capacity, length, name);
    }
}

static void desktop_draw_hardware_overview(uint64_t x, uint64_t y) {
    const struct nexus_cpu_info *cpu = nexus_cpu_get_info();
    char line[96];
    char number[21];

    graphics_draw_text(x, y, "PROCESSOR / X86-64 CAPABILITIES",
                       1U, 133U, 164U, 190U);
    graphics_draw_text(x, y + 18U,
        cpu->brand[0] != '\0' ? cpu->brand : "CPU INVENTORY UNAVAILABLE",
        1U, 239U, 249U, 255U);
    format_labeled_u64("CORES: ", cpu->physical_cores_per_package, line);
    graphics_draw_text(x, y + 36U, line, 1U, 233U, 243U, 252U);
    format_labeled_u64("LOGICAL: ", cpu->logical_processors_per_package, line);
    graphics_draw_text(x + 118U, y + 36U, line, 1U, 233U, 243U, 252U);
    format_labeled_u64("FAMILY: ", cpu->family, line);
    graphics_draw_text(x + 236U, y + 36U, line, 1U, 170U, 225U, 190U);
    format_labeled_u64("MODEL: ", cpu->model, line);
    graphics_draw_text(x + 330U, y + 36U, line, 1U, 170U, 225U, 190U);

    size_t flags_length = 0U;
    line[0] = '\0';
    hardware_append_flag(line, sizeof(line), &flags_length,
        nexus_cpu_has_feature(NEXUS_CPU_FEATURE_NX), "NX");
    hardware_append_flag(line, sizeof(line), &flags_length,
        nexus_cpu_has_feature(NEXUS_CPU_FEATURE_SMEP), "SMEP");
    hardware_append_flag(line, sizeof(line), &flags_length,
        nexus_cpu_has_feature(NEXUS_CPU_FEATURE_SMAP), "SMAP");
    hardware_append_flag(line, sizeof(line), &flags_length,
        nexus_cpu_has_feature(NEXUS_CPU_FEATURE_PCID), "PCID");
    hardware_append_flag(line, sizeof(line), &flags_length,
        nexus_cpu_has_feature(NEXUS_CPU_FEATURE_INVPCID), "INVPCID");
    hardware_append_flag(line, sizeof(line), &flags_length,
        nexus_cpu_has_feature(NEXUS_CPU_FEATURE_PAGE_1GB), "1G-PAGES");
    if (flags_length == 0U) hardware_append_text(line, sizeof(line), &flags_length, "BASELINE ONLY");
    graphics_draw_text(x, y + 54U, "MEMORY / SECURITY:", 1U,
                       133U, 164U, 190U);
    graphics_draw_text(x + 132U, y + 54U, line, 1U,
                       108U, 216U, 229U);

    size_t isa_length = 0U;
    line[0] = '\0';
    hardware_append_flag(line, sizeof(line), &isa_length,
        nexus_cpu_has_feature(NEXUS_CPU_FEATURE_SSE42), "SSE4.2");
    hardware_append_flag(line, sizeof(line), &isa_length,
        nexus_cpu_has_feature(NEXUS_CPU_FEATURE_AES), "AES");
    hardware_append_flag(line, sizeof(line), &isa_length,
        nexus_cpu_has_feature(NEXUS_CPU_FEATURE_AVX), "AVX");
    hardware_append_flag(line, sizeof(line), &isa_length,
        nexus_cpu_has_feature(NEXUS_CPU_FEATURE_AVX2), "AVX2");
    hardware_append_flag(line, sizeof(line), &isa_length,
        nexus_cpu_has_feature(NEXUS_CPU_FEATURE_BMI2), "BMI2");
    hardware_append_flag(line, sizeof(line), &isa_length,
        nexus_cpu_has_feature(NEXUS_CPU_FEATURE_SHA), "SHA");
    if (isa_length == 0U) hardware_append_text(line, sizeof(line), &isa_length, "SCALAR");
    graphics_draw_text(x, y + 72U, "INSTRUCTION SET:", 1U,
                       133U, 164U, 190U);
    graphics_draw_text(x + 132U, y + 72U, line, 1U,
                       233U, 243U, 252U);

    size_t width_length = 0U;
    line[0] = '\0';
    if (cpu->physical_address_bits != 0U) {
        format_u64(cpu->physical_address_bits, number);
        hardware_append_text(line, sizeof(line), &width_length, "PHYSICAL ");
        hardware_append_text(line, sizeof(line), &width_length, number);
        hardware_append_text(line, sizeof(line), &width_length, "-BIT");
    } else {
        hardware_append_text(line, sizeof(line), &width_length, "PHYSICAL WIDTH UNKNOWN");
    }
    hardware_append_text(line, sizeof(line), &width_length, " / ");
    if (cpu->virtual_address_bits != 0U) {
        format_u64(cpu->virtual_address_bits, number);
        hardware_append_text(line, sizeof(line), &width_length, "VIRTUAL ");
        hardware_append_text(line, sizeof(line), &width_length, number);
        hardware_append_text(line, sizeof(line), &width_length, "-BIT");
    } else {
        hardware_append_text(line, sizeof(line), &width_length, "VIRTUAL WIDTH UNKNOWN");
    }
    graphics_draw_text(x + 300U, y + 72U, line, 1U,
                       170U, 225U, 190U);

    uint64_t row = y + 96U;
    graphics_draw_text(x, row, "GRAPHICS ADAPTERS / ENGINE STATUS",
                       1U, 133U, 164U, 190U);
    row += 18U;
    const uint32_t gpu_count = gpu_adapter_count();
    const uint32_t gpu_visible = gpu_count < 2U ? gpu_count : 2U;
    if (gpu_visible == 0U) {
        graphics_draw_text(x, row, "NO PCI DISPLAY ADAPTER RECORDED",
                           1U, 239U, 177U, 119U);
        row += 18U;
    }
    for (uint32_t i = 0U; i < gpu_visible; ++i) {
        const struct nexus_gpu_info *gpu = gpu_adapter_at(i);
        if (gpu == NULL) continue;
        format_u64(i, number);
        line[0] = '\0';
        size_t n = 0U;
        hardware_append_text(line, sizeof(line), &n, "GPU ");
        hardware_append_text(line, sizeof(line), &n, number);
        hardware_append_text(line, sizeof(line), &n, ": ");
        hardware_append_text(line, sizeof(line), &n, gpu->name);
        graphics_draw_text(x, row, line, 1U, 233U, 243U, 252U);
        row += 16U;
        char ids[80];
        format_hardware_pci_identity(gpu->vendor_id, gpu->device_id,
            gpu->revision_id, gpu->subsystem_vendor_id,
            gpu->subsystem_device_id, gpu->bus, gpu->slot,
            gpu->function, ids);
        graphics_draw_text(x + 10U, row, ids, 1U,
                           170U, 191U, 211U);
        row += 16U;
        graphics_draw_text(x + 10U, row,
            gpu->hardware_2d_acceleration
                ? "2D ENGINE: ACTIVE" : "2D ENGINE: NOT ENABLED",
            1U, gpu->hardware_2d_acceleration ? 108U : 239U,
            gpu->hardware_2d_acceleration ? 216U : 177U,
            gpu->hardware_2d_acceleration ? 229U : 119U);
        graphics_draw_text(x + 178U, row,
            gpu->hardware_3d_acceleration
                ? "3D ENGINE: ACTIVE" : "3D ENGINE: NOT ENABLED",
            1U, gpu->hardware_3d_acceleration ? 108U : 239U,
            gpu->hardware_3d_acceleration ? 216U : 177U,
            gpu->hardware_3d_acceleration ? 229U : 119U);
        row += 18U;
    }
    if (gpu_count > gpu_visible) {
        format_labeled_u64("ADDITIONAL ADAPTERS: ", gpu_count - gpu_visible, line);
        graphics_draw_text(x, row, line, 1U, 170U, 191U, 211U);
        row += 16U;
    }
    graphics_draw_text(x, row, gpu_render_path_name(), 1U,
                       108U, 216U, 229U);
    row += 22U;

    graphics_draw_text(x, row, "WIRELESS ADAPTER INVENTORY",
                       1U, 133U, 164U, 190U);
    row += 18U;
    const uint32_t wifi_count = wifi_pci_candidate_count();
    const uint32_t wifi_visible = wifi_count < 2U ? wifi_count : 2U;
    if (wifi_count == 0U) {
        graphics_draw_text(x, row, "NO PCI WI-FI CANDIDATES DETECTED",
                           1U, 239U, 177U, 119U);
        row += 16U;
    }
    for (uint32_t i = 0U; i < wifi_visible; ++i) {
        const struct nexus_wifi_pci_candidate *radio =
            wifi_pci_candidate_at(i);
        if (radio == NULL) continue;
        graphics_draw_text(x, row, radio->vendor_name, 1U,
                           233U, 243U, 252U);
        row += 16U;
        char ids[80];
        format_hardware_pci_identity(radio->vendor_id, radio->device_id,
            radio->revision_id, radio->subsystem_vendor_id,
            radio->subsystem_device_id, radio->bus, radio->slot,
            radio->function, ids);
        graphics_draw_text(x + 10U, row, ids, 1U,
                           170U, 191U, 211U);
        row += 16U;
    }
    if (wifi_count > wifi_visible) {
        format_labeled_u64("ADDITIONAL RADIOS: ", wifi_count - wifi_visible, line);
        graphics_draw_text(x, row, line, 1U, 170U, 191U, 211U);
        row += 16U;
    }
    graphics_draw_text(x, row,
        wifi_available() ? "WI-FI DRIVER REGISTERED"
                         : "WI-FI: CHIPSET DRIVER / FIRMWARE NOT BOUND",
        1U, wifi_available() ? 108U : 239U,
        wifi_available() ? 216U : 177U,
        wifi_available() ? 229U : 119U);
    row += 20U;

    const struct nexus_firmware_info *firmware = nexus_firmware_get_info();
    graphics_draw_text(x, row, "PLATFORM FIRMWARE / BUS",
                       1U, 133U, 164U, 190U);
    row += 18U;
    graphics_draw_text(x, row, nexus_firmware_type_label(),
                       1U, 233U, 243U, 252U);
    if (firmware->acpi_present) {
        format_labeled_u64("ACPI REVISION: ", firmware->acpi_revision, line);
        graphics_draw_text(x + 150U, row, line, 1U,
                           170U, 225U, 190U);
    } else {
        graphics_draw_text(x + 150U, row, "ACPI NOT REPORTED",
                           1U, 239U, 177U, 119U);
    }
    row += 18U;
    if (firmware->smbios_present) {
        format_u64(firmware->smbios_major, number);
        line[0] = '\0';
        size_t n = 0U;
        hardware_append_text(line, sizeof(line), &n, "SMBIOS ");
        hardware_append_text(line, sizeof(line), &n, number);
        hardware_append_text(line, sizeof(line), &n, ".");
        format_u64(firmware->smbios_minor, number);
        hardware_append_text(line, sizeof(line), &n, number);
    } else {
        line[0] = '\0';
        size_t n = 0U;
        hardware_append_text(line, sizeof(line), &n, "SMBIOS NOT REPORTED");
    }
    graphics_draw_text(x, row, line, 1U, 170U, 191U, 211U);
    format_labeled_u64("PCI FUNCTIONS: ", pci_device_count(), line);
    graphics_draw_text(x + 180U, row, line, 1U, 170U, 191U, 211U);
    row += 18U;

    /* SMBIOS-derived identity is useful for support and driver matching.
       Serial numbers and UUIDs are intentionally not shown. */
    size_t detail_length = 0U;
    line[0] = '\0';
    hardware_append_text(line, sizeof(line), &detail_length, "SYSTEM: ");
    hardware_append_text(line, sizeof(line), &detail_length,
        firmware->system_manufacturer[0] != '\0'
            ? firmware->system_manufacturer : "NOT REPORTED");
    hardware_append_text(line, sizeof(line), &detail_length, " ");
    hardware_append_text(line, sizeof(line), &detail_length,
        firmware->system_product_name);
    graphics_draw_text(x, row, line, 1U, 233U, 243U, 252U);
    row += 16U;

    detail_length = 0U;
    line[0] = '\0';
    hardware_append_text(line, sizeof(line), &detail_length, "BOARD: ");
    hardware_append_text(line, sizeof(line), &detail_length,
        firmware->board_manufacturer[0] != '\0'
            ? firmware->board_manufacturer : "NOT REPORTED");
    hardware_append_text(line, sizeof(line), &detail_length, " ");
    hardware_append_text(line, sizeof(line), &detail_length,
        firmware->board_product_name);
    graphics_draw_text(x, row, line, 1U, 170U, 191U, 211U);
    row += 16U;

    detail_length = 0U;
    line[0] = '\0';
    hardware_append_text(line, sizeof(line), &detail_length, "BIOS: ");
    hardware_append_text(line, sizeof(line), &detail_length,
        firmware->bios_vendor[0] != '\0'
            ? firmware->bios_vendor : "VERSION NOT REPORTED");
    hardware_append_text(line, sizeof(line), &detail_length, " ");
    hardware_append_text(line, sizeof(line), &detail_length,
        firmware->bios_version);
    if (firmware->bios_release_date[0] != '\0') {
        hardware_append_text(line, sizeof(line), &detail_length, " ");
        hardware_append_text(line, sizeof(line), &detail_length,
                             firmware->bios_release_date);
    }
    graphics_draw_text(x, row, line, 1U, 170U, 225U, 190U);
    row += 16U;

    detail_length = 0U;
    line[0] = '\0';
    hardware_append_text(line, sizeof(line), &detail_length, "MEMORY: ");
    format_u64(firmware->memory_devices_present, number);
    hardware_append_text(line, sizeof(line), &detail_length, number);
    hardware_append_text(line, sizeof(line), &detail_length, "/");
    format_u64(firmware->memory_device_slots, number);
    hardware_append_text(line, sizeof(line), &detail_length, number);
    hardware_append_text(line, sizeof(line), &detail_length, " DIMMS ");
    if (firmware->memory_installed_capacity_bytes != 0U) {
        format_u64(firmware->memory_installed_capacity_bytes /
            (1024ULL * 1024ULL * 1024ULL), number);
        hardware_append_text(line, sizeof(line), &detail_length, number);
        hardware_append_text(line, sizeof(line), &detail_length, "/");
        if (firmware->memory_array_max_capacity_bytes != 0U) {
            format_u64(firmware->memory_array_max_capacity_bytes /
                (1024ULL * 1024ULL * 1024ULL), number);
            hardware_append_text(line, sizeof(line), &detail_length, number);
        } else {
            hardware_append_text(line, sizeof(line), &detail_length, "?");
        }
        hardware_append_text(line, sizeof(line), &detail_length, " GiB");
    } else {
        hardware_append_text(line, sizeof(line), &detail_length,
                             "CAPACITY NOT REPORTED");
    }
    const uint32_t memory_speed = firmware->memory_configured_speed_mt_s != 0U
        ? firmware->memory_configured_speed_mt_s
        : firmware->memory_speed_mt_s;
    if (memory_speed != 0U) {
        hardware_append_text(line, sizeof(line), &detail_length, " @ ");
        format_u64(memory_speed, number);
        hardware_append_text(line, sizeof(line), &detail_length, number);
        hardware_append_text(line, sizeof(line), &detail_length, " MT/s");
    }
    graphics_draw_text(x, row, line, 1U, 170U, 191U, 211U);
    row += 16U;

    const struct nexus_acpi_topology *acpi = acpi_get_topology();
    const struct nexus_acpi_table_inventory *tables =
        acpi != NULL ? &acpi->tables : NULL;
    detail_length = 0U;
    line[0] = '\0';
    hardware_append_text(line, sizeof(line), &detail_length, "ACPI: ");
    if (tables != NULL) {
        hardware_append_text(line, sizeof(line), &detail_length,
            tables->xsdt_present ? "XSDT " : "RSDT ");
        hardware_append_flag(line, sizeof(line), &detail_length,
                             tables->fadt_present, "FADT");
        hardware_append_flag(line, sizeof(line), &detail_length,
                             tables->dsdt_present, "DSDT");
        hardware_append_flag(line, sizeof(line), &detail_length,
                             tables->srat_present, "SRAT");
        hardware_append_flag(line, sizeof(line), &detail_length,
                             tables->dmar_present, "DMAR");
        hardware_append_flag(line, sizeof(line), &detail_length,
                             tables->ivrs_present, "IVRS");
        hardware_append_flag(line, sizeof(line), &detail_length,
                             tables->tpm2_present, "TPM2");
        hardware_append_flag(line, sizeof(line), &detail_length,
                             tables->hest_present, "HEST");
        hardware_append_flag(line, sizeof(line), &detail_length,
                             tables->spcr_present, "SPCR");
        hardware_append_flag(line, sizeof(line), &detail_length,
                             tables->hmat_present, "HMAT");
        hardware_append_flag(line, sizeof(line), &detail_length,
                             tables->nfit_present, "NFIT");
        hardware_append_flag(line, sizeof(line), &detail_length,
                             tables->pcct_present, "PCCT");
        hardware_append_flag(line, sizeof(line), &detail_length,
                             tables->pptt_present, "PPTT");
        hardware_append_text(line, sizeof(line), &detail_length, " SSDT ");
        format_u64(tables->ssdt_count, number);
        hardware_append_text(line, sizeof(line), &detail_length, number);
    } else {
        hardware_append_text(line, sizeof(line), &detail_length,
                             "TABLE INVENTORY UNAVAILABLE");
    }
    graphics_draw_text(x, row, line, 1U, 170U, 191U, 211U);
    row += 18U;

    size_t bound_devices = 0U;
    size_t failed_devices = 0U;
    size_t unsupported_devices = 0U;
    for (size_t i = 0U; i < nexus_driver_manager_device_count(); ++i) {
        struct nexus_pnp_device_info pnp;
        if (!nexus_driver_manager_device_at(i, &pnp)) continue;
        if (pnp.state == NEXUS_PNP_DEVICE_ACTIVE) ++bound_devices;
        else if (pnp.state == NEXUS_PNP_DEVICE_FAILED) ++failed_devices;
        else if (pnp.state == NEXUS_PNP_DEVICE_UNSUPPORTED)
            ++unsupported_devices;
    }

    size_t manager_length = 0U;
    line[0] = '\0';
    hardware_append_text(line, sizeof(line), &manager_length,
                         "DRIVER MANAGER: ");
    format_u64(nexus_driver_manager_driver_count(), number);
    hardware_append_text(line, sizeof(line), &manager_length, number);
    hardware_append_text(line, sizeof(line), &manager_length, " DRIVERS / ");
    format_u64(nexus_driver_manager_device_count(), number);
    hardware_append_text(line, sizeof(line), &manager_length, number);
    hardware_append_text(line, sizeof(line), &manager_length, " DEVICES");
    graphics_draw_text(x, row, line, 1U, 170U, 225U, 190U);
    row += 18U;

    manager_length = 0U;
    line[0] = '\0';
    hardware_append_text(line, sizeof(line), &manager_length, "BOUND / FAILED / UNSUPPORTED: ");
    format_u64(bound_devices, number);
    hardware_append_text(line, sizeof(line), &manager_length, number);
    hardware_append_text(line, sizeof(line), &manager_length, " / ");
    format_u64(failed_devices, number);
    hardware_append_text(line, sizeof(line), &manager_length, number);
    hardware_append_text(line, sizeof(line), &manager_length, " / ");
    format_u64(unsupported_devices, number);
    hardware_append_text(line, sizeof(line), &manager_length, number);
    graphics_draw_text(x, row, line, 1U, 170U, 191U, 211U);
}

static void format_ipv4_address(const uint8_t address[4], char output[16]) {
    size_t length = 0U;
    for (size_t part = 0; part < 4U; ++part) {
        char number[21];
        format_u64(address[part], number);
        for (size_t i = 0; number[i] != '\0' && length < 15U; ++i)
            output[length++] = number[i];
        if (part != 3U && length < 15U) output[length++] = '.';
    }
    output[length] = '\0';
}

static void installer_refresh_plan(void) {
    installer_plan_valid = false;
    const size_t count = blockdev_count();
    if (count == 0U) {
        installer_selected_device = 0U;
        installer_drive_list_first_index = 0U;
        installer_disk_inventory = (struct nexus_disk_inventory){0};
        installer_disk_inventory_valid = false;
        return;
    }
    if (installer_selected_device >= count) installer_selected_device = 0U;
    const struct nexus_block_device *device =
        blockdev_at(installer_selected_device);
    if (device == NULL) return;
    installer_disk_inventory_valid =
        disk_inventory_scan(device, &installer_disk_inventory);
    const enum nexus_firmware_mode layout =
        installer_firmware == NEXUS_FIRMWARE_LEGACY_BIOS
            ? NEXUS_FIRMWARE_DUAL : installer_firmware;
    installer_plan_valid = nexus_partition_plan_create(
        device->block_count, device->block_size, layout, &installer_plan);
}

static void installer_build_disk_content_summary(char output[96]) {
    if (output == NULL) return;
    size_t used = 0U;
    output[0] = '\0';
    hardware_append_text(output, 96U, &used, "DISK CONTENT: ");
    if (!installer_disk_inventory_valid) {
        hardware_append_text(output, 96U, &used, "SCAN UNAVAILABLE");
        return;
    }
    hardware_append_text(output, 96U, &used,
        disk_inventory_layout_label(installer_disk_inventory.layout));
    if (installer_disk_inventory.partition_count != 0U) {
        char count_text[21];
        format_u64(installer_disk_inventory.partition_count, count_text);
        hardware_append_text(output, 96U, &used, " / ");
        hardware_append_text(output, 96U, &used, count_text);
        hardware_append_text(output, 96U, &used, " PARTITIONS");
        for (size_t i = 0U;
             i < installer_disk_inventory.partition_count; ++i) {
            const enum nexus_disk_filesystem fs =
                installer_disk_inventory.partitions[i].filesystem;
            if (fs == NEXUS_DISK_FS_UNKNOWN) continue;
            hardware_append_text(output, 96U, &used, " / ");
            hardware_append_text(output, 96U, &used,
                disk_inventory_filesystem_label(fs));
            break;
        }
    } else if (installer_disk_inventory.has_existing_data) {
        hardware_append_text(output, 96U, &used, " / DATA PRESENT");
    } else {
        hardware_append_text(output, 96U, &used, " / NO PARTITIONS");
    }
}

/* Record the exact target whenever the user changes the drive selection.
 * This makes installer diagnostics and automated UI verification match the
 * device that will be revalidated at the destructive confirmation boundary.
 */
static void installer_log_selected_target(void) {
    const struct nexus_block_device *device =
        blockdev_at(installer_selected_device);
    const char *stable_id = device != NULL ? device->stable_id : "NONE";
    /* Keep both diagnostic prefixes for NVMe and SATA CI consumers. */
    serial_write("NEXUS INSTALLER TARGET: ");
    serial_write(stable_id);
    serial_write("\r\n");
    serial_write("NEXUS INSTALLER TARGET SELECTED: ");
    serial_write(stable_id);
    serial_write("\r\n");
}


static const char *installer_candidate_status(
    const struct nexus_block_device *device) {
    if (device == NULL) return "MISSING";
    if (!blockdev_boot_media_detection_complete()) return "WAIT";
    if (blockdev_is_boot_media(device)) return "BOOT MEDIA";
    if (blockdev_is_mounted(device)) return "MOUNTED";
    if (!blockdev_identity_is_unique(device)) return "ID ERROR";
    if (!blockdev_install_write_supported(device)) return "NO WRITE";
    return "READY";
}

static const char *installer_transport_short_label(
    const struct nexus_block_device *device) {
    if (device == NULL) return "UNKNOWN";
    switch (device->transport) {
        case NEXUS_BLOCKDEV_TRANSPORT_NVME: return "NVME";
        case NEXUS_BLOCKDEV_TRANSPORT_AHCI: return "SATA";
        case NEXUS_BLOCKDEV_TRANSPORT_USB: return "USB";
        case NEXUS_BLOCKDEV_TRANSPORT_OPTICAL: return "OPTICAL";
        case NEXUS_BLOCKDEV_TRANSPORT_NETWORK: return "NETWORK";
        default: return "DISK";
    }
}

static const char *installer_target_status(
    const struct nexus_block_device *device) {
    if (device == NULL) return "BLOCKED: NO DRIVE SELECTED";
    if (!blockdev_boot_media_detection_complete())
        return "BLOCKED: BOOT SOURCE IDENTITY UNKNOWN";
    if (blockdev_is_boot_media(device))
        return "BLOCKED: THIS IS THE BOOT DRIVE";
    if (blockdev_is_mounted(device))
        return "BLOCKED: DRIVE IS CURRENTLY MOUNTED";
    if (!blockdev_identity_is_unique(device))
        return "BLOCKED: DRIVE IDENTITY IS NOT UNIQUE";
    if (!blockdev_install_write_supported(device))
        return "BLOCKED: GUARDED WRITE PATH NOT SUPPORTED";
    return "SAFE CANDIDATE - READY FOR EXPLICIT CONFIRMATION";
}


static enum desktop_view desktop_view_for_app(size_t app_index) {
    switch (app_index) {
        case 0U: return DESKTOP_FILES;
        case 1U: return DESKTOP_BROWSER;
        case 2U: return DESKTOP_SETTINGS;
        case 3U: return DESKTOP_TERMINAL;
        case 4U: return DESKTOP_INSTALLER;
        case 5U: return DESKTOP_STORE;
        case 6U: return DESKTOP_MONITOR;
        default: return DESKTOP_HOME;
    }
}

static char desktop_search_upper(char value) {
    return value >= 'a' && value <= 'z'
        ? (char)(value - 'a' + 'A') : value;
}

static bool desktop_search_contains(const char *text, const char *query) {
    if (text == NULL || query == NULL || query[0] == '\0') return true;
    for (size_t start = 0U; text[start] != '\0'; ++start) {
        size_t offset = 0U;
        while (query[offset] != '\0' && text[start + offset] != '\0' &&
               desktop_search_upper(text[start + offset]) ==
                   desktop_search_upper(query[offset])) ++offset;
        if (query[offset] == '\0') return true;
    }
    return false;
}

static bool desktop_start_menu_app_matches(size_t app) {
    static const char *const search_terms[7] = {
        "FILES EXPLORER DOCUMENTS DATA FOLDERS",
        "WEB BROWSER INTERNET NETWORK",
        "SETTINGS PERSONALIZATION SYSTEM DISPLAY",
        "TERMINAL CONSOLE COMMAND",
        "INSTALL INSTALLER DISK DRIVE SETUP",
        "STORE APP STORE SOFTWARE STEAM DISCORD SPOTIFY MARKETPLACE",
        "SYSTEM MONITOR HARDWARE PERFORMANCE DRIVERS SERVICES"
    };
    return app < 7U &&
        desktop_search_contains(search_terms[app], start_menu_query);
}

static size_t desktop_start_menu_visible_app(size_t row) {
    for (size_t app = 0U; app < 7U; ++app) {
        if (!desktop_start_menu_app_matches(app)) continue;
        if (row == 0U) return app;
        --row;
    }
    return 7U;
}

static size_t desktop_start_menu_visible_count(void) {
    size_t count = 0U;
    for (size_t app = 0U; app < 7U; ++app)
        if (desktop_start_menu_app_matches(app)) ++count;
    return count;
}

static void desktop_start_menu_toggle(void) {
    start_menu_open = !start_menu_open;
    if (start_menu_open) {
        start_menu_query_length = 0U;
        start_menu_query[0] = '\0';
        start_menu_selection = 0U;
    }
}

static void desktop_start_menu_clamp_selection(void) {
    const size_t count = desktop_start_menu_visible_count();
    if (count == 0U) start_menu_selection = 0U;
    else if (start_menu_selection >= count)
        start_menu_selection = count - 1U;
}

static void desktop_transition_view(enum desktop_view view,
                                     bool remember_current) {
    const bool switching = active_view != view;
    if (switching) {
        desktop_window_save_for_view(active_view, remember_current);
        if (active_view == DESKTOP_FILES)
            files_search_focus = false;
    }
    active_view = view;
    start_menu_open = false;
    start_menu_query_length = 0U;
    start_menu_query[0] = '\0';
    if (switching) {
        if (view == DESKTOP_HOME) desktop_window_reset();
        else desktop_window_restore_for_view(view);
    }
    if (view == DESKTOP_FILES) {
        scan_files_once();
        desktop_preferences_load();
        refresh_files_listing();
    } else if (view == DESKTOP_STORE) {
        store_selected_index = store_selected_index < nexus_store_count()
            ? store_selected_index : 0U;
        desktop_store_refresh();
    } else if (view == DESKTOP_SETTINGS) {
        scan_files_once();
        desktop_preferences_load();
    } else if (view == DESKTOP_MONITOR) {
        desktop_monitor_last_refresh_tick = 0U;
        desktop_monitor_has_cpu_sample = false;
        desktop_monitor_cpu_load_valid = false;
    } else if (view == DESKTOP_INSTALLER) {
        /* Present every detected drive immediately; do not hide the target list. */
        installer_drive_dropdown_open = true;
        installer_refresh_plan();
        installer_log_selected_target();
    }
}

static void desktop_open_view(enum desktop_view view) {
    desktop_transition_view(view, true);
}

/* Alt+F4 / the close button discard placement; minimize and desktop switching
 * preserve the last window arrangement for the next taskbar activation.
 */
static void desktop_close_view(void) {
    desktop_transition_view(DESKTOP_HOME, false);
}

static void desktop_open_app(size_t app_index) {
    if (app_index >= DESKTOP_APP_COUNT) return;
    desktop_open_view(desktop_view_for_app(app_index));
}

static void desktop_draw_taskbar(uint64_t bottom_bar) {
    const uint64_t y = screen_height - bottom_bar;
    graphics_fill_rect(0U, y, screen_width, bottom_bar,
        desktop_theme_is_light() ? 232U : 10U,
        desktop_theme_is_light() ? 238U : 16U,
        desktop_theme_is_light() ? 246U : 31U);
    desktop_draw_accent(0U, y, screen_width, 2U);
    graphics_fill_rect(0U, y + 2U, screen_width, 1U,
        desktop_theme_is_light() ? 194U : 24U,
        desktop_theme_is_light() ? 205U : 43U,
        desktop_theme_is_light() ? 219U : 66U);

    const uint64_t button_y = y + 7U;
    const uint64_t button_h = bottom_bar > 14U ? bottom_bar - 14U : 22U;
    const bool start_hovered =
        desktop_pointer_inside(12U, button_y, 88U, button_h);
    graphics_blend_round_rect(12U, button_y, 88U, button_h, 9U,
        start_hovered ? desktop_accent_palette[desktop_settings.accent][0]
                      : (desktop_theme_is_light() ? 215U : 28U),
        start_hovered ? desktop_accent_palette[desktop_settings.accent][1]
                      : (desktop_theme_is_light() ? 226U : 57U),
        start_hovered ? desktop_accent_palette[desktop_settings.accent][2]
                      : (desktop_theme_is_light() ? 239U : 88U), 242U);
    graphics_round_rect(12U, button_y, 88U, button_h, 9U,
        start_hovered ? 255U : (desktop_theme_is_light() ? 165U : 57U),
        start_hovered ? 255U : (desktop_theme_is_light() ? 184U : 112U),
        start_hovered ? 255U : (desktop_theme_is_light() ? 204U : 151U));
    desktop_draw_accent(22U, button_y + 7U, 22U, 22U);
    graphics_draw_text(27U, button_y + 14U, "N", 1U, 8U, 25U, 43U);
    graphics_draw_text(51U, button_y + button_h / 2U - 4U,
                       "START", 1U,
                       desktop_theme_is_light() ? 32U : 239U,
                       desktop_theme_is_light() ? 49U : 247U,
                       desktop_theme_is_light() ? 69U : 255U);

    static const char *const labels[7] = {
        "FILES", "WEB", "SETTINGS", "TERMINAL", "INSTALL", "STORE", "MONITOR"
    };
    static const uint8_t accents[7][3] = {
        {45U, 177U, 202U}, {117U, 136U, 244U}, {82U, 198U, 155U},
        {217U, 164U, 83U}, {239U, 177U, 119U}, {117U, 136U, 244U},
        {73U, 191U, 184U}
    };
    const uint64_t tab_width = 84U;
    const uint64_t tab_step = 86U;
    for (size_t i = 0U; i < 7U; ++i) {
        const uint64_t x = 110U + (uint64_t)i * tab_step;
        if (x + tab_width >= screen_width - 92U) break;
        const bool selected = active_view == desktop_view_for_app(i);
        const bool hovered = desktop_pointer_inside(x, button_y,
                                                     tab_width, button_h);
        const bool emphasized = selected || hovered;
        graphics_blend_round_rect(x, button_y, tab_width, button_h, 8U,
                           emphasized ? desktop_accent_palette[desktop_settings.accent][0]
                                      : (desktop_theme_is_light() ? 220U : 19U),
                           emphasized ? desktop_accent_palette[desktop_settings.accent][1]
                                      : (desktop_theme_is_light() ? 228U : 31U),
                           emphasized ? desktop_accent_palette[desktop_settings.accent][2]
                                      : (desktop_theme_is_light() ? 238U : 49U), 238U);
        graphics_round_rect(x, button_y, tab_width, button_h, 8U,
                           emphasized ? 70U : (desktop_theme_is_light() ? 171U : 43U),
                           emphasized ? 143U : (desktop_theme_is_light() ? 187U : 70U),
                           emphasized ? 176U : (desktop_theme_is_light() ? 205U : 99U));
        graphics_fill_rect(x + 8U, button_y + 9U, 5U,
                           button_h > 28U ? button_h - 18U : 10U,
                           accents[i][0], accents[i][1], accents[i][2]);
        graphics_draw_text(x + 18U, button_y + button_h / 2U - 4U,
                           labels[i], 1U,
                           desktop_theme_is_light() ? 43U : 220U,
                           desktop_theme_is_light() ? 59U : 235U,
                           desktop_theme_is_light() ? 79U : 247U);
        if (selected)
            graphics_fill_rect(x + 8U, y + bottom_bar - 3U,
                               tab_width - 16U, 2U,
                               accents[i][0], accents[i][1], accents[i][2]);
        else if (desktop_app_windows[i].valid)
            graphics_fill_circle(x + tab_width / 2U,
                                 y + bottom_bar - 4U, 2U,
                                 accents[i][0], accents[i][1], accents[i][2]);
    }

    char uptime[21];
    format_u64(timer_ticks() / 100U, uptime);
    const uint64_t status_x = screen_width > 118U ? screen_width - 112U : 8U;
    graphics_draw_text(status_x, button_y + 5U, "UPTIME", 1U,
                       desktop_theme_is_light() ? 91U : 122U,
                       desktop_theme_is_light() ? 111U : 155U,
                       desktop_theme_is_light() ? 135U : 183U);
    graphics_draw_text(status_x, button_y + 21U, uptime, 1U,
                       desktop_theme_is_light() ? 40U : 220U,
                       desktop_theme_is_light() ? 56U : 236U,
                       desktop_theme_is_light() ? 78U : 248U);
}

static void desktop_draw_start_menu(uint64_t bottom_bar) {
    if (!start_menu_open) return;
    const uint64_t menu_width = screen_width > 340U ? 304U : screen_width - 24U;
    const uint64_t menu_height = 332U;
    const uint64_t menu_x = 12U;
    uint64_t menu_y = screen_height - bottom_bar - menu_height + 4U;
    const uint64_t top_limit = clamp_min(screen_height / 16U, 34U) + 8U;
    if (menu_y < top_limit) menu_y = top_limit;

    graphics_fill_rect(menu_x + 5U, menu_y + 6U,
                       menu_width, menu_height, 2U, 5U, 15U);
    graphics_blend_round_rect(menu_x, menu_y,
                              menu_width, menu_height, 12U,
        desktop_theme_is_light() ? 245U : 19U,
        desktop_theme_is_light() ? 248U : 31U,
        desktop_theme_is_light() ? 252U : 52U, 246U);
    graphics_round_rect(menu_x, menu_y, menu_width, menu_height, 12U,
        desktop_theme_is_light() ? 166U : 66U,
        desktop_theme_is_light() ? 184U : 111U,
        desktop_theme_is_light() ? 204U : 148U);
    graphics_round_rect(menu_x, menu_y, menu_width, 42U, 12U,
        desktop_theme_is_light() ? 222U : 28U,
        desktop_theme_is_light() ? 230U : 47U,
        desktop_theme_is_light() ? 239U : 72U);
    graphics_fill_rect(menu_x, menu_y + 12U, menu_width, 30U,
        desktop_theme_is_light() ? 222U : 28U,
        desktop_theme_is_light() ? 230U : 47U,
        desktop_theme_is_light() ? 239U : 72U);
    desktop_draw_accent(menu_x + 14U, menu_y + 11U, 20U, 20U);
    graphics_draw_text(menu_x + 20U, menu_y + 17U, "N", 1U,
                       8U, 25U, 43U);
    graphics_draw_text(menu_x + 44U, menu_y + 17U,
                       "NEXUS APP LAUNCHER", 1U,
        desktop_theme_is_light() ? 37U : 239U,
        desktop_theme_is_light() ? 54U : 247U,
        desktop_theme_is_light() ? 76U : 255U);

    graphics_blend_round_rect(menu_x + 8U, menu_y + 48U,
                       menu_width - 16U, 25U, 7U,
        desktop_theme_is_light() ? 255U : 13U,
        desktop_theme_is_light() ? 255U : 22U,
        desktop_theme_is_light() ? 255U : 36U, 244U);
    graphics_round_rect(menu_x + 8U, menu_y + 48U,
                       menu_width - 16U, 25U, 7U,
        desktop_theme_is_light() ? 173U : 65U,
        desktop_theme_is_light() ? 190U : 99U,
        desktop_theme_is_light() ? 208U : 135U);
    graphics_draw_text(menu_x + 18U, menu_y + 57U,
        start_menu_query_length == 0U ? "SEARCH APPS" : start_menu_query,
        1U,
        desktop_theme_is_light() ? 48U : 235U,
        desktop_theme_is_light() ? 65U : 245U,
        desktop_theme_is_light() ? 84U : 252U);

    static const char *const names[7] = {
        "FILES - MANAGE YOUR DATA",
        "WEB - NETWORK TEXT BROWSER",
        "SETTINGS - SYSTEM OVERVIEW",
        "TERMINAL - COMMAND LINE",
        "INSTALL - DISK INSTALL WIZARD",
        "STORE - GET APPS AND SERVICES",
        "MONITOR - LIVE SYSTEM HEALTH"
    };
    static const uint8_t accents[7][3] = {
        {45U, 177U, 202U}, {117U, 136U, 244U}, {82U, 198U, 155U},
        {217U, 164U, 83U}, {239U, 177U, 119U}, {117U, 136U, 244U},
        {73U, 191U, 184U}
    };
    size_t visible_row = 0U;
    for (size_t app = 0U; app < 7U; ++app) {
        if (!desktop_start_menu_app_matches(app)) continue;
        const uint64_t row_y = menu_y + 80U +
                               (uint64_t)visible_row * 33U;
        const bool selected = visible_row == start_menu_selection;
        const bool hovered = desktop_pointer_inside(
            menu_x + 8U, row_y, menu_width - 16U, 28U);
        const bool emphasized = selected || hovered;
        graphics_blend_round_rect(menu_x + 8U, row_y,
                           menu_width - 16U, 28U, 7U,
            emphasized ? desktop_accent_palette[desktop_settings.accent][0]
                       : (desktop_theme_is_light() ? 233U : 25U),
            emphasized ? desktop_accent_palette[desktop_settings.accent][1]
                       : (desktop_theme_is_light() ? 239U : 41U),
            emphasized ? desktop_accent_palette[desktop_settings.accent][2]
                       : (desktop_theme_is_light() ? 246U : 64U), 244U);
        graphics_fill_rect(menu_x + 16U, row_y + 7U,
                           14U, 14U, accents[app][0],
                           accents[app][1], accents[app][2]);
        graphics_draw_text(menu_x + 40U, row_y + 11U,
                           names[app], 1U,
                           desktop_theme_is_light() ? 42U : 225U,
                           desktop_theme_is_light() ? 58U : 238U,
                           desktop_theme_is_light() ? 77U : 249U);
        ++visible_row;
    }
    if (visible_row == 0U)
        graphics_draw_text(menu_x + 18U, menu_y + 101U,
                           "NO MATCHING APPS", 1U,
                           239U, 177U, 119U);
    graphics_draw_text(menu_x + 14U, menu_y + menu_height - 12U,
                       "TYPE TO SEARCH  UP/DOWN  ENTER OPEN  ESC", 1U,
                       desktop_theme_is_light() ? 91U : 140U,
                       desktop_theme_is_light() ? 111U : 170U,
                       desktop_theme_is_light() ? 137U : 195U);
}

static void desktop_monitor_update_cpu_load(
    const struct nexus_system_monitor_snapshot *snapshot) {
    if (snapshot == NULL || !snapshot->scheduler_valid ||
        !snapshot->scheduler.started) {
        desktop_monitor_has_cpu_sample = false;
        desktop_monitor_cpu_load_valid = false;
        return;
    }

    const uint64_t total_ticks = snapshot->scheduler.timer_ticks;
    const uint64_t busy_ticks = snapshot->scheduler.busy_ticks;
    desktop_monitor_cpu_load_valid = false;
    if (desktop_monitor_has_cpu_sample &&
        total_ticks >= desktop_monitor_previous_total_ticks &&
        busy_ticks >= desktop_monitor_previous_busy_ticks) {
        const uint64_t elapsed = total_ticks -
            desktop_monitor_previous_total_ticks;
        const uint64_t busy = busy_ticks -
            desktop_monitor_previous_busy_ticks;
        if (elapsed != 0U && busy <= elapsed &&
            busy <= UINT64_MAX / 100U) {
            desktop_monitor_cpu_load_percent =
                (uint8_t)((busy * 100U) / elapsed);
            if (desktop_monitor_cpu_load_percent > 100U)
                desktop_monitor_cpu_load_percent = 100U;
            desktop_monitor_cpu_load_valid = true;
        }
    }
    desktop_monitor_previous_total_ticks = total_ticks;
    desktop_monitor_previous_busy_ticks = busy_ticks;
    desktop_monitor_has_cpu_sample = true;
}

static void desktop_monitor_format_bytes(uint64_t bytes, char output[24]) {
    const char *unit = "B";
    uint64_t value = bytes;
    if (bytes >= (1024ULL * 1024ULL * 1024ULL * 1024ULL)) {
        value = bytes / (1024ULL * 1024ULL * 1024ULL * 1024ULL);
        unit = "TiB";
    } else if (bytes >= (1024ULL * 1024ULL * 1024ULL)) {
        value = bytes / (1024ULL * 1024ULL * 1024ULL);
        unit = "GiB";
    } else if (bytes >= (1024ULL * 1024ULL)) {
        value = bytes / (1024ULL * 1024ULL);
        unit = "MiB";
    } else if (bytes >= 1024ULL) {
        value = bytes / 1024ULL;
        unit = "KiB";
    }
    char number[21];
    format_u64(value, number);
    size_t used = 0U;
    while (number[used] != '\0' && used + 1U < 24U) {
        output[used] = number[used];
        ++used;
    }
    if (used + 1U < 24U) output[used++] = ' ';
    for (size_t i = 0U; unit[i] != '\0' && used + 1U < 24U; ++i)
        output[used++] = unit[i];
    output[used] = '\0';
}

static void desktop_monitor_format_ipv4(
    const uint8_t address[4], char output[16]) {
    size_t used = 0U;
    for (size_t octet = 0U; octet < 4U; ++octet) {
        char number[21];
        format_u64(address[octet], number);
        for (size_t i = 0U; number[i] != '\0' && used + 1U < 16U; ++i)
            output[used++] = number[i];
        if (octet != 3U && used + 1U < 16U) output[used++] = '.';
    }
    output[used] = '\0';
}

static void desktop_monitor_draw_card(uint64_t x, uint64_t y,
                                      uint64_t width, uint64_t height,
                                      const char *title) {
    const bool light = desktop_theme_is_light();
    const uint8_t background = light ? 235U : 24U;
    const uint8_t border = light ? 188U : 69U;
    graphics_blend_round_rect(x, y, width, height, 9U,
                              background, background, background, 246U);
    graphics_round_rect(x, y, width, height, 9U,
                        border, light ? 202U : 103U,
                        light ? 219U : 137U);
    desktop_draw_accent(x + 10U, y + 7U, 22U, 2U);
    graphics_draw_text(x + 12U, y + 15U, title, 1U,
                      light ? 68U : 142U,
                      light ? 83U : 174U,
                      light ? 104U : 199U);
}

static void desktop_monitor_draw(uint64_t x, uint64_t y,
                                 uint64_t panel_width) {
    struct nexus_system_monitor_snapshot snapshot;
    if (!nexus_system_monitor_collect(&snapshot)) {
        graphics_draw_text(x, y, "SYSTEM SNAPSHOT UNAVAILABLE", 1U,
                           239U, 177U, 119U);
        return;
    }

    desktop_monitor_update_cpu_load(&snapshot);
    const bool light = desktop_theme_is_light();
    const uint8_t primary_red = light ? 36U : 237U;
    const uint8_t primary_green = light ? 55U : 246U;
    const uint8_t primary_blue = light ? 79U : 255U;
    const uint8_t muted_red = light ? 91U : 165U;
    const uint8_t muted_green = light ? 111U : 194U;
    const uint8_t muted_blue = light ? 137U : 216U;
    const uint64_t available_width = panel_width > 64U
        ? panel_width - 64U : panel_width;
    const uint64_t gap = 12U;
    const uint64_t column_width = available_width > gap
        ? (available_width - gap) / 2U : available_width;

    graphics_draw_text_aa(x, y, "LIVE SYSTEM HEALTH", 114688U,
                          primary_red, primary_green, primary_blue);
    graphics_draw_text(x, y + 22U,
        "READ-ONLY KERNEL SNAPSHOT  /  AUTOMATIC REFRESH",
        1U, muted_red, muted_green, muted_blue);

    const uint64_t row1 = y + 47U;
    const uint64_t row2 = row1 + 113U;
    const uint64_t row3 = row2 + 113U;
    const uint64_t card_height = 101U;
    const uint64_t second_column = x + column_width + gap;

    desktop_monitor_draw_card(x, row1, column_width, card_height,
                              "CPU / PROCESSOR");
    desktop_monitor_draw_card(second_column, row1, column_width,
                              card_height, "PHYSICAL MEMORY");
    if (snapshot.cpu_valid) {
        const char *brand = snapshot.cpu.brand[0] != '\0'
            ? snapshot.cpu.brand : nexus_cpu_vendor_name();
        graphics_draw_text(x + 12U, row1 + 36U, brand, 1U,
                           primary_red, primary_green, primary_blue);
        char cpu_line[96] = "FAMILY ";
        char number[21];
        size_t used = 7U;
        format_u64(snapshot.cpu.family, number);
        for (size_t i = 0U; number[i] != '\0' && used + 1U < sizeof(cpu_line); ++i)
            cpu_line[used++] = number[i];
        cpu_line[used] = '\0';
        if (used + 7U < sizeof(cpu_line)) {
            const char model_text[] = " MODEL ";
            for (size_t i = 0U; model_text[i] != '\0'; ++i)
                cpu_line[used++] = model_text[i];
            format_u64(snapshot.cpu.model, number);
            for (size_t i = 0U; number[i] != '\0' && used + 1U < sizeof(cpu_line); ++i)
                cpu_line[used++] = number[i];
            cpu_line[used] = '\0';
        }
        graphics_draw_text(x + 12U, row1 + 57U, cpu_line, 1U,
                           muted_red, muted_green, muted_blue);
        char core_line[80] = "CORES ";
        format_u64(snapshot.cpu.physical_cores_per_package, number);
        used = 6U;
        for (size_t i = 0U; number[i] != '\0' && used + 1U < sizeof(core_line); ++i)
            core_line[used++] = number[i];
        const char threads[] = "  THREADS ";
        for (size_t i = 0U; threads[i] != '\0' && used + 1U < sizeof(core_line); ++i)
            core_line[used++] = threads[i];
        format_u64(snapshot.cpu.logical_processors_per_package, number);
        for (size_t i = 0U; number[i] != '\0' && used + 1U < sizeof(core_line); ++i)
            core_line[used++] = number[i];
        const char load_label[] = "  BSP LOAD ";
        for (size_t i = 0U; load_label[i] != '\0' &&
             used + 1U < sizeof(core_line); ++i)
            core_line[used++] = load_label[i];
        if (desktop_monitor_cpu_load_valid) {
            format_u64(desktop_monitor_cpu_load_percent, number);
            for (size_t i = 0U; number[i] != '\0' &&
                 used + 1U < sizeof(core_line); ++i)
                core_line[used++] = number[i];
            if (used + 1U < sizeof(core_line)) core_line[used++] = '%';
        } else {
            const char unavailable[] = "--";
            for (size_t i = 0U; unavailable[i] != '\0' &&
                 used + 1U < sizeof(core_line); ++i)
                core_line[used++] = unavailable[i];
            if (used + 1U < sizeof(core_line)) core_line[used++] = '%';
        }
        core_line[used] = '\0';
        graphics_draw_text(x + 12U, row1 + 78U, core_line, 1U,
                           muted_red, muted_green, muted_blue);
    } else {
        graphics_draw_text(x + 12U, row1 + 40U,
            "CPU IDENTIFICATION UNAVAILABLE", 1U, 239U, 177U, 119U);
    }

    if (snapshot.memory_valid) {
        char total[24], free_memory[24], dma_free[24];
        desktop_monitor_format_bytes(snapshot.memory.total_bytes, total);
        desktop_monitor_format_bytes(snapshot.memory.free_bytes, free_memory);
        desktop_monitor_format_bytes(snapshot.memory.dma32_free_bytes, dma_free);
        graphics_draw_text(second_column + 12U, row1 + 36U,
            total, 1U, primary_red, primary_green, primary_blue);
        graphics_draw_text(second_column + 12U, row1 + 57U,
            "FREE", 1U, muted_red, muted_green, muted_blue);
        graphics_draw_text(second_column + 58U, row1 + 57U,
            free_memory, 1U, primary_red, primary_green, primary_blue);
        graphics_draw_text(second_column + 12U, row1 + 78U,
            "DMA32 FREE", 1U, muted_red, muted_green, muted_blue);
        graphics_draw_text(second_column + 94U, row1 + 78U,
            dma_free, 1U, primary_red, primary_green, primary_blue);
    } else {
        graphics_draw_text(second_column + 12U, row1 + 40U,
            "MEMORY ACCOUNTING UNAVAILABLE", 1U, 239U, 177U, 119U);
    }

    desktop_monitor_draw_card(x, row2, column_width, card_height,
                              "NETWORK / CONNECTIVITY");
    desktop_monitor_draw_card(second_column, row2, column_width,
                              card_height, "DISPLAY / GRAPHICS");
    if (snapshot.network_valid && snapshot.network.interface_ready) {
        char network_line[64] = "INTERFACE ";
        size_t used = 10U;
        for (size_t i = 0U; snapshot.network.interface_name[i] != '\0' &&
             used + 1U < sizeof(network_line); ++i)
            network_line[used++] = snapshot.network.interface_name[i];
        network_line[used] = '\0';
        graphics_draw_text(x + 12U, row2 + 36U, network_line, 1U,
            primary_red, primary_green, primary_blue);
        graphics_draw_text(x + 12U, row2 + 57U,
            snapshot.network.link_up ? "LINK UP" : "LINK DOWN",
            1U, snapshot.network.link_up ? 108U : 239U,
            snapshot.network.link_up ? 216U : 177U,
            snapshot.network.link_up ? 229U : 119U);
        if (snapshot.network.ipv4_configured) {
            char address[16];
            desktop_monitor_format_ipv4(snapshot.network.ipv4, address);
            graphics_draw_text(x + 105U, row2 + 57U,
                address, 1U, muted_red, muted_green, muted_blue);
        } else {
            graphics_draw_text(x + 105U, row2 + 57U,
                "NO IPv4 LEASE", 1U, 239U, 177U, 119U);
        }
        char adapters[40] = "NETWORK ADAPTERS ";
        char number[21];
        format_u64(snapshot.network_adapter_count, number);
        used = 17U;
        for (size_t i = 0U; number[i] != '\0' && used + 1U < sizeof(adapters); ++i)
            adapters[used++] = number[i];
        adapters[used] = '\0';
        graphics_draw_text(x + 12U, row2 + 78U, adapters, 1U,
            muted_red, muted_green, muted_blue);
    } else {
        graphics_draw_text(x + 12U, row2 + 43U,
            "NO ACTIVE NETWORK INTERFACE", 1U, 239U, 177U, 119U);
    }

    if (snapshot.display_valid) {
        char resolution[64], number[21];
        format_u64(snapshot.display_width, number);
        size_t used = 0U;
        for (size_t i = 0U; number[i] != '\0' && used + 1U < sizeof(resolution); ++i)
            resolution[used++] = number[i];
        if (used + 1U < sizeof(resolution)) resolution[used++] = 'x';
        format_u64(snapshot.display_height, number);
        for (size_t i = 0U; number[i] != '\0' && used + 1U < sizeof(resolution); ++i)
            resolution[used++] = number[i];
        resolution[used] = '\0';
        graphics_draw_text(second_column + 12U, row2 + 36U,
            resolution, 1U, primary_red, primary_green, primary_blue);
        char output_line[72] = "OUTPUTS ";
        format_u64(snapshot.connected_monitor_count, number);
        used = 8U;
        for (size_t i = 0U; number[i] != '\0' && used + 1U < sizeof(output_line); ++i)
            output_line[used++] = number[i];
        const char refresh[] = "  REFRESH HZ ";
        for (size_t i = 0U; refresh[i] != '\0' && used + 1U < sizeof(output_line); ++i)
            output_line[used++] = refresh[i];
        format_u64(snapshot.display_refresh_hz, number);
        for (size_t i = 0U; number[i] != '\0' && used + 1U < sizeof(output_line); ++i)
            output_line[used++] = number[i];
        output_line[used] = '\0';
        graphics_draw_text(second_column + 12U, row2 + 57U,
            output_line, 1U, muted_red, muted_green, muted_blue);
    } else {
        graphics_draw_text(second_column + 12U, row2 + 36U,
            "DISPLAY MODE UNKNOWN", 1U, 239U, 177U, 119U);
    }
    const char *gpu_status = snapshot.gpu_valid &&
        snapshot.gpu.desktop_renderer_initialized
            ? (snapshot.gpu.desktop_readback_verified
                ? "VIRGL TEXTURE READBACK VERIFIED"
                : "VIRGL DRAW NOT VERIFIED")
            : "NO ACTIVE 3D COMPOSITOR";
    graphics_draw_text(second_column + 12U, row2 + 78U,
        gpu_status, 1U, snapshot.gpu_valid &&
            snapshot.gpu.desktop_renderer_initialized &&
            snapshot.gpu.desktop_readback_verified ? 108U : muted_red,
        snapshot.gpu_valid && snapshot.gpu.desktop_renderer_initialized &&
            snapshot.gpu.desktop_readback_verified ? 216U : muted_green,
        snapshot.gpu_valid && snapshot.gpu.desktop_renderer_initialized &&
            snapshot.gpu.desktop_readback_verified ? 229U : muted_blue);

    desktop_monitor_draw_card(x, row3, column_width, 150U,
                              "STORAGE / DISCOVERED VOLUMES");
    desktop_monitor_draw_card(second_column, row3, column_width,
                              150U, "DRIVERS / SERVICES / PROCESSES");
    if (snapshot.disk_count == 0U) {
        graphics_draw_text(x + 12U, row3 + 40U,
            "NO REGISTERED BLOCK DEVICES", 1U, muted_red, muted_green, muted_blue);
    } else {
        for (size_t i = 0U; i < snapshot.disk_count && i < 4U; ++i) {
            char size_text[24];
            desktop_monitor_format_bytes(snapshot.disks[i].capacity_bytes,
                                         size_text);
            graphics_draw_text(x + 12U, row3 + 34U + i * 20U,
                snapshot.disks[i].name, 1U,
                primary_red, primary_green, primary_blue);
            graphics_draw_text(x + 110U, row3 + 34U + i * 20U,
                size_text, 1U, muted_red, muted_green, muted_blue);
        }
    }
    if (snapshot.nvme_health_valid) {
        const struct nexus_nvme_health_info *health =
            &snapshot.nvme_health;
        char health_line[96] = "NVME ";
        char number[21];
        size_t used = 5U;
        if (health->temperature_valid) {
            const char temperature_label[] = "TEMP ";
            for (size_t i = 0U; temperature_label[i] != '\0' &&
                 used + 1U < sizeof(health_line); ++i)
                health_line[used++] = temperature_label[i];
            if (health->temperature_celsius < 0 &&
                used + 1U < sizeof(health_line))
                health_line[used++] = '-';
            format_u64((uint64_t)(health->temperature_celsius < 0
                ? -(int64_t)health->temperature_celsius
                : health->temperature_celsius), number);
            for (size_t i = 0U; number[i] != '\0' &&
                 used + 1U < sizeof(health_line); ++i)
                health_line[used++] = number[i];
            if (used + 1U < sizeof(health_line))
                health_line[used++] = 'C';
        }
        if (health->spare_valid) {
            const char spare_label[] = "  SPARE ";
            for (size_t i = 0U; spare_label[i] != '\0' &&
                 used + 1U < sizeof(health_line); ++i)
                health_line[used++] = spare_label[i];
            format_u64(health->available_spare_percent, number);
            for (size_t i = 0U; number[i] != '\0' &&
                 used + 1U < sizeof(health_line); ++i)
                health_line[used++] = number[i];
            if (used + 1U < sizeof(health_line))
                health_line[used++] = '%';
        }
        const char wear_label[] = "  USED ";
        for (size_t i = 0U; wear_label[i] != '\0' &&
             used + 1U < sizeof(health_line); ++i)
            health_line[used++] = wear_label[i];
        format_u64(health->percentage_used, number);
        for (size_t i = 0U; number[i] != '\0' &&
             used + 1U < sizeof(health_line); ++i)
            health_line[used++] = number[i];
        if (used + 1U < sizeof(health_line))
            health_line[used++] = '%';
        health_line[used] = '\0';
        graphics_draw_text(x + 12U, row3 + 113U, health_line, 1U,
            health->critical_warning == 0U ? primary_red : 239U,
            health->critical_warning == 0U ? primary_green : 177U,
            health->critical_warning == 0U ? primary_blue : 119U);

        char health_detail[96] = "HOURS ";
        used = 6U;
        format_u64(health->power_on_hours_low, number);
        for (size_t i = 0U; number[i] != '\0' &&
             used + 1U < sizeof(health_detail); ++i)
            health_detail[used++] = number[i];
        const char unsafe_label[] = "  UNSAFE ";
        for (size_t i = 0U; unsafe_label[i] != '\0' &&
             used + 1U < sizeof(health_detail); ++i)
            health_detail[used++] = unsafe_label[i];
        format_u64(health->unsafe_shutdowns_low, number);
        for (size_t i = 0U; number[i] != '\0' &&
             used + 1U < sizeof(health_detail); ++i)
            health_detail[used++] = number[i];
        const char errors_label[] = "  ERRORS ";
        for (size_t i = 0U; errors_label[i] != '\0' &&
             used + 1U < sizeof(health_detail); ++i)
            health_detail[used++] = errors_label[i];
        format_u64(health->media_errors_low, number);
        for (size_t i = 0U; number[i] != '\0' &&
             used + 1U < sizeof(health_detail); ++i)
            health_detail[used++] = number[i];
        if (health->critical_warning != 0U) {
            const char warning_label[] = "  WARN ";
            for (size_t i = 0U; warning_label[i] != '\0' &&
                 used + 1U < sizeof(health_detail); ++i)
                health_detail[used++] = warning_label[i];
            format_u64(health->critical_warning, number);
            for (size_t i = 0U; number[i] != '\0' &&
                 used + 1U < sizeof(health_detail); ++i)
                health_detail[used++] = number[i];
        }
        health_detail[used] = '\0';
        graphics_draw_text(x + 12U, row3 + 130U, health_detail, 1U,
            muted_red, muted_green, muted_blue);
    } else {
        graphics_draw_text(x + 12U, row3 + 113U,
            "NVME SMART HEALTH UNAVAILABLE",
            1U, muted_red, muted_green, muted_blue);
    }

    char driver_line[80] = "DRIVERS ";
    char number[21];
    size_t used = 8U;
    format_u64(snapshot.loaded_driver_count, number);
    for (size_t i = 0U; number[i] != '\0' && used + 1U < sizeof(driver_line); ++i)
        driver_line[used++] = number[i];
    const char of[] = "/";
    for (size_t i = 0U; of[i] != '\0' && used + 1U < sizeof(driver_line); ++i)
        driver_line[used++] = of[i];
    format_u64(snapshot.driver_count, number);
    for (size_t i = 0U; number[i] != '\0' && used + 1U < sizeof(driver_line); ++i)
        driver_line[used++] = number[i];
    driver_line[used] = '\0';
    graphics_draw_text(second_column + 12U, row3 + 34U,
        driver_line, 1U, primary_red, primary_green, primary_blue);

    char service_line[96] = "SERVICES RUNNING ";
    used = 17U;
    format_u64(snapshot.running_service_count, number);
    for (size_t i = 0U; number[i] != '\0' && used + 1U < sizeof(service_line); ++i)
        service_line[used++] = number[i];
    const char failed_text[] = "  FAILED ";
    for (size_t i = 0U; failed_text[i] != '\0' &&
         used + 1U < sizeof(service_line); ++i)
        service_line[used++] = failed_text[i];
    format_u64(snapshot.failed_service_count, number);
    for (size_t i = 0U; number[i] != '\0' && used + 1U < sizeof(service_line); ++i)
        service_line[used++] = number[i];
    service_line[used] = '\0';
    graphics_draw_text(second_column + 12U, row3 + 55U,
        service_line, 1U, muted_red, muted_green, muted_blue);

    char process_line[96] = "NATIVE PROCESSES ";
    used = 17U;
    format_u64(snapshot.process_count, number);
    for (size_t i = 0U; number[i] != '\0' && used + 1U < sizeof(process_line); ++i)
        process_line[used++] = number[i];
    const char contexts[] = "  THREADS ";
    for (size_t i = 0U; contexts[i] != '\0' &&
         used + 1U < sizeof(process_line); ++i)
        process_line[used++] = contexts[i];
    format_u64(snapshot.scheduler_valid
        ? snapshot.scheduler.context_count : 0U, number);
    for (size_t i = 0U; number[i] != '\0' && used + 1U < sizeof(process_line); ++i)
        process_line[used++] = number[i];
    process_line[used] = '\0';
    graphics_draw_text(second_column + 12U, row3 + 76U,
        process_line, 1U, muted_red, muted_green, muted_blue);
    if (snapshot.process_count != 0U) {
        graphics_draw_text(second_column + 12U, row3 + 97U,
            snapshot.processes[0].name, 1U,
            primary_red, primary_green, primary_blue);
        if (snapshot.process_count > 1U)
            graphics_draw_text(second_column + 150U, row3 + 97U,
                snapshot.processes[1].name, 1U,
                primary_red, primary_green, primary_blue);
        char runtime_line[96] = "CPU TICKS ";
        used = 10U;
        format_u64(snapshot.processes[0].cpu_time_ticks, number);
        for (size_t i = 0U; number[i] != '\0' &&
             used + 1U < sizeof(runtime_line); ++i)
            runtime_line[used++] = number[i];
        const char wall_label[] = " / WALL ";
        for (size_t i = 0U; wall_label[i] != '\0' &&
             used + 1U < sizeof(runtime_line); ++i)
            runtime_line[used++] = wall_label[i];
        format_u64(snapshot.processes[0].wall_time_ticks, number);
        for (size_t i = 0U; number[i] != '\0' &&
             used + 1U < sizeof(runtime_line); ++i)
            runtime_line[used++] = number[i];
        char mapped_bytes[24];
        desktop_monitor_format_bytes(
            snapshot.processes[0].peak_user_mapped_bytes, mapped_bytes);
        const char mapped_label[] = " / MAP ";
        for (size_t i = 0U; mapped_label[i] != '\0' &&
             used + 1U < sizeof(runtime_line); ++i)
            runtime_line[used++] = mapped_label[i];
        for (size_t i = 0U; mapped_bytes[i] != '\0' &&
             used + 1U < sizeof(runtime_line); ++i)
            runtime_line[used++] = mapped_bytes[i];
        runtime_line[used] = '\0';
        graphics_draw_text(second_column + 12U, row3 + 118U,
            runtime_line, 1U, muted_red, muted_green, muted_blue);
    } else {
        graphics_draw_text(second_column + 12U, row3 + 97U,
            "NO RETAINED PROCESSES", 1U, muted_red, muted_green, muted_blue);
    }

    graphics_draw_text(x, row3 + 156U,
        "F6 OPEN  /  ESC HOME  /  SNAPSHOT IS READ-ONLY",
        1U, muted_red, muted_green, muted_blue);
}

static void desktop_compose_shell(void) {
    /* A complete repaint replaces the pixels beneath the previous cursor. */
    desktop_cursor_save_valid = false;
    desktop_bluetooth_refresh_cache();
    const uint64_t width = screen_width;
    const uint64_t height = screen_height;
    const uint64_t top_bar = clamp_min(height / 16U, 34U);
    const uint64_t bottom_bar = clamp_min(height / 11U, 48U);

    if (installer_session_mode) {
        /* The dedicated installer uses one smooth, single-pass gradient. */
        graphics_fill_gradient(0U, 0U, width, height,
            5U, 11U, 24U, 8U, 17U, 34U,
            10U, 21U, 46U, 14U, 29U, 56U);
        uint64_t radius = height / 3U;
        if (radius > 240U) radius = 240U;
        graphics_blend_circle(width * 4U / 5U, height / 4U,
            (uint32_t)radius, 45U, 177U, 202U, 30U);
        graphics_blend_circle(width / 5U, height * 4U / 5U,
            (uint32_t)(radius / 2U), 117U, 136U, 244U, 20U);
    } else {
        /* Four-corner interpolation replaces several overlapping full-screen
         * fills with one high-quality software pass on the active display surface.
         */
        static const uint8_t dark_wallpapers[NEXUS_SETTINGS_WALLPAPER_COUNT][12] = {
            {5U, 11U, 25U, 12U, 35U, 63U, 13U, 29U, 59U, 14U, 38U, 68U},
            {4U, 20U, 43U, 6U, 61U, 89U, 8U, 42U, 75U, 13U, 72U, 108U},
            {6U, 24U, 27U, 15U, 62U, 54U, 11U, 46U, 42U, 23U, 82U, 65U},
            {28U, 13U, 39U, 89U, 38U, 61U, 46U, 24U, 53U, 115U, 55U, 63U}
        };
        static const uint8_t light_wallpapers[NEXUS_SETTINGS_WALLPAPER_COUNT][12] = {
            {244U, 247U, 252U, 230U, 238U, 247U, 232U, 237U, 245U, 220U, 229U, 241U},
            {235U, 246U, 252U, 209U, 236U, 246U, 217U, 241U, 249U, 197U, 229U, 245U},
            {240U, 248U, 242U, 220U, 241U, 220U, 224U, 243U, 231U, 207U, 235U, 218U},
            {252U, 242U, 235U, 245U, 222U, 216U, 249U, 231U, 226U, 237U, 207U, 210U}
        };
        const uint8_t *wallpaper = desktop_theme_is_light()
            ? light_wallpapers[desktop_settings.wallpaper]
            : dark_wallpapers[desktop_settings.wallpaper];
        if (desktop_settings.high_contrast) {
            if (desktop_theme_is_light()) {
                graphics_fill_gradient(0U, 0U, width, height,
                    255U, 255U, 255U, 238U, 238U, 238U,
                    238U, 238U, 238U, 220U, 220U, 220U);
            } else {
                graphics_fill_gradient(0U, 0U, width, height,
                    0U, 0U, 0U, 12U, 12U, 12U,
                    12U, 12U, 12U, 24U, 24U, 24U);
            }
        } else {
            graphics_fill_gradient(0U, 0U, width, height,
                wallpaper[0], wallpaper[1], wallpaper[2],
                wallpaper[3], wallpaper[4], wallpaper[5],
                wallpaper[6], wallpaper[7], wallpaper[8],
                wallpaper[9], wallpaper[10], wallpaper[11]);
        }
        /* Layered accent glows add depth without repeated full-screen fills. */
        /* Subtle layered accent glows add depth while remaining software-rendered. */
        uint64_t glow_radius = height / 4U;
        if (glow_radius > 220U) glow_radius = 220U;
        if (glow_radius < 32U) glow_radius = 32U;
        graphics_blend_circle(width * 4U / 5U, height / 3U,
            (uint32_t)glow_radius,
            desktop_accent_palette[desktop_settings.accent][0],
            desktop_accent_palette[desktop_settings.accent][1],
            desktop_accent_palette[desktop_settings.accent][2],
            desktop_theme_is_light() ? 22U : 38U);
        graphics_blend_circle(width * 3U / 5U, height * 2U / 3U,
            (uint32_t)(glow_radius / 2U),
            117U, 136U, 244U, desktop_theme_is_light() ? 16U : 28U);
        for (uint64_t band = 0U; band < 5U; ++band) {
            const uint64_t x = width / 2U + band * (width / 14U);
            if (x < width)
                graphics_fill_rect(x, top_bar, 1U, height - top_bar,
                                   14U, (uint8_t)(42U + band * 3U),
                                   (uint8_t)(70U + band * 4U));
        }
        graphics_fill_rect(0U, 0U, width, top_bar,
            desktop_theme_is_light() ? 239U : 10U,
            desktop_theme_is_light() ? 243U : 17U,
            desktop_theme_is_light() ? 249U : 33U);
        desktop_draw_accent(0U, top_bar - 2U, width, 2U);
        desktop_draw_accent(16U, 7U, 28U, top_bar - 14U);
        graphics_draw_text(25U, top_bar / 2U - 4U, "N", 1U, 7U, 23U, 39U);
        graphics_draw_text(54U, top_bar / 2U - 4U,
                           "NEXUS  /  YOUR WORKSPACE", 1U,
            desktop_theme_is_light() ? 39U : 232U,
            desktop_theme_is_light() ? 57U : 243U,
            desktop_theme_is_light() ? 79U : 252U);
        char top_uptime[21];
        format_u64(timer_ticks() / 100U, top_uptime);
        graphics_draw_text(width > 170U ? width - 154U : 8U,
                           top_bar / 2U - 4U, "RUNNING", 1U,
                           desktop_theme_is_light() ? 34U : 112U,
                           desktop_theme_is_light() ? 133U : 222U,
                           desktop_theme_is_light() ? 91U : 190U);
        graphics_draw_text(width > 102U ? width - 88U : 8U,
                           top_bar / 2U - 4U, top_uptime, 1U,
                           desktop_theme_is_light() ? 77U : 166U,
                           desktop_theme_is_light() ? 94U : 194U,
                           desktop_theme_is_light() ? 119U : 216U);
    }

    uint64_t panel_width = width * 3U / 4U;
    uint64_t panel_height = active_view == DESKTOP_HOME
        ? height * 53U / 100U : 512U;
    uint64_t panel_x = 0U;
    uint64_t panel_y = 0U;
    if (installer_session_mode || active_view != DESKTOP_HOME) {
        const struct desktop_window_rect bounds = desktop_window_bounds();
        panel_x = bounds.x;
        panel_y = bounds.y;
        panel_width = bounds.width;
        panel_height = bounds.height;
    } else {
        if (panel_width > 920U) panel_width = 920U;
        if (panel_height > 512U) panel_height = 512U;
        if (panel_width > width - 16U) panel_width = width - 16U;
        if (panel_height > height - top_bar - bottom_bar - 16U)
            panel_height = height - top_bar - bottom_bar - 16U;
        panel_x = (width - panel_width) / 2U;
        panel_y = top_bar +
            (height - top_bar - bottom_bar - panel_height) / 2U;
    }

    const uint8_t panel_background = desktop_settings.high_contrast
        ? (desktop_theme_is_light() ? 255U : 0U)
        : (desktop_theme_is_light() ? 245U : 17U);
    const uint8_t panel_border = desktop_settings.high_contrast
        ? (desktop_theme_is_light() ? 0U : 255U)
        : (desktop_theme_is_light() ? 164U : 61U);
    const uint8_t panel_header = desktop_settings.high_contrast
        ? (desktop_theme_is_light() ? 238U : 8U)
        : (desktop_theme_is_light() ? 220U : 25U);
    graphics_fill_rect(panel_x + 6U, panel_y + 8U, panel_width,
                       panel_height,
                       desktop_settings.high_contrast ? 0U : 1U,
                       desktop_settings.high_contrast ? 0U : 4U,
                       desktop_settings.high_contrast ? 0U : 13U);
    graphics_blend_round_rect(panel_x, panel_y, panel_width, panel_height,
        12U, panel_background, panel_background, panel_background,
        desktop_settings.high_contrast ? 255U : 242U);
    graphics_round_rect(panel_x, panel_y, panel_width, panel_height, 12U,
        panel_border,
        desktop_settings.high_contrast ? panel_border
            : (desktop_theme_is_light() ? 183U : 99U),
        desktop_settings.high_contrast ? panel_border
            : (desktop_theme_is_light() ? 205U : 133U));
    graphics_round_rect(panel_x, panel_y, panel_width, 40U, 12U,
        panel_header, panel_header, panel_header);
    graphics_fill_rect(panel_x, panel_y + 12U, panel_width, 28U,
        panel_header, panel_header, panel_header);
    desktop_draw_accent(panel_x, panel_y + 39U, panel_width, 1U);
    desktop_draw_accent(panel_x + 9U, panel_y + 12U, 16U, 16U);

    const char *window_title = "NEXUS DESKTOP";
    if (active_view == DESKTOP_FILES) window_title = "FILES";
    if (active_view == DESKTOP_BROWSER) window_title = "NEXUS BROWSER";
    if (active_view == DESKTOP_SETTINGS) window_title = "SETTINGS";
    if (active_view == DESKTOP_TERMINAL) window_title = "NEXUS TERMINAL";
    if (active_view == DESKTOP_INSTALLER) window_title = "NEXUS OS INSTALLER";
    if (active_view == DESKTOP_STORE) window_title = "NEXUS APP STORE";
    if (active_view == DESKTOP_MONITOR) window_title = "SYSTEM MONITOR";
    graphics_draw_text_aa(panel_x + 33U, panel_y + 15U, window_title,
                           98304U,
                       desktop_settings.high_contrast
                           ? (desktop_theme_is_light() ? 0U : 255U)
                           : (desktop_theme_is_light() ? 41U : 234U),
                       desktop_settings.high_contrast
                           ? (desktop_theme_is_light() ? 0U : 255U)
                           : (desktop_theme_is_light() ? 59U : 244U),
                       desktop_settings.high_contrast
                           ? (desktop_theme_is_light() ? 0U : 255U)
                           : (desktop_theme_is_light() ? 80U : 252U));
    /* Custom window controls; close is wired to the shell input handler. */
    if (!installer_session_mode) {
        const uint64_t controls_x = panel_x + panel_width - 66U;
        graphics_fill_rect(controls_x, panel_y + 12U, 14U, 12U,
                           49U, 69U, 91U);
        graphics_draw_text(controls_x + 4U, panel_y + 15U, "-", 1U,
                           229U, 239U, 248U);
        graphics_fill_rect(controls_x + 22U, panel_y + 12U, 14U, 12U,
                           49U, 69U, 91U);
        graphics_draw_rect(controls_x + 26U, panel_y + 15U, 6U, 6U,
                           207U, 224U, 239U);
        graphics_fill_rect(controls_x + 44U, panel_y + 12U, 14U, 12U,
                           177U, 67U, 80U);
        graphics_draw_text(controls_x + 47U, panel_y + 16U, "X", 1U,
                           255U, 239U, 241U);
    }

    const uint64_t text_x = panel_x + 32U;
    const uint64_t text_y = panel_y +
        (active_view == DESKTOP_INSTALLER ? 48U :
         (active_view == DESKTOP_SETTINGS ? 60U : 82U));
    if (active_view == DESKTOP_HOME) {
        graphics_draw_text_aa(text_x, text_y, "YOUR NEXUS WORKSPACE",
                               163840U, 241U, 248U, 255U);
        graphics_draw_text(text_x + 2U, text_y + 30U,
                           "A CUSTOM DESKTOP. YOUR TOOLS. YOUR FILES.",
                           1U, 111U, 207U, 231U);

        const uint64_t tile_y = text_y + 76U;
        uint64_t tile_width = (panel_width - 106U) / 6U;
        if (tile_width > 190U) tile_width = 190U;
        static const char *const labels[6] = {
            "FILES", "WEB", "SETTINGS", "TERMINAL", "INSTALL", "MONITOR"
        };
        static const uint8_t accent[6][3] = {
            {45U, 177U, 202U}, {117U, 136U, 244U},
            {82U, 198U, 155U}, {217U, 164U, 83U},
            {239U, 177U, 119U}, {73U, 191U, 184U}
        };
        for (uint32_t i = 0U; i < 6U; ++i) {
            const uint64_t tile_x = panel_x + 28U +
                                    (uint64_t)i * (tile_width + 10U);
            graphics_blend_round_rect(tile_x, tile_y, tile_width, 74U, 10U,
                desktop_theme_is_light() ? 228U : 24U,
                desktop_theme_is_light() ? 236U : 41U,
                desktop_theme_is_light() ? 246U : 65U, 244U);
            graphics_round_rect(tile_x, tile_y, tile_width, 74U, 10U,
                desktop_theme_is_light() ? 175U : 58U,
                desktop_theme_is_light() ? 192U : 91U,
                desktop_theme_is_light() ? 210U : 121U);
            graphics_fill_rect(tile_x, tile_y, 4U, 74U,
                               accent[i][0], accent[i][1], accent[i][2]);
            graphics_fill_rect(tile_x + 13U, tile_y + 12U, 25U, 25U,
                               accent[i][0], accent[i][1], accent[i][2]);
            graphics_draw_text(tile_x + 20U, tile_y + 21U, "N", 1U,
                               8U, 25U, 43U);
            graphics_draw_text(tile_x + 13U, tile_y + 51U, labels[i],
                               1U,
                desktop_theme_is_light() ? 41U : 235U,
                desktop_theme_is_light() ? 59U : 245U,
                desktop_theme_is_light() ? 79U : 252U);
        }

        graphics_draw_text(text_x, text_y + (panel_height < 360U ? 146U : 164U), "AT A GLANCE",
                           1U, 133U, 164U, 190U);
        const uint64_t card_gap = 10U;
        const uint64_t card_width = (panel_width - 84U) / 3U;
        const uint64_t card_y = text_y + (panel_height < 360U ? 163U : 181U);
        const uint64_t card_h = panel_height < 360U ? 44U : 54U;
        const char *card_labels[3] = {"FREE MEMORY", "UPTIME", "STORAGE"};
        char free_mem[21], uptime[21];
        format_u64(memory_free_bytes() / (1024U * 1024U), free_mem);
        format_u64(timer_ticks() / 100U, uptime);
        char memory_value[40] = "";
        size_t memory_pos = 0U;
        while (free_mem[memory_pos] != '\0' &&
               memory_pos < sizeof(memory_value) - 1U) {
            memory_value[memory_pos] = free_mem[memory_pos];
            ++memory_pos;
        }
        const char *memory_suffix = " MiB FREE";
        for (size_t n = 0U; memory_suffix[n] != '\0' &&
             memory_pos < sizeof(memory_value) - 1U; ++n) {
            memory_value[memory_pos++] = memory_suffix[n];
        }
        memory_value[memory_pos] = '\0';

        char uptime_value[40] = "";
        size_t uptime_pos = 0U;
        while (uptime[uptime_pos] != '\0' &&
               uptime_pos < sizeof(uptime_value) - 1U) {
            uptime_value[uptime_pos] = uptime[uptime_pos];
            ++uptime_pos;
        }
        const char *seconds_suffix = "s";
        for (size_t n = 0U; seconds_suffix[n] != '\0' &&
             uptime_pos < sizeof(uptime_value) - 1U; ++n) {
            uptime_value[uptime_pos++] = seconds_suffix[n];
        }
        uptime_value[uptime_pos] = '\0';
        static const uint8_t card_accent[3][3] = {
            {45U, 177U, 202U}, {117U, 136U, 244U}, {82U, 198U, 155U}
        };
        for (size_t i = 0U; i < 3U; ++i) {
            const uint64_t card_x = panel_x + 28U +
                                    (uint64_t)i * (card_width + card_gap);
            graphics_fill_rect(card_x, card_y, card_width, card_h,
                desktop_theme_is_light() ? 232U : 22U,
                desktop_theme_is_light() ? 239U : 38U,
                desktop_theme_is_light() ? 247U : 60U);
            graphics_draw_rect(card_x, card_y, card_width, card_h,
                desktop_theme_is_light() ? 177U : 50U,
                desktop_theme_is_light() ? 193U : 79U,
                desktop_theme_is_light() ? 211U : 107U);
            graphics_fill_rect(card_x, card_y, 3U, card_h,
                               card_accent[i][0], card_accent[i][1],
                               card_accent[i][2]);
            graphics_draw_text(card_x + 11U, card_y + 13U,
                               card_labels[i], 1U,
                desktop_theme_is_light() ? 91U : 148U,
                desktop_theme_is_light() ? 109U : 177U,
                desktop_theme_is_light() ? 132U : 198U);
            if (i == 0U) {
                graphics_draw_text(card_x + 11U, card_y + 34U,
                                   memory_value, 1U,
                desktop_theme_is_light() ? 41U : 233U,
                desktop_theme_is_light() ? 59U : 244U,
                desktop_theme_is_light() ? 80U : 252U);
            } else if (i == 1U) {
                graphics_draw_text(card_x + 11U, card_y + 34U,
                                   uptime_value, 1U,
                desktop_theme_is_light() ? 41U : 233U,
                desktop_theme_is_light() ? 59U : 244U,
                desktop_theme_is_light() ? 80U : 252U);
            } else {
                const char *storage_label =
                    vfs_nxfs_mounted() && vfs_nxfs_writable()
                        ? "NXFS READY"
                        : (vfs_root_mounted() ? "MOUNTED" : "RAM ONLY");
                graphics_draw_text(card_x + 11U, card_y + 34U,
                                   storage_label, 1U,
                desktop_theme_is_light() ? 41U : 233U,
                desktop_theme_is_light() ? 59U : 244U,
                desktop_theme_is_light() ? 80U : 252U);
            }
        }
        graphics_draw_text(text_x, panel_y + panel_height - 16U,
                           "F1 FILES   F2 WEB   F3 SETTINGS   F4 TERMINAL   F5 INSTALL   F7 STORE",
                           1U, 151U, 178U, 201U);
    } else if (active_view == DESKTOP_INSTALLER) {
        uint64_t installer_card_height = panel_height > 72U
            ? panel_height - 72U : 1U;
        if (installer_card_height > 440U) installer_card_height = 440U;
        graphics_blend_round_rect(text_x - 16U, text_y - 10U,
            550U, installer_card_height, 14U, 20U, 36U, 57U, 238U);
        graphics_round_rect(text_x - 16U, text_y - 10U,
            550U, installer_card_height, 14U, 65U, 91U, 119U);
        graphics_fill_rect(text_x - 16U, text_y + 4U, 3U,
            installer_card_height > 28U ? installer_card_height - 28U : 1U,
            45U, 177U, 202U);
        if (installer_ui_state == INSTALLER_UI_SELECT) {
            graphics_draw_text_aa(text_x, text_y,
                "INSTALL NEXUS - CHOOSE A DRIVE", 98304U,
                245U, 250U, 255U);
            const size_t device_count = blockdev_count();
            graphics_draw_text(text_x, text_y + 28U,
                device_count == 0U
                    ? "No supported storage drives were detected."
                    : "Scroll or use Page Up / Page Down to browse drives.",
                1U, 121U, 208U, 228U);
            char drive_counter[48] = {0};
            size_t counter_length = 0U;
            if (device_count == 0U) {
                hardware_append_text(drive_counter, sizeof(drive_counter),
                                     &counter_length, "NO DRIVES");
            } else {
                char selected_number[21], total_number[21];
                format_u64(installer_selected_device + 1U, selected_number);
                format_u64(device_count, total_number);
                hardware_append_text(drive_counter, sizeof(drive_counter),
                                     &counter_length, "DRIVE ");
                hardware_append_text(drive_counter, sizeof(drive_counter),
                                     &counter_length, selected_number);
                hardware_append_text(drive_counter, sizeof(drive_counter),
                                     &counter_length, " OF ");
                hardware_append_text(drive_counter, sizeof(drive_counter),
                                     &counter_length, total_number);
            }
            graphics_blend_round_rect(text_x + 386U, text_y + 22U,
                134U, 20U, 6U, 25U, 78U, 98U, 242U);
            graphics_draw_text(text_x + 394U, text_y + 29U,
                drive_counter, 1U, 214U, 244U, 252U);
            if (device_count == 0U) {
                graphics_draw_text(text_x, text_y + 88U,
                                   "NO SUPPORTED STORAGE DEVICES DETECTED",
                                   1U, 239U, 177U, 119U);
                graphics_draw_text(text_x, text_y + 118U,
                                   "Connect an internal SSD or supported USB drive.",
                                   1U, 170U, 191U, 211U);
            } else {
                const struct nexus_block_device *device =
                    blockdev_at(installer_selected_device);
                graphics_fill_rect(text_x, text_y + 48U, 520U, 28U,
                                    16U, 31U, 49U);
                const bool drive_hovered = desktop_pointer_inside(
                    text_x, text_y + 48U, 520U, 28U);
                graphics_draw_rect(text_x, text_y + 48U, 520U, 28U,
                                   (installer_drive_dropdown_open || drive_hovered)
                                       ? 119U : 67U,
                                   (installer_drive_dropdown_open || drive_hovered)
                                       ? 229U : 105U,
                                   (installer_drive_dropdown_open || drive_hovered)
                                       ? 211U : 139U);
                graphics_draw_text(text_x + 10U, text_y + 58U,
                                   device != NULL ? device->name : "NO DRIVE",
                                   1U, 119U, 229U, 211U);
                graphics_draw_text(text_x + 142U, text_y + 58U,
                                   device != NULL ? installer_transport_short_label(device)
                                                  : "No supported device",
                                   1U, 203U, 217U, 230U);
                graphics_draw_text(text_x + 494U, text_y + 58U,
                                   installer_drive_dropdown_open ? "^" : "v",
                                   1U, 119U, 229U, 211U);
                if (device != NULL) {
                    char disk_summary[96];
                    installer_build_disk_content_summary(disk_summary);
                    graphics_draw_text(text_x, text_y + 132U,
                        disk_summary, 1U,
                        installer_disk_inventory.has_existing_data
                            ? 239U : 170U,
                        installer_disk_inventory.has_existing_data
                            ? 207U : 225U,
                        installer_disk_inventory.has_existing_data
                            ? 155U : 190U);
                    graphics_draw_text(text_x, text_y + 76U,
                                       device->model, 1U, 170U, 225U, 190U);
                    graphics_draw_text(text_x, text_y + 94U,
                                       device->stable_id, 1U, 170U, 191U, 211U);
                    graphics_draw_text(text_x + 340U, text_y + 76U,
                                       installer_transport_label(device),
                                       1U, 119U, 229U, 211U);
                    const uint64_t blocks_per_gib =
                        (1024ULL * 1024ULL * 1024ULL) / device->block_size;
                    char capacity[21], sector[21];
                    format_u64(blocks_per_gib == 0U ? 0U :
                               device->block_count / blocks_per_gib, capacity);
                    format_u64(device->block_size, sector);
                    graphics_draw_text(text_x, text_y + 116U,
                                       "CAPACITY:", 1U, 233U, 243U, 252U);
                    graphics_draw_text(text_x + 92U, text_y + 116U,
                                       capacity, 1U, 170U, 225U, 190U);
                    graphics_draw_text(text_x + 124U, text_y + 116U,
                                       "GiB", 1U, 170U, 191U, 211U);
                    graphics_draw_text(text_x + 190U, text_y + 116U,
                                       "SECTOR:", 1U, 233U, 243U, 252U);
                    graphics_draw_text(text_x + 272U, text_y + 116U,
                                       sector, 1U, 170U, 225U, 190U);
                    graphics_draw_text(text_x + 380U, text_y + 116U,
                                       blockdev_identity_is_unique(device)
                                           ? "IDENTITY VERIFIED"
                                           : "IDENTITY NOT SAFE",
                                       1U, blockdev_identity_is_unique(device)
                                           ? 108U : 239U,
                                       blockdev_identity_is_unique(device)
                                           ? 216U : 177U,
                                       blockdev_identity_is_unique(device)
                                           ? 229U : 119U);
                    graphics_draw_text(text_x, text_y + 144U,
                                       "INSTALL FOR:", 1U, 233U, 243U, 252U);
                    graphics_draw_text(text_x + 330U, text_y + 144U,
                                       nexus_firmware_type_label(),
                                       1U, 170U, 225U, 190U);
                    installer_draw_button(text_x, text_y + 158U, 104U, 24U,
                        "UEFI", installer_firmware == NEXUS_FIRMWARE_UEFI, false);
                    installer_draw_button(text_x + 112U, text_y + 158U, 104U, 24U,
                        "BIOS", installer_firmware == NEXUS_FIRMWARE_LEGACY_BIOS, false);
                    installer_draw_button(text_x + 224U, text_y + 158U, 112U, 24U,
                        "BOTH", installer_firmware == NEXUS_FIRMWARE_DUAL, false);
                    if (installer_plan_valid) {
                        graphics_draw_text(text_x, text_y + 190U,
                                           "INSTALL LAYOUT - PREVIEW ONLY",
                                           1U, 119U, 229U, 211U);
                        for (size_t i = 0U; i < installer_plan.partition_count; ++i) {
                            const struct nexus_planned_partition *part =
                                &installer_plan.partitions[i];
                            const char *label =
                                part->kind == NEXUS_PARTITION_ESP ? "EFI SYSTEM" :
                                (part->kind == NEXUS_PARTITION_BIOS_BOOT
                                    ? "BIOS BOOT" :
                                (part->kind == NEXUS_PARTITION_SYSTEM
                                    ? "NEXUS SYSTEM" :
                                (part->kind == NEXUS_PARTITION_RECOVERY
                                    ? "RECOVERY" : "USER DATA")));
                            const uint64_t sectors_per_mib =
                                (1024ULL * 1024ULL) / device->block_size;
                            const uint64_t size_mib =
                                (part->last_lba - part->first_lba + 1U) /
                                sectors_per_mib;
                            char size_text[21];
                            format_u64(size_mib, size_text);
                            const uint64_t row_y = text_y + 210U + i * 16U;
                            graphics_draw_text(text_x, row_y, label,
                                               1U, 233U, 243U, 252U);
                            graphics_draw_text(text_x + 190U, row_y,
                                               size_text, 1U, 170U, 225U, 190U);
                            graphics_draw_text(text_x + 230U, row_y,
                                               "MiB", 1U, 170U, 191U, 211U);
                        }
                    } else {
                        graphics_draw_text(text_x, text_y + 210U,
                                           "THIS DRIVE CANNOT USE THAT LAYOUT",
                                           1U, 239U, 177U, 119U);
                    }
                    graphics_draw_text(text_x, text_y + 292U,
                                       installer_target_status(device), 1U,
                                       170U, 225U, 190U);
                }
                installer_draw_button(text_x + 228U, text_y + 310U, 220U, 24U,
                                      "CONTINUE", false, false);
            }
            graphics_draw_text(text_x, text_y + 348U,
                               "ALL DETECTED DRIVES STAY LISTED, EVEN WITH EXISTING DATA",
                               1U, 170U, 191U, 211U);
            graphics_draw_text(text_x, text_y + 370U,
                               "Your existing disks are not changed during this preview.",
                               1U, 170U, 191U, 211U);
            if (installer_card_height >= 420U) {
                const struct nexus_firmware_info *firmware =
                    nexus_firmware_get_info();
                char firmware_line[96] = {0};
                size_t firmware_length = 0U;
                hardware_append_text(firmware_line, sizeof(firmware_line),
                                     &firmware_length, "BIOS: ");
                if (firmware->bios_vendor[0] != '\0') {
                    hardware_append_text(firmware_line, sizeof(firmware_line),
                                         &firmware_length,
                                         firmware->bios_vendor);
                    hardware_append_text(firmware_line, sizeof(firmware_line),
                                         &firmware_length, " ");
                    hardware_append_text(firmware_line, sizeof(firmware_line),
                                         &firmware_length,
                                         firmware->bios_version);
                } else {
                    hardware_append_text(firmware_line, sizeof(firmware_line),
                                         &firmware_length,
                                         nexus_firmware_type_label());
                }
                graphics_draw_text(text_x, text_y + 390U, firmware_line, 1U,
                                   170U, 225U, 190U);

                const struct nexus_acpi_topology *installer_acpi =
                    acpi_get_topology();
                const struct nexus_acpi_table_inventory *tables =
                    installer_acpi != NULL ? &installer_acpi->tables : NULL;
                char platform_line[112] = {0};
                size_t platform_length = 0U;
                hardware_append_text(platform_line, sizeof(platform_line),
                                     &platform_length, "PLATFORM: ");
                if (tables != NULL) {
                    hardware_append_text(platform_line, sizeof(platform_line),
                                         &platform_length,
                                         tables->xsdt_present ? "XSDT " : "RSDT ");
                    hardware_append_flag(platform_line, sizeof(platform_line),
                                         &platform_length,
                                         tables->fadt_present, "FADT");
                    hardware_append_flag(platform_line, sizeof(platform_line),
                                         &platform_length,
                                         tables->dsdt_present, "DSDT");
                    hardware_append_flag(platform_line, sizeof(platform_line),
                                         &platform_length,
                                         tables->dmar_present, "DMAR");
                    hardware_append_flag(platform_line, sizeof(platform_line),
                                         &platform_length,
                                         tables->ivrs_present, "IVRS");
                    hardware_append_flag(platform_line, sizeof(platform_line),
                                         &platform_length,
                                         tables->tpm2_present, "TPM2");
                    hardware_append_flag(platform_line, sizeof(platform_line),
                                         &platform_length,
                                         tables->hest_present, "HEST");
                    hardware_append_flag(platform_line, sizeof(platform_line),
                                         &platform_length,
                                         tables->spcr_present, "SPCR");
                    hardware_append_flag(platform_line, sizeof(platform_line),
                                         &platform_length,
                                         tables->hmat_present, "HMAT");
                    hardware_append_flag(platform_line, sizeof(platform_line),
                                         &platform_length,
                                         tables->nfit_present, "NFIT");
                } else {
                    hardware_append_text(platform_line, sizeof(platform_line),
                                         &platform_length, "ACPI INVENTORY UNAVAILABLE");
                }
                if (firmware->memory_installed_capacity_bytes != 0U) {
                    char amount[21], slots[21], populated[21];
                    format_u64(firmware->memory_installed_capacity_bytes /
                        (1024ULL * 1024ULL * 1024ULL), amount);
                    format_u64(firmware->memory_device_slots, slots);
                    format_u64(firmware->memory_devices_present, populated);
                    hardware_append_text(platform_line, sizeof(platform_line),
                                         &platform_length, " | RAM ");
                    hardware_append_text(platform_line, sizeof(platform_line),
                                         &platform_length, amount);
                    hardware_append_text(platform_line, sizeof(platform_line),
                                         &platform_length, " GiB DIMMs ");
                    hardware_append_text(platform_line, sizeof(platform_line),
                                         &platform_length, populated);
                    hardware_append_text(platform_line, sizeof(platform_line),
                                         &platform_length, "/");
                    hardware_append_text(platform_line, sizeof(platform_line),
                                         &platform_length, slots);
                    const uint32_t configured_speed =
                        firmware->memory_configured_speed_mt_s != 0U
                            ? firmware->memory_configured_speed_mt_s
                            : firmware->memory_speed_mt_s;
                    if (configured_speed != 0U) {
                        char speed[21];
                        format_u64(configured_speed, speed);
                        hardware_append_text(platform_line, sizeof(platform_line),
                                             &platform_length, " @ ");
                        hardware_append_text(platform_line, sizeof(platform_line),
                                             &platform_length, speed);
                        hardware_append_text(platform_line, sizeof(platform_line),
                                             &platform_length, " MT/s");
                    }
                }
                graphics_draw_text(text_x, text_y + 406U, platform_line, 1U,
                                   170U, 191U, 211U);
            }
        } else {
            const struct nexus_block_device *device =
                blockdev_at(installer_selected_device);
            graphics_draw_text_aa(text_x, text_y, "REVIEW BEFORE INSTALLING",
                                   98304U, 245U, 250U, 255U);
            if (device != NULL) {
                graphics_draw_text(text_x, text_y + 38U, device->model,
                                   1U, 170U, 225U, 190U);
                graphics_draw_text(text_x, text_y + 56U, device->stable_id,
                                   1U, 119U, 229U, 211U);
                graphics_draw_text(text_x, text_y + 78U,
                                   installer_transport_label(device),
                                   1U, 170U, 191U, 211U);
            }
            if (installer_ui_state == INSTALLER_UI_CONFIRM_ID) {
                graphics_draw_text(text_x, text_y + 112U,
                                   "STEP 1 OF 2 - TYPE THE COMPLETE DRIVE ID",
                                   1U, 239U, 177U, 119U);
                graphics_draw_text(text_x, text_y + 140U,
                                   "This confirms that you selected the correct disk.",
                                   1U, 170U, 225U, 190U);
            } else if (installer_ui_state == INSTALLER_UI_CONFIRM_ERASE) {
                graphics_draw_text(text_x, text_y + 112U,
                                   "STEP 2 OF 2 - THIS WILL ERASE THE WHOLE DRIVE",
                                   1U, 239U, 177U, 119U);
                graphics_draw_text(text_x, text_y + 140U,
                                   "Type ERASE to authorize writing the new partition layout.",
                                   1U, 239U, 177U, 119U);
            } else if (installer_ui_state == INSTALLER_UI_RUNNING) {
                graphics_draw_text(text_x, text_y + 116U,
                                   "INSTALLING NEXUS - DO NOT POWER OFF",
                                   1U, 239U, 177U, 119U);
            } else if (installer_ui_state == INSTALLER_UI_COMPLETE) {
                graphics_draw_text(text_x, text_y + 116U,
                                   "NEXUS INSTALLATION COMPLETED",
                                   1U, 108U, 216U, 229U);
                graphics_draw_text(text_x, text_y + 146U,
                                   "Remove the installer USB and restart to launch Nexus OS.",
                                   1U, 170U, 225U, 190U);
            } else if (installer_ui_state == INSTALLER_UI_FAILED) {
                graphics_draw_text(text_x, text_y + 116U,
                                   "INSTALLATION STOPPED - CHECK THE MESSAGE BELOW",
                                   1U, 239U, 177U, 119U);
            }
            graphics_draw_text(text_x, text_y + 174U, installer_status_text,
                               1U, 170U, 225U, 190U);
            if (installer_ui_state == INSTALLER_UI_CONFIRM_ID ||
                installer_ui_state == INSTALLER_UI_CONFIRM_ERASE) {
                graphics_fill_rect(text_x, text_y + 206U, 520U, 30U,
                                   11U, 20U, 39U);
                graphics_draw_rect(text_x, text_y + 206U, 520U, 30U,
                                   56U, 88U, 119U);
                graphics_draw_text(text_x + 8U, text_y + 216U,
                                   installer_input, 1U, 239U, 249U, 255U);
                installer_draw_button(text_x, text_y + 264U, 112U, 26U,
                                      "BACK", false, false);
                installer_draw_button(text_x + 128U, text_y + 264U, 172U, 26U,
                    installer_ui_state == INSTALLER_UI_CONFIRM_ID
                        ? "VERIFY DRIVE ID" : "CONFIRM ERASE",
                    false, installer_ui_state == INSTALLER_UI_CONFIRM_ERASE);
                graphics_draw_text(text_x, text_y + 306U,
                                   "Type in the field, then press Enter or click Confirm.",
                                   1U, 170U, 191U, 211U);
            } else if (installer_ui_state == INSTALLER_UI_COMPLETE ||
                       installer_ui_state == INSTALLER_UI_FAILED) {
                installer_draw_button(text_x, text_y + 264U, 210U, 26U,
                                      "RETURN TO DRIVE SELECTION", false, false);
            }
        }
        if (panel_width >= 900U && installer_card_height > 280U) {
            const uint64_t info_x = text_x + 566U;
            const uint64_t info_width = panel_width > 630U
                ? panel_width - 630U : 260U;
            const uint64_t info_y = text_y - 10U;
            graphics_blend_round_rect(info_x, info_y, info_width,
                installer_card_height, 14U, 17U, 31U, 49U, 244U);
            graphics_round_rect(info_x, info_y, info_width,
                installer_card_height, 14U, 57U, 83U, 112U);
            graphics_draw_text_aa(info_x + 18U, info_y + 22U,
                "INSTALLATION OVERVIEW", 81920U, 239U, 248U, 255U);
            graphics_draw_text(info_x + 18U, info_y + 49U,
                "NEXUS OS  /  X86-64", 1U, 105U, 205U, 224U);
            graphics_fill_rect(info_x + 18U, info_y + 72U,
                info_width - 36U, 1U, 64U, 91U, 119U);

            const struct nexus_block_device *summary_device =
                blockdev_at(installer_selected_device);
            if (installer_ui_state == INSTALLER_UI_SELECT) {
                graphics_draw_text(info_x + 18U, info_y + 91U,
                    "SELECTED DRIVE", 1U, 139U, 169U, 192U);
                if (summary_device != NULL) {
                    graphics_draw_text_aa(info_x + 18U, info_y + 113U,
                        summary_device->model, 65536U,
                        237U, 245U, 252U);
                    graphics_draw_text(info_x + 18U, info_y + 143U,
                        installer_transport_short_label(summary_device),
                        1U, 113U, 205U, 224U);
                    if (summary_device->block_size != 0U) {
                        const uint64_t blocks_per_gib =
                            (1024ULL * 1024ULL * 1024ULL) /
                            summary_device->block_size;
                        char summary_capacity[21];
                        format_u64(blocks_per_gib == 0U ? 0U :
                            summary_device->block_count / blocks_per_gib,
                            summary_capacity);
                        graphics_draw_text(info_x + 18U, info_y + 174U,
                            "CAPACITY", 1U, 139U, 169U, 192U);
                        graphics_draw_text_aa(info_x + 18U, info_y + 193U,
                            summary_capacity, 81920U,
                            239U, 248U, 255U);
                        graphics_draw_text(info_x + 82U, info_y + 198U,
                            "GiB", 1U, 145U, 187U, 208U);
                    }
                    graphics_draw_text(info_x + 18U, info_y + 226U,
                        installer_candidate_status(summary_device),
                        1U, installer_candidate_status(summary_device)[0] == 'R'
                            ? 105U : 236U,
                        installer_candidate_status(summary_device)[0] == 'R'
                            ? 218U : 165U,
                        installer_candidate_status(summary_device)[0] == 'R'
                            ? 174U : 116U);
                } else {
                    graphics_draw_text(info_x + 18U, info_y + 120U,
                        "No supported drive detected.", 1U,
                        236U, 178U, 126U);
                    graphics_draw_text(info_x + 18U, info_y + 148U,
                        "Connect an internal SSD or", 1U,
                        163U, 190U, 209U);
                    graphics_draw_text(info_x + 18U, info_y + 166U,
                        "a supported USB storage drive.", 1U,
                        163U, 190U, 209U);
                }
                graphics_fill_rect(info_x + 18U, info_y + 258U,
                    info_width - 36U, 1U, 64U, 91U, 119U);
                graphics_draw_text(info_x + 18U, info_y + 278U,
                    "SAFE INSTALLATION", 1U,
                    105U, 218U, 174U);
                graphics_draw_text(info_x + 18U, info_y + 302U,
                    "The installer USB is protected.", 1U,
                    174U, 194U, 211U);
                graphics_draw_text(info_x + 18U, info_y + 322U,
                    "Nothing is erased before the", 1U,
                    174U, 194U, 211U);
                graphics_draw_text(info_x + 18U, info_y + 340U,
                    "drive ID and ERASE checks.", 1U,
                    174U, 194U, 211U);
            } else {
                graphics_draw_text(info_x + 18U, info_y + 91U,
                    "DESTRUCTIVE ACTION CHECK", 1U,
                    236U, 178U, 126U);
                graphics_draw_text(info_x + 18U, info_y + 122U,
                    installer_ui_state == INSTALLER_UI_CONFIRM_ERASE
                        ? "FINAL ERASE CONFIRMATION"
                        : "VERIFY THE TARGET ID",
                    1U, 241U, 216U, 194U);
                if (summary_device != NULL) {
                    graphics_draw_text(info_x + 18U, info_y + 157U,
                        summary_device->model, 1U,
                        237U, 245U, 252U);
                    graphics_draw_text(info_x + 18U, info_y + 181U,
                        summary_device->stable_id, 1U,
                        126U, 212U, 232U);
                }
                graphics_fill_rect(info_x + 18U, info_y + 211U,
                    info_width - 36U, 1U, 102U, 76U, 67U);
                graphics_draw_text(info_x + 18U, info_y + 232U,
                    "Only the named target is changed.", 1U,
                    238U, 203U, 179U);
                graphics_draw_text(info_x + 18U, info_y + 254U,
                    "The boot media is never a target.", 1U,
                    174U, 194U, 211U);
                graphics_draw_text(info_x + 18U, info_y + 276U,
                    "Back returns without writing.", 1U,
                    174U, 194U, 211U);
            }

            const uint64_t steps_y = info_y + installer_card_height - 76U;
            graphics_fill_rect(info_x + 18U, steps_y - 12U,
                info_width - 36U, 1U, 64U, 91U, 119U);
            graphics_draw_text(info_x + 18U, steps_y - 1U,
                "INSTALLATION STEPS", 1U, 139U, 169U, 192U);
            const char *step_labels[3] = {"DRIVE", "VERIFY", "ERASE"};
            const uint32_t active_step =
                installer_ui_state == INSTALLER_UI_SELECT ? 0U :
                installer_ui_state == INSTALLER_UI_CONFIRM_ID ? 1U : 2U;
            const uint64_t step_gap = 6U;
            const uint64_t step_width =
                (info_width - 36U - 2U * step_gap) / 3U;
            for (uint32_t step = 0U; step < 3U; ++step) {
                const uint64_t sx = info_x + 18U +
                    (uint64_t)step * (step_width + step_gap);
                const bool current = step == active_step;
                graphics_blend_round_rect(sx, steps_y + 20U,
                    step_width, 26U, 6U,
                    current ? 39U : 25U, current ? 96U : 45U,
                    current ? 117U : 67U, 242U);
                graphics_round_rect(sx, steps_y + 20U,
                    step_width, 26U, 6U,
                    current ? 92U : 59U, current ? 187U : 87U,
                    current ? 211U : 111U);
                graphics_draw_text(sx + 8U, steps_y + 30U,
                    step_labels[step], 1U,
                    current ? 235U : 163U,
                    current ? 247U : 184U,
                    current ? 252U : 202U);
            }
        }

        if (installer_ui_state == INSTALLER_UI_SELECT &&
            installer_drive_dropdown_open) {
            const size_t count = blockdev_count();
            const uint64_t popup_y = text_y + 82U;
            const uint64_t row_height = 28U;
            if (installer_drive_list_first_index >= count)
                installer_drive_list_first_index =
                    count > INSTALLER_DRIVE_LIST_ROWS
                        ? count - INSTALLER_DRIVE_LIST_ROWS : 0U;
            const size_t remaining = count - installer_drive_list_first_index;
            const size_t visible_count =
                remaining < INSTALLER_DRIVE_LIST_ROWS
                    ? remaining : INSTALLER_DRIVE_LIST_ROWS;
            if (visible_count != 0U) {
                graphics_fill_rect(text_x, popup_y, 520U,
                                   (uint64_t)visible_count * row_height + 2U,
                                   10U, 21U, 35U);
                graphics_draw_rect(text_x, popup_y, 520U,
                                   (uint64_t)visible_count * row_height + 2U,
                                   78U, 111U, 140U);
            }
            for (size_t i = 0U; i < visible_count; ++i) {
                const size_t device_index = installer_drive_list_first_index + i;
                const struct nexus_block_device *candidate =
                    blockdev_at(device_index);
                if (candidate == NULL) continue;
                const uint64_t row_y = popup_y + 1U +
                                       (uint64_t)i * row_height;
                const bool selected = device_index == installer_selected_device;
                const bool hovered = desktop_pointer_inside(
                    text_x + 1U, row_y, 518U, 27U);
                graphics_fill_rect(text_x + 1U, row_y, 518U, 27U,
                    selected ? 34U : (hovered ? 27U : (i & 1U ? 21U : 16U)),
                    selected ? 83U : (hovered ? 66U : (i & 1U ? 39U : 31U)),
                    selected ? 101U : (hovered ? 86U : (i & 1U ? 56U : 49U)));
                char short_model[24];
                size_t model_length = 0U;
                while (candidate->model[model_length] != '\0' &&
                       model_length < 20U) {
                    short_model[model_length] = candidate->model[model_length];
                    ++model_length;
                }
                if (candidate->model[model_length] != '\0') {
                    short_model[model_length++] = '.';
                    short_model[model_length++] = '.';
                    short_model[model_length++] = '.';
                }
                short_model[model_length] = '\0';
                const uint64_t blocks_per_gib = candidate->block_size == 0U
                    ? 0U : (1024ULL * 1024ULL * 1024ULL) /
                           candidate->block_size;
                char capacity[21];
                format_u64(blocks_per_gib == 0U ? 0U :
                           candidate->block_count / blocks_per_gib, capacity);
                graphics_draw_text(text_x + 10U, row_y + 10U,
                                   candidate->name, 1U,
                                   selected ? 239U : 233U,
                                   selected ? 249U : 243U,
                                   selected ? 255U : 252U);
                graphics_draw_text(text_x + 136U, row_y + 10U,
                                   short_model, 1U, 188U, 207U, 223U);
                graphics_draw_text(text_x + 328U, row_y + 10U,
                                   capacity, 1U, 188U, 218U, 194U);
                graphics_draw_text(text_x + 372U, row_y + 10U,
                                   "GiB", 1U, 155U, 177U, 196U);
                graphics_draw_text(text_x + 400U, row_y + 10U,
                                   installer_transport_short_label(candidate),
                                   1U, 170U, 191U, 211U);
                const enum nexus_firmware_mode candidate_layout =
                    installer_firmware == NEXUS_FIRMWARE_LEGACY_BIOS
                        ? NEXUS_FIRMWARE_DUAL : installer_firmware;
                struct nexus_partition_plan candidate_plan;
                const bool candidate_plan_valid = nexus_partition_plan_create(
                    candidate->block_count, candidate->block_size,
                    candidate_layout, &candidate_plan);
                const char *candidate_status =
                    installer_candidate_status(candidate);
                if (candidate_status[0] == 'R' && !candidate_plan_valid)
                    candidate_status = "BAD LAYOUT";
                const bool eligible = candidate_status[0] == 'R';
                graphics_draw_text(text_x + 464U, row_y + 10U,
                                   candidate_status, 1U,
                                   eligible ? 108U : 239U,
                                   eligible ? 216U : 177U,
                                   eligible ? 229U : 119U);
            }
        }
    } else if (active_view == DESKTOP_FILES) {
        graphics_draw_text(text_x, text_y, "NEXUS FILES",
                           2, 239, 249, 255);
        if (files_editor_state != FILES_EDITOR_CLOSED) {
            const char *editor_title =
                files_editor_state == FILES_EDITOR_NAME
                    ? "NEW FILE - ENTER A NAME"
                    : (files_editor_state == FILES_EDITOR_DIRECTORY_NAME
                        ? "NEW FOLDER - ENTER A NAME"
                        : (files_editor_state == FILES_EDITOR_RENAME
                            ? "RENAME FILE - ENTER THE NEW NAME"
                            : (files_editor_state == FILES_EDITOR_COPY
                                ? "COPY FILE - ENTER A NEW NAME OR PATH"
                                : (files_editor_state == FILES_EDITOR_MOVE
                                    ? "MOVE FILE - ENTER A DESTINATION PATH"
                                    : "TEXT EDITOR - 4096 BYTE LIMIT"))));
            graphics_draw_text(text_x, text_y + 48U, editor_title,
                               1, 108, 216, 229);
            graphics_draw_text(text_x, text_y + 82U,
                (files_editor_state == FILES_EDITOR_COPY ||
                 files_editor_state == FILES_EDITOR_MOVE)
                    ? "TARGET:"
                    : (files_editor_state == FILES_EDITOR_RENAME
                        ? "NEW NAME:" : "NAME:"),
                1, 233, 243, 252);
            graphics_draw_text(text_x + 48U, text_y + 82U, files_edit_name,
                               1, 119, 229, 211);
            if (files_editor_state == FILES_EDITOR_RENAME ||
                files_editor_state == FILES_EDITOR_COPY ||
                files_editor_state == FILES_EDITOR_MOVE) {
                graphics_draw_text(text_x, text_y + 108U, "SOURCE:",
                                   1, 233, 243, 252);
                graphics_draw_text(text_x + 56U, text_y + 108U,
                                   files_operation_source,
                                   1, 170, 191, 211);
            }
            if (files_editor_state == FILES_EDITOR_CONTENT) {
                for (size_t line = 0U; line < 4U; ++line) {
                    char display[66];
                    const size_t offset =
                        files_edit_view_offset + line * 64U;
                    size_t amount = 0U;
                    while (amount < 64U &&
                           offset + amount < files_edit_content_length) {
                        const char value = files_edit_content[offset + amount];
                        display[amount] = value == '\n' ? ' ' : value;
                        ++amount;
                    }
                    size_t display_length = amount;
                    if (files_edit_cursor >= offset &&
                        (files_edit_cursor < offset + 64U || line == 3U) &&
                        files_edit_cursor <= offset + amount &&
                        display_length < 65U) {
                        const size_t caret = files_edit_cursor - offset;
                        for (size_t i = display_length; i > caret; --i)
                            display[i] = display[i - 1U];
                        display[caret] = '|';
                        ++display_length;
                    }
                    display[display_length] = '\0';
                    graphics_draw_text(text_x, text_y + 124U + line * 28U,
                                       display, 1, 239, 249, 255);
                }
                graphics_draw_text(text_x, text_y + 260U,
                    vfs_nxfs_writable()
                        ? "SAVE TARGET: PERSISTENT NXFS"
                        : "SAVE TARGET: VOLATILE RAM ONLY",
                    1, 170, 191, 211);
                graphics_draw_text(text_x, text_y + 292U,
                    "ARROWS MOVE  HOME/END LINE  PGUP/PGDN PAGE  BKSP/DEL  F10 SAVE",
                    1, 170, 191, 211);
            } else {
                graphics_draw_text(text_x, text_y + 124U,
                    (files_editor_state == FILES_EDITOR_COPY ||
                     files_editor_state == FILES_EDITOR_MOVE)
                        ? "PATHS ARE VOLUME-ROOT RELATIVE; A SIMPLE NAME USES THIS FOLDER"
                        : (files_editor_state == FILES_EDITOR_DIRECTORY_NAME
                            ? "FOLDER NAME: LETTERS, NUMBERS, _ - AND DOT"
                            : "LETTERS, NUMBERS, _ - DOT AND / FOR PATHS"),
                    1, 170, 191, 211);
                graphics_draw_text(text_x, text_y + 156U,
                    files_editor_state == FILES_EDITOR_DIRECTORY_NAME
                        ? "ENTER CREATE FOLDER  ESC CANCEL"
                        : "ENTER CONFIRM  ESC CANCEL",
                    1, 170, 191, 211);
                if (files_editor_state == FILES_EDITOR_COPY ||
                    files_editor_state == FILES_EDITOR_MOVE)
                    graphics_draw_text(text_x, text_y + 184U,
                        "PATHS USE / AS THE DIRECTORY SEPARATOR",
                        1, 170, 191, 211);
            }
            graphics_draw_text(text_x, text_y + 340U, files_edit_status,
                               1, 239, 177, 119);
        } else {
        graphics_draw_text(text_x, text_y + 48U,
                           "STORAGE DEVICE DISCOVERY IS ACTIVE",
                           1, 108, 216, 229);
        graphics_draw_text(text_x, text_y + 78U,
                           vfs_nxfs_writable()
                               ? "NEXUS USER DATA IS PERSISTENT AND WRITABLE"
                               : "FAT32 IS READ ONLY; RAM FILES ARE VOLATILE",
                           1, 233, 243, 252);
        if (!files_scanned) {
            graphics_draw_text(text_x, text_y + 108U,
                               "PRESS F1 TO SCAN A READ ONLY DISK",
                               1, 170, 191, 211);
        } else if (!files_scan_ok && files_vfs_ready) {
            graphics_draw_text(text_x, text_y + 108U,
                               "VOLATILE RAM FILESYSTEM",
                               1, 108, 216, 229);
            graphics_draw_text(text_x, text_y + 138U,
                               "NO DISK VOLUME IS MOUNTED",
                               1, 170, 191, 211);
        } else if (!files_scan_ok) {
            graphics_draw_text(text_x, text_y + 108U,
                               "NO SUPPORTED FAT32 GPT PARTITION FOUND",
                               1, 239, 177, 119);
        } else {
            graphics_draw_text(text_x, text_y + 108U,
                               "GPT PARTITIONS DISCOVERED",
                               1, 108, 216, 229);
            char count_text[21];
            char first_text[21];
            char last_text[21];
            format_u64((uint64_t)files_partition_count, count_text);
            format_u64(files_first_lba, first_text);
            format_u64(files_last_lba, last_text);
            graphics_draw_text(text_x, text_y + 138U,
                               "PARTITIONS:", 1, 233, 243, 252);
            graphics_draw_text(text_x + 100U, text_y + 138U,
                               count_text, 1, 170, 191, 211);
            graphics_draw_text(text_x, text_y + 168U,
                               "FIRST LBA:", 1, 233, 243, 252);
            graphics_draw_text(text_x + 100U, text_y + 168U,
                               first_text, 1, 170, 191, 211);
            graphics_draw_text(text_x, text_y + 198U,
                               "LAST LBA:", 1, 233, 243, 252);
            graphics_draw_text(text_x + 100U, text_y + 198U,
                               last_text, 1, 170, 191, 211);
            if (files_vfs_ready) {
                graphics_draw_text(text_x, text_y + 228U,
                                   "ROOT FILE:", 1, 233, 243, 252);
                graphics_draw_text(text_x + 100U, text_y + 228U,
                                   files_first_name, 1, 119, 229, 211);
                graphics_draw_text(text_x, text_y + 258U,
                                   "READ ONLY PREVIEW:", 1,
                                   233, 243, 252);
                graphics_draw_text(text_x + 150U, text_y + 258U,
                                   files_preview, 1, 170, 191, 211);
            } else {
                graphics_draw_text(text_x, text_y + 228U,
                                   "NO SUPPORTED FAT32 VOLUME",
                                   1, 239, 177, 119);
            }
        }
        if (files_vfs_ready) {
            static const char *const actions[6] = {
                "NEW FILE", "NEW FOLDER", "OPEN/EDIT", "DELETE", "RUN ELF", "REFRESH"
            };
            static const uint8_t action_colors[6][3] = {
                {37U, 139U, 165U}, {80U, 154U, 125U},
                {60U, 116U, 170U}, {153U, 69U, 78U},
                {109U, 139U, 88U}, {67U, 133U, 111U}
            };
            for (size_t action = 0U; action < 6U; ++action) {
                const uint64_t action_x = text_x + (uint64_t)action * 76U;
                const bool action_hovered = desktop_pointer_inside(
                    action_x, text_y + 270U, 72U, 25U);
                graphics_fill_rect(action_x, text_y + 270U, 72U, 25U,
                                   action_hovered ? 43U : 29U,
                                   action_hovered ? 78U : 47U,
                                   action_hovered ? 105U : 69U);
                graphics_draw_rect(action_x, text_y + 270U, 72U, 25U,
                                   action_colors[action][0],
                                   action_colors[action][1],
                                   action_colors[action][2]);
                graphics_fill_rect(action_x, text_y + 270U, 3U, 25U,
                                   action_colors[action][0],
                                   action_colors[action][1],
                                   action_colors[action][2]);
                graphics_draw_text(action_x + 5U, text_y + 279U,
                                   actions[action], 1U, 234U, 244U, 252U);
            }
            char current_path[96];
            if (!vfs_current_path(current_path, sizeof(current_path)))
                current_path[0] = '\0';
            graphics_draw_text(text_x, text_y + 304U,
                                current_path[0] != '\0'
                                    ? current_path : "PATH UNAVAILABLE",
                                1U, 108U, 216U, 229U);
            graphics_fill_rect(text_x + 312U, text_y + 297U,
                               196U, 23U,
                desktop_theme_is_light() ? 246U : 15U,
                desktop_theme_is_light() ? 250U : 27U,
                desktop_theme_is_light() ? 253U : 43U);
            graphics_draw_rect(text_x + 312U, text_y + 297U,
                               196U, 23U,
                files_search_focus
                    ? desktop_accent_palette[desktop_settings.accent][0]
                    : (desktop_theme_is_light() ? 170U : 63U),
                files_search_focus
                    ? desktop_accent_palette[desktop_settings.accent][1]
                    : (desktop_theme_is_light() ? 187U : 98U),
                files_search_focus
                    ? desktop_accent_palette[desktop_settings.accent][2]
                    : (desktop_theme_is_light() ? 206U : 130U));
            graphics_draw_text(text_x + 320U, text_y + 305U,
                files_search_query_length != 0U
                    ? files_search_query : "CTRL+F TO SEARCH",
                1U,
                desktop_theme_is_light() ? 45U : 229U,
                desktop_theme_is_light() ? 62U : 241U,
                desktop_theme_is_light() ? 81U : 250U);
            graphics_draw_text(text_x + 520U, text_y + 304U,
                                nexus_file_sort_mode_label(files_sort_mode),
                                1U, 170U, 191U, 211U);
            for (size_t slot = 0U; slot < FILES_LISTING_VISIBLE; ++slot) {
                const size_t visible_index = files_listing_first_index + slot;
                if (visible_index >= files_filtered_count) break;
                const size_t index = files_filtered_indices[visible_index];
                if (index >= files_listing_count) continue;
                const uint64_t column = slot % 2U;
                const uint64_t line = slot / 2U;
                const bool selected = visible_index == files_selected_index;
                const bool hovered = desktop_pointer_inside(
                    text_x + column * 260U - 6U,
                    text_y + 321U + line * 24U, 240U, 20U);
                if (selected || hovered)
                    graphics_fill_rect(text_x + column * 260U - 6U,
                                       text_y + 321U + line * 24U,
                                       240U, 20U,
                                       selected ? 34U : 25U,
                                       selected ? 78U : 57U,
                                       selected ? 105U : 86U);
                char display_name[NEXUS_VFS_NAME_MAX + 8U];
                size_t display_length = 0U;
                const char *prefix = files_listing[index].directory
                    ? "[DIR] " : "      ";
                while (prefix[display_length] != '\0') {
                    display_name[display_length] = prefix[display_length];
                    ++display_length;
                }
                for (size_t i = 0U;
                     i < NEXUS_VFS_NAME_MAX - 1U &&
                     files_listing[index].name[i] != '\0' &&
                     display_length < sizeof(display_name) - 1U; ++i)
                    display_name[display_length++] = files_listing[index].name[i];
                display_name[display_length] = '\0';
                graphics_draw_text(text_x + column * 260U,
                                   text_y + 326U + line * 24U,
                                   display_name, 1U,
                                   selected ? 119U : 233U,
                                   selected ? 229U : 243U,
                                   selected ? 211U : 252U);
            }
            if (files_filtered_count == 0U) {
                graphics_draw_text(text_x, text_y + 326U,
                    files_search_query_length != 0U
                        ? "NO MATCHES" : "NO FILES",
                    1U, 170U, 191U, 211U);
            }
            if (files_run_output_available) {
                graphics_draw_text(text_x, text_y + 374U,
                    files_run_output, 1U, 188U, 218U, 194U);
            }
            graphics_draw_text(text_x, text_y + 390U,
                files_app_status, 1U,
                files_app_status[0] == '\0' ? 139U : 119U,
                files_app_status[0] == '\0' ? 163U : 229U,
                files_app_status[0] == '\0' ? 188U : 190U);
            graphics_draw_text(text_x, text_y + 408U,
                "CTRL+F SEARCH  CTRL+ENTER RUN ELF  ENTER OPEN  R RENAME",
                1, 170, 191, 211);
            if (files_run_output_truncated || files_listing_truncated) {
                graphics_draw_text(text_x, text_y + 420U,
                    files_run_output_truncated
                        ? "PROGRAM OUTPUT TRUNCATED"
                        : "LISTING LIMITED TO 128 ENTRIES",
                    1, 239, 177, 119);
            }
        }
        }
    } else if (active_view == DESKTOP_TERMINAL) {
        graphics_draw_text(text_x, text_y, "NEXUS COMMAND SHELL",
                           2, 239, 249, 255);
        graphics_draw_text(text_x, text_y + 42U,
                           "RAM FILE WRITES ARE VOLATILE",
                           1, 108, 216, 229);
        graphics_draw_text(text_x, text_y + 82U, terminal_output,
                           1, 170, 225, 190);
        graphics_draw_text(text_x, text_y + 128U, "nexus> ",
                           1, 119, 229, 211);
        graphics_draw_text(text_x + 56U, text_y + 128U, terminal_input,
                           1, 239, 249, 255);
        graphics_draw_text(text_x, text_y + 180U,
                           "HELP  ABOUT  MEM  NET  DNS  HTTP  FILES  RAM",
                           1, 170, 191, 211);
        graphics_draw_text(text_x, text_y + 210U,
                           "PRESS ESC TO RETURN HOME",
                           1, 119, 229, 211);
    } else if (active_view == DESKTOP_SETTINGS) {
        static const char *const tab_labels[SETTINGS_PAGE_COUNT] = {
            "LOOK", "DISPLAY", "INPUT", "ACCESS", "SYSTEM", "DEVICES",
            "NETWORK", "STORAGE", "POWER", "SECURITY", "APPS", "ABOUT",
            "BLUETOOTH"
        };
        const uint64_t tab_y = text_y - 2U;
        if ((size_t)settings_page < settings_tab_first_page)
            settings_tab_first_page = (size_t)settings_page;
        if ((size_t)settings_page >= settings_tab_first_page + SETTINGS_VISIBLE_TABS)
            settings_tab_first_page =
                (size_t)settings_page - SETTINGS_VISIBLE_TABS + 1U;
        for (size_t slot = 0U; slot < SETTINGS_VISIBLE_TABS; ++slot) {
            const size_t tab = settings_tab_first_page + slot;
            if (tab >= SETTINGS_PAGE_COUNT) break;
            const uint64_t tab_x = text_x + (uint64_t)slot * 80U;
            desktop_settings_draw_button(tab_x, tab_y, 74U, 25U,
                                         tab_labels[tab],
                                         settings_page == (enum desktop_settings_page)tab);
        }
        desktop_settings_draw_button(text_x + 408U, tab_y, 40U, 25U,
                                     "PREV", settings_tab_first_page != 0U);
        desktop_settings_draw_button(text_x + 452U, tab_y, 40U, 25U,
                                     "NEXT",
                                     settings_tab_first_page + SETTINGS_VISIBLE_TABS <
                                         SETTINGS_PAGE_COUNT);

        const uint64_t content_y = text_y + 42U;
        const bool light_theme = desktop_theme_is_light();
        if (settings_page == SETTINGS_PERSONAL) {
            desktop_settings_draw_heading(text_x, content_y,
                "PERSONALIZATION", "Make the Nexus workspace match your style.");
            graphics_draw_text(text_x, content_y + 60U, "COLOR THEME",
                               1U, 142U, 174U, 199U);
            desktop_settings_draw_button(text_x, content_y + 77U,
                112U, 30U, "DARK",
                desktop_settings.theme == NEXUS_SETTINGS_THEME_DARK);
            desktop_settings_draw_button(text_x + 122U, content_y + 77U,
                112U, 30U, "LIGHT",
                desktop_settings.theme == NEXUS_SETTINGS_THEME_LIGHT);

            graphics_draw_text(text_x, content_y + 124U, "ACCENT COLOR",
                               1U, 142U, 174U, 199U);
            static const char *const accent_names[NEXUS_SETTINGS_ACCENT_COUNT] = {
                "CYAN", "VIOLET", "GREEN", "AMBER",
                "ROSE", "BLUE", "LIME", "ORCHID"
            };
            for (size_t i = 0U; i < NEXUS_SETTINGS_ACCENT_COUNT; ++i) {
                const uint64_t col = (uint64_t)(i % 4U);
                const uint64_t row = (uint64_t)(i / 4U);
                const uint64_t x = text_x + col * 82U;
                const uint64_t y = content_y + 140U + row * 34U;
                graphics_blend_round_rect(x, y, 74U, 27U, 6U,
                    desktop_accent_palette[i][0],
                    desktop_accent_palette[i][1],
                    desktop_accent_palette[i][2], 245U);
                graphics_round_rect(x, y, 74U, 27U, 6U,
                    i == desktop_settings.accent ? 255U : 76U,
                    i == desktop_settings.accent ? 255U : 91U,
                    i == desktop_settings.accent ? 255U : 115U);
                graphics_draw_text(x + 7U, y + 10U, accent_names[i],
                    1U, 12U, 29U, 45U);
            }

            graphics_draw_text(text_x, content_y + 218U, "WALLPAPER",
                               1U, 142U, 174U, 199U);
            static const char *const wallpaper_names[NEXUS_SETTINGS_WALLPAPER_COUNT] = {
                "AURORA", "OCEAN", "FOREST", "SUNSET"
            };
            for (size_t i = 0U; i < NEXUS_SETTINGS_WALLPAPER_COUNT; ++i)
                desktop_settings_draw_button(text_x + (uint64_t)i * 92U,
                    content_y + 234U, 84U, 29U, wallpaper_names[i],
                    desktop_settings.wallpaper == i);
            graphics_blend_round_rect(text_x + 390U, content_y + 72U,
                242U, 184U, 12U,
                light_theme ? 232U : 18U,
                light_theme ? 240U : 35U,
                light_theme ? 248U : 58U, 245U);
            graphics_fill_gradient(text_x + 404U, content_y + 86U,
                214U, 78U,
                desktop_accent_palette[desktop_settings.accent][0],
                desktop_accent_palette[desktop_settings.accent][1],
                desktop_accent_palette[desktop_settings.accent][2],
                23U, 67U, 116U, 8U, 25U, 48U, 44U, 88U, 132U);
            graphics_blend_round_rect(text_x + 404U, content_y + 174U,
                214U, 64U, 8U,
                light_theme ? 248U : 29U,
                light_theme ? 250U : 48U,
                light_theme ? 253U : 72U, 245U);
            graphics_draw_text(text_x + 416U, content_y + 190U,
                "NEXUS WORKSPACE", 1U,
                light_theme ? 38U : 239U,
                light_theme ? 54U : 247U,
                light_theme ? 75U : 255U);
            graphics_draw_text(text_x + 416U, content_y + 208U,
                "LIVE APPEARANCE PREVIEW", 1U,
                light_theme ? 87U : 171U,
                light_theme ? 103U : 192U,
                light_theme ? 126U : 211U);
            graphics_draw_text(text_x, content_y + 287U,
                desktop_preferences_persistent
                    ? "SETTINGS SAVED TO NEXUS DATA"
                    : (desktop_preferences_saved
                        ? "SETTINGS SAVED TO RAM ONLY"
                        : "SETTINGS WILL BE SAVED WHEN YOU CHANGE AN OPTION"),
                1U, desktop_preferences_persistent ? 109U : 229U,
                desktop_preferences_persistent ? 219U : 186U,
                desktop_preferences_persistent ? 181U : 130U);
        } else if (settings_page == SETTINGS_DISPLAY) {
            desktop_settings_draw_heading(text_x, content_y,
                "DISPLAY", "Monitor data, modes and software output controls.");
            const struct nexus_display_info *display = nexus_display_get_info();
            char number[24], line[96];
            format_u64(screen_width, number);
            graphics_draw_text(text_x, content_y + 50U, "ACTIVE:",
                               1U, 142U, 174U, 199U);
            graphics_draw_text(text_x + 62U, content_y + 50U, number,
                               1U, 239U, 247U, 255U);
            format_u64(screen_height, number);
            graphics_draw_text(text_x + 154U, content_y + 50U, "X",
                               1U, 142U, 174U, 199U);
            graphics_draw_text(text_x + 170U, content_y + 50U, number,
                               1U, 239U, 247U, 255U);
            if (display != NULL && display->current_refresh_hz != 0U) {
                format_labeled_u64("MATCHING EDID RATE: ",
                                   display->current_refresh_hz, line);
                graphics_draw_text(text_x + 300U, content_y + 50U, line,
                                   1U, 171U, 191U, 211U);
            } else {
                graphics_draw_text(text_x + 300U, content_y + 50U,
                    "MATCHING EDID RATE: NOT REPORTED",
                    1U, 171U, 191U, 211U);
            }

            if (display != NULL) {
                format_labeled_u64("AVAILABLE MODES: ",
                    display->mode_count, line);
                graphics_draw_text(text_x, content_y + 76U, line,
                                   1U, 142U, 174U, 199U);
                uint32_t shown = 0U;
                for (uint32_t i = 0U;
                     i < display->timing_count && shown < 2U; ++i) {
                    const struct nexus_display_timing *timing =
                        &display->timings[i];
                    size_t used = 0U;
                    line[0] = '\0';
                    hardware_append_text(line, sizeof(line), &used, "EDID ");
                    format_u64(timing->width, number);
                    hardware_append_text(line, sizeof(line), &used, number);
                    hardware_append_text(line, sizeof(line), &used, " X ");
                    format_u64(timing->height, number);
                    hardware_append_text(line, sizeof(line), &used, number);
                    hardware_append_text(line, sizeof(line), &used, " @ ");
                    format_u64(timing->refresh_hz, number);
                    hardware_append_text(line, sizeof(line), &used, number);
                    hardware_append_text(line, sizeof(line), &used, " HZ");
                    if (display->mode_set_available &&
                        timing->refresh_hz == display->current_refresh_hz)
                        hardware_append_text(line, sizeof(line), &used,
                                             " CLICK TO APPLY");
                    graphics_draw_text(text_x + 12U,
                        content_y + 96U + (uint64_t)shown * 16U,
                        line, 1U, 239U, 247U, 255U);
                    ++shown;
                }
                if (shown == 0U)
                    graphics_draw_text(text_x + 12U, content_y + 96U,
                        "NO EDID TIMINGS REPORTED", 1U,
                        171U, 191U, 211U);

                format_labeled_u64("MONITORS: ", display->monitor_count, line);
                graphics_draw_text(text_x + 300U, content_y + 76U, line,
                                   1U, 142U, 174U, 199U);
                if (display->monitor_count != 0U) {
                    if (desktop_display_monitor_selection >=
                        display->monitor_count)
                        desktop_display_monitor_selection = 0U;
                    const struct nexus_display_monitor *monitor =
                        &display->monitors[desktop_display_monitor_selection];
                    size_t used = 0U;
                    line[0] = '\0';
                    hardware_append_text(line, sizeof(line), &used, "OUTPUT ");
                    format_u64(monitor->id, number);
                    hardware_append_text(line, sizeof(line), &used, number);
                    hardware_append_text(line, sizeof(line), &used, ": ");
                    hardware_append_text(line, sizeof(line), &used,
                        monitor->monitor_name_valid ? monitor->monitor_name :
                        (monitor->edid_valid
                            ? "EDID NAME NOT PROVIDED" : "EDID UNAVAILABLE"));
                    if (!monitor->connected)
                        hardware_append_text(line, sizeof(line), &used,
                                             " [DISCONNECTED]");
                    else if (!monitor->enabled)
                        hardware_append_text(line, sizeof(line), &used,
                                             " [DISABLED]");
                    if (monitor->primary)
                        hardware_append_text(line, sizeof(line), &used,
                                             " [PRIMARY]");
                    if (monitor->dpi_x != 0U && monitor->dpi_y != 0U) {
                        hardware_append_text(line, sizeof(line), &used, " ");
                        format_u64(monitor->dpi_x, number);
                        hardware_append_text(line, sizeof(line), &used, number);
                        hardware_append_text(line, sizeof(line), &used, "X");
                        format_u64(monitor->dpi_y, number);
                        hardware_append_text(line, sizeof(line), &used, number);
                        hardware_append_text(line, sizeof(line), &used, " DPI");
                    }
                    graphics_draw_text(text_x + 300U, content_y + 96U,
                        line, 1U, 171U, 191U, 211U);
                    desktop_settings_draw_button(text_x + 300U,
                        content_y + 112U, 74U, 24U, "PREV",
                        desktop_display_monitor_selection == 0U);
                    desktop_settings_draw_button(text_x + 382U,
                        content_y + 112U, 74U, 24U, "NEXT",
                        desktop_display_monitor_selection + 1U >=
                            display->monitor_count);
                    graphics_draw_text(text_x + 466U, content_y + 120U,
                        nexus_display_primary_selection_available()
                            ? "SELECT PRIMARY" : "PRIMARY DISPLAY",
                        1U, 171U, 191U, 211U);
                }

                graphics_draw_text(text_x, content_y + 132U,
                    nexus_display_hdr_monitor_supported()
                        ? "HDR MONITOR: STATIC METADATA ADVERTISED"
                        : "HDR MONITOR: NO VERIFIED HDR METADATA",
                    1U, 171U, 191U, 211U);
                graphics_draw_text(text_x, content_y + 151U,
                    nexus_display_hdr_output_available()
                        ? "HDR OUTPUT: DRIVER PIPELINE ENABLED"
                        : "HDR OUTPUT: NO VERIFIED HARDWARE PIPELINE",
                    1U, 231U, 183U, 127U);
                if (display->mode_set_available) {
                    graphics_draw_text(text_x, content_y + 170U,
                        "RESOLUTION SWITCH: DEVICE VERIFY / ROLLBACK READY",
                        1U, 108U, 216U, 229U);
                    graphics_draw_text(text_x, content_y + 188U,
                        "REFRESH RATE: FIXED TO MATCHING EDID RATE",
                        1U, 171U, 191U, 211U);
                } else {
                    graphics_draw_text(text_x, content_y + 170U,
                        "MODE SWITCH: NO VERIFIED GPU MODESET BACKEND",
                        1U, 231U, 183U, 127U);
                }
                if (display->firmware_fallback_active) {
                    graphics_draw_text(text_x, content_y + 188U,
                        "FIRMWARE FRAMEBUFFER RECOVERY ACTIVE",
                        1U, 108U, 216U, 229U);
                } else if (display->last_mode_change_failed) {
                    graphics_draw_text(text_x, content_y + 188U,
                        display->last_rollback_succeeded
                            ? "LAST CHANGE FAILED; PREVIOUS MODE RESTORED"
                            : "DISPLAY RECOVERY FAILED; MODESET DISABLED",
                        1U, 231U, 183U, 127U);
                }
            }

            graphics_draw_text(text_x, content_y + 211U,
                "DISPLAY SCALE / TEXT SIZE", 1U, 142U, 174U, 199U);
            static const uint8_t scales[5] = {80U, 90U, 100U, 110U, 120U};
            for (size_t i = 0U; i < 5U; ++i) {
                char label[8] = {' ', ' ', ' ', '%', '\0'};
                uint8_t digits = scales[i];
                size_t digit = 3U;
                do {
                    label[--digit] = (char)('0' + digits % 10U);
                    digits = (uint8_t)(digits / 10U);
                } while (digits != 0U && digit != 0U);
                desktop_settings_draw_button(text_x + (uint64_t)i * 68U,
                    content_y + 227U, 62U, 27U, label,
                    desktop_settings.ui_scale_percent == scales[i]);
            }

            graphics_draw_text(text_x, content_y + 262U,
                "SOFTWARE ROTATION", 1U, 142U, 174U, 199U);
            static const uint32_t rotations[4] = {0U, 90U, 180U, 270U};
            for (size_t i = 0U; i < 4U; ++i) {
                char label[8] = {' ', ' ', ' ', ' ', '\0'};
                uint32_t degrees = rotations[i];
                size_t digit = 3U;
                do {
                    label[--digit] = (char)('0' + degrees % 10U);
                    degrees /= 10U;
                } while (degrees != 0U && digit != 0U);
                desktop_settings_draw_button(text_x + (uint64_t)i * 72U,
                    content_y + 278U, 66U, 27U, label,
                    display != NULL &&
                    display->upright_rotation == (uint32_t)i);
            }

            graphics_draw_text(text_x, content_y + 313U,
                "SOFTWARE BRIGHTNESS", 1U, 142U, 174U, 199U);
            graphics_draw_text(text_x + 330U, content_y + 313U,
                "NIGHT LIGHT / COLOR TEMP", 1U, 142U, 174U, 199U);
            static const uint8_t brightness_levels[3] = {50U, 75U, 100U};
            static const char *const brightness_labels[3] = {
                "50%", "75%", "100%"
            };
            for (size_t i = 0U; i < 3U; ++i) {
                desktop_settings_draw_button(text_x + (uint64_t)i * 82U,
                    content_y + 329U, 76U, 27U, brightness_labels[i],
                    display != NULL &&
                    display->brightness_percent == brightness_levels[i]);
            }
            static const uint16_t color_temperatures[3] = {
                6500U, 4500U, 3000U
            };
            static const char *const temperature_labels[3] = {
                "6500K", "4500K", "3000K"
            };
            for (size_t i = 0U; i < 3U; ++i) {
                desktop_settings_draw_button(text_x + 330U + (uint64_t)i * 82U,
                    content_y + 329U, 76U, 27U, temperature_labels[i],
                    display != NULL &&
                    display->color_temperature_kelvin ==
                        color_temperatures[i]);
            }
            graphics_draw_text(text_x, content_y + 365U,
                "ROTATION, BRIGHTNESS AND NIGHT LIGHT ARE SOFTWARE EFFECTS.",
                1U, 171U, 191U, 211U);
            if (display != NULL) {
                const char *layout = display->monitor_count > 1U
                    ? (display->topology == NEXUS_DISPLAY_TOPOLOGY_MIRRORED
                        ? "CURRENT LAYOUT: MIRRORED"
                        : "CURRENT LAYOUT: EXTENDED")
                    : "CURRENT LAYOUT: ONE ACTIVE DISPLAY";
                graphics_draw_text(text_x, content_y + 383U, layout,
                                   1U, 171U, 191U, 211U);
            }
            if (nexus_display_topology_available()) {
                desktop_settings_draw_button(text_x, content_y + 402U,
                    88U, 27U, "EXTENDED",
                    display != NULL &&
                    display->topology == NEXUS_DISPLAY_TOPOLOGY_EXTENDED);
                desktop_settings_draw_button(text_x + 96U, content_y + 402U,
                    88U, 27U, "MIRROR",
                    display != NULL &&
                    display->topology == NEXUS_DISPLAY_TOPOLOGY_MIRRORED);
                graphics_draw_text(text_x + 210U, content_y + 410U,
                    "CHANGE OUTPUT LAYOUT", 1U, 171U, 191U, 211U);
            } else {
                graphics_draw_text(text_x, content_y + 402U,
                    "LAYOUT CONTROL UNAVAILABLE ON THIS DISPLAY BACKEND",
                    1U, 171U, 191U, 211U);
            }
            graphics_draw_text(text_x, content_y + 432U,
                gpu_render_path_name(), 1U, 108U, 216U, 229U);
        } else if (settings_page == SETTINGS_INPUT) {
            desktop_settings_draw_heading(text_x, content_y,
                "INPUT", "Tune pointer movement and mouse behavior.");
            graphics_draw_text(text_x, content_y + 66U, "MOUSE SENSITIVITY",
                               1U, 142U, 174U, 199U);
            static const uint8_t speeds[7] = {
                50U, 75U, 100U, 125U, 150U, 175U, 200U
            };
            for (size_t i = 0U; i < 7U; ++i) {
                char label[8] = {
                    (char)('0' + speeds[i] / 100U),
                    (char)('0' + (speeds[i] / 10U) % 10U),
                    (char)('0' + speeds[i] % 10U), '%', '\0'
                };
                desktop_settings_draw_button(text_x + (uint64_t)i * 70U,
                    content_y + 83U, 64U, 30U, label,
                    desktop_settings.mouse_sensitivity_percent == speeds[i]);
            }
            graphics_draw_text(text_x, content_y + 140U, "SCROLL SPEED",
                               1U, 142U, 174U, 199U);
            for (uint8_t i = 1U; i <= 5U; ++i) {
                static const char *const labels[5] = {
                    "SLOW", "LOW", "MED", "FAST", "MAX"
                };
                const char *label = labels[i - 1U];
                desktop_settings_draw_button(text_x + (uint64_t)(i - 1U) * 82U,
                    content_y + 157U, 74U, 30U, label,
                    desktop_settings.scroll_speed == i);
            }
            graphics_draw_text(text_x, content_y + 216U, "MOUSE HANDEDNESS",
                               1U, 142U, 174U, 199U);
            desktop_settings_draw_button(text_x, content_y + 233U,
                170U, 32U,
                desktop_settings.left_handed_mouse
                    ? "LEFT-HANDED" : "RIGHT-HANDED",
                desktop_settings.left_handed_mouse);
            graphics_draw_text(text_x + 194U, content_y + 244U,
                "PRIMARY BUTTON SWAPS", 1U, 171U, 191U, 211U);
            graphics_draw_text(text_x, content_y + 289U,
                "KEYBOARD LAYOUT: US QWERTY", 1U, 108U, 216U, 229U);
            graphics_draw_text(text_x, content_y + 313U,
                "USB AND PS/2 KEYBOARDS USE THE SAME INPUT PATH.",
                1U, 142U, 174U, 199U);
        } else if (settings_page == SETTINGS_ACCESSIBILITY) {
            desktop_settings_draw_heading(text_x, content_y,
                "ACCESSIBILITY", "Improve readability and pointer visibility.");
            graphics_draw_text(text_x, content_y + 66U, "HIGH CONTRAST MODE",
                               1U, 142U, 174U, 199U);
            desktop_settings_draw_button(text_x, content_y + 83U,
                160U, 32U,
                desktop_settings.high_contrast ? "HIGH CONTRAST ON" : "HIGH CONTRAST OFF",
                desktop_settings.high_contrast);
            graphics_draw_text(text_x, content_y + 143U, "TEXT SIZE PRESETS",
                               1U, 142U, 174U, 199U);
            desktop_settings_draw_button(text_x, content_y + 160U,
                100U, 30U, "STANDARD",
                desktop_settings.ui_scale_percent == 100U);
            desktop_settings_draw_button(text_x + 112U, content_y + 160U,
                100U, 30U, "LARGE",
                desktop_settings.ui_scale_percent == 110U);
            desktop_settings_draw_button(text_x + 224U, content_y + 160U,
                100U, 30U, "EXTRA LARGE",
                desktop_settings.ui_scale_percent == 120U);
            graphics_draw_text(text_x, content_y + 220U, "POINTER SIZE",
                               1U, 142U, 174U, 199U);
            for (uint8_t i = 1U; i <= 3U; ++i) {
                desktop_settings_draw_button(text_x + (uint64_t)(i - 1U) * 104U,
                    content_y + 237U, 96U, 30U,
                    i == 1U ? "SMALL" : (i == 2U ? "NORMAL" : "LARGE"),
                    desktop_settings.cursor_size == i);
            }
            graphics_draw_text(text_x, content_y + 296U,
                "LARGE TEXT AND POINTER CHANGES APPLY IMMEDIATELY.",
                1U, 108U, 216U, 229U);
        } else if (settings_page == SETTINGS_SYSTEM) {
            desktop_settings_draw_heading(text_x, content_y,
                "SYSTEM", "Sound, connectivity and system status.");
            graphics_draw_text(text_x, content_y + 66U, "MASTER VOLUME",
                               1U, 142U, 174U, 199U);
            static const uint8_t volumes[5] = {0U, 25U, 50U, 75U, 100U};
            for (size_t i = 0U; i < 5U; ++i) {
                char label[8] = {
                    (char)('0' + volumes[i] / 100U),
                    (char)('0' + (volumes[i] / 10U) % 10U),
                    (char)('0' + volumes[i] % 10U), '%', '\0'
                };
                desktop_settings_draw_button(text_x + (uint64_t)i * 82U,
                    content_y + 83U, 74U, 30U, label,
                    desktop_settings.volume_percent == volumes[i]);
            }
            graphics_draw_text(text_x, content_y + 137U,
                ac97_is_ready()
                    ? "AC97 AUDIO DEVICE READY - MASTER VOLUME CONTROL ENABLED"
                    : "NO COMPATIBLE AC97 AUDIO DEVICE - VOLUME SAVED FOR LATER",
                1U, ac97_is_ready() ? 108U : 231U,
                ac97_is_ready() ? 216U : 183U,
                ac97_is_ready() ? 229U : 127U);
            struct nexus_net_info info;
            const char *network_status = "NO NETWORK ADAPTER";
            if (net_get_info(&info) && info.interface_ready)
                network_status = !info.link_up ? "ETHERNET LINK DOWN"
                    : (info.ipv4_configured ? "ETHERNET CONNECTED"
                                            : "ETHERNET WAITING FOR DHCP");
            graphics_draw_text(text_x, content_y + 184U, "NETWORK",
                               1U, 142U, 174U, 199U);
            graphics_draw_text(text_x + 84U, content_y + 184U,
                network_status, 1U, 108U, 216U, 229U);
            const char *wifi_status = "WI-FI NOT DETECTED";
            if (wifi_available()) {
                switch (wifi_get_state()) {
                    case NEXUS_WIFI_READY: wifi_status = "RADIO READY"; break;
                    case NEXUS_WIFI_SCANNING: wifi_status = "SCANNING"; break;
                    case NEXUS_WIFI_CONNECTING: wifi_status = "CONNECTING"; break;
                    case NEXUS_WIFI_CONNECTED: wifi_status = "CONNECTED"; break;
                    case NEXUS_WIFI_FAILED: wifi_status = "RADIO ERROR"; break;
                    default: wifi_status = "RADIO UNAVAILABLE"; break;
                }
            } else if (wifi_pci_candidate_count() != 0U) {
                wifi_status = "DEVICE FOUND - DRIVER NEEDED";
            }
            graphics_draw_text(text_x, content_y + 211U, "WI-FI",
                               1U, 142U, 174U, 199U);
            graphics_draw_text(text_x + 84U, content_y + 211U,
                wifi_status, 1U, 108U, 216U, 229U);
            char mem_line[64];
            format_labeled_u64("FREE MEMORY: ", memory_free_bytes(), mem_line);
            graphics_draw_text(text_x, content_y + 252U,
                mem_line, 1U, 231U, 239U, 247U);
            format_labeled_u64("UPTIME: ", timer_ticks() / 100U, mem_line);
            graphics_draw_text(text_x, content_y + 276U,
                mem_line, 1U, 171U, 191U, 211U);
            graphics_draw_text(text_x, content_y + 310U,
                desktop_preferences_persistent
                    ? "PREFERENCES ARE STORED ON NEXUS DATA"
                    : "PREFERENCES ARE NOT YET STORED PERSISTENTLY",
                1U, desktop_preferences_persistent ? 108U : 231U,
                desktop_preferences_persistent ? 216U : 183U,
                desktop_preferences_persistent ? 229U : 127U);
        } else if (settings_page == SETTINGS_DEVICES) {
            desktop_settings_draw_heading(text_x, content_y,
                "DEVICES", "Detected hardware, active driver path and capabilities.");
            desktop_draw_hardware_overview(text_x, content_y + 58U);
        } else if (settings_page == SETTINGS_NETWORK) {
            char line[96];
            desktop_settings_draw_heading(text_x, content_y,
                "NETWORK", "Adapter status and available wireless operations.");
            struct nexus_net_info network;
            const bool ethernet = net_get_info(&network) && network.interface_ready;
            graphics_draw_text(text_x, content_y + 64U, "ETHERNET",
                               1U, 142U, 174U, 199U);
            graphics_draw_text(text_x + 100U, content_y + 64U,
                !ethernet ? "NO ACTIVE ETHERNET INTERFACE"
                    : (!network.link_up ? "LINK DOWN"
                        : (network.ipv4_configured ? "CONNECTED / DHCP READY"
                                                  : "LINK UP / WAITING FOR DHCP")),
                1U, 108U, 216U, 229U);
            if (ethernet) {
                graphics_draw_text(text_x, content_y + 89U,
                    network.interface_name, 1U, 239U, 247U, 255U);
                graphics_draw_text(text_x + 110U, content_y + 89U,
                    network.ipv4_configured ? "IPV4 CONFIGURED" : "NO IPV4 ADDRESS",
                    1U, 171U, 191U, 211U);
            }
            const char *wifi_status = "NO RADIO DRIVER";
            if (wifi_available()) {
                switch (wifi_get_state()) {
                    case NEXUS_WIFI_READY: wifi_status = "READY"; break;
                    case NEXUS_WIFI_SCANNING: wifi_status = "SCANNING"; break;
                    case NEXUS_WIFI_CONNECTING: wifi_status = "CONNECTING"; break;
                    case NEXUS_WIFI_CONNECTED: wifi_status = "CONNECTED"; break;
                    case NEXUS_WIFI_FAILED: wifi_status = "RADIO ERROR"; break;
                    default: wifi_status = "UNAVAILABLE"; break;
                }
            } else if (wifi_pci_candidate_count() != 0U) {
                wifi_status = "ADAPTER DETECTED / DRIVER NEEDED";
            }
            graphics_draw_text(text_x, content_y + 132U, "WI-FI",
                               1U, 142U, 174U, 199U);
            graphics_draw_text(text_x + 100U, content_y + 132U,
                wifi_status, 1U, 108U, 216U, 229U);
            format_labeled_u64("SCAN RESULTS: ", wifi_scan_result_count(), line);
            graphics_draw_text(text_x, content_y + 160U, line,
                               1U, 171U, 191U, 211U);
            const bool region_selected =
                wifi_get_regulatory_domain() != NEXUS_WIFI_REGDOMAIN_UNKNOWN;
            desktop_settings_draw_button(text_x, content_y + 190U,
                136U, 32U,
                !wifi_band_scan_available() ? "NO RADIO"
                    : (region_selected ? "SCAN 2.4 GHZ" : "REGION FIRST"),
                wifi_band_scan_available() && region_selected);
            desktop_settings_draw_button(text_x + 145U, content_y + 190U,
                104U, 32U,
                !wifi_available() ? "NO RADIO"
                    : (region_selected ? "SCAN ALL" : "REGION FIRST"),
                wifi_available() && region_selected);
            graphics_draw_text(text_x, content_y + 228U,
                "REGULATORY REGION",
                1U, 171U, 191U, 211U);
            const enum nexus_wifi_regulatory_domain wifi_region =
                wifi_get_regulatory_domain();
            desktop_settings_draw_button(text_x, content_y + 238U,
                84U, 24U, "US / FCC",
                wifi_region == NEXUS_WIFI_REGDOMAIN_FCC);
            desktop_settings_draw_button(text_x + 91U, content_y + 238U,
                84U, 24U, "EU / ETSI",
                wifi_region == NEXUS_WIFI_REGDOMAIN_ETSI);
            desktop_settings_draw_button(text_x + 182U, content_y + 238U,
                84U, 24U, "JAPAN",
                wifi_region == NEXUS_WIFI_REGDOMAIN_JAPAN);
            if (wifi_scan_result_count() == 0U) {
                graphics_draw_text(text_x, content_y + 266U,
                    "NO WI-FI SCAN RESULTS YET.",
                    1U, 171U, 191U, 211U);
                desktop_wifi_network_selected = false;
            } else {
                const size_t visible_results =
                    wifi_scan_result_count() < DESKTOP_WIFI_VISIBLE_NETWORKS
                        ? wifi_scan_result_count()
                        : DESKTOP_WIFI_VISIBLE_NETWORKS;
                if (desktop_wifi_selected_network >= wifi_scan_result_count()) {
                    desktop_wifi_selected_network = 0U;
                    desktop_wifi_network_selected = false;
                }
                for (size_t i = 0U; i < visible_results; ++i) {
                    struct nexus_wifi_network result;
                    char result_line[96];
                    if (!wifi_scan_result_at(i, &result)) continue;
                    if (desktop_wifi_network_selected &&
                        i == desktop_wifi_selected_network) {
                        graphics_fill_rect(text_x - 4U,
                            content_y + 262U + i * 20U, 494U, 19U,
                            34U, 78U, 105U);
                    }
                    desktop_wifi_format_scan_result(&result, result_line);
                    graphics_draw_text(text_x, content_y + 266U + i * 20U,
                        result_line, 1U, 225U, 235U, 245U);
                }
                if (wifi_scan_result_count() > visible_results) {
                    format_labeled_u64("MORE NETWORKS: ",
                        wifi_scan_result_count() - visible_results, line);
                    graphics_draw_text(text_x + 310U, content_y + 266U,
                        line, 1U, 171U, 191U, 211U);
                }
            }

            graphics_draw_text(text_x, content_y + 365U, "PASSWORD",
                               1U, 142U, 174U, 199U);
            graphics_fill_rect(text_x + 90U, content_y + 352U,
                               246U, 27U, 15U, 27U, 43U);
            graphics_draw_rect(text_x + 90U, content_y + 352U,
                               246U, 27U,
                desktop_wifi_password_focus ? 108U : 63U,
                desktop_wifi_password_focus ? 216U : 98U,
                desktop_wifi_password_focus ? 229U : 130U);
            char masked_password[NEXUS_WIFI_PASSPHRASE_MAX + 1U];
            for (size_t i = 0U; i < desktop_wifi_passphrase_length; ++i)
                masked_password[i] = '*';
            masked_password[desktop_wifi_passphrase_length] = '\0';
            graphics_draw_text(text_x + 98U, content_y + 360U,
                masked_password[0] != '\0' ? masked_password : "TYPE PASSWORD",
                1U, 225U, 235U, 245U);
            desktop_settings_draw_button(text_x + 354U, content_y + 352U,
                132U, 27U,
                wifi_get_state() == NEXUS_WIFI_CONNECTED
                    ? "DISCONNECT" : "CONNECT",
                desktop_wifi_network_selected ||
                    wifi_get_state() == NEXUS_WIFI_CONNECTED);
            graphics_draw_text(text_x, content_y + 392U,
                desktop_wifi_status_message, 1U, 108U, 216U, 229U);
            graphics_draw_text(text_x, content_y + 415U,
                "PASSWORD IS USED FOR THIS REQUEST ONLY; IT IS NOT SAVED.",
                1U, 171U, 191U, 211U);
        } else if (settings_page == SETTINGS_BLUETOOTH) {
            desktop_settings_draw_heading(text_x, content_y,
                "BLUETOOTH", "Pair keyboards, mice and other supported Bluetooth devices.");
            desktop_bluetooth_draw(text_x, content_y + 70U);
        } else if (settings_page == SETTINGS_STORAGE) {
            char line[96], number[24];
            desktop_settings_draw_heading(text_x, content_y,
                "STORAGE", "Detected block devices and controller inventory.");
            format_labeled_u64("BLOCK DEVICES: ", blockdev_count(), line);
            graphics_draw_text(text_x, content_y + 64U, line,
                               1U, 239U, 247U, 255U);
            format_labeled_u64("STORAGE CONTROLLERS: ",
                storage_controller_count(), line);
            graphics_draw_text(text_x, content_y + 88U, line,
                               1U, 171U, 191U, 211U);
            const size_t drives = blockdev_count() < 6U
                ? blockdev_count() : 6U;
            for (size_t i = 0U; i < drives; ++i) {
                const struct nexus_block_device *drive = blockdev_at(i);
                if (drive == NULL) continue;
                format_u64(i + 1U, number);
                line[0] = '\0';
                size_t used = 0U;
                hardware_append_text(line, sizeof(line), &used, "DISK ");
                hardware_append_text(line, sizeof(line), &used, number);
                hardware_append_text(line, sizeof(line), &used, ": ");
                hardware_append_text(line, sizeof(line), &used,
                                     drive->model[0] != '\0'
                                         ? drive->model : drive->name);
                graphics_draw_text(text_x, content_y + 126U +
                    (uint64_t)i * 38U, line, 1U, 239U, 247U, 255U);
                graphics_draw_text(text_x + 18U, content_y + 145U +
                    (uint64_t)i * 38U,
                    drive->flags & NEXUS_BLOCKDEV_READ_ONLY
                        ? "READ-ONLY DEVICE"
                        : "REGISTERED BLOCK DEVICE",
                    1U, 171U, 191U, 211U);
            }
            if (drives == 0U)
                graphics_draw_text(text_x, content_y + 126U,
                    "NO STORAGE DEVICES REGISTERED",
                    1U, 231U, 183U, 127U);
            if (blockdev_count() > drives)
                graphics_draw_text(text_x, content_y + 378U,
                    "MORE DRIVES ARE AVAILABLE IN THE INSTALLER TARGET LIST.",
                    1U, 171U, 191U, 211U);
        } else if (settings_page == SETTINGS_POWER) {
            desktop_settings_draw_heading(text_x, content_y,
                "POWER", "Power-management capabilities currently detected.");
            graphics_draw_text(text_x, content_y + 68U,
                "CPU POWER STATES: BASIC TIMER / SCHEDULER ONLY",
                1U, 171U, 191U, 211U);
            graphics_draw_text(text_x, content_y + 104U,
                "SUSPEND AND HIBERNATE: NOT IMPLEMENTED",
                1U, 231U, 183U, 127U);
            graphics_draw_text(text_x, content_y + 140U,
                "BATTERY TELEMETRY: NO ACPI BATTERY DRIVER",
                1U, 231U, 183U, 127U);
            graphics_draw_text(text_x, content_y + 176U,
                "THERMAL / FAN CONTROL: NOT IMPLEMENTED",
                1U, 231U, 183U, 127U);
            graphics_draw_text(text_x, content_y + 224U,
                "NEXUS WILL NOT OFFER SLEEP CONTROLS UNTIL A",
                1U, 171U, 191U, 211U);
            graphics_draw_text(text_x, content_y + 245U,
                "PLATFORM DRIVER CAN COMPLETE THEM SAFELY.",
                1U, 171U, 191U, 211U);
        } else if (settings_page == SETTINGS_SECURITY) {
            desktop_settings_draw_heading(text_x, content_y,
                "SECURITY", "Runtime protection and trust capabilities.");
            graphics_draw_text(text_x, content_y + 66U,
                "SECURE BOOT: NOT SUPPORTED",
                1U, 231U, 183U, 127U);
            graphics_draw_text(text_x, content_y + 98U,
                "HTTPS CERTIFICATE CHECKING: FAIL-CLOSED",
                1U, 108U, 216U, 229U);
            graphics_draw_text(text_x, content_y + 124U,
                "TRUST BUNDLE: NEXUS.CRT IN NEXUS DATA ROOT",
                1U, 171U, 191U, 211U);
            graphics_draw_text(text_x, content_y + 164U,
                "INSTALLER WRITES REQUIRE EXPLICIT TARGET ID",
                1U, 108U, 216U, 229U);
            graphics_draw_text(text_x, content_y + 188U,
                "AND A SEPARATE ERASE CONFIRMATION.",
                1U, 108U, 216U, 229U);
            graphics_draw_text(text_x, content_y + 236U,
                "USER ACCOUNTS AND A FULL PERMISSION MODEL",
                1U, 231U, 183U, 127U);
            graphics_draw_text(text_x, content_y + 257U,
                "ARE NOT YET IMPLEMENTED.",
                1U, 231U, 183U, 127U);
        } else if (settings_page == SETTINGS_APPS) {
            char line[96];
            desktop_settings_draw_heading(text_x, content_y,
                "APPLICATIONS", "App catalog and native application support.");
            format_labeled_u64("STORE CATALOG ENTRIES: ",
                nexus_store_count(), line);
            graphics_draw_text(text_x, content_y + 66U, line,
                               1U, 239U, 247U, 255U);
            size_t native_count = 0U;
            for (size_t i = 0U; i < nexus_store_count(); ++i) {
                const struct nexus_store_application *app =
                    nexus_store_application_at(i);
                if (app != NULL &&
                    app->delivery == NEXUS_STORE_DELIVERY_NATIVE_CLIENT)
                    ++native_count;
            }
            format_labeled_u64("BUNDLED NATIVE DEMOS: ", native_count, line);
            graphics_draw_text(text_x, content_y + 92U, line,
                               1U, 171U, 191U, 211U);
            graphics_draw_text(text_x, content_y + 139U,
                "NATIVE APPS: STATIC ELF64 / NEXUS ABI",
                1U, 108U, 216U, 229U);
            graphics_draw_text(text_x, content_y + 165U,
                "GENERAL WINDOWS EXE AND LINUX APP RUNTIMES",
                1U, 231U, 183U, 127U);
            graphics_draw_text(text_x, content_y + 188U,
                "ARE NOT AVAILABLE.",
                1U, 231U, 183U, 127U);
            graphics_draw_text(text_x, content_y + 230U,
                "SIGNED PACKAGE INSTALLS REQUIRE A PRODUCTION",
                1U, 171U, 191U, 211U);
            graphics_draw_text(text_x, content_y + 253U,
                "ED25519 VERIFIER AND RELEASE TRUST KEY.",
                1U, 171U, 191U, 211U);
        } else if (settings_page == SETTINGS_ABOUT) {
            char line[96];
            desktop_settings_draw_heading(text_x, content_y,
                "ABOUT NEXUS", "System identity and live hardware summary.");
            graphics_draw_text(text_x, content_y + 66U,
                "NEXUS ORIGINAL KERNEL / X86-64",
                1U, 239U, 247U, 255U);
            const struct nexus_cpu_info *cpu = nexus_cpu_get_info();
            graphics_draw_text(text_x, content_y + 96U,
                cpu != NULL && cpu->brand[0] != '\0'
                    ? cpu->brand : "CPU BRAND NOT AVAILABLE",
                1U, 171U, 191U, 211U);
            format_labeled_u64("FRAMEBUFFER WIDTH: ", screen_width, line);
            graphics_draw_text(text_x, content_y + 133U, line,
                               1U, 171U, 191U, 211U);
            format_labeled_u64("FRAMEBUFFER HEIGHT: ", screen_height, line);
            graphics_draw_text(text_x, content_y + 153U, line,
                               1U, 171U, 191U, 211U);
            format_labeled_u64("FREE MEMORY: ", memory_free_bytes(), line);
            graphics_draw_text(text_x, content_y + 160U, line,
                               1U, 171U, 191U, 211U);
            format_labeled_u64("UPTIME TICKS: ", timer_ticks(), line);
            graphics_draw_text(text_x, content_y + 186U, line,
                               1U, 171U, 191U, 211U);
            graphics_draw_text(text_x, content_y + 232U,
                gpu_render_path_name(), 1U, 108U, 216U, 229U);
            graphics_draw_text(text_x, content_y + 260U,
                desktop_preferences_persistent
                    ? "PREFERENCES STORED ON NEXUS DATA"
                    : "PREFERENCES MAY BE VOLATILE",
                1U, desktop_preferences_persistent ? 108U : 231U,
                desktop_preferences_persistent ? 216U : 183U,
                desktop_preferences_persistent ? 229U : 127U);
        }
    } else if (active_view == DESKTOP_STORE) {
        graphics_draw_text_aa(text_x, text_y, "NEXUS APP STORE",
                              163840U, 239U, 249U, 255U);
        graphics_draw_text(text_x, text_y + 27U,
            "NATIVE APPS + POPULAR PRODUCTIVITY / WEB APPS",
            1U, 170U, 191U, 211U);
        const uint64_t list_x = text_x;
        const uint64_t list_y = text_y + 56U;
        const uint64_t detail_x = text_x + 330U;
        const uint64_t detail_width = panel_width > 370U
            ? panel_width - 370U : 210U;
        const size_t count = nexus_store_count();
        const size_t visible_count = count < DESKTOP_STORE_VISIBLE_ROWS
            ? count : DESKTOP_STORE_VISIBLE_ROWS;
        if (store_selected_index >= count) store_selected_index = count - 1U;
        if (store_selected_index < store_first_index)
            store_first_index = store_selected_index;
        if (store_selected_index >= store_first_index + visible_count)
            store_first_index = store_selected_index - visible_count + 1U;
        if (store_first_index + visible_count > count)
            store_first_index = count - visible_count;
        for (size_t row = 0U; row < visible_count; ++row) {
            const size_t i = store_first_index + row;
            const struct nexus_store_application *app =
                nexus_store_application_at(i);
            if (app == NULL) continue;
            const uint64_t row_y = list_y + (uint64_t)row * 40U;
            const bool row_selected = i == store_selected_index;
            const bool row_hovered = desktop_pointer_inside(
                list_x, row_y, 310U, 34U);
            const bool row_emphasized = row_selected || row_hovered;
            graphics_blend_round_rect(list_x, row_y, 310U, 34U, 7U,
                row_emphasized
                    ? desktop_accent_palette[desktop_settings.accent][0]
                    : (desktop_theme_is_light() ? 232U : 24U),
                row_emphasized
                    ? desktop_accent_palette[desktop_settings.accent][1]
                    : (desktop_theme_is_light() ? 239U : 41U),
                row_emphasized
                    ? desktop_accent_palette[desktop_settings.accent][2]
                    : (desktop_theme_is_light() ? 246U : 65U), 245U);
            graphics_round_rect(list_x, row_y, 310U, 34U, 7U,
                desktop_theme_is_light() ? 175U : 65U,
                desktop_theme_is_light() ? 192U : 98U,
                desktop_theme_is_light() ? 211U : 133U);
            graphics_fill_rect(list_x + 8U, row_y + 7U, 4U, 20U,
                i == 0U ? 45U : (i == 1U ? 117U : 82U),
                i == 0U ? 177U : (i == 1U ? 136U : 198U),
                i == 0U ? 202U : (i == 1U ? 244U : 155U));
            graphics_draw_text(list_x + 20U, row_y + 8U, app->name, 1U,
                desktop_theme_is_light() ? 40U : 239U,
                desktop_theme_is_light() ? 56U : 247U,
                desktop_theme_is_light() ? 78U : 255U);
            graphics_draw_text(list_x + 20U, row_y + 22U, app->category, 1U,
                desktop_theme_is_light() ? 91U : 151U,
                desktop_theme_is_light() ? 108U : 180U,
                desktop_theme_is_light() ? 131U : 201U);
            const bool native_app =
                app->delivery == NEXUS_STORE_DELIVERY_NATIVE_CLIENT;
            graphics_draw_text(list_x + 218U, row_y + 13U,
                native_app
                    ? (store_installed[i] ? "BUNDLED" : "MISSING")
                    : (store_installed[i] ? "ADDED" : "WEB APP"),
                1U, store_installed[i] ? 108U : 170U,
                store_installed[i] ? 216U : 191U,
                store_installed[i] ? 229U : 211U);
        }

        graphics_blend_round_rect(detail_x, list_y, detail_width, 254U, 9U,
            desktop_theme_is_light() ? 239U : 19U,
            desktop_theme_is_light() ? 244U : 32U,
            desktop_theme_is_light() ? 250U : 51U, 245U);
        graphics_round_rect(detail_x, list_y, detail_width, 254U, 9U,
            desktop_theme_is_light() ? 178U : 68U,
            desktop_theme_is_light() ? 194U : 104U,
            desktop_theme_is_light() ? 214U : 142U);
        const struct nexus_store_application *selected =
            nexus_store_application_at(store_selected_index);
        if (selected != NULL) {
            graphics_draw_text(detail_x + 14U, list_y + 18U,
                selected->name, 2U, 239U, 249U, 255U);
            graphics_draw_text(detail_x + 14U, list_y + 43U,
                selected->publisher, 1U, 170U, 191U, 211U);
            graphics_draw_text(detail_x + 14U, list_y + 69U,
                selected->description, 1U, 233U, 243U, 252U);
            const bool native_app =
                selected->delivery == NEXUS_STORE_DELIVERY_NATIVE_CLIENT;
            graphics_draw_text(detail_x + 14U, list_y + 100U,
                native_app
                    ? "DELIVERY: BUNDLED NEXUS ELF APPLICATION"
                    : "DELIVERY: OFFICIAL HTTPS WEBSITE / WEB APP SHORTCUT", 1U,
                108U, 216U, 229U);
            graphics_draw_text(detail_x + 14U, list_y + 123U,
                native_app
                    ? "RUNS ON THE NEXUS NATIVE ABI"
                    : "WEB APP; NATIVE DESKTOP INSTALL NOT AVAILABLE", 1U,
                native_app ? 108U : 239U,
                native_app ? 216U : 177U,
                native_app ? 229U : 119U);
            graphics_draw_text(detail_x + 14U, list_y + 146U,
                selected->native_status, 1U,
                170U, 191U, 211U);
            graphics_draw_text(detail_x + 14U, list_y + 182U,
                native_app
                    ? (store_installed[store_selected_index]
                        ? "BUNDLED SYSTEM APP - READ ONLY"
                        : "SYSTEM APP MISSING FROM IMAGE")
                    : (store_installed[store_selected_index]
                        ? "SHORTCUT INSTALLED" : "SHORTCUT NOT INSTALLED"),
                1U, store_installed[store_selected_index] ? 108U : 239U,
                store_installed[store_selected_index] ? 216U : 177U,
                store_installed[store_selected_index] ? 229U : 119U);
        }
        graphics_blend_round_rect(detail_x, list_y + 194U, 108U, 28U, 6U,
            40U, 111U, 99U, 245U);
        graphics_round_rect(detail_x, list_y + 194U, 108U, 28U, 6U,
            82U, 198U, 155U);
        const struct nexus_store_application *selected_action =
            nexus_store_application_at(store_selected_index);
        const bool selected_native = selected_action != NULL &&
            selected_action->delivery == NEXUS_STORE_DELIVERY_NATIVE_CLIENT;
        graphics_draw_text(detail_x + 13U, list_y + 204U,
            selected_native ? "RUN APP" : "ADD SHORTCUT",
            1U, 245U, 250U, 255U);
        graphics_blend_round_rect(detail_x + 118U, list_y + 194U,
            108U, 28U, 6U, 43U, 63U, 91U, 245U);
        graphics_round_rect(detail_x + 118U, list_y + 194U,
            108U, 28U, 6U, 117U, 136U, 244U);
        graphics_draw_text(detail_x + 133U, list_y + 204U,
            selected_native ? "OPEN FILES" : "OPEN WEBSITE",
            1U, 245U, 250U, 255U);
        graphics_blend_round_rect(detail_x, list_y + 228U, 108U, 22U, 5U,
            76U, 41U, 48U, 245U);
        graphics_round_rect(detail_x, list_y + 228U, 108U, 22U, 5U,
            177U, 67U, 80U);
        graphics_draw_text(detail_x + 23U, list_y + 235U,
            selected_native ? "READ ONLY" : "REMOVE LINK",
            1U, 255U, 239U, 241U);
        graphics_draw_text(text_x, text_y + 310U, store_status, 1U,
            170U, 225U, 190U);
        graphics_draw_text(text_x, text_y + 334U,
            "I RUN / ADD   ENTER OPEN   U REMOVE WEB LINK   ESC HOME",
            1U, 151U, 178U, 201U);
        graphics_draw_text(text_x, text_y + 356U,
            "WEB ENTRIES ARE SHORTCUTS; MODERN JS / MEDIA FEATURES ARE LIMITED",
            1U, 239U, 177U, 119U);
        graphics_draw_text(text_x, text_y + 378U,
            "UP/DOWN OR PGUP/PGDN TO BROWSE THE FULL CATALOGUE",
            1U, 151U, 178U, 201U);
    } else if (active_view == DESKTOP_MONITOR) {
        desktop_monitor_draw(text_x, text_y, panel_width);
    } else if (active_view == DESKTOP_BROWSER) {
        graphics_draw_text(text_x, text_y, "NEXUS BROWSER - WEB SEARCH + SECURE WEB",
                           2, 239, 249, 255);
        graphics_draw_text(text_x, text_y + 38U, "SEARCH / URL:",
                           1, 108, 216, 229);
        graphics_draw_text(text_x + 92U, text_y + 38U, browser_address,
                           1, 239, 249, 255);
        graphics_draw_text(text_x, text_y + 66U, browser_status,
                           1, 170, 225, 190);
        for (size_t row = 0U; row < NEXUS_BROWSER_VISIBLE_LINES; ++row) {
            const size_t line = browser_line_scroll + row;
            if (line >= browser_line_count) break;
            graphics_draw_text(text_x, text_y + 108U + row * 24U,
                               browser_lines[line], 1,
                               233, 243, 252);
        }
        if (browser_content_truncated)
            graphics_draw_text(text_x + 360U, text_y + 66U,
                               "TRUNCATED", 1, 239, 177, 119);
        graphics_draw_text(text_x, text_y + 360U,
                           "UP/DOWN SELECT RESULT  ENTER OPEN/SEARCH  PGUP/PGDN SCROLL",
                           1, 170, 191, 211);
        graphics_draw_text(text_x, text_y + 382U,
                           "HTTPS TLS 1.3 / HTTP 1.1  HTML TEXT + SEARCH RESULTS",
                           1, 239, 177, 119);
        graphics_blend_round_rect(text_x + 420U, text_y + 398U,
                                  112U, 28U, 7U,
                                  browser_download_ready ? 45U : 35U,
                                  browser_download_ready ? 177U : 59U,
                                  browser_download_ready ? 202U : 83U, 245U);
        graphics_round_rect(text_x + 420U, text_y + 398U,
                            112U, 28U, 7U, 105U, 133U, 160U);
        graphics_draw_text(text_x + 451U, text_y + 408U, "SAVE  F6",
                           1U, 245U, 250U, 255U);
        graphics_draw_text(text_x, text_y + 406U,
                           browser_download_ready
                               ? "VERIFIED FILE READY TO SAVE"
                               : "STREAM VERIFIED HTTPS DOWNLOADS UP TO 256 MiB",
                           1U, 170U, 191U, 211U);
    } else {
        graphics_draw_text(text_x, text_y, "SYSTEM STATUS",
                           2, 239, 249, 255);

        char line[64];
        format_labeled_u64("MEMORY TOTAL: ", memory_total_bytes(), line);
        graphics_draw_text(text_x, text_y + 42U, line, 1,
                           233, 243, 252);
        format_labeled_u64("MEMORY FREE: ", memory_free_bytes(), line);
        graphics_draw_text(text_x, text_y + 66U, line, 1,
                           170, 225, 190);
        format_labeled_u64("UPTIME SECONDS: ", timer_ticks() / 100U, line);
        graphics_draw_text(text_x, text_y + 90U, line, 1,
                           233, 243, 252);

        struct nexus_net_info info;
        if (net_get_info(&info) && info.interface_ready) {
            const char *network_status = !info.link_up
                ? "LINK DOWN"
                : (info.ipv4_configured ? "CONNECTED" : "DHCP WAITING");
            graphics_draw_text(text_x, text_y + 126U,
                               "NETWORK:", 1, 233U, 243U, 252U);
            graphics_draw_text(text_x + 76U, text_y + 126U,
                               info.interface_medium == NEXUS_NETDEV_MEDIUM_WIFI
                                   ? "WI-FI" : "ETHERNET", 1,
                               119U, 229U, 211U);
            graphics_draw_text(text_x + 160U, text_y + 126U,
                               info.interface_name, 1,
                               233U, 243U, 252U);
            graphics_draw_text(text_x + 260U, text_y + 126U,
                               network_status, 1,
                               info.link_up ? 108U : 239U,
                               info.link_up ? 216U : 177U,
                               info.link_up ? 229U : 119U);
            if (info.ipv4_configured) {
                char address[16];
                format_ipv4_address(info.ipv4, address);
                graphics_draw_text(text_x, text_y + 150U,
                                   "IP ADDRESS:", 1, 233, 243, 252);
                graphics_draw_text(text_x + 100U, text_y + 150U,
                                   address, 1, 170, 225, 190);
                format_ipv4_address(info.gateway, address);
                graphics_draw_text(text_x, text_y + 174U,
                                   "GATEWAY:", 1, 233, 243, 252);
                graphics_draw_text(text_x + 100U, text_y + 174U,
                                   address, 1, 170, 225, 190);
                format_ipv4_address(info.dns_server, address);
                graphics_draw_text(text_x, text_y + 198U,
                                   "DNS SERVER:", 1, 233, 243, 252);
                graphics_draw_text(text_x + 100U, text_y + 198U,
                                   address, 1, 170, 225, 190);
            }
        } else {
            graphics_draw_text(text_x, text_y + 126U,
                               "NETWORK: NO ADAPTER",
                               1, 239, 177, 119);
        }

        if (vfs_root_mounted() && vfs_nxfs_mounted()) {
            graphics_draw_text(text_x, text_y + 234U,
                               vfs_nxfs_writable()
                                   ? "STORAGE: FAT32 + WRITABLE NXFS + RAM"
                                   : "STORAGE: FAT32 + NXFS READ ONLY + RAM",
                               1, 108, 216, 229);
        } else if (vfs_root_mounted()) {
            graphics_draw_text(text_x, text_y + 234U,
                               "STORAGE: FAT32 READ-ONLY + RAM",
                               1, 108, 216, 229);
        } else if (vfs_nxfs_mounted()) {
            graphics_draw_text(text_x, text_y + 234U,
                               vfs_nxfs_writable()
                                   ? "STORAGE: WRITABLE NEXUSFS"
                                   : "STORAGE: NEXUSFS READ ONLY",
                               1, 108, 216, 229);
        } else if (vfs_has_filesystem()) {
            graphics_draw_text(text_x, text_y + 234U,
                               nexus_boot_pack_ready()
                                   ? "STORAGE: SYSTEM PACK + RAM OVERLAY"
                                   : "STORAGE: VOLATILE RAM FILESYSTEM",
                               1, 239, 177, 119);
        } else {
            graphics_draw_text(text_x, text_y + 234U,
                               "STORAGE: NO FILESYSTEM MOUNTED",
                               1, 239, 177, 119);
        }
        const struct nexus_firmware_info *firmware =
            nexus_firmware_get_info();
        graphics_draw_text(text_x, text_y + 258U, "FIRMWARE:",
                           1U, 233U, 243U, 252U);
        graphics_draw_text(text_x + 82U, text_y + 258U,
                           nexus_firmware_type_label(),
                           1U, 119U, 229U, 211U);
        if (firmware->smbios_present) {
            char smbios_version[16] = "SMBIOS ";
            char major[21];
            char minor[21];
            format_u64(firmware->smbios_major, major);
            format_u64(firmware->smbios_minor, minor);
            size_t used = 7U;
            for (size_t i = 0U; major[i] != '\0' &&
                 used < sizeof(smbios_version) - 1U; ++i)
                smbios_version[used++] = major[i];
            smbios_version[used++] = '.';
            for (size_t i = 0U; minor[i] != '\0' &&
                 used < sizeof(smbios_version) - 1U; ++i)
                smbios_version[used++] = minor[i];
            smbios_version[used] = '\0';
            graphics_draw_text(text_x, text_y + 282U, smbios_version,
                               1U, 170U, 225U, 190U);
        } else {
            graphics_draw_text(text_x, text_y + 282U,
                               firmware->acpi_present
                                   ? "ACPI PRESENT - SMBIOS UNAVAILABLE"
                                   : "FIRMWARE TABLES UNAVAILABLE",
                               1U, 239U, 177U, 119U);
        }
        graphics_draw_text(text_x, text_y + 306U,
                           "DISK WRITES ARE DISABLED IN THIS BUILD",
                           1U, 239U, 177U, 119U);
        graphics_draw_text(text_x, text_y + 330U,
                           "ESC RETURNS HOME - STATUS REFRESHES ON INPUT",
                           1U, 170U, 191U, 211U);
    }

    if (!installer_session_mode && active_view != DESKTOP_HOME &&
        !window_maximized && window_snap_state == DESKTOP_SNAP_NONE &&
        panel_width >= 36U && panel_height >= 36U) {
        const uint64_t grip_x = panel_x + panel_width - 17U;
        const uint64_t grip_y = panel_y + panel_height - 17U;
        for (uint64_t line = 0U; line < 3U; ++line) {
            graphics_fill_rect(grip_x + line * 4U, grip_y + 12U,
                               1U, 4U, 125U, 151U, 176U);
            graphics_fill_rect(grip_x + 12U, grip_y + line * 4U,
                               4U, 1U, 125U, 151U, 176U);
        }
    }
    if (!installer_session_mode) {
        desktop_draw_taskbar(bottom_bar);
        desktop_draw_start_menu(bottom_bar);
    }
    if (desktop_context_menu_kind != DESKTOP_CONTEXT_NONE) {
        const uint64_t menu_width = 212U;
        const uint64_t row_height = 28U;
        size_t row_count = desktop_context_menu_kind == DESKTOP_CONTEXT_FILES
            ? 6U : (desktop_context_menu_kind == DESKTOP_CONTEXT_INSTALLER
                ? 3U : 4U);
        const uint64_t menu_height = 34U + row_count * row_height + 8U;
        uint64_t menu_x = desktop_context_menu_x < 0
            ? 0U : (uint64_t)desktop_context_menu_x;
        uint64_t menu_y = desktop_context_menu_y < 0
            ? 0U : (uint64_t)desktop_context_menu_y;
        if (menu_x + menu_width > width)
            menu_x = width > menu_width ? width - menu_width : 0U;
        const uint64_t menu_bottom_limit = installer_session_mode
            ? height : (height > bottom_bar ? height - bottom_bar : height);
        if (menu_y + menu_height > menu_bottom_limit)
            menu_y = menu_bottom_limit > menu_height
                ? menu_bottom_limit - menu_height : 0U;
        graphics_blend_round_rect(menu_x + 4U, menu_y + 5U,
            menu_width, menu_height, 9U, 0U, 0U, 0U, 150U);
        graphics_blend_round_rect(menu_x, menu_y,
            menu_width, menu_height, 9U,
            desktop_theme_is_light() ? 250U : 20U,
            desktop_theme_is_light() ? 252U : 33U,
            desktop_theme_is_light() ? 255U : 53U, 248U);
        graphics_round_rect(menu_x, menu_y, menu_width, menu_height, 9U,
            desktop_theme_is_light() ? 164U : 74U,
            desktop_theme_is_light() ? 184U : 113U,
            desktop_theme_is_light() ? 207U : 151U);
        const char *heading =
            desktop_context_menu_kind == DESKTOP_CONTEXT_FILES
                ? "FILE ACTIONS"
                : (desktop_context_menu_kind == DESKTOP_CONTEXT_INSTALLER
                    ? "INSTALLER OPTIONS" : "DESKTOP ACTIONS");
        graphics_draw_text(menu_x + 12U, menu_y + 12U, heading, 1U,
            desktop_theme_is_light() ? 40U : 239U,
            desktop_theme_is_light() ? 56U : 247U,
            desktop_theme_is_light() ? 78U : 255U);
        static const char *const desktop_items[4] = {
            "Refresh desktop", "Personalization", "Display settings",
            "System settings"
        };
        static const char *const files_items[6] = {
            "Open", "Run", "Rename", "Copy", "Delete", "Refresh"
        };
        static const char *const installer_items[3] = {
            "Refresh drive plan", "Back to drive selection", "Close menu"
        };
        for (size_t row = 0U; row < row_count; ++row) {
            const uint64_t row_y = menu_y + 30U + row * row_height;
            const bool hovered = desktop_pointer_inside(
                menu_x + 6U, row_y, menu_width - 12U, row_height - 2U);
            const bool emphasized = hovered ||
                row == desktop_context_menu_selected;
            if (emphasized) {
                graphics_blend_round_rect(menu_x + 6U, row_y,
                    menu_width - 12U, row_height - 2U, 5U,
                    desktop_accent_palette[desktop_settings.accent][0],
                    desktop_accent_palette[desktop_settings.accent][1],
                    desktop_accent_palette[desktop_settings.accent][2], 220U);
            }
            const char *label =
                desktop_context_menu_kind == DESKTOP_CONTEXT_FILES
                    ? files_items[row]
                    : (desktop_context_menu_kind == DESKTOP_CONTEXT_INSTALLER
                        ? installer_items[row] : desktop_items[row]);
            graphics_draw_text(menu_x + 14U, row_y + 9U, label, 1U,
                emphasized ? 12U : (desktop_theme_is_light() ? 47U : 226U),
                emphasized ? 31U : (desktop_theme_is_light() ? 63U : 239U),
                emphasized ? 47U : (desktop_theme_is_light() ? 84U : 249U));
        }
    }
}

/* Input handlers mutate desktop state and request a compose. The full shell
 * is rebuilt only when the frame clock opens the next presentation window.
 */
static void draw_shell(void) {
    desktop_redraw_pending = true;
}

void desktop_set_installer_mode(bool enabled) {
    installer_session_mode = enabled;
}

uintptr_t desktop_browser_history_address(void) {
    return (uintptr_t)&browser_history;
}

bool desktop_show(const struct limine_framebuffer *framebuffer) {
    desktop_ready = false;
    desktop_virtio_gpu_3d_active = false;
    if (framebuffer == NULL || framebuffer->address == NULL ||
        framebuffer->memory_model != LIMINE_FRAMEBUFFER_RGB) {
        serial_write("DESKTOP: no compatible RGB framebuffer; keeping serial console\r\n");
        return false;
    }

    if (!nexus_display_init(framebuffer))
        serial_write("DISPLAY: monitor or mode discovery unavailable\r\n");

    struct nexus_graphics_surface surface = {
        .address = framebuffer->address,
        .width = framebuffer->width,
        .height = framebuffer->height,
        .pitch = framebuffer->pitch,
        .bits_per_pixel = framebuffer->bpp,
        .red_mask_size = framebuffer->red_mask_size,
        .red_mask_shift = framebuffer->red_mask_shift,
        .green_mask_size = framebuffer->green_mask_size,
        .green_mask_shift = framebuffer->green_mask_shift,
        .blue_mask_size = framebuffer->blue_mask_size,
        .blue_mask_shift = framebuffer->blue_mask_shift
    };
    serial_write("DESKTOP: initializing framebuffer and display backend\r\n");
    desktop_firmware_surface = surface;
    desktop_virtio_gpu_active =
        virtio_gpu_start(surface.width, surface.height,
                         &desktop_firmware_surface,
                         &desktop_render_surface);
    if (desktop_virtio_gpu_active) {
        desktop_virtio_backing_width = desktop_render_surface.width;
        desktop_virtio_backing_height = desktop_render_surface.height;
        struct nexus_virtio_gpu_display_info discovered = {0};
        if (virtio_gpu_display_get_info(&discovered)) {
            for (uint32_t i = 0U; i < discovered.scanout_count; ++i) {
                const struct nexus_virtio_gpu_scanout_info *scanout =
                    &discovered.scanouts[i];
                uint8_t edid[NEXUS_DISPLAY_MAX_EDID_BYTES];
                size_t edid_length = 0U;
                const bool have_edid = virtio_gpu_display_get_edid(
                    i, edid, sizeof(edid), &edid_length);
                const int32_t desktop_x = scanout->x <= INT32_MAX
                    ? (int32_t)scanout->x : 0;
                const int32_t desktop_y = scanout->y <= INT32_MAX
                    ? (int32_t)scanout->y : 0;
                (void)nexus_display_add_monitor(
                    i, have_edid || scanout->enabled,
                    scanout->enabled, desktop_x, desktop_y,
                    scanout->width, scanout->height,
                    have_edid ? edid : NULL,
                    have_edid ? edid_length : 0U);
            }
        }
        (void)nexus_display_register_topology_backend(
            &desktop_virtio_topology_backend, NULL);
        if (discovered.valid &&
            discovered.selected_scanout < discovered.scanout_count)
            (void)nexus_display_set_primary_monitor(
                discovered.selected_scanout);
        desktop_display_monitor_selection =
            discovered.selected_scanout < discovered.scanout_count
                ? discovered.selected_scanout : 0U;
        const struct nexus_display_monitor *primary_monitor =
            desktop_virtio_primary_monitor();
        if (desktop_virtio_active_monitor_count() == 1U &&
            primary_monitor != NULL && primary_monitor->timing_count != 0U &&
            primary_monitor->matching_edid_refresh_hz != 0U)
            (void)nexus_display_register_mode_backend(
                &desktop_virtio_mode_backend, NULL);
    }
    serial_write(desktop_virtio_gpu_active
        ? "DESKTOP: VirtIO GPU 2D backend initialized\r\n"
        : "DESKTOP: using firmware framebuffer backend\r\n");
    if (desktop_virtio_gpu_active) {
        surface = desktop_render_surface;
        gpu_set_virtio_display_active(true);
        gpu_set_firmware_framebuffer_active(false);
    } else {
        surface = desktop_firmware_surface;
        gpu_set_virtio_display_active(false);
        gpu_set_firmware_framebuffer_active(false);
    }
    graphics_set_backbuffer_enabled(!desktop_virtio_gpu_active);
    if (!graphics_init(&surface)) {
        if (desktop_virtio_gpu_active) virtio_gpu_stop();
        desktop_virtio_gpu_active = false;
        gpu_set_virtio_display_active(false);
        serial_write("DESKTOP: graphics surface validation failed; keeping serial console\r\n");
        return false;
    }
    serial_write("DESKTOP: graphics surface validated\r\n");
    if (!desktop_virtio_gpu_active) {
        gpu_set_firmware_framebuffer_active(true);
    } else if (virtio_gpu_3d_desktop_renderer_start()) {
        desktop_virtio_gpu_3d_active = true;
        serial_write("DESKTOP: Virgl 3D textured GPU compositor enabled\r\n");
    } else {
        desktop_virtio_gpu_3d_active = false;
        serial_write("DESKTOP: Virgl draw path unavailable; using VirtIO 2D presentation\r\n");
    }
    const struct nexus_display_info *display_config =
        nexus_display_get_info();
    if (display_config != NULL) {
        (void)nexus_display_set_rotation(
            (enum nexus_display_rotation)display_config->upright_rotation);
        (void)nexus_display_set_scale_percent(display_config->scale_percent);
        (void)nexus_display_set_brightness_percent(
            display_config->brightness_percent);
        (void)nexus_display_set_color_temperature(
            display_config->color_temperature_kelvin);
    }
    screen_width = graphics_width();
    screen_height = graphics_height();
    serial_write("NEXUS FRAMEBUFFER SIZE width=");
    serial_write_hex(screen_width);
    serial_write(" height=");
    serial_write_hex(screen_height);
    serial_write("\r\n");
    uint32_t refresh_target_hz = 60U;
    if (display_config != NULL &&
        display_config->current_refresh_hz >= 30U &&
        display_config->current_refresh_hz <= NEXUS_FRAME_CLOCK_MAX_HZ)
        refresh_target_hz = display_config->current_refresh_hz;
    desktop_frame_clock_active = nexus_frame_clock_init(
        timer_frequency_hz(), refresh_target_hz, timer_subticks());
    if (!desktop_frame_clock_active) {
        serial_write("DESKTOP: frame clock unavailable; presentation remains event-driven\r\n");
    } else {
        serial_write("DESKTOP: frame pacing target Hz=");
        serial_write_hex(refresh_target_hz);
        serial_write(" timer Hz=");
        serial_write_hex(timer_frequency_hz());
        serial_write("\r\n");
    }
    active_view = installer_session_mode ? DESKTOP_INSTALLER : DESKTOP_HOME;
    uint64_t browser_history_cr3 = 0U;
    __asm__ volatile ("mov %%cr3, %0" : "=r"(browser_history_cr3));
    serial_write("PAGING: desktop browser-history CR3=");
    serial_write_hex(browser_history_cr3);
    if (!paging_refresh_kernel_bss() ||
        !paging_kernel_mapping_present((uint64_t)(uintptr_t)&browser_history)) {
        serial_write("ERROR: active CR3 is missing the kernel BSS mapping; desktop start aborted safely\r\n");
        return false;
    }
    serial_write("PAGING: kernel BSS refreshed and verified in desktop CR3\r\n");
    nexus_browser_history_init(&browser_history);
    browser_address_length = 0U;
    browser_address[0] = '\0';
    browser_address_edited = false;
    browser_search_page = false;
    browser_search_selected = 0U;
    browser_search_result_count = 0U;
    installer_firmware = nexus_firmware_is_legacy_bios()
        ? NEXUS_FIRMWARE_LEGACY_BIOS : NEXUS_FIRMWARE_UEFI;
    installer_selected_device = 0U;
    /* Show all detected installation targets on first entry. */
    installer_drive_dropdown_open = true;
    installer_ui_state = INSTALLER_UI_SELECT;
    installer_input_length = 0U;
    installer_input[0] = '\0';
    installer_confirmed_id[0] = '\0';
    installer_set_status("Select a supported target disk");
    serial_write("DESKTOP: refreshing installer storage plan\r\n");
    installer_refresh_plan();
    serial_write("DESKTOP: installer storage plan ready\r\n");
    if (installer_session_mode) installer_log_selected_target();
    mouse_left_was_down = false;
    start_menu_open = false;
    start_menu_query_length = 0U;
    start_menu_query[0] = '\0';
    start_menu_selection = 0U;
    window_maximized = false;
    window_positioned = false;
    window_dragging = false;
    window_resizing = false;
    window_snap_state = DESKTOP_SNAP_NONE;
    window_custom_size = false;
    window_position_x = 0U;
    window_position_y = 0U;
    for (size_t app = 0U; app < DESKTOP_APP_COUNT; ++app)
        desktop_app_windows[app] = (struct desktop_app_window_state){0};
    pointer_x = (int64_t)(screen_width / 2U);
    pointer_y = (int64_t)(screen_height / 2U);
    pointer_remainder_x = 0;
    pointer_remainder_y = 0;
    mouse_left_was_down = false;
    mouse_right_was_down = false;
    mouse_middle_was_down = false;
    mouse_back_was_down = false;
    mouse_forward_was_down = false;
#ifdef NEXUS_POINTER_TRACE
    desktop_cursor_trace_x = 0;
    desktop_cursor_trace_y = 0;
    desktop_cursor_trace_valid = false;
#endif
    files_last_click_valid = false;
    desktop_context_menu_kind = DESKTOP_CONTEXT_NONE;
    desktop_context_menu_selected = 0U;
    keyboard_left_shift = false;
    keyboard_right_shift = false;
    keyboard_left_control = false;
    keyboard_left_control_down = false;
    keyboard_right_control = false;
    keyboard_alt = false;
    keyboard_left_alt_down = false;
    keyboard_right_alt_down = false;
    keyboard_windows = false;
    keyboard_windows_used = false;
    keyboard_caps_lock_down = false;
    desktop_ready = true;
#ifdef NEXUS_INSTALLER_ENABLE_DESTRUCTIVE_WRITES
    serial_write("NEXUS INSTALLER WRITE GATE ENABLED\r\n");
#else
    serial_write("NEXUS INSTALLER WRITE GATE LOCKED\r\n");
#endif
    serial_write("DESKTOP: drawing first full-screen frame\r\n");
    draw_shell();
    serial_write("DESKTOP: first frame composed\r\n");
    draw_pointer();
    (void)desktop_present_pending();
    serial_write("DESKTOP: first paced frame presented\r\n");
    if (installer_session_mode) {
        serial_write("INSTALLER: dedicated full-screen environment rendered\r\n");
        serial_write("NEXUS INSTALLER SESSION READY\r\n");
    } else {
        serial_write("DESKTOP: interactive framebuffer shell rendered\r\n");
        serial_write("NEXUS DESKTOP FRAMEBUFFER READY\r\n");
    }
    return true;
}

static void desktop_cursor_restore_underlay(void) {
    if (!desktop_cursor_save_valid) return;
    (void)graphics_blit_xrgb8888(
        desktop_cursor_saved_rect.x, desktop_cursor_saved_rect.y,
        desktop_cursor_saved_rect.width, desktop_cursor_saved_rect.height,
        desktop_cursor_saved_pixels, DESKTOP_CURSOR_SAVE_MAX);
    desktop_cursor_save_valid = false;
}

static void desktop_cursor_capture_underlay(uint64_t x, uint64_t y,
                                             uint32_t radius) {
    const uint64_t left_margin = (uint64_t)radius + 2U;
    const uint64_t right_margin = (uint64_t)radius + 4U;
    const uint64_t left = x > left_margin ? x - left_margin : 0U;
    const uint64_t top = y > left_margin ? y - left_margin : 0U;
    uint64_t right = x + right_margin;
    uint64_t bottom = y + right_margin;
    if (right >= screen_width) right = screen_width - 1U;
    if (bottom >= screen_height) bottom = screen_height - 1U;
    if (right < left || bottom < top) return;

    const uint64_t width = right - left + 1U;
    const uint64_t height = bottom - top + 1U;
    if (width > DESKTOP_CURSOR_SAVE_MAX ||
        height > DESKTOP_CURSOR_SAVE_MAX) return;

    if (graphics_read_xrgb8888(left, top, width, height,
            desktop_cursor_saved_pixels, DESKTOP_CURSOR_SAVE_MAX)) {
        desktop_cursor_saved_rect = (struct nexus_graphics_damage){
            left, top, width, height
        };
        desktop_cursor_save_valid = true;
    }
}

static void desktop_paint_pointer(void) {
    /*
     * Keep the pointer hotspot identical to hit testing. Restore the previous
     * pixels from a small save-under buffer, then draw only the new cursor.
     * Pointer motion therefore damages a small region instead of repainting
     * the entire wallpaper, windows, and taskbar for every HID report.
     */
    if (screen_width == 0U || screen_height == 0U ||
        pointer_x < 0 || pointer_y < 0) return;

    desktop_cursor_restore_underlay();
    const uint64_t x = (uint64_t)pointer_x;
    const uint64_t y = (uint64_t)pointer_y;
    const uint64_t scale = desktop_settings.cursor_size == 0U
        ? 1U : desktop_settings.cursor_size;
    const uint32_t radius = (uint32_t)(2U * scale);
    const uint8_t rim = desktop_settings.high_contrast ? 0U : 8U;

    desktop_cursor_capture_underlay(x, y, radius);
    graphics_blend_circle(x + 1U, y + 1U, radius + 3U,
                          0U, 0U, 0U, 112U);
    graphics_fill_circle(x, y, radius + 1U, rim, rim, rim);
    graphics_fill_circle(x, y, radius, 249U, 251U, 255U);

    /* The pointer only paints the composed backbuffer. Scanout is deferred
     * to desktop_present_pending() and paced at the monitor's refresh target.
     */
#ifdef NEXUS_POINTER_TRACE
    /* CI-only cursor telemetry lets QEMU assert real pointer motion. Release
     * builds omit this path so the mouse renderer never blocks on serial I/O.
     */
    const uint64_t trace_dx = !desktop_cursor_trace_valid ? 8U :
        (pointer_x >= desktop_cursor_trace_x
            ? (uint64_t)(pointer_x - desktop_cursor_trace_x)
            : (uint64_t)(desktop_cursor_trace_x - pointer_x));
    const uint64_t trace_dy = !desktop_cursor_trace_valid ? 8U :
        (pointer_y >= desktop_cursor_trace_y
            ? (uint64_t)(pointer_y - desktop_cursor_trace_y)
            : (uint64_t)(desktop_cursor_trace_y - pointer_y));
    if (!desktop_cursor_trace_valid || trace_dx >= 8U || trace_dy >= 8U) {
        serial_write("NEXUS CURSOR PAINTED x=");
        serial_write_hex((uint64_t)pointer_x);
        serial_write(" y=");
        serial_write_hex((uint64_t)pointer_y);
        serial_write(" screen-width=");
        serial_write_hex(screen_width);
        serial_write(" screen-height=");
        serial_write_hex(screen_height);
        serial_write(" shape=dot\r\n");
        desktop_cursor_trace_x = pointer_x;
        desktop_cursor_trace_y = pointer_y;
        desktop_cursor_trace_valid = true;
    }
#endif
}

/* If a full shell compose is pending, the frame presenter will paint the
 * pointer after the shell so the cursor save-under always captures fresh UI.
 */
static void draw_pointer(void) {
    if (desktop_redraw_pending) return;
    desktop_paint_pointer();
}

bool desktop_present_pending(void) {
    if (!desktop_ready) return false;
    if (desktop_frame_clock_active &&
        !nexus_frame_clock_due(timer_subticks())) return false;

    if (active_view == DESKTOP_MONITOR) {
        const uint64_t now = timer_ticks();
        if (desktop_monitor_last_refresh_tick == 0U ||
            now - desktop_monitor_last_refresh_tick >= 100U) {
            desktop_monitor_last_refresh_tick = now;
            desktop_redraw_pending = true;
        }
    }

    if (desktop_redraw_pending) {
        desktop_redraw_pending = false;
        desktop_compose_shell();
        desktop_paint_pointer();
    }

    bool presented = false;
    if (desktop_virtio_gpu_active) {
        struct nexus_graphics_damage regions[
            NEXUS_GRAPHICS_MAX_DAMAGE_REGIONS];
        const size_t region_count = graphics_take_damage_regions(
            regions, NEXUS_GRAPHICS_MAX_DAMAGE_REGIONS);
        if (region_count == 0U) return false;

        bool gpu_presented = false;
        bool two_d_fallback_safe = true;
        if (desktop_virtio_gpu_3d_active) {
            gpu_presented = virtio_gpu_3d_desktop_present_regions(
                regions, region_count);
            if (!gpu_presented) {
                two_d_fallback_safe =
                    virtio_gpu_3d_desktop_renderer_stop();
                desktop_virtio_gpu_3d_active = false;
                serial_write("DESKTOP: Virgl draw failed; restoring VirtIO 2D path\\r\\n");
            }
        }
        if (!gpu_presented && two_d_fallback_safe)
            gpu_presented = virtio_gpu_present_regions(regions, region_count);

        if (gpu_presented) {
            presented = true;
        } else {
            /* Preserve the CPU-built frame if both VirtIO paths fail. */
            const volatile uint8_t *source =
                (const volatile uint8_t *)desktop_render_surface.address;
            volatile uint8_t *destination =
                (volatile uint8_t *)desktop_firmware_surface.address;
            const uint64_t row_bytes = desktop_firmware_surface.width * 4U;
            const uint64_t copy_bytes =
                row_bytes < desktop_firmware_surface.pitch
                    ? row_bytes : desktop_firmware_surface.pitch;
            for (uint64_t row = 0U;
                 row < desktop_firmware_surface.height; ++row) {
                const volatile uint8_t *src =
                    source + row * desktop_render_surface.pitch;
                volatile uint8_t *dst =
                    destination + row * desktop_firmware_surface.pitch;
                for (uint64_t column = 0U; column < copy_bytes; ++column)
                    dst[column] = src[column];
            }
            (void)virtio_gpu_3d_desktop_renderer_stop();
            desktop_virtio_gpu_3d_active = false;
            virtio_gpu_stop();
            desktop_virtio_gpu_active = false;
            gpu_set_virtio_display_active(false);
            gpu_set_firmware_framebuffer_active(true);
            graphics_set_backbuffer_enabled(true);
            (void)graphics_init(&desktop_firmware_surface);
            serial_write("DESKTOP: VirtIO present failed; firmware framebuffer fallback selected\\r\\n");
            presented = true;
        }
    }else {
        struct nexus_graphics_damage damage;
        presented = graphics_present(&damage);
    }

    if (presented && desktop_frame_clock_active)
        nexus_frame_clock_record_present(timer_subticks());
    return presented;
}

static void refresh_files_listing(void) {
    files_vfs_ready = vfs_has_filesystem();
    files_listing_count = 0U;
    files_filtered_count = 0U;
    files_selected_index = 0U;
    files_listing_first_index = 0U;
    files_listing_truncated = false;
    for (size_t n = 0; n < sizeof(files_first_name); ++n)
        files_first_name[n] = '\0';
    for (size_t n = 0; n < sizeof(files_preview); ++n)
        files_preview[n] = '\0';
    for (size_t n = 0U; n < FILES_LISTING_MAX_ENTRIES; ++n) {
        files_listing[n].directory = false;
        files_listing[n].size = 0U;
        for (size_t k = 0U; k < sizeof(files_listing[n].name); ++k)
            files_listing[n].name[k] = '\0';
    }
    if (!files_vfs_ready) return;

    for (size_t index = 0; index < vfs_root_entry_count(); ++index) {
        struct nexus_vfs_dirent entry;
        if (!vfs_root_entry(index, &entry)) continue;
        serial_write("FILES: entry ");
        serial_write(entry.name);
        char entry_size_text[21];
        format_u64(entry.size, entry_size_text);
        serial_write(" size=");
        serial_write(entry_size_text);
        serial_write("\r\n");
        if (files_listing_count < FILES_LISTING_MAX_ENTRIES) {
            size_t length = 0U;
            while (length < NEXUS_VFS_NAME_MAX - 1U &&
                   entry.name[length] != '\0') {
                files_listing[files_listing_count].name[length] = entry.name[length];
                ++length;
            }
            files_listing[files_listing_count].name[length] = '\0';
            files_listing[files_listing_count].directory =
                entry.type == NEXUS_VFS_DIRECTORY;
            files_listing[files_listing_count].size = entry.size;
            ++files_listing_count;
        } else {
            files_listing_truncated = true;
            break;
        }
        if (files_first_name[0] == '\0') {
            size_t length = 0U;
            while (length < sizeof(files_first_name) - 1U &&
                   entry.name[length] != '\0') {
                files_first_name[length] = entry.name[length];
                ++length;
            }
            files_first_name[length] = '\0';
        }
        if (entry.type != NEXUS_VFS_FILE || entry.size == 0U ||
            files_preview[0] != '\0') continue;

        struct nexus_vfs_file file;
        if (!vfs_open_readonly(entry.name, &file)) continue;
        uint8_t preview_data[sizeof(files_preview) - 1U];
        size_t amount = entry.size;
        if (amount > sizeof(preview_data)) amount = sizeof(preview_data);
        size_t bytes_read = 0U;
        const bool read_ok =
            vfs_read(&file, preview_data, amount, &bytes_read);
        vfs_close(&file);
        if (!read_ok) continue;
        for (size_t n = 0; n < bytes_read; ++n) {
            const uint8_t ch = preview_data[n];
            files_preview[n] =
                (ch >= 0x20U && ch <= 0x7EU) ? (char)ch : ' ';
        }
        files_preview[bytes_read] = '\0';
    }
    if (!nexus_file_list_sort(files_listing, files_listing_count,
                              files_sort_mode)) {
        files_sort_mode = NEXUS_FILE_SORT_NAME;
        (void)nexus_file_list_sort(files_listing, files_listing_count,
                                   files_sort_mode);
        serial_write("FILES: invalid sort mode; restored name order\r\n");
    }
    files_search_rebuild();
}

static void files_search_rebuild(void) {
    if (!nexus_file_list_filter(files_listing, files_listing_count,
            files_search_query, files_filtered_indices,
            FILES_LISTING_MAX_ENTRIES, &files_filtered_count)) {
        files_search_query[0] = '\0';
        files_search_query_length = 0U;
        files_filtered_count = files_listing_count;
        for (size_t i = 0U; i < files_listing_count; ++i)
            files_filtered_indices[i] = i;
    }
}

static void files_search_reset(void) {
    files_search_query[0] = '\0';
    files_search_query_length = 0U;
    files_search_focus = false;
    files_search_rebuild();
    files_selected_index = 0U;
    files_listing_first_index = 0U;
}

static void files_search_append(char value) {
    if (files_search_query_length >= sizeof(files_search_query) - 1U)
        return;
    if (value >= 'a' && value <= 'z')
        value = (char)(value - 'a' + 'A');
    files_search_query[files_search_query_length++] = value;
    files_search_query[files_search_query_length] = '\0';
    files_search_rebuild();
    files_selected_index = 0U;
    files_listing_first_index = 0U;
}

static void files_search_backspace(void) {
    if (files_search_query_length != 0U)
        files_search_query[--files_search_query_length] = '\0';
    files_search_rebuild();
    files_selected_index = 0U;
    files_listing_first_index = 0U;
}

static bool files_listing_get_entry(
    size_t index, struct nexus_vfs_dirent *entry) {
    if (entry == NULL || index >= files_filtered_count) return false;
    const size_t source_index = files_filtered_indices[index];
    if (source_index >= files_listing_count) return false;
    *entry = (struct nexus_vfs_dirent){0};
    size_t length = 0U;
    while (length < NEXUS_VFS_NAME_MAX - 1U &&
           files_listing[source_index].name[length] != '\0') {
        entry->name[length] = files_listing[source_index].name[length];
        ++length;
    }
    entry->name[length] = '\0';
    entry->type = files_listing[source_index].directory
        ? NEXUS_VFS_DIRECTORY : NEXUS_VFS_FILE;
    entry->size = files_listing[source_index].size;
    return true;
}

static size_t files_editor_max_view_offset(void) {
    return files_edit_content_length > FILES_EDITOR_VIEW_BYTES
        ? files_edit_content_length - FILES_EDITOR_VIEW_BYTES : 0U;
}

static void files_editor_scroll_to_end(void) {
    files_edit_view_offset = files_editor_max_view_offset();
    files_edit_follow_end = true;
}

static void files_editor_keep_cursor_visible(void) {
    const size_t maximum = files_editor_max_view_offset();
    if (files_edit_cursor < files_edit_view_offset) {
        files_edit_view_offset = files_edit_cursor;
    } else if (files_edit_cursor >
               files_edit_view_offset + FILES_EDITOR_VIEW_BYTES) {
        files_edit_view_offset =
            files_edit_cursor - FILES_EDITOR_VIEW_BYTES;
    }
    if (files_edit_view_offset > maximum)
        files_edit_view_offset = maximum;
    files_edit_follow_end = false;
}

static void files_listing_ensure_selection_visible(void) {
    if (files_filtered_count == 0U) {
        files_listing_first_index = 0U;
        files_selected_index = 0U;
        return;
    }
    if (files_selected_index >= files_filtered_count)
        files_selected_index = files_filtered_count - 1U;
    if (files_selected_index < files_listing_first_index) {
        files_listing_first_index = files_selected_index;
    } else if (files_selected_index >=
               files_listing_first_index + FILES_LISTING_VISIBLE) {
        files_listing_first_index =
            files_selected_index - FILES_LISTING_VISIBLE + 1U;
    }
    const size_t maximum_first = files_filtered_count > FILES_LISTING_VISIBLE
        ? files_filtered_count - FILES_LISTING_VISIBLE : 0U;
    if (files_listing_first_index > maximum_first)
        files_listing_first_index = maximum_first;
}

static void files_listing_page(int direction) {
    if (files_filtered_count == 0U) return;
    const size_t maximum_first = files_filtered_count > FILES_LISTING_VISIBLE
        ? files_filtered_count - FILES_LISTING_VISIBLE : 0U;
    if (direction < 0) {
        files_listing_first_index =
            files_listing_first_index > FILES_LISTING_VISIBLE
                ? files_listing_first_index - FILES_LISTING_VISIBLE : 0U;
    } else {
        files_listing_first_index += FILES_LISTING_VISIBLE;
        if (files_listing_first_index > maximum_first)
            files_listing_first_index = maximum_first;
    }
    files_selected_index = files_listing_first_index;
}

static void files_listing_cycle_sort(void) {
    char selected_name[NEXUS_VFS_NAME_MAX] = {0};
    struct nexus_vfs_dirent selected_entry;
    const bool had_selection =
        files_listing_get_entry(files_selected_index, &selected_entry);
    if (had_selection) {
        for (size_t i = 0U; i < NEXUS_VFS_NAME_MAX; ++i)
            selected_name[i] = selected_entry.name[i];
    }

    files_sort_mode = (enum nexus_file_sort_mode)
        (((unsigned int)files_sort_mode + 1U) % NEXUS_FILE_SORT_MODE_COUNT);
    if (!nexus_file_list_sort(files_listing, files_listing_count,
                              files_sort_mode)) return;
    files_search_rebuild();

    if (had_selection) {
        for (size_t visible = 0U; visible < files_filtered_count; ++visible) {
            struct nexus_vfs_dirent entry;
            if (!files_listing_get_entry(visible, &entry)) continue;
            bool equal = true;
            for (size_t i = 0U; i < NEXUS_VFS_NAME_MAX; ++i) {
                if (selected_name[i] != entry.name[i]) {
                    equal = false;
                    break;
                }
                if (selected_name[i] == '\0') break;
            }
            if (equal) {
                files_selected_index = visible;
                break;
            }
        }
    }
    files_listing_ensure_selection_visible();
    serial_write("FILES: sort mode ");
    serial_write(nexus_file_sort_mode_label(files_sort_mode));
    serial_write("\r\n");
}

static void files_editor_begin_new(void) {
    files_edit_name[0] = '\0';
    files_edit_content[0] = '\0';
    files_edit_name_length = 0U;
    files_edit_content_length = 0U;
    files_edit_cursor = 0U;
    files_edit_view_offset = 0U;
    files_edit_follow_end = true;
    files_edit_status[0] = '\0';
    files_editor_state = FILES_EDITOR_NAME;
}

static void files_editor_begin_directory(void) {
    if (!vfs_nxfs_writable() || !vfs_current_directory_writable()) {
        const char *message = "PERSISTENT NXFS WRITE ACCESS REQUIRED";
        size_t i = 0U;
        while (message[i] != '\0' && i < sizeof(files_edit_status) - 1U) {
            files_edit_status[i] = message[i];
            ++i;
        }
        files_edit_status[i] = '\0';
        return;
    }
    files_edit_name[0] = '\0';
    files_edit_content[0] = '\0';
    files_edit_name_length = 0U;
    files_edit_content_length = 0U;
    files_edit_cursor = 0U;
    files_edit_view_offset = 0U;
    files_edit_follow_end = true;
    files_edit_status[0] = '\0';
    files_editor_state = FILES_EDITOR_DIRECTORY_NAME;
}

static void files_editor_begin_selected(void) {
    struct nexus_vfs_dirent selected;
    if (files_selected_index >= files_filtered_count ||
        !files_listing_get_entry(files_selected_index, &selected)) {
        serial_write("FILES: editor open refused; no selected entry\r\n");
        files_edit_status[0] = '\0';
        return;
    }
    serial_write("FILES: editor open selected ");
    serial_write(selected.name);
    serial_write(" size=");
    serial_write_hex((uint64_t)selected.size);
    serial_write("\r\n");
    if (selected.type != NEXUS_VFS_FILE ||
        selected.size > FILES_EDITOR_MAX_BYTES) {
        serial_write("FILES: editor open refused for selected entry ");
        serial_write(selected.name);
        serial_write(" type/size unsupported\r\n");
        files_edit_status[0] = '\0';
        const char *message = "FILE EXCEEDS 4096-BYTE EDITOR LIMIT - UNCHANGED";
        size_t i = 0U;
        while (message[i] != '\0' && i < sizeof(files_edit_status) - 1U) {
            files_edit_status[i] = message[i];
            ++i;
        }
        files_edit_status[i] = '\0';
        return;
    }
    if (!vfs_file_writable(selected.name)) {
        serial_write("FILES: editor refused read-only file ");
        serial_write(selected.name);
        serial_write("\r\n");
        const char *message = "READ ONLY - CREATE A WRITABLE COPY FIRST";
        size_t i = 0U;
        while (message[i] != '\0' && i < sizeof(files_edit_status) - 1U) {
            files_edit_status[i] = message[i];
            ++i;
        }
        files_edit_status[i] = '\0';
        return;
    }
    struct nexus_vfs_file file;
    if (!vfs_open_readonly(selected.name, &file)) {
        serial_write("FILES: editor read open failed for ");
        serial_write(selected.name);
        serial_write("\r\n");
        return;
    }
    size_t bytes_read = 0U;
    const bool read_ok = vfs_read(&file, files_edit_content,
                                  selected.size, &bytes_read);
    vfs_close(&file);
    if (!read_ok || bytes_read != selected.size) {
        serial_write("FILES: editor read failed for ");
        serial_write(selected.name);
        serial_write("\r\n");
        return;
    }
    for (size_t i = 0U; i < sizeof(files_edit_name); ++i)
        files_edit_name[i] = selected.name[i];
    files_edit_name_length = 0U;
    while (files_edit_name_length < sizeof(files_edit_name) - 1U &&
           files_edit_name[files_edit_name_length] != '\0')
        ++files_edit_name_length;
    files_edit_content_length = bytes_read;
    files_edit_cursor = files_edit_content_length;
    files_edit_content[files_edit_content_length] = '\0';
    files_editor_scroll_to_end();
    files_edit_status[0] = '\0';
    files_editor_state = FILES_EDITOR_CONTENT;
    serial_write("FILES: editor opened ");
    serial_write(files_edit_name);
    serial_write(" bytes=");
    serial_write_hex((uint64_t)files_edit_content_length);
    serial_write("\r\n");
}

static void files_open_selected(void) {
    struct nexus_vfs_dirent selected;
    if (files_selected_index >= files_filtered_count ||
        !files_listing_get_entry(files_selected_index, &selected)) return;
    if (selected.type == NEXUS_VFS_DIRECTORY) {
        if (vfs_enter_directory(selected.name)) {
            files_search_reset();
            refresh_files_listing();
        }
        return;
    }
    files_editor_begin_selected();
}

static void files_set_app_status(const char *message) {
    size_t length = 0U;
    while (message != NULL && message[length] != '\0' &&
           length < sizeof(files_app_status) - 1U) {
        files_app_status[length] = message[length];
        ++length;
    }
    files_app_status[length] = '\0';
}

/* Run a selected file only through the validated Nexus ELF64 process loader.
 * This remains synchronous: the foreground shell is paused until the
 * bootstrap process exits and its user address space is reclaimed.
 */
static void files_run_selected(void) {
    files_run_output[0] = '\0';
    files_run_output_available = false;
    files_run_output_truncated = false;
    struct nexus_vfs_dirent selected;
    if (files_selected_index >= files_filtered_count ||
        !files_listing_get_entry(files_selected_index, &selected)) {
        files_set_app_status("SELECT A PROGRAM TO RUN");
        return;
    }
    if (selected.type != NEXUS_VFS_FILE) {
        files_set_app_status("FOLDERS CANNOT BE EXECUTED");
        return;
    }

    size_t name_length = 0U;
    while (name_length < NEXUS_VFS_NAME_MAX &&
           selected.name[name_length] != '\0') ++name_length;
    if (name_length == 0U || name_length >= NEXUS_PROCESS_NAME_MAX) {
        files_set_app_status("PROGRAM NAME LIMIT: 15 CHARACTERS");
        return;
    }

    struct nexus_process_result result;
    enum nexus_process_error error = NEXUS_PROCESS_ERROR_NONE;
    if (!process_execute_file(selected.name, &result, &error)) {
        const char *message = "NATIVE PROGRAM FAILED";
        switch (error) {
            case NEXUS_PROCESS_ERROR_NO_VOLUME:
                message = "NO MOUNTED USER VOLUME"; break;
            case NEXUS_PROCESS_ERROR_NOT_FOUND:
                message = "PROGRAM NOT FOUND"; break;
            case NEXUS_PROCESS_ERROR_IO:
                message = "PROGRAM READ ERROR"; break;
            case NEXUS_PROCESS_ERROR_TOO_LARGE:
                message = "PROGRAM EXCEEDS 1 MIB"; break;
            case NEXUS_PROCESS_ERROR_TABLE_FULL:
                message = "PROCESS TABLE FULL"; break;
            case NEXUS_PROCESS_ERROR_BAD_ELF:
                message = "INVALID OR UNSUPPORTED NEXUS ELF"; break;
            case NEXUS_PROCESS_ERROR_EXECUTION:
                message = "NATIVE PROGRAM EXECUTION FAILED"; break;
            case NEXUS_PROCESS_ERROR_NO_MEMORY:
                message = "INSUFFICIENT MEMORY FOR PROGRAM IMAGE"; break;
            default:
                break;
        }
        files_set_app_status(message);
        serial_write("FILES: run failed: ");
        serial_write(message);
        serial_write("\r\n");
        return;
    }

    const size_t output_length = usermode_console_output_copy(
        files_run_output, sizeof(files_run_output),
        &files_run_output_truncated);
    files_run_output_available =
        output_length != 0U || files_run_output_truncated;

    size_t out = 0U;
    const char *prefix = "PID ";
    while (prefix[out] != '\0' && out < sizeof(files_app_status) - 1U) {
        files_app_status[out] = prefix[out];
        ++out;
    }
    char number[21];
    format_u64(result.pid, number);
    for (size_t i = 0U; number[i] != '\0' &&
         out < sizeof(files_app_status) - 1U; ++i)
        files_app_status[out++] = number[i];
    const char *middle = " EXIT ";
    for (size_t i = 0U; middle[i] != '\0' &&
         out < sizeof(files_app_status) - 1U; ++i)
        files_app_status[out++] = middle[i];
    format_u64(result.exit_status, number);
    for (size_t i = 0U; number[i] != '\0' &&
         out < sizeof(files_app_status) - 1U; ++i)
        files_app_status[out++] = number[i];
    files_app_status[out] = '\0';

    serial_write("FILES: native ELF exited, pid=");
    serial_write_hex(result.pid);
    serial_write(" status=");
    serial_write_hex(result.exit_status);
    serial_write("\r\n");
}

static void files_editor_begin_operation(enum files_editor_state state) {
    struct nexus_vfs_dirent selected;
    if (state != FILES_EDITOR_RENAME && state != FILES_EDITOR_COPY &&
        state != FILES_EDITOR_MOVE) return;
    if (files_selected_index >= files_filtered_count ||
        !files_listing_get_entry(files_selected_index, &selected) ||
        selected.type != NEXUS_VFS_FILE) {
        serial_write("FILES: select a file before rename, copy or move\r\n");
        return;
    }
    if (!vfs_file_writable(selected.name)) {
        serial_write("FILES: selected file is read-only or on volatile storage\r\n");
        return;
    }
    for (size_t i = 0U; i < NEXUS_VFS_NAME_MAX; ++i)
        files_operation_source[i] = selected.name[i];
    files_edit_name[0] = '\0';
    files_edit_name_length = 0U;
    files_edit_status[0] = '\0';
    files_editor_state = state;
}

static bool files_editor_name_exists(void) {
    for (size_t index = 0U; index < vfs_root_entry_count(); ++index) {
        struct nexus_vfs_dirent entry;
        if (!vfs_root_entry(index, &entry)) continue;
        size_t i = 0U;
        bool equal = true;
        while (files_edit_name[i] != '\0' || entry.name[i] != '\0') {
            char a = files_edit_name[i], b = entry.name[i];
            if (a >= 'a' && a <= 'z') a = (char)(a - 'a' + 'A');
            if (b >= 'a' && b <= 'z') b = (char)(b - 'a' + 'A');
            if (a != b) { equal = false; break; }
            ++i;
            if (i >= NEXUS_VFS_NAME_MAX) { equal = false; break; }
        }
        if (equal) return true;
    }
    return false;
}

static uint16_t files_normalize_navigation_scancode(uint16_t scancode) {
    switch (scancode) {
        case 0x147U: return 0x47U; /* Home */
        case 0x14FU: return 0x4FU; /* End */
        case 0x14BU: return 0x4BU; /* Left */
        case 0x14DU: return 0x4DU; /* Right */
        case 0x148U: return 0x48U; /* Up */
        case 0x150U: return 0x50U; /* Down */
        case 0x149U: return 0x49U; /* Page Up */
        case 0x151U: return 0x51U; /* Page Down */
        case 0x153U: return 0x53U; /* Delete */
        default: return scancode;
    }
}

static void files_editor_handle_key(const struct nexus_input_event *event) {
    if ((event->scancode & 0x80U) != 0U) return;
    const uint16_t key_code =
        files_normalize_navigation_scancode(event->scancode);
    if (key_code == 0x01U) {
        files_editor_state = FILES_EDITOR_CLOSED;
        return;
    }
    if (files_editor_state == FILES_EDITOR_NAME ||
        files_editor_state == FILES_EDITOR_DIRECTORY_NAME ||
        files_editor_state == FILES_EDITOR_RENAME ||
        files_editor_state == FILES_EDITOR_COPY ||
        files_editor_state == FILES_EDITOR_MOVE) {
        const bool creating_file = files_editor_state == FILES_EDITOR_NAME;
        const bool creating_directory =
            files_editor_state == FILES_EDITOR_DIRECTORY_NAME;
        const bool file_operation = files_editor_state == FILES_EDITOR_RENAME ||
            files_editor_state == FILES_EDITOR_COPY ||
            files_editor_state == FILES_EDITOR_MOVE;
        if (key_code == 0x0EU) {
            if (files_edit_name_length != 0U)
                files_edit_name[--files_edit_name_length] = '\0';
        } else if (key_code == 0x1CU) {
            if (files_edit_name_length == 0U) {
                const char *message = creating_directory
                    ? "ENTER A FOLDER NAME"
                    : (file_operation ? "ENTER A NAME OR DESTINATION PATH"
                                      : "ENTER A FILE NAME");
                size_t i = 0U;
                while (message[i] != '\0' &&
                       i < sizeof(files_edit_status) - 1U) {
                    files_edit_status[i] = message[i];
                    ++i;
                }
                files_edit_status[i] = '\0';
            } else if (file_operation) {
                bool succeeded = false;
                const char *operation = "operation";
                if (files_editor_state == FILES_EDITOR_RENAME) {
                    succeeded = vfs_rename_file(files_operation_source,
                                                files_edit_name);
                    operation = "renamed";
                } else if (files_editor_state == FILES_EDITOR_COPY) {
                    succeeded = vfs_copy_file(files_operation_source,
                                              files_edit_name);
                    operation = "copied";
                } else {
                    succeeded = vfs_move_file(files_operation_source,
                                              files_edit_name);
                    operation = "moved";
                }
                if (succeeded) {
                    serial_write("FILES: ");
                    serial_write(operation);
                    serial_write(" ");
                    serial_write(files_operation_source);
                    serial_write(" -> ");
                    serial_write(files_edit_name);
                    serial_write("\r\n");
                    files_editor_state = FILES_EDITOR_CLOSED;
                    files_operation_source[0] = '\0';
                    files_edit_status[0] = '\0';
                    refresh_files_listing();
                } else {
                    const char *message =
                        "OPERATION FAILED - CHECK PATH, COLLISIONS OR STORAGE";
                    size_t i = 0U;
                    while (message[i] != '\0' &&
                           i < sizeof(files_edit_status) - 1U) {
                        files_edit_status[i] = message[i];
                        ++i;
                    }
                    files_edit_status[i] = '\0';
                }
            } else if (files_editor_name_exists()) {
                const char *message = creating_directory
                    ? "NAME ALREADY EXISTS" : "FILE EXISTS - PRESS E TO EDIT";
                size_t i = 0U;
                while (message[i] != '\0' &&
                       i < sizeof(files_edit_status) - 1U) {
                    files_edit_status[i] = message[i];
                    ++i;
                }
                files_edit_status[i] = '\0';
            } else if (creating_directory) {
                if (vfs_create_directory(files_edit_name)) {
                    serial_write("FILES: created persistent folder ");
                    serial_write(files_edit_name);
                    serial_write("\r\n");
                    files_editor_state = FILES_EDITOR_CLOSED;
                    refresh_files_listing();
                    files_edit_status[0] = '\0';
                } else {
                    const char *message =
                        "FOLDER CREATE FAILED - CHECK NAME OR STORAGE";
                    size_t i = 0U;
                    while (message[i] != '\0' &&
                           i < sizeof(files_edit_status) - 1U) {
                        files_edit_status[i] = message[i];
                        ++i;
                    }
                    files_edit_status[i] = '\0';
                }
            } else if (creating_file) {
                files_editor_state = FILES_EDITOR_CONTENT;
                files_edit_status[0] = '\0';
            }
        } else {
            const char ch = terminal_scancode_char(key_code);
            if (ch != '\0' &&
                files_edit_name_length < sizeof(files_edit_name) - 1U) {
                const char normalized = ch >= 'a' && ch <= 'z'
                    ? (char)(ch - 'a' + 'A') : ch;
                files_edit_name[files_edit_name_length++] = normalized;
                files_edit_name[files_edit_name_length] = '\0';
            }
        }
        return;
    }
    if (key_code == 0x49U) {
        files_edit_follow_end = false;
        files_edit_view_offset =
            files_edit_view_offset > FILES_EDITOR_VIEW_BYTES
                ? files_edit_view_offset - FILES_EDITOR_VIEW_BYTES : 0U;
        return;
    } else if (key_code == 0x51U) {
        const size_t maximum = files_editor_max_view_offset();
        if (files_edit_view_offset < maximum) {
            files_edit_view_offset += FILES_EDITOR_VIEW_BYTES;
            if (files_edit_view_offset > maximum)
                files_edit_view_offset = maximum;
        }
        files_edit_follow_end = files_edit_view_offset == maximum;
        return;
    } else if (key_code == 0x4BU) {
        nexus_text_buffer_move_left(files_edit_content_length,&files_edit_cursor);
        files_editor_keep_cursor_visible();
        return;
    } else if (key_code == 0x4DU) {
        nexus_text_buffer_move_right(files_edit_content_length,&files_edit_cursor);
        files_editor_keep_cursor_visible();
        return;
    } else if (key_code == 0x48U) {
        nexus_text_buffer_move_up(files_edit_content,files_edit_content_length,
                                  &files_edit_cursor);
        files_editor_keep_cursor_visible();
        return;
    } else if (key_code == 0x50U) {
        nexus_text_buffer_move_down(files_edit_content,files_edit_content_length,
                                    &files_edit_cursor);
        files_editor_keep_cursor_visible();
        return;
    } else if (key_code == 0x47U) {
        nexus_text_buffer_move_home(files_edit_content,files_edit_content_length,
                                    &files_edit_cursor);
        files_editor_keep_cursor_visible();
        return;
    } else if (key_code == 0x4FU) {
        nexus_text_buffer_move_end(files_edit_content,files_edit_content_length,
                                   &files_edit_cursor);
        files_editor_keep_cursor_visible();
        return;
    }
    if (key_code == 0x44U) {
        serial_write("FILES: editor save requested ");
        serial_write(files_edit_name);
        serial_write(" bytes=");
        serial_write_hex((uint64_t)files_edit_content_length);
        serial_write("\r\n");
        const bool saved = vfs_write_file(files_edit_name, files_edit_content,
                                          files_edit_content_length);
        const char *message = saved
            ? (vfs_nxfs_writable() ? "SAVED TO PERSISTENT NXFS"
                                   : "SAVED TO VOLATILE RAM")
            : "SAVE FAILED - CHECK NAME, SPACE OR STORAGE";
        size_t i = 0U;
        while (message[i] != '\0' && i < sizeof(files_edit_status) - 1U) {
            files_edit_status[i] = message[i];
            ++i;
        }
        files_edit_status[i] = '\0';
        if (saved) {
            serial_write(vfs_nxfs_writable()
                ? "FILES: SAVED PERSISTENT NXFS "
                : "FILES: SAVED VOLATILE RAM ");
            serial_write(files_edit_name);
            serial_write("\r\n");
            files_editor_state = FILES_EDITOR_CLOSED;
            refresh_files_listing();
        } else {
            serial_write("FILES: SAVE FAILED ");
            serial_write(files_edit_name);
            serial_write("\r\n");
        }
    } else if (key_code == 0x0EU) {
        (void)nexus_text_buffer_backspace(
            files_edit_content,sizeof(files_edit_content),
            &files_edit_content_length,&files_edit_cursor);
        files_editor_keep_cursor_visible();
    } else if (key_code == 0x53U) {
        (void)nexus_text_buffer_delete(
            files_edit_content,sizeof(files_edit_content),
            &files_edit_content_length,files_edit_cursor);
        files_editor_keep_cursor_visible();
    } else if (key_code == 0x1CU) {
        if (nexus_text_buffer_insert(
                files_edit_content,sizeof(files_edit_content),
                &files_edit_content_length,&files_edit_cursor,'\n')) {
            files_editor_keep_cursor_visible();
        } else {
            const char *message = "EDITOR LIMIT REACHED - SAVE OR REMOVE TEXT";
            size_t i = 0U;
            while (message[i] != '\0' && i < sizeof(files_edit_status) - 1U) {
                files_edit_status[i] = message[i];
                ++i;
            }
            files_edit_status[i] = '\0';
        }
    } else {
        const char ch = terminal_scancode_char(key_code);
        if (ch >= 0x20 && ch <= 0x7E &&
            nexus_text_buffer_insert(files_edit_content,
                sizeof(files_edit_content),&files_edit_content_length,
                &files_edit_cursor,ch)) {
            files_editor_keep_cursor_visible();
        } else if (ch >= 0x20 && ch <= 0x7E) {
            const char *message = "EDITOR LIMIT REACHED - SAVE OR REMOVE TEXT";
            size_t i = 0U;
            while (message[i] != '\0' && i < sizeof(files_edit_status) - 1U) {
                files_edit_status[i] = message[i];
                ++i;
            }
            files_edit_status[i] = '\0';
        }
    }
}

static bool files_partition_guid_matches(
    const struct nexus_gpt_partition *partition, const uint8_t guid[16]) {
    if (partition == NULL || guid == NULL) return false;
    for (size_t i = 0U; i < 16U; ++i)
        if (partition->type_guid[i] != guid[i]) return false;
    return true;
}

static bool files_is_efi_system_partition(
    const struct nexus_gpt_partition *partition) {
    static const uint8_t efi_system_guid[16] = {
        0x28U, 0x73U, 0x2AU, 0xC1U, 0x1FU, 0xF8U, 0xD2U, 0x11U,
        0xBAU, 0x4BU, 0x00U, 0xA0U, 0xC9U, 0x3EU, 0xC9U, 0x3BU
    };
    return files_partition_guid_matches(partition, efi_system_guid);
}

/* Nexus System and Data volumes share the NXFS type GUID.  The recovery
 * partition is their stable boundary: System precedes it and user Data
 * follows it.  Never expose the installed kernel's System volume as the
 * user's file store. */
static bool files_is_user_data_partition(
    const struct nexus_gpt_partition *partition) {
    static const uint8_t recovery_guid[16] = {
        0x4EU, 0x58U, 0x52U, 0x43U, 0x01U, 0x00U, 0x58U, 0x4EU,
        0x9AU, 0x11U, 0x4EU, 0x58U, 0x55U, 0x53U, 0x52U, 0x43U
    };
    if (!nxfs_partition_type_matches(partition)) return false;
    for (size_t i = 0U; i < gpt_partition_count(); ++i) {
        const struct nexus_gpt_partition *recovery = gpt_partition_at(i);
        if (!files_partition_guid_matches(recovery, recovery_guid)) continue;
        const struct nexus_gpt_partition *data = gpt_partition_at(i + 1U);
        return data != NULL &&
               data->first_lba == partition->first_lba &&
               data->last_lba == partition->last_lba &&
               nxfs_partition_type_matches(data);
    }
    return false;
}

static void scan_files_once(void) {
    if (files_scanned) return;
    files_scanned = true;
    files_scan_ok = false;
    files_vfs_ready = false;
    files_partition_count = 0U;
    files_first_lba = 0U;
    files_last_lba = 0U;
    for (size_t n = 0; n < sizeof(files_first_name); ++n)
        files_first_name[n] = '\0';
    for (size_t n = 0; n < sizeof(files_preview); ++n)
        files_preview[n] = '\0';
    files_listing_count = 0U;
    files_filtered_count = 0U;
    files_selected_index = 0U;
    files_listing_first_index = 0U;
    files_search_reset();
    for (size_t n = 0U; n < FILES_LISTING_MAX_ENTRIES; ++n) {
        files_listing[n].directory = false;
        files_listing[n].size = 0U;
        for (size_t k = 0U; k < sizeof(files_listing[n].name); ++k)
            files_listing[n].name[k] = '\0';
    }

    for (size_t i = 0U; i < blockdev_count(); ++i) {
        const struct nexus_block_device *device = blockdev_at(i);
        if (device == NULL || !gpt_scan_device(device)) continue;
        const size_t count = gpt_partition_count();
        bool mounted_on_device = false;
        for (size_t p = 0U; p < count; ++p) {
            const struct nexus_gpt_partition *part = gpt_partition_at(p);
            if (part == NULL) continue;
            bool mounted = false;
            if (files_is_user_data_partition(part)) {
                mounted = vfs_mount_root_nxfs(device, part);
                if (mounted) {
                    serial_write("FILES: mounted persistent Nexus user Data volume on ");
                    serial_write(device->name);
                    serial_write("\r\n");
                }
            } else if (!nxfs_partition_type_matches(part) &&
                       !files_is_efi_system_partition(part) &&
                       vfs_mount_root_fat32(device, part)) {
                mounted = true;
                if (files_first_lba == 0U) {
                    files_first_lba = part->first_lba;
                    files_last_lba = part->last_lba;
                }
                serial_write("FILES: mounted FAT32 volume on ");
                serial_write(device->name);
                serial_write("\r\n");
            }
            if (mounted) {
                files_scan_ok = true;
                files_vfs_ready = true;
                files_partition_count = count;
                mounted_on_device = true;
            }
        }
        if (mounted_on_device) break;
    }

    refresh_files_listing();
    if (files_scan_ok) {
        serial_write("FILES: unified VFS volumes ready\r\n");
    } else if (nexus_boot_pack_ready()) {
        serial_write("FILES: bundled read-only system files ready; user storage is unavailable\r\n");
    } else if (files_vfs_ready) {
        serial_write("FILES: using volatile RAM filesystem\r\n");
    } else {
        serial_write("FILES: no mounted filesystem or RAM files found\r\n");
    }
}


static char terminal_scancode_char(uint8_t code) {
    static const char normal_map[58] = {
        [0x02]='1',[0x03]='2',[0x04]='3',[0x05]='4',[0x06]='5',
        [0x07]='6',[0x08]='7',[0x09]='8',[0x0A]='9',[0x0B]='0',
        [0x0C]='-',[0x0D]='=',[0x10]='q',[0x11]='w',[0x12]='e',
        [0x13]='r',[0x14]='t',[0x15]='y',[0x16]='u',[0x17]='i',
        [0x18]='o',[0x19]='p',[0x1A]='[',[0x1B]=']',[0x1E]='a',
        [0x1F]='s',[0x20]='d',[0x21]='f',[0x22]='g',[0x23]='h',
        [0x24]='j',[0x25]='k',[0x26]='l',[0x27]=';',[0x28]='\'',
        [0x29]=0x60,[0x2B]='\\',[0x2C]='z',[0x2D]='x',[0x2E]='c',
        [0x2F]='v',[0x30]='b',[0x31]='n',[0x32]='m',[0x33]=',',
        [0x34]='.',[0x35]='/',[0x39]=' '
    };
    static const char shifted_map[58] = {
        [0x02]='!',[0x03]='@',[0x04]='#',[0x05]='$',[0x06]='%',
        [0x07]='^',[0x08]='&',[0x09]='*',[0x0A]='(',[0x0B]=')',
        [0x0C]='_',[0x0D]='+',[0x1A]='{',[0x1B]='}',[0x27]=':',
        [0x28]='"',[0x29]='~',[0x2B]='|',[0x33]='<',[0x34]='>',
        [0x35]='?',[0x39]=' '
    };
    if (code >= sizeof(normal_map)) return '\0';

    const bool shifted = keyboard_left_shift || keyboard_right_shift;
    char value = normal_map[code];
    if (value >= 'a' && value <= 'z') {
        if (keyboard_caps_lock != shifted)
            value = (char)(value - 'a' + 'A');
    } else if (shifted) {
        value = shifted_map[code];
    }
    return value;
}

static void browser_set_status(const char *message);

static bool browser_download_name_exists(const char *name) {
    if (name == NULL) return false;
    for (size_t i = 0U; i < vfs_root_entry_count(); ++i) {
        struct nexus_vfs_dirent entry;
        if (!vfs_root_entry(i, &entry)) continue;
        size_t j = 0U;
        bool same = true;
        while (name[j] != '\0' || entry.name[j] != '\0') {
            char left = name[j];
            char right = entry.name[j];
            if (left >= 'a' && left <= 'z')
                left = (char)(left - 'a' + 'A');
            if (right >= 'a' && right <= 'z')
                right = (char)(right - 'a' + 'A');
            if (left != right) { same = false; break; }
            ++j;
            if (j >= NEXUS_VFS_NAME_MAX) { same = false; break; }
        }
        if (same) return true;
    }
    return false;
}

static void browser_save_current_download(void) {
    if (!browser_download_ready || browser_download_length == 0U) {
        browser_set_status("No verified HTTPS file is ready to save");
        return;
    }
    /* Downloading is a file-management operation too. Mount installed Nexus
     * Data on demand so the user does not have to open Files first.
     */
    scan_files_once();
    if (!vfs_current_directory_writable()) {
        browser_set_status("Current folder is read-only; choose Nexus Data in Files");
        return;
    }
    if (browser_download_length > NEXUS_BROWSER_BODY_CAPACITY) {
        browser_set_status("Download exceeds the in-memory save limit; large files stream automatically");
        return;
    }
    const uint32_t data_file_limit = nxfs_get_max_file_bytes();
    if (vfs_nxfs_writable() && data_file_limit != 0U &&
        browser_download_length > data_file_limit) {
        browser_set_status("The mounted Data volume has a smaller per-file limit; use a larger Data volume for this download");
        return;
    }

    char target[NEXUS_DOWNLOAD_NAME_MAX];
    bool selected = false;
    for (uint32_t suffix = 0U; suffix < 1000U; ++suffix) {
        if (!nexus_download_unique_name(browser_download_name, suffix, target))
            break;
        if (!browser_download_name_exists(target)) {
            selected = true;
            break;
        }
    }
    if (!selected) {
        browser_set_status("Could not choose a unique download filename");
        return;
    }

    if (!vfs_write_file(target, browser_body_buffer, browser_download_length)) {
        browser_set_status(vfs_nxfs_writable()
            ? "Save failed: Nexus Data storage is full or unavailable"
            : (browser_download_length > NEXUS_VFS_RAM_MAX_FILE_SIZE
                ? "Persistent Nexus Data is needed for downloads over 4 KiB"
                : "Save failed: no writable Nexus Data or RAM storage"));
        return;
    }

    serial_write("BROWSER: saved verified HTTPS download ");
    serial_write(target);
    serial_write(" bytes=");
    serial_write_hex(browser_download_length);
    serial_write(vfs_nxfs_writable()
        ? " persistent\r\n" : " volatile RAM\r\n");

    char message[80] = "SAVED: ";
    size_t used = 7U;
    for (size_t i = 0U; target[i] != '\0' &&
         used < sizeof(message) - 1U; ++i)
        message[used++] = target[i];
    const char *storage = vfs_nxfs_writable()
        ? " TO NEXUS DATA" : " TO RAM ONLY";
    for (size_t i = 0U; storage[i] != '\0' &&
         used < sizeof(message) - 1U; ++i)
        message[used++] = storage[i];
    message[used] = '\0';
    browser_set_status(message);
    browser_download_ready = false;
}

static void browser_set_status(const char *message) {
    size_t i = 0U;
    if (message == NULL) message = "";
    while (message[i] != '\0' && i < sizeof(browser_status) - 1U) {
        browser_status[i] = message[i];
        ++i;
    }
    browser_status[i] = '\0';
}

static bool browser_search_fallback(bool search_request,
                                        bool *use_bing,
                                        bool *fallback_attempted) {
    if (!search_request || use_bing == NULL || fallback_attempted == NULL ||
        !*use_bing || *fallback_attempted) return false;
    *fallback_attempted = true;
    *use_bing = false;
    serial_write("NEXUS WEB SEARCH FALLBACK DUCKDUCKGO\r\n");
    browser_set_status("Bing response unusable; trying DuckDuckGo HTML...");
    return true;
}

static void browser_clear_page(void) {
    browser_line_count = 1U;
    browser_line_scroll = 0U;
    browser_content_truncated = false;
    for (size_t row = 0; row < NEXUS_BROWSER_LINE_COUNT; ++row) {
        for (size_t column = 0; column < NEXUS_BROWSER_LINE_WIDTH; ++column)
            browser_lines[row][column] = '\0';
    }
}

static void browser_append_page_char(char value) {
    if (browser_line_count == 0U) browser_line_count = 1U;
    if (value == '\r') return;
    if (value == '\n') {
        if (browser_line_count < NEXUS_BROWSER_LINE_COUNT)
            ++browser_line_count;
        else
            browser_content_truncated = true;
        return;
    }
    if (value == '\t') value = ' ';
    if ((unsigned char)value < 0x20U || (unsigned char)value > 0x7EU)
        value = ' ';
    char *line = browser_lines[browser_line_count - 1U];
    size_t length = 0U;
    while (length < NEXUS_BROWSER_LINE_WIDTH - 1U && line[length] != '\0')
        ++length;
    if (value == ' ' && (length == 0U || line[length - 1U] == ' '))
        return;
    if (length >= NEXUS_BROWSER_LINE_WIDTH - 1U) {
        if (browser_line_count >= NEXUS_BROWSER_LINE_COUNT) {
            browser_content_truncated = true;
            return;
        }
        ++browser_line_count;
        line = browser_lines[browser_line_count - 1U];
        length = 0U;
    }
    line[length] = value;
    line[length + 1U] = '\0';
}

static bool browser_content_disposition_is_attachment(
    const char *value) {
    static const char keyword[] = "attachment";
    if (value == NULL) return false;
    size_t i = 0U;
    while (keyword[i] != '\0') {
        char actual = value[i];
        char wanted = keyword[i];
        if (actual >= 'A' && actual <= 'Z')
            actual = (char)(actual - 'A' + 'a');
        if (actual != wanted) return false;
        ++i;
    }
    return value[i] == '\0' || value[i] == ';' ||
           value[i] == ' ' || value[i] == '\t';
}

static bool browser_content_type_is(const char *value,
                                       const char *expected) {
    if (value == NULL || expected == NULL) return false;
    size_t i = 0U;
    while (expected[i] != '\0') {
        char actual = value[i];
        char wanted = expected[i];
        if (actual >= 'A' && actual <= 'Z')
            actual = (char)(actual - 'A' + 'a');
        if (wanted >= 'A' && wanted <= 'Z')
            wanted = (char)(wanted - 'A' + 'a');
        if (actual == '\0' || actual != wanted) return false;
        ++i;
    }
    return value[i] == '\0' || value[i] == ';' || value[i] == ' ' ||
           value[i] == '\t';
}

static void browser_render_plain_body(const uint8_t *data, size_t length) {
    browser_clear_page();
    if (data == NULL) return;
    for (size_t i = 0U; i < length; ++i) {
        char value = (char)data[i];
        if ((unsigned char)value > 0x7EU) value = '?';
        browser_append_page_char(value);
    }
}

static void browser_render_body(const uint8_t *data, size_t length) {
    browser_clear_page();
    if (data == NULL) return;

    struct nexus_html_text_result result;
    if (!nexus_html_to_text(data, length, browser_text_buffer,
                            sizeof(browser_text_buffer), &result)) {
        browser_set_status("HTML text conversion rejected invalid input");
        return;
    }
    for (size_t i = 0U; i < result.output_length; ++i)
        browser_append_page_char(browser_text_buffer[i]);
    if (result.truncated || result.malformed)
        browser_content_truncated = result.truncated;
}

static void browser_append_page_text(const char *text) {
    if (text == NULL) return;
    for (size_t i = 0U; text[i] != '\0'; ++i)
        browser_append_page_char(text[i]);
}

static void browser_render_search_results(void) {
    browser_clear_page();
    browser_append_page_text("WEB SEARCH RESULTS - UP/DOWN SELECT, ENTER OPEN\n\n");
    for (size_t i = 0U; i < browser_search_result_count; ++i) {
        browser_append_page_char(i == browser_search_selected ? '>' : ' ');
        browser_append_page_char(' ');
        browser_append_page_char((char)('1' + (char)i));
        browser_append_page_char('.');
        browser_append_page_char(' ');
        browser_append_page_text(browser_search_results[i].title);
        browser_append_page_char('\n');
        browser_append_page_text("    ");
        browser_append_page_text(browser_search_results[i].snippet);
        browser_append_page_char('\n');
        browser_append_page_text("    ");
        browser_append_page_text(browser_search_results[i].url);
        browser_append_page_char('\n');
        browser_append_page_char('\n');
    }
    browser_line_scroll = 0U;
    browser_search_page = browser_search_result_count != 0U;
}

static bool browser_append_text(char *buffer, size_t capacity,
                                size_t *length, const char *text) {
    if (buffer == NULL || length == NULL || text == NULL) return false;
    while (*text != '\0') {
        if (*length >= capacity) return false;
        buffer[(*length)++] = *text++;
    }
    return true;
}

static bool browser_valid_host(const char *host, size_t length) {
    if (host == NULL || length == 0U || length >= 64U) return false;
    size_t label_length = 0U;
    bool previous_hyphen = false;
    for (size_t i = 0U; i < length; ++i) {
        const char ch = host[i];
        if (ch == '.') {
            if (label_length == 0U || previous_hyphen) return false;
            label_length = 0U;
            previous_hyphen = false;
            continue;
        }
        const bool alphanumeric =
            (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
            (ch >= '0' && ch <= '9');
        if (!alphanumeric && ch != '-') return false;
        if (label_length == 0U && ch == '-') return false;
        if (++label_length > 63U) return false;
        previous_hyphen = ch == '-';
    }
    return label_length != 0U && !previous_hyphen;
}

static bool browser_starts_with(const char *value, size_t length,
                                 const char *prefix) {
    size_t i = 0U;
    while (prefix[i] != '\0') {
        if (i >= length) return false;
        char actual = value[i];
        char expected = prefix[i];
        if (actual >= 'A' && actual <= 'Z')
            actual = (char)(actual - 'A' + 'a');
        if (expected >= 'A' && expected <= 'Z')
            expected = (char)(expected - 'A' + 'a');
        if (actual != expected) return false;
        ++i;
    }
    return true;
}

static bool browser_address_is_search_query(void) {
    if (browser_address_length == 0U ||
        browser_starts_with(browser_address, browser_address_length, "http://") ||
        browser_starts_with(browser_address, browser_address_length, "https://"))
        return false;

    bool has_dot = false;
    for (size_t i = 0U; i < browser_address_length; ++i) {
        const char ch = browser_address[i];
        if (ch == ' ' || ch == '\t') return true;
        if (ch == '/') break;
        if (ch == '.') has_dot = true;
    }
    return !has_dot;
}

static bool browser_build_search_target(char *host, size_t host_capacity,
                                        size_t *host_length,
                                        char *path, size_t path_capacity,
                                        size_t *path_length) {
    static const char search_host[] = "www.bing.com";
    static const char search_path[] = "/search";
    if (host == NULL || host_length == NULL || path == NULL ||
        path_length == NULL || sizeof(search_host) > host_capacity ||
        sizeof(search_path) > path_capacity) return false;
    for (size_t i = 0U; i < sizeof(search_host); ++i)
        host[i] = search_host[i];
    for (size_t i = 0U; i < sizeof(search_path); ++i)
        path[i] = search_path[i];
    *host_length = sizeof(search_host) - 1U;
    *path_length = sizeof(search_path) - 1U;
    return true;
}

static bool browser_build_duckduckgo_search_target(
    char *host, size_t host_capacity, size_t *host_length,
    char *path, size_t path_capacity, size_t *path_length) {
    static const char search_host[] = "html.duckduckgo.com";
    static const char search_path[] = "/html/";
    if (host == NULL || host_length == NULL || path == NULL ||
        path_length == NULL || sizeof(search_host) > host_capacity ||
        sizeof(search_path) > path_capacity) return false;
    for (size_t i = 0U; i < sizeof(search_host); ++i)
        host[i] = search_host[i];
    for (size_t i = 0U; i < sizeof(search_path); ++i)
        path[i] = search_path[i];
    *host_length = sizeof(search_host) - 1U;
    *path_length = sizeof(search_path) - 1U;
    return true;
}

static bool browser_is_http_redirect(uint16_t status_code) {
    return status_code == 301U || status_code == 302U ||
           status_code == 303U || status_code == 307U ||
           status_code == 308U;
}

static bool browser_load_ca_bundle(size_t *pem_length) {
    if (pem_length == NULL) return false;
    *pem_length = 0U;
    browser_ca_bundle_data = NULL;
    scan_files_once();

    /* NEXUS.CRT on the writable Nexus Data volume is an administrator
     * override. Invalid overrides fall back to the immutable release roots.
     */
    struct nexus_vfs_file file = {0};
    if (vfs_open_root_readonly(NEXUS_BROWSER_CA_FILE, &file)) {
        if (file.nxfs_file) {
            uint32_t file_size = 0U;
            if (vfs_file_size(&file, &file_size) &&
                file_size != 0U &&
                file_size <= NEXUS_BROWSER_CA_MAX_BYTES) {
                size_t total = 0U;
                bool read_ok = true;
                while (total < (size_t)file_size) {
                    size_t received = 0U;
                    if (!vfs_read(&file, browser_ca_bundle + total,
                                  (size_t)file_size - total, &received) ||
                        received == 0U ||
                        received > (size_t)file_size - total) {
                        read_ok = false;
                        break;
                    }
                    total += received;
                }
                vfs_close(&file);
                if (read_ok && total == (size_t)file_size) {
                    browser_ca_bundle[total] = 0U;
                    browser_ca_bundle_data = browser_ca_bundle;
                    *pem_length = total + 1U;
                    return true;
                }
            } else {
                vfs_close(&file);
            }
        } else {
            vfs_close(&file);
        }
        for (size_t i = 0U; i < sizeof(browser_ca_bundle); ++i)
            browser_ca_bundle[i] = 0U;
    }

    size_t builtin_length = 0U;
    const unsigned char *builtin =
        nexus_builtin_ca_bundle_get(&builtin_length);
    if (builtin == NULL || builtin_length < 100000U ||
        builtin_length > NEXUS_BROWSER_CA_MAX_BYTES + 1U ||
        builtin[builtin_length - 1U] != 0U) return false;
    browser_ca_bundle_data = builtin;
    *pem_length = builtin_length;
    return true;
}

static void browser_clear_ca_bundle(void) {
    volatile unsigned char *bytes =
        (volatile unsigned char *)browser_ca_bundle;
    for (size_t i = 0U; i < sizeof(browser_ca_bundle); ++i)
        bytes[i] = 0U;
    browser_ca_bundle_data = NULL;
}


static bool browser_https_send_all(struct nexus_https_connection *connection,
                                   const unsigned char *request,
                                   size_t request_length) {
    if (connection == NULL || request == NULL || request_length == 0U)
        return false;
    const uint64_t start = timer_ticks();
    size_t sent = 0U;
    while (sent < request_length && timer_ticks() - start < 500U) {
        const int result = nexus_https_write(
            connection, request + sent, request_length - sent);
        if (result > 0) {
            if ((size_t)result > request_length - sent) return false;
            sent += (size_t)result;
            continue;
        }
        if (result != NEXUS_HTTPS_WANT_READ &&
            result != NEXUS_HTTPS_WANT_WRITE) return false;
        net_poll();
        __asm__ volatile ("pause" ::: "memory");
    }
    return sent == request_length;
}

static char browser_ascii_lower(char value) {
    if (value >= 'A' && value <= 'Z')
        return (char)(value - 'A' + 'a');
    return value;
}

static bool browser_content_type_is_binary_download(
    const struct nexus_http_response *parsed) {
    if (parsed == NULL) return false;
    if (parsed->has_content_disposition &&
        browser_content_disposition_is_attachment(
            parsed->content_disposition)) return true;
    if (!parsed->has_content_type) return false;
    const char *type = parsed->content_type;
    static const char *const document_types[] = {
        "text/", "application/xhtml+xml", "application/json",
        "application/ld+json", "application/xml", "application/javascript",
        "application/ecmascript", "image/svg+xml"
    };
    for (size_t i = 0U; i < sizeof(document_types) / sizeof(document_types[0]);
         ++i) {
        const char *prefix = document_types[i];
        size_t j = 0U;
        while (prefix[j] != '\0' && type[j] != '\0' &&
               browser_ascii_lower(type[j]) ==
               browser_ascii_lower(prefix[j])) ++j;
        if (prefix[j] == '\0') return false;
    }
    return true;
}

static bool browser_choose_download_target(char target[NEXUS_DOWNLOAD_NAME_MAX]) {
    for (uint32_t suffix = 0U; suffix < 1000U; ++suffix) {
        if (!nexus_download_unique_name(browser_download_name, suffix, target))
            return false;
        if (!browser_download_name_exists(target)) return true;
    }
    return false;
}

static bool browser_stream_chunked_input(
    struct nexus_http_chunked_decoder *decoder,
    const uint8_t *input, size_t input_length,
    uint32_t *received, bool *complete) {
    if (decoder == NULL || (input_length != 0U && input == NULL) ||
        received == NULL || complete == NULL) return false;
    size_t offset = 0U;
    while (offset < input_length) {
        size_t used = 0U;
        size_t produced = 0U;
        if (!nexus_http_chunked_decoder_feed(
                decoder, input + offset, input_length - offset,
                &used, browser_download_decoded_chunk,
                sizeof(browser_download_decoded_chunk),
                &produced, complete)) return false;
        if (produced != 0U) {
            if (produced > UINT32_MAX - *received ||
                !vfs_stream_write_append(browser_download_decoded_chunk,
                                         produced)) return false;
            *received += (uint32_t)produced;
        }
        if (used > input_length - offset) return false;
        offset += used;
        if (*complete && offset != input_length) return false;
        if (used == 0U && produced == 0U && !*complete) return false;
    }
    return true;
}

static bool browser_https_stream_large_download(
    struct nexus_https_connection *connection,
    uint8_t *response, size_t response_length, size_t header_length,
    struct nexus_http_response *parsed, bool *download_streamed,
    int *failure_result) {
    if (connection == NULL || response == NULL || parsed == NULL ||
        download_streamed == NULL || failure_result == NULL ||
        (!parsed->has_content_length && !parsed->chunked) ||
        (parsed->has_content_length && !parsed->chunked &&
         parsed->content_length <= NEXUS_BROWSER_BODY_CAPACITY))
        return false;

    if (header_length > response_length) {
        *failure_result = -1;
        return false;
    }
    if (parsed->has_content_length &&
        (parsed->content_length > NEXUS_DOWNLOAD_MAX_BYTES ||
         parsed->content_length > UINT32_MAX)) {
        *failure_result = -4;
        return false;
    }
    if (!browser_content_type_is_binary_download(parsed) ||
        !nexus_download_filename(browser_address,
            parsed->has_content_disposition
                ? parsed->content_disposition : NULL,
            parsed->has_content_type ? parsed->content_type : NULL,
            browser_download_name)) {
        *failure_result = -6;
        return false;
    }

    /* Mount persistent Data on demand; large files are never RAM-only. */
    scan_files_once();
    if (!vfs_current_directory_writable()) {
        *failure_result = -5;
        return false;
    }
    uint32_t maximum_bytes = nxfs_get_max_file_bytes();
    if (maximum_bytes > NEXUS_DOWNLOAD_MAX_BYTES)
        maximum_bytes = NEXUS_DOWNLOAD_MAX_BYTES;
    if (maximum_bytes == 0U ||
        (parsed->has_content_length &&
         parsed->content_length > maximum_bytes)) {
        *failure_result = -5;
        return false;
    }

    char target[NEXUS_DOWNLOAD_NAME_MAX];
    if (!browser_choose_download_target(target)) {
        *failure_result = -5;
        return false;
    }
    const uint32_t expected = parsed->has_content_length
        ? (uint32_t)parsed->content_length
        : NEXUS_NXFS_STREAM_LENGTH_UNKNOWN;
    if (!vfs_stream_write_begin(target, expected)) {
        *failure_result = -5;
        return false;
    }

    uint32_t received = 0U;
    bool chunked_complete = false;
    struct nexus_http_chunked_decoder chunked_decoder;
    if (parsed->chunked)
        nexus_http_chunked_decoder_init(&chunked_decoder, maximum_bytes);

    const uint8_t *initial_body = response + header_length;
    size_t initial_length = response_length - header_length;
    if (parsed->chunked) {
        if (!browser_stream_chunked_input(
                &chunked_decoder, initial_body, initial_length,
                &received, &chunked_complete)) {
            vfs_stream_write_abort();
            *failure_result = -8;
            return false;
        }
    } else {
        if (initial_length > expected ||
            (initial_length != 0U &&
             !vfs_stream_write_append(initial_body, initial_length))) {
            vfs_stream_write_abort();
            *failure_result = -1;
            return false;
        }
        received = (uint32_t)initial_length;
    }

    const uint64_t start = timer_ticks();
    size_t last_reported_mib = received / (1024U * 1024U);
    while ((parsed->chunked ? !chunked_complete
                            : received < expected) &&
           timer_ticks() - start < NEXUS_BROWSER_DOWNLOAD_TIMEOUT_TICKS) {
        const int result = nexus_https_read(
            connection, browser_download_wire_chunk,
            sizeof(browser_download_wire_chunk));
        if (result > 0) {
            if ((size_t)result > sizeof(browser_download_wire_chunk)) {
                vfs_stream_write_abort();
                *failure_result = -1;
                return false;
            }
            if (parsed->chunked) {
                if (!browser_stream_chunked_input(
                        &chunked_decoder, browser_download_wire_chunk,
                        (size_t)result, &received, &chunked_complete)) {
                    vfs_stream_write_abort();
                    *failure_result = -8;
                    return false;
                }
            } else {
                if ((uint32_t)result > expected - received ||
                    !vfs_stream_write_append(browser_download_wire_chunk,
                                             (size_t)result)) {
                    vfs_stream_write_abort();
                    *failure_result = -1;
                    return false;
                }
                received += (uint32_t)result;
            }

            const size_t completed_mib = received / (1024U * 1024U);
            if (completed_mib > last_reported_mib) {
                last_reported_mib = completed_mib;
                serial_write("BROWSER: streamed download MiB=");
                serial_write_hex(completed_mib);
                serial_write("\r\n");
            }
            continue;
        }
        if (result == 0) {
            vfs_stream_write_abort();
            *failure_result = -7;
            return false;
        }
        if (result != NEXUS_HTTPS_WANT_READ &&
            result != NEXUS_HTTPS_WANT_WRITE) {
            vfs_stream_write_abort();
            *failure_result = result;
            return false;
        }
        net_poll();
        __asm__ volatile ("pause" ::: "memory");
    }
    if (parsed->chunked ? !chunked_complete : received != expected) {
        vfs_stream_write_abort();
        *failure_result = -3;
        return false;
    }
    if (!vfs_stream_write_finish()) {
        vfs_stream_write_abort();
        *failure_result = -1;
        return false;
    }

    for (size_t i = 0U; i < sizeof(browser_download_name); ++i) {
        browser_download_name[i] = target[i];
        if (target[i] == '\0') break;
    }
    browser_download_length = received;
    browser_download_ready = false;
    parsed->body_length = received;
    *download_streamed = true;
    return true;
}

static bool browser_https_receive_response(
    struct nexus_https_connection *connection,
    uint8_t *response, size_t response_capacity, size_t *response_length,
    uint8_t *body, size_t body_capacity,
    struct nexus_http_response *parsed,
    bool *orderly_eof, int *failure_result,
    bool *download_streamed) {
    if (connection == NULL || response == NULL || response_capacity == 0U ||
        response_length == NULL || body == NULL || body_capacity == 0U ||
        parsed == NULL || orderly_eof == NULL || failure_result == NULL ||
        download_streamed == NULL) return false;
    *failure_result = 0;
    *response_length = 0U;
    *orderly_eof = false;
    *download_streamed = false;
    const uint64_t start = timer_ticks();

    while (*response_length < response_capacity &&
           timer_ticks() - start < 3000U) {
        const int result = nexus_https_read(
            connection, response + *response_length,
            response_capacity - *response_length);
        if (result > 0) {
            if ((size_t)result > response_capacity - *response_length) {
                *failure_result = -1;
                return false;
            }
            *response_length += (size_t)result;

            size_t header_length = 0U;
            struct nexus_http_response header = {0};
            if (nexus_http_decode_headers(response, *response_length,
                                          &header_length, &header)) {
                if (header.status_code >= 200U && header.status_code < 300U &&
                    ((header.has_content_length &&
                      header.content_length > body_capacity) ||
                     header.chunked) &&
                    browser_content_type_is_binary_download(&header)) {
                    *parsed = header;
                    return browser_https_stream_large_download(
                        connection, response, *response_length,
                        header_length, parsed, download_streamed,
                        failure_result);
                }
            }

            /*
             * Normal documents still use the bounded page parser. Keep
             * receiving self-delimited responses until the complete body is
             * present; larger binary attachments took the streaming path above.
             */
            if (nexus_http_decode_response(response, *response_length,
                                           body, body_capacity, parsed) &&
                (parsed->has_content_length || parsed->chunked))
                break;
            continue;
        }
        if (result == 0) {
            *orderly_eof = true;
            break;
        }
        if (result != NEXUS_HTTPS_WANT_READ &&
            result != NEXUS_HTTPS_WANT_WRITE) {
            *failure_result = result;
            return false;
        }
        net_poll();
        __asm__ volatile ("pause" ::: "memory");
    }
    if (*response_length == 0U && !*orderly_eof)
        *failure_result = -2;
    else if (*response_length != 0U && !*orderly_eof &&
             timer_ticks() - start >= 3000U)
        *failure_result = -3;
    return *response_length != 0U;
}

static void browser_navigate(bool record_history) {
    size_t redirect_count = 0U;
    bool history_saved = false;
    bool search_request = browser_address_is_search_query();
    bool search_use_bing = true;
    bool search_fallback_attempted = false;
    browser_search_page = false;
    browser_search_result_count = 0U;
    browser_search_selected = 0U;
    browser_download_ready = false;
    browser_download_length = 0U;
    browser_download_name[0] = '\0';
browser_retry:
    browser_clear_page();
    if (browser_address_length == 0U) {
        browser_set_status("Enter a search query or URL");
        return;
    }

    bool use_https = true;
    char host[64];
    char path[NEXUS_BROWSER_SEARCH_PATH_MAX];
    size_t host_length = 0U;
    size_t path_length = 0U;
    if (search_request) {
        const bool target_ready = search_use_bing
            ? (browser_build_search_target(
                   host, sizeof(host), &host_length,
                   path, sizeof(path), &path_length) &&
               nexus_browser_search_build_bing_path(
                   browser_address, browser_address_length,
                   path, sizeof(path), &path_length))
            : browser_build_duckduckgo_search_target(
                   host, sizeof(host), &host_length,
                   path, sizeof(path), &path_length);
        if (!target_ready) {
            browser_set_status("Search query is empty, invalid or too long");
            return;
        }
    } else {
        size_t address_start = 0U;
        if (browser_starts_with(browser_address, browser_address_length,
                                "https://")) {
            address_start = 8U;
        } else if (browser_starts_with(browser_address, browser_address_length,
                                       "http://")) {
            use_https = false;
            address_start = 7U;
        } else {
            for (size_t i = 0U; i + 2U < browser_address_length; ++i) {
                if (browser_address[i] == ':' &&
                    browser_address[i + 1U] == '/' &&
                    browser_address[i + 2U] == '/') {
                    browser_set_status("Unsupported URL scheme");
                    return;
                }
            }
        }

        bool in_path = false;
        path[path_length++] = '/';
        for (size_t i = address_start; i < browser_address_length; ++i) {
            const char ch = browser_address[i];
            if (!in_path && ch == '/') {
                in_path = true;
                path_length = 0U;
                path[path_length++] = '/';
                continue;
            }
            if (!in_path) {
                if (host_length >= sizeof(host) - 1U) {
                    browser_set_status("Host name is too long");
                    return;
                }
                host[host_length++] = ch;
            } else {
                if (ch == '#') break;
                if (path_length >= sizeof(path) - 1U ||
                    ch < 0x21 || ch > 0x7E) {
                    browser_set_status("Invalid or overlong URL path");
                    return;
                }
                path[path_length++] = ch;
            }
        }
        if (host_length == 0U) {
            browser_set_status("Enter a host name");
            return;
        }
        host[host_length] = '\0';
        path[path_length] = '\0';
        if (!browser_valid_host(host, host_length)) {
            browser_set_status(
                "Invalid host; ports and IPv6 literals are not supported");
            return;
        }
    }
    if (record_history && !history_saved) {
        if (!nexus_browser_history_push(&browser_history, browser_address)) {
            browser_set_status("Browser history could not store this address");
            return;
        }
        history_saved = true;
    }

    struct nexus_https_connection https = {0};
    bool https_open = false;
    if (use_https) {
        size_t ca_length = 0U;
        browser_set_status("Loading built-in Mozilla trust store...");
        if (!browser_load_ca_bundle(&ca_length)) {
            if (search_request)
                serial_write("NEXUS BING SEARCH TLS ROOTS MISSING\r\n");
            browser_set_status(
                "No built-in CA store; add a valid NEXUS.CRT to Nexus Data");
            browser_clear_ca_bundle();
            return;
        }
        browser_set_status("Opening verified TLS 1.3 connection...");
        const int connect_result = nexus_https_connect(
            &https, host, browser_ca_bundle_data, ca_length, 1800U);
        browser_clear_ca_bundle();
        if (connect_result != 0 || !nexus_https_is_verified(&https)) {
            nexus_https_close(&https);
            if (search_request) {
                if (connect_result == NEXUS_HTTPS_ERR_DNS) {
                    serial_write("NEXUS BING SEARCH DNS RESOLUTION FAILED\r\n");
                } else if (connect_result == NEXUS_HTTPS_ERR_CONNECT) {
                    serial_write("NEXUS BING SEARCH TCP CONNECT FAILED\r\n");
                } else if (connect_result == NEXUS_HTTPS_ERR_TIMEOUT) {
                    serial_write("NEXUS BING SEARCH HTTPS CONNECT TIMEOUT\r\n");
                } else if (connect_result == NEXUS_HTTPS_ERR_TLS) {
                    serial_write("NEXUS BING SEARCH TLS CERTIFICATE VERIFY FAILED\r\n");
                } else {
                    serial_write("NEXUS BING SEARCH TLS STACK FAILED code=");
                    serial_write_hex((uint64_t)(int64_t)connect_result);
                    serial_write("\r\n");
                }
            }
            if (browser_search_fallback(
                    search_request, &search_use_bing,
                    &search_fallback_attempted)) goto browser_retry;
            if (search_request) serial_write("NEXUS WEB SEARCH FAILED\r\n");
            browser_set_status(
                "HTTPS failed: check CA trust bundle, RTC clock and network");
            return;
        }
        https_open = true;
    } else {
        browser_set_status("Resolving host...");
        uint8_t address[4];
        if (!net_dns_resolve(host, address, 600U)) {
            browser_set_status("DNS failed; check DHCP/network");
            return;
        }
        browser_set_status("Opening HTTP connection...");
        if (!net_tcp_connect(address, 80U, 800U)) {
            browser_set_status("TCP connection to port 80 failed");
            return;
        }
    }

    char request[1536];
    size_t request_length = 0U;
    char search_form_body[NEXUS_BROWSER_SEARCH_PATH_MAX];
    size_t search_form_body_length = 0U;
    const bool duckduckgo_form_post = search_request && !search_use_bing;
    const bool form_body_ready = !duckduckgo_form_post ||
        nexus_browser_search_build_form_body(
            browser_address, browser_address_length,
            search_form_body, sizeof(search_form_body),
            &search_form_body_length);
    char content_length_text[21];
    format_u64((uint64_t)search_form_body_length, content_length_text);

    const bool request_ok = form_body_ready &&
        browser_append_text(request, sizeof(request), &request_length,
                            duckduckgo_form_post ? "POST " : "GET ") &&
        browser_append_text(request, sizeof(request), &request_length, path) &&
        browser_append_text(request, sizeof(request), &request_length,
                            " HTTP/1.1\r\nHost: ") &&
        browser_append_text(request, sizeof(request), &request_length, host) &&
        (duckduckgo_form_post
            ? (browser_append_text(request, sizeof(request), &request_length,
                    "\r\nContent-Type: application/x-www-form-urlencoded\r\n"
                    "Content-Length: ") &&
               browser_append_text(request, sizeof(request), &request_length,
                    content_length_text) &&
               browser_append_text(request, sizeof(request), &request_length,
                    "\r\nOrigin: https://html.duckduckgo.com\r\n"
                    "Referer: https://html.duckduckgo.com/\r\n"
                    "User-Agent: Mozilla/5.0 (X11; Linux x86_64) "
                    "AppleWebKit/537.36 (KHTML, like Gecko) Chrome/128.0.0.0 Safari/537.36\r\n"
                    "Accept: text/html,application/xhtml+xml,application/xml;q=0.9,*/*;q=0.8\r\n"
                    "Accept-Language: en-US,en;q=0.8\r\n"
                    "Accept-Encoding: identity\r\n"
                    "Sec-Fetch-Dest: document\r\nSec-Fetch-Mode: navigate\r\n"
                    "Sec-Fetch-Site: same-origin\r\nSec-Fetch-User: ?1\r\n"
                    "Upgrade-Insecure-Requests: 1\r\n"
                    "Cache-Control: no-cache\r\nConnection: close\r\n\r\n"))
            : (search_request
                ? browser_append_text(request, sizeof(request), &request_length,
                    "\r\nUser-Agent: Mozilla/5.0 (X11; Linux x86_64) "
                    "AppleWebKit/537.36 (KHTML, like Gecko) Chrome/128.0.0.0 Safari/537.36\r\n"
                    "Accept: text/html,application/xhtml+xml,application/xml;q=0.9,*/*;q=0.8\r\n"
                    "Accept-Language: en-US,en;q=0.9\r\n"
                    "Accept-Encoding: identity\r\n"
                    "Upgrade-Insecure-Requests: 1\r\n"
                    "Cache-Control: no-cache\r\nPragma: no-cache\r\n"
                    "Sec-Fetch-Dest: document\r\nSec-Fetch-Mode: navigate\r\n"
                    "Sec-Fetch-Site: none\r\nSec-Fetch-User: ?1\r\n"
                    "Connection: close\r\n\r\n")
                : browser_append_text(request, sizeof(request), &request_length,
                    "\r\nUser-Agent: NexusBrowser/0.3\r\n"
                    "Accept: text/html,text/plain,*/*\r\n"
                    "Accept-Encoding: identity\r\n"
                    "Cache-Control: no-cache\r\n"
                    "Connection: close\r\n\r\n")));

    bool request_sent = false;
    if (request_ok) {
        request_sent = use_https
            ? browser_https_send_all(
                &https, (const unsigned char *)request, request_length)
            : net_tcp_send(request, (uint16_t)request_length);
        if (request_sent && duckduckgo_form_post) {
            request_sent = browser_https_send_all(
                &https, (const unsigned char *)search_form_body,
                search_form_body_length);
        }
    }
    if (!request_sent) {
        if (https_open) nexus_https_close(&https);
        else net_tcp_close();
        if (browser_search_fallback(
                search_request, &search_use_bing,
                &search_fallback_attempted)) goto browser_retry;
        if (search_request) serial_write("NEXUS WEB SEARCH FAILED\r\n");
        browser_set_status("HTTP request could not be sent");
        return;
    }

    uint8_t *response = browser_response_buffer;
    uint8_t *body = browser_body_buffer;
    struct nexus_http_response parsed;
    size_t response_length = 0U;
    bool orderly_eof = false;
    int receive_error = 0;
    bool receive_ok = true;
    bool download_streamed = false;
    browser_set_status(use_https
        ? "Receiving encrypted HTTPS response..."
        : "Receiving unencrypted HTTP response...");
    if (use_https) {
        receive_ok = browser_https_receive_response(
            &https, response, NEXUS_BROWSER_RESPONSE_CAPACITY,
            &response_length, body, NEXUS_BROWSER_BODY_CAPACITY,
            &parsed, &orderly_eof, &receive_error,
            &download_streamed);
        if (search_request && !receive_ok) {
            serial_write("NEXUS BING SEARCH TLS READ FAILED code=");
            serial_write_hex((uint64_t)(int64_t)receive_error);
            serial_write("\r\n");
        }
        nexus_https_close(&https);
        https_open = false;
        if (download_streamed) {
            browser_clear_page();
            browser_append_page_text("DOWNLOAD SAVED TO NEXUS DATA\\n\\nFILE: ");
            browser_append_page_text(browser_download_name);
            browser_append_page_text("\\n\\nSIZE: ");
            char saved_size[21];
            format_u64(browser_download_length, saved_size);
            browser_append_page_text(saved_size);
            browser_append_page_text(" BYTES\\n\\n");
            browser_append_page_text(
                "THE FILE WAS COMMITTED ONLY AFTER ITS FULL VERIFIED HTTPS BODY ARRIVED.");
            browser_address_edited = false;
            browser_set_status("Large HTTPS download saved to Nexus Data");
            return;
        }
    } else {
        const uint64_t start = timer_ticks();
        uint64_t last_data = start;
        while (timer_ticks() - start < 600U &&
               (response_length == 0U || timer_ticks() - last_data < 40U) &&
               response_length < NEXUS_BROWSER_RESPONSE_CAPACITY) {
            net_poll();
            const size_t received =
                net_tcp_receive(response + response_length,
                                NEXUS_BROWSER_RESPONSE_CAPACITY - response_length);
            if (received != 0U) {
                response_length += received;
                last_data = timer_ticks();
            }
            __asm__ volatile ("pause" ::: "memory");
        }
        net_tcp_close();
    }

    if (!receive_ok || response_length == 0U) {
        if (browser_search_fallback(
                search_request, &search_use_bing,
                &search_fallback_attempted)) goto browser_retry;
        if (search_request) serial_write("NEXUS WEB SEARCH FAILED\r\n");
        if (receive_error == -4)
            browser_set_status("Download exceeds the 256 MiB Nexus browser limit");
        else if (receive_error == -5)
            browser_set_status("Large downloads require writable Nexus Data with enough file-slot space");
        else if (receive_error == -6)
            browser_set_status("Large response is not a supported binary attachment");
        else if (receive_error == -7)
            browser_set_status("HTTPS closed before the complete download arrived");
        else if (receive_error == -8)
            browser_set_status("Chunked HTTPS download had invalid framing or exceeded the Data file limit");
        else
            browser_set_status(use_https
                ? "No complete TLS response received"
                : "No HTTP response received");
        return;
    }
    if (!nexus_http_decode_response(response, response_length, body,
                                    NEXUS_BROWSER_BODY_CAPACITY, &parsed)) {
        if (browser_search_fallback(
                search_request, &search_use_bing,
                &search_fallback_attempted)) goto browser_retry;
        if (search_request) {
            serial_write("NEXUS BING SEARCH HTTP FRAMING INVALID length=");
            serial_write_hex(response_length);
            serial_write("\r\nNEXUS BING RAW RESPONSE PREFIX:\r\n");
            size_t debug_length = response_length < 256U
                ? response_length : 256U;
            char debug_line[65];
            for (size_t offset = 0U; offset < debug_length; offset += 64U) {
                size_t amount = debug_length - offset;
                if (amount > 64U) amount = 64U;
                for (size_t i = 0U; i < amount; ++i) {
                    const uint8_t value = response[offset + i];
                    debug_line[i] = value >= 0x20U && value <= 0x7EU
                        ? (char)value : '.';
                }
                debug_line[amount] = '\0';
                serial_write(debug_line);
                serial_write("\r\n");
            }
        }
        if (search_request) serial_write("NEXUS WEB SEARCH FAILED\r\n");
        browser_set_status("Invalid, truncated, or unsupported HTTP framing");
        return;
    }
    /* Require TLS close_notify for close-delimited bodies; a timed-out TLS
     * stream must not be mistaken for a complete page.
     */
    if (use_https && !parsed.has_content_length && !parsed.chunked &&
        !orderly_eof) {
        if (browser_search_fallback(
                search_request, &search_use_bing,
                &search_fallback_attempted)) goto browser_retry;
        if (search_request) serial_write("NEXUS WEB SEARCH FAILED\r\n");
        browser_set_status("HTTPS response ended before authenticated EOF");
        return;
    }
    if (browser_is_http_redirect(parsed.status_code)) {
        if (!parsed.has_location) {
            browser_set_status("Redirect response did not include Location");
            return;
        }
        if (redirect_count >= 5U) {
            browser_set_status("Redirect limit reached (maximum five hops)");
            return;
        }
        char redirect_target[sizeof(browser_address)];
        size_t redirect_length = 0U;
        size_t location_length = 0U;
        while (location_length < sizeof(parsed.location) &&
               parsed.location[location_length] != '\0')
            ++location_length;
        if (location_length == sizeof(parsed.location) ||
            !nexus_browser_resolve_redirect(
                host, host_length, path, path_length, use_https,
                parsed.location, location_length,
                redirect_target, sizeof(redirect_target), &redirect_length)) {
            browser_set_status(
                "Redirect rejected (invalid URL or HTTPS downgrade)");
            return;
        }
        for (size_t i = 0U; i < redirect_length; ++i)
            browser_address[i] = redirect_target[i];
        browser_address[redirect_length] = '\0';
        browser_address_length = redirect_length;
        search_request = false;
        ++redirect_count;
        goto browser_retry;
    }
    if (parsed.status_code < 200U || parsed.status_code >= 300U) {
        if (browser_search_fallback(
                search_request, &search_use_bing,
                &search_fallback_attempted)) goto browser_retry;
        if (search_request) serial_write("NEXUS WEB SEARCH FAILED\r\n");
        char number[21];
        char message[80] = "HTTP status ";
        format_u64(parsed.status_code, number);
        size_t length = 12U;
        for (size_t i = 0U; number[i] != '\0' &&
             length < sizeof(message) - 1U; ++i)
            message[length++] = number[i];
        message[length] = '\0';
        browser_set_status(message);
        return;
    }

    if (!search_request && use_https && parsed.body_length != 0U &&
        parsed.body_length <= NEXUS_BROWSER_BODY_CAPACITY &&
        nexus_download_filename(browser_address,
            parsed.has_content_disposition ? parsed.content_disposition : NULL,
            parsed.has_content_type ? parsed.content_type : NULL,
            browser_download_name)) {
        browser_download_ready = true;
        browser_download_length = parsed.body_length;
    }

    bool rendered_plain_text = false;
    if (!search_request && browser_download_ready &&
        parsed.has_content_disposition &&
        browser_content_disposition_is_attachment(parsed.content_disposition)) {
        browser_clear_page();
        browser_append_page_text("DOWNLOAD READY\\n\\n");
        browser_append_page_text(browser_download_name);
        browser_append_page_text("\\n\\nSIZE: ");
        char download_size[21];
        format_u64(browser_download_length, download_size);
        browser_append_page_text(download_size);
        browser_append_page_text(" BYTES\\n\\n");
        browser_append_page_text("PRESS F6 OR CLICK SAVE TO STORE THIS FILE");
        browser_address_edited = false;
        browser_set_status("Verified HTTPS attachment ready; press F6 or click SAVE");
        return;
    }
    if (search_request &&
        (!parsed.has_content_type ||
         browser_content_type_is(parsed.content_type, "text/html") ||
         browser_content_type_is(parsed.content_type, "application/xhtml+xml") ||
         browser_content_type_is(parsed.content_type, "application/rss+xml") ||
         browser_content_type_is(parsed.content_type, "application/xml") ||
         browser_content_type_is(parsed.content_type, "text/xml"))) {
        size_t result_count = 0U;
        if (nexus_browser_search_is_challenge(body, parsed.body_length)) {
            serial_write(search_use_bing
                ? "NEXUS BING SEARCH CHALLENGE\r\n"
                : "NEXUS DUCKDUCKGO SEARCH CHALLENGE\r\n");
            if (browser_search_fallback(
                    search_request, &search_use_bing,
                    &search_fallback_attempted)) goto browser_retry;
            if (search_request) serial_write("NEXUS WEB SEARCH FAILED\r\n");
            browser_set_status(
                "Search provider blocked this request (anti-bot challenge)");
            browser_render_plain_body(body, parsed.body_length);
            return;
        }
        const bool bing_rss = search_use_bing && parsed.has_content_type &&
            (browser_content_type_is(parsed.content_type, "application/rss+xml") ||
             browser_content_type_is(parsed.content_type, "application/xml") ||
             browser_content_type_is(parsed.content_type, "text/xml"));
        const bool results_ready = bing_rss
            ? nexus_browser_search_parse_bing_rss(
                body, parsed.body_length, browser_search_results,
                NEXUS_BROWSER_SEARCH_MAX_RESULTS, &result_count)
            : search_use_bing
                ? nexus_browser_search_parse_bing(
                    body, parsed.body_length, browser_search_results,
                    NEXUS_BROWSER_SEARCH_MAX_RESULTS, &result_count)
                : nexus_browser_search_parse(
                    body, parsed.body_length, browser_search_results,
                    NEXUS_BROWSER_SEARCH_MAX_RESULTS, &result_count);
        if (results_ready) {
            browser_search_result_count = result_count;
            browser_search_selected = 0U;
            serial_write(search_use_bing
                ? "NEXUS BING SEARCH RESULTS READY count="
                : "NEXUS DUCKDUCKGO SEARCH RESULTS READY count=");
            serial_write_hex((uint64_t)result_count);
            serial_write("\r\nNEXUS WEB SEARCH RESULTS READY count=");
            serial_write_hex((uint64_t)result_count);
            serial_write("\r\n");
            browser_render_search_results();
            browser_address_edited = false;
            browser_set_status(use_https
                ? "Web results received over verified HTTPS/TLS 1.3"
                : "Search provider response was not encrypted");
            return;
        }
        if (search_use_bing) {
            serial_write("NEXUS BING SEARCH NO COMPATIBLE RESULT LINKS status=");
            serial_write_hex(parsed.status_code);
            serial_write(" body-bytes=");
            serial_write_hex(parsed.body_length);
            serial_write(" content-type=");
            serial_write(parsed.has_content_type
                ? parsed.content_type : "(missing)");
            serial_write("\r\nNEXUS BING RESPONSE PREFIX:\r\n");
            size_t debug_length = parsed.body_length < 192U
                ? parsed.body_length : 192U;
            char debug_line[49];
            for (size_t offset = 0U; offset < debug_length; offset += 48U) {
                size_t amount = debug_length - offset;
                if (amount > 48U) amount = 48U;
                for (size_t i = 0U; i < amount; ++i) {
                    const uint8_t value = body[offset + i];
                    debug_line[i] = value >= 0x20U && value <= 0x7EU
                        ? (char)value : '.';
                }
                debug_line[amount] = '\0';
                serial_write(debug_line);
                serial_write("\r\n");
            }
        } else {
            serial_write("NEXUS DUCKDUCKGO SEARCH NO COMPATIBLE RESULT LINKS\r\n");
        }
        if (browser_search_fallback(
                search_request, &search_use_bing,
                &search_fallback_attempted)) goto browser_retry;
        if (search_request) serial_write("NEXUS WEB SEARCH FAILED\r\n");
        browser_set_status(
            "No compatible result links; showing the search page text");
    }
    if (parsed.has_content_type) {
        if (browser_content_type_is(parsed.content_type, "text/plain") ||
            browser_content_type_is(parsed.content_type, "application/json") ||
            browser_content_type_is(parsed.content_type, "application/xml") ||
            browser_content_type_is(parsed.content_type, "text/xml") ||
            browser_content_type_is(parsed.content_type, "text/css")) {
            browser_render_plain_body(body, parsed.body_length);
            rendered_plain_text = true;
        } else if (!browser_content_type_is(parsed.content_type, "text/html") &&
                   !browser_content_type_is(
                       parsed.content_type, "application/xhtml+xml")) {
            if (search_request) {
                if (browser_search_fallback(
                        search_request, &search_use_bing,
                        &search_fallback_attempted)) goto browser_retry;
                serial_write("NEXUS WEB SEARCH FAILED\r\n");
                browser_set_status("Search response has an unsupported content type");
                return;
            }
            if (!browser_download_ready) {
                browser_set_status(use_https
                    ? "Could not prepare this file for download"
                    : "Downloads require verified HTTPS; use an https:// URL");
                return;
            }
            browser_clear_page();
            browser_append_page_text("DOWNLOAD READY\n\n");
            browser_append_page_text(browser_download_name);
            browser_append_page_text("\n\nSIZE: ");
            char download_size[21];
            format_u64(browser_download_length, download_size);
            browser_append_page_text(download_size);
            browser_append_page_text(" BYTES\n\n");
            browser_append_page_text("PRESS F6 OR CLICK SAVE TO STORE THIS FILE");
            browser_address_edited = false;
            browser_set_status("Verified HTTPS file ready; press F6 or click SAVE");
            return;
        }
    }
    if (!rendered_plain_text)
        browser_render_body(body, parsed.body_length);
    browser_address_edited = false;
    if (browser_content_truncated) {
        browser_set_status(browser_download_ready
            ? "Page clipped; verified download copy is ready with F6"
            : "Page text clipped to the bounded browser view");
    } else if (use_https) {
        browser_set_status(browser_download_ready
            ? "Verified HTTPS page ready; press F6 to save a copy"
            : (rendered_plain_text
                ? "HTTPS certificate verified (TLS 1.3); plain text"
                : "HTTPS certificate verified (TLS 1.3); HTML text only"));
    } else {
        browser_set_status(rendered_plain_text
            ? "HTTP loaded without encryption; downloads disabled"
            : "HTTP loaded without encryption; downloads disabled");
    }
}
static void browser_history_navigate(bool forward) {
    char destination[sizeof(browser_address)];
    const bool moved = forward
        ? nexus_browser_history_forward(&browser_history, destination,
                                        sizeof(destination))
        : nexus_browser_history_back(&browser_history, destination,
                                     sizeof(destination));
    if (!moved) {
        browser_set_status(forward ? "No forward page in this session"
                                   : "No previous page in this session");
        return;
    }

    size_t length = 0U;
    while (length < sizeof(browser_address) - 1U &&
           destination[length] != '\0') {
        browser_address[length] = destination[length];
        ++length;
    }
    browser_address[length] = '\0';
    browser_address_length = length;
    browser_address_edited = false;
    browser_navigate(false);
}

static const char *terminal_command_argument(const char *input,
                                               const char *command) {
    if (input == NULL || command == NULL) return NULL;
    size_t i = 0U;
    while (command[i] != '\0' && input[i] == command[i]) ++i;
    if (command[i] != '\0' || input[i] != ' ' || input[i + 1U] == '\0')
        return NULL;
    return input + i + 1U;
}

static void terminal_set_message(const char *message) {
    size_t i = 0U;
    if (message == NULL) message = "";
    while (message[i] != '\0' && i < sizeof(terminal_output) - 1U) {
        terminal_output[i] = message[i];
        ++i;
    }
    terminal_output[i] = '\0';
}

static void terminal_execute(void) {
    terminal_output[0] = '\0';
    if (terminal_input_length == 0U) return;
    terminal_input[terminal_input_length] = '\0';
    if (terminal_input[0] == 'h' && terminal_input[1] == 'e' &&
        terminal_input[2] == 'l' && terminal_input[3] == 'p' &&
        terminal_input[4] == '\0') {
        const char *s = "help about diag firmware acpi cpu pci drivers driverlist drivererrors driverrescan driverload NAME driverunload NAME netdiag storage gpu logs trace performance perf debug sdk mem uptime net dns HOST http HOST ls cat FILE run FILE ps touch write save rm clear";
        size_t i = 0; while (s[i] != '\0' && i < sizeof(terminal_output)-1U) { terminal_output[i]=s[i]; ++i; }
        terminal_output[i]='\0';
    } else if (terminal_input[0]=='a' && terminal_input[1]=='b' &&
               terminal_input[2]=='o' && terminal_input[3]=='u' &&
               terminal_input[4]=='t' && terminal_input[5]=='\0') {
        const char *s = "Nexus OS original x86-64 kernel";
        size_t i=0; while(s[i]!='\0' && i<sizeof(terminal_output)-1U){terminal_output[i]=s[i];++i;} terminal_output[i]='\0';
    } else if (terminal_input[0]=='m' && terminal_input[1]=='e' &&
               terminal_input[2]=='m' && terminal_input[3]=='\0') {
        const char *label = "free bytes: ";
        size_t n = 0;
        while (label[n] != '\0' && n < sizeof(terminal_output)-1U) {
            terminal_output[n] = label[n]; ++n;
        }
        char number[21];
        format_u64(memory_free_bytes(), number);
        for (size_t k = 0; number[k] != '\0' &&
             n < sizeof(terminal_output)-1U; ++k) terminal_output[n++] = number[k];
        terminal_output[n] = '\0';
    } else if (terminal_input[0]=='u' && terminal_input[1]=='p' &&
               terminal_input[2]=='t' && terminal_input[3]=='i' &&
               terminal_input[4]=='m' && terminal_input[5]=='e' &&
               terminal_input[6]=='\0') {
        const uint64_t seconds = timer_ticks() / 100U;
        const char *label = "uptime seconds: ";
        size_t n = 0;
        while (label[n] != '\0' && n < sizeof(terminal_output)-1U) {
            terminal_output[n] = label[n]; ++n;
        }
        char number[21];
        format_u64(seconds, number);
        for (size_t k = 0; number[k] != '\0' &&
             n < sizeof(terminal_output)-1U; ++k) terminal_output[n++] = number[k];
        terminal_output[n] = '\0';
    } else if (terminal_input[0]=='n' && terminal_input[1]=='e' &&
               terminal_input[2]=='t' && terminal_input[3]=='\0') {
        struct nexus_net_info info;
        if (!net_get_info(&info)) {
            const char *message = "no Ethernet interface";
            size_t out = 0U;
            while (message[out] != '\0' && out < sizeof(terminal_output) - 1U) {
                terminal_output[out] = message[out]; ++out;
            }
            terminal_output[out] = '\0';
        } else if (!info.ipv4_configured) {
            const char *message = "Ethernet ready; no IPv4 address yet";
            size_t out = 0U;
            while (message[out] != '\0' && out < sizeof(terminal_output) - 1U) {
                terminal_output[out] = message[out]; ++out;
            }
            terminal_output[out] = '\0';
        } else {
            size_t out = 0U;
            const char *label = "IPv4 ";
            for (size_t i = 0; label[i] != '\0' &&
                 out < sizeof(terminal_output) - 1U; ++i) {
                terminal_output[out++] = label[i];
            }
            for (size_t i = 0; i < 4U; ++i) {
                char number[21];
                format_u64(info.ipv4[i], number);
                for (size_t j = 0; number[j] != '\0' &&
                     out < sizeof(terminal_output) - 2U; ++j) {
                    terminal_output[out++] = number[j];
                }
                if (i != 3U && out < sizeof(terminal_output) - 1U)
                    terminal_output[out++] = '.';
            }
            const char *gateway_label = " gw ";
            for (size_t i = 0; gateway_label[i] != '\0' &&
                 out < sizeof(terminal_output) - 1U; ++i) {
                terminal_output[out++] = gateway_label[i];
            }
            for (size_t i = 0; i < 4U; ++i) {
                char number[21];
                format_u64(info.gateway[i], number);
                for (size_t j = 0; number[j] != '\0' &&
                     out < sizeof(terminal_output) - 2U; ++j) {
                    terminal_output[out++] = number[j];
                }
                if (i != 3U && out < sizeof(terminal_output) - 1U)
                    terminal_output[out++] = '.';
            }
            terminal_output[out] = '\0';
        }
    } else if (terminal_input[0]=='d' && terminal_input[1]=='n' &&
               terminal_input[2]=='s' && terminal_input[3]==' ') {
        uint8_t address[4];
        if (net_dns_resolve(terminal_input + 4, address, 600U)) {
            size_t out = 0U;
            for (size_t i = 0; i < 4U; ++i) {
                char number[21];
                format_u64(address[i], number);
                for (size_t j = 0; number[j] != '\0' &&
                     out < sizeof(terminal_output) - 2U; ++j) {
                    terminal_output[out++] = number[j];
                }
                if (i != 3U && out < sizeof(terminal_output) - 1U)
                    terminal_output[out++] = '.';
            }
            terminal_output[out] = '\0';
        } else {
            const char *message = "DNS lookup failed";
            size_t out = 0U;
            while (message[out] != '\0' &&
                   out < sizeof(terminal_output) - 1U) {
                terminal_output[out] = message[out]; ++out;
            }
            terminal_output[out] = '\0';
        }
    } else if (terminal_input[0]=='h' && terminal_input[1]=='t' &&
               terminal_input[2]=='t' && terminal_input[3]=='p' &&
               terminal_input[4]==' ') {
        const char *host = terminal_input + 5;
        size_t host_length = 0U;
        while (host[host_length] != '\0') ++host_length;
        uint8_t address[4];
        if (host_length == 0U ||
            !net_dns_resolve(host, address, 600U)) {
            const char *message = "HTTP: DNS lookup failed";
            size_t out = 0U;
            while (message[out] != '\0' &&
                   out < sizeof(terminal_output) - 1U) {
                terminal_output[out] = message[out]; ++out;
            }
            terminal_output[out] = '\0';
        } else if (!net_tcp_connect(address, 80U, 800U)) {
            const char *message = "HTTP: TCP connection failed";
            size_t out = 0U;
            while (message[out] != '\0' &&
                   out < sizeof(terminal_output) - 1U) {
                terminal_output[out] = message[out]; ++out;
            }
            terminal_output[out] = '\0';
        } else {
            char request[160];
            size_t request_length = 0U;
            const char *prefix = "GET / HTTP/1.0\r\nHost: ";
            const char *suffix = "\r\nConnection: close\r\n\r\n";
            while (prefix[request_length] != '\0') {
                request[request_length] = prefix[request_length];
                ++request_length;
            }
            for (size_t i = 0; i < host_length &&
                 request_length < sizeof(request) - 1U; ++i) {
                request[request_length++] = host[i];
            }
            for (size_t i = 0; suffix[i] != '\0' &&
                 request_length < sizeof(request); ++i) {
                request[request_length++] = suffix[i];
            }
            uint8_t response[sizeof(terminal_output) - 1U];
            size_t response_length = 0U;
            if (request_length > sizeof(request) ||
                !net_tcp_send(request, (uint16_t)request_length)) {
                const char *message = "HTTP: request send failed";
                size_t out = 0U;
                while (message[out] != '\0' &&
                       out < sizeof(terminal_output) - 1U) {
                    terminal_output[out] = message[out]; ++out;
                }
                terminal_output[out] = '\0';
            } else {
                const uint64_t wait_start = timer_ticks();
                uint64_t last_data = wait_start;
                while (timer_ticks() - wait_start < 400U &&
                       (response_length == 0U ||
                        timer_ticks() - last_data < 60U) &&
                       response_length < sizeof(response)) {
                    net_poll();
                    const size_t got =
                        net_tcp_receive(response + response_length,
                                        sizeof(response) - response_length);
                    if (got != 0U) {
                        response_length += got;
                        last_data = timer_ticks();
                    }
                    __asm__ volatile ("pause");
                }
                if (response_length == 0U) {
                    const char *message = "HTTP: no response";
                    size_t out = 0U;
                    while (message[out] != '\0' &&
                           out < sizeof(terminal_output) - 1U) {
                        terminal_output[out] = message[out]; ++out;
                    }
                    terminal_output[out] = '\0';
                } else {
                    for (size_t i = 0; i < response_length; ++i) {
                        const uint8_t ch = response[i];
                        terminal_output[i] =
                            (ch >= 0x20U && ch <= 0x7EU) || ch == '\n'
                                ? (char)ch : ' ';
                    }
                    terminal_output[response_length] = '\0';
                }
            }
            net_tcp_close();
        }
    } else if (terminal_command_argument(terminal_input, "driverload") != NULL) {
        const char *name = terminal_command_argument(terminal_input, "driverload");
        terminal_set_message(nexus_driver_manager_load(name)
            ? "driver loaded; matching devices retried"
            : "driver load refused: unknown driver or dependency missing");
    } else if (terminal_command_argument(terminal_input, "driverunload") != NULL) {
        const char *name = terminal_command_argument(terminal_input, "driverunload");
        terminal_set_message(nexus_driver_manager_unload(name)
            ? "driver unloaded"
            : "unload refused: active binding, dependent driver or unknown driver");
    } else if (terminal_input[0]=='d' && terminal_input[1]=='r' &&
               terminal_input[2]=='i' && terminal_input[3]=='v' &&
               terminal_input[4]=='e' && terminal_input[5]=='r' &&
               terminal_input[6]=='r' && terminal_input[7]=='e' &&
               terminal_input[8]=='s' && terminal_input[9]=='c' &&
               terminal_input[10]=='a' && terminal_input[11]=='n' &&
               terminal_input[12]=='\0') {
        const size_t rebound = nexus_driver_manager_rescan();
        char number[21];
        format_u64(rebound, number);
        size_t out = 0U;
        const char *prefix = "devices rebound ";
        while (prefix[out] != '\0' && out < sizeof(terminal_output) - 1U) {
            terminal_output[out] = prefix[out];
            ++out;
        }
        for (size_t i = 0U; number[i] != '\0' &&
             out < sizeof(terminal_output) - 1U; ++i)
            terminal_output[out++] = number[i];
        terminal_output[out] = '\0';
    } else if (terminal_input[0]=='s' && terminal_input[1]=='a' &&
               terminal_input[2]=='v' && terminal_input[3]=='e' &&
               terminal_input[4]==' ') {
        const bool ok = vfs_save_ram_file_to_nxfs(terminal_input + 5);
        const char *message = ok
            ? "saved to persistent NexusFS"
            : "save unavailable: mount writable NexusFS and use a RAM file";
        size_t out = 0U;
        while (message[out] != '\0' && out < sizeof(terminal_output) - 1U) {
            terminal_output[out] = message[out];
            ++out;
        }
        terminal_output[out] = '\0';
    } else if (terminal_input[0]=='t' && terminal_input[1]=='o' &&
               terminal_input[2]=='u' && terminal_input[3]=='c' &&
               terminal_input[4]=='h' && terminal_input[5]==' ') {
        const bool ok = vfs_ramfs_create(terminal_input + 6);
        const char *message = ok ? "RAM file created" : "invalid name or RAMFS full";
        size_t out = 0U;
        while (message[out] != '\0' && out < sizeof(terminal_output) - 1U) {
            terminal_output[out] = message[out]; ++out;
        }
        terminal_output[out] = '\0';
    } else if (terminal_input[0]=='w' && terminal_input[1]=='r' &&
               terminal_input[2]=='i' && terminal_input[3]=='t' &&
               terminal_input[4]=='e' && terminal_input[5]==' ') {
        const char *argument = terminal_input + 6;
        size_t name_length = 0U;
        while (argument[name_length] != '\0' && argument[name_length] != ' ')
            ++name_length;
        if (argument[name_length] != ' ' || name_length == 0U ||
            name_length >= NEXUS_VFS_NAME_MAX) {
            const char *message = "usage: write NAME TEXT";
            size_t out = 0U;
            while (message[out] != '\0' && out < sizeof(terminal_output) - 1U) {
                terminal_output[out] = message[out]; ++out;
            }
            terminal_output[out] = '\0';
        } else {
            char filename[NEXUS_VFS_NAME_MAX];
            for (size_t i = 0; i < name_length; ++i) filename[i] = argument[i];
            filename[name_length] = '\0';
            const char *content = argument + name_length + 1U;
            size_t content_length = 0U;
            while (content[content_length] != '\0') ++content_length;
            const bool ok = vfs_ramfs_write(filename, content, content_length);
            const char *message = ok ? "RAM file written" : "write failed (RAM file limit 4096 bytes)";
            size_t out = 0U;
            while (message[out] != '\0' && out < sizeof(terminal_output) - 1U) {
                terminal_output[out] = message[out]; ++out;
            }
            terminal_output[out] = '\0';
        }
    } else if (terminal_input[0]=='r' && terminal_input[1]=='m' &&
               terminal_input[2]==' ') {
        const bool ok = vfs_remove_file(terminal_input + 3);
        const char *message = ok
            ? "writable file removed"
            : "file not found or volume is read-only";
        size_t out = 0U;
        while (message[out] != '\0' && out < sizeof(terminal_output) - 1U) {
            terminal_output[out] = message[out]; ++out;
        }
        terminal_output[out] = '\0';
    } else if (terminal_input[0]=='l' && terminal_input[1]=='s' &&
               terminal_input[2]=='\0') {
        if (!vfs_root_mounted() && !vfs_nxfs_mounted()) scan_files_once();
        size_t out=0;
        if (!vfs_has_filesystem()) {
            const char *s="no mounted volume";
            while(s[out]!='\0' && out<sizeof(terminal_output)-1U){terminal_output[out]=s[out];++out;}
        } else {
            for(size_t n=0;n<vfs_root_entry_count();++n) {
                struct nexus_vfs_dirent e;
                if(!vfs_root_entry(n,&e)) continue;
                for(size_t k=0;e.name[k]!='\0' && out<sizeof(terminal_output)-2U;++k)
                    terminal_output[out++]=e.name[k];
                if(out<sizeof(terminal_output)-1U) terminal_output[out++]=' ';
            }
            if(out==0U) { terminal_output[out++]='('; terminal_output[out++]='e'; terminal_output[out++]=')'; }
        }
        terminal_output[out]='\0';
    } else if (terminal_input[0]=='p' && terminal_input[1]=='s' &&
               terminal_input[2]=='\0') {
        size_t out = 0U;
        for (size_t slot = 0; slot < NEXUS_PROCESS_MAX; ++slot) {
            struct nexus_process_info info;
            if (!process_get_info(slot, &info)) continue;
            char number[21];
            format_u64(info.pid, number);
            const char *prefix = "pid ";
            for (size_t i = 0; prefix[i] != '\0' &&
                 out < sizeof(terminal_output) - 2U; ++i) {
                terminal_output[out++] = prefix[i];
            }
            for (size_t i = 0; number[i] != '\0' &&
                 out < sizeof(terminal_output) - 2U; ++i) {
                terminal_output[out++] = number[i];
            }
            if (out < sizeof(terminal_output) - 1U)
                terminal_output[out++] = ' ';
            for (size_t i = 0; info.name[i] != '\0' &&
                 out < sizeof(terminal_output) - 2U; ++i) {
                terminal_output[out++] = info.name[i];
            }
            const char *state = process_state_name(info.state);
            if (out < sizeof(terminal_output) - 1U)
                terminal_output[out++] = ' ';
            for (size_t i = 0; state[i] != '\0' &&
                 out < sizeof(terminal_output) - 2U; ++i) {
                terminal_output[out++] = state[i];
            }
            if (info.state == NEXUS_PROCESS_EXITED) {
                if (out < sizeof(terminal_output) - 1U)
                    terminal_output[out++] = ' ';
                format_u64(info.exit_status, number);
                for (size_t i = 0; number[i] != '\0' &&
                     out < sizeof(terminal_output) - 2U; ++i) {
                    terminal_output[out++] = number[i];
                }
            }
            if (out < sizeof(terminal_output) - 1U)
                terminal_output[out++] = ';';
            if (out < sizeof(terminal_output) - 1U)
                terminal_output[out++] = ' ';
        }
        if (out == 0U) {
            const char *message = "no process records";
            for (size_t i = 0; message[i] != '\0' &&
                 out < sizeof(terminal_output) - 1U; ++i) {
                terminal_output[out++] = message[i];
            }
        }
        terminal_output[out] = '\0';
    } else if (terminal_input[0]=='r' && terminal_input[1]=='u' &&
               terminal_input[2]=='n' && terminal_input[3]==' ') {
        if (!vfs_root_mounted() && !vfs_nxfs_mounted()) scan_files_once();
        struct nexus_process_result result;
        enum nexus_process_error error = NEXUS_PROCESS_ERROR_NONE;
        if (process_execute_file(terminal_input + 4, &result, &error)) {
            size_t out = 0U;
            const char *prefix = "pid ";
            for (size_t i = 0; prefix[i] != '\0' &&
                 out < sizeof(terminal_output) - 1U; ++i) {
                terminal_output[out++] = prefix[i];
            }
            char number[21];
            format_u64(result.pid, number);
            for (size_t i = 0; number[i] != '\0' &&
                 out < sizeof(terminal_output) - 1U; ++i) {
                terminal_output[out++] = number[i];
            }
            const char *middle = " exited ";
            for (size_t i = 0; middle[i] != '\0' &&
                 out < sizeof(terminal_output) - 1U; ++i) {
                terminal_output[out++] = middle[i];
            }
            format_u64(result.exit_status, number);
            for (size_t i = 0; number[i] != '\0' &&
                 out < sizeof(terminal_output) - 1U; ++i) {
                terminal_output[out++] = number[i];
            }
            terminal_output[out] = '\0';
        } else {
            const char *message = "program could not run";
            switch (error) {
                case NEXUS_PROCESS_ERROR_NO_VOLUME: message = "no mounted volume"; break;
                case NEXUS_PROCESS_ERROR_NOT_FOUND: message = "program not found"; break;
                case NEXUS_PROCESS_ERROR_IO: message = "program read error"; break;
                case NEXUS_PROCESS_ERROR_TOO_LARGE: message = "program exceeds 1 MiB limit"; break;
                case NEXUS_PROCESS_ERROR_TABLE_FULL: message = "process table full"; break;
                case NEXUS_PROCESS_ERROR_BAD_ELF: message = "invalid or unsupported ELF64 program"; break;
                case NEXUS_PROCESS_ERROR_EXECUTION: message = "program execution failed"; break;
                case NEXUS_PROCESS_ERROR_NO_MEMORY: message = "program staging memory unavailable"; break;
                default: break;
            }
            size_t out = 0U;
            while (message[out] != '\0' && out < sizeof(terminal_output) - 1U) {
                terminal_output[out] = message[out];
                ++out;
            }
            terminal_output[out] = '\0';
        }
    } else if (terminal_input[0]=='c' && terminal_input[1]=='a' &&
               terminal_input[2]=='t' && terminal_input[3]==' ') {
        if (!vfs_root_mounted() && !vfs_nxfs_mounted()) scan_files_once();
        const char *name=terminal_input+4;
        struct nexus_vfs_file file;
        if(vfs_open_readonly(name,&file)) {
            uint8_t data[sizeof(terminal_output)-1U]; size_t got=0;
            if(vfs_read(&file,data,sizeof(data),&got)) {
                for(size_t n=0;n<got;++n) {
                    uint8_t ch=data[n];
                    terminal_output[n]=(ch>=0x20U && ch<=0x7EU)?(char)ch:' ';
                }
                terminal_output[got]='\0';
            } else terminal_output[0]='?';
            vfs_close(&file);
        } else {
            const char *s="file not found";
            size_t n=0; while(s[n]!='\0' && n<sizeof(terminal_output)-1U){terminal_output[n]=s[n];++n;}
            terminal_output[n]='\0';
        }
    } else if (terminal_input[0]=='c' && terminal_input[1]=='l' &&
               terminal_input[2]=='e' && terminal_input[3]=='a' &&
               terminal_input[4]=='r' && terminal_input[5]=='\0') {
        terminal_output[0]='\0';
    } else if (!nexus_diagnostics_command(terminal_input, terminal_output,
                                           sizeof(terminal_output))) {
        const char *s="unknown command (type help)";
        size_t n=0; while(s[n]!='\0' && n<sizeof(terminal_output)-1U){terminal_output[n]=s[n];++n;}
        terminal_output[n]='\0';
    }
    if (files_scanned) refresh_files_listing();
    terminal_input_length=0;
    terminal_input[0]='\0';
}

static bool installer_text_equal_ci(const char *a, const char *b) {
    if (a == NULL || b == NULL) return false;
    size_t i = 0U;
    while (a[i] != '\0' && b[i] != '\0') {
        char x = a[i], y = b[i];
        if (x >= 'a' && x <= 'z') x = (char)(x - 'a' + 'A');
        if (y >= 'a' && y <= 'z') y = (char)(y - 'a' + 'A');
        if (x != y) return false;
        ++i;
    }
    return a[i] == '\0' && b[i] == '\0';
}

static void installer_set_status(const char *message) {
    size_t i = 0U;
    if (message == NULL) message = "";
    while (message[i] != '\0' && i < sizeof(installer_status_text) - 1U) {
        installer_status_text[i] = message[i];
        ++i;
    }
    installer_status_text[i] = '\0';
}

static const char *installer_transport_label(
    const struct nexus_block_device *device) {
    if (device == NULL) return "UNKNOWN DEVICE";
    switch (device->transport) {
        case NEXUS_BLOCKDEV_TRANSPORT_NVME: return "NVME SOLID STATE DRIVE";
        case NEXUS_BLOCKDEV_TRANSPORT_AHCI: return "SATA / AHCI DRIVE";
        case NEXUS_BLOCKDEV_TRANSPORT_USB: return "USB STORAGE";
        case NEXUS_BLOCKDEV_TRANSPORT_OPTICAL: return "OPTICAL DRIVE";
        case NEXUS_BLOCKDEV_TRANSPORT_NETWORK: return "NETWORK STORAGE";
        default: return "STORAGE DEVICE";
    }
}

static void installer_select_device(size_t index) {
    if (index >= blockdev_count() || index == installer_selected_device)
        return;
    installer_selected_device = index;
    if (index < installer_drive_list_first_index)
        installer_drive_list_first_index = index;
    else if (index >= installer_drive_list_first_index +
                      INSTALLER_DRIVE_LIST_ROWS)
        installer_drive_list_first_index =
            index - INSTALLER_DRIVE_LIST_ROWS + 1U;
    installer_refresh_plan();
    installer_log_selected_target();
}

static void installer_select_delta(bool next) {
    const size_t count = blockdev_count();
    if (count == 0U) return;
    if (next) {
        if (installer_selected_device + 1U < count)
            installer_select_device(installer_selected_device + 1U);
    } else if (installer_selected_device > 0U) {
        installer_select_device(installer_selected_device - 1U);
    }
}

/* Page-sized selection is shared by keyboard navigation and mouse-wheel
 * events, keeping the visible five-drive window aligned with the selection.
 */
static void installer_select_page(bool next) {
    const size_t count = blockdev_count();
    if (count == 0U) return;
    size_t target = installer_selected_device;
    if (next) {
        const size_t last = count - 1U;
        const size_t remaining = last - target;
        target += remaining < INSTALLER_DRIVE_LIST_ROWS
            ? remaining : INSTALLER_DRIVE_LIST_ROWS;
    } else {
        target = target > INSTALLER_DRIVE_LIST_ROWS
            ? target - INSTALLER_DRIVE_LIST_ROWS : 0U;
    }
    installer_select_device(target);
}

static bool installer_begin_confirmation(void) {
    const struct nexus_block_device *device =
        blockdev_at(installer_selected_device);
    installer_drive_dropdown_open = false;
    if (device != NULL && installer_plan_valid &&
        blockdev_boot_media_detection_complete() &&
        !blockdev_is_boot_media(device) &&
        !blockdev_is_mounted(device) &&
        blockdev_identity_is_unique(device) &&
        blockdev_install_write_supported(device)) {
        installer_ui_state = INSTALLER_UI_CONFIRM_ID;
        installer_confirmed_id[0] = '\0';
        installer_input_length = 0U;
        installer_input[0] = '\0';
        installer_set_status("No disk writes have occurred");
        serial_write("NEXUS INSTALLER TARGET ID CONFIRMATION READY\r\n");
        return true;
    }
    installer_set_status("Target is not eligible for installation");
    return false;
}

static void installer_confirm_target_id(void) {
    const struct nexus_block_device *device =
        blockdev_at(installer_selected_device);
    if (device != NULL &&
        installer_text_equal_ci(installer_input, device->stable_id)) {
        size_t n = 0U;
        while (device->stable_id[n] != '\0' &&
               n < sizeof(installer_confirmed_id) - 1U) {
            installer_confirmed_id[n] = device->stable_id[n];
            ++n;
        }
        installer_confirmed_id[n] = '\0';
        installer_ui_state = INSTALLER_UI_CONFIRM_ERASE;
        installer_input_length = 0U;
        installer_input[0] = '\0';
        installer_set_status("Target identity verified; final erase phrase required");
        serial_write("NEXUS INSTALLER TARGET ID VERIFIED\r\n");
    } else {
        installer_set_status("Target ID did not match");
        serial_write("NEXUS INSTALLER TARGET ID MISMATCH length=");
        serial_write_hex((uint64_t)installer_input_length);
        serial_write(" entered=");
        serial_write(installer_input);
        serial_write(" expected=");
        if (device != NULL) serial_write(device->stable_id);
        else serial_write("(missing)");
        serial_write("\r\n");
    }
}

static void installer_draw_button(uint64_t x, uint64_t y,
                                  uint64_t width, uint64_t height,
                                  const char *label, bool selected,
                                  bool warning) {
    const bool emphasized = selected ||
        desktop_pointer_inside(x, y, width, height);
    const uint8_t red = warning ? 122U : (emphasized ? 29U : 25U);
    const uint8_t green = warning ? 43U : (emphasized ? 105U : 48U);
    const uint8_t blue = warning ? 52U : (emphasized ? 135U : 70U);
    const uint8_t edge_red = warning ? 220U : (emphasized ? 91U : 69U);
    const uint8_t edge_green = warning ? 111U : (emphasized ? 190U : 102U);
    const uint8_t edge_blue = warning ? 116U : (emphasized ? 216U : 131U);
    graphics_blend_round_rect(x + 1U, y + 2U, width, height,
        6U, 2U, 7U, 17U, 120U);
    graphics_blend_round_rect(x, y, width, height,
        6U, red, green, blue, 246U);
    graphics_round_rect(x, y, width, height, 6U,
        edge_red, edge_green, edge_blue);
    graphics_fill_rect(x + 1U, y + 5U, 2U,
        height > 10U ? height - 10U : 1U,
        warning ? 239U : (selected ? 79U : 55U),
        warning ? 149U : (selected ? 207U : 137U),
        warning ? 145U : (selected ? 230U : 165U));
    size_t label_length = 0U;
    while (label[label_length] != '\0' && label_length < 48U)
        ++label_length;
    const uint64_t text_width = (uint64_t)label_length * 6U;
    const uint64_t text_x = width > text_width
        ? x + (width - text_width) / 2U : x + 4U;
    const uint64_t text_y = y + (height > 7U ? (height - 7U) / 2U : 0U);
    graphics_draw_text_aa(text_x, text_y, label, 65536U,
                          245U, 250U, 255U);
}

#ifdef NEXUS_INSTALLER_ENABLE_DESTRUCTIVE_WRITES
static void installer_progress_update(
    void *context, enum nexus_installer_runtime_phase phase,
    const char *message) {
    (void)context;
    installer_set_status(message);
    serial_write("NEXUS INSTALLER PHASE: ");
    serial_write(message != NULL ? message : "");
    serial_write("\r\n");
    installer_ui_state = phase == NEXUS_INSTALL_PHASE_COMPLETE
        ? INSTALLER_UI_COMPLETE : INSTALLER_UI_RUNNING;
    draw_shell();
    draw_pointer();
    /* The install transaction can run synchronously for longer than one
     * frame. Give progress checkpoints a chance to present while it runs.
     */
    (void)desktop_present_pending();
}

static const char *installer_result_message(
    enum nexus_installer_runtime_result result) {
    switch (result) {
        case NEXUS_INSTALL_RESULT_OK: return "Installation completed";
        case NEXUS_INSTALL_RESULT_EXISTING_RECOVERY:
            return "Existing interrupted install or corrupt journal; recovery required";
        case NEXUS_INSTALL_RESULT_PARTITION_WRITE:
            return "GPT write failed; inspect disk before retrying";
        case NEXUS_INSTALL_RESULT_PARTITION_VERIFY:
            return "GPT read-back verification failed";
        case NEXUS_INSTALL_RESULT_JOURNAL:
            return "Recovery journal update failed";
        case NEXUS_INSTALL_RESULT_ESP_FORMAT:
            return "EFI partition formatting failed";
        case NEXUS_INSTALL_RESULT_SYSTEM_FORMAT:
            return "Nexus system filesystem formatting failed";
        case NEXUS_INSTALL_RESULT_SYSTEM_PAYLOAD:
            return "Nexus system payload deployment failed";
        case NEXUS_INSTALL_RESULT_BOOT_PAYLOAD:
            return "UEFI/BIOS boot files deployment failed";
        case NEXUS_INSTALL_RESULT_BIOS_BOOTLOADER:
            return "Legacy BIOS bootloader installation failed";
        case NEXUS_INSTALL_RESULT_UNSUPPORTED_LAYOUT:
            return "Selected disk does not support this firmware layout";
        case NEXUS_INSTALL_RESULT_UNSAFE_TARGET:
            return "Target identity or boot-media safety check failed";
        default: return "Installer rejected the selected target or input";
    }
}
#endif

#ifdef NEXUS_INSTALLER_ENABLE_DESTRUCTIVE_WRITES
static void installer_apply_typed_erase(void) {
    if (!installer_text_equal_ci(installer_input, "ERASE")) {
        installer_set_status("Type ERASE exactly to continue");
        return;
    }
    serial_write("NEXUS INSTALLER ERASE PHRASE ACCEPTED\r\n");
    const struct nexus_block_device *device =
        blockdev_at(installer_selected_device);
    installer_ui_state = INSTALLER_UI_RUNNING;
    installer_set_status("Starting guarded installation");
    draw_shell();
    draw_pointer();
    const enum nexus_installer_runtime_result result =
        nexus_installer_runtime_apply(
            device, installer_firmware, installer_confirmed_id,
            "ERASE", installer_progress_update, NULL);
    if (result == NEXUS_INSTALL_RESULT_OK) {
        installer_ui_state = INSTALLER_UI_COMPLETE;
        serial_write("NEXUS INSTALLER RESULT: SUCCESS\r\n");
    } else {
        installer_ui_state = INSTALLER_UI_FAILED;
        installer_set_status(installer_result_message(result));
        serial_write("NEXUS INSTALLER RESULT: FAILURE: ");
        serial_write(installer_result_message(result));
        serial_write("\r\n");
    }
}
#else
static void installer_apply_typed_erase(void) {
    if (!installer_text_equal_ci(installer_input, "ERASE")) {
        installer_set_status("Type ERASE exactly to continue");
        return;
    }
    installer_ui_state = INSTALLER_UI_FAILED;
    installer_set_status(
        "DISK WRITES LOCKED: END-TO-END VALIDATION NOT PASSED");
    serial_write("NEXUS INSTALLER RESULT: LOCKED\r\n");
}
#endif


static void desktop_store_refresh(void) {
    for (size_t i = 0U; i < NEXUS_STORE_MAX_APPS; ++i)
        store_installed[i] = nexus_store_is_installed(i);
}

static void desktop_store_install_selected(void) {
    if (store_selected_index >= nexus_store_count()) return;
    const struct nexus_store_application *app =
        nexus_store_application_at(store_selected_index);
    if (app != NULL &&
        app->delivery == NEXUS_STORE_DELIVERY_NATIVE_CLIENT) {
        uint64_t exit_status = UINT64_MAX;
        if (nexus_store_launch_native(store_selected_index, &exit_status)) {
            store_status = exit_status == 0U
                ? "Nexus native application finished successfully."
                : "Nexus native application exited with a nonzero status.";
        } else {
            store_status =
                "Native app launch failed: check the system pack and runtime limits.";
        }
        return;
    }
    if (nexus_store_install_shortcut(store_selected_index)) {
        store_installed[store_selected_index] = true;
        store_status = vfs_nxfs_writable()
            ? "Website shortcut saved to the persistent Nexus Data volume."
            : "Website shortcut saved to temporary RAM storage.";
    } else {
        store_status =
            "Install blocked: a reserved shortcut name is occupied or storage is unavailable.";
    }
}

static void desktop_store_remove_selected(void) {
    if (store_selected_index >= nexus_store_count()) return;
    const struct nexus_store_application *app =
        nexus_store_application_at(store_selected_index);
    if (app != NULL &&
        app->delivery == NEXUS_STORE_DELIVERY_NATIVE_CLIENT) {
        store_status = "Bundled system applications are read-only.";
        return;
    }
    if (nexus_store_uninstall_shortcut(store_selected_index)) {
        store_installed[store_selected_index] = false;
        store_status = "Nexus website shortcut removed.";
    } else {
        store_status = "No removable Nexus shortcut was found.";
    }
}

static void desktop_store_open_selected(void) {
    const struct nexus_store_application *app =
        nexus_store_application_at(store_selected_index);
    if (app != NULL &&
        app->delivery == NEXUS_STORE_DELIVERY_NATIVE_CLIENT) {
        desktop_open_view(DESKTOP_FILES);
        store_status = "Bundled applications are also available in the Files view.";
        return;
    }
    char target[NEXUS_STORE_URL_MAX];
    if (!nexus_store_copy_url(store_selected_index,
                              target, sizeof(target))) {
        store_status = "This Store entry has no valid HTTPS destination.";
        return;
    }
    size_t length = 0U;
    while (target[length] != '\0' &&
           length < sizeof(browser_address) - 1U) {
        browser_address[length] = target[length];
        ++length;
    }
    if (target[length] != '\0') {
        store_status = "Website address exceeds the browser URL limit.";
        return;
    }
    browser_address[length] = '\0';
    browser_address_length = length;
    browser_address_edited = false;
    desktop_open_view(DESKTOP_BROWSER);
    browser_navigate(true);
}

static bool desktop_files_row_at_pointer(size_t *index) {
    if (active_view != DESKTOP_FILES || !files_vfs_ready ||
        pointer_x < 0 || pointer_y < 0) return false;
    const struct desktop_window_rect bounds = desktop_window_bounds();
    const uint64_t tx = bounds.x + 32U;
    const uint64_t ty = bounds.y + 82U;
    const int64_t relative_x = pointer_x - (int64_t)tx;
    const int64_t relative_y = pointer_y - (int64_t)(ty + 321U);
    if (relative_x < 0 || relative_x >= 500 ||
        relative_y < 0 || relative_y >= 60) return false;
    const size_t row = (size_t)relative_y / 24U;
    const size_t column = (size_t)relative_x / 260U;
    if (column >= 2U) return false;
    const size_t slot = row * 2U + column;
    const size_t selected = files_listing_first_index + slot;
    if (slot >= FILES_LISTING_VISIBLE ||
        selected >= files_filtered_count) return false;
    if (index != NULL) *index = selected;
    return true;
}

static size_t desktop_context_menu_row_count(void) {
    if (desktop_context_menu_kind == DESKTOP_CONTEXT_FILES) return 6U;
    if (desktop_context_menu_kind == DESKTOP_CONTEXT_INSTALLER) return 3U;
    return desktop_context_menu_kind == DESKTOP_CONTEXT_DESKTOP ? 4U : 0U;
}

static void desktop_context_menu_bounds(
    uint64_t *x, uint64_t *y, uint64_t *width, uint64_t *height) {
    const uint64_t menu_width = 212U;
    const uint64_t menu_height =
        34U + (uint64_t)desktop_context_menu_row_count() * 28U + 8U;
    uint64_t left = desktop_context_menu_x < 0
        ? 0U : (uint64_t)desktop_context_menu_x;
    uint64_t top = desktop_context_menu_y < 0
        ? 0U : (uint64_t)desktop_context_menu_y;
    if (left + menu_width > screen_width)
        left = screen_width > menu_width ? screen_width - menu_width : 0U;
    const uint64_t bottom_limit = desktop_context_menu_kind ==
        DESKTOP_CONTEXT_INSTALLER ? screen_height :
        (screen_height > clamp_min(screen_height / 11U, 48U)
            ? screen_height - clamp_min(screen_height / 11U, 48U)
            : screen_height);
    if (top + menu_height > bottom_limit)
        top = bottom_limit > menu_height ? bottom_limit - menu_height : 0U;
    if (x != NULL) *x = left;
    if (y != NULL) *y = top;
    if (width != NULL) *width = menu_width;
    if (height != NULL) *height = menu_height;
}

static bool desktop_context_menu_hit(size_t *row) {
    if (desktop_context_menu_kind == DESKTOP_CONTEXT_NONE ||
        pointer_x < 0 || pointer_y < 0) return false;
    uint64_t x, y, width, height;
    desktop_context_menu_bounds(&x, &y, &width, &height);
    if (!desktop_pointer_inside(x, y, width, height)) return false;
    if ((uint64_t)pointer_y < y + 30U) return false;
    const uint64_t relative_y = (uint64_t)pointer_y - (y + 30U);
    const size_t selected = (size_t)(relative_y / 28U);
    if (selected >= desktop_context_menu_row_count() ||
        (uint64_t)pointer_x < x + 6U ||
        (uint64_t)pointer_x >= x + width - 6U ||
        relative_y % 28U >= 26U) return false;
    if (row != NULL) *row = selected;
    return true;
}

static void desktop_context_menu_close(void) {
    desktop_context_menu_kind = DESKTOP_CONTEXT_NONE;
    desktop_context_menu_selected = 0U;
    serial_write("NEXUS CONTEXT MENU CLOSED\r\n");
}

static void desktop_context_menu_open(
    enum desktop_context_menu_kind kind) {
    if (kind == DESKTOP_CONTEXT_NONE ||
        (kind == DESKTOP_CONTEXT_INSTALLER &&
         installer_ui_state == INSTALLER_UI_RUNNING)) return;
    desktop_context_menu_kind = kind;
    desktop_context_menu_x = pointer_x;
    desktop_context_menu_y = pointer_y;
    desktop_context_menu_selected = 0U;
    uint64_t x, y, width, height;
    desktop_context_menu_bounds(&x, &y, &width, &height);
    desktop_context_menu_x = (int64_t)x;
    desktop_context_menu_y = (int64_t)y;
    (void)width;
    (void)height;
    serial_write("NEXUS CONTEXT MENU OPEN kind=");
    serial_write(kind == DESKTOP_CONTEXT_FILES ? "FILES" :
        (kind == DESKTOP_CONTEXT_INSTALLER ? "INSTALLER" : "DESKTOP"));
    serial_write("\r\n");
}

static void desktop_context_menu_activate(size_t row) {
    const enum desktop_context_menu_kind kind = desktop_context_menu_kind;
    if (row >= desktop_context_menu_row_count()) {
        desktop_context_menu_close();
        return;
    }
    desktop_context_menu_close();
    if (kind == DESKTOP_CONTEXT_DESKTOP) {
        if (row == 0U) {
            /* A full shell redraw refreshes the desktop surface. */
        } else if (row == 1U) {
            desktop_open_app(2U);
            desktop_settings_select_page(SETTINGS_PERSONAL);
        } else if (row == 2U) {
            desktop_open_app(2U);
            desktop_settings_select_page(SETTINGS_DISPLAY);
        } else if (row == 3U) {
            desktop_open_app(2U);
            desktop_settings_select_page(SETTINGS_SYSTEM);
        }
    } else if (kind == DESKTOP_CONTEXT_FILES) {
        files_selected_index = desktop_context_menu_file_index;
        files_listing_ensure_selection_visible();
        if (row == 0U) {
            files_open_selected();
        } else if (row == 1U) {
            files_run_selected();
        } else if (row == 2U) {
            files_editor_begin_operation(FILES_EDITOR_RENAME);
        } else if (row == 3U) {
            files_editor_begin_operation(FILES_EDITOR_COPY);
        } else if (row == 4U) {
            struct nexus_vfs_dirent selected;
            if (files_selected_index < files_filtered_count &&
                files_listing_get_entry(files_selected_index, &selected)) {
                const bool removed = selected.type == NEXUS_VFS_DIRECTORY
                    ? vfs_remove_directory(selected.name)
                    : vfs_remove_file(selected.name);
                files_set_app_status(removed
                    ? "ITEM DELETED" : "DELETE REFUSED - ITEM MAY BE READ ONLY");
                refresh_files_listing();
            }
        } else if (row == 5U) {
            refresh_files_listing();
        }
    } else if (kind == DESKTOP_CONTEXT_INSTALLER) {
        if (row == 0U) {
            installer_refresh_plan();
            installer_set_status("Drive information refreshed");
        } else if (row == 1U) {
            installer_ui_state = INSTALLER_UI_SELECT;
            installer_input_length = 0U;
            installer_input[0] = '\0';
            installer_confirmed_id[0] = '\0';
            installer_set_status("Select a supported target disk");
            installer_refresh_plan();
        }
    }
    draw_shell();
    draw_pointer();
}

void desktop_handle_input(const struct nexus_input_event *event) {
    if (!desktop_ready || event == NULL) return;
    struct nexus_input_event normalized_event;
    bool extended_key = false;
    if (event->type == NEXUS_INPUT_KEYBOARD) {
        extended_key = (event->scancode & 0x0100U) != 0U;
        if (extended_key) {
            normalized_event = *event;
            normalized_event.scancode &= 0x00FFU;
            event = &normalized_event;
        }
    }
    if (event->type == NEXUS_INPUT_KEYBOARD &&
        desktop_context_menu_kind != DESKTOP_CONTEXT_NONE) {
        if ((event->scancode & 0x80U) != 0U) return;
        const size_t count = desktop_context_menu_row_count();
        if (event->scancode == 0x01U) {
            desktop_context_menu_close();
        } else if (event->scancode == 0x48U) {
            if (desktop_context_menu_selected > 0U)
                --desktop_context_menu_selected;
            serial_write("NEXUS CONTEXT MENU KEYNAV index=");
            serial_write_hex(desktop_context_menu_selected);
            serial_write("\r\n");
        } else if (event->scancode == 0x50U) {
            if (desktop_context_menu_selected + 1U < count)
                ++desktop_context_menu_selected;
            serial_write("NEXUS CONTEXT MENU KEYNAV index=");
            serial_write_hex(desktop_context_menu_selected);
            serial_write("\r\n");
        } else if (event->scancode == 0x1CU) {
            desktop_context_menu_activate(desktop_context_menu_selected);
            return;
        } else {
            return;
        }
        draw_shell();
        draw_pointer();
        return;
    }
    if (event->type == NEXUS_INPUT_MOUSE) {
        const int64_t sensitivity =
            desktop_settings.mouse_sensitivity_percent;
        const int64_t scaled_dx =
            (int64_t)event->mouse_dx * sensitivity + pointer_remainder_x;
        const int64_t scaled_dy =
            (int64_t)event->mouse_dy * sensitivity + pointer_remainder_y;
        const int64_t move_x = scaled_dx / 100;
        const int64_t move_y = scaled_dy / 100;
        pointer_remainder_x = scaled_dx % 100;
        pointer_remainder_y = scaled_dy % 100;

        const int64_t next_x = pointer_x + move_x;
        const int64_t next_y = pointer_y + move_y;
        if (next_x < 0) {
            pointer_x = 0;
            pointer_remainder_x = 0;
        } else if (screen_width == 0U ||
                   (uint64_t)next_x >= screen_width) {
            pointer_x = screen_width == 0U ? 0 : (int64_t)(screen_width - 1U);
            pointer_remainder_x = 0;
        } else {
            pointer_x = next_x;
        }
        if (next_y < 0) {
            pointer_y = 0;
            pointer_remainder_y = 0;
        } else if (screen_height == 0U ||
                   (uint64_t)next_y >= screen_height) {
            pointer_y = screen_height == 0U ? 0 : (int64_t)(screen_height - 1U);
            pointer_remainder_y = 0;
        } else {
            pointer_y = next_y;
        }
        const uint8_t primary_button =
            desktop_settings.left_handed_mouse ? 2U : 1U;
        const uint8_t secondary_button =
            desktop_settings.left_handed_mouse ? 1U : 2U;
        const bool left_down =
            (event->mouse_buttons & primary_button) != 0U;
        const bool clicked = left_down && !mouse_left_was_down;
        const bool right_down =
            (event->mouse_buttons & secondary_button) != 0U;
        const bool right_clicked = right_down && !mouse_right_was_down;
        const bool middle_down = (event->mouse_buttons & 4U) != 0U;
        const bool middle_clicked = middle_down && !mouse_middle_was_down;
        /* HID button usages 4 and 5 are the common Back/Forward side buttons. */
        const bool back_down = (event->mouse_buttons & 8U) != 0U;
        const bool back_clicked = back_down && !mouse_back_was_down;
        const bool forward_down = (event->mouse_buttons & 16U) != 0U;
        const bool forward_clicked =
            forward_down && !mouse_forward_was_down;
        mouse_left_was_down = left_down;
        mouse_right_was_down = right_down;
        mouse_middle_was_down = middle_down;
        mouse_back_was_down = back_down;
        mouse_forward_was_down = forward_down;

#ifdef NEXUS_POINTER_TRACE
        if (clicked && active_view == DESKTOP_INSTALLER) {
            const struct desktop_window_rect trace_bounds =
                desktop_window_bounds();
            serial_write("NEXUS INSTALLER CLICK x=");
            serial_write_hex((uint64_t)pointer_x);
            serial_write(" y=");
            serial_write_hex((uint64_t)pointer_y);
            serial_write(" rel-x=");
            serial_write_hex((uint64_t)(pointer_x -
                (int64_t)(trace_bounds.x + 32U)));
            serial_write(" rel-y=");
            serial_write_hex((uint64_t)(pointer_y -
                (int64_t)(trace_bounds.y + 48U)));
            serial_write(" ui-state=");
            serial_write_hex((uint64_t)installer_ui_state);
            serial_write(" dropdown=");
            serial_write_hex(installer_drive_dropdown_open ? 1U : 0U);
            serial_write(" context-menu=");
            serial_write_hex((uint64_t)desktop_context_menu_kind);
            serial_write("\\r\\n");
        }
#endif

        /* Match common Windows mouse side-button behavior in the browser. */
        if (!installer_session_mode && active_view == DESKTOP_BROWSER &&
            (back_clicked || forward_clicked)) {
            browser_history_navigate(forward_clicked);
            serial_write(back_clicked
                ? "NEXUS BROWSER BACK BUTTON CLICKED\r\n"
                : "NEXUS BROWSER FORWARD BUTTON CLICKED\r\n");
            draw_shell();
            draw_pointer();
            return;
        }

        if (right_clicked) {
            size_t file_index = 0U;
            if (installer_session_mode) {
                desktop_context_menu_open(DESKTOP_CONTEXT_INSTALLER);
            } else if (desktop_files_row_at_pointer(&file_index)) {
                files_selected_index = file_index;
                files_listing_ensure_selection_visible();
                desktop_context_menu_file_index = file_index;
                desktop_context_menu_open(DESKTOP_CONTEXT_FILES);
            } else {
                desktop_context_menu_open(DESKTOP_CONTEXT_DESKTOP);
            }
            draw_shell();
            draw_pointer();
            return;
        }
        if (desktop_context_menu_kind != DESKTOP_CONTEXT_NONE && clicked) {
            size_t menu_row = 0U;
            if (desktop_context_menu_hit(&menu_row))
                desktop_context_menu_activate(menu_row);
            else
                desktop_context_menu_close();
            draw_shell();
            draw_pointer();
            return;
        }
        if (middle_clicked) {
            size_t file_index = 0U;
            if (desktop_files_row_at_pointer(&file_index)) {
                files_selected_index = file_index;
                files_listing_ensure_selection_visible();
                files_open_selected();
                draw_shell();
                draw_pointer();
                return;
            }
            if (!installer_session_mode &&
                (uint64_t)pointer_y >=
                    screen_height - clamp_min(screen_height / 11U, 48U)) {
                for (size_t app = 0U; app < 7U; ++app) {
                    const uint64_t tab_x = 110U + (uint64_t)app * 86U;
                    if ((uint64_t)pointer_x >= tab_x &&
                        (uint64_t)pointer_x < tab_x + 84U) {
                        desktop_open_app(app);
                        draw_shell();
                        draw_pointer();
                        return;
                    }
                }
            }
        }
        if (clicked && active_view == DESKTOP_FILES)
            files_search_focus = false;

        if (window_resizing) {
            if (left_down && active_view != DESKTOP_HOME &&
                !window_maximized &&
                window_snap_state == DESKTOP_SNAP_NONE) {
                int64_t next_width = (int64_t)resize_width_origin +
                    pointer_x - resize_pointer_origin_x;
                int64_t next_height = (int64_t)resize_height_origin +
                    pointer_y - resize_pointer_origin_y;
                const uint64_t max_width =
                    screen_width > window_position_x + 16U
                        ? screen_width - window_position_x - 16U : 1U;
                const uint64_t bottom = clamp_min(screen_height / 11U, 48U);
                const uint64_t max_height =
                    screen_height > window_position_y + bottom
                        ? screen_height - window_position_y - bottom : 1U;
                const uint64_t min_width = max_width >= 560U
                    ? 560U : max_width;
                const uint64_t min_height = max_height >= 420U
                    ? 420U : max_height;
                if (next_width < (int64_t)min_width)
                    next_width = (int64_t)min_width;
                if (next_width > (int64_t)max_width)
                    next_width = (int64_t)max_width;
                if (next_height < (int64_t)min_height)
                    next_height = (int64_t)min_height;
                if (next_height > (int64_t)max_height)
                    next_height = (int64_t)max_height;
                window_custom_width = (uint64_t)next_width;
                window_custom_height = (uint64_t)next_height;
                window_custom_size = true;
                draw_shell();
                draw_pointer();
                return;
            }
            window_resizing = false;
        }

        if (window_dragging) {
            if (left_down && active_view != DESKTOP_HOME &&
                !window_maximized) {
                const struct desktop_window_rect bounds =
                    desktop_window_bounds();
                const uint64_t top = clamp_min(screen_height / 16U, 34U);
                const uint64_t bottom = clamp_min(screen_height / 11U, 48U);
                int64_t next_x = pointer_x - (int64_t)window_drag_offset_x;
                int64_t next_y = pointer_y - (int64_t)window_drag_offset_y;
                const int64_t max_x = (int64_t)(screen_width - bounds.width);
                const int64_t min_y = (int64_t)top;
                const int64_t max_y =
                    (int64_t)(screen_height - bottom - bounds.height);
                if (next_x < 0) next_x = 0;
                if (next_x > max_x) next_x = max_x;
                if (next_y < min_y) next_y = min_y;
                if (next_y > max_y) next_y = max_y;
                window_position_x = (uint64_t)next_x;
                window_position_y = (uint64_t)next_y;
                window_positioned = true;
                draw_shell();
                draw_pointer();
                return;
            }
            window_dragging = false;
            if (active_view != DESKTOP_HOME && !window_maximized) {
                const uint64_t top = clamp_min(screen_height / 16U, 34U);
                if ((uint64_t)pointer_y <= top + 8U) {
                    window_maximized = true;
                } else if ((uint64_t)pointer_x <= 8U) {
                    window_snap_state = DESKTOP_SNAP_LEFT;
                    window_custom_size = false;
                    window_positioned = false;
                } else if ((uint64_t)pointer_x + 8U >= screen_width) {
                    window_snap_state = DESKTOP_SNAP_RIGHT;
                    window_custom_size = false;
                    window_positioned = false;
                }
            }
        }

        bool shell_click_handled = false;
        if (clicked && !installer_session_mode) {
            const uint64_t taskbar_height = clamp_min(screen_height / 11U, 48U);
            const uint64_t taskbar_top = screen_height - taskbar_height;
            if (start_menu_open) {
                const uint64_t menu_width =
                    screen_width > 340U ? 304U : screen_width - 24U;
                const uint64_t menu_height = 332U;
                const uint64_t top_limit =
                    clamp_min(screen_height / 16U, 34U) + 8U;
                uint64_t menu_y = taskbar_top > menu_height
                    ? taskbar_top - menu_height + 4U : top_limit;
                if (menu_y < top_limit) menu_y = top_limit;
                if ((uint64_t)pointer_y >= taskbar_top &&
                    (uint64_t)pointer_x >= 12U &&
                    (uint64_t)pointer_x < 100U) {
                    desktop_start_menu_toggle();
                    serial_write(start_menu_open
                        ? "NEXUS START MENU OPEN BY MOUSE\r\n"
                        : "NEXUS START MENU CLOSED BY MOUSE\r\n");
                    shell_click_handled = true;
                } else if ((uint64_t)pointer_x >= 12U &&
                    (uint64_t)pointer_x < 12U + menu_width &&
                    (uint64_t)pointer_y >= menu_y &&
                    (uint64_t)pointer_y < menu_y + menu_height) {
                    const uint64_t rows_y = menu_y + 80U;
                    if ((uint64_t)pointer_y >= rows_y &&
                        (uint64_t)pointer_y < rows_y + 7U * 33U) {
                        const size_t row = (size_t)((uint64_t)pointer_y -
                            rows_y) / 33U;
                        const size_t app = desktop_start_menu_visible_app(row);
                        if (app < DESKTOP_APP_COUNT) {
                            desktop_open_app(app);
                            serial_write("NEXUS START MENU APP OPEN BY MOUSE index=");
                            serial_write_hex(app);
                            serial_write("\r\n");
                            shell_click_handled = true;
                        }
                    }
                    if (!shell_click_handled) shell_click_handled = true;
                } else {
                    start_menu_open = false;
                    start_menu_query_length = 0U;
                    start_menu_query[0] = '\0';
                }
            }
            if (!shell_click_handled &&
                (uint64_t)pointer_y >= taskbar_top) {
                if ((uint64_t)pointer_x >= 12U &&
                    (uint64_t)pointer_x < 100U) {
                    desktop_start_menu_toggle();
                    serial_write(start_menu_open
                        ? "NEXUS START MENU OPEN BY MOUSE\r\n"
                        : "NEXUS START MENU CLOSED BY MOUSE\r\n");
                    shell_click_handled = true;
                } else {
                    for (size_t app = 0U; app < DESKTOP_APP_COUNT; ++app) {
                        const uint64_t tab_x = 110U + (uint64_t)app * 86U;
                        if ((uint64_t)pointer_x >= tab_x &&
                            (uint64_t)pointer_x < tab_x + 84U) {
                            desktop_open_app(app);
                            shell_click_handled = true;
                            break;
                        }
                    }
                }
            }
            if (!shell_click_handled && active_view != DESKTOP_HOME) {
                const struct desktop_window_rect bounds =
                    desktop_window_bounds();
                const uint64_t pw = bounds.width;
                const uint64_t ph = bounds.height;
                const uint64_t px = bounds.x;
                const uint64_t py = bounds.y;
                const uint64_t controls_x = px + pw - 66U;
                if ((uint64_t)pointer_y >= py + 8U &&
                    (uint64_t)pointer_y < py + 28U &&
                    (uint64_t)pointer_x >= controls_x &&
                    (uint64_t)pointer_x < controls_x + 58U) {
                    const uint64_t control = (uint64_t)pointer_x - controls_x;
                    if (control < 14U) {
                        desktop_open_view(DESKTOP_HOME); /* Minimize */
                    } else if (control >= 22U && control < 36U) {
                        window_maximized = !window_maximized; /* Maximize / restore */
                        if (!window_maximized)
                            window_positioned = false;
                    } else if (control >= 44U) {
                        desktop_close_view(); /* Close and discard saved placement */
                    }
                    start_menu_open = false;
                    shell_click_handled = true;
                }
                if (!shell_click_handled && !window_maximized &&
                    window_snap_state == DESKTOP_SNAP_NONE &&
                    (uint64_t)pointer_x >= px + pw - 20U &&
                    (uint64_t)pointer_x < px + pw &&
                    (uint64_t)pointer_y >= py + ph - 20U &&
                    (uint64_t)pointer_y < py + ph) {
                    window_position_x = px;
                    window_position_y = py;
                    window_positioned = true;
                    resize_pointer_origin_x = pointer_x;
                    resize_pointer_origin_y = pointer_y;
                    resize_width_origin = pw;
                    resize_height_origin = ph;
                    window_resizing = true;
                    shell_click_handled = true;
                }
                if (!shell_click_handled &&
                    (uint64_t)pointer_x >= px &&
                    (uint64_t)pointer_x < px + pw &&
                    (uint64_t)pointer_y >= py &&
                    (uint64_t)pointer_y < py + 40U) {
                    window_position_x = px;
                    window_position_y = py;
                    window_positioned = true;
                    if (window_snap_state != DESKTOP_SNAP_NONE) {
                        window_custom_width = pw;
                        window_custom_height = ph;
                        window_custom_size = true;
                        window_snap_state = DESKTOP_SNAP_NONE;
                    }
                    window_drag_offset_x = (uint64_t)pointer_x - px;
                    window_drag_offset_y = (uint64_t)pointer_y - py;
                    window_dragging = true;
                    shell_click_handled = true;
                }
            }
        }
        if (shell_click_handled) {
            draw_shell();
            draw_pointer();
            return;
        }
        if (clicked && active_view == DESKTOP_SETTINGS) {
            const struct desktop_window_rect bounds = desktop_window_bounds();
            const uint64_t sx = bounds.x + 32U;
            const uint64_t sy = bounds.y + 60U;
            const uint64_t content_y = sy + 42U;
            const uint64_t px = (uint64_t)pointer_x;
            const uint64_t py = (uint64_t)pointer_y;
            bool changed = false;
            if (py >= sy - 2U && py < sy + 25U && px >= sx) {
                const uint64_t relative_x = px - sx;
                if (relative_x < SETTINGS_VISIBLE_TABS * 80U) {
                    const size_t page = settings_tab_first_page +
                        (size_t)(relative_x / 80U);
                    if (page < SETTINGS_PAGE_COUNT &&
                        relative_x % 80U < 74U)
                        desktop_settings_select_page(
                            (enum desktop_settings_page)page);
                } else if (relative_x >= 408U && relative_x < 448U) {
                    const size_t previous = settings_page == 0U
                        ? SETTINGS_PAGE_COUNT - 1U : (size_t)settings_page - 1U;
                    desktop_settings_select_page(
                        (enum desktop_settings_page)previous);
                } else if (relative_x >= 452U && relative_x < 492U) {
                    desktop_settings_select_page(
                        (enum desktop_settings_page)(
                            ((size_t)settings_page + 1U) % SETTINGS_PAGE_COUNT));
                }
            } else if (settings_page == SETTINGS_PERSONAL) {
                if (py >= content_y + 77U && py < content_y + 107U) {
                    if (px >= sx && px < sx + 112U &&
                        desktop_settings.theme != NEXUS_SETTINGS_THEME_DARK) {
                        desktop_settings.theme = NEXUS_SETTINGS_THEME_DARK;
                        changed = true;
                    } else if (px >= sx + 122U && px < sx + 234U &&
                               desktop_settings.theme != NEXUS_SETTINGS_THEME_LIGHT) {
                        desktop_settings.theme = NEXUS_SETTINGS_THEME_LIGHT;
                        changed = true;
                    }
                } else if (py >= content_y + 140U &&
                           py < content_y + 201U && px >= sx &&
                           px < sx + 328U) {
                    const uint64_t row = py < content_y + 174U ? 0U : 1U;
                    const uint64_t y_start = content_y + 140U + row * 34U;
                    const uint64_t col = (px - sx) / 82U;
                    if (py >= y_start && py < y_start + 27U && col < 4U) {
                        const uint8_t accent = (uint8_t)(row * 4U + col);
                        if (desktop_settings.accent != accent) {
                            desktop_settings.accent = accent;
                            changed = true;
                        }
                    }
                } else if (py >= content_y + 234U &&
                           py < content_y + 263U && px >= sx &&
                           px < sx + 368U) {
                    const uint64_t col = (px - sx) / 92U;
                    if (col < NEXUS_SETTINGS_WALLPAPER_COUNT &&
                        (px - sx) % 92U < 84U &&
                        desktop_settings.wallpaper != col) {
                        desktop_settings.wallpaper = (uint8_t)col;
                        changed = true;
                    }
                }
            } else if (settings_page == SETTINGS_DISPLAY) {
                if (py >= content_y + 96U && py < content_y + 112U &&
                    px >= sx + 300U) {
                    const struct nexus_display_info *display =
                        nexus_display_get_info();
                    if (display != NULL &&
                        desktop_display_monitor_selection <
                            display->monitor_count) {
                        const struct nexus_display_monitor *monitor =
                            &display->monitors[
                                desktop_display_monitor_selection];
                        (void)nexus_display_set_primary_monitor(monitor->id);
                    }
                } else if (py >= content_y + 112U &&
                           py < content_y + 136U && px >= sx + 300U) {
                    const struct nexus_display_info *display =
                        nexus_display_get_info();
                    const uint64_t relative_x = px - (sx + 300U);
                    if (display != NULL && relative_x < 74U) {
                        if (desktop_display_monitor_selection > 0U)
                            --desktop_display_monitor_selection;
                    } else if (display != NULL && relative_x >= 82U &&
                               relative_x < 156U &&
                               desktop_display_monitor_selection + 1U <
                                   display->monitor_count) {
                        ++desktop_display_monitor_selection;
                    }
                } else if (py >= content_y + 96U &&
                           py < content_y + 128U && px >= sx &&
                           px < sx + 300U) {
                    const struct nexus_display_info *display =
                        nexus_display_get_info();
                    const uint64_t row =
                        (py - (content_y + 96U)) / 16U;
                    if (display != NULL && display->mode_set_available &&
                        row < display->timing_count &&
                        display->timings[row].refresh_hz ==
                            display->current_refresh_hz) {
                        const struct nexus_display_timing *timing =
                            &display->timings[row];
                        for (uint32_t i = 0U; i < display->mode_count; ++i) {
                            const struct nexus_display_mode *mode =
                                &display->modes[i];
                            if (!mode->edid_timing ||
                                mode->width != timing->width ||
                                mode->height != timing->height ||
                                mode->refresh_hz != timing->refresh_hz)
                                continue;
                            (void)nexus_display_apply_mode(i);
                            break;
                        }
                    }
                } else if (py >= content_y + 227U && py < content_y + 254U &&
                    px >= sx) {
                    static const uint8_t scales[5] = {
                        80U, 90U, 100U, 110U, 120U
                    };
                    const uint64_t col = (px - sx) / 68U;
                    if (col < 5U && (px - sx) % 68U < 62U &&
                        desktop_settings.ui_scale_percent != scales[col]) {
                        desktop_settings.ui_scale_percent = scales[col];
                        (void)nexus_display_set_scale_percent(scales[col]);
                        screen_width = graphics_width();
                        screen_height = graphics_height();
                        if (screen_width != 0U &&
                            (uint64_t)pointer_x >= screen_width)
                            pointer_x = (int64_t)(screen_width - 1U);
                        if (screen_height != 0U &&
                            (uint64_t)pointer_y >= screen_height)
                            pointer_y = (int64_t)(screen_height - 1U);
                        changed = true;
                    }
                } else if (py >= content_y + 278U &&
                           py < content_y + 305U && px >= sx) {
                    const uint64_t col = (px - sx) / 72U;
                    if (col < 4U && (px - sx) % 72U < 66U &&
                        nexus_display_set_rotation(
                            (enum nexus_display_rotation)col)) {
                        screen_width = graphics_width();
                        screen_height = graphics_height();
                        if (screen_width != 0U &&
                            (uint64_t)pointer_x >= screen_width)
                            pointer_x = (int64_t)(screen_width - 1U);
                        if (screen_height != 0U &&
                            (uint64_t)pointer_y >= screen_height)
                            pointer_y = (int64_t)(screen_height - 1U);
                    }
                } else if (py >= content_y + 329U &&
                           py < content_y + 356U && px >= sx) {
                    const uint64_t relative_x = px - sx;
                    if (relative_x < 3U * 82U) {
                        static const uint8_t brightness_levels[3] = {
                            50U, 75U, 100U
                        };
                        const uint64_t col = relative_x / 82U;
                        if (col < 3U && relative_x % 82U < 76U)
                            (void)nexus_display_set_brightness_percent(
                                brightness_levels[col]);
                    } else if (relative_x >= 330U &&
                               relative_x < 330U + 3U * 82U) {
                        static const uint16_t color_temperatures[3] = {
                            6500U, 4500U, 3000U
                        };
                        const uint64_t col = (relative_x - 330U) / 82U;
                        if (col < 3U &&
                            (relative_x - 330U) % 82U < 76U)
                            (void)nexus_display_set_color_temperature(
                                color_temperatures[col]);
                    }
                } else if (py >= content_y + 402U &&
                           py < content_y + 429U && px >= sx &&
                           nexus_display_topology_available()) {
                    const uint64_t relative_x = px - sx;
                    if (relative_x < 88U)
                        (void)nexus_display_set_topology(
                            NEXUS_DISPLAY_TOPOLOGY_EXTENDED);
                    else if (relative_x >= 96U && relative_x < 184U)
                        (void)nexus_display_set_topology(
                            NEXUS_DISPLAY_TOPOLOGY_MIRRORED);
                }
            } else if (settings_page == SETTINGS_INPUT) {
                if (py >= content_y + 83U && py < content_y + 113U &&
                    px >= sx) {
                    static const uint8_t speeds[7] = {
                        50U, 75U, 100U, 125U, 150U, 175U, 200U
                    };
                    const uint64_t col = (px - sx) / 70U;
                    if (col < 7U && (px - sx) % 70U < 64U &&
                        desktop_settings.mouse_sensitivity_percent != speeds[col]) {
                        desktop_settings.mouse_sensitivity_percent = speeds[col];
                        changed = true;
                    }
                } else if (py >= content_y + 157U &&
                           py < content_y + 187U && px >= sx) {
                    const uint64_t col = (px - sx) / 82U;
                    if (col < 5U && (px - sx) % 82U < 74U) {
                        const uint8_t speed = (uint8_t)(col + 1U);
                        if (desktop_settings.scroll_speed != speed) {
                            desktop_settings.scroll_speed = speed;
                            changed = true;
                        }
                    }
                } else if (py >= content_y + 233U &&
                           py < content_y + 265U &&
                           px >= sx && px < sx + 170U) {
                    desktop_settings.left_handed_mouse =
                        !desktop_settings.left_handed_mouse;
                    changed = true;
                }
            } else if (settings_page == SETTINGS_ACCESSIBILITY) {
                if (py >= content_y + 83U && py < content_y + 115U &&
                    px >= sx && px < sx + 160U) {
                    desktop_settings.high_contrast =
                        !desktop_settings.high_contrast;
                    changed = true;
                } else if (py >= content_y + 160U &&
                           py < content_y + 190U && px >= sx) {
                    static const uint8_t scales[3] = {100U, 110U, 120U};
                    const uint64_t col = (px - sx) / 112U;
                    if (col < 3U && (px - sx) % 112U < 100U &&
                        desktop_settings.ui_scale_percent != scales[col]) {
                        desktop_settings.ui_scale_percent = scales[col];
                        changed = true;
                    }
                } else if (py >= content_y + 237U &&
                           py < content_y + 267U && px >= sx) {
                    const uint64_t col = (px - sx) / 104U;
                    if (col < 3U && (px - sx) % 104U < 96U) {
                        const uint8_t cursor = (uint8_t)(col + 1U);
                        if (desktop_settings.cursor_size != cursor) {
                            desktop_settings.cursor_size = cursor;
                            changed = true;
                        }
                    }
                }
            } else if (settings_page == SETTINGS_SYSTEM) {
                if (py >= content_y + 83U && py < content_y + 113U &&
                    px >= sx) {
                    static const uint8_t volumes[5] = {
                        0U, 25U, 50U, 75U, 100U
                    };
                    const uint64_t col = (px - sx) / 82U;
                    if (col < 5U && (px - sx) % 82U < 74U &&
                        desktop_settings.volume_percent != volumes[col]) {
                        desktop_settings.volume_percent = volumes[col];
                        changed = true;
                    }
                }
            } else if (settings_page == SETTINGS_NETWORK) {
                if (wifi_band_scan_available() &&
                    py >= content_y + 190U && py < content_y + 222U &&
                    px >= sx && px < sx + 136U) {
                    desktop_wifi_network_selected = false;
                    desktop_wifi_clear_passphrase();
                    if (wifi_get_regulatory_domain() ==
                        NEXUS_WIFI_REGDOMAIN_UNKNOWN) {
                        desktop_wifi_status_message =
                            "Choose a regulatory region before scanning 2.4 GHz.";
                    } else {
                        desktop_wifi_status_message =
                            wifi_scan_band(NEXUS_WIFI_BAND_2GHZ)
                                ? "Scanning the permitted 2.4 GHz channels."
                                : "The 2.4 GHz scan could not be started.";
                    }
                } else if (wifi_available() &&
                    py >= content_y + 190U && py < content_y + 222U &&
                    px >= sx + 145U && px < sx + 249U) {
                    desktop_wifi_network_selected = false;
                    desktop_wifi_clear_passphrase();
                    desktop_wifi_status_message = wifi_scan()
                        ? "Scanning available Wi-Fi bands."
                        : "The Wi-Fi scan could not be started.";
                } else if (py >= content_y + 238U &&
                           py < content_y + 262U &&
                           px >= sx && px < sx + 266U) {
                    enum nexus_wifi_regulatory_domain selected_domain =
                        NEXUS_WIFI_REGDOMAIN_UNKNOWN;
                    if (px < sx + 88U)
                        selected_domain = NEXUS_WIFI_REGDOMAIN_FCC;
                    else if (px >= sx + 91U && px < sx + 175U)
                        selected_domain = NEXUS_WIFI_REGDOMAIN_ETSI;
                    else if (px >= sx + 182U && px < sx + 266U)
                        selected_domain = NEXUS_WIFI_REGDOMAIN_JAPAN;
                    if (selected_domain != NEXUS_WIFI_REGDOMAIN_UNKNOWN) {
                        if (wifi_set_regulatory_domain(selected_domain)) {
                            desktop_wifi_network_selected = false;
                            desktop_wifi_clear_passphrase();
                            desktop_wifi_status_message =
                                "Regulatory region set. Run a new scan.";
                        } else {
                            desktop_wifi_status_message =
                                "Disconnect from Wi-Fi before changing its region.";
                        }
                    }
                } else if (py >= content_y + 262U &&
                           py < content_y + 262U +
                               (uint64_t)(wifi_scan_result_count() <
                                   DESKTOP_WIFI_VISIBLE_NETWORKS
                                   ? wifi_scan_result_count()
                                   : DESKTOP_WIFI_VISIBLE_NETWORKS) * 20U &&
                           px >= sx && px < sx + 494U) {
                    desktop_wifi_selected_network =
                        (size_t)((py - (content_y + 262U)) / 20U);
                    desktop_wifi_network_selected =
                        desktop_wifi_selected_network < wifi_scan_result_count();
                    desktop_wifi_clear_passphrase();
                    desktop_wifi_status_message = desktop_wifi_network_selected
                        ? "Network selected. Enter its password when required."
                        : "Select a valid network from the scan results.";
                } else if (desktop_wifi_network_selected &&
                    py >= content_y + 352U && py < content_y + 379U &&
                    px >= sx + 90U && px < sx + 336U) {
                    desktop_wifi_password_focus = true;
                    desktop_wifi_status_message =
                        "Password entry is active; press Enter to connect.";
                } else if (py >= content_y + 352U &&
                    py < content_y + 379U &&
                    px >= sx + 354U && px < sx + 486U &&
                    wifi_get_state() == NEXUS_WIFI_CONNECTED) {
                    wifi_disconnect();
                    desktop_wifi_clear_passphrase();
                    desktop_wifi_status_message = "Wi-Fi disconnected.";
                } else if (desktop_wifi_network_selected &&
                    py >= content_y + 352U && py < content_y + 379U &&
                    px >= sx + 354U && px < sx + 486U) {
                    (void)desktop_wifi_connect_selected();
                } else {
                    desktop_wifi_password_focus = false;
                }
            } else if (settings_page == SETTINGS_BLUETOOTH) {
                struct nexus_bt_pairing_request pairing = {0};
                const uint64_t bluetooth_y = content_y + 70U;
                if (xhci_bluetooth_get_pairing_request(&pairing) &&
                    py >= bluetooth_y + 112U &&
                    py < bluetooth_y + 139U &&
                    px >= sx + 260U && px < sx + 484U) {
                    const uint64_t relative_x = px - (sx + 260U);
                    if (relative_x < 104U) {
                        if (xhci_bluetooth_confirm_pairing(
                                pairing.connection_handle, true))
                            desktop_bt_status_message = pairing.low_energy
                                ? "BLE Numeric Comparison accepted; waiting for encryption."
                                : "Classic Numeric Comparison accepted; waiting for authenticated encryption.";
                        else
                            desktop_bt_status_message =
                                "Pairing request expired or could not be accepted.";
                    } else if (relative_x >= 120U && relative_x < 224U) {
                        if (xhci_bluetooth_confirm_pairing(
                                pairing.connection_handle, false))
                            desktop_bt_status_message = pairing.low_energy
                                ? "BLE pairing rejected; wireless HID input remains disabled."
                                : "Classic pairing rejected; wireless HID input remains disabled.";
                        else
                            desktop_bt_status_message =
                                "Pairing request expired or could not be rejected.";
                    }
                } else if (py >= bluetooth_y - 4U &&
                           py < bluetooth_y + 23U &&
                           px >= sx + 360U && px < sx + 488U) {
                    if (xhci_bluetooth_start_scan())
                        desktop_bt_status_message = "Bluetooth LE scan is active.";
                    else
                        desktop_bt_status_message = "No ready USB Bluetooth HCI adapter.";
                } else if (px >= sx + 360U && px < sx + 488U &&
                    py >= bluetooth_y + 50U &&
                    py < bluetooth_y + 54U +
                        (uint64_t)desktop_bt_device_count * 31U) {
                    const uint64_t row =
                        (py - (bluetooth_y + 50U)) / 31U;
                    if (row < desktop_bt_device_count) {
                        const struct nexus_bt_hci_advertisement *peer =
                            &desktop_bt_devices[row].advertisement;
                        if (xhci_bluetooth_connect_le_advertisement(peer))
                            desktop_bt_status_message =
                                "Connection requested; BLE pairing/encryption is required before HID input.";
                        else
                            desktop_bt_status_message =
                                "Could not start connection; adapter may be busy.";
                    }
                } else {
                    const uint64_t classic_y = bluetooth_y + 132U +
                        (uint64_t)desktop_bt_device_count * 31U;
                    if (px >= sx + 360U && px < sx + 488U &&
                        py >= classic_y - 4U && py < classic_y + 23U) {
                        if (xhci_bluetooth_start_classic_inquiry())
                            desktop_bt_status_message =
                                "Classic BR/EDR inquiry is active.";
                        else
                            desktop_bt_status_message =
                                "Classic inquiry unavailable; adapter may be busy.";
                    } else if (px >= sx + 360U && px < sx + 488U &&
                        py >= classic_y + 47U +
                            (uint64_t)desktop_bt_classic_device_count * 0U &&
                        py < classic_y + 47U +
                            (uint64_t)desktop_bt_classic_device_count * 29U +
                            29U) {
                        const uint64_t row = (py -
                            (classic_y + 47U)) / 29U;
                        if (row < desktop_bt_classic_device_count &&
                            xhci_bluetooth_connect_classic((size_t)row))
                            desktop_bt_status_message =
                                "BR/EDR connection requested; HIDP requires controller-reported encryption.";
                        else
                            desktop_bt_status_message =
                                "Classic connection could not be started.";
                    }
                }
            }
            if (changed) desktop_preferences_save();
            else desktop_settings_apply();
            draw_shell();
            draw_pointer();
            return;
        }
        if (clicked && active_view == DESKTOP_STORE) {
            const struct desktop_window_rect bounds = desktop_window_bounds();
            const int64_t relative_x =
                pointer_x - (int64_t)(bounds.x + 32U);
            const int64_t relative_y =
                pointer_y - (int64_t)(bounds.y + 82U);
            const uint64_t row_top = 56U;
            const uint64_t row_height = 40U;
            const size_t visible_count =
                nexus_store_count() < DESKTOP_STORE_VISIBLE_ROWS
                    ? nexus_store_count() : DESKTOP_STORE_VISIBLE_ROWS;
            if (relative_x >= 0 && relative_x < 310 &&
                relative_y >= (int64_t)row_top &&
                relative_y < (int64_t)(row_top +
                    visible_count * row_height)) {
                const size_t row =
                    (size_t)((uint64_t)relative_y - row_top) /
                    (size_t)row_height;
                if (row < visible_count)
                    store_selected_index = store_first_index + row;
            } else if (relative_x >= 330 && relative_y >= 250 &&
                       relative_y < 278) {
                if (relative_x < 438)
                    desktop_store_install_selected();
                else if (relative_x >= 448 && relative_x < 556)
                    desktop_store_open_selected();
            } else if (relative_x >= 330 && relative_x < 438 &&
                       relative_y >= 284 && relative_y < 306) {
                const struct nexus_store_application *selected =
                    nexus_store_application_at(store_selected_index);
                if (selected != NULL &&
                    selected->delivery == NEXUS_STORE_DELIVERY_NATIVE_CLIENT)
                    store_status = "Bundled system applications are read-only.";
                else
                    desktop_store_remove_selected();
            }
            draw_shell();
            draw_pointer();
            return;
        }
        if (clicked && active_view == DESKTOP_BROWSER &&
            browser_search_page && !browser_address_edited &&
            browser_search_result_count != 0U) {
            const struct desktop_window_rect bounds = desktop_window_bounds();
            const uint64_t text_top = bounds.y + 48U + 108U;
            if ((uint64_t)pointer_y >= text_top &&
                (uint64_t)pointer_y < text_top +
                    NEXUS_BROWSER_VISIBLE_LINES * 24U) {
                const size_t visible_row =
                    (size_t)(((uint64_t)pointer_y - text_top) / 24U);
                const size_t document_line = browser_line_scroll + visible_row;
                const size_t selected =
                    nexus_browser_search_result_for_line(document_line);
                if (selected < browser_search_result_count) {
                    browser_search_selected = selected;
                    const char *target = browser_search_results[selected].url;
                    size_t length = 0U;
                    while (length < sizeof(browser_address) - 1U &&
                           target[length] != '\0') {
                        browser_address[length] = target[length];
                        ++length;
                    }
                    browser_address[length] = '\0';
                    browser_address_length = length;
                    browser_address_edited = true;
                    browser_navigate(true);
                    draw_shell();
                    draw_pointer();
                    return;
                }
            }
        }
        if (clicked && active_view == DESKTOP_INSTALLER) {
            const struct desktop_window_rect bounds = desktop_window_bounds();
            const uint64_t px = bounds.x;
            const uint64_t py = bounds.y;
            const int64_t relative_x = pointer_x - (int64_t)(px + 32U);
            const int64_t relative_y = pointer_y - (int64_t)(py + 48U);
            if (relative_x >= 0 && relative_y >= 0) {
                if (installer_ui_state == INSTALLER_UI_SELECT) {
                    if (installer_drive_dropdown_open) {
                        const size_t count = blockdev_count();
                        const size_t remaining = count >
                            installer_drive_list_first_index
                                ? count - installer_drive_list_first_index : 0U;
                        const size_t visible = remaining <
                            INSTALLER_DRIVE_LIST_ROWS
                                ? remaining : INSTALLER_DRIVE_LIST_ROWS;
                        const uint64_t popup_bottom =
                            82U + (uint64_t)visible * 28U;
                        if (relative_x < 520 && relative_y >= 82 &&
                            (uint64_t)relative_y < popup_bottom) {
                            const size_t selected =
                                installer_drive_list_first_index +
                                (size_t)((uint64_t)relative_y - 82U) / 28U;
                            if (selected < count) {
                                installer_select_device(selected);
                                serial_write("NEXUS INSTALLER DRIVE SELECTED BY MOUSE index=");
                                serial_write_hex(selected);
                                serial_write("\r\n");
                            }
                        }
                        installer_drive_dropdown_open = false;
                        serial_write("NEXUS INSTALLER DROPDOWN CLOSED BY MOUSE\r\n");
                    } else if (relative_y >= 48 && relative_y < 76 &&
                               relative_x < 520) {
                        installer_drive_dropdown_open = true;
                        serial_write("NEXUS INSTALLER DROPDOWN OPEN BY MOUSE\r\n");
                    } else if (relative_y >= 158 && relative_y < 182) {
                        if (relative_x < 104) {
                            installer_firmware = NEXUS_FIRMWARE_UEFI;
                            installer_refresh_plan();
                            serial_write("NEXUS INSTALLER FIRMWARE SELECTED BY MOUSE: UEFI\r\n");
                        } else if (relative_x >= 112 && relative_x < 216) {
                            installer_firmware = NEXUS_FIRMWARE_LEGACY_BIOS;
                            installer_refresh_plan();
                            serial_write("NEXUS INSTALLER FIRMWARE SELECTED BY MOUSE: BIOS\r\n");
                        } else if (relative_x >= 224 && relative_x < 336) {
                            installer_firmware = NEXUS_FIRMWARE_DUAL;
                            installer_refresh_plan();
                            serial_write("NEXUS INSTALLER FIRMWARE SELECTED BY MOUSE: BOTH\r\n");
                        }
                    } else if (relative_y >= 310 && relative_y < 334 &&
                               relative_x >= 228 && relative_x < 448) {
                        (void)installer_begin_confirmation();
                    }
                } else if (installer_ui_state == INSTALLER_UI_CONFIRM_ID ||
                           installer_ui_state == INSTALLER_UI_CONFIRM_ERASE) {
                    if (relative_y >= 264 && relative_y < 290) {
                        if (relative_x < 112) {
                            if (installer_ui_state == INSTALLER_UI_CONFIRM_ID) {
                                installer_ui_state = INSTALLER_UI_SELECT;
                                installer_input_length = 0U;
                                installer_input[0] = '\0';
                                installer_set_status("Select a supported target disk");
                            } else {
                                installer_ui_state = INSTALLER_UI_CONFIRM_ID;
                                installer_input_length = 0U;
                                installer_input[0] = '\0';
                                installer_set_status("Re-enter the complete selected drive ID");
                            }
                        } else if (relative_x >= 128 && relative_x < 300) {
                            if (installer_ui_state == INSTALLER_UI_CONFIRM_ID)
                                installer_confirm_target_id();
                            else
                                installer_apply_typed_erase();
                        }
                    }
                } else if (installer_ui_state == INSTALLER_UI_COMPLETE ||
                           installer_ui_state == INSTALLER_UI_FAILED) {
                    if (relative_y >= 264 && relative_y < 290 &&
                        relative_x < 210) {
                        installer_ui_state = INSTALLER_UI_SELECT;
                        installer_input_length = 0U;
                        installer_input[0] = '\0';
                        installer_confirmed_id[0] = '\0';
                        installer_set_status("Select a supported target disk");
                        installer_refresh_plan();
                    }
                }
            }
            draw_shell();
            draw_pointer();
            return;
        }
        if (clicked && active_view == DESKTOP_FILES && files_vfs_ready) {
            const struct desktop_window_rect bounds = desktop_window_bounds();
            const uint64_t px = bounds.x;
            const uint64_t py = bounds.y;
            const uint64_t tx = px + 32U;
            const uint64_t ty = py + 82U;
            const int64_t relative_x = pointer_x - (int64_t)tx;
            const int64_t relative_search_x = relative_x - 312;
            const int64_t relative_search_y =
                pointer_y - (int64_t)(ty + 297U);
            if (relative_search_x >= 0 && relative_search_x < 196 &&
                relative_search_y >= 0 && relative_search_y < 23) {
                files_search_focus = true;
                draw_shell();
                draw_pointer();
                return;
            }
            files_search_focus = false;
            const int64_t relative_y = pointer_y - (int64_t)(ty + 270U);
            if (relative_y >= 0 && relative_y < 25 &&
                relative_x >= 0 && relative_x < 456) {
                const size_t action = (size_t)relative_x / 76U;
                if (action == 0U) {
                    if (vfs_current_directory_writable())
                        files_editor_begin_new();
                } else if (action == 1U) {
                    files_editor_begin_directory();
                } else if (action == 2U) {
                    files_open_selected();
                } else if (action == 3U) {
                    struct nexus_vfs_dirent selected;
                    if (files_selected_index < files_filtered_count &&
                        files_listing_get_entry(files_selected_index, &selected)) {
                        const bool removed = selected.type == NEXUS_VFS_DIRECTORY
                            ? vfs_remove_directory(selected.name)
                            : vfs_remove_file(selected.name);
                        if (removed) {
                            serial_write(selected.type == NEXUS_VFS_DIRECTORY
                                ? "FILES: removed empty persistent folder "
                                : "FILES: removed writable file ");
                            serial_write(selected.name);
                            serial_write("\r\n");
                        } else {
                            serial_write("FILES: delete refused (read-only or folder not empty)\r\n");
                        }
                    }
                    refresh_files_listing();
                } else if (action == 4U) {
                    files_run_selected();
                } else if (action == 5U) {
                    refresh_files_listing();
                    serial_write("FILES: listing refreshed by mouse\r\n");
                }
                draw_shell();
                draw_pointer();
                return;
            }
            size_t index = 0U;
            if (desktop_files_row_at_pointer(&index)) {
                files_selected_index = index;
                files_listing_ensure_selection_visible();
                const uint64_t now = timer_ticks();
                const int64_t click_dx = pointer_x - files_last_click_x;
                const int64_t click_dy = pointer_y - files_last_click_y;
                const bool close_enough =
                    (click_dx >= -8 && click_dx <= 8) &&
                    (click_dy >= -8 && click_dy <= 8);
                const bool double_click = files_last_click_valid &&
                    files_last_click_index == index &&
                    now >= files_last_click_ticks &&
                    now - files_last_click_ticks <= 45U &&
                    close_enough;
                if (double_click) {
                    files_last_click_valid = false;
                    files_open_selected();
                    serial_write("FILES: mouse double-click opened selection\r\n");
                    draw_shell();
                    draw_pointer();
                    return;
                }
                files_last_click_valid = true;
                files_last_click_index = index;
                files_last_click_x = pointer_x;
                files_last_click_y = pointer_y;
                files_last_click_ticks = now;
            }
        }
        if (clicked && active_view == DESKTOP_BROWSER) {
            const struct desktop_window_rect bounds = desktop_window_bounds();
            const int64_t save_x = (int64_t)(bounds.x + 32U + 420U);
            const int64_t save_y = (int64_t)(bounds.y + 82U + 398U);
            if (pointer_x >= save_x && pointer_x < save_x + 112 &&
                pointer_y >= save_y && pointer_y < save_y + 28) {
                browser_save_current_download();
                draw_shell();
                draw_pointer();
                return;
            }
        }
        if (clicked && active_view == DESKTOP_HOME) {
            const uint64_t top = clamp_min(screen_height / 16U, 34U);
            const uint64_t bottom = clamp_min(screen_height / 11U, 48U);
            uint64_t pw = screen_width * 3U / 4U;
            uint64_t ph = screen_height * 53U / 100U;
            if (pw > 920U) pw = 920U;
            if (ph > 480U) ph = 480U;
            if (pw > screen_width - 16U) pw = screen_width - 16U;
            if (ph > screen_height - top - bottom - 16U)
                ph = screen_height - top - bottom - 16U;
            const uint64_t px = (screen_width - pw) / 2U;
            const uint64_t py = top + (screen_height - top - bottom - ph) / 2U;
            const uint64_t ty = py + 82U + 76U;
            uint64_t tw = (pw - 106U) / 6U;
            if (tw > 190U) tw = 190U;
            if ((uint64_t)pointer_y >= ty && (uint64_t)pointer_y < ty + 74U) {
                for (size_t app = 0U; app < 6U; ++app) {
                    const uint64_t tx = px + 28U + (uint64_t)app * (tw + 10U);
                    if ((uint64_t)pointer_x >= tx &&
                        (uint64_t)pointer_x < tx + tw) {
                        desktop_open_app(app);
                        serial_write("DESKTOP: app tile opened by mouse\r\n");
                        break;
                    }
                }
            }
        }
        if (event->mouse_wheel != 0) {
            uint32_t steps = (uint32_t)(
                event->mouse_wheel > 0 ? event->mouse_wheel
                                       : -(int32_t)event->mouse_wheel);
            steps *= desktop_settings.scroll_speed;
            if (steps > 20U) steps = 20U;
            const struct nexus_input_event wheel_key = {
                .type = NEXUS_INPUT_KEYBOARD,
                .scancode = event->mouse_wheel > 0 ? 0x49U : 0x51U,
                .mouse_buttons = 0U,
                .mouse_dx = 0,
                .mouse_dy = 0,
                .mouse_wheel = 0
            };
            for (uint32_t i = 0U; i < steps; ++i)
                desktop_handle_input(&wheel_key);
        }
        if (event->mouse_horizontal_wheel != 0) {
            uint32_t steps = (uint32_t)(
                event->mouse_horizontal_wheel > 0
                    ? event->mouse_horizontal_wheel
                    : -(int32_t)event->mouse_horizontal_wheel);
            steps *= desktop_settings.scroll_speed;
            if (steps > 20U) steps = 20U;
            const struct nexus_input_event horizontal_wheel_key = {
                .type = NEXUS_INPUT_KEYBOARD,
                .scancode = event->mouse_horizontal_wheel > 0
                    ? 0x4DU : 0x4BU,
                .mouse_buttons = 0U,
                .mouse_dx = 0,
                .mouse_dy = 0,
                .mouse_wheel = 0,
                .mouse_horizontal_wheel = 0
            };
            for (uint32_t i = 0U; i < steps; ++i)
                desktop_handle_input(&horizontal_wheel_key);
            return;
        }
        /* A plain motion report only moves the saved-under cursor. Full
         * desktop composition is reserved for actual UI state changes above.
         */
        if (move_x != 0 || move_y != 0) draw_pointer();
        return;
    }
    if (event->type != NEXUS_INPUT_KEYBOARD) return;
    /*
     * Preserve keyboard modifiers for both PS/2 and USB HID input. USB HID
     * emits the same Set-1 make/break transitions as the PS/2 path.
     */
    const uint8_t key_code = (uint8_t)(event->scancode & 0x7FU);
    const bool key_released = (event->scancode & 0x80U) != 0U;
    if (key_code == 0x2AU) {
        keyboard_left_shift = !key_released;
        return;
    }
    if (key_code == 0x36U) {
        keyboard_right_shift = !key_released;
        return;
    }
    if (key_code == 0x1DU) {
        if (extended_key) keyboard_right_control = !key_released;
        else keyboard_left_control_down = !key_released;
        keyboard_left_control =
            keyboard_left_control_down || keyboard_right_control;
        return;
    }
    if (key_code == 0x38U) {
        if (extended_key) keyboard_right_alt_down = !key_released;
        else keyboard_left_alt_down = !key_released;
        keyboard_alt = keyboard_left_alt_down || keyboard_right_alt_down;
        return;
    }
    if (key_code == 0x5BU || key_code == 0x5CU) {
        if (!key_released) {
            keyboard_windows = true;
            keyboard_windows_used = false;
        } else {
            if (keyboard_windows && !keyboard_windows_used &&
                active_view != DESKTOP_INSTALLER) {
                desktop_start_menu_toggle();
                draw_shell();
                draw_pointer();
            }
            keyboard_windows = false;
            keyboard_windows_used = false;
        }
        return;
    }
    if (key_code == 0x3AU) {
        if (key_released) {
            keyboard_caps_lock_down = false;
        } else if (!keyboard_caps_lock_down) {
            keyboard_caps_lock = !keyboard_caps_lock;
            keyboard_caps_lock_down = true;
        }
        return;
    }
    if (key_released) return;

    if (active_view != DESKTOP_INSTALLER && keyboard_alt &&
        event->scancode == 0x0FU) {
        size_t current_app = 6U;
        bool current_found = false;
        for (size_t app = 0U; app < DESKTOP_APP_COUNT; ++app) {
            if (desktop_view_for_app(app) == active_view) {
                current_app = app;
                current_found = true;
                break;
            }
        }
        size_t next_app;
        if (!current_found) {
            next_app = keyboard_left_shift || keyboard_right_shift ? 6U : 0U;
        } else {
            next_app = keyboard_left_shift || keyboard_right_shift
                ? (current_app + 6U) % 7U : (current_app + 1U) % 7U;
        }
        desktop_open_app(next_app);
        draw_shell();
        draw_pointer();
        return;
    }
    if (!installer_session_mode && keyboard_alt &&
        event->scancode == 0x3EU && active_view != DESKTOP_HOME) {
        desktop_close_view();
        draw_shell();
        draw_pointer();
        return;
    }
    if (keyboard_windows && event->scancode != 0x5BU &&
        event->scancode != 0x5CU &&
        active_view != DESKTOP_INSTALLER) {
        if (event->scancode == 0x4BU || event->scancode == 0x4DU ||
            event->scancode == 0x48U || event->scancode == 0x50U) {
            keyboard_windows_used = true;
            if (active_view != DESKTOP_HOME) {
                if (event->scancode == 0x4BU) {
                    window_maximized = false;
                    window_snap_state = DESKTOP_SNAP_LEFT;
                    window_custom_size = false;
                    window_positioned = false;
                } else if (event->scancode == 0x4DU) {
                    window_maximized = false;
                    window_snap_state = DESKTOP_SNAP_RIGHT;
                    window_custom_size = false;
                    window_positioned = false;
                } else if (event->scancode == 0x48U) {
                    window_maximized = true;
                } else if (window_maximized) {
                    window_maximized = false;
                    window_positioned = false;
                } else if (window_snap_state != DESKTOP_SNAP_NONE) {
                    window_snap_state = DESKTOP_SNAP_NONE;
                    window_custom_size = false;
                    window_positioned = false;
                } else {
                    desktop_open_view(DESKTOP_HOME);
                }
            }
            window_dragging = false;
            window_resizing = false;
            draw_shell();
            draw_pointer();
            return;
        }
        if (event->scancode == 0x12U || event->scancode == 0x17U ||
            event->scancode == 0x20U) {
            keyboard_windows_used = true;
            if (event->scancode == 0x12U) desktop_open_app(0U); /* Win+E */
            else if (event->scancode == 0x17U) desktop_open_app(2U); /* Win+I */
            else desktop_open_view(DESKTOP_HOME); /* Win+D */
            draw_shell();
            draw_pointer();
            return;
        }
    }
    if (active_view != DESKTOP_INSTALLER &&
        keyboard_left_control && event->scancode == 0x01U) {
        desktop_start_menu_toggle();
        draw_shell();
        draw_pointer();
        return;
    }
    if (start_menu_open && active_view != DESKTOP_INSTALLER) {
        bool redraw = false;
        if (event->scancode == 0x01U) {
            start_menu_open = false;
            start_menu_query_length = 0U;
            start_menu_query[0] = '\0';
            redraw = true;
        } else if (event->scancode == 0x1CU) {
            const size_t app =
                desktop_start_menu_visible_app(start_menu_selection);
            if (app < DESKTOP_APP_COUNT) {
                desktop_open_app(app);
                redraw = true;
            }
        } else if (event->scancode == 0x48U) {
            if (start_menu_selection > 0U) --start_menu_selection;
            redraw = true;
        } else if (event->scancode == 0x50U) {
            const size_t count = desktop_start_menu_visible_count();
            if (count != 0U && start_menu_selection + 1U < count)
                ++start_menu_selection;
            redraw = true;
        } else if (event->scancode == 0x0EU) {
            if (start_menu_query_length != 0U)
                start_menu_query[--start_menu_query_length] = '\0';
            start_menu_selection = 0U;
            redraw = true;
        } else {
            char value = terminal_scancode_char(event->scancode);
            if ((value >= 'a' && value <= 'z') ||
                (value >= 'A' && value <= 'Z') ||
                (value >= '0' && value <= '9') || value == ' ') {
                if (start_menu_query_length <
                    sizeof(start_menu_query) - 1U) {
                    start_menu_query[start_menu_query_length++] =
                        desktop_search_upper(value);
                    start_menu_query[start_menu_query_length] = '\0';
                    start_menu_selection = 0U;
                    redraw = true;
                }
            }
        }
        desktop_start_menu_clamp_selection();
        if (redraw) {
            draw_shell();
            draw_pointer();
        }
        return;
    }
    if (active_view == DESKTOP_INSTALLER) {
        if ((event->scancode & 0x80U) != 0U ||
            installer_ui_state == INSTALLER_UI_RUNNING) return;
        if (event->scancode == 0x01U) {
            if (installer_ui_state == INSTALLER_UI_SELECT &&
                installer_drive_dropdown_open) {
                installer_drive_dropdown_open = false;
            } else if (installer_ui_state == INSTALLER_UI_SELECT) {
                if (!installer_session_mode)
                    desktop_open_view(DESKTOP_HOME);
            } else {
                installer_ui_state = INSTALLER_UI_SELECT;
                installer_input_length = 0U;
                installer_input[0] = '\0';
                installer_set_status("Select a supported target disk");
            }
        } else if (installer_ui_state == INSTALLER_UI_SELECT) {
            if (event->scancode == 0x0FU) {
                installer_drive_dropdown_open = !installer_drive_dropdown_open;
                serial_write(installer_drive_dropdown_open
                    ? "NEXUS INSTALLER DROPDOWN OPEN\r\n"
                    : "NEXUS INSTALLER DROPDOWN CLOSED\r\n");
            } else if (event->scancode == 0x3BU) {
                installer_firmware = NEXUS_FIRMWARE_UEFI;
                installer_refresh_plan();
            } else if (event->scancode == 0x3CU) {
                installer_firmware = NEXUS_FIRMWARE_LEGACY_BIOS;
                installer_refresh_plan();
            } else if (event->scancode == 0x3DU) {
                installer_firmware = NEXUS_FIRMWARE_DUAL;
                installer_refresh_plan();
            } else if (event->scancode == 0x48U && blockdev_count() > 0U) {
                installer_select_delta(false);
            } else if (event->scancode == 0x50U && blockdev_count() > 0U) {
                installer_select_delta(true);
            } else if (event->scancode == 0x49U && blockdev_count() > 0U) {
                installer_select_page(false);
            } else if (event->scancode == 0x51U && blockdev_count() > 0U) {
                installer_select_page(true);
            } else if (event->scancode == 0x47U && blockdev_count() > 0U) {
                installer_select_device(0U);
            } else if (event->scancode == 0x4FU && blockdev_count() > 0U) {
                installer_select_device(blockdev_count() - 1U);
            } else if (event->scancode == 0x1CU) {
                if (installer_drive_dropdown_open) {
                    installer_drive_dropdown_open = false;
                    serial_write("NEXUS INSTALLER DROPDOWN CLOSED\r\n");
                } else {
                    (void)installer_begin_confirmation();
                }
            } else {
                return;
            }
        } else if (installer_ui_state == INSTALLER_UI_CONFIRM_ID ||
                   installer_ui_state == INSTALLER_UI_CONFIRM_ERASE) {
            if (event->scancode == 0x0EU) {
                if (installer_input_length > 0U)
                    installer_input[--installer_input_length] = '\0';
            } else if (event->scancode == 0x1CU) {
                if (installer_ui_state == INSTALLER_UI_CONFIRM_ID)
                    installer_confirm_target_id();
                else
                    installer_apply_typed_erase();
            } else {
                const char ch = terminal_scancode_char(event->scancode);
                if (ch >= 0x20 && ch <= 0x7E &&
                    installer_input_length < sizeof(installer_input) - 1U) {
                    installer_input[installer_input_length++] = ch;
                    installer_input[installer_input_length] = '\0';
                }
            }
        } else if (installer_ui_state == INSTALLER_UI_COMPLETE ||
                   installer_ui_state == INSTALLER_UI_FAILED) {
            if (event->scancode == 0x1CU) {
                installer_ui_state = INSTALLER_UI_SELECT;
                installer_input_length = 0U;
                installer_input[0] = '\0';
                installer_set_status("Select a supported target disk");
                installer_refresh_plan();
            } else {
                return;
            }
        }
        draw_shell();
        draw_pointer();
        return;
    }
    if (active_view != DESKTOP_INSTALLER &&
        event->scancode >= 0x3BU && event->scancode <= 0x3FU) {
        desktop_open_app((size_t)(event->scancode - 0x3BU));
        draw_shell();
        draw_pointer();
        return;
    }
    if (active_view != DESKTOP_INSTALLER && event->scancode == 0x41U) {
        desktop_open_app(5U);
        draw_shell();
        draw_pointer();
        return;
    }
    if (active_view == DESKTOP_STORE) {
        if ((event->scancode & 0x80U) != 0U) return;
        if (event->scancode == 0x01U) {
            desktop_open_view(DESKTOP_HOME);
        } else if (event->scancode == 0x48U) {
            if (store_selected_index > 0U) --store_selected_index;
        } else if (event->scancode == 0x50U) {
            if (store_selected_index + 1U < nexus_store_count())
                ++store_selected_index;
        } else if (event->scancode == 0x49U) {
            store_selected_index = store_selected_index > DESKTOP_STORE_VISIBLE_ROWS
                ? store_selected_index - DESKTOP_STORE_VISIBLE_ROWS : 0U;
        } else if (event->scancode == 0x51U) {
            store_selected_index += DESKTOP_STORE_VISIBLE_ROWS;
            if (store_selected_index >= nexus_store_count())
                store_selected_index = nexus_store_count() - 1U;
        } else if (event->scancode == 0x47U) {
            store_selected_index = 0U;
        } else if (event->scancode == 0x4FU) {
            store_selected_index = nexus_store_count() - 1U;
        } else if (event->scancode == 0x17U) {
            desktop_store_install_selected();
        } else if (event->scancode == 0x16U) {
            desktop_store_remove_selected();
        } else if (event->scancode == 0x1CU ||
                   event->scancode == 0x18U) {
            desktop_store_open_selected();
            draw_shell();
            draw_pointer();
            return;
        } else {
            return;
        }
        draw_shell();
        draw_pointer();
        return;
    }
    if (active_view == DESKTOP_SETTINGS) {
        if ((event->scancode & 0x80U) != 0U) return;
        if (settings_page == SETTINGS_NETWORK && desktop_wifi_password_focus) {
            if (event->scancode == 0x01U) {
                desktop_wifi_password_focus = false;
            } else if (event->scancode == 0x0EU) {
                if (desktop_wifi_passphrase_length != 0U)
                    desktop_wifi_passphrase[--desktop_wifi_passphrase_length] = '\0';
            } else if (event->scancode == 0x1CU) {
                (void)desktop_wifi_connect_selected();
            } else {
                const char value = terminal_scancode_char(
                    (uint8_t)(event->scancode & 0x7FU));
                if (value >= 0x20 && value <= 0x7E &&
                    desktop_wifi_passphrase_length <
                        NEXUS_WIFI_PASSPHRASE_MAX) {
                    desktop_wifi_passphrase[desktop_wifi_passphrase_length++] =
                        value;
                    desktop_wifi_passphrase[desktop_wifi_passphrase_length] =
                        '\0';
                }
            }
            draw_shell();
            draw_pointer();
            return;
        }
        if (event->scancode == 0x01U) {
            desktop_open_view(DESKTOP_HOME);
        } else if (event->scancode == 0x4BU) {
            const size_t previous = settings_page == 0U
                ? SETTINGS_PAGE_COUNT - 1U : (size_t)settings_page - 1U;
            desktop_settings_select_page(
                (enum desktop_settings_page)previous);
        } else if (event->scancode == 0x4DU || event->scancode == 0x0FU) {
            desktop_settings_select_page(
                (enum desktop_settings_page)(
                    ((size_t)settings_page + 1U) % SETTINGS_PAGE_COUNT));
        } else if (event->scancode >= 0x02U && event->scancode <= 0x0BU) {
            const size_t page = event->scancode == 0x0BU
                ? 9U : (size_t)event->scancode - 0x02U;
            desktop_settings_select_page(
                (enum desktop_settings_page)page);
        } else if (event->scancode == 0x14U) {
            desktop_toggle_theme();
        } else if (event->scancode == 0x1EU) {
            desktop_cycle_accent();
        } else if (event->scancode == 0x23U) {
            desktop_settings_select_page(SETTINGS_DEVICES);
        } else if (event->scancode == 0x25U) {
            desktop_settings.high_contrast = !desktop_settings.high_contrast;
            desktop_preferences_save();
        } else {
            return;
        }
        desktop_settings_apply();
        draw_shell();
        draw_pointer();
        return;
    }
    if (active_view == DESKTOP_BROWSER) {
        if ((event->scancode & 0x80U) != 0U) return;
        if (event->scancode == 0x40U ||
            (keyboard_left_control && event->scancode == 0x1FU)) {
            browser_save_current_download();
            draw_shell(); draw_pointer(); return;
        }
        if (event->scancode == 0x01U) {
            desktop_open_view(DESKTOP_HOME);
            draw_shell(); draw_pointer(); return;
        }
        if (keyboard_alt && event->scancode == 0x4BU) {
            browser_history_navigate(false);
        } else if (keyboard_alt && event->scancode == 0x4DU) {
            browser_history_navigate(true);
        } else if (event->scancode == 0x1CU) {
            if (browser_search_page && !browser_address_edited &&
                browser_search_result_count != 0U &&
                browser_search_selected < browser_search_result_count) {
                const char *target =
                    browser_search_results[browser_search_selected].url;
                size_t length = 0U;
                while (length < sizeof(browser_address) - 1U &&
                       target[length] != '\0') {
                    browser_address[length] = target[length];
                    ++length;
                }
                browser_address[length] = '\0';
                browser_address_length = length;
                browser_address_edited = true;
            }
            browser_navigate(true);
        } else if (browser_search_page && !browser_address_edited &&
                   event->scancode == 0x48U) {
            if (browser_search_selected > 0U) --browser_search_selected;
            browser_render_search_results();
        } else if (browser_search_page && !browser_address_edited &&
                   event->scancode == 0x50U) {
            if (browser_search_selected + 1U < browser_search_result_count)
                ++browser_search_selected;
            browser_render_search_results();
        } else if (event->scancode == 0x49U) {
            browser_line_scroll = browser_line_scroll > NEXUS_BROWSER_VISIBLE_LINES
                ? browser_line_scroll - NEXUS_BROWSER_VISIBLE_LINES : 0U;
        } else if (event->scancode == 0x51U) {
            const size_t max_scroll = browser_line_count > NEXUS_BROWSER_VISIBLE_LINES
                ? browser_line_count - NEXUS_BROWSER_VISIBLE_LINES : 0U;
            browser_line_scroll += NEXUS_BROWSER_VISIBLE_LINES;
            if (browser_line_scroll > max_scroll) browser_line_scroll = max_scroll;
        } else if (event->scancode == 0x47U) {
            browser_line_scroll = 0U;
        } else if (event->scancode == 0x4FU) {
            browser_line_scroll = browser_line_count > NEXUS_BROWSER_VISIBLE_LINES
                ? browser_line_count - NEXUS_BROWSER_VISIBLE_LINES : 0U;
        } else if (event->scancode == 0x0EU) {
            if (browser_address_length > 0U)
                browser_address[--browser_address_length] = '\0';
            browser_address_edited = true;
        } else {
            const char ch = terminal_scancode_char(event->scancode);
            if (ch != '\0' && browser_address_length < sizeof(browser_address)-1U) {
                browser_address[browser_address_length++] = ch;
                browser_address[browser_address_length] = '\0';
                browser_address_edited = true;
            }
        }
        draw_shell(); draw_pointer(); return;
    }
    if (active_view == DESKTOP_TERMINAL) {
        if ((event->scancode & 0x80U) != 0U) return;
        if (event->scancode == 0x1CU) {
            terminal_execute();
        } else if (event->scancode == 0x0EU) {
            if (terminal_input_length > 0U)
                terminal_input[--terminal_input_length] = '\0';
        } else {
            const char ch = terminal_scancode_char(event->scancode);
            if (ch != '\0' && terminal_input_length < sizeof(terminal_input)-1U) {
                terminal_input[terminal_input_length++] = ch;
                terminal_input[terminal_input_length] = '\0';
            }
        }
        draw_shell(); draw_pointer(); return;
    }
    if (active_view == DESKTOP_FILES && files_editor_state != FILES_EDITOR_CLOSED) {
        files_editor_handle_key(event);
        draw_shell();
        draw_pointer();
        return;
    }
    if (active_view == DESKTOP_FILES && files_vfs_ready) {
        if ((event->scancode & 0x80U) != 0U) return;
        const uint16_t files_key =
            files_normalize_navigation_scancode(event->scancode);
        if (keyboard_left_control && files_key == 0x21U) {
            files_search_focus = true;
            draw_shell(); draw_pointer(); return;
        }
        if (files_search_focus) {
            if (files_key == 0x01U) {
                files_search_reset();
            } else if (files_key == 0x1CU) {
                files_search_focus = false;
            } else if (files_key == 0x0EU) {
                files_search_backspace();
            } else {
                const char ch = terminal_scancode_char(files_key);
                if (ch >= 0x20 && ch <= 0x7E)
                    files_search_append(ch);
                else if (files_key == 0x48U ||
                         files_key == 0x50U)
                    files_search_focus = false;
            }
            draw_shell(); draw_pointer(); return;
        }
        if (keyboard_left_control && files_key == 0x1CU) {
            files_run_selected();
            draw_shell(); draw_pointer(); return;
        }
        if (files_key == 0x31U) {
            if (vfs_current_directory_writable()) files_editor_begin_new();
            draw_shell(); draw_pointer(); return;
        }
        if (files_key == 0x1FU) {
            files_listing_cycle_sort();
            draw_shell(); draw_pointer(); return;
        }
        if (files_key == 0x13U) {
            files_editor_begin_operation(FILES_EDITOR_RENAME);
            draw_shell(); draw_pointer(); return;
        }
        if (files_key == 0x2EU) {
            files_editor_begin_operation(FILES_EDITOR_COPY);
            draw_shell(); draw_pointer(); return;
        }
        if (files_key == 0x32U) {
            files_editor_begin_operation(FILES_EDITOR_MOVE);
            draw_shell(); draw_pointer(); return;
        }
        if (files_key == 0x20U) {
            files_editor_begin_directory();
            draw_shell(); draw_pointer(); return;
        }
        if (files_key == 0x12U) {
            files_open_selected();
            draw_shell(); draw_pointer(); return;
        }
        if (files_key == 0x0EU && vfs_directory_depth() > 0U) {
            files_search_reset();
            if (vfs_parent_directory()) refresh_files_listing();
            draw_shell(); draw_pointer(); return;
        }
        if (files_key == 0x48U && files_filtered_count > 0U) {
            if (files_selected_index > 0U) --files_selected_index;
            files_listing_ensure_selection_visible();
            draw_shell();
            draw_pointer();
            return;
        }
        if (files_key == 0x50U && files_filtered_count > 0U) {
            if (files_selected_index + 1U < files_filtered_count)
                ++files_selected_index;
            files_listing_ensure_selection_visible();
            draw_shell();
            draw_pointer();
            return;
        }
        if (files_key == 0x49U && files_filtered_count > 0U) {
            files_listing_page(-1);
            draw_shell();
            draw_pointer();
            return;
        }
        if (files_key == 0x51U && files_filtered_count > 0U) {
            files_listing_page(1);
            draw_shell();
            draw_pointer();
            return;
        }
        if (files_key == 0x47U && files_filtered_count > 0U) {
            files_selected_index = 0U;
            files_listing_ensure_selection_visible();
            draw_shell();
            draw_pointer();
            return;
        }
        if (files_key == 0x4FU && files_filtered_count > 0U) {
            files_selected_index = files_filtered_count - 1U;
            files_listing_ensure_selection_visible();
            draw_shell();
            draw_pointer();
            return;
        }
        if (files_key == 0x53U &&
            files_selected_index < files_filtered_count) {
            struct nexus_vfs_dirent selected;
            if (files_listing_get_entry(files_selected_index, &selected)) {
                const bool removed = selected.type == NEXUS_VFS_DIRECTORY
                    ? vfs_remove_directory(selected.name)
                    : vfs_remove_file(selected.name);
                if (removed) {
                    serial_write(selected.type == NEXUS_VFS_DIRECTORY
                        ? "FILES: removed empty persistent folder "
                        : "FILES: removed writable file ");
                    serial_write(selected.name);
                    serial_write("\r\n");
                } else {
                    serial_write("FILES: delete refused (read-only or folder not empty)\r\n");
                }
            }
            refresh_files_listing();
            draw_shell();
            draw_pointer();
            return;
        }
        if (files_key == 0x1CU && files_selected_index < files_filtered_count) {
            struct nexus_vfs_dirent selected;
            if (!files_listing_get_entry(files_selected_index, &selected)) {
                draw_shell();
                draw_pointer();
                return;
            }
            if (selected.type == NEXUS_VFS_DIRECTORY) {
                if (vfs_enter_directory(selected.name)) {
                    files_search_reset();
                    refresh_files_listing();
                }
            } else if (selected.type == NEXUS_VFS_FILE) {
                struct nexus_vfs_file file;
                if (vfs_open_readonly(selected.name, &file)) {
                    uint8_t preview_data[sizeof(files_preview) - 1U];
                    size_t bytes_read = 0;
                    if (vfs_read(&file, preview_data, sizeof(preview_data),
                                 &bytes_read)) {
                        for (size_t n = 0; n < bytes_read; ++n) {
                            const uint8_t ch = preview_data[n];
                            files_preview[n] =
                                (ch >= 0x20U && ch <= 0x7EU) ? (char)ch : ' ';
                        }
                        files_preview[bytes_read] = '\0';
                        size_t name_length = 0;
                        while (name_length < sizeof(files_first_name) - 1U &&
                               selected.name[name_length] != '\0') {
                            files_first_name[name_length] = selected.name[name_length];
                            ++name_length;
                        }
                        files_first_name[name_length] = '\0';
                    }
                    vfs_close(&file);
                }
            }
            draw_shell();
            draw_pointer();
            return;
        }
    }
    enum desktop_view next_view = active_view;
    switch (event->scancode) {
        case 0x3BU: next_view = DESKTOP_FILES; break;
        case 0x3CU: next_view = DESKTOP_BROWSER; break;
        case 0x3DU: next_view = DESKTOP_SETTINGS; break;
        case 0x3EU: next_view = DESKTOP_TERMINAL; break;
        case 0x3FU: next_view = DESKTOP_INSTALLER; break;
        case 0x40U: next_view = DESKTOP_MONITOR; break;
        case 0x01U: next_view = DESKTOP_HOME; break;
        default: return;
    }
    if (next_view == DESKTOP_FILES) {
        scan_files_once();
        refresh_files_listing();
    }
    if (next_view == DESKTOP_MONITOR)
        desktop_monitor_last_refresh_tick = 0U;
    if (next_view == DESKTOP_INSTALLER) {
        installer_drive_dropdown_open = true;
        installer_refresh_plan();
        const struct nexus_block_device *target =
            blockdev_at(installer_selected_device);
        if (target != NULL) {
            serial_write("NEXUS INSTALLER TARGET: ");
            serial_write(target->stable_id);
            serial_write("\r\n");
            installer_log_selected_target();
        }
    }
    if (next_view == active_view) return;
    desktop_open_view(next_view);
    draw_shell();
    draw_pointer();
    serial_write("DESKTOP: view changed by keyboard shortcut\r\n");
}


static bool desktop_output_contains(const char *output, size_t length,
                                      const char *needle) {
    if (output == NULL || needle == NULL) return false;
    size_t needle_length = 0U;
    while (needle[needle_length] != '\0') ++needle_length;
    if (needle_length == 0U || needle_length > length) return false;
    for (size_t offset = 0U; offset <= length - needle_length; ++offset) {
        size_t i = 0U;
        while (i < needle_length && output[offset + i] == needle[i]) ++i;
        if (i == needle_length) return true;
    }
    return false;
}

enum nexus_desktop_process_test_result
desktop_run_process_selftest(void) {
    if (!vfs_root_mounted()) scan_files_once();
    if (!vfs_root_mounted()) {
        serial_write("DESKTOP: HELLO.ELF self-test skipped; no mounted volume\r\n");
        return NEXUS_DESKTOP_PROCESS_TEST_SKIPPED;
    }

    struct nexus_process_result result;
    enum nexus_process_error error = NEXUS_PROCESS_ERROR_NONE;
    if (!process_execute_file("HELLO.ELF", &result, &error)) {
        serial_write("DESKTOP: HELLO.ELF execution failed; error=");
        serial_write_hex((uint64_t)error);
        serial_write("\r\n");
        return NEXUS_DESKTOP_PROCESS_TEST_FAILED;
    }

    static const char expected_output[] =
        "NEXUS FILE EXEC OK; SDK FILE IO/WRITE OK; FORMAT=0023";
    char captured_output[NEXUS_USERMODE_OUTPUT_MAX] = {0};
    bool output_truncated = false;
    const size_t output_length = usermode_console_output_copy(
        captured_output, sizeof(captured_output), &output_truncated);
    /*
     * HELLO.ELF writes its original formatted file-I/O result first, then
     * appends CPU/SIMD/SMP capability lines. Validate the stable prefix while
     * allowing those additional ABI diagnostics to remain in the capture.
     */
    bool output_matches =
        output_length >= sizeof(expected_output) - 1U &&
        !output_truncated;
    for (size_t i = 0U;
         i < sizeof(expected_output) - 1U && output_matches; ++i) {
        if (captured_output[i] != expected_output[i])
            output_matches = false;
    }
    output_matches = output_matches &&
        desktop_output_contains(captured_output, output_length,
                                "NEXUS CPU CAPABILITY QUERY READY") &&
        (desktop_output_contains(captured_output, output_length,
                                 "NEXUS AVX2 USER SIMD READY") ||
         desktop_output_contains(captured_output, output_length,
                                 "NEXUS SCALAR USER SIMD FALLBACK READY")) &&
        (desktop_output_contains(captured_output, output_length,
                                 "NEXUS SMP NATIVE APP CAPABILITY READY") ||
         desktop_output_contains(captured_output, output_length,
                                 "NEXUS SMP SINGLE-CORE MODE"));

    serial_write("DESKTOP: HELLO.ELF exit status=");
    serial_write_hex(result.exit_status);
    serial_write("\r\n");
    if (!output_matches) {
        serial_write("DESKTOP: HELLO.ELF native SDK output mismatch\r\n");
        return NEXUS_DESKTOP_PROCESS_TEST_FAILED;
    }
    serial_write("DESKTOP: HELLO.ELF native SDK file read/write, formatted output and capture passed\r\n");
    return result.exit_status == 7U
        ? NEXUS_DESKTOP_PROCESS_TEST_PASSED
        : NEXUS_DESKTOP_PROCESS_TEST_FAILED;
}
