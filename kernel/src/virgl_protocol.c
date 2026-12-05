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

/*
 * Encode value / 2 as an IEEE-754 binary32 value using integer arithmetic.
 * The freestanding kernel disables SSE, so command construction must not
 * rely on the floating-point calling convention or emit FP instructions.
 */
static uint32_t virgl_half_integer_bits(uint32_t value) {
    if (value == 0U) return 0U;
    uint32_t exponent = 0U;
    for (uint32_t scan = value; scan > 1U; scan >>= 1U)
        ++exponent;
    const uint32_t leading_bit = 1U << exponent;
    const uint32_t fraction = (uint32_t)(
        ((uint64_t)(value - leading_bit) << 23) / leading_bit);
    return ((exponent + 126U) << 23) | fraction;
}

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

bool nexus_virgl_encode_textured_quad_vertices(
    uint32_t *vertices, size_t vertex_capacity_dwords,
    uint32_t width, uint32_t height) {
    if (vertices == NULL || vertex_capacity_dwords < 30U ||
        width == 0U || height == 0U ||
        width > 16384U || height > 16384U)
        return false;

    /* The host exposes this sampler view as a GL_TEXTURE_2D. Its sampling
     * coordinates are normalized, so the quad spans [0,1] on both axes.
     */
    const uint32_t u_max = 0x3F800000U;
    const uint32_t v_max = 0x3F800000U;
    static const uint32_t clip = 0x3F800000U;
    static const uint32_t neg_clip = 0xBF800000U;
    const uint32_t data[30] = {
        neg_clip, neg_clip, 0U, 0U, v_max,
        clip,     neg_clip, 0U, u_max, v_max,
        clip,     clip,     0U, u_max, 0U,
        neg_clip, neg_clip, 0U, 0U, v_max,
        clip,     clip,     0U, u_max, 0U,
        neg_clip, clip,     0U, 0U, 0U
    };
    for (size_t i = 0U; i < 30U; ++i) vertices[i] = data[i];
    return true;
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
    const uint32_t sampler_view_format =
        format_b8g8r8a8_unorm | (pipe_texture_2d << 24);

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
        !virgl_push(&builder, 0x3F800000U) ||
        !virgl_push(&builder, 0U) || !virgl_push(&builder, 0U) ||
        !virgl_push(&builder, 0x3F800000U) ||
        !virgl_push(&builder, 0U) ||
        !virgl_push(&builder, 0U) ||
        !virgl_push(&builder, 0U) ||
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
        !virgl_push(&builder, sampler_view_format) ||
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
        !virgl_push(&builder, 0U) ||
        !virgl_push(&builder, 0U) ||
        !virgl_push(&builder, 0U) ||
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
    const uint32_t half_width_bits = virgl_half_integer_bits(width);
    const uint32_t half_height_bits = virgl_half_integer_bits(height);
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
        !virgl_push(&builder, 0U) || !virgl_push(&builder, 5U) ||
        !virgl_push(&builder, 0U) || builder.failed)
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

