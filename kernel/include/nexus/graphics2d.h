#ifndef NEXUS_GRAPHICS2D_H
#define NEXUS_GRAPHICS2D_H

/*
 * Native Nexus 2D drawing helpers.
 *
 * This is a small freestanding CPU rasterizer over an application-owned
 * XRGB8888 buffer. It deliberately uses the Nexus app ABI for presentation
 * and does not require a foreign OS, window system, or graphics API.
 */
#include "nexus/app.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NEXUS_GFX2D_MAX_DIMENSION 4096U
#define NEXUS_GFX2D_MAX_SURFACE_PIXELS 16777216ULL
#define NEXUS_GFX2D_MAX_COORDINATE 1000000
#define NEXUS_GFX2D_MAX_LINE_SPAN 16384LL

struct nexus_gfx2d_surface {
    uint32_t *pixels;
    uint32_t width;
    uint32_t height;
    uint32_t stride_pixels;
    uint32_t clip_x;
    uint32_t clip_y;
    uint32_t clip_width;
    uint32_t clip_height;
};

static inline bool nexus_gfx2d_surface_init(
    struct nexus_gfx2d_surface *surface, uint32_t *pixels,
    uint32_t width, uint32_t height, uint32_t stride_pixels) {
    if (surface == NULL || pixels == NULL ||
        width == 0U || height == 0U ||
        width > NEXUS_GFX2D_MAX_DIMENSION ||
        height > NEXUS_GFX2D_MAX_DIMENSION ||
        stride_pixels < width ||
        stride_pixels > NEXUS_GFX2D_MAX_DIMENSION * 2U)
        return false;
    const uint64_t storage_pixels =
        (uint64_t)stride_pixels * (uint64_t)height;
    if (storage_pixels > NEXUS_GFX2D_MAX_SURFACE_PIXELS)
        return false;

    *surface = (struct nexus_gfx2d_surface){
        .pixels = pixels,
        .width = width,
        .height = height,
        .stride_pixels = stride_pixels,
        .clip_x = 0U,
        .clip_y = 0U,
        .clip_width = width,
        .clip_height = height
    };
    return true;
}

/* Set the clip rectangle to its intersection with the surface. */
static inline bool nexus_gfx2d_set_clip(
    struct nexus_gfx2d_surface *surface,
    int32_t x, int32_t y, int32_t width, int32_t height) {
    if (surface == NULL || surface->pixels == NULL ||
        width <= 0 || height <= 0)
        return false;

    const int64_t left = x < 0 ? 0 : x;
    const int64_t top = y < 0 ? 0 : y;
    const int64_t requested_right = (int64_t)x + width;
    const int64_t requested_bottom = (int64_t)y + height;
    const int64_t right = requested_right > surface->width
        ? surface->width : requested_right;
    const int64_t bottom = requested_bottom > surface->height
        ? surface->height : requested_bottom;
    if (left >= right || top >= bottom ||
        left >= surface->width || top >= surface->height)
        return false;

    surface->clip_x = (uint32_t)left;
    surface->clip_y = (uint32_t)top;
    surface->clip_width = (uint32_t)(right - left);
    surface->clip_height = (uint32_t)(bottom - top);
    return true;
}

static inline void nexus_gfx2d_reset_clip(
    struct nexus_gfx2d_surface *surface) {
    if (surface == NULL || surface->pixels == NULL) return;
    surface->clip_x = 0U;
    surface->clip_y = 0U;
    surface->clip_width = surface->width;
    surface->clip_height = surface->height;
}

static inline void nexus_gfx2d_clear(
    struct nexus_gfx2d_surface *surface, uint32_t color) {
    if (surface == NULL || surface->pixels == NULL) return;
    for (uint32_t y = 0U; y < surface->height; ++y) {
        uint32_t *row = surface->pixels +
            (size_t)y * (size_t)surface->stride_pixels;
        for (uint32_t x = 0U; x < surface->width; ++x)
            row[x] = color & 0x00FFFFFFU;
    }
}

