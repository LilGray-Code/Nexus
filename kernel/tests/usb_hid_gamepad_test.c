#include "usb_hid.h"

#include <assert.h>
#include <limits.h>
#include <stdio.h>

static const uint8_t gamepad_descriptor[] = {
    0x05, 0x01,       /* Usage Page (Generic Desktop) */
    0x09, 0x05,       /* Usage (Game Pad) */
    0xA1, 0x01,       /* Collection (Application) */
    0xA1, 0x00,       /* Collection (Physical) */
    0x09, 0x30,       /* Usage (X) */
    0x09, 0x31,       /* Usage (Y) */
    0x15, 0x81,       /* Logical Minimum (-127) */
    0x25, 0x7F,       /* Logical Maximum (127) */
    0x75, 0x08,       /* Report Size (8) */
    0x95, 0x02,       /* Report Count (2) */
    0x81, 0x02,       /* Input (Data, Variable, Absolute) */
    0x05, 0x09,       /* Usage Page (Button) */
    0x19, 0x01,       /* Usage Minimum (1) */
    0x29, 0x08,       /* Usage Maximum (8) */
    0x15, 0x00,       /* Logical Minimum (0) */
    0x25, 0x01,       /* Logical Maximum (1) */
    0x75, 0x01,       /* Report Size (1) */
    0x95, 0x08,       /* Report Count (8) */
    0x81, 0x02,       /* Input (Data, Variable, Absolute) */
    0xC0,             /* End Collection */
    0xC0              /* End Collection */
};

static void test_axes_and_buttons(void) {
    struct nexus_usb_gamepad_layout layout = {0};
    assert(usb_hid_gamepad_parse_descriptor(gamepad_descriptor,
        sizeof(gamepad_descriptor), &layout));
    assert(layout.axis_count == 2U);
    assert(layout.button_count == 8U);
    assert(layout.report_id == 0U);
    assert(layout.report_bytes == 3U);

    const uint8_t report[3] = {0x81U, 0x7FU, 0x05U};
    struct nexus_usb_gamepad_event event = {0};
    assert(usb_hid_gamepad_decode(&layout, report, sizeof(report),
        3U, 0x045EU, 0x028EU, &event));
    assert(event.device_id == 3U);
    assert(event.vendor_id == 0x045EU);
    assert(event.product_id == 0x028EU);
    assert(event.axis_count == 2U);
    assert(event.axes[0] == -32767);
    assert(event.axes[1] == 32767);
    assert(event.buttons == 0x05U);
    assert(event.hat == 0xFFU);
}

static void test_report_id_and_length_checks(void) {
    const uint8_t descriptor[] = {
        0x05,0x01,0x09,0x05,0xA1,0x01,
        0x85,0x01,0x15,0x00,0x26,0xFF,0x00,
        0x75,0x08,0x95,0x02,0x09,0x30,0x09,0x31,0x81,0x02,
        0x05,0x09,0x19,0x01,0x29,0x02,0x15,0x00,0x25,0x01,
        0x75,0x01,0x95,0x02,0x81,0x02,0xC0
    };
    struct nexus_usb_gamepad_layout layout = {0};
    assert(usb_hid_gamepad_parse_descriptor(descriptor,
        sizeof(descriptor), &layout));
    assert(layout.report_id == 1U);
    assert(layout.report_bytes == 4U);
    const uint8_t report[4] = {1U, 0U, 0xFFU, 1U};
    struct nexus_usb_gamepad_event event = {0};
    assert(usb_hid_gamepad_decode(&layout, report, sizeof(report),
        1U, 1U, 2U, &event));
    assert(event.axes[0] == -32767);
    assert(event.axes[1] == 32767);
    assert(event.buttons == 1U);
    assert(!usb_hid_gamepad_decode(&layout, report, 2U,
        1U, 1U, 2U, &event));
    const uint8_t wrong_id[4] = {2U, 0U, 0U, 0U};
    assert(!usb_hid_gamepad_decode(&layout, wrong_id, sizeof(wrong_id),
        1U, 1U, 2U, &event));
}

static void test_hat_direction(void) {
    const uint8_t descriptor[] = {
        0x05,0x01, 0x09,0x05, 0xA1,0x01,
        0x09,0x30, 0x15,0x00, 0x25,0x7F,
        0x75,0x08, 0x95,0x01, 0x81,0x02,
        0x09,0x39, 0x15,0x00, 0x25,0x07,
        0x75,0x04, 0x95,0x01, 0x81,0x02,
        0xC0
    };
    struct nexus_usb_gamepad_layout layout = {0};
    assert(usb_hid_gamepad_parse_descriptor(descriptor,
        sizeof(descriptor), &layout));
    assert(layout.axis_count == 1U);
    assert(layout.hat_size == 4U);
    assert(layout.report_bytes == 2U);
    const uint8_t report[2] = {0x40U, 0x04U};
    struct nexus_usb_gamepad_event event = {0};
    assert(usb_hid_gamepad_decode(&layout, report, sizeof(report),
        1U, 0x1234U, 0x5678U, &event));
    assert(event.hat == 4U);
    assert(event.axis_count == 1U);
}

static void test_extreme_hat_range_is_safe(void) {
    struct nexus_usb_gamepad_layout layout = {0};
    layout.hat_offset = 0U;
    layout.hat_size = 32U;
    layout.hat_minimum = INT32_MIN;
    layout.hat_maximum = INT32_MAX;
    const uint8_t report[4] = {0U, 0U, 0U, 0U};
    layout.report_bytes = 4U;
    struct nexus_usb_gamepad_event event = {0};
    assert(usb_hid_gamepad_decode(&layout, report, sizeof(report),
        1U, 1U, 1U, &event));
    assert(event.hat == 4U);
}

