#include "xhci.h"
#include "xhci_speed.h"
#include "xhci_endpoint.h"
#include "xhci_events.h"
#include "bluetooth_hci.h"
#include "bluetooth_usb.h"
#include "bluetooth_hid.h"
#include "bluetooth_classic_hid.h"
#include "bluetooth_hogp.h"
#include "bluetooth_smp.h"
#include "bluetooth_smp_sc.h"
#include "random.h"
#include "xhci_ownership.h"
#include "xhci_ports.h"
#include "xhci_input_retry.h"
#include "xhci_power.h"
#include "usb_host_controller.h"
#include "ehci_controller.h"

#include "input.h"
#include "memory.h"
#include "paging.h"
#include "pci.h"
#include "serial.h"
#include "timer.h"
#include "usb_hid.h"
#include "usb_hid_generic.h"
#include "usb_hid_interfaces.h"
#include "usb_hub.h"
#include "usb_hub_requests.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define XHCI_DMA_LIMIT          0x100000000ULL
#define XHCI_PAGE_SIZE          4096U
#define XHCI_RING_ENTRIES       256U
#define XHCI_RING_USABLE        255U
#define XHCI_MAX_MMIO_PAGES     12U
#define XHCI_MAX_ROOT_PORTS     NEXUS_XHCI_MAX_ROOT_PORTS
#define XHCI_MAX_KEYBOARDS      32U
#define XHCI_MAX_MICE           32U
#define XHCI_MAX_GAMEPADS      32U
#define XHCI_MAX_HUBS          16U
#define XHCI_MAX_BLUETOOTH     4U
#define XHCI_BT_ADV_QUEUE_DEPTH 16U
#define XHCI_BT_ACL_TRANSFER_BYTES (NEXUS_BT_ACL_MAX_L2CAP_PDU + 4U)
#define XHCI_BT_EVENT_TRANSFER_BYTES 260U
#define XHCI_BT_CLASSIC_KEY_SLOTS 8U
#define XHCI_BT_CLASSIC_PAIRING_TIMEOUT_TICKS 1500U
#define XHCI_BT_CLASSIC_PAIRING_REASON_NOT_ALLOWED 0x18U
#define XHCI_BT_SMP_PAIRING_TIMEOUT_TICKS 1500U
#define XHCI_BT_SMP_ENCRYPTION_TIMEOUT_TICKS 500U
#define XHCI_BT_HCI_EVENT_MASK ((1ULL << 0) | (1ULL << 1) | \
    (1ULL << 2) | (1ULL << 4) | (1ULL << 5) | (1ULL << 7) | \
    (1ULL << 13) | (1ULL << 14) | (1ULL << 22) | (1ULL << 23) | \
    (1ULL << 33) | (1ULL << 48) | (1ULL << 49) | (1ULL << 50) | \
    (1ULL << 51) | (1ULL << 53) | (1ULL << 61))
#define XHCI_BT_LE_EVENT_MASK ((1ULL << 0) | (1ULL << 1) | \
    (1ULL << 7) | (1ULL << 8) | (1ULL << 9) | (1ULL << 12))
#define XHCI_MAX_EXTRA_HID_INTERFACES (NEXUS_USB_HID_MAX_INTERFACES - 2U)
#define XHCI_MAX_SCRATCHPADS    512U
#define XHCI_POLL_LIMIT         5000000U
#define XHCI_BIOS_HANDOFF_TIMEOUT 5000000U
#define XHCI_COMMAND_TIMEOUT    5000000U
#define XHCI_TRANSFER_TIMEOUT   5000000U
_Static_assert(XHCI_MAX_KEYBOARDS <= XHCI_MAX_ROOT_PORTS,
               "keyboard slots cannot exceed xHCI root-port address space");
_Static_assert(XHCI_MAX_MICE <= XHCI_MAX_ROOT_PORTS,
               "mouse slots cannot exceed xHCI root-port address space");
_Static_assert(XHCI_MAX_GAMEPADS <= XHCI_MAX_ROOT_PORTS,
               "gamepad slots cannot exceed xHCI root-port address space");

#define XHCI_TRB_TYPE(v)        ((uint32_t)(v) << 10)
#define XHCI_TRB_CYCLE          (1U << 0)
#define XHCI_TRB_TOGGLE_CYCLE   (1U << 1)
#define XHCI_TRB_ISP            (1U << 2)
#define XHCI_TRB_CHAIN          (1U << 4)
#define XHCI_TRB_IOC            (1U << 5)
#define XHCI_TRB_IDT            (1U << 6)
#define XHCI_TRB_DIR_IN         (1U << 16)

#define XHCI_TRB_LINK           6U
#define XHCI_TRB_ENABLE_SLOT    9U
#define XHCI_TRB_DISABLE_SLOT  10U
#define XHCI_TRB_ADDRESS_DEVICE 11U
#define XHCI_TRB_CONFIGURE_EP  12U
#define XHCI_TRB_EVALUATE_CTX  13U
#define XHCI_TRB_TRANSFER_EVENT 32U
#define XHCI_TRB_COMMAND_EVENT  33U
#define XHCI_TRB_PORT_EVENT     34U

#define XHCI_CC_SUCCESS         1U
#define XHCI_CC_SHORT_PACKET   13U

#define XHCI_USBCMD_RUN         (1U << 0)
#define XHCI_USBCMD_RESET       (1U << 1)
#define XHCI_USBSTS_HALTED      (1U << 0)
#define XHCI_USBSTS_CNR         (1U << 11)
#define XHCI_PORT_CCS           (1U << 0)
#define XHCI_PORT_PED           (1U << 1)
#define XHCI_PORT_PR            (1U << 4)
#define XHCI_PORT_PP            (1U << 9)
#define XHCI_PORT_SPEED_MASK    (0x0FU << 10)
#define XHCI_PORT_WPR           (1U << 31)
#define XHCI_PORT_CHANGE_MASK   ((1U << 17) | (1U << 18) | (1U << 19) | \
                                 (1U << 20) | (1U << 21) | (1U << 22) | \
                                 (1U << 23))

struct xhci_trb {
    uint64_t parameter;
    uint32_t status;
    uint32_t control;
} __attribute__((packed, aligned(16)));

_Static_assert(sizeof(struct xhci_trb) == 16U, "xHCI TRBs are 16 bytes");

struct xhci_erst_entry {
    uint64_t ring_segment_base;
    uint16_t ring_segment_size;
    uint16_t reserved0;
    uint32_t reserved1;
} __attribute__((packed));

_Static_assert(sizeof(struct xhci_erst_entry) == 16U,
               "xHCI ERST entry is 16 bytes");

struct xhci_ring {
    volatile struct xhci_trb *trbs;
    uint64_t physical;
    uint16_t enqueue;
    uint8_t cycle;
};

struct xhci_mmio_mapping {
    uint64_t physical_page;
    volatile uint32_t *virtual_page;
};

enum xhci_hid_kind {
    XHCI_HID_NONE = 0,
    XHCI_HID_KEYBOARD = 1,
    XHCI_HID_MOUSE = 2,
    XHCI_HID_GAMEPAD = 3,
    XHCI_HID_HUB = 4,
    XHCI_HID_BLUETOOTH = 5
};

struct xhci_hid_extra_endpoint {
    bool active;
    enum xhci_hid_kind kind;
    uint8_t interface_number;
    uint8_t endpoint_id;
    uint16_t max_packet;
    struct nexus_usb_keyboard_state keyboard_state;
    struct nexus_usb_hid_generic_multi_layout generic_multi_layout;
    struct nexus_usb_gamepad_multi_layout gamepad_multi_layout;
    struct nexus_usb_gamepad_event gamepad_state;
    bool generic_report_protocol;
    uint64_t report_buffer_physical;
    volatile uint8_t *report_buffer;
    struct xhci_ring interrupt_ring;
};

struct xhci_hid_device {
    bool active;
    enum xhci_hid_kind kind;
    uint8_t slot_id;
    uint8_t endpoint_id;
    uint8_t port_number;
    struct nexus_usb_path usb_path;
    uint8_t speed;
    struct nexus_usb_hub_descriptor hub_descriptor;
    uint8_t hub_scan_cursor;
    bool hub_initial_scan_complete;
    bool hub_interrupt_active;
    bool hub_port_scanned[NEXUS_USB_HUB_MAX_PORTS + 1U];
    bool hub_power_delay_pending;
    uint64_t hub_power_ready_tick;
    bool hub_port_connected[NEXUS_USB_HUB_MAX_PORTS + 1U];
    struct nexus_xhci_input_retry_state hub_input_retry[
        NEXUS_USB_HUB_MAX_PORTS + 1U];
    uint16_t max_packet;
    uint16_t vendor_id;
    uint16_t product_id;
    struct nexus_usb_gamepad_multi_layout gamepad_multi_layout;
    struct nexus_usb_gamepad_event gamepad_state;
    struct nexus_usb_keyboard_state keyboard_state;
    struct nexus_usb_hid_generic_multi_layout generic_multi_layout;
    bool generic_report_protocol;
    bool secondary_active;
    enum xhci_hid_kind secondary_kind;
    uint8_t secondary_endpoint_id;
    uint16_t secondary_max_packet;
    struct nexus_usb_keyboard_state secondary_keyboard_state;
    struct nexus_usb_hid_generic_multi_layout secondary_generic_multi_layout;
    bool secondary_generic_report_protocol;
    uint64_t secondary_report_buffer_physical;
    volatile uint8_t *secondary_report_buffer;
    struct xhci_ring secondary_interrupt_ring;
    struct xhci_hid_extra_endpoint extra_hid[
        XHCI_MAX_EXTRA_HID_INTERFACES];
    uint64_t device_context_physical;
    uint64_t input_context_physical;
    uint64_t report_buffer_physical;
    volatile uint8_t *report_buffer;
    struct xhci_ring ep0_ring;
    struct xhci_ring interrupt_ring;
};

#define XHCI_BT_MAX_CONNECTIONS 4U
#define XHCI_BT_PDU_QUEUE_DEPTH 4U
/* Keep BLE HCI connection handles disjoint from xHCI USB slot IDs. */
#define XHCI_BT_GAMEPAD_DEVICE_ID_PREFIX 0x8000U
#define XHCI_USB_EXTRA_GAMEPAD_DEVICE_ID_PREFIX 0x4000U

enum xhci_bluetooth_security_mode {
    XHCI_BT_SECURITY_NONE = 0U,
    XHCI_BT_SECURITY_LEGACY,
    XHCI_BT_SECURITY_SECURE_CONNECTIONS
};

struct xhci_bluetooth_link {
    bool active;
    enum xhci_bluetooth_security_mode security_mode;
    bool sc_public_key_request_pending;
    bool sc_public_key_in_flight;
    bool sc_dhkey_request_pending;
    bool sc_dhkey_in_flight;
    bool indication_confirmation_pending;
    bool smp_tx_pending;
    bool start_encryption_pending;
    bool encryption_command_sent;
    uint64_t security_deadline_tick;
    uint8_t smp_tx_pdu[65];
    uint8_t smp_tx_length;
    uint32_t mouse_buttons;
    bool gamepad_active;
    bool classic_encrypted;
    bool classic_hid_active;
    bool classic_auth_request_pending;
    bool classic_auth_request_sent;
    bool classic_authenticated;
    bool classic_encryption_command_sent;
    bool classic_key_ready;
    bool classic_waiting_ssp;
    bool classic_io_capability_sent;
    bool classic_peer_io_capability_seen;
    uint8_t classic_peer_io_capability;
    bool classic_numeric_confirmation_pending;
    uint32_t classic_numeric_value;
    uint8_t classic_key_type;
    bool classic_peer_mitm_required;
    bool classic_peer_bonding_required;
    bool classic_peer_oob_present;
    bool classic_user_confirmed;
    bool classic_simple_pairing_complete;
    bool classic_pairing_failed;
    bool classic_security_command_in_flight;
    uint64_t classic_security_deadline_tick;
    struct nexus_bt_classic_hid_session classic_hid;
    struct nexus_bt_smp_session smp;
    struct nexus_bt_smp_sc_session smp_sc;
    struct nexus_bt_hci_connection link;
    struct nexus_bt_acl_reassembler reassembler;
    struct nexus_bt_hogp_client hogp;
    struct nexus_usb_keyboard_state keyboard_state;
};

struct xhci_bluetooth_classic_key {
    bool active;
    uint8_t address[6];
    uint8_t key[16];
    uint8_t key_type;
};

struct xhci_bluetooth_device;
static void xhci_bluetooth_clear_classic_keys(
    struct xhci_bluetooth_device *bluetooth);

struct xhci_bluetooth_pdu {
    uint16_t connection_handle;
    uint16_t length;
    uint8_t bytes[NEXUS_BT_ACL_MAX_L2CAP_PDU];
};

enum xhci_bluetooth_scan_state {
    XHCI_BT_SCAN_DISABLED = 0U,
    XHCI_BT_SCAN_EVENT_MASK_PENDING,
    XHCI_BT_SCAN_EVENT_MASK_IN_FLIGHT,
    XHCI_BT_SCAN_LE_EVENT_MASK_PENDING,
    XHCI_BT_SCAN_LE_EVENT_MASK_IN_FLIGHT,
    XHCI_BT_SCAN_EXT_PARAMETERS_PENDING,
    XHCI_BT_SCAN_EXT_PARAMETERS_IN_FLIGHT,
    XHCI_BT_SCAN_EXT_ENABLE_PENDING,
    XHCI_BT_SCAN_EXT_ENABLE_IN_FLIGHT,
    XHCI_BT_SCAN_EXT_DISABLE_PENDING,
    XHCI_BT_SCAN_EXT_DISABLE_IN_FLIGHT,
    XHCI_BT_SCAN_PARAMETERS_PENDING,
    XHCI_BT_SCAN_PARAMETERS_IN_FLIGHT,
    XHCI_BT_SCAN_ENABLE_PENDING,
    XHCI_BT_SCAN_ENABLE_IN_FLIGHT,
    XHCI_BT_SCAN_ACTIVE,
    XHCI_BT_SCAN_DISABLE_PENDING,
    XHCI_BT_SCAN_DISABLE_IN_FLIGHT,
    XHCI_BT_SCAN_CONNECT_PENDING,
    XHCI_BT_SCAN_CONNECT_IN_FLIGHT,
    XHCI_BT_SCAN_CONNECTING,
    XHCI_BT_SCAN_FAILED
};

struct xhci_bluetooth_device {
    bool active;
    struct xhci_hid_device usb_device;
    uint8_t interface_number;
    uint8_t event_endpoint_id;
    uint8_t bulk_in_endpoint_id;
    uint8_t bulk_out_endpoint_id;
    uint16_t event_max_packet;
    uint16_t bulk_in_max_packet;
    uint16_t bulk_out_max_packet;
    struct xhci_ring event_ring;
    struct xhci_ring bulk_in_ring;
    struct xhci_ring bulk_out_ring;
    uint64_t event_buffer_physical;
    volatile uint8_t *event_buffer;
    uint64_t bulk_in_buffer_physical;
    volatile uint8_t *bulk_in_buffer;
    uint64_t bulk_out_buffer_physical;
    volatile uint8_t *bulk_out_buffer;
    struct nexus_bt_hci_host hci_host;
    bool command_pending;
    bool event_transfer_active;
    bool bulk_in_transfer_active;
    bool bulk_out_active;
    bool classic_hid_tx_active;
    uint16_t classic_hid_tx_handle;
    bool classic_inquiry_active;
    bool classic_inquiry_request_pending;
    bool classic_connect_pending;
    bool classic_connect_request_pending;
    struct nexus_bt_hci_classic_device classic_connect_target;
    struct nexus_bt_hci_classic_device classic_devices[
        NEXUS_BT_HCI_MAX_CLASSIC_RESULTS];
    uint8_t classic_device_count;
    struct xhci_bluetooth_classic_key classic_keys[
        XHCI_BT_CLASSIC_KEY_SLOTS];
    enum xhci_bluetooth_scan_state scan_state;
    bool extended_scan_supported;
    bool extended_scan_attempted;
    bool peer_is_extended;
    uint8_t peer_address_type;
    uint8_t peer_address[6];
    struct xhci_bluetooth_link connections[XHCI_BT_MAX_CONNECTIONS];
    struct xhci_bluetooth_pdu receive_queue[XHCI_BT_PDU_QUEUE_DEPTH];
    struct nexus_bt_hci_advertisement advertisements[XHCI_BT_ADV_QUEUE_DEPTH];
    struct nexus_bt_hci_adv_reassembler adv_reassembler;
    uint8_t queue_head;
    uint8_t queue_tail;
    uint8_t advertisement_head;
    uint8_t advertisement_tail;
    uint32_t dropped_packets;
};

struct xhci_controller {
    bool initialized;
    const struct nexus_pci_device *pci_device;
    uint64_t bar_base;
    uint8_t cap_length;
    uint8_t max_slots;
    uint8_t max_ports;
    uint8_t context_size;
    uint16_t version;
    uint32_t hcsparams1;
    uint32_t hcsparams2;
    uint32_t hccparams1;
    uint32_t scratchpad_count;
    uint32_t doorbell_offset;
    uint32_t runtime_offset;
    volatile uint64_t *dcbaa;
    uint64_t dcbaa_physical;
    uint64_t scratchpad_array_physical;
    struct xhci_ring command_ring;
    volatile struct xhci_trb *event_ring;
    uint64_t event_ring_physical;
    uint16_t event_dequeue;
    uint8_t event_cycle;
    struct nexus_xhci_event_queue deferred_events;
    uint64_t last_root_scan_tick;
    /* Last observed CCS state prevents periodic polling from repeatedly
     * resetting unrelated connected devices after failed HID probing. */
    bool root_port_connected[NEXUS_XHCI_MAX_ROOT_PORTS + 1U];
    uint8_t root_port_reset_attempts[NEXUS_XHCI_MAX_ROOT_PORTS + 1U];
    struct nexus_xhci_input_retry_state input_retry[
        NEXUS_XHCI_MAX_ROOT_PORTS + 1U];
    uint64_t erst_physical;
    struct xhci_mmio_mapping mappings[XHCI_MAX_MMIO_PAGES];
    size_t mapping_count;
    struct xhci_hid_device keyboards[XHCI_MAX_KEYBOARDS];
    struct xhci_hid_device mice[XHCI_MAX_MICE];
    struct xhci_hid_device gamepads[XHCI_MAX_GAMEPADS];
    struct xhci_hid_device hubs[XHCI_MAX_HUBS];
    struct xhci_bluetooth_device bluetooths[XHCI_MAX_BLUETOOTH];
};

static struct xhci_controller controller;

static void xhci_schedule_input_retry(struct xhci_controller *xhci,
                                     uint8_t root_port) {
    if (xhci == NULL || root_port == 0U ||
        root_port > xhci->max_ports) return;
    struct nexus_xhci_input_retry_state *retry =
        &xhci->input_retry[root_port];
    if (nexus_xhci_input_retry_schedule(retry, timer_ticks())) {
        serial_write("xHCI: scheduled bounded HID re-enumeration on root port ");
        serial_write_hex(root_port);
        serial_write(" attempt=");
        serial_write_hex(retry->attempts);
        serial_write("\r\n");
    } else if (retry->attempts >= NEXUS_XHCI_INPUT_RETRY_LIMIT) {
        serial_write("xHCI: HID re-enumeration retry limit reached on root port ");
        serial_write_hex(root_port);
        serial_write("\r\n");
    }
}

static void xhci_clear_input_retry(struct xhci_controller *xhci,
                                   uint8_t root_port) {
    if (xhci == NULL || root_port == 0U) return;
    nexus_xhci_input_retry_clear(&xhci->input_retry[root_port]);
}

static void xhci_schedule_hub_input_retry(struct xhci_controller *xhci,
                                          uint8_t hub_slot,
                                          uint8_t hub_port) {
    if (xhci == NULL || hub_slot == 0U || hub_port == 0U ||
        hub_port > NEXUS_USB_HUB_MAX_PORTS) return;
    for (size_t i = 0U; i < XHCI_MAX_HUBS; ++i) {
        struct xhci_hid_device *hub = &xhci->hubs[i];
        if (!hub->active || hub->slot_id != hub_slot) continue;
        struct nexus_xhci_input_retry_state *retry =
            &hub->hub_input_retry[hub_port];
        if (nexus_xhci_input_retry_schedule(retry, timer_ticks())) {
            serial_write("xHCI: scheduled downstream HID re-enumeration hub/port=");
            serial_write_hex(hub_slot);
            serial_write("/");
            serial_write_hex(hub_port);
            serial_write(" attempt=");
            serial_write_hex(retry->attempts);
            serial_write("\r\n");
        } else if (retry->attempts >= NEXUS_XHCI_INPUT_RETRY_LIMIT) {
            serial_write("xHCI: downstream HID retry limit reached hub/port=");
            serial_write_hex(hub_slot);
            serial_write("/");
            serial_write_hex(hub_port);
            serial_write("\r\n");
        }
        return;
    }
}

static void xhci_clear_hub_input_retry(struct xhci_controller *xhci,
                                       uint8_t hub_slot,
                                       uint8_t hub_port) {
    if (xhci == NULL || hub_slot == 0U || hub_port == 0U ||
        hub_port > NEXUS_USB_HUB_MAX_PORTS) return;
    for (size_t i = 0U; i < XHCI_MAX_HUBS; ++i) {
        struct xhci_hid_device *hub = &xhci->hubs[i];
        if (hub->active && hub->slot_id == hub_slot) {
            nexus_xhci_input_retry_clear(&hub->hub_input_retry[hub_port]);
            return;
        }
    }
}

static bool xhci_validate_kernel_mapping(const char *stage) {
    uint64_t repaired_pages = 0U;
    if (!paging_revalidate_kernel_data_mapping(&repaired_pages)) {
        serial_write("xHCI: kernel data mapping failed after ");
        serial_write(stage != NULL ? stage : "unknown stage");
        serial_write("\r\n");
        return false;
    }
    serial_write("xHCI: kernel data mapping valid after ");
    serial_write(stage != NULL ? stage : "unknown stage");
    serial_write("; repaired=");
    serial_write_hex(repaired_pages);
    serial_write("\r\n");
    return true;
}

static bool xhci_alloc_page(uint64_t *physical, volatile uint8_t **virtual_address) {
    if (physical == NULL || virtual_address == NULL ||
        !memory_alloc_dma_page(XHCI_DMA_LIMIT, physical)) return false;
    volatile uint8_t *page =
        (volatile uint8_t *)memory_phys_to_virt(*physical);
    if (page == NULL ||
        (*physical & (XHCI_PAGE_SIZE - 1U)) != 0U ||
        *physical > UINT32_MAX - (XHCI_PAGE_SIZE - 1U) ||
        !memory_page_is_allocated(*physical) ||
        memory_page_is_reserved(*physical)) {
        serial_write("xHCI: DMA allocator returned an invalid/unowned page physical=");
        serial_write_hex(*physical);
        serial_write("\r\n");
        (void)memory_free_page(*physical);
        return false;
    }
    for (size_t i = 0U; i < XHCI_PAGE_SIZE; ++i) page[i] = 0U;
    *virtual_address = page;
    return true;
}

static volatile uint32_t *xhci_map_register(struct xhci_controller *xhci,
                                             uint64_t offset) {
    if (xhci == NULL || xhci->bar_base > UINT64_MAX - offset) return NULL;
    const uint64_t physical = xhci->bar_base + offset;
    const uint64_t page = physical & ~(uint64_t)(XHCI_PAGE_SIZE - 1U);
    for (size_t i = 0U; i < xhci->mapping_count; ++i) {
        if (xhci->mappings[i].physical_page == page) {
            return (volatile uint32_t *)((uintptr_t)xhci->mappings[i].virtual_page +
                                         (uintptr_t)(physical & 0xFFFU));
        }
    }
    if (xhci->mapping_count >= XHCI_MAX_MMIO_PAGES) return NULL;

    volatile uint32_t *mapped = NULL;
    if (!paging_map_mmio_page(page, &mapped) || mapped == NULL) return NULL;
    xhci->mappings[xhci->mapping_count].physical_page = page;
    xhci->mappings[xhci->mapping_count].virtual_page = mapped;
    ++xhci->mapping_count;
    return (volatile uint32_t *)((uintptr_t)mapped +
                                 (uintptr_t)(physical & 0xFFFU));
}

static bool xhci_read32(struct xhci_controller *xhci, uint64_t offset,
                        uint32_t *value) {
    volatile uint32_t *reg = xhci_map_register(xhci, offset);
    if (reg == NULL || value == NULL) return false;
    *value = *reg;
    return *value != UINT32_MAX;
}

static bool xhci_read8(struct xhci_controller *xhci, uint64_t offset,
                       uint8_t *value) {
    volatile uint32_t *reg = xhci_map_register(xhci, offset);
    if (reg == NULL || value == NULL) return false;
    *value = *(volatile uint8_t *)(uintptr_t)reg;
    return *value != UINT8_MAX;
}

static bool xhci_write8(struct xhci_controller *xhci, uint64_t offset,
                        uint8_t value) {
    volatile uint32_t *reg = xhci_map_register(xhci, offset);
    if (reg == NULL) return false;
    *(volatile uint8_t *)(uintptr_t)reg = value;
    __asm__ volatile ("sfence" : : : "memory");
    return true;
}

static bool xhci_write32(struct xhci_controller *xhci, uint64_t offset,
                         uint32_t value) {
    volatile uint32_t *reg = xhci_map_register(xhci, offset);
    if (reg == NULL) return false;
    *reg = value;
    __asm__ volatile ("sfence" : : : "memory");
    return true;
}

static bool xhci_write64(struct xhci_controller *xhci, uint64_t offset,
                         uint64_t value) {
    /*
     * Program the low dword before the high dword. xHCI controllers latch
     * paired 64-bit registers when the high dword is written: CRCR starts
     * the command ring, ERSTBA loads the event-ring segment table, and ERDP
     * refreshes the event dequeue state. Writing high first latches stale
     * low-dword values and can make the controller raise HCE.
     */
    if (!xhci_write32(xhci, offset, (uint32_t)value)) return false;
    return xhci_write32(xhci, offset + 4U, (uint32_t)(value >> 32));
}

static bool xhci_wait_register(struct xhci_controller *xhci, uint64_t offset,
                               uint32_t mask, bool set) {
    for (uint32_t spin = 0U; spin < XHCI_POLL_LIMIT; ++spin) {
        uint32_t value;
        if (!xhci_read32(xhci, offset, &value)) return false;
        if (((value & mask) != 0U) == set) return true;
        __asm__ volatile ("pause");
    }
    return false;
}

static void xhci_delay(void) {
    for (volatile uint32_t i = 0U; i < 100000U; ++i)
        __asm__ volatile ("pause");
}

static bool xhci_ring_init(struct xhci_ring *ring) {
    if (ring == NULL) return false;
    volatile uint8_t *page = NULL;
    if (!xhci_alloc_page(&ring->physical, &page)) return false;
    ring->trbs = (volatile struct xhci_trb *)(uintptr_t)page;
    ring->enqueue = 0U;
    ring->cycle = 1U;
    ring->trbs[XHCI_RING_USABLE].parameter = ring->physical;
    ring->trbs[XHCI_RING_USABLE].status = 0U;
    ring->trbs[XHCI_RING_USABLE].control =
        XHCI_TRB_TYPE(XHCI_TRB_LINK) | XHCI_TRB_TOGGLE_CYCLE | XHCI_TRB_CYCLE;
    return true;
}

static volatile struct xhci_trb *xhci_ring_push(struct xhci_ring *ring,
                                                uint64_t parameter,
                                                uint32_t status,
                                                uint32_t control) {
    if (ring == NULL || ring->trbs == NULL) return NULL;
    if (ring->enqueue >= XHCI_RING_USABLE) {
        volatile struct xhci_trb *link = &ring->trbs[XHCI_RING_USABLE];
        link->parameter = ring->physical;
        link->status = 0U;
        link->control = XHCI_TRB_TYPE(XHCI_TRB_LINK) |
                        XHCI_TRB_TOGGLE_CYCLE |
                        (ring->cycle != 0U ? XHCI_TRB_CYCLE : 0U);
        ring->enqueue = 0U;
        ring->cycle ^= 1U;
    }

    volatile struct xhci_trb *trb = &ring->trbs[ring->enqueue++];
    trb->parameter = parameter;
    trb->status = status;
    trb->control = control | (ring->cycle != 0U ? XHCI_TRB_CYCLE : 0U);
    __asm__ volatile ("sfence" : : : "memory");
    return trb;
}

static bool xhci_event_next(struct xhci_controller *xhci,
                            struct xhci_trb *event) {
    if (xhci == NULL || event == NULL || xhci->event_ring == NULL) return false;
    volatile struct xhci_trb *source = &xhci->event_ring[xhci->event_dequeue];
    __asm__ volatile ("lfence" : : : "memory");
    const uint32_t control = source->control;
    if ((control & XHCI_TRB_CYCLE) !=
        (xhci->event_cycle != 0U ? XHCI_TRB_CYCLE : 0U)) return false;

    event->parameter = source->parameter;
    event->status = source->status;
    event->control = control;
    ++xhci->event_dequeue;
    if (xhci->event_dequeue >= XHCI_RING_ENTRIES) {
        xhci->event_dequeue = 0U;
        xhci->event_cycle ^= 1U;
    }

    const uint64_t dequeue_address =
        (xhci->event_ring_physical +
         (uint64_t)xhci->event_dequeue * sizeof(struct xhci_trb)) |
        (1ULL << 3);
    (void)xhci_write64(xhci, (uint64_t)xhci->runtime_offset + 0x38U,
                       dequeue_address);
    return true;
}

static bool xhci_defer_event(
    struct xhci_controller *xhci, const struct xhci_trb *event) {
    if (xhci == NULL || event == NULL) return false;
    const struct nexus_xhci_event deferred = {
        .parameter = event->parameter,
        .status = event->status,
        .control = event->control
    };
    if (nexus_xhci_event_queue_push(&xhci->deferred_events, &deferred))
        return true;
    serial_write("xHCI: deferred event queue overflow; transfer/port event could not be retained\r\n");
    return false;
}

static bool xhci_poll_event_next(
    struct xhci_controller *xhci, struct xhci_trb *event) {
    if (xhci == NULL || event == NULL) return false;
    struct nexus_xhci_event deferred = {0};
    if (nexus_xhci_event_queue_pop(&xhci->deferred_events, &deferred)) {
        event->parameter = deferred.parameter;
        event->status = deferred.status;
        event->control = deferred.control;
        return true;
    }
    return xhci_event_next(xhci, event);
}

static uint8_t xhci_event_type(const struct xhci_trb *event) {
    return (uint8_t)((event->control >> 10) & 0x3FU);
}

static uint8_t xhci_event_code(const struct xhci_trb *event) {
    return (uint8_t)(event->status >> 24);
}

static bool xhci_command(struct xhci_controller *xhci, uint64_t parameter,
                         uint32_t control, struct xhci_trb *completion) {
    if (xhci == NULL || !xhci->initialized) return false;
    if (xhci_ring_push(&xhci->command_ring, parameter, 0U,
                       control) == NULL) return false;
    volatile uint32_t *doorbell = xhci_map_register(
        xhci, (uint64_t)xhci->doorbell_offset);
    if (doorbell == NULL) return false;
    *doorbell = 0U;
    __asm__ volatile ("sfence" : : : "memory");

    for (uint32_t spin = 0U; spin < XHCI_COMMAND_TIMEOUT; ++spin) {
        struct xhci_trb event;
        if (!xhci_event_next(xhci, &event)) {
            __asm__ volatile ("pause");
            continue;
        }
        if (xhci_event_type(&event) != XHCI_TRB_COMMAND_EVENT) {
            if (!xhci_defer_event(xhci, &event)) return false;
            continue;
        }
        if (completion != NULL) *completion = event;
        if (xhci_event_code(&event) != XHCI_CC_SUCCESS) {
            const uint16_t last_index = xhci->command_ring.enqueue == 0U
                ? (uint16_t)(XHCI_RING_USABLE - 1U)
                : (uint16_t)(xhci->command_ring.enqueue - 1U);
            const volatile struct xhci_trb *submitted =
                &xhci->command_ring.trbs[last_index];
            serial_write("xHCI: command completion error code=");
            serial_write_hex(xhci_event_code(&event));
            serial_write(" command type=");
            serial_write_hex((submitted->control >> 10) & 0x3FU);
            serial_write(" slot=");
            serial_write_hex((submitted->control >> 24) & 0xFFU);
            serial_write(" command parameter=");
            serial_write_hex(submitted->parameter);
            serial_write(" event parameter=");
            serial_write_hex(event.parameter);
            serial_write(" context size=");
            serial_write_hex(xhci->context_size);
            serial_write("\r\n");
            return false;
        }
        return true;
    }
    serial_write("xHCI: command timed out; last command TRB control=");
    serial_write_hex(xhci->command_ring.trbs[
        xhci->command_ring.enqueue == 0U
            ? XHCI_RING_USABLE - 1U : xhci->command_ring.enqueue - 1U].control);
    uint32_t value = 0U;
    if (xhci_read32(xhci, (uint64_t)xhci->cap_length + 4U, &value)) {
        serial_write(" USBSTS=");
        serial_write_hex(value);
    }
    if (xhci_read32(xhci, (uint64_t)xhci->cap_length + 0x18U, &value)) {
        serial_write(" CRCR_LO=");
        serial_write_hex(value);
    }
    if (xhci_read32(xhci, (uint64_t)xhci->runtime_offset + 0x28U, &value)) {
        serial_write(" ERSTSZ=");
        serial_write_hex(value);
    }
    if (xhci_read32(xhci, (uint64_t)xhci->runtime_offset + 0x38U, &value)) {
        serial_write(" ERDP_LO=");
        serial_write_hex(value);
    }
    if (xhci->event_ring != NULL) {
        serial_write(" EVENT_CTRL=");
        serial_write_hex(xhci->event_ring[xhci->event_dequeue].control);
        serial_write(" EVENT_STATUS=");
        serial_write_hex(xhci->event_ring[xhci->event_dequeue].status);
    }
    serial_write("\r\n");
    return false;
}

static bool xhci_wait_transfer(struct xhci_controller *xhci,
                               uint8_t slot_id, uint8_t endpoint_id,
                               struct xhci_trb *completion) {
    for (uint32_t spin = 0U; spin < XHCI_TRANSFER_TIMEOUT; ++spin) {
        struct xhci_trb event;
        if (!xhci_event_next(xhci, &event)) {
            __asm__ volatile ("pause");
            continue;
        }
        if (xhci_event_type(&event) != XHCI_TRB_TRANSFER_EVENT) {
            if (!xhci_defer_event(xhci, &event)) return false;
            continue;
        }
        const uint8_t event_slot = (uint8_t)(event.control >> 24);
        const uint8_t event_ep = (uint8_t)((event.control >> 16) & 0x1FU);
        if (event_slot != slot_id || event_ep != endpoint_id) {
            if (!xhci_defer_event(xhci, &event)) return false;
            continue;
        }
        if (completion != NULL) *completion = event;
        const uint8_t code = xhci_event_code(&event);
        if (code != XHCI_CC_SUCCESS && code != XHCI_CC_SHORT_PACKET) {
            serial_write("xHCI: transfer completion error code=");
            serial_write_hex(code);
            serial_write("\r\n");
            return false;
        }
        return true;
    }
    serial_write("xHCI: control transfer timed out\r\n");
    return false;
}

static bool xhci_control_transfer(struct xhci_controller *xhci,
                                  struct xhci_hid_device *device,
                                  uint8_t request_type, uint8_t request,
                                  uint16_t value, uint16_t index,
                                  void *buffer, uint16_t length) {
    if (xhci == NULL || device == NULL || !device->active) return false;
    serial_write("xHCI: EP0 request type/request/value/index/length=");
    serial_write_hex(request_type);
    serial_write("/");
    serial_write_hex(request);
    serial_write("/");
    serial_write_hex(value);
    serial_write("/");
    serial_write_hex(index);
    serial_write("/");
    serial_write_hex(length);
    serial_write(" report-buffer-physical=");
    serial_write_hex(device->report_buffer_physical);
    serial_write("\r\n");
    if (!xhci_validate_kernel_mapping("EP0 control-transfer entry"))
        return false;
    uint64_t setup = 0U;
    uint8_t *setup_bytes = (uint8_t *)&setup;
    setup_bytes[0] = request_type;
    setup_bytes[1] = request;
    setup_bytes[2] = (uint8_t)value;
    setup_bytes[3] = (uint8_t)(value >> 8);
    setup_bytes[4] = (uint8_t)index;
    setup_bytes[5] = (uint8_t)(index >> 8);
    setup_bytes[6] = (uint8_t)length;
    setup_bytes[7] = (uint8_t)(length >> 8);

    const uint32_t transfer_type = length == 0U ? 0U :
        ((request_type & 0x80U) != 0U ? 3U : 2U);
    const uint32_t setup_control = XHCI_TRB_TYPE(2U) | XHCI_TRB_IDT |
        XHCI_TRB_CHAIN | (transfer_type << 16);
    if (xhci_ring_push(&device->ep0_ring, setup, 8U, setup_control) == NULL)
        return false;

    if (length != 0U) {
        if (buffer == NULL) return false;
        const uint64_t physical = device->report_buffer_physical;
        const uint32_t data_control = XHCI_TRB_TYPE(3U) | XHCI_TRB_CHAIN |
            (((request_type & 0x80U) != 0U) ? XHCI_TRB_DIR_IN : 0U);
        /* Descriptor/control data shares the DMA buffer used by HID reports. */
        if (xhci_ring_push(&device->ep0_ring, physical, length,
                           data_control) == NULL) return false;
    }

    if ((request_type & 0x80U) != 0U) {
        for (uint16_t i = 0U; i < length; ++i)
            device->report_buffer[i] = 0U;
    } else {
        const uint8_t *source = (const uint8_t *)buffer;
        for (uint16_t i = 0U; i < length; ++i)
            device->report_buffer[i] = source[i];
    }

    const bool status_in = length == 0U ||
                           (request_type & 0x80U) == 0U;
    const uint32_t status_control = XHCI_TRB_TYPE(4U) | XHCI_TRB_IOC |
        (status_in ? XHCI_TRB_DIR_IN : 0U);
    if (xhci_ring_push(&device->ep0_ring, 0U, 0U, status_control) == NULL)
        return false;

    volatile uint32_t *doorbell = xhci_map_register(
        xhci, (uint64_t)xhci->doorbell_offset + 4U * device->slot_id);
    if (doorbell == NULL) return false;
    *doorbell = 1U; /* Device slot, control endpoint DCI=1. */
    __asm__ volatile ("sfence" : : : "memory");

    struct xhci_trb completion;
    if (!xhci_wait_transfer(xhci, device->slot_id, 1U, &completion))
        return false;
    if (!xhci_validate_kernel_mapping("EP0 control-transfer completion"))
        return false;
    if (length != 0U) {
        const uint32_t residual = completion.status & 0x00FFFFFFU;
        if (residual > length) return false;
        const size_t transferred = (size_t)length - residual;
        if (transferred == 0U) return false;
        (void)transferred;
        if ((request_type & 0x80U) != 0U &&
            buffer != (void *)(uintptr_t)device->report_buffer) {
            volatile uint8_t *source = device->report_buffer;
            uint8_t *destination = (uint8_t *)buffer;
            for (size_t i = 0U; i < transferred; ++i)
                destination[i] = source[i];
        }
    }
    if (!xhci_validate_kernel_mapping("EP0 control-transfer data copy"))
        return false;
    return true;
}

