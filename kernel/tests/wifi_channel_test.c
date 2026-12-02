#include "wifi_channel.h"

#include <assert.h>
#include <stddef.h>
#include <stdint.h>

static void test_fcc_channel_plan(void) {
    struct nexus_wifi_channel channels[NEXUS_WIFI_24GHZ_MAX_CHANNELS] = {0};
    size_t count = 99U;
    assert(nexus_wifi_24ghz_channel_plan(
        NEXUS_WIFI_REGDOMAIN_FCC, channels,
        NEXUS_WIFI_24GHZ_MAX_CHANNELS, &count));
    assert(count == 11U);
    assert(channels[0].number == 1U);
    assert(channels[0].frequency_mhz == 2412U);
    assert(channels[5].number == 6U);
    assert(channels[5].frequency_mhz == 2437U);
    assert(channels[10].number == 11U);
    assert(channels[10].frequency_mhz == 2462U);
    for (size_t i = 0U; i < count; ++i) {
        assert(!channels[i].passive_only);
        assert(!channels[i].legacy_80211b_only);
    }
}

static void test_etsi_and_japan_channel_plans(void) {
    struct nexus_wifi_channel channels[NEXUS_WIFI_24GHZ_MAX_CHANNELS] = {0};
    size_t count = 0U;
    assert(nexus_wifi_24ghz_channel_plan(
        NEXUS_WIFI_REGDOMAIN_ETSI, channels,
        NEXUS_WIFI_24GHZ_MAX_CHANNELS, &count));
    assert(count == 13U);
    assert(channels[11].number == 12U);
    assert(channels[11].frequency_mhz == 2467U);
    assert(channels[12].number == 13U);
    assert(channels[12].frequency_mhz == 2472U);

    assert(nexus_wifi_24ghz_channel_plan(
        NEXUS_WIFI_REGDOMAIN_JAPAN, channels,
        NEXUS_WIFI_24GHZ_MAX_CHANNELS, &count));
    assert(count == 14U);
    assert(channels[13].number == 14U);
    assert(channels[13].frequency_mhz == 2484U);
    assert(!channels[13].passive_only);
    assert(channels[13].legacy_80211b_only);
}

static void test_unknown_domain_and_small_buffers_fail_closed(void) {
    struct nexus_wifi_channel channels[NEXUS_WIFI_24GHZ_MAX_CHANNELS] = {0};
    struct nexus_wifi_channel before[NEXUS_WIFI_24GHZ_MAX_CHANNELS] = {0};
    size_t count = 77U;
    assert(!nexus_wifi_24ghz_channel_plan(
        NEXUS_WIFI_REGDOMAIN_UNKNOWN, channels,
        NEXUS_WIFI_24GHZ_MAX_CHANNELS, &count));
    assert(count == 0U);

    assert(!nexus_wifi_24ghz_channel_plan(
        NEXUS_WIFI_REGDOMAIN_ETSI, channels, 12U, &count));
    assert(count == 0U);
    for (size_t i = 0U; i < NEXUS_WIFI_24GHZ_MAX_CHANNELS; ++i) {
        assert(channels[i].number == before[i].number);
        assert(channels[i].frequency_mhz == before[i].frequency_mhz);
    }
    assert(!nexus_wifi_24ghz_channel_plan(
        NEXUS_WIFI_REGDOMAIN_FCC, NULL, 0U, &count));
    assert(!nexus_wifi_24ghz_channel_plan(
        NEXUS_WIFI_REGDOMAIN_FCC, channels, 11U, NULL));
}

static void test_channel_lookup(void) {
    struct nexus_wifi_channel channel = {0};
    assert(nexus_wifi_24ghz_channel_lookup(
        NEXUS_WIFI_REGDOMAIN_FCC, 11U, &channel));
    assert(channel.frequency_mhz == 2462U);
    assert(nexus_wifi_24ghz_channel_lookup(
        NEXUS_WIFI_REGDOMAIN_JAPAN, 14U, &channel));
    assert(channel.frequency_mhz == 2484U);
    assert(!channel.passive_only && channel.legacy_80211b_only);
    assert(!nexus_wifi_24ghz_channel_lookup(
        NEXUS_WIFI_REGDOMAIN_FCC, 12U, &channel));
    assert(!nexus_wifi_24ghz_channel_lookup(
        NEXUS_WIFI_REGDOMAIN_UNKNOWN, 1U, &channel));
    assert(!nexus_wifi_24ghz_channel_lookup(
        NEXUS_WIFI_REGDOMAIN_JAPAN, 0U, &channel));
    assert(!nexus_wifi_24ghz_channel_lookup(
        NEXUS_WIFI_REGDOMAIN_JAPAN, 14U, NULL));
}

int main(void) {
    test_fcc_channel_plan();
    test_etsi_and_japan_channel_plans();
    test_unknown_domain_and_small_buffers_fail_closed();
    test_channel_lookup();
    return 0;
}
