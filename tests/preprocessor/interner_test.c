#include "interner.h"
#include "scstd/diagnostic.h"
#include "scstd/string.h"
#include "test_harness.h"

#include <stddef.h>
/*
 * Interner tests (interner.h contract). A counting diagnostic sink
 * catches the invalid id fatal so sc_interner_spelling error paths
 * are testable without process abort. Every test creates a fresh
 * interner first (the single instance resets).
 *
 * <string.h> is not included: scstd/string.h shadows it under
 * -Iscstd; local helpers avoid libc entirely.
 */

static uint32_t test_diag_errors;

static size_t test_strlen(const char *s)
{
    size_t length = 0u;
    while (s[length] != '\0') {
        ++length;
    }
    return length;
}

static void counting_sink(SC_DiagnosticKind kind, SC_SourceLocation location,
                          SC_String message, void *user)
{
    (void)location;
    (void)message;
    (void)user;
    if (kind == SC_DIAG_ERROR || kind == SC_DIAG_FATAL) {
        test_diag_errors++;
    }
}

static void interner_suite_setup(void)
{
    SC_Status status = sc_diag_init(counting_sink, NULL);
    SC_TEST_ASSERT(status == SC_OK);
    test_diag_errors = 0u;
}

static SC_String str(const char *s)
{
    SC_String out;
    out.data = s;
    out.length = test_strlen(s);
    return out;
}

/* ---- intern and lookup -------------------------------------------------- */

