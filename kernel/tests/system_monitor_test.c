#include "system_monitor.h"

#include "display.h"
#include "netdev.h"
#include "nvme.h"
#include "scheduler.h"
#include "timer.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#define MOCK_DISKS 12U
#define MOCK_DRIVERS 10U
#define MOCK_SERVICES 10U

static struct nexus_block_device disks[MOCK_DISKS];
static struct nexus_driver_info drivers[MOCK_DRIVERS];
static struct nexus_service_info services[MOCK_SERVICES];
static struct nexus_cpu_info cpu;
static struct nexus_display_info display;
static size_t reported_disk_count = MOCK_DISKS;
static size_t reported_driver_count = MOCK_DRIVERS;
static size_t reported_service_count = MOCK_SERVICES;

uint64_t timer_ticks(void) { return 12345U; }
uint32_t timer_frequency_hz(void) { return 100U; }

static bool mock_scheduler_ready = true;
static bool mock_nvme_health_ready = true;
static struct nexus_nvme_health_info mock_nvme_health;
bool scheduler_get_stats(struct nexus_scheduler_stats *stats) {
    if (stats == NULL || !mock_scheduler_ready) return false;
    *stats = (struct nexus_scheduler_stats){
        .initialized = true,
        .started = true,
        .preemption_enabled = false,
        .timer_ticks = 300U,
        .busy_ticks = 240U,
        .idle_ticks = 60U,
        .context_switches = 17U,
        .context_count = 3U,
        .runnable_contexts = 1U,
        .sleeping_contexts = 1U,
        .finished_contexts = 1U
    };
    return true;
}

const struct nexus_cpu_info *nexus_cpu_get_info(void) { return &cpu; }

bool memory_get_allocator_stats(struct memory_allocator_stats *stats) {
    if (stats == NULL) return false;
    *stats = (struct memory_allocator_stats){
        .total_bytes = 64U * 1024U * 1024U,
        .free_bytes = 24U * 1024U * 1024U,
        .used_bytes = 40U * 1024U * 1024U,
        .dma32_total_bytes = 16U * 1024U * 1024U,
        .dma32_free_bytes = 12U * 1024U * 1024U,
        .allocation_requests = 71U,
        .allocation_failures = 2U
    };
    return true;
}

bool nvme_get_health_info(struct nexus_nvme_health_info *info) {
    if (info == NULL || !mock_nvme_health_ready ||
        !mock_nvme_health.valid) return false;
    *info = mock_nvme_health;
    return true;
}

bool process_get_info(size_t slot, struct nexus_process_info *info) {
    if (info == NULL || slot >= NEXUS_PROCESS_MAX) return false;
    *info = (struct nexus_process_info){0};
    if (slot == 0U) {
        info->pid = 1U;
        info->state = NEXUS_PROCESS_RUNNING;
        memcpy(info->name, "NEXUS", sizeof("NEXUS"));
        return true;
    }
    if (slot == 2U) {
        info->pid = 9U;
        info->state = NEXUS_PROCESS_EXITED;
        info->exit_status = 7U;
        info->cpu_time_ticks = 15U;
        info->wall_time_ticks = 23U;
        info->image_size_bytes = 2048U;
        info->peak_user_mapped_bytes = 12288U;
        memcpy(info->name, "DEMO.ELF", sizeof("DEMO.ELF"));
        return true;
    }
    return true;
}

size_t blockdev_count(void) { return reported_disk_count; }
const struct nexus_block_device *blockdev_at(size_t index) {
    return index < MOCK_DISKS ? &disks[index] : NULL;
}

size_t netdev_count(void) { return 2U; }
bool net_get_info(struct nexus_net_info *info) {
    if (info == NULL) return false;
    *info = (struct nexus_net_info){
        .interface_ready = true,
        .link_up = true,
        .ipv4_configured = true,
        .ipv4 = {192U, 0U, 2U, 17U}
    };
    memcpy(info->interface_name, "e1000", sizeof("e1000"));
    return true;
}

size_t nexus_driver_manager_device_count(void) { return 23U; }
size_t nexus_driver_manager_driver_count(void) {
    return reported_driver_count;
}
size_t nexus_driver_manager_binding_count(void) { return 19U; }
size_t nexus_driver_manager_failure_count(void) { return 3U; }
bool nexus_driver_manager_driver_at(size_t index,
                                    struct nexus_driver_info *info) {
    if (info == NULL || index >= reported_driver_count ||
        index >= MOCK_DRIVERS) return false;
    *info = drivers[index];
    return true;
}

