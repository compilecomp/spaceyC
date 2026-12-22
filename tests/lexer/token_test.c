#include "token.h"
#include "test_harness.h"

#include <stddef.h>

/*
 * Token kind-range predicate tests: sc_token_is_keyword must hold for
 * every keyword kind from KW_AUTO through KW_TYPEOF_UNQUAL and fail
 * outside that range; sc_token_is_punctuator must hold for the
 * punctuator range and fail outside it.
 */

static void keyword_range_all_true(void)
{
    /* KEYWORD_FIRST=17 is the marker; KW_AUTO=18 is the first kind. */
    for (int kind = SC_TOKEN_KW_AUTO; kind <= SC_TOKEN_KEYWORD_LAST;
         ++kind) {
        SC_TEST_ASSERT(sc_token_is_keyword((uint16_t)kind));
    }
    SC_TEST_ASSERT(!sc_token_is_keyword((uint16_t)SC_TOKEN_KEYWORD_FIRST));
}

static void keyword_range_outside_false(void)
{
    SC_TEST_ASSERT(!sc_token_is_keyword((uint16_t)SC_TOKEN_EOF));
    SC_TEST_ASSERT(!sc_token_is_keyword((uint16_t)SC_TOKEN_ERROR));
    SC_TEST_ASSERT(!sc_token_is_keyword((uint16_t)SC_TOKEN_PP_NUMBER));
    SC_TEST_ASSERT(!sc_token_is_keyword((uint16_t)SC_TOKEN_CHAR_CONST));
    SC_TEST_ASSERT(!sc_token_is_keyword((uint16_t)SC_TOKEN_STRING_CONST));
    SC_TEST_ASSERT(!sc_token_is_keyword((uint16_t)SC_TOKEN_IDENTIFIER));
    SC_TEST_ASSERT(!sc_token_is_keyword((uint16_t)95)); /* gap 75..95 */
}

static void punctuator_range_all_true(void)
{
    for (int kind = SC_TOKEN_PUNCT_FIRST; kind <= SC_TOKEN_PUNCT_LAST;
         ++kind) {
        SC_TEST_ASSERT(sc_token_is_punctuator((uint16_t)kind));
    }
}

static void punctuator_range_outside_false(void)
{
    SC_TEST_ASSERT(!sc_token_is_punctuator((uint16_t)SC_TOKEN_EOF));
    SC_TEST_ASSERT(!sc_token_is_punctuator((uint16_t)SC_TOKEN_ERROR));
    SC_TEST_ASSERT(!sc_token_is_punctuator((uint16_t)SC_TOKEN_IDENTIFIER));
    SC_TEST_ASSERT(!sc_token_is_punctuator((uint16_t)SC_TOKEN_KEYWORD_FIRST));
    SC_TEST_ASSERT(!sc_token_is_punctuator((uint16_t)95));
    /* Just past the punctuator block (PUNCT_LAST=134). */
    SC_TEST_ASSERT(!sc_token_is_punctuator((uint16_t)SC_TOKEN_PUNCT_LAST + 1));
    SC_TEST_ASSERT(!sc_token_is_punctuator((uint16_t)160));
}

/* Every keyword kind in the enum is inside the keyword range. */
static void keyword_enumeration_consistent(void)
{
    SC_TEST_ASSERT((int)SC_TOKEN_KW_AUTO > (int)SC_TOKEN_KEYWORD_FIRST);
    SC_TEST_ASSERT(sc_token_is_keyword((uint16_t)SC_TOKEN_KW_AUTO));
    SC_TEST_ASSERT(sc_token_is_keyword((uint16_t)SC_TOKEN_KW_TYPEOF_UNQUAL));
    SC_TEST_ASSERT(sc_token_is_keyword((uint16_t)SC_TOKEN_KW__BOOL));
    SC_TEST_ASSERT(sc_token_is_keyword((uint16_t)SC_TOKEN_KW__THREAD_LOCAL));
    SC_TEST_ASSERT(sc_token_is_keyword((uint16_t)SC_TOKEN_KW_CONSTEXPR));
    SC_TEST_ASSERT(sc_token_is_keyword((uint16_t)SC_TOKEN_KW_TRUE));
    SC_TEST_ASSERT(sc_token_is_keyword((uint16_t)SC_TOKEN_KW_FALSE));
    SC_TEST_ASSERT(sc_token_is_keyword((uint16_t)SC_TOKEN_KW_NULLPTR));
}

/* Distinct kinds: identifiers, literals, and error are not keywords. */
static void literal_and_error_not_ranges(void)
{
    SC_TEST_ASSERT(!sc_token_is_keyword((uint16_t)SC_TOKEN_IDENTIFIER));
    SC_TEST_ASSERT(!sc_token_is_punctuator((uint16_t)SC_TOKEN_STRING_CONST));
    SC_TEST_ASSERT(!sc_token_is_keyword((uint16_t)SC_TOKEN_PP_NUMBER));
}

const SC_Test sc_token_test_table[] = {
    { "token/keyword_range_all_true", keyword_range_all_true },
    { "token/keyword_range_outside_false", keyword_range_outside_false },
    { "token/punctuator_range_all_true", punctuator_range_all_true },
    { "token/punctuator_range_outside_false", punctuator_range_outside_false },
    { "token/keyword_enumeration_consistent",
      keyword_enumeration_consistent },
    { "token/literal_and_error_not_ranges", literal_and_error_not_ranges },
};

const size_t sc_token_test_table_count =
    sizeof(sc_token_test_table) / sizeof(sc_token_test_table[0]);
