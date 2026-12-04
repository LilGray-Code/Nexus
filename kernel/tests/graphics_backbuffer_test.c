#include "graphics.h"

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define WIDTH 16U
#define HEIGHT 10U
#define PAGE_SIZE 4096U
#define GUARD 0xA5A55A5AU

static uint8_t aligned_backbuffer[PAGE_SIZE] __attribute__((aligned(PAGE_SIZE)));
static bool allocator_enabled = true;
static uint64_t allocations;

bool memory_alloc_contiguous_pages(uint64_t page_count,
                                   uint64_t max_address_exclusive,
                                   uint64_t *physical_address) {
    (void)max_address_exclusive;
    if (!allocator_enabled || page_count != 1U || physical_address == NULL)
        return false;
    ++allocations;
    *physical_address = 0x1000U;
    return true;
}

bool memory_free_contiguous_pages(uint64_t physical_address,
                                  uint64_t page_count) {
    return physical_address == 0x1000U && page_count == 1U;
}

void *memory_phys_to_virt(uint64_t physical_address) {
    return physical_address == 0x1000U ? aligned_backbuffer : NULL;
}

int main(void) {
    uint32_t guarded[WIDTH * HEIGHT + 2U];
    for (size_t i = 0U; i < sizeof(guarded) / sizeof(guarded[0]); ++i)
        guarded[i] = GUARD;
    uint32_t *scanout = &guarded[1];
    for (size_t i = 0U; i < WIDTH * HEIGHT; ++i)
        scanout[i] = 0x00112233U;

    struct nexus_graphics_surface surface = {
        .address = scanout,
        .width = WIDTH,
        .height = HEIGHT,
        .pitch = WIDTH * sizeof(uint32_t),
        .bits_per_pixel = 32U,
        .red_mask_size = 8U, .red_mask_shift = 16U,
        .green_mask_size = 8U, .green_mask_shift = 8U,
        .blue_mask_size = 8U, .blue_mask_shift = 0U
    };

    graphics_set_backbuffer_enabled(true);
    assert(graphics_init(&surface));
    assert(graphics_backbuffer_active());
    assert(allocations == 1U);

    /* Raster writes are cached in RAM until a single damage present. */
    graphics_fill_rect(3U, 2U, 4U, 3U, 255U, 0U, 0U);
    assert(scanout[2U * WIDTH + 3U] == 0x00112233U);
    uint32_t captured[4U * 3U] = {0};
    assert(graphics_read_xrgb8888(3U, 2U, 4U, 3U, captured, 4U));
    assert(captured[0] == 0x00FF0000U);
    assert(captured[11] == 0x00FF0000U);

    struct nexus_graphics_damage damage;
    assert(graphics_present(&damage));
    assert(damage.x == 3U && damage.y == 2U &&
           damage.width == 4U && damage.height == 3U);
    assert(scanout[2U * WIDTH + 3U] == 0x00FF0000U);
    assert(scanout[4U * WIDTH + 6U] == 0x00FF0000U);
    assert(scanout[2U * WIDTH + 2U] == 0x00112233U);
    assert(!graphics_present(&damage));

    /* The cursor can save its background, draw over it, and restore it with
     * a bounded XRGB blit without repainting the rest of the desktop.
     */
    uint32_t underlay[4U] = {0};
    assert(graphics_read_xrgb8888(7U, 4U, 2U, 2U, underlay, 2U));
    graphics_fill_rect(7U, 4U, 2U, 2U, 0U, 255U, 0U);
    assert(graphics_read_xrgb8888(7U, 4U, 2U, 2U, captured, 2U));
    assert(captured[0] == 0x0000FF00U);
    assert(graphics_blit_xrgb8888(7U, 4U, 2U, 2U, underlay, 2U));
    assert(graphics_present(&damage));
    assert(scanout[4U * WIDTH + 7U] == underlay[0]);
    assert(scanout[5U * WIDTH + 8U] == underlay[3]);

    /* Separate cursor-old and cursor-new rectangles stay independent rather
     * than expanding into one large bounding box across the screen.
     */
    graphics_fill_rect(0U, 0U, 1U, 1U, 255U, 0U, 0U);
    graphics_fill_rect(15U, 9U, 1U, 1U, 0U, 0U, 255U);
    struct nexus_graphics_damage sparse[
        NEXUS_GRAPHICS_MAX_DAMAGE_REGIONS];
    const size_t sparse_count = graphics_take_damage_regions(
        sparse, NEXUS_GRAPHICS_MAX_DAMAGE_REGIONS);
    assert(sparse_count == 2U);
    assert(sparse[0].width == 1U && sparse[0].height == 1U);
    assert(sparse[1].width == 1U && sparse[1].height == 1U);
    assert((sparse[0].x == 0U && sparse[1].x == 15U) ||
           (sparse[0].x == 15U && sparse[1].x == 0U));

    /* Repaint and commit them through the backbuffer presentation path. */
    graphics_fill_rect(0U, 0U, 1U, 1U, 255U, 0U, 0U);
    graphics_fill_rect(15U, 9U, 1U, 1U, 0U, 0U, 255U);
    assert(graphics_present(&damage));
    assert(damage.x == 0U && damage.y == 0U &&
           damage.width == WIDTH && damage.height == HEIGHT);
    assert(scanout[0U] == 0x00FF0000U);
    assert(scanout[9U * WIDTH + 15U] == 0x000000FFU);

    /* A larger display that cannot obtain a contiguous render buffer falls
     * back safely to immediate scanout writes instead of leaving a blank UI.
     */
    uint32_t large_scanout[80U * 40U] = {0};
    const struct nexus_graphics_surface large_surface = {
        .address = large_scanout,
        .width = 80U,
        .height = 40U,
        .pitch = 80U * sizeof(uint32_t),
        .bits_per_pixel = 32U,
        .red_mask_size = 8U, .red_mask_shift = 16U,
        .green_mask_size = 8U, .green_mask_shift = 8U,
        .blue_mask_size = 8U, .blue_mask_shift = 0U
    };
    allocator_enabled = false;
    graphics_set_backbuffer_enabled(true);
    assert(graphics_init(&large_surface));
    assert(!graphics_backbuffer_active());
    graphics_fill_rect(0U, 0U, 1U, 1U, 0U, 0U, 255U);
    assert(large_scanout[0] == 0x000000FFU);
    assert(guarded[0] == GUARD);
    assert(guarded[WIDTH * HEIGHT + 1U] == GUARD);

    graphics_set_backbuffer_enabled(false);
    assert(graphics_init(&surface));
    assert(!graphics_backbuffer_active());
    return 0;
}
