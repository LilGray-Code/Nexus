#include "process.h"

#include "elf64.h"
#include "memory.h"
#include "paging.h"
#include "serial.h"
#include "usermode.h"
#include "vfs.h"

#include <stddef.h>
#include <stdint.h>

#define PROCESS_KERNEL_STACK_SIZE 16384U
#define PROCESS_MAX_IMAGE_SIZE (16U * 1024U * 1024U)

struct nexus_process {
    uint32_t pid;
    enum nexus_process_state state;
    uint64_t address_space;
    uint64_t entry_point;
    uint64_t stack_pointer;
    uint64_t exit_status;
    char name[NEXUS_PROCESS_NAME_MAX];
    uint8_t kernel_stack[PROCESS_KERNEL_STACK_SIZE]
        __attribute__((aligned(16)));
};

static struct nexus_process processes[NEXUS_PROCESS_MAX];
static uint32_t next_pid = 1U;
static bool process_initialized;
/* Store application images in explicitly owned physical pages.
 * HHDM access avoids relying on a large contiguous static kernel .bss span. */
static uint8_t *process_image;
static uint64_t process_image_physical;
static uint64_t process_image_page_count;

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

static bool wipe_process_image(const char *stage) {
    if (process_image == NULL || process_image_physical == 0U ||
        process_image_page_count == 0U ||
        !process_kernel_mapping_probe(stage, process_image) ||
        !process_kernel_mapping_probe("image staging buffer final byte",
            process_image + PROCESS_MAX_IMAGE_SIZE - 1U)) {
        serial_write("PROCESS: refusing to wipe an invalid image staging buffer\r\n");
        return false;
    }
    volatile uint8_t *bytes = process_image;
    for (size_t i = 0U; i < PROCESS_MAX_IMAGE_SIZE; ++i) bytes[i] = 0U;
    return true;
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
    if (!process_initialized || pid == 0U) return NULL;
    for (size_t i = 0; i < NEXUS_PROCESS_MAX; ++i) {
        if (processes[i].state != NEXUS_PROCESS_FREE &&
            processes[i].pid == pid) {
            return &processes[i];
        }
    }
    return NULL;
}

static struct nexus_process *find_available_slot(void) {
    if (!process_initialized) return NULL;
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
    if (!process_initialized) return false;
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
    process_initialized = false;
    for (size_t i = 0; i < NEXUS_PROCESS_MAX; ++i) {
        if (!process_kernel_mapping_probe("init", &processes[i].exit_status)) {
            serial_write("PROCESS: refusing to start with an unmapped process table\r\n");
            return false;
        }
        clear_slot(&processes[i]);
    }

    /* Keep the 16 MiB native-image staging area out of kernel .bss. Allocate
     * its pages explicitly, validate ownership, and address them through the
     * HHDM so firmware omissions in large kernel segments cannot corrupt the
     * process loader's wipe/copy path.
     */
    if (process_image_physical != 0U || process_image != NULL) {
        if (process_image_physical == 0U || process_image_page_count == 0U ||
            !memory_free_contiguous_pages(process_image_physical,
                                          process_image_page_count)) {
            serial_write("PROCESS: previous image staging allocation could not be released\r\n");
            return false;
        }
        process_image = NULL;
        process_image_physical = 0U;
        process_image_page_count = 0U;
    }

    process_image_page_count =
        (PROCESS_MAX_IMAGE_SIZE + NEXUS_PAGE_SIZE - 1U) / NEXUS_PAGE_SIZE;
    if (!memory_alloc_contiguous_pages(process_image_page_count, 0U,
                                       &process_image_physical)) {
        process_image_page_count = 0U;
        serial_write("PROCESS: unable to allocate native image staging pages\r\n");
        return false;
    }
    process_image = (uint8_t *)memory_phys_to_virt(process_image_physical);
    if (process_image == NULL) {
        (void)memory_free_contiguous_pages(process_image_physical,
                                           process_image_page_count);
        process_image_physical = 0U;
        process_image_page_count = 0U;
        serial_write("PROCESS: native image staging pages have no HHDM mapping\r\n");
        return false;
    }
    for (uint64_t page = 0U; page < process_image_page_count; ++page) {
        if (!memory_page_is_allocated(
                process_image_physical + page * NEXUS_PAGE_SIZE)) {
            (void)memory_free_contiguous_pages(process_image_physical,
                                               process_image_page_count);
            process_image = NULL;
            process_image_physical = 0U;
            process_image_page_count = 0U;
            serial_write("PROCESS: native image staging allocation failed page ownership validation\r\n");
            return false;
        }
    }
    if (!wipe_process_image("initialize image staging buffer")) {
        (void)memory_free_contiguous_pages(process_image_physical,
                                           process_image_page_count);
        process_image = NULL;
        process_image_physical = 0U;
        process_image_page_count = 0U;
        return false;
    }

