#ifndef NEXUS_VIRTIO_GPU_H
#define NEXUS_VIRTIO_GPU_H

#include "graphics.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct nexus_pci_device;

/*
 * Start a VirtIO-GPU 2D scanout and return a CPU-writable backing surface.
 * The CPU rasterizer draws to that resource; present uploads modified
 * rectangles through TRANSFER_TO_HOST_2D and RESOURCE_FLUSH.
 *
 * The optional Virgl path exposes a bounded, synchronous 3D command-stream
 * submission interface only when the device advertises a compatible capset,
 * creates a Virgl context, and completes a fence-backed protocol smoke test.
 * This is not a Vulkan/OpenGL API or proof of hardware-rendered draw calls.
 */
bool virtio_gpu_start(uint64_t width, uint64_t height,
                      const struct nexus_graphics_surface *firmware_surface,
                      struct nexus_graphics_surface *render_surface);
bool virtio_gpu_present(void);
bool virtio_gpu_present_region(uint64_t x, uint64_t y,
                               uint64_t width, uint64_t height);
/* Upload a frame's sparse damage rectangles and issue one shared flush.
 * The caller supplies the bounded damage list returned by graphics.
 */
bool virtio_gpu_present_regions(
    const struct nexus_graphics_damage *regions, size_t count);
/*
 * Virgl/Gallium resource description. target/format/bind follow the
 * selected capset's Gallium protocol values; this API does not translate
 * OpenGL or Vulkan enums.
 */
struct nexus_virtio_gpu_3d_resource_desc {
    uint32_t target;
    uint32_t format;
    uint32_t bind;
    uint32_t width;
    uint32_t height;
    uint32_t depth;
    uint32_t array_size;
    uint32_t last_level;
    uint32_t nr_samples;
    uint32_t flags;
};

#define NEXUS_VIRTIO_GPU_MAX_SCANOUTS 16U
struct nexus_virtio_gpu_scanout_info {
    bool enabled;
    uint32_t x, y, width, height;
    uint32_t flags;
};
struct nexus_virtio_gpu_display_info {
    bool valid;
    uint32_t scanout_count;
    uint32_t selected_scanout;
    struct nexus_virtio_gpu_scanout_info
        scanouts[NEXUS_VIRTIO_GPU_MAX_SCANOUTS];
};

struct nexus_virtio_gpu_3d_info {
    bool virgl_feature_negotiated;
    bool context_created;
    bool command_submission_ready;
    uint32_t capset_id;
    uint32_t capset_max_version;
    uint32_t capset_max_size;
    bool gfxstream_capset_available;
    uint32_t gfxstream_capset_max_version;
    uint32_t gfxstream_capset_max_size;
    bool venus_capset_available;
    uint32_t venus_capset_max_version;
    uint32_t venus_capset_max_size;
    uint64_t last_submitted_fence;
    uint64_t last_completed_fence;
    uint32_t failed_submissions;
    uint32_t resources_allocated;
    uint32_t resources_created_total;
    uint32_t clear_commands_fenced;
    uint32_t last_clear_resource_id;
    bool desktop_renderer_initialized;
    bool desktop_renderer_scanout_bound;
    uint32_t desktop_renderer_target_resource;
    uint32_t desktop_renderer_texture_resource;
    uint64_t desktop_frames_presented;
    uint64_t desktop_frames_failed;
    bool desktop_readback_verified;
    bool desktop_3d_mesh_verified;
    bool desktop_textured_mesh_verified;
    uint64_t desktop_last_fence;
    uint64_t desktop_damage_regions_received;
    uint64_t desktop_damage_upload_commands;
    uint64_t desktop_damage_pixels_uploaded;
    uint64_t desktop_full_frame_uploads;
};

bool virtio_gpu_display_get_info(
    struct nexus_virtio_gpu_display_info *info);
bool virtio_gpu_display_get_edid(uint32_t scanout_id,
                                 uint8_t *edid, size_t edid_capacity,
                                 size_t *edid_length);
#define NEXUS_VIRTIO_GPU_TOPOLOGY_EXTENDED 0U
#define NEXUS_VIRTIO_GPU_TOPOLOGY_MIRRORED 1U
bool virtio_gpu_display_set_topology(uint32_t topology);
bool virtio_gpu_display_set_primary(uint32_t scanout_id);
/* Change only the selected scanout's source rectangle, within the
 * already allocated shared framebuffer resource.
 */
bool virtio_gpu_display_set_mode(uint32_t scanout_id,
                                 uint32_t width, uint32_t height);
bool virtio_gpu_display_verify_mode(uint32_t scanout_id,
                                    uint32_t width, uint32_t height);
bool virtio_gpu_3d_get_info(struct nexus_virtio_gpu_3d_info *info);
/* Initialize the persistent Virgl textured-quad desktop compositor. The
 * source is Nexus's CPU UI framebuffer; Virgl samples it and rasterizes the
 * final full-screen frame into a GPU render-target resource.
 */
bool virtio_gpu_3d_desktop_renderer_start(void);
bool virtio_gpu_3d_desktop_present_regions(
    const struct nexus_graphics_damage *regions, size_t count);
bool virtio_gpu_3d_desktop_renderer_stop(void);
bool virtio_gpu_3d_desktop_renderer_active(void);
/* Allocate a host-side Virgl resource and attach it to the active context. */
bool virtio_gpu_3d_resource_create(
    const struct nexus_virtio_gpu_3d_resource_desc *description,
    uint32_t *resource_id);
/* Detach and unreference a resource created by the API above. */
bool virtio_gpu_3d_resource_destroy(uint32_t resource_id);
bool virtio_gpu_3d_resource_attach_memory(uint32_t resource_id,
                                          uint64_t physical,
                                          uint64_t byte_length);
bool virtio_gpu_3d_buffer_upload(uint32_t resource_id,
                                const void *data, size_t byte_length);
/*
 * Execute a Virgl color clear on a tracked 2D render-target resource.
 * rgba contains IEEE-754 binary32 channel bit patterns. A true return means
 * the device acknowledged the command stream's completion fence; it does not
 * independently verify pixel readback or the host's physical-GPU backend.
 */
bool virtio_gpu_3d_clear_rgba32(uint32_t resource_id,
                               const uint32_t rgba[4],
                               uint64_t *completed_fence);
bool virtio_gpu_3d_draw_colored_mesh(uint32_t color_resource_id,
                                     uint32_t depth_resource_id,
                                     uint32_t vertex_buffer_resource_id,
                                     uint32_t vertex_count,
                                     const uint32_t clear_rgba[4],
                                     uint64_t *completed_fence);
/* Submit a 4-byte-aligned Virgl command stream. Returns only after its fence
 * has been acknowledged; this call is synchronous and serialized.
 */
bool virtio_gpu_3d_submit(const void *stream, size_t stream_length,
                          uint64_t *completed_fence);
bool virtio_gpu_active(void);
bool virtio_gpu_owns_pci_device(const struct nexus_pci_device *device);
void virtio_gpu_stop(void);

#endif
