#include "virtio_pci.h"

#include "virtio_queue_helpers.h"

#include "memory.h"
#include "paging.h"
#include "pci.h"
#include "serial.h"
#include "timer.h"

#include <stddef.h>
#include <stdint.h>

#define PCI_CAPABILITY_LIST 0x34U
#define PCI_CAP_ID_VENDOR 0x09U
#define VIRTIO_PCI_CAP_COMMON_CFG 1U
#define VIRTIO_PCI_CAP_NOTIFY_CFG 2U
#define VIRTIO_PCI_CAP_DEVICE_CFG 4U
#define VIRTIO_COMMON_MIN_LENGTH 56U
#define VIRTIO_NOTIFY_MULTIPLIER_OFFSET 16U
#define VIRTIO_QUEUE_SELECT 22U
#define VIRTIO_QUEUE_SIZE 24U
#define VIRTIO_QUEUE_ENABLE 28U
#define VIRTIO_QUEUE_NOTIFY_OFF 30U
#define VIRTIO_QUEUE_DESC 32U
#define VIRTIO_QUEUE_DRIVER 40U
#define VIRTIO_QUEUE_DEVICE 48U
#define VIRTIO_DMA_LIMIT 0x100000000ULL

/*
 * VirtIO PCI common-config fields are MMIO registers, not ordinary byte
 * arrays. Access the 16/32-bit registers with one naturally aligned
 * transaction. In particular Q_DESCLO/Q_DESCHI, Q_DRIVERLO/Q_DRIVERHI and
 * Q_DEVICELO/Q_DEVICEHI are separate 32-bit registers; byte stores to the
 * upper bytes are ignored by many implementations.
 *
 * Nexus targets little-endian x86-64, so naturally aligned volatile scalar
 * accesses have the required little-endian representation. 64-bit queue
 * addresses are deliberately split into their two 32-bit common-config
 * registers because the modern VirtIO PCI common region is 32-bit accessed.
 */
static uint16_t read_le16(const volatile uint8_t *p) {
    return *(const volatile uint16_t *)(const volatile void *)p;
}
static uint32_t read_le32(const volatile uint8_t *p) {
    return *(const volatile uint32_t *)(const volatile void *)p;
}
static void write_le16(volatile uint8_t *p, uint16_t value) {
    *(volatile uint16_t *)(volatile void *)p = value;
}
static void write_le32(volatile uint8_t *p, uint32_t value) {
    *(volatile uint32_t *)(volatile void *)p = value;
}
static void write_le64(volatile uint8_t *p, uint64_t value) {
    write_le32(p, (uint32_t)value);
    write_le32(p + 4U, (uint32_t)(value >> 32));
}
static void memory_barrier(void) {
    __asm__ volatile ("mfence" ::: "memory");
}

static bool map_bar_region(const struct nexus_pci_device *pci,
                           uint8_t bar_index, uint32_t offset,
                           uint32_t length, volatile uint8_t **mapped,
                           uint64_t *bar_physical) {
    if (pci == NULL || mapped == NULL || length == 0U) return false;
    *mapped = NULL;
    struct nexus_pci_bar bar;
    if (!pci_decode_bar(pci, bar_index, &bar) || !bar.present ||
        !bar.assigned || bar.io_space || bar.base > UINT64_MAX - offset)
        return false;
    const uint64_t physical = bar.base + offset;
    if (physical > UINT64_MAX - length ||
        (physical & 0xFFFU) + (uint64_t)length > 0x1000U) return false;

    volatile uint32_t *page = NULL;
    if (!paging_map_mmio_page(physical & ~0xFFFULL, &page) || page == NULL)
        return false;
    *mapped = (volatile uint8_t *)page + (physical & 0xFFFU);
    if (bar_physical != NULL) *bar_physical = bar.base;
    return true;
}

static void set_status(struct nexus_virtio_pci *device, uint8_t status) {
    if (device != NULL && device->common != NULL)
        device->common[20] = status;
}

void virtio_pci_fail(struct nexus_virtio_pci *device) {
    if (device == NULL || device->common == NULL) return;
    set_status(device, (uint8_t)(device->common[20] |
                                 NEXUS_VIRTIO_STATUS_FAILED));
    device->opened = false;
}

