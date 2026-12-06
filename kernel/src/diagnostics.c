#include "diagnostics.h"

#include "acpi.h"
#include "blockdev.h"
#include "cpu.h"
#include "firmware.h"
#include "driver_manager.h"
#include "memory.h"
#include "netdev.h"
#include "pci.h"
#include "serial.h"
#include "storage.h"
#include "timer.h"
#include "trace.h"
#include "frame_clock.h"
#include "gpu.h"
#include "graphics.h"
#include "input.h"
#include "virtio_gpu.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

static bool text_equal(const char *left, const char *right) {
    if (left == NULL || right == NULL) return false;
    size_t i = 0U;
    while (left[i] != '\0' && right[i] != '\0') {
        if (left[i] != right[i]) return false;
        ++i;
    }
    return left[i] == '\0' && right[i] == '\0';
}

static void append_text(char *output, size_t capacity, size_t *length,
                        const char *text) {
    if (output == NULL || length == NULL || text == NULL || capacity == 0U)
        return;
    while (*text != '\0' && *length + 1U < capacity)
        output[(*length)++] = *text++;
    output[*length] = '\0';
}

static void append_u64(char *output, size_t capacity, size_t *length,
                       uint64_t value) {
    char digits[21];
    size_t count = 0U;
    do {
        digits[count++] = (char)('0' + (value % 10U));
        value /= 10U;
    } while (value != 0U && count < sizeof(digits));

    while (count > 0U && *length + 1U < capacity)
        output[(*length)++] = digits[--count];
    output[*length] = '\0';
}

static void append_hex(char *output, size_t capacity, size_t *length,
                       uint64_t value) {
    static const char digits[] = "0123456789ABCDEF";
    append_text(output, capacity, length, "0x");
    bool started = false;
    for (int shift = 60; shift >= 0; shift -= 4) {
        const uint8_t nibble = (uint8_t)((value >> (unsigned int)shift) & 0x0FU);
        if (nibble != 0U || started || shift == 0) {
            char one[2] = { digits[nibble], '\0' };
            append_text(output, capacity, length, one);
            started = true;
        }
    }
}

static bool command_cpu(char *out, size_t cap, size_t *len) {
    const struct nexus_cpu_info *cpu = nexus_cpu_get_info();
    if (cpu == NULL || !cpu->cpuid_available) {
        append_text(out, cap, len, "CPU inventory unavailable");
        return true;
    }

    append_text(out, cap, len, cpu->vendor);
    append_text(out, cap, len, " F");
    append_u64(out, cap, len, cpu->family);
    append_text(out, cap, len, " M");
    append_u64(out, cap, len, cpu->model);
    append_text(out, cap, len, " S");
    append_u64(out, cap, len, cpu->stepping);
    append_text(out, cap, len, " cores/logical ");
    append_u64(out, cap, len, cpu->physical_cores_per_package);
    append_text(out, cap, len, "/");
    append_u64(out, cap, len, cpu->logical_processors_per_package);
    append_text(out, cap, len, " AVX2-hw ");
    append_text(out, cap, len,
                (cpu->features & NEXUS_CPU_FEATURE_AVX2) != 0U ? "yes" : "no");
    return true;
}

static bool command_pci(char *out, size_t cap, size_t *len) {
    append_text(out, cap, len, "PCI functions ");
    append_u64(out, cap, len, pci_device_count());
    append_text(out, cap, len, " stored ");
    append_u64(out, cap, len, pci_stored_device_count());
    append_text(out, cap, len, "/");
    append_u64(out, cap, len, NEXUS_PCI_MAX_STORED_DEVICES);
    return true;
}

static bool command_drivers(char *out, size_t cap, size_t *len) {
    size_t active = 0U, failed = 0U, unsupported = 0U, discovered = 0U;
    const size_t count = nexus_driver_manager_device_count();
    for (size_t i = 0U; i < count; ++i) {
        struct nexus_pnp_device_info info;
        if (!nexus_driver_manager_device_at(i, &info)) continue;
        switch (info.state) {
            case NEXUS_PNP_DEVICE_ACTIVE: ++active; break;
            case NEXUS_PNP_DEVICE_FAILED: ++failed; break;
            case NEXUS_PNP_DEVICE_UNSUPPORTED: ++unsupported; break;
            case NEXUS_PNP_DEVICE_DISCOVERED: ++discovered; break;
            default: break;
        }
    }

    append_text(out, cap, len, "drivers ");
    append_u64(out, cap, len, nexus_driver_manager_driver_count());
    append_text(out, cap, len, " devices ");
    append_u64(out, cap, len, count);
    append_text(out, cap, len, " active/failed/unsupported ");
    append_u64(out, cap, len, active);
    append_text(out, cap, len, "/");
    append_u64(out, cap, len, failed);
    append_text(out, cap, len, "/");
    append_u64(out, cap, len, unsupported);
    append_text(out, cap, len, " failure records ");
    append_u64(out, cap, len, nexus_driver_manager_failure_count());
    (void)discovered;
    return true;
}

