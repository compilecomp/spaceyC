#include "test_harness.h"
#include "test_registry.h"

#include <stddef.h>

int main(void)
{
    int failed = 0;

    failed += sc_test_run(sc_std_tests, sc_std_tests_count);
    failed += sc_test_run(sc_lexer_tests, sc_lexer_tests_count);
    failed += sc_test_run(sc_source_tests, sc_source_tests_count);
    failed += sc_test_run(sc_preprocessor_tests, sc_preprocessor_tests_count);
    failed += sc_test_run(sc_types_tests, sc_types_tests_count);
    failed += sc_test_run(sc_parser_tests, sc_parser_tests_count);
    failed += sc_test_run(sc_ctest_tests, sc_ctest_tests_count);
    failed += sc_test_run(sc_backend_tests, sc_backend_tests_count);

    failed += sc_registry_overflow_count() != 0 ? 1 : 0;
    return failed != 0;
}
