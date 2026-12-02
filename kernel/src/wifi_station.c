#include "wifi_station.h"

#include <stddef.h>
#include <stdint.h>

#define WIFI_FC_ASSOC_REQUEST 0x00U
#define WIFI_FC_ASSOC_RESPONSE 0x10U
#define WIFI_FC_AUTHENTICATION 0xB0U
#define WIFI_FC_DATA 0x08U
#define WIFI_FLAG_TO_DS 0x01U
#define WIFI_FLAG_FROM_DS 0x02U
#define WIFI_FLAG_PROTECTED 0x40U
#define WIFI_FC_QOS_DATA 0x88U
#define WIFI_IE_SSID 0U
#define WIFI_IE_SUPPORTED_RATES 1U
#define WIFI_IE_RSN 48U
#define WIFI_IE_EXTENDED_RATES 50U
#define WIFI_AUTH_ALGORITHM_OPEN 0U
#define WIFI_AUTH_TRANSACTION_REQUEST 1U
#define WIFI_AUTH_TRANSACTION_RESPONSE 2U
#define WIFI_EAPOL_ETHERTYPE 0x888EU

static const uint8_t pae_group_address[6] = {
    0x01U, 0x80U, 0xC2U, 0x00U, 0x00U, 0x03U
};
static const uint8_t llc_snap_eapol[NEXUS_WIFI_STATION_LLC_BYTES] = {
    0xAAU, 0xAAU, 0x03U, 0x00U, 0x00U, 0x00U, 0x88U, 0x8EU
};
static const uint8_t supported_rates[8] = {
    0x82U, 0x84U, 0x8BU, 0x96U, 0x0CU, 0x12U, 0x18U, 0x24U
};
static const uint8_t extended_rates[4] = {
    0x30U, 0x48U, 0x60U, 0x6CU
};
/*
 * RSN v1, CCMP-128 group + pairwise cipher, PSK AKM, no PMF capability.
 * WPA3-SAE and PMF negotiation are not implemented by this station layer.
 */
static const uint8_t wpa2_ccmp_psk_rsn_ie[22] = {
    WIFI_IE_RSN, 20U,
    0x01U, 0x00U,
    0x00U, 0x0FU, 0xACU, 0x04U,
    0x01U, 0x00U,
    0x00U, 0x0FU, 0xACU, 0x04U,
    0x01U, 0x00U,
    0x00U, 0x0FU, 0xACU, 0x02U,
    0x00U, 0x00U
};

static void secure_zero(void *memory, size_t length) {
    volatile uint8_t *bytes = (volatile uint8_t *)memory;
    for (size_t i = 0U; i < length; ++i) bytes[i] = 0U;
}

static void copy_bytes(uint8_t *destination, const uint8_t *source,
                       size_t length) {
    for (size_t i = 0U; i < length; ++i) destination[i] = source[i];
}

static bool bytes_equal(const uint8_t *left, const uint8_t *right,
                        size_t length) {
    uint8_t difference = 0U;
    for (size_t i = 0U; i < length; ++i)
        difference |= (uint8_t)(left[i] ^ right[i]);
    return difference == 0U;
}

static bool bytes_are_zero(const uint8_t *bytes, size_t length) {
    uint8_t any = 0U;
    for (size_t i = 0U; i < length; ++i) any |= bytes[i];
    return any == 0U;
}

static bool valid_unicast_mac(const uint8_t mac[6]) {
    return mac != NULL && (mac[0] & 1U) == 0U &&
           !bytes_are_zero(mac, 6U);
}

static uint16_t read_le16(const uint8_t *bytes) {
    return (uint16_t)bytes[0] | ((uint16_t)bytes[1] << 8);
}

static void write_le16(uint8_t *bytes, uint16_t value) {
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8);
}

static uint16_t read_be16(const uint8_t *bytes) {
    return (uint16_t)(((uint16_t)bytes[0] << 8) | bytes[1]);
}