static inline bool nexus_gfx2d_fill_rect(
    struct nexus_gfx2d_surface *surface,
    int32_t x, int32_t y, int32_t width, int32_t height,
    uint32_t color) {
    if (surface == NULL || surface->pixels == NULL ||
        width <= 0 || height <= 0)
        return false;

    const int64_t clip_left = surface->clip_x;
    const int64_t clip_top = surface->clip_y;
    const int64_t clip_right = clip_left + surface->clip_width;
    const int64_t clip_bottom = clip_top + surface->clip_height;
    int64_t left = x;
    int64_t top = y;
    int64_t right = (int64_t)x + width;
    int64_t bottom = (int64_t)y + height;
    if (left < clip_left) left = clip_left;
    if (top < clip_top) top = clip_top;
    if (right > clip_right) right = clip_right;
    if (bottom > clip_bottom) bottom = clip_bottom;
    if (left >= right || top >= bottom) return false;

    color &= 0x00FFFFFFU;
    for (int64_t row = top; row < bottom; ++row) {
        uint32_t *destination = surface->pixels +
            (size_t)row * (size_t)surface->stride_pixels + (size_t)left;
        for (int64_t column = left; column < right; ++column)
            *destination++ = color;
    }
    return true;
}

static inline bool nexus_gfx2d_plot(
    struct nexus_gfx2d_surface *surface,
    int32_t x, int32_t y, uint32_t color) {
    if (surface == NULL || surface->pixels == NULL ||
        x < 0 || y < 0 ||
        (uint32_t)x < surface->clip_x ||
        (uint32_t)y < surface->clip_y ||
        (uint32_t)x >= surface->clip_x + surface->clip_width ||
        (uint32_t)y >= surface->clip_y + surface->clip_height)
        return false;
    surface->pixels[(size_t)(uint32_t)y * surface->stride_pixels +
                    (uint32_t)x] = color & 0x00FFFFFFU;
    return true;
}

static inline int32_t nexus_gfx2d_line_code(
    int64_t x, int64_t y, int64_t left, int64_t top,
    int64_t right, int64_t bottom) {
    int32_t code = 0;
    if (x < left) code |= 1;
    else if (x > right) code |= 2;
    if (y < top) code |= 4;
    else if (y > bottom) code |= 8;
    return code;
}

/* Cohen–Sutherland clipping keeps arbitrarily offscreen endpoints bounded. */
static inline bool nexus_gfx2d_clip_line(
    const struct nexus_gfx2d_surface *surface,
    int32_t *x0, int32_t *y0, int32_t *x1, int32_t *y1) {
    if (surface == NULL || x0 == NULL || y0 == NULL ||
        x1 == NULL || y1 == NULL)
        return false;
    int64_t ax = *x0, ay = *y0, bx = *x1, by = *y1;
    if (ax < -NEXUS_GFX2D_MAX_COORDINATE ||
        ax > NEXUS_GFX2D_MAX_COORDINATE ||
        bx < -NEXUS_GFX2D_MAX_COORDINATE ||
        bx > NEXUS_GFX2D_MAX_COORDINATE ||
        ay < -NEXUS_GFX2D_MAX_COORDINATE ||
        ay > NEXUS_GFX2D_MAX_COORDINATE ||
        by < -NEXUS_GFX2D_MAX_COORDINATE ||
        by > NEXUS_GFX2D_MAX_COORDINATE)
        return false;

    const int64_t left = surface->clip_x;
    const int64_t top = surface->clip_y;
    const int64_t right = left + surface->clip_width - 1;
    const int64_t bottom = top + surface->clip_height - 1;
    for (unsigned int iteration = 0U; iteration < 8U; ++iteration) {
        const int32_t code_a = nexus_gfx2d_line_code(
            ax, ay, left, top, right, bottom);
        const int32_t code_b = nexus_gfx2d_line_code(
            bx, by, left, top, right, bottom);
        if ((code_a | code_b) == 0) {
            *x0 = (int32_t)ax; *y0 = (int32_t)ay;
            *x1 = (int32_t)bx; *y1 = (int32_t)by;
            return true;
        }
        if ((code_a & code_b) != 0) return false;

        const int32_t outside = code_a != 0 ? code_a : code_b;
        int64_t x = 0, y = 0;
        if ((outside & 8) != 0) {
            if (by == ay) return false;
            y = bottom;
            x = ax + (bx - ax) * (bottom - ay) / (by - ay);
        } else if ((outside & 4) != 0) {
            if (by == ay) return false;
            y = top;
            x = ax + (bx - ax) * (top - ay) / (by - ay);
        } else if ((outside & 2) != 0) {
            if (bx == ax) return false;
            x = right;
            y = ay + (by - ay) * (right - ax) / (bx - ax);
        } else {
            if (bx == ax) return false;
            x = left;
            y = ay + (by - ay) * (left - ax) / (bx - ax);
        }
        if (outside == code_a) { ax = x; ay = y; }
        else { bx = x; by = y; }
    }
    return false;
}

