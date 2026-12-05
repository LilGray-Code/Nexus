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

static void test_damage_upload_planner(void) {
    struct nexus_virgl_rect output[NEXUS_VIRGL_DAMAGE_MAX_REGIONS];
    size_t output_count = 99U;
    bool full_frame = true;

    assert(nexus_virgl_plan_damage_uploads(
        NULL, 0U, 100U, 100U, output,
        NEXUS_VIRGL_DAMAGE_MAX_REGIONS, &output_count, &full_frame));
    assert(output_count == 0U && !full_frame);

    const struct nexus_virgl_rect touching[] = {
        {0U, 0U, 20U, 20U}, {20U, 0U, 20U, 20U},
        {39U, 0U, 10U, 20U}
    };
    assert(nexus_virgl_plan_damage_uploads(
        touching, 3U, 100U, 100U, output,
        NEXUS_VIRGL_DAMAGE_MAX_REGIONS, &output_count, &full_frame));
    assert(output_count == 1U && !full_frame);
    assert(output[0].x == 0U && output[0].y == 0U);
    assert(output[0].width == 49U && output[0].height == 20U);

    const struct nexus_virgl_rect near[] = {
        {0U, 0U, 10U, 10U}, {11U, 0U, 10U, 10U}
    };
    assert(nexus_virgl_plan_damage_uploads(
        near, 2U, 100U, 100U, output,
        NEXUS_VIRGL_DAMAGE_MAX_REGIONS, &output_count, &full_frame));
    assert(output_count == 1U && output[0].width == 21U);

    const struct nexus_virgl_rect distant[] = {
        {0U, 0U, 10U, 10U}, {80U, 80U, 10U, 10U}
    };
    assert(nexus_virgl_plan_damage_uploads(
        distant, 2U, 100U, 100U, output,
        NEXUS_VIRGL_DAMAGE_MAX_REGIONS, &output_count, &full_frame));
    assert(output_count == 2U && !full_frame);

    const struct nexus_virgl_rect clipped[] = {
        {95U, 96U, 20U, 20U}, {100U, 0U, 1U, 1U},
        {0U, 0U, 0U, 10U}
    };
    assert(nexus_virgl_plan_damage_uploads(
        clipped, 3U, 100U, 100U, output,
        NEXUS_VIRGL_DAMAGE_MAX_REGIONS, &output_count, &full_frame));
    assert(output_count == 1U && !full_frame);
    assert(output[0].x == 95U && output[0].y == 96U);
    assert(output[0].width == 5U && output[0].height == 4U);

    const struct nexus_virgl_rect dense[] = {{5U, 5U, 70U, 70U}};
    assert(nexus_virgl_plan_damage_uploads(
        dense, 1U, 100U, 100U, output,
        NEXUS_VIRGL_DAMAGE_MAX_REGIONS, &output_count, &full_frame));
    assert(output_count == 1U && full_frame);
    assert(output[0].x == 0U && output[0].y == 0U &&
           output[0].width == 100U && output[0].height == 100U);

    const struct nexus_virgl_rect many[] = {
        {0U,0U,1U,1U},{10U,0U,1U,1U},{20U,0U,1U,1U},
        {30U,0U,1U,1U},{40U,0U,1U,1U},{50U,0U,1U,1U},
        {60U,0U,1U,1U},{70U,0U,1U,1U}
    };
    assert(nexus_virgl_plan_damage_uploads(
        many, 8U, 100U, 100U, output,
        NEXUS_VIRGL_DAMAGE_MAX_REGIONS, &output_count, &full_frame));
    assert(output_count == 1U && full_frame);

    output_count = 77U;
    full_frame = true;
    assert(!nexus_virgl_plan_damage_uploads(
        distant, 2U, 100U, 100U, output, 1U,
        &output_count, &full_frame));
    assert(output_count == 0U && !full_frame);
    assert(!nexus_virgl_plan_damage_uploads(
        touching, NEXUS_VIRGL_DAMAGE_MAX_REGIONS + 1U,
        100U, 100U, output, NEXUS_VIRGL_DAMAGE_MAX_REGIONS,
        &output_count, &full_frame));
    assert(!nexus_virgl_plan_damage_uploads(
        touching, 3U, 0U, 100U, output,
        NEXUS_VIRGL_DAMAGE_MAX_REGIONS, &output_count, &full_frame));
}

