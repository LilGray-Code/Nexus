#include "gaming_runtime.h"

#include "smp.h"
#include "timer.h"

#include <stddef.h>
#include <stdint.h>

enum runtime_state {
    RUNTIME_IDLE = 0,
    RUNTIME_ARMED,
    RUNTIME_RUNNING,
    RUNTIME_FINISHED
};

struct gaming_runtime_state {
    enum runtime_state state;
    char game_id[NEXUS_GAMING_RUNTIME_ID_MAX + 1U];
    uint32_t pid;
    uint64_t cpu_busy_ns;
    uint64_t present_events;
    bool frame_timing_enabled;
    struct nexus_gaming_perf_session session;
};

static struct gaming_runtime_state active_runtime;
static bool last_report_valid;
static char last_report_game_id[NEXUS_GAMING_RUNTIME_ID_MAX + 1U];
static struct nexus_gaming_perf_report last_report;

static bool copy_game_id(char *destination, size_t capacity,
                         const char *source) {
    if (destination == NULL || source == NULL || capacity < 2U)
        return false;
    size_t length = 0U;
    while (length + 1U < capacity && source[length] != '\0') {
        const char c = source[length];
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
              (c >= '0' && c <= '9') || c == '_' || c == '-'))
            return false;
        destination[length] = c;
        ++length;
    }
    if (length == 0U || source[length] != '\0') return false;
    destination[length] = '\0';
    return true;
}

static uint64_t saturating_add(uint64_t left, uint64_t right) {
    return left > UINT64_MAX - right ? UINT64_MAX : left + right;
}

bool nexus_gaming_runtime_arm(const char *game_id,
                              uint64_t target_frame_period_ns) {
    if (active_runtime.state == RUNTIME_ARMED ||
        active_runtime.state == RUNTIME_RUNNING)
        return false;

    struct gaming_runtime_state next = {0};
    if (!copy_game_id(next.game_id, sizeof(next.game_id), game_id))
        return false;
    const uint32_t online_cpus =
        nexus_smp_online_cpu_count() == 0U
            ? 1U : nexus_smp_online_cpu_count();
    const uint64_t now_ns = timer_monotonic_ns();
    if (!nexus_gaming_perf_begin(&next.session, now_ns,
                                 target_frame_period_ns, online_cpus))
        return false;
    next.state = RUNTIME_ARMED;
    next.frame_timing_enabled = timer_monotonic_high_resolution();
    active_runtime = next;
    return true;
}

void nexus_gaming_runtime_cancel(void) {
    if (active_runtime.state == RUNTIME_ARMED)
        active_runtime = (struct gaming_runtime_state){0};
}

bool nexus_gaming_runtime_process_start(uint32_t pid) {
    if (pid == 0U || active_runtime.state != RUNTIME_ARMED) return false;
    const uint64_t now_ns = timer_monotonic_ns();
    if (!nexus_gaming_perf_set_loading_interval(
            &active_runtime.session, active_runtime.session.start_ns,
            now_ns))
        return false;
    active_runtime.pid = pid;
    active_runtime.cpu_busy_ns = 0U;
    active_runtime.present_events = 0U;
    active_runtime.session.last_present_ns = now_ns;
    active_runtime.state = RUNTIME_RUNNING;
    return true;
}

void nexus_gaming_runtime_account_user_tick(uint32_t pid) {
    if (pid == 0U || active_runtime.state != RUNTIME_RUNNING ||
        active_runtime.pid != pid)
        return;
    /* The timer IRQ passes this only when the interrupted CS was ring 3. */
    active_runtime.cpu_busy_ns = saturating_add(
        active_runtime.cpu_busy_ns, timer_tick_period_ns());
}

