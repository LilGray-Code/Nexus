#include "wifi_station.h"

#include <assert.h>
#include <stddef.h>
#include <stdint.h>

struct mock_radio {
    uint8_t last_frame[256];
    size_t last_length;
    unsigned transmissions;
    bool fail_transmit;
};

static bool send_management(void *context,
                            const uint8_t *frame, size_t frame_length) {
    struct mock_radio *radio = (struct mock_radio *)context;
    if (radio == NULL || frame == NULL ||
        frame_length > sizeof(radio->last_frame) ||
        radio->fail_transmit) return false;
    for (size_t i = 0U; i < frame_length; ++i)
        radio->last_frame[i] = frame[i];
    radio->last_length = frame_length;
    ++radio->transmissions;
    return true;
}

static void copy(uint8_t *destination, const uint8_t *source, size_t length) {
    for (size_t i = 0U; i < length; ++i) destination[i] = source[i];
}

static void le16(uint8_t *bytes, uint16_t value) {
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8);
}

static void make_management_response(uint8_t frame[30], uint8_t fc,
                                     const uint8_t station[6],
                                     const uint8_t bssid[6]) {
    for (size_t i = 0U; i < 30U; ++i) frame[i] = 0U;
    frame[0] = fc;
    copy(frame + 4U, station, 6U);
    copy(frame + 10U, bssid, 6U);
    copy(frame + 16U, bssid, 6U);
}

static void fixture(
    struct nexus_wifi_station *station, struct mock_radio *radio,
    enum nexus_wifi_security security) {
    static const uint8_t station_mac[6] =
        {0x02U,0xAAU,0xBBU,0xCCU,0xDDU,0xEEU};
    static const uint8_t bssid[6] =
        {0x00U,0x11U,0x22U,0x33U,0x44U,0x55U};
    struct nexus_wifi_network network = {0};
    copy(network.ssid, (const uint8_t *)"NEXUS", 5U);
    network.ssid_length = 5U;
    copy(network.bssid, bssid, 6U);
    network.channel = 6U;
    network.band = NEXUS_WIFI_BAND_2GHZ;
    network.frequency_mhz = 2437U;
    network.security = security;
    const struct nexus_wifi_station_ops ops = {
        .send_management = send_management
    };
    assert(nexus_wifi_station_init(
        station, station_mac, &network, &ops, radio));
}

static void test_open_auth_and_assoc_exchange(void) {
    struct mock_radio radio = {0};
    struct nexus_wifi_station station;
    fixture(&station, &radio, NEXUS_WIFI_SECURITY_OPEN);
    assert(station.state == NEXUS_WIFI_STATION_IDLE);
    assert(nexus_wifi_station_start(&station));
    assert(station.state == NEXUS_WIFI_STATION_AUTHENTICATING);
    assert(radio.transmissions == 1U);
    assert(radio.last_length == 30U);
    assert(radio.last_frame[0] == 0xB0U);
    assert(radio.last_frame[24] == 0U && radio.last_frame[25] == 0U);
    assert(radio.last_frame[26] == 1U && radio.last_frame[27] == 0U);
    assert(radio.last_frame[28] == 0U && radio.last_frame[29] == 0U);

    const uint8_t station_mac[6] =
        {0x02U,0xAAU,0xBBU,0xCCU,0xDDU,0xEEU};
    const uint8_t bssid[6] =
        {0x00U,0x11U,0x22U,0x33U,0x44U,0x55U};
    uint8_t response[30];
    make_management_response(response, 0xB0U, station_mac, bssid);
    le16(response + 24U, 0U);
    le16(response + 26U, 2U);
    le16(response + 28U, 0U);
    assert(nexus_wifi_station_handle_management(
        &station, response, sizeof(response)));
    assert(station.state == NEXUS_WIFI_STATION_ASSOCIATING);
    assert(radio.transmissions == 2U);
    assert(radio.last_frame[0] == 0x00U);
    assert((radio.last_frame[24] & 1U) == 1U); /* ESS capability. */

    make_management_response(response, 0x10U, station_mac, bssid);
    le16(response + 26U, 0U);
    le16(response + 28U, 0xC123U);
    assert(nexus_wifi_station_handle_management(
        &station, response, sizeof(response)));
    assert(station.state == NEXUS_WIFI_STATION_CONNECTED);
    assert(station.association_id == 0x0123U);
    assert(!nexus_wifi_station_report_wpa2_complete(&station));
}