bool virtio_pci_open(const struct nexus_pci_device *pci,
                     uint32_t required_features_low,
                     uint32_t optional_features_low,
                     struct nexus_virtio_pci *device) {
    if (pci == NULL || device == NULL ||
        pci->vendor_id != NEXUS_VIRTIO_PCI_VENDOR ||
        pci->status == UINT16_MAX) return false;
    *device = (struct nexus_virtio_pci){0};

    uint8_t capability = 0U;
    if (!pci_read_config8(pci, PCI_CAPABILITY_LIST, &capability))
        return false;
    capability &= 0xFCU;
    bool found_common = false;
    bool found_notify = false;
    bool found_device = false;
    uint8_t common_bar = 0U, notify_bar = 0U, device_bar = 0U;
    uint32_t common_offset = 0U, common_length = 0U;
    uint32_t notify_offset = 0U, notify_length = 0U;
    uint32_t device_offset = 0U, device_length = 0U;
    uint8_t visited[64] = {0U};
    size_t visited_count = 0U;
    while (capability >= 0x40U && capability <= 0xFCU &&
           visited_count < sizeof(visited)) {
        bool already_seen = false;
        for (size_t i = 0U; i < visited_count; ++i)
            if (visited[i] == capability) already_seen = true;
        if (already_seen) break;
        visited[visited_count++] = capability;

        uint8_t id = 0U, next = 0U, cap_length = 0U, type = 0U;
        if (!pci_read_config8(pci, capability, &id) ||
            !pci_read_config8(pci, (uint8_t)(capability + 1U), &next) ||
            !pci_read_config8(pci, (uint8_t)(capability + 2U), &cap_length) ||
            !pci_read_config8(pci, (uint8_t)(capability + 3U), &type))
            return false;
        if (id == PCI_CAP_ID_VENDOR && cap_length >= 16U) {
            uint8_t bar = 0U;
            uint32_t offset = 0U, length = 0U;
            if (!pci_read_config8(pci, (uint8_t)(capability + 4U), &bar) ||
                !pci_read_config32(pci, (uint8_t)(capability + 8U), &offset) ||
                !pci_read_config32(pci, (uint8_t)(capability + 12U), &length))
                return false;
            if (bar < NEXUS_PCI_BAR_COUNT && length != 0U) {
                if (type == VIRTIO_PCI_CAP_COMMON_CFG) {
                    common_bar = bar; common_offset = offset;
                    common_length = length; found_common = true;
                } else if (type == VIRTIO_PCI_CAP_NOTIFY_CFG &&
                           cap_length >= VIRTIO_NOTIFY_MULTIPLIER_OFFSET + 4U) {
                    notify_bar = bar; notify_offset = offset;
                    notify_length = length; found_notify = true;
                } else if (type == VIRTIO_PCI_CAP_DEVICE_CFG) {
                    device_bar = bar; device_offset = offset;
                    device_length = length; found_device = true;
                }
            }
        }
        if (next == 0U) break;
        if (next < 0x40U || next > 0xFCU || (next & 3U) != 0U)
            return false;
        capability = next;
    }
    if (!found_common || !found_notify || !found_device ||
        common_length < VIRTIO_COMMON_MIN_LENGTH ||
        common_offset > UINT32_MAX - common_length ||
        notify_offset > UINT32_MAX - notify_length ||
        device_offset > UINT32_MAX - device_length) return false;

    if (!map_bar_region(pci, common_bar, common_offset,
                        VIRTIO_COMMON_MIN_LENGTH, &device->common, NULL))
        return false;
    /* Device config may be optional for a given class, but its capability
     * must be mapped so drivers can validate and read its fixed header.
     */
    /* VirtIO-GPU's configuration includes num_scanouts and num_capsets
     * after the first two event registers. Map the complete 16-byte common
     * prefix when present; smaller configs remain valid for other devices.
     */
    const uint32_t device_map_length =
        device_length > 16U ? 16U : device_length;
    if (!map_bar_region(pci, device_bar, device_offset,
                        device_map_length,
                        &device->device_config, NULL)) return false;
    device->device_config_length = device_length;

    struct nexus_pci_bar notify_info;
    if (!pci_decode_bar(pci, notify_bar, &notify_info) ||
        !notify_info.present || !notify_info.assigned ||
        notify_info.io_space || notify_info.base > UINT64_MAX - notify_offset)
        return false;

    device->pci = pci;
    device->notify_bar_physical = notify_info.base;
    device->notify_cap_offset = notify_offset;
    device->notify_cap_length = notify_length;
    uint8_t cap_next = 0U, cap_pointer = 0U;
    if (!pci_read_config8(pci, PCI_CAPABILITY_LIST, &cap_pointer))
        return false;
    cap_pointer &= 0xFCU;
    size_t scan = 0U;
    while (cap_pointer >= 0x40U && cap_pointer <= 0xFCU && scan++ < 64U) {
        uint8_t id = 0U, next = 0U, length = 0U, type = 0U;
        if (!pci_read_config8(pci, cap_pointer, &id) ||
            !pci_read_config8(pci, (uint8_t)(cap_pointer + 1U), &next) ||
            !pci_read_config8(pci, (uint8_t)(cap_pointer + 2U), &length) ||
            !pci_read_config8(pci, (uint8_t)(cap_pointer + 3U), &type))
            return false;
        if (id == PCI_CAP_ID_VENDOR && type == VIRTIO_PCI_CAP_NOTIFY_CFG &&
            length >= VIRTIO_NOTIFY_MULTIPLIER_OFFSET + 4U) {
            if (!pci_read_config32(pci,
                    (uint8_t)(cap_pointer + VIRTIO_NOTIFY_MULTIPLIER_OFFSET),
                    &device->notify_multiplier)) return false;
            break;
        }
        cap_next = next;
        if (cap_next == 0U) break;
        if (cap_next < 0x40U || cap_next > 0xFCU) return false;
        cap_pointer = cap_next;
    }
    /* The VirtIO PCI specification permits a zero multiplier: every queue
     * then shares the same notification address. Do not reject it.
     */

    if (!pci_enable_memory_bus_master(pci)) return false;

    /* Reset, acknowledge, and identify the driver before feature negotiation. */
    set_status(device, 0U);
    for (volatile uint32_t wait = 0U; wait < 10000U; ++wait)
        __asm__ volatile ("pause" ::: "memory");
    if (device->common[20] != 0U) return false;
    set_status(device, NEXUS_VIRTIO_STATUS_ACKNOWLEDGE);
    set_status(device, NEXUS_VIRTIO_STATUS_ACKNOWLEDGE |
                       NEXUS_VIRTIO_STATUS_DRIVER);

    write_le32(device->common + 0U, 0U);
    const uint32_t host_low = read_le32(device->common + 4U);
    write_le32(device->common + 0U, 1U);
    const uint32_t host_high = read_le32(device->common + 4U);
    if ((host_high & 1U) == 0U) {
        virtio_pci_fail(device);
        return false;
    }

    const uint32_t accepted_low =
        required_features_low | (optional_features_low & host_low);
    if ((accepted_low & required_features_low) != required_features_low) {
        virtio_pci_fail(device);
        return false;
    }
    write_le32(device->common + 8U, 0U);
    write_le32(device->common + 12U, accepted_low);
    write_le32(device->common + 8U, 1U);
    write_le32(device->common + 12U, 1U); /* VIRTIO_F_VERSION_1 */

    set_status(device, NEXUS_VIRTIO_STATUS_ACKNOWLEDGE |
                       NEXUS_VIRTIO_STATUS_DRIVER |
                       NEXUS_VIRTIO_STATUS_FEATURES_OK);
    if ((device->common[20] & NEXUS_VIRTIO_STATUS_FEATURES_OK) == 0U) {
        virtio_pci_fail(device);
        return false;
    }
    device->features = ((uint64_t)1U << 32) | accepted_low;
    serial_write("VIRTIO PCI: accepted feature mask=");
    serial_write_hex(device->features);
    serial_write(" notify BAR/cap/multiplier=");
    serial_write_hex(device->notify_bar_physical);
    serial_write("/");
    serial_write_hex(device->notify_cap_offset);
    serial_write("/");
    serial_write_hex(device->notify_multiplier);
    serial_write("\r\n");
    device->opened = true;
    return true;
}

