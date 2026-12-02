#include "linux_vm.h"

#include "memory.h"
#include "paging.h"
#include "process.h"

#include <stddef.h>
#include <stdint.h>

#define LINUX_VM_MAX_PROCESSES NEXUS_PROCESS_MAX
#define LINUX_VM_MAX_REGIONS 128U
#define LINUX_VM_MAX_PAGES 8192U
#define LINUX_VM_PAGE_SIZE 4096ULL
#define LINUX_VM_MMAP_BASE 0x0000001000000000ULL
#define LINUX_VM_MMAP_END  0x0000001800000000ULL
#define LINUX_VM_HEAP_MAX_BYTES (64ULL * 1024ULL * 1024ULL)

#define LINUX_VM_ENOMEM 12LL
#define LINUX_VM_EACCES 13LL
#define LINUX_VM_EFAULT 14LL
#define LINUX_VM_EINVAL 22LL
#define LINUX_VM_EBADF 9LL
#define LINUX_VM_EEXIST 17LL

struct linux_vm_region {
    uint64_t start;
    uint64_t end;
    uint32_t protection;
    bool active;
};

struct linux_vm_process {
    uint32_t pid;
    uint64_t address_space;
    uint64_t heap_start;
    uint64_t current_break;
    uint32_t mapped_pages;
    bool active;
    struct linux_vm_region regions[LINUX_VM_MAX_REGIONS];
};

static struct linux_vm_process vm_processes[LINUX_VM_MAX_PROCESSES];

static bool round_up_page(uint64_t value, uint64_t *rounded) {
    if (rounded == NULL || value == 0U ||
        value > UINT64_MAX - (LINUX_VM_PAGE_SIZE - 1U))
        return false;
    *rounded = (value + LINUX_VM_PAGE_SIZE - 1U) &
               ~(LINUX_VM_PAGE_SIZE - 1U);
    return *rounded >= value;
}

static struct linux_vm_process *find_context(uint32_t pid) {
    if (pid == 0U) return NULL;
    for (size_t i = 0U; i < LINUX_VM_MAX_PROCESSES; ++i) {
        if (vm_processes[i].active && vm_processes[i].pid == pid)
            return &vm_processes[i];
    }
    return NULL;
}

static struct linux_vm_process *current_context(void) {
    return find_context(process_current_pid());
}

static struct linux_vm_region *free_region(
    struct linux_vm_process *context) {
    if (context == NULL) return NULL;
    for (size_t i = 0U; i < LINUX_VM_MAX_REGIONS; ++i) {
        if (!context->regions[i].active) return &context->regions[i];
    }
    return NULL;
}

bool nexus_linux_vm_process_init(uint32_t pid, uint64_t address_space,
                                 uint64_t initial_break) {
    if (pid == 0U || address_space == 0U ||
        (initial_break & (LINUX_VM_PAGE_SIZE - 1U)) != 0U ||
        initial_break < LINUX_VM_PAGE_SIZE ||
        initial_break > LINUX_VM_MMAP_BASE)
        return false;
    if (find_context(pid) != NULL) return false;

    for (size_t i = 0U; i < LINUX_VM_MAX_PROCESSES; ++i) {
        if (vm_processes[i].active) continue;
        struct linux_vm_process *context = &vm_processes[i];
        *context = (struct linux_vm_process){0};
        context->pid = pid;
        context->address_space = address_space;
        context->heap_start = initial_break;
        context->current_break = initial_break;
        context->active = true;
        return true;
    }
    return false;
}

void nexus_linux_vm_process_remove(uint32_t pid) {
    struct linux_vm_process *context = find_context(pid);
    if (context == NULL) return;
    *context = (struct linux_vm_process){0};
}

static bool range_pages_unmapped(const struct linux_vm_process *context,
                                 uint64_t start, uint64_t end) {
    for (uint64_t page = start; page < end; page += LINUX_VM_PAGE_SIZE) {
        if (paging_user_page_is_mapped(context->address_space, page))
            return false;
    }
    return true;
}