static void write_management_header(uint8_t *frame, uint8_t frame_control,
                                    const uint8_t destination[6],
                                    const uint8_t source[6],
                                    const uint8_t bssid[6]) {
    frame[0] = frame_control;
    frame[1] = 0U;
    write_le16(frame + 2U, 0U);
    copy_bytes(frame + 4U, destination, 6U);
    copy_bytes(frame + 10U, source, 6U);
    copy_bytes(frame + 16U, bssid, 6U);
    write_le16(frame + 22U, 0U);
}


bool nexus_wifi_station_init(
    struct nexus_wifi_station *station,
    const uint8_t station_mac[6],
    const struct nexus_wifi_network *network,
    const struct nexus_wifi_station_ops *ops,
    void *ops_context) {
    if (station == NULL || !valid_unicast_mac(station_mac) ||
        network == NULL || network->ssid_length == 0U ||
        network->ssid_length > NEXUS_WIFI_SSID_MAX ||
        !valid_unicast_mac(network->bssid) ||
        network->channel == 0U ||
        (network->band != NEXUS_WIFI_BAND_2GHZ &&
         network->band != NEXUS_WIFI_BAND_5GHZ) ||
        (network->band == NEXUS_WIFI_BAND_2GHZ &&
         (network->channel > 14U ||
          (network->frequency_mhz != 0U &&
           network->frequency_mhz != (network->channel == 14U
               ? 2484U
               : (uint16_t)(2407U + 5U * (uint16_t)network->channel))))) ||
        (network->security != NEXUS_WIFI_SECURITY_OPEN &&
         network->security != NEXUS_WIFI_SECURITY_WPA2_PSK) ||
        ops == NULL || ops->send_management == NULL) return false;

    *station = (struct nexus_wifi_station){0};
    station->state = NEXUS_WIFI_STATION_IDLE;
    station->network = *network;
    copy_bytes(station->station_mac, station_mac, 6U);
    station->ops = *ops;
    station->ops_context = ops_context;
    station->next_packet_number = 1U;
    nexus_wpa2_ccmp_replay_reset(&station->pairwise_replay);
    nexus_wpa2_ccmp_replay_reset(&station->group_replay);
    return true;
}

static bool send_open_authentication_request(
    struct nexus_wifi_station *station) {
    uint8_t frame[NEXUS_WIFI_STATION_MAC_HEADER_BYTES + 6U] = {0U};
    write_management_header(frame, WIFI_FC_AUTHENTICATION,
                            station->network.bssid, station->station_mac,
                            station->network.bssid);
    write_le16(frame + 24U, WIFI_AUTH_ALGORITHM_OPEN);
    write_le16(frame + 26U, WIFI_AUTH_TRANSACTION_REQUEST);
    write_le16(frame + 28U, 0U);
    return station->ops.send_management(
        station->ops_context, frame, sizeof(frame));
}

bool nexus_wifi_station_start(struct nexus_wifi_station *station) {
    if (station == NULL || station->state != NEXUS_WIFI_STATION_IDLE)
        return false;
    station->state = NEXUS_WIFI_STATION_AUTHENTICATING;
    station->last_status_code = 0U;
    if (!send_open_authentication_request(station)) {
        station->state = NEXUS_WIFI_STATION_FAILED;
        station->last_status_code = UINT16_MAX;
        return false;
    }
    return true;
}

