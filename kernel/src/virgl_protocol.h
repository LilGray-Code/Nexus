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
#define NEXUS_VIRGL_FORMAT_B8G8R8A8_UNORM 1U
#define NEXUS_VIRGL_PIPE_BIND_RENDER_TARGET (1U << 1)
#define NEXUS_VIRGL_PIPE_CLEAR_COLOR0 (1U << 2)

/* Minimal Gallium draw pipeline values used by the bounded triangle test. */
#define NEXUS_VIRGL_PIPE_BUFFER 0U
#define NEXUS_VIRGL_PIPE_BIND_VERTEX_BUFFER (1U << 4)
#define NEXUS_VIRGL_PIPE_BIND_INDEX_BUFFER (1U << 5)
#define NEXUS_VIRGL_FORMAT_R32_FLOAT 28U
#define NEXUS_VIRGL_FORMAT_R32G32_FLOAT 29U
#define NEXUS_VIRGL_FORMAT_R32G32B32_FLOAT 30U
#define NEXUS_VIRGL_FORMAT_R32G32B32A32_FLOAT 31U
#define NEXUS_VIRGL_PIPE_PRIM_TRIANGLES 4U
#define NEXUS_VIRGL_CMD_BIND_OBJECT 2U
#define NEXUS_VIRGL_CMD_SET_VIEWPORT_STATE 4U
#define NEXUS_VIRGL_CMD_SET_VERTEX_BUFFERS 6U
#define NEXUS_VIRGL_CMD_SET_CONSTANT_BUFFER 12U
#define NEXUS_VIRGL_CMD_SET_INDEX_BUFFER 11U
#define NEXUS_VIRGL_CMD_DRAW_VBO 8U
#define NEXUS_VIRGL_CMD_BIND_SHADER 31U
#define NEXUS_VIRGL_CMD_DESTROY_OBJECT 3U
#define NEXUS_VIRGL_OBJECT_BLEND 1U
#define NEXUS_VIRGL_OBJECT_RASTERIZER 2U
#define NEXUS_VIRGL_OBJECT_DSA 3U
#define NEXUS_VIRGL_OBJECT_SHADER 4U
#define NEXUS_VIRGL_OBJECT_VERTEX_ELEMENTS 5U
#define NEXUS_VIRGL_OBJECT_SURFACE 8U
#define NEXUS_VIRGL_TRIANGLE_VERTEX_BYTES 36U
#define NEXUS_VIRGL_MAX_VERTEX_ELEMENTS 8U
#define NEXUS_VIRGL_TRIANGLE_CLEANUP_DWORDS 32U
#define NEXUS_VIRGL_INDEXED_TRIANGLE_EXTRA_DWORDS 6U
#define NEXUS_VIRGL_MAX_SHADER_TEXT_BYTES 4096U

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

/* Copy a B,G,R,A 8-bit host readback into canonical R,G,B,A pixels. */
bool nexus_virgl_convert_bgra8_to_rgba8(
    const volatile uint8_t *source, size_t source_stride,
    uint32_t width, uint32_t height,
    uint8_t *destination, size_t destination_capacity);

/*
 * One interleaved attribute in a tracked Virgl vertex buffer. The initial
 * layout implementation supports non-instanced attributes in buffer slot 0
 * using R32_FLOAT, R32G32_FLOAT, R32G32B32_FLOAT and R32G32B32A32_FLOAT.
 */
struct nexus_virgl_vertex_element {
    uint32_t src_offset;
    uint32_t instance_divisor;
    uint32_t vertex_buffer_index;
    uint32_t src_format;
};

/*
 * Generic bounded triangle-list encoder for an interleaved vertex buffer.
 * Elements are matched to TGSI shader inputs by declaration/order. The
 * caller is responsible for using a shader whose inputs match that layout.
 */
