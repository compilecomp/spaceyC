/*
 * Minimal test harness implementation (design section 11; plan.md
 * gate table). No heap, no stdio: failure lines go to standard
 * error through write(2) directly. Test files print summary values
 * through the exported sc_test_print_* helpers instead of printf.
 */

#include "test_harness.h"
#include "tests/test_print.h"

#include <errno.h>
#include <stddef.h>
#include <string.h>
#include <unistd.h> /* write(2) */

/*
 * Shared failure counter. The accessor returns the number of failed
 * assertions across every suite run by this process.
 */
static uint32_t sc_test_failures;

/*
 * Writes one buffer fully, retrying short writes and EINTR. Writing
 * to the standard error descriptor of a failed test is infrastructure
 * output, never buffered stdio.
 */
static void sc_test_write_all(const void *data, size_t size)
{
    const unsigned char *cursor = (const unsigned char *)data;

    while (size > 0u) {
        ssize_t written = write(STDERR_FILENO, cursor, size);
        if (written < 0) {
            if (errno == EINTR) {
                continue;
            }
            return; /* failure reporting must not abort the run */
        }
        if (written == 0) {
            return;
        }
        cursor += (size_t)written;
        size -= (size_t)written;
    }
}

static void sc_test_write_str(const char *text)
{
    const char *cursor = text;

    while (*cursor != '\0') {
        ++cursor;
    }
    sc_test_write_all(text, (size_t)(cursor - text));
}

/*
 * Hand-rolled u64-to-decimal formatter. Twenty digits fit any
 * uint64_t; leading zeros are skipped. No printf family anywhere.
 */
static void sc_test_write_u64(uint64_t value)
{
    char digits[20];
    size_t count = 0u;

    do {
        digits[count] = (char)('0' + (value % 10u));
        value /= 10u;
        ++count;
    } while (value != 0u);

    {
        char out[20];
        size_t end = 0u;
        size_t stop = count;

        while (stop > 0u) {
            --stop;
            out[end] = digits[stop];
            ++end;
        }
        sc_test_write_all(out, end);
    }
}

void sc_test_print_str(const char *text)
{
    sc_test_write_str(text);
}

void sc_test_print_u64(uint64_t value)
{
    sc_test_write_u64(value);
}

void sc_test_print_line(const char *name, uint64_t value)
{
    sc_test_write_str(name);
    sc_test_write_str(": ");
    sc_test_write_u64(value);
    sc_test_write_str("\n");
}

void sc_test_fail(const char *file, int line, const char *condition)
{
    ++sc_test_failures;
    sc_test_write_str("FAIL ");
    if (condition != NULL) {
        sc_test_write_str(condition);
    }
    sc_test_write_str(" (");
    if (file != NULL) {
        sc_test_write_str(file);
    }
    sc_test_write_str(":");
    sc_test_write_u64((uint64_t)line);
    sc_test_write_str(")\n");
}

void sc_test_fail_u64(
    const char *file,
    int line,
    const char *expr,
    uint64_t actual,
    uint64_t expected)
{
    ++sc_test_failures;
    sc_test_write_str("FAIL ");
    if (expr != NULL) {
        sc_test_write_str(expr);
    }
    sc_test_write_str(" (");
    if (file != NULL) {
        sc_test_write_str(file);
    }
    sc_test_write_str(":");
    sc_test_write_u64((uint64_t)line);
    sc_test_write_str(") actual=");
    sc_test_write_u64(actual);
    sc_test_write_str(" expected=");
    sc_test_write_u64(expected);
    sc_test_write_str("\n");
}

int sc_test_run(const SC_Test *tests, size_t count)
{
    size_t i;
    uint32_t before;
    int failed_suites = 0;

    for (i = 0u; i < count; ++i) {
        if (tests[i].fn == NULL) {
            ++sc_test_failures;
            sc_test_write_str("FAIL ");
            sc_test_write_str(tests[i].name != NULL ? tests[i].name : "(null)");
            sc_test_write_str(" (missing function pointer)\n");
            failed_suites = 1;
            continue;
        }
        before = sc_test_failures;
        tests[i].fn();
        if (sc_test_failures != before) {
            failed_suites = 1;
        }
    }
    return failed_suites;
}

uint32_t sc_test_failure_count(void)
{
    return sc_test_failures;
}
