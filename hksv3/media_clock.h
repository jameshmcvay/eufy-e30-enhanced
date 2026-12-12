#ifndef HK3_MEDIA_CLOCK_H
#define HK3_MEDIA_CLOCK_H
#include <stdint.h>
#include <time.h>

static inline uint64_t clock_us_at(clockid_t clock)
{
    struct timespec t;
    clock_gettime(clock, &t);
    return (uint64_t)t.tv_sec * 1000000 + (uint64_t)t.tv_nsec / 1000;
}
static inline uint64_t now_us(void) { return clock_us_at(CLOCK_MONOTONIC); }
#endif