static bool xhci_disable_slot(struct xhci_controller *xhci, uint8_t slot) {
    if (slot == 0U) return true;
    return xhci_command(xhci, 0U,
                        XHCI_TRB_TYPE(XHCI_TRB_DISABLE_SLOT) |
                        ((uint32_t)slot << 24), NULL);
}

static bool xhci_claim_firmware(struct xhci_controller *xhci,
                                uint32_t hccparams) {
    uint32_t offset = ((hccparams >> 16) & 0xFFFFU) << 2;
    if (offset == 0U) return true;

    for (uint32_t count = 0U; count < 64U && offset < 0x10000U; ++count) {
        uint32_t capability;
        if (!xhci_read32(xhci, offset, &capability)) return false;
        if ((capability & 0xFFU) == 1U) {
            const uint32_t owned = capability | (1U << 24);
            if (!xhci_write32(xhci, offset, owned)) return false;
            for (uint32_t spin = 0U; spin < XHCI_POLL_LIMIT; ++spin) {
                if (!xhci_read32(xhci, offset, &capability)) return false;
                if ((capability & (1U << 16)) == 0U) break;
                if (spin + 1U == XHCI_POLL_LIMIT) {
                    serial_write("xHCI: BIOS ownership handoff timed out\r\n");
                    return false;
                }
            }
            /* Disable firmware SMI generation after OS ownership is acquired. */
            if (!xhci_write32(xhci, offset + 4U, 0U)) return false;
            return true;
        }
        const uint32_t next = (capability >> 8) & 0xFFU;
        if (next == 0U) break;
        offset += next * 4U;
    }
    return true;
}

static bool xhci_allocate_controller_memory(struct xhci_controller *xhci,
                                             uint32_t hcsparams2) {
    volatile uint8_t *page = NULL;
    if (!xhci_alloc_page(&xhci->dcbaa_physical, &page)) return false;
    xhci->dcbaa = (volatile uint64_t *)(uintptr_t)page;

    if (!xhci_ring_init(&xhci->command_ring)) return false;

    if (!xhci_alloc_page(&xhci->event_ring_physical, &page)) return false;
    xhci->event_ring = (volatile struct xhci_trb *)(uintptr_t)page;
    xhci->event_dequeue = 0U;
    xhci->event_cycle = 1U;

    uint64_t erst_physical = 0U;
    if (!xhci_alloc_page(&erst_physical, &page)) return false;
    xhci->erst_physical = erst_physical;
    struct xhci_erst_entry *erst = (struct xhci_erst_entry *)(uintptr_t)page;
    erst[0].ring_segment_base = xhci->event_ring_physical;
    erst[0].ring_segment_size = XHCI_RING_ENTRIES;
    erst[0].reserved0 = 0U;
    erst[0].reserved1 = 0U;

    const uint32_t scratchpad_hi = (hcsparams2 >> 21) & 0x1FU;
    const uint32_t scratchpad_lo = (hcsparams2 >> 27) & 0x1FU;
    const uint32_t scratchpad_count = (scratchpad_hi << 5) | scratchpad_lo;
    xhci->scratchpad_count = scratchpad_count;
    if (scratchpad_count > XHCI_MAX_SCRATCHPADS) {
        serial_write("xHCI: scratchpad requirement exceeds supported bound\r\n");
        return false;
    }
    if (scratchpad_count != 0U) {
        uint64_t array_physical = 0U;
        if (!xhci_alloc_page(&array_physical, &page)) return false;
        xhci->scratchpad_array_physical = array_physical;
        volatile uint64_t *array = (volatile uint64_t *)(uintptr_t)page;
        for (uint32_t i = 0U; i < scratchpad_count; ++i) {
            volatile uint8_t *scratch_page = NULL;
            uint64_t scratch_physical = 0U;
            if (!xhci_alloc_page(&scratch_physical, &scratch_page)) return false;
            array[i] = scratch_physical;
        }
        xhci->dcbaa[0] = array_physical;
    }
    return true;
}

static bool xhci_start_controller(struct xhci_controller *xhci,
                                  uint32_t hcsparams1,
                                  uint32_t hcsparams2,
                                  uint32_t hccparams) {
    uint32_t command;
    if (!xhci_claim_firmware(xhci, hccparams)) return false;

    const uint64_t operational = xhci->cap_length;
    if (!xhci_read32(xhci, operational, &command)) return false;
    if (!xhci_write32(xhci, operational, command & ~XHCI_USBCMD_RUN))
        return false;
    if (!xhci_wait_register(xhci, operational + 4U,
                            XHCI_USBSTS_HALTED, true)) return false;

    if (!xhci_write32(xhci, operational, XHCI_USBCMD_RESET)) return false;
    if (!xhci_wait_register(xhci, operational, XHCI_USBCMD_RESET, false) ||
        !xhci_wait_register(xhci, operational + 4U, XHCI_USBSTS_CNR, false)) {
        serial_write("xHCI: controller reset timed out\r\n");
        return false;
    }
    xhci_delay();

    uint32_t page_size = 0U;
    if (!xhci_read32(xhci, operational + 8U, &page_size) ||
        (page_size & 1U) == 0U) {
        serial_write("xHCI: controller does not support 4 KiB pages\r\n");
        return false;
    }
    if (!xhci_allocate_controller_memory(xhci, hcsparams2)) return false;
    if (!xhci_validate_kernel_mapping("controller DMA ring/array allocation"))
        return false;

    const uint8_t slots = (uint8_t)(hcsparams1 & 0xFFU);
    if (slots == 0U) return false;
    xhci->max_slots = slots;
    /*
     * CONFIG.MaxSlotsEn is the number of device slots the controller may
     * allocate, not a boolean enable bit. Limit it to the capability value
     * advertised by HCSPARAMS1 so multiple attached HID devices, hubs and
     * Bluetooth adapters can receive distinct slots.
     */
    if (!xhci_write32(xhci, operational + 0x38U, (uint32_t)slots))
        return false;
    if (!xhci_write64(xhci, operational + 0x30U, xhci->dcbaa_physical))
        return false;
    if (!xhci_write64(xhci, operational + 0x18U,
                      xhci->command_ring.physical | 1U)) return false;

    const uint64_t runtime = xhci->runtime_offset;
    if (!xhci_write32(xhci, runtime + 0x28U, 1U)) return false;
    if (!xhci_write64(xhci, runtime + 0x30U, xhci->erst_physical))
        return false;
    if (!xhci_write64(xhci, runtime + 0x38U,
                      xhci->event_ring_physical | (1ULL << 3))) return false;
    /* Polling mode: do not request an MSI/MSI-X interrupt. */
    if (!xhci_write32(xhci, runtime + 0x20U, 0U)) return false;
    if (!xhci_validate_kernel_mapping("DMA register programming before RUN"))
        return false;

    if (!xhci_write32(xhci, operational, XHCI_USBCMD_RUN)) return false;
    if (!xhci_wait_register(xhci, operational + 4U,
                            XHCI_USBSTS_HALTED, false)) {
        serial_write("xHCI: controller failed to enter the running state\r\n");
        return false;
    }

    serial_write("xHCI: controller running; slots=");
    serial_write_hex(slots);
    serial_write(" ports=");
    serial_write_hex(xhci->max_ports);
    serial_write("\r\n");
    if (!xhci_validate_kernel_mapping("controller RUN/startup DMA"))
        return false;
    return true;
}

static bool xhci_port_reset(struct xhci_controller *xhci, uint8_t port_number,
                            uint8_t *speed) {
    uint64_t port_offset = 0U;
    uint32_t port_status;
    if (xhci == NULL || speed == NULL ||
        !nexus_xhci_port_register_offset(xhci->cap_length,
                                         port_number, &port_offset))
        return false;
    if (!xhci_read32(xhci, port_offset, &port_status) ||
        (port_status & XHCI_PORT_CCS) == 0U) return false;

    const uint32_t speed_value =
        (port_status & XHCI_PORT_SPEED_MASK) >> 10;
    if (!nexus_xhci_speed_supported((uint8_t)speed_value)) return false;

    /* Power the root port before issuing the protocol-specific reset. */
    if ((port_status & XHCI_PORT_PP) == 0U) {
        if (!xhci_write32(xhci, port_offset,
                          XHCI_PORT_PP | (port_status & XHCI_PORT_CHANGE_MASK)))
            return false;
        xhci_delay();
    }
    if (nexus_xhci_speed_requires_warm_reset((uint8_t)speed_value)) {
        if (!xhci_write32(xhci, port_offset,
                          XHCI_PORT_PP | XHCI_PORT_WPR |
                          (port_status & XHCI_PORT_CHANGE_MASK))) return false;
    } else {
        if (!xhci_write32(xhci, port_offset,
                          XHCI_PORT_PP | XHCI_PORT_PR |
                          (port_status & XHCI_PORT_CHANGE_MASK))) return false;
    }

    const uint32_t reset_bit = nexus_xhci_speed_requires_warm_reset((uint8_t)speed_value)
        ? XHCI_PORT_WPR : XHCI_PORT_PR;
    bool reset_done = false;
    for (uint32_t spin = 0U; spin < XHCI_POLL_LIMIT; ++spin) {
        if (!xhci_read32(xhci, port_offset, &port_status)) return false;
        if ((port_status & reset_bit) == 0U) {
            reset_done = true;
            break;
        }
        __asm__ volatile ("pause");
    }
    if (!reset_done || (port_status & XHCI_PORT_PED) == 0U) {
        serial_write("xHCI: port reset did not enable the device\r\n");
        return false;
    }
    (void)xhci_write32(xhci, port_offset,
                       XHCI_PORT_PP | (port_status & XHCI_PORT_CHANGE_MASK));
    *speed = (uint8_t)((port_status & XHCI_PORT_SPEED_MASK) >> 10);
    return *speed != 0U;
}

static bool xhci_command_enable_slot(struct xhci_controller *xhci,
                                     uint8_t *slot_id) {
    struct xhci_trb completion;
    if (!xhci_command(xhci, 0U, XHCI_TRB_TYPE(XHCI_TRB_ENABLE_SLOT),
                      &completion)) return false;
    *slot_id = (uint8_t)(completion.control >> 24);
    return *slot_id != 0U && *slot_id <= xhci->max_slots;
}

static bool xhci_setup_device_context(struct xhci_controller *xhci,
                                      struct xhci_hid_device *device,
                                      const struct nexus_usb_path *path,
                                      uint8_t speed, uint16_t ep0_packet) {
    if (path == NULL || path->root_port == 0U ||
        path->depth > NEXUS_USB_ROUTE_MAX_DEPTH ||
        (path->route_string & ~0x000FFFFFU) != 0U) return false;
    volatile uint8_t *input_page = NULL;
    volatile uint8_t *output_page = NULL;
    volatile uint8_t *ep0_page = NULL;
    volatile uint8_t *report_page = NULL;
    if (!xhci_alloc_page(&device->input_context_physical, &input_page) ||
        !xhci_alloc_page(&device->device_context_physical, &output_page) ||
        !xhci_alloc_page(&device->ep0_ring.physical, &ep0_page) ||
        !xhci_alloc_page(&device->report_buffer_physical, &report_page)) {
        return false;
    }
    device->report_buffer = report_page;
    device->ep0_ring.trbs = (volatile struct xhci_trb *)(uintptr_t)ep0_page;
    device->ep0_ring.enqueue = 0U;
    device->ep0_ring.cycle = 1U;
    device->ep0_ring.trbs[XHCI_RING_USABLE].parameter =
        device->ep0_ring.physical;
    device->ep0_ring.trbs[XHCI_RING_USABLE].status = 0U;
    device->ep0_ring.trbs[XHCI_RING_USABLE].control =
        XHCI_TRB_TYPE(XHCI_TRB_LINK) | XHCI_TRB_TOGGLE_CYCLE |
        XHCI_TRB_CYCLE;

    xhci->dcbaa[device->slot_id] = device->device_context_physical;
    volatile uint32_t *input = (volatile uint32_t *)(uintptr_t)input_page;
    volatile uint32_t *slot = (volatile uint32_t *)(uintptr_t)(
        (uintptr_t)input_page + xhci->context_size);
    volatile uint32_t *ep0 = (volatile uint32_t *)(uintptr_t)(
        (uintptr_t)input_page + 2U * xhci->context_size);

    /* Input Control Context: add slot context and endpoint-zero context. */
    input[1] = 0x3U;
    /*
     * xHCI slot context routing for devices below hubs:
     *   DW0[19:0] route string, DW0[23:20] speed, DW0[31:27] context entries.
     *   DW1[23:16] root hub port; DW2 carries TT Hub Slot ID/Port only
     *   when a low/full-speed device is behind a high-speed USB 2 hub.
     */
    slot[0] = (path->route_string & 0x000FFFFFU) |
              ((uint32_t)speed << 20) | (1U << 27);
    slot[1] = (uint32_t)path->root_port << 16;
    if (path->parent_hub_uses_tt && path->tt_hub_slot != 0U &&
        path->tt_port != 0U) {
        /* xHCI TT Hub Slot ID and TT Port Number live in Slot Context DW2.
         * They refer to the nearest high-speed hub, which may be an ancestor
         * rather than the immediate parent of a nested full-speed hub. */
        volatile uint32_t *slot_dw2 = slot + 2U;
        *slot_dw2 = (uint32_t)path->tt_hub_slot |
                    ((uint32_t)path->tt_port << 8);
    }

    ep0[1] = (3U << 1) | (4U << 3) | ((uint32_t)ep0_packet << 16);
    ep0[2] = (uint32_t)(device->ep0_ring.physical | 1U);
    ep0[3] = (uint32_t)(device->ep0_ring.physical >> 32);
    ep0[4] = 8U;

    struct xhci_trb completion;
    if (!xhci_command(xhci, device->input_context_physical,
                      XHCI_TRB_TYPE(XHCI_TRB_ADDRESS_DEVICE) |
                      ((uint32_t)device->slot_id << 24), &completion)) {
        return false;
    }
    device->active = true;
    return true;
}

static bool xhci_update_ep0_packet(struct xhci_controller *xhci,
                                   struct xhci_hid_device *device,
                                   uint16_t packet_size) {
    if (packet_size == 0U || packet_size > 512U) return false;
    volatile uint8_t *input_page =
        (volatile uint8_t *)memory_phys_to_virt(device->input_context_physical);
    volatile uint8_t *output_page =
        (volatile uint8_t *)memory_phys_to_virt(device->device_context_physical);
    if (input_page == NULL || output_page == NULL) return false;

    for (size_t i = 0U; i < XHCI_PAGE_SIZE; ++i) input_page[i] = 0U;
    volatile uint32_t *input = (volatile uint32_t *)(uintptr_t)input_page;
    volatile uint32_t *out_ep0 = (volatile uint32_t *)(uintptr_t)(
        (uintptr_t)output_page + xhci->context_size);
    volatile uint32_t *in_ep0 = (volatile uint32_t *)(uintptr_t)(
        (uintptr_t)input_page + 2U * xhci->context_size);
    input[1] = 1U << 1;
    for (size_t i = 0U; i < xhci->context_size / sizeof(uint32_t); ++i)
        in_ep0[i] = out_ep0[i];
    in_ep0[1] = (in_ep0[1] & 0x0000FFFFU) |
                ((uint32_t)packet_size << 16);

    if (!xhci_command(xhci, device->input_context_physical,
                      XHCI_TRB_TYPE(XHCI_TRB_EVALUATE_CTX) |
                      ((uint32_t)device->slot_id << 24), NULL)) return false;
    return true;
}

static bool xhci_get_descriptor(struct xhci_controller *xhci,
                                struct xhci_hid_device *device,
                                uint8_t descriptor_type, uint8_t descriptor_index,
                                uint16_t language, uint16_t length,
                                void *output) {
    const uint16_t value = (uint16_t)(((uint16_t)descriptor_type << 8) |
                                      descriptor_index);
    return xhci_control_transfer(xhci, device, 0x80U, 0x06U,
                                 value, language, output, length);
}

static bool xhci_find_boot_hid(const uint8_t *configuration,
                                size_t length, uint8_t *interface_number,
                                uint8_t *configuration_value,
                                uint8_t *endpoint_address,
                                uint16_t *max_packet, uint8_t *interval,
                                uint16_t *report_descriptor_length,
                                enum xhci_hid_kind *kind,
                                struct nexus_usb_hid_interface_set *all_interfaces) {
    if (configuration == NULL || interface_number == NULL ||
        configuration_value == NULL || endpoint_address == NULL ||
        max_packet == NULL || interval == NULL ||
        report_descriptor_length == NULL || kind == NULL ||
        all_interfaces == NULL) return false;

    struct nexus_usb_hid_interface_set interfaces = {0};
    if (!nexus_usb_hid_collect_interfaces(configuration, length, &interfaces))
        return false;
    *all_interfaces = interfaces;
    if (interfaces.interface_count > 1U) {
        serial_write("xHCI: composite HID receiver detected; HID interfaces=");
        serial_write_hex(interfaces.interface_count);
        serial_write("\r\n");
    }

    const struct nexus_usb_hid_interface *selected = NULL;
    /* Prefer boot keyboards, then boot mice, then generic HID interfaces.
     * The parser collects every interface so composite receivers can be
     * diagnosed; this xHCI endpoint implementation currently activates one. */
    for (uint8_t priority = 0U; priority < 3U && selected == NULL; ++priority) {
        for (uint8_t i = 0U; i < interfaces.interface_count; ++i) {
            const struct nexus_usb_hid_interface *candidate =
                &interfaces.interfaces[i];
            const bool boot_keyboard =
                candidate->subclass == 1U && candidate->protocol == 1U;
            const bool boot_mouse =
                candidate->subclass == 1U && candidate->protocol == 2U;
            const bool generic = !boot_keyboard && !boot_mouse &&
                                 candidate->report_descriptor_length != 0U;
            if ((priority == 0U && boot_keyboard) ||
                (priority == 1U && boot_mouse) ||
                (priority == 2U && generic)) {
                selected = candidate;
                break;
            }
        }
    }
    if (selected == NULL || selected->report_descriptor_length > 512U)
        return false;

    *interface_number = selected->number;
    *configuration_value = interfaces.configuration_value;
    *endpoint_address = selected->endpoint_in;
    *max_packet = selected->max_packet;
    *interval = selected->interval;
    *report_descriptor_length = selected->report_descriptor_length;
    *kind = selected->subclass == 1U && selected->protocol == 1U
        ? XHCI_HID_KEYBOARD
        : selected->subclass == 1U && selected->protocol == 2U
            ? XHCI_HID_MOUSE : XHCI_HID_GAMEPAD;
    return *configuration_value != 0U;
}

static bool xhci_load_generic_hid_report_protocol(
    struct xhci_controller *xhci, struct xhci_hid_device *device,
    uint8_t interface_number, uint16_t descriptor_length,
    uint16_t max_packet, enum xhci_hid_kind expected_kind,
    bool select_report_protocol) {
    if (xhci == NULL || device == NULL || device->report_buffer == NULL ||
        descriptor_length == 0U || descriptor_length > 512U ||
        (expected_kind != XHCI_HID_KEYBOARD &&
         expected_kind != XHCI_HID_MOUSE) ||
        max_packet == 0U) return false;

    const enum nexus_usb_hid_generic_kind expected =
        expected_kind == XHCI_HID_KEYBOARD
            ? NEXUS_USB_HID_GENERIC_KEYBOARD
            : NEXUS_USB_HID_GENERIC_MOUSE;
    if ((select_report_protocol &&
         !xhci_control_transfer(xhci, device, 0x21U, 0x0BU,
             1U, interface_number, NULL, 0U)) ||
        !xhci_control_transfer(xhci, device, 0x81U, 0x06U,
            0x2200U, interface_number,
            (void *)(uintptr_t)device->report_buffer, descriptor_length) ||
        !usb_hid_generic_parse_descriptor_multi_for_kind(
            (const uint8_t *)(uintptr_t)device->report_buffer,
            descriptor_length, expected, &device->generic_multi_layout) ||
        device->generic_multi_layout.max_report_bytes > max_packet)
        return false;

    device->generic_report_protocol = true;
    return true;
}

static uint8_t xhci_interval(uint8_t speed, uint8_t interval) {
    if (interval == 0U) interval = 1U;
    if (speed >= 3U) {
        return interval > 16U ? 15U : (uint8_t)(interval - 1U);
    }
    uint8_t logarithm = 0U;
    uint8_t value = 1U;
    while ((uint16_t)value * 2U <= interval && logarithm < 13U) {
        value = (uint8_t)(value << 1);
        ++logarithm;
    }
    const uint16_t encoded = (uint16_t)logarithm + 3U;
    return encoded > 15U ? 15U : (uint8_t)encoded;
}

static bool xhci_configure_endpoint(
    struct xhci_controller *xhci, struct xhci_hid_device *device,
    uint8_t endpoint_address,
    enum nexus_xhci_endpoint_transfer transfer,
    uint8_t interval, uint16_t max_packet, uint8_t speed,
    uint8_t max_burst_size, uint16_t max_esit_payload,
    struct xhci_ring *ring) {
    if (xhci == NULL || device == NULL || ring == NULL ||
        ring->trbs == NULL || device->slot_id == 0U ||
        device->input_context_physical == 0U ||
        device->device_context_physical == 0U) return false;

    volatile uint8_t *input_page =
        (volatile uint8_t *)memory_phys_to_virt(device->input_context_physical);
    volatile uint8_t *output_page =
        (volatile uint8_t *)memory_phys_to_virt(device->device_context_physical);
    if (input_page == NULL || output_page == NULL) return false;

    const volatile uint32_t *out_slot =
        (const volatile uint32_t *)(uintptr_t)output_page;
    const uint8_t existing_context_entries =
        (uint8_t)((out_slot[0] >> 27) & 0x1FU);
    struct nexus_xhci_endpoint_context endpoint = {0};
    const uint8_t encoded_interval =
        transfer == NEXUS_XHCI_ENDPOINT_INTERRUPT
            ? xhci_interval(speed, interval) : 0U;
    if (!nexus_xhci_build_endpoint_context(endpoint_address, transfer,
            encoded_interval, max_burst_size, max_packet,
            max_esit_payload, ring->physical, max_packet,
            existing_context_entries, &endpoint)) return false;

    for (size_t i = 0U; i < XHCI_PAGE_SIZE; ++i) input_page[i] = 0U;
    volatile uint32_t *input = (volatile uint32_t *)(uintptr_t)input_page;
    volatile uint32_t *out_ep0 = (volatile uint32_t *)(uintptr_t)(
        (uintptr_t)output_page + xhci->context_size);
    volatile uint32_t *in_slot = (volatile uint32_t *)(uintptr_t)(
        (uintptr_t)input_page + xhci->context_size);
    volatile uint32_t *in_ep0 = (volatile uint32_t *)(uintptr_t)(
        (uintptr_t)input_page + 2U * xhci->context_size);
    volatile uint32_t *in_ep = (volatile uint32_t *)(uintptr_t)(
        (uintptr_t)input_page +
        (size_t)(endpoint.endpoint_id + 1U) * xhci->context_size);

    /* EP0 remains present in the output context; add only the selected endpoint. */
    input[1] = 1U | (1U << endpoint.endpoint_id);
    for (size_t i = 0U; i < xhci->context_size / sizeof(uint32_t); ++i) {
        in_slot[i] = out_slot[i];
        in_ep0[i] = out_ep0[i];
    }
    in_slot[0] = (in_slot[0] & 0x07FFFFFFU) |
                 ((uint32_t)endpoint.context_entries << 27);
    in_ep[0] = endpoint.dword0;
    in_ep[1] = endpoint.dword1;
    in_ep[2] = endpoint.dword2;
    in_ep[3] = endpoint.dword3;
    in_ep[4] = endpoint.dword4;
    if (!xhci_validate_kernel_mapping("HID endpoint input-context construction"))
        return false;

    if (!xhci_command(xhci, device->input_context_physical,
            XHCI_TRB_TYPE(XHCI_TRB_CONFIGURE_EP) |
            ((uint32_t)device->slot_id << 24), NULL)) return false;
    if (!xhci_validate_kernel_mapping("HID Configure Endpoint command completion"))
        return false;
    device->endpoint_id = endpoint.endpoint_id;
    device->max_packet = max_packet;
    return true;
}

static bool xhci_configure_interrupt_endpoint_ex(
    struct xhci_controller *xhci, struct xhci_hid_device *device,
    uint8_t endpoint_address, uint16_t max_packet, uint8_t interval,
    uint8_t speed, uint8_t max_burst_size, uint16_t max_esit_payload) {
    if (!xhci_ring_init(&device->interrupt_ring)) return false;
    if (!xhci_configure_endpoint(xhci, device, endpoint_address,
            NEXUS_XHCI_ENDPOINT_INTERRUPT, interval, max_packet, speed,
            max_burst_size, max_esit_payload, &device->interrupt_ring)) {
        if (device->interrupt_ring.physical != 0U)
            (void)memory_free_page(device->interrupt_ring.physical);
        device->interrupt_ring = (struct xhci_ring){0};
        return false;
    }
    return true;
}

static bool xhci_configure_interrupt_endpoint(struct xhci_controller *xhci,
                                              struct xhci_hid_device *device,
                                              uint8_t endpoint_address,
                                              uint16_t max_packet,
                                              uint8_t interval, uint8_t speed) {
    return xhci_configure_interrupt_endpoint_ex(xhci, device,
        endpoint_address, max_packet, interval, speed, 0U, 0U);
}


static bool xhci_configure_hid_interrupt_endpoint(
    struct xhci_controller *xhci, struct xhci_hid_device *device,
    const struct nexus_usb_hid_interface *interface, uint8_t speed) {
    if (xhci == NULL || device == NULL || interface == NULL ||
        interface->endpoint_in == 0U || interface->max_packet == 0U)
        return false;
    if (speed >= 4U) {
        if (!interface->has_superspeed_companion ||
            interface->interval > 16U) return false;
        return xhci_configure_interrupt_endpoint_ex(
            xhci, device, interface->endpoint_in, interface->max_packet,
            interface->interval, speed, interface->max_burst_size,
            interface->bytes_per_interval);
    }
    return xhci_configure_interrupt_endpoint(
        xhci, device, interface->endpoint_in, interface->max_packet,
        interface->interval, speed);
}

static bool xhci_schedule_endpoint_transfer(
    struct xhci_controller *xhci, uint8_t slot_id, uint8_t endpoint_id,
    struct xhci_ring *ring, uint64_t buffer_physical,
    uint32_t transfer_length, bool report_short_packet) {
    if (xhci == NULL || slot_id == 0U || endpoint_id == 0U ||
        endpoint_id > 31U || ring == NULL || ring->trbs == NULL ||
        buffer_physical == 0U || transfer_length == 0U ||
        transfer_length > 0x1FFFFU) return false;
    uint32_t control = XHCI_TRB_TYPE(1U) | XHCI_TRB_IOC;
    if (report_short_packet) control |= XHCI_TRB_ISP;
    volatile struct xhci_trb *trb = xhci_ring_push(
        ring, buffer_physical, transfer_length, control);
    if (trb == NULL) return false;
    volatile uint32_t *doorbell = xhci_map_register(
        xhci, (uint64_t)xhci->doorbell_offset +
              (uint64_t)slot_id * 4U);
    if (doorbell == NULL) return false;
    *doorbell = endpoint_id;
    __asm__ volatile ("sfence" : : : "memory");
    if (!xhci_validate_kernel_mapping("HID interrupt-IN doorbell submission"))
        return false;
    return true;
}

static bool xhci_schedule_interrupt_endpoint(
    struct xhci_controller *xhci, uint8_t slot_id, uint8_t endpoint_id,
    struct xhci_ring *ring, uint64_t report_buffer_physical,
    uint16_t max_packet) {
    return xhci_schedule_endpoint_transfer(xhci, slot_id, endpoint_id,
        ring, report_buffer_physical, max_packet, true);
}

static bool xhci_schedule_bulk_endpoint(
    struct xhci_controller *xhci, uint8_t slot_id, uint8_t endpoint_id,
    struct xhci_ring *ring, uint64_t buffer_physical,
    uint16_t transfer_length, bool direction_in) {
    return xhci_schedule_endpoint_transfer(xhci, slot_id, endpoint_id,
        ring, buffer_physical, transfer_length, direction_in);
}

static bool xhci_schedule_interrupt_read(struct xhci_controller *xhci,
                                         struct xhci_hid_device *device) {
    if (device == NULL || !device->active) return false;
    return xhci_schedule_interrupt_endpoint(xhci, device->slot_id,
        device->endpoint_id, &device->interrupt_ring,
        device->report_buffer_physical, device->max_packet);
}

static void xhci_free_hid_device_dma(struct xhci_controller *xhci,
                                       struct xhci_hid_device *device);

static void xhci_bluetooth_free_transfer_resources(
    struct xhci_bluetooth_device *bluetooth) {
    if (bluetooth == NULL) return;
    xhci_bluetooth_clear_classic_keys(bluetooth);
    if (bluetooth->event_ring.physical != 0U)
        (void)memory_free_page(bluetooth->event_ring.physical);
    if (bluetooth->bulk_in_ring.physical != 0U)
        (void)memory_free_page(bluetooth->bulk_in_ring.physical);
    if (bluetooth->bulk_out_ring.physical != 0U)
        (void)memory_free_page(bluetooth->bulk_out_ring.physical);
    if (bluetooth->event_buffer_physical != 0U)
        (void)memory_free_page(bluetooth->event_buffer_physical);
    if (bluetooth->bulk_in_buffer_physical != 0U)
        (void)memory_free_page(bluetooth->bulk_in_buffer_physical);
    if (bluetooth->bulk_out_buffer_physical != 0U)
        (void)memory_free_page(bluetooth->bulk_out_buffer_physical);
    bluetooth->event_ring = (struct xhci_ring){0};
    bluetooth->bulk_in_ring = (struct xhci_ring){0};
    bluetooth->bulk_out_ring = (struct xhci_ring){0};
    bluetooth->event_buffer_physical = 0U;
    bluetooth->event_buffer = NULL;
    bluetooth->bulk_in_buffer_physical = 0U;
    bluetooth->bulk_in_buffer = NULL;
    bluetooth->bulk_out_buffer_physical = 0U;
    bluetooth->bulk_out_buffer = NULL;
}

static void xhci_bluetooth_release(
    struct xhci_controller *xhci,
    struct xhci_bluetooth_device *bluetooth, bool disable_slot) {
    if (xhci == NULL || bluetooth == NULL || !bluetooth->active) return;
    if (disable_slot && bluetooth->usb_device.slot_id != 0U &&
        !xhci_disable_slot(xhci, bluetooth->usb_device.slot_id)) {
        serial_write("USB Bluetooth: slot disable failed; retaining DMA resources safely\r\n");
        return;
    }
    xhci_bluetooth_free_transfer_resources(bluetooth);
    xhci_free_hid_device_dma(xhci, &bluetooth->usb_device);
    *bluetooth = (struct xhci_bluetooth_device){0};
}

static struct xhci_bluetooth_device *xhci_bluetooth_for_slot(
    struct xhci_controller *xhci, uint8_t slot_id) {
    if (xhci == NULL || slot_id == 0U) return NULL;
    for (size_t i = 0U; i < XHCI_MAX_BLUETOOTH; ++i) {
        struct xhci_bluetooth_device *bluetooth = &xhci->bluetooths[i];
        if (bluetooth->active &&
            bluetooth->usb_device.slot_id == slot_id) return bluetooth;
    }
    return NULL;
}

static struct xhci_bluetooth_device *xhci_bluetooth_free_slot(
    struct xhci_controller *xhci) {
    if (xhci == NULL) return NULL;
    for (size_t i = 0U; i < XHCI_MAX_BLUETOOTH; ++i)
        if (!xhci->bluetooths[i].active) return &xhci->bluetooths[i];
    return NULL;
}

static struct xhci_bluetooth_link *xhci_bluetooth_find_link(
    struct xhci_bluetooth_device *bluetooth, uint16_t handle) {
    if (bluetooth == NULL || handle == 0U) return NULL;
    for (size_t i = 0U; i < XHCI_BT_MAX_CONNECTIONS; ++i) {
        struct xhci_bluetooth_link *link = &bluetooth->connections[i];
        if (link->active && link->link.handle == handle) return link;
    }
    return NULL;
}

static bool xhci_bluetooth_add_link(
    struct xhci_bluetooth_device *bluetooth,
    const struct nexus_bt_hci_connection *connection) {
    if (bluetooth == NULL || connection == NULL ||
        !connection->connected || connection->handle == 0U ||
        connection->handle > 0x0FFFU) return false;
    struct xhci_bluetooth_link *link =
        xhci_bluetooth_find_link(bluetooth, connection->handle);
    if (link == NULL) {
        for (size_t i = 0U; i < XHCI_BT_MAX_CONNECTIONS; ++i) {
            if (!bluetooth->connections[i].active) {
                link = &bluetooth->connections[i];
                break;
            }
        }
    }
    if (link == NULL) return false;
    *link = (struct xhci_bluetooth_link){0};
    link->active = true;
    link->link = *connection;
    if (connection->low_energy) {
        if (!nexus_bt_hogp_client_start(&link->hogp, 247U)) {
            *link = (struct xhci_bluetooth_link){0};
            return false;
        }
        serial_write("USB Bluetooth: starting unencrypted HOGP probe; pairing on security request\r\n");
    } else if (connection->encrypted) {
        nexus_bt_classic_hid_init(&link->classic_hid);
        if (!nexus_bt_classic_hid_start(&link->classic_hid)) {
            *link = (struct xhci_bluetooth_link){0};
            return false;
        }
        link->classic_encrypted = true;
        link->classic_hid_active = true;
        serial_write("USB Bluetooth: encrypted BR/EDR link; starting HIDP channels\r\n");
    } else {
        link->classic_auth_request_pending = true;
        link->classic_security_deadline_tick =
            timer_ticks() + XHCI_BT_CLASSIC_PAIRING_TIMEOUT_TICKS;
        serial_write("USB Bluetooth: BR/EDR connected; starting DisplayYesNo SSP (Numeric Comparison for MITM requests, Just Works otherwise; no bonding)\r\n");
    }
    return true;
}

static void xhci_bluetooth_release_link_input(
    struct xhci_bluetooth_link *link) {
    if (link == NULL) return;
    input_usb_keyboard_release_state(&link->keyboard_state);
    if (link->mouse_buttons != 0U) {
        const struct nexus_usb_mouse_event released = {0};
        input_usb_mouse_event(&released);
        link->mouse_buttons = 0U;
    }
    if (link->gamepad_active) {
        const struct nexus_usb_gamepad_event released = {
            .device_id = (uint16_t)(XHCI_BT_GAMEPAD_DEVICE_ID_PREFIX |
                (link->link.handle & 0x0FFFU)),
            .flags = NEXUS_USB_GAMEPAD_EVENT_DISCONNECTED,
            .axis_count = 0U,
            .hat = NEXUS_USB_GAMEPAD_HAT_NEUTRAL
        };
        input_usb_gamepad_event(&released);
        link->gamepad_active = false;
    }
}

static void xhci_bluetooth_fail_pairing(
    struct xhci_bluetooth_link *link, uint8_t reason) {
    if (link == NULL) return;
    if (link->security_mode == XHCI_BT_SECURITY_SECURE_CONNECTIONS)
        nexus_bt_smp_sc_fail(&link->smp_sc, reason);
    else {
        link->smp.state = NEXUS_BT_SMP_FAILED;
        link->smp.failure_reason = reason;
    }
    link->smp_tx_pdu[0] = NEXUS_BT_SMP_PAIRING_FAILED;
    link->smp_tx_pdu[1] = reason;
    link->smp_tx_length = 2U;
    link->smp_tx_pending = true;
    link->start_encryption_pending = false;
    link->encryption_command_sent = false;
    link->sc_public_key_request_pending = false;
    link->sc_public_key_in_flight = false;
    link->sc_dhkey_request_pending = false;
    link->sc_dhkey_in_flight = false;
    link->security_deadline_tick = 0U;
    link->hogp.state = NEXUS_BT_HOGP_FAILED;
    link->hogp.awaiting_response = false;
    xhci_bluetooth_release_link_input(link);
}

static void xhci_bluetooth_remove_link(
    struct xhci_bluetooth_device *bluetooth, uint16_t handle) {
    struct xhci_bluetooth_link *link =
        xhci_bluetooth_find_link(bluetooth, handle);
    if (link == NULL) return;
    xhci_bluetooth_release_link_input(link);
    *link = (struct xhci_bluetooth_link){0};
}