static bool command_driverlist(char *out, size_t cap, size_t *len) {
    const size_t count = nexus_driver_manager_driver_count();
    append_text(out, cap, len, "registered drivers ");
    append_u64(out, cap, len, count);
    for (size_t i = 0U; i < count; ++i) {
        struct nexus_driver_info info;
        if (!nexus_driver_manager_driver_at(i, &info)) continue;
        append_text(out, cap, len, "; ");
        append_text(out, cap, len, info.name);
        append_text(out, cap, len, " v");
        append_u64(out, cap, len, info.version);
        append_text(out, cap, len, info.loaded ? " loaded" : " disabled");
        append_text(out, cap, len, " binds/failures ");
        append_u64(out, cap, len, info.active_bindings);
        append_text(out, cap, len, "/");
        append_u64(out, cap, len, info.failure_count);
    }
    return true;
}

static bool command_drivererrors(char *out, size_t cap, size_t *len) {
    size_t shown = 0U;
    append_text(out, cap, len, "driver failure records ");
    append_u64(out, cap, len, nexus_driver_manager_failure_count());
    for (size_t i = 0U; i < nexus_driver_manager_binding_count(); ++i) {
        struct nexus_driver_binding_info info;
        if (!nexus_driver_manager_binding_at(i, &info) ||
            (info.state != NEXUS_DRIVER_STATE_FAILED &&
             info.state != NEXUS_DRIVER_STATE_BLOCKED)) continue;
        append_text(out, cap, len, "; ");
        append_text(out, cap, len, info.driver_name);
        append_text(out, cap, len, " ");
        append_text(out, cap, len, nexus_driver_error_name(info.error));
        append_text(out, cap, len, " at ");
        append_hex(out, cap, len, info.segment_group);
        append_text(out, cap, len, ":");
        append_hex(out, cap, len, info.bus_number);
        append_text(out, cap, len, ":");
        append_hex(out, cap, len, info.slot);
        append_text(out, cap, len, ".");
        append_hex(out, cap, len, info.function);
        if (++shown >= 4U) break;
    }
    return true;
}

static bool command_net(char *out, size_t cap, size_t *len) {
    const size_t count = netdev_count();
    append_text(out, cap, len, "network interfaces ");
    append_u64(out, cap, len, count);
    if (count == 0U) {
        append_text(out, cap, len, "; no registered adapter");
        return true;
    }

    struct nexus_netdev_info info;
    if (!netdev_get_info_at(0U, &info)) {
        append_text(out, cap, len, "; interface details unavailable");
        return true;
    }
    append_text(out, cap, len, "; ");
    append_text(out, cap, len, info.name);
    append_text(out, cap, len, " ");
    append_text(out, cap, len, info.link_up ? "link-up" : "link-down/unknown");
    append_text(out, cap, len,
        info.medium == NEXUS_NETDEV_MEDIUM_WIFI ? " Wi-Fi" : " Ethernet");
    return true;
}

static bool command_storage(char *out, size_t cap, size_t *len) {
    const size_t devices = blockdev_count();
    append_text(out, cap, len, "storage controllers/devices ");
    append_u64(out, cap, len, storage_controller_count());
    append_text(out, cap, len, "/");
    append_u64(out, cap, len, devices);
    if (devices != 0U) {
        const struct nexus_block_device *device = blockdev_at(0U);
        if (device != NULL) {
            append_text(out, cap, len, "; ");
            append_text(out, cap, len, device->name);
            append_text(out, cap, len,
                (device->flags & NEXUS_BLOCKDEV_READ_ONLY) != 0U
                    ? " read-only" : " writable-capable");
            if (blockdev_is_mounted(device))
                append_text(out, cap, len, " mounted");
        }
    }
    return true;
}