bool nexus_virgl_encode_color_mesh(
    uint32_t *stream, size_t stream_capacity_dwords,
    uint32_t color_resource_id, uint32_t depth_resource_id,
    uint32_t vertex_buffer_resource_id,
    uint32_t width, uint32_t height, uint32_t vertex_count,
    const uint32_t clear_rgba[4], size_t *stream_dwords) {
    if (stream == NULL || clear_rgba == NULL || stream_dwords == NULL ||
        stream_capacity_dwords == 0U ||
        color_resource_id == 0U || depth_resource_id == 0U ||
        vertex_buffer_resource_id == 0U ||
        color_resource_id == depth_resource_id ||
        color_resource_id == vertex_buffer_resource_id ||
        depth_resource_id == vertex_buffer_resource_id ||
        width == 0U || height == 0U ||
        width > 16384U || height > 16384U ||
        vertex_count < 3U ||
        vertex_count > NEXUS_VIRGL_COLOR_MESH_MAX_VERTICES ||
        (vertex_count % 3U) != 0U)
        return false;

    static const char vertex_shader[] =
        "VERT\nDCL IN[0]\nDCL IN[1]\n"
        "DCL OUT[0], POSITION\nDCL OUT[1], COLOR\n"
        "MOV OUT[0], IN[0]\nMOV OUT[1], IN[1]\nEND\n";
    static const char fragment_shader[] =
        "FRAG\nDCL IN[0], COLOR, LINEAR\n"
        "DCL OUT[0], COLOR\nMOV OUT[0], IN[0]\nEND\n";

    const uint32_t vs = 31U, fs = 32U, ve = 33U, rs = 34U;
    const uint32_t blend = 35U, dsa = 36U, color_surface = 37U;
    const uint32_t depth_surface = 38U;
    const uint32_t shader_vertex = 0U, shader_fragment = 1U;
    const uint32_t object_blend = 1U, object_rasterizer = 2U;
    const uint32_t object_dsa = 3U, object_vertex_elements = 5U;
    const uint32_t object_surface = 8U;
    const uint32_t depth_state =
        1U | (1U << 1) | (NEXUS_VIRGL_PIPE_FUNC_LEQUAL << 2);
    struct virgl_builder b = {
        .stream = stream, .capacity = stream_capacity_dwords,
        .count = 0U, .failed = false
    };

    if (!virgl_emit_shader(&b, vs, shader_vertex, vertex_shader) ||
        !virgl_command(&b, 31U, 0U, 2U) ||
        !virgl_push(&b, vs) || !virgl_push(&b, shader_vertex) ||
        !virgl_emit_shader(&b, fs, shader_fragment, fragment_shader) ||
        !virgl_command(&b, 31U, 0U, 2U) ||
        !virgl_push(&b, fs) || !virgl_push(&b, shader_fragment))
        return false;

    if (!virgl_command(&b, 1U, (uint8_t)object_surface, 5U) ||
        !virgl_push(&b, color_surface) || !virgl_push(&b, color_resource_id) ||
        !virgl_push(&b, NEXUS_VIRGL_FORMAT_B8G8R8A8_UNORM) ||
        !virgl_push(&b, 0U) || !virgl_push(&b, 0U) ||
        !virgl_command(&b, 1U, (uint8_t)object_surface, 5U) ||
        !virgl_push(&b, depth_surface) || !virgl_push(&b, depth_resource_id) ||
        !virgl_push(&b, NEXUS_VIRGL_FORMAT_Z32_FLOAT) ||
        !virgl_push(&b, 0U) || !virgl_push(&b, 0U))
        return false;

    if (!virgl_command(&b, 1U, (uint8_t)object_vertex_elements, 9U) ||
        !virgl_push(&b, ve) ||
        !virgl_push(&b, 0U) || !virgl_push(&b, 0U) || !virgl_push(&b, 0U) ||
        !virgl_push(&b, NEXUS_VIRGL_FORMAT_R32G32B32A32_FLOAT) ||
        !virgl_push(&b, 16U) || !virgl_push(&b, 0U) || !virgl_push(&b, 0U) ||
        !virgl_push(&b, NEXUS_VIRGL_FORMAT_R8G8B8A8_UNORM) ||
        !virgl_bind_object(&b, (uint8_t)object_vertex_elements, ve))
        return false;

    if (!virgl_command(&b, 1U, (uint8_t)object_rasterizer, 9U) ||
        !virgl_push(&b, rs) ||
        !virgl_push(&b, (1U << 1) | (1U << 29)) ||
        !virgl_push(&b, 0x3F800000U) ||
        !virgl_push(&b, 0U) || !virgl_push(&b, 0U) ||
        !virgl_push(&b, 0x3F800000U) ||
        !virgl_push(&b, 0U) || !virgl_push(&b, 0U) ||
        !virgl_push(&b, 0U) ||
        !virgl_bind_object(&b, (uint8_t)object_rasterizer, rs))
        return false;

    if (!virgl_command(&b, 1U, (uint8_t)object_blend, 11U) ||
        !virgl_push(&b, blend) ||
        !virgl_push(&b, 0U) || !virgl_push(&b, 0U) ||
        !virgl_push(&b, 0xFU << 27))
        return false;
    for (size_t i = 0U; i < 7U; ++i)
        if (!virgl_push(&b, 0U)) return false;
    if (!virgl_bind_object(&b, (uint8_t)object_blend, blend) ||
        !virgl_command(&b, 1U, (uint8_t)object_dsa, 5U) ||
        !virgl_push(&b, dsa) || !virgl_push(&b, depth_state) ||
        !virgl_push(&b, 0U) || !virgl_push(&b, 0U) ||
        !virgl_push(&b, 0U) ||
        !virgl_bind_object(&b, (uint8_t)object_dsa, dsa))
        return false;

    if (!virgl_command(&b, 5U, 0U, 3U) ||
        !virgl_push(&b, 1U) || !virgl_push(&b, depth_surface) ||
        !virgl_push(&b, color_surface) ||
        !virgl_command(&b, 7U, 0U, 8U) ||
        !virgl_push(&b, NEXUS_VIRGL_PIPE_CLEAR_COLOR0 |
                         NEXUS_VIRGL_PIPE_CLEAR_DEPTH) ||
        !virgl_push(&b, clear_rgba[0]) || !virgl_push(&b, clear_rgba[1]) ||
        !virgl_push(&b, clear_rgba[2]) || !virgl_push(&b, clear_rgba[3]) ||
        !virgl_push(&b, 0U) || !virgl_push(&b, 0x3FF00000U) ||
        !virgl_push(&b, 0U))
        return false;

    if (!virgl_command(&b, 4U, 0U, 7U) ||
        !virgl_push(&b, 0U) ||
        !virgl_push(&b, virgl_half_integer_bits(width)) ||
        !virgl_push(&b, virgl_half_integer_bits(height)) ||
        !virgl_push(&b, 0x3F000000U) ||
        !virgl_push(&b, virgl_half_integer_bits(width)) ||
        !virgl_push(&b, virgl_half_integer_bits(height)) ||
        !virgl_push(&b, 0x3F000000U) ||
        !virgl_command(&b, 6U, 0U, 3U) ||
        !virgl_push(&b, (uint32_t)sizeof(struct nexus_virgl_color_vertex)) ||
        !virgl_push(&b, 0U) || !virgl_push(&b, vertex_buffer_resource_id))
        return false;

    if (!virgl_command(&b, 8U, 0U, 12U) ||
        !virgl_push(&b, 0U) || !virgl_push(&b, vertex_count) ||
        !virgl_push(&b, 4U) || !virgl_push(&b, 0U) ||
        !virgl_push(&b, 1U) || !virgl_push(&b, 0U) ||
        !virgl_push(&b, 0U) || !virgl_push(&b, 0U) ||
        !virgl_push(&b, 0U) || !virgl_push(&b, 0U) ||
        !virgl_push(&b, vertex_count - 1U) || !virgl_push(&b, 0U))
        return false;

    if (!virgl_command(&b, 5U, 0U, 2U) ||
        !virgl_push(&b, 0U) || !virgl_push(&b, 0U) ||
        !virgl_bind_object(&b, (uint8_t)object_vertex_elements, 0U) ||
        !virgl_bind_object(&b, (uint8_t)object_rasterizer, 0U) ||
        !virgl_bind_object(&b, (uint8_t)object_blend, 0U) ||
        !virgl_bind_object(&b, (uint8_t)object_dsa, 0U) ||
        !virgl_command(&b, 31U, 0U, 2U) ||
        !virgl_push(&b, 0U) || !virgl_push(&b, shader_vertex) ||
        !virgl_command(&b, 31U, 0U, 2U) ||
        !virgl_push(&b, 0U) || !virgl_push(&b, shader_fragment) ||
        !virgl_command(&b, 3U, (uint8_t)object_surface, 1U) ||
        !virgl_push(&b, depth_surface) ||
        !virgl_command(&b, 3U, (uint8_t)object_surface, 1U) ||
        !virgl_push(&b, color_surface) ||
        !virgl_command(&b, 3U, (uint8_t)object_vertex_elements, 1U) ||
        !virgl_push(&b, ve) ||
        !virgl_command(&b, 3U, (uint8_t)object_rasterizer, 1U) ||
        !virgl_push(&b, rs) ||
        !virgl_command(&b, 3U, (uint8_t)object_blend, 1U) ||
        !virgl_push(&b, blend) ||
        !virgl_command(&b, 3U, (uint8_t)object_dsa, 1U) ||
        !virgl_push(&b, dsa) ||
        !virgl_command(&b, 3U, 4U, 1U) || !virgl_push(&b, vs) ||
        !virgl_command(&b, 3U, 4U, 1U) || !virgl_push(&b, fs) || b.failed)
        return false;
    *stream_dwords = b.count;
    return true;
}