static void intern_first_id_is_one(void)
{
    SC_Interner *in = sc_interner_create();
    uint32_t id = 0u;
    SC_TEST_ASSERT(in != NULL);
    SC_TEST_ASSERT(sc_interner_intern(in, str("alpha"), &id) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(id, 1u); /* 0 is reserved */
    SC_TEST_ASSERT_EQ_U64(sc_interner_count(in), 1u);
    sc_interner_destroy(in);
}

static void intern_duplicate_returns_same_id(void)
{
    SC_Interner *in = sc_interner_create();
    uint32_t a = 0u;
    uint32_t b = 0u;
    uint32_t c = 0u;
    SC_TEST_ASSERT(in != NULL);
    SC_TEST_ASSERT(sc_interner_intern(in, str("same"), &a) == SC_OK);
    SC_TEST_ASSERT(sc_interner_intern(in, str("other"), &b) == SC_OK);
    SC_TEST_ASSERT(sc_interner_intern(in, str("same"), &c) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(a, c); /* duplicate: same stable id */
    SC_TEST_ASSERT(a != b);
    SC_TEST_ASSERT_EQ_U64(sc_interner_count(in), 2u);
    sc_interner_destroy(in);
}

static void lookup_absent_returns_zero(void)
{
    SC_Interner *in = sc_interner_create();
    uint32_t id = 0u;
    SC_TEST_ASSERT(in != NULL);
    SC_TEST_ASSERT(sc_interner_lookup(in, str("nope")) == 0u);
    SC_TEST_ASSERT(sc_interner_intern(in, str("yes"), &id) == SC_OK);
    SC_TEST_ASSERT(sc_interner_lookup(in, str("yes")) == id);
    SC_TEST_ASSERT(sc_interner_lookup(in, str("yesx")) == 0u);
    SC_TEST_ASSERT(sc_interner_lookup(in, str("ye")) == 0u);
    SC_TEST_ASSERT(sc_interner_lookup(in, str("")) == 0u);
    sc_interner_destroy(in);
}

static void lookup_must_not_allocate_or_disturb(void)
{
    /* Repeated lookups do not add entries or change ids. */
    SC_Interner *in = sc_interner_create();
    uint32_t id = 0u;
    uint32_t other = 0u;
    uint32_t i;
    SC_TEST_ASSERT(in != NULL);
    SC_TEST_ASSERT(sc_interner_intern(in, str("x"), &id) == SC_OK);
    for (i = 0u; i < 100u; ++i) {
        SC_TEST_ASSERT(sc_interner_lookup(in, str("x")) == id);
        SC_TEST_ASSERT(sc_interner_lookup(in, str("missing")) == 0u);
    }
    SC_TEST_ASSERT_EQ_U64(sc_interner_count(in), 1u);
    SC_TEST_ASSERT(sc_interner_intern(in, str("y"), &other) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(other, id + 1u);
    sc_interner_destroy(in);
}

/* ---- spelling round trip ------------------------------------------------- */

static void spelling_round_trip(void)
{
    SC_Interner *in = sc_interner_create();
    static const char *names[] = {
        "a", "_x", "snake_case_id", "X9", "_", "long_identifier_name_64",
        "CAPS", "mix3d_Case_9",
    };
    uint32_t ids[sizeof(names) / sizeof(names[0])];
    size_t i;
    SC_TEST_ASSERT(in != NULL);
    for (i = 0u; i < sizeof(names) / sizeof(names[0]); ++i) {
        SC_TEST_ASSERT(sc_interner_intern(in, str(names[i]), &ids[i]) ==
                       SC_OK);
    }
    for (i = 0u; i < sizeof(names) / sizeof(names[0]); ++i) {
        SC_String spelling = sc_interner_spelling(in, ids[i]);
        SC_TEST_ASSERT_EQ_U64(spelling.length,
                              test_strlen(names[i]));
        SC_TEST_ASSERT(sc_str_equal(spelling, str(names[i])));
        SC_TEST_ASSERT(sc_interner_lookup(in, spelling) == ids[i]);
    }
    /* Distinct spellings keep distinct ids. */
    for (i = 1u; i < sizeof(names) / sizeof(names[0]); ++i) {
        SC_TEST_ASSERT(ids[i] != ids[0u]);
    }
    sc_interner_destroy(in);
}

static void id_stability_across_growth(void)
{
    /* Ids assigned before a growth stay valid and unchanged after
     * many more insertions (entries never move). */
    SC_Interner *in = sc_interner_create();
    uint32_t first = 0u;
    uint32_t probe_id = 0u;
    uint32_t i;
    char buffer[32];
    SC_TEST_ASSERT(in != NULL);
    SC_TEST_ASSERT(sc_interner_intern(in, str("stable"), &first) == SC_OK);

    for (i = 0u; i < 500u; ++i) {
        /* n0, n1, ... built by hand (no stdio). */
        size_t len = 0u;
        uint32_t value = i;
        char digits[12];
        size_t digit_count = 0u;
        do {
            digits[digit_count++] = (char)('0' + (value % 10u));
            value /= 10u;
        } while (value != 0u && digit_count < sizeof(digits));
        buffer[len++] = 'n';
        while (digit_count != 0u) {
            buffer[len++] = digits[--digit_count];
        }
        {
            SC_String name;
            name.data = buffer;
            name.length = len;
            SC_TEST_ASSERT(
                sc_interner_intern(in, name, &probe_id) == SC_OK);
        }
    }
    SC_TEST_ASSERT_EQ_U64(sc_interner_count(in), 501u);
    SC_TEST_ASSERT(sc_interner_lookup(in, str("stable")) == first);
    {
        SC_String spelling = sc_interner_spelling(in, first);
        SC_TEST_ASSERT(sc_str_equal(spelling, str("stable")));
    }
    sc_interner_destroy(in);
}

static void capacity_growth_buckets_and_entries(void)
{
    /* Cross the initial bucket (64) and entry (64) capacities many
     * times; ids stay dense and every spelling still resolves. */
    SC_Interner *in = sc_interner_create();
    uint32_t i;
    uint32_t expected_count = 0u;
    SC_TEST_ASSERT(in != NULL);
    for (i = 0u; i < 300u; ++i) {
        char name[16];
        size_t len = 0u;
        uint32_t value = i;
        char digits[12];
        size_t digit_count = 0u;
        uint32_t id = 0u;
        do {
            digits[digit_count++] = (char)('0' + (value % 10u));
            value /= 10u;
        } while (value != 0u && digit_count < sizeof(digits));
        name[len++] = 'i';
        name[len++] = 'd';
        while (digit_count != 0u) {
            name[len++] = digits[--digit_count];
        }
        {
            SC_String spelling;
            spelling.data = name;
            spelling.length = len;
            SC_TEST_ASSERT(sc_interner_intern(in, spelling, &id) == SC_OK);
            SC_TEST_ASSERT_EQ_U64(id, i + 1u); /* dense ids */
            SC_TEST_ASSERT(sc_interner_lookup(in, spelling) == id);
            expected_count++;
        }
    }
    SC_TEST_ASSERT_EQ_U64(sc_interner_count(in),
                          (uint64_t)expected_count);
    sc_interner_destroy(in);
}

static void empty_spelling(void)
{
    /* The empty spelling is internable and distinct from absence:
     * lookup of "" returns its id after interning. */
    SC_Interner *in = sc_interner_create();
    uint32_t id = 0u;
    SC_TEST_ASSERT(in != NULL);
    SC_TEST_ASSERT(sc_interner_intern(in, str(""), &id) == SC_OK);
    SC_TEST_ASSERT(id != 0u);
    SC_TEST_ASSERT(sc_interner_lookup(in, str("")) == id);
    {
        SC_String spelling = sc_interner_spelling(in, id);
        SC_TEST_ASSERT_EQ_U64(spelling.length, 0u);
    }
    sc_interner_destroy(in);
}

static void null_and_invalid_arguments(void)
{
    SC_Interner *in = sc_interner_create();
    uint32_t id = 0u;
    SC_TEST_ASSERT(in != NULL);
    SC_TEST_ASSERT(sc_interner_intern(NULL, str("x"), &id) ==
                   SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(sc_interner_intern(in, str("x"), NULL) ==
                   SC_INVALID_ARGUMENT);
    {
        SC_String bad;
        bad.data = NULL;
        bad.length = 3u;
        SC_TEST_ASSERT(sc_interner_intern(in, bad, &id) ==
                       SC_INVALID_ARGUMENT);
        SC_TEST_ASSERT(sc_interner_lookup(in, bad) == 0u);
    }
    sc_interner_destroy(in);
    /* Operations on a dead interner are safe no ops. */
    SC_TEST_ASSERT_EQ_U64(sc_interner_count(NULL), 0u);
    SC_TEST_ASSERT(sc_interner_lookup(NULL, str("x")) == 0u);
}

static void invalid_spelling_id_diagnosed(void)
{
    /* id 0 and out of range ids: the contract says the caller erred;
     * the defensive path emits a fatal and returns an empty view. */
    SC_Interner *in = sc_interner_create();
    uint32_t id = 0u;
    uint32_t before = test_diag_errors;
    SC_String spelling;
    SC_TEST_ASSERT(in != NULL);
    SC_TEST_ASSERT(sc_interner_intern(in, str("ok"), &id) == SC_OK);
    SC_TEST_ASSERT(test_diag_errors == before); /* no stray diag */
    spelling = sc_interner_spelling(in, 0u);
    SC_TEST_ASSERT_EQ_U64(spelling.length, 0u);
    SC_TEST_ASSERT(test_diag_errors > before);
    before = test_diag_errors;
    spelling = sc_interner_spelling(in, id + 100u);
    SC_TEST_ASSERT_EQ_U64(spelling.length, 0u);
    SC_TEST_ASSERT(test_diag_errors > before);
    /* A valid id after the errors still works. */
    spelling = sc_interner_spelling(in, id);
    SC_TEST_ASSERT(sc_str_equal(spelling, str("ok")));
    sc_interner_destroy(in);
}

static void recreate_resets_state(void)
{
    /* Creating again after destroy starts from id 1 again. */
    SC_Interner *in = sc_interner_create();
    uint32_t id = 0u;
    SC_TEST_ASSERT(in != NULL);
    SC_TEST_ASSERT(sc_interner_intern(in, str("first"), &id) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(id, 1u);
    sc_interner_destroy(in);

    in = sc_interner_create();
    SC_TEST_ASSERT(in != NULL);
    SC_TEST_ASSERT_EQ_U64(sc_interner_count(in), 0u);
    SC_TEST_ASSERT(sc_interner_intern(in, str("second"), &id) == SC_OK);
    SC_TEST_ASSERT_EQ_U64(id, 1u);
    sc_interner_destroy(in);
}

/* ---- suite ------------------------------------------------------------ */

const SC_Test sc_interner_test_table[] = {
    { "interner/suite_setup", interner_suite_setup },
    { "interner/first_id_is_one", intern_first_id_is_one },
    { "interner/duplicate_returns_same_id",
      intern_duplicate_returns_same_id },
    { "interner/lookup_absent_returns_zero", lookup_absent_returns_zero },
    { "interner/lookup_must_not_allocate_or_disturb",
      lookup_must_not_allocate_or_disturb },
    { "interner/spelling_round_trip", spelling_round_trip },
    { "interner/id_stability_across_growth", id_stability_across_growth },
    { "interner/capacity_growth_buckets_and_entries",
      capacity_growth_buckets_and_entries },
    { "interner/empty_spelling", empty_spelling },
    { "interner/null_and_invalid_arguments", null_and_invalid_arguments },
    { "interner/invalid_spelling_id_diagnosed",
      invalid_spelling_id_diagnosed },
    { "interner/recreate_resets_state", recreate_resets_state },
};

const size_t sc_interner_test_table_count =
    sizeof(sc_interner_test_table) / sizeof(sc_interner_test_table[0]);
