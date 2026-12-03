#include "bluetooth_usb.h"

struct endpoint_candidate {
    bool active;
    bool malformed;
    uint8_t declared_endpoints;
    uint8_t observed_endpoints;
    struct nexus_bluetooth_usb_interface interface;
};

static bool endpoint_candidate_complete(
    const struct endpoint_candidate *candidate) {
    return candidate != NULL && candidate->active &&
        !candidate->malformed &&
        candidate->declared_endpoints >= 3U &&
        candidate->observed_endpoints == candidate->declared_endpoints &&
        candidate->interface.interrupt_in != 0U &&
        candidate->interface.bulk_in != 0U &&
        candidate->interface.bulk_out != 0U;
}

static bool endpoint_address_unique(
    const struct nexus_bluetooth_usb_interface *interface,
    uint8_t address) {
    return address != interface->interrupt_in &&
           address != interface->bulk_in &&
           address != interface->bulk_out;
}

bool nexus_bluetooth_usb_find_interface(
    const uint8_t *configuration, size_t length,
    struct nexus_bluetooth_usb_interface *interface) {
    if (configuration == NULL || interface == NULL || length < 9U ||
        configuration[0] < 9U || configuration[1] != 2U) return false;
    const uint16_t total = (uint16_t)(configuration[2] |
        ((uint16_t)configuration[3] << 8));
    if (total < 9U || total > length || configuration[0] > total)
        return false;

    struct endpoint_candidate candidate = {0};
    struct nexus_bluetooth_usb_interface selected = {0};
    bool found = false;
    size_t offset = configuration[0];
    while (offset < total) {
        if (total - offset < 2U) return false;
        const uint8_t descriptor_length = configuration[offset];
        const uint8_t descriptor_type = configuration[offset + 1U];
        if (descriptor_length < 2U ||
            descriptor_length > total - offset) return false;

        if (descriptor_type == 4U) {
            if (descriptor_length < 9U) return false;
            if (!found && endpoint_candidate_complete(&candidate)) {
                selected = candidate.interface;
                found = true;
            }
            candidate = (struct endpoint_candidate){0};
            const bool bluetooth_class =
                configuration[offset + 5U] == 0xE0U &&
                configuration[offset + 6U] == 0x01U &&
                configuration[offset + 7U] == 0x01U;
            const bool default_alternate =
                configuration[offset + 3U] == 0U;
            if (bluetooth_class && default_alternate) {
                candidate.active = true;
                candidate.declared_endpoints = configuration[offset + 4U];
                candidate.interface.interface_number =
                    configuration[offset + 2U];
                candidate.interface.alternate_setting =
                    configuration[offset + 3U];
                if (candidate.declared_endpoints < 3U)
                    candidate.malformed = true;
            }
        } else if (descriptor_type == 5U && candidate.active) {
            if (descriptor_length < 7U) return false;
            if (candidate.observed_endpoints != UINT8_MAX)
                ++candidate.observed_endpoints;
            else
                candidate.malformed = true;

            const uint8_t address = configuration[offset + 2U];
            const uint8_t raw_attributes = configuration[offset + 3U];
            const uint8_t attributes = raw_attributes & 0x03U;
            const uint16_t raw_packet = (uint16_t)(
                configuration[offset + 4U] |
                ((uint16_t)configuration[offset + 5U] << 8));
            const uint16_t packet = raw_packet & 0x07FFU;
            const uint8_t interval = configuration[offset + 6U];

            /* Endpoint zero, reserved address bits, reserved attribute bits,
             * and reserved wMaxPacketSize high bits are not valid data pipes. */
            if ((address & 0x70U) != 0U || (address & 0x0FU) == 0U ||
                (raw_attributes & 0xFCU) != 0U ||
                (raw_packet & 0xE000U) != 0U || packet == 0U) {
                candidate.malformed = true;
                offset += descriptor_length;
                continue;
            }
            if (!endpoint_address_unique(&candidate.interface, address)) {
                candidate.malformed = true;
                offset += descriptor_length;
                continue;
            }

            if (attributes == 3U && (address & 0x80U) != 0U) {
                /* High-bandwidth interrupt transactions are not yet supported
                 * by the USB Bluetooth consumer, so reject rather than silently
                 * under-size the scheduled endpoint. */
                if (interval == 0U || packet > 64U ||
                    (raw_packet & 0x1800U) != 0U ||
                    candidate.interface.interrupt_in != 0U) {
                    candidate.malformed = true;
                } else {
                    candidate.interface.interrupt_in = address;
                    candidate.interface.interrupt_in_max_packet = packet;
                    candidate.interface.interrupt_interval = interval;
                }
            } else if (attributes == 2U &&
                       (raw_packet & 0x1800U) == 0U && packet <= 512U &&
                       (address & 0x80U) != 0U) {
                if (candidate.interface.bulk_in != 0U) {
                    candidate.malformed = true;
                } else {
                    candidate.interface.bulk_in = address;
                    candidate.interface.bulk_in_max_packet = packet;
                }
            } else if (attributes == 2U &&
                       (raw_packet & 0x1800U) == 0U && packet <= 512U &&
                       (address & 0x80U) == 0U) {
                if (candidate.interface.bulk_out != 0U) {
                    candidate.malformed = true;
                } else {
                    candidate.interface.bulk_out = address;
                    candidate.interface.bulk_out_max_packet = packet;
                }
            }
        }
        offset += descriptor_length;
    }

    if (!found && endpoint_candidate_complete(&candidate)) {
        selected = candidate.interface;
        found = true;
    }
    if (!found) return false;
    *interface = selected;
    return true;
}



