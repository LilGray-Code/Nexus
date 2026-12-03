#include "bluetooth_hogp.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static bool next(struct nexus_bt_hogp_client *client,
                 uint8_t *pdu, size_t *length) {
    return nexus_bt_hogp_client_next_request(
        client, pdu, 64U, length);
}

static void respond(struct nexus_bt_hogp_client *client,
                    const uint8_t *pdu, size_t length) {
    assert(nexus_bt_hogp_client_handle_response(client,pdu,length));
}

static void test_complete_hogp_discovery_and_notification_setup(void) {
    struct nexus_bt_hogp_client client = {0};
    uint8_t pdu[64] = {0U};
    size_t length = 0U;
    assert(nexus_bt_hogp_client_start(&client,247U));

    assert(next(&client,pdu,&length));
    assert(length == 3U && pdu[0] == 0x02U &&
           pdu[1] == 247U && pdu[2] == 0U);
    assert(!next(&client,pdu,&length));
    const uint8_t mtu_response[] = {0x03U,0x17U,0x00U};
    respond(&client,mtu_response,sizeof(mtu_response));

    assert(next(&client,pdu,&length));
    assert(length == 7U && pdu[0] == 0x10U &&
           pdu[1] == 1U && pdu[2] == 0U);
    const uint8_t service_response[] = {
        0x11U,0x06U,1U,0U,16U,0U,0x12U,0x18U
    };
    respond(&client,service_response,sizeof(service_response));

    assert(next(&client,pdu,&length));
    assert(pdu[0] == 0x08U && pdu[1] == 1U &&
           pdu[3] == 16U && pdu[5] == 3U && pdu[6] == 0x28U);
    const uint8_t characteristics[] = {
        0x09U,0x07U,
        0x02U,0x00U,0x02U,0x03U,0x00U,0x4AU,0x2AU,
        0x04U,0x00U,0x02U,0x05U,0x00U,0x4BU,0x2AU,
        0x06U,0x00U,0x04U,0x07U,0x00U,0x4CU,0x2AU,
        0x08U,0x00U,0x0CU,0x09U,0x00U,0x4EU,0x2AU,
        0x0AU,0x00U,0x12U,0x0BU,0x00U,0x4DU,0x2AU
    };
    respond(&client,characteristics,sizeof(characteristics));

    assert(next(&client,pdu,&length));
    assert(pdu[0] == 0x08U && pdu[1] == 11U);
    const uint8_t not_found_characteristics[] = {
        0x01U,0x08U,0x11U,0x00U,0x0AU
    };
    respond(&client,not_found_characteristics,
            sizeof(not_found_characteristics));

    assert(next(&client,pdu,&length));
    assert(length == 3U && pdu[0] == 0x0AU &&
           pdu[1] == 5U && pdu[2] == 0U);
    const uint8_t map_response[] = {
        0x0BU,0x05U,0x01U,0x09U,0x06U,0xA1U,0x01U
    };
    respond(&client,map_response,sizeof(map_response));
    const uint8_t *map = NULL;
    size_t map_length = 0U;
    assert(nexus_bt_hogp_client_get_report_map(
        &client,&map,&map_length));
    assert(map_length == sizeof(map_response)-1U && map[0] == 0x05U);

    assert(next(&client,pdu,&length));
    assert(length == 5U && pdu[0] == 0x04U &&
           pdu[1] == 12U && pdu[3] == 16U);
    const uint8_t descriptors[] = {
        0x05U,0x01U,
        0x0CU,0x00U,0x02U,0x29U,
        0x0DU,0x00U,0x08U,0x29U
    };
    respond(&client,descriptors,sizeof(descriptors));

    assert(next(&client,pdu,&length));
    assert(length == 3U && pdu[0] == 0x0AU &&
           pdu[1] == 13U && pdu[2] == 0U);
    const uint8_t report_reference[] = {0x0BU,0x01U,0x01U};
    respond(&client,report_reference,sizeof(report_reference));

    assert(next(&client,pdu,&length));
    assert(length == 5U && pdu[0] == 0x12U &&
           pdu[1] == 12U && pdu[2] == 0U &&
           pdu[3] == 1U && pdu[4] == 0U);
    const uint8_t write_response[] = {0x13U};
    respond(&client,write_response,sizeof(write_response));
    assert(nexus_bt_hogp_client_is_ready(&client));
    uint8_t report_id = 0U;
    assert(nexus_bt_hogp_client_find_input_report(&client,11U,&report_id));
    assert(report_id == 1U);
}