static bool command_firmware(char *out, size_t cap, size_t *len) {
    const struct nexus_firmware_info *firmware = nexus_firmware_get_info();
    const struct nexus_acpi_topology *acpi = acpi_get_topology();

    append_text(out, cap, len, nexus_firmware_type_label());
    append_text(out, cap, len, "; ACPI rev ");
    if (firmware != NULL && firmware->acpi_present) {
        append_u64(out, cap, len, firmware->acpi_revision);
    } else {
        append_text(out, cap, len, "unavailable");
    }

    if (firmware != NULL && firmware->smbios_present) {
        append_text(out, cap, len, "; SMB ");
        append_u64(out, cap, len, firmware->smbios_major);
        append_text(out, cap, len, ".");
        append_u64(out, cap, len, firmware->smbios_minor);
        append_text(out, cap, len,
            firmware->smbios_table_valid ? " valid/" :
            (firmware->smbios_table_present ? " incomplete/" :
                                               " entry-only"));
        append_u64(out, cap, len, firmware->smbios_structure_count);
    }

    if (firmware != NULL && firmware->system_manufacturer[0] != '\0') {
        append_text(out, cap, len, "; SYS ");
        append_text(out, cap, len, firmware->system_manufacturer);
        append_text(out, cap, len, " ");
        append_text(out, cap, len, firmware->system_product_name);
    }
    if (firmware != NULL && firmware->board_manufacturer[0] != '\0') {
        append_text(out, cap, len, "; BRD ");
        append_text(out, cap, len, firmware->board_manufacturer);
        append_text(out, cap, len, " ");
        append_text(out, cap, len, firmware->board_product_name);
    }
    if (firmware != NULL && firmware->bios_vendor[0] != '\0') {
        append_text(out, cap, len, "; BIOS ");
        append_text(out, cap, len, firmware->bios_vendor);
        append_text(out, cap, len, " ");
        append_text(out, cap, len, firmware->bios_version);
        if (firmware->bios_release_date[0] != '\0') {
            append_text(out, cap, len, " ");
            append_text(out, cap, len, firmware->bios_release_date);
        }
    }

    if (acpi != NULL) {
        const struct nexus_acpi_table_inventory *tables = &acpi->tables;
        append_text(out, cap, len, "; ");
        append_text(out, cap, len, tables->xsdt_present ? "XSDT " : "RSDT ");
        append_u64(out, cap, len, tables->validated_root_table_count);
        append_text(out, cap, len, "/");
        append_u64(out, cap, len, tables->root_entry_count);
        append_text(out, cap, len, "; checksum-valid; FADT/DSDT ");
        append_text(out, cap, len,
                    tables->fadt_present ? "yes/" : "no/");
        append_text(out, cap, len,
                    tables->dsdt_present ? "yes" : "no");
        append_text(out, cap, len, "; SSDT ");
        append_u64(out, cap, len, tables->ssdt_count);
        append_text(out, cap, len, "; IOMMU ");
        append_text(out, cap, len,
                    tables->dmar_present ? "Intel " : "");
        append_text(out, cap, len,
                    tables->ivrs_present ? "AMD" : "");
        if (!tables->dmar_present && !tables->ivrs_present)
            append_text(out, cap, len, "not-described");
    } else {
        append_text(out, cap, len, "; ACPI topology unavailable");
    }
    return true;
}

static void append_acpi_flag(char *out, size_t cap, size_t *len,
                               bool present, const char *name) {
    if (!present) return;
    append_text(out, cap, len, " ");
    append_text(out, cap, len, name);
}

