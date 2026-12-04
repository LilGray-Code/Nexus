#include "graphics.h"

#include <stddef.h>
#include <stdint.h>

/* The kernel build supplies the physical-page allocator. Keep these symbols
 * weak so the renderer's standalone host tests can run without memory.c.
 */
extern bool memory_alloc_contiguous_pages(uint64_t page_count,
                                           uint64_t max_address_exclusive,
                                           uint64_t *physical_address)
    __attribute__((weak));
extern bool memory_free_contiguous_pages(uint64_t physical_address,
                                          uint64_t page_count)
    __attribute__((weak));
extern void *memory_phys_to_virt(uint64_t physical_address)
    __attribute__((weak));

#define GRAPHICS_PAGE_SIZE 4096U

struct glyph {
    char character;
    uint8_t rows[7];
};

/* Compact 5x7 bitmap font used by the early framebuffer desktop. */
static const struct glyph font[] = {
    {'A',{14,17,17,31,17,17,17}}, {'B',{30,17,17,30,17,17,30}},
    {'C',{14,17,16,16,16,17,14}}, {'D',{30,17,17,17,17,17,30}},
    {'E',{31,16,16,30,16,16,31}}, {'F',{31,16,16,30,16,16,16}},
    {'G',{14,17,16,23,17,17,15}}, {'H',{17,17,17,31,17,17,17}},
    {'I',{14,4,4,4,4,4,14}}, {'J',{7,2,2,2,18,18,12}},
    {'K',{17,18,20,24,20,18,17}}, {'L',{16,16,16,16,16,16,31}},
    {'M',{17,27,21,21,17,17,17}}, {'N',{17,25,25,21,19,19,17}},
    {'O',{14,17,17,17,17,17,14}}, {'P',{30,17,17,30,16,16,16}},
    {'Q',{14,17,17,17,21,18,13}}, {'R',{30,17,17,30,20,18,17}},
    {'S',{15,16,16,14,1,1,30}}, {'T',{31,4,4,4,4,4,4}},
    {'U',{17,17,17,17,17,17,14}}, {'V',{17,17,17,17,17,10,4}},
    {'W',{17,17,17,21,21,21,10}}, {'X',{17,17,10,4,10,17,17}},
    {'Y',{17,17,10,4,4,4,4}}, {'Z',{31,1,2,4,8,16,31}},
    {'0',{14,17,19,21,25,17,14}}, {'1',{4,12,4,4,4,4,14}},
    {'2',{14,17,1,2,4,8,31}}, {'3',{30,1,1,14,1,1,30}},
    {'4',{2,6,10,18,31,2,2}}, {'5',{31,16,16,30,1,1,30}},
    {'6',{14,16,16,30,17,17,14}}, {'7',{31,1,2,4,8,8,8}},
    {'8',{14,17,17,14,17,17,14}}, {'9',{14,17,17,15,1,1,14}},
    {':',{0,4,4,0,4,4,0}}, {'.',{0,0,0,0,0,12,12}},
    {'-',{0,0,0,31,0,0,0}}, {'/',{1,2,2,4,8,8,16}},
    {' ',{0,0,0,0,0,0,0}}
};

static struct nexus_graphics_surface active_surface;
static struct nexus_graphics_surface output_surface;
static bool initialized;
static bool backbuffer_requested;
static bool backbuffer_active;
static uint64_t backbuffer_physical;
static uint64_t backbuffer_pages;
static void *backbuffer_memory;
static struct nexus_graphics_damage pending_damage;
static bool pending_damage_valid;
static struct nexus_graphics_damage pending_regions[
    NEXUS_GRAPHICS_MAX_DAMAGE_REGIONS];
static size_t pending_region_count;
static uint32_t output_rotation;
static uint8_t output_scale_percent = 100U;
static uint8_t output_brightness_percent = 100U;
static uint16_t output_color_temperature_kelvin = 6500U;
static uint32_t graphics_unfilter_pixel(uint32_t pixel);

/* Optional Virgl renderer hooks. They are weak so the software framebuffer
 * tests remain independent of the VirtIO device implementation.
 */
extern bool virtio_gpu_3d_renderer_active(void) __attribute__((weak));
extern bool virtio_gpu_3d_renderer_fill_rect(
    uint32_t x, uint32_t y, uint32_t width, uint32_t height,
    uint8_t red, uint8_t green, uint8_t blue, uint8_t alpha)
    __attribute__((weak));
extern void virtio_gpu_3d_renderer_stop(void) __attribute__((weak));

static bool graphics_gpu_renderer_ready(void) {
    return virtio_gpu_3d_renderer_active != NULL &&
           virtio_gpu_3d_renderer_fill_rect != NULL &&
           virtio_gpu_3d_renderer_active();
}

static void graphics_gpu_renderer_stop(void) {
    if (virtio_gpu_3d_renderer_stop != NULL &&
        virtio_gpu_3d_renderer_active != NULL &&
        virtio_gpu_3d_renderer_active())
        virtio_gpu_3d_renderer_stop();
}

static bool graphics_gpu_draw_rect(uint64_t x, uint64_t y,
                                   uint64_t width, uint64_t height,
                                   uint32_t packed, uint8_t alpha) {
    if (!graphics_gpu_renderer_ready() || output_rotation != 0U ||
        output_scale_percent != 100U || x > UINT32_MAX ||
        y > UINT32_MAX || width > UINT32_MAX || height > UINT32_MAX)
        return false;
    return virtio_gpu_3d_renderer_fill_rect(
        (uint32_t)x, (uint32_t)y, (uint32_t)width, (uint32_t)height,
        unpack_channel(packed, active_surface.red_mask_size,
                       active_surface.red_mask_shift),
        unpack_channel(packed, active_surface.green_mask_size,
                       active_surface.green_mask_shift),
        unpack_channel(packed, active_surface.blue_mask_size,
                       active_surface.blue_mask_shift),
        alpha);
}


static uint8_t unpack_channel(uint32_t pixel, uint8_t size, uint8_t shift);

static uint64_t graphics_logical_width(void) {
    if (!initialized || output_scale_percent == 0U) return 0U;
    const uint64_t base =
        (output_rotation == 1U || output_rotation == 3U)
            ? active_surface.height : active_surface.width;
    return (base * 100U) / output_scale_percent;
}

static uint64_t graphics_logical_height(void) {
    if (!initialized || output_scale_percent == 0U) return 0U;
    const uint64_t base =
        (output_rotation == 1U || output_rotation == 3U)
            ? active_surface.width : active_surface.height;
    return (base * 100U) / output_scale_percent;
}

static void graphics_map_scaled_point(uint64_t sx, uint64_t sy,
                                      uint64_t *px, uint64_t *py) {
    switch (output_rotation) {
        case 1U:
            *px = active_surface.width - 1U - sy;
            *py = sx;
            break;
        case 2U:
            *px = active_surface.width - 1U - sx;
            *py = active_surface.height - 1U - sy;
            break;
        case 3U:
            *px = sy;
            *py = active_surface.height - 1U - sx;
            break;
        default:
            *px = sx;
            *py = sy;
            break;
    }
}