bool nexus_gaming_runtime_record_present(uint32_t pid, uint64_t present_ns) {
    if (pid == 0U || active_runtime.state != RUNTIME_RUNNING ||
        active_runtime.pid != pid)
        return false;
    if (active_runtime.present_events != UINT64_MAX)
        ++active_runtime.present_events;

    /*
     * A calibrated invariant TSC is required for accurate frame times. If
     * calibration finishes while the game is running, use this present as a
     * fresh baseline and measure the following complete frame interval.
     */
    if (!active_runtime.frame_timing_enabled) {
        if (!timer_monotonic_high_resolution()) return true;
        active_runtime.frame_timing_enabled = true;
        active_runtime.session.last_present_ns = present_ns;
        return true;
    }

    const struct nexus_gaming_perf_sample sample = {0};
    return nexus_gaming_perf_record_frame(&active_runtime.session,
                                           present_ns, &sample);
}

void nexus_gaming_runtime_process_finish(uint32_t pid, uint64_t end_ns,
                                         bool crashed) {
    if (pid == 0U || active_runtime.state != RUNTIME_RUNNING ||
        active_runtime.pid != pid)
        return;

    if (active_runtime.cpu_busy_ns != 0U) {
        active_runtime.session.cpu_busy_total_ns =
            active_runtime.cpu_busy_ns;
        active_runtime.session.measured_sources |=
            NEXUS_GAMING_PERF_SAMPLE_CPU;
    }
    if (!nexus_gaming_perf_finish(&active_runtime.session, end_ns, crashed))
        return;

    last_report_valid = nexus_gaming_perf_report(
        &active_runtime.session, &last_report);
    if (last_report_valid) {
        for (size_t i = 0U; i < sizeof(last_report_game_id); ++i)
            last_report_game_id[i] = active_runtime.game_id[i];
    }
    active_runtime.state = RUNTIME_FINISHED;
}

bool nexus_gaming_runtime_active(void) {
    return active_runtime.state == RUNTIME_RUNNING;
}

bool nexus_gaming_runtime_get_active(char *game_id, size_t game_id_capacity,
                                     uint32_t *pid,
                                     uint64_t *cpu_busy_ns,
                                     uint64_t *present_events) {
    if (active_runtime.state != RUNTIME_RUNNING ||
        game_id == NULL || game_id_capacity == 0U)
        return false;
    if (!copy_game_id(game_id, game_id_capacity, active_runtime.game_id))
        return false;
    if (pid != NULL) *pid = active_runtime.pid;
    if (cpu_busy_ns != NULL) *cpu_busy_ns = active_runtime.cpu_busy_ns;
    if (present_events != NULL)
        *present_events = active_runtime.present_events;
    return true;
}

bool nexus_gaming_runtime_get_live_report(
    uint32_t caller_pid, uint64_t now_ns,
    struct nexus_gaming_perf_report *report,
    uint64_t *present_events) {
    if (caller_pid == 0U || report == NULL ||
        active_runtime.state != RUNTIME_RUNNING ||
        active_runtime.pid != caller_pid ||
        now_ns < active_runtime.session.start_ns)
        return false;

    struct nexus_gaming_perf_session snapshot = active_runtime.session;
    snapshot.end_ns = now_ns;
    snapshot.finished = true;
    snapshot.crashed = false;
    snapshot.cpu_busy_total_ns = active_runtime.cpu_busy_ns;
    if (active_runtime.present_events != 0U)
        snapshot.measured_sources |= NEXUS_GAMING_PERF_SAMPLE_FRAME;
    if (active_runtime.cpu_busy_ns != 0U)
        snapshot.measured_sources |= NEXUS_GAMING_PERF_SAMPLE_CPU;

    if (present_events != NULL)
        *present_events = active_runtime.present_events;
    return nexus_gaming_perf_report(&snapshot, report);
}

bool nexus_gaming_runtime_get_last_report(
    char *game_id, size_t game_id_capacity,
    struct nexus_gaming_perf_report *report) {
    if (!last_report_valid || game_id == NULL || game_id_capacity == 0U ||
        report == NULL ||
        !copy_game_id(game_id, game_id_capacity, last_report_game_id))
        return false;
    *report = last_report;
    return true;
}
