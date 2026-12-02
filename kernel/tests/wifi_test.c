#include "wifi.h"

#include <assert.h>
#include <stddef.h>
#include <stdint.h>

struct mock_driver {
    unsigned starts, scans, band_scans, connects, disconnects, polls;
    bool fail_scan;
    bool fail_band_scan;
    bool fail_connect;
    bool publish_scan_inline;
    bool connect_inline;
    enum nexus_wifi_band last_scan_band;
    struct nexus_wifi_network inline_network;
};

static bool mock_start(void *context) {
    ((struct mock_driver *)context)->starts++;
    return true;
}
static bool mock_scan(void *context) {
    struct mock_driver *m = context;
    m->scans++;
    if (m->fail_scan) return false;
    if (m->publish_scan_inline)
        return wifi_publish_scan_results(&m->inline_network, 1U);
    return true;
}
static bool mock_scan_band(void *context, enum nexus_wifi_band band) {
    struct mock_driver *m = context;
    m->band_scans++;
    m->last_scan_band = band;
    return !m->fail_band_scan;
}
static bool mock_connect(void *context, const struct nexus_wifi_network *n,
                         const char *passphrase) {
    struct mock_driver *m = context;
    (void)n;
    (void)passphrase;
    m->connects++;
    if (m->fail_connect) return false;
    if (m->connect_inline) wifi_report_connected();
    return true;
}
static void mock_disconnect(void *context) {
    ((struct mock_driver *)context)->disconnects++;
}
static void mock_poll(void *context) {
    ((struct mock_driver *)context)->polls++;
}