static void test_depth_tested_textured_mesh_stream(void) {
    uint32_t stream[NEXUS_VIRGL_TEXTURED_MESH_MAX_DWORDS] = {0U};
    const uint32_t clear[4] = {0U, 0U, 0U, 0x3F800000U};
    size_t dwords = 0U;
    assert(nexus_virgl_encode_textured_mesh(
        stream, NEXUS_VIRGL_TEXTURED_MESH_MAX_DWORDS,
        2U, 3U, 4U, 5U, 1280U, 720U, 6U, clear, &dwords));
    assert(dwords > 100U && dwords < NEXUS_VIRGL_TEXTURED_MESH_MAX_DWORDS);
    bool depth_surface = false, color_surface = false, dsa = false;
    bool sampler_view = false, sampler_state = false;
    bool framebuffer_depth = false, vertex_layout = false, draw = false;
    bool destroyed_sampler_view = false, destroyed_sampler_state = false;
    bool destroyed_vertex_layout = false, destroyed_rasterizer = false;
    bool destroyed_blend = false, destroyed_dsa = false;
    bool destroyed_vertex_shader = false, destroyed_fragment_shader = false;
    bool destroyed_color_surface = false, destroyed_depth_surface = false;
    bool unbound_sampler_view = false, unbound_sampler_state = false;
    bool unbound_vertex_shader = false, unbound_fragment_shader = false;
    bool destroyed_sampler_view = false, destroyed_sampler_state = false;
    bool destroyed_vertex_layout = false, destroyed_rasterizer = false;
    bool destroyed_blend = false, destroyed_dsa = false;
    bool destroyed_vertex_shader = false, destroyed_fragment_shader = false;
    bool destroyed_color_surface = false, destroyed_depth_surface = false;
    size_t cursor = 0U;
    while (cursor < dwords) {
        const uint32_t header = stream[cursor];
        const uint32_t cmd = header & 0xFFU;
        const uint32_t obj = (header >> 8) & 0xFFU;
        const uint32_t payload = header >> 16;
        assert((uint64_t)cursor + payload + 1U <= dwords);
        if (cmd == 1U && obj == 8U) {
            assert(payload == 5U);
            if (stream[cursor + 1U] == 49U) {
                assert(stream[cursor + 2U] == 2U);
                assert(stream[cursor + 3U] == NEXUS_VIRGL_FORMAT_B8G8R8A8_UNORM);
                color_surface = true;
            } else if (stream[cursor + 1U] == 50U) {
                assert(stream[cursor + 2U] == 3U);
                assert(stream[cursor + 3U] == NEXUS_VIRGL_FORMAT_Z32_FLOAT);
                depth_surface = true;
            }
        }
        if (cmd == 1U && obj == 3U) {
            assert(payload == 5U);
            assert((stream[cursor + 2U] & 0xFU) == 0xFU);
            dsa = true;
        }
        if (cmd == 1U && obj == 6U) {
            assert(payload == 6U);
            assert(stream[cursor + 2U] == 5U);
            assert(stream[cursor + 3U] ==
                   (NEXUS_VIRGL_FORMAT_B8G8R8A8_UNORM |
                    (NEXUS_VIRGL_PIPE_TEXTURE_2D << 24)));
            sampler_view = true;
        }
        if (cmd == 1U && obj == 7U) {
            assert(payload == 9U);
            sampler_state = true;
        }
        if (cmd == 5U && payload == 3U) {
            assert(stream[cursor + 1U] == 1U);
            assert(stream[cursor + 2U] == 50U);
            assert(stream[cursor + 3U] == 49U);
            framebuffer_depth = true;
        }
        if (cmd == 1U && obj == 5U) {
            assert(payload == 9U);
            assert(stream[cursor + 5U] == NEXUS_VIRGL_FORMAT_R32G32B32_FLOAT);
            assert(stream[cursor + 9U] == NEXUS_VIRGL_FORMAT_R32G32_FLOAT);
            vertex_layout = true;
        }
        if (cmd == 8U) {
            assert(payload == 12U);
            assert(stream[cursor + 2U] == 6U);
            assert(stream[cursor + 3U] == NEXUS_VIRGL_PIPE_PRIMITIVE_TRIANGLES);
            assert(stream[cursor + 11U] == 5U);
            draw = true;
        }
        if (cmd == 3U && payload == 1U) {
            const uint32_t handle = stream[cursor + 1U];
            if (obj == 6U && handle == 47U) destroyed_sampler_view = true;
            if (obj == 7U && handle == 48U) destroyed_sampler_state = true;
            if (obj == 5U && handle == 43U) destroyed_vertex_layout = true;
            if (obj == 2U && handle == 44U) destroyed_rasterizer = true;
            if (obj == 1U && handle == 45U) destroyed_blend = true;
            if (obj == 3U && handle == 46U) destroyed_dsa = true;
            if (obj == 4U && handle == 41U) destroyed_vertex_shader = true;
            if (obj == 4U && handle == 42U) destroyed_fragment_shader = true;
            if (obj == 8U && handle == 49U) destroyed_color_surface = true;
            if (obj == 8U && handle == 50U) destroyed_depth_surface = true;
        }
        if (cmd == 10U && payload == 3U &&
            stream[cursor + 1U] == 1U &&
            stream[cursor + 2U] == 0U &&
            stream[cursor + 3U] == 0U)
            unbound_sampler_view = true;
        if (cmd == 18U && payload == 3U &&
            stream[cursor + 1U] == 1U &&
            stream[cursor + 2U] == 0U &&
            stream[cursor + 3U] == 0U)
            unbound_sampler_state = true;
        if (cmd == 31U && payload == 2U && stream[cursor + 1U] == 0U) {
            if (stream[cursor + 2U] == 0U) unbound_vertex_shader = true;
            if (stream[cursor + 2U] == 1U) unbound_fragment_shader = true;
        }
        if (cmd == 3U && payload == 1U) {
            const uint32_t handle = stream[cursor + 1U];
            if (obj == 6U && handle == 47U) destroyed_sampler_view = true;
            if (obj == 7U && handle == 48U) destroyed_sampler_state = true;
            if (obj == 5U && handle == 43U) destroyed_vertex_layout = true;
            if (obj == 2U && handle == 44U) destroyed_rasterizer = true;
            if (obj == 1U && handle == 45U) destroyed_blend = true;
            if (obj == 3U && handle == 46U) destroyed_dsa = true;
            if (obj == 4U && handle == 41U) destroyed_vertex_shader = true;
            if (obj == 4U && handle == 42U) destroyed_fragment_shader = true;
            if (obj == 8U && handle == 49U) destroyed_color_surface = true;
            if (obj == 8U && handle == 50U) destroyed_depth_surface = true;
        }
        cursor += payload + 1U;
    }
    assert(cursor == dwords);
    assert(depth_surface && color_surface && dsa && sampler_view &&
           sampler_state && framebuffer_depth && vertex_layout && draw);
    assert(destroyed_sampler_view && destroyed_sampler_state &&
           destroyed_vertex_layout && destroyed_rasterizer &&
           destroyed_blend && destroyed_dsa &&
           destroyed_vertex_shader && destroyed_fragment_shader &&
           destroyed_color_surface && destroyed_depth_surface);
    assert(unbound_sampler_view && unbound_sampler_state &&
           unbound_vertex_shader && unbound_fragment_shader);
    assert(destroyed_sampler_view && destroyed_sampler_state &&
           destroyed_vertex_layout && destroyed_rasterizer &&
           destroyed_blend && destroyed_dsa &&
           destroyed_vertex_shader && destroyed_fragment_shader &&
           destroyed_color_surface && destroyed_depth_surface);
    size_t unchanged = 123U;
    assert(!nexus_virgl_encode_textured_mesh(
        stream, NEXUS_VIRGL_TEXTURED_MESH_MAX_DWORDS,
        2U, 2U, 4U, 5U, 1280U, 720U, 3U, clear, &unchanged));
    assert(unchanged == 123U);
    assert(!nexus_virgl_encode_textured_mesh(
        stream, 16U, 2U, 3U, 4U, 5U, 1280U, 720U, 3U, clear, &unchanged));
}
int main(void) {
    test_depth_tested_textured_mesh_stream();
    test_damage_upload_planner();
    test_depth_tested_color_mesh_stream();
    test_textured_quad_uses_normalized_uvs();
    test_clear_stream_layout();
    test_textured_quad_stream();
    test_bounds_and_invalid_arguments();
    puts("NEXUS VIRGL TEXTURED 3D MESH, DEPTH, DAMAGE AND DESKTOP TESTS PASSED");
    return 0;
}