static void xhci_bluetooth_count_drop(
    struct xhci_bluetooth_device *bluetooth) {
    if (bluetooth != NULL && bluetooth->dropped_packets != UINT32_MAX)
        ++bluetooth->dropped_packets;
}

static bool xhci_bluetooth_send_att(
    uint16_t connection_handle, const uint8_t *att, size_t att_length) {
    if (att == NULL || att_length == 0U ||
        att_length > NEXUS_BT_ACL_MAX_L2CAP_PDU - 4U) return false;
    uint8_t packet[NEXUS_BT_ACL_MAX_L2CAP_PDU] = {0U};
    packet[0] = (uint8_t)att_length;
    packet[1] = (uint8_t)(att_length >> 8);
    packet[2] = (uint8_t)NEXUS_BT_L2CAP_CID_ATT;
    packet[3] = (uint8_t)(NEXUS_BT_L2CAP_CID_ATT >> 8);
    for (size_t i = 0U; i < att_length; ++i)
        packet[4U + i] = att[i];
    return xhci_bluetooth_send_l2cap(
        connection_handle, packet, att_length + 4U);
}

static bool xhci_bluetooth_begin_legacy_pairing_from_sc(
    struct xhci_bluetooth_device *bluetooth,
    struct xhci_bluetooth_link *link) {
    if (bluetooth == NULL || link == NULL || !link->active ||
        !link->link.low_energy ||
        bluetooth->hci_host.state != NEXUS_BT_HCI_HOST_READY ||
        link->security_mode != XHCI_BT_SECURITY_SECURE_CONNECTIONS ||
        link->smp_sc.state != NEXUS_BT_SMP_SC_FALLBACK_LEGACY ||
        link->smp.state != NEXUS_BT_SMP_IDLE) return false;

    uint8_t nonce[16] = {0U};
    uint8_t confirm[17] = {0U};
    size_t confirm_length = 0U;
    const bool built = nexus_rng_fill(nonce, sizeof(nonce)) &&
        nexus_bt_smp_start_from_exchange(
            &link->smp, link->smp_sc.preq, link->smp_sc.pres,
            0U, bluetooth->hci_host.controller_address,
            link->link.peer_address_type, link->link.peer_address,
            nonce, confirm, sizeof(confirm), &confirm_length);
    volatile uint8_t *wipe_nonce = nonce;
    for (size_t i = 0U; i < sizeof(nonce); ++i) wipe_nonce[i] = 0U;
    if (!built || confirm_length != 17U) return false;

    link->security_mode = XHCI_BT_SECURITY_LEGACY;
    /* The peer has explicitly declined SC. Remove the temporary P-256
     * exchange transcript before continuing the separate legacy c1/s1 flow. */
    volatile uint8_t *wipe_sc = (volatile uint8_t *)&link->smp_sc;
    for (size_t i = 0U; i < sizeof(link->smp_sc); ++i) wipe_sc[i] = 0U;
    memcpy(link->smp_tx_pdu, confirm, confirm_length);
    link->smp_tx_length = (uint8_t)confirm_length;
    link->smp_tx_pending = true;
    link->security_deadline_tick =
        timer_ticks() + XHCI_BT_SMP_PAIRING_TIMEOUT_TICKS;
    link->hogp.awaiting_response = false;
    serial_write("USB Bluetooth: peer declined Secure Connections; continuing the same exchange with non-bonding legacy Just Works\r\n");
    return true;
}

static bool xhci_bluetooth_queue_smp_response(
    struct xhci_bluetooth_link *link,
    const uint8_t *pdu, size_t length) {
    if (link == NULL || pdu == NULL || length == 0U ||
        length > sizeof(link->smp_tx_pdu) || link->smp_tx_pending)
        return false;
    memcpy(link->smp_tx_pdu, pdu, length);
    link->smp_tx_length = (uint8_t)length;
    link->smp_tx_pending = true;
    return true;
}

static bool xhci_bluetooth_send_smp(
    uint16_t connection_handle, const uint8_t *smp_pdu,
    size_t smp_length) {
    if (smp_pdu == NULL || smp_length == 0U ||
        smp_length > NEXUS_BT_ACL_MAX_L2CAP_PDU - 4U)
        return false;
    uint8_t packet[NEXUS_BT_ACL_MAX_L2CAP_PDU] = {0U};
    packet[0] = (uint8_t)smp_length;
    packet[1] = (uint8_t)(smp_length >> 8);
    packet[2] = (uint8_t)NEXUS_BT_SMP_CID;
    packet[3] = (uint8_t)(NEXUS_BT_SMP_CID >> 8);
    for (size_t i = 0U; i < smp_length; ++i)
        packet[4U + i] = smp_pdu[i];
    return xhci_bluetooth_send_l2cap(
        connection_handle, packet, smp_length + 4U);
}

static bool xhci_bluetooth_att_error_requires_security(
    const struct nexus_bt_hogp_client *client,
    const uint8_t *att, size_t att_length) {
    if (client == NULL || att == NULL || att_length != 5U ||
        att[0] != 0x01U || att[1] != client->request_opcode) return false;
    return att[4] == 0x05U || /* Insufficient Authentication. */
           att[4] == 0x08U || /* Insufficient Authorization. */
           att[4] == 0x0CU || /* Insufficient Encryption Key Size. */
           att[4] == 0x0FU;   /* Insufficient Encryption. */
}

static bool xhci_bluetooth_begin_secure_connections(
    struct nexus_bt_hci_host *host,
    struct xhci_bluetooth_link *link);

static void xhci_bluetooth_process_l2cap(
    struct xhci_bluetooth_device *bluetooth,
    struct xhci_bluetooth_link *link,
    const uint8_t *pdu, size_t pdu_length) {
    if (bluetooth == NULL || link == NULL || pdu == NULL) return;
    if (!link->link.low_energy) {
        if (!link->classic_hid_active || !link->classic_encrypted) return;
        struct nexus_bt_l2cap_view l2cap = {0};
        if (!nexus_bt_l2cap_parse(pdu, pdu_length, &l2cap) ||
            !nexus_bt_classic_hid_owns_channel(
                &link->classic_hid, l2cap.channel_id)) return;
        struct nexus_bt_classic_hid_report report = {0};
        if (!nexus_bt_classic_hid_handle_l2cap(
                &link->classic_hid, pdu, pdu_length, &report)) {
            xhci_bluetooth_count_drop(bluetooth);
            return;
        }
        if (report.valid && report.keyboard) {
            input_usb_keyboard_report_state(
                &link->keyboard_state, report.keyboard_report);
        } else if (report.valid && report.mouse) {
            input_usb_mouse_event(&report.mouse_event);
            link->mouse_buttons = report.mouse_event.buttons;
        }
        return;
    }
    struct nexus_bt_l2cap_view l2cap = {0};
    if (!nexus_bt_l2cap_parse(pdu, pdu_length, &l2cap) ||
        l2cap.payload_length == 0U) return;

    if (l2cap.channel_id == NEXUS_BT_SMP_CID) {
        /* A peer Security Request starts LE security. The DisplayYesNo
         * Secure Connections flow permits Numeric Comparison when MITM is
         * requested and both IO capabilities allow it; unsupported passkey
         * and OOB requirements remain fail-closed. */
        if (l2cap.payload[0] == 0x0BU) {
            if (l2cap.payload_length != 2U) {
                xhci_bluetooth_count_drop(bluetooth);
                return;
            }
            /* DisplayYesNo supports Numeric Comparison when the peer asks
             * for MITM. NoInputNoOutput peers that do not request MITM still
             * negotiate encrypted Just Works. Unsupported passkey/OOB or
             * incompatible IO combinations are rejected by the SMP state
             * machine before HID input is enabled. */
            if (link->security_mode == XHCI_BT_SECURITY_NONE) {
                if (!xhci_bluetooth_begin_secure_connections(
                        &bluetooth->hci_host, link))
                    xhci_bluetooth_fail_pairing(
                        link, NEXUS_BT_SMP_REASON_PAIRING_NOT_SUPPORTED);
            }
            return;
        }

        if (link->security_mode == XHCI_BT_SECURITY_SECURE_CONNECTIONS) {
            uint8_t response[65U] = {0U};
            size_t response_length = 0U;
            bool generate_dhkey = false;
            bool start_encryption = false;
            bool fallback_legacy = false;
            if (!nexus_bt_smp_sc_handle_pdu(&link->smp_sc,
                    l2cap.payload, l2cap.payload_length,
                    response, sizeof(response), &response_length,
                    &generate_dhkey, &start_encryption, &fallback_legacy)) {
                xhci_bluetooth_count_drop(bluetooth);
                xhci_bluetooth_fail_pairing(
                    link, NEXUS_BT_SMP_REASON_INVALID_PARAMETERS);
                return;
            }
            if (fallback_legacy) {
                if (!xhci_bluetooth_begin_legacy_pairing_from_sc(
                        bluetooth, link))
                    xhci_bluetooth_fail_pairing(
                        link, NEXUS_BT_SMP_REASON_PAIRING_NOT_SUPPORTED);
                return;
            }
            if (response_length != 0U &&
                !xhci_bluetooth_queue_smp_response(
                    link, response, response_length)) {
                xhci_bluetooth_count_drop(bluetooth);
                xhci_bluetooth_fail_pairing(
                    link, NEXUS_BT_SMP_REASON_BUSY);
                return;
            }
            if (generate_dhkey) link->sc_dhkey_request_pending = true;
            if (start_encryption) link->start_encryption_pending = true;
            if (link->smp_sc.state == NEXUS_BT_SMP_SC_FAILED) {
                link->hogp.state = NEXUS_BT_HOGP_FAILED;
                link->hogp.awaiting_response = false;
                xhci_bluetooth_release_link_input(link);
            }
            return;
        }

        if (link->security_mode != XHCI_BT_SECURITY_LEGACY) {
            xhci_bluetooth_count_drop(bluetooth);
            return;
        }
        uint8_t response[17U] = {0U};
        size_t response_length = 0U;
        bool start_encryption = false;
        if (!nexus_bt_smp_handle_pdu(&link->smp,
                l2cap.payload, l2cap.payload_length,
                response, sizeof(response), &response_length,
                &start_encryption)) {
            xhci_bluetooth_count_drop(bluetooth);
            xhci_bluetooth_fail_pairing(
                link, NEXUS_BT_SMP_REASON_INVALID_PARAMETERS);
            return;
        }
        if (response_length != 0U &&
            !xhci_bluetooth_queue_smp_response(
                link, response, response_length)) {
            xhci_bluetooth_count_drop(bluetooth);
            xhci_bluetooth_fail_pairing(
                link, NEXUS_BT_SMP_REASON_BUSY);
            return;
        }
        if (start_encryption) link->start_encryption_pending = true;
        if (link->smp.state == NEXUS_BT_SMP_FAILED) {
            link->hogp.state = NEXUS_BT_HOGP_FAILED;
            link->hogp.awaiting_response = false;
            xhci_bluetooth_release_link_input(link);
            serial_write("USB Bluetooth: legacy pairing failed reason=");
            serial_write_hex(link->smp.failure_reason);
            serial_write("\r\n");
        }
        return;
    }
    if (l2cap.channel_id != NEXUS_BT_L2CAP_CID_ATT) return;
    if (link->security_mode == XHCI_BT_SECURITY_SECURE_CONNECTIONS &&
        link->smp_sc.state != NEXUS_BT_SMP_SC_ENCRYPTED) return;
    if (link->security_mode == XHCI_BT_SECURITY_LEGACY &&
        link->smp.state != NEXUS_BT_SMP_IDLE &&
        link->smp.state != NEXUS_BT_SMP_ENCRYPTED) return;

    const uint8_t opcode = l2cap.payload[0];
    if (opcode == NEXUS_BT_ATT_HANDLE_VALUE_NOTIFICATION ||
        opcode == NEXUS_BT_ATT_HANDLE_VALUE_INDICATION) {
        const bool encrypted =
            (link->security_mode == XHCI_BT_SECURITY_SECURE_CONNECTIONS &&
             link->smp_sc.state == NEXUS_BT_SMP_SC_ENCRYPTED) ||
            (link->security_mode == XHCI_BT_SECURITY_LEGACY &&
             link->smp.state == NEXUS_BT_SMP_ENCRYPTED);
        if (!encrypted) {
            /* Never deliver a wireless keyboard/mouse report before link
             * encryption, even when a peripheral incorrectly notifies before
             * the ATT CCCD write or before pairing has completed. */
            xhci_bluetooth_count_drop(bluetooth);
            if (link->security_mode == XHCI_BT_SECURITY_NONE &&
                !xhci_bluetooth_begin_secure_connections(
                    &bluetooth->hci_host, link))
                xhci_bluetooth_fail_pairing(
                    link, NEXUS_BT_SMP_REASON_PAIRING_NOT_SUPPORTED);
            return;
        }
        struct nexus_bt_hogp_input_report decoded = {0};
        if (nexus_bt_hogp_client_decode_notification(
                &link->hogp, &l2cap, &decoded)) {
            if (decoded.keyboard_valid) {
                input_usb_keyboard_bitmap_report_state(
                    &link->keyboard_state, decoded.keyboard_modifiers,
                    decoded.keyboard_usage_bitmap);
            }
            if (decoded.mouse_valid) {
                input_usb_mouse_event(&decoded.mouse_event);
                link->mouse_buttons = decoded.mouse_event.buttons;
            }
            if (decoded.gamepad_valid) {
                struct nexus_usb_gamepad_event gamepad = decoded.gamepad_event;
                /* HCI connection handles are unique for the lifetime of this
                 * controller session and distinguish concurrent BLE pads. */
                gamepad.device_id = (uint16_t)(
                    XHCI_BT_GAMEPAD_DEVICE_ID_PREFIX |
                    (link->link.handle & 0x0FFFU));
                input_usb_gamepad_event(&gamepad);
                link->gamepad_active = true;
            }
        }
        /* ATT indications require confirmation even when the value handle is
         * not an HID input report understood by this client. */
        if (opcode == NEXUS_BT_ATT_HANDLE_VALUE_INDICATION)
            link->indication_confirmation_pending = true;
        return;
    }

    if (link->hogp.awaiting_response) {
        if (xhci_bluetooth_att_error_requires_security(
                &link->hogp, l2cap.payload, l2cap.payload_length)) {
            if (link->security_mode == XHCI_BT_SECURITY_NONE) {
                if (!xhci_bluetooth_begin_secure_connections(
                        &bluetooth->hci_host, link)) {
                    xhci_bluetooth_count_drop(bluetooth);
                    link->hogp.state = NEXUS_BT_HOGP_FAILED;
                }
            } else {
                xhci_bluetooth_count_drop(bluetooth);
                link->hogp.state = NEXUS_BT_HOGP_FAILED;
            }
            return;
        }
        if (!nexus_bt_hogp_client_handle_response(
                &link->hogp, l2cap.payload, l2cap.payload_length)) {
            xhci_bluetooth_count_drop(bluetooth);
            return;
        }
        if (nexus_bt_hogp_client_is_ready(&link->hogp))
            serial_write("USB Bluetooth: HOGP input reports subscribed\r\n");
    }
}

static bool xhci_bluetooth_send_command(
    struct xhci_controller *xhci,
    struct xhci_bluetooth_device *bluetooth,
    uint16_t opcode, const uint8_t *parameters,
    uint8_t parameter_length);

static bool xhci_bluetooth_begin_secure_connections(
    struct nexus_bt_hci_host *host,
    struct xhci_bluetooth_link *link) {
    if (host == NULL || link == NULL || !link->active ||
        !link->link.low_energy || host->state != NEXUS_BT_HCI_HOST_READY ||
        link->security_mode != XHCI_BT_SECURITY_NONE) return false;
    bool address_valid = false;
    for (size_t i = 0U; i < sizeof(host->controller_address); ++i)
        address_valid = address_valid || host->controller_address[i] != 0U;
    if (!address_valid) return false;
    link->security_mode = XHCI_BT_SECURITY_SECURE_CONNECTIONS;
    link->sc_public_key_request_pending = true;
    link->security_deadline_tick =
        timer_ticks() + XHCI_BT_SMP_PAIRING_TIMEOUT_TICKS;
    link->hogp.awaiting_response = false;
    serial_write("USB Bluetooth: beginning LE Secure Connections; DisplayYesNo, no bonding; Numeric Comparison when requested\r\n");
    return true;
}



static bool xhci_bluetooth_start_le_encryption(
    struct xhci_controller *xhci,
    struct xhci_bluetooth_device *bluetooth,
    struct xhci_bluetooth_link *link) {
    if (xhci == NULL || bluetooth == NULL || link == NULL)
        return false;
    uint8_t key[16] = {0U};
    uint8_t random[8] = {0U};
    uint8_t command[40] = {0U};
    size_t command_length = 0U;
    bool key_ready = false;
    if (link->security_mode == XHCI_BT_SECURITY_SECURE_CONNECTIONS)
        key_ready = nexus_bt_smp_sc_get_ltk(&link->smp_sc, key);
    else if (link->security_mode == XHCI_BT_SECURITY_LEGACY)
        key_ready = nexus_bt_smp_get_stk(&link->smp, key);
    const bool built = key_ready &&
        nexus_bt_hci_build_le_start_encryption(
            link->link.handle, random, 0U, key,
            command, sizeof(command), &command_length) &&
        command_length == 32U &&
        xhci_bluetooth_send_command(xhci, bluetooth,
            NEXUS_BT_HCI_OPCODE_LE_START_ENCRYPTION,
            command + 4U, command[3]);
    volatile uint8_t *wipe_key = key;
    for (size_t i = 0U; i < sizeof(key); ++i) wipe_key[i] = 0U;
    if (built) {
        link->start_encryption_pending = false;
        link->encryption_command_sent = true;
        link->security_deadline_tick =
            timer_ticks() + XHCI_BT_SMP_ENCRYPTION_TIMEOUT_TICKS;
        serial_write("USB Bluetooth: LE Start Encryption submitted; waiting for Encryption Change\r\n");
    }
    return built;
}

static bool xhci_bluetooth_sc_crypto_busy(
    const struct xhci_bluetooth_device *bluetooth) {
    if (bluetooth == NULL) return false;
    for (size_t i = 0U; i < XHCI_BT_MAX_CONNECTIONS; ++i) {
        const struct xhci_bluetooth_link *link = &bluetooth->connections[i];
        if (link->active &&
            link->security_mode == XHCI_BT_SECURITY_SECURE_CONNECTIONS &&
            (link->sc_public_key_in_flight || link->sc_dhkey_in_flight))
            return true;
    }
    return false;
}

static void xhci_bluetooth_progress_hogp(
    struct xhci_controller *xhci,
    struct xhci_bluetooth_device *bluetooth) {
    if (xhci == NULL || bluetooth == NULL || !bluetooth->active ||
        bluetooth->hci_host.state != NEXUS_BT_HCI_HOST_READY ||
        bluetooth->bulk_out_active) return;
    for (size_t i = 0U; i < XHCI_BT_MAX_CONNECTIONS; ++i) {
        struct xhci_bluetooth_link *link = &bluetooth->connections[i];
        if (!link->active || !link->link.low_energy) continue;
        const bool sc_pending =
            link->security_mode == XHCI_BT_SECURITY_SECURE_CONNECTIONS &&
            link->smp_sc.state != NEXUS_BT_SMP_SC_ENCRYPTED &&
            link->smp_sc.state != NEXUS_BT_SMP_SC_FAILED;
        const bool legacy_pending =
            link->security_mode == XHCI_BT_SECURITY_LEGACY &&
            link->smp.state != NEXUS_BT_SMP_IDLE &&
            link->smp.state != NEXUS_BT_SMP_ENCRYPTED &&
            link->smp.state != NEXUS_BT_SMP_FAILED;
        if ((sc_pending || legacy_pending) &&
            link->security_deadline_tick != 0U &&
            timer_ticks() >= link->security_deadline_tick) {
            serial_write("USB Bluetooth: SMP pairing/encryption timed out; refusing HID input\r\n");
            xhci_bluetooth_fail_pairing(
                link, NEXUS_BT_SMP_REASON_UNSPECIFIED);
        }
        if (link->smp_tx_pending) {
            if (xhci_bluetooth_send_smp(link->link.handle,
                    link->smp_tx_pdu, link->smp_tx_length)) {
                link->smp_tx_pending = false;
                link->smp_tx_length = 0U;
            }
            return;
        }
        if (link->security_mode == XHCI_BT_SECURITY_SECURE_CONNECTIONS &&
            link->sc_public_key_request_pending &&
            bluetooth->hci_host.outstanding_opcode == 0U &&
            !xhci_bluetooth_sc_crypto_busy(bluetooth)) {
            uint8_t command[8U]; size_t command_length = 0U;
            if (nexus_bt_hci_build_le_read_local_p256_public_key(
                    command, sizeof(command), &command_length) &&
                command_length == 4U &&
                xhci_bluetooth_send_command(xhci, bluetooth,
                    NEXUS_BT_HCI_OPCODE_LE_READ_LOCAL_P256_PUBLIC_KEY,
                    NULL, 0U)) {
                link->sc_public_key_request_pending = false;
                link->sc_public_key_in_flight = true;
            } else {
                xhci_bluetooth_fail_pairing(
                    link, NEXUS_BT_SMP_REASON_PAIRING_NOT_SUPPORTED);
            }
            return;
        }
        if (link->security_mode == XHCI_BT_SECURITY_SECURE_CONNECTIONS &&
            link->sc_dhkey_request_pending &&
            bluetooth->hci_host.outstanding_opcode == 0U &&
            !xhci_bluetooth_sc_crypto_busy(bluetooth)) {
            uint8_t command[72U]; size_t command_length = 0U;
            if (nexus_bt_hci_build_le_generate_dhkey(
                    link->smp_sc.peer_public_key,
                    command, sizeof(command), &command_length) &&
                command_length == 68U &&
                xhci_bluetooth_send_command(xhci, bluetooth,
                    NEXUS_BT_HCI_OPCODE_LE_GENERATE_DHKEY,
                    command + 4U, command[3])) {
                link->sc_dhkey_request_pending = false;
                link->sc_dhkey_in_flight = true;
            } else {
                xhci_bluetooth_fail_pairing(
                    link, NEXUS_BT_SMP_REASON_DHKEY_CHECK_FAILED);
            }
            return;
        }
        if (link->start_encryption_pending &&
            ((link->security_mode == XHCI_BT_SECURITY_LEGACY &&
              link->smp.state == NEXUS_BT_SMP_ENCRYPTION_PENDING) ||
             (link->security_mode == XHCI_BT_SECURITY_SECURE_CONNECTIONS &&
              link->smp_sc.state == NEXUS_BT_SMP_SC_ENCRYPTION_PENDING))) {
            (void)xhci_bluetooth_start_le_encryption(
                xhci, bluetooth, link);
            return;
        }
        if (link->security_mode == XHCI_BT_SECURITY_SECURE_CONNECTIONS &&
            link->smp_sc.state != NEXUS_BT_SMP_SC_ENCRYPTED) continue;
        if (link->security_mode == XHCI_BT_SECURITY_LEGACY &&
            link->smp.state != NEXUS_BT_SMP_IDLE &&
            link->smp.state != NEXUS_BT_SMP_ENCRYPTED) continue;
        if (link->indication_confirmation_pending) {
            const uint8_t confirmation = 0x1EU;
            if (xhci_bluetooth_send_att(
                    link->link.handle, &confirmation, 1U))
                link->indication_confirmation_pending = false;
            return;
        }
        if (link->hogp.awaiting_response ||
            link->hogp.state == NEXUS_BT_HOGP_READY ||
            link->hogp.state == NEXUS_BT_HOGP_FAILED ||
            link->hogp.state == NEXUS_BT_HOGP_IDLE) continue;

        /* Discover the HID service and Report Map without granting input
         * access, but require an encrypted LE link before subscribing to
         * input reports. This avoids accepting unauthenticated plaintext HID
         * notifications from peripherals that omit ATT permission errors. */
        if (link->hogp.state == NEXUS_BT_HOGP_CCCD_WRITE_PENDING &&
            link->security_mode == XHCI_BT_SECURITY_NONE) {
            if (!xhci_bluetooth_begin_secure_connections(
                    &bluetooth->hci_host, link)) {
                xhci_bluetooth_fail_pairing(
                    link, NEXUS_BT_SMP_REASON_PAIRING_NOT_SUPPORTED);
            }
            return;
        }
        if (link->hogp.state == NEXUS_BT_HOGP_CCCD_WRITE_PENDING &&
            ((link->security_mode == XHCI_BT_SECURITY_SECURE_CONNECTIONS &&
              link->smp_sc.state != NEXUS_BT_SMP_SC_ENCRYPTED) ||
             (link->security_mode == XHCI_BT_SECURITY_LEGACY &&
              link->smp.state != NEXUS_BT_SMP_ENCRYPTED)))
            continue;

        const enum nexus_bt_hogp_state pending_state = link->hogp.state;
        uint8_t att[ NEXUS_BT_HOGP_MAX_MTU ];
        size_t att_length = 0U;
        if (!nexus_bt_hogp_client_next_request(
                &link->hogp, att, sizeof(att), &att_length)) {
            if (link->hogp.state == NEXUS_BT_HOGP_FAILED)
                xhci_bluetooth_count_drop(bluetooth);
            continue;
        }
        if (!xhci_bluetooth_send_att(
                link->link.handle, att, att_length)) {
            /* The adapter's single bulk-OUT ring may still be in flight.
             * Restore the pending state and retry after its completion. */
            link->hogp.state = pending_state;
            link->hogp.awaiting_response = false;
            link->hogp.request_opcode = 0U;
        }
        return;
    }
}

static void xhci_bluetooth_progress_classic_hid(
    struct xhci_bluetooth_device *bluetooth) {
    if (bluetooth == NULL || !bluetooth->active ||
        bluetooth->bulk_out_active || bluetooth->classic_hid_tx_active)
        return;
    for (size_t i = 0U; i < XHCI_BT_MAX_CONNECTIONS; ++i) {
        struct xhci_bluetooth_link *link = &bluetooth->connections[i];
        if (!link->active || link->link.low_energy ||
            !link->classic_encrypted || !link->classic_hid_active)
            continue;

        uint16_t remote_cid = 0U;
        uint8_t payload[NEXUS_BT_CLASSIC_HID_MAX_CONTROL_PDU] = {0U};
        size_t payload_length = 0U;
        if (!nexus_bt_classic_hid_next_tx(&link->classic_hid,
                &remote_cid, payload, sizeof(payload), &payload_length))
            continue;
        if (remote_cid == 0U || payload_length == 0U ||
            payload_length > sizeof(payload)) {
            nexus_bt_classic_hid_tx_complete(&link->classic_hid, false);
            xhci_bluetooth_count_drop(bluetooth);
            return;
        }

        uint8_t l2cap[NEXUS_BT_CLASSIC_HID_MAX_CONTROL_PDU + 4U] = {0U};
        l2cap[0] = (uint8_t)payload_length;
        l2cap[1] = (uint8_t)(payload_length >> 8);
        l2cap[2] = (uint8_t)remote_cid;
        l2cap[3] = (uint8_t)(remote_cid >> 8);
        for (size_t j = 0U; j < payload_length; ++j)
            l2cap[4U + j] = payload[j];
        if (xhci_bluetooth_send_l2cap(
                link->link.handle, l2cap, payload_length + 4U)) {
            bluetooth->classic_hid_tx_active = true;
            bluetooth->classic_hid_tx_handle = link->link.handle;
        } else {
            nexus_bt_classic_hid_tx_complete(&link->classic_hid, false);
        }
        return;
    }
}

static void xhci_bluetooth_queue_l2cap(
    struct xhci_bluetooth_device *bluetooth,
    struct xhci_bluetooth_link *link) {
    if (bluetooth == NULL || link == NULL) return;
    uint8_t complete[NEXUS_BT_ACL_MAX_L2CAP_PDU];
    size_t length = 0U;
    if (!nexus_bt_acl_reassembler_read(&link->reassembler,
            complete, sizeof(complete), &length) ||
        length > UINT16_MAX) {
        xhci_bluetooth_count_drop(bluetooth);
        return;
    }

    struct nexus_bt_l2cap_view l2cap = {0};
    if (!nexus_bt_l2cap_parse(complete, length, &l2cap) ||
        l2cap.payload_length == 0U) {
        xhci_bluetooth_count_drop(bluetooth);
        return;
    }

    bool consumed_internally = false;
    if (link->link.low_energy) {
        consumed_internally =
            nexus_bt_l2cap_channel_is_internal(l2cap.channel_id);
    } else if (link->classic_hid_active && link->classic_encrypted) {
        consumed_internally = nexus_bt_classic_hid_owns_channel(
            &link->classic_hid, l2cap.channel_id);
    }
    if (consumed_internally) {
        xhci_bluetooth_process_l2cap(bluetooth, link, complete, length);
        return;
    }

    /* Only non-HID L2CAP traffic is exposed to generic OS protocol clients.
     * ATT/SMP/HIDP packets are consumed by their in-kernel state machines and
     * must not fill this bounded queue when a mouse streams reports. */
    const uint8_t next = (uint8_t)(
        (bluetooth->queue_tail + 1U) % XHCI_BT_PDU_QUEUE_DEPTH);
    if (next == bluetooth->queue_head) {
        xhci_bluetooth_count_drop(bluetooth);
        return;
    }
    struct xhci_bluetooth_pdu *item =
        &bluetooth->receive_queue[bluetooth->queue_tail];
    item->connection_handle = link->link.handle;
    item->length = (uint16_t)length;
    for (size_t i = 0U; i < length; ++i) item->bytes[i] = complete[i];
    bluetooth->queue_tail = next;
}

static bool xhci_bluetooth_send_command(
    struct xhci_controller *xhci,
    struct xhci_bluetooth_device *bluetooth,
    uint16_t opcode, const uint8_t *parameters,
    uint8_t parameter_length) {
    if (xhci == NULL || bluetooth == NULL || !bluetooth->active ||
        bluetooth->hci_host.state != NEXUS_BT_HCI_HOST_READY) return false;
    uint8_t packet[260U];
    size_t packet_length = 0U;
    if (!nexus_bt_hci_host_send_command(&bluetooth->hci_host,
            opcode, parameters, parameter_length,
            packet, sizeof(packet), &packet_length)) return false;
    if (packet_length < 4U || packet[0] != NEXUS_BT_HCI_PACKET_COMMAND ||
        !xhci_control_transfer(xhci, &bluetooth->usb_device,
            0x20U, 0x00U, 0U, bluetooth->interface_number,
            packet + 1U, (uint16_t)(packet_length - 1U))) {
        bluetooth->hci_host.state = NEXUS_BT_HCI_HOST_FAILED;
        bluetooth->hci_host.outstanding_opcode = 0U;
        serial_write("USB Bluetooth: HCI command submission failed opcode=");
        serial_write_hex(opcode);
        serial_write("\r\n");
        return false;
    }
    return true;
}


static struct xhci_bluetooth_link *xhci_bluetooth_find_classic_link_address(
    struct xhci_bluetooth_device *bluetooth, const uint8_t address[6]) {
    if (bluetooth == NULL || address == NULL) return NULL;
    for (size_t i = 0U; i < XHCI_BT_MAX_CONNECTIONS; ++i) {
        struct xhci_bluetooth_link *link = &bluetooth->connections[i];
        if (link->active && !link->link.low_energy &&
            memcmp(link->link.peer_address, address, 6U) == 0)
            return link;
    }
    return NULL;
}

static struct xhci_bluetooth_classic_key *xhci_bluetooth_find_classic_key(
    struct xhci_bluetooth_device *bluetooth, const uint8_t address[6]) {
    if (bluetooth == NULL || address == NULL) return NULL;
    for (size_t i = 0U; i < XHCI_BT_CLASSIC_KEY_SLOTS; ++i) {
        struct xhci_bluetooth_classic_key *key = &bluetooth->classic_keys[i];
        if (key->active && memcmp(key->address, address, 6U) == 0)
            return key;
    }
    return NULL;
}

static bool xhci_bluetooth_store_classic_key(
    struct xhci_bluetooth_device *bluetooth,
    const uint8_t address[6], const uint8_t key_bytes[16],
    uint8_t key_type) {
    if (bluetooth == NULL || address == NULL || key_bytes == NULL ||
        !nexus_bt_hci_classic_link_key_meets_requirement(key_type, false))
        return false; /* SSP unauthenticated/authenticated P-192/P-256 only. */
    struct xhci_bluetooth_classic_key *slot =
        xhci_bluetooth_find_classic_key(bluetooth, address);
    if (slot == NULL) {
        for (size_t i = 0U; i < XHCI_BT_CLASSIC_KEY_SLOTS; ++i) {
            if (!bluetooth->classic_keys[i].active) {
                slot = &bluetooth->classic_keys[i];
                break;
            }
        }
    }
    if (slot == NULL) return false;
    *slot = (struct xhci_bluetooth_classic_key){0};
    slot->active = true;
    for (size_t i = 0U; i < 6U; ++i) slot->address[i] = address[i];
    for (size_t i = 0U; i < 16U; ++i) slot->key[i] = key_bytes[i];
    slot->key_type = key_type;
    return true;
}

static void xhci_bluetooth_remove_classic_key(
    struct xhci_bluetooth_classic_key *key) {
    if (key == NULL) return;
    volatile uint8_t *wipe = (volatile uint8_t *)key;
    for (size_t i = 0U; i < sizeof(*key); ++i) wipe[i] = 0U;
}

static void xhci_bluetooth_clear_classic_keys(
    struct xhci_bluetooth_device *bluetooth) {
    if (bluetooth == NULL) return;
    for (size_t i = 0U; i < XHCI_BT_CLASSIC_KEY_SLOTS; ++i)
        xhci_bluetooth_remove_classic_key(&bluetooth->classic_keys[i]);
}

static void xhci_bluetooth_fail_classic_security(
    struct xhci_bluetooth_device *bluetooth,
    struct xhci_bluetooth_link *link) {
    if (bluetooth == NULL || link == NULL) return;
    link->classic_pairing_failed = true;
    link->classic_auth_request_pending = false;
    link->classic_auth_request_sent = false;
    link->classic_security_command_in_flight = false;
    link->classic_authenticated = false;
    link->classic_waiting_ssp = false;
    link->classic_io_capability_sent = false;
    link->classic_peer_io_capability_seen = false;
    link->classic_peer_io_capability = 0U;
    link->classic_numeric_confirmation_pending = false;
    link->classic_numeric_value = 0U;
    link->classic_key_type = 0xFFU;
    link->classic_peer_mitm_required = false;
    link->classic_peer_bonding_required = false;
    link->classic_peer_oob_present = false;
    link->classic_user_confirmed = false;
    link->classic_simple_pairing_complete = false;
    link->classic_encryption_command_sent = false;
    link->classic_security_deadline_tick = 0U;
    link->classic_encrypted = false;
    link->link.encrypted = false;
    link->classic_hid_active = false;
    xhci_bluetooth_release_link_input(link);
    nexus_bt_classic_hid_init(&link->classic_hid);
    struct xhci_bluetooth_classic_key *key =
        xhci_bluetooth_find_classic_key(
            bluetooth, link->link.peer_address);
    if (key != NULL) xhci_bluetooth_remove_classic_key(key);
    link->classic_key_ready = false;
    serial_write("USB Bluetooth: Classic SSP rejected/failed; HIDP input remains disabled\r\n");
}

static bool xhci_bluetooth_send_classic_built_command(
    struct xhci_controller *xhci,
    struct xhci_bluetooth_device *bluetooth,
    const uint8_t *packet, size_t packet_length) {
    if (xhci == NULL || bluetooth == NULL || packet == NULL ||
        packet_length < 4U || packet[0] != NEXUS_BT_HCI_PACKET_COMMAND ||
        packet_length != 4U + packet[3]) return false;
    const uint16_t opcode = (uint16_t)(
        packet[1] | ((uint16_t)packet[2] << 8));
    return xhci_bluetooth_send_command(xhci, bluetooth, opcode,
        packet + 4U, packet[3]);
}

static bool xhci_bluetooth_send_classic_command_for_link(
    struct xhci_controller *xhci,
    struct xhci_bluetooth_device *bluetooth,
    struct xhci_bluetooth_link *link,
    const uint8_t *packet, size_t packet_length) {
    if (!xhci_bluetooth_send_classic_built_command(
            xhci, bluetooth, packet, packet_length)) return false;
    if (link != NULL) link->classic_security_command_in_flight = true;
    return true;
}

