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
    /* The driver calls this only after the separate WPA2 M1-M4 engine passes. */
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
    const uint8_t pae[6] = {1U,0x80U,0xC2U,0U,0U,3U};
    copy(incoming + 16U, pae, 6U);
    copy(incoming + 24U, mpdu + 24U, mpdu_length - 24U);
    const uint8_t *parsed = NULL;
    size_t parsed_length = 0U;
    assert(nexus_wifi_station_parse_eapol_frame(
        &station, incoming, 24U + 8U + sizeof(eapol),
        &parsed, &parsed_length));
    assert(parsed_length == sizeof(eapol));
    for (size_t i = 0U; i < parsed_length; ++i) assert(parsed[i] == eapol[i]);

    incoming[1] |= 0x40U; /* Protected data must be CCMP-decoded first. */
    assert(!nexus_wifi_station_parse_eapol_frame(
        &station, incoming, 24U + 8U + sizeof(eapol),
        &parsed, &parsed_length));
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
    test_invalid_frames_and_security_modes_fail_closed();
    return 0;
}
