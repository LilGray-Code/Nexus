#include "wifi_channel.h"

static size_t domain_channel_count(enum nexus_wifi_regulatory_domain domain) {
    switch (domain) {
        case NEXUS_WIFI_REGDOMAIN_FCC: return 11U;
        case NEXUS_WIFI_REGDOMAIN_ETSI: return 13U;
        case NEXUS_WIFI_REGDOMAIN_JAPAN: return 14U;
        case NEXUS_WIFI_REGDOMAIN_UNKNOWN:
        default: return 0U;
    }
}

static bool channel_for_domain(enum nexus_wifi_regulatory_domain domain,
                               uint8_t channel,
                               struct nexus_wifi_channel *result) {
    if (result == NULL || channel == 0U ||
        (size_t)channel > domain_channel_count(domain)) return false;

    const uint16_t frequency = channel == 14U
        ? 2484U
        : (uint16_t)(2407U + 5U * (uint16_t)channel);
    *result = (struct nexus_wifi_channel){
        .number = channel,
        .frequency_mhz = frequency,
        /* Japan permits channel 14 for legacy 802.11b transmissions. */
        .passive_only = false,
        .legacy_80211b_only = channel == 14U
    };
    return true;
}

bool nexus_wifi_24ghz_channel_plan(
    enum nexus_wifi_regulatory_domain domain,
    struct nexus_wifi_channel *channels,
    size_t capacity,
    size_t *count) {
    if (count == NULL) return false;
    *count = 0U;

    const size_t required = domain_channel_count(domain);
    if (required == 0U || channels == NULL || capacity < required)
        return false;

    for (size_t i = 0U; i < required; ++i) {
        if (!channel_for_domain(domain, (uint8_t)(i + 1U), &channels[i])) {
            *count = 0U;
            return false;
        }
    }
    *count = required;
    return true;
}

bool nexus_wifi_24ghz_channel_lookup(
    enum nexus_wifi_regulatory_domain domain,
    uint8_t channel,
    struct nexus_wifi_channel *result) {
    if (result == NULL) return false;
    return channel_for_domain(domain, channel, result);
}