static bool build_association_request(
    const struct nexus_wifi_station *station,
    uint8_t *frame, size_t capacity, size_t *frame_length) {
    const bool protected_network =
        station->network.security == NEXUS_WIFI_SECURITY_WPA2_PSK;
    const bool channel_14 =
        station->network.band == NEXUS_WIFI_BAND_2GHZ &&
        station->network.channel == 14U;
    static const uint8_t legacy_80211b_rates[4] = {
        0x82U, 0x84U, 0x8BU, 0x96U
    };
    const size_t rates_length = channel_14
        ? sizeof(legacy_80211b_rates) : sizeof(supported_rates);
    const size_t extended_length = channel_14 ? 0U : sizeof(extended_rates);
    const size_t rsn_length = protected_network
        ? sizeof(wpa2_ccmp_psk_rsn_ie) : 0U;
    const size_t required = NEXUS_WIFI_STATION_MAC_HEADER_BYTES + 4U +
        2U + station->network.ssid_length +
        2U + rates_length + (extended_length != 0U ? 2U + extended_length : 0U) +
        rsn_length;
    if (frame == NULL || frame_length == NULL || capacity < required)
        return false;

    write_management_header(frame, WIFI_FC_ASSOC_REQUEST,
                            station->network.bssid, station->station_mac,
                            station->network.bssid);
    /* ESS + short preamble + short slot; Privacy is set for WPA2-PSK. */
    const uint16_t capabilities = protected_network ? 0x0431U : 0x0421U;
    write_le16(frame + 24U, capabilities);
    write_le16(frame + 26U, 10U); /* Listen interval. */

    size_t offset = 28U;
    frame[offset++] = WIFI_IE_SSID;
    frame[offset++] = station->network.ssid_length;
    copy_bytes(frame + offset, station->network.ssid,
               station->network.ssid_length);
    offset += station->network.ssid_length;

    frame[offset++] = WIFI_IE_SUPPORTED_RATES;
    frame[offset++] = (uint8_t)rates_length;
    copy_bytes(frame + offset,
        channel_14 ? legacy_80211b_rates : supported_rates, rates_length);
    offset += rates_length;

    if (extended_length != 0U) {
        frame[offset++] = WIFI_IE_EXTENDED_RATES;
        frame[offset++] = (uint8_t)extended_length;
        copy_bytes(frame + offset, extended_rates, extended_length);
        offset += extended_length;
    }

    if (protected_network) {
        copy_bytes(frame + offset, wpa2_ccmp_psk_rsn_ie, rsn_length);
        offset += rsn_length;
    }
    *frame_length = offset;
    return true;
}

static bool send_association_request(struct nexus_wifi_station *station) {
    uint8_t frame[128];
    size_t frame_length = 0U;
    if (!build_association_request(
            station, frame, sizeof(frame), &frame_length)) return false;
    return station->ops.send_management(
        station->ops_context, frame, frame_length);
}

static bool parse_authentication_response(
    struct nexus_wifi_station *station,
    const uint8_t *frame, size_t frame_length) {
    if (frame_length < NEXUS_WIFI_STATION_MAC_HEADER_BYTES + 6U ||
        (frame[0] & 0xFCU) != WIFI_FC_AUTHENTICATION ||
        (frame[1] & 0x03U) != 0U ||
        !bytes_equal(frame + 4U, station->station_mac, 6U) ||
        !bytes_equal(frame + 10U, station->network.bssid, 6U) ||
        !bytes_equal(frame + 16U, station->network.bssid, 6U))
        return false;

    const uint16_t algorithm = read_le16(frame + 24U);
    const uint16_t transaction = read_le16(frame + 26U);
    const uint16_t status = read_le16(frame + 28U);
    if (algorithm != WIFI_AUTH_ALGORITHM_OPEN ||
        transaction != WIFI_AUTH_TRANSACTION_RESPONSE) return false;

    station->last_status_code = status;
    if (status != 0U) {
        station->state = NEXUS_WIFI_STATION_FAILED;
        return false;
    }

    station->state = NEXUS_WIFI_STATION_ASSOCIATING;
    if (!send_association_request(station)) {
        station->state = NEXUS_WIFI_STATION_FAILED;
        station->last_status_code = UINT16_MAX;
        return false;
    }
    return true;
}

static bool parse_association_response(
    struct nexus_wifi_station *station,
    const uint8_t *frame, size_t frame_length) {
    if (frame_length < NEXUS_WIFI_STATION_MAC_HEADER_BYTES + 6U ||
        (frame[0] & 0xFCU) != WIFI_FC_ASSOC_RESPONSE ||
        (frame[1] & 0x03U) != 0U ||
        !bytes_equal(frame + 4U, station->station_mac, 6U) ||
        !bytes_equal(frame + 10U, station->network.bssid, 6U) ||
        !bytes_equal(frame + 16U, station->network.bssid, 6U))
        return false;

    const uint16_t status = read_le16(frame + 26U);
    const uint16_t association_id = (uint16_t)(read_le16(frame + 28U) & 0x3FFFU);
    station->last_status_code = status;
    if (status != 0U || association_id == 0U || association_id > 2007U) {
        station->state = NEXUS_WIFI_STATION_FAILED;
        return false;
    }
    station->association_id = association_id;
    station->state = station->network.security == NEXUS_WIFI_SECURITY_OPEN
        ? NEXUS_WIFI_STATION_CONNECTED : NEXUS_WIFI_STATION_ASSOCIATED;
    return true;
}

