#include "usb_hid_generic.h"

#include <limits.h>
#include <string.h>

#define HID_USAGE_PAGE_GENERIC_DESKTOP 0x01U
#define HID_USAGE_PAGE_KEYBOARD        0x07U
#define HID_USAGE_PAGE_BUTTON          0x09U
#define HID_USAGE_PAGE_CONSUMER        0x0CU
#define HID_USAGE_PAGE_DIGITIZERS       0x0DU
#define HID_USAGE_TOUCH_PEN             0x02U
#define HID_USAGE_TOUCH_SCREEN          0x04U
#define HID_USAGE_TOUCH_PAD             0x05U
#define HID_USAGE_TIP_SWITCH            0x42U
#define HID_USAGE_AC_PAN               0x0238U
#define HID_USAGE_KEYBOARD             0x06U
#define HID_USAGE_MOUSE                0x02U
#define HID_USAGE_X                    0x30U
#define HID_USAGE_Y                    0x31U
#define HID_USAGE_WHEEL                0x38U
#define HID_ITEM_LONG                 0xFEU
#define HID_MAX_REPORT_BITS           2040U
#define HID_MAX_LOCAL_USAGES          32U
#define HID_GLOBAL_STACK_DEPTH        4U

struct hid_global_state {
    uint32_t usage_page;
    int32_t logical_minimum;
    int32_t logical_maximum;
    uint32_t report_size;
    uint32_t report_count;
    uint8_t report_id;
};

struct hid_local_state {
    uint32_t usages[HID_MAX_LOCAL_USAGES];
    uint8_t usage_count;
    uint32_t usage_minimum;
    uint32_t usage_maximum;
    bool has_usage_range;
};

static uint32_t hid_unsigned(const uint8_t *bytes, uint8_t size) {
    uint32_t value = 0U;
    for (uint8_t i = 0U; i < size; ++i)
        value |= (uint32_t)bytes[i] << (8U * i);
    return value;
}

static int32_t hid_signed(uint32_t value, uint8_t size) {
    if (size == 0U) return 0;
    if (size >= 4U) return (int32_t)value;
    const uint8_t bits = (uint8_t)(size * 8U);
    const uint32_t sign = 1U << (bits - 1U);
    if ((value & sign) != 0U)
        value |= ~((1U << bits) - 1U);
    return (int32_t)value;
}

static uint32_t hid_usage(uint32_t raw, uint8_t size, uint32_t page) {
    return size == 4U ? raw : ((page & 0xFFFFU) << 16) | (raw & 0xFFFFU);
}

static void hid_local_reset(struct hid_local_state *local) {
    *local = (struct hid_local_state){0};
}

static bool hid_local_get_usage(const struct hid_local_state *local,
                                uint32_t index, uint32_t page,
                                uint32_t *usage) {
    if (local == NULL || usage == NULL) return false;
    if (index < local->usage_count) {
        *usage = local->usages[index];
        return true;
    }
    if (local->has_usage_range &&
        local->usage_minimum <= local->usage_maximum &&
        index <= local->usage_maximum - local->usage_minimum) {
        *usage = ((page & 0xFFFFU) << 16) |
                 (local->usage_minimum + index);
        return true;
    }
    return false;
}

static void hid_add_usage(struct hid_local_state *local, uint32_t usage) {
    if (local->usage_count < HID_MAX_LOCAL_USAGES)
        local->usages[local->usage_count++] = usage;
}

static bool hid_layout_set_report_id(
    struct nexus_usb_hid_generic_layout *layout,
    bool *report_id_initialized, uint8_t report_id) {
    if (!*report_id_initialized) {
        layout->has_report_id = report_id != 0U;
        layout->report_id = report_id;
        *report_id_initialized = true;
        return true;
    }
    return layout->has_report_id == (report_id != 0U) &&
           (!layout->has_report_id || layout->report_id == report_id);
}