static void test_wpa2_assoc_has_rsn_and_waits_for_four_way_handshake(void) {
    struct mock_radio radio = {0};
    struct nexus_wifi_station station;
    fixture(&station, &radio, NEXUS_WIFI_SECURITY_WPA2_PSK);
    assert(nexus_wifi_station_start(&station));

    const uint8_t station_mac[6] =
        {0x02U,0xAAU,0xBBU,0xCCU,0xDDU,0xEEU};
    const uint8_t bssid[6] =
        {0x00U,0x11U,0x22U,0x33U,0x44U,0x55U};
    uint8_t response[30];
    make_management_response(response, 0xB0U, station_mac, bssid);
    le16(response + 24U, 0U);
    le16(response + 26U, 2U);
    le16(response + 28U, 0U);
    assert(nexus_wifi_station_handle_management(
        &station, response, sizeof(response)));

    assert(radio.last_frame[0] == 0U);
    const uint16_t capabilities =
        (uint16_t)radio.last_frame[24U] |
        ((uint16_t)radio.last_frame[25U] << 8);
    assert((capabilities & 0x0010U) != 0U); /* Privacy bit. */
    bool rsn_found = false;
    for (size_t i = 28U; i + 2U <= radio.last_length; ) {
        const uint8_t id = radio.last_frame[i];
        const uint8_t length = radio.last_frame[i + 1U];
        if (i + 2U + length > radio.last_length) break;
        if (id == 48U && length == 20U) {
            rsn_found = true;
            assert(radio.last_frame[i + 2U] == 1U);
            assert(radio.last_frame[i + 3U] == 0U);
            assert(radio.last_frame[i + 4U] == 0U);
            assert(radio.last_frame[i + 5U] == 0x0FU);
            assert(radio.last_frame[i + 6U] == 0xACU);
            assert(radio.last_frame[i + 7U] == 4U);
        }
        i += 2U + length;
    }
    assert(rsn_found);

    make_management_response(response, 0x10U, station_mac, bssid);
    le16(response + 26U, 0U);
    le16(response + 28U, 7U);
    assert(nexus_wifi_station_handle_management(
        &station, response, sizeof(response)));
    assert(station.state == NEXUS_WIFI_STATION_ASSOCIATED);
    assert(!nexus_wifi_station_report_wpa2_complete(&station));
    uint8_t pairwise_tk[16], group_tk[16];
    for (size_t i = 0U; i < sizeof(pairwise_tk); ++i) {
        pairwise_tk[i] = (uint8_t)(i + 1U);
        group_tk[i] = (uint8_t)(0x80U + i);
    }
    /* Simulates the verified M3 key-install callback from the WPA2 supplicant. */
    assert(nexus_wifi_station_install_ccmp128_keys(
        &station, pairwise_tk, group_tk, 1U));
    assert(nexus_wifi_station_report_wpa2_complete(&station));
    assert(station.state == NEXUS_WIFI_STATION_CONNECTED);
    assert(!nexus_wifi_station_report_wpa2_complete(&station));
}

