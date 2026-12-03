#include "xhci_input_retry.h"

#include <assert.h>
#include <stdint.h>

int main(void) {
    struct nexus_xhci_input_retry_state state = {0};

    assert(!nexus_xhci_input_retry_due(&state, 0U));
    assert(nexus_xhci_input_retry_schedule(&state, 100U));
    assert(state.pending);
    assert(state.attempts == 1U);
    assert(state.next_tick == 150U);
    assert(!nexus_xhci_input_retry_due(&state, 149U));
    assert(nexus_xhci_input_retry_due(&state, 150U));

    assert(nexus_xhci_input_retry_schedule(&state, 150U));
    assert(state.attempts == 2U);
    assert(state.next_tick == 200U);
    assert(nexus_xhci_input_retry_due(&state, 200U));

    assert(nexus_xhci_input_retry_schedule(&state, 200U));
    assert(nexus_xhci_input_retry_schedule(&state, 250U));
    assert(nexus_xhci_input_retry_schedule(&state, 300U));
    assert(!nexus_xhci_input_retry_schedule(&state, 350U));
    assert(!state.pending);
    assert(state.attempts == NEXUS_XHCI_INPUT_RETRY_LIMIT);

    nexus_xhci_input_retry_clear(&state);
    assert(!state.pending);
    assert(state.attempts == 0U);
    assert(state.next_tick == 0U);
    assert(nexus_xhci_input_retry_schedule(&state, UINT64_MAX - 10U));
    assert(state.next_tick == UINT64_MAX);
    assert(!nexus_xhci_input_retry_due(&state, UINT64_MAX - 1U));
    assert(nexus_xhci_input_retry_due(&state, UINT64_MAX));

    return 0;
}