static uint64_t virgl_rect_area(const struct nexus_virgl_rect *rect) {
    return (uint64_t)rect->width * rect->height;
}

static bool virgl_rect_mergeable(const struct nexus_virgl_rect *a,
                                 const struct nexus_virgl_rect *b,
                                 struct nexus_virgl_rect *merged) {
    const uint64_t ar = (uint64_t)a->x + a->width;
    const uint64_t ab = (uint64_t)a->y + a->height;
    const uint64_t br = (uint64_t)b->x + b->width;
    const uint64_t bb = (uint64_t)b->y + b->height;
    const uint32_t left = a->x < b->x ? a->x : b->x;
    const uint32_t top = a->y < b->y ? a->y : b->y;
    const uint64_t right = ar > br ? ar : br;
    const uint64_t bottom = ab > bb ? ab : bb;
    const uint64_t width = right - left;
    const uint64_t height = bottom - top;
    const uint64_t union_area = width * height;
    const uint64_t input_area = virgl_rect_area(a) + virgl_rect_area(b);
    if (union_area * 100U > input_area * 125U) return false;
    merged->x = left;
    merged->y = top;
    merged->width = (uint32_t)width;
    merged->height = (uint32_t)height;
    return true;
}

bool nexus_virgl_plan_damage_uploads(
    const struct nexus_virgl_rect *input, size_t input_count,
    uint32_t screen_width, uint32_t screen_height,
    struct nexus_virgl_rect *output, size_t output_capacity,
    size_t *output_count, bool *full_frame) {
    if (output_count == NULL || full_frame == NULL ||
        screen_width == 0U || screen_height == 0U ||
        screen_width > 16384U || screen_height > 16384U ||
        input_count > NEXUS_VIRGL_DAMAGE_MAX_REGIONS ||
        (input_count != 0U && input == NULL) ||
        (output_capacity != 0U && output == NULL))
        return false;

    *output_count = 0U;
    *full_frame = false;
    if (input_count == 0U) return true;

    struct nexus_virgl_rect work[NEXUS_VIRGL_DAMAGE_MAX_REGIONS];
    size_t work_count = 0U;
    for (size_t i = 0U; i < input_count; ++i) {
        uint64_t x = input[i].x;
        uint64_t y = input[i].y;
        uint64_t width = input[i].width;
        uint64_t height = input[i].height;
        if (width == 0U || height == 0U ||
            x >= screen_width || y >= screen_height)
            continue;
        if (width > (uint64_t)screen_width - x)
            width = (uint64_t)screen_width - x;
        if (height > (uint64_t)screen_height - y)
            height = (uint64_t)screen_height - y;
        if (width == 0U || height == 0U) continue;
        work[work_count++] = (struct nexus_virgl_rect){
            (uint32_t)x, (uint32_t)y, (uint32_t)width, (uint32_t)height
        };
    }
    if (work_count == 0U) return true;

    bool merged_any = true;
    while (merged_any) {
        merged_any = false;
        for (size_t i = 0U; i < work_count && !merged_any; ++i) {
            for (size_t j = i + 1U; j < work_count; ++j) {
                struct nexus_virgl_rect merged;
                if (!virgl_rect_mergeable(&work[i], &work[j], &merged))
                    continue;
                work[i] = merged;
                for (size_t k = j + 1U; k < work_count; ++k)
                    work[k - 1U] = work[k];
                --work_count;
                merged_any = true;
                break;
            }
        }
    }

    uint64_t uploaded_area = 0U;
    for (size_t i = 0U; i < work_count; ++i)
        uploaded_area += virgl_rect_area(&work[i]);
    const uint64_t screen_area =
        (uint64_t)screen_width * screen_height;
    const bool full =
        work_count >= NEXUS_VIRGL_DAMAGE_FULL_FRAME_REGION_THRESHOLD ||
        uploaded_area * 100U >=
            screen_area * NEXUS_VIRGL_DAMAGE_FULL_FRAME_AREA_PERCENT;

    if (full) {
        if (output_capacity < 1U || output == NULL) return false;
        output[0] = (struct nexus_virgl_rect){
            0U, 0U, screen_width, screen_height
        };
        *output_count = 1U;
        *full_frame = true;
        return true;
    }
    if (work_count > output_capacity || output == NULL) return false;
    for (size_t i = 0U; i < work_count; ++i) output[i] = work[i];
    *output_count = work_count;
    return true;
}

