#include "bluetooth_hci.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static void test_event_framing(void) {
    const uint8_t packet[] = {0x04U,0x0EU,0x02U,0x01U,0x10U};
    struct nexus_bt_hci_event_view event = {0};
    assert(nexus_bt_hci_parse_event(packet, sizeof(packet), &event));
    assert(event.event_code == 0x0EU && event.parameter_length == 2U);
    assert(event.parameters[0] == 1U);
    assert(!nexus_bt_hci_parse_event(packet, sizeof(packet)-1U, &event));
    assert(!nexus_bt_hci_parse_event(packet, sizeof(packet)+1U, &event));
}

static void test_acl_framing(void) {
    const uint8_t packet[] = {0x02U,0x34U,0x12U,0x03U,0x00U,0xAAU,0xBBU,0xCCU};
    struct nexus_bt_hci_acl_view acl = {0};
    assert(nexus_bt_hci_parse_acl(packet, sizeof(packet), &acl));
    assert(acl.connection_handle == 0x0234U);
    assert(acl.packet_boundary == 1U);
    assert(acl.broadcast == 0U);
    assert(acl.payload_length == 3U);
    assert(acl.payload[2] == 0xCCU);
    assert(!nexus_bt_hci_parse_acl(packet, sizeof(packet)-1U, &acl));
}


static void test_classic_numeric_confirmation_request_parser(void) {
    const uint8_t parameters[] = {
        0x10U,0x20U,0x30U,0x40U,0x50U,0x60U,
        0x40U,0xE2U,0x01U,0x00U
    };
    const struct nexus_bt_hci_event_view event = {
        .event_code = NEXUS_BT_HCI_EVENT_USER_CONFIRMATION_REQUEST,
        .parameters = parameters,
        .parameter_length = sizeof(parameters)
    };
    uint8_t address[6] = {0U};
    uint32_t value = 0U;
    assert(nexus_bt_hci_parse_user_confirmation_request(
        &event,address,&value));
    assert(value == 123456U);
    assert(address[0] == 0x10U && address[5] == 0x60U);

    const uint8_t invalid_value[] = {
        1U,2U,3U,4U,5U,6U,0x40U,0x42U,0x0FU,0x00U
    };
    const struct nexus_bt_hci_event_view invalid = {
        .event_code = NEXUS_BT_HCI_EVENT_USER_CONFIRMATION_REQUEST,
        .parameters = invalid_value,
        .parameter_length = sizeof(invalid_value)
    };
    assert(!nexus_bt_hci_parse_user_confirmation_request(
        &invalid,address,&value));
    const struct nexus_bt_hci_event_view truncated = {
        .event_code = NEXUS_BT_HCI_EVENT_USER_CONFIRMATION_REQUEST,
        .parameters = parameters,
        .parameter_length = sizeof(parameters)-1U
    };
    assert(!nexus_bt_hci_parse_user_confirmation_request(
        &truncated,address,&value));
}

static void test_classic_ssp_event_parsers_and_command_builders(void) {
    uint8_t packet[64] = {0U};
    size_t length = 0U;
    const uint8_t address[6] = {1U,2U,3U,4U,5U,6U};
    const uint8_t key[16] = {
        0U,1U,2U,3U,4U,5U,6U,7U,8U,9U,10U,11U,12U,13U,14U,15U
    };

    assert(nexus_bt_hci_build_authentication_requested(
        0x0234U,packet,sizeof(packet),&length));
    assert(length == 6U && packet[1] == 0x11U &&
           packet[2] == 0x04U && packet[4] == 0x34U &&
           packet[5] == 0x02U);
    assert(!nexus_bt_hci_build_authentication_requested(
        0U,packet,sizeof(packet),&length));

    assert(nexus_bt_hci_build_set_connection_encryption(
        0x0234U,true,packet,sizeof(packet),&length));
    assert(length == 7U && packet[1] == 0x13U &&
           packet[2] == 0x04U && packet[6] == 1U);

    assert(nexus_bt_hci_build_link_key_request_reply(
        address,key,packet,sizeof(packet),&length));
    assert(length == 26U && packet[1] == 0x0BU &&
           packet[2] == 0x04U && packet[3] == 22U);
    assert(memcmp(packet+4U,address,6U) == 0);
    assert(memcmp(packet+10U,key,16U) == 0);
    assert(nexus_bt_hci_build_link_key_request_negative_reply(
        address,packet,sizeof(packet),&length));
    assert(length == 10U && packet[1] == 0x0CU);

    assert(nexus_bt_hci_build_io_capability_request_reply(
        address,3U,0U,0U,packet,sizeof(packet),&length));
    assert(length == 13U && packet[1] == 0x2BU &&
           packet[2] == 0x04U && packet[10] == 3U &&
           packet[11] == 0U && packet[12] == 0U);
    assert(!nexus_bt_hci_build_io_capability_request_reply(
        address,3U,0U,0x10U,packet,sizeof(packet),&length));
    assert(nexus_bt_hci_build_io_capability_request_negative_reply(
        address,0x18U,packet,sizeof(packet),&length));
    assert(length == 11U && packet[1] == 0x34U);
    assert(nexus_bt_hci_build_user_confirmation_reply(
        address,true,packet,sizeof(packet),&length));
    assert(length == 10U && packet[1] == 0x2CU);
    assert(nexus_bt_hci_build_user_confirmation_reply(
        address,false,packet,sizeof(packet),&length));
    assert(packet[1] == 0x2DU);
    assert(nexus_bt_hci_build_user_passkey_negative_reply(
        address,packet,sizeof(packet),&length));
    assert(packet[1] == 0x2FU && packet[2] == 0x04U);

    const uint8_t io_params[] = {1U,2U,3U,4U,5U,6U,3U,0U,0U};
    const struct nexus_bt_hci_event_view io_event = {
        .event_code = NEXUS_BT_HCI_EVENT_IO_CAPABILITY_RESPONSE,
        .parameters = io_params,
        .parameter_length = sizeof(io_params)
    };
    uint8_t parsed_address[6] = {0U};
    uint8_t io = 0U, oob = 0U, auth = 0U;

    const uint8_t confirmation_params[] = {
        1U,2U,3U,4U,5U,6U,0x40U,0xE2U,0x01U,0U
    };
    const struct nexus_bt_hci_event_view confirmation_event = {
        .event_code = NEXUS_BT_HCI_EVENT_USER_CONFIRMATION_REQUEST,
        .parameters = confirmation_params,
        .parameter_length = sizeof(confirmation_params)
    };
    assert(nexus_bt_hci_parse_classic_address_event(
        &confirmation_event,NEXUS_BT_HCI_EVENT_USER_CONFIRMATION_REQUEST,
        parsed_address));
    assert(memcmp(parsed_address,address,6U) == 0);
    assert(!nexus_bt_hci_parse_classic_address_event(
        &io_event,NEXUS_BT_HCI_EVENT_LINK_KEY_REQUEST,parsed_address));

    assert(nexus_bt_hci_parse_io_capability_response(
        &io_event,parsed_address,&io,&oob,&auth));
    assert(memcmp(parsed_address,address,6U) == 0);
    assert(io == 3U && oob == 0U && auth == 0U);
    uint8_t peer_auth[9] = {1U,2U,3U,4U,5U,6U,3U,0U,0x01U};
    const struct nexus_bt_hci_event_view mitm_event = {
        .event_code = NEXUS_BT_HCI_EVENT_IO_CAPABILITY_RESPONSE,
        .parameters = peer_auth,
        .parameter_length = sizeof(peer_auth)
    };
    assert(nexus_bt_hci_parse_io_capability_response(
        &mitm_event,parsed_address,&io,&oob,&auth));
    assert((auth & 0x01U) != 0U);
    peer_auth[8U] = 0x02U;
    const struct nexus_bt_hci_event_view bonding_event = {
        .event_code = NEXUS_BT_HCI_EVENT_IO_CAPABILITY_RESPONSE,
        .parameters = peer_auth,
        .parameter_length = sizeof(peer_auth)
    };
    assert(nexus_bt_hci_parse_io_capability_response(
        &bonding_event,parsed_address,&io,&oob,&auth));
    assert((auth & 0x06U) != 0U);
    peer_auth[8U] = 0x08U;
    assert(!nexus_bt_hci_parse_io_capability_response(
        &bonding_event,parsed_address,&io,&oob,&auth));

    const uint8_t key_params[23] = {
        1U,2U,3U,4U,5U,6U,
        0U,1U,2U,3U,4U,5U,6U,7U,8U,9U,10U,11U,12U,13U,14U,15U,
        4U
    };
    const struct nexus_bt_hci_event_view key_event = {
        .event_code = NEXUS_BT_HCI_EVENT_LINK_KEY_NOTIFICATION,
        .parameters = key_params,
        .parameter_length = sizeof(key_params)
    };
    uint8_t parsed_key[16] = {0U}, key_type = 0U;
    assert(nexus_bt_hci_parse_link_key_notification(
        &key_event,parsed_address,parsed_key,&key_type));
    assert(memcmp(parsed_key,key,16U) == 0 && key_type == 4U);

    const uint8_t auth_params[] = {0U,0x34U,0x02U};
    const struct nexus_bt_hci_event_view auth_event = {
        .event_code = NEXUS_BT_HCI_EVENT_AUTHENTICATION_COMPLETE,
        .parameters = auth_params,
        .parameter_length = sizeof(auth_params)
    };
    uint16_t handle = 0U;
    uint8_t status = 0xFFU;
    assert(nexus_bt_hci_parse_authentication_complete(
        &auth_event,&handle,&status));
    assert(handle == 0x0234U && status == 0U);

    const uint8_t pairing_params[] = {0U,1U,2U,3U,4U,5U,6U};
    const struct nexus_bt_hci_event_view pairing_event = {
        .event_code = NEXUS_BT_HCI_EVENT_SIMPLE_PAIRING_COMPLETE,
        .parameters = pairing_params,
        .parameter_length = sizeof(pairing_params)
    };
    assert(nexus_bt_hci_parse_simple_pairing_complete(
        &pairing_event,parsed_address,&status));
    assert(status == 0U && memcmp(parsed_address,address,6U) == 0);
}

