#include "nvme.h"

#include "blockdev.h"
#include "gpt.h"
#include "fat32.h"
#include "vfs.h"
#include "nxfs.h"

#include "memory.h"
#include "paging.h"
#include "pci.h"
#include "serial.h"

#include <stddef.h>
#include <stdint.h>

#define NVME_REG_CAP   0x000U
#define NVME_REG_INTMS 0x00CU
#define NVME_REG_CC    0x014U
#define NVME_REG_CSTS  0x01CU
#define NVME_REG_AQA   0x024U
#define NVME_REG_ASQ   0x028U
#define NVME_REG_ACQ   0x030U
#define NVME_DOORBELL_BASE 0x1000U

#define NVME_CC_ENABLE       (1U << 0)
#define NVME_CSTS_READY      (1U << 0)
#define NVME_CSTS_FATAL      (1U << 1)
#define NVME_ADMIN_QUEUE_DEPTH 16U
#define NVME_POLL_LIMIT 100000000U
#define NVME_DMA_LIMIT 0x100000000ULL

struct nvme_command {
    uint8_t opcode;
    uint8_t flags;
    uint16_t command_id;
    uint32_t namespace_id;
    uint64_t reserved;
    uint64_t metadata_pointer;
    uint64_t prp1;
    uint64_t prp2;
    uint32_t cdw10;
    uint32_t cdw11;
    uint32_t cdw12;
    uint32_t cdw13;
    uint32_t cdw14;
    uint32_t cdw15;
} __attribute__((packed));

struct nvme_completion {
    uint32_t result_low;
    uint32_t result_high;
    uint16_t submission_head;
    uint16_t submission_queue_id;
    uint16_t command_id;
    uint16_t status;
} __attribute__((packed));

_Static_assert(sizeof(struct nvme_command) == 64,
               "NVMe command entry must be 64 bytes");
_Static_assert(sizeof(struct nvme_completion) == 16,
               "NVMe completion entry must be 16 bytes");

#define NVME_IO_QUEUE_DEPTH 16U

struct nvme_io_state {
    volatile struct nvme_command *submission_queue;
    volatile struct nvme_completion *completion_queue;
    volatile uint8_t *dma_buffer;
    uint64_t dma_buffer_physical;
    volatile uint32_t *doorbells;
    uint32_t doorbell_stride_bytes;
    uint64_t namespace_blocks;
    uint32_t logical_block_size;
    uint16_t submission_tail;
    uint16_t completion_head;
    uint16_t next_command_id;
    uint8_t completion_phase;
    bool initialized;
    bool busy;
};

static struct nvme_io_state nvme_io;
static struct nexus_nvme_health_info nvme_health;

static bool nvme_map_page(uint64_t physical,
                          volatile uint32_t **mapped_page) {
    return paging_map_mmio_page(physical, mapped_page) &&
           mapped_page != NULL && *mapped_page != NULL;
}

static bool nvme_allocate_dma_page(uint64_t *physical,
                                   volatile uint8_t **virtual_address) {
    if (physical == NULL || virtual_address == NULL ||
        !memory_alloc_dma_page(NVME_DMA_LIMIT, physical)) {
        return false;
    }

    volatile uint64_t *page =
        (volatile uint64_t *)memory_phys_to_virt(*physical);
    if (page == NULL) return false;

    for (unsigned int i = 0; i < 512; ++i) page[i] = 0;
    *virtual_address = (volatile uint8_t *)page;
    return true;
}

static bool nvme_wait_ready(volatile uint32_t *registers, bool ready) {
    for (uint32_t spin = 0; spin < NVME_POLL_LIMIT; ++spin) {
        const uint32_t status = registers[NVME_REG_CSTS / 4U];
        if (status == UINT32_MAX || (status & NVME_CSTS_FATAL) != 0) {
            return false;
        }
        if (((status & NVME_CSTS_READY) != 0) == ready) return true;
        __asm__ volatile ("pause");
    }
    return false;
}

static void nvme_copy_identify_field(char *destination, size_t capacity,
                                       const volatile uint8_t *source,
                                       size_t source_size) {
    if (destination == NULL || capacity == 0U || source == NULL) return;
    size_t length = source_size < capacity - 1U
        ? source_size : capacity - 1U;
    for (size_t i = 0U; i < length; ++i) {
        const uint8_t ch = source[i];
        destination[i] = (ch >= 0x20U && ch <= 0x7EU) ? (char)ch : '?';
    }
    while (length > 0U && destination[length - 1U] == ' ') --length;
    destination[length] = '\0';
}

static void nvme_log_identify_field(const char *label,
                                    const volatile uint8_t *field,
                                    size_t field_size) {
    char value[41];
    size_t length = field_size < sizeof(value) - 1U
        ? field_size : sizeof(value) - 1U;

    for (size_t i = 0; i < length; ++i) {
        const uint8_t ch = field[i];
        if (ch == 0) {
            length = i;
            break;
        }
        value[i] = (ch >= 0x20U && ch <= 0x7EU) ? (char)ch : '?';
    }

    while (length > 0 && value[length - 1U] == ' ') --length;
    value[length] = '\0';
    serial_write(label);
    serial_write(value);
    serial_write("\r\n");
}