static void test_japan_channel_14_uses_legacy_80211b_rates(void) {
    struct mock_radio radio = {0};
    struct nexus_wifi_station station;
    fixture(&station, &radio, NEXUS_WIFI_SECURITY_OPEN);
    station.network.channel = 14U;
    station.network.frequency_mhz = 2484U;
    assert(nexus_wifi_station_start(&station));

    const uint8_t station_mac[6] =
        {0x02U,0xAAU,0xBBU,0xCCU,0xDDU,0xEEU};
    const uint8_t bssid[6] =
        {0x00U,0x11U,0x22U,0x33U,0x44U,0x55U};
    uint8_t response[30];
    make_management_response(response, 0xB0U, station_mac, bssid);
    le16(response + 24U, 0U);
    le16(response + 26U, 2U);
    le16(response + 28U, 0U);
    assert(nexus_wifi_station_handle_management(
        &station, response, sizeof(response)));

    bool rates_found = false, extended_rates_found = false;
    for (size_t i = 28U; i + 2U <= radio.last_length; ) {
        const uint8_t id = radio.last_frame[i];
        const uint8_t length = radio.last_frame[i + 1U];
        if (i + 2U + length > radio.last_length) break;
        if (id == 1U) {
            rates_found = true;
            assert(length == 4U);
            assert(radio.last_frame[i + 2U] == 0x82U);
            assert(radio.last_frame[i + 5U] == 0x96U);
        }
        if (id == 50U) extended_rates_found = true;
        i += 2U + length;
    }
    assert(rates_found && !extended_rates_found);
}

static void test_eapol_data_encapsulation_and_receive(void) {
    struct mock_radio radio = {0};
    struct nexus_wifi_station station;
    fixture(&station, &radio, NEXUS_WIFI_SECURITY_WPA2_PSK);
    assert(nexus_wifi_station_start(&station));

    const uint8_t station_mac[6] =
        {0x02U,0xAAU,0xBBU,0xCCU,0xDDU,0xEEU};
    const uint8_t bssid[6] =
        {0x00U,0x11U,0x22U,0x33U,0x44U,0x55U};
    uint8_t response[30];
    make_management_response(response, 0xB0U, station_mac, bssid);
    le16(response + 24U, 0U);
    le16(response + 26U, 2U);
    le16(response + 28U, 0U);
    assert(nexus_wifi_station_handle_management(
        &station, response, sizeof(response)));
    make_management_response(response, 0x10U, station_mac, bssid);
    le16(response + 26U, 0U);
    le16(response + 28U, 1U);
    assert(nexus_wifi_station_handle_management(
        &station, response, sizeof(response)));

    const uint8_t eapol[] = {2U, 3U, 0U, 1U, 0xA5U};
    uint8_t mpdu[NEXUS_WIFI_STATION_FRAME_MAX_BYTES];
    size_t mpdu_length = 0U;
    assert(nexus_wifi_station_build_eapol_frame(
        &station, eapol, sizeof(eapol), mpdu, sizeof(mpdu), &mpdu_length));
    assert(mpdu_length == 24U + 8U + sizeof(eapol));
    assert(mpdu[0] == 0x08U && mpdu[1] == 0x01U);
    assert(mpdu[22] == 0U && mpdu[23] == 0U);

    /* AP-to-STA From-DS EAPOL response with the expected PAE group address. */
    uint8_t incoming[NEXUS_WIFI_STATION_FRAME_MAX_BYTES] = {0U};
    incoming[0] = 0x08U;
    incoming[1] = 0x02U;
    copy(incoming + 4U, station_mac, 6U);
    copy(incoming + 10U, bssid, 6U);
    /* From-DS Address 3 is the original source/AP, not EAPOL's PAE DA. */
    copy(incoming + 16U, bssid, 6U);
    copy(incoming + 24U, mpdu + 24U, mpdu_length - 24U);
    const uint8_t *parsed = NULL;
    size_t parsed_length = 0U;
    assert(nexus_wifi_station_parse_eapol_frame(
        &station, incoming, 24U + 8U + sizeof(eapol),
        &parsed, &parsed_length));
    assert(parsed_length == sizeof(eapol));
    for (size_t i = 0U; i < parsed_length; ++i) assert(parsed[i] == eapol[i]);

    /* PAE group is the Ethernet DA/LLC destination, not 802.11 Address 3. */
    const uint8_t pae_group[6] = {1U,0x80U,0xC2U,0U,0U,3U};
    copy(incoming + 16U, pae_group, 6U);
    assert(!nexus_wifi_station_parse_eapol_frame(
        &station, incoming, 24U + 8U + sizeof(eapol),
        &parsed, &parsed_length));
    copy(incoming + 16U, bssid, 6U);

    incoming[1] |= 0x40U; /* Protected data must be CCMP-decoded first. */
    assert(!nexus_wifi_station_parse_eapol_frame(
        &station, incoming, 24U + 8U + sizeof(eapol),
        &parsed, &parsed_length));
}