static void test_blob_read_paging(void) {
    struct nexus_bt_hogp_client client = {0};
    uint8_t request[64] = {0U};
    size_t length = 0U;
    assert(nexus_bt_hogp_client_start(&client,23U));
    assert(next(&client,request,&length));
    const uint8_t mtu[] = {0x03U,0x17U,0U};
    respond(&client,mtu,sizeof(mtu));
    assert(next(&client,request,&length));
    const uint8_t service[] = {0x11U,6U,1U,0U,10U,0U,0x12U,0x18U};
    respond(&client,service,sizeof(service));
    assert(next(&client,request,&length));
    const uint8_t characteristics[] = {
        0x09U,7U, 2U,0U,2U,3U,0U,0x4BU,0x2AU
    };
    respond(&client,characteristics,sizeof(characteristics));
    assert(next(&client,request,&length));
    const uint8_t no_more[] = {0x01U,0x08U,4U,0U,0x0AU};
    respond(&client,no_more,sizeof(no_more));
    assert(next(&client,request,&length));
    const uint8_t first_chunk[] = {
        0x0BU,1U,2U,3U,4U,5U,6U,7U,8U,9U,10U,11U,
        12U,13U,14U,15U,16U,17U,18U,19U,20U,21U
    };
    respond(&client,first_chunk,sizeof(first_chunk));
    assert(next(&client,request,&length));
    assert(length == 5U && request[0] == 0x0CU &&
           request[1] == 3U && request[2] == 0U &&
           request[3] == 21U && request[4] == 0U);
    const uint8_t final_chunk[] = {0x0DU,22U,23U,24U};
    respond(&client,final_chunk,sizeof(final_chunk));
    const uint8_t *map = NULL;
    size_t map_length = 0U;
    assert(nexus_bt_hogp_client_get_report_map(
        &client,&map,&map_length));
    assert(map_length == 24U && map[0] == 1U && map[23] == 24U);
}

static void test_invalid_and_unmatched_att_responses_fail_closed(void) {
    struct nexus_bt_hogp_client client = {0};
    uint8_t pdu[8] = {0U};
    size_t length = 0U;
    assert(!nexus_bt_hogp_client_start(&client,22U));
    assert(nexus_bt_hogp_client_start(&client,64U));
    assert(next(&client,pdu,&length));
    const uint8_t wrong_opcode[] = {0x0BU,1U};
    assert(!nexus_bt_hogp_client_handle_response(
        &client,wrong_opcode,sizeof(wrong_opcode)));
    assert(client.state == NEXUS_BT_HOGP_FAILED);
}

static void test_keyboard_notification_decoding(void) {
    static const uint8_t descriptor[] = {
        0x05U,0x01U,0x09U,0x06U,0xA1U,0x01U,
        0x85U,0x01U,
        0x05U,0x07U,0x19U,0xE0U,0x29U,0xE7U,
        0x15U,0x00U,0x25U,0x01U,0x75U,0x01U,0x95U,0x08U,0x81U,0x02U,
        0x75U,0x08U,0x95U,0x01U,0x81U,0x01U,
        0x19U,0x00U,0x29U,0x65U,0x15U,0x00U,0x25U,0x65U,
        0x75U,0x08U,0x95U,0x06U,0x81U,0x00U,0xC0U
    };
    struct nexus_bt_hogp_client client = {
        .state = NEXUS_BT_HOGP_READY,
        .report_map_complete = true,
        .report_map_length = sizeof(descriptor),
        .service = {.report_count = 1U}
    };
    memcpy(client.report_map,descriptor,sizeof(descriptor));
    client.service.reports[0] = (struct nexus_bt_gatt_hid_report_characteristic){
        .value_handle = 0x20U,
        .cccd_handle = 0x21U,
        .report_id = 1U,
        .report_type = 1U
    };
    const uint8_t att[] = {0x1BU,0x20U,0x00U,0x02U,0U,0x04U,0U,0U,0U,0U,0U};
    const struct nexus_bt_l2cap_view l2cap = {
        .channel_id = NEXUS_BT_L2CAP_CID_ATT,
        .payload = att,
        .payload_length = sizeof(att)
    };
    struct nexus_bt_hogp_input_report input = {0};
    assert(nexus_bt_hogp_client_decode_notification(
        &client,&l2cap,&input));
    assert(input.kind == NEXUS_BT_HOGP_INPUT_KEYBOARD);
    assert(input.keyboard_report[0] == 0x02U);
    assert(input.keyboard_report[2] == 0x04U);
    assert(input.keyboard_modifiers == 0x02U);
    assert((input.keyboard_usage_bitmap[4U / 8U] &
            (uint8_t)(1U << (4U & 7U))) != 0U);
}

