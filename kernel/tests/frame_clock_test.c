#include "frame_clock.h"

#include <assert.h>
#include <stdint.h>

int main(void) {
    struct nexus_frame_clock_stats stats;

    assert(!nexus_frame_clock_init(0U, 60U, 0U));
    assert(!nexus_frame_clock_init(1000U, 0U, 0U));
    assert(!nexus_frame_clock_init(1000U, 241U, 0U));
    assert(!nexus_frame_clock_init(30U, 60U, 0U));

    /* The first present is immediate, then 60 Hz is represented as a
     * repeating 16/17 tick cadence at a 1 kHz timer rate.
     */
    assert(nexus_frame_clock_init(1000U, 60U, 100U));
    assert(nexus_frame_clock_due(100U));
    nexus_frame_clock_record_present(100U);
    assert(nexus_frame_clock_get_stats(&stats));
    assert(stats.frames_presented == 1U);
    assert(stats.next_deadline_tick == 116U);

    assert(!nexus_frame_clock_due(115U));
    assert(nexus_frame_clock_due(116U));
    nexus_frame_clock_record_present(116U);
    assert(nexus_frame_clock_get_stats(&stats));
    assert(stats.next_deadline_tick == 133U);
    assert(stats.frames_presented == 2U);

    assert(!nexus_frame_clock_due(132U));
    assert(nexus_frame_clock_due(133U));
    nexus_frame_clock_record_present(136U);
    assert(nexus_frame_clock_get_stats(&stats));
    assert(stats.frames_presented == 3U);
    assert(stats.last_lateness_ticks == 3U);
    assert(stats.max_lateness_ticks == 3U);

    /* Long event-loop stalls advance to the next future deadline, count
     * skipped presentation windows, and never request a burst of catch-up
     * frames.
     */
    assert(nexus_frame_clock_due(200U));
    nexus_frame_clock_record_present(200U);
    assert(nexus_frame_clock_get_stats(&stats));
    assert(stats.frame_deadlines_skipped >= 2U);
    assert(stats.next_deadline_tick > 200U);

    nexus_frame_clock_reset();
    assert(!nexus_frame_clock_get_stats(&stats));
    return 0;
}