static void associate_station(
    struct nexus_wifi_station *station, struct mock_radio *radio,
    enum nexus_wifi_security security) {
    static const uint8_t station_mac[6] =
        {0x02U,0xAAU,0xBBU,0xCCU,0xDDU,0xEEU};
    static const uint8_t bssid[6] =
        {0x00U,0x11U,0x22U,0x33U,0x44U,0x55U};
    uint8_t response[30];
    fixture(station, radio, security);
    assert(nexus_wifi_station_start(station));
    make_management_response(response, 0xB0U, station_mac, bssid);
    le16(response + 24U, 0U);
    le16(response + 26U, 2U);
    le16(response + 28U, 0U);
    assert(nexus_wifi_station_handle_management(
        station, response, sizeof(response)));
    make_management_response(response, 0x10U, station_mac, bssid);
    le16(response + 26U, 0U);
    le16(response + 28U, 9U);
    assert(nexus_wifi_station_handle_management(
        station, response, sizeof(response)));
}

static void test_open_ethernet_encapsulation_and_decapsulation(void) {
    static const uint8_t station_mac[6] =
        {0x02U,0xAAU,0xBBU,0xCCU,0xDDU,0xEEU};
    static const uint8_t bssid[6] =
        {0x00U,0x11U,0x22U,0x33U,0x44U,0x55U};
    static const uint8_t remote_mac[6] =
        {0x02U,0x66U,0x77U,0x88U,0x99U,0xAAU};
    struct mock_radio radio = {0};
    struct nexus_wifi_station station;
    associate_station(&station, &radio, NEXUS_WIFI_SECURITY_OPEN);

    uint8_t ethernet[60] = {0U};
    copy(ethernet, remote_mac, 6U);
    copy(ethernet + 6U, station_mac, 6U);
    ethernet[12] = 0x08U;
    ethernet[13] = 0x00U;
    for (size_t i = 14U; i < sizeof(ethernet); ++i)
        ethernet[i] = (uint8_t)i;

    uint8_t outgoing[NEXUS_WIFI_STATION_FRAME_MAX_BYTES];
    size_t outgoing_length = 0U;
    assert(nexus_wifi_station_build_ethernet_mpdu(
        &station, ethernet, sizeof(ethernet),
        outgoing, sizeof(outgoing), &outgoing_length));
    assert(outgoing[0] == 0x08U && outgoing[1] == 0x01U);
    assert(outgoing_length == 24U + 8U + sizeof(ethernet) - 14U);
    assert(outgoing[24] == 0xAAU && outgoing[29] == 0U);
    assert(outgoing[30] == 0x08U && outgoing[31] == 0x00U);

    uint8_t incoming[NEXUS_WIFI_STATION_FRAME_MAX_BYTES] = {0U};
    incoming[0] = 0x08U;
    incoming[1] = 0x02U;
    copy(incoming + 4U, station_mac, 6U);
    copy(incoming + 10U, bssid, 6U);
    copy(incoming + 16U, remote_mac, 6U);
    le16(incoming + 22U, 0x10U);
    copy(incoming + 24U, outgoing + 24U, outgoing_length - 24U);

    uint8_t received[128];
    size_t received_length = 0U;
    assert(nexus_wifi_station_parse_ethernet_mpdu(
        &station, incoming, outgoing_length,
        received, sizeof(received), &received_length));
    assert(received_length == sizeof(ethernet));
    assert(received[12] == 0x08U && received[13] == 0x00U);
    for (size_t i = 14U; i < received_length; ++i)
        assert(received[i] == ethernet[i]);
    assert(!nexus_wifi_station_parse_ethernet_mpdu(
        &station, incoming, outgoing_length,
        received, 8U, &received_length));
}

