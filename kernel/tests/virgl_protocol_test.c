#include "virgl_protocol.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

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

static void test_bgra_readback_conversion(void) {
    const volatile uint8_t host_pixels[] = {
        0x30U, 0x20U, 0x10U, 0xFFU, 0x60U, 0x50U, 0x40U, 0xFFU,
        0xEEU, 0xEEU, 0xEEU, 0xEEU,
        0x90U, 0x80U, 0x70U, 0xFFU, 0xC0U, 0xB0U, 0xA0U, 0xFFU,
        0xEEU, 0xEEU, 0xEEU, 0xEEU
    };
    uint8_t rgba[16U];
    assert(nexus_virgl_convert_bgra8_to_rgba8(
        host_pixels, 12U, 2U, 2U, rgba, sizeof(rgba)));
    const uint8_t expected[16U] = {
        0x10U, 0x20U, 0x30U, 0xFFU, 0x40U, 0x50U, 0x60U, 0xFFU,
        0x70U, 0x80U, 0x90U, 0xFFU, 0xA0U, 0xB0U, 0xC0U, 0xFFU
    };
    for (size_t i = 0U; i < sizeof(expected); ++i)
        assert(rgba[i] == expected[i]);

    assert(!nexus_virgl_convert_bgra8_to_rgba8(
        host_pixels, 7U, 2U, 2U, rgba, sizeof(rgba)));
    assert(!nexus_virgl_convert_bgra8_to_rgba8(
        host_pixels, 12U, 2U, 2U, rgba, sizeof(rgba) - 1U));
    assert(!nexus_virgl_convert_bgra8_to_rgba8(
        NULL, 12U, 2U, 2U, rgba, sizeof(rgba)));
}


static uint32_t test_float_bits(float value) {
    union { float f; uint32_t u; } bits;
    bits.f = value;
    return bits.u;
}

