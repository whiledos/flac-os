/*
 * Mm: physical page allocator (bitmap) and the kernel pool (first-fit heap).
 * Physical memory is reached through the bootloader's higher-half direct map.
 */
#include "mm.h"
#include "ke.h"
#include "rtl.h"
#include "limine.h"

uint64_t MmHhdmOffset;

static uint8_t *Bitmap;
static uint64_t MaxPfn;
static uint64_t TotalPages, FreePages, Hint;
static uint64_t HighestPhys;

#define BM_TEST(p) (Bitmap[(p) >> 3] & (1u << ((p) & 7)))
#define BM_SET(p)  (Bitmap[(p) >> 3] |= (uint8_t)(1u << ((p) & 7)))
#define BM_CLR(p)  (Bitmap[(p) >> 3] &= (uint8_t)~(1u << ((p) & 7)))

static void FreeRange(uint64_t base, uint64_t len)
{
    uint64_t first = ALIGN_UP(base, PAGE_SIZE) / PAGE_SIZE;
    uint64_t last  = ALIGN_DOWN(base + len, PAGE_SIZE) / PAGE_SIZE;
    for (uint64_t p = first; p < last; p++) {
        if (p < 256) continue;                 /* keep the first MiB untouched */
        if (BM_TEST(p)) { BM_CLR(p); FreePages++; TotalPages++; }
    }
}

/* ---- pool --------------------------------------------------------------- */

typedef struct HEAP_BLOCK {
    size_t              size;      /* payload bytes */
    uint32_t            used;
    uint32_t            magic;
    struct HEAP_BLOCK  *next;
    uint64_t            pad;
} HEAP_BLOCK;                       /* 32 bytes: keeps payloads 16-aligned */

#define BLOCK_MAGIC 0x504F4F4Cu

static HEAP_BLOCK *HeapHead;
static uint64_t PoolBytes, PoolUsed, PoolAllocs;

static void PoolInit(uint64_t free_pages_now)
{
    uint64_t pages = free_pages_now / 4;
    if (pages > 16384) pages = 16384;          /* cap at 64 MiB */
    if (pages < 1024)  pages = 1024;
    uint64_t phys = 0;
    while (pages >= 256 && !(phys = MmAllocPages(pages))) pages /= 2;
    if (!phys) KeBugCheck(BC_OUT_OF_MEMORY, "cannot create kernel pool", 0);

    HeapHead = MmPhysToVirt(phys);
    HeapHead->size = pages * PAGE_SIZE - sizeof(HEAP_BLOCK);
    HeapHead->used = 0;
    HeapHead->magic = BLOCK_MAGIC;
    HeapHead->next = 0;
    PoolBytes = pages * PAGE_SIZE;
}

void *ExAllocatePool(size_t size)
{
    size = ALIGN_UP(size ? size : 1, 16);
    for (HEAP_BLOCK *b = HeapHead; b; b = b->next) {
        if (b->used || b->size < size) continue;
        if (b->size >= size + sizeof(HEAP_BLOCK) + 16) {
            HEAP_BLOCK *n = (HEAP_BLOCK *)((uint8_t *)(b + 1) + size);
            n->size = b->size - size - sizeof(HEAP_BLOCK);
            n->used = 0;
            n->magic = BLOCK_MAGIC;
            n->next = b->next;
            b->next = n;
            b->size = size;
        }
        b->used = 1;
        PoolUsed += b->size;
        PoolAllocs++;
        return b + 1;
    }
    return 0;
}

void *ExAllocateZeroPool(size_t size)
{
    void *p = ExAllocatePool(size);
    if (p) memset(p, 0, size);
    return p;
}

void ExFreePool(void *p)
{
    if (!p) return;
    HEAP_BLOCK *b = (HEAP_BLOCK *)p - 1;
    if (b->magic != BLOCK_MAGIC || !b->used)
        KeBugCheck(BC_KERNEL_PANIC, "ExFreePool: corrupt or double free", 0);
    b->used = 0;
    PoolUsed -= b->size;
    PoolAllocs--;

    for (HEAP_BLOCK *c = HeapHead; c; c = c->next) {
        while (!c->used && c->next && !c->next->used) {
            c->size += sizeof(HEAP_BLOCK) + c->next->size;
            c->next = c->next->next;
        }
    }
}

/* ---- physical pages ------------------------------------------------------ */

uint64_t MmAllocPages(size_t count)
{
    if (!count) return 0;
    uint64_t run = 0, start = 0;
    for (uint64_t pass = 0; pass < 2; pass++) {
        uint64_t from = pass ? 256 : (Hint < 256 ? 256 : Hint);
        run = 0;
        for (uint64_t p = from; p < MaxPfn; p++) {
            if (BM_TEST(p)) { run = 0; continue; }
            if (!run) start = p;
            if (++run == count) {
                for (uint64_t i = start; i < start + count; i++) BM_SET(i);
                FreePages -= count;
                Hint = start + count;
                return start * PAGE_SIZE;
            }
        }
    }
    return 0;
}

void MmFreePages(uint64_t phys, size_t count)
{
    uint64_t pfn = phys / PAGE_SIZE;
    for (size_t i = 0; i < count; i++) {
        if (pfn + i < MaxPfn && BM_TEST(pfn + i)) { BM_CLR(pfn + i); FreePages++; }
    }
    if (pfn < Hint) Hint = pfn;
}

void MmGetStats(MM_STATS *s)
{
    s->total_pages  = TotalPages;
    s->free_pages   = FreePages;
    s->pool_bytes   = PoolBytes;
    s->pool_used    = PoolUsed;
    s->pool_allocs  = PoolAllocs;
    s->highest_phys = HighestPhys;
}

void MmInitialize(const struct limine_memmap_response *map, uint64_t hhdm)
{
    MmHhdmOffset = hhdm;

    for (uint64_t i = 0; i < map->entry_count; i++) {
        const struct limine_memmap_entry *e = map->entries[i];
        if (e->type != LIMINE_MEMMAP_USABLE) continue;
        if (e->base + e->length > HighestPhys) HighestPhys = e->base + e->length;
    }
    MaxPfn = HighestPhys / PAGE_SIZE;

    uint64_t bm_bytes = ALIGN_UP((MaxPfn + 7) / 8, PAGE_SIZE);
    for (uint64_t i = 0; i < map->entry_count && !Bitmap; i++) {
        const struct limine_memmap_entry *e = map->entries[i];
        if (e->type == LIMINE_MEMMAP_USABLE && e->base >= 0x100000 && e->length >= bm_bytes)
            Bitmap = MmPhysToVirt(e->base);
    }
    if (!Bitmap) KeBugCheck(BC_OUT_OF_MEMORY, "no room for the page bitmap", 0);
    uint64_t bm_phys = MmVirtToPhys(Bitmap);

    memset(Bitmap, 0xFF, bm_bytes);
    for (uint64_t i = 0; i < map->entry_count; i++) {
        const struct limine_memmap_entry *e = map->entries[i];
        if (e->type == LIMINE_MEMMAP_USABLE) FreeRange(e->base, e->length);
    }
    for (uint64_t p = bm_phys / PAGE_SIZE; p < (bm_phys + bm_bytes) / PAGE_SIZE; p++)
        if (!BM_TEST(p)) { BM_SET(p); FreePages--; TotalPages--; }

    Hint = 256;
    PoolInit(FreePages);
}