static bool nvme_block_transfer(struct nvme_io_state *state,
                                 uint8_t opcode, uint64_t lba,
                                 uint32_t block_count, void *buffer) {
    const bool write = opcode == 0x01U;
    const bool read = opcode == 0x02U;
    if (state == NULL || !state->initialized || state->busy ||
        (!write && !read) || buffer == NULL || block_count == 0U ||
        state->logical_block_size == 0U ||
        lba >= state->namespace_blocks ||
        (uint64_t)block_count > state->namespace_blocks - lba ||
        block_count > (4096U / state->logical_block_size)) return false;

    const uint32_t transfer_bytes = block_count * state->logical_block_size;
    if (write) {
        const uint8_t *input = (const uint8_t *)buffer;
        for (uint32_t i = 0U; i < transfer_bytes; ++i)
            state->dma_buffer[i] = input[i];
    } else {
        for (uint32_t i = 0U; i < transfer_bytes; ++i)
            state->dma_buffer[i] = 0U;
    }

    uint16_t command_id = ++state->next_command_id;
    if (command_id == 0U) command_id = ++state->next_command_id;
    volatile struct nvme_command *command =
        &state->submission_queue[state->submission_tail];
    command->opcode = opcode;
    command->flags = 0U;
    command->command_id = command_id;
    command->namespace_id = UINT32_MAX; /* Controller-wide SMART log. */
    command->reserved = 0U;
    command->metadata_pointer = 0U;
    command->prp1 = state->dma_buffer_physical;
    command->prp2 = 0U;
    command->cdw10 = (uint32_t)lba;
    command->cdw11 = (uint32_t)(lba >> 32);
    command->cdw12 = block_count - 1U;
    command->cdw13 = 0U;
    command->cdw14 = 0U;
    command->cdw15 = 0U;

    state->busy = true;
    __asm__ volatile ("sfence" : : : "memory");
    state->submission_tail =
        (uint16_t)((state->submission_tail + 1U) % NVME_IO_QUEUE_DEPTH);
    state->doorbells[(2U * state->doorbell_stride_bytes) / 4U] =
        state->submission_tail;

    bool completed = false;
    uint16_t completion_status = 0U;
    volatile struct nvme_completion *completion =
        &state->completion_queue[state->completion_head];
    for (uint32_t spin = 0U; spin < NVME_POLL_LIMIT; ++spin) {
        completion_status = completion->status;
        if ((completion_status & 1U) == state->completion_phase) {
            completed = true;
            break;
        }
        __asm__ volatile ("pause");
    }

    if (!completed || completion->command_id != command_id) {
        serial_write(write ? "NVMe: block write did not complete, status="
                           : "NVMe: block read did not complete, status=");
        serial_write_hex(completion_status);
        serial_write("\r\n");
        state->busy = false;
        return false;
    }

    const bool command_ok =
        ((completion_status >> 1) & 0xFFU) == 0U &&
        ((completion_status >> 9) & 0x07U) == 0U;
    __asm__ volatile ("sfence" : : : "memory");
    state->completion_head =
        (uint16_t)((state->completion_head + 1U) % NVME_IO_QUEUE_DEPTH);
    if (state->completion_head == 0U) state->completion_phase ^= 1U;
    state->doorbells[(3U * state->doorbell_stride_bytes) / 4U] =
        state->completion_head;

    if (!command_ok) {
        serial_write(write ? "NVMe: block write returned error, status="
                           : "NVMe: block read returned error, status=");
        serial_write_hex(completion_status);
        serial_write("\r\n");
        state->busy = false;
        return false;
    }

    if (read) {
        uint8_t *output = (uint8_t *)buffer;
        for (uint32_t i = 0U; i < transfer_bytes; ++i)
            output[i] = state->dma_buffer[i];
    }
    state->busy = false;
    return true;
}

static bool nvme_block_read(void *context, uint64_t lba,
                            uint32_t block_count, void *buffer) {
    return nvme_block_transfer((struct nvme_io_state *)context, 0x02U,
                               lba, block_count, buffer);
}

static bool nvme_block_write(void *context, uint64_t lba,
                             uint32_t block_count, const void *buffer) {
    return nvme_block_transfer((struct nvme_io_state *)context, 0x01U,
                               lba, block_count, (void *)buffer);
}

static bool nvme_block_flush(void *context) {
    struct nvme_io_state *state = (struct nvme_io_state *)context;
    if (state == NULL || !state->initialized || state->busy) return false;

    uint16_t command_id = ++state->next_command_id;
    if (command_id == 0U) command_id = ++state->next_command_id;
    volatile struct nvme_command *command =
        &state->submission_queue[state->submission_tail];
    command->opcode = 0x00U; /* NVM Flush. */
    command->flags = 0U;
    command->command_id = command_id;
    command->namespace_id = 1U;
    command->reserved = 0U;
    command->metadata_pointer = 0U;
    command->prp1 = 0U;
    command->prp2 = 0U;
    command->cdw10 = 0U;
    command->cdw11 = 0U;
    command->cdw12 = 0U;
    command->cdw13 = 0U;
    command->cdw14 = 0U;
    command->cdw15 = 0U;

    state->busy = true;
    __asm__ volatile ("sfence" : : : "memory");
    state->submission_tail =
        (uint16_t)((state->submission_tail + 1U) % NVME_IO_QUEUE_DEPTH);
    state->doorbells[(2U * state->doorbell_stride_bytes) / 4U] =
        state->submission_tail;

    bool completed = false;
    uint16_t completion_status = 0U;
    volatile struct nvme_completion *completion =
        &state->completion_queue[state->completion_head];
    for (uint32_t spin = 0U; spin < NVME_POLL_LIMIT; ++spin) {
        completion_status = completion->status;
        if ((completion_status & 1U) == state->completion_phase) {
            completed = true;
            break;
        }
        __asm__ volatile ("pause");
    }

    if (!completed || completion->command_id != command_id) {
        serial_write("NVMe: flush did not complete, status=");
        serial_write_hex(completion_status);
        serial_write("\r\n");
        state->busy = false;
        return false;
    }
    const bool success =
        ((completion_status >> 1) & 0xFFU) == 0U &&
        ((completion_status >> 9) & 0x07U) == 0U;
    __asm__ volatile ("sfence" : : : "memory");
    state->completion_head =
        (uint16_t)((state->completion_head + 1U) % NVME_IO_QUEUE_DEPTH);
    if (state->completion_head == 0U) state->completion_phase ^= 1U;
    state->doorbells[(3U * state->doorbell_stride_bytes) / 4U] =
        state->completion_head;
    if (!success) {
        serial_write("NVMe: flush returned error, status=");
        serial_write_hex(completion_status);
        serial_write("\r\n");
    }
    state->busy = false;
    return success;
}