static void test_triangle_stream_encodes_shader_pipeline_and_draw(void) {
    uint32_t stream[512];
    size_t dwords = 0U;
    const uint32_t test_rgba[4] = {
        0x3E800000U, 0x3F000000U, 0x3F400000U, 0x3F800000U
    };
    assert(nexus_virgl_encode_triangle_rgba32(
        stream, 512U, 2U, 3U, 16U, 16U, test_rgba, &dwords));
    assert(dwords > 100U && dwords < 512U);

    size_t i = 0U;
    const char vertex_shader[] =
        "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\n"
        "MOV OUT[0], IN[0]\nEND\n";
    const size_t vertex_shader_dwords = (sizeof(vertex_shader) + 3U) / 4U;
    assert(stream[i] == (1U | (NEXUS_VIRGL_OBJECT_SHADER << 8) |
                         (uint32_t)(5U + vertex_shader_dwords) << 16));
    assert(stream[i + 1U] == 11U && stream[i + 2U] == 0U);
    assert(stream[i + 3U] == sizeof(vertex_shader) &&
           stream[i + 4U] == sizeof(vertex_shader));
    i += 1U + (size_t)((stream[i] >> 16) & 0xFFFFU);
    assert(stream[i] == (NEXUS_VIRGL_CMD_BIND_SHADER | (2U << 16)));
    assert(stream[i + 1U] == 11U && stream[i + 2U] == 0U);
    i += 3U;

    const char fragment_shader[] =
        "FRAG\nDCL CONST[0]\nDCL OUT[0], COLOR\n"
        "MOV OUT[0], CONST[0]\nEND\n";
    const size_t fragment_shader_dwords = (sizeof(fragment_shader) + 3U) / 4U;
    assert((stream[i] & 0xFFU) == 1U);
    assert(((stream[i] >> 8) & 0xFFU) == NEXUS_VIRGL_OBJECT_SHADER);
    assert(((stream[i] >> 16) & 0xFFFFU) ==
           5U + fragment_shader_dwords);
    assert(stream[i + 1U] == 12U && stream[i + 2U] == 1U);
    assert(stream[i + 3U] == sizeof(fragment_shader) &&
           stream[i + 4U] == sizeof(fragment_shader));
    i += 1U + (size_t)((stream[i] >> 16) & 0xFFFFU);
    assert(stream[i] == (NEXUS_VIRGL_CMD_BIND_SHADER | (2U << 16)));
    assert(stream[i + 1U] == 12U && stream[i + 2U] == 1U);
    i += 3U;

    /* Fragment constant buffer: shader type, slot, then four float bit words. */
    assert(stream[i] ==
           (NEXUS_VIRGL_CMD_SET_CONSTANT_BUFFER | (6U << 16)));
    assert(stream[i + 1U] == 1U && stream[i + 2U] == 0U);
    for (size_t channel = 0U; channel < 4U; ++channel)
        assert(stream[i + 3U + channel] == test_rgba[channel]);
    i += 7U;

    assert(stream[i] == (1U | (NEXUS_VIRGL_OBJECT_SURFACE << 8) |
                         (5U << 16)));
    assert(stream[i + 1U] == 10U && stream[i + 2U] == 2U);
    assert(stream[i + 3U] == 1U);
    i += 6U;

    assert(stream[i] == (1U | (NEXUS_VIRGL_OBJECT_VERTEX_ELEMENTS << 8) |
                         (5U << 16)));
    assert(stream[i + 1U] == 13U && stream[i + 5U] ==
           NEXUS_VIRGL_FORMAT_R32G32B32_FLOAT);
    i += 6U;
    assert(stream[i] == (NEXUS_VIRGL_CMD_BIND_OBJECT |
                         (NEXUS_VIRGL_OBJECT_VERTEX_ELEMENTS << 8) |
                         (1U << 16)));
    i += 2U;

    /* The remaining stream contains raster, blend, DSA, framebuffer,
     * viewport, vertex-buffer and the final 3-vertex draw command.
     */
    size_t draw_index = dwords;
    for (size_t j = i; j < dwords; ++j) {
        if ((stream[j] & 0xFFU) == NEXUS_VIRGL_CMD_DRAW_VBO) {
            draw_index = j;
            break;
        }
    }
    const size_t draw_end = draw_index + 13U;
    assert(draw_end + NEXUS_VIRGL_TRIANGLE_CLEANUP_DWORDS == dwords);
    assert(((stream[draw_index] >> 16) & 0xFFFFU) == 12U);
    assert(stream[draw_index + 1U] == 0U);
    assert(stream[draw_index + 2U] == 3U);
    assert(stream[draw_index + 3U] == NEXUS_VIRGL_PIPE_PRIM_TRIANGLES);
    assert(stream[draw_index + 4U] == 0U);
    assert(stream[draw_index + 5U] == 1U);
    assert(stream[draw_index + 11U] == 2U);
    assert(stream[draw_index + 12U] == 0U);

    /*
     * Each draw releases all resource bindings and destroys its fixed
     * temporary objects. This makes subsequent draws safe in the same
     * Virgl context instead of leaking or colliding with stale handles.
     */
    size_t cleanup = draw_end;
    assert(stream[cleanup++] ==
           (NEXUS_VIRGL_CMD_SET_VERTEX_BUFFERS));
    assert(stream[cleanup++] ==
           (5U | (2U << 16)));
    assert(stream[cleanup++] == 0U);
    assert(stream[cleanup++] == 0U);

    assert(stream[cleanup++] ==
           (NEXUS_VIRGL_CMD_BIND_SHADER | (2U << 16)));
    assert(stream[cleanup++] == 0U && stream[cleanup++] == 1U);
    assert(stream[cleanup++] ==
           (NEXUS_VIRGL_CMD_BIND_SHADER | (2U << 16)));
    assert(stream[cleanup++] == 0U && stream[cleanup++] == 0U);

    const uint32_t unbound_types[] = {
        NEXUS_VIRGL_OBJECT_VERTEX_ELEMENTS,
        NEXUS_VIRGL_OBJECT_DSA,
        NEXUS_VIRGL_OBJECT_RASTERIZER,
        NEXUS_VIRGL_OBJECT_BLEND
    };
    for (size_t i = 0U; i < sizeof(unbound_types) / sizeof(unbound_types[0]); ++i) {
        assert(stream[cleanup++] ==
            (NEXUS_VIRGL_CMD_BIND_OBJECT |
             (unbound_types[i] << 8) | (1U << 16)));
        assert(stream[cleanup++] == 0U);
    }

    const uint32_t destroyed_types[] = {
        NEXUS_VIRGL_OBJECT_SHADER,
        NEXUS_VIRGL_OBJECT_SHADER,
        NEXUS_VIRGL_OBJECT_VERTEX_ELEMENTS,
        NEXUS_VIRGL_OBJECT_DSA,
        NEXUS_VIRGL_OBJECT_RASTERIZER,
        NEXUS_VIRGL_OBJECT_BLEND,
        NEXUS_VIRGL_OBJECT_SURFACE
    };
    const uint32_t destroyed_handles[] = {
        12U, 11U, 13U, 16U, 14U, 15U, 10U
    };
    for (size_t i = 0U; i < sizeof(destroyed_types) / sizeof(destroyed_types[0]); ++i) {
        assert(stream[cleanup++] ==
            (NEXUS_VIRGL_CMD_DESTROY_OBJECT |
             (destroyed_types[i] << 8) | (1U << 16)));
        assert(stream[cleanup++] == destroyed_handles[i]);
    }
    assert(cleanup == dwords);

    const uint32_t expected_viewport[] = {
        test_float_bits(8.0f), test_float_bits(8.0f),
        test_float_bits(0.5f), test_float_bits(8.0f),
        test_float_bits(8.0f), test_float_bits(0.5f)
    };
    bool viewport_found = false;
    for (size_t j = i; j + 7U < draw_index; ++j) {
        if ((stream[j] & 0xFFU) == NEXUS_VIRGL_CMD_SET_VIEWPORT_STATE) {
            for (size_t k = 0U; k < 6U; ++k)
                assert(stream[j + 2U + k] == expected_viewport[k]);
            viewport_found = true;
            break;
        }
    }
    assert(viewport_found);
}