static void graphics_write_pixel(uint64_t x, uint64_t y, uint32_t color) {
    if (graphics_gpu_renderer_ready() && !graphics_gpu_draw_rect(
            x, y, 1U, 1U, color, 255U))
        graphics_gpu_renderer_stop();
    const uint64_t sx0 = (x * output_scale_percent) / 100U;
    const uint64_t sy0 = (y * output_scale_percent) / 100U;
    uint64_t sx1 = ((x + 1U) * output_scale_percent) / 100U;
    uint64_t sy1 = ((y + 1U) * output_scale_percent) / 100U;
    if (sx1 <= sx0) sx1 = sx0 + 1U;
    if (sy1 <= sy0) sy1 = sy0 + 1U;
    volatile uint32_t *base =
        (volatile uint32_t *)active_surface.address;
    for (uint64_t sy = sy0; sy < sy1; ++sy) {
        for (uint64_t sx = sx0; sx < sx1; ++sx) {
            uint64_t px = 0U, py = 0U;
            graphics_map_scaled_point(sx, sy, &px, &py);
            if (px < active_surface.width && py < active_surface.height)
                base[(py * active_surface.pitch) / 4U + px] = color;
        }
    }
}

static uint32_t graphics_read_pixel(uint64_t x, uint64_t y) {
    const uint64_t sx = (x * output_scale_percent) / 100U;
    const uint64_t sy = (y * output_scale_percent) / 100U;
    uint64_t px = 0U, py = 0U;
    graphics_map_scaled_point(sx, sy, &px, &py);
    volatile const uint32_t *base =
        (volatile const uint32_t *)active_surface.address;
    return graphics_unfilter_pixel(
        base[(py * active_surface.pitch) / 4U + px]);
}

static bool graphics_direct_mapping(void) {
    return output_rotation == 0U && output_scale_percent == 100U;
}

static struct nexus_graphics_damage graphics_damage_union(
    const struct nexus_graphics_damage *a,
    const struct nexus_graphics_damage *b) {
    const uint64_t left = a->x < b->x ? a->x : b->x;
    const uint64_t top = a->y < b->y ? a->y : b->y;
    const uint64_t right_a = a->x + a->width;
    const uint64_t right_b = b->x + b->width;
    const uint64_t bottom_a = a->y + a->height;
    const uint64_t bottom_b = b->y + b->height;
    const uint64_t right = right_a > right_b ? right_a : right_b;
    const uint64_t bottom = bottom_a > bottom_b ? bottom_a : bottom_b;
    return (struct nexus_graphics_damage){
        left, top, right - left, bottom - top
    };
}

static bool graphics_damage_touches(
    const struct nexus_graphics_damage *a,
    const struct nexus_graphics_damage *b) {
    const uint64_t ar = a->x + a->width;
    const uint64_t ab = a->y + a->height;
    const uint64_t br = b->x + b->width;
    const uint64_t bb = b->y + b->height;
    return a->x <= br + 1U && b->x <= ar + 1U &&
           a->y <= bb + 1U && b->y <= ab + 1U;
}

static void graphics_reset_damage(void) {
    pending_damage = (struct nexus_graphics_damage){0};
    pending_damage_valid = false;
    pending_region_count = 0U;
}

static void graphics_append_damage_region(
    const struct nexus_graphics_damage *region) {
    struct nexus_graphics_damage merged = *region;
    bool changed;
    do {
        changed = false;
        for (size_t i = 0U; i < pending_region_count; ++i) {
            if (!graphics_damage_touches(&pending_regions[i], &merged))
                continue;
            merged = graphics_damage_union(&pending_regions[i], &merged);
            for (size_t j = i + 1U; j < pending_region_count; ++j)
                pending_regions[j - 1U] = pending_regions[j];
            --pending_region_count;
            changed = true;
            break;
        }
    } while (changed);

    if (pending_region_count < NEXUS_GRAPHICS_MAX_DAMAGE_REGIONS) {
        pending_regions[pending_region_count++] = merged;
        return;
    }

    /* Keep bounded metadata. The conservative union preserves correctness. */
    pending_regions[0] = pending_damage;
    pending_region_count = 1U;
}

static void graphics_mark_damage(uint64_t x, uint64_t y,
                                 uint64_t width, uint64_t height) {
    if (!initialized || x >= graphics_logical_width() ||
        y >= graphics_logical_height() || width == 0U || height == 0U)
        return;
    if (output_rotation != 0U || output_scale_percent != 100U) {
        pending_damage = (struct nexus_graphics_damage){
            0U, 0U, active_surface.width, active_surface.height
        };
        pending_damage_valid = true;
        pending_regions[0] = pending_damage;
        pending_region_count = 1U;
        return;
    }
    if (width > graphics_logical_width() - x)
        width = graphics_logical_width() - x;
    if (height > graphics_logical_height() - y)
        height = graphics_logical_height() - y;

    const struct nexus_graphics_damage current = {x, y, width, height};
    pending_damage = pending_damage_valid
        ? graphics_damage_union(&pending_damage, &current) : current;
    pending_damage_valid = true;
    graphics_append_damage_region(&current);
}

static bool mask_valid(uint8_t size, uint8_t shift) {
    return size > 0U && size <= 8U && shift < 32U &&
           (uint16_t)size + (uint16_t)shift <= 32U;
}

static uint32_t channel_mask(uint8_t size, uint8_t shift) {
    return ((1U << size) - 1U) << shift;
}

static void graphics_color_gains(uint32_t *red_gain,
                                uint32_t *green_gain,
                                uint32_t *blue_gain) {
    *red_gain = 255U;
    *green_gain = 255U;
    *blue_gain = 255U;
    if (output_color_temperature_kelvin == 6500U) return;

    const uint32_t kelvin = output_color_temperature_kelvin;
    if (kelvin < 6600U) {
        *green_gain = 160U + ((kelvin - 1000U) * 95U) / 5600U;
        *blue_gain = kelvin <= 1900U ? 0U :
            ((kelvin - 1900U) * 255U) / 4700U;
    } else {
        const uint32_t excess = kelvin - 6600U;
        *red_gain = 255U - (excess * 48U) / 3400U;
        *green_gain = 255U - (excess * 20U) / 3400U;
    }
}

static uint32_t pack_rgb(uint8_t red, uint8_t green, uint8_t blue) {
    uint32_t red_gain = 255U, green_gain = 255U, blue_gain = 255U;
    graphics_color_gains(&red_gain, &green_gain, &blue_gain);
    const uint32_t r8 =
        ((uint32_t)red * red_gain / 255U) * output_brightness_percent / 100U;
    const uint32_t g8 =
        ((uint32_t)green * green_gain / 255U) * output_brightness_percent / 100U;
    const uint32_t b8 =
        ((uint32_t)blue * blue_gain / 255U) * output_brightness_percent / 100U;

    const uint32_t rmax = (1U << active_surface.red_mask_size) - 1U;
    const uint32_t gmax = (1U << active_surface.green_mask_size) - 1U;
    const uint32_t bmax = (1U << active_surface.blue_mask_size) - 1U;
    const uint32_t r = (r8 * rmax / 255U)
                       << active_surface.red_mask_shift;
    const uint32_t g = (g8 * gmax / 255U)
                       << active_surface.green_mask_shift;
    const uint32_t b = (b8 * bmax / 255U)
                       << active_surface.blue_mask_shift;
    return r | g | b;
}

static uint64_t graphics_gradient_step(uint64_t extent) {
    if (extent <= 1U) return 0U;
    const uint64_t denominator = extent - 1U;
    return (65536U + denominator / 2U) / denominator;
}

