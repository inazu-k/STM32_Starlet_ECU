#ifndef PERIOD_MEDIAN_H
#define PERIOD_MEDIAN_H

#include <stdint.h>

/* 3周期の中央値。加算を使わず32 bitの全範囲を扱う。 */
static inline uint32_t period_median(uint32_t a, uint32_t b, uint32_t c)
{
    uint32_t low = a < b ? a : b;
    uint32_t high = a < b ? b : a;
    return c < low ? low : c > high ? high : c;
}

#endif