size_t nexus_service_manager_count(void) { return reported_service_count; }
bool nexus_service_manager_get_info(size_t index,
                                    struct nexus_service_info *info) {
    if (info == NULL || index >= reported_service_count ||
        index >= MOCK_SERVICES) return false;
    *info = services[index];
    return true;
}

const struct nexus_display_info *nexus_display_get_info(void) {
    return &display;
}

bool virtio_gpu_3d_get_info(struct nexus_virtio_gpu_3d_info *info) {
    if (info == NULL) return false;
    *info = (struct nexus_virtio_gpu_3d_info){
        .desktop_renderer_initialized = true,
        .desktop_renderer_scanout_bound = true,
        .desktop_frames_presented = 84U,
        .desktop_frames_failed = 1U,
        .desktop_readback_verified = true,
        .desktop_last_fence = 101U
    };
    return true;
}

static void prepare_mocks(void) {
    mock_nvme_health = (struct nexus_nvme_health_info){
        .valid = true,
        .critical_warning = 1U,
        .temperature_valid = true,
        .temperature_kelvin = 303U,
        .temperature_celsius = 30,
        .spare_valid = true,
        .available_spare_percent = 99U,
        .available_spare_threshold_percent = 10U,
        .percentage_used = 12U,
        .power_on_hours_low = 321U,
        .unsafe_shutdowns_low = 2U,
        .media_errors_low = 1U
    };
    cpu.cpuid_available = true;
    cpu.vendor_kind = NEXUS_CPU_VENDOR_INTEL;
    memcpy(cpu.brand, "Nexus test processor", sizeof("Nexus test processor"));
    cpu.family = 6U;
    cpu.model = 170U;
    cpu.stepping = 2U;
    cpu.logical_processors_per_package = 8U;
    cpu.physical_cores_per_package = 8U;

    for (size_t i = 0U; i < MOCK_DISKS; ++i) {
        disks[i] = (struct nexus_block_device){0};
        (void)snprintf(disks[i].name, sizeof(disks[i].name), "nvme%u", (unsigned)i);
        (void)snprintf(disks[i].model, sizeof(disks[i].model), "Test disk %u", (unsigned)i);
        disks[i].block_count = 1024U * 1024U;
        disks[i].block_size = 512U;
        disks[i].transport = NEXUS_BLOCKDEV_TRANSPORT_NVME;
        disks[i].flags = NEXUS_BLOCKDEV_READ_ONLY;
    }
    for (size_t i = 0U; i < MOCK_DRIVERS; ++i) {
        drivers[i] = (struct nexus_driver_info){0};
        (void)snprintf(drivers[i].name, sizeof(drivers[i].name),
                       "driver%u", (unsigned)i);
        drivers[i].version = 100U + (uint32_t)i;
        drivers[i].loaded = (i % 2U) == 0U;
        drivers[i].failure_count = (uint32_t)i;
    }
    for (size_t i = 0U; i < MOCK_SERVICES; ++i) {
        services[i] = (struct nexus_service_info){0};
        (void)snprintf(services[i].name, sizeof(services[i].name),
                       "service%u", (unsigned)i);
        services[i].state = i == 0U ? NEXUS_SERVICE_RUNNING
            : (i == 1U ? NEXUS_SERVICE_FAILED : NEXUS_SERVICE_BLOCKED);
    }
    display = (struct nexus_display_info){
        .initialized = true,
        .current_width = 1920U,
        .current_height = 1080U,
        .current_refresh_hz = 60U,
        .monitor_count = 2U
    };
    display.monitors[0].connected = true;
    display.monitors[0].enabled = true;
    display.monitors[1].connected = false;
    display.monitors[1].enabled = false;
}

