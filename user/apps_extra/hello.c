#include "ustatic.h"

int main(const char *args)
{
    printf("Hello from ring 3! pid=%d args=%p '%s'\n", u_getpid(), args, args);
    ABI_STATS st;
    u_stats(&st);
    printf("  %llu MiB RAM, %u processes, uptime %llu ms\n", (unsigned long long)(st.total_kb >> 10), st.nproc,
           (unsigned long long)st.uptime_ms);
    return 7;
}
