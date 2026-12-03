#ifndef NEXUS_XHCI_INPUT_RETRY_H
#define NEXUS_XHCI_INPUT_RETRY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Retry only ports already identified as HID, Bluetooth, or USB hubs. */
#define NEXUS_XHCI_INPUT_RETRY_LIMIT 5U
#define NEXUS_XHCI_INPUT_RETRY_DELAY_TICKS 50ULL

struct nexus_xhci_input_retry_state {
    bool pending;
    uint8_t attempts;
    uint64_t next_tick;
};

static inline bool nexus_xhci_input_retry_schedule(
    struct nexus_xhci_input_retry_state *state, uint64_t now) {
    if (state == NULL) return false;
    if (state->attempts >= NEXUS_XHCI_INPUT_RETRY_LIMIT) {
        state->pending = false;
        state->next_tick = 0U;
        return false;
    }
    ++state->attempts;
    state->pending = true;
    state->next_tick =
        UINT64_MAX - now < NEXUS_XHCI_INPUT_RETRY_DELAY_TICKS
            ? UINT64_MAX
            : now + NEXUS_XHCI_INPUT_RETRY_DELAY_TICKS;
    return true;
}

static inline bool nexus_xhci_input_retry_due(
    const struct nexus_xhci_input_retry_state *state, uint64_t now) {
    return state != NULL && state->pending && now >= state->next_tick;
}

static inline void nexus_xhci_input_retry_clear(
    struct nexus_xhci_input_retry_state *state) {
    if (state != NULL) *state = (struct nexus_xhci_input_retry_state){0};
}

#endif
