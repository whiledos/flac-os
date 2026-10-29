/* bench - timer granularity check: how long do u_sleep(N) calls really take? */
#include "ustatic.h"

int main(const char *args)
{
    if (args && args[0] == 'm') {                      /* input latency: print the gaps between mouse events */
        uint64_t last = 0, end = u_ticks() + 6000;
        int n = 0;
        while (u_ticks() < end && n < 60) {
            ABI_INPUT in;
            if (u_input(&in, 200) == 1 && in.type == ABI_INPUT_MOUSE) {
                uint64_t t = u_ticks();
                printf("%llu ", (unsigned long long)(last ? t - last : 0));
                last = t; n++;
            }
        }
        printf("\n");
        return 0;
    }
    static const uint32_t ms[] = { 1, 4, 12, 33 };
    for (int k = 0; k < 4; k++) {
        uint64_t t0 = u_ticks();
        for (int i = 0; i < 40; i++) u_sleep(ms[k]);
        uint64_t t1 = u_ticks();
        printf("sleep(%u ms) x40 took %llu ms, avg %llu.%llu ms\n", ms[k], (unsigned long long)(t1 - t0),
               (unsigned long long)((t1 - t0) / 40), (unsigned long long)((t1 - t0) * 10 / 40 % 10));
    }
    uint64_t t0 = u_ticks();
    unsigned long n = 0;
    while (u_ticks() - t0 < 500) n++;
    printf("busy loop: %lu u_ticks calls in 500 ms\n", n);
    return 0;
}