volatile uint8_t *virtio_pci_device_config(
    const struct nexus_virtio_pci *device) {
    return device == NULL || !device->opened
        ? NULL : device->device_config;
}

bool virtio_pci_queue_init(struct nexus_virtio_pci *device,
                           struct nexus_virtio_queue *queue,
                           uint16_t queue_index, uint16_t requested_size) {
    if (device == NULL || !device->opened || queue == NULL ||
        requested_size < 2U) return false;
    volatile uint8_t *common = device->common;
    write_le16(common + VIRTIO_QUEUE_SELECT, queue_index);
    /* Common-config selector writes precede queue_count/queue_size reads. */
    memory_barrier();
    const uint16_t selected_queue = read_le16(common + VIRTIO_QUEUE_SELECT);
    const uint16_t queue_count = read_le16(common + 18U);
    if (selected_queue != queue_index) {
        serial_write("VIRTIO PCI: queue selector readback mismatch requested/selected=");
        serial_write_hex(queue_index);
        serial_write("/");
        serial_write_hex(selected_queue);
        serial_write("\r\n");
        return false;
    }
    if (queue_count == 0U || queue_index >= queue_count) {
        serial_write("VIRTIO PCI: requested queue is outside device queue count index/count=");
        serial_write_hex(queue_index);
        serial_write("/");
        serial_write_hex(queue_count);
        serial_write("\r\n");
        return false;
    }

    const uint16_t maximum = read_le16(common + VIRTIO_QUEUE_SIZE);
    if (maximum < 2U) {
        serial_write("VIRTIO PCI: selected queue has no usable descriptors index/count/max/status=");
        serial_write_hex(selected_queue);
        serial_write("/");
        serial_write_hex(queue_count);
        serial_write("/");
        serial_write_hex(maximum);
        serial_write("/");
        serial_write_hex(device->common[20]);
        serial_write("\r\n");
        return false;
    }
    uint16_t size = requested_size < maximum ? requested_size : maximum;
    uint16_t power = 1U;
    while ((uint16_t)(power << 1U) != 0U &&
           (uint16_t)(power << 1U) <= size) power <<= 1U;
    size = power;
    if (size < 2U) return false;
    write_le16(common + VIRTIO_QUEUE_SIZE, size);
    if (read_le16(common + VIRTIO_QUEUE_SIZE) != size) {
        serial_write("VIRTIO PCI: queue size was not accepted index/requested=");
        serial_write_hex(queue_index);
        serial_write("/");
        serial_write_hex(size);
        serial_write("\r\n");
        return false;
    }

    struct nexus_virtio_queue_layout layout;
    if (!nexus_virtio_queue_layout_compute(size, &layout)) {
        serial_write("VIRTIO PCI: invalid split queue layout size=");
        serial_write_hex(size);
        serial_write("\r\n");
        return false;
    }
    const uint64_t pages = layout.page_count;
    uint64_t physical = 0U;
    if (!memory_alloc_contiguous_pages(pages, VIRTIO_DMA_LIMIT, &physical)) {
        serial_write("VIRTIO PCI: DMA queue allocation failed index/pages=");
        serial_write_hex(queue_index);
        serial_write("/");
        serial_write_hex(pages);
        serial_write("\r\n");
        return false;
    }
    volatile uint8_t *memory =
        (volatile uint8_t *)memory_phys_to_virt(physical);
    if (memory == NULL) {
        (void)memory_free_contiguous_pages(physical, pages);
        serial_write("VIRTIO PCI: DMA queue physical mapping failed index=");
        serial_write_hex(queue_index);
        serial_write("\r\n");
        return false;
    }
    for (uint64_t i = 0U; i < pages * NEXUS_PAGE_SIZE; ++i)
        memory[i] = 0U;

    *queue = (struct nexus_virtio_queue){0};
    queue->device = device;
    queue->physical_base = physical;
    queue->page_count = pages;
    queue->index = queue_index;
    queue->size = size;
    queue->descriptors = (volatile struct nexus_virtq_desc *)memory;
    queue->available_flags =
        (volatile uint16_t *)(memory + layout.available_offset);
    queue->available_index = 0U;
    queue->available_index_ptr = queue->available_flags + 1U;
    queue->available_ring = queue->available_flags + 2U;
    queue->used_flags = (volatile uint16_t *)(memory + layout.used_offset);
    queue->used_index_ptr = queue->used_flags + 1U;
    queue->used_ring = (volatile struct nexus_virtq_used_element *)
        (memory + layout.used_offset + 4U);
    queue->last_used_index = 0U;

    write_le64(common + VIRTIO_QUEUE_DESC, physical);
    write_le64(common + VIRTIO_QUEUE_DRIVER,
               physical + layout.available_offset);
    write_le64(common + VIRTIO_QUEUE_DEVICE,
               physical + layout.used_offset);
    memory_barrier();
    write_le16(common + VIRTIO_QUEUE_ENABLE, 1U);
    if (read_le16(common + VIRTIO_QUEUE_ENABLE) != 1U) {
        (void)memory_free_contiguous_pages(physical, pages);
        *queue = (struct nexus_virtio_queue){0};
        serial_write("VIRTIO PCI: device did not enable queue index=");
        serial_write_hex(queue_index);
        serial_write("\r\n");
        return false;
    }

    serial_write("VIRTIO PCI: queue enabled index/count/size/pages=");
    serial_write_hex(queue_index);
    serial_write("/");
    serial_write_hex(queue_count);
    serial_write("/");
    serial_write_hex(size);
    serial_write("/");
    serial_write_hex(pages);
    serial_write("\r\n");
    serial_write("VIRTIO PCI: queue ring physical desc/avail/used=");
    serial_write_hex(physical);
    serial_write("/");
    serial_write_hex(physical + layout.available_offset);
    serial_write("/");
    serial_write_hex(physical + layout.used_offset);
    serial_write(" bytes=");
    serial_write_hex(layout.total_bytes);
    serial_write("\r\n");
    return true;
}