static void test_classic_connection_and_disconnect(void) {
    const uint8_t connected_parameters[] = {
        0U,0x34U,0x02U, 1U,2U,3U,4U,5U,6U, 1U,0U
    };
    const struct nexus_bt_hci_event_view connected_event = {
        .event_code = NEXUS_BT_HCI_EVENT_CONNECTION_COMPLETE,
        .parameters = connected_parameters,
        .parameter_length = sizeof(connected_parameters)
    };
    struct nexus_bt_hci_connection connection = {0};
    assert(nexus_bt_hci_connection_complete(&connected_event, &connection));
    assert(connection.connected && !connection.low_energy);
    assert(connection.handle == 0x0234U && connection.peer_address[5] == 6U);
    assert(!connection.encrypted);

    uint8_t encrypted_parameters[sizeof(connected_parameters)];
    memcpy(encrypted_parameters, connected_parameters,
           sizeof(encrypted_parameters));
    encrypted_parameters[10U] = 1U;
    const struct nexus_bt_hci_event_view encrypted_event = {
        .event_code = NEXUS_BT_HCI_EVENT_CONNECTION_COMPLETE,
        .parameters = encrypted_parameters,
        .parameter_length = sizeof(encrypted_parameters)
    };
    assert(nexus_bt_hci_connection_complete(&encrypted_event, &connection));
    assert(connection.encrypted);

    encrypted_parameters[9U] = 0U; /* SCO link is not an ACL HID transport. */
    const struct nexus_bt_hci_event_view invalid_link_type_event = {
        .event_code = NEXUS_BT_HCI_EVENT_CONNECTION_COMPLETE,
        .parameters = encrypted_parameters,
        .parameter_length = sizeof(encrypted_parameters)
    };
    assert(!nexus_bt_hci_connection_complete(
        &invalid_link_type_event, &connection));
    encrypted_parameters[9U] = 1U;
    encrypted_parameters[10U] = 2U;
    const struct nexus_bt_hci_event_view invalid_encryption_event = {
        .event_code = NEXUS_BT_HCI_EVENT_CONNECTION_COMPLETE,
        .parameters = encrypted_parameters,
        .parameter_length = sizeof(encrypted_parameters)
    };
    assert(!nexus_bt_hci_connection_complete(
        &invalid_encryption_event, &connection));

    const uint8_t disconnected_parameters[] = {0U,0x34U,0x02U,0x13U};
    const struct nexus_bt_hci_event_view disconnected_event = {
        .event_code = NEXUS_BT_HCI_EVENT_DISCONNECTION_COMPLETE,
        .parameters = disconnected_parameters,
        .parameter_length = sizeof(disconnected_parameters)
    };
    uint16_t handle = 0U;
    uint8_t reason = 0U;
    assert(nexus_bt_hci_disconnection_complete(
        &disconnected_event, &handle, &reason));
    assert(handle == 0x0234U && reason == 0x13U);
}

