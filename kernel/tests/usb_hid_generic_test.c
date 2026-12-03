#include "usb_hid_generic.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static const uint8_t generic_keyboard_descriptor[] = {
    0x05,0x01, 0x09,0x06, 0xA1,0x01,
    0x05,0x07, 0x19,0xE0, 0x29,0xE7,
    0x15,0x00, 0x25,0x01, 0x75,0x01, 0x95,0x08, 0x81,0x02,
    0x75,0x08, 0x95,0x01, 0x81,0x01,
    0x19,0x00, 0x29,0x65, 0x15,0x00, 0x25,0x65,
    0x75,0x08, 0x95,0x06, 0x81,0x00,
    0xC0
};

static const uint8_t nkro_keyboard_descriptor[] = {
    0x05,0x01, 0x09,0x06, 0xA1,0x01,
    0x05,0x07, 0x15,0x00, 0x25,0x01,
    0x19,0x00, 0x29,0xFF,
    0x75,0x01, 0x96,0xE8,0x00, 0x81,0x02,
    0xC0
};

static const uint8_t generic_keyboard_report_id_descriptor[] = {
    0x05,0x01, 0x09,0x06, 0xA1,0x01,
    0x85,0x01,
    0x05,0x07, 0x19,0xE0, 0x29,0xE7,
    0x15,0x00, 0x25,0x01, 0x75,0x01, 0x95,0x08, 0x81,0x02,
    0x75,0x08, 0x95,0x01, 0x81,0x01,
    0x19,0x00, 0x29,0x65, 0x15,0x00, 0x25,0x65,
    0x75,0x08, 0x95,0x06, 0x81,0x00,
    0xC0
};

static const uint8_t generic_mouse_descriptor[] = {
    0x05,0x01, 0x09,0x02, 0xA1,0x01,
    0x09,0x01, 0xA1,0x00,
    0x05,0x09, 0x19,0x01, 0x29,0x03,
    0x15,0x00, 0x25,0x01, 0x95,0x03, 0x75,0x01, 0x81,0x02,
    0x95,0x01, 0x75,0x05, 0x81,0x01,
    0x05,0x01, 0x09,0x30, 0x09,0x31,
    0x15,0x81, 0x25,0x7F, 0x75,0x08, 0x95,0x02, 0x81,0x06,
    0x09,0x38, 0x75,0x08, 0x95,0x01, 0x81,0x06,
    0xC0, 0xC0
};

static const uint8_t generic_mouse_16bit_descriptor[] = {
    0x05,0x01, 0x09,0x02, 0xA1,0x01,
    0x09,0x01, 0xA1,0x00,
    0x05,0x09, 0x19,0x01, 0x29,0x05,
    0x15,0x00, 0x25,0x01, 0x95,0x05, 0x75,0x01, 0x81,0x02,
    0x95,0x01, 0x75,0x03, 0x81,0x01,
    0x05,0x01, 0x09,0x30, 0x09,0x31,
    0x16,0x00,0x80, 0x26,0xFF,0x7F,
    0x75,0x10, 0x95,0x02, 0x81,0x06,
    0x09,0x38, 0x15,0x81, 0x25,0x7F,
    0x75,0x08, 0x95,0x01, 0x81,0x06,
    0xC0, 0xC0
};

static void test_generic_keyboard(void) {
    struct nexus_usb_hid_generic_layout layout = {0};
    assert(usb_hid_generic_parse_descriptor(generic_keyboard_descriptor,
        sizeof(generic_keyboard_descriptor), &layout));
    assert(layout.kind == NEXUS_USB_HID_GENERIC_KEYBOARD);
    assert(!layout.has_report_id);
    assert(layout.input_bytes == 8U);
    assert(layout.modifier_mask == 0xFFU);
    assert(layout.key_array_count == 6U);
    assert(layout.key_array_size == 8U);

    const uint8_t report[8] = {0x05U,0U,0x04U,0x05U,0U,0U,0U,0U};
    uint8_t boot_report[8] = {0};
    assert(usb_hid_generic_decode_keyboard(&layout, report,
        sizeof(report), boot_report));
    assert(boot_report[0] == 0x05U);
    assert(boot_report[2] == 0x04U);
    assert(boot_report[3] == 0x05U);

    const uint8_t short_report[7] = {0};
    assert(!usb_hid_generic_decode_keyboard(&layout, short_report,
        sizeof(short_report), boot_report));
}