static bool nvme_read_health_log_page(
    volatile uint32_t *registers,
    volatile struct nvme_command *submission_queue,
    volatile struct nvme_completion *completion_queue,
    volatile uint32_t *doorbell_page,
    uint32_t doorbell_stride_bytes) {
    uint64_t health_physical = 0U;
    volatile uint8_t *health_bytes = NULL;
    if (!nvme_allocate_dma_page(&health_physical, &health_bytes)) {
        serial_write("NVMe: SMART health DMA page unavailable; health monitoring disabled\r\n");
        return false;
    }

    /* Admin queue commands 1-4 are used by controller/namespace identify and
     * I/O queue creation above. Command 5 reads the standard 512-byte LID 02h.
     */
    volatile struct nvme_command *command = &submission_queue[4U];
    command->opcode = 0x02U; /* Get Log Page. */
    command->flags = 0U;
    command->command_id = 5U;
    command->namespace_id = 1U;
    command->reserved = 0U;
    command->metadata_pointer = 0U;
    command->prp1 = health_physical;
    command->prp2 = 0U;
    command->cdw10 = (127U << 16) | 0x02U; /* 128 DWORDs, SMART/Health LID. */
    command->cdw11 = 0U;
    command->cdw12 = 0U;
    command->cdw13 = 0U;
    command->cdw14 = 0U;
    command->cdw15 = 0U;

    __asm__ volatile ("sfence" : : : "memory");
    doorbell_page[0] = 5U;

    bool completed = false;
    uint16_t completion_status = 0U;
    volatile struct nvme_completion *completion = &completion_queue[4U];
    for (uint32_t spin = 0U; spin < NVME_POLL_LIMIT; ++spin) {
        completion_status = completion->status;
        if ((completion_status & 1U) != 0U) {
            completed = true;
            break;
        }
        const uint32_t controller_status =
            registers[NVME_REG_CSTS / 4U];
        if (controller_status == UINT32_MAX ||
            (controller_status & NVME_CSTS_FATAL) != 0U) break;
        __asm__ volatile ("pause");
    }

    if (!completed || completion->command_id != 5U ||
        ((completion_status >> 1) & 0xFFU) != 0U ||
        ((completion_status >> 9) & 0x07U) != 0U) {
        serial_write("NVMe: SMART health log page unavailable, status=");
        serial_write_hex(completion_status);
        serial_write("\r\n");
        return false;
    }

    __asm__ volatile ("sfence" : : : "memory");
    doorbell_page[doorbell_stride_bytes / 4U] = 5U;
    if (!nexus_nvme_health_parse(health_bytes,
            NEXUS_NVME_HEALTH_LOG_BYTES, &nvme_health)) {
        serial_write("NVMe: SMART health log page failed validation\r\n");
        return false;
    }

    serial_write("NVMe: SMART temperature/spare/wear=");
    serial_write_hex(nvme_health.temperature_kelvin);
    serial_write("/");
    serial_write_hex(nvme_health.available_spare_percent);
    serial_write("/");
    serial_write_hex(nvme_health.percentage_used);
    serial_write("\r\n");
    serial_write("NVMe: SMART power-on-hours/unsafe-shutdowns/media-errors=");
    serial_write_hex((uint32_t)nvme_health.power_on_hours_low);
    serial_write("/");
    serial_write_hex((uint32_t)nvme_health.unsafe_shutdowns_low);
    serial_write("/");
    serial_write_hex((uint32_t)nvme_health.media_errors_low);
    serial_write("\r\n");
    serial_write("NEXUS NVME SMART HEALTH READY\r\n");
    return true;
}

bool nvme_get_health_info(struct nexus_nvme_health_info *info) {
    if (info == NULL || !nvme_health.valid) return false;
    *info = nvme_health;
    return true;
}

