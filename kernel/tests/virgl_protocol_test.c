#include "virgl_protocol.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>

static void test_clear_stream_layout(void) {
    uint32_t stream[NEXUS_VIRGL_CLEAR_SEQUENCE_DWORDS] = {0U};
    const uint32_t rgba[4] = {
        0x3F800000U, 0x3E800000U, 0x3D800000U, 0x3F800000U
    };
    size_t dwords = 0U;
    assert(nexus_virgl_encode_clear_rgba32(
        stream, NEXUS_VIRGL_CLEAR_SEQUENCE_DWORDS,
        7U, 7U, 0x12345678U, rgba, &dwords));
    assert(dwords == NEXUS_VIRGL_CLEAR_SEQUENCE_DWORDS);

    assert(stream[0] ==
        (NEXUS_VIRGL_CMD_CREATE_OBJECT |
         (NEXUS_VIRGL_SURFACE_OBJECT << 8) |
         (NEXUS_VIRGL_SURFACE_PAYLOAD_DWORDS << 16)));
    assert(stream[1] == 7U && stream[2] == 7U);
    assert(stream[3] == 0x12345678U);
    assert(stream[4] == 0U && stream[5] == 0U);

    assert(stream[6] ==
        (NEXUS_VIRGL_CMD_SET_FRAMEBUFFER_STATE |
         (NEXUS_VIRGL_FRAMEBUFFER_ONE_COLOR_DWORDS << 16)));
    assert(stream[7] == 1U && stream[8] == 0U && stream[9] == 7U);

    assert(stream[10] ==
        (NEXUS_VIRGL_CMD_CLEAR |
         (NEXUS_VIRGL_CLEAR_PAYLOAD_DWORDS << 16)));
    assert(stream[11] == NEXUS_VIRGL_PIPE_CLEAR_COLOR0);
    assert(stream[12] == rgba[0] && stream[13] == rgba[1]);
    assert(stream[14] == rgba[2] && stream[15] == rgba[3]);
    assert(stream[16] == 0U && stream[17] == 0x3FF00000U);
    assert(stream[18] == 0U);

    assert(stream[19] ==
        (NEXUS_VIRGL_CMD_SET_FRAMEBUFFER_STATE |
         (NEXUS_VIRGL_FRAMEBUFFER_EMPTY_DWORDS << 16)));
    assert(stream[20] == 0U && stream[21] == 0U);
    assert(stream[22] ==
        (NEXUS_VIRGL_CMD_DESTROY_OBJECT |
         (NEXUS_VIRGL_SURFACE_OBJECT << 8) |
         (NEXUS_VIRGL_DESTROY_PAYLOAD_DWORDS << 16)));
    assert(stream[23] == 7U);
}

static void test_bounds_and_invalid_arguments(void) {
    uint32_t stream[NEXUS_VIRGL_CLEAR_SEQUENCE_DWORDS] = {0U};
    const uint32_t rgba[4] = {0U, 0U, 0U, 0x3F800000U};
    size_t dwords = 99U;
    assert(!nexus_virgl_encode_clear_rgba32(
        stream, NEXUS_VIRGL_CLEAR_SEQUENCE_DWORDS - 1U,
        1U, 1U, 1U, rgba, &dwords));
    assert(dwords == 99U);
    assert(!nexus_virgl_encode_clear_rgba32(
        stream, NEXUS_VIRGL_CLEAR_SEQUENCE_DWORDS,
        0U, 1U, 1U, rgba, &dwords));
    assert(!nexus_virgl_encode_clear_rgba32(
        stream, NEXUS_VIRGL_CLEAR_SEQUENCE_DWORDS,
        1U, 0U, 1U, rgba, &dwords));
    assert(!nexus_virgl_encode_clear_rgba32(
        stream, NEXUS_VIRGL_CLEAR_SEQUENCE_DWORDS,
        1U, 1U, 1U, NULL, &dwords));
    assert(!nexus_virgl_encode_clear_rgba32(
        stream, NEXUS_VIRGL_CLEAR_SEQUENCE_DWORDS,
        1U, 1U, 1U, rgba, NULL));
}