static void test_single_report_id_can_deliver_keyboard_and_mouse(void) {
    /* Both application collections use one input Report ID. */
    static const uint8_t descriptor[] = {
        0x05U,0x01U,0x09U,0x06U,0xA1U,0x01U,
        0x85U,0x03U,
        0x05U,0x07U,0x19U,0xE0U,0x29U,0xE7U,
        0x15U,0x00U,0x25U,0x01U,0x75U,0x01U,0x95U,0x08U,0x81U,0x02U,
        0x75U,0x08U,0x95U,0x01U,0x81U,0x01U,
        0x19U,0x00U,0x29U,0x65U,0x15U,0x00U,0x25U,0x65U,
        0x75U,0x08U,0x95U,0x06U,0x81U,0x00U,0xC0U,
        0x05U,0x01U,0x09U,0x02U,0xA1U,0x01U,
        0x09U,0x01U,0xA1U,0x00U,
        0x05U,0x09U,0x19U,0x01U,0x29U,0x03U,
        0x15U,0x00U,0x25U,0x01U,0x95U,0x03U,0x75U,0x01U,0x81U,0x02U,
        0x95U,0x01U,0x75U,0x05U,0x81U,0x01U,
        0x05U,0x01U,0x09U,0x30U,0x09U,0x31U,
        0x15U,0x81U,0x25U,0x7FU,0x75U,0x08U,0x95U,0x02U,0x81U,0x06U,
        0x09U,0x38U,0x75U,0x08U,0x95U,0x01U,0x81U,0x06U,
        0xC0U,0xC0U
    };
    struct nexus_bt_hogp_client client = {
        .state = NEXUS_BT_HOGP_READY,
        .report_map_complete = true,
        .report_map_length = sizeof(descriptor),
        .service = {.report_count = 1U}
    };
    memcpy(client.report_map,descriptor,sizeof(descriptor));
    client.service.reports[0] =
        (struct nexus_bt_gatt_hid_report_characteristic){
            .value_handle = 0x50U, .cccd_handle = 0x51U,
            .report_id = 3U, .report_type = 1U
        };
    const uint8_t att[] = {
        0x1BU,0x50U,0x00U,
        0x02U,0U,0x04U,0U,0U,0U,0U,0U,
        0x05U,0xFEU,0x03U,0xFFU
    };
    const struct nexus_bt_l2cap_view l2cap = {
        .channel_id = NEXUS_BT_L2CAP_CID_ATT,
        .payload = att,
        .payload_length = sizeof(att)
    };
    struct nexus_bt_hogp_input_report input = {0};
    uint8_t discovered_report_id = 0U;
    assert(nexus_bt_hogp_client_find_input_report(
        &client,0x50U,&discovered_report_id));
    assert(discovered_report_id == 3U);
    struct nexus_bt_hid_report_view parsed_notification = {0};
    assert(nexus_bt_hogp_parse_notification(
        &l2cap,&parsed_notification));
    assert(parsed_notification.report_length == 12U);
    struct nexus_usb_hid_generic_multi_layout keyboard_layout = {0};
    struct nexus_usb_hid_generic_multi_layout mouse_layout = {0};
    assert(usb_hid_generic_parse_descriptor_multi_for_kind(
        descriptor,sizeof(descriptor),NEXUS_USB_HID_GENERIC_KEYBOARD,
        &keyboard_layout));
    assert(usb_hid_generic_parse_descriptor_multi_for_kind(
        descriptor,sizeof(descriptor),NEXUS_USB_HID_GENERIC_MOUSE,
        &mouse_layout));
    assert(nexus_bt_hogp_client_decode_notification(
        &client,&l2cap,&input));
    assert(input.keyboard_valid && input.mouse_valid);
    assert(input.keyboard_report[0] == 0x02U);
    assert(input.keyboard_report[2] == 0x04U);
    assert(input.keyboard_modifiers == 0x02U);
    assert((input.keyboard_usage_bitmap[4U / 8U] &
            (uint8_t)(1U << (4U & 7U))) != 0U);
    assert(input.mouse_event.buttons == 0x05U);
    assert(input.mouse_event.dx == -2);
    assert(input.mouse_event.dy == -3);
}