static void test_nkro_keyboard_bitmap_and_unlimited_key_transitions(void) {
    struct nexus_usb_hid_generic_layout layout = {0};
    assert(usb_hid_generic_parse_descriptor(
        nkro_keyboard_descriptor, sizeof(nkro_keyboard_descriptor), &layout));
    assert(layout.kind == NEXUS_USB_HID_GENERIC_KEYBOARD);
    assert(layout.key_bitmap_count == 232U);
    assert(layout.input_bytes == 29U);
    uint8_t report[29] = {0U};
    for (uint8_t usage = 4U; usage < 16U; ++usage)
        report[usage / 8U] |= (uint8_t)(1U << (usage & 7U));
    report[0xE1U / 8U] |= (uint8_t)(1U << (0xE1U & 7U));
    uint8_t modifiers = 0U, bitmap[32] = {0U};
    assert(usb_hid_generic_decode_keyboard_full(
        &layout, report, sizeof(report), &modifiers, bitmap));
    assert(modifiers == 0x02U);
    for (uint8_t usage = 4U; usage < 16U; ++usage)
        assert((bitmap[usage / 8U] & (uint8_t)(1U << (usage & 7U))) != 0U);
    struct nexus_usb_keyboard_state state = {0};
    usb_hid_keyboard_state_reset(&state);
    uint16_t scancodes[256] = {0U};
    size_t count = usb_hid_keyboard_decode_bitmap_state(
        &state, modifiers, bitmap, scancodes, 256U);
    assert(count == 13U && scancodes[0] == 0x02AU &&
           scancodes[1] == 0x01EU && scancodes[2] == 0x030U);
    const uint8_t empty_bitmap[32] = {0U};
    count = usb_hid_keyboard_decode_bitmap_state(
        &state, 0U, empty_bitmap, scancodes, 256U);
    assert(count == 13U);
    for (size_t i = 0U; i < count; ++i) assert((scancodes[i] & 0x80U) != 0U);
}

static void test_generic_keyboard_with_report_id(void) {
    struct nexus_usb_hid_generic_layout layout = {0};
    assert(usb_hid_generic_parse_descriptor(
        generic_keyboard_report_id_descriptor,
        sizeof(generic_keyboard_report_id_descriptor), &layout));
    assert(layout.kind == NEXUS_USB_HID_GENERIC_KEYBOARD);
    assert(layout.has_report_id);
    assert(layout.report_id == 1U);
    assert(layout.input_bytes == 8U);

    const uint8_t report[9] = {1U,0x02U,0U,0x04U,0U,0U,0U,0U,0U};
    uint8_t boot_report[8] = {0};
    assert(usb_hid_generic_decode_keyboard(&layout, report,
        sizeof(report), boot_report));
    assert(boot_report[0] == 0x02U);
    assert(boot_report[2] == 0x04U);

    const uint8_t wrong_id[9] = {2U,0U,0U,0U,0U,0U,0U,0U,0U};
    assert(!usb_hid_generic_decode_keyboard(&layout, wrong_id,
        sizeof(wrong_id), boot_report));
}

static void test_generic_mouse(void) {
    struct nexus_usb_hid_generic_layout layout = {0};
    assert(usb_hid_generic_parse_descriptor(generic_mouse_descriptor,
        sizeof(generic_mouse_descriptor), &layout));
    assert(layout.kind == NEXUS_USB_HID_GENERIC_MOUSE);
    assert(layout.input_bytes == 4U);
    assert(layout.button_count == 3U);
    assert(layout.x_size == 8U && layout.y_size == 8U);
    assert(layout.wheel_size == 8U);
    assert(layout.x_relative && layout.y_relative && layout.wheel_relative);

    const uint8_t report[4] = {0x05U,0xFEU,0x03U,0xFFU};
    struct nexus_usb_mouse_event event = {0};
    assert(usb_hid_generic_decode_mouse(&layout, report,
        sizeof(report), &event));
    assert(event.buttons == 0x05U);
    assert(event.dx == -2);
    assert(event.dy == 3);
    assert(event.wheel == -1);

    const uint8_t short_report[3] = {0};
    assert(!usb_hid_generic_decode_mouse(&layout, short_report,
        sizeof(short_report), &event));
}