static void test_le_connection(void) {
    const uint8_t parameters[] = {
        0x01U,0x00U,0x78U,0x00U, 0x00U,0x00U,
        1U,2U,3U,4U,5U,6U,
        0x18U,0x00U,0x00U,0x00U,0xC8U,0x00U,0x00U
    };
    const struct nexus_bt_hci_event_view event = {
        .event_code = NEXUS_BT_HCI_EVENT_LE_META,
        .parameters = parameters,
        .parameter_length = sizeof(parameters)
    };
    struct nexus_bt_hci_connection connection = {0};
    assert(nexus_bt_hci_connection_complete(&event, &connection));
    assert(connection.connected && connection.low_energy);
    assert(connection.handle == 0x0078U);
    assert(connection.peer_address[0] == 1U &&
           connection.peer_address[5] == 6U);
    uint8_t malformed_legacy[sizeof(parameters)];
    memcpy(malformed_legacy, parameters, sizeof(parameters));
    malformed_legacy[5] = 2U; /* Identity types belong to Enhanced Complete. */
    const struct nexus_bt_hci_event_view malformed_legacy_event = {
        .event_code = NEXUS_BT_HCI_EVENT_LE_META,
        .parameters = malformed_legacy,
        .parameter_length = sizeof(malformed_legacy)
    };
    assert(!nexus_bt_hci_connection_complete(
        &malformed_legacy_event, &connection));

    /* HCI 5.0+ controllers may return LE Enhanced Connection Complete.
     * The event adds local and peer RPA fields before connection parameters. */
    const uint8_t enhanced_parameters[31] = {
        NEXUS_BT_HCI_LE_ENHANCED_CONNECTION_COMPLETE,
        0U, 0x34U,0x02U, 0U, 1U,
        1U,2U,3U,4U,5U,6U,
        0U,0U,0U,0U,0U,0U,
        0U,0U,0U,0U,0U,0U,
        0x18U,0U, 0U,0U, 0xF4U,1U, 0U
    };
    const struct nexus_bt_hci_event_view enhanced_event = {
        .event_code = NEXUS_BT_HCI_EVENT_LE_META,
        .parameters = enhanced_parameters,
        .parameter_length = sizeof(enhanced_parameters)
    };
    assert(nexus_bt_hci_connection_complete(&enhanced_event, &connection));
    assert(connection.connected && connection.low_energy);
    assert(connection.handle == 0x0234U);
    assert(connection.peer_address_type == 1U);
    assert(connection.peer_address[0] == 1U &&
           connection.peer_address[5] == 6U);

    uint8_t identity_parameters[31];
    memcpy(identity_parameters, enhanced_parameters,
           sizeof(identity_parameters));
    identity_parameters[5] = 3U;
    const struct nexus_bt_hci_event_view identity_event = {
        .event_code = NEXUS_BT_HCI_EVENT_LE_META,
        .parameters = identity_parameters,
        .parameter_length = sizeof(identity_parameters)
    };
    assert(nexus_bt_hci_connection_complete(&identity_event, &connection));
    assert(connection.peer_address_type == 1U);

    uint8_t failed_parameters[31];
    memcpy(failed_parameters, enhanced_parameters,
           sizeof(failed_parameters));
    failed_parameters[1] = 0x3EU;
    const struct nexus_bt_hci_event_view failed_event = {
        .event_code = NEXUS_BT_HCI_EVENT_LE_META,
        .parameters = failed_parameters,
        .parameter_length = sizeof(failed_parameters)
    };
    assert(!nexus_bt_hci_connection_complete(&failed_event, &connection));
}


static void test_hci_command_build_and_responses(void) {
    uint8_t packet[16] = {0U};
    size_t packet_length = 0U;
    assert(nexus_bt_hci_build_command(NEXUS_BT_HCI_OPCODE_RESET,
        NULL, 0U, packet, sizeof(packet), &packet_length));
    assert(packet_length == 4U);
    assert(packet[0] == NEXUS_BT_HCI_PACKET_COMMAND);
    assert(packet[1] == 0x03U && packet[2] == 0x0CU && packet[3] == 0U);

    const uint8_t parameter[] = {0x01U,0x02U};
    assert(nexus_bt_hci_build_command(NEXUS_BT_HCI_OPCODE_READ_LOCAL_VERSION,
        parameter, sizeof(parameter), packet, sizeof(packet), &packet_length));
    assert(packet_length == 6U && packet[1] == 0x01U && packet[2] == 0x10U);
    assert(packet[3] == 2U && packet[5] == 2U);
    assert(!nexus_bt_hci_build_command(0x1001U, parameter, 2U,
        packet, 4U, &packet_length));
    assert(!nexus_bt_hci_build_command(0x1001U, NULL, 1U,
        packet, sizeof(packet), &packet_length));

    const uint8_t complete_parameters[] = {
        1U,0x03U,0x0CU,0U,0x09U,0x01U
    };
    const struct nexus_bt_hci_event_view complete = {
        .event_code = NEXUS_BT_HCI_EVENT_COMMAND_COMPLETE,
        .parameters = complete_parameters,
        .parameter_length = sizeof(complete_parameters)
    };
    struct nexus_bt_hci_command_result result = {0};
    assert(nexus_bt_hci_parse_command_complete(&complete, &result));
    assert(result.opcode == NEXUS_BT_HCI_OPCODE_RESET);
    assert(result.status == 0U && result.command_packets_allowed == 1U);
    assert(result.return_parameter_length == 2U);
    assert(result.return_parameters[0] == 0x09U);

    const uint8_t status_parameters[] = {0U,1U,0x01U,0x10U};
    const struct nexus_bt_hci_event_view status = {
        .event_code = NEXUS_BT_HCI_EVENT_COMMAND_STATUS,
        .parameters = status_parameters,
        .parameter_length = sizeof(status_parameters)
    };
    assert(nexus_bt_hci_parse_command_status(&status, &result));
    assert(result.opcode == NEXUS_BT_HCI_OPCODE_READ_LOCAL_VERSION);
    assert(result.status == 0U && result.command_packets_allowed == 1U);
    assert(result.return_parameters == NULL &&
           result.return_parameter_length == 0U);
}


