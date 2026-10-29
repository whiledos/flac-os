/* Ps: ELF64 loader for static, non-PIE x86-64 executables (Vivid programs and, by OSABI, Linux programs). */
#include "proc.h"
#include "ke.h"
#include "mm.h"
#include "rtl.h"

typedef struct __attribute__((packed)) {
    uint8_t  ident[16];
    uint16_t type, machine;
    uint32_t version;
    uint64_t entry, phoff, shoff;
    uint32_t flags;
    uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
} ELF_EHDR;

typedef struct __attribute__((packed)) {
    uint32_t type, flags;
    uint64_t offset, vaddr, paddr, filesz, memsz, align;
} ELF_PHDR;

#define PT_LOAD 1
#define PT_INTERP 3
#define PT_PHDR 6
#define PF_W    2

STATUS ElfLoad(PROCESS *p, const char *path)
{
    FILE_INFO fi;
    STATUS st = VfsStat(path, &fi);
    if (!ST_SUCCESS(st)) return st;
    if ((fi.attr & FA_DIRECTORY) || fi.size < sizeof(ELF_EHDR) || fi.size > (8u << 20)) return ST_INVALID;

    uint8_t *img = ExAllocatePool((size_t)fi.size);
    if (!img) return ST_NO_MEMORY;
    size_t have = 0;
    while (have < fi.size) {
        size_t got = 0;
        st = VfsRead(path, have, img + have, (size_t)fi.size - have, &got);
        if (!ST_SUCCESS(st)) { ExFreePool(img); return st; }
        if (!got) break;
        have += got;
    }

    ELF_EHDR *eh = (ELF_EHDR *)img;
    st = ST_INVALID;
    if (have < fi.size || memcmp(eh->ident, "\x7f" "ELF", 4) || eh->ident[4] != 2 || eh->machine != 62 || (eh->type != 2 && eh->type != 3) ||
        eh->phentsize != sizeof(ELF_PHDR) || eh->phoff + (uint64_t)eh->phnum * sizeof(ELF_PHDR) > fi.size)
        goto out;

    /* static PIE (ET_DYN) is loaded at a fixed base and relocates itself; a dynamic interpreter is not supported */
    uint64_t bias = eh->type == 3 ? USER_IMAGE_BASE : 0;
    for (int i = 0; i < eh->phnum; i++)
        if (((ELF_PHDR *)(img + eh->phoff) + i)->type == PT_INTERP) goto out;

    p->linux_abi = eh->ident[7] != ELFOSABI_VIVID;
    p->phnum = eh->phnum;
    p->phent = eh->phentsize;
    p->phdr_va = 0;
    for (int i = 0; i < eh->phnum; i++) {
        ELF_PHDR *ph = (ELF_PHDR *)(img + eh->phoff) + i;
        if (ph->type == PT_PHDR) p->phdr_va = ph->vaddr + bias;
        else if (ph->type == PT_LOAD && ph->offset == 0 && !p->phdr_va) p->phdr_va = ph->vaddr + bias + eh->phoff;
    }
    for (int i = 0; i < eh->phnum; i++) {
        ELF_PHDR *ph = (ELF_PHDR *)(img + eh->phoff) + i;
        if (ph->type != PT_LOAD || !ph->memsz) continue;
        uint64_t va0 = ph->vaddr + bias;
        if (va0 < USER_IMAGE_BASE || va0 + ph->memsz > USER_HEAP_BASE ||
            ph->offset + ph->filesz > fi.size || ph->filesz > ph->memsz)
            goto out;

        uint64_t first = va0 & ~0xFFFULL, last = (va0 + ph->memsz + 0xFFF) & ~0xFFFULL;
        for (uint64_t va = first; va < last; va += PAGE_SIZE) {
            if (VmTranslate(p->pml4, va)) continue;           /* page shared by two segments */
            if (!VmMapAnon(p->pml4, va, 1, VM_WRITE)) { st = ST_NO_MEMORY; goto out; }
        }
        if (!VmCopyToUser(p, va0, img + ph->offset, (size_t)ph->filesz)) goto out;
    }
    p->entry = eh->entry + bias;
    p->brk = p->brk_end = USER_HEAP_BASE;
    st = ST_OK;
out:
    ExFreePool(img);
    return st;
}