static bool command_acpi(char *out, size_t cap, size_t *len) {
    const struct nexus_acpi_topology *acpi = acpi_get_topology();
    if (acpi == NULL) {
        append_text(out, cap, len, "ACPI topology unavailable");
        return true;
    }
    const struct nexus_acpi_table_inventory *tables = &acpi->tables;
    append_text(out, cap, len, tables->xsdt_present ? "XSDT " : "RSDT ");
    append_u64(out, cap, len, tables->validated_root_table_count);
    append_text(out, cap, len, "/");
    append_u64(out, cap, len, tables->root_entry_count);
    append_text(out, cap, len, " checksum-valid");
    append_acpi_flag(out, cap, len, tables->fadt_present, "FADT");
    append_acpi_flag(out, cap, len, tables->dsdt_present, "DSDT");
    append_acpi_flag(out, cap, len, tables->madt_present, "MADT");
    append_acpi_flag(out, cap, len, tables->mcfg_present, "MCFG");
    append_acpi_flag(out, cap, len, acpi->hpet_present,
                     "HPET");
    if (tables->ssdt_count != 0U) {
        append_text(out, cap, len, " SSDT=");
        append_u64(out, cap, len, tables->ssdt_count);
    }
    append_acpi_flag(out, cap, len, tables->srat_present, "SRAT");
    append_acpi_flag(out, cap, len, tables->slit_present, "SLIT");
    append_acpi_flag(out, cap, len, tables->dmar_present, "DMAR");
    append_acpi_flag(out, cap, len, tables->ivrs_present, "IVRS");
    append_acpi_flag(out, cap, len, tables->pptt_present, "PPTT");
    append_acpi_flag(out, cap, len, tables->tpm2_present, "TPM2");
    append_acpi_flag(out, cap, len, tables->bgrt_present, "BGRT");
    append_acpi_flag(out, cap, len, tables->wsmt_present, "WSMT");
    append_acpi_flag(out, cap, len, tables->bert_present, "BERT");
    append_acpi_flag(out, cap, len, tables->hest_present, "HEST");
    append_acpi_flag(out, cap, len, tables->einj_present, "EINJ");
    append_acpi_flag(out, cap, len, tables->erst_present, "ERST");
    append_acpi_flag(out, cap, len, tables->hmat_present, "HMAT");
    append_acpi_flag(out, cap, len, tables->nfit_present, "NFIT");
    append_acpi_flag(out, cap, len, tables->pcct_present, "PCCT");
    append_acpi_flag(out, cap, len, tables->spcr_present, "SPCR");
    append_acpi_flag(out, cap, len, tables->waet_present, "WAET");
    append_acpi_flag(out, cap, len, tables->ecdt_present, "ECDT");
    append_acpi_flag(out, cap, len, tables->wdat_present, "WDAT");
    append_acpi_flag(out, cap, len, tables->lpit_present, "LPIT");
    append_acpi_flag(out, cap, len, tables->msct_present, "MSCT");
    append_acpi_flag(out, cap, len, tables->mpst_present, "MPST");
    append_acpi_flag(out, cap, len, tables->sbst_present, "SBST");
    append_acpi_flag(out, cap, len, tables->dbg2_present, "DBG2");
    append_acpi_flag(out, cap, len, tables->iort_present, "IORT");
    if (tables->unknown_table_count != 0U) {
        append_text(out, cap, len, " unknown=");
        append_u64(out, cap, len, tables->unknown_table_count);
    }
    append_text(out, cap, len, "; discovery only");
    return true;
}

static bool command_sysinfo(char *out, size_t cap, size_t *len) {
    struct memory_allocator_stats stats;
    append_text(out, cap, len, "uptime ");
    append_u64(out, cap, len, timer_ticks() / 100U);
    append_text(out, cap, len, "s; RAM ");
    if (memory_get_allocator_stats(&stats)) {
        append_u64(out, cap, len, stats.free_bytes / (1024U * 1024U));
        append_text(out, cap, len, "/");
        append_u64(out, cap, len, stats.total_bytes / (1024U * 1024U));
        append_text(out, cap, len, " MiB free/total; PCI ");
        append_u64(out, cap, len, pci_device_count());
    } else {
        append_text(out, cap, len, "stats unavailable");
    }
    return true;
}

static bool command_logs(char *out, size_t cap, size_t *len) {
    char recent[112];
    const size_t count = serial_log_read_recent(recent, sizeof(recent));
    if (count == 0U) {
        append_text(out, cap, len, "no captured serial logs");
        return true;
    }

    append_text(out, cap, len, "logs> ");
    for (size_t i = 0U; i < count; ++i) {
        const unsigned char ch = (unsigned char)recent[i];
        char printable[2];
        printable[0] = (ch >= 0x20U && ch <= 0x7EU) ? (char)ch : ' ';
        printable[1] = '\0';
        append_text(out, cap, len, printable);
    }
    if (serial_log_dropped() != 0U) {
        append_text(out, cap, len, " (some log writes dropped)");
    }
    return true;
}