static bool hid_record_input(
    struct nexus_usb_hid_generic_layout *layout,
    const struct hid_global_state *global,
    const struct hid_local_state *local,
    uint32_t flags, uint32_t *input_bit_offset,
    bool in_target_application) {
    if (layout == NULL || global == NULL || local == NULL ||
        input_bit_offset == NULL || global->report_size == 0U ||
        global->report_size > 32U || global->report_count == 0U)
        return false;
    const bool keyboard_bitmap_field = in_target_application &&
        layout->kind == NEXUS_USB_HID_GENERIC_KEYBOARD &&
        global->usage_page == HID_USAGE_PAGE_KEYBOARD &&
        global->report_size == 1U && (flags & 0x02U) != 0U &&
        global->report_count <= HID_MAX_REPORT_BITS;
    const bool extended_mouse_field = in_target_application &&
        layout->kind == NEXUS_USB_HID_GENERIC_MOUSE &&
        global->report_count <= HID_MAX_REPORT_BITS;
    if (global->report_count > 64U && !keyboard_bitmap_field &&
        !extended_mouse_field)
        return false;

    const uint64_t field_bits =
        (uint64_t)global->report_size * global->report_count;
    if (field_bits > HID_MAX_REPORT_BITS ||
        (uint64_t)*input_bit_offset + field_bits > HID_MAX_REPORT_BITS)
        return false;

    if (in_target_application && (flags & 0x01U) == 0U) {
        const bool variable = (flags & 0x02U) != 0U;
        if (layout->kind == NEXUS_USB_HID_GENERIC_KEYBOARD &&
            global->usage_page == HID_USAGE_PAGE_KEYBOARD) {
            if (variable && global->report_size == 1U) {
                for (uint32_t i = 0U; i < global->report_count; ++i) {
                    uint32_t usage = 0U;
                    if (!hid_local_get_usage(local, i,
                            global->usage_page, &usage)) continue;
                    if ((usage >> 16) != HID_USAGE_PAGE_KEYBOARD) continue;
                    const uint32_t id = usage & 0xFFFFU;
                    if (id >= 0xE0U && id <= 0xE7U) {
                        const uint8_t modifier = (uint8_t)(id - 0xE0U);
                        layout->modifier_bit_offset[modifier] =
                            (uint16_t)(*input_bit_offset + i);
                        layout->modifier_mask |= (uint8_t)(1U << modifier);
                    }
                }
                if (layout->key_bitmap_count == 0U &&
                    global->report_count <= 256U) {
                    uint32_t minimum = 0U;
                    bool contiguous = true;
                    if (local->has_usage_range) {
                        minimum = local->usage_minimum;
                        if ((minimum >> 16) != HID_USAGE_PAGE_KEYBOARD ||
                            (local->usage_maximum >> 16) !=
                                HID_USAGE_PAGE_KEYBOARD ||
                            local->usage_maximum < minimum ||
                            local->usage_maximum - minimum + 1U <
                                global->report_count)
                            contiguous = false;
                    } else if (local->usage_count >= global->report_count) {
                        minimum = local->usages[0];
                        for (uint32_t i = 0U; i < global->report_count; ++i) {
                            if ((local->usages[i] >> 16) !=
                                    HID_USAGE_PAGE_KEYBOARD ||
                                local->usages[i] != minimum + i) {
                                contiguous = false;
                                break;
                            }
                        }
                    } else {
                        contiguous = false;
                    }
                    if (contiguous &&
                        (minimum >> 16) == HID_USAGE_PAGE_KEYBOARD) {
                        const uint32_t first = minimum & 0xFFFFU;
                        const uint32_t last =
                            first + global->report_count - 1U;
                        const bool modifier_only =
                            first >= 0xE0U && last <= 0xE7U;
                        if (last <= 0xFFU && !modifier_only) {
                            layout->key_bitmap_bit_offset =
                                (uint16_t)*input_bit_offset;
                            layout->key_bitmap_count =
                                (uint16_t)global->report_count;
                            layout->key_bitmap_usage_minimum =
                                (uint8_t)first;
                        }
                    }
                }
            } else if (!variable && global->report_size == 8U &&
                       layout->key_array_count == 0U &&
                       global->report_count >= 1U &&
                       global->report_count <= 8U) {
                uint32_t minimum = local->has_usage_range
                    ? local->usage_minimum : (HID_USAGE_PAGE_KEYBOARD << 16);
                uint32_t maximum = local->has_usage_range
                    ? local->usage_maximum
                    : ((HID_USAGE_PAGE_KEYBOARD << 16) | 0x65U);
                if ((minimum >> 16) != HID_USAGE_PAGE_KEYBOARD ||
                    (maximum >> 16) != HID_USAGE_PAGE_KEYBOARD)
                    return false;
                minimum &= 0xFFFFU;
                maximum &= 0xFFFFU;
                if (minimum > 0xFFU || maximum > 0xFFU ||
                    minimum > maximum) return false;
                layout->key_array_bit_offset = (uint16_t)*input_bit_offset;
                layout->key_array_size = 8U;
                layout->key_array_count = (uint8_t)global->report_count;
                layout->key_usage_minimum = (uint8_t)minimum;
                layout->key_usage_maximum = (uint8_t)maximum;
            }
        } else if (layout->kind == NEXUS_USB_HID_GENERIC_MOUSE) {
            if (global->usage_page == HID_USAGE_PAGE_BUTTON &&
                variable && global->report_size == 1U) {
                for (uint32_t i = 0U; i < global->report_count; ++i) {
                    uint32_t usage = 0U;
                    if (!hid_local_get_usage(local, i,
                            global->usage_page, &usage)) continue;
                    if ((usage >> 16) != HID_USAGE_PAGE_BUTTON) continue;
                    const uint32_t id = usage & 0xFFFFU;
                    if (id >= 1U && id <= 32U) {
                        const uint8_t button = (uint8_t)(id - 1U);
                        layout->button_bit_offset[button] =
                            (uint16_t)(*input_bit_offset + i);
                        if (layout->button_count <= button)
                            layout->button_count = (uint8_t)(button + 1U);
                    }
                }
            } else if (global->usage_page == HID_USAGE_PAGE_DIGITIZERS &&
                       variable && global->report_size == 1U) {
                /* A single-contact touchscreen/touchpad Tip Switch is exposed
                 * as the primary pointer button. Multi-contact gesture
                 * arbitration remains a separate input-service feature. */
                for (uint32_t i = 0U; i < global->report_count; ++i) {
                    uint32_t usage = 0U;
                    if (!hid_local_get_usage(local, i,
                            global->usage_page, &usage)) continue;
                    if ((usage >> 16) != HID_USAGE_PAGE_DIGITIZERS ||
                        (usage & 0xFFFFU) != HID_USAGE_TIP_SWITCH) continue;
                    layout->button_bit_offset[0] =
                        (uint16_t)(*input_bit_offset + i);
                    if (layout->button_count == 0U)
                        layout->button_count = 1U;
                }
            } else if (global->usage_page ==
                       HID_USAGE_PAGE_GENERIC_DESKTOP && variable &&
                       global->report_size >= 1U &&
                       global->report_size <= 16U) {
                for (uint32_t i = 0U; i < global->report_count; ++i) {
                    uint32_t usage = 0U;
                    if (!hid_local_get_usage(local, i,
                            global->usage_page, &usage)) continue;
                    if ((usage >> 16) != HID_USAGE_PAGE_GENERIC_DESKTOP)
                        continue;
                    const uint32_t id = usage & 0xFFFFU;
                    const uint16_t bit_offset = (uint16_t)(
                        *input_bit_offset + i * global->report_size);
                    if (id == HID_USAGE_X) {
                        layout->x_bit_offset = bit_offset;
                        layout->x_size = (uint8_t)global->report_size;
                        layout->x_logical_minimum = global->logical_minimum;
                        layout->x_logical_maximum = global->logical_maximum;
                        layout->x_relative = (flags & 0x04U) != 0U;
                    } else if (id == HID_USAGE_Y) {
                        layout->y_bit_offset = bit_offset;
                        layout->y_size = (uint8_t)global->report_size;
                        layout->y_logical_minimum = global->logical_minimum;
                        layout->y_logical_maximum = global->logical_maximum;
                        layout->y_relative = (flags & 0x04U) != 0U;
                    } else if (id == HID_USAGE_WHEEL) {
                        layout->wheel_bit_offset = bit_offset;
                        layout->wheel_size = (uint8_t)global->report_size;
                        layout->wheel_logical_minimum =
                            global->logical_minimum;
                        layout->wheel_relative = (flags & 0x04U) != 0U;
                    }
                }
            } else if (global->usage_page == HID_USAGE_PAGE_CONSUMER &&
                       variable && global->report_size >= 1U &&
                       global->report_size <= 16U) {
                /* Consumer AC Pan is the standard horizontal-scroll usage. */
                for (uint32_t i = 0U; i < global->report_count; ++i) {
                    uint32_t usage = 0U;
                    if (!hid_local_get_usage(local, i,
                            global->usage_page, &usage)) continue;
                    if ((usage >> 16) != HID_USAGE_PAGE_CONSUMER ||
                        (usage & 0xFFFFU) != HID_USAGE_AC_PAN) continue;
                    layout->horizontal_wheel_bit_offset = (uint16_t)(
                        *input_bit_offset + i * global->report_size);
                    layout->horizontal_wheel_size =
                        (uint8_t)global->report_size;
                    layout->horizontal_wheel_logical_minimum =
                        global->logical_minimum;
                    layout->horizontal_wheel_relative =
                        (flags & 0x04U) != 0U;
                }
            }
        }
    }

    *input_bit_offset += field_bits;
    return true;
}

