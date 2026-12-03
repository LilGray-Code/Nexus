#include "input.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>

void serial_write(const char *text) { (void)text; }
void serial_write_hex(uint64_t value) { (void)value; }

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

static void submit_absolute_mouse(uint32_t buttons, uint16_t x, uint16_t y) {
    const struct nexus_usb_mouse_event event = {
        .buttons = buttons,
        .absolute_x = x,
        .absolute_y = y,
        .absolute_x_valid = true,
        .absolute_y_valid = true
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

static void test_absolute_pointer_coordinates_are_preserved(void) {
    submit_absolute_mouse(0U, 12000U, 48000U);
    submit_absolute_mouse(0U, 24000U, 36000U);
    const struct nexus_input_event event = pop_required();
    assert(event.type == NEXUS_INPUT_MOUSE);
    assert(event.mouse_absolute_x_valid && event.mouse_absolute_y_valid);
    /* Coalescing absolute samples keeps the newest physical position. */
    assert(event.mouse_absolute_x == 24000U);
    assert(event.mouse_absolute_y == 36000U);
    assert(event.mouse_dx == 0 && event.mouse_dy == 0);
    assert(!input_pop_event(&(struct nexus_input_event){0}));
}

static void test_absolute_and_relative_motion_keep_distinct_semantics(void) {
    submit_mouse(0U, 12, -4, 0);
    submit_absolute_mouse(0U, 32000U, 41000U);
    const struct nexus_input_event relative = pop_required();
    const struct nexus_input_event absolute = pop_required();
    assert(relative.mouse_dx == 12 && relative.mouse_dy == -4);
    assert(!relative.mouse_absolute_x_valid);
    assert(absolute.mouse_absolute_x_valid &&
           absolute.mouse_absolute_x == 32000U);
    assert(absolute.mouse_absolute_y_valid &&
           absolute.mouse_absolute_y == 41000U);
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

int main(void) {
    test_adjacent_motion_is_coalesced();
    test_absolute_pointer_coordinates_are_preserved();
    test_absolute_and_relative_motion_keep_distinct_semantics();
    test_button_edges_are_never_coalesced();
    test_motion_saturates_without_integer_wrap();
    test_keyboard_event_separates_mouse_motion();
    puts("NEXUS INPUT MOUSE-QUEUE REGRESSION TESTS PASSED");
    return 0;
}