static void test_batched_triangle_stream_uses_full_vertex_range(void) {
    uint32_t stream[512U];
    size_t dwords = 0U;
    const uint32_t rgba[4] = {
        0x3F800000U, 0x3F000000U, 0U, 0x3F800000U
    };
    assert(nexus_virgl_encode_triangles_rgba32(
        stream, 512U, 2U, 3U, 6U, 32U, 24U, rgba, &dwords));
    size_t draw = dwords;
    for (size_t i = 0U; i < dwords; ++i) {
        if ((stream[i] & 0xFFU) == NEXUS_VIRGL_CMD_DRAW_VBO) {
            draw = i;
            break;
        }
    }
    assert(draw + 13U + NEXUS_VIRGL_TRIANGLE_CLEANUP_DWORDS == dwords);
    assert(((stream[draw] >> 16) & 0xFFFFU) == 12U);
    assert(stream[draw + 2U] == 6U);
    assert(stream[draw + 3U] == NEXUS_VIRGL_PIPE_PRIM_TRIANGLES);
    assert(stream[draw + 11U] == 5U);
    assert(stream[draw + 13U] == NEXUS_VIRGL_CMD_SET_VERTEX_BUFFERS);

    assert(!nexus_virgl_encode_triangles_rgba32(
        stream, 512U, 2U, 3U, 0U, 32U, 24U, rgba, &dwords));
    assert(!nexus_virgl_encode_triangles_rgba32(
        stream, 512U, 2U, 3U, 4U, 32U, 24U, rgba, &dwords));
    assert(!nexus_virgl_encode_triangles_rgba32(
        stream, 512U, 2U, 3U, 6U, 32U, 24U, NULL, &dwords));
}