static bool usb_hid_generic_parse_descriptor_kind(
    const uint8_t *descriptor, size_t descriptor_length,
    struct nexus_usb_hid_generic_layout *layout,
    enum nexus_usb_hid_generic_kind requested_kind) {
    if (descriptor == NULL || layout == NULL ||
        descriptor_length == 0U || descriptor_length > 2048U ||
        requested_kind > NEXUS_USB_HID_GENERIC_MOUSE) return false;

    *layout = (struct nexus_usb_hid_generic_layout){0};
    struct hid_global_state global = {
        .usage_page = 0U,
        .logical_minimum = 0,
        .logical_maximum = 0,
        .report_size = 0U,
        .report_count = 0U,
        .report_id = 0U
    };
    struct hid_global_state global_stack[HID_GLOBAL_STACK_DEPTH];
    uint8_t global_depth = 0U;
    struct hid_local_state local = {0};
    bool in_target_application = false;
    uint8_t collection_depth = 0U;
    bool report_id_initialized = false;
    uint32_t input_bit_offset = 0U;
    size_t offset = 0U;

    while (offset < descriptor_length) {
        const uint8_t prefix = descriptor[offset++];
        if (prefix == HID_ITEM_LONG) {
            if (offset + 2U > descriptor_length) return false;
            const uint8_t size = descriptor[offset];
            offset += 2U;
            if (offset + size > descriptor_length) return false;
            offset += size;
            continue;
        }

        const uint8_t size_code = (uint8_t)(prefix & 0x03U);
        const uint8_t item_size = size_code == 3U ? 4U : size_code;
        const uint8_t item_type = (uint8_t)((prefix >> 2) & 0x03U);
        const uint8_t item_tag = (uint8_t)(prefix >> 4);
        if (offset + item_size > descriptor_length) return false;
        const uint32_t value = hid_unsigned(&descriptor[offset], item_size);
        offset += item_size;

        if (item_type == 1U) { /* Global item. */
            switch (item_tag) {
                case 0U: global.usage_page = value; break;
                case 1U:
                    global.logical_minimum = hid_signed(value, item_size);
                    break;
                case 2U:
                    global.logical_maximum = global.logical_minimum < 0
                        ? hid_signed(value, item_size) : (int32_t)value;
                    break;
                case 7U: global.report_size = value; break;
                case 8U:
                    if (value == 0U || value > 255U) return false;
                    global.report_id = (uint8_t)value;
                    break;
                case 9U: global.report_count = value; break;
                case 10U: /* Push */
                    if (global_depth >= HID_GLOBAL_STACK_DEPTH) return false;
                    global_stack[global_depth++] = global;
                    break;
                case 11U: /* Pop */
                    if (global_depth == 0U) return false;
                    global = global_stack[--global_depth];
                    break;
                default: break;
            }
        } else if (item_type == 2U) { /* Local item. */
            if (item_tag == 0U) {
                hid_add_usage(&local,
                    hid_usage(value, item_size, global.usage_page));
            } else if (item_tag == 1U) {
                local.usage_minimum =
                    hid_usage(value, item_size, global.usage_page);
                local.has_usage_range = true;
            } else if (item_tag == 2U) {
                local.usage_maximum =
                    hid_usage(value, item_size, global.usage_page);
                local.has_usage_range = true;
            }
        } else if (item_type == 0U) { /* Main item. */
            if (item_tag == 10U) { /* Collection */
                if (collection_depth == 0U && value == 1U &&
                    local.usage_count != 0U) {
                    const uint32_t usage = local.usages[0];
                    const uint32_t page = usage >> 16;
                    const uint32_t id = usage & 0xFFFFU;
                    const bool keyboard_application =
                        page == HID_USAGE_PAGE_GENERIC_DESKTOP &&
                        id == HID_USAGE_KEYBOARD;
                    const bool mouse_application =
                        page == HID_USAGE_PAGE_GENERIC_DESKTOP &&
                        id == HID_USAGE_MOUSE;
                    const bool absolute_pointer_application =
                        page == HID_USAGE_PAGE_DIGITIZERS &&
                        (id == HID_USAGE_TOUCH_PEN ||
                         id == HID_USAGE_TOUCH_SCREEN ||
                         id == HID_USAGE_TOUCH_PAD);
                    if (keyboard_application || mouse_application ||
                        absolute_pointer_application) {
                        const enum nexus_usb_hid_generic_kind found_kind =
                            keyboard_application
                                ? NEXUS_USB_HID_GENERIC_KEYBOARD
                                : NEXUS_USB_HID_GENERIC_MOUSE;
                        if (requested_kind == NEXUS_USB_HID_GENERIC_NONE ||
                            requested_kind == found_kind) {
                            layout->kind = found_kind;
                            in_target_application = true;
                        }
                    }
                }
                if (collection_depth == UINT8_MAX) return false;
                ++collection_depth;
                hid_local_reset(&local);
            } else if (item_tag == 12U) { /* End Collection */
                if (collection_depth == 0U) return false;
                --collection_depth;
                if (collection_depth == 0U) in_target_application = false;
                hid_local_reset(&local);
            } else if (item_tag == 8U) { /* Input */
                if (in_target_application) {
                    if (!hid_layout_set_report_id(layout,
                            &report_id_initialized, global.report_id))
                        return false;
                    if (!hid_record_input(layout, &global, &local, value,
                            &input_bit_offset, true)) return false;
                } else if (collection_depth != 0U) {
                    /* Unrelated collection data still advances the report. */
                    const uint64_t bits =
                        (uint64_t)global.report_size * global.report_count;
                    if (bits > HID_MAX_REPORT_BITS ||
                        (uint64_t)input_bit_offset + bits >
                            HID_MAX_REPORT_BITS) return false;
                    input_bit_offset += (uint32_t)bits;
                }
                hid_local_reset(&local);
            } else if (item_tag == 9U || item_tag == 11U) {
                hid_local_reset(&local);
            } else {
                hid_local_reset(&local);
            }
        }
    }

    if (collection_depth != 0U || global_depth != 0U) return false;
    if (layout->kind == NEXUS_USB_HID_GENERIC_KEYBOARD) {
        if (layout->key_array_count == 0U &&
            layout->key_bitmap_count == 0U &&
            layout->modifier_mask == 0U) return false;
    } else if (layout->kind == NEXUS_USB_HID_GENERIC_MOUSE) {
        /* Relative and absolute axes are both valid pointing devices. */
        if (layout->x_size == 0U || layout->y_size == 0U ||
            layout->button_count == 0U) return false;
    } else {
        return false;
    }
    if (input_bit_offset == 0U ||
        input_bit_offset > HID_MAX_REPORT_BITS) return false;
    layout->input_bytes = (uint8_t)((input_bit_offset + 7U) / 8U);
    if (layout->input_bytes == 0U ||
        (uint16_t)layout->input_bytes +
            (layout->has_report_id ? 1U : 0U) > 255U) return false;
    return true;
}

