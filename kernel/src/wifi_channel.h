#ifndef NEXUS_WIFI_CHANNEL_H
#define NEXUS_WIFI_CHANNEL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NEXUS_WIFI_24GHZ_MAX_CHANNELS 14U

/*
 * The country/regulatory domain must come from an explicit platform policy.
 * UNKNOWN is intentionally not a selectable domain: drivers must not guess
 * which channels or transmit rules apply to the device's location.
 */
enum nexus_wifi_regulatory_domain {
    NEXUS_WIFI_REGDOMAIN_UNKNOWN = 0,
    NEXUS_WIFI_REGDOMAIN_FCC,
    NEXUS_WIFI_REGDOMAIN_ETSI,
    NEXUS_WIFI_REGDOMAIN_JAPAN
};

struct nexus_wifi_channel {
    uint8_t number;
    uint16_t frequency_mhz;
    bool passive_only;
    bool legacy_80211b_only;
};

/*
 * Build the conservative 2.4 GHz channel list for a known regulatory domain.
 * On failure, *count is set to zero and the output array is not modified.
 * Channel 14 is explicitly restricted to legacy 802.11b operation.
 *
 * This is a channel-policy helper, not a radio driver. The hardware driver
 * remains responsible for enforcing transmit power, bandwidth, DFS and any
 * additional country-specific rules before transmitting.
 */
bool nexus_wifi_24ghz_channel_plan(
    enum nexus_wifi_regulatory_domain domain,
    struct nexus_wifi_channel *channels,
    size_t capacity,
    size_t *count);

bool nexus_wifi_24ghz_channel_lookup(
    enum nexus_wifi_regulatory_domain domain,
    uint8_t channel,
    struct nexus_wifi_channel *result);

#endif
