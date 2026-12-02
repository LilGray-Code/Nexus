#ifndef NEXUS_WIFI_STATION_H
#define NEXUS_WIFI_STATION_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "wifi.h"
#include "wpa2_ccmp.h"

#define NEXUS_WIFI_STATION_MAC_HEADER_BYTES 24U
#define NEXUS_WIFI_STATION_LLC_BYTES 8U
#define NEXUS_WIFI_STATION_EAPOL_MAX_BYTES 4096U
#define NEXUS_WIFI_STATION_ETHERNET_MAX_BYTES 2048U
#define NEXUS_WIFI_STATION_FRAME_MAX_BYTES \
    (NEXUS_WIFI_STATION_MAC_HEADER_BYTES + NEXUS_WIFI_STATION_LLC_BYTES + \
     NEXUS_WIFI_STATION_EAPOL_MAX_BYTES)

enum nexus_wifi_station_state {
    NEXUS_WIFI_STATION_IDLE = 0,
    NEXUS_WIFI_STATION_AUTHENTICATING,
    NEXUS_WIFI_STATION_ASSOCIATING,
    NEXUS_WIFI_STATION_ASSOCIATED,
    NEXUS_WIFI_STATION_CONNECTED,
    NEXUS_WIFI_STATION_FAILED
};

struct nexus_wifi_station_ops {
    /* Send one complete 802.11 management MPDU (without FCS). */
    bool (*send_management)(void *context,
                            const uint8_t *frame, size_t frame_length);
};

struct nexus_wifi_station {
    enum nexus_wifi_station_state state;
    struct nexus_wifi_network network;
    uint8_t station_mac[6];
    uint16_t association_id;
    uint16_t last_status_code;
    uint16_t transmit_sequence;
    bool ccmp_keys_installed;
    uint8_t pairwise_tk[16];
    uint8_t group_tk[16];
    uint8_t group_key_id;
    uint64_t next_packet_number;
    struct nexus_wpa2_ccmp_replay_state pairwise_replay;
    struct nexus_wpa2_ccmp_replay_state group_replay;
    struct nexus_wifi_station_ops ops;
    void *ops_context;
};

/*
 * Initialize a bounded infrastructure-mode station context. The initial
 * implementation supports open-system authentication and WPA2-Personal
 * CCMP-128 association. WPA3-SAE, enterprise 802.1X, PMF, roaming and
 * power-save negotiation are intentionally rejected.
 */
bool nexus_wifi_station_init(
    struct nexus_wifi_station *station,
    const uint8_t station_mac[6],
    const struct nexus_wifi_network *network,
    const struct nexus_wifi_station_ops *ops,
    void *ops_context);

/* Send an Open System authentication request to the selected BSSID. */
bool nexus_wifi_station_start(struct nexus_wifi_station *station);

/*
 * Consume an Open System authentication response or association response.
 * A successful WPA2 association ends in ASSOCIATED and must not be reported
 * as CONNECTED until the WPA2 four-way handshake has completed successfully.
 * A successful open association transitions directly to CONNECTED.
 */
bool nexus_wifi_station_handle_management(
    struct nexus_wifi_station *station,
    const uint8_t *frame, size_t frame_length);

/*
 * Supply the TK/GTK from the successful WPA2 M3 processing callback. The
 * station retains these volatile keys for software CCMP data protection.
 */
bool nexus_wifi_station_install_ccmp128_keys(
    struct nexus_wifi_station *station,
    const uint8_t pairwise_tk[16],
    const uint8_t group_tk[16],
    uint8_t gtk_info);

/* Call only after M1-M4 completes and CCMP keys have been installed. */
bool nexus_wifi_station_report_wpa2_complete(
    struct nexus_wifi_station *station);

/*
 * Wrap a complete EAPOL packet in an unprotected To-DS 802.11 data MPDU.
 * The output includes the LLC/SNAP EtherType 0x888E and a monotonically
 * increasing per-station sequence number. Driver adds no FCS here.
 */
bool nexus_wifi_station_build_eapol_frame(
    struct nexus_wifi_station *station,
    const uint8_t *eapol, size_t eapol_length,
    uint8_t *output, size_t output_capacity, size_t *output_length);

/*
 * Extract one complete unprotected From-DS EAPOL packet from an AP MPDU.
 * Returned payload points into the input frame; no copy is made.
 */
bool nexus_wifi_station_parse_eapol_frame(
    const struct nexus_wifi_station *station,
    const uint8_t *frame, size_t frame_length,
    const uint8_t **eapol, size_t *eapol_length);

/*
 * Convert an Ethernet-II frame into a To-DS data MPDU. WPA2 links use
 * pairwise CCMP for unicast and GTK CCMP for multicast/broadcast. The output
 * omits FCS and must be sent as one raw 802.11 MPDU by the hardware driver.
 */
bool nexus_wifi_station_build_ethernet_mpdu(
    struct nexus_wifi_station *station,
    const uint8_t *ethernet, size_t ethernet_length,
    uint8_t *output, size_t output_capacity, size_t *output_length);

/*
 * Authenticate/decrypt a From-DS data MPDU, then convert LLC/SNAP payload into
 * Ethernet-II. The input excludes FCS. EAPOL frames are handled separately
 * with nexus_wifi_station_parse_eapol_frame().
 */
bool nexus_wifi_station_parse_ethernet_mpdu(
    struct nexus_wifi_station *station,
    const uint8_t *frame, size_t frame_length,
    uint8_t *ethernet, size_t ethernet_capacity,
    size_t *ethernet_length);

/* A link teardown forgets association, keys, replay state and sequence data. */
void nexus_wifi_station_reset(struct nexus_wifi_station *station);

#endif
