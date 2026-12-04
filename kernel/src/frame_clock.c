#include "frame_clock.h"

#include <stddef.h>

#define FRAME_CLOCK_MAX_CATCHUP_WINDOWS 4096U

static struct nexus_frame_clock_stats frame_stats;
static uint32_t interval_base_ticks;
static uint32_t interval_remainder;
static uint32_t interval_phase;

static void frame_clock_saturating_add(uint64_t *value, uint64_t amount) {
    if (value == NULL) return;
    if (UINT64_MAX - *value < amount) *value = UINT64_MAX;
    else *value += amount;
}

static bool frame_clock_advance_deadline(void) {
    uint64_t interval = interval_base_ticks;
    interval_phase += interval_remainder;
    if (interval_phase >= frame_stats.target_hz) {
        interval_phase -= frame_stats.target_hz;
        ++interval;
    }
    if (interval == 0U) interval = 1U;
    if (UINT64_MAX - frame_stats.next_deadline_tick < interval) {
        frame_stats.initialized = false;
        return false;
    }
    frame_stats.next_deadline_tick += interval;
    return true;
}

bool nexus_frame_clock_init(uint32_t tick_rate_hz, uint32_t target_hz,
                            uint64_t now_tick) {
    nexus_frame_clock_reset();
    if (tick_rate_hz == 0U || target_hz == 0U ||
        target_hz > NEXUS_FRAME_CLOCK_MAX_HZ ||
        target_hz > tick_rate_hz) return false;

    interval_base_ticks = tick_rate_hz / target_hz;
    interval_remainder = tick_rate_hz % target_hz;
    interval_phase = 0U;
    frame_stats = (struct nexus_frame_clock_stats){
        .initialized = true,
        .tick_rate_hz = tick_rate_hz,
        .target_hz = target_hz,
        .next_deadline_tick = now_tick,
        .last_deadline_tick = now_tick
    };
    return true;
}

void nexus_frame_clock_reset(void) {
    frame_stats = (struct nexus_frame_clock_stats){0};
    interval_base_ticks = 0U;
    interval_remainder = 0U;
    interval_phase = 0U;
}

bool nexus_frame_clock_due(uint64_t now_tick) {
    if (!frame_stats.initialized ||
        now_tick < frame_stats.next_deadline_tick) return false;

    uint64_t due_windows = 0U;
    uint64_t last_due_deadline = frame_stats.next_deadline_tick;
    do {
        last_due_deadline = frame_stats.next_deadline_tick;
        ++due_windows;
        if (!frame_clock_advance_deadline()) break;
    } while (frame_stats.next_deadline_tick <= now_tick &&
             due_windows < FRAME_CLOCK_MAX_CATCHUP_WINDOWS);

    if (due_windows > 1U)
        frame_clock_saturating_add(
            &frame_stats.frame_deadlines_skipped, due_windows - 1U);

    /* Recover from a very long suspend without running an unbounded catch-up
     * loop. Re-anchor the rational cadence at the current monotonic tick.
     */
    if (frame_stats.initialized &&
        frame_stats.next_deadline_tick <= now_tick) {
        const uint64_t remaining = now_tick - frame_stats.next_deadline_tick;
        const uint64_t estimated = interval_base_ticks == 0U
            ? 1U : remaining / interval_base_ticks + 1U;
        frame_clock_saturating_add(
            &frame_stats.frame_deadlines_skipped, estimated);
        frame_stats.next_deadline_tick = now_tick;
        interval_phase = 0U;
        if (!frame_clock_advance_deadline()) return true;
    }

    frame_stats.last_deadline_tick = last_due_deadline;
    frame_stats.last_lateness_ticks = now_tick - last_due_deadline;
    if (frame_stats.last_lateness_ticks > frame_stats.max_lateness_ticks)
        frame_stats.max_lateness_ticks = frame_stats.last_lateness_ticks;
    return true;
}

void nexus_frame_clock_record_present(uint64_t now_tick) {
    if (!frame_stats.initialized) return;
    frame_clock_saturating_add(&frame_stats.frames_presented, 1U);
    frame_stats.last_present_tick = now_tick;
    if (now_tick >= frame_stats.last_deadline_tick) {
        const uint64_t lateness = now_tick - frame_stats.last_deadline_tick;
        frame_stats.last_lateness_ticks = lateness;
        if (lateness > frame_stats.max_lateness_ticks)
            frame_stats.max_lateness_ticks = lateness;
    }
}

bool nexus_frame_clock_get_stats(struct nexus_frame_clock_stats *stats) {
    if (stats == NULL || !frame_stats.initialized) return false;
    *stats = frame_stats;
    return true;
}
