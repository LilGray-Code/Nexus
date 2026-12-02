#include "nexus/graphics2d.h"

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define WIDTH 32U
#define HEIGHT 24U
#define STRIDE 36U
#define STORAGE_COUNT (STRIDE * HEIGHT)

static uint32_t pixels[STORAGE_COUNT];

static void reset_pixels(uint32_t value) {
    for (size_t i = 0U; i < STORAGE_COUNT; ++i) pixels[i] = value;
}

static uint32_t pixel_at(uint32_t x, uint32_t y) {
    return pixels[(size_t)y * STRIDE + x];
}

static void test_surface_bounds_and_padding(void) {
    struct nexus_gfx2d_surface surface;
    reset_pixels(0xABCDEF12U);
    assert(nexus_gfx2d_surface_init(&surface, pixels,
        WIDTH, HEIGHT, STRIDE));
    assert(!nexus_gfx2d_surface_init(&surface, pixels,
        WIDTH, HEIGHT, WIDTH - 1U));
    assert(!nexus_gfx2d_surface_init(&surface, pixels,
        NEXUS_GFX2D_MAX_DIMENSION + 1U, 1U,
        NEXUS_GFX2D_MAX_DIMENSION + 1U));

    nexus_gfx2d_clear(&surface, 0x12345678U);
    assert(pixel_at(0U, 0U) == 0x00345678U);
    assert(pixel_at(WIDTH - 1U, HEIGHT - 1U) == 0x00345678U);
    assert(pixel_at(WIDTH, 0U) == 0xABCDEF12U); /* stride padding untouched */
}

static void test_clipped_rectangles(void) {
    struct nexus_gfx2d_surface surface;
    assert(nexus_gfx2d_surface_init(&surface, pixels,
        WIDTH, HEIGHT, STRIDE));
    nexus_gfx2d_clear(&surface, 0U);
    assert(nexus_gfx2d_set_clip(&surface, 5, 4, 10, 8));
    assert(nexus_gfx2d_fill_rect(&surface, 0, 0, 32, 24, 0x00FF0000U));
    assert(pixel_at(4U, 4U) == 0U);
    assert(pixel_at(5U, 4U) == 0x00FF0000U);
    assert(pixel_at(14U, 11U) == 0x00FF0000U);
    assert(pixel_at(15U, 11U) == 0U);
    assert(!nexus_gfx2d_fill_rect(&surface, 0, 0, 0, 4, 1U));
    nexus_gfx2d_reset_clip(&surface);
    assert(nexus_gfx2d_fill_rect(&surface, -4, -3, 8, 7, 0x12U));
    assert(pixel_at(0U, 0U) == 0x12U);
    assert(pixel_at(3U, 3U) == 0x12U);
    assert(pixel_at(4U, 3U) == 0U);
    assert(pixel_at(5U, 3U) == 0U);
}

static void test_clipped_lines(void) {
    struct nexus_gfx2d_surface surface;
    assert(nexus_gfx2d_surface_init(&surface, pixels,
        WIDTH, HEIGHT, STRIDE));
    nexus_gfx2d_clear(&surface, 0U);
    assert(nexus_gfx2d_line(&surface, -20, 10, 40, 10, 0x00FFFFFFU));
    for (uint32_t x = 0U; x < WIDTH; ++x)
        assert(pixel_at(x, 10U) == 0x00FFFFFFU);
    assert(nexus_gfx2d_line(&surface, 0, 0, 10, 10, 0x0000FF00U));
    for (uint32_t i = 0U; i <= 10U; ++i)
        assert(pixel_at(i, i) == 0x0000FF00U);
    assert(!nexus_gfx2d_line(&surface, -10, -5, -1, -1, 0xFFU));
    assert(!nexus_gfx2d_line(&surface, INT32_MIN, 1, 2, 2, 0xFFU));
}

static void test_filled_triangles(void) {
    struct nexus_gfx2d_surface surface;
    assert(nexus_gfx2d_surface_init(&surface, pixels,
        WIDTH, HEIGHT, STRIDE));
    nexus_gfx2d_clear(&surface, 0U);
    assert(nexus_gfx2d_fill_triangle(&surface, 4, 4, 26, 6, 12, 20,
        0x000000FFU));
    assert(pixel_at(13U, 10U) == 0x000000FFU);
    assert(pixel_at(0U, 0U) == 0U);
    assert(nexus_gfx2d_fill_triangle(&surface, 12, 20, 26, 6, 4, 4,
        0x0000FF00U)); /* reversed winding is accepted */
    assert(pixel_at(13U, 10U) == 0x0000FF00U);
    assert(!nexus_gfx2d_fill_triangle(&surface, 1, 1, 2, 2, 3, 3, 0xFFU));
    assert(!nexus_gfx2d_fill_triangle(&surface,
        1000001, 0, 0, 1, 1, 2, 0xFFU));
}

static void test_filled_circle_and_clip(void) {
    struct nexus_gfx2d_surface surface;
    assert(nexus_gfx2d_surface_init(&surface, pixels,
        WIDTH, HEIGHT, STRIDE));
    nexus_gfx2d_clear(&surface, 0U);
    assert(nexus_gfx2d_set_clip(&surface, 8, 6, 12, 10));
    assert(nexus_gfx2d_fill_circle(&surface, 10, 10, 6, 0x00AA5500U));
    assert(pixel_at(10U, 10U) == 0x00AA5500U);
    assert(pixel_at(8U, 10U) == 0x00AA5500U);
    assert(pixel_at(7U, 10U) == 0U);
    assert(pixel_at(20U, 10U) == 0U);
    assert(!nexus_gfx2d_fill_circle(&surface, 10, 10, -1, 1U));
}

int main(void) {
    reset_pixels(0xABCDEF12U);
    test_surface_bounds_and_padding();
    test_clipped_rectangles();
    test_clipped_lines();
    test_filled_triangles();
    test_filled_circle_and_clip();
    puts("NEXUS NATIVE 2D GRAPHICS SDK TESTS PASSED");
    return 0;
}