static void test_custom_tgsi_pipeline_is_bounded_and_encoded(void) {
    uint32_t stream[512U];
    size_t dwords = 0U;
    const char vertex[] =
        "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\n"
        "MOV OUT[0], IN[0]\nEND\n";
    const char fragment[] =
        "FRAG\nDCL CONST[0]\nDCL OUT[0], COLOR\n"
        "MOV OUT[0], CONST[0]\nEND\n";
    const uint32_t rgba[4] = {
        0x3F000000U, 0x3E800000U, 0x3F400000U, 0x3F800000U
    };
    assert(nexus_virgl_encode_triangles_tgsi_rgba32(
        stream, 512U, 2U, 3U, 3U, 16U, 16U,
        vertex, fragment, rgba, &dwords));
    assert(dwords > 100U && dwords < 512U);
    assert(stream[3U] == sizeof(vertex));
    assert(stream[4U] == sizeof(vertex));

    char oversized[NEXUS_VIRGL_MAX_SHADER_TEXT_BYTES + 1U];
    for (size_t i = 0U; i < sizeof(oversized) - 1U; ++i)
        oversized[i] = 'X';
    oversized[sizeof(oversized) - 1U] = '\0';
    assert(!nexus_virgl_encode_triangles_tgsi_rgba32(
        stream, 512U, 2U, 3U, 3U, 16U, 16U,
        oversized, fragment, rgba, &dwords));
    assert(!nexus_virgl_encode_triangles_tgsi_rgba32(
        stream, 512U, 2U, 3U, 3U, 16U, 16U,
        vertex, NULL, rgba, &dwords));
    assert(!nexus_virgl_encode_triangles_tgsi_rgba32(
        stream, 512U, 2U, 3U, 3U, 16U, 16U,
        fragment, fragment, rgba, &dwords));
    const uint32_t invalid_rgba[4] = {
        0x3F800000U, 0x7FC00000U, 0U, 0x3F800000U
    };
    assert(!nexus_virgl_encode_triangles_tgsi_rgba32(
        stream, 512U, 2U, 3U, 3U, 16U, 16U,
        vertex, fragment, invalid_rgba, &dwords));
}

