#ifndef NEXUS_MEMORY_H
#define NEXUS_MEMORY_H

#include <stdbool.h>
#include <stdint.h>
#include <limine.h>

#define NEXUS_PAGE_SIZE 4096ULL

struct memory_allocator_stats {
    uint64_t total_bytes;
    uint64_t free_bytes;
    uint64_t used_bytes;
    uint64_t largest_unallocated_extent_bytes;
    uint64_t allocation_requests;
    uint64_t allocation_failures;
    uint64_t pages_allocated_total;
    uint64_t free_requests;
    uint64_t free_failures;
    uint64_t pages_freed_total;
    uint64_t free_list_pages;
    uint64_t region_count;
    uint64_t dma_total_bytes;
    uint64_t dma_free_bytes;
    uint64_t dma32_total_bytes;
    uint64_t dma32_free_bytes;
    uint64_t normal_total_bytes;
    uint64_t normal_free_bytes;
};

/* Initialize once on the bootstrap CPU before releasing application CPUs. */
bool memory_init(const struct limine_memmap_response *map,
                 const struct limine_hhdm_response *hhdm);
/* Pin frames before the first allocation when boot firmware/kernel owns them. */
bool memory_reserve_page(uint64_t physical_address);
/* Reserve every page intersecting a possibly unaligned physical byte range. */
bool memory_reserve_range(uint64_t physical_address, uint64_t length);
/* Allocation, reclamation, queries and accounting are SMP/IRQ safe. */
bool memory_alloc_page(uint64_t *physical_address);
bool memory_free_page(uint64_t physical_address);
/* True only for a live page currently owned by the physical-page allocator. */
bool memory_page_is_allocated(uint64_t physical_address);
/* True when an allocator-managed page is pinned against allocation/reuse. */
bool memory_page_is_reserved(uint64_t physical_address);
bool memory_allocator_selftest(void);
/* Verify normalized regions, free-list ownership, and byte accounting. */
bool memory_allocator_validate(void);
/* Allocate one page wholly below max_address_exclusive for DMA buffers. */
bool memory_alloc_dma_page(uint64_t max_address_exclusive,
                           uint64_t *physical_address);
/* Allocate/free one physically contiguous run for framebuffer DMA backing. */
bool memory_alloc_contiguous_pages(uint64_t page_count,
                                   uint64_t max_address_exclusive,
                                   uint64_t *physical_address);
bool memory_free_contiguous_pages(uint64_t physical_address,
                                  uint64_t page_count);
void *memory_phys_to_virt(uint64_t physical_address);
uint64_t memory_total_bytes(void);
uint64_t memory_free_bytes(void);
bool memory_get_allocator_stats(struct memory_allocator_stats *stats);

#endif