bool nexus_virgl_encode_textured_mesh(
    uint32_t *stream, size_t stream_capacity_dwords,
    uint32_t color_resource_id, uint32_t depth_resource_id,
    uint32_t vertex_buffer_resource_id, uint32_t texture_resource_id,
    uint32_t width, uint32_t height, uint32_t vertex_count,
    const uint32_t clear_rgba[4], size_t *stream_dwords) {
    if (stream == NULL || clear_rgba == NULL || stream_dwords == NULL ||
        stream_capacity_dwords == 0U ||
        color_resource_id == 0U || depth_resource_id == 0U ||
        vertex_buffer_resource_id == 0U || texture_resource_id == 0U ||
        color_resource_id == depth_resource_id ||
        color_resource_id == vertex_buffer_resource_id ||
        color_resource_id == texture_resource_id ||
        depth_resource_id == vertex_buffer_resource_id ||
        depth_resource_id == texture_resource_id ||
        vertex_buffer_resource_id == texture_resource_id ||
        width == 0U || height == 0U ||
        width > 16384U || height > 16384U ||
        vertex_count < 3U ||
        vertex_count > NEXUS_VIRGL_COLOR_MESH_MAX_VERTICES ||
        (vertex_count % 3U) != 0U)
        return false;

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

    const uint32_t vs = 41U, fs = 42U, ve = 43U, rs = 44U;
    const uint32_t blend = 45U, dsa = 46U, sampler_view = 47U;
    const uint32_t sampler_state = 48U, color_surface = 49U;
    const uint32_t depth_surface = 50U;
    const uint32_t shader_vertex = 0U, shader_fragment = 1U;
    const uint32_t object_blend = 1U, object_rasterizer = 2U;
    const uint32_t object_dsa = 3U, object_vertex_elements = 5U;
    const uint32_t object_sampler_view = 6U, object_sampler_state = 7U;
    const uint32_t object_surface = 8U;
    const uint32_t identity_swizzle =
        0U | (1U << 3) | (2U << 6) | (3U << 9);
    const uint32_t sampler_view_format =
        NEXUS_VIRGL_FORMAT_B8G8R8A8_UNORM |
        (NEXUS_VIRGL_PIPE_TEXTURE_2D << 24);
    const uint32_t sampler_wrap = 2U;
    const uint32_t sampler_linear = 1U;
    const uint32_t sampler_mip_none = 2U;
    const uint32_t sampler_words =
        sampler_wrap | (sampler_wrap << 3) | (sampler_wrap << 6) |
        (sampler_linear << 9) | (sampler_mip_none << 11) |
        (sampler_linear << 13);
    const uint32_t depth_state =
        1U | (1U << 1) | (NEXUS_VIRGL_PIPE_FUNC_LEQUAL << 2);
    struct virgl_builder b = {
        .stream = stream, .capacity = stream_capacity_dwords,
        .count = 0U, .failed = false
    };

    if (!virgl_emit_shader(&b, vs, shader_vertex, vertex_shader) ||
        !virgl_command(&b, 31U, 0U, 2U) ||
        !virgl_push(&b, vs) || !virgl_push(&b, shader_vertex) ||
        !virgl_emit_shader(&b, fs, shader_fragment, fragment_shader) ||
        !virgl_command(&b, 31U, 0U, 2U) ||
        !virgl_push(&b, fs) || !virgl_push(&b, shader_fragment))
        return false;

    if (!virgl_command(&b, 1U, (uint8_t)object_surface, 5U) ||
        !virgl_push(&b, color_surface) ||
        !virgl_push(&b, color_resource_id) ||
        !virgl_push(&b, NEXUS_VIRGL_FORMAT_B8G8R8A8_UNORM) ||
        !virgl_push(&b, 0U) || !virgl_push(&b, 0U) ||
        !virgl_command(&b, 1U, (uint8_t)object_surface, 5U) ||
        !virgl_push(&b, depth_surface) ||
        !virgl_push(&b, depth_resource_id) ||
        !virgl_push(&b, NEXUS_VIRGL_FORMAT_Z32_FLOAT) ||
        !virgl_push(&b, 0U) || !virgl_push(&b, 0U))
        return false;

    /* POSITION float3 at byte 0, TEXCOORD float2 at byte 12, stride 20. */
    if (!virgl_command(&b, 1U, (uint8_t)object_vertex_elements, 9U) ||
        !virgl_push(&b, ve) ||
        !virgl_push(&b, 0U) || !virgl_push(&b, 0U) ||
        !virgl_push(&b, 0U) ||
        !virgl_push(&b, NEXUS_VIRGL_FORMAT_R32G32B32_FLOAT) ||
        !virgl_push(&b, 12U) || !virgl_push(&b, 0U) ||
        !virgl_push(&b, 0U) ||
        !virgl_push(&b, NEXUS_VIRGL_FORMAT_R32G32_FLOAT) ||
        !virgl_bind_object(&b, (uint8_t)object_vertex_elements, ve))
        return false;

    if (!virgl_command(&b, 1U, (uint8_t)object_rasterizer, 9U) ||
        !virgl_push(&b, rs) ||
        !virgl_push(&b, (1U << 1) | (1U << 29)) ||
        !virgl_push(&b, 0x3F800000U) ||
        !virgl_push(&b, 0U) || !virgl_push(&b, 0U) ||
        !virgl_push(&b, 0x3F800000U) ||
        !virgl_push(&b, 0U) || !virgl_push(&b, 0U) ||
        !virgl_push(&b, 0U) ||
        !virgl_bind_object(&b, (uint8_t)object_rasterizer, rs))
        return false;

    if (!virgl_command(&b, 1U, (uint8_t)object_blend, 11U) ||
        !virgl_push(&b, blend) ||
        !virgl_push(&b, 0U) || !virgl_push(&b, 0U) ||
        !virgl_push(&b, 0xFU << 27))
        return false;
    for (size_t i = 0U; i < 7U; ++i)
        if (!virgl_push(&b, 0U)) return false;
    if (!virgl_bind_object(&b, (uint8_t)object_blend, blend) ||
        !virgl_command(&b, 1U, (uint8_t)object_dsa, 5U) ||
        !virgl_push(&b, dsa) || !virgl_push(&b, depth_state) ||
        !virgl_push(&b, 0U) || !virgl_push(&b, 0U) ||
        !virgl_push(&b, 0U) ||
        !virgl_bind_object(&b, (uint8_t)object_dsa, dsa))
        return false;

    if (!virgl_command(&b, 1U, (uint8_t)object_sampler_view, 6U) ||
        !virgl_push(&b, sampler_view) ||
        !virgl_push(&b, texture_resource_id) ||
        !virgl_push(&b, sampler_view_format) ||
        !virgl_push(&b, 0U) || !virgl_push(&b, 0U) ||
        !virgl_push(&b, identity_swizzle) ||
        !virgl_command(&b, 1U, (uint8_t)object_sampler_state, 9U) ||
        !virgl_push(&b, sampler_state) ||
        !virgl_push(&b, sampler_words))
        return false;
    for (size_t i = 0U; i < 7U; ++i)
        if (!virgl_push(&b, 0U)) return false;
    if (!virgl_command(&b, 10U, 0U, 3U) ||
        !virgl_push(&b, shader_fragment) || !virgl_push(&b, 0U) ||
        !virgl_push(&b, sampler_view) ||
        !virgl_command(&b, 18U, 0U, 3U) ||
        !virgl_push(&b, shader_fragment) || !virgl_push(&b, 0U) ||
        !virgl_push(&b, sampler_state))
        return false;

    if (!virgl_command(&b, 5U, 0U, 3U) ||
        !virgl_push(&b, 1U) || !virgl_push(&b, depth_surface) ||
        !virgl_push(&b, color_surface) ||
        !virgl_command(&b, 7U, 0U, 8U) ||
        !virgl_push(&b, NEXUS_VIRGL_PIPE_CLEAR_COLOR0 |
                         NEXUS_VIRGL_PIPE_CLEAR_DEPTH) ||
        !virgl_push(&b, clear_rgba[0]) || !virgl_push(&b, clear_rgba[1]) ||
        !virgl_push(&b, clear_rgba[2]) || !virgl_push(&b, clear_rgba[3]) ||
        !virgl_push(&b, 0U) || !virgl_push(&b, 0x3FF00000U) ||
        !virgl_push(&b, 0U))
        return false;

    if (!virgl_command(&b, 4U, 0U, 7U) ||
        !virgl_push(&b, 0U) ||
        !virgl_push(&b, virgl_half_integer_bits(width)) ||
        !virgl_push(&b, virgl_half_integer_bits(height)) ||
        !virgl_push(&b, 0x3F000000U) ||
        !virgl_push(&b, virgl_half_integer_bits(width)) ||
        !virgl_push(&b, virgl_half_integer_bits(height)) ||
        !virgl_push(&b, 0x3F000000U) ||
        !virgl_command(&b, 6U, 0U, 3U) ||
        !virgl_push(&b, (uint32_t)sizeof(struct nexus_virgl_textured_vertex)) ||
        !virgl_push(&b, 0U) || !virgl_push(&b, vertex_buffer_resource_id) ||
        !virgl_command(&b, 8U, 0U, 12U) ||
        !virgl_push(&b, 0U) || !virgl_push(&b, vertex_count) ||
        !virgl_push(&b, NEXUS_VIRGL_PIPE_PRIMITIVE_TRIANGLES) ||
        !virgl_push(&b, 0U) || !virgl_push(&b, 1U) ||
        !virgl_push(&b, 0U) || !virgl_push(&b, 0U) ||
        !virgl_push(&b, 0U) || !virgl_push(&b, 0U) ||
        !virgl_push(&b, vertex_count - 1U) || !virgl_push(&b, 0U))
        return false;

    if (!virgl_command(&b, 5U, 0U, 2U) ||
        !virgl_push(&b, 0U) || !virgl_push(&b, 0U) ||
        !virgl_command(&b, 10U, 0U, 3U) ||
        !virgl_push(&b, shader_fragment) || !virgl_push(&b, 0U) ||
        !virgl_push(&b, 0U) ||
        !virgl_command(&b, 18U, 0U, 3U) ||
        !virgl_push(&b, shader_fragment) || !virgl_push(&b, 0U) ||
        !virgl_push(&b, 0U) ||
        !virgl_bind_object(&b, (uint8_t)object_vertex_elements, 0U) ||
        !virgl_bind_object(&b, (uint8_t)object_rasterizer, 0U) ||
        !virgl_bind_object(&b, (uint8_t)object_blend, 0U) ||
        !virgl_bind_object(&b, (uint8_t)object_dsa, 0U) ||
        !virgl_command(&b, 31U, 0U, 2U) ||
        !virgl_push(&b, 0U) || !virgl_push(&b, shader_vertex) ||
        !virgl_command(&b, 31U, 0U, 2U) ||
        !virgl_push(&b, 0U) || !virgl_push(&b, shader_fragment) ||
        !virgl_command(&b, 3U, (uint8_t)object_surface, 1U) ||
        !virgl_push(&b, depth_surface) ||
        !virgl_command(&b, 3U, (uint8_t)object_surface, 1U) ||
        !virgl_push(&b, color_surface) ||
        !virgl_command(&b, 3U, (uint8_t)object_sampler_view, 1U) ||
        !virgl_push(&b, sampler_view) ||
        !virgl_command(&b, 3U, (uint8_t)object_sampler_state, 1U) ||
        !virgl_push(&b, sampler_state) ||
        !virgl_command(&b, 3U, (uint8_t)object_vertex_elements, 1U) ||
        !virgl_push(&b, ve) ||
        !virgl_command(&b, 3U, (uint8_t)object_rasterizer, 1U) ||
        !virgl_push(&b, rs) ||
        !virgl_command(&b, 3U, (uint8_t)object_blend, 1U) ||
        !virgl_push(&b, blend) ||
        !virgl_command(&b, 3U, (uint8_t)object_dsa, 1U) ||
        !virgl_push(&b, dsa) ||
        !virgl_command(&b, 3U, 4U, 1U) || !virgl_push(&b, vs) ||
        !virgl_command(&b, 3U, 4U, 1U) || !virgl_push(&b, fs) || b.failed)
        return false;
    *stream_dwords = b.count;
    return true;
}

        !virgl_command(&b, 3U, (uint8_t)object_surface, 1U) ||
        !virgl_push(&b, color_surface) ||
        !virgl_command(&b, 3U, (uint8_t)object_sampler_view, 1U) ||
        !virgl_push(&b, sampler_view) ||
        !virgl_command(&b, 3U, (uint8_t)object_sampler_state, 1U) ||
        !virgl_push(&b, sampler_state) ||
        !virgl_command(&b, 3U, (uint8_t)object_vertex_elements, 1U) ||
        !virgl_push(&b, ve) ||
        !virgl_command(&b, 3U, (uint8_t)object_rasterizer, 1U) ||
        !virgl_push(&b, rs) ||
        !virgl_command(&b, 3U, (uint8_t)object_blend, 1U) ||
        !virgl_push(&b, blend) ||
        !virgl_command(&b, 3U, (uint8_t)object_dsa, 1U) ||
        !virgl_push(&b, dsa) ||
        !virgl_command(&b, 3U, 4U, 1U) || !virgl_push(&b, vs) ||
        !virgl_command(&b, 3U, 4U, 1U) || !virgl_push(&b, fs) || b.failed)
        return false;
    *stream_dwords = b.count;
    return true;
}