static void test_interleaved_vertex_layout_encodes_multiple_attributes(void) {
    uint32_t stream[768U];
    size_t dwords = 0U;
    const char vertex[] =
        "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\n"
        "DCL OUT[1], COLOR\nMOV OUT[0], IN[0]\nMOV OUT[1], IN[1]\nEND\n";
    const char fragment[] =
        "FRAG\nDCL IN[0], COLOR\nDCL OUT[0], COLOR\n"
        "MOV OUT[0], IN[0]\nEND\n";
    const uint32_t rgba[4] = {
        0x3F800000U, 0x3F800000U, 0x3F800000U, 0x3F800000U
    };
    const struct nexus_virgl_vertex_element elements[2] = {
        {
            .src_offset = 0U,
            .instance_divisor = 0U,
            .vertex_buffer_index = 0U,
            .src_format = NEXUS_VIRGL_FORMAT_R32G32B32_FLOAT
        },
        {
            .src_offset = 12U,
            .instance_divisor = 0U,
            .vertex_buffer_index = 0U,
            .src_format = NEXUS_VIRGL_FORMAT_R32G32B32A32_FLOAT
        }
    };

    assert(nexus_virgl_encode_triangles_tgsi_layout_rgba32(
        stream, 768U, 2U, 3U, 3U, 28U, elements, 2U,
        16U, 16U, vertex, fragment, rgba, &dwords));
    assert(dwords > 100U && dwords < 768U);

    size_t vertex_elements_command = dwords;
    for (size_t i = 0U; i < dwords;) {
        const uint32_t header = stream[i];
        const uint32_t opcode = header & 0xFFU;
        const uint32_t object = (header >> 8U) & 0xFFU;
        const size_t payload = (header >> 16U) & 0xFFFFU;
        if (opcode == NEXUS_VIRGL_CMD_CREATE_OBJECT &&
            object == NEXUS_VIRGL_OBJECT_VERTEX_ELEMENTS) {
            vertex_elements_command = i;
            break;
        }
        i += 1U + payload;
    }
    assert(vertex_elements_command < dwords);
    assert(((stream[vertex_elements_command] >> 16U) & 0xFFFFU) == 9U);
    assert(stream[vertex_elements_command + 1U] == 13U);
    assert(stream[vertex_elements_command + 2U] == 0U);
    assert(stream[vertex_elements_command + 3U] == 0U);
    assert(stream[vertex_elements_command + 4U] == 0U);
    assert(stream[vertex_elements_command + 5U] ==
           NEXUS_VIRGL_FORMAT_R32G32B32_FLOAT);
    assert(stream[vertex_elements_command + 6U] == 12U);
    assert(stream[vertex_elements_command + 7U] == 0U);
    assert(stream[vertex_elements_command + 8U] == 0U);
    assert(stream[vertex_elements_command + 9U] ==
           NEXUS_VIRGL_FORMAT_R32G32B32A32_FLOAT);
    assert((stream[vertex_elements_command + 10U] & 0xFFU) ==
           NEXUS_VIRGL_CMD_BIND_OBJECT);

    /* SET_VERTEX_BUFFERS uses the caller's interleaved stride, not 12 bytes. */
    bool stride_seen = false;
    for (size_t i = 0U; i < dwords;) {
        const uint32_t header = stream[i];
        const size_t payload = (header >> 16U) & 0xFFFFU;
        if ((header & 0xFFU) == NEXUS_VIRGL_CMD_SET_VERTEX_BUFFERS &&
            payload == 3U) {
            assert(stream[i + 1U] == 28U);
            stride_seen = true;
            break;
        }
        i += 1U + payload;
    }
    assert(stride_seen);
}

static void test_interleaved_vertex_layout_rejects_invalid_attributes(void) {
    uint32_t stream[768U];
    size_t dwords = 0U;
    const char vertex[] = "VERT\nDCL IN[0]\nEND\n";
    const char fragment[] = "FRAG\nDCL CONST[0]\nEND\n";
    const uint32_t rgba[4] = {0x3F800000U, 0U, 0U, 0x3F800000U};
    struct nexus_virgl_vertex_element element = {
        .src_offset = 0U,
        .instance_divisor = 0U,
        .vertex_buffer_index = 0U,
        .src_format = NEXUS_VIRGL_FORMAT_R32G32B32_FLOAT
    };

    assert(!nexus_virgl_encode_triangles_tgsi_layout_rgba32(
        stream, 768U, 2U, 3U, 3U, 8U, &element, 1U,
        16U, 16U, vertex, fragment, rgba, &dwords));
    element.src_offset = 20U;
    assert(!nexus_virgl_encode_triangles_tgsi_layout_rgba32(
        stream, 768U, 2U, 3U, 3U, 28U, &element, 1U,
        16U, 16U, vertex, fragment, rgba, &dwords));
    element.src_offset = 0U;
    element.src_format = 0xFFFFFFFFU;
    assert(!nexus_virgl_encode_triangles_tgsi_layout_rgba32(
        stream, 768U, 2U, 3U, 3U, 28U, &element, 1U,
        16U, 16U, vertex, fragment, rgba, &dwords));
    element.src_format = NEXUS_VIRGL_FORMAT_R32G32B32_FLOAT;
    element.vertex_buffer_index = 1U;
    assert(!nexus_virgl_encode_triangles_tgsi_layout_rgba32(
        stream, 768U, 2U, 3U, 3U, 28U, &element, 1U,
        16U, 16U, vertex, fragment, rgba, &dwords));
    element.vertex_buffer_index = 0U;
    element.instance_divisor = 1U;
    assert(!nexus_virgl_encode_triangles_tgsi_layout_rgba32(
        stream, 768U, 2U, 3U, 3U, 28U, &element, 1U,
        16U, 16U, vertex, fragment, rgba, &dwords));
    element.instance_divisor = 0U;
    assert(!nexus_virgl_encode_triangles_tgsi_layout_rgba32(
        stream, 768U, 2U, 3U, 3U, 28U, &element,
        NEXUS_VIRGL_MAX_VERTEX_ELEMENTS + 1U,
        16U, 16U, vertex, fragment, rgba, &dwords));
    assert(!nexus_virgl_encode_triangles_tgsi_layout_rgba32(
        stream, 32U, 2U, 3U, 3U, 28U, &element, 1U,
        16U, 16U, vertex, fragment, rgba, &dwords));
}