static bool xhci_bluetooth_progress_classic_security(
    struct xhci_controller *xhci,
    struct xhci_bluetooth_device *bluetooth) {
    if (xhci == NULL || bluetooth == NULL || !bluetooth->active)
        return false;
    /* Pairing timeout must also fire if the controller stops returning
     * Command Status/Complete for an in-flight SSP command. */
    for (size_t i = 0U; i < XHCI_BT_MAX_CONNECTIONS; ++i) {
        struct xhci_bluetooth_link *link = &bluetooth->connections[i];
        if (link->active && !link->link.low_energy &&
            !link->classic_encrypted && !link->classic_pairing_failed &&
            link->classic_security_deadline_tick != 0U &&
            timer_ticks() > link->classic_security_deadline_tick) {
            xhci_bluetooth_fail_classic_security(bluetooth, link);
            bluetooth->hci_host.state = NEXUS_BT_HCI_HOST_FAILED;
            bluetooth->hci_host.outstanding_opcode = 0U;
            serial_write("USB Bluetooth: Classic SSP timeout; adapter HCI transport stopped safely\r\n");
            return true;
        }
    }
    if (bluetooth->hci_host.state != NEXUS_BT_HCI_HOST_READY ||
        bluetooth->hci_host.outstanding_opcode != 0U ||
        bluetooth->bulk_out_active) return false;
    for (size_t i = 0U; i < XHCI_BT_MAX_CONNECTIONS; ++i) {
        struct xhci_bluetooth_link *link = &bluetooth->connections[i];
        if (!link->active || link->link.low_energy ||
            link->classic_encrypted || link->classic_pairing_failed)
            continue;
        if (link->classic_security_deadline_tick != 0U &&
            timer_ticks() > link->classic_security_deadline_tick) {
            xhci_bluetooth_fail_classic_security(bluetooth, link);
            return true;
        }

        uint8_t packet[40U] = {0U};
        size_t length = 0U;
        bool built = false;
        uint16_t opcode = 0U;
        if (link->classic_auth_request_pending) {
            built = nexus_bt_hci_build_authentication_requested(
                link->link.handle, packet, sizeof(packet), &length);
            opcode = NEXUS_BT_HCI_OPCODE_AUTHENTICATION_REQUESTED;
        } else if (link->classic_authenticated && link->classic_key_ready &&
                   (!link->classic_waiting_ssp ||
                    link->classic_simple_pairing_complete) &&
                   !link->classic_encryption_command_sent) {
            built = nexus_bt_hci_build_set_connection_encryption(
                link->link.handle, true, packet, sizeof(packet), &length);
            opcode = NEXUS_BT_HCI_OPCODE_SET_CONNECTION_ENCRYPTION;
        } else {
            continue;
        }
        if (!built || length < 4U ||
            packet[0] != NEXUS_BT_HCI_PACKET_COMMAND ||
            !xhci_bluetooth_send_command(xhci, bluetooth, opcode,
                packet + 4U, packet[3])) {
            xhci_bluetooth_fail_classic_security(bluetooth, link);
            return true;
        }
        link->classic_security_command_in_flight = true;
        if (opcode == NEXUS_BT_HCI_OPCODE_AUTHENTICATION_REQUESTED) {
            link->classic_auth_request_pending = false;
            link->classic_auth_request_sent = true;
            serial_write("USB Bluetooth: Classic SSP authentication requested; Numeric Comparison when peer requests MITM, Just Works otherwise\r\n");
        } else {
            link->classic_encryption_command_sent = true;
            serial_write("USB Bluetooth: Classic authentication complete; requesting link encryption\r\n");
        }
        return true;
    }
    return false;
}

static void xhci_bluetooth_queue_advertisement(
    struct xhci_bluetooth_device *bluetooth,
    const struct nexus_bt_hci_advertisement *advertisement) {
    if (bluetooth == NULL || advertisement == NULL) return;
    const uint8_t next = (uint8_t)(
        (bluetooth->advertisement_tail + 1U) &
        (XHCI_BT_ADV_QUEUE_DEPTH - 1U));
    if (next == bluetooth->advertisement_head) {
        xhci_bluetooth_count_drop(bluetooth);
        return;
    }
    bluetooth->advertisements[bluetooth->advertisement_tail] =
        *advertisement;
    bluetooth->advertisement_tail = next;
}

static void xhci_bluetooth_discovery_progress(
    struct xhci_controller *xhci,
    struct xhci_bluetooth_device *bluetooth) {
    if (xhci == NULL || bluetooth == NULL || !bluetooth->active ||
        bluetooth->hci_host.state != NEXUS_BT_HCI_HOST_READY ||
        bluetooth->hci_host.outstanding_opcode != 0U) return;

    if (bluetooth->classic_inquiry_request_pending ||
        bluetooth->classic_connect_request_pending) {
        if (bluetooth->scan_state == XHCI_BT_SCAN_EVENT_MASK_PENDING ||
            bluetooth->scan_state == XHCI_BT_SCAN_EVENT_MASK_IN_FLIGHT ||
            bluetooth->scan_state == XHCI_BT_SCAN_LE_EVENT_MASK_PENDING ||
            bluetooth->scan_state == XHCI_BT_SCAN_LE_EVENT_MASK_IN_FLIGHT ||
            bluetooth->scan_state == XHCI_BT_SCAN_EXT_PARAMETERS_PENDING ||
            bluetooth->scan_state == XHCI_BT_SCAN_EXT_PARAMETERS_IN_FLIGHT ||
            bluetooth->scan_state == XHCI_BT_SCAN_EXT_ENABLE_PENDING ||
            bluetooth->scan_state == XHCI_BT_SCAN_EXT_ENABLE_IN_FLIGHT ||
            bluetooth->scan_state == XHCI_BT_SCAN_PARAMETERS_PENDING ||
            bluetooth->scan_state == XHCI_BT_SCAN_PARAMETERS_IN_FLIGHT)
            return;
        if (bluetooth->scan_state == XHCI_BT_SCAN_ACTIVE)
            bluetooth->scan_state = bluetooth->extended_scan_supported
                ? XHCI_BT_SCAN_EXT_DISABLE_PENDING : XHCI_BT_SCAN_DISABLE_PENDING;
        else if (bluetooth->scan_state == XHCI_BT_SCAN_ENABLE_PENDING ||
                 bluetooth->scan_state == XHCI_BT_SCAN_EXT_ENABLE_PENDING)
            bluetooth->scan_state = XHCI_BT_SCAN_DISABLED;
        else if (bluetooth->scan_state != XHCI_BT_SCAN_DISABLED &&
                 bluetooth->scan_state != XHCI_BT_SCAN_DISABLE_PENDING &&
                 bluetooth->scan_state != XHCI_BT_SCAN_EXT_DISABLE_PENDING)
            return;

        if (bluetooth->scan_state == XHCI_BT_SCAN_DISABLED) {
            uint8_t classic_command[32U] = {0U};
            size_t classic_length = 0U;
            uint16_t classic_opcode = 0U;
            bool built = false;
            if (bluetooth->classic_inquiry_request_pending) {
                built = nexus_bt_hci_build_inquiry(0x08U,
                    NEXUS_BT_HCI_MAX_CLASSIC_RESULTS,
                    classic_command, sizeof(classic_command),
                    &classic_length);
                classic_opcode = NEXUS_BT_HCI_OPCODE_INQUIRY;
            } else {
                const struct nexus_bt_hci_classic_device *peer =
                    &bluetooth->classic_connect_target;
                const uint16_t clock_offset =
                    (uint16_t)(peer->clock_offset | 0x8000U);
                built = nexus_bt_hci_build_create_connection(
                    peer->address, 0xCC18U,
                    peer->page_scan_repetition_mode, clock_offset, false,
                    classic_command, sizeof(classic_command),
                    &classic_length);
                classic_opcode = NEXUS_BT_HCI_OPCODE_CREATE_CONNECTION;
            }
            if (!built || classic_length < 4U ||
                classic_command[0] != NEXUS_BT_HCI_PACKET_COMMAND ||
                !xhci_bluetooth_send_command(xhci, bluetooth,
                    classic_opcode, classic_command + 4U,
                    classic_command[3])) {
                bluetooth->classic_inquiry_request_pending = false;
                bluetooth->classic_connect_request_pending = false;
                bluetooth->scan_state = bluetooth->extended_scan_supported
                    ? XHCI_BT_SCAN_EXT_ENABLE_PENDING : XHCI_BT_SCAN_ENABLE_PENDING;
                xhci_bluetooth_count_drop(bluetooth);
                return;
            }
            if (classic_opcode == NEXUS_BT_HCI_OPCODE_INQUIRY) {
                bluetooth->classic_inquiry_request_pending = false;
                bluetooth->classic_inquiry_active = true;
                bluetooth->classic_device_count = 0U;
                serial_write("USB Bluetooth: BR/EDR Inquiry started\r\n");
            } else {
                bluetooth->classic_connect_request_pending = false;
                bluetooth->classic_connect_pending = true;
                serial_write("USB Bluetooth: BR/EDR connection requested; input awaits encrypted link\r\n");
            }
            return;
        }
    }

    uint8_t packet[260U];
    size_t packet_length = 0U;
    bool built = false;
    uint16_t opcode = 0U;
    switch (bluetooth->scan_state) {
        case XHCI_BT_SCAN_EVENT_MASK_PENDING:
            built = nexus_bt_hci_build_set_event_mask(
                XHCI_BT_HCI_EVENT_MASK, packet, sizeof(packet),
                &packet_length);
            opcode = NEXUS_BT_HCI_OPCODE_SET_EVENT_MASK;
            break;
        case XHCI_BT_SCAN_LE_EVENT_MASK_PENDING:
            built = nexus_bt_hci_build_le_set_event_mask(
                XHCI_BT_LE_EVENT_MASK, packet, sizeof(packet),
                &packet_length);
            opcode = NEXUS_BT_HCI_OPCODE_LE_SET_EVENT_MASK;
            break;
        case XHCI_BT_SCAN_EXT_PARAMETERS_PENDING:
            built = nexus_bt_hci_build_le_extended_scan_parameters_phy_mask(
                0U, 0U, 0x05U, 0U, 0x0060U, 0x0030U,
                packet, sizeof(packet), &packet_length);
            opcode = NEXUS_BT_HCI_OPCODE_LE_SET_EXTENDED_SCAN_PARAMETERS;
            break;
        case XHCI_BT_SCAN_EXT_ENABLE_PENDING:
        case XHCI_BT_SCAN_EXT_DISABLE_PENDING:
            built = nexus_bt_hci_build_le_extended_scan_enable(
                bluetooth->scan_state == XHCI_BT_SCAN_EXT_ENABLE_PENDING,
                true, 0U, 0U, packet, sizeof(packet), &packet_length);
            opcode = NEXUS_BT_HCI_OPCODE_LE_SET_EXTENDED_SCAN_ENABLE;
            break;
        case XHCI_BT_SCAN_PARAMETERS_PENDING:
            built = nexus_bt_hci_build_le_scan_parameters(
                0U, 0x0060U, 0x0030U, 0U, 0U,
                packet, sizeof(packet), &packet_length);
            opcode = NEXUS_BT_HCI_OPCODE_LE_SET_SCAN_PARAMETERS;
            break;
        case XHCI_BT_SCAN_ENABLE_PENDING:
        case XHCI_BT_SCAN_DISABLE_PENDING:
            built = nexus_bt_hci_build_le_scan_enable(
                bluetooth->scan_state == XHCI_BT_SCAN_ENABLE_PENDING,
                true, packet, sizeof(packet), &packet_length);
            opcode = NEXUS_BT_HCI_OPCODE_LE_SET_SCAN_ENABLE;
            break;
        case XHCI_BT_SCAN_CONNECT_PENDING:
            if (bluetooth->peer_is_extended) {
                built = nexus_bt_hci_build_le_extended_create_connection_phy_mask(
                    0U, 0U, bluetooth->peer_address_type,
                    bluetooth->peer_address, 0x05U,
                    0x0060U, 0x0030U, 0x0018U, 0x0028U,
                    0U, 0x01F4U, packet, sizeof(packet), &packet_length);
                opcode = NEXUS_BT_HCI_OPCODE_LE_EXTENDED_CREATE_CONNECTION;
            } else {
                built = nexus_bt_hci_build_le_create_connection(
                    0x0060U, 0x0030U, 0U,
                    bluetooth->peer_address_type, bluetooth->peer_address,
                    0U, 0x0018U, 0x0028U, 0U, 0x01F4U,
                    0U, 0U, packet, sizeof(packet), &packet_length);
                opcode = NEXUS_BT_HCI_OPCODE_LE_CREATE_CONNECTION;
            }
            break;
        default:
            return;
    }
    if (!built || packet_length < 4U ||
        packet[0] != NEXUS_BT_HCI_PACKET_COMMAND ||
        !xhci_bluetooth_send_command(xhci, bluetooth, opcode,
            packet + 4U, packet[3])) {
        bluetooth->scan_state = XHCI_BT_SCAN_FAILED;
        xhci_bluetooth_count_drop(bluetooth);
        return;
    }
    if (opcode == NEXUS_BT_HCI_OPCODE_AUTHENTICATION_REQUESTED ||
        opcode == NEXUS_BT_HCI_OPCODE_SET_CONNECTION_ENCRYPTION ||
        opcode == NEXUS_BT_HCI_OPCODE_LINK_KEY_REQUEST_REPLY ||
        opcode == NEXUS_BT_HCI_OPCODE_LINK_KEY_REQUEST_NEGATIVE_REPLY ||
        opcode == NEXUS_BT_HCI_OPCODE_IO_CAPABILITY_REQUEST_REPLY ||
        opcode == NEXUS_BT_HCI_OPCODE_IO_CAPABILITY_REQUEST_NEGATIVE_REPLY ||
        opcode == NEXUS_BT_HCI_OPCODE_USER_CONFIRMATION_REQUEST_REPLY ||
        opcode == NEXUS_BT_HCI_OPCODE_USER_CONFIRMATION_REQUEST_NEGATIVE_REPLY ||
        opcode == NEXUS_BT_HCI_OPCODE_USER_PASSKEY_REQUEST_NEGATIVE_REPLY) {
        for (size_t i = 0U; i < XHCI_BT_MAX_CONNECTIONS; ++i) {
            struct xhci_bluetooth_link *link = &bluetooth->connections[i];
            if (link->active && !link->link.low_energy &&
                link->classic_security_command_in_flight)
                link->classic_security_command_in_flight = false;
        }
        return;
    }
    switch (opcode) {
        case NEXUS_BT_HCI_OPCODE_SET_EVENT_MASK:
            bluetooth->scan_state = XHCI_BT_SCAN_EVENT_MASK_IN_FLIGHT;
            break;
        case NEXUS_BT_HCI_OPCODE_LE_SET_EVENT_MASK:
            bluetooth->scan_state = XHCI_BT_SCAN_LE_EVENT_MASK_IN_FLIGHT;
            break;
        case NEXUS_BT_HCI_OPCODE_LE_SET_EXTENDED_SCAN_PARAMETERS:
            bluetooth->scan_state = XHCI_BT_SCAN_EXT_PARAMETERS_IN_FLIGHT;
            break;
        case NEXUS_BT_HCI_OPCODE_LE_SET_EXTENDED_SCAN_ENABLE:
            bluetooth->scan_state =
                bluetooth->scan_state == XHCI_BT_SCAN_EXT_DISABLE_PENDING
                    ? XHCI_BT_SCAN_EXT_DISABLE_IN_FLIGHT
                    : XHCI_BT_SCAN_EXT_ENABLE_IN_FLIGHT;
            break;
        case NEXUS_BT_HCI_OPCODE_LE_SET_SCAN_PARAMETERS:
            bluetooth->scan_state = XHCI_BT_SCAN_PARAMETERS_IN_FLIGHT;
            break;
        case NEXUS_BT_HCI_OPCODE_LE_SET_SCAN_ENABLE:
            bluetooth->scan_state =
                bluetooth->scan_state == XHCI_BT_SCAN_DISABLE_PENDING
                    ? XHCI_BT_SCAN_DISABLE_IN_FLIGHT
                    : XHCI_BT_SCAN_ENABLE_IN_FLIGHT;
            break;
        case NEXUS_BT_HCI_OPCODE_LE_CREATE_CONNECTION:
        case NEXUS_BT_HCI_OPCODE_LE_EXTENDED_CREATE_CONNECTION:
            bluetooth->scan_state = XHCI_BT_SCAN_CONNECT_IN_FLIGHT;
            break;
        default:
            bluetooth->scan_state = XHCI_BT_SCAN_FAILED;
            break;
    }
}

static void xhci_bluetooth_process_command_result(
    struct xhci_bluetooth_device *bluetooth) {
    if (bluetooth == NULL ||
        bluetooth->hci_host.last_completed_opcode == 0U) return;
    const uint16_t opcode = bluetooth->hci_host.last_completed_opcode;
    const uint8_t status = bluetooth->hci_host.last_command_status;
    bluetooth->hci_host.last_completed_opcode = 0U;
    bluetooth->hci_host.last_command_status = 0xFFU;
    if (status != 0U) {
        if ((opcode == NEXUS_BT_HCI_OPCODE_LE_SET_EXTENDED_SCAN_PARAMETERS ||
             opcode == NEXUS_BT_HCI_OPCODE_LE_SET_EXTENDED_SCAN_ENABLE) &&
            (status == 0x01U || status == 0x11U)) {
            bluetooth->extended_scan_supported = false;
            bluetooth->extended_scan_attempted = true;
            bluetooth->scan_state = XHCI_BT_SCAN_PARAMETERS_PENDING;
            serial_write("USB Bluetooth: extended scanning unsupported; falling back to legacy LE scan\r\n");
            return;
        }
        if (opcode == NEXUS_BT_HCI_OPCODE_LE_EXTENDED_CREATE_CONNECTION) {
            bluetooth->peer_is_extended = false;
            bluetooth->scan_state = bluetooth->extended_scan_supported
                ? XHCI_BT_SCAN_EXT_ENABLE_PENDING : XHCI_BT_SCAN_ENABLE_PENDING;
            serial_write("USB Bluetooth: extended connection failed; discovery resumed\r\n");
            return;
        }
        if (opcode == NEXUS_BT_HCI_OPCODE_AUTHENTICATION_REQUESTED ||
            opcode == NEXUS_BT_HCI_OPCODE_SET_CONNECTION_ENCRYPTION ||
            opcode == NEXUS_BT_HCI_OPCODE_LINK_KEY_REQUEST_REPLY ||
            opcode == NEXUS_BT_HCI_OPCODE_LINK_KEY_REQUEST_NEGATIVE_REPLY ||
            opcode == NEXUS_BT_HCI_OPCODE_IO_CAPABILITY_REQUEST_REPLY ||
            opcode == NEXUS_BT_HCI_OPCODE_IO_CAPABILITY_REQUEST_NEGATIVE_REPLY ||
            opcode == NEXUS_BT_HCI_OPCODE_USER_CONFIRMATION_REQUEST_REPLY ||
            opcode == NEXUS_BT_HCI_OPCODE_USER_CONFIRMATION_REQUEST_NEGATIVE_REPLY ||
            opcode == NEXUS_BT_HCI_OPCODE_USER_PASSKEY_REQUEST_NEGATIVE_REPLY) {
            for (size_t i = 0U; i < XHCI_BT_MAX_CONNECTIONS; ++i) {
                struct xhci_bluetooth_link *link =
                    &bluetooth->connections[i];
                if (link->active && !link->link.low_energy &&
                    link->classic_security_command_in_flight) {
                    link->classic_security_command_in_flight = false;
                    xhci_bluetooth_fail_classic_security(bluetooth, link);
                }
            }
            serial_write("USB Bluetooth: Classic SSP HCI command failed status=");
            serial_write_hex(status);
            serial_write("\r\n");
            return;
        }
        if (opcode == NEXUS_BT_HCI_OPCODE_LE_READ_LOCAL_P256_PUBLIC_KEY ||
            opcode == NEXUS_BT_HCI_OPCODE_LE_GENERATE_DHKEY) {
            for (size_t i = 0U; i < XHCI_BT_MAX_CONNECTIONS; ++i) {
                struct xhci_bluetooth_link *link = &bluetooth->connections[i];
                if (!link->active ||
                    link->security_mode != XHCI_BT_SECURITY_SECURE_CONNECTIONS)
                    continue;
                if ((opcode == NEXUS_BT_HCI_OPCODE_LE_READ_LOCAL_P256_PUBLIC_KEY &&
                     link->sc_public_key_in_flight) ||
                    (opcode == NEXUS_BT_HCI_OPCODE_LE_GENERATE_DHKEY &&
                     link->sc_dhkey_in_flight))
                    xhci_bluetooth_fail_pairing(
                        link, NEXUS_BT_SMP_REASON_PAIRING_NOT_SUPPORTED);
            }
            serial_write("USB Bluetooth: Secure Connections controller crypto command rejected\r\n");
            return;
        }
        if (opcode == NEXUS_BT_HCI_OPCODE_LE_START_ENCRYPTION) {
            for (size_t i = 0U; i < XHCI_BT_MAX_CONNECTIONS; ++i) {
                struct xhci_bluetooth_link *link =
                    &bluetooth->connections[i];
                if (!link->active || !link->encryption_command_sent)
                    continue;
                if (link->security_mode == XHCI_BT_SECURITY_SECURE_CONNECTIONS &&
                    link->smp_sc.state ==
                        NEXUS_BT_SMP_SC_ENCRYPTION_PENDING) {
                    (void)nexus_bt_smp_sc_mark_encrypted(&link->smp_sc, false);
                    xhci_bluetooth_fail_pairing(
                        link, NEXUS_BT_SMP_REASON_UNSPECIFIED);
                } else if (link->security_mode == XHCI_BT_SECURITY_LEGACY &&
                           link->smp.state ==
                               NEXUS_BT_SMP_ENCRYPTION_PENDING) {
                    (void)nexus_bt_smp_mark_encrypted(&link->smp, false);
                    xhci_bluetooth_fail_pairing(
                        link, NEXUS_BT_SMP_REASON_UNSPECIFIED);
                }
            }
            serial_write("USB Bluetooth: HCI LE Start Encryption command rejected status=");
            serial_write_hex(status);
            serial_write("\r\n");
            return;
        }
        if (opcode == NEXUS_BT_HCI_OPCODE_INQUIRY ||
            opcode == NEXUS_BT_HCI_OPCODE_INQUIRY_CANCEL) {
            bluetooth->classic_inquiry_active = false;
            bluetooth->classic_inquiry_request_pending = false;
            bluetooth->scan_state = bluetooth->extended_scan_supported
                ? XHCI_BT_SCAN_EXT_ENABLE_PENDING : XHCI_BT_SCAN_ENABLE_PENDING;
            serial_write("USB Bluetooth: Classic inquiry command failed status=");
            serial_write_hex(status);
            serial_write("\r\n");
            return;
        }
        if (opcode == NEXUS_BT_HCI_OPCODE_CREATE_CONNECTION) {
            bluetooth->classic_connect_pending = false;
            bluetooth->classic_connect_request_pending = false;
            bluetooth->scan_state = bluetooth->extended_scan_supported
                ? XHCI_BT_SCAN_EXT_ENABLE_PENDING : XHCI_BT_SCAN_ENABLE_PENDING;
            serial_write("USB Bluetooth: Classic connection command failed status=");
            serial_write_hex(status);
            serial_write("\r\n");
            return;
        }
        bluetooth->scan_state = XHCI_BT_SCAN_FAILED;
        serial_write("USB Bluetooth: discovery command failed opcode=");
        serial_write_hex(opcode);
        serial_write(" status=");
        serial_write_hex(status);
        serial_write("\r\n");
        return;
    }
    switch (opcode) {
        case NEXUS_BT_HCI_OPCODE_SET_EVENT_MASK:
            if (bluetooth->scan_state == XHCI_BT_SCAN_EVENT_MASK_IN_FLIGHT)
                bluetooth->scan_state = XHCI_BT_SCAN_LE_EVENT_MASK_PENDING;
            break;
        case NEXUS_BT_HCI_OPCODE_LE_SET_EVENT_MASK:
            if (bluetooth->scan_state == XHCI_BT_SCAN_LE_EVENT_MASK_IN_FLIGHT)
                bluetooth->scan_state = XHCI_BT_SCAN_EXT_PARAMETERS_PENDING;
            break;
        case NEXUS_BT_HCI_OPCODE_LE_SET_EXTENDED_SCAN_PARAMETERS:
            if (bluetooth->scan_state == XHCI_BT_SCAN_EXT_PARAMETERS_IN_FLIGHT) {
                bluetooth->extended_scan_supported = true;
                bluetooth->extended_scan_attempted = true;
                bluetooth->scan_state = XHCI_BT_SCAN_EXT_ENABLE_PENDING;
            }
            break;
        case NEXUS_BT_HCI_OPCODE_LE_SET_EXTENDED_SCAN_ENABLE:
            if (bluetooth->scan_state == XHCI_BT_SCAN_EXT_DISABLE_IN_FLIGHT) {
                if (bluetooth->classic_inquiry_request_pending ||
                    bluetooth->classic_connect_request_pending)
                    bluetooth->scan_state = XHCI_BT_SCAN_DISABLED;
                else
                    bluetooth->scan_state = XHCI_BT_SCAN_CONNECT_PENDING;
            } else if (bluetooth->scan_state == XHCI_BT_SCAN_EXT_ENABLE_IN_FLIGHT) {
                bluetooth->scan_state = XHCI_BT_SCAN_ACTIVE;
            }
            break;
        case NEXUS_BT_HCI_OPCODE_LE_SET_SCAN_PARAMETERS:
            if (bluetooth->scan_state ==
                XHCI_BT_SCAN_PARAMETERS_IN_FLIGHT)
                bluetooth->scan_state = XHCI_BT_SCAN_ENABLE_PENDING;
            break;
        case NEXUS_BT_HCI_OPCODE_LE_SET_SCAN_ENABLE:
            if (bluetooth->scan_state == XHCI_BT_SCAN_DISABLE_IN_FLIGHT) {
                if (bluetooth->classic_inquiry_request_pending ||
                    bluetooth->classic_connect_request_pending)
                    bluetooth->scan_state = XHCI_BT_SCAN_DISABLED;
                else
                    bluetooth->scan_state = XHCI_BT_SCAN_CONNECT_PENDING;
            } else if (bluetooth->scan_state == XHCI_BT_SCAN_ENABLE_IN_FLIGHT) {
                bluetooth->scan_state = XHCI_BT_SCAN_ACTIVE;
            }
            break;
        case NEXUS_BT_HCI_OPCODE_LE_CREATE_CONNECTION:
        case NEXUS_BT_HCI_OPCODE_LE_EXTENDED_CREATE_CONNECTION:
            if (bluetooth->scan_state == XHCI_BT_SCAN_CONNECT_IN_FLIGHT)
                bluetooth->scan_state = XHCI_BT_SCAN_CONNECTING;
            break;
        case NEXUS_BT_HCI_OPCODE_INQUIRY:
            bluetooth->classic_inquiry_active = true;
            break;
        case NEXUS_BT_HCI_OPCODE_INQUIRY_CANCEL:
            bluetooth->classic_inquiry_active = false;
            break;
        case NEXUS_BT_HCI_OPCODE_CREATE_CONNECTION:
            bluetooth->classic_connect_pending = true;
            break;
        default:
            break;
    }
}

static bool xhci_bluetooth_process_classic_event(
    struct xhci_controller *xhci,
    struct xhci_bluetooth_device *bluetooth,
    const struct nexus_bt_hci_event_view *event) {
    if (xhci == NULL || bluetooth == NULL || event == NULL ||
        event->parameters == NULL) return false;

    if (event->event_code == NEXUS_BT_HCI_EVENT_LINK_KEY_REQUEST) {
        uint8_t address[6] = {0U}, command[40U] = {0U};
        size_t length = 0U;
        if (!nexus_bt_hci_parse_classic_address_event(event,
                NEXUS_BT_HCI_EVENT_LINK_KEY_REQUEST, address)) {
            xhci_bluetooth_count_drop(bluetooth);
            return true;
        }
        struct xhci_bluetooth_link *link =
            xhci_bluetooth_find_classic_link_address(bluetooth, address);
        struct xhci_bluetooth_classic_key *key =
            xhci_bluetooth_find_classic_key(bluetooth, address);
        bool built = false;
        if (key != NULL &&
            (key->key_type == 5U || key->key_type == 8U) &&
            link != NULL && !link->classic_pairing_failed) {
            built = nexus_bt_hci_build_link_key_request_reply(
                address, key->key, command, sizeof(command), &length);
            if (built) {
                link->classic_key_ready = true;
                link->classic_key_type = key->key_type;
                link->classic_user_confirmed = true;
                link->classic_waiting_ssp = false;
                link->classic_simple_pairing_complete = true;
            }
        } else {
            built = nexus_bt_hci_build_link_key_request_negative_reply(
                address, command, sizeof(command), &length);
            if (link != NULL) {
                link->classic_waiting_ssp = true;
                link->classic_key_ready = false;
                link->classic_simple_pairing_complete = false;
            }
        }
        if (!built || !xhci_bluetooth_send_classic_command_for_link(
                xhci, bluetooth, link, command, length)) {
            if (link != NULL)
                xhci_bluetooth_fail_classic_security(bluetooth, link);
            else
                xhci_bluetooth_count_drop(bluetooth);
        }
        return true;
    }

    if (event->event_code == NEXUS_BT_HCI_EVENT_IO_CAPABILITY_REQUEST) {
        uint8_t address[6] = {0U}, command[24U] = {0U};
        size_t length = 0U;
        if (!nexus_bt_hci_parse_classic_address_event(event,
                NEXUS_BT_HCI_EVENT_IO_CAPABILITY_REQUEST, address)) {
            xhci_bluetooth_count_drop(bluetooth);
            return true;
        }
        struct xhci_bluetooth_link *link =
            xhci_bluetooth_find_classic_link_address(bluetooth, address);
        bool built = link != NULL && !link->classic_pairing_failed &&
            nexus_bt_hci_build_io_capability_request_reply(
                address, 1U, 0U, 0U, command, sizeof(command), &length);
        if (!built) {
            built = nexus_bt_hci_build_io_capability_request_negative_reply(
                address, XHCI_BT_CLASSIC_PAIRING_REASON_NOT_ALLOWED,
                command, sizeof(command), &length);
        } else {
            link->classic_io_capability_sent = true;
        }
        if (!built || !xhci_bluetooth_send_classic_command_for_link(
                xhci, bluetooth, link, command, length)) {
            if (link != NULL)
                xhci_bluetooth_fail_classic_security(bluetooth, link);
            else
                xhci_bluetooth_count_drop(bluetooth);
        }
        return true;
    }

    if (event->event_code == NEXUS_BT_HCI_EVENT_IO_CAPABILITY_RESPONSE) {
        uint8_t address[6] = {0U}, io = 0U, oob = 0U, auth = 0U;
        if (!nexus_bt_hci_parse_io_capability_response(
                event, address, &io, &oob, &auth)) {
            xhci_bluetooth_count_drop(bluetooth);
            return true;
        }
        struct xhci_bluetooth_link *link =
            xhci_bluetooth_find_classic_link_address(bluetooth, address);
        if (link == NULL) return true;
        (void)io;
        link->classic_peer_io_capability_seen = true;
        link->classic_peer_io_capability = io;
        link->classic_peer_oob_present = oob != 0U;
        link->classic_peer_mitm_required = (auth & 0x01U) != 0U;
        link->classic_peer_bonding_required = (auth & 0x06U) != 0U;
        if (link->classic_peer_mitm_required ||
            link->classic_peer_bonding_required ||
            link->classic_peer_oob_present) {
            serial_write("USB Bluetooth: Classic peer requires MITM/bonding/OOB; refusing Just Works policy\r\n");
        }
        return true;
    }

    if (event->event_code == NEXUS_BT_HCI_EVENT_USER_CONFIRMATION_REQUEST) {
        uint8_t address[6] = {0U}, command[24U] = {0U};
        uint32_t numeric_value = 0U;
        size_t length = 0U;
        if (!nexus_bt_hci_parse_user_confirmation_request(
                event, address, &numeric_value)) {
            xhci_bluetooth_count_drop(bluetooth);
            return true;
        }
        struct xhci_bluetooth_link *link =
            xhci_bluetooth_find_classic_link_address(bluetooth, address);
        if (link != NULL && link->classic_peer_mitm_required) {
            const bool numeric_comparison =
                link->classic_io_capability_sent &&
                link->classic_peer_io_capability_seen &&
                nexus_bt_hci_classic_numeric_comparison_supported(
                    1U, link->classic_peer_io_capability,
                    link->classic_peer_mitm_required,
                    link->classic_peer_oob_present,
                    link->classic_peer_bonding_required) &&
                !link->classic_pairing_failed;
            if (numeric_comparison) {
                link->classic_numeric_value = numeric_value;
                link->classic_numeric_confirmation_pending = true;
                serial_write("USB Bluetooth: Classic SSP Numeric Comparison awaits desktop approval\r\n");
                return true;
            }
        }
        const bool accept = link != NULL &&
            link->classic_io_capability_sent &&
            link->classic_peer_io_capability_seen &&
            !link->classic_peer_mitm_required &&
            !link->classic_peer_bonding_required &&
            !link->classic_peer_oob_present &&
            !link->classic_pairing_failed;
        if (!nexus_bt_hci_build_user_confirmation_reply(
                address, accept, command, sizeof(command), &length) ||
            !xhci_bluetooth_send_classic_command_for_link(
                xhci, bluetooth, link, command, length)) {
            if (link != NULL)
                xhci_bluetooth_fail_classic_security(bluetooth, link);
            else
                xhci_bluetooth_count_drop(bluetooth);
        } else if (accept) {
            link->classic_user_confirmed = true;
        } else if (link != NULL) {
            xhci_bluetooth_fail_classic_security(bluetooth, link);
        }
        return true;
    }

    if (event->event_code == NEXUS_BT_HCI_EVENT_USER_PASSKEY_REQUEST) {
        uint8_t address[6] = {0U}, command[24U] = {0U};
        size_t length = 0U;
        if (!nexus_bt_hci_parse_classic_address_event(event,
                NEXUS_BT_HCI_EVENT_USER_PASSKEY_REQUEST, address)) {
            xhci_bluetooth_count_drop(bluetooth);
            return true;
        }
        struct xhci_bluetooth_link *link =
            xhci_bluetooth_find_classic_link_address(bluetooth, address);
        if (nexus_bt_hci_build_user_passkey_negative_reply(
                address, command, sizeof(command), &length))
            (void)xhci_bluetooth_send_classic_command_for_link(
                xhci, bluetooth, link, command, length);
        if (link != NULL)
            xhci_bluetooth_fail_classic_security(bluetooth, link);
        return true;
    }

    if (event->event_code == NEXUS_BT_HCI_EVENT_LINK_KEY_NOTIFICATION) {
        uint8_t address[6] = {0U}, key[16] = {0U}, key_type = 0xFFU;
        if (!nexus_bt_hci_parse_link_key_notification(
                event, address, key, &key_type)) {
            xhci_bluetooth_count_drop(bluetooth);
            return true;
        }
        struct xhci_bluetooth_link *link =
            xhci_bluetooth_find_classic_link_address(bluetooth, address);
        /* HCI Link Key Notification key types: 0x04/0x07 unauthenticated
         * P-192/P-256; 0x05/0x08 authenticated P-192/P-256. */
        const bool key_meets_peer_requirement = link != NULL &&
            nexus_bt_hci_classic_link_key_meets_requirement(
                key_type, link->classic_peer_mitm_required);
        const bool acceptable = link != NULL &&
            link->classic_io_capability_sent &&
            link->classic_peer_io_capability_seen &&
            link->classic_user_confirmed &&
            !link->classic_peer_bonding_required &&
            !link->classic_peer_oob_present &&
            key_meets_peer_requirement;
        const bool stored = acceptable &&
            xhci_bluetooth_store_classic_key(
                bluetooth, address, key, key_type);
        volatile uint8_t *wipe_event_key =
            (volatile uint8_t *)(uintptr_t)(event->parameters + 6U);
        for (size_t i = 0U; i < 16U; ++i) wipe_event_key[i] = 0U;
        volatile uint8_t *wipe_local_key = key;
        for (size_t i = 0U; i < sizeof(key); ++i)
            wipe_local_key[i] = 0U;
        if (!stored) {
            if (link != NULL)
                xhci_bluetooth_fail_classic_security(bluetooth, link);
            else
                xhci_bluetooth_count_drop(bluetooth);
        } else {
            link->classic_key_ready = true;
            link->classic_key_type = key_type;
            link->classic_waiting_ssp = true;
            serial_write(link->classic_peer_mitm_required
                ? "USB Bluetooth: authenticated Classic SSP key; volatile session only\r\n"
                : "USB Bluetooth: non-MITM Classic key; volatile session only\r\n");
        }
        return true;
    }

    if (event->event_code == NEXUS_BT_HCI_EVENT_SIMPLE_PAIRING_COMPLETE) {
        uint8_t address[6] = {0U}, status = 0xFFU;
        if (!nexus_bt_hci_parse_simple_pairing_complete(
                event, address, &status)) {
            xhci_bluetooth_count_drop(bluetooth);
            return true;
        }
        struct xhci_bluetooth_link *link =
            xhci_bluetooth_find_classic_link_address(bluetooth, address);
        if (link != NULL) {
            const bool key_meets_peer_requirement =
                nexus_bt_hci_classic_link_key_meets_requirement(
                    link->classic_key_type,
                    link->classic_peer_mitm_required);
            if (status == 0U && link->classic_io_capability_sent &&
                link->classic_peer_io_capability_seen &&
                link->classic_user_confirmed && key_meets_peer_requirement &&
                !link->classic_peer_bonding_required &&
                !link->classic_peer_oob_present) {
                link->classic_simple_pairing_complete = true;
            } else {
                xhci_bluetooth_fail_classic_security(bluetooth, link);
            }
        }
        return true;
    }

    if (event->event_code == NEXUS_BT_HCI_EVENT_AUTHENTICATION_COMPLETE) {
        uint16_t handle = 0U;
        uint8_t status = 0xFFU;
        if (!nexus_bt_hci_parse_authentication_complete(
                event, &handle, &status)) {
            xhci_bluetooth_count_drop(bluetooth);
            return true;
        }
        struct xhci_bluetooth_link *link =
            xhci_bluetooth_find_link(bluetooth, handle);
        if (link != NULL && !link->link.low_energy) {
            if (status == 0U) {
                /* Authentication Complete may arrive before Link Key
                 * Notification or Simple Pairing Complete. Record it and let
                 * the state machine wait for the remaining events. */
                link->classic_authenticated = true;
            } else {
                xhci_bluetooth_fail_classic_security(bluetooth, link);
            }
        }
        return true;
    }
    return false;
}