bool nexus_wifi_station_handle_management(
    struct nexus_wifi_station *station,
    const uint8_t *frame, size_t frame_length) {
    if (station == NULL || frame == NULL) return false;
    if (station->state == NEXUS_WIFI_STATION_AUTHENTICATING)
        return parse_authentication_response(station, frame, frame_length);
    if (station->state == NEXUS_WIFI_STATION_ASSOCIATING)
        return parse_association_response(station, frame, frame_length);
    return false;
}

bool nexus_wifi_station_install_ccmp128_keys(
    struct nexus_wifi_station *station,
    const uint8_t pairwise_tk[16],
    const uint8_t group_tk[16],
    uint8_t gtk_info) {
    if (station == NULL || pairwise_tk == NULL || group_tk == NULL ||
        station->state != NEXUS_WIFI_STATION_ASSOCIATED ||
        station->network.security != NEXUS_WIFI_SECURITY_WPA2_PSK)
        return false;

    secure_zero(station->pairwise_tk, sizeof(station->pairwise_tk));
    secure_zero(station->group_tk, sizeof(station->group_tk));
    copy_bytes(station->pairwise_tk, pairwise_tk, sizeof(station->pairwise_tk));
    copy_bytes(station->group_tk, group_tk, sizeof(station->group_tk));
    station->group_key_id = (uint8_t)(gtk_info & 0x03U);
    station->next_packet_number = 1U;
    nexus_wpa2_ccmp_replay_reset(&station->pairwise_replay);
    nexus_wpa2_ccmp_replay_reset(&station->group_replay);
    station->ccmp_keys_installed = true;
    return true;
}

bool nexus_wifi_station_report_wpa2_complete(
    struct nexus_wifi_station *station) {
    if (station == NULL ||
        station->state != NEXUS_WIFI_STATION_ASSOCIATED ||
        station->network.security != NEXUS_WIFI_SECURITY_WPA2_PSK ||
        !station->ccmp_keys_installed)
        return false;
    station->state = NEXUS_WIFI_STATION_CONNECTED;
    return true;
}

bool nexus_wifi_station_build_eapol_frame(
    struct nexus_wifi_station *station,
    const uint8_t *eapol, size_t eapol_length,
    uint8_t *output, size_t output_capacity, size_t *output_length) {
    if (output_length != NULL) *output_length = 0U;
    if (station == NULL || eapol == NULL || eapol_length < 4U ||
        eapol_length > NEXUS_WIFI_STATION_EAPOL_MAX_BYTES ||
        output == NULL || output_length == NULL ||
        (station->state != NEXUS_WIFI_STATION_ASSOCIATED &&
         station->state != NEXUS_WIFI_STATION_CONNECTED))
        return false;

    const uint16_t encoded_eapol_length = read_be16(eapol + 2U);
    if ((size_t)encoded_eapol_length + 4U != eapol_length)
        return false;
    const size_t total = NEXUS_WIFI_STATION_MAC_HEADER_BYTES +
        NEXUS_WIFI_STATION_LLC_BYTES + eapol_length;
    if (output_capacity < total) return false;

    output[0] = WIFI_FC_DATA;
    output[1] = WIFI_FLAG_TO_DS;
    write_le16(output + 2U, 0U);
    copy_bytes(output + 4U, station->network.bssid, 6U);
    copy_bytes(output + 10U, station->station_mac, 6U);
    copy_bytes(output + 16U, pae_group_address, 6U);
    const uint16_t sequence_control =
        (uint16_t)((station->transmit_sequence & 0x0FFFU) << 4);
    write_le16(output + 22U, sequence_control);
    station->transmit_sequence =
        (uint16_t)((station->transmit_sequence + 1U) & 0x0FFFU);
    copy_bytes(output + NEXUS_WIFI_STATION_MAC_HEADER_BYTES,
               llc_snap_eapol, sizeof(llc_snap_eapol));
    copy_bytes(output + NEXUS_WIFI_STATION_MAC_HEADER_BYTES +
                   NEXUS_WIFI_STATION_LLC_BYTES,
               eapol, eapol_length);
    *output_length = total;
    return true;
}