static inline bool nexus_gfx2d_line(
    struct nexus_gfx2d_surface *surface,
    int32_t x0, int32_t y0, int32_t x1, int32_t y1,
    uint32_t color) {
    if (!nexus_gfx2d_clip_line(surface, &x0, &y0, &x1, &y1))
        return false;
    int64_t x = x0, y = y0;
    const int64_t target_x = x1, target_y = y1;
    const int64_t dx = target_x >= x ? target_x - x : x - target_x;
    const int64_t sx = x < target_x ? 1 : -1;
    const int64_t dy_abs = target_y >= y ? target_y - y : y - target_y;
    const int64_t dy = -dy_abs;
    const int64_t sy = y < target_y ? 1 : -1;
    int64_t error = dx + dy;
    color &= 0x00FFFFFFU;

    for (;;) {
        (void)nexus_gfx2d_plot(surface, (int32_t)x, (int32_t)y, color);
        if (x == target_x && y == target_y) break;
        const int64_t twice_error = 2 * error;
        if (twice_error >= dy) { error += dy; x += sx; }
        if (twice_error <= dx) { error += dx; y += sy; }
    }
    return true;
}

static inline int64_t nexus_gfx2d_edge(
    int32_t ax, int32_t ay, int32_t bx, int32_t by,
    int64_t px, int64_t py) {
    return (px - (int64_t)ax) * ((int64_t)by - ay) -
           (py - (int64_t)ay) * ((int64_t)bx - ax);
}

static inline bool nexus_gfx2d_fill_triangle(
    struct nexus_gfx2d_surface *surface,
    int32_t ax, int32_t ay, int32_t bx, int32_t by,
    int32_t cx, int32_t cy, uint32_t color) {
    if (surface == NULL || surface->pixels == NULL) return false;
    const int32_t coordinates[6] = {ax, ay, bx, by, cx, cy};
    for (size_t i = 0U; i < 6U; ++i)
        if (coordinates[i] < -NEXUS_GFX2D_MAX_COORDINATE ||
            coordinates[i] > NEXUS_GFX2D_MAX_COORDINATE)
            return false;

    const int64_t area = nexus_gfx2d_edge(ax, ay, bx, by, cx, cy);
    if (area == 0) return false;

    int64_t left = ax, right = ax, top = ay, bottom = ay;
    if (bx < left) left = bx;
    if (cx < left) left = cx;
    if (bx > right) right = bx;
    if (cx > right) right = cx;
    if (by < top) top = by;
    if (cy < top) top = cy;
    if (by > bottom) bottom = by;
    if (cy > bottom) bottom = cy;

    const int64_t clip_left = surface->clip_x;
    const int64_t clip_top = surface->clip_y;
    const int64_t clip_right = clip_left + surface->clip_width - 1;
    const int64_t clip_bottom = clip_top + surface->clip_height - 1;
    if (left < clip_left) left = clip_left;
    if (top < clip_top) top = clip_top;
    if (right > clip_right) right = clip_right;
    if (bottom > clip_bottom) bottom = clip_bottom;
    if (left > right || top > bottom) return false;

    color &= 0x00FFFFFFU;
    bool drew = false;
    for (int64_t y = top; y <= bottom; ++y) {
        uint32_t *row = surface->pixels +
            (size_t)y * surface->stride_pixels;
        for (int64_t x = left; x <= right; ++x) {
            const int64_t e0 = nexus_gfx2d_edge(ax, ay, bx, by, x, y);
            const int64_t e1 = nexus_gfx2d_edge(bx, by, cx, cy, x, y);
            const int64_t e2 = nexus_gfx2d_edge(cx, cy, ax, ay, x, y);
            if ((area > 0 && e0 >= 0 && e1 >= 0 && e2 >= 0) ||
                (area < 0 && e0 <= 0 && e1 <= 0 && e2 <= 0)) {
                row[x] = color;
                drew = true;
            }
        }
    }
    return drew;
}

