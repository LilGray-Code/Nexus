#include "process.h"

#include "elf64.h"
#include "memory.h"
#include "paging.h"
#include "serial.h"
#include "scheduler.h"
#include "timer.h"
#include "usermode.h"
#include "vfs.h"

#include <stddef.h>
#include <stdint.h>

#define PROCESS_KERNEL_STACK_SIZE 16384U
#define PROCESS_MAX_IMAGE_SIZE (1024U * 1024U)

struct nexus_process {
    uint32_t pid;
    enum nexus_process_state state;
    uint64_t address_space;
    uint64_t entry_point;
    uint64_t stack_pointer;
    uint64_t exit_status;
    uint64_t cpu_time_ticks;
    uint64_t wall_time_ticks;
    uint64_t image_size_bytes;
    uint64_t peak_user_mapped_bytes;
    char name[NEXUS_PROCESS_NAME_MAX];
    uint8_t kernel_stack[PROCESS_KERNEL_STACK_SIZE]
        __attribute__((aligned(16)));
};

static struct nexus_process processes[NEXUS_PROCESS_MAX];
static uint32_t next_pid = 1U;
#define PROCESS_IMAGE_PAGE_COUNT \
    ((PROCESS_MAX_IMAGE_SIZE + NEXUS_PAGE_SIZE - 1U) / NEXUS_PAGE_SIZE)
static uint8_t *process_image;
static uint64_t process_image_physical;

#define PROCESS_PTE_PRESENT 0x001ULL
#define PROCESS_PTE_LARGE   0x080ULL
#define PROCESS_PAGE_MASK   0x000FFFFFFFFFF000ULL
#define PROCESS_CR4_LA57    (1ULL << 12)

/* Trace the kernel mapping that contains a process record at lifecycle
 * boundaries. This catches a damaged shared kernel mapping before a later
 * store turns it into an opaque page-fault at clear_slot(). */
static bool process_kernel_mapping_probe(const char *stage,
                                         const void *address) {
    if (stage == NULL || address == NULL) return false;
    uint64_t cr3 = 0U, cr4 = 0U;
    __asm__ volatile ("mov %%cr3, %0" : "=r"(cr3));
    __asm__ volatile ("mov %%cr4, %0" : "=r"(cr4));
    const unsigned int levels = (cr4 & PROCESS_CR4_LA57) != 0U ? 5U : 4U;
    const uint64_t virtual_address = (uint64_t)(uintptr_t)address;
    uint64_t table_physical = cr3 & PROCESS_PAGE_MASK;

    serial_write("PROCESS MAP PROBE stage=");
    serial_write(stage);
    serial_write(" va=");
    serial_write_hex(virtual_address);
    serial_write(" cr3=");
    serial_write_hex(cr3);
    serial_write("\r\n");

    for (unsigned int level = levels; level > 0U; --level) {
        volatile uint64_t *table = (volatile uint64_t *)
            memory_phys_to_virt(table_physical);
        if (table == NULL) {
            serial_write("PROCESS MAP PROBE HHDM TABLE UNAVAILABLE level=");
            serial_write_hex(level);
            serial_write("\r\n");
            return false;
        }
        const unsigned int shift = 12U + 9U * (level - 1U);
        const unsigned int index =
            (unsigned int)((virtual_address >> shift) & 0x1FFU);
        const uint64_t entry = table[index];
        serial_write("PROCESS MAP PROBE level/index/entry=");
        serial_write_hex(level);
        serial_write("/");
        serial_write_hex(index);
        serial_write("/");
        serial_write_hex(entry);
        serial_write("\r\n");
        if (level == 1U) {
            serial_write("PROCESS MAP PROBE LEAF TABLE PHYS=");
            serial_write_hex(table_physical);
            serial_write(" reserved/allocated=");
            serial_write(memory_page_is_reserved(table_physical)
                ? "yes" : "no");
            serial_write("/");
            serial_write(memory_page_is_allocated(table_physical)
                ? "yes" : "no");
            serial_write("\r\n");
            /* Bits 52..62 are reserved in the current 52-bit physical
             * address model. A set bit here causes a reserved-bit #PF even
             * when P=1, which must not be mistaken for a valid mapping. */
            const uint64_t reserved_address_bits = 0x7FF0000000000000ULL;
            if ((entry & reserved_address_bits) != 0U) {
                serial_write("PROCESS MAP PROBE INVALID RESERVED BITS=");
                serial_write_hex(entry & reserved_address_bits);
                serial_write("\r\n");
                return false;
            }
        }
        if ((entry & PROCESS_PTE_PRESENT) == 0U) {
            serial_write("PROCESS MAP PROBE MISSING PAGE-TABLE ENTRY\r\n");
            return false;
        }
        if (level == 1U ||
            ((entry & PROCESS_PTE_LARGE) != 0U &&
             (level == 2U || level == 3U))) {
            serial_write("PROCESS MAP PROBE PRESENT\r\n");
            return true;
        }
        table_physical = entry & PROCESS_PAGE_MASK;
    }
    return false;
}