int main(void) {
    struct mock_driver mock = {0};
    const struct nexus_wifi_driver_ops ops = {
        .start = mock_start,
        .scan = mock_scan,
        .connect = mock_connect,
        .disconnect = mock_disconnect,
        .poll = mock_poll,
        .scan_band = mock_scan_band
    };
    assert(!wifi_available());
    assert(wifi_get_state() == NEXUS_WIFI_UNAVAILABLE);
    assert(!wifi_scan());
    assert(!wifi_scan_band(NEXUS_WIFI_BAND_2GHZ));
    assert(!wifi_band_scan_available());
    assert(wifi_register_driver(&ops, &mock));
    assert(!wifi_register_driver(&ops, &mock));
    assert(wifi_available());
    assert(wifi_band_scan_available());
    assert(wifi_get_state() == NEXUS_WIFI_READY);
    assert(wifi_get_regulatory_domain() == NEXUS_WIFI_REGDOMAIN_UNKNOWN);
    assert(!wifi_scan());
    struct nexus_wifi_channel channels[NEXUS_WIFI_24GHZ_MAX_CHANNELS];
    size_t channel_count = 0U;
    assert(!wifi_get_24ghz_channel_plan(
        channels, NEXUS_WIFI_24GHZ_MAX_CHANNELS, &channel_count));
    assert(channel_count == 0U);
    assert(!wifi_scan_band(NEXUS_WIFI_BAND_2GHZ));
    assert(!wifi_set_regulatory_domain((enum nexus_wifi_regulatory_domain)-1));
    assert(wifi_set_regulatory_domain(NEXUS_WIFI_REGDOMAIN_FCC));
    assert(wifi_get_regulatory_domain() == NEXUS_WIFI_REGDOMAIN_FCC);
    assert(wifi_get_24ghz_channel_plan(
        channels, NEXUS_WIFI_24GHZ_MAX_CHANNELS, &channel_count));
    assert(channel_count == 11U && channels[10].number == 11U);
    assert(wifi_start());
    assert(mock.starts == 1U);

    /* A channel-scoped scan is routed to the driver with the selected band. */
    assert(wifi_scan_band(NEXUS_WIFI_BAND_2GHZ));
    assert(mock.band_scans == 1U);
    assert(mock.last_scan_band == NEXUS_WIFI_BAND_2GHZ);
    assert(wifi_get_state() == NEXUS_WIFI_SCANNING);
    assert(!wifi_set_regulatory_domain(NEXUS_WIFI_REGDOMAIN_ETSI));
    assert(!wifi_scan());
    assert(!wifi_scan_band(NEXUS_WIFI_BAND_UNKNOWN));
    struct nexus_wifi_network two_ghz = {0};
    two_ghz.ssid[0] = '2';
    two_ghz.ssid_length = 1U;
    two_ghz.channel = 6U;
    two_ghz.band = NEXUS_WIFI_BAND_2GHZ;
    two_ghz.frequency_mhz = 2437U;
    two_ghz.signal_dbm = -42;
    two_ghz.security = NEXUS_WIFI_SECURITY_WPA2_PSK;
    assert(!wifi_publish_scan_results(NULL, 1U));
    struct nexus_wifi_network wrong_band = two_ghz;
    wrong_band.band = NEXUS_WIFI_BAND_5GHZ;
    assert(!wifi_publish_scan_results(&wrong_band, 1U));
    assert(wifi_get_state() == NEXUS_WIFI_SCANNING);
    assert(wifi_publish_scan_results(&two_ghz, 1U));
    assert(wifi_get_state() == NEXUS_WIFI_READY);
    assert(wifi_scan_result_count() == 1U);
    assert(wifi_set_regulatory_domain(NEXUS_WIFI_REGDOMAIN_ETSI));
    assert(wifi_get_regulatory_domain() == NEXUS_WIFI_REGDOMAIN_ETSI);
    assert(wifi_scan_result_count() == 0U);
    assert(wifi_get_24ghz_channel_plan(
        channels, NEXUS_WIFI_24GHZ_MAX_CHANNELS, &channel_count));
    assert(channel_count == 13U && channels[12].number == 13U);

    assert(wifi_scan_band(NEXUS_WIFI_BAND_5GHZ));
    assert(mock.last_scan_band == NEXUS_WIFI_BAND_5GHZ);
    struct nexus_wifi_network five_ghz = {0};
    five_ghz.ssid[0] = '5';
    five_ghz.ssid_length = 1U;
    five_ghz.channel = 36U;
    five_ghz.band = NEXUS_WIFI_BAND_5GHZ;
    five_ghz.frequency_mhz = 5180U;
    five_ghz.security = NEXUS_WIFI_SECURITY_WPA2_PSK;
    assert(!wifi_publish_scan_results(&two_ghz, 1U));
    assert(wifi_publish_scan_results(&five_ghz, 1U));
    mock.fail_band_scan = true;
    assert(!wifi_scan_band(NEXUS_WIFI_BAND_2GHZ));
    assert(wifi_get_state() == NEXUS_WIFI_FAILED);
    mock.fail_band_scan = false;

    assert(wifi_set_regulatory_domain(NEXUS_WIFI_REGDOMAIN_FCC));
    assert(wifi_scan());
    assert(wifi_get_state() == NEXUS_WIFI_SCANNING);
    assert(!wifi_scan());

    struct nexus_wifi_network networks[2] = {0};
    networks[0].ssid[0] = 'N'; networks[0].ssid[1] = 'X';
    networks[0].ssid_length = 2U;
    networks[0].channel = 6U;
    networks[0].band = NEXUS_WIFI_BAND_2GHZ;
    networks[0].frequency_mhz = 2437U;
    networks[0].signal_dbm = -48;
    networks[0].security = NEXUS_WIFI_SECURITY_WPA2_PSK;
    networks[1].ssid[0] = 'O';
    networks[1].ssid_length = 1U;
    networks[1].channel = 1U;
    networks[1].band = NEXUS_WIFI_BAND_2GHZ;
    networks[1].frequency_mhz = 2412U;
    networks[1].security = NEXUS_WIFI_SECURITY_OPEN;
    assert(wifi_publish_scan_results(networks, 2U));
    assert(wifi_get_state() == NEXUS_WIFI_READY);
    assert(wifi_scan_result_count() == 2U);
    struct nexus_wifi_network copied = {0};
    assert(wifi_scan_result_at(0U, &copied));
    assert(copied.ssid_length == 2U && copied.channel == 6U);
    assert(!wifi_scan_result_at(2U, &copied));

    struct nexus_wifi_network unknown_band = networks[0];
    unknown_band.band = NEXUS_WIFI_BAND_UNKNOWN;
    assert(!wifi_connect(&unknown_band, "correcthorsebattery"));
    assert(!wifi_connect(&networks[0], NULL));
    assert(!wifi_connect(&networks[0], "short"));
    assert(!wifi_connect(&networks[1], "not-empty"));
    networks[1].security = NEXUS_WIFI_SECURITY_WPA3_SAE;
    assert(wifi_connect(&networks[1], "s"));
    assert(wifi_get_state() == NEXUS_WIFI_CONNECTING);
    wifi_report_disconnected();
    assert(wifi_connect(&networks[0], "correcthorsebattery"));
    assert(wifi_get_state() == NEXUS_WIFI_CONNECTING);
    wifi_report_connected();
    assert(wifi_get_state() == NEXUS_WIFI_CONNECTED);
    assert(!wifi_set_regulatory_domain(NEXUS_WIFI_REGDOMAIN_ETSI));
    wifi_disconnect();
    assert(mock.disconnects == 1U);
    assert(wifi_get_state() == NEXUS_WIFI_READY);

    /* A driver may publish a completed scan synchronously from scan(). */
    struct nexus_wifi_network open_network = networks[1];
    open_network.security = NEXUS_WIFI_SECURITY_OPEN;
    mock.inline_network = open_network;
    mock.publish_scan_inline = true;
    assert(wifi_scan());
    assert(wifi_get_state() == NEXUS_WIFI_READY);
    assert(wifi_scan_result_count() == 1U);
    assert(wifi_scan_result_at(0U, &copied));
    assert(copied.ssid[0] == 'O');
    mock.publish_scan_inline = false;

    /* Likewise, connect() may report CONNECTED before returning. */
    mock.connect_inline = true;
    assert(wifi_connect(&open_network, NULL));
    assert(wifi_get_state() == NEXUS_WIFI_CONNECTED);
    mock.connect_inline = false;
    wifi_disconnect();

    assert(wifi_scan());
    struct nexus_wifi_network invalid = {0};
    invalid.ssid_length = 1U;
    assert(!wifi_publish_scan_results(&invalid, 1U));
    invalid.channel = 6U;
    invalid.band = NEXUS_WIFI_BAND_2GHZ;
    invalid.frequency_mhz = 2400U;
    assert(!wifi_publish_scan_results(&invalid, 1U));
    invalid.frequency_mhz = 2467U;
    invalid.band = NEXUS_WIFI_BAND_2GHZ;
    invalid.channel = 12U; /* FCC plan does not allow channel 12. */
    assert(!wifi_publish_scan_results(&invalid, 1U));
    invalid.frequency_mhz = 2437U;
    invalid.channel = 6U;
    invalid.band = (enum nexus_wifi_band)-1;
    assert(!wifi_publish_scan_results(&invalid, 1U));
    invalid.band = NEXUS_WIFI_BAND_2GHZ;
    invalid.security = (enum nexus_wifi_security)-1;
    assert(!wifi_publish_scan_results(&invalid, 1U));
    wifi_report_failure();
    assert(wifi_get_state() == NEXUS_WIFI_FAILED);
    wifi_poll();
    assert(mock.polls == 1U);
    assert(wifi_set_regulatory_domain(NEXUS_WIFI_REGDOMAIN_UNKNOWN));
    assert(!wifi_scan_band(NEXUS_WIFI_BAND_2GHZ));
    assert(wifi_set_regulatory_domain(NEXUS_WIFI_REGDOMAIN_FCC));
    return 0;
}