static bool stream_contains_bytes(const uint8_t *bytes, size_t length,
                                  const char *text) {
    if (bytes == NULL || text == NULL) return false;
    size_t text_length = 0U;
    while (text[text_length] != '\0') ++text_length;
    if (text_length == 0U || text_length > length) return false;
    for (size_t offset = 0U; offset <= length - text_length; ++offset) {
        size_t i = 0U;
        while (i < text_length && bytes[offset + i] == (uint8_t)text[i]) ++i;
        if (i == text_length) return true;
    }
    return false;
}

static void test_triangle_draw_stream_layout(void) {
    uint32_t stream[NEXUS_VIRGL_TRIANGLE_MAX_DWORDS] = {0U};
    const struct nexus_virgl_triangle_desc description = {
        .render_target_resource_id = 17U,
        .vertex_buffer_resource_id = 18U,
        .width = 320U,
        .height = 200U,
        .object_handles = {101U, 102U, 103U, 104U, 105U, 106U, 107U}
    };
    size_t dwords = 0U;
    assert(nexus_virgl_encode_triangle(
        stream, NEXUS_VIRGL_TRIANGLE_MAX_DWORDS,
        &description, &dwords));
    assert(dwords > 100U && dwords < NEXUS_VIRGL_TRIANGLE_MAX_DWORDS);

    /* First command creates a TGSI vertex shader, including its NUL. */
    assert((stream[0] & 0xFFU) == NEXUS_VIRGL_CMD_CREATE_OBJECT);
    assert(((stream[0] >> 8) & 0xFFU) == NEXUS_VIRGL_SHADER_OBJECT);
    assert(stream[1] == 102U);
    assert(stream[2] == 0U);
    assert(stream[3] > 1U);
    assert(stream[4] == 4096U);
    assert(stream[5] == 0U);

    const uint8_t *bytes = (const uint8_t *)stream;
    assert(stream_contains_bytes(bytes, dwords * sizeof(uint32_t),
                                 "VERT\nDCL IN[0]"));
    assert(stream_contains_bytes(bytes, dwords * sizeof(uint32_t),
                                 "FRAG\nDCL OUT[0], COLOR"));
    assert(stream_contains_bytes(bytes, dwords * sizeof(uint32_t),
                                 "0.15, 0.65, 1.0, 1.0"));

    size_t cursor = 0U;
    uint32_t create_shader_count = 0U;
    uint32_t bind_shader_count = 0U;
    uint32_t create_surface_count = 0U;
    uint32_t draw_count = 0U;
    uint32_t clear_count = 0U;
    uint32_t destroy_count = 0U;
    uint32_t viewport_count = 0U;
    uint32_t vertex_buffer_count = 0U;
    bool saw_vertex_payload = false;
    while (cursor < dwords) {
        const uint32_t header = stream[cursor++];
        const uint32_t command = header & 0xFFU;
        const uint32_t object = (header >> 8) & 0xFFU;
        const uint32_t payload = header >> 16;
        assert(payload <= dwords - cursor);

        if (command == NEXUS_VIRGL_CMD_CREATE_OBJECT &&
            object == NEXUS_VIRGL_SHADER_OBJECT) {
            ++create_shader_count;
        } else if (command == NEXUS_VIRGL_CMD_BIND_SHADER) {
            ++bind_shader_count;
        } else if (command == NEXUS_VIRGL_CMD_CREATE_OBJECT &&
                   object == NEXUS_VIRGL_SURFACE_OBJECT) {
            ++create_surface_count;
            assert(payload == NEXUS_VIRGL_SURFACE_PAYLOAD_DWORDS);
            assert(stream[cursor] == 101U);
            assert(stream[cursor + 1U] == 17U);
            assert(stream[cursor + 2U] == 1U); /* BGRA8 render target */
        } else if (command == NEXUS_VIRGL_CMD_CLEAR) {
            ++clear_count;
            assert(payload == NEXUS_VIRGL_CLEAR_PAYLOAD_DWORDS);
            assert(stream[cursor] == NEXUS_VIRGL_PIPE_CLEAR_COLOR0);
            assert(stream[cursor + 1U] == 0U); /* red */
            assert(stream[cursor + 4U] == 0U); /* alpha */
            assert(stream[cursor + 5U] == 0U); /* depth low dword */
            assert(stream[cursor + 6U] == 0x3FF00000U); /* double 1.0 high */
            assert(stream[cursor + 7U] == 0U); /* stencil */
        } else if (command == NEXUS_VIRGL_CMD_SET_VIEWPORT_STATE) {
            ++viewport_count;
            assert(payload == 7U);
            assert(stream[cursor] == 0U);
            assert(stream[cursor + 1U] == 0x43200000U); /* 160.0f */
            assert(stream[cursor + 2U] == 0x42C80000U); /* 100.0f */
        } else if (command == NEXUS_VIRGL_CMD_SET_VERTEX_BUFFERS) {
            ++vertex_buffer_count;
            assert(payload == 3U);
            assert(stream[cursor] == 12U);
            assert(stream[cursor + 1U] == 0U);
            assert(stream[cursor + 2U] == 18U);
        } else if (command == NEXUS_VIRGL_CMD_DRAW_VBO) {
            ++draw_count;
            assert(payload == 12U);
            assert(stream[cursor] == 0U);
            assert(stream[cursor + 1U] == 3U);
            assert(stream[cursor + 2U] == NEXUS_VIRGL_PIPE_PRIM_TRIANGLES);
            assert(stream[cursor + 4U] == 1U);
            assert(stream[cursor + 10U] == UINT32_MAX);
            saw_vertex_payload = true;
        } else if (command == NEXUS_VIRGL_CMD_DESTROY_OBJECT) {
            ++destroy_count;
            assert(payload == NEXUS_VIRGL_DESTROY_PAYLOAD_DWORDS);
        }
        cursor += payload;
    }

    assert(cursor == dwords);
    assert(create_shader_count == 2U);
    assert(bind_shader_count == 4U);
    assert(create_surface_count == 1U);
    assert(clear_count == 1U);
    assert(viewport_count == 1U);
    assert(vertex_buffer_count == 1U);
    assert(draw_count == 1U && saw_vertex_payload);
    assert(destroy_count == 7U);
}