int main(void) {
    struct nexus_system_monitor_snapshot snapshot;
    assert(!nexus_system_monitor_collect(NULL));

    prepare_mocks();
    assert(nexus_system_monitor_collect(&snapshot));
    assert(snapshot.uptime_seconds == 123U);
    assert(snapshot.timer_frequency_hz == 100U);
    assert(snapshot.cpu_valid);
    assert(snapshot.cpu.family == 6U);
    assert(snapshot.scheduler_valid);
    assert(snapshot.scheduler.started);
    assert(snapshot.scheduler.timer_ticks == 300U);
    assert(snapshot.scheduler.busy_ticks == 240U);
    assert(snapshot.scheduler.idle_ticks == 60U);
    assert(snapshot.scheduler.context_switches == 17U);
    assert(snapshot.scheduler.context_count == 3U);
    assert(snapshot.memory_valid);
    assert(snapshot.memory.total_bytes == 64U * 1024U * 1024U);
    assert(snapshot.memory.allocation_failures == 2U);

    assert(snapshot.process_count == 2U);
    assert(snapshot.processes[0].pid == 1U);
    assert(snapshot.processes[1].pid == 9U);
    assert(snapshot.processes[1].cpu_time_ticks == 15U);
    assert(snapshot.processes[1].wall_time_ticks == 23U);
    assert(snapshot.processes[1].image_size_bytes == 2048U);
    assert(snapshot.processes[1].peak_user_mapped_bytes == 12288U);

    assert(snapshot.disk_total == MOCK_DISKS);
    assert(snapshot.disk_count == NEXUS_SYSTEM_MONITOR_MAX_DISKS);
    assert(snapshot.disks_truncated);
    assert(snapshot.disks[0].capacity_bytes == 512U * 1024U * 1024U);
    assert(snapshot.disks[0].transport == NEXUS_BLOCKDEV_TRANSPORT_NVME);

    assert(snapshot.network_valid);
    assert(snapshot.network.link_up);
    assert(snapshot.network.ipv4_configured);
    assert(snapshot.network.ipv4[3] == 17U);
    assert(snapshot.network_adapter_count == 2U);

    assert(snapshot.pnp_device_count == 23U);
    assert(snapshot.driver_binding_count == 19U);
    assert(snapshot.driver_failure_count == 3U);
    assert(snapshot.driver_count == MOCK_DRIVERS);
    assert(snapshot.visible_driver_count == NEXUS_SYSTEM_MONITOR_MAX_DRIVERS);
    assert(snapshot.drivers_truncated);
    assert(snapshot.loaded_driver_count == 5U);

    assert(snapshot.service_count == MOCK_SERVICES);
    assert(snapshot.visible_service_count == NEXUS_SYSTEM_MONITOR_MAX_SERVICES);
    assert(snapshot.services_truncated);
    assert(snapshot.running_service_count == 1U);
    assert(snapshot.failed_service_count == 1U);
    assert(snapshot.blocked_service_count == 8U);

    assert(snapshot.display_valid);
    assert(snapshot.display_width == 1920U);
    assert(snapshot.display_height == 1080U);
    assert(snapshot.monitor_count == 2U);
    assert(snapshot.connected_monitor_count == 1U);

    assert(snapshot.nvme_health_valid);
    assert(snapshot.nvme_health.temperature_valid);
    assert(snapshot.nvme_health.temperature_celsius == 30);
    assert(snapshot.nvme_health.available_spare_percent == 99U);
    assert(snapshot.nvme_health.percentage_used == 12U);
    assert(snapshot.nvme_health.power_on_hours_low == 321U);
    assert(snapshot.nvme_health.unsafe_shutdowns_low == 2U);
    assert(snapshot.nvme_health.media_errors_low == 1U);

    assert(snapshot.gpu_valid);
    assert(snapshot.gpu.desktop_renderer_initialized);
    assert(snapshot.gpu.desktop_readback_verified);
    assert(snapshot.gpu.desktop_frames_presented == 84U);

    /* An unavailable device class is reported as unavailable, not fabricated. */
    reported_disk_count = 0U;
    reported_driver_count = 0U;
    reported_service_count = 0U;
    display.initialized = false;
    mock_scheduler_ready = false;
    mock_nvme_health_ready = false;
    assert(nexus_system_monitor_collect(&snapshot));
    assert(snapshot.disk_count == 0U && !snapshot.disks_truncated);
    assert(snapshot.driver_count == 0U && !snapshot.drivers_truncated);
    assert(snapshot.service_count == 0U && !snapshot.services_truncated);
    assert(!snapshot.display_valid);
    assert(!snapshot.scheduler_valid);
    assert(!snapshot.nvme_health_valid);
    puts("NEXUS SYSTEM MONITOR SNAPSHOT TESTS PASSED");
    return 0;
}