/*
 * ELF file staging is backed by allocator-owned contiguous pages and accessed
 * through the HHDM. Keeping a megabyte in static BSS depended on every byte of
 * that large image segment remaining mapped by the bootloader page tables;
 * some valid UEFI layouts leave sparse BSS pages unmapped.
 */
static bool process_calculate_user_mapped_bytes(
    const struct nexus_elf64_image *image, uint64_t *result) {
    if (image == NULL || result == NULL ||
        image->segment_count > NEXUS_ELF64_MAX_LOAD_SEGMENTS) return false;

    /* One dedicated user stack page is always mapped by the ELF loader. */
    uint64_t total = NEXUS_PAGE_SIZE;
    for (uint16_t i = 0U; i < image->segment_count; ++i) {
        const struct nexus_elf64_segment *segment = &image->segments[i];
        if (segment->memory_size == 0U ||
            segment->virtual_address > UINT64_MAX - segment->memory_size)
            return false;
        const uint64_t start =
            segment->virtual_address & ~(NEXUS_PAGE_SIZE - 1U);
        const uint64_t byte_end =
            segment->virtual_address + segment->memory_size;
        if (byte_end > UINT64_MAX - (NEXUS_PAGE_SIZE - 1U)) return false;
        const uint64_t end =
            (byte_end + NEXUS_PAGE_SIZE - 1U) & ~(NEXUS_PAGE_SIZE - 1U);
        if (end < start || end - start > UINT64_MAX - total) return false;
        total += end - start;
    }
    *result = total;
    return true;
}

static bool process_image_buffer_init(void) {
    if (process_image != NULL) return true;

    uint64_t physical = 0U;
    if (!memory_alloc_contiguous_pages(PROCESS_IMAGE_PAGE_COUNT, 0U,
                                       &physical)) {
        serial_write("PROCESS: unable to allocate contiguous ELF staging pages\r\n");
        return false;
    }
    uint8_t *mapped = (uint8_t *)memory_phys_to_virt(physical);
    if (mapped == NULL) {
        (void)memory_free_contiguous_pages(
            physical, PROCESS_IMAGE_PAGE_COUNT);
        serial_write("PROCESS: ELF staging pages have no HHDM mapping\r\n");
        return false;
    }

    process_image_physical = physical;
    process_image = mapped;
    for (size_t i = 0U; i < PROCESS_MAX_IMAGE_SIZE; ++i)
        process_image[i] = 0U;

    serial_write("PROCESS: allocator-backed ELF image buffer physical/bytes=");
    serial_write_hex(process_image_physical);
    serial_write("/");
    serial_write_hex(PROCESS_MAX_IMAGE_SIZE);
    serial_write("\r\n");
    return true;
}

static void wipe_process_image(size_t length) {
    if (process_image == NULL) return;
    if (length > PROCESS_MAX_IMAGE_SIZE) length = PROCESS_MAX_IMAGE_SIZE;
    volatile uint8_t *bytes = process_image;
    for (size_t i = 0U; i < length; ++i) bytes[i] = 0U;
}

static void clear_slot(struct nexus_process *process) {
    if (process == NULL) return;
    process->pid = 0U;
    process->state = NEXUS_PROCESS_FREE;
    process->address_space = 0U;
    process->entry_point = 0U;
    process->stack_pointer = 0U;
    process->exit_status = UINT64_MAX;
    process->name[0] = '\0';
}

static struct nexus_process *find_process(uint32_t pid) {
    if (pid == 0U) return NULL;
    for (size_t i = 0; i < NEXUS_PROCESS_MAX; ++i) {
        if (processes[i].state != NEXUS_PROCESS_FREE &&
            processes[i].pid == pid) {
            return &processes[i];
        }
    }
    return NULL;
}