static void test_host_initialization_state_machine(void) {
    struct nexus_bt_hci_host host = {0};
    uint8_t packet[32] = {0U};
    size_t packet_length = 0U;
    nexus_bt_hci_host_init(&host);
    assert(host.state == NEXUS_BT_HCI_HOST_RESET_PENDING);
    assert(host.command_credits == 1U);

    assert(nexus_bt_hci_host_next_command(
        &host, packet, sizeof(packet), &packet_length));
    assert(packet_length == 4U);
    assert(packet[1] == 0x03U && packet[2] == 0x0CU);
    assert(host.state == NEXUS_BT_HCI_HOST_RESET_IN_FLIGHT);
    assert(host.outstanding_opcode == NEXUS_BT_HCI_OPCODE_RESET);
    assert(!nexus_bt_hci_host_next_command(
        &host, packet, sizeof(packet), &packet_length));

    const uint8_t reset_complete_parameters[] = {
        1U,0x03U,0x0CU,0U
    };
    const struct nexus_bt_hci_event_view reset_complete = {
        .event_code = NEXUS_BT_HCI_EVENT_COMMAND_COMPLETE,
        .parameters = reset_complete_parameters,
        .parameter_length = sizeof(reset_complete_parameters)
    };
    assert(nexus_bt_hci_host_handle_event(&host, &reset_complete));
    assert(host.state == NEXUS_BT_HCI_HOST_VERSION_PENDING);
    assert(host.command_credits == 1U);

    assert(nexus_bt_hci_host_next_command(
        &host, packet, sizeof(packet), &packet_length));
    assert(packet[1] == 0x01U && packet[2] == 0x10U);
    const uint8_t version_complete_parameters[] = {
        1U,0x01U,0x10U,0U,
        0x09U,0x0BU,0x04U,0x09U,0x34U,0x12U,0x78U,0x56U
    };
    const struct nexus_bt_hci_event_view version_complete = {
        .event_code = NEXUS_BT_HCI_EVENT_COMMAND_COMPLETE,
        .parameters = version_complete_parameters,
        .parameter_length = sizeof(version_complete_parameters)
    };
    assert(nexus_bt_hci_host_handle_event(&host, &version_complete));
    assert(host.state == NEXUS_BT_HCI_HOST_ADDRESS_PENDING);
    assert(host.hci_version == 0x09U);
    assert(host.lmp_version == 0x09U);
    assert(host.manufacturer == 0x1234U);
    assert(host.subversion == 0x5678U);

    assert(nexus_bt_hci_host_next_command(
        &host, packet, sizeof(packet), &packet_length));
    assert(packet[1] == 0x09U && packet[2] == 0x10U);
    const uint8_t address_complete_parameters[] = {
        1U,0x09U,0x10U,0U, 1U,2U,3U,4U,5U,6U
    };
    const struct nexus_bt_hci_event_view address_complete = {
        .event_code = NEXUS_BT_HCI_EVENT_COMMAND_COMPLETE,
        .parameters = address_complete_parameters,
        .parameter_length = sizeof(address_complete_parameters)
    };
    assert(nexus_bt_hci_host_handle_event(&host, &address_complete));
    assert(host.state == NEXUS_BT_HCI_HOST_READY);
    assert(host.controller_address[0] == 1U);
    assert(host.controller_address[5] == 6U);
    assert(!nexus_bt_hci_host_next_command(
        &host, packet, sizeof(packet), &packet_length));
}

static void test_hci_secure_connections_command_builders(void) {
    uint8_t packet[80] = {0U};
    size_t length = 0U;
    assert(nexus_bt_hci_build_set_event_mask(
        (1ULL<<2)|(1ULL<<4)|(1ULL<<7)|(1ULL<<13)|(1ULL<<14)|(1ULL<<61),
        packet,sizeof(packet),&length));
    assert(length == 12U && packet[1] == 0x01U &&
           packet[2] == 0x0CU && packet[3] == 8U);
    assert(packet[4] == 0x94U && packet[5] == 0x60U &&
           packet[11] == 0x20U);

    assert(nexus_bt_hci_build_le_set_event_mask(
        (1ULL<<0)|(1ULL<<1)|(1ULL<<7)|(1ULL<<8),
        packet,sizeof(packet),&length));
    assert(length == 12U && packet[1] == 0x01U &&
           packet[2] == 0x20U && packet[3] == 8U);
    assert(packet[4] == 0x83U && packet[5] == 0x01U);

    assert(nexus_bt_hci_build_le_read_local_p256_public_key(
        packet,sizeof(packet),&length));
    assert(length == 4U && packet[1] == 0x25U &&
           packet[2] == 0x20U && packet[3] == 0U);

    uint8_t remote_key[64];
    for (size_t i = 0U; i < sizeof(remote_key); ++i)
        remote_key[i] = (uint8_t)(i + 1U);
    assert(nexus_bt_hci_build_le_generate_dhkey(
        remote_key,packet,sizeof(packet),&length));
    assert(length == 68U && packet[1] == 0x26U &&
           packet[2] == 0x20U && packet[3] == 64U);
    assert(memcmp(packet+4U,remote_key,sizeof(remote_key)) == 0);
    assert(!nexus_bt_hci_build_le_generate_dhkey(
        NULL,packet,sizeof(packet),&length));
}

static void test_hci_secure_connections_complete_events(void) {
    uint8_t parameters[66] = {0x08U,0U};
    for (size_t i = 0U; i < 64U; ++i)
        parameters[2U+i] = (uint8_t)(i + 1U);
    struct nexus_bt_hci_event_view event = {
        .event_code = NEXUS_BT_HCI_EVENT_LE_META,
        .parameters = parameters,
        .parameter_length = sizeof(parameters)
    };
    uint8_t public_key[64] = {0U};
    assert(nexus_bt_hci_parse_le_read_local_p256_public_key_complete(
        &event,public_key));
    assert(memcmp(public_key,parameters+2U,64U) == 0);

    parameters[1] = 0x1FU;
    assert(!nexus_bt_hci_parse_le_read_local_p256_public_key_complete(
        &event,public_key));
    parameters[1] = 0U;
    memset(parameters+2U,0xFFU,64U);
    assert(!nexus_bt_hci_parse_le_read_local_p256_public_key_complete(
        &event,public_key));

    uint8_t dh_parameters[34] = {0x09U,0U};
    for (size_t i = 0U; i < 32U; ++i)
        dh_parameters[2U+i] = (uint8_t)(0x80U + i);
    event.parameters = dh_parameters;
    event.parameter_length = sizeof(dh_parameters);
    uint8_t dhkey[32] = {0U};
    assert(nexus_bt_hci_parse_le_generate_dhkey_complete(&event,dhkey));
    assert(memcmp(dhkey,dh_parameters+2U,32U) == 0);
    memset(dh_parameters+2U,0xFFU,32U);
    assert(!nexus_bt_hci_parse_le_generate_dhkey_complete(&event,dhkey));
    dh_parameters[0] = 0x08U;
    assert(!nexus_bt_hci_parse_le_generate_dhkey_complete(&event,dhkey));
}