static void xhci_bluetooth_process_event(
    struct xhci_controller *xhci,
    struct xhci_bluetooth_device *bluetooth,
    const uint8_t *event_bytes, size_t event_length) {
    if (xhci == NULL || bluetooth == NULL || event_bytes == NULL ||
        event_length > XHCI_BT_EVENT_TRANSFER_BYTES) {
        xhci_bluetooth_count_drop(bluetooth);
        return;
    }
    struct nexus_bt_hci_event_view event = {0};
    if (!nexus_bluetooth_usb_parse_hci_event(
            event_bytes, event_length, &event)) {
        xhci_bluetooth_count_drop(bluetooth);
        return;
    }

    if (bluetooth->hci_host.state != NEXUS_BT_HCI_HOST_READY &&
        bluetooth->hci_host.state != NEXUS_BT_HCI_HOST_FAILED) {
        if (event.event_code == NEXUS_BT_HCI_EVENT_COMMAND_COMPLETE ||
            event.event_code == NEXUS_BT_HCI_EVENT_COMMAND_STATUS) {
            if (nexus_bt_hci_host_handle_event(
                    &bluetooth->hci_host, &event)) {
                if (bluetooth->hci_host.state == NEXUS_BT_HCI_HOST_READY) {
                    bluetooth->command_pending = false;
                    bluetooth->scan_state =
                        XHCI_BT_SCAN_EVENT_MASK_PENDING;
                    serial_write("USB Bluetooth: configuring HCI event masks before passive LE scan\r\n");
                } else {
                    bluetooth->command_pending = true;
                }
            } else {
                xhci_bluetooth_count_drop(bluetooth);
            }
        }
        return;
    }

    if (event.event_code == NEXUS_BT_HCI_EVENT_COMMAND_COMPLETE ||
        event.event_code == NEXUS_BT_HCI_EVENT_COMMAND_STATUS) {
        if (nexus_bt_hci_host_handle_event(&bluetooth->hci_host, &event))
            xhci_bluetooth_process_command_result(bluetooth);
        else
            xhci_bluetooth_count_drop(bluetooth);
        return;
    }

    if (xhci_bluetooth_process_classic_event(xhci, bluetooth, &event))
        return;

    if (event.event_code == NEXUS_BT_HCI_EVENT_LE_META &&
        event.parameter_length >= 1U &&
        event.parameters[0] ==
            NEXUS_BT_HCI_LE_READ_LOCAL_P256_PUBLIC_KEY_COMPLETE) {
        struct xhci_bluetooth_link *target = NULL;
        for (size_t i = 0U; i < XHCI_BT_MAX_CONNECTIONS; ++i) {
            struct xhci_bluetooth_link *link = &bluetooth->connections[i];
            if (link->active &&
                link->security_mode == XHCI_BT_SECURITY_SECURE_CONNECTIONS &&
                link->sc_public_key_in_flight) {
                target = link;
                break;
            }
        }
        if (target == NULL) return;
        target->sc_public_key_in_flight = false;

        uint8_t public_key[64] = {0U};
        uint8_t local_address[7] = {0U};
        uint8_t peer_address[7] = {0U};
        uint8_t request[65U] = {0U};
        size_t request_length = 0U;
        bool valid = nexus_bt_hci_parse_le_read_local_p256_public_key_complete(
            &event, public_key);
        local_address[0] = 0U; /* Public own address selected by LE Create Connection. */
        for (size_t i = 0U; i < 6U; ++i) {
            local_address[i + 1U] =
                bluetooth->hci_host.controller_address[i];
            peer_address[i + 1U] = target->link.peer_address[i];
        }
        peer_address[0] = target->link.peer_address_type;
        valid = valid && nexus_bt_smp_sc_start_display_yes_no(
            &target->smp_sc, local_address, peer_address, public_key,
            request, sizeof(request), &request_length);
        volatile uint8_t *wipe_public = public_key;
        for (size_t i = 0U; i < sizeof(public_key); ++i)
            wipe_public[i] = 0U;
        if (!valid || request_length != 7U ||
            !xhci_bluetooth_queue_smp_response(
                target, request, request_length)) {
            xhci_bluetooth_fail_pairing(
                target, NEXUS_BT_SMP_REASON_PAIRING_NOT_SUPPORTED);
            return;
        }
        serial_write("USB Bluetooth: P-256 public key ready; Secure Connections Pairing Request queued\r\n");
        return;
    }

    if (event.event_code == NEXUS_BT_HCI_EVENT_LE_META &&
        event.parameter_length >= 1U &&
        event.parameters[0] ==
            NEXUS_BT_HCI_LE_GENERATE_DHKEY_COMPLETE) {
        struct xhci_bluetooth_link *target = NULL;
        for (size_t i = 0U; i < XHCI_BT_MAX_CONNECTIONS; ++i) {
            struct xhci_bluetooth_link *link = &bluetooth->connections[i];
            if (link->active &&
                link->security_mode == XHCI_BT_SECURITY_SECURE_CONNECTIONS &&
                link->sc_dhkey_in_flight) {
                target = link;
                break;
            }
        }
        if (target == NULL) return;
        target->sc_dhkey_in_flight = false;

        uint8_t dhkey[32] = {0U};
        uint8_t nonce[16] = {0U};
        uint8_t response[17U] = {0U};
        size_t response_length = 0U;
        const bool valid =
            nexus_bt_hci_parse_le_generate_dhkey_complete(&event, dhkey) &&
            nexus_rng_fill(nonce, sizeof(nonce)) &&
            nexus_bt_smp_sc_handle_dhkey(
                &target->smp_sc, dhkey, nonce,
                response, sizeof(response), &response_length);
        volatile uint8_t *wipe_dhkey = dhkey;
        volatile uint8_t *wipe_nonce = nonce;
        for (size_t i = 0U; i < sizeof(dhkey); ++i) wipe_dhkey[i] = 0U;
        for (size_t i = 0U; i < sizeof(nonce); ++i) wipe_nonce[i] = 0U;
        if (!valid || response_length != 17U ||
            !xhci_bluetooth_queue_smp_response(
                target, response, response_length)) {
            xhci_bluetooth_fail_pairing(
                target, NEXUS_BT_SMP_REASON_DHKEY_CHECK_FAILED);
            return;
        }
        serial_write("USB Bluetooth: controller DHKey ready; SMP Confirm queued\r\n");
        return;
    }

    if (event.event_code == NEXUS_BT_HCI_EVENT_ENCRYPTION_CHANGE) {
        uint16_t connection_handle = 0U;
        uint8_t status = 0xFFU;
        bool enabled = false;
        if (!nexus_bt_hci_parse_encryption_change(
                &event, &connection_handle, &status, &enabled)) {
            xhci_bluetooth_count_drop(bluetooth);
            return;
        }
        struct xhci_bluetooth_link *link =
            xhci_bluetooth_find_link(bluetooth, connection_handle);
        if (link == NULL) return;
        if (!link->link.low_energy) {
            const bool previously_encrypted = link->classic_encrypted;
            const bool security_ready = previously_encrypted ||
                (link->classic_authenticated && link->classic_key_ready &&
                 link->classic_user_confirmed &&
                 (!link->classic_waiting_ssp ||
                  link->classic_simple_pairing_complete));
            link->classic_encrypted = status == 0U && enabled &&
                security_ready && !link->classic_pairing_failed;
            link->link.encrypted = link->classic_encrypted;
            if (link->classic_encrypted && !link->classic_hid_active) {
                nexus_bt_classic_hid_init(&link->classic_hid);
                if (nexus_bt_classic_hid_start(&link->classic_hid)) {
                    link->classic_hid_active = true;
                    serial_write("USB Bluetooth: Classic link encrypted; HIDP channels started\r\n");
                } else {
                    xhci_bluetooth_count_drop(bluetooth);
                }
            } else if (!link->classic_encrypted) {
                xhci_bluetooth_release_link_input(link);
                link->classic_hid_active = false;
                nexus_bt_classic_hid_init(&link->classic_hid);
            }
            return;
        }
        if (link->security_mode == XHCI_BT_SECURITY_SECURE_CONNECTIONS &&
            link->smp_sc.state == NEXUS_BT_SMP_SC_ENCRYPTION_PENDING) {
            if (status == 0U && enabled &&
                nexus_bt_smp_sc_mark_encrypted(&link->smp_sc, true) &&
                nexus_bt_hogp_client_start(&link->hogp, 247U)) {
                link->encryption_command_sent = false;
                link->security_deadline_tick = 0U;
                serial_write("USB Bluetooth: LE Secure Connections encrypted; starting HOGP discovery\r\n");
            } else {
                (void)nexus_bt_smp_sc_mark_encrypted(&link->smp_sc, false);
                xhci_bluetooth_fail_pairing(
                    link, NEXUS_BT_SMP_REASON_UNSPECIFIED);
                xhci_bluetooth_count_drop(bluetooth);
                serial_write("USB Bluetooth: Secure Connections encryption failed; wireless HID disabled\r\n");
            }
            return;
        }
        if (link->security_mode != XHCI_BT_SECURITY_LEGACY ||
            link->smp.state != NEXUS_BT_SMP_ENCRYPTION_PENDING) return;
        if (status == 0U && enabled &&
            nexus_bt_smp_mark_encrypted(&link->smp, true) &&
            nexus_bt_hogp_client_start(&link->hogp, 247U)) {
            link->encryption_command_sent = false;
            link->security_deadline_tick = 0U;
            serial_write("USB Bluetooth: legacy link encrypted; starting HOGP discovery\r\n");
        } else {
            (void)nexus_bt_smp_mark_encrypted(&link->smp, false);
            xhci_bluetooth_fail_pairing(
                link, NEXUS_BT_SMP_REASON_UNSPECIFIED);
            xhci_bluetooth_count_drop(bluetooth);
            serial_write("USB Bluetooth: LE encryption failed; wireless HID disabled\r\n");
        }
        return;
    }

    if (event.event_code == NEXUS_BT_HCI_EVENT_INQUIRY_RESULT ||
        event.event_code == NEXUS_BT_HCI_EVENT_INQUIRY_RESULT_RSSI) {
        struct nexus_bt_hci_classic_device found[
            NEXUS_BT_HCI_MAX_CLASSIC_RESULTS] = {0};
        size_t found_count = 0U;
        if (!nexus_bt_hci_parse_inquiry_results(
                &event, found, NEXUS_BT_HCI_MAX_CLASSIC_RESULTS,
                &found_count)) {
            xhci_bluetooth_count_drop(bluetooth);
            return;
        }
        for (size_t i = 0U; i < found_count; ++i) {
            size_t slot = bluetooth->classic_device_count;
            for (size_t j = 0U; j < bluetooth->classic_device_count; ++j) {
                if (memcmp(bluetooth->classic_devices[j].address,
                           found[i].address, 6U) == 0) {
                    slot = j;
                    break;
                }
            }
            if (slot >= NEXUS_BT_HCI_MAX_CLASSIC_RESULTS) {
                xhci_bluetooth_count_drop(bluetooth);
                continue;
            }
            if (slot == bluetooth->classic_device_count)
                ++bluetooth->classic_device_count;
            bluetooth->classic_devices[slot] = found[i];
        }
        return;
    }

    if (event.event_code == NEXUS_BT_HCI_EVENT_INQUIRY_COMPLETE) {
        uint8_t status = 0xFFU;
        if (!nexus_bt_hci_parse_inquiry_complete(&event, &status)) {
            xhci_bluetooth_count_drop(bluetooth);
        } else if (status != 0U) {
            serial_write("USB Bluetooth: Classic inquiry completed with status=");
            serial_write_hex(status);
            serial_write("\r\n");
        }
        bluetooth->classic_inquiry_active = false;
        bluetooth->scan_state = bluetooth->extended_scan_supported
            ? XHCI_BT_SCAN_EXT_ENABLE_PENDING : XHCI_BT_SCAN_ENABLE_PENDING;
        return;
    }

    if (event.event_code == NEXUS_BT_HCI_EVENT_LE_META &&
        event.parameter_length >= 2U &&
        event.parameters[0] == NEXUS_BT_HCI_LE_EXTENDED_ADVERTISING_REPORT) {
        static struct nexus_bt_hci_advertisement reports[
            NEXUS_BT_HCI_MAX_ADV_REPORTS];
        size_t report_count = 0U;
        if (!nexus_bt_hci_parse_le_extended_advertising_reports(
                &event, reports, NEXUS_BT_HCI_MAX_ADV_REPORTS,
                &report_count)) {
            xhci_bluetooth_count_drop(bluetooth);
            return;
        }
        const uint64_t now = timer_ticks();
        for (size_t i = 0U; i < report_count; ++i) {
            struct nexus_bt_hci_advertisement completed = {0};
            const enum nexus_bt_hci_adv_reassembly_result result =
                nexus_bt_hci_adv_reassembler_feed(
                    &bluetooth->adv_reassembler, &reports[i], now,
                    &completed);
            if (result == NEXUS_BT_HCI_ADV_COMPLETE)
                xhci_bluetooth_queue_advertisement(bluetooth, &completed);
            else if (result == NEXUS_BT_HCI_ADV_REJECTED)
                xhci_bluetooth_count_drop(bluetooth);
        }
        return;
    }

    if (event.event_code == NEXUS_BT_HCI_EVENT_LE_META &&
        event.parameter_length >= 2U &&
        event.parameters[0] == NEXUS_BT_HCI_LE_ADVERTISING_REPORT) {
        static struct nexus_bt_hci_advertisement reports[
            NEXUS_BT_HCI_MAX_ADV_REPORTS];
        size_t report_count = 0U;
        if (!nexus_bt_hci_parse_le_advertising_reports(
                &event, reports, NEXUS_BT_HCI_MAX_ADV_REPORTS,
                &report_count)) {
            xhci_bluetooth_count_drop(bluetooth);
            return;
        }
        for (size_t i = 0U; i < report_count; ++i)
            xhci_bluetooth_queue_advertisement(bluetooth, &reports[i]);
        return;
    }

    if (event.event_code == NEXUS_BT_HCI_EVENT_LE_META &&
        ((event.parameter_length == 19U &&
          event.parameters[0] == NEXUS_BT_HCI_LE_CONNECTION_COMPLETE) ||
         (event.parameter_length == 31U &&
          event.parameters[0] == NEXUS_BT_HCI_LE_ENHANCED_CONNECTION_COMPLETE)) &&
        event.parameters[1] != 0U) {
        bluetooth->scan_state = bluetooth->extended_scan_supported
            ? XHCI_BT_SCAN_EXT_ENABLE_PENDING : XHCI_BT_SCAN_ENABLE_PENDING;
        bluetooth->peer_is_extended = false;
        return;
    }

    if (event.event_code == NEXUS_BT_HCI_EVENT_CONNECTION_COMPLETE &&
        event.parameter_length == 11U && event.parameters[0] != 0U) {
        bluetooth->classic_connect_pending = false;
        bluetooth->classic_connect_request_pending = false;
        bluetooth->scan_state = bluetooth->extended_scan_supported
            ? XHCI_BT_SCAN_EXT_ENABLE_PENDING : XHCI_BT_SCAN_ENABLE_PENDING;
        serial_write("USB Bluetooth: Classic connection was rejected status=");
        serial_write_hex(event.parameters[0]);
        serial_write("\r\n");
        return;
    }

    struct nexus_bt_hci_connection connection = {0};
    if (nexus_bt_hci_connection_complete(&event, &connection)) {
        if (!xhci_bluetooth_add_link(bluetooth, &connection))
            xhci_bluetooth_count_drop(bluetooth);
        else {
            if (!connection.low_energy) {
                bluetooth->classic_connect_pending = false;
                bluetooth->classic_connect_request_pending = false;
                bluetooth->scan_state = bluetooth->extended_scan_supported
                    ? XHCI_BT_SCAN_EXT_ENABLE_PENDING : XHCI_BT_SCAN_ENABLE_PENDING;
            }
            serial_write("USB Bluetooth: HCI link connected handle=");
            serial_write_hex(connection.handle);
            if (!connection.low_energy && connection.encrypted)
                serial_write(" encrypted BR/EDR\r\n");
            else
                serial_write(connection.low_energy
                    ? " LE\r\n" : " BR/EDR (unencrypted)\r\n");
            if (connection.low_energy)
                bluetooth->scan_state = bluetooth->extended_scan_supported
                    ? XHCI_BT_SCAN_EXT_ENABLE_PENDING : XHCI_BT_SCAN_ENABLE_PENDING;
            bluetooth->peer_is_extended = false;
        }
        return;
    }
    uint16_t handle = 0U;
    uint8_t reason = 0U;
    if (nexus_bt_hci_disconnection_complete(&event, &handle, &reason)) {
        (void)reason;
        xhci_bluetooth_remove_link(bluetooth, handle);
        bluetooth->scan_state = bluetooth->extended_scan_supported
            ? XHCI_BT_SCAN_EXT_ENABLE_PENDING : XHCI_BT_SCAN_ENABLE_PENDING;
        serial_write("USB Bluetooth: HCI link disconnected handle=");
        serial_write_hex(handle);
        serial_write("\r\n");
    }
}

static void xhci_bluetooth_process_acl(
    struct xhci_bluetooth_device *bluetooth,
    const uint8_t *acl_bytes, size_t acl_length) {
    if (bluetooth == NULL || acl_bytes == NULL ||
        acl_length > XHCI_BT_ACL_TRANSFER_BYTES) {
        xhci_bluetooth_count_drop(bluetooth);
        return;
    }
    struct nexus_bt_hci_acl_view acl = {0};
    if (!nexus_bluetooth_usb_parse_hci_acl(acl_bytes, acl_length, &acl)) {
        xhci_bluetooth_count_drop(bluetooth);
        return;
    }
    struct xhci_bluetooth_link *link =
        xhci_bluetooth_find_link(bluetooth, acl.connection_handle);
    if (link == NULL) {
        xhci_bluetooth_count_drop(bluetooth);
        return;
    }
    const enum nexus_bt_acl_reassembly_result result =
        nexus_bt_acl_reassembler_feed(&link->reassembler, &acl);
    if (result == NEXUS_BT_ACL_REJECTED) {
        xhci_bluetooth_count_drop(bluetooth);
    } else if (result == NEXUS_BT_ACL_COMPLETE) {
        xhci_bluetooth_queue_l2cap(bluetooth, link);
    }
}

static bool xhci_bluetooth_schedule_event(
    struct xhci_controller *xhci,
    struct xhci_bluetooth_device *bluetooth) {
    return xhci_schedule_endpoint_transfer(xhci,
        bluetooth->usb_device.slot_id, bluetooth->event_endpoint_id,
        &bluetooth->event_ring, bluetooth->event_buffer_physical,
        XHCI_BT_EVENT_TRANSFER_BYTES, true);
}

static bool xhci_bluetooth_schedule_acl_in(
    struct xhci_controller *xhci,
    struct xhci_bluetooth_device *bluetooth) {
    return xhci_schedule_endpoint_transfer(xhci,
        bluetooth->usb_device.slot_id, bluetooth->bulk_in_endpoint_id,
        &bluetooth->bulk_in_ring, bluetooth->bulk_in_buffer_physical,
        XHCI_BT_ACL_TRANSFER_BYTES, true);
}

static bool xhci_bluetooth_send_pending_command(
    struct xhci_controller *xhci,
    struct xhci_bluetooth_device *bluetooth) {
    if (xhci == NULL || bluetooth == NULL || !bluetooth->active ||
        !bluetooth->command_pending) return true;
    uint8_t packet[260U];
    size_t packet_length = 0U;
    if (!nexus_bt_hci_host_next_command(&bluetooth->hci_host,
            packet, sizeof(packet), &packet_length)) {
        bluetooth->command_pending = false;
        return bluetooth->hci_host.state != NEXUS_BT_HCI_HOST_FAILED;
    }
    if (packet_length < 4U || packet[0] != NEXUS_BT_HCI_PACKET_COMMAND ||
        !xhci_control_transfer(xhci, &bluetooth->usb_device,
            0x20U, 0x00U, 0U, bluetooth->interface_number,
            packet + 1U, (uint16_t)(packet_length - 1U))) {
        bluetooth->hci_host.state = NEXUS_BT_HCI_HOST_FAILED;
        bluetooth->hci_host.outstanding_opcode = 0U;
        bluetooth->command_pending = false;
        serial_write("USB Bluetooth: HCI command transport failed\r\n");
        return false;
    }
    bluetooth->command_pending = false;
    return true;
}

static bool xhci_initialize_bluetooth(
    struct xhci_controller *xhci, struct xhci_hid_device *device,
    const struct nexus_bluetooth_usb_interface *interface,
    uint8_t configuration_value, uint8_t speed) {
    if (xhci == NULL || device == NULL || interface == NULL ||
        !device->active || configuration_value == 0U) return false;
    struct xhci_bluetooth_device *bluetooth =
        xhci_bluetooth_free_slot(xhci);
    if (bluetooth == NULL) return false;

    struct xhci_bluetooth_device candidate = {0};
    candidate.interface_number = interface->interface_number;
    candidate.event_max_packet = interface->interrupt_in_max_packet;
    candidate.bulk_in_max_packet = interface->bulk_in_max_packet;
    candidate.bulk_out_max_packet = interface->bulk_out_max_packet;

    if (!xhci_control_transfer(xhci, device, 0x00U, 0x09U,
            configuration_value, 0U, NULL, 0U)) goto failed;
    if (!xhci_ring_init(&candidate.event_ring) ||
        !xhci_ring_init(&candidate.bulk_in_ring) ||
        !xhci_ring_init(&candidate.bulk_out_ring) ||
        !xhci_alloc_page(&candidate.event_buffer_physical,
                         &candidate.event_buffer) ||
        !xhci_alloc_page(&candidate.bulk_in_buffer_physical,
                         &candidate.bulk_in_buffer) ||
        !xhci_alloc_page(&candidate.bulk_out_buffer_physical,
                         &candidate.bulk_out_buffer)) goto failed;

    if (!xhci_configure_endpoint(xhci, device, interface->interrupt_in,
            NEXUS_XHCI_ENDPOINT_INTERRUPT, interface->interrupt_interval,
            interface->interrupt_in_max_packet, speed,
            interface->interrupt_in_max_burst_size,
            interface->interrupt_in_bytes_per_interval,
            &candidate.event_ring)) goto failed;
    candidate.event_endpoint_id = device->endpoint_id;

    if (!xhci_configure_endpoint(xhci, device, interface->bulk_in,
            NEXUS_XHCI_ENDPOINT_BULK, 0U, interface->bulk_in_max_packet,
            speed, interface->bulk_in_max_burst_size, 0U,
            &candidate.bulk_in_ring)) goto failed;
    candidate.bulk_in_endpoint_id = device->endpoint_id;

    if (!xhci_configure_endpoint(xhci, device, interface->bulk_out,
            NEXUS_XHCI_ENDPOINT_BULK, 0U, interface->bulk_out_max_packet,
            speed, interface->bulk_out_max_burst_size, 0U,
            &candidate.bulk_out_ring)) goto failed;
    candidate.bulk_out_endpoint_id = device->endpoint_id;

    candidate.usb_device = *device;
    candidate.usb_device.kind = XHCI_HID_BLUETOOTH;
    candidate.usb_device.active = true;
    candidate.active = true;
    nexus_bt_hci_host_init(&candidate.hci_host);
    candidate.command_pending = true;

    if (!xhci_bluetooth_schedule_event(xhci, &candidate) ||
        !xhci_bluetooth_schedule_acl_in(xhci, &candidate)) goto failed;
    candidate.event_transfer_active = true;
    candidate.bulk_in_transfer_active = true;

    *bluetooth = candidate;
    device->kind = XHCI_HID_BLUETOOTH;
    device->active = true;
    serial_write("NEXUS USB BLUETOOTH HCI READY slot=");
    serial_write_hex(device->slot_id);
    serial_write(" interface=");
    serial_write_hex(interface->interface_number);
    serial_write(" event/bulk-endpoints=");
    serial_write_hex(interface->interrupt_in);
    serial_write("/");
    serial_write_hex(interface->bulk_in);
    serial_write("/");
    serial_write_hex(interface->bulk_out);
    serial_write("\r\n");
    if (!xhci_bluetooth_send_pending_command(xhci, bluetooth))
        serial_write("USB Bluetooth: initial HCI Reset command could not be submitted\r\n");
    return true;

failed:
    /* A failed Configure Endpoint or scheduled transfer may have exposed
     * rings to hardware. Free them only after a confirmed Disable Slot. */
    if (candidate.event_ring.physical != 0U ||
        candidate.bulk_in_ring.physical != 0U ||
        candidate.bulk_out_ring.physical != 0U) {
        if (!xhci_disable_slot(xhci, device->slot_id)) {
            serial_write("USB Bluetooth: failed setup and slot disable; retaining all allocated transfer DMA\r\n");
            candidate.usb_device = *device;
            candidate.active = true;
            candidate.hci_host.state = NEXUS_BT_HCI_HOST_FAILED;
            *bluetooth = candidate;
            device->kind = XHCI_HID_BLUETOOTH;
            return true;
        }
        if (xhci->dcbaa != NULL) xhci->dcbaa[device->slot_id] = 0U;
        device->slot_id = 0U;
    }
    xhci_bluetooth_free_transfer_resources(&candidate);
    return false;
}


static bool xhci_configure_secondary_hid_interface(
    struct xhci_controller *xhci, struct xhci_hid_device *device,
    const struct nexus_usb_hid_interface_set *interfaces,
    uint8_t primary_interface, enum xhci_hid_kind primary_kind,
    uint8_t speed, uint8_t *selected_interface_number) {
    if (selected_interface_number != NULL)
        *selected_interface_number = 0xFFU;
    if (xhci == NULL || device == NULL || interfaces == NULL ||
        !device->active || device->slot_id == 0U ||
        (primary_kind != XHCI_HID_KEYBOARD &&
         primary_kind != XHCI_HID_MOUSE)) return false;

    const enum xhci_hid_kind wanted = primary_kind == XHCI_HID_KEYBOARD
        ? XHCI_HID_MOUSE : XHCI_HID_KEYBOARD;
    struct nexus_usb_hid_interface selected_interface = {0};
    const uint8_t wanted_boot_protocol =
        wanted == XHCI_HID_KEYBOARD ? 1U : 2U;
    if (!nexus_usb_hid_find_companion_interface(interfaces,
            primary_interface, wanted_boot_protocol, &selected_interface))
        return true; /* Receiver has no second input class. */
    const struct nexus_usb_hid_interface *selected = &selected_interface;

    struct xhci_hid_device endpoint = *device;
    endpoint.endpoint_id = 0U;
    endpoint.max_packet = selected->max_packet;
    endpoint.report_buffer = NULL;
    endpoint.report_buffer_physical = 0U;
    endpoint.interrupt_ring = (struct xhci_ring){0};
    endpoint.generic_report_protocol = false;
    endpoint.generic_multi_layout =
        (struct nexus_usb_hid_generic_multi_layout){0};
    endpoint.kind = wanted;
    endpoint.active = true;

    if (!xhci_alloc_page(&endpoint.report_buffer_physical,
                         &endpoint.report_buffer)) return false;

    const bool selected_boot_interface = selected->subclass == 1U &&
        (selected->protocol == 1U || selected->protocol == 2U);
    bool boot_protocol_ready = false;
    bool report_protocol_ready = false;
    if (selected_boot_interface) {
        /* Prefer the advertised report protocol for modern mice and NKRO
         * keyboards. Keep boot protocol as the bounded compatibility path. */
        report_protocol_ready = xhci_load_generic_hid_report_protocol(
            xhci, &endpoint, selected->number,
            selected->report_descriptor_length, endpoint.max_packet,
            wanted, true);
    }
    if (selected_boot_interface && !report_protocol_ready) {
        const uint16_t minimum = wanted == XHCI_HID_KEYBOARD ? 8U : 3U;
        boot_protocol_ready = endpoint.max_packet >= minimum &&
            xhci_control_transfer(xhci, &endpoint, 0x21U, 0x0BU,
                0U, selected->number, NULL, 0U);
    }
    if (!selected_boot_interface) {
        report_protocol_ready = xhci_load_generic_hid_report_protocol(
            xhci, &endpoint, selected->number,
            selected->report_descriptor_length, endpoint.max_packet,
            wanted, false);
    }
    if (!boot_protocol_ready && !report_protocol_ready) {
        (void)memory_free_page(endpoint.report_buffer_physical);
        return false;
    }
    if (selected_boot_interface && wanted == XHCI_HID_MOUSE &&
        report_protocol_ready)
        serial_write("xHCI: secondary mouse using HID report protocol (wheel/buttons enabled)\r\n");

    if (!xhci_configure_hid_interrupt_endpoint(
            xhci, &endpoint, selected, speed) ||
        !xhci_schedule_interrupt_read(xhci, &endpoint)) {
        if (endpoint.interrupt_ring.physical != 0U)
            (void)memory_free_page(endpoint.interrupt_ring.physical);
        (void)memory_free_page(endpoint.report_buffer_physical);
        return false;
    }

    device->secondary_active = true;
    device->secondary_kind = wanted;
    device->secondary_endpoint_id = endpoint.endpoint_id;
    device->secondary_max_packet = endpoint.max_packet;
    device->secondary_interrupt_ring = endpoint.interrupt_ring;
    device->secondary_report_buffer_physical =
        endpoint.report_buffer_physical;
    device->secondary_report_buffer = endpoint.report_buffer;
    device->secondary_generic_report_protocol =
        endpoint.generic_report_protocol;
    device->secondary_generic_multi_layout = endpoint.generic_multi_layout;
    if (selected_interface_number != NULL)
        *selected_interface_number = selected->number;
    usb_hid_keyboard_state_reset(&device->secondary_keyboard_state);

    serial_write(wanted == XHCI_HID_KEYBOARD
        ? "NEXUS USB HID SECONDARY KEYBOARD READY slot="
        : "NEXUS USB HID SECONDARY MOUSE READY slot=");
    serial_write_hex(device->slot_id);
    serial_write(" interface=");
    serial_write_hex(selected->number);
    serial_write("\r\n");
    return true;
}

static bool xhci_configure_extra_hid_interface(
    struct xhci_controller *xhci, struct xhci_hid_device *device,
    const struct nexus_usb_hid_interface *selected, uint8_t speed,
    struct xhci_hid_extra_endpoint *extra) {
    if (xhci == NULL || device == NULL || selected == NULL ||
        extra == NULL || !device->active || selected->endpoint_in == 0U ||
        selected->max_packet == 0U ||
        selected->report_descriptor_length > 512U) return false;
    const size_t extra_index = (size_t)(extra - device->extra_hid);
    if (extra_index >= XHCI_MAX_EXTRA_HID_INTERFACES) return false;

    *extra = (struct xhci_hid_extra_endpoint){0};
    struct xhci_hid_device endpoint = *device;
    endpoint.endpoint_id = 0U;
    endpoint.max_packet = selected->max_packet;
    endpoint.report_buffer = NULL;
    endpoint.report_buffer_physical = 0U;
    endpoint.interrupt_ring = (struct xhci_ring){0};
    endpoint.generic_report_protocol = false;
    endpoint.generic_multi_layout =
        (struct nexus_usb_hid_generic_multi_layout){0};
    endpoint.gamepad_multi_layout =
        (struct nexus_usb_gamepad_multi_layout){0};
    endpoint.kind = XHCI_HID_NONE;
    endpoint.active = true;
    if (!xhci_alloc_page(&endpoint.report_buffer_physical,
                         &endpoint.report_buffer)) return false;

    const bool boot_keyboard = selected->subclass == 1U &&
                               selected->protocol == 1U;
    const bool boot_mouse = selected->subclass == 1U &&
                            selected->protocol == 2U;
    bool ready = false;
    if (boot_mouse) {
        endpoint.kind = XHCI_HID_MOUSE;
        /* Report protocol retains wheel, side buttons and high-resolution axes. */
        ready = xhci_load_generic_hid_report_protocol(
            xhci, &endpoint, selected->number,
            selected->report_descriptor_length, selected->max_packet,
            XHCI_HID_MOUSE, true);
        if (!ready && selected->max_packet >= 3U)
            ready = xhci_control_transfer(xhci, &endpoint, 0x21U, 0x0BU,
                0U, selected->number, NULL, 0U);
    } else if (boot_keyboard) {
        endpoint.kind = XHCI_HID_KEYBOARD;
        ready = xhci_load_generic_hid_report_protocol(
            xhci, &endpoint, selected->number,
            selected->report_descriptor_length, selected->max_packet,
            XHCI_HID_KEYBOARD, true);
        if (!ready)
            ready = selected->max_packet >= 8U &&
                xhci_control_transfer(xhci, &endpoint, 0x21U, 0x0BU,
                    0U, selected->number, NULL, 0U);
    } else {
        /* Non-boot HID interfaces are classified from their report descriptor.
         * Gamepads and unsupported/vendor-specific layouts are rejected here. */
        if (xhci_load_generic_hid_report_protocol(
                xhci, &endpoint, selected->number,
                selected->report_descriptor_length, selected->max_packet,
                XHCI_HID_MOUSE, false)) {
            endpoint.kind = XHCI_HID_MOUSE;
            ready = true;
        } else if (xhci_load_generic_hid_report_protocol(
                xhci, &endpoint, selected->number,
                selected->report_descriptor_length, selected->max_packet,
                XHCI_HID_KEYBOARD, false)) {
            endpoint.kind = XHCI_HID_KEYBOARD;
            ready = true;
        } else if (xhci_control_transfer(xhci, &endpoint, 0x81U, 0x06U,
                0x2200U, selected->number,
                (void *)(uintptr_t)endpoint.report_buffer,
                selected->report_descriptor_length) &&
            usb_hid_gamepad_parse_descriptor_multi(
                (const uint8_t *)(uintptr_t)endpoint.report_buffer,
                selected->report_descriptor_length,
                &endpoint.gamepad_multi_layout) &&
            endpoint.gamepad_multi_layout.max_report_bytes <=
                selected->max_packet) {
            endpoint.kind = XHCI_HID_GAMEPAD;
            ready = true;
        }
    }

    if (!ready || (endpoint.kind != XHCI_HID_KEYBOARD &&
                   endpoint.kind != XHCI_HID_MOUSE &&
                   endpoint.kind != XHCI_HID_GAMEPAD)) {
        (void)memory_free_page(endpoint.report_buffer_physical);
        return false;
    }
    if (!xhci_configure_hid_interrupt_endpoint(
            xhci, &endpoint, selected, speed) ||
        !xhci_schedule_interrupt_endpoint(xhci, endpoint.slot_id,
            endpoint.endpoint_id, &endpoint.interrupt_ring,
            endpoint.report_buffer_physical, endpoint.max_packet)) {
        if (endpoint.interrupt_ring.physical != 0U)
            (void)memory_free_page(endpoint.interrupt_ring.physical);
        (void)memory_free_page(endpoint.report_buffer_physical);
        return false;
    }

    extra->active = true;
    extra->kind = endpoint.kind;
    extra->interface_number = selected->number;
    extra->endpoint_id = endpoint.endpoint_id;
    extra->max_packet = endpoint.max_packet;
    extra->generic_multi_layout = endpoint.generic_multi_layout;
    extra->gamepad_multi_layout = endpoint.gamepad_multi_layout;
    extra->generic_report_protocol = endpoint.generic_report_protocol;
    if (endpoint.kind == XHCI_HID_GAMEPAD) {
        extra->gamepad_state = (struct nexus_usb_gamepad_event){
            .device_id = (uint16_t)(XHCI_USB_EXTRA_GAMEPAD_DEVICE_ID_PREFIX |
                ((uint16_t)device->slot_id << 4) | (uint16_t)extra_index),
            .vendor_id = device->vendor_id,
            .product_id = device->product_id,
            .axis_count = endpoint.gamepad_multi_layout.axis_count,
            .hat = NEXUS_USB_GAMEPAD_HAT_NEUTRAL
        };
    }
    extra->report_buffer_physical = endpoint.report_buffer_physical;
    extra->report_buffer = endpoint.report_buffer;
    extra->interrupt_ring = endpoint.interrupt_ring;
    usb_hid_keyboard_state_reset(&extra->keyboard_state);

    serial_write("NEXUS USB HID EXTRA ");
    serial_write(extra->kind == XHCI_HID_KEYBOARD ? "KEYBOARD"
        : extra->kind == XHCI_HID_MOUSE ? "MOUSE" : "GAMEPAD");
    serial_write(" READY slot=");
    serial_write_hex(device->slot_id);
    serial_write(" interface=");
    serial_write_hex(extra->interface_number);
    serial_write("\r\n");
    return true;
}

static void xhci_free_hid_device_dma(struct xhci_controller *xhci,
                                       struct xhci_hid_device *device) {
    if (xhci == NULL || device == NULL) return;
    if (device->slot_id != 0U && xhci->dcbaa != NULL)
        xhci->dcbaa[device->slot_id] = 0U;
    if (device->input_context_physical != 0U)
        (void)memory_free_page(device->input_context_physical);
    if (device->device_context_physical != 0U)
        (void)memory_free_page(device->device_context_physical);
    if (device->ep0_ring.physical != 0U)
        (void)memory_free_page(device->ep0_ring.physical);
    if (device->interrupt_ring.physical != 0U)
        (void)memory_free_page(device->interrupt_ring.physical);
    if (device->report_buffer_physical != 0U)
        (void)memory_free_page(device->report_buffer_physical);
    if (device->secondary_interrupt_ring.physical != 0U)
        (void)memory_free_page(device->secondary_interrupt_ring.physical);
    if (device->secondary_report_buffer_physical != 0U)
        (void)memory_free_page(device->secondary_report_buffer_physical);
    for (size_t i = 0U; i < XHCI_MAX_EXTRA_HID_INTERFACES; ++i) {
        if (device->extra_hid[i].interrupt_ring.physical != 0U)
            (void)memory_free_page(
                device->extra_hid[i].interrupt_ring.physical);
        if (device->extra_hid[i].report_buffer_physical != 0U)
            (void)memory_free_page(
                device->extra_hid[i].report_buffer_physical);
    }
    *device = (struct xhci_hid_device){0};
}

