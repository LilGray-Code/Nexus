#ifndef NEXUS_XHCI_H
#define NEXUS_XHCI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct nexus_bt_hci_advertisement;
struct nexus_bt_hci_classic_device;

struct nexus_bt_pairing_request {
    uint16_t connection_handle;
    uint32_t numeric_value;
    bool low_energy;
    uint8_t peer_address[6];
};

struct nexus_bt_runtime_status {
    uint8_t adapter_count;
    uint8_t ready_adapters;
    uint8_t scanning_adapters;
    uint8_t connected_links;
    uint8_t encrypted_links;
    uint8_t hogp_ready_links;
    uint8_t classic_scanning_adapters;
    uint8_t classic_hid_ready_links;
    uint8_t classic_device_count;
    uint32_t dropped_packets;
};

struct nexus_pci_device;

/* Initialize xHCI and enumerate attached HID devices, supported downstream
 * hubs and recognized USB Bluetooth HCI adapters. The USB HCI transport
 * performs passive LE discovery and connection initiation. Connected LE
 * peers are queried for HOGP services, input Report Map/characteristics and
 * CCCD subscriptions; supported HID keyboard/mouse notifications feed the
 * common input queue.
 *
 * Before enabling an input-report CCCD, the adapter requires LE encryption.
 * It attempts Secure Connections with the controller P-256/DHKey engine and
 * f4/f5/f6/g2 transcript verification. DisplayYesNo Secure Connections
 * Numeric Comparison is supported when the peer requests MITM and both IO
 * capabilities are compatible; the desktop requires explicit user approval
 * of the six-digit code before the DHKey Check and encryption are completed.
 * Ordinary peers can still use non-bonding Just Works. Legacy fallback is
 * allowed only when the peer explicitly declines SC and does not request MITM.
 * Passkey, OOB and persistent bond storage are not implemented. Classic
 * BR/EDR uses DisplayYesNo SSP: peer MITM requests can use Numeric Comparison
 * with explicit desktop confirmation and an authenticated link key before
 * HIDP input. Non-MITM peers can use Just Works. Passkey/OOB/bonding are
 * refused; link keys remain volatile. EHCI/OHCI/UHCI remain incomplete input
 * drivers. */
bool xhci_init(void);
bool xhci_controller_owns_pci_device(const struct nexus_pci_device *device);
bool xhci_keyboard_ready(void);
bool xhci_mouse_ready(void);
bool xhci_gamepads_ready(void);

/* Bluetooth HCI USB transport exposes non-HID L2CAP PDUs to other OS
 * protocol clients. ATT/HOGP, BLE Secure Connections/legacy fallback, and
 * Classic HIDP are consumed internally. DisplayYesNo Numeric Comparison is
 * available for peers that request MITM and support that association model;
 * Just Works is allowed only when the peer does not request MITM. Passkey,
 * OOB and persistent bond storage remain unsupported; keys are volatile. */
bool xhci_bluetooth_read_l2cap(uint16_t *connection_handle,
                               uint8_t *pdu, size_t pdu_capacity,
                               size_t *pdu_length);
bool xhci_bluetooth_send_l2cap(uint16_t connection_handle,
                               const uint8_t *pdu, size_t pdu_length);

/* Read a queued legacy LE advertisement discovered by the USB HCI transport.
 * Connect requests use the address/type selected by an upper layer. Security
 * is initiated on peer request/ATT permission error or before CCCD subscription;
 * encrypted links are required before wireless HID reports enter input. */
bool xhci_bluetooth_read_advertisement(
    struct nexus_bt_hci_advertisement *advertisement);
bool xhci_bluetooth_connect_le(
    uint8_t address_type, const uint8_t address[6]);
bool xhci_bluetooth_connect_le_advertisement(
    const struct nexus_bt_hci_advertisement *advertisement);
bool xhci_bluetooth_start_scan(void);
bool xhci_bluetooth_get_status(struct nexus_bt_runtime_status *status);
/* Pending LE or Classic Numeric Comparison. The OS must explicitly accept
 * only when the six-digit value also matches the peer device's display. */
bool xhci_bluetooth_get_pairing_request(
    struct nexus_bt_pairing_request *request);
bool xhci_bluetooth_confirm_pairing(
    uint16_t connection_handle, bool accept);

/* Classic BR/EDR discovery is independent of passive LE scan. New links
 * attempt non-bonding NoInputNoOutput SSP Just Works. Peer MITM, bonding,
 * OOB and passkey requirements are rejected. HIDP starts only after
 * Authentication Complete and Encryption Change; the unauthenticated
 * link key stays in volatile RAM and is wiped when the adapter is released. */
bool xhci_bluetooth_start_classic_inquiry(void);
size_t xhci_bluetooth_classic_device_count(void);
bool xhci_bluetooth_get_classic_device(
    size_t index, struct nexus_bt_hci_classic_device *device);
bool xhci_bluetooth_connect_classic(size_t index);

/* Drain completed USB HID keyboard and mouse interrupt transfers. */
void xhci_poll(void);

/* Rescan root ports after device errors or power transitions. Resume succeeds
 * only when firmware/platform power management left the controller running. */
void xhci_rescan(void);
bool xhci_resume(void);

#endif