static struct nexus_process *find_available_slot(void) {
    for (size_t i = 0; i < NEXUS_PROCESS_MAX; ++i) {
        if (processes[i].state == NEXUS_PROCESS_FREE) return &processes[i];
    }
    /* Completed records may be recycled; active/ready slots are never stolen. */
    for (size_t i = 0; i < NEXUS_PROCESS_MAX; ++i) {
        if (processes[i].state == NEXUS_PROCESS_EXITED ||
            processes[i].state == NEXUS_PROCESS_FAILED) {
            clear_slot(&processes[i]);
            return &processes[i];
        }
    }
    return NULL;
}

/*
 * PID zero is reserved. PIDs are monotonic until wrap, but wrap must never
 * alias a still-live process record. At most NEXUS_PROCESS_MAX identifiers
 * can be occupied, so checking MAX+1 candidates is sufficient.
 */
static bool allocate_pid(uint32_t *pid) {
    if (pid == NULL) return false;
    for (size_t attempt = 0U; attempt <= NEXUS_PROCESS_MAX; ++attempt) {
        uint32_t candidate = next_pid++;
        if (next_pid == 0U) next_pid = 1U;
        if (candidate == 0U || find_process(candidate) != NULL) continue;
        *pid = candidate;
        return true;
    }
    return false;
}

static bool has_available_slot(void) {
    for (size_t i = 0; i < NEXUS_PROCESS_MAX; ++i) {
        if (processes[i].state == NEXUS_PROCESS_FREE ||
            processes[i].state == NEXUS_PROCESS_EXITED ||
            processes[i].state == NEXUS_PROCESS_FAILED) {
            return true;
        }
    }
    return false;
}

static bool copy_process_name(char destination[NEXUS_PROCESS_NAME_MAX],
                              const char *source) {
    if (destination == NULL || source == NULL) return false;
    for (size_t i = 0; i < NEXUS_PROCESS_NAME_MAX; ++i) destination[i] = '\0';
    size_t length = 0;
    while (length < NEXUS_PROCESS_NAME_MAX - 1U && source[length] != '\0') {
        if (source[length] == '/' || source[length] == '\\') return false;
        destination[length] = source[length];
        ++length;
    }
    if (length == 0U || source[length] != '\0') return false;
    destination[length] = '\0';
    return true;
}

bool process_init(void) {
    if (!paging_refresh_kernel_bss()) {
        serial_write("PROCESS: kernel BSS mapping refresh failed during init\r\n");
        return false;
    }
    for (size_t i = 0; i < NEXUS_PROCESS_MAX; ++i) {
        if (!process_kernel_mapping_probe("init", &processes[i].exit_status)) {
            serial_write("PROCESS: process table mapping failed during init\r\n");
            return false;
        }
        clear_slot(&processes[i]);
    }
    next_pid = 1U;
    if (!process_image_buffer_init())
        serial_write("PROCESS: file-based ELF execution unavailable until staging memory is allocated\r\n");
    serial_write("NEXUS PROCESS TABLE READY\r\n");
    return true;
}

bool process_spawn_elf(const char *name, const void *image, size_t image_size,
                       uint32_t *pid) {
    if (image == NULL || image_size == 0U ||
        image_size > PROCESS_MAX_IMAGE_SIZE || pid == NULL) return false;

    char process_name[NEXUS_PROCESS_NAME_MAX];
    if (!copy_process_name(process_name, name)) return false;

    struct nexus_elf64_image parsed;
    if (!nexus_elf64_parse(image, image_size, &parsed)) return false;
    uint64_t mapped_user_bytes = 0U;
    if (!process_calculate_user_mapped_bytes(&parsed, &mapped_user_bytes))
        return false;

    struct nexus_process *process = find_available_slot();
    if (process == NULL) return false;

    uint64_t address_space;
    uint64_t entry_point;
    uint64_t stack_pointer;
    if (!nexus_elf64_load(image, image_size, &address_space,
                          &entry_point, &stack_pointer)) {
        clear_slot(process);
        return false;
    }

    uint32_t allocated_pid = 0U;
    if (!allocate_pid(&allocated_pid)) {
        (void)paging_destroy_user_address_space(address_space);
        clear_slot(process);
        return false;
    }
    process->pid = allocated_pid;

    process->state = NEXUS_PROCESS_READY;
    process->address_space = address_space;
    process->entry_point = entry_point;
    process->stack_pointer = stack_pointer;
    process->exit_status = UINT64_MAX;
    process->cpu_time_ticks = 0U;
    process->wall_time_ticks = 0U;
    process->image_size_bytes = image_size;
    process->peak_user_mapped_bytes = mapped_user_bytes;
    for (size_t i = 0; i < NEXUS_PROCESS_NAME_MAX; ++i) {
        process->name[i] = process_name[i];
    }
    *pid = process->pid;
    return true;
}

