/* User runtime: start-up, printf, a bump allocator over mmap. */
#include "ustatic.h"

int printf(const char *fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = RtlVFormat(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n >= (int)sizeof(buf)) n = sizeof(buf) - 1;
    u_write(1, buf, (size_t)n);
    return n;
}

/* ---- allocator: size-prefixed blocks from 1 MiB arenas, free lists by exact size class ---- */

#define ARENA (1u << 20)
static uint8_t *Arena;
static size_t ArenaLeft;

typedef struct HDR { size_t size; struct HDR *next; } HDR;
static HDR *FreeList;

void *malloc(size_t n)
{
    n = (n + 15) & ~(size_t)15;
    if (!n) n = 16;
    for (HDR **pp = &FreeList; *pp; pp = &(*pp)->next) {
        if ((*pp)->size >= n && (*pp)->size <= n * 2) {
            HDR *h = *pp;
            *pp = h->next;
            return h + 1;
        }
    }
    size_t need = n + sizeof(HDR);
    if (need > ArenaLeft) {
        size_t chunk = need > ARENA ? (need + 4095) & ~(size_t)4095 : ARENA;
        uint8_t *a = u_mmap(chunk);
        if (!a) return 0;
        Arena = a;
        ArenaLeft = chunk;
    }
    HDR *h = (HDR *)Arena;
    h->size = n;
    Arena += need;
    ArenaLeft -= need;
    return h + 1;
}

void free(void *p)
{
    if (!p) return;
    HDR *h = (HDR *)p - 1;
    h->next = FreeList;
    FreeList = h;
}

void *calloc(size_t n, size_t m)
{
    void *p = malloc(n * m);
    if (p) memset(p, 0, n * m);
    return p;
}

void *realloc(void *p, size_t n)
{
    if (!p) return malloc(n);
    HDR *h = (HDR *)p - 1;
    if (h->size >= n) return p;
    void *q = malloc(n);
    if (q) { memcpy(q, p, h->size); free(p); }
    return q;
}

void u_start(const char *args)
{
    u_exit(main(args));
}