bool nexus_virgl_encode_triangles_tgsi_layout_rgba32(
    uint32_t *stream, size_t stream_capacity_dwords,
    uint32_t target_resource_id, uint32_t vertex_resource_id,
    uint32_t vertex_count, uint32_t vertex_stride,
    const struct nexus_virgl_vertex_element *elements,
    uint32_t element_count, uint32_t width, uint32_t height,
    const char *vertex_shader_tgsi, const char *fragment_shader_tgsi,
    const uint32_t fragment_rgba[4], size_t *stream_dwords);

/*
 * Encode a bounded Virgl/Gallium draw of one opaque-red triangle.
 * The target resource must be a 2D B8G8R8A8 render target and the vertex
 * resource a PIPE_BUFFER containing three tightly-packed float3 positions.
 */
/*
 * Encode a triangle-list pipeline using caller-supplied Virgl TGSI text.
 * The fragment constant buffer is four IEEE-754 binary32 RGBA bit patterns.
 * Only one tightly-packed float3 vertex element is bound; custom shaders must
 * use that input layout and the caller-provided constant at CONST[0] if needed.
 * Each shader string is bounded to NEXUS_VIRGL_MAX_SHADER_TEXT_BYTES.
 */
bool nexus_virgl_encode_triangles_tgsi_rgba32(
    uint32_t *stream, size_t stream_capacity_dwords,
    uint32_t target_resource_id, uint32_t vertex_resource_id,
    uint32_t vertex_count, uint32_t width, uint32_t height,
    const char *vertex_shader_tgsi, const char *fragment_shader_tgsi,
    const uint32_t fragment_rgba[4], size_t *stream_dwords);
bool nexus_virgl_encode_triangles_rgba32(
    uint32_t *stream, size_t stream_capacity_dwords,
    uint32_t target_resource_id, uint32_t vertex_resource_id,
    uint32_t vertex_count, uint32_t width, uint32_t height,
    const uint32_t rgba[4], size_t *stream_dwords);
bool nexus_virgl_encode_triangle_rgba32(
    uint32_t *stream, size_t stream_capacity_dwords,
    uint32_t target_resource_id, uint32_t vertex_resource_id,
    uint32_t width, uint32_t height, const uint32_t rgba[4],
    size_t *stream_dwords);
bool nexus_virgl_encode_triangle_red(
    uint32_t *stream, size_t stream_capacity_dwords,
    uint32_t target_resource_id, uint32_t vertex_resource_id,
    uint32_t width, uint32_t height, size_t *stream_dwords);
/*
 * Encode an indexed triangle-list draw. index_size is 2 or 4 bytes and
 * index_offset must be aligned to it. The caller validates the actual index
 * contents against its vertex buffer before submitting this command stream.
 */
bool nexus_virgl_encode_indexed_triangles_rgba32(
    uint32_t *stream, size_t stream_capacity_dwords,
    uint32_t target_resource_id, uint32_t vertex_resource_id,
    uint32_t index_resource_id, uint32_t index_count,
    uint32_t index_size, uint32_t index_offset,
    uint32_t maximum_index, uint32_t width, uint32_t height,
    const uint32_t rgba[4],
    size_t *stream_dwords);
/*
 * Indexed variant of the interleaved TGSI layout encoder. It binds and
 * clears a validated PIPE_BUFFER index resource around DRAW_VBO.
 */
bool nexus_virgl_encode_indexed_triangles_tgsi_layout_rgba32(
    uint32_t *stream, size_t stream_capacity_dwords,
    uint32_t target_resource_id, uint32_t vertex_resource_id,
    uint32_t index_resource_id, uint32_t index_count,
    uint32_t index_size, uint32_t index_offset,
    uint32_t maximum_index, uint32_t vertex_stride,
    const struct nexus_virgl_vertex_element *elements,
    uint32_t element_count, uint32_t width, uint32_t height,
    const char *vertex_shader_tgsi, const char *fragment_shader_tgsi,
    const uint32_t fragment_rgba[4], size_t *stream_dwords);

#endif
