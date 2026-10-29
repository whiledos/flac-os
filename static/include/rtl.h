/* Rtl - run-time library: string/memory primitives and formatted output. */
#ifndef RTL_H
#define RTL_H

#include "types.h"

void  *memcpy(void *dst, const void *src, size_t n);
void  *memmove(void *dst, const void *src, size_t n);
void  *memset(void *dst, int c, size_t n);
int    memcmp(const void *a, const void *b, size_t n);
int    bcmp(const void *a, const void *b, size_t n);
size_t strlen(const char *s);
int    strcmp(const char *a, const char *b);
int    strncmp(const char *a, const char *b, size_t n);
int    stricmp(const char *a, const char *b);
int    strnicmp(const char *a, const char *b, size_t n);
char  *strchr(const char *s, int c);
char  *strrchr(const char *s, int c);
char  *strstr(const char *h, const char *n);
size_t strlcpy(char *dst, const char *src, size_t cap);
size_t strlcat(char *dst, const char *src, size_t cap);

static inline int  RtlToUpper(int c) { return (c >= 'a' && c <= 'z') ? c - 32 : c; }
static inline int  RtlToLower(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }
static inline bool RtlIsDigit(int c) { return c >= '0' && c <= '9'; }
static inline bool RtlIsSpace(int c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

int RtlFormat(char *buf, size_t cap, const char *fmt, ...) PRINTF_FMT(3, 4);
int RtlVFormat(char *buf, size_t cap, const char *fmt, va_list ap);

/* Parses an unsigned integer. base 0 = auto (0x prefix = hex). */
uint64_t RtlParseU64(const char *s, int base, bool *ok);
void RtlSha256(const void *data, size_t len, uint8_t out[32]);

#endif