static bool find_mapping_address(struct linux_vm_process *context,
                                 uint64_t hint, uint64_t length,
                                 uint64_t *address) {
    if (context == NULL || address == NULL || length == 0U ||
        length > LINUX_VM_MMAP_END - LINUX_VM_MMAP_BASE)
        return false;

    uint64_t candidate = LINUX_VM_MMAP_BASE;
    if (hint >= LINUX_VM_MMAP_BASE && hint < LINUX_VM_MMAP_END &&
        (hint & (LINUX_VM_PAGE_SIZE - 1U)) == 0U &&
        hint <= LINUX_VM_MMAP_END - length)
        candidate = hint;

    for (size_t attempt = 0U; attempt <= LINUX_VM_MAX_REGIONS; ++attempt) {
        if (candidate > LINUX_VM_MMAP_END - length) return false;
        uint64_t next_candidate = candidate;
        bool overlap = false;
        for (size_t i = 0U; i < LINUX_VM_MAX_REGIONS; ++i) {
            const struct linux_vm_region *region = &context->regions[i];
            if (!region->active ||
                candidate >= region->end ||
                region->start >= candidate + length)
                continue;
            overlap = true;
            if (region->end > next_candidate) next_candidate = region->end;
        }
        if (overlap) {
            if (!round_up_page(next_candidate, &candidate)) return false;
            continue;
        }
        if (range_pages_unmapped(context, candidate, candidate + length)) {
            *address = candidate;
            return true;
        }
        if (!round_up_page(candidate + LINUX_VM_PAGE_SIZE, &candidate))
            return false;
    }
    return false;
}

static bool allocate_and_map_page(struct linux_vm_process *context,
                                  uint64_t virtual_address,
                                  uint32_t protection) {
    uint64_t physical = 0U;
    if (!memory_alloc_page(&physical)) return false;
    volatile uint8_t *bytes =
        (volatile uint8_t *)memory_phys_to_virt(physical);
    if (bytes == NULL) {
        (void)memory_free_page(physical);
        return false;
    }
    for (size_t i = 0U; i < (size_t)LINUX_VM_PAGE_SIZE; ++i)
        bytes[i] = 0U;

    const bool writable =
        (protection & NEXUS_LINUX_PROT_WRITE) != 0U;
    const bool executable =
        (protection & NEXUS_LINUX_PROT_EXEC) != 0U;
    if (!paging_map_user_page(context->address_space, virtual_address,
                              physical, writable, executable)) {
        (void)memory_free_page(physical);
        return false;
    }
    const bool user_accessible = protection != NEXUS_LINUX_PROT_NONE;
    if (!user_accessible &&
        !paging_protect_user_page(context->address_space, virtual_address,
                                  false, false, false)) {
        (void)paging_unmap_user_page(context->address_space, virtual_address);
        return false;
    }
    ++context->mapped_pages;
    return true;
}

static bool protection_valid(uint64_t protection) {
    if ((protection & ~(uint64_t)(NEXUS_LINUX_PROT_READ |
                                  NEXUS_LINUX_PROT_WRITE |
                                  NEXUS_LINUX_PROT_EXEC)) != 0U)
        return false;
    /* Keep Nexus' process mappings write-xor-execute. */
    return (protection & (NEXUS_LINUX_PROT_WRITE |
                          NEXUS_LINUX_PROT_EXEC)) !=
           (NEXUS_LINUX_PROT_WRITE | NEXUS_LINUX_PROT_EXEC);
}

int64_t nexus_linux_vm_mmap(uint64_t address, uint64_t length,
                            uint64_t protection, uint64_t flags,
                            uint64_t descriptor, uint64_t offset) {
    struct linux_vm_process *context = current_context();
    if (context == NULL) return -LINUX_VM_EFAULT;
    if (!protection_valid(protection) || length == 0U ||
        offset != 0U ||
        (flags & ~(uint64_t)(NEXUS_LINUX_MAP_PRIVATE |
                             NEXUS_LINUX_MAP_ANONYMOUS |
                             NEXUS_LINUX_MAP_NORESERVE)) != 0U ||
        (flags & (NEXUS_LINUX_MAP_PRIVATE |
                  NEXUS_LINUX_MAP_ANONYMOUS)) !=
            (NEXUS_LINUX_MAP_PRIVATE | NEXUS_LINUX_MAP_ANONYMOUS))
        return -LINUX_VM_EINVAL;
    if (descriptor != UINT64_MAX) return -LINUX_VM_EBADF;

    uint64_t rounded_length = 0U;
    if (!round_up_page(length, &rounded_length) ||
        rounded_length / LINUX_VM_PAGE_SIZE >
            LINUX_VM_MAX_PAGES - context->mapped_pages)
        return -LINUX_VM_ENOMEM;
    struct linux_vm_region *region = free_region(context);
    if (region == NULL) return -LINUX_VM_ENOMEM;

    uint64_t selected_address = 0U;
    if (!find_mapping_address(context, address, rounded_length,
                              &selected_address))
        return -LINUX_VM_ENOMEM;

    uint64_t mapped_end = selected_address;
    while (mapped_end < selected_address + rounded_length) {
        if (!allocate_and_map_page(context, mapped_end,
                                   (uint32_t)protection)) {
            while (mapped_end > selected_address) {
                mapped_end -= LINUX_VM_PAGE_SIZE;
                (void)paging_unmap_user_page(context->address_space,
                                             mapped_end);
                if (context->mapped_pages != 0U) --context->mapped_pages;
            }
            return -LINUX_VM_ENOMEM;
        }
        mapped_end += LINUX_VM_PAGE_SIZE;
    }

    region->start = selected_address;
    region->end = mapped_end;
    region->protection = (uint32_t)protection;
    region->active = true;
    return (int64_t)selected_address;
}