static uint32_t graphics_gradient_weight(uint64_t position,
                                        uint64_t extent,
                                        uint64_t step) {
    if (extent <= 1U || position == 0U) return 0U;
    if (position >= extent - 1U) return 65536U;
    if (step == 0U)
        return (uint32_t)((position * 65536U) / (extent - 1U));
    const uint64_t weight = position * step;
    return weight > 65536U ? 65536U : (uint32_t)weight;
}

static uint8_t graphics_lerp_channel_weight(uint8_t first, uint8_t last,
                                            uint32_t weight) {
    const uint32_t inverse = 65536U - weight;
    const uint32_t value = (uint32_t)first * inverse +
                           (uint32_t)last * weight + 32768U;
    return (uint8_t)(value >> 16);
}

bool graphics_gpu_composition_compatible(void) {
    return initialized && output_rotation == 0U &&
           output_scale_percent == 100U &&
           output_brightness_percent == 100U &&
           output_color_temperature_kelvin == 6500U &&
           active_surface.bits_per_pixel == 32U &&
           active_surface.red_mask_size == 8U &&
           active_surface.red_mask_shift == 16U &&
           active_surface.green_mask_size == 8U &&
           active_surface.green_mask_shift == 8U &&
           active_surface.blue_mask_size == 8U &&
           active_surface.blue_mask_shift == 0U;
}

bool graphics_init(const struct nexus_graphics_surface *surface) {
    initialized = false;
    if (surface == NULL || surface->address == NULL ||
        surface->width == 0U || surface->height == 0U ||
        surface->bits_per_pixel != 32U ||
        !mask_valid(surface->red_mask_size, surface->red_mask_shift) ||
        !mask_valid(surface->green_mask_size, surface->green_mask_shift) ||
        !mask_valid(surface->blue_mask_size, surface->blue_mask_shift) ||
        surface->width > UINT64_MAX / 4U ||
        surface->pitch < surface->width * 4U ||
        (surface->pitch & 3U) != 0U || surface->pitch == 0U ||
        surface->height > UINT64_MAX / surface->pitch) {
        return false;
    }

    const uint32_t red = channel_mask(surface->red_mask_size,
                                      surface->red_mask_shift);
    const uint32_t green = channel_mask(surface->green_mask_size,
                                        surface->green_mask_shift);
    const uint32_t blue = channel_mask(surface->blue_mask_size,
                                       surface->blue_mask_shift);
    if ((red & green) != 0U || (red & blue) != 0U ||
        (green & blue) != 0U) {
        return false;
    }

    output_surface = *surface;
    active_surface = *surface;
    backbuffer_active = false;

    output_rotation = 0U;
    output_scale_percent = 100U;
    output_brightness_percent = 100U;
    output_color_temperature_kelvin = 6500U;
    graphics_reset_damage();

    /* Prefer cached RAM for CPU rasterization. If memory is fragmented or
     * unavailable, preserve the direct firmware-framebuffer fallback.
     */
    if (backbuffer_requested && memory_alloc_contiguous_pages != NULL &&
        memory_phys_to_virt != NULL) {
        const uint64_t byte_count = surface->pitch * surface->height;
        if (byte_count <= UINT64_MAX - (GRAPHICS_PAGE_SIZE - 1U)) {
            const uint64_t required_pages =
                (byte_count + GRAPHICS_PAGE_SIZE - 1U) / GRAPHICS_PAGE_SIZE;
            if (required_pages != 0U &&
                (backbuffer_memory == NULL ||
                 backbuffer_pages < required_pages)) {
                uint64_t new_physical = 0U;
                if (memory_alloc_contiguous_pages(required_pages, 0U,
                                                  &new_physical)) {
                    void *new_memory = memory_phys_to_virt(new_physical);
                    if (new_memory != NULL) {
                        if (backbuffer_memory != NULL &&
                            memory_free_contiguous_pages != NULL) {
                            (void)memory_free_contiguous_pages(
                                backbuffer_physical, backbuffer_pages);
                        }
                        backbuffer_physical = new_physical;
                        backbuffer_pages = required_pages;
                        backbuffer_memory = new_memory;
                    } else if (memory_free_contiguous_pages != NULL) {
                        (void)memory_free_contiguous_pages(
                            new_physical, required_pages);
                    }
                }
            }

            if (backbuffer_memory != NULL &&
                backbuffer_pages >= required_pages) {
                /* Preserve the previous image during a display-mode or
                 * backend transition before rendering the next damaged frame.
                 */
                volatile const uint8_t *source =
                    (volatile const uint8_t *)surface->address;
                uint8_t *destination = (uint8_t *)backbuffer_memory;
                for (uint64_t row = 0U; row < surface->height; ++row) {
                    const volatile uint32_t *src = (const volatile uint32_t *)
                        (source + row * surface->pitch);
                    uint32_t *dst = (uint32_t *)(void *)
                        (destination + row * surface->pitch);
                    size_t remaining = (size_t)(surface->pitch / 4U);
                    __asm__ volatile ("cld; rep movsl"
                                      : "+D"(dst), "+S"(src), "+c"(remaining)
                                      :
                                      : "memory", "cc");
                }
                active_surface.address = backbuffer_memory;
                backbuffer_active = true;
            }
        }
    }

    initialized = true;
    return true;
}

uint64_t graphics_width(void) {
    return graphics_logical_width();
}

uint64_t graphics_height(void) {
    return graphics_logical_height();
}

bool graphics_set_rotation(uint32_t rotation) {
    if (rotation != 0U) graphics_gpu_renderer_stop();
    if (!initialized || rotation > 3U) return false;
    output_rotation = rotation;
    pending_damage = (struct nexus_graphics_damage){
        0U, 0U, active_surface.width, active_surface.height
    };
    pending_damage_valid = true;
    pending_regions[0] = pending_damage;
    pending_region_count = 1U;
    return true;
}

bool graphics_set_scale_percent(uint8_t percent) {
    if (percent != 100U) graphics_gpu_renderer_stop();
    if (!initialized || percent < 50U || percent > 200U) return false;
    output_scale_percent = percent;
    pending_damage = (struct nexus_graphics_damage){
        0U, 0U, active_surface.width, active_surface.height
    };
    pending_damage_valid = true;
    pending_regions[0] = pending_damage;
    pending_region_count = 1U;
    return true;
}

bool graphics_set_color_effects(uint8_t brightness_percent,
                                uint16_t color_temperature_kelvin) {
    if (brightness_percent != 100U || color_temperature_kelvin != 6500U)
        graphics_gpu_renderer_stop();
    if (!initialized || brightness_percent > 100U ||
        color_temperature_kelvin < 1000U ||
        color_temperature_kelvin > 10000U) return false;
    output_brightness_percent = brightness_percent;
    output_color_temperature_kelvin = color_temperature_kelvin;
    pending_damage = (struct nexus_graphics_damage){
        0U, 0U, active_surface.width, active_surface.height
    };
    pending_damage_valid = true;
    pending_regions[0] = pending_damage;
    pending_region_count = 1U;
    return true;
}

bool graphics_take_damage(struct nexus_graphics_damage *damage) {
    if (damage == NULL || !pending_damage_valid) return false;
    *damage = pending_damage;
    graphics_reset_damage();
    return true;
}