static void test_indexed_interleaved_tgsi_mesh_stream(void) {
    uint32_t stream[768U];
    size_t dwords = 0U;
    const char vertex[] =
        "VERT\nDCL IN[0]\nDCL IN[1]\n"
        "DCL OUT[0], POSITION\nDCL OUT[1], COLOR\n"
        "MOV OUT[0], IN[0]\nMOV OUT[1], IN[1]\nEND\n";
    const char fragment[] =
        "FRAG\nDCL IN[0], COLOR\nDCL OUT[0], COLOR\n"
        "MOV OUT[0], IN[0]\nEND\n";
    const struct nexus_virgl_vertex_element elements[2] = {
        {0U, 0U, 0U, NEXUS_VIRGL_FORMAT_R32G32B32_FLOAT},
        {12U, 0U, 0U, NEXUS_VIRGL_FORMAT_R32G32B32A32_FLOAT}
    };
    const uint32_t rgba[4] = {
        0x3F800000U, 0U, 0U, 0x3F800000U
    };
    assert(nexus_virgl_encode_indexed_triangles_tgsi_layout_rgba32(
        stream, 768U, 2U, 3U, 4U, 3U, 2U, 0U, 2U, 28U,
        elements, 2U, 16U, 16U, vertex, fragment, rgba, &dwords));
    assert(dwords > 100U && dwords < 768U);

    size_t index_bind = dwords, draw = dwords;
    size_t index_unbind = dwords, vertex_cleanup = dwords;
    for (size_t i = 0U; i < dwords;) {
        const uint32_t header = stream[i];
        const uint32_t opcode = header & 0xFFU;
        const size_t payload = (header >> 16U) & 0xFFFFU;
        if (opcode == NEXUS_VIRGL_CMD_SET_INDEX_BUFFER && payload == 3U)
            index_bind = i;
        else if (opcode == NEXUS_VIRGL_CMD_DRAW_VBO)
            draw = i;
        else if (opcode == NEXUS_VIRGL_CMD_SET_INDEX_BUFFER && payload == 1U)
            index_unbind = i;
        else if (opcode == NEXUS_VIRGL_CMD_SET_VERTEX_BUFFERS &&
                 payload == 0U)
            vertex_cleanup = i;
        i += 1U + payload;
    }
    assert(index_bind < draw && draw + 13U == index_unbind);
    assert(index_unbind + 2U == vertex_cleanup);
    assert(stream[index_bind + 1U] == 4U);
    assert(stream[index_bind + 2U] == 2U);
    assert(stream[index_bind + 3U] == 0U);
    assert(stream[draw + 4U] == 1U);
    assert(stream[draw + 11U] == 2U);
    assert(stream[index_unbind + 1U] == 0U);

    assert(!nexus_virgl_encode_indexed_triangles_tgsi_layout_rgba32(
        stream, 768U, 2U, 3U, 4U, 3U, 2U, 0U,
        (4U * 1024U * 1024U) / 28U, 28U,
        elements, 2U, 16U, 16U, vertex, fragment, rgba, &dwords));
    assert(!nexus_virgl_encode_indexed_triangles_tgsi_layout_rgba32(
        stream, 768U, 2U, 3U, 4U, 4U, 2U, 0U, 2U, 28U,
        elements, 2U, 16U, 16U, vertex, fragment, rgba, &dwords));
    assert(!nexus_virgl_encode_indexed_triangles_tgsi_layout_rgba32(
        stream, 768U, 2U, 3U, 4U, 3U, 3U, 0U, 2U, 28U,
        elements, 2U, 16U, 16U, vertex, fragment, rgba, &dwords));
    assert(!nexus_virgl_encode_indexed_triangles_tgsi_layout_rgba32(
        stream, 32U, 2U, 3U, 4U, 3U, 2U, 0U, 2U, 28U,
        elements, 2U, 16U, 16U, vertex, fragment, rgba, &dwords));
}

