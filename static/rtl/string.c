#include "rtl.h"

/* The mem* routines use rep-prefixed instructions on purpose: a plain C loop
 * would be turned back into a call to memcpy/memset by the compiler. */

void *memcpy(void *dst, const void *src, size_t n)
{
    void *ret = dst;
    __asm__ volatile("rep movsb" : "+D"(dst), "+S"(src), "+c"(n) : : "memory");
    return ret;
}

void *memset(void *dst, int c, size_t n)
{
    void *ret = dst;
    __asm__ volatile("rep stosb" : "+D"(dst), "+c"(n) : "a"(c) : "memory");
    return ret;
}

void *memmove(void *dst, const void *src, size_t n)
{
    void *ret = dst;
    if ((uintptr_t)dst <= (uintptr_t)src || (uintptr_t)dst >= (uintptr_t)src + n) {
        size_t q = n >> 3, r = n & 7;
        __asm__ volatile("rep movsq" : "+D"(dst), "+S"(src), "+c"(q) : : "memory");
        __asm__ volatile("rep movsb" : "+D"(dst), "+S"(src), "+c"(r) : : "memory");
    } else {
        dst = (char *)dst + n - 1;
        src = (const char *)src + n - 1;
        __asm__ volatile("std\n\trep movsb\n\tcld" : "+D"(dst), "+S"(src), "+c"(n) : : "memory");
    }
    return ret;
}

int memcmp(const void *a, const void *b, size_t n)
{
    const uint8_t *x = a, *y = b;
    for (size_t i = 0; i < n; i++)
        if (x[i] != y[i]) return x[i] - y[i];
    return 0;
}

int bcmp(const void *a, const void *b, size_t n) { return memcmp(a, b, n); }

size_t strlen(const char *s)
{
    size_t n = 0;
    while (s[n]) n++;
    return n;
}

int strcmp(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return (uint8_t)*a - (uint8_t)*b;
}

int strncmp(const char *a, const char *b, size_t n)
{
    for (; n; n--, a++, b++) {
        if (*a != *b) return (uint8_t)*a - (uint8_t)*b;
        if (!*a) return 0;
    }
    return 0;
}

int stricmp(const char *a, const char *b)
{
    while (*a && RtlToLower(*a) == RtlToLower(*b)) { a++; b++; }
    return RtlToLower((uint8_t)*a) - RtlToLower((uint8_t)*b);
}

int strnicmp(const char *a, const char *b, size_t n)
{
    for (; n; n--, a++, b++) {
        int d = RtlToLower((uint8_t)*a) - RtlToLower((uint8_t)*b);
        if (d) return d;
        if (!*a) return 0;
    }
    return 0;
}

char *strchr(const char *s, int c)
{
    for (; *s; s++) if (*s == (char)c) return (char *)s;
    return c == 0 ? (char *)s : 0;
}

char *strrchr(const char *s, int c)
{
    const char *last = 0;
    for (; *s; s++) if (*s == (char)c) last = s;
    return (char *)(c == 0 ? s : last);
}

char *strstr(const char *h, const char *n)
{
    size_t nl = strlen(n);
    if (!nl) return (char *)h;
    for (; *h; h++) if (!strncmp(h, n, nl)) return (char *)h;
    return 0;
}

size_t strlcpy(char *dst, const char *src, size_t cap)
{
    size_t n = strlen(src);
    if (cap) {
        size_t c = n < cap - 1 ? n : cap - 1;
        memcpy(dst, src, c);
        dst[c] = 0;
    }
    return n;
}

size_t strlcat(char *dst, const char *src, size_t cap)
{
    size_t dl = strlen(dst);
    if (dl >= cap) return cap + strlen(src);
    return dl + strlcpy(dst + dl, src, cap - dl);
}

uint64_t RtlParseU64(const char *s, int base, bool *ok)
{
    uint64_t v = 0;
    bool any = false;
    if (base == 0) {
        base = 10;
        if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) { base = 16; s += 2; }
    }
    for (;; s++) {
        int d;
        if (*s >= '0' && *s <= '9') d = *s - '0';
        else if (*s >= 'a' && *s <= 'f') d = *s - 'a' + 10;
        else if (*s >= 'A' && *s <= 'F') d = *s - 'A' + 10;
        else break;
        if (d >= base) break;
        v = v * base + d;
        any = true;
    }
    if (ok) *ok = any && *s == 0;
    return v;
}

const char *StatusName(STATUS s)
{
    switch (s) {
    case ST_OK:          return "success";
    case ST_FAIL:        return "operation failed";
    case ST_NO_MEMORY:   return "out of memory";
    case ST_NOT_FOUND:   return "not found";
    case ST_EXISTS:      return "already exists";
    case ST_INVALID:     return "invalid argument";
    case ST_IO_ERROR:    return "I/O error";
    case ST_NOT_DIR:     return "not a directory";
    case ST_IS_DIR:      return "is a directory";
    case ST_NOT_EMPTY:   return "directory not empty";
    case ST_NO_SPACE:    return "no space left on volume";
    case ST_UNSUPPORTED: return "not supported";
    case ST_END:         return "no more entries";
    case ST_NO_MEDIA:    return "no media";
    case ST_BAD_FS:      return "unrecognized file system";
    default:             return "unknown status";
    }
}