static void test_le_start_encryption_command_and_event(void) {
    const uint8_t random[8] = {0U};
    const uint8_t ltk[16] = {
        0U,1U,2U,3U,4U,5U,6U,7U,8U,9U,10U,11U,12U,13U,14U,15U
    };
    uint8_t packet[40] = {0U};
    size_t length = 0U;
    assert(nexus_bt_hci_build_le_start_encryption(
        0x0123U,random,0U,ltk,packet,sizeof(packet),&length));
    assert(length == 32U);
    assert(packet[0] == NEXUS_BT_HCI_PACKET_COMMAND);
    assert(packet[1] == 0x19U && packet[2] == 0x20U && packet[3] == 28U);
    assert(packet[4] == 0x23U && packet[5] == 0x01U);
    assert(packet[16] == 0U && packet[17] == 1U && packet[31] == 15U);
    assert(!nexus_bt_hci_build_le_start_encryption(
        0U,random,0U,ltk,packet,sizeof(packet),&length));

    const uint8_t params[] = {0U,0x23U,0x01U,1U};
    const struct nexus_bt_hci_event_view event = {
        .event_code = NEXUS_BT_HCI_EVENT_ENCRYPTION_CHANGE,
        .parameters = params,
        .parameter_length = sizeof(params)
    };
    uint16_t handle = 0U;
    uint8_t status = 0xFFU;
    bool enabled = false;
    assert(nexus_bt_hci_parse_encryption_change(
        &event,&handle,&status,&enabled));
    assert(handle == 0x0123U && status == 0U && enabled);
}

static void test_le_extended_advertising_parser(void) {
    const uint8_t parameters[] = {
        NEXUS_BT_HCI_LE_EXTENDED_ADVERTISING_REPORT,1U,
        0x01U,0x00U, 0U, 1U,2U,3U,4U,5U,6U,
        1U,2U,5U,0xF6U,0xD8U, 0U,0U,
        0U, 0U,0U,0U,0U,0U,0U,
        3U,0x02U,0x01U,0x06U
    };
    const struct nexus_bt_hci_event_view event = {
        .event_code = NEXUS_BT_HCI_EVENT_LE_META,
        .parameters = parameters,
        .parameter_length = sizeof(parameters)
    };
    struct nexus_bt_hci_advertisement report = {0};
    size_t count = 0U;
    assert(nexus_bt_hci_parse_le_extended_advertising_reports(
        &event,&report,1U,&count));
    assert(count == 1U);
    assert(report.extended && report.connectable);
    assert(report.event_type == 1U);
    assert(report.address_type == 0U);
    assert(report.address[0] == 1U && report.address[5] == 6U);
    assert(report.primary_phy == 1U && report.secondary_phy == 2U);
    assert(report.advertising_sid == 5U);
    assert(report.tx_power == -10 && report.rssi == -40);
    assert(report.data_length == 3U && report.data[2] == 0x06U);

    uint8_t malformed[sizeof(parameters)];
    memcpy(malformed,parameters,sizeof(parameters));
    malformed[25] = 230U; /* HCI event payload cannot hold this AD field. */
    const struct nexus_bt_hci_event_view bad = {
        .event_code = NEXUS_BT_HCI_EVENT_LE_META,
        .parameters = malformed,
        .parameter_length = sizeof(malformed)
    };
    assert(!nexus_bt_hci_parse_le_extended_advertising_reports(
        &bad,&report,1U,&count));
}

static void test_extended_advertising_fragment_reassembly(void) {
    struct nexus_bt_hci_adv_reassembler reassembler = {0};
    struct nexus_bt_hci_advertisement first = {
        .extended = true,
        .connectable = true,
        .event_type = 0x0021U, /* connectable; more data */
        .address_type = 1U,
        .address = {1U,2U,3U,4U,5U,6U},
        .primary_phy = 1U,
        .secondary_phy = 2U,
        .advertising_sid = 7U,
        .tx_power = -4,
        .rssi = -40,
        .data_status = 1U,
        .data_length = 3U,
        .data = {0x02U,0x01U,0x06U}
    };
    struct nexus_bt_hci_advertisement second = first;
    second.event_type = 0x0001U; /* final data fragment */
    second.data_status = 0U;
    second.data_length = 4U;
    second.data[0] = 0x03U;
    second.data[1] = 0x03U;
    second.data[2] = 0x0FU;
    second.data[3] = 0x18U;

    struct nexus_bt_hci_advertisement completed = {0};
    assert(nexus_bt_hci_adv_reassembler_feed(
        &reassembler,&first,10U,&completed) == NEXUS_BT_HCI_ADV_PENDING);
    assert(nexus_bt_hci_adv_reassembler_feed(
        &reassembler,&second,11U,&completed) == NEXUS_BT_HCI_ADV_COMPLETE);
    assert(!reassembler.slots[0].active);
    assert(completed.data_status == 0U);
    assert(completed.data_length == 7U);
    assert(completed.data[0] == 0x02U && completed.data[2] == 0x06U);
    assert(completed.data[3] == 0x03U && completed.data[6] == 0x18U);
    assert(completed.connectable && completed.address[5] == 6U);

    /* Simultaneous advertising sets must not share fragments. */
    struct nexus_bt_hci_advertisement a = first, b = first;
    b.address[0] = 9U;
    assert(nexus_bt_hci_adv_reassembler_feed(
        &reassembler,&a,20U,&completed) == NEXUS_BT_HCI_ADV_PENDING);
    assert(nexus_bt_hci_adv_reassembler_feed(
        &reassembler,&b,21U,&completed) == NEXUS_BT_HCI_ADV_PENDING);
    b.data_status = 0U;
    b.event_type = 0x0001U;
    b.data_length = 1U;
    b.data[0] = 0x99U;
    assert(nexus_bt_hci_adv_reassembler_feed(
        &reassembler,&b,22U,&completed) == NEXUS_BT_HCI_ADV_COMPLETE);
    assert(completed.address[0] == 9U && completed.data_length == 4U);
    a.data_status = 0U;
    a.event_type = 0x0001U;
    a.data_length = 1U;
    a.data[0] = 0x88U;
    assert(nexus_bt_hci_adv_reassembler_feed(
        &reassembler,&a,23U,&completed) == NEXUS_BT_HCI_ADV_COMPLETE);
    assert(completed.address[0] == 1U && completed.data_length == 4U);

    /* Truncated reports clear the matching partial sequence. */
    assert(nexus_bt_hci_adv_reassembler_feed(
        &reassembler,&first,30U,&completed) == NEXUS_BT_HCI_ADV_PENDING);
    struct nexus_bt_hci_advertisement truncated = first;
    truncated.data_status = 2U;
    assert(nexus_bt_hci_adv_reassembler_feed(
        &reassembler,&truncated,31U,&completed) == NEXUS_BT_HCI_ADV_REJECTED);
    assert(reassembler.slots[0].active == false);

    /* A gap past the timeout retires stale partial state. */
    assert(nexus_bt_hci_adv_reassembler_feed(
        &reassembler,&first,100U,&completed) == NEXUS_BT_HCI_ADV_PENDING);
    second.address[0] = 1U;
    second.data_status = 0U;
    assert(nexus_bt_hci_adv_reassembler_feed(
        &reassembler,&second,
        100U + NEXUS_BT_HCI_ADV_REASSEMBLY_TIMEOUT_TICKS + 1U,
        &completed) == NEXUS_BT_HCI_ADV_COMPLETE);
    assert(completed.data_length == 4U);
}

