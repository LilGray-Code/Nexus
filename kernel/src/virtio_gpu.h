#ifndef NEXUS_VIRTIO_GPU_H
#define NEXUS_VIRTIO_GPU_H

#include "graphics.h"
#include "virgl_protocol.h"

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
    bool render_readback_verified;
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
/* Allocate a host-side Virgl resource and attach it to the active context. */
bool virtio_gpu_3d_resource_create(
    const struct nexus_virtio_gpu_3d_resource_desc *description,
    uint32_t *resource_id);
/* Detach and unreference a resource created by the API above. */
bool virtio_gpu_3d_resource_destroy(uint32_t resource_id);
/*
 * Upload caller-owned bytes to a tracked PIPE_BUFFER resource bound as a
 * vertex buffer. The resource width must equal data_length. Upload is
 * synchronous and bounded to 4 MiB; a true return means TRANSFER_TO_HOST_3D
 * completed. Any ambiguous DMA backing remains tracked until safe detachment.
 */
bool virtio_gpu_3d_resource_upload(uint32_t resource_id,
                                  const void *data, size_t data_length);
/*
 * Upload and validate a triangle-list index buffer (16- or 32-bit). The
 * resource must be a PIPE_BUFFER with PIPE_BIND_INDEX_BUFFER and a width
 * exactly equal to index_count * index_size. Every index is checked against
 * the vertex-buffer range when an indexed draw is submitted.
 */
bool virtio_gpu_3d_resource_upload_indices(
    uint32_t resource_id, const void *indices,
    uint32_t index_count, uint32_t index_size);
/*
 * Draw triangles using an uploaded vertex buffer and validated index buffer.
 * Indices are checked on upload and the maximum index is checked against the
 * tracked vertex-buffer size before command submission.
 */
bool virtio_gpu_3d_draw_indexed_triangles_rgba32(
    uint32_t render_target_resource_id, uint32_t vertex_resource_id,
    uint32_t index_resource_id, const uint32_t rgba[4],
    uint64_t *completed_fence);
/*
 * Draw a non-indexed triangle list using a caller-supplied interleaved vertex
 * layout and bounded TGSI vertex/fragment shader strings. Every attribute must
 * use buffer slot 0, no instancing, and one of the supported R32 float formats.
 * The tracked vertex buffer must contain at least vertex_count * stride bytes.
 */
bool virtio_gpu_3d_draw_mesh_tgsi_rgba32(
    uint32_t render_target_resource_id, uint32_t vertex_resource_id,
    uint32_t vertex_count, uint32_t vertex_stride,
    const struct nexus_virgl_vertex_element *elements,
    uint32_t element_count,
    const char *vertex_shader_tgsi, const char *fragment_shader_tgsi,
    const uint32_t fragment_rgba[4], uint64_t *completed_fence);
/*
 * Indexed variant of the layout-aware TGSI mesh draw. The index buffer must
 * have been uploaded with virtio_gpu_3d_resource_upload_indices; every index
 * is checked against vertex_count before the command is submitted.
 */
bool virtio_gpu_3d_draw_indexed_mesh_tgsi_rgba32(
    uint32_t render_target_resource_id, uint32_t vertex_resource_id,
    uint32_t index_resource_id, uint32_t vertex_count,
    uint32_t vertex_stride,
    const struct nexus_virgl_vertex_element *elements,
    uint32_t element_count,
    const char *vertex_shader_tgsi, const char *fragment_shader_tgsi,
    const uint32_t fragment_rgba[4], uint64_t *completed_fence);

/*
 * Draw one triangle from a tracked 36-byte PIPE_BUFFER containing three
 * tightly packed float3 clip-space vertices. rgba contains binary32 R,G,B,A
 * bit patterns. This executes a bounded Virgl shader/pipeline/draw stream;
 * pixel verification is a separate virtio_gpu_3d_readback_rgba8 call.
 */
bool virtio_gpu_3d_draw_triangles_rgba32(
    uint32_t render_target_resource_id, uint32_t vertex_resource_id,
    uint32_t vertex_count, const uint32_t rgba[4],
    uint64_t *completed_fence);
bool virtio_gpu_3d_draw_triangle_rgba32(
    uint32_t render_target_resource_id, uint32_t vertex_resource_id,
    const uint32_t rgba[4], uint64_t *completed_fence);
/*
 * Execute a Virgl color clear on a tracked 2D render-target resource.
 * rgba contains IEEE-754 binary32 channel bit patterns. A true return means
 * the device acknowledged the command stream's completion fence; it does not
 * independently verify pixel readback or the host's physical-GPU backend.
 */
bool virtio_gpu_3d_clear_rgba32(uint32_t resource_id,
                               const uint32_t rgba[4],
                               uint64_t *completed_fence);

/* A successful call copied host-rendered pixels into canonical RGBA8 order. */
struct nexus_virtio_gpu_3d_readback_result {
    uint32_t width;
    uint32_t height;
    uint32_t row_stride_bytes;
    uint32_t pixels_read;
};
/*
 * Read a single-sample B8G8R8A8_UNORM 2D resource back from the host.
 * The transfer is bounded to 4 MiB and uses guest-backed DMA memory.
 * Success verifies rendered pixel data, not physical-GPU execution.
 */
bool virtio_gpu_3d_readback_rgba8(
    uint32_t resource_id, uint8_t *rgba_pixels, size_t pixel_capacity,
    struct nexus_virtio_gpu_3d_readback_result *result);
/* Submit a 4-byte-aligned Virgl command stream. Returns only after its fence
 * has been acknowledged; this call is synchronous and serialized.
 */
bool virtio_gpu_3d_submit(const void *stream, size_t stream_length,
                          uint64_t *completed_fence);
bool virtio_gpu_active(void);
bool virtio_gpu_owns_pci_device(const struct nexus_pci_device *device);
void virtio_gpu_stop(void);

#endif