bool nvme_identify_probe(const struct nexus_pci_device *device) {
    if (device == NULL || device->class_code != 0x01 ||
        device->subclass != 0x08 ||
        device->programming_interface != 0x02) {
        return false;
    }

    struct nexus_pci_bar bar0;
    if (!pci_decode_bar(device, 0, &bar0) || bar0.io_space ||
        !bar0.assigned || (bar0.base & 0xFFFU) != 0) {
        serial_write("NVMe: BAR0 is not an assigned, aligned MMIO BAR\r\n");
        return false;
    }
    if (bar0.base > UINT64_MAX - NVME_DOORBELL_BASE) {
        serial_write("NVMe: BAR0 address overflows register range\r\n");
        return false;
    }

    if (!pci_enable_memory_bus_master(device)) {
        serial_write("NVMe: unable to enable PCI memory and bus mastering\r\n");
        return false;
    }

    volatile uint32_t *register_page = NULL;
    if (!nvme_map_page(bar0.base, &register_page)) {
        serial_write("NVMe: unable to map controller registers\r\n");
        return false;
    }
    volatile uint32_t *registers = register_page;
    const uint64_t capability =
        *(volatile uint64_t *)(uintptr_t)&registers[NVME_REG_CAP / 4U];

    if (capability == 0 || capability == UINT64_MAX) {
        serial_write("NVMe: invalid CAP register\r\n");
        return false;
    }

    const uint32_t maximum_queue_entries =
        (uint32_t)(capability & 0xFFFFU) + 1U;
    const uint8_t doorbell_stride = (uint8_t)((capability >> 32) & 0x0FU);
    const uint8_t minimum_page_size = (uint8_t)((capability >> 48) & 0x0FU);
    const bool nvm_command_set_supported =
        (capability & (1ULL << 37)) != 0;

    if (!nvm_command_set_supported || minimum_page_size != 0 ||
        maximum_queue_entries < NVME_ADMIN_QUEUE_DEPTH ||
        doorbell_stride > 8U) {
        serial_write("NVMe: controller capabilities outside current driver limits CAP=");
        serial_write_hex((uint32_t)capability);
        serial_write("\r\n");
        return false;
    }

    serial_write("NVMe: CAP low/high: ");
    serial_write_hex((uint32_t)capability);
    serial_write("/");
    serial_write_hex((uint32_t)(capability >> 32));
    serial_write("\r\n");

    const uint32_t doorbell_stride_bytes = 4U << doorbell_stride;
    volatile uint32_t *doorbell_page = NULL;
    if (!nvme_map_page(bar0.base + NVME_DOORBELL_BASE, &doorbell_page)) {
        serial_write("NVMe: unable to map admin doorbell page\r\n");
        return false;
    }

    uint64_t submission_physical = 0;
    uint64_t completion_physical = 0;
    uint64_t identify_physical = 0;
    volatile uint8_t *submission_bytes = NULL;
    volatile uint8_t *completion_bytes = NULL;
    volatile uint8_t *identify_bytes = NULL;

    if (!nvme_allocate_dma_page(&submission_physical, &submission_bytes) ||
        !nvme_allocate_dma_page(&completion_physical, &completion_bytes) ||
        !nvme_allocate_dma_page(&identify_physical, &identify_bytes)) {
        serial_write("NVMe: unable to allocate three DMA32 pages\r\n");
        return false;
    }

    volatile struct nvme_command *submission_queue =
        (volatile struct nvme_command *)submission_bytes;
    volatile struct nvme_completion *completion_queue =
        (volatile struct nvme_completion *)completion_bytes;

    uint32_t controller_configuration = registers[NVME_REG_CC / 4U];
    uint32_t controller_status = registers[NVME_REG_CSTS / 4U];
    if (controller_configuration == UINT32_MAX ||
        controller_status == UINT32_MAX ||
        (controller_status & NVME_CSTS_FATAL) != 0) {
        serial_write("NVMe: controller state register is invalid or fatal\r\n");
        return false;
    }

    if ((controller_configuration & NVME_CC_ENABLE) != 0 ||
        (controller_status & NVME_CSTS_READY) != 0) {
        registers[NVME_REG_CC / 4U] =
            controller_configuration & ~NVME_CC_ENABLE;
        if (!nvme_wait_ready(registers, false)) {
            serial_write("NVMe: controller did not become ready for reconfiguration\r\n");
            return false;
        }
    }

    const uint32_t queue_attributes =
        (NVME_ADMIN_QUEUE_DEPTH - 1U) |
        ((NVME_ADMIN_QUEUE_DEPTH - 1U) << 16);
    registers[NVME_REG_AQA / 4U] = queue_attributes;
    *(volatile uint64_t *)(uintptr_t)&registers[NVME_REG_ASQ / 4U] =
        submission_physical;
    *(volatile uint64_t *)(uintptr_t)&registers[NVME_REG_ACQ / 4U] =
        completion_physical;

    /* Polling mode: mask controller interrupts before enabling admin queues. */
    registers[NVME_REG_INTMS / 4U] = UINT32_MAX;

    /* 4 KiB memory page, 64-byte SQ entries, 16-byte CQ entries. */
    registers[NVME_REG_CC / 4U] =
        NVME_CC_ENABLE | (6U << 16) | (4U << 20);
    if (!nvme_wait_ready(registers, true)) {
        serial_write("NVMe: controller failed to become ready\r\n");
        return false;
    }

    submission_queue[0].opcode = 0x06U; /* Identify */
    submission_queue[0].command_id = 1U;
    submission_queue[0].namespace_id = 0U; /* Controller identify */
    submission_queue[0].prp1 = identify_physical;
    submission_queue[0].cdw10 = 1U; /* CNS=1: Identify Controller */

    __asm__ volatile ("sfence" : : : "memory");
    doorbell_page[0] = 1U; /* Admin Submission Queue tail doorbell. */

    bool completed = false;
    uint16_t completion_status = 0;
    for (uint32_t spin = 0; spin < NVME_POLL_LIMIT; ++spin) {
        completion_status = completion_queue[0].status;
        if ((completion_status & 1U) != 0) {
            completed = true;
            break;
        }
        controller_status = registers[NVME_REG_CSTS / 4U];
        if (controller_status == UINT32_MAX ||
            (controller_status & NVME_CSTS_FATAL) != 0) {
            break;
        }
        __asm__ volatile ("pause");
    }

    if (!completed || completion_queue[0].command_id != 1U ||
        ((completion_status >> 1) & 0xFFU) != 0 ||
        ((completion_status >> 9) & 0x07U) != 0) {
        serial_write("NVMe: Identify Controller command did not complete successfully, status=");
        serial_write_hex(completion_status);
        serial_write("\r\n");
        return false;
    }

    __asm__ volatile ("sfence" : : : "memory");
    doorbell_page[doorbell_stride_bytes / 4U] = 1U;

    const uint16_t vendor_id =
        (uint16_t)identify_bytes[0] |
        ((uint16_t)identify_bytes[1] << 8);
    if (vendor_id == 0 || vendor_id == UINT16_MAX) {
        serial_write("NVMe: Identify data has an invalid vendor ID\r\n");
        return false;
    }

    serial_write("NVMe: Identify Controller vendor ID: ");
    serial_write_hex(vendor_id);
    serial_write("\r\n");
    char device_serial[21];
    char device_model[41];
    nvme_copy_identify_field(device_serial, sizeof(device_serial),
                             identify_bytes + 4U, 20U);
    nvme_copy_identify_field(device_model, sizeof(device_model),
                             identify_bytes + 24U, 40U);
    nvme_log_identify_field("NVMe: serial: ", identify_bytes + 4U, 20U);
    nvme_log_identify_field("NVMe: model: ", identify_bytes + 24U, 40U);
    nvme_log_identify_field("NVMe: firmware: ", identify_bytes + 64U, 8U);
    serial_write("NVMe: Identify Controller completed\r\n");

    /* Identify Namespace 1: metadata only; no namespace data I/O. */
    const uint32_t namespace_count =
        (uint32_t)identify_bytes[516] |
        ((uint32_t)identify_bytes[517] << 8) |
        ((uint32_t)identify_bytes[518] << 16) |
        ((uint32_t)identify_bytes[519] << 24);
    serial_write("NVMe: namespace count: ");
    serial_write_hex(namespace_count);
    serial_write("\r\n");

    if (namespace_count == 0) {
        serial_write("NVMe: controller reports no namespaces\r\n");
        return false;
    }

    uint64_t namespace_physical = 0;
    volatile uint8_t *namespace_bytes = NULL;
    if (!nvme_allocate_dma_page(&namespace_physical, &namespace_bytes)) {
        serial_write("NVMe: unable to allocate namespace Identify DMA page\r\n");
        return false;
    }

    submission_queue[1].opcode = 0x06U;
    submission_queue[1].command_id = 2U;
    submission_queue[1].namespace_id = 1U;
    submission_queue[1].prp1 = namespace_physical;
    submission_queue[1].cdw10 = 0U; /* CNS=0: Identify Namespace */

    __asm__ volatile ("sfence" : : : "memory");
    doorbell_page[0] = 2U;

    completed = false;
    completion_status = 0;
    for (uint32_t spin = 0; spin < NVME_POLL_LIMIT; ++spin) {
        completion_status = completion_queue[1].status;
        if ((completion_status & 1U) != 0) {
            completed = true;
            break;
        }
        controller_status = registers[NVME_REG_CSTS / 4U];
        if (controller_status == UINT32_MAX ||
            (controller_status & NVME_CSTS_FATAL) != 0) {
            break;
        }
        __asm__ volatile ("pause");
    }

    if (!completed || completion_queue[1].command_id != 2U ||
        ((completion_status >> 1) & 0xFFU) != 0 ||
        ((completion_status >> 9) & 0x07U) != 0) {
        serial_write("NVMe: Identify Namespace command failed, status=");
        serial_write_hex(completion_status);
        serial_write("\r\n");
        return false;
    }

    __asm__ volatile ("sfence" : : : "memory");
    doorbell_page[doorbell_stride_bytes / 4U] = 2U;

    const uint64_t namespace_size =
        (uint64_t)namespace_bytes[0] |
        ((uint64_t)namespace_bytes[1] << 8) |
        ((uint64_t)namespace_bytes[2] << 16) |
        ((uint64_t)namespace_bytes[3] << 24) |
        ((uint64_t)namespace_bytes[4] << 32) |
        ((uint64_t)namespace_bytes[5] << 40) |
        ((uint64_t)namespace_bytes[6] << 48) |
        ((uint64_t)namespace_bytes[7] << 56);
    const uint8_t formatted_lba = namespace_bytes[26] & 0x0FU;
    const uint8_t lba_format_count = namespace_bytes[25] + 1U;
    if (namespace_size == 0 || formatted_lba >= lba_format_count) {
        serial_write("NVMe: namespace Identify returned invalid capacity or LBA format\r\n");
        return false;
    }

    const uint32_t lba_format_offset = 128U + (uint32_t)formatted_lba * 4U;
    const uint8_t lba_data_size_exponent =
        namespace_bytes[lba_format_offset + 2U];
    if (lba_data_size_exponent < 9U || lba_data_size_exponent > 16U) {
        serial_write("NVMe: namespace logical block size is outside current support\r\n");
        return false;
    }
    const uint32_t logical_block_size = 1U << lba_data_size_exponent;

    serial_write("NVMe: namespace 1 capacity blocks low/high: ");
    serial_write_hex((uint32_t)namespace_size);
    serial_write("/");
    serial_write_hex((uint32_t)(namespace_size >> 32));
    serial_write("\r\nNVMe: namespace logical block bytes: ");
    serial_write_hex(logical_block_size);
    serial_write("\r\n");
    serial_write("NVMe: Identify Namespace completed; no sector I/O issued\r\n");
    serial_write("NEXUS NVME NAMESPACE READY\r\n");

    /*
     * Create one polled I/O completion queue and submission queue. The
     * resulting namespace is registered as a common read-only block device.
     */
    if (nvme_io.initialized) {
        serial_write("NVMe: this first implementation supports one controller\r\n");
        return false;
    }

    uint64_t io_submission_physical = 0;
    uint64_t io_completion_physical = 0;
    uint64_t read_buffer_physical = 0;
    volatile uint8_t *io_submission_bytes = NULL;
    volatile uint8_t *io_completion_bytes = NULL;
    volatile uint8_t *read_buffer_bytes = NULL;
    if (!nvme_allocate_dma_page(&io_submission_physical,
                                &io_submission_bytes) ||
        !nvme_allocate_dma_page(&io_completion_physical,
                                &io_completion_bytes) ||
        !nvme_allocate_dma_page(&read_buffer_physical,
                                &read_buffer_bytes)) {
        serial_write("NVMe: unable to allocate I/O queue and read DMA pages\r\n");
        return false;
    }

    volatile struct nvme_command *io_submission_queue =
        (volatile struct nvme_command *)io_submission_bytes;
    volatile struct nvme_completion *io_completion_queue =
        (volatile struct nvme_completion *)io_completion_bytes;

    /* Admin command 3: Create I/O Completion Queue, QID=1, 16 entries. */
    submission_queue[2].opcode = 0x05U;
    submission_queue[2].command_id = 3U;
    submission_queue[2].prp1 = io_completion_physical;
    submission_queue[2].cdw10 = (NVME_IO_QUEUE_DEPTH - 1U) << 16 | 1U;
    submission_queue[2].cdw11 = 1U; /* Physically contiguous, polling. */
    __asm__ volatile ("sfence" : : : "memory");
    doorbell_page[0] = 3U;

    completed = false;
    completion_status = 0;
    for (uint32_t spin = 0; spin < NVME_POLL_LIMIT; ++spin) {
        completion_status = completion_queue[2].status;
        if ((completion_status & 1U) != 0) {
            completed = true;
            break;
        }
        controller_status = registers[NVME_REG_CSTS / 4U];
        if (controller_status == UINT32_MAX ||
            (controller_status & NVME_CSTS_FATAL) != 0) break;
        __asm__ volatile ("pause");
    }
    if (!completed || completion_queue[2].command_id != 3U ||
        ((completion_status >> 1) & 0xFFU) != 0 ||
        ((completion_status >> 9) & 0x07U) != 0) {
        serial_write("NVMe: Create I/O Completion Queue failed, status=");
        serial_write_hex(completion_status);
        serial_write("\r\n");
        return false;
    }
    __asm__ volatile ("sfence" : : : "memory");
    doorbell_page[doorbell_stride_bytes / 4U] = 3U;

    /* Admin command 4: Create I/O Submission Queue, QID=1, 16 entries. */
    submission_queue[3].opcode = 0x01U;
    submission_queue[3].command_id = 4U;
    submission_queue[3].prp1 = io_submission_physical;
    submission_queue[3].cdw10 = (NVME_IO_QUEUE_DEPTH - 1U) << 16 | 1U;
    submission_queue[3].cdw11 = (1U << 16) | 1U; /* CQID=1, PC=1. */
    __asm__ volatile ("sfence" : : : "memory");
    doorbell_page[0] = 4U;

    completed = false;
    completion_status = 0;
    for (uint32_t spin = 0; spin < NVME_POLL_LIMIT; ++spin) {
        completion_status = completion_queue[3].status;
        if ((completion_status & 1U) != 0) {
            completed = true;
            break;
        }
        controller_status = registers[NVME_REG_CSTS / 4U];
        if (controller_status == UINT32_MAX ||
            (controller_status & NVME_CSTS_FATAL) != 0) break;
        __asm__ volatile ("pause");
    }
    if (!completed || completion_queue[3].command_id != 4U ||
        ((completion_status >> 1) & 0xFFU) != 0 ||
        ((completion_status >> 9) & 0x07U) != 0) {
        serial_write("NVMe: Create I/O Submission Queue failed, status=");
        serial_write_hex(completion_status);
        serial_write("\r\n");
        return false;
    }
    __asm__ volatile ("sfence" : : : "memory");
    doorbell_page[doorbell_stride_bytes / 4U] = 4U;

    /* Health data is supplemental and read-only; unsupported log pages do
     * not prevent the namespace from being registered or installed.
     */
    (void)nvme_read_health_log_page(registers, submission_queue,
                                    completion_queue, doorbell_page,
                                    doorbell_stride_bytes);

    nvme_io = (struct nvme_io_state){
        .submission_queue = io_submission_queue,
        .completion_queue = io_completion_queue,
        .dma_buffer = read_buffer_bytes,
        .dma_buffer_physical = read_buffer_physical,
        .doorbells = doorbell_page,
        .doorbell_stride_bytes = doorbell_stride_bytes,
        .namespace_blocks = namespace_size,
        .logical_block_size = logical_block_size,
        .submission_tail = 0,
        .completion_head = 0,
        .next_command_id = 4,
        .completion_phase = 1,
        .initialized = true,
        .busy = false
    };

    struct nexus_block_device block_device = {
        .name = "nvme0n1",
        .transport = NEXUS_BLOCKDEV_TRANSPORT_NVME,
        .stable_id = "NVME-UNKNOWN",
        .model = "NVMe storage device",
        .block_count = namespace_size,
        .block_size = logical_block_size,
        .max_blocks_per_request = 4096U / logical_block_size,
#ifdef NEXUS_STORAGE_SELFTEST
        .flags = NEXUS_BLOCKDEV_WRITABLE,
#else
        .flags = NEXUS_BLOCKDEV_READ_ONLY |
                 NEXUS_BLOCKDEV_INSTALL_CAPABLE,
#endif
        .context = &nvme_io,
        .read = nvme_block_read,
        .write = nvme_block_write,
        .flush = nvme_block_flush
    };
    /* Prefer the controller serial as the stable confirmation identifier. */
    if (device_serial[0] != '\0') {
        size_t id_length = 5U;
        const char prefix[] = "NVME-";
        for (size_t i = 0U; i < sizeof(prefix) - 1U; ++i)
            block_device.stable_id[i] = prefix[i];
        while (device_serial[id_length - 5U] != '\0' &&
               id_length < sizeof(block_device.stable_id) - 1U) {
            block_device.stable_id[id_length] = device_serial[id_length - 5U];
            ++id_length;
        }
        /* A controller may expose multiple namespaces. Include the NSID
         * so confirmation identifies this exact block namespace, not merely
         * the controller containing it. This driver currently binds NSID 1. */
        static const char namespace_suffix[] = "-NS1";
        for (size_t i = 0U; i < sizeof(namespace_suffix) - 1U; ++i) {
            if (id_length >= sizeof(block_device.stable_id) - 1U) break;
            block_device.stable_id[id_length++] = namespace_suffix[i];
        }
        block_device.stable_id[id_length] = '\0';
    }
    if (device_model[0] != '\0') {
        size_t i = 0U;
        while (device_model[i] != '\0' &&
               i < sizeof(block_device.model) - 1U) {
            block_device.model[i] = device_model[i];
            ++i;
        }
        block_device.model[i] = '\0';
    }
    if (!blockdev_register(&block_device)) {
        nvme_io.initialized = false;
        serial_write("NVMe: unable to register read-only block device\r\n");
        return false;
    }

    const struct nexus_block_device *registered =
        blockdev_at(blockdev_count() - 1U);
    if (registered == NULL) {
        nvme_io.initialized = false;
        serial_write("NVMe: registered block device lookup failed\r\n");
        return false;
    }
    serial_write("NVMe: registered block device nvme0n1\r\n");
    serial_write("NEXUS NVME BLOCK DEVICE READY\r\n");

#ifdef NEXUS_STORAGE_SELFTEST
    uint8_t verification_buffer[4096];
    if (!blockdev_read(registered, 0, 1, verification_buffer)) {
        serial_write("NVMe: CI block-device read self-test failed at LBA 0\r\n");
        return false;
    }
    static const char expected_test_data[] = "NEXUS-READ-ONLY-TEST";
    for (size_t i = 0; i < sizeof(expected_test_data) - 1U; ++i) {
        if (verification_buffer[i] != (uint8_t)expected_test_data[i]) {
            serial_write("NVMe: CI read data did not match LBA 0 test signature\r\n");
            return false;
        }
    }

    if (!blockdev_read(registered, 1, 1, verification_buffer)) {
        serial_write("NVMe: CI block-device read self-test failed at LBA 1\r\n");
        return false;
    }
    static const char second_sector_data[] = "EFI PART";
    for (size_t i = 0; i < sizeof(second_sector_data) - 1U; ++i) {
        if (verification_buffer[i] != (uint8_t)second_sector_data[i]) {
            serial_write("NVMe: CI read data did not match GPT header signature\r\n");
            return false;
        }
    }
    serial_write("NVMe: blockdev_read verified LBAs 0 and 1\r\n");
    if (!gpt_scan_device(registered) || gpt_partition_count() != 2U) {
        serial_write("GPT: CI parser self-test failed to discover two partitions\r\n");
        return false;
    }
    const struct nexus_gpt_partition *test_partition = gpt_partition_at(0);
    const struct nexus_gpt_partition *nxfs_partition = gpt_partition_at(1);
    if (test_partition == NULL || test_partition->first_lba != 2048U ||
        test_partition->last_lba != 102399U ||
        nxfs_partition == NULL || nxfs_partition->first_lba != 102400U ||
        !nxfs_partition_type_matches(nxfs_partition)) {
        serial_write("GPT: CI parser returned unexpected partition bounds\r\n");
        return false;
    }
    serial_write("GPT: validated header and entry CRCs; discovered test partition\r\n");
    const bool fat_mounted = vfs_mount_root_fat32(registered, test_partition);
    serial_write("FAT32: VFS mount result=");
    serial_write_hex(fat_mounted ? 1U : 0U);
    if (fat_mounted) {
        serial_write(" VFS root entries=");
        serial_write_hex(vfs_root_entry_count());
    }
    serial_write("\r\n");
    if (!fat_mounted || !vfs_root_mounted() ||
        vfs_root_entry_count() < 2U) {
        serial_write("FAT32: CI root directory self-test failed\r\n");
        return false;
    }
    /*
     * The immutable system pack is merged into the VFS root before physical
     * volume entries. Locate README.TXT by name instead of assuming index 0.
     */
    bool vfs_readme_listed = false;
    static const char readme_name[] = "README.TXT";
    for (size_t entry_index = 0U;
         entry_index < vfs_root_entry_count(); ++entry_index) {
        struct nexus_vfs_dirent vfs_entry;
        if (!vfs_root_entry(entry_index, &vfs_entry) ||
            vfs_entry.type != NEXUS_VFS_FILE || vfs_entry.size == 0U)
            continue;
        size_t name_index = 0U;
        while (name_index < sizeof(readme_name) &&
               vfs_entry.name[name_index] == readme_name[name_index])
            ++name_index;
        if (name_index == sizeof(readme_name)) {
            vfs_readme_listed = true;
            break;
        }
    }
    if (!vfs_readme_listed) {
        serial_write("VFS: CI root directory listing failed\r\n");
        return false;
    }
    struct nexus_vfs_file vfs_file;
    uint8_t vfs_preview[32];
    size_t vfs_bytes_read = 0;
    if (!vfs_open_readonly("README.TXT", &vfs_file) ||
        !vfs_read(&vfs_file, vfs_preview, sizeof(vfs_preview),
                  &vfs_bytes_read) || vfs_bytes_read == 0U) {
        serial_write("VFS: CI read-only open/read failed\r\n");
        return false;
    }
    vfs_close(&vfs_file);
    static const char vfs_expected[] = "Nexus OS read-only FAT32";
    for (size_t i = 0; i < sizeof(vfs_expected) - 1U; ++i) {
        if (vfs_preview[i] != (uint8_t)vfs_expected[i]) {
            serial_write("VFS: CI file content mismatch\r\n");
            return false;
        }
    }
    serial_write("VFS: listed README.TXT and read file contents\r\n");
    const struct nexus_fat32_entry *test_file = fat32_root_entry_at(0);
    if (test_file == NULL || test_file->size == 0U ||
        test_file->name[0] != 'R' || test_file->name[1] != 'E' ||
        test_file->name[2] != 'A' || test_file->name[3] != 'D' ||
        test_file->name[4] != 'M' || test_file->name[5] != 'E' ||
        test_file->name[6] != '.' || test_file->name[7] != 'T' ||
        test_file->name[8] != 'X' || test_file->name[9] != 'T') {
        serial_write("FAT32: CI README.TXT directory entry mismatch\r\n");
        return false;
    }
    static const char expected_boundary[] =
        "            FAT32-CROSS-CLUSTER-READ-OK";
    uint8_t file_data[128];
    const uint32_t expected_file_size =
        512U + (uint32_t)(sizeof(expected_boundary) - 1U - 12U);
    if (test_file->size != expected_file_size ||
        !fat32_read_file(test_file, 500U,
                         (uint32_t)(sizeof(expected_boundary) - 1U),
                         file_data)) {
        serial_write("FAT32: CI cross-cluster read self-test failed\r\n");
        return false;
    }
    for (uint32_t i = 0; i < sizeof(expected_boundary) - 1U; ++i) {
        if (file_data[i] != (uint8_t)expected_boundary[i]) {
            serial_write("FAT32: fragmented cluster content mismatch\r\n");
            return false;
        }
    }
    serial_write("FAT32: mounted volume, listed and read README.TXT\r\n");
    serial_write("NEXUS FAT32 READ ONLY READY\r\n");
    serial_write("NEXUS GPT READ ONLY READY\r\n");
    /*
     * LBA 100 is deliberately unused in this disposable image; the FAT32
     * partition begins at LBA 2048.
     */
    uint8_t saved_sector[4096];
    uint8_t pattern_sector[4096];
    uint8_t readback_sector[4096];
    const uint32_t sector_size = registered->block_size;
    if (sector_size > sizeof(saved_sector) ||
        !blockdev_read(registered, 100U, 1U, saved_sector)) {
        serial_write("NVMe: unable to save disposable test sector\r\n");
        return false;
    }
    for (uint32_t i = 0U; i < sector_size; ++i)
        pattern_sector[i] = (uint8_t)(0xA5U ^ (uint8_t)(i * 37U));

    const bool pattern_written =
        blockdev_write(registered, 100U, 1U, pattern_sector) &&
        blockdev_flush(registered);
    const bool pattern_read =
        pattern_written &&
        blockdev_read(registered, 100U, 1U, readback_sector);
    bool pattern_ok = pattern_read;
    for (uint32_t i = 0U; i < sector_size && pattern_ok; ++i) {
        if (readback_sector[i] != pattern_sector[i]) pattern_ok = false;
    }

    /* Restore regardless of the write verification result. */
    const bool restore_written =
        blockdev_write(registered, 100U, 1U, saved_sector) &&
        blockdev_flush(registered);
    const bool restore_read =
        restore_written &&
        blockdev_read(registered, 100U, 1U, readback_sector);
    bool restore_ok = restore_read;
    for (uint32_t i = 0U; i < sector_size && restore_ok; ++i) {
        if (readback_sector[i] != saved_sector[i]) restore_ok = false;
    }
    if (!pattern_ok || !restore_ok) {
        serial_write("NVMe: disposable write/flush/restore self-test failed\r\n");
        return false;
    }
    serial_write("NVMe: disposable reserved-sector write and restore verified\r\n");
    serial_write("NEXUS NVME WRITE SELFTEST READY\r\n");

    if (!nxfs_format(registered, nxfs_partition)) {
        serial_write("NXFS: CI format-and-mount of disposable partition failed\r\n");
        return false;
    }
    if (!nxfs_selftest()) {
        serial_write("NXFS: journal, copy-on-write, or persistence self-test failed\r\n");
        return false;
    }
    serial_write("NXFS: copy-on-write file update and journal recovery verified\r\n");
    if (!vfs_mount_root_nxfs(registered, nxfs_partition)) {
        serial_write("NXFS: VFS mount failed\r\n");
        return false;
    }
    static const char vfs_payload[] = "NEXUS VFS NXFS PERSISTENCE";
    if (!nxfs_write_file("VFS.TXT", vfs_payload, sizeof(vfs_payload) - 1U)) {
        serial_write("NXFS: unable to create VFS fixture\r\n");
        return false;
    }
    struct nexus_vfs_file nxfs_file;
    uint8_t nxfs_readback[64];
    size_t nxfs_readback_length = 0U;
    if (!vfs_open_readonly("VFS.TXT", &nxfs_file) ||
        !vfs_read(&nxfs_file, nxfs_readback,
                  sizeof(nxfs_readback), &nxfs_readback_length)) {
        serial_write("NXFS: VFS open/read integration failed\r\n");
        return false;
    }
    vfs_close(&nxfs_file);
    if (nxfs_readback_length != sizeof(vfs_payload) - 1U) return false;
    for (size_t i = 0U; i < nxfs_readback_length; ++i) {
        if (nxfs_readback[i] != (uint8_t)vfs_payload[i]) return false;
    }
    if (!nxfs_remove_file("VFS.TXT")) return false;
    serial_write("NXFS: VFS open/read integration verified\r\n");
    serial_write("NEXUS NXFS VFS READY\r\n");
    serial_write("NEXUS NXFS JOURNAL READY\r\n");

#endif

    serial_write("NEXUS NVME IDENTIFY READY\r\n");
    return true;
}