static void test_extended_advertising_reassembly_overflow(void) {
    struct nexus_bt_hci_adv_reassembler reassembler = {0};
    struct nexus_bt_hci_advertisement fragment = {
        .extended = true, .connectable = true,
        .event_type = 0x0021U, .address_type = 0U,
        .address = {1U,2U,3U,4U,5U,6U},
        .primary_phy = 1U, .advertising_sid = 2U,
        .data_status = 1U,
        .data_length = NEXUS_BT_HCI_EXTENDED_ADV_FRAGMENT_MAX
    };
    for (size_t i = 0U; i < fragment.data_length; ++i)
        fragment.data[i] = (uint8_t)i;
    struct nexus_bt_hci_advertisement completed = {0};
    for (uint64_t tick = 1U; tick <= 7U; ++tick) {
        fragment.data_status = 1U;
        fragment.event_type = 0x0021U;
        assert(nexus_bt_hci_adv_reassembler_feed(
            &reassembler,&fragment,tick,&completed) ==
            NEXUS_BT_HCI_ADV_PENDING);
    }
    /* Seven full fragments total 1,603 bytes; the final 48-byte fragment
     * would exceed the 1,650-byte HCI extended-advertising maximum. */
    fragment.data_length = 48U;
    fragment.data_status = 0U;
    fragment.event_type = 0x0001U;
    assert(nexus_bt_hci_adv_reassembler_feed(
        &reassembler,&fragment,8U,&completed) == NEXUS_BT_HCI_ADV_REJECTED);
    assert(reassembler.slots[0].active == false);
}

static void test_le_coded_phy_scan_and_connection_builders(void) {
    uint8_t packet[64] = {0U};
    size_t length = 0U;
    assert(nexus_bt_hci_build_le_extended_scan_parameters_phy_mask(
        0U,0U,0x05U,0U,0x0060U,0x0030U,
        packet,sizeof(packet),&length));
    assert(length == 17U);
    assert(packet[3] == 13U && packet[6] == 0x05U);
    /* 1M tuple, then a separate Coded PHY tuple. */
    assert(packet[7] == 0U && packet[8] == 0x60U && packet[10] == 0x30U);
    assert(packet[12] == 0U && packet[13] == 0x60U && packet[15] == 0x30U);
    assert(!nexus_bt_hci_build_le_extended_scan_parameters_phy_mask(
        0U,0U,0x02U,0U,0x0060U,0x0030U,
        packet,sizeof(packet),&length));
    assert(!nexus_bt_hci_build_le_extended_scan_parameters_phy_mask(
        0U,0U,0x85U,0U,0x0060U,0x0030U,
        packet,sizeof(packet),&length));

    const uint8_t peer[6] = {1U,2U,3U,4U,5U,6U};
    assert(nexus_bt_hci_build_le_extended_create_connection_phy_mask(
        0U,0U,1U,peer,0x05U,0x0060U,0x0030U,
        0x0018U,0x0028U,0U,0x01F4U,
        packet,sizeof(packet),&length));
    assert(length == 46U);
    assert(packet[3] == 42U && packet[13] == 0x05U);
    /* Both PHY settings carry independently encoded parameter tuples. */
    assert(packet[14] == 0x60U && packet[16] == 0x30U);
    assert(packet[30] == 0x60U && packet[32] == 0x30U);
    assert(!nexus_bt_hci_build_le_extended_create_connection_phy_mask(
        0U,0U,1U,peer,0x02U,0x0060U,0x0030U,
        0x0018U,0x0028U,0U,0x01F4U,
        packet,sizeof(packet),&length));
}

static void test_le_extended_scan_command_builders(void) {
    uint8_t packet[32] = {0U};
    size_t length = 0U;
    assert(nexus_bt_hci_build_le_extended_scan_parameters(
        0U,0U,0U,0x0060U,0x0030U,packet,sizeof(packet),&length));
    assert(length == 12U);
    assert(packet[1] == 0x41U && packet[2] == 0x20U);
    assert(packet[3] == 8U && packet[4] == 0U);
    assert(packet[6] == 1U);
    assert(packet[8] == 0x60U && packet[10] == 0x30U);
    assert(nexus_bt_hci_build_le_extended_scan_enable(
        true,true,0U,0U,packet,sizeof(packet),&length));
    assert(length == 10U && packet[1] == 0x42U && packet[2] == 0x20U);
    assert(!nexus_bt_hci_build_le_extended_scan_enable(
        false,true,100U,100U,packet,sizeof(packet),&length));
    const uint8_t address[6] = {1U,2U,3U,4U,5U,6U};
    assert(nexus_bt_hci_build_le_extended_create_connection(
        0U,0U,2U,address,0x0060U,0x0030U,
        0x0018U,0x0028U,0U,0x01F4U,
        packet,sizeof(packet),&length));
    assert(length == 30U);
    assert(packet[1] == 0x43U && packet[2] == 0x20U);
    assert(packet[3] == 26U && packet[6] == 2U);
    assert(packet[7] == 1U && packet[12] == 6U);
    assert(packet[14] == 0x60U && packet[16] == 0x30U);
}

static void test_le_scan_command_builders(void) {
    uint8_t packet[32] = {0U};
    size_t packet_length = 0U;
    assert(nexus_bt_hci_build_le_scan_parameters(
        0U, 0x0060U, 0x0030U, 0U, 0U,
        packet, sizeof(packet), &packet_length));
    assert(packet_length == 11U);
    assert(packet[0] == NEXUS_BT_HCI_PACKET_COMMAND);
    assert(packet[1] == 0x0BU && packet[2] == 0x20U);
    assert(packet[3] == 7U && packet[4] == 0U);
    assert(packet[5] == 0x60U && packet[6] == 0U);
    assert(packet[7] == 0x30U && packet[8] == 0U);

    assert(nexus_bt_hci_build_le_scan_enable(
        true, true, packet, sizeof(packet), &packet_length));
    assert(packet_length == 6U);
    assert(packet[1] == 0x0CU && packet[2] == 0x20U);
    assert(packet[4] == 1U && packet[5] == 1U);
    assert(!nexus_bt_hci_build_le_scan_parameters(
        0U, 0x0003U, 0x0003U, 0U, 0U,
        packet, sizeof(packet), &packet_length));
    assert(!nexus_bt_hci_build_le_scan_parameters(
        0U, 0x0010U, 0x0020U, 0U, 0U,
        packet, sizeof(packet), &packet_length));
}

