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


static bool append_dword(uint32_t *stream, size_t capacity,
                         size_t *cursor, uint32_t value) {
    if (stream == NULL || cursor == NULL || *cursor >= capacity)
        return false;
    stream[(*cursor)++] = value;
    return true;
}

/*
 * Return the IEEE-754 binary32 encoding of value/2 using integer-only
 * arithmetic. The kernel is built with general-register-only code generation,
 * so the command encoder must not require floating-point instructions.
 * Values are bounded by the caller to 1..16384 and are exactly representable.
 */
static uint32_t float32_bits_u32_half(uint32_t value) {
    if (value == 0U) return 0U;
    uint32_t most_significant_bit = 0U;
    for (uint32_t bit = 0U; bit < 32U; ++bit)
        if ((value & (1U << bit)) != 0U)
            most_significant_bit = bit;
    const uint32_t exponent = most_significant_bit + 126U;
    const uint32_t significand =
        (value << (23U - most_significant_bit)) & 0x7FFFFFU;
    return (exponent << 23U) | significand;
}

static bool tgsi_has_prefix(const char *text, const char *prefix) {
    if (text == NULL || prefix == NULL) return false;
    size_t i = 0U;
    while (prefix[i] != '\0') {
        if (text[i] == '\0' || text[i] != prefix[i]) return false;
        ++i;
    }
    return true;
}

static bool rgba32_is_finite(const uint32_t rgba[4]) {
    if (rgba == NULL) return false;
    for (size_t channel = 0U; channel < 4U; ++channel)
        if (((rgba[channel] >> 23U) & 0xFFU) == 0xFFU)
            return false;
    return true;
}

static bool append_shader_text(uint32_t *stream, size_t capacity,
                               size_t *cursor, uint32_t handle,
                               uint32_t shader_type, const char *text) {
    if (stream == NULL || cursor == NULL || text == NULL || handle == 0U)
        return false;
    size_t text_bytes = 0U;
    while (text_bytes < NEXUS_VIRGL_MAX_SHADER_TEXT_BYTES &&
           text[text_bytes] != '\0')
        ++text_bytes;
    if (text_bytes == 0U ||
        text_bytes == NEXUS_VIRGL_MAX_SHADER_TEXT_BYTES) return false;
    ++text_bytes; /* TGSI text is sent with its trailing NUL. */
    const size_t text_dwords = (text_bytes + 3U) / 4U;
    const size_t payload_dwords = 5U + text_dwords;
    if (payload_dwords > UINT16_MAX ||
        *cursor > capacity ||
        capacity - *cursor < 1U + payload_dwords) return false;

    if (!append_dword(stream, capacity, cursor,
            command_header(1U, NEXUS_VIRGL_OBJECT_SHADER,
                           (uint16_t)payload_dwords)) ||
        !append_dword(stream, capacity, cursor, handle) ||
        !append_dword(stream, capacity, cursor, shader_type) ||
        !append_dword(stream, capacity, cursor, (uint32_t)text_bytes) ||
        /* Conservative parser workspace capacity, bounded by source bytes. */
        !append_dword(stream, capacity, cursor, (uint32_t)text_bytes) ||
        !append_dword(stream, capacity, cursor, 0U)) return false;

    for (size_t d = 0U; d < text_dwords; ++d) {
        uint32_t packed = 0U;
        for (size_t byte = 0U; byte < 4U; ++byte) {
            const size_t index = d * 4U + byte;
            uint8_t value = 0U;
            if (index < text_bytes)
                value = (uint8_t)text[index];
            packed |= (uint32_t)value << (byte * 8U);
        }
        if (!append_dword(stream, capacity, cursor, packed)) return false;
    }
    return true;
}

static bool append_bind_shader(uint32_t *stream, size_t capacity,
                               size_t *cursor, uint32_t handle,
                               uint32_t shader_type) {
    return append_dword(stream, capacity, cursor,
               command_header(NEXUS_VIRGL_CMD_BIND_SHADER, 0U, 2U)) &&
           append_dword(stream, capacity, cursor, handle) &&
           append_dword(stream, capacity, cursor, shader_type);
}

static bool append_bind_object(uint32_t *stream, size_t capacity,
                               size_t *cursor, uint32_t object_type,
                               uint32_t handle) {
    return append_dword(stream, capacity, cursor,
               command_header(NEXUS_VIRGL_CMD_BIND_OBJECT,
                              (uint8_t)object_type, 1U)) &&
           append_dword(stream, capacity, cursor, handle);
}

