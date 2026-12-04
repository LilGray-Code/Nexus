#ifndef NEXUS_GRAPHICS_H
#define NEXUS_GRAPHICS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct nexus_graphics_damage {
    uint64_t x, y, width, height;
};

struct nexus_graphics_surface {
    volatile void *address;
    uint64_t width;
    uint64_t height;
    uint64_t pitch;
    uint16_t bits_per_pixel;
    uint8_t red_mask_size;
    uint8_t red_mask_shift;
    uint8_t green_mask_size;
    uint8_t green_mask_shift;
    uint8_t blue_mask_size;
    uint8_t blue_mask_shift;
};

bool graphics_init(const struct nexus_graphics_surface *surface);
/* True when the active surface/preferences can use direct GPU composition. */
bool graphics_gpu_composition_compatible(void);
/* Rotation, logical scaling, brightness and night-light effects run in the
 * software framebuffer path. Surface dimensions/pitch remain physical.
 */
bool graphics_set_rotation(uint32_t rotation);
bool graphics_set_scale_percent(uint8_t percent);
bool graphics_set_color_effects(uint8_t brightness_percent,
                                uint16_t color_temperature_kelvin);
uint64_t graphics_width(void);
uint64_t graphics_height(void);
/* Returns and clears the union of all modified pixels since the last call. */
bool graphics_take_damage(struct nexus_graphics_damage *damage);
#define NEXUS_GRAPHICS_MAX_DAMAGE_REGIONS 16U
/* Returns sparse dirty rectangles; falls back to one safe union if capacity
 * is smaller than the current region count.
 */
size_t graphics_take_damage_regions(
    struct nexus_graphics_damage *regions, size_t capacity);
/* Optional RAM render target. Present copies only accumulated damage to scanout.
 * Disabled by default so standalone renderer tests retain immediate-write semantics.
 */
void graphics_set_backbuffer_enabled(bool enabled);
bool graphics_backbuffer_active(void);
bool graphics_present(struct nexus_graphics_damage *damage);
/* Read a clipped XRGB8888 rectangle from the active render target. */
bool graphics_read_xrgb8888(uint64_t x, uint64_t y, uint64_t width,
                            uint64_t height, uint32_t *pixels,
                            size_t stride_pixels);
uint64_t graphics_pitch(void);
/* Copy packed 0x00RRGGBB rows to the active surface and mark damage. */
bool graphics_blit_xrgb8888(uint64_t x, uint64_t y, uint64_t width,
                            uint64_t height, const uint32_t *pixels,
                            size_t stride_pixels);
/* Single-pass four-corner RGB gradient, clipped to the active framebuffer. */
void graphics_fill_gradient(
    uint64_t x, uint64_t y, uint64_t width, uint64_t height,
    uint8_t top_left_red, uint8_t top_left_green, uint8_t top_left_blue,
    uint8_t top_right_red, uint8_t top_right_green, uint8_t top_right_blue,
    uint8_t bottom_left_red, uint8_t bottom_left_green, uint8_t bottom_left_blue,
    uint8_t bottom_right_red, uint8_t bottom_right_green, uint8_t bottom_right_blue);
void graphics_clear(uint8_t red, uint8_t green, uint8_t blue);
void graphics_fill_rect(uint64_t x, uint64_t y, uint64_t width,
                        uint64_t height, uint8_t red, uint8_t green,
                        uint8_t blue);
void graphics_draw_rect(uint64_t x, uint64_t y, uint64_t width,
                        uint64_t height, uint8_t red, uint8_t green,
                        uint8_t blue);
/* Alpha-blend an RGB color over the clipped destination rectangle. */
void graphics_blend_rect(uint64_t x, uint64_t y, uint64_t width,
                         uint64_t height, uint8_t red, uint8_t green,
                         uint8_t blue, uint8_t alpha);
/* Circle radius is bounded to 2048 pixels; fully off-screen rows are skipped. */
void graphics_fill_circle(uint64_t center_x, uint64_t center_y,
                          uint32_t radius, uint8_t red, uint8_t green,
                          uint8_t blue);
void graphics_blend_circle(uint64_t center_x, uint64_t center_y,
                           uint32_t radius, uint8_t red, uint8_t green,
                           uint8_t blue, uint8_t alpha);
/* Rounded rectangles use a bounded radius (maximum 256 pixels). */
void graphics_round_rect(uint64_t x, uint64_t y, uint64_t width,
                          uint64_t height, uint32_t radius,
                          uint8_t red, uint8_t green, uint8_t blue);
void graphics_blend_round_rect(uint64_t x, uint64_t y, uint64_t width,
                               uint64_t height, uint32_t radius,
                               uint8_t red, uint8_t green, uint8_t blue,
                               uint8_t alpha);
void graphics_draw_text(uint64_t x, uint64_t y, const char *text,
                        uint32_t scale, uint8_t red, uint8_t green,
                        uint8_t blue);
/* Draw the built-in 5x7 font with 16.16 fractional scale and per-pixel
 * area coverage. Supported scale range is 1.0x through 4.0x.
 */
void graphics_draw_text_aa(uint64_t x, uint64_t y, const char *text,
                           uint32_t scale_16_16, uint8_t red,
                           uint8_t green, uint8_t blue);

#endif
