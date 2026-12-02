#ifndef NEXUS_RENDER_SERVICE_H
#define NEXUS_RENDER_SERVICE_H

#include <stdbool.h>
#include <stdint.h>

#define NEXUS_RENDER_ABI_VERSION 1U
#define NEXUS_RENDER_MAX_RESOURCES_PER_PROCESS 8U
#define NEXUS_RENDER_MAX_RESOURCE_WIDTH 4096U
#define NEXUS_RENDER_MAX_RESOURCE_HEIGHT 4096U
#define NEXUS_RENDER_MAX_RESOURCE_PIXELS 4194304ULL
#define NEXUS_RENDER_MAX_PROCESS_PIXELS 8388608ULL

enum nexus_render_backend {
    NEXUS_RENDER_BACKEND_NONE = 0U,
    NEXUS_RENDER_BACKEND_VIRTIO_VIRGL = 1U
};

#define NEXUS_RENDER_CAP_VIRGL_3D_CONTEXT       (1U << 0)
#define NEXUS_RENDER_CAP_COLOR_TARGETS     (1U << 1)
#define NEXUS_RENDER_CAP_COLOR_CLEAR       (1U << 2)
#define NEXUS_RENDER_CAP_COMPLETION_FENCES (1U << 3)

#define NEXUS_RENDER_FORMAT_BGRA8_UNORM 1U
#define NEXUS_RENDER_USAGE_COLOR_TARGET 1U

/*
 * This is Nexus' own app-facing render contract. Its first implementation
 * has one verified backend adapter (VirtIO/Virgl). Applications query the
 * backend and must keep a software/2D fallback when the feature bits are
 * absent. This interface does not claim a general shader or draw pipeline.
 */
struct nexus_render_device_info {
    uint32_t structure_size;
    uint32_t abi_version;
    uint32_t backend;
    uint32_t capabilities;
    uint32_t maximum_width;
    uint32_t maximum_height;
    uint32_t maximum_resources_per_process;
    uint32_t caller_resource_count;
    uint32_t resources_allocated;
    uint32_t failed_submissions;
    uint64_t last_submitted_fence;
    uint64_t last_completed_fence;
};

struct nexus_render_resource_desc {
    uint32_t width;
    uint32_t height;
    uint32_t format;
    uint32_t usage;
};

/* rgba contains four IEEE-754 binary32 bit patterns in R,G,B,A order. */
int64_t nexus_render_device_query(
    uint32_t owner_pid, struct nexus_render_device_info *info);
int64_t nexus_render_resource_create(
    uint32_t owner_pid, const struct nexus_render_resource_desc *description,
    uint32_t *resource_id);
int64_t nexus_render_resource_destroy(uint32_t owner_pid,
                                      uint32_t resource_id);
int64_t nexus_render_resource_clear(uint32_t owner_pid,
                                    uint32_t resource_id,
                                    const uint32_t rgba[4],
                                    uint64_t *completed_fence);
/* Reclaim every hardware resource owned by a process before it is reaped. */
bool nexus_render_process_cleanup(uint32_t owner_pid);
void nexus_render_service_init(void);

#endif