bool usb_hid_generic_parse_descriptor(
    const uint8_t *descriptor, size_t descriptor_length,
    struct nexus_usb_hid_generic_layout *layout) {
    return usb_hid_generic_parse_descriptor_kind(
        descriptor, descriptor_length, layout, NEXUS_USB_HID_GENERIC_NONE);
}

bool usb_hid_generic_parse_descriptor_for_kind(
    const uint8_t *descriptor, size_t descriptor_length,
    enum nexus_usb_hid_generic_kind kind,
    struct nexus_usb_hid_generic_layout *layout) {
    if (kind == NEXUS_USB_HID_GENERIC_NONE) return false;
    return usb_hid_generic_parse_descriptor_kind(
        descriptor, descriptor_length, layout, kind);
}

static bool hid_report_payload(
    const struct nexus_usb_hid_generic_layout *layout,
    const uint8_t *report, size_t report_length,
    const uint8_t **payload) {
    if (layout == NULL || report == NULL || payload == NULL) return false;
    const size_t prefix = layout->has_report_id ? 1U : 0U;
    if (layout->has_report_id &&
        (report_length == 0U || report[0] != layout->report_id)) return false;
    if (report_length < prefix + layout->input_bytes) return false;
    *payload = report + prefix;
    return true;
}

static bool hid_read_bits(const uint8_t *bytes, size_t length,
                          uint16_t bit_offset, uint8_t bit_count,
                          uint32_t *value) {
    if (bytes == NULL || value == NULL || bit_count == 0U ||
        bit_count > 32U ||
        (uint32_t)bit_offset + bit_count > length * 8U) return false;
    uint32_t result = 0U;
    for (uint8_t i = 0U; i < bit_count; ++i) {
        const uint32_t bit = (uint32_t)bit_offset + i;
        if ((bytes[bit / 8U] & (uint8_t)(1U << (bit & 7U))) != 0U)
            result |= 1U << i;
    }
    *value = result;
    return true;
}

