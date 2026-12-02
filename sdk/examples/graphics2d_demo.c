#include "nexus/graphics2d.h"

#define CANVAS_WIDTH 320U
#define CANVAS_HEIGHT 200U

static uint32_t canvas[CANVAS_WIDTH * CANVAS_HEIGHT];

static void draw_scene(struct nexus_gfx2d_surface *surface) {
    nexus_gfx2d_clear(surface, 0x00121A2AU);
    (void)nexus_gfx2d_fill_rect(surface, 16, 16, 288, 168,
                                0x00202F48U);
    (void)nexus_gfx2d_fill_rect(surface, 24, 24, 272, 4,
                                0x005A88C8U);
    (void)nexus_gfx2d_line(surface, 24, 40, 296, 160,
                           0x00E8C547U);
    (void)nexus_gfx2d_line(surface, 296, 40, 24, 160,
                           0x00E8C547U);
    (void)nexus_gfx2d_fill_triangle(
        surface, 160, 48, 256, 144, 64, 144, 0x0038BFA0U);
    (void)nexus_gfx2d_fill_circle(surface, 160, 104, 26,
                                  0x00F07858U);
    (void)nexus_gfx2d_fill_circle(surface, 160, 104, 10,
                                  0x00FFF0D0U);
}

void _start(void) {
    if (nexus_app_abi_version() != NEXUS_APP_ABI_VERSION)
        nexus_app_exit(2U);

    struct nexus_gfx2d_surface surface;
    if (!nexus_gfx2d_surface_init(&surface, canvas,
            CANVAS_WIDTH, CANVAS_HEIGHT, CANVAS_WIDTH))
        nexus_app_exit(3U);

    draw_scene(&surface);
    if (nexus_gfx2d_present(&surface, 0U, 0U) != 0)
        nexus_app_exit(4U);

    for (;;) {
        struct nexus_app_input_event event;
        while (nexus_app_input_poll(&event) > 0) {
            if (event.type == NEXUS_APP_INPUT_KEYBOARD &&
                (event.scancode & 0x7FU) == 0x01U &&
                (event.scancode & NEXUS_APP_KEY_RELEASE) == 0U)
                nexus_app_exit(0U);
        }
        (void)nexus_app_sleep_ticks(2U);
    }
}
