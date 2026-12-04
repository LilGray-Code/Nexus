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


static void test_textured_quad_stream(void) {
    uint32_t stream[NEXUS_VIRGL_TEXTURED_QUAD_MAX_DWORDS] = {0U};
    size_t dwords = 0U;
    assert(nexus_virgl_encode_textured_quad(
        stream, NEXUS_VIRGL_TEXTURED_QUAD_MAX_DWORDS,
        10U, 2U, 4U, 3U, 1920U, 1080U, &dwords));
    assert(dwords > 80U && dwords < NEXUS_VIRGL_TEXTURED_QUAD_MAX_DWORDS);

    /* The builder emits a dword-aligned, length-delimited stream. */
    size_t cursor = 0U;
    size_t commands = 0U;
    bool found_vertex_shader = false;
    bool found_fragment_shader = false;
    bool found_texture_view = false;
    bool found_draw = false;
    while (cursor < dwords) {
        const uint32_t header = stream[cursor];
        const uint32_t command = header & 0xFFU;
        const uint32_t object = (header >> 8) & 0xFFU;
        const uint32_t payload = header >> 16;
        assert((uint64_t)cursor + 1U + payload <= dwords);
        if (command == 1U && object == 4U) {
            assert(payload >= 6U);
            const uint32_t shader_type = stream[cursor + 2U];
            if (shader_type == 0U) found_vertex_shader = true;
            if (shader_type == 1U) found_fragment_shader = true;
        }
        if (command == 1U && object == 6U) {
            assert(payload == 6U);
            assert(stream[cursor + 2U] == 3U);
            assert(stream[cursor + 3U] == 1U);
            found_texture_view = true;
        }
        if (command == 4U) {
            assert(object == 0U && payload == 7U);
            assert(stream[cursor + 1U] == 0U);
            /* 1920x1080 produces exact 960x540 binary32 viewport halves. */
            assert(stream[cursor + 2U] == 0x44700000U);
            assert(stream[cursor + 3U] == 0x44070000U);
            assert(stream[cursor + 4U] == 0x3F000000U);
        }
        if (command == 8U) {
            assert(object == 0U && payload == 12U);
            assert(stream[cursor + 2U] == 6U);
            assert(stream[cursor + 3U] == 4U);
            found_draw = true;
        }
        cursor += 1U + payload;
        ++commands;
    }
    assert(cursor == dwords);
    assert(commands >= 16U);
    assert(found_vertex_shader && found_fragment_shader);
    assert(found_texture_view && found_draw);

    /* Capacity and invalid arguments must fail without changing the result. */
    size_t unchanged = 77U;
    assert(!nexus_virgl_encode_textured_quad(
        stream, 8U, 10U, 2U, 4U, 3U, 1920U, 1080U, &unchanged));
    assert(unchanged == 77U);
    assert(!nexus_virgl_encode_textured_quad(
        stream, NEXUS_VIRGL_TEXTURED_QUAD_MAX_DWORDS,
        0U, 2U, 4U, 3U, 1920U, 1080U, &unchanged));
    assert(!nexus_virgl_encode_textured_quad(
        stream, NEXUS_VIRGL_TEXTURED_QUAD_MAX_DWORDS,
        10U, 2U, 4U, 3U, 0U, 1080U, &unchanged));
}


static void test_textured_quad_persistent_frame_stream(void) {
    uint32_t stream[NEXUS_VIRGL_TEXTURED_QUAD_DRAW_DWORDS] = {0U};
    size_t dwords = 0U;
    assert(nexus_virgl_encode_textured_quad_frame(
        stream, NEXUS_VIRGL_TEXTURED_QUAD_DRAW_DWORDS,
        10U, 4U, 1920U, 1080U, &dwords));
    assert(dwords == NEXUS_VIRGL_TEXTURED_QUAD_DRAW_DWORDS);

    size_t cursor = 0U;
    size_t commands = 0U;
    bool saw_framebuffer = false;
    bool saw_viewport = false;
    bool saw_vertex_buffers = false;
    bool saw_draw = false;
    while (cursor < dwords) {
        const uint32_t header = stream[cursor];
        const uint32_t command = header & 0xFFU;
        const uint32_t object = (header >> 8) & 0xFFU;
        const uint32_t payload = header >> 16;
        assert((uint64_t)cursor + 1U + payload <= dwords);
        /* Repeated frame packets must never recreate persistent objects. */
        assert(command != 1U && command != 2U);
        if (command == 5U) {
            assert(object == 0U && payload == 3U);
            assert(stream[cursor + 1U] == 1U);
            assert(stream[cursor + 3U] == 10U);
            saw_framebuffer = true;
        } else if (command == 4U) {
            assert(object == 0U && payload == 7U);
            assert(stream[cursor + 2U] == 0x44700000U);
            assert(stream[cursor + 3U] == 0x44070000U);
            saw_viewport = true;
        } else if (command == 6U) {
            assert(object == 0U && payload == 3U);
            assert(stream[cursor + 1U] == 20U);
            assert(stream[cursor + 3U] == 4U);
            saw_vertex_buffers = true;
        } else if (command == 8U) {
            assert(object == 0U && payload == 12U);
            assert(stream[cursor + 2U] == 6U);
            assert(stream[cursor + 3U] == 4U);
            saw_draw = true;
        } else {
            assert(false && "unexpected command in persistent draw stream");
        }
        cursor += 1U + payload;
        ++commands;
    }
    assert(cursor == dwords && commands == 4U);
    assert(saw_framebuffer && saw_viewport &&
           saw_vertex_buffers && saw_draw);

    size_t unchanged = 99U;
    assert(!nexus_virgl_encode_textured_quad_frame(
        stream, NEXUS_VIRGL_TEXTURED_QUAD_DRAW_DWORDS - 1U,
        10U, 4U, 1920U, 1080U, &unchanged));
    assert(unchanged == 99U);
    assert(!nexus_virgl_encode_textured_quad_frame(
        stream, NEXUS_VIRGL_TEXTURED_QUAD_DRAW_DWORDS,
        0U, 4U, 1920U, 1080U, &unchanged));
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

int main(void) {
    test_clear_stream_layout();
    test_textured_quad_stream();
    test_textured_quad_persistent_frame_stream();
    test_bounds_and_invalid_arguments();
    puts("NEXUS VIRGL CLEAR PROTOCOL TESTS PASSED");
    return 0;
}