size_t graphics_take_damage_regions(
    struct nexus_graphics_damage *regions, size_t capacity) {
    if (regions == NULL || capacity == 0U || !pending_damage_valid ||
        pending_region_count == 0U) return 0U;
    size_t copied = pending_region_count;
    if (copied > capacity) {
        regions[0] = pending_damage;
        copied = 1U;
    } else {
        for (size_t i = 0U; i < copied; ++i)
            regions[i] = pending_regions[i];
    }
    graphics_reset_damage();
    return copied;
}

void graphics_set_backbuffer_enabled(bool enabled) {
    backbuffer_requested = enabled;
}

bool graphics_backbuffer_active(void) {
    return backbuffer_active;
}

bool graphics_read_xrgb8888(uint64_t x, uint64_t y,
                            uint64_t width, uint64_t height,
                            uint32_t *pixels, size_t stride_pixels) {
    if (!initialized || pixels == NULL || width == 0U || height == 0U ||
        x >= graphics_logical_width() || y >= graphics_logical_height() ||
        width > graphics_logical_width() - x ||
        height > graphics_logical_height() - y ||
        stride_pixels < width ||
        stride_pixels > SIZE_MAX / sizeof(uint32_t) ||
        width > SIZE_MAX / sizeof(uint32_t) ||
        (height - 1U) >
            (uint64_t)(((SIZE_MAX / sizeof(uint32_t)) -
                        (size_t)width) / stride_pixels)) return false;

    for (uint64_t row = 0U; row < height; ++row) {
        for (uint64_t column = 0U; column < width; ++column) {
            const uint32_t pixel = graphics_read_pixel(x + column, y + row);
            const uint32_t red = unpack_channel(
                pixel, active_surface.red_mask_size,
                active_surface.red_mask_shift);
            const uint32_t green = unpack_channel(
                pixel, active_surface.green_mask_size,
                active_surface.green_mask_shift);
            const uint32_t blue = unpack_channel(
                pixel, active_surface.blue_mask_size,
                active_surface.blue_mask_shift);
            pixels[(size_t)row * stride_pixels + (size_t)column] =
                (red << 16) | (green << 8) | blue;
        }
    }
    return true;
}

/* Commit one coherent dirty region to the scanout target. With a RAM render
 * surface this defers firmware framebuffer writes until the frame is complete.
 */
bool graphics_present(struct nexus_graphics_damage *damage) {
    if (damage == NULL) return false;
    struct nexus_graphics_damage regions[NEXUS_GRAPHICS_MAX_DAMAGE_REGIONS];
    const size_t count = graphics_take_damage_regions(
        regions, NEXUS_GRAPHICS_MAX_DAMAGE_REGIONS);
    if (count == 0U) return false;

    *damage = regions[0];
    for (size_t i = 1U; i < count; ++i)
        *damage = graphics_damage_union(damage, &regions[i]);
    if (!backbuffer_active) return true;

    volatile uint8_t *destination =
        (volatile uint8_t *)output_surface.address;
    const uint8_t *source = (const uint8_t *)active_surface.address;
    for (size_t i = 0U; i < count; ++i) {
        const struct nexus_graphics_damage *region = &regions[i];
        if (region->x >= output_surface.width ||
            region->y >= output_surface.height) continue;
        uint64_t width = region->width;
        uint64_t height = region->height;
        if (width > output_surface.width - region->x)
            width = output_surface.width - region->x;
        if (height > output_surface.height - region->y)
            height = output_surface.height - region->y;
        if (width == 0U || height == 0U) continue;
        for (uint64_t row = 0U; row < height; ++row) {
            const uint32_t *src = (const uint32_t *)(const void *)(
                source + (region->y + row) * active_surface.pitch +
                region->x * 4U);
            uint32_t *dst = (uint32_t *)(uintptr_t)(
                destination + (region->y + row) * output_surface.pitch +
                region->x * 4U);
            size_t remaining = (size_t)width;
            __asm__ volatile ("cld; rep movsl"
                              : "+D"(dst), "+S"(src), "+c"(remaining)
                              :
                              : "memory", "cc");
        }
    }
    return true;
}

void graphics_fill_gradient(
    uint64_t x, uint64_t y, uint64_t width, uint64_t height,
    uint8_t top_left_red, uint8_t top_left_green, uint8_t top_left_blue,
    uint8_t top_right_red, uint8_t top_right_green, uint8_t top_right_blue,
    uint8_t bottom_left_red, uint8_t bottom_left_green, uint8_t bottom_left_blue,
    uint8_t bottom_right_red, uint8_t bottom_right_green,
    uint8_t bottom_right_blue) {
    if (!initialized || width == 0U || height == 0U ||
        width > UINT32_MAX || height > UINT32_MAX ||
        x >= graphics_logical_width() || y >= graphics_logical_height()) return;

    const uint64_t gradient_width = width;
    const uint64_t gradient_height = height;
    if (width > graphics_logical_width() - x)
        width = graphics_logical_width() - x;
    if (height > graphics_logical_height() - y)
        height = graphics_logical_height() - y;
    graphics_mark_damage(x, y, width, height);

    if (graphics_gpu_renderer_ready()) {
        /* A compact 8x6 tile grid keeps the command stream bounded while
         * retaining a smooth-looking broad wallpaper gradient.
         */
        const uint64_t tile_columns = 8U;
        const uint64_t tile_rows = 6U;
        const uint64_t gpu_x_step = graphics_gradient_step(gradient_width);
        const uint64_t gpu_y_step = graphics_gradient_step(gradient_height);
        for (uint64_t tile_y = 0U; tile_y < tile_rows; ++tile_y) {
            const uint64_t row_start = (height * tile_y) / tile_rows;
            const uint64_t row_end = (height * (tile_y + 1U)) / tile_rows;
            if (row_end <= row_start) continue;
            const uint64_t sample_y = row_start + (row_end - row_start) / 2U;
            const uint32_t y_weight = graphics_gradient_weight(
                sample_y, gradient_height, gpu_y_step);
            const uint8_t left_red = graphics_lerp_channel_weight(
                top_left_red, bottom_left_red, y_weight);
            const uint8_t left_green = graphics_lerp_channel_weight(
                top_left_green, bottom_left_green, y_weight);
            const uint8_t left_blue = graphics_lerp_channel_weight(
                top_left_blue, bottom_left_blue, y_weight);
            const uint8_t right_red = graphics_lerp_channel_weight(
                top_right_red, bottom_right_red, y_weight);
            const uint8_t right_green = graphics_lerp_channel_weight(
                top_right_green, bottom_right_green, y_weight);
            const uint8_t right_blue = graphics_lerp_channel_weight(
                top_right_blue, bottom_right_blue, y_weight);
            for (uint64_t tile_x = 0U; tile_x < tile_columns; ++tile_x) {
                const uint64_t column_start =
                    (width * tile_x) / tile_columns;
                const uint64_t column_end =
                    (width * (tile_x + 1U)) / tile_columns;
                if (column_end <= column_start) continue;
                const uint64_t sample_x =
                    column_start + (column_end - column_start) / 2U;
                const uint32_t x_weight = graphics_gradient_weight(
                    sample_x, gradient_width, gpu_x_step);
                const uint32_t color = pack_rgb(
                    graphics_lerp_channel_weight(
                        left_red, right_red, x_weight),
                    graphics_lerp_channel_weight(
                        left_green, right_green, x_weight),
                    graphics_lerp_channel_weight(
                        left_blue, right_blue, x_weight));
                if (!graphics_gpu_draw_rect(
                        x + column_start, y + row_start,
                        column_end - column_start, row_end - row_start,
                        color, 255U)) {
                    graphics_gpu_renderer_stop();
                    tile_y = tile_rows;
                    break;
                }
            }
        }
    }

    const uint64_t x_step = graphics_gradient_step(gradient_width);
    const uint64_t y_step = graphics_gradient_step(gradient_height);
    volatile uint8_t *base = (volatile uint8_t *)active_surface.address;
    for (uint64_t row = 0U; row < height; ++row) {
        const uint32_t y_weight =
            graphics_gradient_weight(row, gradient_height, y_step);
        const uint8_t left_red = graphics_lerp_channel_weight(
            top_left_red, bottom_left_red, y_weight);
        const uint8_t left_green = graphics_lerp_channel_weight(
            top_left_green, bottom_left_green, y_weight);
        const uint8_t left_blue = graphics_lerp_channel_weight(
            top_left_blue, bottom_left_blue, y_weight);
        const uint8_t right_red = graphics_lerp_channel_weight(
            top_right_red, bottom_right_red, y_weight);
        const uint8_t right_green = graphics_lerp_channel_weight(
            top_right_green, bottom_right_green, y_weight);
        const uint8_t right_blue = graphics_lerp_channel_weight(
            top_right_blue, bottom_right_blue, y_weight);
        for (uint64_t column = 0U; column < width; ++column) {
            const uint32_t x_weight = graphics_gradient_weight(
                column, gradient_width, x_step);
            const uint32_t color = pack_rgb(
                graphics_lerp_channel_weight(left_red, right_red, x_weight),
                graphics_lerp_channel_weight(left_green, right_green, x_weight),
                graphics_lerp_channel_weight(left_blue, right_blue, x_weight));
            if (graphics_direct_mapping() &&
                output_brightness_percent == 100U &&
                output_color_temperature_kelvin == 6500U) {
                volatile uint32_t *destination = (volatile uint32_t *)(uintptr_t)
                    (base + (y + row) * active_surface.pitch + (x + column) * 4U);
                *destination = color;
            } else {
                graphics_write_pixel(x + column, y + row, color);
            }
        }
    }
}

