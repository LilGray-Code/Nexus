#ifndef NEXUS_FRAME_CLOCK_H
#define NEXUS_FRAME_CLOCK_H

#include <stdbool.h>
#include <stdint.h>

#define NEXUS_FRAME_CLOCK_MAX_HZ 240U

struct nexus_frame_clock_stats {
    bool initialized;
    uint32_t tick_rate_hz;
    uint32_t target_hz;
    uint64_t next_deadline_tick;
    uint64_t last_deadline_tick;
    uint64_t last_lateness_ticks;
    uint64_t max_lateness_ticks;
    uint64_t frames_presented;
    uint64_t frame_deadlines_skipped;
    uint64_t last_present_tick;
};

/* Initialize a rational frame cadence on a monotonic kernel tick source.
 * The first frame is immediately eligible; subsequent deadlines use
 * fractional tick accumulation to avoid long-term 60 Hz drift.
 */
bool nexus_frame_clock_init(uint32_t tick_rate_hz, uint32_t target_hz,
                            uint64_t now_tick);
void nexus_frame_clock_reset(void);
/* Returns true once per due presentation window and advances missed windows. */
bool nexus_frame_clock_due(uint64_t now_tick);
/* Record a completed scanout after nexus_frame_clock_due() returned true. */
void nexus_frame_clock_record_present(uint64_t now_tick);
bool nexus_frame_clock_get_stats(struct nexus_frame_clock_stats *stats);

#endif
