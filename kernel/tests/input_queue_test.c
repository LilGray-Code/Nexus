#include "input.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>

void serial_write(const char *text) { (void)text; }
void serial_write_hex(uint64_t value) { (void)value; }
void pic_irq_unmask(uint8_t irq) { (void)irq; }

static void submit_mouse(uint32_t buttons, int16_t dx, int16_t dy, int16_t wheel) {
    const struct nexus_usb_mouse_event event = {
        .buttons = buttons,
        .dx = dx,
        .dy = dy,
        .wheel = wheel,
        .horizontal_wheel = 0
    };
    input_usb_mouse_event(&event);
}

static void submit_mouse_extended(uint32_t buttons, int16_t dx, int16_t dy,
                                  int16_t wheel, int16_t horizontal_wheel) {
    const struct nexus_usb_mouse_event event = {
        .buttons = buttons,
        .dx = dx,
        .dy = dy,
        .wheel = wheel,
        .horizontal_wheel = horizontal_wheel
    };
    input_usb_mouse_event(&event);
}

static struct nexus_input_event pop_required(void) {
    struct nexus_input_event event = {0};
    assert(input_pop_event(&event));
    return event;
}

static void test_adjacent_motion_is_coalesced(void) {
    submit_mouse(0U, 1, -2, 1);
    submit_mouse(0U, 2, 3, -1);
    submit_mouse(0U, -4, 5, 2);

    const struct nexus_input_event event = pop_required();
    assert(event.type == NEXUS_INPUT_MOUSE);
    assert(event.mouse_buttons == 0U);
    assert(event.mouse_dx == -1);
    assert(event.mouse_dy == 6);
    assert(event.mouse_wheel == 2);
    assert(!input_pop_event(&(struct nexus_input_event){0}));
}

static void test_button_edges_are_never_coalesced(void) {
    submit_mouse(0U, 5, 0, 0);
    submit_mouse(1U, 0, 0, 0);
    submit_mouse(0U, 0, 0, 0);

    const struct nexus_input_event move = pop_required();
    const struct nexus_input_event press = pop_required();
    const struct nexus_input_event release = pop_required();
    assert(move.type == NEXUS_INPUT_MOUSE && move.mouse_dx == 5);
    assert(press.type == NEXUS_INPUT_MOUSE && press.mouse_buttons == 1U);
    assert(release.type == NEXUS_INPUT_MOUSE && release.mouse_buttons == 0U);
    assert(!input_pop_event(&(struct nexus_input_event){0}));
}

static void test_motion_saturates_without_integer_wrap(void) {
    submit_mouse_extended(0U, 32760, -32760, 30000, 20000);
    submit_mouse_extended(0U, 100, -100, 10000, 20000);
    const struct nexus_input_event event = pop_required();
    assert(event.mouse_dx == INT16_MAX);
    assert(event.mouse_dy == INT16_MIN);
    assert(event.mouse_wheel == INT16_MAX);
    assert(event.mouse_horizontal_wheel == INT16_MAX);
    assert(!input_pop_event(&(struct nexus_input_event){0}));
}

static void test_keyboard_event_separates_mouse_motion(void) {
    submit_mouse(0U, 1, 0, 0);
    input_test_keyboard_scancode(0x1EU);
    submit_mouse(0U, 2, 0, 0);

    const struct nexus_input_event first = pop_required();
    const struct nexus_input_event key = pop_required();
    const struct nexus_input_event second = pop_required();
    assert(first.type == NEXUS_INPUT_MOUSE && first.mouse_dx == 1);
    assert(key.type == NEXUS_INPUT_KEYBOARD && key.scancode == 0x1EU);
    assert(second.type == NEXUS_INPUT_MOUSE && second.mouse_dx == 2);
    assert(!input_pop_event(&(struct nexus_input_event){0}));
}

static void test_pointer_motion_yields_to_keyboard_transitions(void) {
    const uint32_t drops_before = input_dropped_event_count();
    /* Separate each motion with a key event so adjacent-motion coalescing
     * cannot hide the pressure placed on the shared ring. */
    for (unsigned int i = 0U; i < 112U; ++i) {
        submit_mouse(0U, 1, 0, 0);
        input_test_keyboard_scancode(0x1EU);
    }
    submit_mouse(0U, 1, 0, 0); /* Must yield at the reserved-capacity watermark. */
    assert(input_dropped_event_count() == drops_before + 1U);
    input_test_keyboard_scancode(0x9EU); /* The key-up must still be queued. */

    bool saw_key_release = false;
    size_t count = 0U;
    struct nexus_input_event event;
    while (input_pop_event(&event)) {
        if (event.type == NEXUS_INPUT_KEYBOARD &&
            event.scancode == 0x9EU) saw_key_release = true;
        ++count;
    }
    assert(count == 225U);
    assert(saw_key_release);
}

static void test_full_queue_evicts_motion_for_key_release(void) {
    submit_mouse(0U, 1, 0, 0);
    input_test_keyboard_scancode(0x1EU);
    submit_mouse(0U, 2, 0, 0);
    for (unsigned int i = 0U; i < 252U; ++i)
        input_test_keyboard_scancode(0x1EU);
    input_test_keyboard_scancode(0x9EU);

    bool saw_key_release = false;
    size_t count = 0U;
    struct nexus_input_event event;
    while (input_pop_event(&event)) {
        if (event.type == NEXUS_INPUT_KEYBOARD &&
            event.scancode == 0x9EU) saw_key_release = true;
        ++count;
    }
    assert(count == 255U);
    assert(saw_key_release);
}

int main(void) {
    test_adjacent_motion_is_coalesced();
    test_button_edges_are_never_coalesced();
    test_motion_saturates_without_integer_wrap();
    test_keyboard_event_separates_mouse_motion();
    test_pointer_motion_yields_to_keyboard_transitions();
    test_full_queue_evicts_motion_for_key_release();
    puts("NEXUS INPUT MOUSE-QUEUE REGRESSION TESTS PASSED");
    return 0;
}