static bool append_destroy_object(uint32_t *stream, size_t capacity,
                                  size_t *cursor, uint32_t object_type,
                                  uint32_t handle) {
    return handle != 0U &&
           append_dword(stream, capacity, cursor,
               command_header(NEXUS_VIRGL_CMD_DESTROY_OBJECT,
                              (uint8_t)object_type, 1U)) &&
           append_dword(stream, capacity, cursor, handle);
}

static bool append_triangle_pipeline_cleanup(uint32_t *stream,
                                            size_t capacity,
                                            size_t *cursor) {
    /*
     * Drop all resource references and bindings before destroying the
     * temporary objects. SET_VERTEX_BUFFERS with a zero-length payload is
     * specified as a valid zero-buffer state by the Virgl decoder.
     */
    if (!append_dword(stream, capacity, cursor,
            command_header(NEXUS_VIRGL_CMD_SET_VERTEX_BUFFERS, 0U, 0U)) ||
        !append_dword(stream, capacity, cursor,
            command_header(NEXUS_VIRGL_CMD_SET_FRAMEBUFFER_STATE, 0U, 2U)) ||
        !append_dword(stream, capacity, cursor, 0U) ||
        !append_dword(stream, capacity, cursor, 0U) ||
        !append_bind_shader(stream, capacity, cursor, 0U, 1U) ||
        !append_bind_shader(stream, capacity, cursor, 0U, 0U) ||
        !append_bind_object(stream, capacity, cursor,
                            NEXUS_VIRGL_OBJECT_VERTEX_ELEMENTS, 0U) ||
        !append_bind_object(stream, capacity, cursor,
                            NEXUS_VIRGL_OBJECT_DSA, 0U) ||
        !append_bind_object(stream, capacity, cursor,
                            NEXUS_VIRGL_OBJECT_RASTERIZER, 0U) ||
        !append_bind_object(stream, capacity, cursor,
                            NEXUS_VIRGL_OBJECT_BLEND, 0U) ||
        !append_destroy_object(stream, capacity, cursor,
                               NEXUS_VIRGL_OBJECT_SHADER, 12U) ||
        !append_destroy_object(stream, capacity, cursor,
                               NEXUS_VIRGL_OBJECT_SHADER, 11U) ||
        !append_destroy_object(stream, capacity, cursor,
                               NEXUS_VIRGL_OBJECT_VERTEX_ELEMENTS, 13U) ||
        !append_destroy_object(stream, capacity, cursor,
                               NEXUS_VIRGL_OBJECT_DSA, 16U) ||
        !append_destroy_object(stream, capacity, cursor,
                               NEXUS_VIRGL_OBJECT_RASTERIZER, 14U) ||
        !append_destroy_object(stream, capacity, cursor,
                               NEXUS_VIRGL_OBJECT_BLEND, 15U) ||
        !append_destroy_object(stream, capacity, cursor,
                               NEXUS_VIRGL_OBJECT_SURFACE, 10U))
        return false;
    return true;
}

static uint32_t vertex_format_size_bytes(uint32_t format) {
    switch (format) {
        case NEXUS_VIRGL_FORMAT_R32_FLOAT: return 4U;
        case NEXUS_VIRGL_FORMAT_R32G32_FLOAT: return 8U;
        case NEXUS_VIRGL_FORMAT_R32G32B32_FLOAT: return 12U;
        case NEXUS_VIRGL_FORMAT_R32G32B32A32_FLOAT: return 16U;
        default: return 0U;
    }
}