static void test_indexed_triangle_stream_binds_and_clears_index_buffer(void) {
    uint32_t indexed[512U];
    uint32_t plain[512U];
    size_t indexed_dwords = 0U;
    size_t plain_dwords = 0U;
    const uint32_t rgba[4] = {
        0x3F800000U, 0x3F000000U, 0x3E800000U, 0x3F800000U
    };

    assert(nexus_virgl_encode_triangle_rgba32(
        plain, 512U, 2U, 3U, 16U, 16U, rgba, &plain_dwords));
    assert(nexus_virgl_encode_indexed_triangles_rgba32(
        indexed, 512U, 2U, 3U, 4U, 3U, 2U, 0U,
        7U, 16U, 16U, rgba, &indexed_dwords));
    assert(indexed_dwords ==
           plain_dwords + NEXUS_VIRGL_INDEXED_TRIANGLE_EXTRA_DWORDS);

    size_t index_bind = indexed_dwords;
    size_t draw = indexed_dwords;
    for (size_t i = 0U; i < indexed_dwords;) {
        const uint32_t header = indexed[i];
        const size_t payload = (header >> 16U) & 0xFFFFU;
        if ((header & 0xFFU) == NEXUS_VIRGL_CMD_SET_INDEX_BUFFER &&
            payload == 3U)
            index_bind = i;
        if ((header & 0xFFU) == NEXUS_VIRGL_CMD_DRAW_VBO)
            draw = i;
        i += 1U + payload;
    }
    assert(index_bind < draw && draw < indexed_dwords);
    assert(indexed[index_bind] ==
           (NEXUS_VIRGL_CMD_SET_INDEX_BUFFER | (3U << 16U)));
    assert(indexed[index_bind + 1U] == 4U);
    assert(indexed[index_bind + 2U] == 2U);
    assert(indexed[index_bind + 3U] == 0U);

    assert(((indexed[draw] >> 16U) & 0xFFFFU) == 12U);
    assert(indexed[draw + 1U] == 0U);
    assert(indexed[draw + 2U] == 3U);
    assert(indexed[draw + 3U] == NEXUS_VIRGL_PIPE_PRIM_TRIANGLES);
    assert(indexed[draw + 4U] == 1U);
    assert(indexed[draw + 5U] == 1U);
    assert(indexed[draw + 10U] == 0U);
    assert(indexed[draw + 11U] == 7U);

    const size_t draw_end = draw + 13U;
    assert(indexed[draw_end] ==
           (NEXUS_VIRGL_CMD_SET_INDEX_BUFFER | (1U << 16U)));
    assert(indexed[draw_end + 1U] == 0U);
    assert(indexed[draw_end + 2U] == NEXUS_VIRGL_CMD_SET_VERTEX_BUFFERS);
}