static bool command_trace(char *out, size_t cap, size_t *len) {
    const size_t count = nexus_trace_count();
    append_text(out, cap, len, "trace events ");
    append_u64(out, cap, len, count);
    append_text(out, cap, len, "/");
    append_u64(out, cap, len, NEXUS_TRACE_CAPACITY);

    struct nexus_trace_event event;
    if (nexus_trace_get_recent(0U, &event)) {
        append_text(out, cap, len, "; last type/tick ");
        append_u64(out, cap, len, event.type);
        append_text(out, cap, len, "/");
        append_u64(out, cap, len, event.timestamp_ticks);
        append_text(out, cap, len, " args ");
        append_hex(out, cap, len, event.argument0);
        append_text(out, cap, len, "/");
        append_hex(out, cap, len, event.argument1);
    }
    const uint64_t dropped = nexus_trace_dropped();
    if (dropped != 0U) {
        append_text(out, cap, len, "; dropped ");
        append_u64(out, cap, len, dropped);
    }
    return true;
}

static bool command_gpu(char *out, size_t cap, size_t *len) {
    const uint32_t count = gpu_adapter_count();
    append_text(out, cap, len, "GPU adapters ");
    append_u64(out, cap, len, count);

    bool hardware_2d = false;
    bool hardware_3d = false;
    bool virgl_submit = false;
    bool firmware_scanout = false;
    const uint32_t bounded_count = count < NEXUS_GPU_MAX_ADAPTERS
        ? count : NEXUS_GPU_MAX_ADAPTERS;

    for (uint32_t i = 0U; i < bounded_count; ++i) {
        const struct nexus_gpu_info *info = gpu_adapter_at(i);
        if (info == NULL || !info->present) continue;
        hardware_2d = hardware_2d || info->hardware_2d_acceleration;
        hardware_3d = hardware_3d || info->hardware_3d_acceleration;
        virgl_submit = virgl_submit || info->virgl_command_submission_ready;
        firmware_scanout = firmware_scanout ||
                           info->firmware_framebuffer_active;

        append_text(out, cap, len, "; [");
        append_u64(out, cap, len, i);
        append_text(out, cap, len, "] ");
        append_text(out, cap, len, info->family_name != NULL
            ? info->family_name : "unclassified display adapter");
        append_text(out, cap, len, " PCI ");
        append_hex(out, cap, len, info->vendor_id);
        append_text(out, cap, len, ":");
        append_hex(out, cap, len, info->device_id);
        append_text(out, cap, len, " 2D/");
        append_text(out, cap, len,
                    info->hardware_2d_acceleration ? "yes" : "no");
        append_text(out, cap, len, " 3D/");
        append_text(out, cap, len,
                    info->hardware_3d_acceleration ? "yes" : "no");
        if (info->firmware_framebuffer_active)
            append_text(out, cap, len, " firmware-scanout");
        if (info->virgl_command_submission_ready)
            append_text(out, cap, len, " Virgl-fenced-submit");
    }

    append_text(out, cap, len, "; active hardware 2D/3D ");
    append_text(out, cap, len, hardware_2d ? "yes" : "no");
    append_text(out, cap, len, "/");
    append_text(out, cap, len, hardware_3d ? "yes" : "no");
    append_text(out, cap, len, "; firmware scanout ");
    append_text(out, cap, len, firmware_scanout ? "yes" : "no");
    append_text(out, cap, len, "; Virgl fenced submission ");
    append_text(out, cap, len, virgl_submit ? "yes" : "no");
    struct nexus_virtio_gpu_3d_info virgl_info = {0};
    if (virtio_gpu_3d_get_info(&virgl_info)) {
        append_text(out, cap, len, "; triangle draws/readback ");
        append_u64(out, cap, len, virgl_info.triangle_draws_fenced);
        append_text(out, cap, len, " last target ");
        append_u64(out, cap, len, virgl_info.last_triangle_render_target_id);
    }
    if (count > bounded_count) {
        append_text(out, cap, len, "; additional adapters omitted ");
        append_u64(out, cap, len, count - bounded_count);
    }
    return true;
}