static void test_wpa2_ccmp_ethernet_data_and_replay_protection(void) {
    static const uint8_t station_mac[6] =
        {0x02U,0xAAU,0xBBU,0xCCU,0xDDU,0xEEU};
    static const uint8_t bssid[6] =
        {0x00U,0x11U,0x22U,0x33U,0x44U,0x55U};
    static const uint8_t remote_mac[6] =
        {0x02U,0x66U,0x77U,0x88U,0x99U,0xAAU};
    static const uint8_t broadcast_mac[6] =
        {0xFFU,0xFFU,0xFFU,0xFFU,0xFFU,0xFFU};
    struct mock_radio radio = {0};
    struct nexus_wifi_station station;
    associate_station(&station, &radio, NEXUS_WIFI_SECURITY_WPA2_PSK);

    uint8_t pairwise_tk[16], group_tk[16];
    for (size_t i = 0U; i < sizeof(pairwise_tk); ++i) {
        pairwise_tk[i] = (uint8_t)(0x10U + i);
        group_tk[i] = (uint8_t)(0xA0U + i);
    }
    assert(nexus_wifi_station_install_ccmp128_keys(
        &station, pairwise_tk, group_tk, 1U));
    assert(nexus_wifi_station_report_wpa2_complete(&station));

    uint8_t ethernet[60] = {0U};
    copy(ethernet, remote_mac, 6U);
    copy(ethernet + 6U, station_mac, 6U);
    ethernet[12] = 0x08U;
    ethernet[13] = 0x00U;
    for (size_t i = 14U; i < sizeof(ethernet); ++i)
        ethernet[i] = (uint8_t)(0x30U + i);

    uint8_t outgoing[NEXUS_WIFI_STATION_FRAME_MAX_BYTES];
    size_t outgoing_length = 0U;
    assert(nexus_wifi_station_build_ethernet_mpdu(
        &station, ethernet, sizeof(ethernet),
        outgoing, sizeof(outgoing), &outgoing_length));
    assert((outgoing[1] & 0x40U) != 0U); /* Protected bit. */
    uint8_t key_id = 0U;
    uint64_t packet_number = 0U;
    assert(nexus_wpa2_ccmp_header_decode(
        outgoing + NEXUS_WIFI_STATION_MAC_HEADER_BYTES,
        &key_id, &packet_number));
    assert(key_id == 0U && packet_number == 1U);

    /* Build one authenticated AP-to-STA unicast MPDU. */
    uint8_t incoming_header[24] = {0U};
    incoming_header[0] = 0x08U;
    incoming_header[1] = 0x42U; /* From-DS + Protected. */
    copy(incoming_header + 4U, station_mac, 6U);
    copy(incoming_header + 10U, bssid, 6U);
    copy(incoming_header + 16U, remote_mac, 6U);
    le16(incoming_header + 22U, 0x20U);
    uint8_t plaintext[64] = {
        0xAAU,0xAAU,0x03U,0U,0U,0U,0x08U,0U
    };
    copy(plaintext + 8U, ethernet + 14U, sizeof(ethernet) - 14U);
    uint8_t protected_frame[NEXUS_WIFI_STATION_FRAME_MAX_BYTES];
    size_t protected_length = 0U;
    assert(nexus_wpa2_ccmp_protect_frame(
        pairwise_tk, 0U, 7U, incoming_header, sizeof(incoming_header),
        plaintext, 8U + sizeof(ethernet) - 14U,
        protected_frame, sizeof(protected_frame), &protected_length));

    uint8_t received[128];
    size_t received_length = 0U;
    assert(nexus_wifi_station_parse_ethernet_mpdu(
        &station, protected_frame, protected_length,
        received, sizeof(received), &received_length));
    assert(received_length == sizeof(ethernet));
    assert(received[12] == 0x08U && received[13] == 0x00U);
    for (size_t i = 14U; i < received_length; ++i)
        assert(received[i] == ethernet[i]);
    assert(!nexus_wifi_station_parse_ethernet_mpdu(
        &station, protected_frame, protected_length,
        received, sizeof(received), &received_length)); /* Replay. */

    /*
     * Station-originated broadcast traffic must use GTK and its negotiated
     * key ID, not the pairwise TK. Decode it with the GTK to verify both.
     */
    copy(ethernet, broadcast_mac, 6U);
    assert(nexus_wifi_station_build_ethernet_mpdu(
        &station, ethernet, sizeof(ethernet),
        outgoing, sizeof(outgoing), &outgoing_length));
    assert(nexus_wpa2_ccmp_header_decode(
        outgoing + NEXUS_WIFI_STATION_MAC_HEADER_BYTES,
        &key_id, &packet_number));
    assert(key_id == 1U && packet_number == 2U);
    struct nexus_wpa2_ccmp_replay_state transmit_group_replay = {0};
    uint8_t decoded[NEXUS_WIFI_STATION_FRAME_MAX_BYTES];
    size_t decoded_length = 0U;
    assert(nexus_wpa2_ccmp_unprotect_frame(
        group_tk, 1U, &transmit_group_replay,
        outgoing, outgoing_length, NEXUS_WIFI_STATION_MAC_HEADER_BYTES,
        decoded, sizeof(decoded), &decoded_length));
    assert(decoded_length == NEXUS_WIFI_STATION_MAC_HEADER_BYTES +
           8U + sizeof(ethernet) - 14U);
    assert(decoded[24] == 0xAAU && decoded[29] == 0U);
    assert(decoded[30] == 0x08U && decoded[31] == 0x00U);

    /* Station-originated multicast uses the GTK as well as broadcast. */
    const uint8_t multicast_mac[6] = {0x01U,0x00U,0x5EU,0x00U,0x00U,0x01U};
    copy(ethernet, multicast_mac, 6U);
    assert(nexus_wifi_station_build_ethernet_mpdu(
        &station, ethernet, sizeof(ethernet),
        outgoing, sizeof(outgoing), &outgoing_length));
    assert(nexus_wpa2_ccmp_header_decode(
        outgoing + NEXUS_WIFI_STATION_MAC_HEADER_BYTES,
        &key_id, &packet_number));
    assert(key_id == 1U && packet_number == 3U);
    assert(nexus_wpa2_ccmp_unprotect_frame(
        group_tk, 1U, &transmit_group_replay,
        outgoing, outgoing_length, NEXUS_WIFI_STATION_MAC_HEADER_BYTES,
        decoded, sizeof(decoded), &decoded_length));

    /* AP group traffic uses the negotiated GTK and GTK key ID. */
    copy(incoming_header + 4U, broadcast_mac, 6U);
    assert(nexus_wpa2_ccmp_protect_frame(
        group_tk, 1U, 3U, incoming_header, sizeof(incoming_header),
        plaintext, 8U + sizeof(ethernet) - 14U,
        protected_frame, sizeof(protected_frame), &protected_length));
    assert(nexus_wifi_station_parse_ethernet_mpdu(
        &station, protected_frame, protected_length,
        received, sizeof(received), &received_length));
    assert(received_length == sizeof(ethernet));
    for (size_t i = 14U; i < received_length; ++i)
        assert(received[i] == ethernet[i]);
    assert(!nexus_wifi_station_parse_ethernet_mpdu(
        &station, protected_frame, protected_length,
        received, sizeof(received), &received_length)); /* Group replay. */

    /* A failed MIC must not consume a group replay-window packet number. */
    assert(nexus_wpa2_ccmp_protect_frame(
        group_tk, 1U, 4U, incoming_header, sizeof(incoming_header),
        plaintext, 8U + sizeof(ethernet) - 14U,
        protected_frame, sizeof(protected_frame), &protected_length));
    protected_frame[protected_length - 1U] ^= 0x80U;
    assert(!nexus_wifi_station_parse_ethernet_mpdu(
        &station, protected_frame, protected_length,
        received, sizeof(received), &received_length));
    assert(nexus_wpa2_ccmp_protect_frame(
        group_tk, 1U, 4U, incoming_header, sizeof(incoming_header),
        plaintext, 8U + sizeof(ethernet) - 14U,
        protected_frame, sizeof(protected_frame), &protected_length));
    assert(nexus_wifi_station_parse_ethernet_mpdu(
        &station, protected_frame, protected_length,
        received, sizeof(received), &received_length));
}