bool nexus_bluetooth_usb_find_interface_for_speed(
    const uint8_t *configuration, size_t length, bool superspeed,
    struct nexus_bluetooth_usb_interface *interface) {
    if (!superspeed)
        return nexus_bluetooth_usb_find_interface(
            configuration, length, interface);
    if (configuration == NULL || interface == NULL || length < 9U ||
        configuration[0] < 9U || configuration[1] != 2U) return false;
    const uint16_t total = (uint16_t)(configuration[2] |
        ((uint16_t)configuration[3] << 8));
    if (total < 9U || total > length || configuration[0] > total)
        return false;

    size_t offset = configuration[0];
    while (offset < total) {
        if (total - offset < 2U) return false;
        const uint8_t length_here = configuration[offset];
        const uint8_t type = configuration[offset + 1U];
        if (length_here < 2U || length_here > total - offset) return false;
        if (type != 4U) { offset += length_here; continue; }
        if (length_here < 9U) return false;
        const bool bluetooth_class =
            configuration[offset + 5U] == 0xE0U &&
            configuration[offset + 6U] == 0x01U &&
            configuration[offset + 7U] == 0x01U;
        const bool default_alternate = configuration[offset + 3U] == 0U;
        const uint8_t endpoint_count = configuration[offset + 4U];
        if (!bluetooth_class || !default_alternate) {
            offset += length_here;
            continue;
        }
        if (endpoint_count != 3U) return false;

        struct nexus_bluetooth_usb_interface candidate = {
            .interface_number = configuration[offset + 2U],
            .alternate_setting = configuration[offset + 3U],
            .superspeed = true
        };
        size_t cursor = offset + length_here;
        uint8_t parsed_endpoints = 0U;
        while (cursor < total && parsed_endpoints < endpoint_count) {
            if (total - cursor < 2U) return false;
            const uint8_t endpoint_length = configuration[cursor];
            const uint8_t endpoint_type = configuration[cursor + 1U];
            if (endpoint_length < 2U || endpoint_length > total - cursor)
                return false;
            if (endpoint_type != 5U) {
                cursor += endpoint_length;
                continue;
            }
            if (endpoint_length < 7U) return false;
            const uint8_t address = configuration[cursor + 2U];
            const uint8_t raw_attributes = configuration[cursor + 3U];
            const uint8_t attributes = raw_attributes & 0x03U;
            const uint16_t raw_packet = (uint16_t)(
                configuration[cursor + 4U] |
                ((uint16_t)configuration[cursor + 5U] << 8));
            const uint16_t packet = raw_packet & 0x07FFU;
            const uint8_t interval = configuration[cursor + 6U];
            if ((address & 0x70U) != 0U || (address & 0x0FU) == 0U ||
                (raw_attributes & 0xFCU) != 0U || (raw_packet & 0xF800U) != 0U ||
                packet == 0U || packet > 1024U) return false;

            const size_t companion = cursor + endpoint_length;
            if (companion > total || total - companion < 6U ||
                configuration[companion] != 6U ||
                configuration[companion + 1U] != 0x30U) return false;
            const uint8_t max_burst = configuration[companion + 2U];
            const uint8_t companion_attributes = configuration[companion + 3U];
            const uint16_t bytes_per_interval = (uint16_t)(
                configuration[companion + 4U] |
                ((uint16_t)configuration[companion + 5U] << 8));
            if (max_burst > 15U) return false;

            if (attributes == 3U && (address & 0x80U) != 0U) {
                const uint32_t max_interval =
                    (uint32_t)packet * ((uint32_t)max_burst + 1U);
                if (candidate.interrupt_in != 0U ||
                    interval == 0U || interval > 16U ||
                    companion_attributes != 0U ||
                    bytes_per_interval < packet ||
                    bytes_per_interval > max_interval) return false;
                candidate.interrupt_in = address;
                candidate.interrupt_in_max_packet = packet;
                candidate.interrupt_interval = interval;
                candidate.interrupt_in_max_burst_size = max_burst;
                candidate.interrupt_in_bytes_per_interval = bytes_per_interval;
            } else if (attributes == 2U && (address & 0x80U) != 0U) {
                if (candidate.bulk_in != 0U || interval != 0U ||
                    (companion_attributes & 0xE0U) != 0U ||
                    (companion_attributes & 0x1FU) > 16U ||
                    bytes_per_interval != 0U) return false;
                candidate.bulk_in = address;
                candidate.bulk_in_max_packet = packet;
                candidate.bulk_in_max_burst_size = max_burst;
            } else if (attributes == 2U && (address & 0x80U) == 0U) {
                if (candidate.bulk_out != 0U || interval != 0U ||
                    (companion_attributes & 0xE0U) != 0U ||
                    (companion_attributes & 0x1FU) > 16U ||
                    bytes_per_interval != 0U) return false;
                candidate.bulk_out = address;
                candidate.bulk_out_max_packet = packet;
                candidate.bulk_out_max_burst_size = max_burst;
            } else {
                return false;
            }
            ++parsed_endpoints;
            cursor = companion + 6U;
        }
        if (parsed_endpoints != 3U || candidate.interrupt_in == 0U ||
            candidate.bulk_in == 0U || candidate.bulk_out == 0U) return false;
        *interface = candidate;
        return true;
    }
    return false;
}

