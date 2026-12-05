#ifndef NEXUS_SCHEDULER_H
#define NEXUS_SCHEDULER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef void (*nexus_thread_entry_t)(void *argument);

#define NEXUS_SCHEDULER_MAX_THREADS 16U
#define NEXUS_SCHEDULER_MAX_CONTEXTS (NEXUS_SCHEDULER_MAX_THREADS + 1U)

enum nexus_scheduler_context_state {
    NEXUS_SCHEDULER_CONTEXT_UNUSED = 0,
    NEXUS_SCHEDULER_CONTEXT_RUNNABLE,
    NEXUS_SCHEDULER_CONTEXT_SLEEPING,
    NEXUS_SCHEDULER_CONTEXT_FINISHED
};

struct nexus_scheduler_context_info {
    uint32_t id;          /* 0 is the bootstrap processor's main context. */
    enum nexus_scheduler_context_state state;
    bool bootstrap_context;
    bool waiting_for_interrupt;
    uint64_t runtime_ticks;
    uint64_t dispatch_count;
    uint64_t wake_tick;
};

struct nexus_scheduler_stats {
    bool initialized;
    bool started;
    bool preemption_enabled;
    uint64_t timer_ticks;
    uint64_t busy_ticks;
    uint64_t idle_ticks;
    uint64_t context_switches;
    size_t context_count;
    size_t runnable_contexts;
    size_t sleeping_contexts;
    size_t finished_contexts;
    struct nexus_scheduler_context_info
        contexts[NEXUS_SCHEDULER_MAX_CONTEXTS];
};

void scheduler_init(void);
bool scheduler_create_thread(nexus_thread_entry_t entry, void *argument);
void scheduler_start(void);
void scheduler_wait(void);
void scheduler_yield(void);
/* Wake deadline-expired workers from the timer IRQ; does not context-switch. */
void scheduler_timer_tick(uint64_t now);
/* Sleep the current scheduler context for at least the requested timer ticks. */
bool scheduler_sleep_ticks(uint64_t ticks);
void scheduler_preempt(void);
void scheduler_set_preemption_enabled(bool enabled);

/* Mark the current context as genuinely idle while it waits with STI;HLT.
 * The state follows that context across a preemptive switch to another thread.
 */
void scheduler_idle_enter(void);
void scheduler_idle_exit(void);
/* Atomically mark this context idle and execute the STI;HLT wait sequence. */
void scheduler_idle_wait(void);

/* Read-only scheduler telemetry. Tick accounting is 100 Hz and therefore
 * has 10 ms resolution; it measures the BSP execution context only.
 */
bool scheduler_get_stats(struct nexus_scheduler_stats *stats);
uint64_t scheduler_current_runtime_ticks(void);
/* Check the internal tick and runtime-accounting invariants. */
bool scheduler_accounting_validate(void);

#endif
