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
        10U, 2U, 4U, 3U, 1920U, 1081U, &dwords));
    assert(dwords > 80U && dwords < NEXUS_VIRGL_TEXTURED_QUAD_MAX_DWORDS);

    /* The builder emits a dword-aligned, length-delimited stream. */
    size_t cursor = 0U;
    size_t commands = 0U;
    bool found_vertex_shader = false;
    bool found_fragment_shader = false;
    bool found_texture_view = false;
    bool found_viewport = false;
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
            assert((stream[cursor + 3U] & 0x00FFFFFFU) == 1U);
            assert((stream[cursor + 3U] >> 24) == 2U);
            found_texture_view = true;
        }
        if (command == 4U) {
            assert(object == 0U && payload == 7U);
            assert(stream[cursor + 1U] == 0U);
            /* 960.0, 540.5, 0.5 repeated for scale and translation. */
            assert(stream[cursor + 2U] == 0x44700000U);
            assert(stream[cursor + 3U] == 0x44072000U);
            assert(stream[cursor + 4U] == 0x3F000000U);
            assert(stream[cursor + 5U] == 0x44700000U);
            assert(stream[cursor + 6U] == 0x44072000U);
            assert(stream[cursor + 7U] == 0x3F000000U);
            found_viewport = true;
        }
        if (command == 8U) {
            assert(object == 0U && payload == 12U);
            assert(stream[cursor + 2U] == 6U);
            assert(stream[cursor + 3U] == 4U);
            assert(stream[cursor + 4U] == 0U); /* non-indexed */
            assert(stream[cursor + 5U] == 1U); /* one instance */
            assert(stream[cursor + 10U] == 0U); /* min vertex */
            assert(stream[cursor + 11U] == 5U); /* max vertex: six vertices */
            assert(stream[cursor + 12U] == 0U); /* no stream-output count */
            found_draw = true;
        }
        cursor += 1U + payload;
        ++commands;
    }
    assert(cursor == dwords);
    assert(commands >= 16U);
    assert(found_vertex_shader && found_fragment_shader);
    assert(found_texture_view && found_viewport && found_draw);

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

static void test_textured_quad_uses_normalized_uvs(void) {
    uint32_t vertices[30];
    assert(nexus_virgl_encode_textured_quad_vertices(
        vertices, 30U, 1920U, 1080U));
    assert(vertices[3] == 0U && vertices[4] == 0x3F800000U);
    assert(vertices[8] == 0x3F800000U && vertices[9] == 0x3F800000U);
    assert(vertices[13] == 0x3F800000U && vertices[14] == 0U);
    assert(vertices[28] == 0U && vertices[29] == 0U);
    assert(!nexus_virgl_encode_textured_quad_vertices(
        vertices, 29U, 1920U, 1080U));
    assert(!nexus_virgl_encode_textured_quad_vertices(
        vertices, 30U, 0U, 1080U));
    assert(!nexus_virgl_encode_textured_quad_vertices(
        vertices, 30U, 16385U, 1080U));
}


static void test_depth_tested_color_mesh_stream(void) {
    assert(NEXUS_VIRGL_PIPE_BIND_DEPTH_STENCIL == 1U);
    assert(NEXUS_VIRGL_PIPE_BIND_RENDER_TARGET == 2U);
    assert(NEXUS_VIRGL_PIPE_CLEAR_DEPTH == 1U);
    assert(NEXUS_VIRGL_PIPE_CLEAR_COLOR0 == 4U);
    uint32_t stream[NEXUS_VIRGL_COLOR_MESH_MAX_DWORDS] = {0U};
    const uint32_t clear[4] = {0U, 0U, 0U, 0x3F800000U};
    size_t dwords = 0U;
    assert(nexus_virgl_encode_color_mesh(
        stream, NEXUS_VIRGL_COLOR_MESH_MAX_DWORDS,
        2U, 3U, 4U, 1280U, 720U, 6U, clear, &dwords));
    assert(dwords > 80U && dwords < NEXUS_VIRGL_COLOR_MESH_MAX_DWORDS);
    bool dsa = false, depth = false, framebuffer = false;
    bool clear_depth = false, vertex_layout = false, draw = false;
    size_t cursor = 0U;
    while (cursor < dwords) {
        const uint32_t header = stream[cursor];
        const uint32_t cmd = header & 0xFFU;
        const uint32_t obj = (header >> 8) & 0xFFU;
        const uint32_t payload = header >> 16;
        assert((uint64_t)cursor + payload + 1U <= dwords);
        if (cmd == 1U && obj == 3U) {
            assert(payload == 5U);
            assert((stream[cursor + 2U] & 0xFU) == 0xFU);
            dsa = true;
        }
        if (cmd == 1U && obj == 8U && stream[cursor + 1U] == 38U) {
            assert(stream[cursor + 2U] == 3U);
            assert(stream[cursor + 3U] == NEXUS_VIRGL_FORMAT_Z32_FLOAT);
            depth = true;
        }
        if (cmd == 5U && payload == 3U) {
            assert(stream[cursor + 1U] == 1U);
            assert(stream[cursor + 2U] == 38U);
            assert(stream[cursor + 3U] == 37U);
            framebuffer = true;
        }
        if (cmd == 7U) {
            assert(payload == 8U);
            assert(stream[cursor + 1U] ==
              (NEXUS_VIRGL_PIPE_CLEAR_COLOR0 | NEXUS_VIRGL_PIPE_CLEAR_DEPTH));
            clear_depth = true;
        }
        if (cmd == 1U && obj == 5U) {
            assert(payload == 9U && stream[cursor + 1U] == 33U);
            assert(stream[cursor + 5U] == NEXUS_VIRGL_FORMAT_R32G32B32A32_FLOAT);
            assert(stream[cursor + 9U] == NEXUS_VIRGL_FORMAT_R8G8B8A8_UNORM);
            vertex_layout = true;
        }
        if (cmd == 8U) {
            assert(payload == 12U);
            assert(stream[cursor + 2U] == 6U);
            assert(stream[cursor + 3U] == 4U);
            assert(stream[cursor + 5U] == 1U);
            assert(stream[cursor + 11U] == 5U);
            draw = true;
        }
        cursor += payload + 1U;
    }
    assert(cursor == dwords);
    assert(dsa && depth && framebuffer && clear_depth && vertex_layout && draw);
    size_t unchanged = 99U;
    assert(!nexus_virgl_encode_color_mesh(
        stream, NEXUS_VIRGL_COLOR_MESH_MAX_DWORDS,
        2U, 2U, 4U, 1280U, 720U, 3U, clear, &unchanged));
    assert(unchanged == 99U);
    assert(!nexus_virgl_encode_color_mesh(
        stream, NEXUS_VIRGL_COLOR_MESH_MAX_DWORDS,
        2U, 3U, 4U, 1280U, 720U, 4U, clear, &unchanged));
    assert(!nexus_virgl_encode_color_mesh(
        stream, NEXUS_VIRGL_COLOR_MESH_MAX_DWORDS,
        2U, 3U, 4U, 1280U, 720U, 0U, clear, &unchanged));
    assert(!nexus_virgl_encode_color_mesh(
        stream, 16U, 2U, 3U, 4U, 1280U, 720U, 3U, clear, &unchanged));
}
int main(void) {
    test_depth_tested_color_mesh_stream();
    test_textured_quad_uses_normalized_uvs();
    test_clear_stream_layout();
    test_textured_quad_stream();
    test_bounds_and_invalid_arguments();
    puts("NEXUS VIRGL 3D MESH AND DESKTOP PROTOCOL TESTS PASSED");
    return 0;
}
