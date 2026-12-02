#ifndef NEXUS_GAMING_RUNTIME_H
#define NEXUS_GAMING_RUNTIME_H

#include "gaming_perf.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NEXUS_GAMING_RUNTIME_ID_MAX 31U

/*
 * One foreground game can currently run at a time. The runtime captures
 * CPU-active timer samples and explicit app-present events. GPU busy, input
 * latency, and memory values remain invalid until their drivers expose
 * trustworthy counters.
 */
bool nexus_gaming_runtime_arm(const char *game_id,
                              uint64_t target_frame_period_ns);
void nexus_gaming_runtime_cancel(void);
bool nexus_gaming_runtime_process_start(uint32_t pid);
void nexus_gaming_runtime_account_user_tick(uint32_t pid);
bool nexus_gaming_runtime_record_present(uint32_t pid, uint64_t present_ns);
void nexus_gaming_runtime_process_finish(uint32_t pid, uint64_t end_ns,
                                         bool crashed);

bool nexus_gaming_runtime_active(void);
bool nexus_gaming_runtime_get_active(char *game_id, size_t game_id_capacity,
                                     uint32_t *pid,
                                     uint64_t *cpu_busy_ns,
                                     uint64_t *present_events,
    uint64_t *cpu_busy_ns);
/* A process may query only its own live telemetry snapshot. */
bool nexus_gaming_runtime_get_live_report(
    uint32_t caller_pid, uint64_t now_ns,
    struct nexus_gaming_perf_report *report,
    uint64_t *present_events);
bool nexus_gaming_runtime_get_last_report(
    char *game_id, size_t game_id_capacity,
    struct nexus_gaming_perf_report *report);

#endif
