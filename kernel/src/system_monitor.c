#include "system_monitor.h"

#include "display.h"
#include "netdev.h"
#include "nvme.h"
#include "timer.h"

static void copy_text(char *destination, size_t capacity,
                      const char *source) {
    if (destination == NULL || capacity == 0U) return;
    size_t i = 0U;
    if (source != NULL) {
        while (i + 1U < capacity && source[i] != '\0') {
            destination[i] = source[i];
            ++i;
        }
    }
    destination[i] = '\0';
}

static void collect_processes(struct nexus_system_monitor_snapshot *snapshot) {
    snapshot->process_count = 0U;
    for (size_t i = 0U; i < NEXUS_PROCESS_MAX; ++i) {
        struct nexus_process_info info = {0};
        if (!process_get_info(i, &info) || info.state == NEXUS_PROCESS_FREE)
            continue;
        if (snapshot->process_count < NEXUS_PROCESS_MAX)
            snapshot->processes[snapshot->process_count++] = info;
    }
}

static void collect_disks(struct nexus_system_monitor_snapshot *snapshot) {
    snapshot->disk_total = blockdev_count();
    snapshot->disk_count = 0U;
    snapshot->disks_truncated =
        snapshot->disk_total > NEXUS_SYSTEM_MONITOR_MAX_DISKS;
    for (size_t i = 0U; i < snapshot->disk_total; ++i) {
        const struct nexus_block_device *device = blockdev_at(i);
        if (device == NULL) continue;
        if (snapshot->disk_count >= NEXUS_SYSTEM_MONITOR_MAX_DISKS) break;
        struct nexus_system_monitor_disk *disk =
            &snapshot->disks[snapshot->disk_count++];
        copy_text(disk->name, sizeof(disk->name), device->name);
        copy_text(disk->model, sizeof(disk->model), device->model);
        disk->block_count = device->block_count;
        disk->block_size = device->block_size;
        disk->transport = device->transport;
        disk->flags = device->flags;
        if (device->block_size != 0U &&
            device->block_count <= UINT64_MAX / device->block_size)
            disk->capacity_bytes =
                device->block_count * (uint64_t)device->block_size;
        else
            disk->capacity_bytes = UINT64_MAX;
    }
}

static void collect_drivers(struct nexus_system_monitor_snapshot *snapshot) {
    snapshot->pnp_device_count = nexus_driver_manager_device_count();
    snapshot->driver_count = nexus_driver_manager_driver_count();
    snapshot->driver_binding_count = nexus_driver_manager_binding_count();
    snapshot->driver_failure_count = nexus_driver_manager_failure_count();
    snapshot->visible_driver_count = 0U;
    snapshot->loaded_driver_count = 0U;
    snapshot->drivers_truncated =
        snapshot->driver_count > NEXUS_SYSTEM_MONITOR_MAX_DRIVERS;
    for (size_t i = 0U; i < snapshot->driver_count; ++i) {
        struct nexus_driver_info info = {0};
        if (!nexus_driver_manager_driver_at(i, &info)) continue;
        if (info.loaded) ++snapshot->loaded_driver_count;
        if (snapshot->visible_driver_count <
            NEXUS_SYSTEM_MONITOR_MAX_DRIVERS)
            snapshot->drivers[snapshot->visible_driver_count++] = info;
    }
}

static void collect_services(struct nexus_system_monitor_snapshot *snapshot) {
    snapshot->service_count = nexus_service_manager_count();
    snapshot->visible_service_count = 0U;
    snapshot->running_service_count = 0U;
    snapshot->failed_service_count = 0U;
    snapshot->blocked_service_count = 0U;
    snapshot->services_truncated =
        snapshot->service_count > NEXUS_SYSTEM_MONITOR_MAX_SERVICES;
    for (size_t i = 0U; i < snapshot->service_count; ++i) {
        struct nexus_service_info info = {0};
        if (!nexus_service_manager_get_info(i, &info)) continue;
        if (info.state == NEXUS_SERVICE_RUNNING)
            ++snapshot->running_service_count;
        else if (info.state == NEXUS_SERVICE_FAILED)
            ++snapshot->failed_service_count;
        else if (info.state == NEXUS_SERVICE_BLOCKED)
            ++snapshot->blocked_service_count;
        if (snapshot->visible_service_count <
            NEXUS_SYSTEM_MONITOR_MAX_SERVICES)
            snapshot->services[snapshot->visible_service_count++] = info;
    }
}

static void collect_display(struct nexus_system_monitor_snapshot *snapshot) {
    const struct nexus_display_info *display = nexus_display_get_info();
    if (display == NULL || !display->initialized) return;
    snapshot->display_valid = true;
    snapshot->display_width = display->current_width;
    snapshot->display_height = display->current_height;
    snapshot->display_refresh_hz = display->current_refresh_hz;
    snapshot->monitor_count = display->monitor_count;
    for (uint32_t i = 0U; i < display->monitor_count; ++i)
        if (display->monitors[i].connected &&
            display->monitors[i].enabled)
            ++snapshot->connected_monitor_count;
}

bool nexus_system_monitor_collect(
    struct nexus_system_monitor_snapshot *snapshot) {
    if (snapshot == NULL) return false;
    *snapshot = (struct nexus_system_monitor_snapshot){0};

    snapshot->uptime_seconds = timer_ticks() / 100U;
    snapshot->timer_frequency_hz = timer_frequency_hz();
    snapshot->scheduler_valid = scheduler_get_stats(&snapshot->scheduler);

    const struct nexus_cpu_info *cpu = nexus_cpu_get_info();
    if (cpu != NULL) {
        snapshot->cpu = *cpu;
        snapshot->cpu_valid = cpu->cpuid_available;
    }

    snapshot->memory_valid =
        memory_get_allocator_stats(&snapshot->memory);
    collect_processes(snapshot);
    collect_disks(snapshot);

    snapshot->network_adapter_count = netdev_count();
    snapshot->network_valid = net_get_info(&snapshot->network);

    collect_drivers(snapshot);
    collect_services(snapshot);
    collect_display(snapshot);
    snapshot->nvme_health_valid =
        nvme_get_health_info(&snapshot->nvme_health);
    snapshot->gpu_valid = virtio_gpu_3d_get_info(&snapshot->gpu);

    return true;
}
