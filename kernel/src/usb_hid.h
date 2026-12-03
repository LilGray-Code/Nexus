#ifndef NEXUS_USB_HID_H
#define NEXUS_USB_HID_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct nexus_usb_mouse_event {
    uint32_t buttons;
    int16_t dx;
    int16_t dy;
    int16_t wheel;
    int16_t horizontal_wheel;
    /* Absolute HID pointer axes are normalized to the full 0..65535 range. */
    uint16_t absolute_x;
    uint16_t absolute_y;
    bool absolute_x_valid;
    bool absolute_y_valid;
};

struct nexus_usb_keyboard_state {
    uint8_t previous_report[8];
    bool have_previous_report;
    uint8_t previous_usage_bitmap[32];
    bool have_previous_bitmap;
};

bool usb_hid_mouse_decode_report(const uint8_t *report, size_t report_length,
                                 struct nexus_usb_mouse_event *event);
bool usb_hid_mouse_decode(const uint8_t report[3],
                          struct nexus_usb_mouse_event *event);

void usb_hid_keyboard_state_reset(struct nexus_usb_keyboard_state *state);
size_t usb_hid_keyboard_decode_state(struct nexus_usb_keyboard_state *state,
                                     const uint8_t report[8],
                                     uint16_t *scancodes,
                                     size_t capacity);
size_t usb_hid_keyboard_decode_bitmap_state(
    struct nexus_usb_keyboard_state *state, uint8_t modifiers,
    const uint8_t usage_bitmap[32], uint16_t *scancodes, size_t capacity);
void usb_hid_keyboard_reset(void);
size_t usb_hid_keyboard_decode(const uint8_t report[8],
                               uint16_t *scancodes,
                               size_t capacity);

#define NEXUS_USB_GAMEPAD_MAX_AXES 8U
#define NEXUS_USB_GAMEPAD_MAX_BUTTONS 32U
#define NEXUS_USB_GAMEPAD_MAX_REPORT_BYTES 64U
#define NEXUS_USB_GAMEPAD_EVENT_DISCONNECTED 0x0001U
#define NEXUS_USB_GAMEPAD_HAT_NEUTRAL 0xFFU

struct nexus_usb_gamepad_axis {
    uint16_t bit_offset;
    uint8_t bit_size;
    uint8_t usage;
    int32_t logical_minimum;
    int32_t logical_maximum;
};

struct nexus_usb_gamepad_layout {
    uint8_t report_id;
    uint8_t report_bytes;
    uint8_t axis_count;
    uint8_t button_count;
    uint8_t axis_valid_mask;
    uint8_t reserved0;
    uint16_t reserved1;
    uint32_t button_valid_mask;
    uint16_t button_offsets[NEXUS_USB_GAMEPAD_MAX_BUTTONS];
    uint8_t button_sizes[NEXUS_USB_GAMEPAD_MAX_BUTTONS];
    struct nexus_usb_gamepad_axis axes[NEXUS_USB_GAMEPAD_MAX_AXES];
    uint16_t hat_offset;
    uint8_t hat_size;
    int32_t hat_minimum;
    int32_t hat_maximum;
};

#define NEXUS_USB_GAMEPAD_MAX_REPORTS 8U

/* One physical controller may expose several independent HID input reports.
 * Each report has its own bit layout and report ID; field ownership masks let
 * the decoder merge partial updates into one stable controller snapshot.
 */
struct nexus_usb_gamepad_multi_layout {
    uint8_t report_count;
    uint8_t max_report_bytes;
    uint8_t axis_count;
    uint8_t reserved;
    uint8_t axis_valid_mask;
    uint8_t reserved2[3];
    uint32_t button_valid_mask;
    struct nexus_usb_gamepad_layout reports[NEXUS_USB_GAMEPAD_MAX_REPORTS];
};

struct nexus_usb_gamepad_event {
    uint16_t device_id;
    uint16_t vendor_id;
    uint16_t product_id;
    uint16_t flags;
    uint32_t buttons;
    uint8_t axis_count;
    uint8_t hat;
    uint8_t reserved2[2];
    int16_t axes[NEXUS_USB_GAMEPAD_MAX_AXES];
};

/* Parse one or multiple independent controller input report IDs. */
bool usb_hid_gamepad_parse_descriptor_multi(
    const uint8_t *descriptor, size_t length,
    struct nexus_usb_gamepad_multi_layout *layout);

/* Legacy single-report parser; rejects descriptors with more than one ID. */
bool usb_hid_gamepad_parse_descriptor(
    const uint8_t *descriptor, size_t length,
    struct nexus_usb_gamepad_layout *layout);

/* Merge one matching HID report into a persistent full controller snapshot.
 * Axes/buttons owned by other report IDs retain their last state.
 */
bool usb_hid_gamepad_update_state(
    const struct nexus_usb_gamepad_multi_layout *layout,
    const uint8_t *report, size_t report_length,
    uint16_t device_id, uint16_t vendor_id, uint16_t product_id,
    struct nexus_usb_gamepad_event *state);

/* Decode a single report into a normalized snapshot. */
bool usb_hid_gamepad_decode(
    const struct nexus_usb_gamepad_layout *layout,
    const uint8_t *report, size_t report_length,
    uint16_t device_id, uint16_t vendor_id, uint16_t product_id,
    struct nexus_usb_gamepad_event *event);

#endif
