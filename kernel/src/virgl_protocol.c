#include "virgl_protocol.h"

static uint32_t command_header(uint8_t command, uint8_t object,
                               uint16_t payload_dwords) {
    return (uint32_t)command |
           ((uint32_t)object << 8) |
           ((uint32_t)payload_dwords << 16);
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


struct virgl_stream_builder {
    uint32_t *stream;
    size_t capacity;
    size_t count;
};

static bool virgl_push_word(struct virgl_stream_builder *builder,
                            uint32_t value) {
    if (builder == NULL || builder->stream == NULL ||
        builder->count >= builder->capacity) return false;
    builder->stream[builder->count++] = value;
    return true;
}

static bool virgl_push_command(struct virgl_stream_builder *builder,
                               uint8_t command, uint8_t object,
                               uint16_t payload_dwords) {
    return virgl_push_word(builder, command_header(
        command, object, payload_dwords));
}

/* Encode half an integer dimension as binary32 without FP/SSE registers. */
static uint32_t virgl_half_dimension_bits(uint32_t dimension) {
    if (dimension == 0U) return 0U;
    unsigned int exponent = 0U;
    uint32_t highest = dimension;
    while (highest > 1U) {
        highest >>= 1U;
        ++exponent;
    }
    const uint32_t significand =
        (dimension << (23U - exponent)) & 0x007FFFFFU;
    return ((exponent + 126U) << 23U) | significand;
}

static bool virgl_emit_shader(struct virgl_stream_builder *builder,
                              uint32_t handle, uint32_t shader_type,
                              const char *text, size_t text_bytes) {
    if (builder == NULL || text == NULL || text_bytes == 0U ||
        handle == 0U || text_bytes > UINT32_MAX) return false;
    const size_t text_dwords = (text_bytes + 3U) / 4U;
    if (text_dwords > UINT16_MAX - 5U) return false;
    if (!virgl_push_command(builder, NEXUS_VIRGL_CMD_CREATE_OBJECT,
            NEXUS_VIRGL_SHADER_OBJECT, (uint16_t)(5U + text_dwords)) ||
        !virgl_push_word(builder, handle) ||
        !virgl_push_word(builder, shader_type) ||
        !virgl_push_word(builder, (uint32_t)text_bytes) ||
        !virgl_push_word(builder, 4096U) || /* TGSI token allocation budget */
        !virgl_push_word(builder, 0U)) {     /* no stream-output targets */
        return false;
    }

    for (size_t word_index = 0U; word_index < text_dwords; ++word_index) {
        uint32_t word = 0U;
        for (size_t byte_index = 0U; byte_index < 4U; ++byte_index) {
            const size_t offset = word_index * 4U + byte_index;
            if (offset < text_bytes) {
                word |= (uint32_t)(uint8_t)text[offset] <<
                    (unsigned int)(byte_index * 8U);
            }
        }
        if (!virgl_push_word(builder, word)) return false;
    }
    return true;
}

static bool virgl_bind_object(struct virgl_stream_builder *builder,
                              uint32_t object, uint32_t handle) {
    return virgl_push_command(builder, NEXUS_VIRGL_CMD_BIND_OBJECT,
                              (uint8_t)object, 1U) &&
           virgl_push_word(builder, handle);
}

static bool virgl_destroy_object(struct virgl_stream_builder *builder,
                                 uint32_t object, uint32_t handle) {
    return virgl_push_command(builder, NEXUS_VIRGL_CMD_DESTROY_OBJECT,
                              (uint8_t)object, 1U) &&
           virgl_push_word(builder, handle);
}

bool nexus_virgl_encode_triangle(
    uint32_t *stream, size_t stream_capacity_dwords,
    const struct nexus_virgl_triangle_desc *description,
    size_t *stream_dwords) {
    static const char vertex_shader_text[] =
        "VERT\n"
        "DCL IN[0]\n"
        "DCL OUT[0], POSITION\n"
        "MOV OUT[0], IN[0]\n"
        "END\n";
    static const char fragment_shader_text[] =
        "FRAG\n"
        "DCL OUT[0], COLOR\n"
        "IMM[0] FLT32 { 0.15, 0.65, 1.0, 1.0 }\n"
        "MOV OUT[0], IMM[0]\n"
        "END\n";

    if (stream == NULL || description == NULL || stream_dwords == NULL ||
        stream_capacity_dwords == 0U ||
        description->render_target_resource_id == 0U ||
        description->vertex_buffer_resource_id == 0U ||
        description->render_target_resource_id ==
            description->vertex_buffer_resource_id ||
        description->width == 0U || description->height == 0U ||
        description->width > 16384U || description->height > 16384U ||
        (uint64_t)description->width * description->height >
            UINT32_MAX / 4U) return false;

    for (size_t i = 0U; i < NEXUS_VIRGL_TRIANGLE_OBJECT_HANDLE_COUNT; ++i) {
        if (description->object_handles[i] == 0U) return false;
        for (size_t previous = 0U; previous < i; ++previous)
            if (description->object_handles[i] ==
                description->object_handles[previous]) return false;
    }

    const uint32_t surface = description->object_handles[0];
    const uint32_t vertex_shader_handle = description->object_handles[1];
    const uint32_t fragment_shader_handle = description->object_handles[2];
    const uint32_t vertex_elements = description->object_handles[3];
    const uint32_t rasterizer = description->object_handles[4];
    const uint32_t blend = description->object_handles[5];
    const uint32_t dsa = description->object_handles[6];

    struct virgl_stream_builder builder = {
        .stream = stream,
        .capacity = stream_capacity_dwords,
        .count = 0U
    };

    /* Vertex shader: pass clip-space position through to the rasterizer. */
    if (!virgl_emit_shader(&builder, vertex_shader_handle, 0U,
                           vertex_shader_text, sizeof(vertex_shader_text)) ||
        !virgl_push_command(&builder, NEXUS_VIRGL_CMD_BIND_SHADER, 0U, 2U) ||
        !virgl_push_word(&builder, vertex_shader_handle) ||
        !virgl_push_word(&builder, 0U)) return false;

    /* Fragment shader emits one flat cyan color to render-target zero. */
    if (!virgl_emit_shader(&builder, fragment_shader_handle, 1U,
                           fragment_shader_text, sizeof(fragment_shader_text)) ||
        !virgl_push_command(&builder, NEXUS_VIRGL_CMD_BIND_SHADER, 0U, 2U) ||
        !virgl_push_word(&builder, fragment_shader_handle) ||
        !virgl_push_word(&builder, 1U)) return false;

    /* BGRA8 surface attached to the caller's guest-backed 3D texture. */
    if (!virgl_push_command(&builder, NEXUS_VIRGL_CMD_CREATE_OBJECT,
            NEXUS_VIRGL_SURFACE_OBJECT, 5U) ||
        !virgl_push_word(&builder, surface) ||
        !virgl_push_word(&builder, description->render_target_resource_id) ||
        !virgl_push_word(&builder, 1U) || /* B8G8R8A8_UNORM */
        !virgl_push_word(&builder, 0U) ||
        !virgl_push_word(&builder, 0U)) return false;

    /* One R32G32B32_FLOAT vertex element in buffer zero. */
    if (!virgl_push_command(&builder, NEXUS_VIRGL_CMD_CREATE_OBJECT,
            NEXUS_VIRGL_VERTEX_ELEMENTS_OBJECT, 5U) ||
        !virgl_push_word(&builder, vertex_elements) ||
        !virgl_push_word(&builder, 0U) || /* source byte offset */
        !virgl_push_word(&builder, 0U) || /* instance divisor */
        !virgl_push_word(&builder, 0U) || /* vertex buffer index */
        !virgl_push_word(&builder, NEXUS_VIRGL_FORMAT_R32G32B32_FLOAT) ||
        !virgl_bind_object(&builder, NEXUS_VIRGL_VERTEX_ELEMENTS_OBJECT,
                           vertex_elements)) return false;

    /* Rasterizer: depth clip, pixel-center convention, no face culling. */
    if (!virgl_push_command(&builder, NEXUS_VIRGL_CMD_CREATE_OBJECT,
            NEXUS_VIRGL_RASTERIZER_OBJECT, 9U) ||
        !virgl_push_word(&builder, rasterizer) ||
        !virgl_push_word(&builder, (1U << 1) | (1U << 29)) ||
        !virgl_push_word(&builder, 0x3F800000U) ||
        !virgl_push_word(&builder, 0U) ||
        !virgl_push_word(&builder, 0U) ||
        !virgl_push_word(&builder, 0x3F800000U) ||
        !virgl_push_word(&builder, 0U) ||
        !virgl_push_word(&builder, 0U) ||
        !virgl_push_word(&builder, 0U) ||
        !virgl_bind_object(&builder, NEXUS_VIRGL_RASTERIZER_OBJECT,
                           rasterizer)) return false;

    /* Single render-target write mask; blending is deliberately disabled. */
    if (!virgl_push_command(&builder, NEXUS_VIRGL_CMD_CREATE_OBJECT,
            NEXUS_VIRGL_BLEND_OBJECT, 11U) ||
        !virgl_push_word(&builder, blend) ||
        !virgl_push_word(&builder, 0U) ||
        !virgl_push_word(&builder, 0U) ||
        !virgl_push_word(&builder, 0xFU << 27) ||
        !virgl_push_word(&builder, 0U) ||
        !virgl_push_word(&builder, 0U) ||
        !virgl_push_word(&builder, 0U) ||
        !virgl_push_word(&builder, 0U) ||
        !virgl_push_word(&builder, 0U) ||
        !virgl_push_word(&builder, 0U) ||
        !virgl_push_word(&builder, 0U) ||
        !virgl_bind_object(&builder, NEXUS_VIRGL_BLEND_OBJECT, blend))
        return false;

    /* Depth, stencil and alpha tests are disabled for this 2D demo triangle. */
    if (!virgl_push_command(&builder, NEXUS_VIRGL_CMD_CREATE_OBJECT,
            NEXUS_VIRGL_DSA_OBJECT, 5U) ||
        !virgl_push_word(&builder, dsa) ||
        !virgl_push_word(&builder, 0U) ||
        !virgl_push_word(&builder, 0U) ||
        !virgl_push_word(&builder, 0U) ||
        !virgl_push_word(&builder, 0U) ||
        !virgl_bind_object(&builder, NEXUS_VIRGL_DSA_OBJECT, dsa))
        return false;

    /* Bind the color surface before clearing the full target to black. */
    if (!virgl_push_command(&builder, NEXUS_VIRGL_CMD_SET_FRAMEBUFFER_STATE,
            0U, 3U) ||
        !virgl_push_word(&builder, 1U) ||
        !virgl_push_word(&builder, 0U) ||
        !virgl_push_word(&builder, surface)) return false;

    if (!virgl_push_command(&builder, NEXUS_VIRGL_CMD_CLEAR, 0U,
            NEXUS_VIRGL_CLEAR_PAYLOAD_DWORDS) ||
        !virgl_push_word(&builder, NEXUS_VIRGL_PIPE_CLEAR_COLOR0) ||
        !virgl_push_word(&builder, 0U) || /* red */
        !virgl_push_word(&builder, 0U) || /* green */
        !virgl_push_word(&builder, 0U) || /* blue */
        !virgl_push_word(&builder, 0U) || /* alpha */
        !virgl_push_word(&builder, 0U) || /* low dword of double 1.0 */
        !virgl_push_word(&builder, 0x3FF00000U) || /* high dword of double 1.0 */
        !virgl_push_word(&builder, 0U)) return false; /* stencil */

    const uint32_t half_width_bits =
        virgl_half_dimension_bits(description->width);
    const uint32_t half_height_bits =
        virgl_half_dimension_bits(description->height);
    if (!virgl_push_command(&builder, NEXUS_VIRGL_CMD_SET_VIEWPORT_STATE,
            0U, 7U) ||
        !virgl_push_word(&builder, 0U) ||
        !virgl_push_word(&builder, half_width_bits) ||
        !virgl_push_word(&builder, half_height_bits) ||
        !virgl_push_word(&builder, 0x3F000000U) ||
        !virgl_push_word(&builder, half_width_bits) ||
        !virgl_push_word(&builder, half_height_bits) ||
        !virgl_push_word(&builder, 0x3F000000U)) return false;

    /* Three position-only vertices; all coordinates are in clip space. */
    if (!virgl_push_command(&builder, NEXUS_VIRGL_CMD_SET_VERTEX_BUFFERS,
            0U, 3U) ||
        !virgl_push_word(&builder, 12U) ||
        !virgl_push_word(&builder, 0U) ||
        !virgl_push_word(&builder, description->vertex_buffer_resource_id))
        return false;

    if (!virgl_push_command(&builder, NEXUS_VIRGL_CMD_DRAW_VBO, 0U, 12U) ||
        !virgl_push_word(&builder, 0U) ||
        !virgl_push_word(&builder, 3U) ||
        !virgl_push_word(&builder, NEXUS_VIRGL_PIPE_PRIM_TRIANGLES) ||
        !virgl_push_word(&builder, 0U) ||
        !virgl_push_word(&builder, 1U) ||
        !virgl_push_word(&builder, 0U) ||
        !virgl_push_word(&builder, 0U) ||
        !virgl_push_word(&builder, 0U) ||
        !virgl_push_word(&builder, 0U) ||
        !virgl_push_word(&builder, 0U) ||
        !virgl_push_word(&builder, UINT32_MAX) ||
        !virgl_push_word(&builder, 0U)) return false;

    /* Unbind all state before destroying its host-side objects. */
    if (!virgl_push_command(&builder, NEXUS_VIRGL_CMD_SET_FRAMEBUFFER_STATE,
            0U, 2U) ||
        !virgl_push_word(&builder, 0U) ||
        !virgl_push_word(&builder, 0U) ||
        !virgl_push_command(&builder, NEXUS_VIRGL_CMD_BIND_SHADER, 0U, 2U) ||
        !virgl_push_word(&builder, 0U) ||
        !virgl_push_word(&builder, 0U) ||
        !virgl_push_command(&builder, NEXUS_VIRGL_CMD_BIND_SHADER, 0U, 2U) ||
        !virgl_push_word(&builder, 0U) ||
        !virgl_push_word(&builder, 1U) ||
        !virgl_bind_object(&builder, NEXUS_VIRGL_VERTEX_ELEMENTS_OBJECT, 0U) ||
        !virgl_bind_object(&builder, NEXUS_VIRGL_RASTERIZER_OBJECT, 0U) ||
        !virgl_bind_object(&builder, NEXUS_VIRGL_BLEND_OBJECT, 0U) ||
        !virgl_bind_object(&builder, NEXUS_VIRGL_DSA_OBJECT, 0U))
        return false;

    if (!virgl_destroy_object(&builder, NEXUS_VIRGL_SURFACE_OBJECT, surface) ||
        !virgl_destroy_object(&builder, NEXUS_VIRGL_VERTEX_ELEMENTS_OBJECT,
                              vertex_elements) ||
        !virgl_destroy_object(&builder, NEXUS_VIRGL_RASTERIZER_OBJECT,
                              rasterizer) ||
        !virgl_destroy_object(&builder, NEXUS_VIRGL_BLEND_OBJECT, blend) ||
        !virgl_destroy_object(&builder, NEXUS_VIRGL_DSA_OBJECT, dsa) ||
        !virgl_destroy_object(&builder, NEXUS_VIRGL_SHADER_OBJECT,
                              vertex_shader_handle) ||
        !virgl_destroy_object(&builder, NEXUS_VIRGL_SHADER_OBJECT,
                              fragment_shader_handle)) return false;

    *stream_dwords = builder.count;
    return true;
}
