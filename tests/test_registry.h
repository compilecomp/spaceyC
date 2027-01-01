#ifndef SPACEYC_TEST_REGISTRY_H
#define SPACEYC_TEST_REGISTRY_H

#include "test_harness.h"

/*
 * Aggregate test registries (filled by tests/scstd/registry.c's
 * constructor). They are pointers to fixed-capacity storage, not
 * arrays: the declaration type MUST match the definition exactly or
 * readers would reinterpret the pointer's own bytes as entries.
 */
extern const SC_Test *const sc_std_tests;
extern size_t sc_std_tests_count;
extern const SC_Test *const sc_lexer_tests;
extern size_t sc_lexer_tests_count;
extern const SC_Test *const sc_source_tests;
extern size_t sc_source_tests_count;
extern const SC_Test *const sc_preprocessor_tests;
extern size_t sc_preprocessor_tests_count;
extern const SC_Test *const sc_types_tests;
extern size_t sc_types_tests_count;
extern const SC_Test *const sc_parser_tests;
extern size_t sc_parser_tests_count;
extern const SC_Test *const sc_ctest_tests;
extern size_t sc_ctest_tests_count;
extern const SC_Test *const sc_backend_tests;
extern size_t sc_backend_tests_count;

#endif

/* Overflow latch: > 0 when any aggregate exceeded capacity (the
 * stderr report fired; the harness fails the run loudly). */
size_t sc_registry_overflow_count(void);