static void test_malformed_descriptor_is_rejected(void) {
    struct nexus_usb_gamepad_layout layout = {0};
    const uint8_t truncated[] = {0x05, 0x01, 0x09};
    assert(!usb_hid_gamepad_parse_descriptor(truncated,
        sizeof(truncated), &layout));
    assert(!usb_hid_gamepad_parse_descriptor(gamepad_descriptor,
        sizeof(gamepad_descriptor), NULL));
    assert(!usb_hid_gamepad_parse_descriptor(NULL,
        sizeof(gamepad_descriptor), &layout));
}


static const uint8_t multi_report_gamepad_descriptor[] = {
    0x05,0x01, 0x09,0x05, 0xA1,0x01,
    /* Report 1: X/Y axes and buttons 1-4. */
    0x85,0x01,
    0x09,0x30, 0x09,0x31,
    0x15,0x81, 0x25,0x7F, 0x75,0x08, 0x95,0x02, 0x81,0x02,
    0x05,0x09, 0x19,0x01, 0x29,0x04,
    0x15,0x00, 0x25,0x01, 0x75,0x01, 0x95,0x04, 0x81,0x02,
    /* Report 2: Z/Rz axes, buttons 5-8 and an eight-way hat. */
    0x85,0x02,
    0x05,0x01, 0x09,0x32, 0x09,0x35,
    0x15,0x81, 0x25,0x7F, 0x75,0x08, 0x95,0x02, 0x81,0x02,
    0x05,0x09, 0x19,0x05, 0x29,0x08,
    0x15,0x00, 0x25,0x01, 0x75,0x01, 0x95,0x04, 0x81,0x02,
    0x05,0x01, 0x09,0x39, 0x15,0x00, 0x25,0x07,
    0x75,0x04, 0x95,0x01, 0x81,0x02,
    0xC0
};

static void test_multi_report_gamepad_merges_partial_state(void) {
    struct nexus_usb_gamepad_multi_layout layout = {0};
    assert(usb_hid_gamepad_parse_descriptor_multi(
        multi_report_gamepad_descriptor,
        sizeof(multi_report_gamepad_descriptor), &layout));
    assert(layout.report_count == 2U);
    assert(layout.max_report_bytes == 4U);
    assert(layout.axis_count == 6U);
    assert(layout.axis_valid_mask ==
        (uint8_t)((1U << 0) | (1U << 1) | (1U << 2) | (1U << 5)));
    assert(layout.button_valid_mask == 0xFFU);
    assert(!usb_hid_gamepad_parse_descriptor(
        multi_report_gamepad_descriptor,
        sizeof(multi_report_gamepad_descriptor),
        &(struct nexus_usb_gamepad_layout){0}));

    struct nexus_usb_gamepad_event state = {0};
    state.hat = NEXUS_USB_GAMEPAD_EVENT_DISCONNECTED;
    const uint8_t report_two[4] = {2U, 0x00U, 0x7FU, 0x25U};
    assert(usb_hid_gamepad_update_state(
        &layout, report_two, sizeof(report_two),
        9U, 0x045EU, 0x0B12U, &state));
    assert(state.device_id == 9U);
    assert(state.vendor_id == 0x045EU);
    assert(state.product_id == 0x0B12U);
    assert(state.axis_count == 6U);
    assert(state.axes[2] == 0);
    assert(state.axes[5] == 32767);
    assert(state.buttons == 0x50U);
    assert(state.hat == 2U);

    /* The first report updates X/Y and buttons 1-4 but preserves report 2. */
    const uint8_t report_one[4] = {1U, 0x81U, 0x7FU, 0x05U};
    assert(usb_hid_gamepad_update_state(
        &layout, report_one, sizeof(report_one),
        9U, 0x045EU, 0x0B12U, &state));
    assert(state.axes[0] == -32767);
    assert(state.axes[1] == 32767);
    assert(state.axes[2] == 0);
    assert(state.axes[5] == 32767);
    assert(state.buttons == 0x55U);
    assert(state.hat == 2U);

    /* Report 2 can release only its button slice without clearing report 1. */
    const uint8_t report_two_released[4] = {2U, 0x00U, 0x00U, 0xF0U};
    assert(usb_hid_gamepad_update_state(
        &layout, report_two_released, sizeof(report_two_released),
        9U, 0x045EU, 0x0B12U, &state));
    assert(state.buttons == 0x05U);
    assert(state.hat == NEXUS_USB_GAMEPAD_HAT_NEUTRAL);
    assert(state.axes[0] == -32767);
    assert(state.axes[1] == 32767);

    /* Unknown IDs and short payloads never partially mutate the snapshot. */
    struct nexus_usb_gamepad_event before = state;
    const uint8_t unknown_report[4] = {3U, 0U, 0U, 0U};
    assert(!usb_hid_gamepad_update_state(
        &layout, unknown_report, sizeof(unknown_report),
        9U, 0x045EU, 0x0B12U, &state));
    assert(!usb_hid_gamepad_update_state(
        &layout, report_one, 2U,
        9U, 0x045EU, 0x0B12U, &state));
    assert(state.buttons == before.buttons);
    assert(state.hat == before.hat);
    for (size_t i = 0U; i < NEXUS_USB_GAMEPAD_MAX_AXES; ++i)
        assert(state.axes[i] == before.axes[i]);
}

int main(void) {
    test_axes_and_buttons();
    test_report_id_and_length_checks();
    test_hat_direction();
    test_extreme_hat_range_is_safe();
    test_malformed_descriptor_is_rejected();
    test_multi_report_gamepad_merges_partial_state();
    puts("NEXUS HID GAMEPAD PARSER/DECODER TESTS PASSED");
    return 0;
}