uint64_t graphics_pitch(void) {
    return initialized ? active_surface.pitch : 0U;
}

bool graphics_blit_xrgb8888(uint64_t x, uint64_t y, uint64_t width,
                            uint64_t height, const uint32_t *pixels,
                            size_t stride_pixels) {
    if (!initialized || pixels == NULL || width == 0U || height == 0U ||
        x >= graphics_logical_width() || y >= graphics_logical_height() ||
        stride_pixels < width ||
        width > (uint64_t)(SIZE_MAX / sizeof(uint32_t)) ||
        stride_pixels > SIZE_MAX / sizeof(uint32_t) ||
        (height - 1U) >
            (uint64_t)(((SIZE_MAX / sizeof(uint32_t)) -
                        (size_t)width) / stride_pixels)) {
        return false;
    }

    const uint64_t copy_width = width < graphics_logical_width() - x
        ? width : graphics_logical_width() - x;
    const uint64_t copy_height = height < graphics_logical_height() - y
        ? height : graphics_logical_height() - y;
    if (copy_width == 0U || copy_height == 0U ||
        copy_width > SIZE_MAX / sizeof(uint32_t)) return false;

    graphics_mark_damage(x, y, copy_width, copy_height);
    volatile uint8_t *base = (volatile uint8_t *)active_surface.address;
    const bool gpu_small_native_blit = graphics_gpu_renderer_ready() &&
        graphics_direct_mapping() && copy_width <= 64U &&
        copy_height <= 64U && active_surface.red_mask_size == 8U &&
        active_surface.red_mask_shift == 16U &&
        active_surface.green_mask_size == 8U &&
        active_surface.green_mask_shift == 8U &&
        active_surface.blue_mask_size == 8U &&
        active_surface.blue_mask_shift == 0U;
    if (graphics_gpu_renderer_ready() && !gpu_small_native_blit)
        graphics_gpu_renderer_stop();
    if (gpu_small_native_blit) {
        bool gpu_blit_ok = true;
        for (uint64_t row = 0U; row < copy_height && gpu_blit_ok; ++row) {
            const uint32_t *source = pixels + (size_t)row * stride_pixels;
            uint64_t run = 0U;
            while (run < copy_width) {
                const uint32_t color = source[run];
                uint64_t end = run + 1U;
                while (end < copy_width && source[end] == color) ++end;
                if (!graphics_gpu_draw_rect(
                        x + run, y + row, end - run, 1U, color, 255U)) {
                    gpu_blit_ok = false;
                    break;
                }
                run = end;
            }
        }
        if (!gpu_blit_ok) graphics_gpu_renderer_stop();
    }
    const bool native_xrgb = graphics_direct_mapping() &&
        output_brightness_percent == 100U &&
        output_color_temperature_kelvin == 6500U &&
        active_surface.red_mask_size == 8U &&
        active_surface.red_mask_shift == 16U &&
        active_surface.green_mask_size == 8U &&
        active_surface.green_mask_shift == 8U &&
        active_surface.blue_mask_size == 8U &&
        active_surface.blue_mask_shift == 0U;
    for (uint64_t row = 0U; row < copy_height; ++row) {
        const uint32_t *source = pixels + (size_t)row * stride_pixels;
        uint32_t *destination = (uint32_t *)(uintptr_t)(
            base + (y + row) * active_surface.pitch + x * 4U);
        if (native_xrgb) {
            size_t remaining = (size_t)copy_width;
            __asm__ volatile ("cld; rep movsl"
                              : "+D"(destination), "+S"(source),
                                "+c"(remaining)
                              :
                              : "memory", "cc");
        } else {
            for (uint64_t column = 0U; column < copy_width; ++column) {
                const uint32_t pixel = source[column];
                graphics_write_pixel(x + column, y + row, pack_rgb(
                    (uint8_t)(pixel >> 16), (uint8_t)(pixel >> 8),
                    (uint8_t)pixel));
            }
        }
    }
    return true;
}

void graphics_fill_rect(uint64_t x, uint64_t y, uint64_t width,
                        uint64_t height, uint8_t red, uint8_t green,
                        uint8_t blue) {
    if (!initialized || x >= graphics_logical_width() ||
        y >= graphics_logical_height() || width == 0U || height == 0U) return;

    const uint64_t available_width = graphics_logical_width() - x;
    const uint64_t available_height = graphics_logical_height() - y;
    if (width > available_width) width = available_width;
    if (height > available_height) height = available_height;

    graphics_mark_damage(x, y, width, height);
    const uint32_t color = pack_rgb(red, green, blue);
    if (graphics_gpu_renderer_ready() &&
        !graphics_gpu_draw_rect(x, y, width, height, color, 255U))
        graphics_gpu_renderer_stop();
    if (!graphics_direct_mapping()) {
        for (uint64_t row = 0U; row < height; ++row)
            for (uint64_t column = 0U; column < width; ++column)
                graphics_write_pixel(x + column, y + row, color);
        return;
    }
    volatile uint8_t *base = (volatile uint8_t *)active_surface.address;
    /*
     * REP STOSD uses the CPU's optimized string-store path for solid fills.
     * The active scanout is still the firmware-provided GPU framebuffer; this
     * speeds up CPU rasterization without claiming a GPU drawing engine.
     */
    for (uint64_t row = 0U; row < height; ++row) {
        uint32_t *pixels = (uint32_t *)(uintptr_t)
            (base + (y + row) * active_surface.pitch + x * 4U);
        size_t remaining = (size_t)width;
        __asm__ volatile ("cld; rep stosl"
                          : "+D"(pixels), "+c"(remaining)
                          : "a"(color)
                          : "memory", "cc");
    }
}


