/* Mm / Ex - memory manager: physical pages and the kernel pool. */
#ifndef MM_H
#define MM_H

#include "types.h"

struct limine_memmap_response;

typedef struct MM_STATS {
    uint64_t total_pages;        /* usable RAM tracked by the page allocator */
    uint64_t free_pages;
    uint64_t pool_bytes;         /* size of the kernel pool region */
    uint64_t pool_used;          /* bytes handed out */
    uint64_t pool_allocs;        /* live allocations */
    uint64_t highest_phys;
} MM_STATS;

extern uint64_t MmHhdmOffset;

#define MmPhysToVirt(p) ((void *)((uint64_t)(p) + MmHhdmOffset))
#define MmVirtToPhys(v) ((uint64_t)(v) - MmHhdmOffset)

void     MmInitialize(const struct limine_memmap_response *map, uint64_t hhdm);
uint64_t MmAllocPages(size_t count);              /* physical address or 0 */
void     MmFreePages(uint64_t phys, size_t count);
void     MmGetStats(MM_STATS *out);

void *ExAllocatePool(size_t size);
void *ExAllocateZeroPool(size_t size);
void  ExFreePool(void *p);

#endif
