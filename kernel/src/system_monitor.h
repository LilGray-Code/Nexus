#ifndef NEXUS_SYSTEM_MONITOR_H
#define NEXUS_SYSTEM_MONITOR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "blockdev.h"
#include "cpu.h"
#include "driver_manager.h"
#include "memory.h"
#include "net.h"
#include "process.h"
#include "service_manager.h"
#include "scheduler.h"
#include "nvme_health.h"
#include "virtio_gpu.h"

#define NEXUS_SYSTEM_MONITOR_MAX_DISKS 8U
#define NEXUS_SYSTEM_MONITOR_MAX_DRIVERS 8U
#define NEXUS_SYSTEM_MONITOR_MAX_SERVICES 8U

struct nexus_system_monitor_disk {
    char name[NEXUS_BLOCKDEV_NAME_MAX];
    char model[NEXUS_BLOCKDEV_MODEL_MAX];
    uint64_t block_count;
    uint64_t capacity_bytes;
    uint32_t block_size;
    uint32_t transport;
    uint32_t flags;
};

struct nexus_system_monitor_snapshot {
    uint64_t uptime_seconds;
    uint32_t timer_frequency_hz;

    bool scheduler_valid;
    struct nexus_scheduler_stats scheduler;

    bool cpu_valid;
    struct nexus_cpu_info cpu;

    bool memory_valid;
    struct memory_allocator_stats memory;

    size_t process_count;
    struct nexus_process_info processes[NEXUS_PROCESS_MAX];

    size_t disk_count;
    size_t disk_total;
    bool disks_truncated;
    struct nexus_system_monitor_disk disks[NEXUS_SYSTEM_MONITOR_MAX_DISKS];

    bool network_valid;
    struct nexus_net_info network;
    size_t network_adapter_count;

    size_t pnp_device_count;
    size_t driver_count;
    size_t driver_binding_count;
    size_t driver_failure_count;
    size_t loaded_driver_count;
    struct nexus_driver_info drivers[NEXUS_SYSTEM_MONITOR_MAX_DRIVERS];
    size_t visible_driver_count;
    bool drivers_truncated;

    size_t service_count;
    size_t running_service_count;
    size_t failed_service_count;
    size_t blocked_service_count;
    struct nexus_service_info services[NEXUS_SYSTEM_MONITOR_MAX_SERVICES];
    size_t visible_service_count;
    bool services_truncated;

    bool display_valid;
    uint64_t display_width;
    uint64_t display_height;
    uint32_t display_refresh_hz;
    uint32_t monitor_count;
    uint32_t connected_monitor_count;

    bool nvme_health_valid;
    struct nexus_nvme_health_info nvme_health;

    bool gpu_valid;
    struct nexus_virtio_gpu_3d_info gpu;
};

/* Collect a bounded, read-only snapshot of real kernel state. */
bool nexus_system_monitor_collect(
    struct nexus_system_monitor_snapshot *snapshot);

#endif
