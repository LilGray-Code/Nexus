#include "wifi.h"

#include <stddef.h>
#include <stdint.h>

static const struct nexus_wifi_driver_ops *driver_ops;
static void *driver_context;
static enum nexus_wifi_state state = NEXUS_WIFI_UNAVAILABLE;
static enum nexus_wifi_band requested_scan_band = NEXUS_WIFI_BAND_UNKNOWN;
static struct nexus_wifi_network scan_results[NEXUS_WIFI_MAX_SCAN_RESULTS];
static size_t scan_count;

static bool valid_network(const struct nexus_wifi_network *network) {
    if (network == NULL || network->ssid_length == 0U ||
        network->ssid_length > NEXUS_WIFI_SSID_MAX ||
        network->channel == 0U ||
        network->security < NEXUS_WIFI_SECURITY_OPEN ||
        network->security > NEXUS_WIFI_SECURITY_WPA3_SAE ||
        network->band < NEXUS_WIFI_BAND_UNKNOWN ||
        network->band > NEXUS_WIFI_BAND_5GHZ) return false;

    if (network->band == NEXUS_WIFI_BAND_2GHZ) {
        if (network->channel > 14U) return false;
        const uint16_t expected_frequency = network->channel == 14U
            ? 2484U
            : (uint16_t)(2407U + 5U * (uint16_t)network->channel);
        if (network->frequency_mhz != 0U &&
            network->frequency_mhz != expected_frequency) return false;
    }
    return true;
}

bool wifi_register_driver(const struct nexus_wifi_driver_ops *ops,
                          void *context) {
    if (driver_ops != NULL || ops == NULL || ops->start == NULL ||
        (ops->scan == NULL && ops->scan_band == NULL) ||
        ops->connect == NULL || ops->disconnect == NULL ||
        ops->poll == NULL) return false;
    driver_ops = ops;
    driver_context = context;
    state = NEXUS_WIFI_READY;
    requested_scan_band = NEXUS_WIFI_BAND_UNKNOWN;
    scan_count = 0U;
    return true;
}

bool wifi_start(void) {
    if (driver_ops == NULL) return false;
    if (!driver_ops->start(driver_context)) {
        state = NEXUS_WIFI_FAILED;
        return false;
    }
    state = NEXUS_WIFI_READY;
    requested_scan_band = NEXUS_WIFI_BAND_UNKNOWN;
    return true;
}

static bool begin_scan(enum nexus_wifi_band band, bool band_specific) {
    if (driver_ops == NULL || state == NEXUS_WIFI_UNAVAILABLE ||
        state == NEXUS_WIFI_SCANNING || state == NEXUS_WIFI_CONNECTING)
        return false;
    if (band_specific &&
        (band != NEXUS_WIFI_BAND_2GHZ &&
         band != NEXUS_WIFI_BAND_5GHZ)) return false;
    if (band_specific && driver_ops->scan_band == NULL) return false;
    if (!band_specific && driver_ops->scan == NULL &&
        driver_ops->scan_band == NULL) return false;

    scan_count = 0U;
    requested_scan_band = band_specific ? band : NEXUS_WIFI_BAND_UNKNOWN;
    /* Publish SCANNING before a callback that may finish synchronously. */
    state = NEXUS_WIFI_SCANNING;
    const bool accepted = band_specific
        ? driver_ops->scan_band(driver_context, band)
        : (driver_ops->scan != NULL
            ? driver_ops->scan(driver_context)
            : driver_ops->scan_band(
                driver_context, NEXUS_WIFI_BAND_UNKNOWN));
    if (!accepted) {
        state = NEXUS_WIFI_FAILED;
        requested_scan_band = NEXUS_WIFI_BAND_UNKNOWN;
        return false;
    }
    return true;
}

bool wifi_scan(void) {
    return begin_scan(NEXUS_WIFI_BAND_UNKNOWN, false);
}

bool wifi_scan_band(enum nexus_wifi_band band) {
    return begin_scan(band, true);
}

bool wifi_band_scan_available(void) {
    return driver_ops != NULL && driver_ops->scan_band != NULL;
}

bool wifi_publish_scan_results(const struct nexus_wifi_network *results,
                               size_t count) {
    if (driver_ops == NULL || state != NEXUS_WIFI_SCANNING ||
        count > NEXUS_WIFI_MAX_SCAN_RESULTS ||
        (count != 0U && results == NULL)) return false;
    for (size_t i = 0U; i < count; ++i) {
        if (!valid_network(&results[i]) ||
            (requested_scan_band != NEXUS_WIFI_BAND_UNKNOWN &&
             results[i].band != requested_scan_band)) return false;
    }
    for (size_t i = 0U; i < count; ++i) scan_results[i] = results[i];
    scan_count = count;
    requested_scan_band = NEXUS_WIFI_BAND_UNKNOWN;
    state = NEXUS_WIFI_READY;
    return true;
}

size_t wifi_scan_result_count(void) { return scan_count; }

bool wifi_scan_result_at(size_t index, struct nexus_wifi_network *result) {
    if (result == NULL || index >= scan_count) return false;
    *result = scan_results[index];
    return true;
}

bool wifi_connect(const struct nexus_wifi_network *network,
                  const char *passphrase) {
    if (driver_ops == NULL || !valid_network(network) ||
        (state != NEXUS_WIFI_READY && state != NEXUS_WIFI_CONNECTED) ||
        (network->security == NEXUS_WIFI_SECURITY_OPEN &&
         passphrase != NULL && passphrase[0] != '\0')) return false;

    size_t passphrase_length = 0U;
    if (network->security != NEXUS_WIFI_SECURITY_OPEN) {
        if (passphrase == NULL) return false;
        while (passphrase_length <= NEXUS_WIFI_PASSPHRASE_MAX &&
               passphrase[passphrase_length] != '\0') ++passphrase_length;
        const size_t minimum_length =
            network->security == NEXUS_WIFI_SECURITY_WPA2_PSK ? 8U : 1U;
        if (passphrase_length < minimum_length ||
            passphrase_length > NEXUS_WIFI_PASSPHRASE_MAX) return false;
    }
    /* Preserve an inline CONNECTED callback made by the driver. */
    state = NEXUS_WIFI_CONNECTING;
    if (!driver_ops->connect(driver_context, network, passphrase)) {
        state = NEXUS_WIFI_FAILED;
        return false;
    }
    return true;
}

void wifi_report_connected(void) {
    if (driver_ops != NULL && state == NEXUS_WIFI_CONNECTING)
        state = NEXUS_WIFI_CONNECTED;
}

void wifi_report_disconnected(void) {
    if (driver_ops != NULL && state != NEXUS_WIFI_UNAVAILABLE)
        state = NEXUS_WIFI_READY;
}

void wifi_report_failure(void) {
    if (driver_ops != NULL) state = NEXUS_WIFI_FAILED;
}

void wifi_disconnect(void) {
    if (driver_ops == NULL) return;
    driver_ops->disconnect(driver_context);
    state = NEXUS_WIFI_READY;
    requested_scan_band = NEXUS_WIFI_BAND_UNKNOWN;
}

void wifi_poll(void) {
    if (driver_ops != NULL) driver_ops->poll(driver_context);
}

enum nexus_wifi_state wifi_get_state(void) { return state; }
bool wifi_available(void) { return driver_ops != NULL; }
