#include "virgl_protocol.h"

static uint32_t command_header(uint8_t command, uint8_t object,
                               uint16_t payload_dwords) {
    return (uint32_t)command |
           ((uint32_t)object << 8) |
           ((uint32_t)payload_dwords << 16);
}


/* Bounded builder for the Virgl/Gallium command stream. */
struct virgl_builder {
    uint32_t *stream;
    size_t capacity;
    size_t count;
    bool failed;
};

static bool virgl_push(struct virgl_builder *builder, uint32_t value) {
    if (builder == NULL || builder->stream == NULL ||
        builder->count >= builder->capacity) {
        if (builder != NULL) builder->failed = true;
        return false;
    }
    builder->stream[builder->count++] = value;
    return true;
}

static bool virgl_command(struct virgl_builder *builder,
                          uint8_t command, uint8_t object,
                          uint16_t payload_dwords) {
    const uint32_t header = (uint32_t)command |
        ((uint32_t)object << 8) | ((uint32_t)payload_dwords << 16);
    return virgl_push(builder, header);
}

static bool virgl_bind_object(struct virgl_builder *builder,
                              uint8_t object, uint32_t handle) {
    return virgl_command(builder, 2U, object, 1U) &&
           virgl_push(builder, handle);
}

/* Encode positive integer and half-integer viewport coordinates as
 * IEEE-754 binary32 bits using integer operations only. The kernel is built
 * with SSE disabled, so this protocol encoder must not pass float values
 * through the ABI or use floating-point registers.
 */
static uint32_t virgl_u32_float_bits(uint32_t value) {
    if (value == 0U) return 0U;
    uint32_t exponent = 0U;
    uint32_t scan = value;
    while (scan > 1U) {
        scan >>= 1;
        ++exponent;
    }
    const uint32_t mantissa =
        (value << (23U - exponent)) & 0x007FFFFFU;
    return ((exponent + 127U) << 23) | mantissa;
}

static uint32_t virgl_half_extent_float_bits(uint32_t extent) {
    if (extent == 0U) return 0U;
    return virgl_u32_float_bits(extent) - (1U << 23);
}

#define VIRGL_FLOAT_ZERO 0x00000000U
#define VIRGL_FLOAT_ONE  0x3F800000U

static size_t virgl_string_length(const char *value) {
    size_t length = 0U;
    if (value == NULL) return 0U;
    while (value[length] != '\0') ++length;
    return length;
}

static bool virgl_emit_shader(struct virgl_builder *builder,
                              uint32_t handle, uint32_t shader_type,
                              const char *text) {
    const size_t text_length = virgl_string_length(text);
    if (text_length == 0U || text_length >= 4096U) return false;
    const size_t bytes_with_nul = text_length + 1U;
    const size_t text_dwords = (bytes_with_nul + 3U) / 4U;
    if (text_dwords > UINT16_MAX - 5U) return false;

    if (!virgl_command(builder, 1U, 4U,
                       (uint16_t)(5U + text_dwords)) ||
        !virgl_push(builder, handle) ||
        !virgl_push(builder, shader_type) ||
        !virgl_push(builder, (uint32_t)bytes_with_nul) ||
        !virgl_push(builder, 4096U) || /* bounded host TGSI token budget */
        !virgl_push(builder, 0U))      /* no stream-out outputs */
        return false;

    for (size_t word = 0U; word < text_dwords; ++word) {
        uint32_t packed = 0U;
        for (size_t byte = 0U; byte < 4U; ++byte) {
            const size_t index = word * 4U + byte;
            const uint8_t value = index < text_length
                ? (uint8_t)text[index] : 0U;
            packed |= (uint32_t)value << (byte * 8U);
        }
        if (!virgl_push(builder, packed)) return false;
    }
    return !builder->failed;
}

