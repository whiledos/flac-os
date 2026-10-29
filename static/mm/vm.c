/*
 * Mm: virtual memory. Each process gets its own PML4. The upper half (kernel
 * image, higher-half direct map, framebuffer) is shared with the boot page
 * tables; the lower half holds the user image, heap, stacks and mappings.
 */
#include "proc.h"
#include "mm.h"
#include "rtl.h"

#define ADDR_MASK 0x000FFFFFFFFFF000ULL

static uint64_t *Tbl(uint64_t phys) { return MmPhysToVirt(phys); }

static uint64_t NewTable(void)
{
    uint64_t p = MmAllocPages(1);
    if (p) memset(MmPhysToVirt(p), 0, PAGE_SIZE);
    return p;
}

uint64_t VmCreateSpace(uint64_t **virt_out)
{
    uint64_t p = NewTable();
    if (!p) return 0;
    uint64_t *v = Tbl(p), *k = Tbl(KeKernelCr3 & ADDR_MASK);
    for (int i = 256; i < 512; i++) v[i] = k[i];
    *virt_out = v;
    return p;
}

bool VmMap(uint64_t *pml4, uint64_t va, uint64_t phys, uint64_t flags)
{
    uint64_t *t = pml4;
    for (int level = 3; level > 0; level--) {
        int idx = (int)((va >> (12 + 9 * level)) & 511);
        if (!(t[idx] & 1)) {
            uint64_t np = NewTable();
            if (!np) return false;
            t[idx] = np | 7;                        /* present, writable, user */
        }
        t = Tbl(t[idx] & ADDR_MASK);
    }
    t[(va >> 12) & 511] = (phys & ADDR_MASK) | flags | 1;
    __asm__ volatile("invlpg (%0)" : : "r"(va) : "memory");
    return true;
}

bool VmMapAnon(uint64_t *pml4, uint64_t va, size_t pages, uint64_t flags)
{
    for (size_t i = 0; i < pages; i++) {
        uint64_t p = MmAllocPages(1);
        if (!p) return false;
        memset(MmPhysToVirt(p), 0, PAGE_SIZE);
        if (!VmMap(pml4, va + i * PAGE_SIZE, p, flags | VM_USER)) return false;
    }
    return true;
}

/* Maps device memory (uncached) into the kernel half. Limine's direct map covers RAM only, so MMIO BARs
 * get their own PML4 slot; call this before the first process exists so every address space inherits it. */
void *MmMapMmio(uint64_t phys, size_t bytes)
{
    static uint64_t Next = 0xFFFFFA0000000000ULL;
    uint64_t off = phys & (PAGE_SIZE - 1), base = phys - off;
    size_t pages = (bytes + off + PAGE_SIZE - 1) / PAGE_SIZE;
    uint64_t va = Next;
    uint64_t *k = Tbl(KeKernelCr3 & ADDR_MASK);
    for (size_t i = 0; i < pages; i++)
        if (!VmMap(k, va + i * PAGE_SIZE, base + i * PAGE_SIZE, VM_WRITE | 0x18ULL | VM_NOEXEC)) return 0;   /* PCD | PWT */
    Next += pages * PAGE_SIZE;
    return (void *)(va + off);
}

uint64_t VmTranslate(uint64_t *pml4, uint64_t va)
{
    uint64_t *t = pml4;
    for (int level = 3; level > 0; level--) {
        uint64_t e = t[(va >> (12 + 9 * level)) & 511];
        if (!(e & 1)) return 0;
        t = Tbl(e & ADDR_MASK);
    }
    uint64_t e = t[(va >> 12) & 511];
    if (!(e & 1)) return 0;
    return (e & ADDR_MASK) | (va & 0xFFF);
}

static void FreeTable(uint64_t *t, int level)
{
    for (int i = 0; i < 512; i++) {
        uint64_t e = t[i];
        if (!(e & 1)) continue;
        if (level == 1) {
            if (!(e & VM_SHARED)) MmFreePages(e & ADDR_MASK, 1);
        } else {
            FreeTable(Tbl(e & ADDR_MASK), level - 1);
            MmFreePages(e & ADDR_MASK, 1);
        }
    }
}