bool usb_hid_generic_decode_keyboard_full(
    const struct nexus_usb_hid_generic_layout *layout,
    const uint8_t *report, size_t report_length,
    uint8_t *modifiers, uint8_t usage_bitmap[32]) {
    if (layout == NULL || layout->kind != NEXUS_USB_HID_GENERIC_KEYBOARD ||
        modifiers == NULL || usage_bitmap == NULL) return false;
    const uint8_t *payload = NULL;
    if (!hid_report_payload(layout, report, report_length, &payload))
        return false;
    *modifiers = 0U;
    memset(usage_bitmap, 0, 32U);
    for (uint8_t modifier = 0U; modifier < 8U; ++modifier) {
        if ((layout->modifier_mask & (uint8_t)(1U << modifier)) == 0U)
            continue;
        uint32_t down = 0U;
        if (!hid_read_bits(payload, layout->input_bytes,
                layout->modifier_bit_offset[modifier], 1U, &down))
            return false;
        if (down != 0U) *modifiers |= (uint8_t)(1U << modifier);
    }
    for (uint16_t i = 0U; i < layout->key_bitmap_count; ++i) {
        uint32_t down = 0U;
        if (!hid_read_bits(payload, layout->input_bytes,
                (uint16_t)(layout->key_bitmap_bit_offset + i), 1U, &down))
            return false;
        if (down == 0U) continue;
        const uint16_t usage =
            (uint16_t)layout->key_bitmap_usage_minimum + i;
        if (usage >= 0xE0U && usage <= 0xE7U)
            *modifiers |= (uint8_t)(1U << (usage - 0xE0U));
        else if (usage >= 4U && usage <= 0xFFU)
            usage_bitmap[usage / 8U] |= (uint8_t)(1U << (usage & 7U));
    }
    for (uint8_t i = 0U; i < layout->key_array_count; ++i) {
        uint32_t usage = 0U;
        const uint16_t bit = (uint16_t)(layout->key_array_bit_offset +
                                       (uint16_t)i * layout->key_array_size);
        if (!hid_read_bits(payload, layout->input_bytes, bit,
                layout->key_array_size, &usage)) return false;
        if (usage >= 1U && usage <= 3U) return false;
        if (usage < 4U || usage > 0xFFU ||
            usage < layout->key_usage_minimum ||
            usage > layout->key_usage_maximum) continue;
        if (usage >= 0xE0U && usage <= 0xE7U)
            *modifiers |= (uint8_t)(1U << (usage - 0xE0U));
        else
            usage_bitmap[usage / 8U] |= (uint8_t)(1U << (usage & 7U));
    }
    return true;
}

bool usb_hid_generic_decode_keyboard(
    const struct nexus_usb_hid_generic_layout *layout,
    const uint8_t *report, size_t report_length, uint8_t boot_report[8]) {
    if (boot_report == NULL) return false;
    uint8_t modifiers = 0U, bitmap[32];
    if (!usb_hid_generic_decode_keyboard_full(
            layout, report, report_length, &modifiers, bitmap)) return false;
    memset(boot_report, 0, 8U);
    boot_report[0] = modifiers;
    uint8_t count = 0U;
    for (uint16_t usage = 4U; usage <= 0xFFU && count < 6U; ++usage) {
        if ((bitmap[usage / 8U] & (uint8_t)(1U << (usage & 7U))) == 0U)
            continue;
        boot_report[2U + count++] = (uint8_t)usage;
    }
    return true;
}