bool nexus_virgl_encode_textured_quad(
    uint32_t *stream, size_t stream_capacity_dwords,
    uint32_t surface_handle, uint32_t target_resource_id,
    uint32_t vertex_buffer_id, uint32_t texture_resource_id,
    uint32_t width, uint32_t height, size_t *stream_dwords) {
    if (stream == NULL || stream_dwords == NULL ||
        stream_capacity_dwords == 0U ||
        surface_handle == 0U || target_resource_id == 0U ||
        vertex_buffer_id == 0U || texture_resource_id == 0U ||
        width == 0U || height == 0U ||
        width > 16384U || height > 16384U) return false;

    static const char vertex_shader[] =
        "VERT\n"
        "DCL IN[0]\n"
        "DCL IN[1]\n"
        "DCL OUT[0], POSITION\n"
        "DCL OUT[1], GENERIC[0]\n"
        "MOV OUT[0], IN[0]\n"
        "MOV OUT[1], IN[1]\n"
        "END\n";
    static const char fragment_shader[] =
        "FRAG\n"
        "DCL IN[0], GENERIC[0], PERSPECTIVE\n"
        "DCL OUT[0], COLOR\n"
        "DCL SAMP[0]\n"
        "DCL SVIEW[0], 2D, FLOAT\n"
        "TEX OUT[0], IN[0], SAMP[0], 2D\n"
        "END\n";

    /* Virgl object IDs are stable for this single-context compositor. */
    const uint32_t vertex_shader_handle = 11U;
    const uint32_t fragment_shader_handle = 12U;
    const uint32_t vertex_elements_handle = 13U;
    const uint32_t rasterizer_handle = 14U;
    const uint32_t blend_handle = 15U;
    const uint32_t dsa_handle = 16U;
    const uint32_t sampler_view_handle = 20U;
    const uint32_t sampler_state_handle = 21U;

    /* Gallium enum values from virgl_protocol.h / virgl_hw.h. */
    const uint32_t pipe_shader_vertex = 0U;
    const uint32_t pipe_shader_fragment = 1U;
    const uint32_t object_blend = 1U;
    const uint32_t object_rasterizer = 2U;
    const uint32_t object_dsa = 3U;
    const uint32_t object_vertex_elements = 5U;
    const uint32_t object_sampler_view = 6U;
    const uint32_t object_sampler_state = 7U;
    const uint32_t object_surface = 8U;
    const uint32_t format_b8g8r8a8_unorm = 1U;
    const uint32_t format_r32g32b32_float = 30U;
    const uint32_t format_r32g32_float = 29U;
    const uint32_t pipe_prim_triangles = 4U;
    const uint32_t pipe_texture_2d = 2U;
    (void)pipe_texture_2d;

    struct virgl_builder builder = {
        .stream = stream,
        .capacity = stream_capacity_dwords,
        .count = 0U,
        .failed = false
    };

    /* 1. Vertex and fragment shaders, each followed by an explicit bind. */
    if (!virgl_emit_shader(&builder, vertex_shader_handle,
                           pipe_shader_vertex, vertex_shader) ||
        !virgl_command(&builder, 31U, 0U, 2U) ||
        !virgl_push(&builder, vertex_shader_handle) ||
        !virgl_push(&builder, pipe_shader_vertex) ||
        !virgl_emit_shader(&builder, fragment_shader_handle,
                           pipe_shader_fragment, fragment_shader) ||
        !virgl_command(&builder, 31U, 0U, 2U) ||
        !virgl_push(&builder, fragment_shader_handle) ||
        !virgl_push(&builder, pipe_shader_fragment))
        return false;

    /* 2. Create the framebuffer surface over the 3D render target. */
    if (!virgl_command(&builder, 1U, (uint8_t)object_surface, 5U) ||
        !virgl_push(&builder, surface_handle) ||
        !virgl_push(&builder, target_resource_id) ||
        !virgl_push(&builder, format_b8g8r8a8_unorm) ||
        !virgl_push(&builder, 0U) || !virgl_push(&builder, 0U))
        return false;

    /* 3. Vertex elements: xyz at byte 0, uv at byte 12, stride 20. */
    if (!virgl_command(&builder, 1U,
                       (uint8_t)object_vertex_elements, 9U) ||
        !virgl_push(&builder, vertex_elements_handle) ||
        !virgl_push(&builder, 0U) || !virgl_push(&builder, 0U) ||
        !virgl_push(&builder, 0U) ||
        !virgl_push(&builder, format_r32g32b32_float) ||
        !virgl_push(&builder, 12U) || !virgl_push(&builder, 0U) ||
        !virgl_push(&builder, 0U) ||
        !virgl_push(&builder, format_r32g32_float) ||
        !virgl_bind_object(&builder, (uint8_t)object_vertex_elements,
                           vertex_elements_handle))
        return false;

    /* 4. Rasterizer: depth clip + half-pixel centre, no culling. */
    if (!virgl_command(&builder, 1U, (uint8_t)object_rasterizer, 9U) ||
        !virgl_push(&builder, rasterizer_handle) ||
        !virgl_push(&builder, (1U << 1) | (1U << 29)) ||
        !virgl_push(&builder, VIRGL_FLOAT_ONE) ||
        !virgl_push(&builder, 0U) || !virgl_push(&builder, 0U) ||
        !virgl_push(&builder, VIRGL_FLOAT_ONE) ||
        !virgl_push(&builder, VIRGL_FLOAT_ZERO) ||
        !virgl_push(&builder, VIRGL_FLOAT_ZERO) ||
        !virgl_push(&builder, VIRGL_FLOAT_ZERO) ||
        !virgl_bind_object(&builder, (uint8_t)object_rasterizer,
                           rasterizer_handle))
        return false;

    /* 5. Opaque blend state with all colour channels writable. */
    if (!virgl_command(&builder, 1U, (uint8_t)object_blend, 11U) ||
        !virgl_push(&builder, blend_handle) ||
        !virgl_push(&builder, 0U) || !virgl_push(&builder, 0U) ||
        !virgl_push(&builder, 0xFU << 27))
        return false;
    for (size_t i = 0U; i < 7U; ++i)
        if (!virgl_push(&builder, 0U)) return false;
    if (!virgl_bind_object(&builder, (uint8_t)object_blend, blend_handle))
        return false;

    /* 6. Disable depth and alpha tests. */
    if (!virgl_command(&builder, 1U, (uint8_t)object_dsa, 5U) ||
        !virgl_push(&builder, dsa_handle) ||
        !virgl_push(&builder, 0U) || !virgl_push(&builder, 0U) ||
        !virgl_push(&builder, 0U) || !virgl_push(&builder, 0U) ||
        !virgl_bind_object(&builder, (uint8_t)object_dsa, dsa_handle))
        return false;

    /* 7. Sampler view and linear, clamp-to-edge sampler state. */
    const uint32_t identity_swizzle = 0U | (1U << 3) |
                                     (2U << 6) | (3U << 9);
    if (!virgl_command(&builder, 1U, (uint8_t)object_sampler_view, 6U) ||
        !virgl_push(&builder, sampler_view_handle) ||
        !virgl_push(&builder, texture_resource_id) ||
        !virgl_push(&builder, format_b8g8r8a8_unorm) ||
        !virgl_push(&builder, 0U) || !virgl_push(&builder, 0U) ||
        !virgl_push(&builder, identity_swizzle) ||
        !virgl_command(&builder, 1U, (uint8_t)object_sampler_state, 9U) ||
        !virgl_push(&builder, sampler_state_handle))
        return false;
    const uint32_t wrap = 2U;
    const uint32_t linear = 1U;
    const uint32_t mip_none = 2U;
    const uint32_t sampler_s0 =
        wrap | (wrap << 3) | (wrap << 6) |
        (linear << 9) | (mip_none << 11) | (linear << 13);
    if (!virgl_push(&builder, sampler_s0) ||
        !virgl_push(&builder, VIRGL_FLOAT_ZERO) ||
        !virgl_push(&builder, VIRGL_FLOAT_ZERO) ||
        !virgl_push(&builder, VIRGL_FLOAT_ZERO) ||
        !virgl_push(&builder, 0U) || !virgl_push(&builder, 0U) ||
        !virgl_push(&builder, 0U) || !virgl_push(&builder, 0U) ||
        !virgl_command(&builder, 10U, 0U, 3U) ||
        !virgl_push(&builder, pipe_shader_fragment) ||
        !virgl_push(&builder, 0U) ||
        !virgl_push(&builder, sampler_view_handle) ||
        !virgl_command(&builder, 18U, 0U, 3U) ||
        !virgl_push(&builder, pipe_shader_fragment) ||
        !virgl_push(&builder, 0U) ||
        !virgl_push(&builder, sampler_state_handle))
        return false;

    /* 8. Framebuffer state and full-surface viewport. */
    if (!virgl_command(&builder, 5U, 0U, 3U) ||
        !virgl_push(&builder, 1U) || !virgl_push(&builder, 0U) ||
        !virgl_push(&builder, surface_handle) ||
        !virgl_command(&builder, 4U, 0U, 7U) ||
        !virgl_push(&builder, 0U))
        return false;
    const uint32_t half_width_bits =
        virgl_half_extent_float_bits(width);
    const uint32_t half_height_bits =
        virgl_half_extent_float_bits(height);
    if (!virgl_push(&builder, half_width_bits) ||
        !virgl_push(&builder, half_height_bits) ||
        !virgl_push(&builder, 0x3F000000U) ||
        !virgl_push(&builder, half_width_bits) ||
        !virgl_push(&builder, half_height_bits) ||
        !virgl_push(&builder, 0x3F000000U) ||
        !virgl_command(&builder, 6U, 0U, 3U) ||
        !virgl_push(&builder, 20U) || !virgl_push(&builder, 0U) ||
        !virgl_push(&builder, vertex_buffer_id))
        return false;

    /* 9. Two triangles form a full-screen quad (six indexed-off vertices). */
    if (!virgl_command(&builder, 8U, 0U, 12U) ||
        !virgl_push(&builder, 0U) || !virgl_push(&builder, 6U) ||
        !virgl_push(&builder, pipe_prim_triangles) ||
        !virgl_push(&builder, 0U) || !virgl_push(&builder, 1U) ||
        !virgl_push(&builder, 0U) || !virgl_push(&builder, 0U) ||
        !virgl_push(&builder, 0U) || !virgl_push(&builder, 0U) ||
        !virgl_push(&builder, 0U) || !virgl_push(&builder, UINT32_MAX) ||
        !virgl_push(&builder, 0U) || builder.failed)
        return false;

    *stream_dwords = builder.count;
    return true;
}