bool nexus_virgl_encode_triangles_tgsi_layout_rgba32(
    uint32_t *stream, size_t capacity,
    uint32_t target_resource_id, uint32_t vertex_resource_id,
    uint32_t vertex_count, uint32_t vertex_stride,
    const struct nexus_virgl_vertex_element *elements,
    uint32_t element_count, uint32_t width, uint32_t height,
    const char *vertex_shader, const char *fragment_shader,
    const uint32_t rgba[4], size_t *stream_dwords) {
    if (stream == NULL || rgba == NULL || stream_dwords == NULL ||
        elements == NULL || element_count == 0U ||
        element_count > NEXUS_VIRGL_MAX_VERTEX_ELEMENTS ||
        target_resource_id == 0U || vertex_resource_id == 0U ||
        target_resource_id == vertex_resource_id ||
        vertex_count < 3U || (vertex_count % 3U) != 0U ||
        vertex_stride == 0U || vertex_stride > (4U * 1024U * 1024U) ||
        vertex_count > (4U * 1024U * 1024U) / vertex_stride ||
        width == 0U || height == 0U ||
        width > 16384U || height > 16384U ||
        !tgsi_has_prefix(vertex_shader, "VERT\n") ||
        !tgsi_has_prefix(fragment_shader, "FRAG\n") ||
        !rgba32_is_finite(rgba)) return false;

    for (uint32_t i = 0U; i < element_count; ++i) {
        const struct nexus_virgl_vertex_element *element = &elements[i];
        const uint32_t format_size =
            vertex_format_size_bytes(element->src_format);
        if (format_size == 0U || element->vertex_buffer_index != 0U ||
            element->instance_divisor != 0U ||
            element->src_offset > vertex_stride ||
            format_size > vertex_stride - element->src_offset)
            return false;
    }

    size_t cursor = 0U;

    /* Create and bind a passthrough vertex shader and constant-red pixel shader. */
    if (!append_shader_text(stream, capacity, &cursor, 11U, 0U,
                            vertex_shader) ||
        !append_bind_shader(stream, capacity, &cursor, 11U, 0U) ||
        !append_shader_text(stream, capacity, &cursor, 12U, 1U,
                            fragment_shader) ||
        !append_bind_shader(stream, capacity, &cursor, 12U, 1U))
        return false;

    /*
     * Set one fragment constant buffer containing the binary32 RGBA value.
     * This keeps color data out of the shader text and lets callers choose
     * any finite color without rebuilding the shader string.
     */
    if (!append_dword(stream, capacity, &cursor,
            command_header(NEXUS_VIRGL_CMD_SET_CONSTANT_BUFFER, 0U, 6U)) ||
        !append_dword(stream, capacity, &cursor, 1U) ||
        !append_dword(stream, capacity, &cursor, 0U) ||
        !append_dword(stream, capacity, &cursor, rgba[0]) ||
        !append_dword(stream, capacity, &cursor, rgba[1]) ||
        !append_dword(stream, capacity, &cursor, rgba[2]) ||
        !append_dword(stream, capacity, &cursor, rgba[3]))
        return false;

    /* Surface object over the target texture. */
    if (!append_dword(stream, capacity, &cursor,
            command_header(1U, NEXUS_VIRGL_OBJECT_SURFACE, 5U)) ||
        !append_dword(stream, capacity, &cursor, 10U) ||
        !append_dword(stream, capacity, &cursor, target_resource_id) ||
        !append_dword(stream, capacity, &cursor,
                      NEXUS_VIRGL_FORMAT_B8G8R8A8_UNORM) ||
        !append_dword(stream, capacity, &cursor, 0U) ||
        !append_dword(stream, capacity, &cursor, 0U))
        return false;

    /*
     * Bind caller-described interleaved attributes to one vertex-buffer slot.
     * Each element carries offset, divisor, buffer index and PIPE_FORMAT.
     */
    const uint32_t element_payload_dwords = 1U + element_count * 4U;
    if (!append_dword(stream, capacity, &cursor,
            command_header(1U, NEXUS_VIRGL_OBJECT_VERTEX_ELEMENTS,
                           (uint16_t)element_payload_dwords)) ||
        !append_dword(stream, capacity, &cursor, 13U))
        return false;
    for (uint32_t i = 0U; i < element_count; ++i) {
        const struct nexus_virgl_vertex_element *element = &elements[i];
        if (!append_dword(stream, capacity, &cursor, element->src_offset) ||
            !append_dword(stream, capacity, &cursor,
                          element->instance_divisor) ||
            !append_dword(stream, capacity, &cursor,
                          element->vertex_buffer_index) ||
            !append_dword(stream, capacity, &cursor, element->src_format))
            return false;
    }
    if (!append_bind_object(stream, capacity, &cursor,
                            NEXUS_VIRGL_OBJECT_VERTEX_ELEMENTS, 13U))
        return false;

    /* Rasterizer: no culling, depth clip, conventional half-pixel centre. */
    if (!append_dword(stream, capacity, &cursor,
            command_header(1U, NEXUS_VIRGL_OBJECT_RASTERIZER, 9U)) ||
        !append_dword(stream, capacity, &cursor, 14U) ||
        !append_dword(stream, capacity, &cursor, (1U << 1) | (1U << 29)) ||
        !append_dword(stream, capacity, &cursor, 0x3F800000U) ||
        !append_dword(stream, capacity, &cursor, 0U) ||
        !append_dword(stream, capacity, &cursor, 0U) ||
        !append_dword(stream, capacity, &cursor, 0x3F800000U) ||
        !append_dword(stream, capacity, &cursor, 0x00000000U) ||
        !append_dword(stream, capacity, &cursor, 0x00000000U) ||
        !append_dword(stream, capacity, &cursor, 0x00000000U) ||
        !append_bind_object(stream, capacity, &cursor,
                            NEXUS_VIRGL_OBJECT_RASTERIZER, 14U))
        return false;

    /* Blend: write all RGBA channels; blend disabled. */
    if (!append_dword(stream, capacity, &cursor,
            command_header(1U, NEXUS_VIRGL_OBJECT_BLEND, 11U)) ||
        !append_dword(stream, capacity, &cursor, 15U) ||
        !append_dword(stream, capacity, &cursor, 0U) ||
        !append_dword(stream, capacity, &cursor, 0U) ||
        !append_dword(stream, capacity, &cursor, 0xFU << 27))
        return false;
    for (uint32_t i = 0U; i < 7U; ++i)
        if (!append_dword(stream, capacity, &cursor, 0U)) return false;
    if (!append_bind_object(stream, capacity, &cursor,
                            NEXUS_VIRGL_OBJECT_BLEND, 15U))
        return false;

    /* Depth/stencil/alpha disabled. */
    if (!append_dword(stream, capacity, &cursor,
            command_header(1U, NEXUS_VIRGL_OBJECT_DSA, 5U)) ||
        !append_dword(stream, capacity, &cursor, 16U) ||
        !append_dword(stream, capacity, &cursor, 0U) ||
        !append_dword(stream, capacity, &cursor, 0U) ||
        !append_dword(stream, capacity, &cursor, 0U) ||
        !append_dword(stream, capacity, &cursor, 0U) ||
        !append_bind_object(stream, capacity, &cursor,
                            NEXUS_VIRGL_OBJECT_DSA, 16U))
        return false;

    /* Bind framebuffer, viewport, vertex buffer and draw a triangle list. */
    const uint32_t half_width_bits = float32_bits_u32_half(width);
    const uint32_t half_height_bits = float32_bits_u32_half(height);
    if (!append_dword(stream, capacity, &cursor,
            command_header(5U, 0U, 3U)) ||
        !append_dword(stream, capacity, &cursor, 1U) ||
        !append_dword(stream, capacity, &cursor, 0U) ||
        !append_dword(stream, capacity, &cursor, 10U) ||
        !append_dword(stream, capacity, &cursor,
            command_header(NEXUS_VIRGL_CMD_SET_VIEWPORT_STATE, 0U, 7U)) ||
        !append_dword(stream, capacity, &cursor, 0U) ||
        !append_dword(stream, capacity, &cursor, half_width_bits) ||
        !append_dword(stream, capacity, &cursor, half_height_bits) ||
        !append_dword(stream, capacity, &cursor, 0x3F000000U) ||
        !append_dword(stream, capacity, &cursor, half_width_bits) ||
        !append_dword(stream, capacity, &cursor, half_height_bits) ||
        !append_dword(stream, capacity, &cursor, 0x3F000000U) ||
        !append_dword(stream, capacity, &cursor,
            command_header(NEXUS_VIRGL_CMD_SET_VERTEX_BUFFERS, 0U, 3U)) ||
        !append_dword(stream, capacity, &cursor,
                      vertex_stride) ||
        !append_dword(stream, capacity, &cursor, 0U) ||
        !append_dword(stream, capacity, &cursor, vertex_resource_id) ||
        !append_dword(stream, capacity, &cursor,
            command_header(NEXUS_VIRGL_CMD_DRAW_VBO, 0U, 12U)) ||
        !append_dword(stream, capacity, &cursor, 0U) ||
        !append_dword(stream, capacity, &cursor, vertex_count) ||
        !append_dword(stream, capacity, &cursor,
                      NEXUS_VIRGL_PIPE_PRIM_TRIANGLES) ||
        !append_dword(stream, capacity, &cursor, 0U) ||
        !append_dword(stream, capacity, &cursor, 1U) ||
        !append_dword(stream, capacity, &cursor, 0U) ||
        !append_dword(stream, capacity, &cursor, 0U) ||
        !append_dword(stream, capacity, &cursor, 0U) ||
        !append_dword(stream, capacity, &cursor, 0U) ||
        !append_dword(stream, capacity, &cursor, 0U) ||
        !append_dword(stream, capacity, &cursor, vertex_count - 1U) ||
        !append_dword(stream, capacity, &cursor, 0U))
        return false;

    /*
     * A draw can be issued repeatedly in one context. Release its bindings
     * and destroy every temporary object so the next submission can safely
     * reuse this bounded handle set without leaking host objects.
     */
    if (!append_triangle_pipeline_cleanup(stream, capacity, &cursor))
        return false;

    *stream_dwords = cursor;
    return true;
}