static int32_t hid_signed_value(uint32_t value, uint8_t width,
                                int32_t logical_minimum) {
    if (logical_minimum >= 0) return (int32_t)value;
    if (width >= 32U) return (int32_t)value;
    const uint32_t sign = 1U << (width - 1U);
    if ((value & sign) != 0U)
        value |= ~((1U << width) - 1U);
    return (int32_t)value;
}

static int16_t hid_clamp_motion(int32_t value) {
    if (value < INT16_MIN) return INT16_MIN;
    if (value > INT16_MAX) return INT16_MAX;
    return (int16_t)value;
}

static int16_t hid_clamp_wheel(int32_t value) {
    if (value < INT16_MIN) return INT16_MIN;
    if (value > INT16_MAX) return INT16_MAX;
    return (int16_t)value;
}

static uint16_t hid_normalize_absolute(int32_t value,
                                      int32_t logical_minimum,
                                      int32_t logical_maximum,
                                      uint8_t bit_width) {
    int64_t minimum = logical_minimum;
    int64_t maximum = logical_maximum;
    if (maximum <= minimum) {
        /* Some vendor descriptors omit a useful logical range. Use the
         * unsigned bit-width range as a bounded fallback, never as a delta. */
        minimum = 0;
        maximum = bit_width >= 16U
            ? 65535 : ((int64_t)1U << bit_width) - 1;
    }
    int64_t sample = value;
    if (sample < minimum) sample = minimum;
    if (sample > maximum) sample = maximum;
    const uint64_t span = (uint64_t)(maximum - minimum);
    const uint64_t offset = (uint64_t)(sample - minimum);
    return (uint16_t)((offset * 65535U + span / 2U) / span);
}

bool usb_hid_generic_decode_mouse(
    const struct nexus_usb_hid_generic_layout *layout,
    const uint8_t *report, size_t report_length,
    struct nexus_usb_mouse_event *event) {
    if (layout == NULL || layout->kind != NEXUS_USB_HID_GENERIC_MOUSE ||
        event == NULL) return false;
    const uint8_t *payload = NULL;
    if (!hid_report_payload(layout, report, report_length, &payload))
        return false;

    *event = (struct nexus_usb_mouse_event){0};
    for (uint8_t i = 0U; i < layout->button_count && i < 32U; ++i) {
        uint32_t down = 0U;
        if (!hid_read_bits(payload, layout->input_bytes,
                layout->button_bit_offset[i], 1U, &down)) return false;
        if (down != 0U) event->buttons |= (uint32_t)(1U << i);
    }

    uint32_t raw = 0U;
    if (!hid_read_bits(payload, layout->input_bytes,
            layout->x_bit_offset, layout->x_size, &raw)) return false;
    const int32_t x_value = hid_signed_value(
        raw, layout->x_size, layout->x_logical_minimum);
    if (layout->x_relative) {
        event->dx = hid_clamp_motion(x_value);
    } else {
        event->absolute_x = hid_normalize_absolute(
            x_value, layout->x_logical_minimum,
            layout->x_logical_maximum, layout->x_size);
        event->absolute_x_valid = true;
    }

    if (!hid_read_bits(payload, layout->input_bytes,
            layout->y_bit_offset, layout->y_size, &raw)) return false;
    /* HID Generic Desktop Y is positive from far to near (screen-down). */
    const int32_t y_value = hid_signed_value(
        raw, layout->y_size, layout->y_logical_minimum);
    if (layout->y_relative) {
        event->dy = hid_clamp_motion(y_value);
    } else {
        event->absolute_y = hid_normalize_absolute(
            y_value, layout->y_logical_minimum,
            layout->y_logical_maximum, layout->y_size);
        event->absolute_y_valid = true;
    }

    if (layout->wheel_size != 0U &&
        hid_read_bits(payload, layout->input_bytes,
            layout->wheel_bit_offset, layout->wheel_size, &raw)) {
        const int32_t wheel = hid_signed_value(
            raw, layout->wheel_size, layout->wheel_logical_minimum);
        event->wheel = hid_clamp_wheel(wheel);
    }
    if (layout->horizontal_wheel_size != 0U &&
        hid_read_bits(payload, layout->input_bytes,
            layout->horizontal_wheel_bit_offset,
            layout->horizontal_wheel_size, &raw)) {
        const int32_t wheel = hid_signed_value(
            raw, layout->horizontal_wheel_size,
            layout->horizontal_wheel_logical_minimum);
        event->horizontal_wheel = hid_clamp_wheel(wheel);
    }
    return true;
}


#define HID_MULTI_MAX_DESCRIPTOR 2048U

static bool hid_multi_add_id(uint8_t ids[NEXUS_USB_HID_GENERIC_MAX_REPORTS],
                             uint8_t *count, uint8_t id) {
    for (uint8_t i = 0U; i < *count; ++i)
        if (ids[i] == id) return true;
    if (*count >= NEXUS_USB_HID_GENERIC_MAX_REPORTS) return false;
    ids[(*count)++] = id;
    return true;
}