void VmDestroySpace(uint64_t *pml4, uint64_t pml4_phys)
{
    for (int i = 0; i < 256; i++) {
        uint64_t e = pml4[i];
        if (!(e & 1)) continue;
        FreeTable(Tbl(e & ADDR_MASK), 3);
        MmFreePages(e & ADDR_MASK, 1);
    }
    MmFreePages(pml4_phys, 1);
}

/* level 4 = PML4 (user half only), 3 = PDPT, 2 = PD, 1 = PT (leaf pages are copied unless VM_SHARED). */
static bool CloneTable(uint64_t *s, uint64_t *d, int level)
{
    for (int i = 0; i < (level == 4 ? 256 : 512); i++) {
        uint64_t e = s[i];
        if (!(e & 1)) continue;
        if (level == 1) {
            if (e & VM_SHARED) { d[i] = e; continue; }
            uint64_t np = MmAllocPages(1);
            if (!np) return false;
            memcpy(MmPhysToVirt(np), MmPhysToVirt(e & ADDR_MASK), PAGE_SIZE);
            d[i] = (e & ~ADDR_MASK) | np;
        } else {
            uint64_t nt = NewTable();
            if (!nt) return false;
            d[i] = (e & ~ADDR_MASK) | nt;
            if (!CloneTable(Tbl(e & ADDR_MASK), Tbl(nt), level - 1)) return false;
        }
    }
    return true;
}

uint64_t VmCloneSpace(uint64_t *src, uint64_t **virt_out)
{
    uint64_t phys = VmCreateSpace(virt_out);
    if (!phys) return 0;
    if (!CloneTable(src, *virt_out, 4)) {
        VmDestroySpace(*virt_out, phys);
        return 0;
    }
    return phys;
}

void VmUnmap(uint64_t *pml4, uint64_t va, size_t pages)
{
    for (size_t i = 0; i < pages; i++, va += PAGE_SIZE) {
        uint64_t *t = pml4;
        bool present = true;
        for (int level = 3; level > 0; level--) {
            uint64_t e = t[(va >> (12 + 9 * level)) & 511];
            if (!(e & 1)) { present = false; break; }
            t = Tbl(e & ADDR_MASK);
        }
        if (!present) continue;
        uint64_t *pte = &t[(va >> 12) & 511];
        if (!(*pte & 1)) continue;
        if (!(*pte & VM_SHARED)) MmFreePages(*pte & ADDR_MASK, 1);
        *pte = 0;
        __asm__ volatile("invlpg (%0)" : : "r"(va) : "memory");
    }
}

bool VmCopyToUser(PROCESS *p, uint64_t va, const void *src, size_t n)
{
    if (va + n < va || va + n > USER_LIMIT) return false;
    const uint8_t *s = src;
    while (n) {
        uint64_t phys = VmTranslate(p->pml4, va);
        if (!phys) return false;
        size_t c = PAGE_SIZE - (va & 0xFFF);
        if (c > n) c = n;
        memcpy(MmPhysToVirt(phys), s, c);
        va += c; s += c; n -= c;
    }
    return true;
}

bool VmCopyFromUser(PROCESS *p, void *dst, uint64_t va, size_t n)
{
    if (va + n < va || va + n > USER_LIMIT) return false;
    uint8_t *d = dst;
    while (n) {
        uint64_t phys = VmTranslate(p->pml4, va);
        if (!phys) return false;
        size_t c = PAGE_SIZE - (va & 0xFFF);
        if (c > n) c = n;
        memcpy(d, MmPhysToVirt(phys), c);
        va += c; d += c; n -= c;
    }
    return true;
}

bool VmUserStrcpy(PROCESS *p, char *dst, uint64_t va, size_t cap)
{
    for (size_t i = 0; i < cap; i++) {
        char c;
        if (!VmCopyFromUser(p, &c, va + i, 1)) return false;
        dst[i] = c;
        if (!c) return true;
    }
    dst[cap - 1] = 0;
    return false;
}

bool VmHandlePageFault(uint64_t addr, uint64_t error, bool from_user)
{
    (void)addr; (void)error; (void)from_user;
    return false;                       /* no demand paging yet: faults are fatal */
}