static uint8_t unpack_channel(uint32_t pixel, uint8_t size, uint8_t shift) {
    const uint32_t maximum = (1U << size) - 1U;
    const uint32_t value = (pixel >> shift) & maximum;
    return (uint8_t)(value * 255U / maximum);
}

static uint8_t graphics_unfilter_channel(uint8_t value,
                                         uint32_t gain) {
    if (output_brightness_percent == 0U || gain == 0U) return 0U;
    uint32_t expanded =
        ((uint32_t)value * 100U) / output_brightness_percent;
    if (expanded > 255U) expanded = 255U;
    expanded = (expanded * 255U) / gain;
    if (expanded > 255U) expanded = 255U;
    return (uint8_t)expanded;
}

static uint32_t graphics_unfilter_pixel(uint32_t pixel) {
    uint32_t red_gain = 255U, green_gain = 255U, blue_gain = 255U;
    graphics_color_gains(&red_gain, &green_gain, &blue_gain);
    const uint8_t red = graphics_unfilter_channel(
        unpack_channel(pixel, active_surface.red_mask_size,
                       active_surface.red_mask_shift), red_gain);
    const uint8_t green = graphics_unfilter_channel(
        unpack_channel(pixel, active_surface.green_mask_size,
                       active_surface.green_mask_shift), green_gain);
    const uint8_t blue = graphics_unfilter_channel(
        unpack_channel(pixel, active_surface.blue_mask_size,
                       active_surface.blue_mask_shift), blue_gain);
    /* Return a raw packed color; callers blend it and pack_rgb reapplies the
     * output effect exactly once on the final write.
     */
    const uint32_t r = ((uint32_t)red *
        ((1U << active_surface.red_mask_size) - 1U) / 255U)
        << active_surface.red_mask_shift;
    const uint32_t g = ((uint32_t)green *
        ((1U << active_surface.green_mask_size) - 1U) / 255U)
        << active_surface.green_mask_shift;
    const uint32_t b = ((uint32_t)blue *
        ((1U << active_surface.blue_mask_size) - 1U) / 255U)
        << active_surface.blue_mask_shift;
    return r | g | b;
}

static uint8_t blend_channel(uint8_t source, uint8_t destination,
                             uint8_t alpha) {
    const uint32_t inverse = 255U - alpha;
    return (uint8_t)(((uint32_t)source * alpha +
                      (uint32_t)destination * inverse + 127U) / 255U);
}

void graphics_blend_rect(uint64_t x, uint64_t y, uint64_t width,
                         uint64_t height, uint8_t red, uint8_t green,
                         uint8_t blue, uint8_t alpha) {
    if (!initialized || alpha == 0U || x >= graphics_logical_width() ||
        y >= graphics_logical_height() || width == 0U || height == 0U) return;
    if (alpha == 255U) {
        graphics_fill_rect(x, y, width, height, red, green, blue);
        return;
    }
    if (width > graphics_logical_width() - x)
        width = graphics_logical_width() - x;
    if (height > graphics_logical_height() - y)
        height = graphics_logical_height() - y;

    graphics_mark_damage(x, y, width, height);
    if (graphics_direct_mapping() && graphics_gpu_renderer_ready() &&
        !graphics_gpu_draw_rect(x, y, width, height,
                                pack_rgb(red, green, blue), alpha))
        graphics_gpu_renderer_stop();
    if (!graphics_direct_mapping()) {
        for (uint64_t row = 0U; row < height; ++row) {
            for (uint64_t column = 0U; column < width; ++column) {
                const uint32_t old = graphics_read_pixel(x + column, y + row);
                graphics_write_pixel(x + column, y + row, pack_rgb(
                    blend_channel(red, unpack_channel(old,
                        active_surface.red_mask_size,
                        active_surface.red_mask_shift), alpha),
                    blend_channel(green, unpack_channel(old,
                        active_surface.green_mask_size,
                        active_surface.green_mask_shift), alpha),
                    blend_channel(blue, unpack_channel(old,
                        active_surface.blue_mask_size,
                        active_surface.blue_mask_shift), alpha)));
            }
        }
        return;
    }
    volatile uint8_t *base = (volatile uint8_t *)active_surface.address;
    for (uint64_t row = 0U; row < height; ++row) {
        volatile uint32_t *pixels = (volatile uint32_t *)(uintptr_t)
            (base + (y + row) * active_surface.pitch + x * 4U);
        for (uint64_t column = 0U; column < width; ++column) {
            const uint32_t old = graphics_unfilter_pixel(pixels[column]);
            const uint8_t old_red = unpack_channel(
                old, active_surface.red_mask_size,
                active_surface.red_mask_shift);
            const uint8_t old_green = unpack_channel(
                old, active_surface.green_mask_size,
                active_surface.green_mask_shift);
            const uint8_t old_blue = unpack_channel(
                old, active_surface.blue_mask_size,
                active_surface.blue_mask_shift);
            pixels[column] = pack_rgb(
                blend_channel(red, old_red, alpha),
                blend_channel(green, old_green, alpha),
                blend_channel(blue, old_blue, alpha));
        }
    }
}



#define NEXUS_GRAPHICS_CIRCLE_MAX_RADIUS 2048U

/* Integer square root with a fixed, small search interval. Circle rasterization
 * is row-based, so the cost is bounded by 4097 scanlines rather than radius^2.
 */
static uint32_t graphics_integer_sqrt(uint32_t value) {
    uint32_t low = 0U;
    uint32_t high = NEXUS_GRAPHICS_CIRCLE_MAX_RADIUS + 1U;
    while (high - low > 1U) {
        const uint32_t middle = low + (high - low) / 2U;
        if (middle * middle <= value) low = middle;
        else high = middle;
    }
    return low;
}

static void graphics_circle_internal(
    uint64_t center_x, uint64_t center_y, uint32_t radius,
    uint8_t red, uint8_t green, uint8_t blue, uint8_t alpha,
    bool blend) {
    if (!initialized || radius > NEXUS_GRAPHICS_CIRCLE_MAX_RADIUS ||
        (blend && alpha == 0U)) return;

    const uint64_t surface_width = graphics_logical_width();
    const uint64_t surface_height = graphics_logical_height();
    if (center_y >= surface_height &&
        center_y - surface_height >= radius) return;

    const uint64_t first_y = center_y > radius
        ? center_y - radius : 0U;
    uint64_t last_y;
    if (center_y >= surface_height) {
        last_y = surface_height - 1U;
    } else {
        const uint64_t available_below = surface_height - 1U - center_y;
        last_y = radius > available_below
            ? surface_height - 1U : center_y + radius;
    }
    if (first_y >= surface_height || first_y > last_y) return;

    const uint32_t radius_squared = radius * radius;
    for (uint64_t y = first_y; y <= last_y; ++y) {
        const uint64_t distance_y = y >= center_y
            ? y - center_y : center_y - y;
        const uint32_t dy = (uint32_t)distance_y;
        const uint32_t horizontal_squared =
            radius_squared - dy * dy;
        const uint32_t span = graphics_integer_sqrt(horizontal_squared);
        uint64_t left;
        uint64_t right;

        if (center_x >= surface_width) {
            const uint64_t distance_left =
                center_x - (surface_width - 1U);
            if (distance_left > span) continue;
            left = center_x > span ? center_x - span : 0U;
            right = surface_width - 1U;
        } else {
            left = center_x > span ? center_x - span : 0U;
            const uint64_t available_right =
                surface_width - 1U - center_x;
            right = span > available_right
                ? surface_width - 1U : center_x + span;
        }

        if (right < left) continue;
        const uint64_t row_width = right - left + 1U;
        if (blend) {
            graphics_blend_rect(left, y, row_width, 1U,
                                red, green, blue, alpha);
        } else {
            graphics_fill_rect(left, y, row_width, 1U,
                               red, green, blue);
        }
    }
}