bool nexus_bluetooth_usb_parse_hci_event(
    const uint8_t *usb_event, size_t length,
    struct nexus_bt_hci_event_view *event) {
    if (usb_event == NULL || event == NULL || length < 2U ||
        length > 257U || usb_event[1] != length - 2U) return false;
    *event = (struct nexus_bt_hci_event_view){
        .event_code = usb_event[0],
        .parameters = usb_event + 2U,
        .parameter_length = usb_event[1]
    };
    return true;
}

bool nexus_bluetooth_usb_parse_hci_acl(
    const uint8_t *usb_acl, size_t length,
    struct nexus_bt_hci_acl_view *acl) {
    if (usb_acl == NULL || acl == NULL || length < 4U ||
        length > NEXUS_BT_ACL_MAX_L2CAP_PDU + 4U) return false;
    const uint16_t handle_flags = (uint16_t)(
        usb_acl[0] | ((uint16_t)usb_acl[1] << 8));
    const uint16_t data_length = (uint16_t)(
        usb_acl[2] | ((uint16_t)usb_acl[3] << 8));
    const uint16_t handle = (uint16_t)(handle_flags & 0x0FFFU);
    if (handle == 0U || (size_t)data_length != length - 4U)
        return false;
    *acl = (struct nexus_bt_hci_acl_view){
        .connection_handle = handle,
        .packet_boundary = (uint8_t)((handle_flags >> 12) & 0x03U),
        .broadcast = (uint8_t)((handle_flags >> 14) & 0x03U),
        .payload = usb_acl + 4U,
        .payload_length = data_length
    };
    return true;
}

bool nexus_bluetooth_usb_build_acl_packet(
    uint16_t connection_handle, uint8_t packet_boundary,
    const uint8_t *l2cap_pdu, size_t pdu_length,
    uint8_t *usb_acl, size_t capacity, size_t *usb_acl_length) {
    if (connection_handle == 0U || connection_handle > 0x0FFFU ||
        packet_boundary > 2U || l2cap_pdu == NULL ||
        pdu_length < 4U || pdu_length > NEXUS_BT_ACL_MAX_L2CAP_PDU ||
        usb_acl == NULL || usb_acl_length == NULL ||
        capacity < pdu_length + 4U ||
        (uint16_t)(l2cap_pdu[0] |
            ((uint16_t)l2cap_pdu[1] << 8)) != pdu_length - 4U)
        return false;

    const uint16_t handle_flags = (uint16_t)(
        connection_handle | ((uint16_t)packet_boundary << 12));
    usb_acl[0] = (uint8_t)handle_flags;
    usb_acl[1] = (uint8_t)(handle_flags >> 8);
    usb_acl[2] = (uint8_t)pdu_length;
    usb_acl[3] = (uint8_t)(pdu_length >> 8);
    for (size_t i = 0U; i < pdu_length; ++i)
        usb_acl[4U + i] = l2cap_pdu[i];
    *usb_acl_length = pdu_length + 4U;
    return true;
}
