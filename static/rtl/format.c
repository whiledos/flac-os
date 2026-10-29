#include "rtl.h"

typedef struct SINK {
    char  *buf;
    size_t cap, len;
} SINK;

static void put(SINK *s, char c)
{
    if (s->len + 1 < s->cap) s->buf[s->len] = c;
    s->len++;
}

static void putn(SINK *s, char c, int n) { while (n-- > 0) put(s, c); }
static void puts_(SINK *s, const char *str, size_t n) { while (n--) put(s, *str++); }

int RtlVFormat(char *buf, size_t cap, const char *fmt, va_list ap)
{
    SINK s = { buf, cap, 0 };

    for (; *fmt; fmt++) {
        if (*fmt != '%') { put(&s, *fmt); continue; }
        fmt++;

        bool left = false, zero = false, alt = false;
        for (;; fmt++) {
            if (*fmt == '-') left = true;
            else if (*fmt == '0') zero = true;
            else if (*fmt == '#') alt = true;
            else break;
        }

        int width = 0;
        if (*fmt == '*') {
            width = va_arg(ap, int);
            if (width < 0) { left = true; width = -width; }
            fmt++;
        } else {
            while (RtlIsDigit(*fmt)) width = width * 10 + (*fmt++ - '0');
        }

        int prec = -1;
        if (*fmt == '.') {
            fmt++;
            prec = 0;
            if (*fmt == '*') { prec = va_arg(ap, int); fmt++; }
            else while (RtlIsDigit(*fmt)) prec = prec * 10 + (*fmt++ - '0');
        }

        int lmod = 0;
        while (*fmt == 'l') { lmod = 1; fmt++; }
        if (*fmt == 'z') { lmod = 1; fmt++; }
        else if (*fmt == 'h') { while (*fmt == 'h') fmt++; }

        char c = *fmt;
        if (!c) break;

        switch (c) {
        case '%':
            put(&s, '%');
            break;
        case 'c':
            if (!left) putn(&s, ' ', width - 1);
            put(&s, (char)va_arg(ap, int));
            if (left) putn(&s, ' ', width - 1);
            break;
        case 's': {
            const char *str = va_arg(ap, const char *);
            if (!str) str = "(null)";
            size_t n = 0;
            while (str[n] && (prec < 0 || (int)n < prec)) n++;
            int padn = width > (int)n ? width - (int)n : 0;
            if (!left) putn(&s, ' ', padn);
            puts_(&s, str, n);
            if (left) putn(&s, ' ', padn);
            break;
        }
        case 'd': case 'i': case 'u': case 'x': case 'X': case 'p': {
            uint64_t v;
            bool neg = false, upper = (c == 'X');
            unsigned base = (c == 'x' || c == 'X' || c == 'p') ? 16 : 10;
            if (c == 'p') {
                v = (uint64_t)(uintptr_t)va_arg(ap, void *);
                alt = true;
            } else if (c == 'd' || c == 'i') {
                int64_t sv = lmod ? va_arg(ap, int64_t) : (int64_t)va_arg(ap, int);
                neg = sv < 0;
                v = neg ? (uint64_t)0 - (uint64_t)sv : (uint64_t)sv;
            } else {
                v = lmod ? va_arg(ap, uint64_t) : (uint64_t)va_arg(ap, unsigned int);
            }

            const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
            char tmp[24];
            int nd = 0;
            do { tmp[nd++] = digits[v % base]; v /= base; } while (v);

            const char *prefix = "";
            if (neg) prefix = "-";
            else if (alt && base == 16) prefix = upper ? "0X" : "0x";
            int plen = (int)strlen(prefix);

            int zeros = prec > nd ? prec - nd : 0;
            int total = plen + zeros + nd;
            int padn = width > total ? width - total : 0;

            if (!left && !(zero && prec < 0)) { putn(&s, ' ', padn); padn = 0; }
            puts_(&s, prefix, plen);
            if (!left && zero && prec < 0) { zeros += padn; padn = 0; }
            putn(&s, '0', zeros);
            while (nd) put(&s, tmp[--nd]);
            putn(&s, ' ', padn);
            break;
        }
        default:
            put(&s, '%');
            put(&s, c);
            break;
        }
    }

    if (cap) s.buf[s.len < cap ? s.len : cap - 1] = 0;
    return (int)s.len;
}

int RtlFormat(char *buf, size_t cap, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = RtlVFormat(buf, cap, fmt, ap);
    va_end(ap);
    return n;
}