static void test_combined_keyboard_mouse_report_map(void) {
    /* One HOGP Report Map containing distinct Keyboard and Mouse top-level
     * applications and two input Report IDs, as found in combo peripherals. */
    static const uint8_t descriptor[] = {
        0x05U,0x01U,0x09U,0x06U,0xA1U,0x01U,
        0x85U,0x01U,
        0x05U,0x07U,0x19U,0xE0U,0x29U,0xE7U,
        0x15U,0x00U,0x25U,0x01U,0x75U,0x01U,0x95U,0x08U,0x81U,0x02U,
        0x75U,0x08U,0x95U,0x01U,0x81U,0x01U,
        0x19U,0x00U,0x29U,0x65U,0x15U,0x00U,0x25U,0x65U,
        0x75U,0x08U,0x95U,0x06U,0x81U,0x00U,0xC0U,

        0x05U,0x01U,0x09U,0x02U,0xA1U,0x01U,
        0x85U,0x02U,
        0x09U,0x01U,0xA1U,0x00U,
        0x05U,0x09U,0x19U,0x01U,0x29U,0x03U,
        0x15U,0x00U,0x25U,0x01U,0x95U,0x03U,0x75U,0x01U,0x81U,0x02U,
        0x95U,0x01U,0x75U,0x05U,0x81U,0x01U,
        0x05U,0x01U,0x09U,0x30U,0x09U,0x31U,
        0x15U,0x81U,0x25U,0x7FU,0x75U,0x08U,0x95U,0x02U,0x81U,0x06U,
        0x09U,0x38U,0x75U,0x08U,0x95U,0x01U,0x81U,0x06U,
        0xC0U,0xC0U
    };
    struct nexus_bt_hogp_client client = {
        .state = NEXUS_BT_HOGP_READY,
        .report_map_complete = true,
        .report_map_length = sizeof(descriptor),
        .service = {.report_count = 2U}
    };
    memcpy(client.report_map, descriptor, sizeof(descriptor));
    client.service.reports[0] =
        (struct nexus_bt_gatt_hid_report_characteristic){
            .value_handle = 0x40U, .cccd_handle = 0x41U,
            .report_id = 1U, .report_type = 1U
        };
    client.service.reports[1] =
        (struct nexus_bt_gatt_hid_report_characteristic){
            .value_handle = 0x42U, .cccd_handle = 0x43U,
            .report_id = 2U, .report_type = 1U
        };

    const uint8_t keyboard_att[] = {
        0x1BU,0x40U,0x00U,0x02U,0U,0x04U,0U,0U,0U,0U,0U
    };
    const struct nexus_bt_l2cap_view keyboard_l2cap = {
        .channel_id = NEXUS_BT_L2CAP_CID_ATT,
        .payload = keyboard_att,
        .payload_length = sizeof(keyboard_att)
    };
    struct nexus_bt_hogp_input_report input = {0};
    assert(nexus_bt_hogp_client_decode_notification(
        &client, &keyboard_l2cap, &input));
    assert(input.kind == NEXUS_BT_HOGP_INPUT_KEYBOARD);
    assert(input.keyboard_report[0] == 0x02U);
    assert(input.keyboard_report[2] == 0x04U);

    const uint8_t mouse_att[] = {
        0x1BU,0x42U,0x00U,0x05U,0xFEU,0x03U,0xFFU
    };
    const struct nexus_bt_l2cap_view mouse_l2cap = {
        .channel_id = NEXUS_BT_L2CAP_CID_ATT,
        .payload = mouse_att,
        .payload_length = sizeof(mouse_att)
    };
    assert(nexus_bt_hogp_client_decode_notification(
        &client, &mouse_l2cap, &input));
    assert(input.kind == NEXUS_BT_HOGP_INPUT_MOUSE);
    assert(input.mouse_event.dx == -2);
    assert(input.mouse_event.dy == -3);
    assert(input.mouse_event.buttons == 0x05U);
}