static void test_fragmented_from_ds_data_is_rejected(void) {
    static const uint8_t station_mac[6] =
        {0x02U,0xAAU,0xBBU,0xCCU,0xDDU,0xEEU};
    static const uint8_t bssid[6] =
        {0x00U,0x11U,0x22U,0x33U,0x44U,0x55U};
    static const uint8_t remote_mac[6] =
        {0x02U,0x66U,0x77U,0x88U,0x99U,0xAAU};
    struct mock_radio radio = {0};
    struct nexus_wifi_station station;
    associate_station(&station, &radio, NEXUS_WIFI_SECURITY_OPEN);

    uint8_t frame[40] = {0U};
    frame[0] = 0x08U;
    frame[1] = 0x06U; /* From-DS + More Fragments. */
    copy(frame + 4U, station_mac, 6U);
    copy(frame + 10U, bssid, 6U);
    copy(frame + 16U, remote_mac, 6U);
    uint8_t ethernet[64];
    size_t ethernet_length = 0U;
    assert(!nexus_wifi_station_parse_ethernet_mpdu(
        &station, frame, 40U, ethernet, sizeof(ethernet), &ethernet_length));

    frame[1] = 0x02U;
    le16(frame + 22U, 1U); /* Fragment number != 0. */
    assert(!nexus_wifi_station_parse_ethernet_mpdu(
        &station, frame, 40U, ethernet, sizeof(ethernet), &ethernet_length));
}

