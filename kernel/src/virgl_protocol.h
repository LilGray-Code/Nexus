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

/* Gallium constants encoded by the Virgl wire protocol. */
#define NEXUS_VIRGL_PIPE_TEXTURE_2D 2U
#define NEXUS_VIRGL_PIPE_BIND_RENDER_TARGET (1U << 1)
#define NEXUS_VIRGL_PIPE_CLEAR_COLOR0 (1U << 2)

/* Virgl/Gallium command and object identifiers for a minimal shader draw. */
#define NEXUS_VIRGL_CMD_BIND_OBJECT 2U
#define NEXUS_VIRGL_CMD_SET_VIEWPORT_STATE 4U
#define NEXUS_VIRGL_CMD_SET_VERTEX_BUFFERS 6U
#define NEXUS_VIRGL_CMD_DRAW_VBO 8U
#define NEXUS_VIRGL_CMD_BIND_SHADER 31U
#define NEXUS_VIRGL_BLEND_OBJECT 1U
#define NEXUS_VIRGL_RASTERIZER_OBJECT 2U
#define NEXUS_VIRGL_DSA_OBJECT 3U
#define NEXUS_VIRGL_SHADER_OBJECT 4U
#define NEXUS_VIRGL_VERTEX_ELEMENTS_OBJECT 5U
#define NEXUS_VIRGL_PIPE_BUFFER 0U
#define NEXUS_VIRGL_PIPE_PRIM_TRIANGLES 4U
#define NEXUS_VIRGL_PIPE_BIND_VERTEX_BUFFER (1U << 4)
#define NEXUS_VIRGL_FORMAT_R32G32B32_FLOAT 30U
#define NEXUS_VIRGL_TRIANGLE_MAX_DWORDS 512U
#define NEXUS_VIRGL_TRIANGLE_OBJECT_HANDLE_COUNT 7U

struct nexus_virgl_triangle_desc {
    uint32_t render_target_resource_id;
    uint32_t vertex_buffer_resource_id;
    uint32_t width;
    uint32_t height;
    /* surface, vertex shader, fragment shader, vertex elements,
     * rasterizer, blend and depth/stencil/alpha handles, all unique. */
    uint32_t object_handles[NEXUS_VIRGL_TRIANGLE_OBJECT_HANDLE_COUNT];
};

/* Build a fenced-renderer-ready flat-shaded triangle command stream. Vertex
 * coordinates are a fixed clip-space triangle; the fragment color is cyan.
 * Handles are supplied by the caller and must be unique/nonzero.
 */
bool nexus_virgl_encode_triangle(
    uint32_t *stream, size_t stream_capacity_dwords,
    const struct nexus_virgl_triangle_desc *description,
    size_t *stream_dwords);

/*
 * Encode a bounded color-clear stream for one 2D render-target surface.
 * rgba contains the four IEEE-754 binary32 bit patterns in R,G,B,A order.
 * The returned stream is made of little-endian Virgl command dwords.
 */
bool nexus_virgl_encode_clear_rgba32(
    uint32_t *stream, size_t stream_capacity_dwords,
    uint32_t surface_handle, uint32_t resource_id,
    uint32_t format, const uint32_t rgba[4],
    size_t *stream_dwords);

#endif