static void xhci_release_hid_device(struct xhci_controller *xhci,
                                    struct xhci_hid_device *device) {
    if (xhci == NULL || device == NULL) return;
    if (device->secondary_active) {
        if (device->secondary_kind == XHCI_HID_KEYBOARD) {
            input_usb_keyboard_release_state(&device->secondary_keyboard_state);
        } else if (device->secondary_kind == XHCI_HID_MOUSE) {
            const struct nexus_usb_mouse_event release = {0};
            input_usb_mouse_event(&release);
        }
    }
    for (size_t i = 0U; i < XHCI_MAX_EXTRA_HID_INTERFACES; ++i) {
        struct xhci_hid_extra_endpoint *extra = &device->extra_hid[i];
        if (!extra->active) continue;
        if (extra->kind == XHCI_HID_KEYBOARD) {
            input_usb_keyboard_release_state(&extra->keyboard_state);
        } else if (extra->kind == XHCI_HID_MOUSE) {
            const struct nexus_usb_mouse_event release = {0};
            input_usb_mouse_event(&release);
        } else if (extra->kind == XHCI_HID_GAMEPAD &&
                   extra->gamepad_state.device_id != 0U) {
            const struct nexus_usb_gamepad_event disconnected = {
                .device_id = extra->gamepad_state.device_id,
                .vendor_id = extra->gamepad_state.vendor_id,
                .product_id = extra->gamepad_state.product_id,
                .flags = NEXUS_USB_GAMEPAD_EVENT_DISCONNECTED,
                .buttons = 0U,
                .axis_count = 0U,
                .hat = NEXUS_USB_GAMEPAD_HAT_NEUTRAL
            };
            input_usb_gamepad_event(&disconnected);
        }
    }
    if (device->slot_id != 0U && !xhci_disable_slot(xhci, device->slot_id)) {
        serial_write("xHCI: slot disable failed; retaining device DMA resources\r\n");
        return;
    }
    xhci_free_hid_device_dma(xhci, device);
}

static bool xhci_has_keyboard(const struct xhci_controller *xhci) {
    if (xhci == NULL) return false;
    for (size_t i = 0U; i < XHCI_MAX_KEYBOARDS; ++i)
        if (xhci->keyboards[i].active) return true;
    for (size_t i = 0U; i < XHCI_MAX_MICE; ++i) {
        const struct xhci_hid_device *device = &xhci->mice[i];
        if (!device->active) continue;
        if (device->secondary_active &&
            device->secondary_kind == XHCI_HID_KEYBOARD) return true;
        for (size_t j = 0U; j < XHCI_MAX_EXTRA_HID_INTERFACES; ++j)
            if (device->extra_hid[j].active &&
                device->extra_hid[j].kind == XHCI_HID_KEYBOARD) return true;
    }
    for (size_t i = 0U; i < XHCI_MAX_GAMEPADS; ++i) {
        const struct xhci_hid_device *device = &xhci->gamepads[i];
        if (!device->active) continue;
        for (size_t j = 0U; j < XHCI_MAX_EXTRA_HID_INTERFACES; ++j)
            if (device->extra_hid[j].active &&
                device->extra_hid[j].kind == XHCI_HID_KEYBOARD) return true;
    }
    return false;
}

static bool xhci_has_mouse(const struct xhci_controller *xhci) {
    if (xhci == NULL) return false;
    for (size_t i = 0U; i < XHCI_MAX_MICE; ++i)
        if (xhci->mice[i].active) return true;
    for (size_t i = 0U; i < XHCI_MAX_KEYBOARDS; ++i) {
        const struct xhci_hid_device *device = &xhci->keyboards[i];
        if (!device->active) continue;
        if (device->secondary_active &&
            device->secondary_kind == XHCI_HID_MOUSE) return true;
        for (size_t j = 0U; j < XHCI_MAX_EXTRA_HID_INTERFACES; ++j)
            if (device->extra_hid[j].active &&
                device->extra_hid[j].kind == XHCI_HID_MOUSE) return true;
    }
    for (size_t i = 0U; i < XHCI_MAX_GAMEPADS; ++i) {
        const struct xhci_hid_device *device = &xhci->gamepads[i];
        if (!device->active) continue;
        for (size_t j = 0U; j < XHCI_MAX_EXTRA_HID_INTERFACES; ++j)
            if (device->extra_hid[j].active &&
                device->extra_hid[j].kind == XHCI_HID_MOUSE) return true;
    }
    return false;
}

static bool xhci_attach_hid_device(struct xhci_controller *xhci,
                                   const struct xhci_hid_device *device) {
    if (xhci == NULL || device == NULL || !device->active) return false;
    if (device->kind == XHCI_HID_KEYBOARD) {
        for (size_t i = 0U; i < XHCI_MAX_KEYBOARDS; ++i) {
            if (!xhci->keyboards[i].active) {
                xhci->keyboards[i] = *device;
                usb_hid_keyboard_state_reset(&xhci->keyboards[i].keyboard_state);
                serial_write("NEXUS USB HID KEYBOARD READY slot=");
                serial_write_hex(device->slot_id);
                serial_write(" vendor/product=");
                serial_write_hex(device->vendor_id);
                serial_write("/");
                serial_write_hex(device->product_id);
                serial_write(" root-port=");
                serial_write_hex(device->usb_path.root_port);
                serial_write(" route=");
                serial_write_hex(device->usb_path.route_string);
                serial_write(" depth=");
                serial_write_hex(device->usb_path.depth);
                serial_write("\r\n");
                return true;
            }
        }
    } else if (device->kind == XHCI_HID_MOUSE) {
        for (size_t i = 0U; i < XHCI_MAX_MICE; ++i) {
            if (!xhci->mice[i].active) {
                xhci->mice[i] = *device;
                serial_write("NEXUS USB HID MOUSE READY slot=");
                serial_write_hex(device->slot_id);
                serial_write(" vendor/product=");
                serial_write_hex(device->vendor_id);
                serial_write("/");
                serial_write_hex(device->product_id);
                serial_write(" root-port=");
                serial_write_hex(device->usb_path.root_port);
                serial_write(" route=");
                serial_write_hex(device->usb_path.route_string);
                serial_write(" depth=");
                serial_write_hex(device->usb_path.depth);
                serial_write("\r\n");
                return true;
            }
        }
    } else if (device->kind == XHCI_HID_GAMEPAD) {
        for (size_t i = 0U; i < XHCI_MAX_GAMEPADS; ++i) {
            if (!xhci->gamepads[i].active) {
                xhci->gamepads[i] = *device;
                serial_write("NEXUS USB HID GAMEPAD READY slot=");
                serial_write_hex(device->slot_id);
                serial_write(" vendor/product=");
                serial_write_hex(device->vendor_id);
                serial_write("/");
                serial_write_hex(device->product_id);
                serial_write(" root-port=");
                serial_write_hex(device->usb_path.root_port);
                serial_write(" route=");
                serial_write_hex(device->usb_path.route_string);
                serial_write(" depth=");
                serial_write_hex(device->usb_path.depth);
                serial_write("\r\n");
                return true;
            }
        }
    } else if (device->kind == XHCI_HID_BLUETOOTH) {
        return xhci_bluetooth_for_slot(xhci, device->slot_id) != NULL;
    } else if (device->kind == XHCI_HID_HUB) {
        for (size_t i = 0U; i < XHCI_MAX_HUBS; ++i) {
            if (!xhci->hubs[i].active) {
                xhci->hubs[i] = *device;
                serial_write("NEXUS USB HUB READY slot=");
                serial_write_hex(device->slot_id);
                serial_write(" ports=");
                serial_write_hex(device->hub_descriptor.port_count);
                serial_write(" vendor/product=");
                serial_write_hex(device->vendor_id);
                serial_write("/");
                serial_write_hex(device->product_id);
                serial_write(" root-port=");
                serial_write_hex(device->usb_path.root_port);
                serial_write(" route=");
                serial_write_hex(device->usb_path.route_string);
                serial_write(" depth=");
                serial_write_hex(device->usb_path.depth);
                serial_write("\r\n");
                return true;
            }
        }
    }
    return false;
}

static void xhci_notify_gamepad_disconnected(
    const struct xhci_hid_device *device) {
    if (device == NULL || device->kind != XHCI_HID_GAMEPAD) return;
    const struct nexus_usb_gamepad_event event = {
        .device_id = device->slot_id,
        .vendor_id = device->vendor_id,
        .product_id = device->product_id,
        .flags = NEXUS_USB_GAMEPAD_EVENT_DISCONNECTED,
        .buttons = 0U,
        .axis_count = 0U,
        .hat = 0xFFU
    };
    input_usb_gamepad_event(&event);
}

static void xhci_drop_hid_device(struct xhci_controller *xhci,
                                 struct xhci_hid_device *device) {
    if (xhci == NULL || device == NULL || !device->active) return;
    const uint8_t root_port = device->usb_path.root_port;
    const uint8_t hub_slot = device->usb_path.parent_hub_slot;
    const uint8_t hub_port = device->usb_path.parent_port;
    const bool root_attached = device->usb_path.depth == 0U;
    const bool input_device = device->kind == XHCI_HID_KEYBOARD ||
        device->kind == XHCI_HID_MOUSE || device->kind == XHCI_HID_GAMEPAD;
    if (device->kind == XHCI_HID_KEYBOARD) {
        input_usb_keyboard_release_state(&device->keyboard_state);
    } else if (device->kind == XHCI_HID_MOUSE) {
        const struct nexus_usb_mouse_event release = {0};
        input_usb_mouse_event(&release);
    } else if (device->kind == XHCI_HID_GAMEPAD) {
        xhci_notify_gamepad_disconnected(device);
    }
    xhci_release_hid_device(xhci, device);
    if (input_device && root_attached)
        xhci_schedule_input_retry(xhci, root_port);
    else if (input_device && hub_slot != 0U && hub_port != 0U)
        xhci_schedule_hub_input_retry(xhci, hub_slot, hub_port);
}

static bool xhci_mark_slot_as_hub(struct xhci_controller *xhci,
                                   struct xhci_hid_device *device) {
    if (xhci == NULL || device == NULL || device->slot_id == 0U)
        return false;
    volatile uint8_t *input_page = (volatile uint8_t *)memory_phys_to_virt(
        device->input_context_physical);
    volatile uint8_t *output_page = (volatile uint8_t *)memory_phys_to_virt(
        device->device_context_physical);
    if (input_page == NULL || output_page == NULL) return false;

    for (size_t i = 0U; i < XHCI_PAGE_SIZE; ++i) input_page[i] = 0U;
    volatile uint32_t *input = (volatile uint32_t *)(uintptr_t)input_page;
    volatile uint32_t *out_slot = (volatile uint32_t *)(uintptr_t)output_page;
    volatile uint32_t *in_slot = (volatile uint32_t *)(uintptr_t)(
        (uintptr_t)input_page + xhci->context_size);

    input[1] = 1U; /* Add Slot Context only. */
    for (size_t i = 0U; i < xhci->context_size / sizeof(uint32_t); ++i)
        in_slot[i] = out_slot[i];
    in_slot[0] |= 1U << 26; /* Hub = 1. */
    if (device->hub_descriptor.multi_tt) in_slot[0] |= 1U << 25;
    in_slot[1] = (in_slot[1] & 0x00FFFFFFU) |
        ((uint32_t)device->hub_descriptor.port_count << 24);

    return xhci_command(xhci, device->input_context_physical,
        XHCI_TRB_TYPE(XHCI_TRB_EVALUATE_CTX) |
        ((uint32_t)device->slot_id << 24), NULL);
}

static bool xhci_hub_control(struct xhci_controller *xhci,
                             struct xhci_hid_device *hub,
                             const struct nexus_usb_setup_packet *setup,
                             void *buffer) {
    if (xhci == NULL || hub == NULL || setup == NULL) return false;
    return xhci_control_transfer(xhci, hub,
        setup->request_type, setup->request,
        setup->value, setup->index, buffer, setup->length);
}

static bool xhci_hub_set_feature(struct xhci_controller *xhci,
                                 struct xhci_hid_device *hub,
                                 uint8_t port, uint16_t feature) {
    struct nexus_usb_setup_packet setup = {0};
    return nexus_usb_hub_set_port_feature_request(port, feature, &setup) &&
           xhci_hub_control(xhci, hub, &setup, NULL);
}

static bool xhci_hub_get_port_status(
    struct xhci_controller *xhci, struct xhci_hid_device *hub,
    uint8_t port, struct nexus_usb_hub_port_status *decoded) {
    struct nexus_usb_setup_packet setup = {0};
    if (!nexus_usb_hub_get_port_status_request(port, &setup)) return false;
    if (!xhci_hub_control(xhci, hub, &setup,
            (void *)(uintptr_t)hub->report_buffer)) return false;
    const uint8_t *status = (const uint8_t *)(uintptr_t)hub->report_buffer;
    return hub->hub_descriptor.superspeed
        ? nexus_usb3_hub_decode_port_status(status, decoded)
        : nexus_usb_hub_decode_port_status(status, decoded);
}

static bool xhci_hub_clear_change(struct xhci_controller *xhci,
                                  struct xhci_hid_device *hub,
                                  uint8_t port, uint16_t feature) {
    struct nexus_usb_setup_packet setup = {0};
    return nexus_usb_hub_clear_port_feature_request(port, feature, &setup) &&
           xhci_hub_control(xhci, hub, &setup, NULL);
}

static bool xhci_initialize_hub(struct xhci_controller *xhci,
                                struct xhci_hid_device *device,
                                uint8_t speed, uint8_t configuration_value,
                                bool multi_tt) {
    if (xhci == NULL || device == NULL || configuration_value == 0U) {
        serial_write("xHCI HUB: invalid initialization arguments\r\n");
        return false;
    }
    if (!xhci_control_transfer(xhci, device, 0x00U, 0x09U,
                               configuration_value, 0U, NULL, 0U)) {
        serial_write("xHCI HUB: SET_CONFIGURATION failed\r\n");
        return false;
    }

    struct nexus_usb_setup_packet descriptor_request = {0};
    if (!nexus_usb_hub_get_descriptor_request(speed >= 4U,
                                               &descriptor_request)) {
        serial_write("xHCI HUB: could not construct GET_DESCRIPTOR request\r\n");
        return false;
    }
    descriptor_request.length = 2U;
    if (!xhci_hub_control(xhci, device, &descriptor_request,
            (void *)(uintptr_t)device->report_buffer)) {
        serial_write("xHCI HUB: short GET_DESCRIPTOR request failed\r\n");
        return false;
    }

    const uint8_t descriptor_length = device->report_buffer[0];
    if (descriptor_length < (speed >= 4U ? 10U : 9U) ||
        descriptor_length > 64U) {
        serial_write("xHCI HUB: invalid descriptor length=");
        serial_write_hex(descriptor_length);
        serial_write("\r\n");
        return false;
    }
    descriptor_request.length = descriptor_length;
    if (!xhci_hub_control(xhci, device, &descriptor_request,
            (void *)(uintptr_t)device->report_buffer)) {
        serial_write("xHCI HUB: full GET_DESCRIPTOR request failed\r\n");
        return false;
    }

    const uint8_t *descriptor =
        (const uint8_t *)(uintptr_t)device->report_buffer;
    const bool parsed = speed >= 4U
        ? nexus_usb3_hub_parse_descriptor(descriptor, descriptor_length,
                                           &device->hub_descriptor)
        : nexus_usb_hub_parse_descriptor(descriptor, descriptor_length,
                                          multi_tt, &device->hub_descriptor);
    if (!parsed) {
        serial_write("xHCI HUB: descriptor parse failed len/type/ports=");
        serial_write_hex(descriptor_length);
        serial_write("/");
        serial_write_hex(descriptor[1]);
        serial_write("/");
        serial_write_hex(descriptor[2]);
        serial_write("\r\n");
        return false;
    }
    serial_write("xHCI HUB: descriptor accepted ports/power-delay-ms=");
    serial_write_hex(device->hub_descriptor.port_count);
    serial_write("/");
    serial_write_hex((uint32_t)device->hub_descriptor.power_on_to_good_2ms * 2U);
    serial_write("\r\n");

    if (!xhci_mark_slot_as_hub(xhci, device)) {
        serial_write("xHCI HUB: Evaluate Context marking Slot as Hub failed\r\n");
        return false;
    }

    /* Power every downstream port when the hub implements port power
     * switching. Ganged and individual switching both use PORT_POWER. */
    if (!device->hub_descriptor.no_power_switching) {
        for (uint8_t port = 1U;
             port <= device->hub_descriptor.port_count; ++port) {
            if (!xhci_hub_set_feature(xhci, device, port,
                    NEXUS_USB_HUB_FEATURE_PORT_POWER)) {
                serial_write("xHCI HUB: PORT_POWER failed on downstream port ");
                serial_write_hex(port);
                serial_write("\r\n");
                return false;
            }
        }
        /* Do not stall the boot CPU while the hub powers its ports.
         * timer_init() runs before xHCI initialization; once the main loop
         * enables timer IRQs, the hub scanner will wait out this deadline. */
        const uint64_t power_good_ms =
            (uint64_t)device->hub_descriptor.power_on_to_good_2ms * 2ULL;
        const uint64_t delay_ticks = (power_good_ms + 9ULL) / 10ULL;
        const uint64_t now = timer_ticks();
        device->hub_power_delay_pending = delay_ticks != 0U;
        device->hub_power_ready_tick =
            UINT64_MAX - now < delay_ticks ? UINT64_MAX : now + delay_ticks;
    }

    device->speed = speed;
    device->kind = XHCI_HID_HUB;
    device->active = true;
    device->hub_scan_cursor = 0U;
    serial_write(speed >= 4U
        ? "USB: SuperSpeed hub initialized on xHCI root port "
        : "USB: USB 2 hub initialized on xHCI root port ");
    serial_write_hex(device->port_number);
    serial_write(" ports=");
    serial_write_hex(device->hub_descriptor.port_count);
    serial_write("\r\n");
    return true;
}

static bool xhci_enumerate_hid_port(struct xhci_controller *xhci,
                                    const struct nexus_usb_path *path,
                                    uint8_t speed,
                                    struct xhci_hid_device *device,
                                    bool *input_candidate) {
    if (input_candidate != NULL) *input_candidate = false;
    if (xhci == NULL || path == NULL || device == NULL ||
        path->root_port == 0U) return false;
    *device = (struct xhci_hid_device){0};
    device->usb_path = *path;
    device->port_number = path->root_port;
    if (!xhci_command_enable_slot(xhci, &device->slot_id)) return false;

    if (!nexus_xhci_speed_supported(speed)) goto failed;
    const uint16_t default_packet =
        nexus_xhci_default_ep0_packet_size(speed);
    if (!xhci_setup_device_context(xhci, device, path, speed,
                                   default_packet)) goto failed;

    uint8_t descriptor[18] = {0U};
    if (!xhci_get_descriptor(xhci, device, 1U, 0U, 0U, 8U, descriptor))
        goto failed;
    const uint16_t descriptor_packet =
        nexus_xhci_descriptor_ep0_packet_size(speed, descriptor[7]);
    if (descriptor_packet != default_packet &&
        !xhci_update_ep0_packet(xhci, device, descriptor_packet)) goto failed;
    if (!xhci_get_descriptor(xhci, device, 1U, 0U, 0U,
                             sizeof(descriptor), descriptor)) goto failed;
    device->vendor_id = (uint16_t)(descriptor[8] |
        ((uint16_t)descriptor[9] << 8));
    device->product_id = (uint16_t)(descriptor[10] |
        ((uint16_t)descriptor[11] << 8));

    uint8_t config_header[9] = {0U};
    if (!xhci_get_descriptor(xhci, device, 2U, 0U, 0U,
                             sizeof(config_header), config_header)) goto failed;
    const uint16_t total_length = (uint16_t)(
        config_header[2] | ((uint16_t)config_header[3] << 8));
    if (total_length < 9U || total_length > 512U) goto failed;

    volatile uint8_t *config_buffer = NULL;
    uint64_t config_buffer_physical = 0U;
    if (!xhci_alloc_page(&config_buffer_physical, &config_buffer)) goto failed;
    for (size_t i = 0U; i < XHCI_PAGE_SIZE; ++i) config_buffer[i] = 0U;
    if (!xhci_control_transfer(xhci, device, 0x80U, 0x06U, 0x0200U, 0U,
                               (void *)(uintptr_t)config_buffer, total_length)) {
        (void)memory_free_page(config_buffer_physical);
        goto failed;
    }

    bool has_usb_hub_interface = false;
    bool hub_multi_tt = false;
    for (size_t descriptor_offset = 0U;
         descriptor_offset + 2U <= total_length;) {
        const uint8_t descriptor_length = config_buffer[descriptor_offset];
        const uint8_t descriptor_type =
            config_buffer[descriptor_offset + 1U];
        if (descriptor_length < 2U ||
            descriptor_offset + descriptor_length > total_length) {
            (void)memory_free_page(config_buffer_physical);
            goto failed;
        }
        if (descriptor_type == 4U && descriptor_length >= 9U) {
            serial_write("xHCI USB CONFIG: interface class/subclass/protocol=");
            serial_write_hex(config_buffer[descriptor_offset + 5U]);
            serial_write("/");
            serial_write_hex(config_buffer[descriptor_offset + 6U]);
            serial_write("/");
            serial_write_hex(config_buffer[descriptor_offset + 7U]);
            serial_write("\r\n");
            if (config_buffer[descriptor_offset + 5U] == 3U ||
                config_buffer[descriptor_offset + 5U] == 9U) {
                if (input_candidate != NULL) *input_candidate = true;
            }
            if (config_buffer[descriptor_offset + 5U] == 9U) {
                has_usb_hub_interface = true;
                hub_multi_tt = config_buffer[descriptor_offset + 7U] == 2U;
            }
        }
        descriptor_offset += descriptor_length;
    }
    struct nexus_bluetooth_usb_interface bluetooth_interface = {0};
    const bool has_bluetooth_interface =
        nexus_bluetooth_usb_find_interface_for_speed(
            (const uint8_t *)(uintptr_t)config_buffer,
            total_length, speed >= 4U, &bluetooth_interface);
    if (has_bluetooth_interface && input_candidate != NULL)
        *input_candidate = true;
    if (has_usb_hub_interface) {
        serial_write("xHCI: USB hub interface found; configuration=");
        serial_write_hex(config_buffer[5]);
        serial_write(" speed=");
        serial_write_hex(speed);
        serial_write("\r\n");
        const bool initialized = xhci_initialize_hub(xhci, device, speed,
            config_buffer[5], hub_multi_tt);
        if (initialized) {
            const size_t bitmap_bytes =
                ((size_t)device->hub_descriptor.port_count + 1U + 7U) / 8U;
            struct nexus_usb_hub_interrupt_endpoint hub_endpoint = {0};
            const bool found_hub_endpoint = speed >= 4U
                ? nexus_usb3_hub_find_interrupt_endpoint(
                    (const uint8_t *)(uintptr_t)config_buffer,
                    total_length, bitmap_bytes, &hub_endpoint)
                : nexus_usb_hub_find_interrupt_endpoint(
                    (const uint8_t *)(uintptr_t)config_buffer,
                    total_length, bitmap_bytes, &hub_endpoint);
            if (found_hub_endpoint) {
                const bool configured = speed >= 4U
                    ? xhci_configure_interrupt_endpoint_ex(
                        xhci, device, hub_endpoint.address,
                        hub_endpoint.max_packet, hub_endpoint.interval, speed,
                        hub_endpoint.max_burst_size,
                        hub_endpoint.bytes_per_interval)
                    : xhci_configure_interrupt_endpoint(
                        xhci, device, hub_endpoint.address,
                        hub_endpoint.max_packet, hub_endpoint.interval, speed);
                if (configured &&
                    xhci_schedule_interrupt_read(xhci, device)) {
                    device->hub_interrupt_active = true;
                    serial_write("xHCI HUB: interrupt-IN change notifications active endpoint=");
                    serial_write_hex(hub_endpoint.address);
                    serial_write(" packet=");
                    serial_write_hex(hub_endpoint.max_packet);
                    serial_write("\r\n");
                } else {
                    if (device->interrupt_ring.physical != 0U)
                        (void)memory_free_page(
                            device->interrupt_ring.physical);
                    device->interrupt_ring = (struct xhci_ring){0};
                    device->endpoint_id = 0U;
                    device->max_packet = 0U;
                    serial_write("xHCI HUB: interrupt-IN setup failed; using GET_STATUS polling fallback\r\n");
                }
            } else {
                serial_write("xHCI HUB: no usable interrupt-IN endpoint; using GET_STATUS polling fallback\r\n");
            }
        }
        (void)memory_free_page(config_buffer_physical);
        if (!initialized) goto failed;
        return true;
    }

    if (has_bluetooth_interface) {
        const uint8_t configuration_value = config_buffer[5];
        (void)memory_free_page(config_buffer_physical);
        device->speed = speed;
        device->port_number = path->root_port;
        if (!xhci_initialize_bluetooth(xhci, device,
                &bluetooth_interface, configuration_value, speed))
            goto failed;
        device->kind = XHCI_HID_BLUETOOTH;
        device->active = true;
        return true;
    }

    uint8_t interface_number = 0U;
    uint8_t configuration_value = 0U;
    uint8_t endpoint_address = 0U;
    uint16_t max_packet = 0U;
    uint8_t interval = 0U;
    uint16_t report_descriptor_length = 0U;
    enum xhci_hid_kind kind = XHCI_HID_NONE;
    struct nexus_usb_hid_interface_set hid_interfaces = {0};
    const bool boot_hid = xhci_find_boot_hid(
        (const uint8_t *)(uintptr_t)config_buffer, total_length,
        &interface_number, &configuration_value, &endpoint_address,
        &max_packet, &interval, &report_descriptor_length, &kind,
        &hid_interfaces);
    (void)memory_free_page(config_buffer_physical);
    if (!boot_hid) goto failed;

    if (!xhci_control_transfer(xhci, device, 0x00U, 0x09U,
                               configuration_value, 0U, NULL, 0U)) goto failed;
    if (kind == XHCI_HID_GAMEPAD) {
        if (!xhci_control_transfer(xhci, device, 0x81U, 0x06U,
                0x2200U, interface_number,
                (void *)(uintptr_t)device->report_buffer,
                report_descriptor_length)) goto failed;

        const uint8_t *hid_descriptor =
            (const uint8_t *)(uintptr_t)device->report_buffer;
        if (usb_hid_generic_parse_descriptor_multi_for_kind(
                hid_descriptor, report_descriptor_length,
                NEXUS_USB_HID_GENERIC_KEYBOARD,
                &device->generic_multi_layout)) {
            kind = XHCI_HID_KEYBOARD;
            device->generic_report_protocol = true;
        } else if (usb_hid_generic_parse_descriptor_multi_for_kind(
                hid_descriptor, report_descriptor_length,
                NEXUS_USB_HID_GENERIC_MOUSE,
                &device->generic_multi_layout)) {
            kind = XHCI_HID_MOUSE;
            device->generic_report_protocol = true;
        } else if (!usb_hid_gamepad_parse_descriptor_multi(
                hid_descriptor, report_descriptor_length,
                &device->gamepad_multi_layout)) {
            goto failed;
        } else {
            kind = XHCI_HID_GAMEPAD;
            device->gamepad_state = (struct nexus_usb_gamepad_event){0};
            device->gamepad_state.device_id = device->slot_id;
            device->gamepad_state.vendor_id = device->vendor_id;
            device->gamepad_state.product_id = device->product_id;
            device->gamepad_state.axis_count =
                device->gamepad_multi_layout.axis_count;
            device->gamepad_state.hat = 0xFFU;
        }
        const uint8_t report_bytes = device->generic_report_protocol
            ? device->generic_multi_layout.max_report_bytes
            : device->gamepad_multi_layout.max_report_bytes;
        if (report_bytes > max_packet) goto failed;
    } else if (kind == XHCI_HID_MOUSE) {
        /* Prefer the mouse's Report protocol so wheel, side buttons, and
         * higher-resolution axes are not lost to the 3-byte Boot format. */
        if (!xhci_load_generic_hid_report_protocol(xhci, device,
                interface_number, report_descriptor_length,
                max_packet, kind, true)) {
            if (!xhci_control_transfer(xhci, device, 0x21U, 0x0BU,
                    0U, interface_number, NULL, 0U)) goto failed;
            serial_write("xHCI: mouse report protocol unavailable; using boot protocol fallback\r\n");
        } else {
            serial_write("xHCI: mouse report protocol active (wheel/buttons enabled)\r\n");
        }
    } else {
        /* Full report protocol gives modern keyboards their NKRO layout.
         * Fall back to the standard boot report only when parsing/setup fails. */
        if (xhci_load_generic_hid_report_protocol(xhci, device,
                interface_number, report_descriptor_length,
                max_packet, kind, true)) {
            serial_write("xHCI: keyboard report protocol active (NKRO-capable)\r\n");
        } else {
            if (!xhci_control_transfer(xhci, device, 0x21U, 0x0BU,
                    0U, interface_number, NULL, 0U)) goto failed;
            serial_write("xHCI: keyboard using boot protocol fallback\r\n");
        }
    }
    const struct nexus_usb_hid_interface *primary_hid_interface = NULL;
    for (uint8_t i = 0U; i < hid_interfaces.interface_count; ++i) {
        if (hid_interfaces.interfaces[i].number == interface_number) {
            primary_hid_interface = &hid_interfaces.interfaces[i];
            break;
        }
    }
    if (primary_hid_interface == NULL ||
        !xhci_configure_hid_interrupt_endpoint(
            xhci, device, primary_hid_interface, speed))
        goto failed;
    device->kind = kind;
    device->port_number = path->root_port;
    device->active = true;
    if (!xhci_schedule_interrupt_read(xhci, device)) goto failed;
    serial_write(kind == XHCI_HID_KEYBOARD
        ? "USB: HID boot keyboard attached to xHCI port "
        : kind == XHCI_HID_MOUSE
        ? "USB: HID boot mouse attached to xHCI port "
        : "USB: generic HID gamepad attached to xHCI port ");
    serial_write_hex(path->root_port);
    serial_write("\r\n");

    /* One USB address may expose several HID functions. Keep each interface
     * attached to the same slot, regardless of which input class was selected
     * as the primary interface during enumeration. */
    if (kind == XHCI_HID_KEYBOARD || kind == XHCI_HID_MOUSE ||
        kind == XHCI_HID_GAMEPAD) {
        uint8_t secondary_interface_number = 0xFFU;
        if (kind == XHCI_HID_KEYBOARD || kind == XHCI_HID_MOUSE) {
            if (!xhci_configure_secondary_hid_interface(xhci, device,
                    &hid_interfaces, interface_number, kind, speed,
                    &secondary_interface_number)) {
                serial_write("xHCI: secondary composite HID interface unavailable; primary interface remains active\r\n");
            }
        }
        for (uint8_t i = 0U; i < hid_interfaces.interface_count; ++i) {
            const struct nexus_usb_hid_interface *candidate =
                &hid_interfaces.interfaces[i];
            if (candidate->number == interface_number ||
                candidate->number == secondary_interface_number) continue;
            struct xhci_hid_extra_endpoint *free_endpoint = NULL;
            for (size_t j = 0U; j < XHCI_MAX_EXTRA_HID_INTERFACES; ++j) {
                if (!device->extra_hid[j].active) {
                    free_endpoint = &device->extra_hid[j];
                    break;
                }
            }
            if (free_endpoint == NULL) {
                serial_write("xHCI: composite HID endpoint capacity reached; remaining interfaces skipped\r\n");
                break;
            }
            if (!xhci_configure_extra_hid_interface(xhci, device,
                    candidate, speed, free_endpoint)) {
                serial_write("xHCI: unsupported additional HID interface skipped number=");
                serial_write_hex(candidate->number);
                serial_write("\r\n");
            }
        }
    }
    return true;

failed:
    serial_write("xHCI: HID enumeration failed on root port ");
    serial_write_hex(path->root_port);
    serial_write(" VID/PID=");
    serial_write_hex(device->vendor_id);
    serial_write("/");
    serial_write_hex(device->product_id);
    serial_write("\r\n");
    xhci_release_hid_device(xhci, device);
    return false;
}

/*
 * Request exclusive xHCI ownership from system firmware before resetting or
 * programming the controller. The ownership semaphores are byte-addressable;
 * use byte accesses so the OS never races a BIOS update to the adjacent byte.
 */
static bool xhci_handoff_bios(struct xhci_controller *xhci,
                              uint32_t hccparams1) {
    uint32_t offset = nexus_xhci_extended_cap_start(hccparams1);
    if (offset == 0U) return true; /* Legacy handoff capability is optional. */

    for (uint32_t visited = 0U; visited < 256U; ++visited) {
        if (offset < 0x20U || (offset & 0x03U) != 0U) {
            serial_write("xHCI: invalid extended-capability pointer\r\n");
            return false;
        }
        uint32_t header = 0U;
        if (!xhci_read32(xhci, offset, &header)) {
            serial_write("xHCI: unable to read extended-capability chain\r\n");
            return false;
        }
        if (nexus_xhci_legacy_capability_id(header) == 1U) {
            uint8_t bios_owned = 0U;
            uint8_t os_owned = 0U;
            if (!xhci_read8(xhci, (uint64_t)offset + 2U, &bios_owned) ||
                !xhci_read8(xhci, (uint64_t)offset + 3U, &os_owned)) {
                serial_write("xHCI: unable to read BIOS/OS ownership semaphores\r\n");
                return false;
            }
            if (!xhci_write8(xhci, (uint64_t)offset + 3U,
                    nexus_xhci_request_os_ownership(os_owned))) {
                serial_write("xHCI: unable to request OS controller ownership\r\n");
                return false;
            }

            bool released = nexus_xhci_bios_ownership_released(bios_owned);
            for (uint32_t spin = 0U; !released &&
                 spin < XHCI_BIOS_HANDOFF_TIMEOUT; ++spin) {
                if (!xhci_read8(xhci, (uint64_t)offset + 2U, &bios_owned))
                    return false;
                released = nexus_xhci_bios_ownership_released(bios_owned);
                if (!released) __asm__ volatile ("pause");
            }
            if (!released) {
                serial_write("xHCI: firmware did not release BIOS ownership; refusing unsafe takeover\r\n");
                return false;
            }

            uint32_t control_status = 0U;
            if (!xhci_read32(xhci, (uint64_t)offset + 4U,
                             &control_status) ||
                !xhci_write32(xhci, (uint64_t)offset + 4U,
                    nexus_xhci_disable_legacy_smi(control_status))) {
                serial_write("xHCI: unable to disable firmware SMI sources\r\n");
                return false;
            }
            serial_write("xHCI: BIOS ownership released; OS owns controller, legacy SMIs disabled\r\n");
            return true;
        }

        offset = nexus_xhci_extended_cap_next(offset, header);
        if (offset == 0U) return true;
    }
    serial_write("xHCI: extended-capability chain exceeded safety bound\r\n");
    return false;
}

static bool xhci_try_controller(const struct nexus_pci_device *pci_device) {
    struct xhci_controller *xhci = &controller;
    *xhci = (struct xhci_controller){0};
    if (pci_device == NULL || pci_device->class_code != 0x0CU ||
        pci_device->subclass != 0x03U ||
        pci_device->programming_interface != 0x30U) return false;

    struct nexus_pci_bar bar;
    if (!pci_decode_bar(pci_device, 0U, &bar) || bar.io_space ||
        !bar.assigned || !pci_enable_memory_bus_master(pci_device)) {
        serial_write("xHCI: unavailable BAR0 or PCI bus-master setup failed\r\n");
        return false;
    }
    xhci->bar_base = bar.base;

    volatile uint32_t *cap = xhci_map_register(xhci, 0U);
    if (cap == NULL) return false;
    const uint32_t cap0 = *cap;
    xhci->cap_length = (uint8_t)(cap0 & 0xFFU);
    xhci->version = (uint16_t)(cap0 >> 16);
    if (xhci->cap_length < 0x20U) return false;

    uint32_t hcsparams1, hcsparams2, hccparams;
    uint32_t db_offset, rt_offset;
    if (!xhci_read32(xhci, 0x04U, &hcsparams1) ||
        !xhci_read32(xhci, 0x08U, &hcsparams2) ||
        !xhci_read32(xhci, 0x10U, &hccparams) ||
        !xhci_read32(xhci, 0x14U, &db_offset) ||
        !xhci_read32(xhci, 0x18U, &rt_offset)) return false;

    if (!xhci_handoff_bios(xhci, hccparams)) return false;

    xhci->hcsparams1 = hcsparams1;
    xhci->hcsparams2 = hcsparams2;
    xhci->hccparams1 = hccparams;
    xhci->max_ports = nexus_xhci_root_port_count(hcsparams1);
    if (xhci->max_ports == 0U) {
        serial_write("xHCI: controller reports zero root ports\r\n");
        return false;
    }
    xhci->doorbell_offset = db_offset & ~0x03U;
    xhci->runtime_offset = rt_offset & ~0x1FU;
    /* HCCPARAMS1.CSZ is bit 2; bit 0 is AC64. */
    xhci->context_size = (hccparams & (1U << 2)) != 0U ? 64U : 32U;

    if (!xhci_start_controller(xhci, hcsparams1, hcsparams2, hccparams))
        return false;
    if (!xhci_validate_kernel_mapping("controller initialization complete"))
        return false;
    xhci->initialized = true;

    /*
     * The hardware advertises an 8-bit MaxPorts value. Use a 16-bit loop
     * counter so a controller with 255 ports cannot wrap back to port zero.
     * Input-device slot limits are independent of port discovery.
     */
    for (uint16_t port = 1U; port <= xhci->max_ports; ++port) {
        const uint8_t port_number = (uint8_t)port;
        uint64_t port_offset = 0U;
        uint32_t port_status = 0U;
        if (!nexus_xhci_port_register_offset(xhci->cap_length,
                port_number, &port_offset) ||
            !xhci_read32(xhci, port_offset, &port_status)) continue;
        xhci->root_port_connected[port_number] =
            nexus_xhci_port_connected(port_status);
        if (!xhci->root_port_connected[port_number]) continue;
        uint8_t speed = 0U;
        if (!xhci_port_reset(xhci, port_number, &speed)) {
            (void)nexus_xhci_port_reset_failed(
                &xhci->root_port_reset_attempts[port_number],
                &xhci->root_port_connected[port_number]);
            continue;
        }
        if (!xhci_validate_kernel_mapping("root-port reset"))
            return false;
        nexus_xhci_port_reset_succeeded(
            &xhci->root_port_reset_attempts[port_number]);
        serial_write("xHCI: connected root port ");
        serial_write_hex(port_number);
        serial_write(" speed=");
        serial_write_hex(speed);
        serial_write("\r\n");

        struct nexus_usb_path path = {0};
        if (!nexus_usb_path_root(port_number, &path)) continue;
        struct xhci_hid_device device = {0};
        bool input_candidate = false;
        if (!xhci_enumerate_hid_port(xhci, &path, speed, &device,
                                     &input_candidate)) {
            if (input_candidate) xhci_schedule_input_retry(xhci, port_number);
            continue;
        }
        if (!xhci_validate_kernel_mapping("USB device descriptor/configuration enumeration"))
            return false;
        if (!xhci_attach_hid_device(xhci, &device)) {
            xhci_release_hid_device(xhci, &device);
            if (input_candidate) xhci_schedule_input_retry(xhci, port_number);
        } else {
            xhci_clear_input_retry(xhci, port_number);
        }
        if (!xhci_validate_kernel_mapping("USB HID device context/endpoint attach"))
            return false;
    }
    bool any_gamepad = false;
    for (size_t i = 0U; i < XHCI_MAX_GAMEPADS; ++i)
        any_gamepad = any_gamepad || xhci->gamepads[i].active;
    bool any_hub = false;
    for (size_t i = 0U; i < XHCI_MAX_HUBS; ++i)
        any_hub = any_hub || xhci->hubs[i].active;
    bool any_bluetooth = false;
    for (size_t i = 0U; i < XHCI_MAX_BLUETOOTH; ++i)
        any_bluetooth = any_bluetooth || xhci->bluetooths[i].active;
    if (!xhci_has_keyboard(xhci) && !xhci_has_mouse(xhci) &&
        !any_gamepad && !any_hub && !any_bluetooth) {
        serial_write("xHCI: no supported HID input or downstream hub found\r\n");
        return false;
    }
    xhci->pci_device = pci_device;
    return true;
}


