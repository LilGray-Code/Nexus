# Nexus Wi-Fi implementation status

**Branch:** `nexus-original-kernel-roadmap`  
**Status:** 2.4 GHz planning and driver API foundations implemented; no operational WLAN chipset driver is currently bound.

## Implemented and host-testable

- 802.11 beacon and probe-response parsing identifies 2.4 GHz channels 1-14 and converts them to center frequencies.
- A conservative 2.4 GHz channel-plan API uses an explicit regulatory domain. FCC plans contain channels 1-11, ETSI 1-13, and Japan 1-14. Channel 14 is flagged legacy-802.11b-only.
- Unknown regulatory domains and undersized output buffers fail closed.
- The Wi-Fi manager has an optional band-specific scan callback for 2.4 GHz and 5 GHz, and filters published scan results to the requested band.
- Network Settings exposes a dedicated 2.4 GHz scan action, full-band scan action, and a bounded display of detected SSID, channel, signal level and advertised security when a capable driver is registered.
- A bounded infrastructure-station protocol layer now builds Open System authentication and association management frames, advertises the WPA2-Personal CCMP-128 RSN suite, validates AP authentication/association responses and association IDs, and tracks the WPA2 association as incomplete until the external M1-M4 supplicant reports success.
- The station layer wraps outgoing EAPOL packets in unprotected To-DS 802.11 data frames and extracts authenticated-peer EAPOL payloads from unprotected From-DS frames. It rejects wrong BSSIDs, incorrect DS directions, protected frames presented before CCMP decoding, malformed EAPOL lengths and unsupported WPA3-SAE.
- WPA2 Ethernet encapsulation uses the pairwise TK for unicast and the negotiated GTK plus GTK key ID for multicast/broadcast. A single monotonic transmit packet number is maintained across both key paths; host tests decrypt generated group frames with the GTK.
- Channel 14 association requests advertise only legacy 802.11b rates. The country plan does not treat channel 14 as passive-only.
- These protocol helpers are host-tested and linked into the kernel, but they are not yet bound to any real WLAN radio transport.
- The Wi-Fi state manager, 802.11 parser, WPA2 supplicant primitives and CCMP frame helpers have host-side tests.

## Not yet working on physical hardware

- No PCI or USB Wi-Fi chipset driver is registered. PCI inventory and Windows INF/PE package inspection identify candidates but do not operate the radio.
- No Wi-Fi radio firmware is loaded and no MAC/PHY, RF calibration, antenna, DMA, interrupt or reset path is implemented for a supported chipset.
- The connect UI is ready to pass an ephemeral credential into a registered driver's connect callback. A driver still has to bind the station protocol layer to its actual 802.11 frame transmit/receive path and invoke the WPA2 supplicant for EAPOL M1-M4. No physical adapter currently executes this flow. The UI and mock-driver tests do not establish real radio support.
- Consequently, live 2.4 GHz scanning, authentication, association, reconnect, DHCP over Wi-Fi and wireless internet access are not available.
- The WPA2 supplicant and CCMP routines are not connected to an active radio. WPA3-SAE supplicant/association is not implemented.
- No physical adapter, access point, roaming, sleep/resume or regulatory conformance testing has passed.

## Next engineering sequence

1. Pick one specific 2.4 GHz-capable adapter family and record exact PCI/USB IDs, revisions and firmware files. Do not use an unbounded “all adapters” target.
2. Complete the chipset-specific transport, firmware provenance/licensing review, DMA ownership, reset, interrupt/polling and power-state handling.
3. Bind the radio to the 802.11 management/data path and implement passive/active scan using the explicit domain channel plan.
4. Wire the new station authentication/association and EAPOL framing helpers into the chipset transport, call the WPA2 supplicant on received EAPOL frames, and install the negotiated CCMP keys in hardware.
5. Deliver decrypted Ethernet-II frames through the Nexus network-device interface.
6. Validate DHCP, DNS, HTTPS, disconnect/reconnect and sleep/resume on the selected physical adapter before listing it as a functional path.
7. Add a separate tested adapter entry for each additional chipset family. Do not infer support for another device from a shared vendor name or similar marketing model.

The FCC list is a conservative 1-11 baseline, not an exhaustive low-power/conditional authorization database. The regulatory channel plan does not replace the regulatory-domain database, country/board policy, transmit-power constraints or vendor-specific calibration data. Japan channel 14 is allowed only in legacy 802.11b mode; it is not a passive-only channel. A driver must fail safely when these are unavailable.