bool nexus_wifi_station_parse_eapol_frame(
    const struct nexus_wifi_station *station,
    const uint8_t *frame, size_t frame_length,
    const uint8_t **eapol, size_t *eapol_length) {
    if (eapol != NULL) *eapol = NULL;
    if (eapol_length != NULL) *eapol_length = 0U;
    if (station == NULL || frame == NULL ||
        eapol == NULL || eapol_length == NULL ||
        frame_length < NEXUS_WIFI_STATION_MAC_HEADER_BYTES +
                       NEXUS_WIFI_STATION_LLC_BYTES + 4U ||
        (station->state != NEXUS_WIFI_STATION_ASSOCIATED &&
         station->state != NEXUS_WIFI_STATION_CONNECTED) ||
        (frame[0] & 0xFCU) != WIFI_FC_DATA ||
        (frame[1] & 0x03U) != WIFI_FLAG_FROM_DS ||
        (frame[1] & WIFI_FLAG_PROTECTED) != 0U ||
        !bytes_equal(frame + 4U, station->station_mac, 6U) ||
        !bytes_equal(frame + 10U, station->network.bssid, 6U) ||
        /* From-DS Address 3 is the original source (the AP), not the PAE DA. */
        !bytes_equal(frame + 16U, station->network.bssid, 6U) ||
        !bytes_equal(frame + NEXUS_WIFI_STATION_MAC_HEADER_BYTES,
                     llc_snap_eapol, sizeof(llc_snap_eapol)))
        return false;

    const uint8_t *payload = frame + NEXUS_WIFI_STATION_MAC_HEADER_BYTES +
                             NEXUS_WIFI_STATION_LLC_BYTES;
    const size_t payload_length = frame_length -
        NEXUS_WIFI_STATION_MAC_HEADER_BYTES -
        NEXUS_WIFI_STATION_LLC_BYTES;
    const uint16_t eapol_body_length = read_be16(payload + 2U);
    if ((size_t)eapol_body_length + 4U != payload_length) return false;
    *eapol = payload;
    *eapol_length = payload_length;
    return true;
}

static void write_data_header(
    struct nexus_wifi_station *station,
    uint8_t frame[NEXUS_WIFI_STATION_MAC_HEADER_BYTES],
    const uint8_t destination[6]) {
    frame[0] = WIFI_FC_DATA;
    frame[1] = WIFI_FLAG_TO_DS;
    write_le16(frame + 2U, 0U);
    copy_bytes(frame + 4U, station->network.bssid, 6U);
    copy_bytes(frame + 10U, station->station_mac, 6U);
    copy_bytes(frame + 16U, destination, 6U);
    write_le16(frame + 22U,
        (uint16_t)((station->transmit_sequence & 0x0FFFU) << 4));
}