static bool range_is_covered(const struct linux_vm_process *context,
                             uint64_t start, uint64_t end) {
    uint64_t cursor = start;
    while (cursor < end) {
        uint64_t furthest = cursor;
        for (size_t i = 0U; i < LINUX_VM_MAX_REGIONS; ++i) {
            const struct linux_vm_region *region = &context->regions[i];
            if (region->active && region->start <= cursor &&
                region->end > furthest)
                furthest = region->end;
        }
        if (furthest == cursor) return false;
        cursor = furthest < end ? furthest : end;
    }
    return true;
}

static size_t required_splits(const struct linux_vm_process *context,
                              uint64_t start, uint64_t end) {
    size_t count = 0U;
    for (size_t i = 0U; i < LINUX_VM_MAX_REGIONS; ++i) {
        const struct linux_vm_region *region = &context->regions[i];
        if (!region->active) continue;
        if (region->start < start && start < region->end) ++count;
        if (region->start < end && end < region->end) ++count;
    }
    return count;
}

static size_t free_region_count(const struct linux_vm_process *context) {
    size_t count = 0U;
    for (size_t i = 0U; i < LINUX_VM_MAX_REGIONS; ++i)
        if (!context->regions[i].active) ++count;
    return count;
}

static bool split_region_at(struct linux_vm_process *context,
                            uint64_t address) {
    for (size_t i = 0U; i < LINUX_VM_MAX_REGIONS; ++i) {
        struct linux_vm_region *region = &context->regions[i];
        if (!region->active || address <= region->start ||
            address >= region->end)
            continue;
        struct linux_vm_region *right = free_region(context);
        if (right == NULL) return false;
        *right = *region;
        right->start = address;
        region->end = address;
        return true;
    }
    return true;
}

static bool split_range_boundaries(struct linux_vm_process *context,
                                   uint64_t start, uint64_t end) {
    if (!split_region_at(context, start)) return false;
    if (!split_region_at(context, end)) return false;
    return true;
}

int64_t nexus_linux_vm_munmap(uint64_t address, uint64_t length) {
    struct linux_vm_process *context = current_context();
    if (context == NULL) return -LINUX_VM_EFAULT;
    if (length == 0U ||
        (address & (LINUX_VM_PAGE_SIZE - 1U)) != 0U ||
        address < LINUX_VM_MMAP_BASE ||
        address >= LINUX_VM_MMAP_END)
        return -LINUX_VM_EINVAL;

    uint64_t rounded_length = 0U;
    if (!round_up_page(length, &rounded_length) ||
        address > LINUX_VM_MMAP_END - rounded_length)
        return -LINUX_VM_EINVAL;
    const uint64_t end = address + rounded_length;
    const size_t splits = required_splits(context, address, end);
    if (splits > free_region_count(context)) return -LINUX_VM_ENOMEM;
    if (!split_range_boundaries(context, address, end))
        return -LINUX_VM_ENOMEM;

    for (size_t i = 0U; i < LINUX_VM_MAX_REGIONS; ++i) {
        struct linux_vm_region *region = &context->regions[i];
        if (!region->active || region->start < address ||
            region->end > end)
            continue;
        for (uint64_t page = region->start; page < region->end;
             page += LINUX_VM_PAGE_SIZE) {
            if (!paging_unmap_user_page(context->address_space, page))
                return -LINUX_VM_EFAULT;
            if (context->mapped_pages != 0U) --context->mapped_pages;
        }
        *region = (struct linux_vm_region){0};
    }
    /* Like Linux, munmap of an already-unmapped hole succeeds. */
    return 0;
}