bool nexus_virgl_encode_triangles_tgsi_rgba32(
    uint32_t *stream, size_t capacity,
    uint32_t target_resource_id, uint32_t vertex_resource_id,
    uint32_t vertex_count, uint32_t width, uint32_t height,
    const char *vertex_shader, const char *fragment_shader,
    const uint32_t rgba[4], size_t *stream_dwords) {
    const struct nexus_virgl_vertex_element position = {
        .src_offset = 0U,
        .instance_divisor = 0U,
        .vertex_buffer_index = 0U,
        .src_format = NEXUS_VIRGL_FORMAT_R32G32B32_FLOAT
    };
    return nexus_virgl_encode_triangles_tgsi_layout_rgba32(
        stream, capacity, target_resource_id, vertex_resource_id,
        vertex_count, NEXUS_VIRGL_TRIANGLE_VERTEX_BYTES,
        &position, 1U, width, height, vertex_shader, fragment_shader,
        rgba, stream_dwords);
}

bool nexus_virgl_encode_triangles_rgba32(
    uint32_t *stream, size_t capacity,
    uint32_t target_resource_id, uint32_t vertex_resource_id,
    uint32_t vertex_count, uint32_t width, uint32_t height,
    const uint32_t rgba[4], size_t *stream_dwords) {
    static const char vertex_shader[] =
        "VERT\n"
        "DCL IN[0]\n"
        "DCL OUT[0], POSITION\n"
        "MOV OUT[0], IN[0]\n"
        "END\n";
    static const char fragment_shader[] =
        "FRAG\n"
        "DCL CONST[0]\n"
        "DCL OUT[0], COLOR\n"
        "MOV OUT[0], CONST[0]\n"
        "END\n";
    return nexus_virgl_encode_triangles_tgsi_rgba32(
        stream, capacity, target_resource_id, vertex_resource_id,
        vertex_count, width, height, vertex_shader, fragment_shader,
        rgba, stream_dwords);
}