void graphics_fill_circle(uint64_t center_x, uint64_t center_y,
                          uint32_t radius, uint8_t red, uint8_t green,
                          uint8_t blue) {
    graphics_circle_internal(center_x, center_y, radius,
                             red, green, blue, 255U, false);
}

void graphics_blend_circle(uint64_t center_x, uint64_t center_y,
                           uint32_t radius, uint8_t red, uint8_t green,
                           uint8_t blue, uint8_t alpha) {
    graphics_circle_internal(center_x, center_y, radius,
                             red, green, blue, alpha, true);
}

/*
 * Estimate 4x4 sub-pixel coverage for one pixel in a rounded rectangle's
 * corner. This keeps the high-contrast curved outline smooth without
 * allocating a backbuffer or requiring a graphics device driver.
 */
static uint8_t rounded_corner_coverage(uint32_t radius,
                                       uint64_t pixel_x,
                                       uint64_t pixel_y,
                                       uint64_t width,
                                       uint64_t height,
                                       bool right, bool bottom) {
    const uint64_t radius_q = (uint64_t)radius * 4U;
    const uint64_t center_x_q =
        (right ? width - radius : radius) * 4U;
    const uint64_t center_y_q =
        (bottom ? height - radius : radius) * 4U;
    uint8_t covered = 0U;

    for (uint32_t sy = 1U; sy <= 3U; sy += 2U) {
        const uint64_t sample_y_q = pixel_y * 4U + sy;
        const uint64_t dy = sample_y_q > center_y_q
            ? sample_y_q - center_y_q : center_y_q - sample_y_q;
        for (uint32_t sx = 1U; sx <= 3U; sx += 2U) {
            const uint64_t sample_x_q = pixel_x * 4U + sx;
            const uint64_t dx = sample_x_q > center_x_q
                ? sample_x_q - center_x_q : center_x_q - sample_x_q;
            if (dx * dx + dy * dy <= radius_q * radius_q)
                ++covered;
        }
    }
    return covered;
}

static void graphics_rounded_rect_internal(
    uint64_t x, uint64_t y, uint64_t width, uint64_t height,
    uint32_t radius, uint8_t red, uint8_t green, uint8_t blue,
    uint8_t alpha, bool blend) {
    if (!initialized || x >= graphics_logical_width() ||
        y >= graphics_logical_height() || width == 0U || height == 0U) return;
    if (width > graphics_logical_width() - x)
        width = graphics_logical_width() - x;
    if (height > graphics_logical_height() - y)
        height = graphics_logical_height() - y;
    if (radius > 256U) radius = 256U;
    if ((uint64_t)radius * 2U > width) radius = (uint32_t)(width / 2U);
    if ((uint64_t)radius * 2U > height) radius = (uint32_t)(height / 2U);
    if (alpha == 0U) return;
    if (radius == 0U) {
        if (blend) graphics_blend_rect(x, y, width, height,
                                       red, green, blue, alpha);
        else graphics_fill_rect(x, y, width, height, red, green, blue);
        return;
    }

    const uint64_t center_width = width - (uint64_t)radius * 2U;
    const uint8_t source_alpha = blend ? alpha : 255U;
    for (uint64_t row = 0U; row < height; ++row) {
        const bool top_corner = row < radius;
        const bool bottom_corner = row >= height - radius;
        const bool corner_row = top_corner || bottom_corner;

        if (center_width != 0U) {
            const uint64_t center_x = x + radius;
            if (blend)
                graphics_blend_rect(center_x, y + row, center_width, 1U,
                                    red, green, blue, alpha);
            else
                graphics_fill_rect(center_x, y + row, center_width, 1U,
                                   red, green, blue);
        }
        if (!corner_row) {
            if (blend)
                graphics_blend_rect(x, y + row, radius, 1U,
                                    red, green, blue, alpha);
            else
                graphics_fill_rect(x, y + row, radius, 1U,
                                   red, green, blue);
            if (blend)
                graphics_blend_rect(x + width - radius, y + row,
                                    radius, 1U, red, green, blue, alpha);
            else
                graphics_fill_rect(x + width - radius, y + row,
                                   radius, 1U, red, green, blue);
            continue;
        }

        const uint64_t corner_y = row;
        for (uint64_t column = 0U; column < radius; ++column) {
            uint8_t coverage = rounded_corner_coverage(
                radius, column, corner_y, width, height, false,
                bottom_corner);
            if (coverage != 0U) {
                const uint8_t covered_alpha = (uint8_t)(
                    ((uint16_t)source_alpha * coverage + 2U) / 4U);
                graphics_blend_rect(x + column, y + row, 1U, 1U,
                                    red, green, blue, covered_alpha);
            }

            const uint64_t right_column = width - radius + column;
            coverage = rounded_corner_coverage(
                radius, right_column, corner_y, width, height, true,
                bottom_corner);
            if (coverage != 0U) {
                const uint8_t covered_alpha = (uint8_t)(
                    ((uint16_t)source_alpha * coverage + 2U) / 4U);
                graphics_blend_rect(x + right_column, y + row, 1U, 1U,
                                    red, green, blue, covered_alpha);
            }
        }
    }
}
void graphics_round_rect(uint64_t x, uint64_t y, uint64_t width,
                         uint64_t height, uint32_t radius,
                         uint8_t red, uint8_t green, uint8_t blue) {
    graphics_rounded_rect_internal(x, y, width, height, radius,
                                   red, green, blue, 255U, false);
}

void graphics_blend_round_rect(uint64_t x, uint64_t y, uint64_t width,
                               uint64_t height, uint32_t radius,
                               uint8_t red, uint8_t green, uint8_t blue,
                               uint8_t alpha) {
    if (alpha == 0U) return;
    graphics_rounded_rect_internal(x, y, width, height, radius,
                                   red, green, blue, alpha, true);
}

void graphics_clear(uint8_t red, uint8_t green, uint8_t blue) {
    graphics_fill_rect(0U, 0U, graphics_width(), graphics_height(),
                       red, green, blue);
}

void graphics_draw_rect(uint64_t x, uint64_t y, uint64_t width,
                        uint64_t height, uint8_t red, uint8_t green,
                        uint8_t blue) {
    if (!initialized || x >= graphics_logical_width() ||
        y >= graphics_logical_height() || width == 0U || height == 0U) return;

    /* Clip before computing the far edges so hostile dimensions cannot wrap. */
    if (width > graphics_logical_width() - x)
        width = graphics_logical_width() - x;
    if (height > graphics_logical_height() - y)
        height = graphics_logical_height() - y;

    graphics_fill_rect(x, y, width, 1U, red, green, blue);
    if (height > 1U)
        graphics_fill_rect(x, y + height - 1U, width, 1U, red, green, blue);
    graphics_fill_rect(x, y, 1U, height, red, green, blue);
    if (width > 1U)
        graphics_fill_rect(x + width - 1U, y, 1U, height, red, green, blue);
}

