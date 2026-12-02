#include "linux_vm.h"

#include "memory.h"
#include "paging.h"

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define TEST_PAGE_COUNT 256U
#define TEST_MAP_COUNT 256U
#define TEST_PHYS_BASE 0x00100000ULL
#define TEST_PAGE_SIZE 4096ULL

static uint8_t test_pages[TEST_PAGE_COUNT][TEST_PAGE_SIZE];
static bool test_page_allocated[TEST_PAGE_COUNT];
static uint32_t current_pid = 17U;

struct test_mapping {
    uint64_t root;
    uint64_t virtual_address;
    uint64_t physical_address;
    bool user_accessible;
    bool writable;
    bool executable;
    bool active;
};
static struct test_mapping test_mappings[TEST_MAP_COUNT];

static int page_index(uint64_t physical) {
    if (physical < TEST_PHYS_BASE) return -1;
    const uint64_t offset = physical - TEST_PHYS_BASE;
    if ((offset & (TEST_PAGE_SIZE - 1U)) != 0U) return -1;
    const uint64_t index = offset / TEST_PAGE_SIZE;
    return index < TEST_PAGE_COUNT ? (int)index : -1;
}

bool memory_alloc_page(uint64_t *physical) {
    if (physical == NULL) return false;
    for (uint32_t i = 0U; i < TEST_PAGE_COUNT; ++i) {
        if (!test_page_allocated[i]) {
            test_page_allocated[i] = true;
            memset(test_pages[i], 0xA5, sizeof(test_pages[i]));
            *physical = TEST_PHYS_BASE + (uint64_t)i * TEST_PAGE_SIZE;
            return true;
        }
    }
    return false;
}

bool memory_free_page(uint64_t physical) {
    const int index = page_index(physical);
    if (index < 0 || !test_page_allocated[index]) return false;
    test_page_allocated[index] = false;
    memset(test_pages[index], 0, sizeof(test_pages[index]));
    return true;
}

bool memory_page_is_allocated(uint64_t physical) {
    const int index = page_index(physical);
    return index >= 0 && test_page_allocated[index];
}

void *memory_phys_to_virt(uint64_t physical) {
    const int index = page_index(physical & ~(TEST_PAGE_SIZE - 1U));
    if (index < 0 || !test_page_allocated[index]) return NULL;
    return test_pages[index] + (size_t)(physical & (TEST_PAGE_SIZE - 1U));
}

uint32_t process_current_pid(void) { return current_pid; }

bool paging_user_page_is_mapped(uint64_t root, uint64_t address) {
    for (size_t i = 0U; i < TEST_MAP_COUNT; ++i) {
        if (test_mappings[i].active && test_mappings[i].root == root &&
            test_mappings[i].virtual_address == address)
            return true;
    }
    return false;
}

bool paging_map_user_page(uint64_t root, uint64_t address,
                          uint64_t physical, bool writable, bool executable) {
    if (!memory_page_is_allocated(root) ||
        !memory_page_is_allocated(physical) ||
        (address & (TEST_PAGE_SIZE - 1U)) != 0U ||
        (writable && executable) ||
        paging_user_page_is_mapped(root, address))
        return false;
    for (size_t i = 0U; i < TEST_MAP_COUNT; ++i) {
        if (!test_mappings[i].active) {
            test_mappings[i] = (struct test_mapping){
                .root = root,
                .virtual_address = address,
                .physical_address = physical,
                .user_accessible = true,
                .writable = writable,
                .executable = executable,
                .active = true
            };
            return true;
        }
    }
    return false;
}

bool paging_unmap_user_page(uint64_t root, uint64_t address) {
    for (size_t i = 0U; i < TEST_MAP_COUNT; ++i) {
        struct test_mapping *mapping = &test_mappings[i];
        if (mapping->active && mapping->root == root &&
            mapping->virtual_address == address) {
            const uint64_t physical = mapping->physical_address;
            mapping->active = false;
            return memory_free_page(physical);
        }
    }
    return false;
}

bool paging_protect_user_page(uint64_t root, uint64_t address,
                              bool user_accessible, bool writable,
                              bool executable) {
    if (writable && executable) return false;
    for (size_t i = 0U; i < TEST_MAP_COUNT; ++i) {
        struct test_mapping *mapping = &test_mappings[i];
        if (mapping->active && mapping->root == root &&
            mapping->virtual_address == address) {
            mapping->user_accessible = user_accessible;
            mapping->writable = writable;
            mapping->executable = executable;
            return true;
        }
    }
    return false;
}

static struct test_mapping *find_mapping(uint64_t root, uint64_t address) {
    for (size_t i = 0U; i < TEST_MAP_COUNT; ++i) {
        if (test_mappings[i].active && test_mappings[i].root == root &&
            test_mappings[i].virtual_address == address)
            return &test_mappings[i];
    }
    return NULL;
}