bool nexus_virgl_encode_textured_quad_frame(
    uint32_t *stream, size_t stream_capacity_dwords,
    uint32_t surface_handle, uint32_t vertex_buffer_id,
    uint32_t width, uint32_t height, size_t *stream_dwords) {
    if (stream == NULL || stream_dwords == NULL ||
        stream_capacity_dwords < NEXUS_VIRGL_TEXTURED_QUAD_DRAW_DWORDS ||
        surface_handle == 0U || vertex_buffer_id == 0U ||
        width == 0U || height == 0U ||
        width > 16384U || height > 16384U) return false;

    struct virgl_builder builder = {
        .stream = stream,
        .capacity = stream_capacity_dwords,
        .count = 0U,
        .failed = false
    };
    const uint32_t half_width_bits =
        virgl_half_extent_float_bits(width);
    const uint32_t half_height_bits =
        virgl_half_extent_float_bits(height);

    /* Rebind the existing surface and viewport, then the existing vertex
     * buffer, and submit the same full-screen two-triangle draw. Shaders,
     * sampler objects/views, rasterizer, blend, DSA and vertex elements stay
     * bound in the persistent context from the first setup submission.
     */
    if (!virgl_command(&builder, 5U, 0U, 3U) ||
        !virgl_push(&builder, 1U) ||
        !virgl_push(&builder, 0U) ||
        !virgl_push(&builder, surface_handle) ||
        !virgl_command(&builder, 4U, 0U, 7U) ||
        !virgl_push(&builder, 0U) ||
        !virgl_push(&builder, half_width_bits) ||
        !virgl_push(&builder, half_height_bits) ||
        !virgl_push(&builder, 0x3F000000U) ||
        !virgl_push(&builder, half_width_bits) ||
        !virgl_push(&builder, half_height_bits) ||
        !virgl_push(&builder, 0x3F000000U) ||
        !virgl_command(&builder, 6U, 0U, 3U) ||
        !virgl_push(&builder, 20U) ||
        !virgl_push(&builder, 0U) ||
        !virgl_push(&builder, vertex_buffer_id) ||
        !virgl_command(&builder, 8U, 0U, 12U) ||
        !virgl_push(&builder, 0U) ||
        !virgl_push(&builder, 6U) ||
        !virgl_push(&builder, 4U) ||
        !virgl_push(&builder, 0U) ||
        !virgl_push(&builder, 1U) ||
        !virgl_push(&builder, 0U) ||
        !virgl_push(&builder, 0U) ||
        !virgl_push(&builder, 0U) ||
        !virgl_push(&builder, 0U) ||
        !virgl_push(&builder, 0U) ||
        !virgl_push(&builder, UINT32_MAX) ||
        !virgl_push(&builder, 0U) ||
        builder.failed)
        return false;

    if (builder.count != NEXUS_VIRGL_TEXTURED_QUAD_DRAW_DWORDS)
        return false;
    *stream_dwords = builder.count;
    return true;
}