bool nexus_wifi_station_build_ethernet_mpdu(
    struct nexus_wifi_station *station,
    const uint8_t *ethernet, size_t ethernet_length,
    uint8_t *output, size_t output_capacity, size_t *output_length) {
    if (output_length != NULL) *output_length = 0U;
    if (station == NULL || ethernet == NULL || ethernet_length < 14U ||
        ethernet_length > NEXUS_WIFI_STATION_ETHERNET_MAX_BYTES ||
        output == NULL || output_length == NULL ||
        station->state != NEXUS_WIFI_STATION_CONNECTED ||
        !bytes_equal(ethernet + 6U, station->station_mac, 6U))
        return false;

    const size_t llc_payload_length = NEXUS_WIFI_STATION_LLC_BYTES +
                                     ethernet_length - 14U;
    uint8_t llc_payload[NEXUS_WIFI_STATION_ETHERNET_MAX_BYTES];
    copy_bytes(llc_payload, llc_snap_eapol, 6U);
    llc_payload[6] = ethernet[12];
    llc_payload[7] = ethernet[13];
    copy_bytes(llc_payload + 8U, ethernet + 14U, ethernet_length - 14U);

    uint8_t mac_header[NEXUS_WIFI_STATION_MAC_HEADER_BYTES];
    write_data_header(station, mac_header, ethernet);
    const uint16_t next_sequence =
        (uint16_t)((station->transmit_sequence + 1U) & 0x0FFFU);

    if (station->network.security == NEXUS_WIFI_SECURITY_OPEN) {
        const size_t required = sizeof(mac_header) + llc_payload_length;
        if (output_capacity < required) {
            secure_zero(llc_payload, sizeof(llc_payload));
            return false;
        }
        copy_bytes(output, mac_header, sizeof(mac_header));
        copy_bytes(output + sizeof(mac_header), llc_payload,
                   llc_payload_length);
        *output_length = required;
    } else if (station->network.security == NEXUS_WIFI_SECURITY_WPA2_PSK &&
               station->ccmp_keys_installed) {
        /*
         * IEEE 802.11 uses the pairwise TK for unicast and the negotiated GTK
         * for multicast/broadcast. The destination is Address 3 in this
         * To-DS frame, and its I/G bit is the Ethernet destination's I/G bit.
         * Keep one monotonically increasing PN across both keys so switching
         * between pairwise and group traffic cannot reuse a nonce.
         */
        const bool group_destination = (ethernet[0] & 0x01U) != 0U;
        const uint8_t *transmit_key = group_destination
            ? station->group_tk : station->pairwise_tk;
        const uint8_t transmit_key_id = group_destination
            ? station->group_key_id : 0U;
        if (station->next_packet_number == 0U ||
            station->next_packet_number >
                NEXUS_WPA2_CCMP_MAX_PACKET_NUMBER ||
            !nexus_wpa2_ccmp_protect_frame(
                transmit_key, transmit_key_id, station->next_packet_number,
                mac_header, sizeof(mac_header),
                llc_payload, llc_payload_length,
                output, output_capacity, output_length)) {
            secure_zero(llc_payload, sizeof(llc_payload));
            return false;
        }
        ++station->next_packet_number;
    } else {
        secure_zero(llc_payload, sizeof(llc_payload));
        return false;
    }

    station->transmit_sequence = next_sequence;
    secure_zero(llc_payload, sizeof(llc_payload));
    return true;
}

static bool valid_from_ds_data_header(
    const struct nexus_wifi_station *station,
    const uint8_t *frame, size_t frame_length,
    size_t *header_length) {
    if (frame_length < NEXUS_WIFI_STATION_MAC_HEADER_BYTES ||
        (frame[1] & 0x03U) != WIFI_FLAG_FROM_DS ||
        (frame[1] & 0x04U) != 0U || /* No fragment reassembly in this station layer. */
        (read_le16(frame + 22U) & 0x000FU) != 0U ||
        (frame[1] & 0x80U) != 0U ||
        !bytes_equal(frame + 10U, station->network.bssid, 6U) ||
        !valid_unicast_mac(frame + 16U))
        return false;

    if ((frame[0] & 0xFCU) == WIFI_FC_DATA) {
        *header_length = NEXUS_WIFI_STATION_MAC_HEADER_BYTES;
    } else if ((frame[0] & 0xFCU) == WIFI_FC_QOS_DATA) {
        if (frame_length < NEXUS_WIFI_STATION_MAC_HEADER_BYTES + 2U)
            return false;
        *header_length = NEXUS_WIFI_STATION_MAC_HEADER_BYTES + 2U;
    } else {
        return false;
    }

    const bool group_destination = (frame[4] & 1U) != 0U;
    if (!group_destination &&
        !bytes_equal(frame + 4U, station->station_mac, 6U))
        return false;
    return frame_length >= *header_length;
}