static void test_invalid_frames_and_security_modes_fail_closed(void) {
    struct mock_radio radio = {0};
    struct nexus_wifi_station station;
    fixture(&station, &radio, NEXUS_WIFI_SECURITY_OPEN);
    assert(nexus_wifi_station_start(&station));
    const uint8_t station_mac[6] =
        {0x02U,0xAAU,0xBBU,0xCCU,0xDDU,0xEEU};
    const uint8_t bssid[6] =
        {0x00U,0x11U,0x22U,0x33U,0x44U,0x55U};
    uint8_t response[30];
    make_management_response(response, 0xB0U, station_mac, bssid);
    le16(response + 24U, 1U); /* Shared-key authentication is not supported. */
    le16(response + 26U, 2U);
    le16(response + 28U, 0U);
    assert(!nexus_wifi_station_handle_management(
        &station, response, sizeof(response)));

    fixture(&station, &radio, NEXUS_WIFI_SECURITY_OPEN);
    radio.fail_transmit = true;
    assert(!nexus_wifi_station_start(&station));
    assert(station.state == NEXUS_WIFI_STATION_FAILED);

    struct nexus_wifi_network unsupported_network = station.network;
    unsupported_network.security = NEXUS_WIFI_SECURITY_WPA3_SAE;
    struct nexus_wifi_station unsupported_station;
    const struct nexus_wifi_station_ops ops = {
        .send_management = send_management
    };
    assert(!nexus_wifi_station_init(
        &unsupported_station, station_mac, &unsupported_network,
        &ops, &radio));
}

int main(void) {
    test_open_auth_and_assoc_exchange();
    test_wpa2_assoc_has_rsn_and_waits_for_four_way_handshake();
    test_japan_channel_14_uses_legacy_80211b_rates();
    test_eapol_data_encapsulation_and_receive();
    test_open_ethernet_encapsulation_and_decapsulation();
    test_wpa2_ccmp_ethernet_data_and_replay_protection();
    test_fragmented_from_ds_data_is_rejected();
    test_invalid_frames_and_security_modes_fail_closed();
    return 0;
}