bool process_run(uint32_t pid, uint64_t *exit_status) {
    if (exit_status == NULL) return false;
    struct nexus_process *process = find_process(pid);
    if (process == NULL || process->state != NEXUS_PROCESS_READY) return false;
    if (!process_kernel_mapping_probe("before user entry",
                                      &process->exit_status)) return false;

    process->state = NEXUS_PROCESS_RUNNING;
    const uint64_t process_cpu_start =
        scheduler_current_runtime_ticks();
    const uint64_t process_wall_start = timer_ticks();
    const uint64_t process_root = process->address_space;
    const uint64_t process_entry = process->entry_point;
    const uint64_t process_stack = process->stack_pointer;
    const uint64_t kernel_stack_top = (uint64_t)(uintptr_t)
        (process->kernel_stack + sizeof(process->kernel_stack));
    uint64_t status = UINT64_MAX;
    const bool executed =
        usermode_execute(process_root, process_entry, process_stack,
                         kernel_stack_top, &status);
    const uint64_t process_cpu_end =
        scheduler_current_runtime_ticks();
    const uint64_t process_wall_end = timer_ticks();
    const uint64_t cpu_elapsed = process_cpu_end >= process_cpu_start
        ? process_cpu_end - process_cpu_start : 0U;
    const uint64_t wall_elapsed = process_wall_end >= process_wall_start
        ? process_wall_end - process_wall_start : 0U;
    process->cpu_time_ticks =
        UINT64_MAX - process->cpu_time_ticks < cpu_elapsed
            ? UINT64_MAX : process->cpu_time_ticks + cpu_elapsed;
    process->wall_time_ticks =
        UINT64_MAX - process->wall_time_ticks < wall_elapsed
            ? UINT64_MAX : process->wall_time_ticks + wall_elapsed;
    if (!process_kernel_mapping_probe("after user return",
                                      &process->exit_status)) {
        serial_write("PROCESS: kernel mapping lost during user execution\r\n");
        return false;
    }
    const bool reclaimed = paging_destroy_user_address_space(process_root);
    if (!process_kernel_mapping_probe("after address-space reclaim",
                                      &process->exit_status)) {
        serial_write("PROCESS: kernel mapping lost during address-space reclaim\r\n");
        return false;
    }
    process->address_space = 0U;
    process->exit_status = status;
    *exit_status = status;

    if (!executed || !reclaimed) {
        process->state = NEXUS_PROCESS_FAILED;
        return false;
    }
    process->state = NEXUS_PROCESS_EXITED;
    return true;
}