static void test_mmap_protection_and_unmap(void) {
    uint64_t root = 0U;
    assert(memory_alloc_page(&root));
    assert(nexus_linux_vm_process_init(17U, root, 0x00402000ULL));

    const uint64_t flags =
        NEXUS_LINUX_MAP_PRIVATE | NEXUS_LINUX_MAP_ANONYMOUS;
    const int64_t result = nexus_linux_vm_mmap(
        0U, 3U * TEST_PAGE_SIZE,
        NEXUS_LINUX_PROT_READ | NEXUS_LINUX_PROT_WRITE,
        flags, UINT64_MAX, 0U);
    assert(result >= 0);
    const uint64_t base = (uint64_t)result;
    assert(base == 0x0000001000000000ULL);

    for (uint64_t offset = 0U; offset < 3U * TEST_PAGE_SIZE;
         offset += TEST_PAGE_SIZE) {
        struct test_mapping *mapping = find_mapping(root, base + offset);
        assert(mapping != NULL && mapping->writable && !mapping->executable);
        const int index = page_index(mapping->physical_address);
        assert(index >= 0);
        for (size_t i = 0U; i < (size_t)TEST_PAGE_SIZE; ++i)
            assert(test_pages[index][i] == 0U);
    }

    /* Change protection on only the middle page, preserving neighboring RW. */
    assert(nexus_linux_vm_mprotect(
        base + TEST_PAGE_SIZE, TEST_PAGE_SIZE,
        NEXUS_LINUX_PROT_READ) == 0);
    assert(find_mapping(root, base)->writable);
    assert(find_mapping(root, base + TEST_PAGE_SIZE)->user_accessible);
    assert(!find_mapping(root, base + TEST_PAGE_SIZE)->writable);
    assert(find_mapping(root, base + 2U * TEST_PAGE_SIZE)->writable);

    /* Unmap a subrange; the VMA splits and both outer pages remain valid. */
    assert(nexus_linux_vm_munmap(base + TEST_PAGE_SIZE, TEST_PAGE_SIZE) == 0);
    assert(find_mapping(root, base) != NULL);
    assert(find_mapping(root, base + TEST_PAGE_SIZE) == NULL);
    assert(find_mapping(root, base + 2U * TEST_PAGE_SIZE) != NULL);

    /* A Linux munmap over a hole is allowed; both remaining pages are freed. */
    assert(nexus_linux_vm_munmap(base, 3U * TEST_PAGE_SIZE) == 0);
    assert(find_mapping(root, base) == NULL);
    assert(find_mapping(root, base + 2U * TEST_PAGE_SIZE) == NULL);

    /* PROT_NONE must deny user access but retain the mapping for mprotect. */
    const int64_t none_result = nexus_linux_vm_mmap(
        0U, TEST_PAGE_SIZE, NEXUS_LINUX_PROT_NONE,
        flags, UINT64_MAX, 0U);
    assert(none_result >= 0);
    struct test_mapping *none_mapping =
        find_mapping(root, (uint64_t)none_result);
    assert(none_mapping != NULL && !none_mapping->user_accessible);
    assert(nexus_linux_vm_mprotect((uint64_t)none_result, TEST_PAGE_SIZE,
                                   NEXUS_LINUX_PROT_READ) == 0);
    assert(none_mapping->user_accessible);
    assert(nexus_linux_vm_munmap((uint64_t)none_result,
                                 TEST_PAGE_SIZE) == 0);

    /* W+X is rejected and file-backed maps are not falsely supported. */
    assert(nexus_linux_vm_mmap(0U, TEST_PAGE_SIZE,
        NEXUS_LINUX_PROT_WRITE | NEXUS_LINUX_PROT_EXEC,
        flags, UINT64_MAX, 0U) == -22);
    assert(nexus_linux_vm_mmap(0U, TEST_PAGE_SIZE,
        NEXUS_LINUX_PROT_READ, flags, 3U, 0U) == -9);
    assert(nexus_linux_vm_mmap(0U, TEST_PAGE_SIZE,
        NEXUS_LINUX_PROT_READ, flags | 0x10U, UINT64_MAX, 0U) == -22);

    nexus_linux_vm_process_remove(17U);
    assert(nexus_linux_vm_brk(0U) == 0U);
    assert(nexus_linux_vm_mmap(0U, TEST_PAGE_SIZE,
        NEXUS_LINUX_PROT_READ, flags, UINT64_MAX, 0U) == -14);
    assert(memory_free_page(root));
}

static void test_brk_growth_and_shrink(void) {
    uint64_t root = 0U;
    assert(memory_alloc_page(&root));
    assert(nexus_linux_vm_process_init(17U, root, 0x00402000ULL));

    assert(nexus_linux_vm_brk(0U) == 0x00402000ULL);
    assert(nexus_linux_vm_brk(0x00405000ULL) == 0x00405000ULL);
    for (uint64_t page = 0x00402000ULL; page < 0x00405000ULL;
         page += TEST_PAGE_SIZE) {
        struct test_mapping *mapping = find_mapping(root, page);
        assert(mapping != NULL && mapping->writable && !mapping->executable);
    }

    assert(nexus_linux_vm_brk(0x00403000ULL) == 0x00403000ULL);
    assert(find_mapping(root, 0x00402000ULL) != NULL);
    assert(find_mapping(root, 0x00403000ULL) == NULL);
    assert(find_mapping(root, 0x00404000ULL) == NULL);

    /* Out-of-range brk requests report the old break, as Linux does. */
    assert(nexus_linux_vm_brk(0x00403000ULL + 128ULL * 1024ULL * 1024ULL)
           == 0x00403000ULL);

    nexus_linux_vm_process_remove(17U);
    /* Process teardown owns the root and all residual address-space pages. */
    assert(paging_unmap_user_page(root, 0x00402000ULL));
    assert(memory_free_page(root));
}

int main(void) {
    test_mmap_protection_and_unmap();
    test_brk_growth_and_shrink();
    puts("NEXUS LINUX VM MAPPING TESTS PASSED");
    return 0;
}
