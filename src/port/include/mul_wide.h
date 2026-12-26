/* SlyCooperDefinitive — substituto portátil de sly1-decomp include/mul_wide.h. */
#ifndef MUL_WIDE_H
#define MUL_WIDE_H

#define MUL_WIDE(high, low, a, b)                                                         \
    do {                                                                                  \
        unsigned long long mul_wide_p_ = (unsigned long long)(a) * (unsigned long long)(b); \
        (low) = (unsigned int)mul_wide_p_;                                                \
        (high) = (unsigned int)(mul_wide_p_ >> 32);                                       \
    } while (0)

#endif