static bool xhci_device_on_port(const struct xhci_controller *xhci,
                                uint8_t port_number) {
    if (xhci == NULL) return false;
    for (size_t i = 0U; i < XHCI_MAX_KEYBOARDS; ++i)
        if (xhci->keyboards[i].active &&
            xhci->keyboards[i].port_number == port_number) return true;
    for (size_t i = 0U; i < XHCI_MAX_MICE; ++i)
        if (xhci->mice[i].active &&
            xhci->mice[i].port_number == port_number) return true;
    for (size_t i = 0U; i < XHCI_MAX_GAMEPADS; ++i)
        if (xhci->gamepads[i].active &&
            xhci->gamepads[i].port_number == port_number) return true;
    for (size_t i = 0U; i < XHCI_MAX_HUBS; ++i)
        if (xhci->hubs[i].active &&
            xhci->hubs[i].port_number == port_number) return true;
    for (size_t i = 0U; i < XHCI_MAX_BLUETOOTH; ++i)
        if (xhci->bluetooths[i].active &&
            xhci->bluetooths[i].usb_device.port_number == port_number)
            return true;
    return false;
}

static void xhci_detach_hub_children(struct xhci_controller *xhci,
                                       uint8_t parent_hub_slot,
                                       uint8_t parent_port) {
    if (xhci == NULL || parent_hub_slot == 0U || parent_port == 0U)
        return;
    for (size_t i = 0U; i < XHCI_MAX_KEYBOARDS; ++i) {
        struct xhci_hid_device *device = &xhci->keyboards[i];
        if (!device->active ||
            device->usb_path.parent_hub_slot != parent_hub_slot ||
            device->usb_path.parent_port != parent_port) continue;
        input_usb_keyboard_release_state(&device->keyboard_state);
        serial_write("USB: HID keyboard disconnected from hub slot=");
        serial_write_hex(parent_hub_slot);
        serial_write(" port=");
        serial_write_hex(parent_port);
        serial_write("\r\n");
        xhci_release_hid_device(xhci, device);
    }
    for (size_t i = 0U; i < XHCI_MAX_MICE; ++i) {
        struct xhci_hid_device *device = &xhci->mice[i];
        if (!device->active ||
            device->usb_path.parent_hub_slot != parent_hub_slot ||
            device->usb_path.parent_port != parent_port) continue;
        const struct nexus_usb_mouse_event release = {0};
        input_usb_mouse_event(&release);
        serial_write("USB: HID mouse disconnected from hub slot=");
        serial_write_hex(parent_hub_slot);
        serial_write(" port=");
        serial_write_hex(parent_port);
        serial_write("\r\n");
        xhci_release_hid_device(xhci, device);
    }
    for (size_t i = 0U; i < XHCI_MAX_GAMEPADS; ++i) {
        struct xhci_hid_device *device = &xhci->gamepads[i];
        if (!device->active ||
            device->usb_path.parent_hub_slot != parent_hub_slot ||
            device->usb_path.parent_port != parent_port) continue;
        xhci_notify_gamepad_disconnected(device);
        xhci_release_hid_device(xhci, device);
    }
    for (size_t i = 0U; i < XHCI_MAX_BLUETOOTH; ++i) {
        struct xhci_bluetooth_device *bluetooth = &xhci->bluetooths[i];
        if (bluetooth->active &&
            bluetooth->usb_device.usb_path.parent_hub_slot == parent_hub_slot &&
            bluetooth->usb_device.usb_path.parent_port == parent_port)
            xhci_bluetooth_release(xhci, bluetooth, true);
    }
    for (size_t i = 0U; i < XHCI_MAX_HUBS; ++i) {
        struct xhci_hid_device *child_hub = &xhci->hubs[i];
        if (!child_hub->active ||
            child_hub->usb_path.parent_hub_slot != parent_hub_slot ||
            child_hub->usb_path.parent_port != parent_port) continue;
        const uint8_t child_slot = child_hub->slot_id;
        for (uint8_t port = 1U;
             port <= child_hub->hub_descriptor.port_count; ++port)
            xhci_detach_hub_children(xhci, child_slot, port);
        xhci_release_hid_device(xhci, child_hub);
    }
}

static void xhci_detach_hub_subtree(struct xhci_controller *xhci,
                                    struct xhci_hid_device *hub) {
    if (xhci == NULL || hub == NULL || !hub->active ||
        hub->kind != XHCI_HID_HUB) return;
    const uint8_t hub_slot = hub->slot_id;
    for (uint8_t port = 1U; port <= hub->hub_descriptor.port_count; ++port)
        xhci_detach_hub_children(xhci, hub_slot, port);
}

static void xhci_detach_port(struct xhci_controller *xhci,
                             uint8_t port_number) {
    for (size_t i = 0U; i < XHCI_MAX_KEYBOARDS; ++i) {
        struct xhci_hid_device *device = &xhci->keyboards[i];
        if (device->active && device->port_number == port_number) {
            input_usb_keyboard_release_state(&device->keyboard_state);
            xhci_release_hid_device(xhci, device);
            serial_write("USB: HID keyboard disconnected from xHCI port ");
            serial_write_hex(port_number);
            serial_write("\r\n");
        }
    }
    for (size_t i = 0U; i < XHCI_MAX_MICE; ++i) {
        struct xhci_hid_device *device = &xhci->mice[i];
        if (device->active && device->port_number == port_number) {
            const struct nexus_usb_mouse_event release = {0};
            input_usb_mouse_event(&release);
            xhci_release_hid_device(xhci, device);
            serial_write("USB: HID mouse disconnected from xHCI port ");
            serial_write_hex(port_number);
            serial_write("\r\n");
        }
    }
    for (size_t i = 0U; i < XHCI_MAX_GAMEPADS; ++i) {
        if (xhci->gamepads[i].active &&
            xhci->gamepads[i].port_number == port_number) {
            serial_write("USB: HID gamepad disconnected from xHCI port ");
            serial_write_hex(port_number);
            serial_write("\r\n");
            xhci_notify_gamepad_disconnected(&xhci->gamepads[i]);
            xhci_release_hid_device(xhci, &xhci->gamepads[i]);
        }
    }
    for (size_t i = 0U; i < XHCI_MAX_HUBS; ++i) {
        struct xhci_hid_device *hub = &xhci->hubs[i];
        if (hub->active && hub->port_number == port_number &&
            hub->usb_path.depth == 0U) {
            xhci_detach_hub_subtree(xhci, hub);
            xhci_release_hid_device(xhci, hub);
        }
    }
    for (size_t i = 0U; i < XHCI_MAX_BLUETOOTH; ++i) {
        struct xhci_bluetooth_device *bluetooth = &xhci->bluetooths[i];
        if (bluetooth->active &&
            bluetooth->usb_device.port_number == port_number &&
            bluetooth->usb_device.usb_path.depth == 0U)
            xhci_bluetooth_release(xhci, bluetooth, true);
    }
}

static void xhci_hub_clear_port_changes(
    struct xhci_controller *xhci, struct xhci_hid_device *hub,
    uint8_t port, uint16_t changes) {
    if ((changes & (1U << 0)) != 0U)
        (void)xhci_hub_clear_change(xhci, hub, port,
            NEXUS_USB_HUB_FEATURE_C_PORT_CONNECTION);
    if ((changes & (1U << 1)) != 0U)
        (void)xhci_hub_clear_change(xhci, hub, port,
            NEXUS_USB_HUB_FEATURE_C_PORT_ENABLE);
    if ((changes & (1U << 3)) != 0U)
        (void)xhci_hub_clear_change(xhci, hub, port,
            NEXUS_USB_HUB_FEATURE_C_PORT_OVER_CURRENT);
    if (hub->hub_descriptor.superspeed) {
        if ((changes & (1U << 5)) != 0U)
            (void)xhci_hub_clear_change(xhci, hub, port,
                NEXUS_USB3_HUB_FEATURE_C_PORT_BH_RESET);
        if ((changes & (1U << 6)) != 0U)
            (void)xhci_hub_clear_change(xhci, hub, port,
                NEXUS_USB3_HUB_FEATURE_C_PORT_LINK_STATE);
        if ((changes & (1U << 7)) != 0U)
            (void)xhci_hub_clear_change(xhci, hub, port,
                NEXUS_USB3_HUB_FEATURE_C_PORT_CONFIG_ERROR);
    } else {
        if ((changes & (1U << 2)) != 0U)
            (void)xhci_hub_clear_change(xhci, hub, port,
                NEXUS_USB_HUB_FEATURE_C_PORT_SUSPEND);
        if ((changes & (1U << 4)) != 0U)
            (void)xhci_hub_clear_change(xhci, hub, port,
                NEXUS_USB_HUB_FEATURE_C_PORT_RESET);
    }
}

static bool xhci_hub_reset_and_enumerate_child(
    struct xhci_controller *xhci, struct xhci_hid_device *hub,
    uint8_t port) {
    const uint16_t reset_feature = hub->hub_descriptor.superspeed
        ? NEXUS_USB3_HUB_FEATURE_PORT_BH_RESET
        : NEXUS_USB_HUB_FEATURE_PORT_RESET;
    const uint16_t reset_change = hub->hub_descriptor.superspeed
        ? NEXUS_USB3_HUB_FEATURE_C_PORT_BH_RESET
        : NEXUS_USB_HUB_FEATURE_C_PORT_RESET;

    if (!xhci_hub_set_feature(xhci, hub, port, reset_feature)) return false;

    struct nexus_usb_hub_port_status status = {0};
    bool reset_done = false;
    for (uint32_t spin = 0U; spin < 5000U; ++spin) {
        if (!xhci_hub_get_port_status(xhci, hub, port, &status))
            return false;
        if (!status.connected) return false;
        if (!status.resetting && status.enabled) {
            reset_done = true;
            break;
        }
        __asm__ volatile ("pause");
    }
    if (!reset_done || status.speed == NEXUS_USB_SPEED_UNKNOWN)
        return false;

    (void)xhci_hub_clear_change(xhci, hub, port, reset_change);
    struct nexus_usb_path child_path = {0};
    if (!nexus_usb_path_child(&hub->usb_path, hub->slot_id,
                              port, &child_path)) return false;
    const bool child_needs_tt =
        status.speed == NEXUS_USB_SPEED_LOW ||
        status.speed == NEXUS_USB_SPEED_FULL;
    /* An inherited TT is needed only by a low/full-speed child. A high-speed
     * or SuperSpeed child must not carry an ancestor's translator fields. */
    child_path.parent_hub_uses_tt = false;
    child_path.tt_hub_slot = 0U;
    child_path.tt_port = 0U;
    if (child_needs_tt && hub->speed == 3U) {
        /* This high-speed hub is the nearest TT provider. */
        child_path.parent_hub_uses_tt = true;
        child_path.tt_hub_slot = hub->slot_id;
        child_path.tt_port = port;
    } else if (child_needs_tt && hub->usb_path.parent_hub_uses_tt) {
        /* Preserve an upstream translator through an intervening full-speed
         * hub so its low/full-speed descendants reference the actual TT. */
        child_path.parent_hub_uses_tt = true;
        child_path.tt_hub_slot = hub->usb_path.tt_hub_slot;
        child_path.tt_port = hub->usb_path.tt_port;
    }

    struct xhci_hid_device child = {0};
    bool input_candidate = false;
    if (!xhci_enumerate_hid_port(xhci, &child_path,
            (uint8_t)status.speed, &child, &input_candidate)) {
        if (input_candidate)
            xhci_schedule_hub_input_retry(xhci, hub->slot_id, port);
        else
            xhci_clear_hub_input_retry(xhci, hub->slot_id, port);
        /* Unknown/non-input devices are not put into the HID retry queue. */
        serial_write("USB: downstream device enumerated but no supported HID interface found on hub slot=");
        serial_write_hex(hub->slot_id);
        serial_write(" port=");
        serial_write_hex(port);
        serial_write("\r\n");
        return true;
    }
    if (!xhci_attach_hid_device(xhci, &child)) {
        xhci_release_hid_device(xhci, &child);
        if (input_candidate)
            xhci_schedule_hub_input_retry(xhci, hub->slot_id, port);
        return true;
    }
    xhci_clear_hub_input_retry(xhci, hub->slot_id, port);

    serial_write("USB: downstream input device enumerated through hub slot ");
    serial_write_hex(hub->slot_id);
    serial_write(" port=");
    serial_write_hex(port);
    serial_write("\r\n");
    return true;
}

static void xhci_process_hub_port_status(
    struct xhci_controller *xhci, struct xhci_hid_device *hub,
    uint8_t port, const struct nexus_usb_hub_port_status *status) {
    if (xhci == NULL || hub == NULL || status == NULL ||
        port == 0U || port > hub->hub_descriptor.port_count) return;

    const bool was_connected = hub->hub_port_connected[port];
    const bool connection_change = (status->change_bits & 1U) != 0U;
    const bool retry_due = nexus_xhci_input_retry_due(
        &hub->hub_input_retry[port], timer_ticks());
    if (was_connected != status->connected ||
        (connection_change && status->connected)) {
        if (was_connected || connection_change)
            xhci_detach_hub_children(xhci, hub->slot_id, port);
        hub->hub_port_connected[port] = false;
        if (status->connected) {
            hub->hub_port_connected[port] =
                xhci_hub_reset_and_enumerate_child(xhci, hub, port);
            if (!hub->hub_port_connected[port] &&
                hub->hub_input_retry[port].pending)
                xhci_schedule_hub_input_retry(xhci, hub->slot_id, port);
        } else {
            xhci_clear_hub_input_retry(xhci, hub->slot_id, port);
            serial_write("USB: downstream hub port disconnected slot=");
            serial_write_hex(hub->slot_id);
            serial_write(" port=");
            serial_write_hex(port);
            serial_write("\r\n");
        }
    } else if (status->connected && retry_due) {
        /* The child is still present, but its initial HID setup or a later
         * endpoint transfer failed. Re-enumerate only this known input port. */
        if (!xhci_hub_reset_and_enumerate_child(xhci, hub, port))
            xhci_schedule_hub_input_retry(xhci, hub->slot_id, port);
    }
    xhci_hub_clear_port_changes(xhci, hub, port, status->change_bits);
}

static bool xhci_process_hub_interrupt_report(
    struct xhci_controller *xhci, struct xhci_hid_device *hub,
    const uint8_t *bitmap, size_t bitmap_length) {
    if (xhci == NULL || hub == NULL || bitmap == NULL) return false;
    uint16_t changed_ports = 0U;
    bool hub_status_changed = false;
    if (!nexus_usb_hub_decode_change_bitmap(bitmap, bitmap_length,
            hub->hub_descriptor.port_count, &changed_ports,
            &hub_status_changed)) return false;
    if (hub_status_changed) {
        serial_write("xHCI HUB: hub-level status change reported slot=");
        serial_write_hex(hub->slot_id);
        serial_write("\r\n");
    }
    for (uint8_t port = 1U;
         port <= hub->hub_descriptor.port_count; ++port) {
        if ((changed_ports & (uint16_t)(1U << (port - 1U))) == 0U)
            continue;
        struct nexus_usb_hub_port_status status = {0};
        if (!xhci_hub_get_port_status(xhci, hub, port, &status)) continue;
        xhci_process_hub_port_status(xhci, hub, port, &status);
    }
    return true;
}

/* Hubs without an interrupt-IN endpoint retain a GET_STATUS polling fallback.
 * Interrupt-capable hubs receive one complete successful initial sweep for
 * already-connected children, then use the endpoint bitmap for changes. */
static void xhci_poll_usb_hubs(struct xhci_controller *xhci) {
    if (xhci == NULL || !xhci->initialized) return;
    for (size_t i = 0U; i < XHCI_MAX_HUBS; ++i) {
        struct xhci_hid_device *hub = &xhci->hubs[i];
        if (!hub->active || hub->kind != XHCI_HID_HUB ||
            hub->hub_descriptor.port_count == 0U) continue;
        if (hub->hub_power_delay_pending) {
            if (timer_ticks() < hub->hub_power_ready_tick) continue;
            hub->hub_power_delay_pending = false;
            serial_write("USB: hub downstream ports are powered and ready slot=");
            serial_write_hex(hub->slot_id);
            serial_write("\r\n");
        }
        /* Interrupt-capable hubs stop ordinary polling after their first
         * sweep, but scheduled HID recovery still needs a fresh port status. */
        for (uint8_t retry_port = 1U;
             retry_port <= hub->hub_descriptor.port_count; ++retry_port) {
            if (!nexus_xhci_input_retry_due(
                    &hub->hub_input_retry[retry_port], timer_ticks()))
                continue;
            struct nexus_usb_hub_port_status retry_status = {0};
            if (xhci_hub_get_port_status(xhci, hub, retry_port,
                                         &retry_status)) {
                xhci_process_hub_port_status(
                    xhci, hub, retry_port, &retry_status);
            } else {
                xhci_schedule_hub_input_retry(
                    xhci, hub->slot_id, retry_port);
            }
        }
        if (hub->hub_interrupt_active && hub->hub_initial_scan_complete)
            continue;

        hub->hub_scan_cursor = (uint8_t)(
            (hub->hub_scan_cursor % hub->hub_descriptor.port_count) + 1U);
        const uint8_t port = hub->hub_scan_cursor;
        struct nexus_usb_hub_port_status status = {0};
        if (xhci_hub_get_port_status(xhci, hub, port, &status)) {
            xhci_process_hub_port_status(xhci, hub, port, &status);
            hub->hub_port_scanned[port] = true;
            bool all_ports_scanned = true;
            for (uint8_t candidate = 1U;
                 candidate <= hub->hub_descriptor.port_count; ++candidate) {
                if (!hub->hub_port_scanned[candidate]) {
                    all_ports_scanned = false;
                    break;
                }
            }
            hub->hub_initial_scan_complete = all_ports_scanned;
        }
    }
}

static void xhci_rescan_root_ports_internal(struct xhci_controller *xhci) {
    if (xhci == NULL || !xhci->initialized) return;
    const uint64_t now = timer_ticks();
    for (uint16_t port = 1U; port <= xhci->max_ports; ++port) {
        const uint8_t port_number = (uint8_t)port;
        uint64_t port_offset = 0U;
        uint32_t port_status = 0U;
        if (!nexus_xhci_port_register_offset(xhci->cap_length,
                port_number, &port_offset) ||
            !xhci_read32(xhci, port_offset, &port_status)) continue;

        const bool connected = nexus_xhci_port_connected(port_status);
        const bool changed =
            xhci->root_port_connected[port_number] != connected;
        const bool retry_due = nexus_xhci_input_retry_due(
            &xhci->input_retry[port_number], now);

        if (!connected) {
            if (xhci->root_port_connected[port_number] ||
                xhci->input_retry[port_number].pending)
                xhci_detach_port(xhci, port_number);
            xhci->root_port_connected[port_number] = false;
            xhci->root_port_reset_attempts[port_number] = 0U;
            xhci_clear_input_retry(xhci, port_number);
            continue;
        }

        /* Do not reset unrelated attached devices during watchdog scans.
         * Retry only a new connection or a previously identified input path. */
        if (!changed && !retry_due) continue;
        xhci->root_port_connected[port_number] = true;

        uint8_t speed = nexus_xhci_port_speed_id(port_status);
        const bool need_reset = changed || (port_status & XHCI_PORT_PED) == 0U;
        if (need_reset && !xhci_port_reset(xhci, port_number, &speed)) {
            (void)nexus_xhci_port_reset_failed(
                &xhci->root_port_reset_attempts[port_number],
                &xhci->root_port_connected[port_number]);
            if (xhci->input_retry[port_number].pending)
                xhci_schedule_input_retry(xhci, port_number);
            continue;
        }
        if (need_reset)
            nexus_xhci_port_reset_succeeded(
                &xhci->root_port_reset_attempts[port_number]);

        struct nexus_usb_path path = {0};
        if (!nexus_usb_path_root(port_number, &path)) {
            xhci_clear_input_retry(xhci, port_number);
            continue;
        }
        struct xhci_hid_device device = {0};
        bool input_candidate = false;
        if (!xhci_enumerate_hid_port(xhci, &path, speed, &device,
                                     &input_candidate)) {
            if (input_candidate ||
                xhci->input_retry[port_number].pending)
                xhci_schedule_input_retry(xhci, port_number);
            else
                xhci_clear_input_retry(xhci, port_number);
            continue;
        }
        if (!xhci_attach_hid_device(xhci, &device)) {
            xhci_release_hid_device(xhci, &device);
            if (input_candidate) xhci_schedule_input_retry(xhci, port_number);
        } else {
            xhci_clear_input_retry(xhci, port_number);
        }
    }
}

static void xhci_handle_port_status_change(struct xhci_controller *xhci,
                                           const struct xhci_trb *event) {
    if (xhci == NULL || event == NULL) return;
    /* xHCI Port Status Change Event: Port ID occupies parameter[31:24]. */
    const uint8_t port_number = (uint8_t)(event->parameter >> 24);
    if (port_number == 0U || port_number > xhci->max_ports) return;

    uint64_t port_offset = 0U;
    uint32_t port_status = 0U;
    if (!nexus_xhci_port_register_offset(xhci->cap_length,
                                         port_number, &port_offset)) return;
    if (!xhci_read32(xhci, port_offset, &port_status)) return;

    const bool was_connected = xhci->root_port_connected[port_number];
    xhci->root_port_connected[port_number] =
        nexus_xhci_port_connected(port_status);
    if (!xhci->root_port_connected[port_number]) {
        xhci->root_port_reset_attempts[port_number] = 0U;
        xhci_clear_input_retry(xhci, port_number);
        xhci_detach_port(xhci, port_number);
        return;
    }
    if (was_connected || xhci_device_on_port(xhci, port_number)) return;

    uint8_t speed = 0U;
    if (!xhci_port_reset(xhci, port_number, &speed)) {
        (void)nexus_xhci_port_reset_failed(
            &xhci->root_port_reset_attempts[port_number],
            &xhci->root_port_connected[port_number]);
        return;
    }
    nexus_xhci_port_reset_succeeded(
        &xhci->root_port_reset_attempts[port_number]);

    struct nexus_usb_path path = {0};
    if (!nexus_usb_path_root(port_number, &path)) return;
    struct xhci_hid_device device = {0};
    bool input_candidate = false;
    if (!xhci_enumerate_hid_port(xhci, &path, speed, &device,
                                 &input_candidate)) {
        if (input_candidate) xhci_schedule_input_retry(xhci, port_number);
        return;
    }

    if (!xhci_attach_hid_device(xhci, &device)) {
        xhci_release_hid_device(xhci, &device);
        if (input_candidate) xhci_schedule_input_retry(xhci, port_number);
    } else {
        xhci_clear_input_retry(xhci, port_number);
    }
}

bool xhci_init(void) {
    usb_hid_keyboard_reset();
    uint32_t candidates = 0U;
    serial_write("USB: scanning PCI inventory for xHCI host controllers\r\n");
    for (uint32_t i = 0U; i < pci_stored_device_count(); ++i) {
        const struct nexus_pci_device *device = pci_device_at(i);
        if (device == NULL) continue;
        const enum nexus_usb_host_controller_kind host_kind =
            nexus_usb_host_controller_classify(device->class_code,
                device->subclass, device->programming_interface);
        if (host_kind == NEXUS_USB_HOST_UNKNOWN) continue;
        if (!nexus_usb_host_controller_driver_available(host_kind)) {
            serial_write("USB: detected legacy ");
            serial_write(nexus_usb_host_controller_name(host_kind));
            serial_write(" host controller; controller driver is not yet available\r\n");
            continue;
        }
        ++candidates;
        serial_write("USB: xHCI controller BDF/vendor/device=");
        serial_write_hex(device->bus);
        serial_write(":");
        serial_write_hex(device->slot);
        serial_write(".");
        serial_write_hex(device->function);
        serial_write(" ");
        serial_write_hex(device->vendor_id);
        serial_write("/");
        serial_write_hex(device->device_id);
        serial_write("\r\n");
        if (xhci_try_controller(device)) return true;
    }
    const bool ehci_running = ehci_controller_init_all();
    if (candidates == 0U && !ehci_running) {
        serial_write("USB: no operational USB host-controller core found; use another supported input path\r\n");
    } else if (ehci_running) {
        serial_write("USB: EHCI controller core is active; root-port monitoring is available, HID enumeration is still pending\r\n");
    } else {
        serial_write("USB: xHCI controllers found but no supported directly attached HID device was initialized\r\n");
    }
    return false;
}

void xhci_rescan(void) {
    xhci_rescan_root_ports_internal(&controller);
}

static bool xhci_stop_for_reinitialization(struct xhci_controller *xhci) {
    uint32_t command = 0U;
    if (!xhci_read32(xhci, (uint64_t)xhci->cap_length, &command))
        return false;
    if ((command & XHCI_USBCMD_RUN) != 0U &&
        !xhci_write32(xhci, (uint64_t)xhci->cap_length,
                      command & ~XHCI_USBCMD_RUN)) return false;
    return xhci_wait_register(xhci, (uint64_t)xhci->cap_length + 4U,
                              XHCI_USBSTS_HALTED, true);
}

static void xhci_release_all_input_devices(struct xhci_controller *xhci) {
    for (size_t i = 0U; i < XHCI_MAX_KEYBOARDS; ++i) {
        struct xhci_hid_device *device = &xhci->keyboards[i];
        if (!device->active) continue;
        input_usb_keyboard_release_state(&device->keyboard_state);
        if (device->secondary_active &&
            device->secondary_kind == XHCI_HID_KEYBOARD)
            input_usb_keyboard_release_state(
                &device->secondary_keyboard_state);
        if (device->secondary_active &&
            device->secondary_kind == XHCI_HID_MOUSE) {
            const struct nexus_usb_mouse_event mouse_release = {0};
            input_usb_mouse_event(&mouse_release);
        }
        for (size_t j = 0U; j < XHCI_MAX_EXTRA_HID_INTERFACES; ++j) {
            struct xhci_hid_extra_endpoint *extra = &device->extra_hid[j];
            if (!extra->active) continue;
            if (extra->kind == XHCI_HID_KEYBOARD) {
                input_usb_keyboard_release_state(&extra->keyboard_state);
            } else if (extra->kind == XHCI_HID_MOUSE) {
                const struct nexus_usb_mouse_event mouse_release = {0};
                input_usb_mouse_event(&mouse_release);
            }
        }
        xhci_free_hid_device_dma(xhci, device);
    }
    for (size_t i = 0U; i < XHCI_MAX_MICE; ++i) {
        struct xhci_hid_device *device = &xhci->mice[i];
        if (!device->active) continue;
        const struct nexus_usb_mouse_event release = {0};
        input_usb_mouse_event(&release);
        if (device->secondary_active &&
            device->secondary_kind == XHCI_HID_KEYBOARD) {
            input_usb_keyboard_release_state(
                &device->secondary_keyboard_state);
        }
        if (device->secondary_active &&
            device->secondary_kind == XHCI_HID_MOUSE)
            input_usb_mouse_event(&release);
        for (size_t j = 0U; j < XHCI_MAX_EXTRA_HID_INTERFACES; ++j) {
            struct xhci_hid_extra_endpoint *extra = &device->extra_hid[j];
            if (!extra->active) continue;
            if (extra->kind == XHCI_HID_KEYBOARD) {
                input_usb_keyboard_release_state(&extra->keyboard_state);
            } else if (extra->kind == XHCI_HID_MOUSE) {
                const struct nexus_usb_mouse_event mouse_release = {0};
                input_usb_mouse_event(&mouse_release);
            }
        }
        xhci_free_hid_device_dma(xhci, device);
    }
    for (size_t i = 0U; i < XHCI_MAX_GAMEPADS; ++i) {
        struct xhci_hid_device *device = &xhci->gamepads[i];
        if (!device->active) continue;
        xhci_notify_gamepad_disconnected(device);
        xhci_free_hid_device_dma(xhci, device);
    }
    for (size_t i = 0U; i < XHCI_MAX_HUBS; ++i) {
        struct xhci_hid_device *hub = &xhci->hubs[i];
        if (hub->active) xhci_free_hid_device_dma(xhci, hub);
    }
    /* Controller is halted here, so all Bluetooth endpoint DMA can be freed. */
    for (size_t i = 0U; i < XHCI_MAX_BLUETOOTH; ++i) {
        struct xhci_bluetooth_device *bluetooth = &xhci->bluetooths[i];
        if (!bluetooth->active) continue;
        xhci_bluetooth_free_transfer_resources(bluetooth);
        xhci_free_hid_device_dma(xhci, &bluetooth->usb_device);
        *bluetooth = (struct xhci_bluetooth_device){0};
    }
}

static void xhci_release_controller_dma(struct xhci_controller *xhci) {
    if (xhci == NULL) return;
    if (xhci->scratchpad_array_physical != 0U) {
        volatile uint64_t *array = (volatile uint64_t *)memory_phys_to_virt(
            xhci->scratchpad_array_physical);
        if (array != NULL) {
            for (uint32_t i = 0U; i < xhci->scratchpad_count; ++i)
                if (array[i] != 0U) (void)memory_free_page(array[i]);
        }
        (void)memory_free_page(xhci->scratchpad_array_physical);
    }
    if (xhci->command_ring.physical != 0U)
        (void)memory_free_page(xhci->command_ring.physical);
    if (xhci->event_ring_physical != 0U)
        (void)memory_free_page(xhci->event_ring_physical);
    if (xhci->erst_physical != 0U)
        (void)memory_free_page(xhci->erst_physical);
    if (xhci->dcbaa_physical != 0U)
        (void)memory_free_page(xhci->dcbaa_physical);

    xhci->dcbaa = NULL;
    xhci->dcbaa_physical = 0U;
    xhci->scratchpad_array_physical = 0U;
    xhci->scratchpad_count = 0U;
    xhci->command_ring = (struct xhci_ring){0};
    xhci->event_ring = NULL;
    xhci->event_ring_physical = 0U;
    xhci->event_dequeue = 0U;
    xhci->event_cycle = 1U;
    xhci->erst_physical = 0U;
}

static bool xhci_reprobe_pci_controller(struct xhci_controller *xhci) {
    if (xhci == NULL || xhci->pci_device == NULL) return false;

    /* Firmware may have placed the controller in a lower PCI power state and
     * cleared the Memory Space Enable / Bus Master Enable bits. Restore PCI
     * access before touching BAR0. */
    if (!pci_enable_memory_bus_master(xhci->pci_device)) {
        serial_write("xHCI: unable to restore PCI memory decoding/bus mastering\r\n");
        return false;
    }

    struct nexus_pci_bar bar = {0};
    if (!pci_decode_bar(xhci->pci_device, 0U, &bar) ||
        bar.io_space || !bar.assigned || bar.base == 0U) {
        serial_write("xHCI: PCI BAR0 could not be restored after power loss\r\n");
        return false;
    }
    if (bar.base != xhci->bar_base) {
        xhci->bar_base = bar.base;
        /* Old MMIO mappings remain mapped but are no longer part of the
         * active register lookup cache. */
        xhci->mapping_count = 0U;
    }

    uint32_t cap0 = 0U;
    uint32_t hcsparams1 = 0U, hcsparams2 = 0U, hccparams1 = 0U;
    uint32_t db_offset = 0U, rt_offset = 0U;
    if (!xhci_read32(xhci, 0U, &cap0) ||
        !xhci_read32(xhci, 0x04U, &hcsparams1) ||
        !xhci_read32(xhci, 0x08U, &hcsparams2) ||
        !xhci_read32(xhci, 0x10U, &hccparams1) ||
        !xhci_read32(xhci, 0x14U, &db_offset) ||
        !xhci_read32(xhci, 0x18U, &rt_offset)) return false;

    const uint8_t cap_length = (uint8_t)(cap0 & 0xFFU);
    const uint8_t ports = nexus_xhci_root_port_count(hcsparams1);
    if (cap_length < 0x20U || ports == 0U) return false;

    xhci->cap_length = cap_length;
    xhci->version = (uint16_t)(cap0 >> 16);
    xhci->hcsparams1 = hcsparams1;
    xhci->hcsparams2 = hcsparams2;
    xhci->hccparams1 = hccparams1;
    xhci->max_ports = ports;
    xhci->doorbell_offset = db_offset & ~0x03U;
    xhci->runtime_offset = rt_offset & ~0x1FU;
    xhci->context_size = (hccparams1 & (1U << 2)) != 0U ? 64U : 32U;

    serial_write("xHCI: PCI BAR and controller capability registers restored\r\n");
    return true;
}

static bool xhci_reinitialize_after_power_loss(struct xhci_controller *xhci) {
    if (xhci == NULL || xhci->pci_device == NULL ||
        xhci->hcsparams1 == 0U) return false;

    /* Restore PCI config access first, then verify the controller is
     * halted before releasing any DMA memory. */
    if (!xhci_reprobe_pci_controller(xhci)) {
        serial_write("xHCI: PCI access could not be restored; retaining all DMA resources\r\n");
        return false;
    }

    /* Stop DMA before releasing any controller/device memory. If halt cannot
     * be confirmed, deliberately retain the DMA buffers to avoid use-after-free
     * by a controller that may still be bus-mastering. */
    if (!xhci_stop_for_reinitialization(xhci)) {
        serial_write("xHCI: cannot confirm controller halt; retaining DMA memory for safety\r\n");
        return false;
    }

    xhci_release_all_input_devices(xhci);
    xhci_release_controller_dma(xhci);
    xhci->initialized = false;
    for (size_t i = 0U; i <= NEXUS_XHCI_MAX_ROOT_PORTS; ++i)
        xhci->root_port_connected[i] = false;

    serial_write("xHCI: rebuilding command/event rings and device contexts after power loss\r\n");
    if (!xhci_start_controller(xhci, xhci->hcsparams1,
                               xhci->hcsparams2, xhci->hccparams1)) {
        serial_write("xHCI: controller reinitialization failed; USB input remains unavailable\r\n");
        return false;
    }

    xhci->initialized = true;
    xhci->last_root_scan_tick = timer_ticks();
    xhci_rescan_root_ports_internal(xhci);
    serial_write("xHCI: controller reinitialized; root ports rescanned\r\n");
    return true;
}

bool xhci_resume(void) {
    struct xhci_controller *xhci = &controller;
    if (!xhci->initialized) return false;
    uint32_t command = 0U;
    uint32_t status = 0U;
    const bool registers_read =
        xhci_read32(xhci, (uint64_t)xhci->cap_length, &command) &&
        xhci_read32(xhci, (uint64_t)xhci->cap_length + 4U, &status);
    if (registers_read &&
        nexus_xhci_resume_decide(command, status) ==
            NEXUS_XHCI_RESUME_RETAINED) {
        xhci_rescan_root_ports_internal(xhci);
        return true;
    }

    serial_write("xHCI: controller state lost across resume; attempting full reinitialization\r\n");
    return xhci_reinitialize_after_power_loss(xhci);
}

bool xhci_controller_owns_pci_device(
    const struct nexus_pci_device *device) {
    return controller.initialized && device != NULL &&
           controller.pci_device == device;
}

bool xhci_keyboard_ready(void) {
    return controller.initialized && xhci_has_keyboard(&controller);
}

bool xhci_mouse_ready(void) {
    return controller.initialized && xhci_has_mouse(&controller);
}

bool xhci_gamepads_ready(void) {
    if (!controller.initialized) return false;
    for (size_t i = 0U; i < XHCI_MAX_GAMEPADS; ++i)
        if (controller.gamepads[i].active) return true;
    return false;
}

