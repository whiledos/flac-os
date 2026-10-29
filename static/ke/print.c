/* Ke: diagnostic output - serial, screen and an in-memory log ring. */
#include "ke.h"
#include "rtl.h"

#define LOG_SIZE 16384

static char   LogRing[LOG_SIZE];
static size_t LogPos;       /* total bytes ever written */

void KeDebugWrite(const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        LogRing[LogPos++ % LOG_SIZE] = s[i];
        if (s[i] == '\n') HalSerialPutc('\r');
        HalSerialPutc(s[i]);
    }
    HalFbWrite(s, n);
}

size_t KeReadLog(char *buf, size_t cap)
{
    size_t avail = LogPos < LOG_SIZE ? LogPos : LOG_SIZE;
    size_t n = avail < cap ? avail : cap;
    size_t start = LogPos - n;
    for (size_t i = 0; i < n; i++) buf[i] = LogRing[(start + i) % LOG_SIZE];
    return n;
}

static void VPrint(const char *fmt, va_list ap)
{
    char tmp[1024];
    int n = RtlVFormat(tmp, sizeof(tmp), fmt, ap);
    if (n >= (int)sizeof(tmp)) n = sizeof(tmp) - 1;
    KeDebugWrite(tmp, (size_t)n);
}

void KePrint(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    VPrint(fmt, ap);
    va_end(ap);
}

void KeLog(const char *subsystem, const char *fmt, ...)
{
    uint64_t ms = HalUptimeMs();
    KePrint("\x1b[90m[%3llu.%03llu]\x1b[0m \x1b[36m%s\x1b[0m: ",
            (unsigned long long)(ms / 1000), (unsigned long long)(ms % 1000), subsystem);
    va_list ap;
    va_start(ap, fmt);
    VPrint(fmt, ap);
    va_end(ap);
    KePrint("\n");
}