    next_pid = 1U;
    process_initialized = true;
    serial_write("NEXUS PROCESS IMAGE STAGING READY bytes/pages/physical=");
    serial_write_hex(PROCESS_MAX_IMAGE_SIZE);
    serial_write("/");
    serial_write_hex(process_image_page_count);
    serial_write("/");
    serial_write_hex(process_image_physical);
    serial_write("\r\n");
    serial_write("NEXUS PROCESS TABLE READY\r\n");
    return true;
}

bool process_spawn_elf(const char *name, const void *image, size_t image_size,
                       uint32_t *pid) {
    if (!process_initialized || image == NULL || image_size == 0U ||
        image_size > PROCESS_MAX_IMAGE_SIZE || pid == NULL) return false;

    char process_name[NEXUS_PROCESS_NAME_MAX];
    if (!copy_process_name(process_name, name)) return false;

    struct nexus_elf64_image parsed;
    if (!nexus_elf64_parse(image, image_size, &parsed)) return false;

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
    for (size_t i = 0; i < NEXUS_PROCESS_NAME_MAX; ++i) {
        process->name[i] = process_name[i];
    }
    *pid = process->pid;
    return true;
}

bool process_run(uint32_t pid, uint64_t *exit_status) {
    if (!process_initialized || exit_status == NULL) return false;
    struct nexus_process *process = find_process(pid);
    if (process == NULL || process->state != NEXUS_PROCESS_READY) return false;
    if (!process_kernel_mapping_probe("before user entry",
                                      &process->exit_status)) return false;

    process->state = NEXUS_PROCESS_RUNNING;
    const uint64_t process_root = process->address_space;
    const uint64_t process_entry = process->entry_point;
    const uint64_t process_stack = process->stack_pointer;
    const uint64_t kernel_stack_top = (uint64_t)(uintptr_t)
        (process->kernel_stack + sizeof(process->kernel_stack));
    uint64_t status = UINT64_MAX;
    const bool executed =
        usermode_execute(process_root, process_entry, process_stack,
                         kernel_stack_top, &status);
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
    if (!process_kernel_mapping_probe("image buffer after address-space reclaim",
                                      process_image)) {
        serial_write("PROCESS: image staging mapping lost during address-space reclaim\r\n");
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
    if (!process_initialized) {
        if (error != NULL) *error = NEXUS_PROCESS_ERROR_EXECUTION;
        return false;
    }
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

    size_t total_read = 0U;
    while (total_read < file_size) {
        const size_t remaining = (size_t)file_size - total_read;
        const size_t amount = remaining > NEXUS_VFS_READ_CHUNK
            ? NEXUS_VFS_READ_CHUNK : remaining;
        size_t bytes_read = 0U;
        if (!vfs_read(&file, process_image + total_read, amount,
                      &bytes_read) || bytes_read == 0U) {
            vfs_close(&file);
            (void)wipe_process_image("wipe after file read failure");
            if (error != NULL) *error = NEXUS_PROCESS_ERROR_IO;
            return false;
        }
        total_read += bytes_read;
    }
    vfs_close(&file);

    if (!has_available_slot()) {
        (void)wipe_process_image("wipe after process table full");
        if (error != NULL) *error = NEXUS_PROCESS_ERROR_TABLE_FULL;
        return false;
    }

    uint32_t pid = 0U;
    const bool spawned = process_spawn_elf(name, process_image, total_read, &pid);
    /* The ELF loader has copied the image into its address space; erase the
     * shared staging buffer before running untrusted user code. */
    if (!wipe_process_image("wipe after ELF load")) {
        if (error != NULL) *error = NEXUS_PROCESS_ERROR_EXECUTION;
        return false;
    }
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
    if (!process_initialized) return 0U;
    size_t count = 0U;
    for (size_t i = 0; i < NEXUS_PROCESS_MAX; ++i) {
        if (processes[i].state != NEXUS_PROCESS_FREE) ++count;
    }
    return count;
}

bool process_get_info(size_t slot, struct nexus_process_info *info) {
    if (!process_initialized || slot >= NEXUS_PROCESS_MAX || info == NULL ||
        processes[slot].state == NEXUS_PROCESS_FREE) {
        return false;
    }
    info->pid = processes[slot].pid;
    info->state = processes[slot].state;
    info->exit_status = processes[slot].exit_status;
    for (size_t i = 0; i < NEXUS_PROCESS_NAME_MAX; ++i) {
        info->name[i] = processes[slot].name[i];
    }
    return true;
}

bool process_reap(uint32_t pid) {
    if (!process_initialized) return false;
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