static inline bool nexus_gfx2d_fill_circle(
    struct nexus_gfx2d_surface *surface,
    int32_t center_x, int32_t center_y, int32_t radius,
    uint32_t color) {
    if (surface == NULL || surface->pixels == NULL ||
        radius < 0 || radius > (int32_t)NEXUS_GFX2D_MAX_DIMENSION ||
        center_x < -NEXUS_GFX2D_MAX_COORDINATE ||
        center_x > NEXUS_GFX2D_MAX_COORDINATE ||
        center_y < -NEXUS_GFX2D_MAX_COORDINATE ||
        center_y > NEXUS_GFX2D_MAX_COORDINATE)
        return false;
    if (radius == 0)
        return nexus_gfx2d_plot(surface, center_x, center_y, color);

    int64_t x = radius, y = 0, error = 1 - x;
    bool drew = false;
    while (x >= y) {
        const int64_t left_a = (int64_t)center_x - x;
        const int64_t left_b = (int64_t)center_x - y;
        const int64_t width_a = 2 * x + 1;
        const int64_t width_b = 2 * y + 1;
        if (nexus_gfx2d_fill_rect(surface, (int32_t)left_a,
                (int32_t)((int64_t)center_y + y),
                (int32_t)width_a, 1, color)) drew = true;
        if (y != 0 && nexus_gfx2d_fill_rect(surface, (int32_t)left_a,
                (int32_t)((int64_t)center_y - y),
                (int32_t)width_a, 1, color)) drew = true;
        if (x != y) {
            if (nexus_gfx2d_fill_rect(surface, (int32_t)left_b,
                    (int32_t)((int64_t)center_y + x),
                    (int32_t)width_b, 1, color)) drew = true;
            if (x != 0 && nexus_gfx2d_fill_rect(surface, (int32_t)left_b,
                    (int32_t)((int64_t)center_y - x),
                    (int32_t)width_b, 1, color)) drew = true;
        }
        ++y;
        if (error < 0) error += 2 * y + 1;
        else { --x; error += 2 * (y - x) + 1; }
    }
    return drew;
}

/* Present a surface in bounded vertical strips using the native Nexus ABI. */
static inline int64_t nexus_gfx2d_present(
    const struct nexus_gfx2d_surface *surface,
    uint32_t screen_x, uint32_t screen_y) {
    if (surface == NULL || surface->pixels == NULL ||
        surface->width == 0U ||
        surface->width > NEXUS_APP_FRAME_MAX_PIXELS ||
        surface->stride_pixels < surface->width ||
        screen_x > UINT32_MAX - surface->width ||
        screen_y > UINT32_MAX - surface->height)
        return -NEXUS_APP_EINVAL;

    const uint32_t rows_per_blit =
        NEXUS_APP_FRAME_MAX_PIXELS / surface->width;
    if (rows_per_blit == 0U) return -NEXUS_APP_EINVAL;
    for (uint32_t row = 0U; row < surface->height;) {
        uint32_t rows = surface->height - row;
        if (rows > rows_per_blit) rows = rows_per_blit;
        const int64_t result = nexus_app_blit(
            screen_x, screen_y + row, surface->width, rows,
            surface->pixels + (size_t)row * surface->stride_pixels,
            surface->stride_pixels);
        if (result < 0) return result;
        row += rows;
    }
    return 0;
}

#endif