bool nexus_virgl_encode_clear_rgba32(
    uint32_t *stream, size_t stream_capacity_dwords,
    uint32_t surface_handle, uint32_t resource_id,
    uint32_t format, const uint32_t rgba[4],
    size_t *stream_dwords) {
    if (stream == NULL || rgba == NULL || stream_dwords == NULL ||
        stream_capacity_dwords < NEXUS_VIRGL_CLEAR_SEQUENCE_DWORDS ||
        surface_handle == 0U || resource_id == 0U) return false;

    size_t cursor = 0U;

    /* Create a surface object over the previously-created 3D resource. */
    stream[cursor++] = command_header(
        NEXUS_VIRGL_CMD_CREATE_OBJECT, NEXUS_VIRGL_SURFACE_OBJECT,
        NEXUS_VIRGL_SURFACE_PAYLOAD_DWORDS);
    stream[cursor++] = surface_handle;
    stream[cursor++] = resource_id;
    stream[cursor++] = format;
    stream[cursor++] = 0U; /* mip level */
    stream[cursor++] = 0U; /* first_layer | (last_layer << 16) */

    /* Bind one color surface and no depth/stencil surface. */
    stream[cursor++] = command_header(
        NEXUS_VIRGL_CMD_SET_FRAMEBUFFER_STATE, 0U,
        NEXUS_VIRGL_FRAMEBUFFER_ONE_COLOR_DWORDS);
    stream[cursor++] = 1U;
    stream[cursor++] = 0U;
    stream[cursor++] = surface_handle;

    /* Clear COLOR0 to the requested binary32 RGBA values. */
    stream[cursor++] = command_header(
        NEXUS_VIRGL_CMD_CLEAR, 0U,
        NEXUS_VIRGL_CLEAR_PAYLOAD_DWORDS);
    stream[cursor++] = NEXUS_VIRGL_PIPE_CLEAR_COLOR0;
    stream[cursor++] = rgba[0];
    stream[cursor++] = rgba[1];
    stream[cursor++] = rgba[2];
    stream[cursor++] = rgba[3];
    stream[cursor++] = 0U;          /* low dword of double 1.0 depth */
    stream[cursor++] = 0x3FF00000U; /* high dword of double 1.0 depth */
    stream[cursor++] = 0U;          /* stencil */

    /* Unbind before destroying the temporary surface object. */
    stream[cursor++] = command_header(
        NEXUS_VIRGL_CMD_SET_FRAMEBUFFER_STATE, 0U,
        NEXUS_VIRGL_FRAMEBUFFER_EMPTY_DWORDS);
    stream[cursor++] = 0U;
    stream[cursor++] = 0U;

    stream[cursor++] = command_header(
        NEXUS_VIRGL_CMD_DESTROY_OBJECT, NEXUS_VIRGL_SURFACE_OBJECT,
        NEXUS_VIRGL_DESTROY_PAYLOAD_DWORDS);
    stream[cursor++] = surface_handle;

    if (cursor != NEXUS_VIRGL_CLEAR_SEQUENCE_DWORDS) return false;
    *stream_dwords = cursor;
    return true;
}