static void test_high_resolution_mouse_motion_is_not_clipped(void) {
    struct nexus_usb_hid_generic_layout layout = {0};
    assert(usb_hid_generic_parse_descriptor(
        generic_mouse_16bit_descriptor,
        sizeof(generic_mouse_16bit_descriptor), &layout));
    assert(layout.kind == NEXUS_USB_HID_GENERIC_MOUSE);
    assert(layout.input_bytes == 6U);
    assert(layout.x_size == 16U && layout.y_size == 16U);

    /* Five buttons, padding, X=300, Y=-300 and wheel=-1. */
    const uint8_t report[6] = {0x05U,0x2CU,0x01U,0xD4U,0xFEU,0xFFU};
    struct nexus_usb_mouse_event event = {0};
    assert(usb_hid_generic_decode_mouse(&layout, report,
        sizeof(report), &event));
    assert(event.buttons == 0x05U);
    assert(event.dx == 300);
    assert(event.dy == -300);
    assert(event.wheel == -1);

    /* Saturate safely at the signed 16-bit bounds without wraparound. */
    const uint8_t extremes[6] = {
        0x01U, 0x00U, 0x80U, 0x00U, 0x80U, 0x7FU
    };
    assert(usb_hid_generic_decode_mouse(&layout, extremes,
        sizeof(extremes), &event));
    assert(event.dx == INT16_MIN);
    assert(event.dy == INT16_MIN);
    assert(event.wheel == 127);
}

static void test_extended_report_id_capacity(void) {
    uint8_t descriptor[512U] = {0U};
    size_t length = 0U;
    const uint8_t prefix[] = {
        0x05U,0x01U,0x09U,0x06U,0xA1U,0x01U
    };
    memcpy(descriptor + length,prefix,sizeof(prefix));
    length += sizeof(prefix);
    for (uint8_t id = 1U; id <= 12U; ++id) {
        const uint8_t report[] = {
            0x85U,id,
            0x05U,0x07U,0x19U,0xE0U,0x29U,0xE7U,
            0x15U,0x00U,0x25U,0x01U,0x75U,0x01U,0x95U,0x08U,0x81U,0x02U,
            0x75U,0x08U,0x95U,0x01U,0x81U,0x01U,
            0x19U,0x00U,0x29U,0x65U,0x15U,0x00U,0x25U,0x65U,
            0x75U,0x08U,0x95U,0x06U,0x81U,0x00U
        };
        assert(length + sizeof(report) < sizeof(descriptor));
        memcpy(descriptor + length,report,sizeof(report));
        length += sizeof(report);
    }
    descriptor[length++] = 0xC0U;

    struct nexus_usb_hid_generic_multi_layout layout = {0};
    assert(usb_hid_generic_parse_descriptor_multi_for_kind(
        descriptor,length,NEXUS_USB_HID_GENERIC_KEYBOARD,&layout));
    assert(layout.report_count == 12U);
    assert(layout.max_report_bytes == 9U);

    const uint8_t report[] = {12U,0x02U,0U,0x04U,0U,0U,0U,0U,0U};
    uint8_t boot[8] = {0U};
    assert(usb_hid_generic_decode_keyboard_multi(
        &layout,report,sizeof(report),boot));
    assert(boot[0] == 0x02U && boot[2] == 0x04U);
}

static void test_descriptor_rejection_and_bounds(void) {
    struct nexus_usb_hid_generic_layout layout = {0};
    assert(!usb_hid_generic_parse_descriptor(NULL, 0U, &layout));
    assert(!usb_hid_generic_parse_descriptor(generic_keyboard_descriptor,
        sizeof(generic_keyboard_descriptor) - 1U, &layout));

    const uint8_t truncated_item[] = {0x05U};
    assert(!usb_hid_generic_parse_descriptor(truncated_item,
        sizeof(truncated_item), &layout));

    const uint8_t unrelated_consumer[] = {
        0x05,0x0C, 0x09,0x01, 0xA1,0x01,
        0x15,0x00, 0x25,0x01, 0x75,0x01, 0x95,0x01,
        0x09,0xE9, 0x81,0x02, 0xC0
    };
    assert(!usb_hid_generic_parse_descriptor(unrelated_consumer,
        sizeof(unrelated_consumer), &layout));
}

int main(void) {
    test_generic_keyboard();
    test_nkro_keyboard_bitmap_and_unlimited_key_transitions();
    test_generic_keyboard_with_report_id();
    test_generic_mouse();
    test_high_resolution_mouse_motion_is_not_clipped();
    test_descriptor_rejection_and_bounds();
    test_extended_report_id_capacity();
    puts("NEXUS GENERIC USB HID MULTI-REPORT KEYBOARD AND MOUSE TESTS PASSED");
    return 0;
}
