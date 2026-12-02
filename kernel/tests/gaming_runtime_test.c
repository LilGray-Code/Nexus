#include "gaming_runtime.h"

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static uint64_t test_now_ns = 1000000000ULL;
static uint64_t test_tick_period_ns = 10000000ULL;
static bool test_high_resolution = true;
static uint32_t test_online_cpus = 1U;

uint64_t timer_monotonic_ns(void) { return test_now_ns; }
uint64_t timer_tick_period_ns(void) { return test_tick_period_ns; }
bool timer_monotonic_high_resolution(void) { return test_high_resolution; }
uint32_t nexus_smp_online_cpu_count(void) { return test_online_cpus; }

static void test_process_bound_frame_and_cpu_samples(void) {
    char game_id[NEXUS_GAMING_RUNTIME_ID_MAX + 1U];
    uint32_t pid = 0U;
    uint64_t cpu_busy = 0U;
    uint64_t presents = 0U;
    struct nexus_gaming_perf_report report;

    test_now_ns = 1000000000ULL;
    test_high_resolution = true;
    test_tick_period_ns = 10000000ULL;
    test_online_cpus = 1U;

    assert(!nexus_gaming_runtime_active());
    assert(!nexus_gaming_runtime_record_present(4U, test_now_ns));
    assert(!nexus_gaming_runtime_arm("../BAD", 16666667ULL));
    assert(nexus_gaming_runtime_arm("NEXUS_GAME", 16666667ULL));
    assert(!nexus_gaming_runtime_active());
    assert(!nexus_gaming_runtime_process_start(0U));

    test_now_ns += 50000000ULL; /* Native game loading time. */
    assert(nexus_gaming_runtime_process_start(42U));
    assert(nexus_gaming_runtime_active());
    assert(nexus_gaming_runtime_get_active(
        game_id, sizeof(game_id), &pid, &cpu_busy, &presents));
    assert(strcmp(game_id, "NEXUS_GAME") == 0);
    assert(pid == 42U && cpu_busy == 0U && presents == 0U);

    nexus_gaming_runtime_account_user_tick(99U);
    assert(nexus_gaming_runtime_get_active(
        game_id, sizeof(game_id), &pid, &cpu_busy, &presents));
    assert(cpu_busy == 0U);

    nexus_gaming_runtime_account_user_tick(42U);
    nexus_gaming_runtime_account_user_tick(42U);
    assert(nexus_gaming_runtime_get_active(
        game_id, sizeof(game_id), &pid, &cpu_busy, &presents));
    assert(cpu_busy == 20000000ULL);

    test_now_ns += 16666667ULL;
    assert(nexus_gaming_runtime_record_present(42U, test_now_ns));
    test_now_ns += 16666667ULL;
    assert(nexus_gaming_runtime_record_present(42U, test_now_ns));
    assert(!nexus_gaming_runtime_record_present(77U, test_now_ns));

    /* A running app may read its own live counters, never another PID's. */
    struct nexus_gaming_perf_report live_report;
    uint64_t live_presents = 0U;
    uint64_t live_cpu_busy = 0U;
    assert(!nexus_gaming_runtime_get_live_report(
        77U, test_now_ns, &live_report,
        &live_presents, &live_cpu_busy));
    assert(nexus_gaming_runtime_get_live_report(
        42U, test_now_ns, &live_report,
        &live_presents, &live_cpu_busy));
    assert(live_report.frame_count == 2U);
    assert(live_report.average_frame_time_ns == 16666667ULL);
    assert(live_report.cpu_utilization_valid);
    assert(live_presents == 2U && live_cpu_busy == 20000000ULL);
    /* The snapshot is read-only; the process remains active. */
    assert(nexus_gaming_runtime_active());

    test_now_ns += 16666667ULL;
    nexus_gaming_runtime_process_finish(42U, test_now_ns, false);
    assert(!nexus_gaming_runtime_active());

    assert(nexus_gaming_runtime_get_last_report(
        game_id, sizeof(game_id), &report));
    assert(strcmp(game_id, "NEXUS_GAME") == 0);
    assert(report.frame_count == 2U);
    assert(report.average_fps_milli >= 59900U &&
           report.average_fps_milli <= 60100U);
    assert(report.average_frame_time_ns == 16666667ULL);
    assert(report.cpu_utilization_valid);
    assert(report.cpu_utilization_basis_points > 0U);
    assert(!report.gpu_utilization_valid);
    assert(!report.input_latency_valid);
    assert(!report.memory_valid);
    assert(!report.crashed);
    assert(report.loading_time_valid &&
           report.loading_time_ns == 50000000ULL);
}

static void test_pit_fallback_counts_present_events_not_fake_fps(void) {
    char game_id[NEXUS_GAMING_RUNTIME_ID_MAX + 1U];
    struct nexus_gaming_perf_report report;

    test_now_ns = 2000000000ULL;
    test_high_resolution = false;
    test_tick_period_ns = 10000000ULL;
    assert(nexus_gaming_runtime_arm("PIT_GAME", 16666667ULL));
    assert(nexus_gaming_runtime_process_start(51U));
    test_now_ns += 10000000ULL;
    assert(nexus_gaming_runtime_record_present(51U, test_now_ns));
    test_now_ns += 10000000ULL;
    nexus_gaming_runtime_process_finish(51U, test_now_ns, false);
    assert(nexus_gaming_runtime_get_last_report(
        game_id, sizeof(game_id), &report));
    assert(strcmp(game_id, "PIT_GAME") == 0);
    assert(report.frame_count == 0U);
    assert(report.average_fps_milli == 0U);
    assert(!report.gpu_utilization_valid);
    test_high_resolution = true;
}

static void test_cancel_and_rearm_lifecycle(void) {
    assert(nexus_gaming_runtime_arm("CANCEL_ME", 0U));
    nexus_gaming_runtime_cancel();
    assert(!nexus_gaming_runtime_active());
    assert(nexus_gaming_runtime_arm("SECOND_GAME", 16666667ULL));
    assert(nexus_gaming_runtime_process_start(88U));
    test_now_ns += 10000000ULL;
    nexus_gaming_runtime_process_finish(88U, test_now_ns, true);
    char game_id[NEXUS_GAMING_RUNTIME_ID_MAX + 1U];
    struct nexus_gaming_perf_report report;
    assert(nexus_gaming_runtime_get_last_report(
        game_id, sizeof(game_id), &report));
    assert(strcmp(game_id, "SECOND_GAME") == 0);
    assert(report.crashed);
}

int main(void) {
    test_process_bound_frame_and_cpu_samples();
    test_pit_fallback_counts_present_events_not_fake_fps();
    test_cancel_and_rearm_lifecycle();
    puts("NEXUS GAMING RUNTIME TELEMETRY TESTS PASSED");
    return 0;
}