static void test_mouse_notification_decoding(void) {
    static const uint8_t descriptor[] = {
        0x05U,0x01U,0x09U,0x02U,0xA1U,0x01U,
        0x09U,0x01U,0xA1U,0x00U,
        0x05U,0x09U,0x19U,0x01U,0x29U,0x03U,
        0x15U,0x00U,0x25U,0x01U,0x95U,0x03U,0x75U,0x01U,0x81U,0x02U,
        0x95U,0x01U,0x75U,0x05U,0x81U,0x01U,
        0x05U,0x01U,0x09U,0x30U,0x09U,0x31U,
        0x15U,0x81U,0x25U,0x7FU,0x75U,0x08U,0x95U,0x02U,0x81U,0x06U,
        0x09U,0x38U,0x75U,0x08U,0x95U,0x01U,0x81U,0x06U,0xC0U,0xC0U
    };
    struct nexus_bt_hogp_client client = {
        .state = NEXUS_BT_HOGP_READY,
        .report_map_complete = true,
        .report_map_length = sizeof(descriptor),
        .service = {.report_count = 1U}
    };
    memcpy(client.report_map,descriptor,sizeof(descriptor));
    client.service.reports[0] = (struct nexus_bt_gatt_hid_report_characteristic){
        .value_handle = 0x30U,
        .cccd_handle = 0x31U,
        .report_id = 0U,
        .report_type = 1U
    };
    const uint8_t att[] = {0x1BU,0x30U,0x00U,0x05U,0xFEU,0x03U,0xFFU};
    const struct nexus_bt_l2cap_view l2cap = {
        .channel_id = NEXUS_BT_L2CAP_CID_ATT,
        .payload = att,
        .payload_length = sizeof(att)
    };
    struct nexus_bt_hogp_input_report input = {0};
    assert(nexus_bt_hogp_client_decode_notification(
        &client,&l2cap,&input));
    assert(input.kind == NEXUS_BT_HOGP_INPUT_MOUSE);
    assert(input.mouse_event.buttons == 0x05U);
    assert(input.mouse_event.dx == -2);
    assert(input.mouse_event.dy == -3);
}


static const uint8_t multi_report_gamepad_map[] = {
    0x05U,0x01U, 0x09U,0x05U, 0xA1U,0x01U,
    /* Report 1: X/Y axes and buttons 1-4. */
    0x85U,0x01U,
    0x09U,0x30U, 0x09U,0x31U,
    0x15U,0x81U, 0x25U,0x7FU, 0x75U,0x08U, 0x95U,0x02U, 0x81U,0x02U,
    0x05U,0x09U, 0x19U,0x01U, 0x29U,0x04U,
    0x15U,0x00U, 0x25U,0x01U, 0x75U,0x01U, 0x95U,0x04U, 0x81U,0x02U,
    /* Report 2: Z/Rz axes, buttons 5-8 and an eight-way hat. */
    0x85U,0x02U,
    0x05U,0x01U, 0x09U,0x32U, 0x09U,0x35U,
    0x15U,0x81U, 0x25U,0x7FU, 0x75U,0x08U, 0x95U,0x02U, 0x81U,0x02U,
    0x05U,0x09U, 0x19U,0x05U, 0x29U,0x08U,
    0x15U,0x00U, 0x25U,0x01U, 0x75U,0x01U, 0x95U,0x04U, 0x81U,0x02U,
    0x05U,0x01U, 0x09U,0x39U, 0x15U,0x00U, 0x25U,0x07U,
    0x75U,0x04U, 0x95U,0x01U, 0x81U,0x02U,
    0xC0U
};