bool nexus_virgl_encode_triangle_rgba32(
    uint32_t *stream, size_t capacity,
    uint32_t target_resource_id, uint32_t vertex_resource_id,
    uint32_t width, uint32_t height, const uint32_t rgba[4],
    size_t *stream_dwords) {
    return nexus_virgl_encode_triangles_rgba32(
        stream, capacity, target_resource_id, vertex_resource_id,
        3U, width, height, rgba, stream_dwords);
}

bool nexus_virgl_encode_indexed_triangles_rgba32(
    uint32_t *stream, size_t capacity,
    uint32_t target_resource_id, uint32_t vertex_resource_id,
    uint32_t index_resource_id, uint32_t index_count,
    uint32_t index_size, uint32_t index_offset,
    uint32_t maximum_index, uint32_t width, uint32_t height,
    const uint32_t rgba[4], size_t *stream_dwords) {
    if (stream == NULL || stream_dwords == NULL || rgba == NULL ||
        target_resource_id == 0U || vertex_resource_id == 0U ||
        index_resource_id == 0U ||
        target_resource_id == vertex_resource_id ||
        target_resource_id == index_resource_id ||
        vertex_resource_id == index_resource_id ||
        index_count < 3U || (index_count % 3U) != 0U ||
        (index_size != 2U && index_size != 4U) ||
        (index_offset % index_size) != 0U ||
        index_count > (4U * 1024U * 1024U) / 12U)
        return false;

    uint32_t base_stream[512U];
    size_t base_dwords = 0U;
    if (!nexus_virgl_encode_triangles_rgba32(
            base_stream, sizeof(base_stream) / sizeof(base_stream[0]),
            target_resource_id, vertex_resource_id, index_count,
            width, height, rgba, &base_dwords))
        return false;
    if (capacity < base_dwords + NEXUS_VIRGL_INDEXED_TRIANGLE_EXTRA_DWORDS)
        return false;

    size_t draw_offset = base_dwords;
    size_t cleanup_offset = base_dwords;
    for (size_t cursor = 0U; cursor < base_dwords;) {
        const uint32_t header = base_stream[cursor];
        const uint32_t opcode = header & 0xFFU;
        const size_t payload_dwords = (header >> 16U) & 0xFFFFU;
        const size_t command_dwords = 1U + payload_dwords;
        if (command_dwords > base_dwords - cursor) return false;
        if (opcode == NEXUS_VIRGL_CMD_DRAW_VBO &&
            payload_dwords == 12U)
            draw_offset = cursor;
        if (opcode == NEXUS_VIRGL_CMD_SET_VERTEX_BUFFERS &&
            payload_dwords == 0U)
            cleanup_offset = cursor;
        cursor += command_dwords;
    }
    if (draw_offset == base_dwords || cleanup_offset == base_dwords ||
        cleanup_offset != draw_offset + 13U) return false;

    /* Insert SET_INDEX_BUFFER immediately before DRAW_VBO. */
    for (size_t i = 0U; i < draw_offset; ++i)
        stream[i] = base_stream[i];
    size_t output = draw_offset;
    if (!append_dword(stream, capacity, &output,
            command_header(NEXUS_VIRGL_CMD_SET_INDEX_BUFFER, 0U, 3U)) ||
        !append_dword(stream, capacity, &output, index_resource_id) ||
        !append_dword(stream, capacity, &output, index_size) ||
        !append_dword(stream, capacity, &output, index_offset))
        return false;

    /* Mark DRAW_VBO indexed and copy its exact 12-dword payload. */
    base_stream[draw_offset + 4U] = 1U;
    /* Gallium DRAW_VBO.MAX_INDEX is the maximum referenced vertex index,
     * not the number of indices minus one.
     */
    base_stream[draw_offset + 11U] = maximum_index;
    for (size_t i = draw_offset; i < cleanup_offset; ++i)
        stream[output++] = base_stream[i];

    /* Clear the index binding before the shared per-draw pipeline cleanup. */
    if (!append_dword(stream, capacity, &output,
            command_header(NEXUS_VIRGL_CMD_SET_INDEX_BUFFER, 0U, 1U)) ||
        !append_dword(stream, capacity, &output, 0U))
        return false;

    for (size_t i = cleanup_offset; i < base_dwords; ++i)
        stream[output++] = base_stream[i];
    if (output != base_dwords + NEXUS_VIRGL_INDEXED_TRIANGLE_EXTRA_DWORDS)
        return false;
    *stream_dwords = output;
    return true;
}