bool virtio_pci_finish(struct nexus_virtio_pci *device) {
    if (device == NULL || !device->opened) return false;
    const uint8_t before_status = device->common[20];
    memory_barrier();
    set_status(device, NEXUS_VIRTIO_STATUS_ACKNOWLEDGE |
                       NEXUS_VIRTIO_STATUS_DRIVER |
                       NEXUS_VIRTIO_STATUS_FEATURES_OK |
                       NEXUS_VIRTIO_STATUS_DRIVER_OK);
    memory_barrier();
    const uint8_t after_status = device->common[20];
    serial_write("VIRTIO PCI: DRIVER_OK status transition before/after=");
    serial_write_hex(before_status);
    serial_write("/");
    serial_write_hex(after_status);
    serial_write("\r\n");
    if ((after_status & NEXUS_VIRTIO_STATUS_DRIVER_OK) == 0U) {
        virtio_pci_fail(device);
        return false;
    }
    return true;
}

void virtio_pci_queue_set_descriptor(struct nexus_virtio_queue *queue,
                                     uint16_t descriptor,
                                     uint64_t physical_address,
                                     uint32_t length, uint16_t flags,
                                     uint16_t next) {
    if (queue == NULL || descriptor >= queue->size) return;
    queue->descriptors[descriptor].address = physical_address;
    queue->descriptors[descriptor].length = length;
    queue->descriptors[descriptor].flags = flags;
    queue->descriptors[descriptor].next = next;
}

