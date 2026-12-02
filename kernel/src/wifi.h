#ifndef NEXUS_WIFI_H
#define NEXUS_WIFI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "wifi_channel.h"

#define NEXUS_WIFI_MAX_SCAN_RESULTS 32U
#define NEXUS_WIFI_SSID_MAX 32U
#define NEXUS_WIFI_PASSPHRASE_MAX 63U

enum nexus_wifi_security {
    NEXUS_WIFI_SECURITY_OPEN = 0,
    NEXUS_WIFI_SECURITY_WPA2_PSK,
    NEXUS_WIFI_SECURITY_WPA3_SAE
};

enum nexus_wifi_band {
    NEXUS_WIFI_BAND_UNKNOWN = 0,
    NEXUS_WIFI_BAND_2GHZ,
    NEXUS_WIFI_BAND_5GHZ
};

enum nexus_wifi_state {
    NEXUS_WIFI_UNAVAILABLE = 0,
    NEXUS_WIFI_READY,
    NEXUS_WIFI_SCANNING,
    NEXUS_WIFI_CONNECTING,
    NEXUS_WIFI_CONNECTED,
    NEXUS_WIFI_FAILED
};

struct nexus_wifi_network {
    uint8_t ssid[NEXUS_WIFI_SSID_MAX];
    uint8_t ssid_length;
    uint8_t bssid[6];
    uint8_t channel;
    enum nexus_wifi_band band;
    uint16_t frequency_mhz;
    int8_t signal_dbm;
    enum nexus_wifi_security security;
};

struct nexus_wifi_driver_ops {
    bool (*start)(void *context);
    bool (*scan)(void *context);
    /*
     * connect is called synchronously. passphrase is NULL for an open network
     * and otherwise remains valid only for the duration of this callback.
     * A driver must derive the PMK or make a bounded secure copy before return;
     * it must never retain the caller's pointer.
     */
    bool (*connect)(void *context, const struct nexus_wifi_network *network,
                    const char *passphrase);
    void (*disconnect)(void *context);
    void (*poll)(void *context);
    /*
     * Optional channel/band-scoped scan. UNKNOWN requests a full-band scan.
     * For 2.4 GHz, the driver must query wifi_get_24ghz_channel_plan() and
     * honor that channel list and its passive/legacy restrictions.
     */
    bool (*scan_band)(void *context, enum nexus_wifi_band band);
};

/* The hardware driver owns radio operations; this layer validates requests
 * and reports only state/results explicitly supplied by that driver. Driver
 * callbacks may report scan/connection completion synchronously before the
 * callback returns; the manager preserves those state transitions.
 */
bool wifi_register_driver(const struct nexus_wifi_driver_ops *ops,
                          void *context);
bool wifi_start(void);
bool wifi_scan(void);
/* A band-targeted scan requires an explicit scan_band-capable radio driver. */
bool wifi_scan_band(enum nexus_wifi_band band);
bool wifi_band_scan_available(void);
/* 2.4 GHz scanning and joining stay disabled until an explicit domain is set. */
bool wifi_set_regulatory_domain(enum nexus_wifi_regulatory_domain domain);
enum nexus_wifi_regulatory_domain wifi_get_regulatory_domain(void);
bool wifi_get_24ghz_channel_plan(struct nexus_wifi_channel *channels,
                                 size_t capacity, size_t *count);
bool wifi_publish_scan_results(const struct nexus_wifi_network *results,
                               size_t count);
size_t wifi_scan_result_count(void);
bool wifi_scan_result_at(size_t index, struct nexus_wifi_network *result);
bool wifi_connect(const struct nexus_wifi_network *network,
                  const char *passphrase);
void wifi_report_connected(void);
void wifi_report_disconnected(void);
void wifi_report_failure(void);
void wifi_disconnect(void);
void wifi_poll(void);
enum nexus_wifi_state wifi_get_state(void);
bool wifi_available(void);

#endif
