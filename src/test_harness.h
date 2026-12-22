#ifndef SPACEYC_TEST_HARNESS_H
#define SPACEYC_TEST_HARNESS_H

#include "scstd/base.h"

/*
 * Minimal test harness: no heap, no stdio in the check path.
 * Failures are reported through the diagnostic sink at the end.
 */
typedef void (*SC_TestFn)(void);

typedef struct {
    const char *name;
    SC_TestFn fn;
} SC_Test;

#define SC_TEST_ASSERT(cond) \
    do { \
        if (!(cond)) { \
            sc_test_fail(__FILE__, __LINE__, #cond); \
            return; \
        } \
    } while (0)

#define SC_TEST_ASSERT_EQ_U64(actual, expected) \
    do { \
        uint64_t sc_a_ = (uint64_t)(actual); \
        uint64_t sc_e_ = (uint64_t)(expected); \
        if (sc_a_ != sc_e_) { \
            sc_test_fail_u64(__FILE__, __LINE__, #actual, sc_a_, sc_e_); \
            return; \
        } \
    } while (0)

void sc_test_fail(const char *file, int line, const char *condition);
void sc_test_fail_u64(const char *file, int line, const char *expr, uint64_t actual, uint64_t expected);

int sc_test_run(const SC_Test *tests, size_t count);
uint32_t sc_test_failure_count(void);

#endif