bool nexus_virgl_encode_indexed_triangles_tgsi_layout_rgba32(
    uint32_t *stream, size_t capacity,
    uint32_t target_resource_id, uint32_t vertex_resource_id,
    uint32_t index_resource_id, uint32_t index_count,
    uint32_t index_size, uint32_t index_offset,
    uint32_t maximum_index, uint32_t vertex_stride,
    const struct nexus_virgl_vertex_element *elements,
    uint32_t element_count, uint32_t width, uint32_t height,
    const char *vertex_shader, const char *fragment_shader,
    const uint32_t rgba[4], size_t *stream_dwords) {
    if (stream == NULL || stream_dwords == NULL || rgba == NULL ||
        target_resource_id == 0U || vertex_resource_id == 0U ||
        index_resource_id == 0U ||
        target_resource_id == vertex_resource_id ||
        target_resource_id == index_resource_id ||
        vertex_resource_id == index_resource_id ||
        index_count < 3U || (index_count % 3U) != 0U ||
        (index_size != 2U && index_size != 4U) ||
        index_count > (4U * 1024U * 1024U) / index_size ||
        (index_offset % index_size) != 0U ||
        vertex_stride == 0U ||
        vertex_stride > (4U * 1024U * 1024U) ||
        maximum_index >= (4U * 1024U * 1024U) / vertex_stride ||
        capacity < NEXUS_VIRGL_INDEXED_TRIANGLE_EXTRA_DWORDS)
        return false;

    const size_t base_capacity =
        capacity - NEXUS_VIRGL_INDEXED_TRIANGLE_EXTRA_DWORDS;
    size_t base_dwords = 0U;
    if (!nexus_virgl_encode_triangles_tgsi_layout_rgba32(
            stream, base_capacity, target_resource_id, vertex_resource_id,
            index_count, vertex_stride, elements, element_count,
            width, height, vertex_shader, fragment_shader, rgba,
            &base_dwords))
        return false;

    size_t draw_offset = base_dwords;
    size_t cleanup_offset = base_dwords;
    for (size_t cursor = 0U; cursor < base_dwords;) {
        const uint32_t header = stream[cursor];
        const uint32_t opcode = header & 0xFFU;
        const size_t payload = (header >> 16U) & 0xFFFFU;
        const size_t command_dwords = 1U + payload;
        if (command_dwords > base_dwords - cursor) return false;
        if (opcode == NEXUS_VIRGL_CMD_DRAW_VBO && payload == 12U)
            draw_offset = cursor;
        if (opcode == NEXUS_VIRGL_CMD_SET_VERTEX_BUFFERS && payload == 0U)
            cleanup_offset = cursor;
        cursor += command_dwords;
    }
    if (draw_offset == base_dwords ||
        cleanup_offset != draw_offset + 13U ||
        cleanup_offset == base_dwords) return false;

    /*
     * Insert a four-dword SET_INDEX_BUFFER command before DRAW_VBO. Move
     * the command stream backwards in-place so no second large stack buffer
     * is required by the kernel encoder.
     */
    for (size_t i = base_dwords; i > draw_offset; --i)
        stream[i + 3U] = stream[i - 1U];

    const size_t draw = draw_offset + 4U;
    stream[draw + 4U] = 1U;
    stream[draw + 11U] = maximum_index;
    stream[draw_offset] =
        command_header(NEXUS_VIRGL_CMD_SET_INDEX_BUFFER, 0U, 3U);
    stream[draw_offset + 1U] = index_resource_id;
    stream[draw_offset + 2U] = index_size;
    stream[draw_offset + 3U] = index_offset;

    /*
     * The previous cleanup command starts after the expanded draw. Insert
     * the two-dword unbind before the existing pipeline teardown.
     */
    const size_t shifted_cleanup = cleanup_offset + 4U;
    const size_t new_dwords =
        base_dwords + NEXUS_VIRGL_INDEXED_TRIANGLE_EXTRA_DWORDS;
    for (size_t i = base_dwords + 3U; i >= shifted_cleanup; --i)
        stream[i + 2U] = stream[i];
    stream[shifted_cleanup] =
        command_header(NEXUS_VIRGL_CMD_SET_INDEX_BUFFER, 0U, 1U);
    stream[shifted_cleanup + 1U] = 0U;

    *stream_dwords = new_dwords;
    return true;
}

