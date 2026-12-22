#ifndef SPACEYC_TEST_PRINT_H
#define SPACEYC_TEST_PRINT_H

#include "scstd/base.h"

/*
 * Tiny write(2)-based printers exported by src/test_harness.c so
 * test files can report without stdio. The allocation audit covers
 * src and scstd; tests avoid stdio by policy anyway.
 */
void sc_test_print_str(const char *text);
void sc_test_print_u64(uint64_t value);
void sc_test_print_line(const char *name, uint64_t value);

#endif