static void test_triangle_invalid_and_capacity_arguments(void) {
    uint32_t stream[NEXUS_VIRGL_TRIANGLE_MAX_DWORDS] = {0U};
    struct nexus_virgl_triangle_desc description = {
        .render_target_resource_id = 17U,
        .vertex_buffer_resource_id = 18U,
        .width = 320U,
        .height = 200U,
        .object_handles = {101U, 102U, 103U, 104U, 105U, 106U, 107U}
    };
    size_t dwords = 77U;
    assert(!nexus_virgl_encode_triangle(
        stream, 8U, &description, &dwords));
    assert(dwords == 77U);

    description.object_handles[6] = description.object_handles[5];
    assert(!nexus_virgl_encode_triangle(
        stream, NEXUS_VIRGL_TRIANGLE_MAX_DWORDS,
        &description, &dwords));

    description.object_handles[6] = 107U;
    description.width = 0U;
    assert(!nexus_virgl_encode_triangle(
        stream, NEXUS_VIRGL_TRIANGLE_MAX_DWORDS,
        &description, &dwords));

    description.width = 320U;
    description.height = 200U;
    description.vertex_buffer_resource_id =
        description.render_target_resource_id;
    assert(!nexus_virgl_encode_triangle(
        stream, NEXUS_VIRGL_TRIANGLE_MAX_DWORDS,
        &description, &dwords));

    assert(!nexus_virgl_encode_triangle(
        stream, NEXUS_VIRGL_TRIANGLE_MAX_DWORDS, NULL, &dwords));
    assert(!nexus_virgl_encode_triangle(
        stream, NEXUS_VIRGL_TRIANGLE_MAX_DWORDS, &description, NULL));
}


int main(void) {
    test_clear_stream_layout();
    test_bounds_and_invalid_arguments();
    test_triangle_draw_stream_layout();
    test_triangle_invalid_and_capacity_arguments();
    puts("NEXUS VIRGL CLEAR AND TRIANGLE DRAW PROTOCOL TESTS PASSED");
    return 0;
}