static bool hid_multi_scan_ids(
    const uint8_t *descriptor, size_t descriptor_length,
    uint8_t ids[NEXUS_USB_HID_GENERIC_MAX_REPORTS],
    uint8_t *id_count, bool *has_report_ids) {
    if (descriptor == NULL || ids == NULL || id_count == NULL ||
        has_report_ids == NULL) return false;
    *id_count = 0U;
    *has_report_ids = false;
    uint8_t current_id = 0U;
    uint8_t global_id_stack[HID_GLOBAL_STACK_DEPTH] = {0U};
    uint8_t global_depth = 0U;
    size_t offset = 0U;
    while (offset < descriptor_length) {
        const uint8_t prefix = descriptor[offset++];
        if (prefix == HID_ITEM_LONG) {
            if (offset + 2U > descriptor_length) return false;
            const uint8_t size = descriptor[offset];
            offset += 2U;
            if (offset + size > descriptor_length) return false;
            offset += size;
            continue;
        }
        const uint8_t size_code = prefix & 0x03U;
        const uint8_t item_size = size_code == 3U ? 4U : size_code;
        const uint8_t item_type = (prefix >> 2) & 0x03U;
        const uint8_t item_tag = prefix >> 4;
        if (offset + item_size > descriptor_length) return false;
        const uint32_t value = hid_unsigned(&descriptor[offset], item_size);
        if (item_type == 1U && item_tag == 8U) {
            if (item_size != 1U || value == 0U || value > 255U)
                return false;
            current_id = (uint8_t)value;
            *has_report_ids = true;
            if (!hid_multi_add_id(ids, id_count, current_id)) return false;
        } else if (item_type == 1U && item_tag == 10U) {
            if (global_depth >= HID_GLOBAL_STACK_DEPTH) return false;
            global_id_stack[global_depth++] = current_id;
        } else if (item_type == 1U && item_tag == 11U) {
            if (global_depth == 0U) return false;
            current_id = global_id_stack[--global_depth];
        } else if (item_type == 0U && item_tag == 8U &&
                   current_id == 0U) {
            if (!hid_multi_add_id(ids, id_count, 0U)) return false;
        }
        offset += item_size;
    }
    if (global_depth != 0U) return false;
    if (*has_report_ids) {
        for (uint8_t i = 0U; i < *id_count; ++i)
            if (ids[i] == 0U) return false;
    }
    if (!*has_report_ids && *id_count == 0U)
        return hid_multi_add_id(ids, id_count, 0U);
    return *id_count != 0U;
}

static bool hid_multi_filter_descriptor(
    const uint8_t *descriptor, size_t descriptor_length, uint8_t selected_id,
    bool has_report_ids, uint8_t filtered[HID_MULTI_MAX_DESCRIPTOR]) {
    if (descriptor == NULL || filtered == NULL ||
        descriptor_length == 0U ||
        descriptor_length > HID_MULTI_MAX_DESCRIPTOR) return false;
    for (size_t i = 0U; i < descriptor_length; ++i)
        filtered[i] = descriptor[i];

    uint8_t current_id = 0U;
    uint8_t global_id_stack[HID_GLOBAL_STACK_DEPTH] = {0U};
    uint8_t global_depth = 0U;
    size_t offset = 0U;
    while (offset < descriptor_length) {
        const uint8_t prefix = descriptor[offset];
        if (prefix == HID_ITEM_LONG) {
            if (offset + 3U > descriptor_length) return false;
            const uint8_t size = descriptor[offset + 1U];
            if (offset + 3U + size > descriptor_length) return false;
            offset += 3U + size;
            continue;
        }
        const uint8_t size_code = prefix & 0x03U;
        const uint8_t item_size = size_code == 3U ? 4U : size_code;
        const uint8_t item_type = (prefix >> 2) & 0x03U;
        const uint8_t item_tag = prefix >> 4;
        if (offset + 1U + item_size > descriptor_length) return false;

        if (item_type == 1U && item_tag == 8U) {
            if (item_size != 1U) return false;
            current_id = descriptor[offset + 1U];
            if (current_id == 0U) return false;
            if (selected_id == 0U) {
                if (has_report_ids) {
                    /* Reserved global tag: discard Report ID for implicit 0. */
                    filtered[offset] = (uint8_t)((12U << 4) | (1U << 2) |
                                                  size_code);
                }
            } else {
                filtered[offset + 1U] = selected_id;
            }
        } else if (item_type == 1U && item_tag == 10U) {
            if (global_depth >= HID_GLOBAL_STACK_DEPTH) return false;
            global_id_stack[global_depth++] = current_id;
        } else if (item_type == 1U && item_tag == 11U) {
            if (global_depth == 0U) return false;
            current_id = global_id_stack[--global_depth];
        } else if (item_type == 0U && item_tag == 8U &&
                   current_id != selected_id) {
            /* Reclassify non-selected input as Output: it must not consume
             * bits in this report ID's independent input layout. */
            filtered[offset] = (uint8_t)((9U << 4) |
                                         (prefix & 0x0FU));
        }
        offset += 1U + item_size;
    }
    return global_depth == 0U;
}

