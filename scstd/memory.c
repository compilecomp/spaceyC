/*
 * scstd/memory.c — byte-wise memory primitives (design sections 4.5
 * and 4.8; C-standard rules 22.3, 22.4, 17.2, 30.1).
 *
 * Byte loops, not host memcpy/memmove/memset: this file IS the
 * implementation of those primitives, it must not call the system
 * library versions, and no stdio/malloc is used anywhere. Performance
 * passes (word-at-a-time copy, SIMD) come later under measurement;
 * correctness of every overlap direction comes first.
 *
 * Contracts:
 *   sc_memcpy   — restrict contract: dst and src must not overlap.
 *                 Forward byte copy. Zero size: no bytes touched, so
 *                 any pointer (including NULL) is safe.
 *   sc_memmove  — correct for ALL overlap directions: dst < src or no
 *                 overlap → forward; dst > src → backward; dst == src
 *                 → no bytes written, safe. Zero size safe with any
 *                 pointers including NULL.
 *   sc_memcmp   — unsigned char comparison (C 7.24.4.1 semantics);
 *                 stops at the first mismatching byte; never reads
 *                 past size; equal → 0. Zero size → 0.
 *   sc_memset   — writes (unsigned char)value to size bytes.
 *
 * Checked arithmetic: every allocation-size computation in the
 * compiler goes through sc_checked_add / sc_checked_mul /
 * sc_checked_align_up; each returns false on overflow instead of
 * wrapping (size_t math is the only allowed arithmetic; unsigned
 * wraparound is well-defined but MUST be rejected here).
 */

#include "memory.h"

void *sc_memcpy(void *restrict dst, const void *restrict src, size_t size)
{
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    size_t i;

    for (i = 0u; i < size; ++i) {
        d[i] = s[i];
    }
    return dst;
}

void *sc_memmove(void *dst, const void *src, size_t size)
{
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    size_t i;

    if (size == 0u || d == s) {
        return dst; /* no bytes touched; any pointers including NULL safe */
    }
    if (d < s) {
        /* Forward copy is safe: writes lag reads in every overlap case. */
        for (i = 0u; i < size; ++i) {
            d[i] = s[i];
        }
    } else {
        /* dst > src: backward copy so reads stay ahead of writes. */
        i = size;
        while (i > 0u) {
            --i;
            d[i] = s[i];
        }
    }
    return dst;
}

void *sc_memset(void *dst, int value, size_t size)
{
    unsigned char *d = (unsigned char *)dst;
    unsigned char byte = (unsigned char)value;
    size_t i;

    for (i = 0u; i < size; ++i) {
        d[i] = byte;
    }
    return dst;
}

int sc_memcmp(const void *a, const void *b, size_t size)
{
    const unsigned char *pa = (const unsigned char *)a;
    const unsigned char *pb = (const unsigned char *)b;
    size_t i;

    for (i = 0u; i < size; ++i) {
        if (pa[i] != pb[i]) {
            return (pa[i] < pb[i]) ? -1 : 1; /* unsigned char order */
        }
    }
    return 0;
}

bool sc_checked_add(size_t a, size_t b, size_t *result)
{
    if (result == NULL) {
        return false;
    }
    if (a > SIZE_MAX - b) {
        return false; /* a + b would wrap */
    }
    *result = a + b;
    return true;
}

bool sc_checked_mul(size_t a, size_t b, size_t *result)
{
    if (result == NULL) {
        return false;
    }
    if (a != 0u && b > SIZE_MAX / a) {
        return false; /* a * b would wrap */
    }
    *result = a * b;
    return true;
}

bool sc_checked_align_up(size_t value, size_t alignment, size_t *result)
{
    size_t mask;

    if (result == NULL) {
        return false;
    }
    if (alignment == 0u || (alignment & (alignment - 1u)) != 0u) {
        return false; /* zero and non-power-of-two alignments rejected */
    }
    /* Round up only: value already aligned must stay unchanged. */
    if ((value & (alignment - 1u)) == 0u) {
        *result = value;
        return true;
    }
    /* No overflow path: value + (alignment - remainder) <= SIZE_MAX? */
    if (value > SIZE_MAX - alignment) {
        return false; /* rounded result would pass SIZE_MAX */
    }
    mask = alignment - 1u;
    *result = (value + mask) & ~mask;
    return true;
}
