#ifndef NEXUS_PAGING_H
#define NEXUS_PAGING_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

bool paging_map_mmio_page(uint64_t physical_address,
                          volatile uint32_t **virtual_address);
/*
 * Map one transient MMIO page into a single scratch slot. The returned
 * pointer is valid only until the next temporary mapping call; callers must
 * complete all accesses before mapping another physical page.
 */
bool paging_map_mmio_page_temporary(
    uint64_t physical_address, volatile uint32_t **virtual_address);
bool paging_enable_nx(void);
/* Ensure the kernel's zero-initialized image range has valid mappings. */
bool paging_map_kernel_bss(uint64_t virtual_base, uint64_t physical_base,
                          uint64_t bss_start, uint64_t bss_end);
bool paging_kernel_mapping_present(uint64_t virtual_address);
/* Re-apply the kernel BSS mapping to the currently active CR3. */
bool paging_refresh_kernel_bss(void);
/* Reserve every page-table frame reachable from the active CR3. */
bool paging_reserve_boot_page_tables(void);
bool paging_nx_enabled(void);
bool paging_create_user_address_space(uint64_t *root_physical);
bool paging_destroy_user_address_space(uint64_t root_physical);
bool paging_user_address_space_selftest(void);
bool paging_map_user_page(uint64_t root_physical, uint64_t virtual_address,
                          uint64_t page_physical, bool writable, bool executable);
bool paging_copy_from_user(void *destination, uint64_t source, size_t length);
bool paging_user_range_writable(uint64_t destination, size_t length);
bool paging_copy_to_user(uint64_t destination, const void *source, size_t length);
bool paging_copy_to_address_space(uint64_t root_physical, uint64_t destination,
                                  const void *source, size_t length);
bool paging_copy_from_address_space(uint64_t root_physical, void *destination,
                                    uint64_t source, size_t length);

#endif