bool nexus_virgl_encode_triangle_red(
    uint32_t *stream, size_t capacity,
    uint32_t target_resource_id, uint32_t vertex_resource_id,
    uint32_t width, uint32_t height, size_t *stream_dwords) {
    static const uint32_t opaque_red[4] = {
        0x3F800000U, 0U, 0U, 0x3F800000U
    };
    return nexus_virgl_encode_triangles_rgba32(
        stream, capacity, target_resource_id, vertex_resource_id,
        3U, width, height, opaque_red, stream_dwords);
}

bool nexus_virgl_convert_bgra8_to_rgba8(
    const volatile uint8_t *source, size_t source_stride,
    uint32_t width, uint32_t height,
    uint8_t *destination, size_t destination_capacity) {
    if (source == NULL || destination == NULL ||
        width == 0U || height == 0U) return false;

    const size_t row_bytes = (size_t)width * 4U;
    if (source_stride < row_bytes ||
        (size_t)height > SIZE_MAX / row_bytes) return false;
    const size_t required = row_bytes * (size_t)height;
    if (destination_capacity < required) return false;

    for (uint32_t y = 0U; y < height; ++y) {
        const volatile uint8_t *source_row =
            source + (size_t)y * source_stride;
        uint8_t *destination_row = destination + (size_t)y * row_bytes;
        for (uint32_t x = 0U; x < width; ++x) {
            const size_t pixel = (size_t)x * 4U;
            destination_row[pixel + 0U] = source_row[pixel + 2U];
            destination_row[pixel + 1U] = source_row[pixel + 1U];
            destination_row[pixel + 2U] = source_row[pixel + 0U];
            destination_row[pixel + 3U] = source_row[pixel + 3U];
        }
    }
    return true;
}
