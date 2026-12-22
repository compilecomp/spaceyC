#ifndef SCSTD_MEMORY_H
#define SCSTD_MEMORY_H

#include "base.h"

void *sc_memcpy(void *restrict dst, const void *restrict src, size_t size);
void *sc_memmove(void *dst, const void *src, size_t size);
void *sc_memset(void *dst, int value, size_t size);
int sc_memcmp(const void *a, const void *b, size_t size);

/* Checked size arithmetic used by every allocation-size calculation. */
bool sc_checked_add(size_t a, size_t b, size_t *result);
bool sc_checked_mul(size_t a, size_t b, size_t *result);
bool sc_checked_align_up(size_t value, size_t alignment, size_t *result);

#endif