static bool command_performance(char *out, size_t cap, size_t *len) {
    append_text(out, cap, len, "display ");
    append_u64(out, cap, len, graphics_width());
    append_text(out, cap, len, "x");
    append_u64(out, cap, len, graphics_height());
    append_text(out, cap, len, " pitch ");
    append_u64(out, cap, len, graphics_pitch());

    append_text(out, cap, len, "; primary adapter ");
    const struct nexus_gpu_info *primary_gpu = gpu_primary_info();
    if (primary_gpu != NULL && primary_gpu->name != NULL)
        append_text(out, cap, len, primary_gpu->name);
    else
        append_text(out, cap, len, "none");
    append_text(out, cap, len, "; renderer ");
    if (virtio_gpu_active()) {
        append_text(out, cap, len,
                    "CPU raster + VirtIO-GPU 2D scanout");
    } else {
        const struct nexus_gpu_info *display_gpu = gpu_primary_info();
        append_text(out, cap, len, "CPU raster + ");
        append_text(out, cap, len,
            display_gpu != NULL && display_gpu->firmware_framebuffer_active
                ? "firmware framebuffer scanout"
                : "fallback framebuffer scanout");
    }

    append_text(out, cap, len, "; Virgl fenced-command submission ");
    struct nexus_virtio_gpu_3d_info gpu3d;
    if (virtio_gpu_3d_get_info(&gpu3d) &&
        gpu3d.command_submission_ready) {
        append_text(out, cap, len, "ready fences ");
        append_u64(out, cap, len, gpu3d.last_submitted_fence);
        append_text(out, cap, len, "/");
        append_u64(out, cap, len, gpu3d.last_completed_fence);
    } else {
        append_text(out, cap, len, "unavailable");
    }

    append_text(out, cap, len, "; backbuffer ");
    append_text(out, cap, len,
                graphics_backbuffer_active() ? "active" : "direct-scanout");

    struct nexus_frame_clock_stats frames;
    if (nexus_frame_clock_get_stats(&frames)) {
        append_text(out, cap, len, "; frames ");
        append_u64(out, cap, len, frames.frames_presented);
        append_text(out, cap, len, " target ");
        append_u64(out, cap, len, frames.target_hz);
        append_text(out, cap, len, "Hz skipped ");
        append_u64(out, cap, len, frames.frame_deadlines_skipped);
        append_text(out, cap, len, " max-late ");
        append_u64(out, cap, len, frames.max_lateness_ticks);
        append_text(out, cap, len, "/");
        append_u64(out, cap, len, frames.tick_rate_hz);
        append_text(out, cap, len, " ticks");
    } else {
        append_text(out, cap, len, "; frame clock inactive");
    }

    append_text(out, cap, len, "; input drops ");
    append_u64(out, cap, len, input_dropped_event_count());
    return true;
}

bool nexus_diagnostics_command(const char *command,
                               char *output, size_t capacity) {
    if (command == NULL || output == NULL || capacity == 0U) return false;
    output[0] = '\0';
    size_t length = 0U;

    if (text_equal(command, "firmware") ||
        text_equal(command, "platform"))
        return command_firmware(output, capacity, &length);
    if (text_equal(command, "acpi"))
        return command_acpi(output, capacity, &length);
    if (text_equal(command, "cpu")) return command_cpu(output, capacity, &length);
    if (text_equal(command, "pci"))
        return command_pci(output, capacity, &length);
    if (text_equal(command, "hardware")) {
        (void)command_cpu(output, capacity, &length);
        append_text(output, capacity, &length, "; ");
        (void)command_pci(output, capacity, &length);
        append_text(output, capacity, &length, "; driver bindings ");
        append_u64(output, capacity, &length,
                   nexus_driver_manager_binding_count());
        return true;
    }
    if (text_equal(command, "drivers")) return command_drivers(output, capacity, &length);
    if (text_equal(command, "driverlist")) return command_driverlist(output, capacity, &length);
    if (text_equal(command, "drivererrors")) return command_drivererrors(output, capacity, &length);
    if (text_equal(command, "netdiag")) return command_net(output, capacity, &length);
    if (text_equal(command, "storage")) return command_storage(output, capacity, &length);
    if (text_equal(command, "sysinfo") || text_equal(command, "diag") ||
        text_equal(command, "kernel"))
        return command_sysinfo(output, capacity, &length);
    if (text_equal(command, "logs") || text_equal(command, "dmesg"))
        return command_logs(output, capacity, &length);
    if (text_equal(command, "trace")) return command_trace(output, capacity, &length);
    if (text_equal(command, "gpu") ||
        text_equal(command, "graphics-adapters"))
        return command_gpu(output, capacity, &length);
    if (text_equal(command, "performance") ||
        text_equal(command, "perf") ||
        text_equal(command, "displaydiag"))
        return command_performance(output, capacity, &length);
    if (text_equal(command, "debug")) {
        append_text(output, capacity, &length,
                    "debug: serial log ring + scheduler trace; GDB stub is QEMU-only");
        return true;
    }
    if (text_equal(command, "sdk") || text_equal(command, "build")) {
        append_text(output, capacity, &length,
                    "SDK: make -C sdk; inspect with readelf/objdump; see DEVELOPER-TOOLS.md");
        return true;
    }
    return false;
}