static void test_indexed_triangle_encoder_rejects_invalid_layouts(void) {
    uint32_t stream[512U];
    size_t dwords = 0U;
    const uint32_t rgba[4] = {
        0x3F800000U, 0U, 0U, 0x3F800000U
    };
    assert(!nexus_virgl_encode_indexed_triangles_rgba32(
        stream, 512U, 0U, 3U, 4U, 3U, 2U, 0U,
        2U, 16U, 16U, rgba, &dwords));
    assert(!nexus_virgl_encode_indexed_triangles_rgba32(
        stream, 512U, 2U, 2U, 4U, 3U, 2U, 0U,
        2U, 16U, 16U, rgba, &dwords));
    assert(!nexus_virgl_encode_indexed_triangles_rgba32(
        stream, 512U, 2U, 3U, 3U, 3U, 2U, 0U,
        2U, 16U, 16U, rgba, &dwords));
    assert(!nexus_virgl_encode_indexed_triangles_rgba32(
        stream, 512U, 2U, 3U, 4U, 4U, 2U, 0U,
        3U, 16U, 16U, rgba, &dwords));
    assert(!nexus_virgl_encode_indexed_triangles_rgba32(
        stream, 512U, 2U, 3U, 4U, 3U, 1U, 0U,
        2U, 16U, 16U, rgba, &dwords));
    assert(!nexus_virgl_encode_indexed_triangles_rgba32(
        stream, 512U, 2U, 3U, 4U, 3U, 2U, 1U,
        2U, 16U, 16U, rgba, &dwords));
    assert(!nexus_virgl_encode_indexed_triangles_rgba32(
        stream, 16U, 2U, 3U, 4U, 3U, 2U, 0U,
        2U, 16U, 16U, rgba, &dwords));
    assert(!nexus_virgl_encode_indexed_triangles_rgba32(
        NULL, 512U, 2U, 3U, 4U, 3U, 2U, 0U,
        2U, 16U, 16U, rgba, &dwords));
    assert(!nexus_virgl_encode_indexed_triangles_rgba32(
        stream, 512U, 2U, 3U, 4U, 3U, 2U, 0U,
        2U, 16U, 16U, NULL, &dwords));
}

static void test_triangle_encoder_rejects_invalid_or_small_buffers(void) {
    uint32_t stream[512];
    size_t dwords = 0U;
    assert(!nexus_virgl_encode_triangle_red(
        stream, 512U, 0U, 3U, 16U, 16U, &dwords));
    assert(!nexus_virgl_encode_triangle_red(
        stream, 512U, 2U, 2U, 16U, 16U, &dwords));
    assert(!nexus_virgl_encode_triangle_red(
        stream, 512U, 2U, 3U, 0U, 16U, &dwords));
    assert(!nexus_virgl_encode_triangle_red(
        stream, 512U, 2U, 3U, 16U, 0U, &dwords));
    assert(!nexus_virgl_encode_triangle_red(
        stream, 16U, 2U, 3U, 16U, 16U, &dwords));
    assert(!nexus_virgl_encode_triangle_red(
        NULL, 512U, 2U, 3U, 16U, 16U, &dwords));
    assert(!nexus_virgl_encode_triangle_red(
        stream, 512U, 2U, 3U, 16U, 16U, NULL));
    assert(!nexus_virgl_encode_triangle_rgba32(
        stream, 512U, 2U, 3U, 16U, 16U, NULL, &dwords));
}

int main(void) {
    test_clear_stream_layout();
    test_bounds_and_invalid_arguments();
    test_bgra_readback_conversion();
    test_triangle_stream_encodes_shader_pipeline_and_draw();
    test_batched_triangle_stream_uses_full_vertex_range();
    test_custom_tgsi_pipeline_is_bounded_and_encoded();
    test_interleaved_vertex_layout_encodes_multiple_attributes();
    test_interleaved_vertex_layout_rejects_invalid_attributes();
    test_indexed_interleaved_tgsi_mesh_stream();
    test_indexed_triangle_stream_binds_and_clears_index_buffer();
    test_indexed_triangle_encoder_rejects_invalid_layouts();
    test_triangle_encoder_rejects_invalid_or_small_buffers();
    puts("NEXUS VIRGL CLEAR/READBACK/TRIANGLE PROTOCOL TESTS PASSED");
    return 0;
}