bool virtio_pci_queue_post(struct nexus_virtio_queue *queue,
                           uint16_t descriptor) {
    if (queue == NULL || descriptor >= queue->size) return false;
    queue->available_ring[queue->available_index % queue->size] = descriptor;
    memory_barrier();
    ++queue->available_index;
    *queue->available_index_ptr = queue->available_index;
    memory_barrier();
    return virtio_pci_queue_notify(queue);
}

bool virtio_pci_queue_pop_used(struct nexus_virtio_queue *queue,
                               uint32_t *descriptor, uint32_t *length) {
    if (queue == NULL || descriptor == NULL || length == NULL) return false;
    memory_barrier();
    const uint16_t used_index = *queue->used_index_ptr;
    if (queue->last_used_index == used_index) return false;
    const volatile struct nexus_virtq_used_element *element =
        &queue->used_ring[queue->last_used_index % queue->size];
    *descriptor = element->id;
    *length = element->length;
    ++queue->last_used_index;
    memory_barrier();
    return true;
}

bool virtio_pci_queue_notify(struct nexus_virtio_queue *queue) {
    if (queue == NULL || queue->device == NULL || !queue->device->opened)
        return false;
    if (queue->notify_address == NULL) {
        volatile uint8_t *common = queue->device->common;
        write_le16(common + VIRTIO_QUEUE_SELECT, queue->index);
        const uint16_t notify_offset = read_le16(common + VIRTIO_QUEUE_NOTIFY_OFF);
        uint64_t physical = 0U;
        if (!nexus_virtio_notify_address(
                queue->device->notify_bar_physical,
                queue->device->notify_cap_offset,
                queue->device->notify_cap_length,
                notify_offset,
                queue->device->notify_multiplier,
                &physical)) {
            serial_write("VIRTIO PCI: invalid queue notification address index/off/multiplier=");
            serial_write_hex(queue->index);
            serial_write("/");
            serial_write_hex(notify_offset);
            serial_write("/");
            serial_write_hex(queue->device->notify_multiplier);
            serial_write("\r\n");
            return false;
        }
        volatile uint32_t *page = NULL;
        if (!paging_map_mmio_page(physical & ~0xFFFULL, &page) || page == NULL) {
            serial_write("VIRTIO PCI: unable to map queue notification MMIO page index=");
            serial_write_hex(queue->index);
            serial_write("\r\n");
            return false;
        }
        queue->notify_address = (volatile uint16_t *)
            ((volatile uint8_t *)page + (physical & 0xFFFU));
        serial_write("VIRTIO PCI: notify BAR/base/len/multiplier=");
        serial_write_hex(queue->device->notify_bar_physical);
        serial_write("/");
        serial_write_hex(queue->device->notify_cap_offset);
        serial_write("/");
        serial_write_hex(queue->device->notify_cap_length);
        serial_write("/");
        serial_write_hex(queue->device->notify_multiplier);
        serial_write("\r\n");
        serial_write("VIRTIO PCI: queue notify index/off/address=");
        serial_write_hex(queue->index);
        serial_write("/");
        serial_write_hex(notify_offset);
        serial_write("/");
        serial_write_hex(physical);
        serial_write("\r\n");
    }
    *queue->notify_address = queue->index;
    __asm__ volatile ("sfence" ::: "memory");
    return true;
}