bool xhci_bluetooth_get_status(struct nexus_bt_runtime_status *status) {
    if (status == NULL) return false;
    *status = (struct nexus_bt_runtime_status){0};
    if (!controller.initialized) return false;
    for (size_t i = 0U; i < XHCI_MAX_BLUETOOTH; ++i) {
        const struct xhci_bluetooth_device *bluetooth =
            &controller.bluetooths[i];
        if (!bluetooth->active) continue;
        if (status->adapter_count != UINT8_MAX) ++status->adapter_count;
        if (bluetooth->hci_host.state == NEXUS_BT_HCI_HOST_READY) {
            if (status->ready_adapters != UINT8_MAX)
                ++status->ready_adapters;
            if (bluetooth->scan_state == XHCI_BT_SCAN_ACTIVE &&
                status->scanning_adapters != UINT8_MAX)
                ++status->scanning_adapters;
            if (bluetooth->classic_inquiry_active &&
                status->classic_scanning_adapters != UINT8_MAX)
                ++status->classic_scanning_adapters;
        }
        if (UINT8_MAX - status->classic_device_count <
            bluetooth->classic_device_count)
            status->classic_device_count = UINT8_MAX;
        else
            status->classic_device_count =
                (uint8_t)(status->classic_device_count +
                          bluetooth->classic_device_count);
        if (UINT32_MAX - status->dropped_packets <
            bluetooth->dropped_packets)
            status->dropped_packets = UINT32_MAX;
        else
            status->dropped_packets += bluetooth->dropped_packets;
        for (size_t j = 0U; j < XHCI_BT_MAX_CONNECTIONS; ++j) {
            const struct xhci_bluetooth_link *link =
                &bluetooth->connections[j];
            if (!link->active) continue;
            if (status->connected_links != UINT8_MAX)
                ++status->connected_links;
            const bool encrypted = link->link.low_energy
                ? ((link->security_mode == XHCI_BT_SECURITY_SECURE_CONNECTIONS &&
                    link->smp_sc.state == NEXUS_BT_SMP_SC_ENCRYPTED) ||
                   (link->security_mode == XHCI_BT_SECURITY_LEGACY &&
                    link->smp.state == NEXUS_BT_SMP_ENCRYPTED))
                : link->classic_encrypted;
            if (encrypted && status->encrypted_links != UINT8_MAX)
                ++status->encrypted_links;
            if (nexus_bt_hogp_client_is_ready(&link->hogp) &&
                status->hogp_ready_links != UINT8_MAX)
                ++status->hogp_ready_links;
            if (nexus_bt_classic_hid_is_ready(&link->classic_hid) &&
                status->classic_hid_ready_links != UINT8_MAX)
                ++status->classic_hid_ready_links;
        }
    }
    return true;
}

bool xhci_bluetooth_get_pairing_request(
    struct nexus_bt_pairing_request *request) {
    if (request == NULL || !controller.initialized) return false;
    *request = (struct nexus_bt_pairing_request){0};
    for (size_t i = 0U; i < XHCI_MAX_BLUETOOTH; ++i) {
        const struct xhci_bluetooth_device *bluetooth =
            &controller.bluetooths[i];
        if (!bluetooth->active) continue;
        for (size_t j = 0U; j < XHCI_BT_MAX_CONNECTIONS; ++j) {
            const struct xhci_bluetooth_link *link =
                &bluetooth->connections[j];
            if (!link->active || !link->link.low_energy ||
                link->security_mode != XHCI_BT_SECURITY_SECURE_CONNECTIONS ||
                link->smp_sc.state !=
                    NEXUS_BT_SMP_SC_WAIT_NUMERIC_CONFIRMATION ||
                !link->smp_sc.numeric_confirmation_pending) continue;
            request->connection_handle = link->link.handle;
            request->numeric_value = link->smp_sc.numeric_value;
            request->low_energy = true;
            for (size_t k = 0U; k < 6U; ++k)
                request->peer_address[k] = link->link.peer_address[k];
            return true;
        }
        for (size_t j = 0U; j < XHCI_BT_MAX_CONNECTIONS; ++j) {
            const struct xhci_bluetooth_link *link =
                &bluetooth->connections[j];
            if (!link->active || link->link.low_energy ||
                !link->classic_numeric_confirmation_pending ||
                link->classic_pairing_failed) continue;
            request->connection_handle = link->link.handle;
            request->numeric_value = link->classic_numeric_value;
            request->low_energy = false;
            for (size_t k = 0U; k < 6U; ++k)
                request->peer_address[k] = link->link.peer_address[k];
            return true;
        }
    }
    return false;
}

bool xhci_bluetooth_confirm_pairing(
    uint16_t connection_handle, bool accept) {
    if (!controller.initialized || connection_handle == 0U ||
        connection_handle > 0x0FFFU) return false;
    for (size_t i = 0U; i < XHCI_MAX_BLUETOOTH; ++i) {
        struct xhci_bluetooth_device *bluetooth = &controller.bluetooths[i];
        if (!bluetooth->active) continue;
        struct xhci_bluetooth_link *link =
            xhci_bluetooth_find_link(bluetooth, connection_handle);
        if (link == NULL) continue;
        if (!link->link.low_energy &&
            link->classic_numeric_confirmation_pending &&
            !link->classic_pairing_failed) {
            uint8_t classic_command[24U] = {0U};
            size_t classic_length = 0U;
            if (!nexus_bt_hci_build_user_confirmation_reply(
                    link->link.peer_address, accept, classic_command,
                    sizeof(classic_command), &classic_length) ||
                !xhci_bluetooth_send_classic_command_for_link(
                    &controller, bluetooth, link,
                    classic_command, classic_length)) return false;
            link->classic_numeric_confirmation_pending = false;
            if (accept) {
                link->classic_user_confirmed = true;
                serial_write("USB Bluetooth: Classic Numeric Comparison accepted; awaiting authenticated SSP key and encryption\r\n");
            } else {
                xhci_bluetooth_fail_classic_security(bluetooth, link);
                serial_write("USB Bluetooth: Classic Numeric Comparison rejected; HIDP input remains disabled\r\n");
            }
            return true;
        }
        if (!link->link.low_energy ||
            link->security_mode != XHCI_BT_SECURITY_SECURE_CONNECTIONS ||
            link->smp_tx_pending ||
            link->smp_sc.state !=
                NEXUS_BT_SMP_SC_WAIT_NUMERIC_CONFIRMATION ||
            !link->smp_sc.numeric_confirmation_pending) continue;

        uint8_t response[17U] = {0U};
        size_t response_length = 0U;
        bool start_encryption = false;
        if (!nexus_bt_smp_sc_confirm_numeric(
                &link->smp_sc, accept, response, sizeof(response),
                &response_length, &start_encryption)) return false;
        if (response_length != 0U &&
            !xhci_bluetooth_queue_smp_response(
                link, response, response_length)) {
            xhci_bluetooth_fail_pairing(
                link, NEXUS_BT_SMP_REASON_BUSY);
            return false;
        }
        if (start_encryption) {
            link->start_encryption_pending = true;
            serial_write("USB Bluetooth: Numeric Comparison accepted; completing encrypted pairing\r\n");
        } else {
            link->security_deadline_tick = 0U;
            link->hogp.state = NEXUS_BT_HOGP_FAILED;
            link->hogp.awaiting_response = false;
            xhci_bluetooth_release_link_input(link);
            serial_write("USB Bluetooth: Numeric Comparison rejected; input remains disabled\r\n");
        }
        return true;
    }
    return false;
}

bool xhci_bluetooth_start_scan(void) {
    if (!controller.initialized) return false;
    bool found = false;
    for (size_t i = 0U; i < XHCI_MAX_BLUETOOTH; ++i) {
        struct xhci_bluetooth_device *bluetooth = &controller.bluetooths[i];
        if (!bluetooth->active ||
            bluetooth->hci_host.state != NEXUS_BT_HCI_HOST_READY) continue;
        found = true;
        if (bluetooth->scan_state == XHCI_BT_SCAN_ACTIVE ||
            bluetooth->scan_state == XHCI_BT_SCAN_ENABLE_PENDING ||
            bluetooth->scan_state == XHCI_BT_SCAN_ENABLE_IN_FLIGHT ||
            bluetooth->scan_state == XHCI_BT_SCAN_EXT_ENABLE_PENDING ||
            bluetooth->scan_state == XHCI_BT_SCAN_EXT_ENABLE_IN_FLIGHT)
            continue;
        if (bluetooth->scan_state == XHCI_BT_SCAN_CONNECT_PENDING ||
            bluetooth->scan_state == XHCI_BT_SCAN_CONNECT_IN_FLIGHT ||
            bluetooth->scan_state == XHCI_BT_SCAN_CONNECTING ||
            bluetooth->scan_state == XHCI_BT_SCAN_DISABLE_PENDING ||
            bluetooth->scan_state == XHCI_BT_SCAN_DISABLE_IN_FLIGHT ||
            bluetooth->scan_state == XHCI_BT_SCAN_EXT_DISABLE_PENDING ||
            bluetooth->scan_state == XHCI_BT_SCAN_EXT_DISABLE_IN_FLIGHT ||
            bluetooth->scan_state == XHCI_BT_SCAN_EXT_PARAMETERS_PENDING ||
            bluetooth->scan_state == XHCI_BT_SCAN_EXT_PARAMETERS_IN_FLIGHT)
            continue;
        bluetooth->scan_state = bluetooth->extended_scan_attempted
            ? (bluetooth->extended_scan_supported
                ? XHCI_BT_SCAN_EXT_ENABLE_PENDING : XHCI_BT_SCAN_ENABLE_PENDING)
            : XHCI_BT_SCAN_EXT_PARAMETERS_PENDING;
    }
    return found;
}

bool xhci_bluetooth_read_l2cap(uint16_t *connection_handle,
                               uint8_t *pdu, size_t pdu_capacity,
                               size_t *pdu_length) {
    if (!controller.initialized || connection_handle == NULL ||
        pdu == NULL || pdu_length == NULL) return false;
    *pdu_length = 0U;
    for (size_t i = 0U; i < XHCI_MAX_BLUETOOTH; ++i) {
        struct xhci_bluetooth_device *bluetooth = &controller.bluetooths[i];
        if (!bluetooth->active ||
            bluetooth->queue_head == bluetooth->queue_tail) continue;
        const struct xhci_bluetooth_pdu *item =
            &bluetooth->receive_queue[bluetooth->queue_head];
        *pdu_length = item->length;
        if (pdu_capacity < item->length) return false;
        *connection_handle = item->connection_handle;
        for (uint16_t j = 0U; j < item->length; ++j)
            pdu[j] = item->bytes[j];
        bluetooth->queue_head = (uint8_t)(
            (bluetooth->queue_head + 1U) % XHCI_BT_PDU_QUEUE_DEPTH);
        return true;
    }
    return false;
}

bool xhci_bluetooth_start_classic_inquiry(void) {
    if (!controller.initialized) return false;
    for (size_t i = 0U; i < XHCI_MAX_BLUETOOTH; ++i) {
        struct xhci_bluetooth_device *bluetooth = &controller.bluetooths[i];
        if (!bluetooth->active ||
            bluetooth->hci_host.state != NEXUS_BT_HCI_HOST_READY ||
            bluetooth->hci_host.outstanding_opcode != 0U ||
            bluetooth->classic_inquiry_active ||
            bluetooth->classic_inquiry_request_pending ||
            bluetooth->classic_connect_pending ||
            bluetooth->classic_connect_request_pending ||
            bluetooth->bulk_out_active) continue;
        if (bluetooth->scan_state != XHCI_BT_SCAN_ACTIVE &&
            bluetooth->scan_state != XHCI_BT_SCAN_DISABLED &&
            bluetooth->scan_state != XHCI_BT_SCAN_ENABLE_PENDING &&
            bluetooth->scan_state != XHCI_BT_SCAN_EXT_ENABLE_PENDING) continue;
        bluetooth->classic_device_count = 0U;
        bluetooth->classic_inquiry_request_pending = true;
        if (bluetooth->scan_state == XHCI_BT_SCAN_ACTIVE)
            bluetooth->scan_state = bluetooth->extended_scan_supported
                ? XHCI_BT_SCAN_EXT_DISABLE_PENDING : XHCI_BT_SCAN_DISABLE_PENDING;
        else if (bluetooth->scan_state == XHCI_BT_SCAN_ENABLE_PENDING ||
                 bluetooth->scan_state == XHCI_BT_SCAN_EXT_ENABLE_PENDING)
            bluetooth->scan_state = XHCI_BT_SCAN_DISABLED;
        return true;
    }
    return false;
}

size_t xhci_bluetooth_classic_device_count(void) {
    if (!controller.initialized) return 0U;
    size_t count = 0U;
    for (size_t i = 0U; i < XHCI_MAX_BLUETOOTH; ++i) {
        const struct xhci_bluetooth_device *bluetooth =
            &controller.bluetooths[i];
        if (bluetooth->active)
            count += bluetooth->classic_device_count;
    }
    return count;
}

bool xhci_bluetooth_get_classic_device(
    size_t index, struct nexus_bt_hci_classic_device *device) {
    if (!controller.initialized || device == NULL) return false;
    for (size_t i = 0U; i < XHCI_MAX_BLUETOOTH; ++i) {
        const struct xhci_bluetooth_device *bluetooth =
            &controller.bluetooths[i];
        if (!bluetooth->active) continue;
        if (index < bluetooth->classic_device_count) {
            *device = bluetooth->classic_devices[index];
            return true;
        }
        index -= bluetooth->classic_device_count;
    }
    return false;
}

bool xhci_bluetooth_connect_classic(size_t index) {
    if (!controller.initialized) return false;
    for (size_t i = 0U; i < XHCI_MAX_BLUETOOTH; ++i) {
        struct xhci_bluetooth_device *bluetooth = &controller.bluetooths[i];
        if (!bluetooth->active) continue;
        if (index >= bluetooth->classic_device_count) {
            index -= bluetooth->classic_device_count;
            continue;
        }
        if (bluetooth->hci_host.state != NEXUS_BT_HCI_HOST_READY ||
            bluetooth->hci_host.outstanding_opcode != 0U ||
            bluetooth->classic_inquiry_active ||
            bluetooth->classic_inquiry_request_pending ||
            bluetooth->classic_connect_pending ||
            bluetooth->classic_connect_request_pending ||
            bluetooth->bulk_out_active ||
            (bluetooth->scan_state != XHCI_BT_SCAN_ACTIVE &&
             bluetooth->scan_state != XHCI_BT_SCAN_DISABLED &&
             bluetooth->scan_state != XHCI_BT_SCAN_ENABLE_PENDING &&
             bluetooth->scan_state != XHCI_BT_SCAN_EXT_ENABLE_PENDING))
            return false;
        const struct nexus_bt_hci_classic_device *peer =
            &bluetooth->classic_devices[index];
        bluetooth->classic_connect_target = *peer;
        bluetooth->classic_connect_request_pending = true;
        if (bluetooth->scan_state == XHCI_BT_SCAN_ACTIVE)
            bluetooth->scan_state = bluetooth->extended_scan_supported
                ? XHCI_BT_SCAN_EXT_DISABLE_PENDING : XHCI_BT_SCAN_DISABLE_PENDING;
        else if (bluetooth->scan_state == XHCI_BT_SCAN_ENABLE_PENDING ||
                 bluetooth->scan_state == XHCI_BT_SCAN_EXT_ENABLE_PENDING)
            bluetooth->scan_state = XHCI_BT_SCAN_DISABLED;
        return true;
    }
    return false;
}

bool xhci_bluetooth_read_advertisement(
    struct nexus_bt_hci_advertisement *advertisement) {
    if (!controller.initialized || advertisement == NULL) return false;
    for (size_t i = 0U; i < XHCI_MAX_BLUETOOTH; ++i) {
        struct xhci_bluetooth_device *bluetooth = &controller.bluetooths[i];
        if (!bluetooth->active ||
            bluetooth->advertisement_head == bluetooth->advertisement_tail)
            continue;
        *advertisement =
            bluetooth->advertisements[bluetooth->advertisement_head];
        bluetooth->advertisement_head = (uint8_t)(
            (bluetooth->advertisement_head + 1U) &
            (XHCI_BT_ADV_QUEUE_DEPTH - 1U));
        return true;
    }
    return false;
}

bool xhci_bluetooth_connect_le(
    uint8_t address_type, const uint8_t address[6]) {
    if (!controller.initialized || address == NULL || address_type > 1U)
        return false;
    for (size_t i = 0U; i < XHCI_MAX_BLUETOOTH; ++i) {
        struct xhci_bluetooth_device *bluetooth = &controller.bluetooths[i];
        if (!bluetooth->active ||
            bluetooth->hci_host.state != NEXUS_BT_HCI_HOST_READY ||
            bluetooth->scan_state != XHCI_BT_SCAN_ACTIVE ||
            bluetooth->hci_host.outstanding_opcode != 0U) continue;
        bluetooth->peer_address_type = address_type;
        bluetooth->peer_is_extended = bluetooth->extended_scan_supported;
        for (size_t j = 0U; j < 6U; ++j)
            bluetooth->peer_address[j] = address[j];
        bluetooth->scan_state = bluetooth->extended_scan_supported
            ? XHCI_BT_SCAN_EXT_DISABLE_PENDING : XHCI_BT_SCAN_DISABLE_PENDING;
        return true;
    }
    return false;
}

bool xhci_bluetooth_connect_le_advertisement(
    const struct nexus_bt_hci_advertisement *advertisement) {
    if (!controller.initialized || advertisement == NULL ||
        !advertisement->connectable || advertisement->address_type > 3U ||
        (advertisement->extended && advertisement->data_status != 0U))
        return false;
    for (size_t i = 0U; i < XHCI_MAX_BLUETOOTH; ++i) {
        struct xhci_bluetooth_device *bluetooth = &controller.bluetooths[i];
        if (!bluetooth->active ||
            bluetooth->hci_host.state != NEXUS_BT_HCI_HOST_READY ||
            bluetooth->scan_state != XHCI_BT_SCAN_ACTIVE ||
            bluetooth->hci_host.outstanding_opcode != 0U) continue;
        if (advertisement->extended && !bluetooth->extended_scan_supported)
            return false;
        bluetooth->peer_address_type = advertisement->address_type;
        /* Extended Create Connection is required to match the currently
         * configured extended scanning procedure, even for a legacy-format
         * advertiser received while using that procedure. */
        bluetooth->peer_is_extended = bluetooth->extended_scan_supported;
        for (size_t j = 0U; j < 6U; ++j)
            bluetooth->peer_address[j] = advertisement->address[j];
        bluetooth->scan_state = bluetooth->extended_scan_supported
            ? XHCI_BT_SCAN_EXT_DISABLE_PENDING : XHCI_BT_SCAN_DISABLE_PENDING;
        return true;
    }
    return false;
}

bool xhci_bluetooth_send_l2cap(uint16_t connection_handle,
                               const uint8_t *pdu, size_t pdu_length) {
    if (!controller.initialized || connection_handle == 0U ||
        connection_handle > 0x0FFFU || pdu == NULL ||
        pdu_length < 4U || pdu_length > NEXUS_BT_ACL_MAX_L2CAP_PDU ||
        (uint16_t)(pdu[0] | ((uint16_t)pdu[1] << 8)) != pdu_length - 4U)
        return false;
    for (size_t i = 0U; i < XHCI_MAX_BLUETOOTH; ++i) {
        struct xhci_bluetooth_device *bluetooth = &controller.bluetooths[i];
        if (!bluetooth->active ||
            bluetooth->hci_host.state != NEXUS_BT_HCI_HOST_READY ||
            bluetooth->bulk_out_active ||
            xhci_bluetooth_find_link(bluetooth, connection_handle) == NULL)
            continue;

        /* Build the raw USB bulk payload (ACL header + complete L2CAP PDU)
         * without the H4 packet-type byte, then copy it into DMA-visible RAM. */
        uint8_t packet[NEXUS_BT_ACL_MAX_L2CAP_PDU + 4U];
        size_t acl_length = 0U;
        if (!nexus_bluetooth_usb_build_acl_packet(connection_handle, 2U,
                pdu, pdu_length, packet, sizeof(packet), &acl_length))
            return false;
        for (size_t j = 0U; j < acl_length; ++j)
            bluetooth->bulk_out_buffer[j] = packet[j];
        if (!xhci_schedule_bulk_endpoint(&controller,
                bluetooth->usb_device.slot_id,
                bluetooth->bulk_out_endpoint_id,
                &bluetooth->bulk_out_ring,
                bluetooth->bulk_out_buffer_physical,
                (uint16_t)acl_length, false)) return false;
        bluetooth->bulk_out_active = true;
        return true;
    }
    return false;
}

void xhci_poll(void) {
    ehci_controller_poll();
    struct xhci_controller *xhci = &controller;
    if (!xhci->initialized) return;

    const uint64_t now = timer_ticks();
    if (now >= xhci->last_root_scan_tick &&
        now - xhci->last_root_scan_tick >= 20U) {
        xhci->last_root_scan_tick = now;

        /* A kernel may return from firmware/platform sleep while the xHCI
         * controller has lost power or reset its operational state. Monitor
         * RUN/HALTED/CNR after wake and rebuild DMA state before queueing any
         * new endpoint transfers. If MMIO is temporarily unavailable, resume
         * fails closed and the next watchdog interval retries. */
        uint32_t command = 0U;
        uint32_t status = 0U;
        if (!xhci_read32(xhci, (uint64_t)xhci->cap_length, &command) ||
            !xhci_read32(xhci, (uint64_t)xhci->cap_length + 4U, &status) ||
            nexus_xhci_resume_decide(command, status) !=
                NEXUS_XHCI_RESUME_RETAINED) {
            (void)xhci_resume();
            if (!xhci->initialized) return;
        } else {
            xhci_rescan_root_ports_internal(xhci);
        }
    }

    struct xhci_trb event;
    while (xhci_poll_event_next(xhci, &event)) {
        const uint8_t event_type = xhci_event_type(&event);
        if (event_type == XHCI_TRB_PORT_EVENT) {
            xhci_handle_port_status_change(xhci, &event);
            continue;
        }
        if (event_type != XHCI_TRB_TRANSFER_EVENT) continue;
        const uint8_t slot = (uint8_t)(event.control >> 24);
        const uint8_t endpoint =
            (uint8_t)((event.control >> 16) & 0x1FU);

        /* Hub interrupt-IN packets are change bitmaps, not HID reports. */
        struct xhci_hid_device *hub_device = NULL;
        for (size_t i = 0U; i < XHCI_MAX_HUBS; ++i) {
            if (xhci->hubs[i].active &&
                xhci->hubs[i].kind == XHCI_HID_HUB &&
                xhci->hubs[i].hub_interrupt_active &&
                xhci->hubs[i].slot_id == slot &&
                xhci->hubs[i].endpoint_id == endpoint) {
                hub_device = &xhci->hubs[i];
                break;
            }
        }
        struct xhci_bluetooth_device *bluetooth =
            xhci_bluetooth_for_slot(xhci, slot);
        if (bluetooth != NULL &&
            (endpoint == bluetooth->event_endpoint_id ||
             endpoint == bluetooth->bulk_in_endpoint_id ||
             endpoint == bluetooth->bulk_out_endpoint_id)) {
            const uint8_t code = xhci_event_code(&event);
            const uint32_t residual = event.status & 0x00FFFFFFU;
            if (endpoint == bluetooth->event_endpoint_id) {
                bluetooth->event_transfer_active = false;
                if ((code == XHCI_CC_SUCCESS ||
                     code == XHCI_CC_SHORT_PACKET) &&
                    residual <= XHCI_BT_EVENT_TRANSFER_BYTES) {
                    const size_t received =
                        XHCI_BT_EVENT_TRANSFER_BYTES - residual;
                    if (received != 0U)
                        xhci_bluetooth_process_event(xhci, bluetooth,
                            (const uint8_t *)(uintptr_t)
                                bluetooth->event_buffer, received);
                } else {
                    xhci_bluetooth_count_drop(bluetooth);
                    serial_write("USB Bluetooth: HCI event endpoint transfer failed code=");
                    serial_write_hex(code);
                    serial_write("\r\n");
                }
                if (bluetooth->active &&
                    xhci_bluetooth_schedule_event(xhci, bluetooth)) {
                    bluetooth->event_transfer_active = true;
                } else {
                    bluetooth->hci_host.state = NEXUS_BT_HCI_HOST_FAILED;
                    serial_write("USB Bluetooth: HCI event endpoint could not be re-armed\r\n");
                }
            } else if (endpoint == bluetooth->bulk_in_endpoint_id) {
                bluetooth->bulk_in_transfer_active = false;
                if ((code == XHCI_CC_SUCCESS ||
                     code == XHCI_CC_SHORT_PACKET) &&
                    residual <= XHCI_BT_ACL_TRANSFER_BYTES) {
                    const size_t received =
                        XHCI_BT_ACL_TRANSFER_BYTES - residual;
                    if (received != 0U)
                        xhci_bluetooth_process_acl(bluetooth,
                            (const uint8_t *)(uintptr_t)
                                bluetooth->bulk_in_buffer, received);
                } else {
                    xhci_bluetooth_count_drop(bluetooth);
                    serial_write("USB Bluetooth: ACL bulk-IN transfer failed code=");
                    serial_write_hex(code);
                    serial_write("\r\n");
                }
                if (bluetooth->active &&
                    xhci_bluetooth_schedule_acl_in(xhci, bluetooth)) {
                    bluetooth->bulk_in_transfer_active = true;
                } else {
                    bluetooth->hci_host.state = NEXUS_BT_HCI_HOST_FAILED;
                    serial_write("USB Bluetooth: ACL bulk-IN endpoint could not be re-armed\r\n");
                }
            } else {
                bluetooth->bulk_out_active = false;
                const bool succeeded = code == XHCI_CC_SUCCESS ||
                                       code == XHCI_CC_SHORT_PACKET;
                if (bluetooth->classic_hid_tx_active) {
                    struct xhci_bluetooth_link *classic_link =
                        xhci_bluetooth_find_link(
                            bluetooth, bluetooth->classic_hid_tx_handle);
                    if (classic_link != NULL &&
                        classic_link->classic_hid_active)
                        nexus_bt_classic_hid_tx_complete(
                            &classic_link->classic_hid, succeeded);
                    bluetooth->classic_hid_tx_active = false;
                    bluetooth->classic_hid_tx_handle = 0U;
                }
                if (!succeeded) {
                    xhci_bluetooth_count_drop(bluetooth);
                    serial_write("USB Bluetooth: ACL bulk-OUT transfer failed code=");
                    serial_write_hex(code);
                    serial_write("\r\n");
                }
            }
            continue;
        }

        if (hub_device != NULL) {
            const uint8_t code = xhci_event_code(&event);
            if (code == XHCI_CC_SUCCESS || code == XHCI_CC_SHORT_PACKET) {
                const uint32_t residual = event.status & 0x00FFFFFFU;
                if (residual <= hub_device->max_packet) {
                    const size_t received =
                        (size_t)hub_device->max_packet - residual;
                    if (received != 0U &&
                        !xhci_process_hub_interrupt_report(xhci, hub_device,
                            (const uint8_t *)(uintptr_t)
                                hub_device->report_buffer, received)) {
                        serial_write("xHCI HUB: malformed interrupt change bitmap slot=");
                        serial_write_hex(hub_device->slot_id);
                        serial_write("\r\n");
                    }
                }
            } else {
                serial_write("xHCI HUB: interrupt endpoint transfer failed; falling back to GET_STATUS polling slot=");
                serial_write_hex(hub_device->slot_id);
                serial_write(" code=");
                serial_write_hex(code);
                serial_write("\r\n");
                hub_device->hub_interrupt_active = false;
                hub_device->hub_initial_scan_complete = false;
                hub_device->hub_scan_cursor = 0U;
                for (uint8_t port = 1U;
                     port <= hub_device->hub_descriptor.port_count; ++port)
                    hub_device->hub_port_scanned[port] = false;
            }

            if (hub_device->hub_interrupt_active &&
                !xhci_schedule_interrupt_read(xhci, hub_device)) {
                serial_write("xHCI HUB: could not re-arm interrupt endpoint; falling back to GET_STATUS polling slot=");
                serial_write_hex(hub_device->slot_id);
                serial_write("\r\n");
                hub_device->hub_interrupt_active = false;
                hub_device->hub_initial_scan_complete = false;
                hub_device->hub_scan_cursor = 0U;
                for (uint8_t port = 1U;
                     port <= hub_device->hub_descriptor.port_count; ++port)
                    hub_device->hub_port_scanned[port] = false;
            }
            continue;
        }

        struct xhci_hid_device *device = NULL;
        bool secondary = false;
        struct xhci_hid_extra_endpoint *extra_endpoint = NULL;

        for (size_t i = 0U; i < XHCI_MAX_KEYBOARDS && device == NULL; ++i) {
            if (xhci->keyboards[i].active &&
                slot == xhci->keyboards[i].slot_id &&
                endpoint == xhci->keyboards[i].endpoint_id)
                device = &xhci->keyboards[i];
        }
        for (size_t i = 0U; i < XHCI_MAX_MICE && device == NULL; ++i) {
            if (xhci->mice[i].active &&
                slot == xhci->mice[i].slot_id &&
                endpoint == xhci->mice[i].endpoint_id)
                device = &xhci->mice[i];
        }
        for (size_t i = 0U; i < XHCI_MAX_GAMEPADS && device == NULL; ++i) {
            if (xhci->gamepads[i].active &&
                slot == xhci->gamepads[i].slot_id &&
                endpoint == xhci->gamepads[i].endpoint_id)
                device = &xhci->gamepads[i];
        }

        if (device == NULL) {
            for (size_t i = 0U; i < XHCI_MAX_KEYBOARDS && device == NULL; ++i) {
                if (xhci->keyboards[i].active &&
                    xhci->keyboards[i].secondary_active &&
                    slot == xhci->keyboards[i].slot_id &&
                    endpoint == xhci->keyboards[i].secondary_endpoint_id) {
                    device = &xhci->keyboards[i];
                    secondary = true;
                }
            }
        }
        if (device == NULL) {
            for (size_t i = 0U; i < XHCI_MAX_MICE && device == NULL; ++i) {
                if (xhci->mice[i].active &&
                    xhci->mice[i].secondary_active &&
                    slot == xhci->mice[i].slot_id &&
                    endpoint == xhci->mice[i].secondary_endpoint_id) {
                    device = &xhci->mice[i];
                    secondary = true;
                }
            }
        }
        if (device == NULL) {
            for (size_t i = 0U; i < XHCI_MAX_KEYBOARDS && device == NULL; ++i) {
                struct xhci_hid_device *candidate = &xhci->keyboards[i];
                if (!candidate->active || candidate->slot_id != slot) continue;
                for (size_t j = 0U; j < XHCI_MAX_EXTRA_HID_INTERFACES; ++j) {
                    struct xhci_hid_extra_endpoint *extra =
                        &candidate->extra_hid[j];
                    if (extra->active && extra->endpoint_id == endpoint) {
                        device = candidate;
                        extra_endpoint = extra;
                        break;
                    }
                }
            }
        }
        if (device == NULL) {
            for (size_t i = 0U; i < XHCI_MAX_MICE && device == NULL; ++i) {
                struct xhci_hid_device *candidate = &xhci->mice[i];
                if (!candidate->active || candidate->slot_id != slot) continue;
                for (size_t j = 0U; j < XHCI_MAX_EXTRA_HID_INTERFACES; ++j) {
                    struct xhci_hid_extra_endpoint *extra =
                        &candidate->extra_hid[j];
                    if (extra->active && extra->endpoint_id == endpoint) {
                        device = candidate;
                        extra_endpoint = extra;
                        break;
                    }
                }
            }
        }
        if (device == NULL) {
            for (size_t i = 0U; i < XHCI_MAX_GAMEPADS && device == NULL; ++i) {
                struct xhci_hid_device *candidate = &xhci->gamepads[i];
                if (!candidate->active || candidate->slot_id != slot) continue;
                for (size_t j = 0U; j < XHCI_MAX_EXTRA_HID_INTERFACES; ++j) {
                    struct xhci_hid_extra_endpoint *extra =
                        &candidate->extra_hid[j];
                    if (extra->active && extra->endpoint_id == endpoint) {
                        device = candidate;
                        extra_endpoint = extra;
                        break;
                    }
                }
            }
        }
        if (device == NULL || !device->active) continue;

        const enum xhci_hid_kind kind =
            extra_endpoint != NULL ? extra_endpoint->kind
            : secondary ? device->secondary_kind : device->kind;
        const uint16_t max_packet = extra_endpoint != NULL
            ? extra_endpoint->max_packet
            : secondary ? device->secondary_max_packet : device->max_packet;
        const uint8_t *report = (const uint8_t *)(uintptr_t)(
            extra_endpoint != NULL ? extra_endpoint->report_buffer
            : secondary ? device->secondary_report_buffer
                        : device->report_buffer);
        const bool generic_report_protocol = extra_endpoint != NULL
            ? extra_endpoint->generic_report_protocol
            : secondary ? device->secondary_generic_report_protocol
                         : device->generic_report_protocol;
        const struct nexus_usb_hid_generic_multi_layout *generic_layout =
            extra_endpoint != NULL ? &extra_endpoint->generic_multi_layout
            : secondary ? &device->secondary_generic_multi_layout
                        : &device->generic_multi_layout;
        struct nexus_usb_keyboard_state *keyboard_state =
            extra_endpoint != NULL ? &extra_endpoint->keyboard_state
            : secondary ? &device->secondary_keyboard_state
                        : &device->keyboard_state;

        const uint8_t code = xhci_event_code(&event);
        if (code == XHCI_CC_SUCCESS || code == XHCI_CC_SHORT_PACKET) {
            const uint32_t residual = event.status & 0x00FFFFFFU;
            if (residual <= max_packet) {
                const size_t received = (size_t)max_packet - residual;
                if (kind == XHCI_HID_KEYBOARD) {
                    if (generic_report_protocol) {
                        uint8_t modifiers = 0U;
                        uint8_t usage_bitmap[32];
                        if (usb_hid_generic_decode_keyboard_full_multi(
                                generic_layout, report, received,
                                &modifiers, usage_bitmap))
                            input_usb_keyboard_bitmap_report_state(
                                keyboard_state, modifiers, usage_bitmap);
                    } else if (received >= 8U) {
                        input_usb_keyboard_report_state(keyboard_state, report);
                    }
                } else if (kind == XHCI_HID_MOUSE) {
                    if (generic_report_protocol) {
                        struct nexus_usb_mouse_event decoded;
                        if (usb_hid_generic_decode_mouse_multi(
                                generic_layout, report, received, &decoded)) {
                            /* Preserve full signed relative motion values.
                             * Re-encoding as an 8-bit boot report clipped
                             * high-resolution gaming-mouse deltas. */
                            input_usb_mouse_event(&decoded);
                        }
                    } else if (received >= 3U) {
                        input_usb_mouse_report_sized(report, received);
                    }
                } else if (kind == XHCI_HID_GAMEPAD &&
                           (extra_endpoint != NULL || !secondary)) {
                    struct nexus_usb_gamepad_multi_layout *gamepad_layout =
                        extra_endpoint != NULL
                            ? &extra_endpoint->gamepad_multi_layout
                            : &device->gamepad_multi_layout;
                    struct nexus_usb_gamepad_event *gamepad_state =
                        extra_endpoint != NULL
                            ? &extra_endpoint->gamepad_state
                            : &device->gamepad_state;
                    if (usb_hid_gamepad_update_state(
                            gamepad_layout, report, received,
                            gamepad_state->device_id,
                            gamepad_state->vendor_id,
                            gamepad_state->product_id, gamepad_state))
                        input_usb_gamepad_event(gamepad_state);
                }
            }
        } else {
            serial_write(kind == XHCI_HID_KEYBOARD
                ? "xHCI: USB keyboard endpoint transfer failed; code="
                : kind == XHCI_HID_MOUSE
                ? "xHCI: USB mouse endpoint transfer failed; code="
                : "xHCI: USB gamepad endpoint transfer failed; code=");
            serial_write_hex(code);
            serial_write("\r\n");
            /* A broken endpoint on a composite receiver can strand one
             * half of the keyboard/mouse pair. Tear down the entire slot and
             * re-enumerate the known input device instead of leaving a
             * permanently half-working receiver attached. */
            xhci_drop_hid_device(xhci, device);
            continue;
        }

        const bool rearmed = extra_endpoint != NULL
            ? xhci_schedule_interrupt_endpoint(xhci, device->slot_id,
                extra_endpoint->endpoint_id,
                &extra_endpoint->interrupt_ring,
                extra_endpoint->report_buffer_physical,
                extra_endpoint->max_packet)
            : secondary
                ? xhci_schedule_interrupt_endpoint(xhci, device->slot_id,
                    device->secondary_endpoint_id,
                    &device->secondary_interrupt_ring,
                    device->secondary_report_buffer_physical,
                    device->secondary_max_packet)
                : xhci_schedule_interrupt_read(xhci, device);
        if (!rearmed) {
            serial_write(secondary
                ? "xHCI: unable to re-arm secondary composite HID endpoint\r\n"
                : "xHCI: unable to re-arm USB HID endpoint\r\n");
            /* A broken endpoint on a composite receiver can strand one
             * half of the keyboard/mouse pair. Tear down the entire slot and
             * re-enumerate the known input device instead of leaving a
             * permanently half-working receiver attached. */
            xhci_drop_hid_device(xhci, device);
        }
    }
    for (size_t i = 0U; i < XHCI_MAX_BLUETOOTH; ++i) {
        struct xhci_bluetooth_device *bluetooth = &xhci->bluetooths[i];
        if (!bluetooth->active) continue;
        if (bluetooth->hci_host.state != NEXUS_BT_HCI_HOST_READY &&
            bluetooth->hci_host.state != NEXUS_BT_HCI_HOST_FAILED &&
            bluetooth->command_pending) {
            (void)xhci_bluetooth_send_pending_command(xhci, bluetooth);
        } else if (bluetooth->hci_host.state == NEXUS_BT_HCI_HOST_READY) {
            (void)xhci_bluetooth_progress_classic_security(xhci, bluetooth);
            xhci_bluetooth_discovery_progress(xhci, bluetooth);
            xhci_bluetooth_progress_classic_hid(bluetooth);
            xhci_bluetooth_progress_hogp(xhci, bluetooth);
        }
    }
    xhci_poll_usb_hubs(xhci);
}
