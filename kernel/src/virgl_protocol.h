#ifndef NEXUS_VIRGL_PROTOCOL_H
#define NEXUS_VIRGL_PROTOCOL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NEXUS_VIRGL_SURFACE_OBJECT 8U
#define NEXUS_VIRGL_CMD_CREATE_OBJECT 1U
#define NEXUS_VIRGL_CMD_SET_FRAMEBUFFER_STATE 5U
#define NEXUS_VIRGL_CMD_CLEAR 7U
#define NEXUS_VIRGL_CMD_DESTROY_OBJECT 3U
#define NEXUS_VIRGL_SURFACE_PAYLOAD_DWORDS 5U
#define NEXUS_VIRGL_FRAMEBUFFER_ONE_COLOR_DWORDS 3U
#define NEXUS_VIRGL_CLEAR_PAYLOAD_DWORDS 8U
#define NEXUS_VIRGL_FRAMEBUFFER_EMPTY_DWORDS 2U
#define NEXUS_VIRGL_DESTROY_PAYLOAD_DWORDS 1U
#define NEXUS_VIRGL_CLEAR_SEQUENCE_DWORDS 24U
#define NEXUS_VIRGL_TEXTURED_QUAD_MAX_DWORDS 256U
#define NEXUS_VIRGL_COLOR_MESH_MAX_DWORDS 384U
#define NEXUS_VIRGL_TEXTURED_MESH_MAX_DWORDS 512U
#define NEXUS_VIRGL_FORMAT_R32G32_FLOAT 29U
#define NEXUS_VIRGL_FORMAT_R32G32B32_FLOAT 30U
#define NEXUS_VIRGL_PIPE_PRIMITIVE_TRIANGLES 4U
#define NEXUS_VIRGL_COLOR_MESH_MAX_VERTICES 4096U
#define NEXUS_VIRGL_DAMAGE_MAX_REGIONS 16U
#define NEXUS_VIRGL_DAMAGE_FULL_FRAME_REGION_THRESHOLD 8U
#define NEXUS_VIRGL_DAMAGE_FULL_FRAME_AREA_PERCENT 45U
#define NEXUS_VIRGL_PIPE_BUFFER 0U
#define NEXUS_VIRGL_FORMAT_R8_UNORM 64U
#define NEXUS_VIRGL_PIPE_BIND_SAMPLER_VIEW (1U << 3)
#define NEXUS_VIRGL_PIPE_BIND_VERTEX_BUFFER (1U << 4)

/* Gallium constants encoded by the Virgl wire protocol. */
#define NEXUS_VIRGL_PIPE_TEXTURE_2D 2U
#define NEXUS_VIRGL_PIPE_BIND_RENDER_TARGET (1U << 1)
/* Virgl wire bind flags are not the full Gallium PIPE_BIND bitmask. */
#define NEXUS_VIRGL_PIPE_BIND_DEPTH_STENCIL (1U << 0)
#define NEXUS_VIRGL_PIPE_CLEAR_DEPTH (1U << 0)
#define NEXUS_VIRGL_PIPE_CLEAR_COLOR0 (1U << 2)
#define NEXUS_VIRGL_FORMAT_Z32_FLOAT 18U
#define NEXUS_VIRGL_FORMAT_R32G32B32A32_FLOAT 31U
#define NEXUS_VIRGL_FORMAT_R8G8B8A8_UNORM 67U
#define NEXUS_VIRGL_FORMAT_B8G8R8A8_UNORM 1U
#define NEXUS_VIRGL_PIPE_FUNC_LEQUAL 3U

/*
 * Encode a bounded color-clear stream for one 2D render-target surface.
 * rgba contains the four IEEE-754 binary32 bit patterns in R,G,B,A order.
 * The returned stream is made of little-endian Virgl command dwords.
 */
/* Encode a full-screen, textured two-triangle quad. The source texture is
 * sampled by a TGSI fragment shader and rasterized into target_resource_id.
 * vertex_buffer_id must already contain six xyzuv vertices in the order
 * documented by the implementation. */
bool nexus_virgl_encode_textured_quad_vertices(
    uint32_t *vertices, size_t vertex_capacity_dwords,
    uint32_t width, uint32_t height);

bool nexus_virgl_encode_textured_quad(
    uint32_t *stream, size_t stream_capacity_dwords,
    uint32_t surface_handle, uint32_t target_resource_id,
    uint32_t vertex_buffer_id, uint32_t texture_resource_id,
    uint32_t width, uint32_t height, size_t *stream_dwords);

bool nexus_virgl_encode_clear_rgba32(
    uint32_t *stream, size_t stream_capacity_dwords,
    uint32_t surface_handle, uint32_t resource_id,
    uint32_t format, const uint32_t rgba[4],
    size_t *stream_dwords);

struct nexus_virgl_color_vertex {
    uint32_t position[4];
    uint8_t color[4];
};
_Static_assert(sizeof(struct nexus_virgl_color_vertex) == 20U,
               "Nexus Virgl colored vertex ABI");

bool nexus_virgl_encode_color_mesh(
    uint32_t *stream, size_t stream_capacity_dwords,
    uint32_t color_resource_id, uint32_t depth_resource_id,
    uint32_t vertex_buffer_resource_id,
    uint32_t width, uint32_t height, uint32_t vertex_count,
    const uint32_t clear_rgba[4], size_t *stream_dwords);

struct nexus_virgl_rect {
    uint32_t x, y, width, height;
};

bool nexus_virgl_plan_damage_uploads(
    const struct nexus_virgl_rect *input, size_t input_count,
    uint32_t screen_width, uint32_t screen_height,
    struct nexus_virgl_rect *output, size_t output_capacity,
    size_t *output_count, bool *full_frame);

struct nexus_virgl_textured_vertex {
    uint32_t position[3];
    uint32_t texcoord[2];
};
_Static_assert(sizeof(struct nexus_virgl_textured_vertex) == 20U,
               "Nexus Virgl textured vertex ABI");

bool nexus_virgl_encode_textured_mesh(
    uint32_t *stream, size_t stream_capacity_dwords,
    uint32_t color_resource_id, uint32_t depth_resource_id,
    uint32_t vertex_buffer_resource_id, uint32_t texture_resource_id,
    uint32_t width, uint32_t height, uint32_t vertex_count,
    const uint32_t clear_rgba[4], size_t *stream_dwords);

#endif