static const struct glyph *find_glyph(char character) {
    if (character >= 'a' && character <= 'z')
        character = (char)(character - 'a' + 'A');
    for (size_t i = 0U; i < sizeof(font) / sizeof(font[0]); ++i) {
        if (font[i].character == character) return &font[i];
    }
    return &font[sizeof(font) / sizeof(font[0]) - 1U];
}

void graphics_draw_text(uint64_t x, uint64_t y, const char *text,
                        uint32_t scale, uint8_t red, uint8_t green,
                        uint8_t blue) {
    if (!initialized || text == NULL || scale == 0U ||
        x >= graphics_logical_width() || y >= graphics_logical_height()) return;

    const uint32_t color = pack_rgb(red, green, blue);
    const uint64_t max_advance = graphics_logical_width() - x;
    const uint64_t max_height = graphics_logical_height() - y;

    for (size_t index = 0U; text[index] != '\0'; ++index) {
        /* Check multiplication before calculating the character position. */
        if ((uint64_t)index > UINT64_MAX / (6U * (uint64_t)scale)) break;
        const uint64_t advance = (uint64_t)index * 6U * (uint64_t)scale;
        if (advance >= max_advance) break;
        graphics_mark_damage(x + advance, y, 5U * (uint64_t)scale,
                             7U * (uint64_t)scale);
        const struct glyph *glyph = find_glyph(text[index]);

        for (uint32_t gy = 0U; gy < 7U; ++gy) {
            const uint64_t glyph_y = (uint64_t)gy * scale;
            if (glyph_y >= max_height) continue;
            for (uint32_t gx = 0U; gx < 5U; ++gx) {
                if ((glyph->rows[gy] & (1U << (4U - gx))) == 0U) continue;
                const uint64_t glyph_x = advance + (uint64_t)gx * scale;
                if (glyph_x >= max_advance) continue;
                for (uint32_t sy = 0U; sy < scale; ++sy) {
                    const uint64_t py_offset = glyph_y + sy;
                    if (py_offset >= max_height) break;
                    for (uint32_t sx = 0U; sx < scale; ++sx) {
                        const uint64_t px_offset = glyph_x + sx;
                        if (px_offset >= max_advance) break;
                        graphics_write_pixel(x + px_offset,
                                              y + py_offset, color);
                    }
                }
            }
        }
    }
}

/* Blend a single antialiased glyph pixel. The destination is kept in the
 * framebuffer's declared channel layout, just like the other primitives.
 */
static void graphics_blend_text_pixel(uint64_t x, uint64_t y,
                                      uint8_t red, uint8_t green,
                                      uint8_t blue, uint8_t alpha) {
    if (alpha == 0U || x >= graphics_logical_width() ||
        y >= graphics_logical_height()) return;
    const uint32_t old = graphics_read_pixel(x, y);
    const uint32_t color = pack_rgb(
        blend_channel(red, unpack_channel(old,
            active_surface.red_mask_size, active_surface.red_mask_shift), alpha),
        blend_channel(green, unpack_channel(old,
            active_surface.green_mask_size, active_surface.green_mask_shift), alpha),
        blend_channel(blue, unpack_channel(old,
            active_surface.blue_mask_size, active_surface.blue_mask_shift), alpha));
    graphics_write_pixel(x, y, color);
}

/* The 5x7 glyph bitmap is scaled as fractional rectangles. Pixel coverage is
 * calculated from the exact overlap with each destination pixel, which keeps
 * fractional font sizes smooth rather than stretching jagged integer blocks.
 */
void graphics_draw_text_aa(uint64_t x, uint64_t y, const char *text,
                           uint32_t scale_16_16, uint8_t red,
                           uint8_t green, uint8_t blue) {
    const uint32_t one = 1U << 16;
    const uint32_t maximum_scale = 4U << 16;
    if (!initialized || text == NULL || x >= graphics_logical_width() ||
        y >= graphics_logical_height() || scale_16_16 < one ||
        scale_16_16 > maximum_scale ||
        graphics_logical_width() > (UINT64_MAX >> 16) ||
        graphics_logical_height() > (UINT64_MAX >> 16)) return;

    const uint64_t max_width = graphics_logical_width() - x;
    const uint64_t max_height = graphics_logical_height() - y;
    const uint64_t max_width_fp = max_width << 16;
    const uint64_t max_height_fp = max_height << 16;

    for (size_t index = 0U; text[index] != '\0'; ++index) {
        if ((uint64_t)index >
            (UINT64_MAX / scale_16_16 - 5U) / 6U) break;
        const uint64_t advance_fp =
            ((uint64_t)index * 6U) * scale_16_16;
        if (advance_fp >= max_width_fp) break;
        const uint64_t glyph_width =
            ((5ULL * scale_16_16) + 0xFFFFU) >> 16;
        const uint64_t glyph_height =
            ((7ULL * scale_16_16) + 0xFFFFU) >> 16;
        graphics_mark_damage(x + (advance_fp >> 16), y,
                             glyph_width, glyph_height);
        const struct glyph *glyph = find_glyph(text[index]);

        for (uint32_t gy = 0U; gy < 7U; ++gy) {
            const uint64_t top_fp = (uint64_t)gy * scale_16_16;
            if (top_fp >= max_height_fp) break;
            const uint64_t bottom_fp = top_fp + scale_16_16;
            const uint64_t first_y = top_fp >> 16;
            uint64_t last_y = (bottom_fp - 1U) >> 16;
            if (last_y >= max_height) last_y = max_height - 1U;

            for (uint32_t gx = 0U; gx < 5U; ++gx) {
                if ((glyph->rows[gy] & (1U << (4U - gx))) == 0U)
                    continue;
                const uint64_t left_fp =
                    advance_fp + (uint64_t)gx * scale_16_16;
                if (left_fp >= max_width_fp) continue;
                const uint64_t right_fp = left_fp + scale_16_16;
                const uint64_t first_x = left_fp >> 16;
                uint64_t last_x = (right_fp - 1U) >> 16;
                if (last_x >= max_width) last_x = max_width - 1U;

                for (uint64_t py = first_y; py <= last_y; ++py) {
                    const uint64_t pixel_top = py << 16;
                    const uint64_t pixel_bottom = pixel_top + one;
                    const uint64_t overlap_y =
                        (bottom_fp < pixel_bottom ? bottom_fp : pixel_bottom) -
                        (top_fp > pixel_top ? top_fp : pixel_top);
                    for (uint64_t px = first_x; px <= last_x; ++px) {
                        const uint64_t pixel_left = px << 16;
                        const uint64_t pixel_right = pixel_left + one;
                        const uint64_t overlap_x =
                            (right_fp < pixel_right ? right_fp : pixel_right) -
                            (left_fp > pixel_left ? left_fp : pixel_left);
                        const uint64_t area = overlap_x * overlap_y;
                        const uint8_t alpha = (uint8_t)(
                            (area * 255U + (1ULL << 31)) >> 32);
                        graphics_blend_text_pixel(x + px, y + py,
                                                  red, green, blue, alpha);
                    }
                }
            }
        }
    }
}