bool nexus_wifi_station_parse_ethernet_mpdu(
    struct nexus_wifi_station *station,
    const uint8_t *frame, size_t frame_length,
    uint8_t *ethernet, size_t ethernet_capacity,
    size_t *ethernet_length) {
    if (ethernet_length != NULL) *ethernet_length = 0U;
    if (station == NULL || frame == NULL || ethernet == NULL ||
        ethernet_length == NULL ||
        station->state != NEXUS_WIFI_STATION_CONNECTED)
        return false;

    size_t header_length = 0U;
    if (!valid_from_ds_data_header(
            station, frame, frame_length, &header_length)) return false;

    const uint8_t *plain_frame = frame;
    size_t plain_length = frame_length;
    uint8_t decrypted[NEXUS_WIFI_STATION_ETHERNET_MAX_BYTES + 64U];
    bool decrypted_valid = false;

    if ((frame[1] & WIFI_FLAG_PROTECTED) != 0U) {
        if (station->network.security != NEXUS_WIFI_SECURITY_WPA2_PSK ||
            !station->ccmp_keys_installed ||
            frame_length < header_length + NEXUS_WPA2_CCMP_HEADER_BYTES)
            return false;

        uint8_t key_id = 0U;
        uint64_t packet_number = 0U;
        if (!nexus_wpa2_ccmp_header_decode(
                frame + header_length, &key_id, &packet_number))
            return false;

        const bool group_destination = (frame[4] & 1U) != 0U;
        const uint8_t *key = station->pairwise_tk;
        uint8_t expected_key_id = 0U;
        struct nexus_wpa2_ccmp_replay_state *replay =
            &station->pairwise_replay;
        if (group_destination) {
            key = station->group_tk;
            expected_key_id = station->group_key_id;
            replay = &station->group_replay;
        }
        if (key_id != expected_key_id ||
            !nexus_wpa2_ccmp_unprotect_frame(
                key, expected_key_id, replay,
                frame, frame_length, header_length,
                decrypted, sizeof(decrypted), &plain_length))
            return false;
        plain_frame = decrypted;
        decrypted_valid = true;
    } else if (station->network.security != NEXUS_WIFI_SECURITY_OPEN) {
        /* WPA2 data after M1-M4 must never silently downgrade to plaintext. */
        return false;
    }

    const uint8_t *llc = plain_frame + header_length;
    const size_t llc_payload_length = plain_length - header_length;
    if (llc_payload_length < NEXUS_WIFI_STATION_LLC_BYTES ||
        !bytes_equal(llc, llc_snap_eapol, 6U) ||
        read_be16(llc + 6U) == WIFI_EAPOL_ETHERTYPE) {
        if (decrypted_valid) secure_zero(decrypted, sizeof(decrypted));
        return false;
    }

    const size_t payload_length =
        llc_payload_length - NEXUS_WIFI_STATION_LLC_BYTES;
    const size_t required = 14U + payload_length;
    if (required > ethernet_capacity ||
        required > NEXUS_WIFI_STATION_ETHERNET_MAX_BYTES) {
        if (decrypted_valid) secure_zero(decrypted, sizeof(decrypted));
        return false;
    }

    copy_bytes(ethernet, plain_frame + 4U, 6U);
    copy_bytes(ethernet + 6U, plain_frame + 16U, 6U);
    ethernet[12] = llc[6];
    ethernet[13] = llc[7];
    copy_bytes(ethernet + 14U,
               llc + NEXUS_WIFI_STATION_LLC_BYTES, payload_length);
    *ethernet_length = required;
    if (decrypted_valid) secure_zero(decrypted, sizeof(decrypted));
    return true;
}

void nexus_wifi_station_reset(struct nexus_wifi_station *station) {
    if (station == NULL) return;
    station->state = NEXUS_WIFI_STATION_IDLE;
    station->association_id = 0U;
    station->last_status_code = 0U;
    station->transmit_sequence = 0U;
    station->ccmp_keys_installed = false;
    station->group_key_id = 0U;
    station->next_packet_number = 1U;
    secure_zero(station->pairwise_tk, sizeof(station->pairwise_tk));
    secure_zero(station->group_tk, sizeof(station->group_tk));
    nexus_wpa2_ccmp_replay_reset(&station->pairwise_replay);
    nexus_wpa2_ccmp_replay_reset(&station->group_replay);
}