int64_t nexus_linux_vm_mprotect(uint64_t address, uint64_t length,
                                uint64_t protection) {
    struct linux_vm_process *context = current_context();
    if (context == NULL) return -LINUX_VM_EFAULT;
    if (!protection_valid(protection) || length == 0U ||
        (address & (LINUX_VM_PAGE_SIZE - 1U)) != 0U ||
        address < LINUX_VM_MMAP_BASE ||
        address >= LINUX_VM_MMAP_END)
        return -LINUX_VM_EINVAL;

    uint64_t rounded_length = 0U;
    if (!round_up_page(length, &rounded_length) ||
        address > LINUX_VM_MMAP_END - rounded_length)
        return -LINUX_VM_EINVAL;
    const uint64_t end = address + rounded_length;
    if (!range_is_covered(context, address, end))
        return -LINUX_VM_ENOMEM;
    const size_t splits = required_splits(context, address, end);
    if (splits > free_region_count(context)) return -LINUX_VM_ENOMEM;
    if (!split_range_boundaries(context, address, end))
        return -LINUX_VM_ENOMEM;

    const bool writable =
        (protection & NEXUS_LINUX_PROT_WRITE) != 0U;
    const bool executable =
        (protection & NEXUS_LINUX_PROT_EXEC) != 0U;
    for (size_t i = 0U; i < LINUX_VM_MAX_REGIONS; ++i) {
        struct linux_vm_region *region = &context->regions[i];
        if (!region->active || region->start < address ||
            region->end > end)
            continue;
        for (uint64_t page = region->start; page < region->end;
             page += LINUX_VM_PAGE_SIZE) {
            if (!paging_protect_user_page(context->address_space, page,
                                          protection != NEXUS_LINUX_PROT_NONE,
                                          writable, executable))
                return -LINUX_VM_EFAULT;
        }
        region->protection = (uint32_t)protection;
    }
    return 0;
}

uint64_t nexus_linux_vm_brk(uint64_t requested_break) {
    struct linux_vm_process *context = current_context();
    if (context == NULL) return 0U;
    if (requested_break == 0U) return context->current_break;
    if (requested_break < context->heap_start ||
        requested_break - context->heap_start >
            LINUX_VM_HEAP_MAX_BYTES)
        return context->current_break;

    uint64_t old_page_end = 0U;
    uint64_t new_page_end = 0U;
    if (!round_up_page(context->current_break, &old_page_end) ||
        !round_up_page(requested_break, &new_page_end))
        return context->current_break;
    const uint64_t page_delta =
        new_page_end > old_page_end
            ? (new_page_end - old_page_end) / LINUX_VM_PAGE_SIZE
            : (old_page_end - new_page_end) / LINUX_VM_PAGE_SIZE;
    if (new_page_end > old_page_end &&
        page_delta > LINUX_VM_MAX_PAGES - context->mapped_pages)
        return context->current_break;

    if (new_page_end > old_page_end) {
        uint64_t page = old_page_end;
        while (page < new_page_end) {
            if (paging_user_page_is_mapped(context->address_space, page) ||
                !allocate_and_map_page(context, page,
                                       NEXUS_LINUX_PROT_READ |
                                       NEXUS_LINUX_PROT_WRITE)) {
                while (page > old_page_end) {
                    page -= LINUX_VM_PAGE_SIZE;
                    (void)paging_unmap_user_page(context->address_space,
                                                 page);
                    if (context->mapped_pages != 0U)
                        --context->mapped_pages;
                }
                return context->current_break;
            }
            page += LINUX_VM_PAGE_SIZE;
        }
    } else if (new_page_end < old_page_end) {
        for (uint64_t page = new_page_end; page < old_page_end;
             page += LINUX_VM_PAGE_SIZE) {
            if (!paging_user_page_is_mapped(context->address_space, page))
                return context->current_break;
        }
        for (uint64_t page = new_page_end; page < old_page_end;
             page += LINUX_VM_PAGE_SIZE) {
            if (!paging_unmap_user_page(context->address_space, page))
                return context->current_break;
            if (context->mapped_pages != 0U) --context->mapped_pages;
        }
    }

    context->current_break = requested_break;
    return context->current_break;
}