static void test_classic_inquiry_parser_and_commands(void) {
    const uint8_t params[] = {
        2U,1U,2U,3U,4U,5U,6U,7U,8U,9U,10U,11U,12U,
        1U,2U,0U,0U,
        0x04U,0x05U,0x06U,0x07U,0x08U,0x09U,
        0x34U,0x12U,0x78U,0x56U,0xD0U,0xE2U
    };
    const struct nexus_bt_hci_event_view event = {
        .event_code = NEXUS_BT_HCI_EVENT_INQUIRY_RESULT_RSSI,
        .parameters = params,.parameter_length = sizeof(params)
    };
    struct nexus_bt_hci_classic_device devices[2] = {0};
    size_t count = 0U;
    assert(nexus_bt_hci_parse_inquiry_results(&event,devices,2U,&count));
    assert(count == 2U && devices[0].address[0] == 1U);
    assert(devices[0].page_scan_repetition_mode == 1U);
    assert(devices[0].class_of_device[0] == 0x04U);
    assert(devices[0].clock_offset == 0x1234U);
    assert(devices[0].rssi_valid && devices[0].rssi == -48);
    assert(devices[1].address[0] == 7U && devices[1].rssi == -30);
    const uint8_t malformed_params[] = {1U,1U,2U,3U};
    const struct nexus_bt_hci_event_view malformed = {
        .event_code = NEXUS_BT_HCI_EVENT_INQUIRY_RESULT_RSSI,
        .parameters = malformed_params,
        .parameter_length = sizeof(malformed_params)
    };
    assert(!nexus_bt_hci_parse_inquiry_results(
        &malformed,devices,2U,&count));

    const uint8_t complete_params[] = {0U};
    const struct nexus_bt_hci_event_view complete = {
        .event_code = NEXUS_BT_HCI_EVENT_INQUIRY_COMPLETE,
        .parameters = complete_params,
        .parameter_length = sizeof(complete_params)
    };
    uint8_t status = 0xFFU;
    assert(nexus_bt_hci_parse_inquiry_complete(&complete,&status));
    assert(status == 0U);

    uint8_t packet[32] = {0U};
    size_t length = 0U;
    assert(nexus_bt_hci_build_inquiry(8U,0U,packet,sizeof(packet),&length));
    assert(length == 9U && packet[1] == 0x01U && packet[2] == 0x04U &&
           packet[3] == 5U && packet[4] == 0x33U &&
           packet[5] == 0x8BU && packet[6] == 0x9EU &&
           packet[7] == 8U && packet[8] == 0U);
    assert(!nexus_bt_hci_build_inquiry(0U,0U,packet,sizeof(packet),&length));
    assert(nexus_bt_hci_build_inquiry_cancel(packet,sizeof(packet),&length));
    assert(length == 4U && packet[1] == 0x02U && packet[2] == 0x04U);
    const uint8_t address[6] = {1U,2U,3U,4U,5U,6U};
    assert(nexus_bt_hci_build_create_connection(address,0xCC18U,1U,
        0x1234U,false,packet,sizeof(packet),&length));
    assert(length == 17U && packet[1] == 0x05U && packet[2] == 0x04U &&
           packet[3] == 13U && packet[4] == 1U && packet[9] == 6U);
    assert(packet[10] == 0x18U && packet[11] == 0xCCU &&
           packet[12] == 1U && packet[14] == 0x34U &&
           packet[15] == 0x12U && packet[16] == 0U);
    assert(!nexus_bt_hci_build_create_connection(address,0U,1U,0U,
        false,packet,sizeof(packet),&length));
}

static void test_le_create_connection_command_builder(void) {
    const uint8_t address[6] = {1U,2U,3U,4U,5U,6U};
    uint8_t packet[32] = {0U};
    size_t packet_length = 0U;
    assert(nexus_bt_hci_build_le_create_connection(
        0x0060U,0x0030U,0U,1U,address,0U,
        24U,40U,0U,400U,0U,0U,
        packet,sizeof(packet),&packet_length));
    assert(packet_length == 29U);
    assert(packet[1] == 0x0DU && packet[2] == 0x20U);
    assert(packet[3] == 25U);
    assert(packet[9] == 1U);
    assert(packet[10] == 1U && packet[15] == 6U);
    assert(!nexus_bt_hci_build_le_create_connection(
        0x0060U,0x0030U,0U,1U,address,0U,
        40U,24U,0U,400U,0U,0U,
        packet,sizeof(packet),&packet_length));
    assert(!nexus_bt_hci_build_le_create_connection(
        0x0060U,0x0030U,0U,1U,address,0U,
        24U,40U,0U,10U,0U,0U,
        packet,sizeof(packet),&packet_length));
}

static void test_le_advertising_report_parser(void) {
    const uint8_t parameters[] = {
        NEXUS_BT_HCI_LE_ADVERTISING_REPORT,1U,
        0U,0U,1U,2U,3U,4U,5U,6U,
        3U,0x02U,0x01U,0x06U,0xD8U
    };
    const struct nexus_bt_hci_event_view event = {
        .event_code = NEXUS_BT_HCI_EVENT_LE_META,
        .parameters = parameters,
        .parameter_length = sizeof(parameters)
    };
    struct nexus_bt_hci_advertisement reports[4] = {0};
    size_t count = 0U;
    assert(nexus_bt_hci_parse_le_advertising_reports(
        &event,reports,4U,&count));
    assert(count == 1U);
    assert(reports[0].event_type == 0U);
    assert(reports[0].address_type == 0U);
    assert(reports[0].address[0] == 1U &&
           reports[0].address[5] == 6U);
    assert(reports[0].data_length == 3U);
    assert(reports[0].data[0] == 0x02U &&
           reports[0].data[2] == 0x06U);
    assert(reports[0].rssi == -40);
    assert(!nexus_bt_hci_parse_le_advertising_reports(
        &event,reports,0U,&count));

    const uint8_t malformed[] = {
        NEXUS_BT_HCI_LE_ADVERTISING_REPORT,1U,
        0U,0U,1U,2U,3U,4U,5U,6U,
        32U
    };
    const struct nexus_bt_hci_event_view bad = {
        .event_code = NEXUS_BT_HCI_EVENT_LE_META,
        .parameters = malformed,
        .parameter_length = sizeof(malformed)
    };
    assert(!nexus_bt_hci_parse_le_advertising_reports(
        &bad,reports,4U,&count));
}