static bool process_execute_file_internal(
    const char *name, struct nexus_process_result *result,
    enum nexus_process_error *error, bool root_scoped) {
    if (error != NULL) *error = NEXUS_PROCESS_ERROR_NONE;
    if (result == NULL || name == NULL) {
        if (error != NULL) *error = NEXUS_PROCESS_ERROR_NOT_FOUND;
        return false;
    }
    if (!vfs_has_filesystem()) {
        if (error != NULL) *error = NEXUS_PROCESS_ERROR_NO_VOLUME;
        return false;
    }

    struct nexus_vfs_file file;
    const bool opened = root_scoped
        ? vfs_open_root_readonly(name, &file)
        : vfs_open_readonly(name, &file);
    if (!opened) {
        if (error != NULL) *error = NEXUS_PROCESS_ERROR_NOT_FOUND;
        return false;
    }

    uint32_t file_size = 0U;
    if (!vfs_file_size(&file, &file_size)) {
        vfs_close(&file);
        if (error != NULL) *error = NEXUS_PROCESS_ERROR_IO;
        return false;
    }
    if (file_size == 0U || file_size > PROCESS_MAX_IMAGE_SIZE) {
        vfs_close(&file);
        if (error != NULL) *error = NEXUS_PROCESS_ERROR_TOO_LARGE;
        return false;
    }
    if (!process_image_buffer_init()) {
        vfs_close(&file);
        if (error != NULL) *error = NEXUS_PROCESS_ERROR_NO_MEMORY;
        return false;
    }

    size_t total_read = 0U;
    while (total_read < file_size) {
        const size_t remaining = (size_t)file_size - total_read;
        const size_t amount = remaining > NEXUS_VFS_READ_CHUNK
            ? NEXUS_VFS_READ_CHUNK : remaining;
        size_t bytes_read = 0U;
        if (!vfs_read(&file, process_image + total_read, amount,
                      &bytes_read) || bytes_read == 0U) {
            vfs_close(&file);
            const size_t partial_bytes = total_read <= PROCESS_MAX_IMAGE_SIZE -
                (bytes_read <= amount ? bytes_read : amount)
                ? total_read + (bytes_read <= amount ? bytes_read : amount)
                : PROCESS_MAX_IMAGE_SIZE;
            wipe_process_image(partial_bytes);
            if (error != NULL) *error = NEXUS_PROCESS_ERROR_IO;
            return false;
        }
        total_read += bytes_read;
    }
    vfs_close(&file);

    if (!has_available_slot()) {
        wipe_process_image(total_read);
        if (error != NULL) *error = NEXUS_PROCESS_ERROR_TABLE_FULL;
        return false;
    }

    uint32_t pid = 0U;
    const bool spawned = process_spawn_elf(name, process_image, total_read, &pid);
    /* The ELF loader has copied the image into its address space; erase only
     * the bytes actually read before running untrusted user code. */
    wipe_process_image(total_read);
    if (!spawned) {
        if (error != NULL) *error = NEXUS_PROCESS_ERROR_BAD_ELF;
        return false;
    }

    uint64_t exit_status = UINT64_MAX;
    if (!process_run(pid, &exit_status)) {
        if (error != NULL) *error = NEXUS_PROCESS_ERROR_EXECUTION;
        return false;
    }
    result->pid = pid;
    result->exit_status = exit_status;
    return true;
}

bool process_execute_file(const char *name,
                          struct nexus_process_result *result,
                          enum nexus_process_error *error) {
    return process_execute_file_internal(name, result, error, false);
}

bool process_execute_root_file(const char *name,
                               struct nexus_process_result *result,
                               enum nexus_process_error *error) {
    return process_execute_file_internal(name, result, error, true);
}

size_t process_count(void) {
    size_t count = 0U;
    for (size_t i = 0; i < NEXUS_PROCESS_MAX; ++i) {
        if (processes[i].state != NEXUS_PROCESS_FREE) ++count;
    }
    return count;
}

bool process_get_info(size_t slot, struct nexus_process_info *info) {
    if (slot >= NEXUS_PROCESS_MAX || info == NULL ||
        processes[slot].state == NEXUS_PROCESS_FREE) {
        return false;
    }
    info->pid = processes[slot].pid;
    info->state = processes[slot].state;
    info->exit_status = processes[slot].exit_status;
    info->cpu_time_ticks = processes[slot].cpu_time_ticks;
    info->wall_time_ticks = processes[slot].wall_time_ticks;
    info->image_size_bytes = processes[slot].image_size_bytes;
    info->peak_user_mapped_bytes =
        processes[slot].peak_user_mapped_bytes;
    for (size_t i = 0; i < NEXUS_PROCESS_NAME_MAX; ++i) {
        info->name[i] = processes[slot].name[i];
    }
    return true;
}

bool process_reap(uint32_t pid) {
    struct nexus_process *process = find_process(pid);
    if (process == NULL ||
        (process->state != NEXUS_PROCESS_EXITED &&
         process->state != NEXUS_PROCESS_FAILED)) {
        return false;
    }
    if (!process_kernel_mapping_probe("before reap", &process->exit_status)) {
        serial_write("PROCESS: refusing to clear a process record with no kernel mapping\r\n");
        return false;
    }
    clear_slot(process);
    return true;
}

const char *process_state_name(enum nexus_process_state state) {
    switch (state) {
        case NEXUS_PROCESS_READY: return "READY";
        case NEXUS_PROCESS_RUNNING: return "RUNNING";
        case NEXUS_PROCESS_EXITED: return "EXITED";
        case NEXUS_PROCESS_FAILED: return "FAILED";
        default: return "FREE";
    }
}
