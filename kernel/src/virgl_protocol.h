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
#define NEXUS_VIRGL_TEXTURED_QUAD_DRAW_DWORDS 29U
#define NEXUS_VIRGL_PIPE_BUFFER 0U
#define NEXUS_VIRGL_PIPE_BIND_SAMPLER_VIEW (1U << 3)
#define NEXUS_VIRGL_PIPE_BIND_VERTEX_BUFFER (1U << 4)

/* Gallium constants encoded by the Virgl wire protocol. */
#define NEXUS_VIRGL_PIPE_TEXTURE_2D 2U
#define NEXUS_VIRGL_PIPE_BIND_RENDER_TARGET (1U << 1)
#define NEXUS_VIRGL_PIPE_CLEAR_COLOR0 (1U << 2)

/*
 * Encode a bounded color-clear stream for one 2D render-target surface.
 * rgba contains the four IEEE-754 binary32 bit patterns in R,G,B,A order.
 * The returned stream is made of little-endian Virgl command dwords.
 */
/* Encode a full-screen, textured two-triangle quad. The source texture is
 * sampled by a TGSI fragment shader and rasterized into target_resource_id.
 * vertex_buffer_id must already contain six xyzuv vertices in the order
 * documented by the implementation. */
bool nexus_virgl_encode_textured_quad(
    uint32_t *stream, size_t stream_capacity_dwords,
    uint32_t surface_handle, uint32_t target_resource_id,
    uint32_t vertex_buffer_id, uint32_t texture_resource_id,
    uint32_t width, uint32_t height, size_t *stream_dwords);

/* Encode a frame-only draw using the shader, sampler, surface and pipeline
 * objects created by the one-time textured_quad stream above. This stream
 * deliberately contains no CREATE_OBJECT commands, so it can be submitted
 * repeatedly in the same Virgl context.
 */
bool nexus_virgl_encode_textured_quad_frame(
    uint32_t *stream, size_t stream_capacity_dwords,
    uint32_t surface_handle, uint32_t vertex_buffer_id,
    uint32_t width, uint32_t height, size_t *stream_dwords);

bool nexus_virgl_encode_clear_rgba32(
    uint32_t *stream, size_t stream_capacity_dwords,
    uint32_t surface_handle, uint32_t resource_id,
    uint32_t format, const uint32_t rgba[4],
    size_t *stream_dwords);

#endif