static bool usb_hid_generic_parse_descriptor_multi_kind(
    const uint8_t *descriptor, size_t descriptor_length,
    enum nexus_usb_hid_generic_kind requested_kind,
    struct nexus_usb_hid_generic_multi_layout *layout) {
    if (descriptor == NULL || layout == NULL ||
        descriptor_length == 0U ||
        descriptor_length > HID_MULTI_MAX_DESCRIPTOR ||
        requested_kind > NEXUS_USB_HID_GENERIC_MOUSE) return false;
    *layout = (struct nexus_usb_hid_generic_multi_layout){0};

    uint8_t ids[NEXUS_USB_HID_GENERIC_MAX_REPORTS] = {0U};
    uint8_t id_count = 0U;
    bool has_report_ids = false;
    if (!hid_multi_scan_ids(descriptor, descriptor_length, ids,
                            &id_count, &has_report_ids)) return false;

    uint8_t filtered[HID_MULTI_MAX_DESCRIPTOR];
    enum nexus_usb_hid_generic_kind common_kind = NEXUS_USB_HID_GENERIC_NONE;
    for (uint8_t i = 0U; i < id_count; ++i) {
        if (!hid_multi_filter_descriptor(descriptor, descriptor_length,
                ids[i], has_report_ids, filtered)) return false;
        struct nexus_usb_hid_generic_layout candidate = {0};
        if (!usb_hid_generic_parse_descriptor_kind(
                filtered, descriptor_length, &candidate,
                requested_kind)) continue;
        if (candidate.kind == NEXUS_USB_HID_GENERIC_NONE) continue;
        if (common_kind != NEXUS_USB_HID_GENERIC_NONE &&
            candidate.kind != common_kind) return false;
        common_kind = candidate.kind;
        if (layout->report_count >= NEXUS_USB_HID_GENERIC_MAX_REPORTS)
            return false;
        if (has_report_ids) {
            candidate.has_report_id = ids[i] != 0U;
            candidate.report_id = ids[i];
        }
        const uint16_t needed = (uint16_t)candidate.input_bytes +
            (candidate.has_report_id ? 1U : 0U);
        if (needed > layout->max_report_bytes)
            layout->max_report_bytes = (uint8_t)needed;
        layout->reports[layout->report_count++] = candidate;
    }

    return layout->report_count != 0U;
}

bool usb_hid_generic_parse_descriptor_multi(
    const uint8_t *descriptor, size_t descriptor_length,
    struct nexus_usb_hid_generic_multi_layout *layout) {
    return usb_hid_generic_parse_descriptor_multi_kind(
        descriptor, descriptor_length, NEXUS_USB_HID_GENERIC_NONE, layout);
}

bool usb_hid_generic_parse_descriptor_multi_for_kind(
    const uint8_t *descriptor, size_t descriptor_length,
    enum nexus_usb_hid_generic_kind kind,
    struct nexus_usb_hid_generic_multi_layout *layout) {
    if (kind == NEXUS_USB_HID_GENERIC_NONE) return false;
    return usb_hid_generic_parse_descriptor_multi_kind(
        descriptor, descriptor_length, kind, layout);
}

bool usb_hid_generic_decode_keyboard_multi(
    const struct nexus_usb_hid_generic_multi_layout *layout,
    const uint8_t *report, size_t report_length, uint8_t boot_report[8]) {
    if (layout == NULL || report == NULL || boot_report == NULL) return false;
    for (uint8_t i = 0U; i < layout->report_count; ++i) {
        const struct nexus_usb_hid_generic_layout *candidate =
            &layout->reports[i];
        if (candidate->kind != NEXUS_USB_HID_GENERIC_KEYBOARD) continue;
        if (candidate->has_report_id &&
            (report_length == 0U || report[0] != candidate->report_id))
            continue;
        if (usb_hid_generic_decode_keyboard(candidate, report,
                report_length, boot_report)) return true;
    }
    return false;
}

bool usb_hid_generic_decode_keyboard_full_multi(
    const struct nexus_usb_hid_generic_multi_layout *layout,
    const uint8_t *report, size_t report_length,
    uint8_t *modifiers, uint8_t usage_bitmap[32]) {
    if (layout == NULL || report == NULL || modifiers == NULL ||
        usage_bitmap == NULL) return false;
    for (uint8_t i = 0U; i < layout->report_count; ++i) {
        const struct nexus_usb_hid_generic_layout *candidate =
            &layout->reports[i];
        if (candidate->kind != NEXUS_USB_HID_GENERIC_KEYBOARD) continue;
        if (candidate->has_report_id &&
            (report_length == 0U || report[0] != candidate->report_id))
            continue;
        if (usb_hid_generic_decode_keyboard_full(
                candidate, report, report_length, modifiers, usage_bitmap))
            return true;
    }
    return false;
}

bool usb_hid_generic_decode_mouse_multi(
    const struct nexus_usb_hid_generic_multi_layout *layout,
    const uint8_t *report, size_t report_length,
    struct nexus_usb_mouse_event *event) {
    if (layout == NULL || report == NULL || event == NULL) return false;
    for (uint8_t i = 0U; i < layout->report_count; ++i) {
        const struct nexus_usb_hid_generic_layout *candidate =
            &layout->reports[i];
        if (candidate->kind != NEXUS_USB_HID_GENERIC_MOUSE) continue;
        if (candidate->has_report_id &&
            (report_length == 0U || report[0] != candidate->report_id))
            continue;
        if (usb_hid_generic_decode_mouse(candidate, report,
                report_length, event)) return true;
    }
    return false;
}