static void test_ble_hogp_multi_report_gamepad_notifications(void) {
    struct nexus_bt_hogp_client client = {
        .state = NEXUS_BT_HOGP_READY,
        .report_map_complete = true,
        .report_map_length = sizeof(multi_report_gamepad_map),
        .service = {.report_count = 2U}
    };
    memcpy(client.report_map, multi_report_gamepad_map,
           sizeof(multi_report_gamepad_map));
    client.service.reports[0] =
        (struct nexus_bt_gatt_hid_report_characteristic){
            .value_handle = 0x40U, .cccd_handle = 0x41U,
            .report_id = 1U, .report_type = 1U
        };
    client.service.reports[1] =
        (struct nexus_bt_gatt_hid_report_characteristic){
            .value_handle = 0x42U, .cccd_handle = 0x43U,
            .report_id = 2U, .report_type = 1U
        };

    /* HOGP notification values omit the Report ID; Report Reference adds it. */
    const uint8_t report_two_att[] = {
        0x1BU,0x42U,0x00U, 0x00U,0x7FU,0x25U
    };
    const struct nexus_bt_l2cap_view report_two_l2cap = {
        .channel_id = NEXUS_BT_L2CAP_CID_ATT,
        .payload = report_two_att,
        .payload_length = sizeof(report_two_att)
    };
    struct nexus_bt_hogp_input_report input = {0};
    assert(nexus_bt_hogp_client_decode_notification(
        &client, &report_two_l2cap, &input));
    assert(input.kind == NEXUS_BT_HOGP_INPUT_GAMEPAD);
    assert(input.gamepad_valid);
    assert(input.gamepad_event.axis_count == 6U);
    assert(input.gamepad_event.axes[2] == 0);
    assert(input.gamepad_event.axes[5] == 32767);
    assert(input.gamepad_event.buttons == 0x50U);
    assert(input.gamepad_event.hat == 2U);

    const uint8_t report_one_att[] = {
        0x1BU,0x40U,0x00U, 0x81U,0x7FU,0x05U
    };
    const struct nexus_bt_l2cap_view report_one_l2cap = {
        .channel_id = NEXUS_BT_L2CAP_CID_ATT,
        .payload = report_one_att,
        .payload_length = sizeof(report_one_att)
    };
    assert(nexus_bt_hogp_client_decode_notification(
        &client, &report_one_l2cap, &input));
    assert(input.gamepad_valid);
    assert(input.gamepad_event.axes[0] == -32767);
    assert(input.gamepad_event.axes[1] == 32767);
    assert(input.gamepad_event.axes[5] == 32767);
    assert(input.gamepad_event.buttons == 0x55U);
    assert(input.gamepad_event.hat == 2U);

    const uint8_t report_two_release_att[] = {
        0x1BU,0x42U,0x00U, 0x00U,0x00U,0xF0U
    };
    const struct nexus_bt_l2cap_view report_two_release_l2cap = {
        .channel_id = NEXUS_BT_L2CAP_CID_ATT,
        .payload = report_two_release_att,
        .payload_length = sizeof(report_two_release_att)
    };
    assert(nexus_bt_hogp_client_decode_notification(
        &client, &report_two_release_l2cap, &input));
    assert(input.gamepad_event.buttons == 0x05U);
    assert(input.gamepad_event.hat == NEXUS_USB_GAMEPAD_HAT_NEUTRAL);
    assert(input.gamepad_event.axes[0] == -32767);
    assert(input.gamepad_event.axes[1] == 32767);

    const uint8_t unsupported_handle_att[] = {
        0x1BU,0x44U,0x00U, 0x00U,0x00U,0x00U
    };
    const struct nexus_bt_l2cap_view unsupported_handle_l2cap = {
        .channel_id = NEXUS_BT_L2CAP_CID_ATT,
        .payload = unsupported_handle_att,
        .payload_length = sizeof(unsupported_handle_att)
    };
    assert(!nexus_bt_hogp_client_decode_notification(
        &client, &unsupported_handle_l2cap, &input));
}

int main(void) {
    test_complete_hogp_discovery_and_notification_setup();
    test_blob_read_paging();
    test_invalid_and_unmatched_att_responses_fail_closed();
    test_keyboard_notification_decoding();
    test_mouse_notification_decoding();
    test_ble_hogp_multi_report_gamepad_notifications();
    test_combined_keyboard_mouse_report_map();
    test_single_report_id_can_deliver_keyboard_and_mouse();
    puts("NEXUS BLE HOGP CLIENT AND KEYBOARD/MOUSE/GAMEPAD REPORT TESTS PASSED");
    return 0;
}