bool virtio_pci_queue_submit_pair(struct nexus_virtio_queue *queue,
                                  uint64_t request_physical,
                                  uint32_t request_length,
                                  uint64_t response_physical,
                                  uint32_t response_capacity,
                                  uint64_t timeout_ticks,
                                  uint32_t *response_length) {
    if (queue == NULL || queue->size < 2U || request_length == 0U ||
        response_capacity == 0U || response_length == NULL ||
        !memory_page_is_allocated(request_physical &
                                  ~(NEXUS_PAGE_SIZE - 1U)) ||
        !memory_page_is_allocated(response_physical &
                                  ~(NEXUS_PAGE_SIZE - 1U))) return false;

    virtio_pci_queue_set_descriptor(queue, 0U, request_physical,
        request_length, NEXUS_VIRTQ_DESC_F_NEXT, 1U);
    virtio_pci_queue_set_descriptor(queue, 1U, response_physical,
        response_capacity, NEXUS_VIRTQ_DESC_F_WRITE, 0U);
    if (!virtio_pci_queue_post(queue, 0U)) return false;

    const uint64_t start = timer_ticks();
    /* Some early boot callers intentionally run with IF=0. Keep the timer
     * deadline when interrupts are active, but also impose a finite polling
     * ceiling so an unresponsive device can never hang desktop startup.
     */
    uint64_t flags = 0U;
    __asm__ volatile ("pushfq; popq %0" : "=r"(flags) : : "memory");
    /* Boot-time GPU setup runs before kmain enables maskable interrupts.
     * In that state timer_ticks cannot advance, so use a much smaller hard
     * bound and let the display driver select its firmware-framebuffer
     * fallback instead of burning seconds in a dead device queue.
     */
    const uint64_t maximum_spins =
        (flags & (1ULL << 9)) != 0U ? 20000000ULL : 2000000ULL;
    uint64_t spins = 0U;
    for (;;) {
        uint32_t id = 0U, used_length = 0U;
        if (virtio_pci_queue_pop_used(queue, &id, &used_length)) {
            if (id != 0U || used_length > response_capacity) return false;
            *response_length = used_length;
            return true;
        }
        if ((timeout_ticks != 0U &&
             timer_ticks() - start >= timeout_ticks) ||
            ++spins >= maximum_spins) {
            serial_write("VIRTIO PCI: queue submit timeout q=");
            serial_write_hex(queue->index);
            serial_write(" avail=");
            serial_write_hex(*queue->available_index_ptr);
            serial_write(" used=");
            serial_write_hex(*queue->used_index_ptr);
            serial_write(" status=");
            serial_write_hex(queue->device->common[20]);
            serial_write(" notify=");
            serial_write_hex((uint64_t)(uintptr_t)queue->notify_address);
            serial_write(" spins=");
            serial_write_hex(spins);
            serial_write("\r\n");
            return false;
        }
        __asm__ volatile ("pause" ::: "memory");
    }
}