static void test_host_generic_command_status_path(void) {
    struct nexus_bt_hci_host host = {
        .state = NEXUS_BT_HCI_HOST_READY,
        .command_credits = 1U
    };
    const uint8_t parameters[25] = {0U};
    uint8_t packet[32] = {0U};
    size_t length = 0U;
    assert(nexus_bt_hci_host_send_command(&host,
        NEXUS_BT_HCI_OPCODE_LE_CREATE_CONNECTION,
        parameters, sizeof(parameters), packet, sizeof(packet), &length));
    assert(host.outstanding_opcode == NEXUS_BT_HCI_OPCODE_LE_CREATE_CONNECTION);
    const uint8_t status_parameters[] = {0U,1U,0x0DU,0x20U};
    const struct nexus_bt_hci_event_view status = {
        .event_code = NEXUS_BT_HCI_EVENT_COMMAND_STATUS,
        .parameters = status_parameters,
        .parameter_length = sizeof(status_parameters)
    };
    assert(nexus_bt_hci_host_handle_event(&host, &status));
    assert(host.command_credits == 1U);
    assert(host.outstanding_opcode == 0U);
    assert(host.last_completed_opcode == NEXUS_BT_HCI_OPCODE_LE_CREATE_CONNECTION);
    assert(host.last_command_status == 0U);
}

static void test_host_generic_command_credit_path(void) {
    struct nexus_bt_hci_host host = {
        .state = NEXUS_BT_HCI_HOST_READY,
        .command_credits = 1U
    };
    const uint8_t params[2] = {1U,1U};
    uint8_t packet[16] = {0U};
    size_t length = 0U;
    assert(nexus_bt_hci_host_send_command(&host,
        NEXUS_BT_HCI_OPCODE_LE_SET_SCAN_ENABLE,params,sizeof(params),
        packet,sizeof(packet),&length));
    assert(length == 6U);
    assert(host.command_credits == 0U);
    assert(host.outstanding_opcode == NEXUS_BT_HCI_OPCODE_LE_SET_SCAN_ENABLE);

    const uint8_t complete_parameters[] = {
        1U,0x0CU,0x20U,0U
    };
    const struct nexus_bt_hci_event_view complete = {
        .event_code = NEXUS_BT_HCI_EVENT_COMMAND_COMPLETE,
        .parameters = complete_parameters,
        .parameter_length = sizeof(complete_parameters)
    };
    assert(nexus_bt_hci_host_handle_event(&host,&complete));
    assert(host.command_credits == 1U);
    assert(host.outstanding_opcode == 0U);
    assert(host.last_completed_opcode == NEXUS_BT_HCI_OPCODE_LE_SET_SCAN_ENABLE);
    assert(host.last_command_status == 0U);
}

static void test_advertisement_local_name_parser(void) {
    const struct nexus_bt_hci_advertisement advertisement = {
        .data_length = 16U,
        .data = {
            6U,0x08U,'M','o','u','s','e',
            8U,0x09U,'N','e','x','u','s','M','1'
        }
    };
    char name[16] = {0};
    assert(nexus_bt_hci_advertisement_copy_name(
        &advertisement,name,sizeof(name)));
    assert(strcmp(name,"NexusM1") == 0);

    char truncated[5] = {0};
    assert(nexus_bt_hci_advertisement_copy_name(
        &advertisement,truncated,sizeof(truncated)));
    assert(strcmp(truncated,"Nexu") == 0);

    const struct nexus_bt_hci_advertisement short_only = {
        .data_length = 6U,
        .data = {5U,0x08U,'K','e','y','s'}
    };
    assert(nexus_bt_hci_advertisement_copy_name(
        &short_only,name,sizeof(name)));
    assert(strcmp(name,"Keys") == 0);

    const struct nexus_bt_hci_advertisement malformed = {
        .data_length = 3U,
        .data = {8U,0x09U,'X'}
    };
    assert(!nexus_bt_hci_advertisement_copy_name(
        &malformed,name,sizeof(name)));
    assert(name[0] == '\0');

    const struct nexus_bt_hci_advertisement unnamed = {
        .data_length = 3U,
        .data = {2U,0x01U,0x06U}
    };
    assert(!nexus_bt_hci_advertisement_copy_name(
        &unnamed,name,sizeof(name)));
}

static void test_classic_numeric_comparison_policy(void) {
    assert(nexus_bt_hci_classic_numeric_comparison_supported(
        1U,1U,true,false,false));
    assert(nexus_bt_hci_classic_numeric_comparison_supported(
        1U,4U,true,false,false));
    assert(!nexus_bt_hci_classic_numeric_comparison_supported(
        3U,1U,true,false,false));
    assert(!nexus_bt_hci_classic_numeric_comparison_supported(
        1U,3U,true,false,false));
    assert(!nexus_bt_hci_classic_numeric_comparison_supported(
        1U,1U,false,false,false));
    assert(!nexus_bt_hci_classic_numeric_comparison_supported(
        1U,1U,true,true,false));
    assert(!nexus_bt_hci_classic_numeric_comparison_supported(
        1U,1U,true,false,true));
}

static void test_classic_link_key_security_policy(void) {
    assert(!nexus_bt_hci_classic_link_key_meets_requirement(0x04U,true));
    assert(!nexus_bt_hci_classic_link_key_meets_requirement(0x07U,true));
    assert(nexus_bt_hci_classic_link_key_meets_requirement(0x05U,true));
    assert(nexus_bt_hci_classic_link_key_meets_requirement(0x08U,true));
    assert(nexus_bt_hci_classic_link_key_meets_requirement(0x04U,false));
    assert(nexus_bt_hci_classic_link_key_meets_requirement(0x07U,false));
    assert(nexus_bt_hci_classic_link_key_meets_requirement(0x05U,false));
    assert(nexus_bt_hci_classic_link_key_meets_requirement(0x08U,false));
    assert(!nexus_bt_hci_classic_link_key_meets_requirement(0x03U,false));
    assert(!nexus_bt_hci_classic_link_key_meets_requirement(0x06U,true));
}

int main(void) {
    test_event_framing();
    test_host_initialization_state_machine();
    test_hci_command_build_and_responses();
    test_acl_framing();
    test_classic_connection_and_disconnect();
    test_classic_ssp_event_parsers_and_command_builders();
    test_classic_numeric_confirmation_request_parser();
    test_classic_inquiry_parser_and_commands();
    test_le_connection();
    test_le_scan_command_builders();
    test_le_extended_advertising_parser();
    test_extended_advertising_fragment_reassembly();
    test_extended_advertising_reassembly_overflow();
    test_le_coded_phy_scan_and_connection_builders();
    test_le_extended_scan_command_builders();
    test_le_create_connection_command_builder();
    test_le_start_encryption_command_and_event();
    test_hci_secure_connections_command_builders();
    test_hci_secure_connections_complete_events();
    test_le_advertising_report_parser();
    test_advertisement_local_name_parser();
    test_host_generic_command_credit_path();
    test_host_generic_command_status_path();
    test_classic_numeric_comparison_policy();
    test_classic_link_key_security_policy();
    puts("NEXUS BLUETOOTH HCI CLASSIC SSP NUMERIC COMPARISON POLICY TESTS PASSED");
    return 0;
}
