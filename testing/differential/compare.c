/*
 * testing/differential/compare.c — the differential comparison entry
 * points declared by the frozen ctest.h (architecture section 11).
 *
 * Ownership/discipline note: diff_compare_preprocessed has no arena
 * parameter in the frozen header, so — exactly like the compile and
 * process layers — each call owns ONE internal per-call SC_Arena
 * (stack control block, mmap-backed pages) that carries both
 * normalized token streams. The arena is destroyed on every exit
 * path; nothing escapes the call.
 *
 * Oracle policy (architecture sections 11 and 19.5): a reference
 * compiler is never an infallible oracle. A byte difference is
 * ORACLE_MISMATCH (evidence); ORACLE_INCONCLUSIVE is returned when
 * the comparison cannot even be performed (malformed inputs or an
 * internal normalization failure), which the runner resolves to
 * UNRESOLVED, never to a failure.
 */

#include "testing/differential/oracle.h"
#include "testing/include/ctest.h"

#include "scstd/arena.h"
#include "scstd/base.h"
#include "scstd/memory.h"

#include <stddef.h>

#define DIFF_ARENA_INITIAL_HINT ((size_t)4096u)
#define DIFF_ARENA_RETENTION_HINT ((size_t)8192u)

/* ------------------------------------------------------------------ */
/* Chunk-wise SC_Buffer equality                                       */
/* ------------------------------------------------------------------ */

/*
 * sc_buffer_bytes documents a first-chunk-only view, so equality is
 * implemented against the chunk chains themselves. Lengths are the
 * authoritative totals (SC_Buffer.length).
 */
static bool diff_lengths_equal(const SC_Buffer *a, const SC_Buffer *b)
{
    return a->length == b->length;
}

static bool diff_chunks_equal(const SC_Buffer *a, const SC_Buffer *b)
{
    const SC_BufferChunk *ca = a->first;
    const SC_BufferChunk *cb = b->first;

    while (ca != NULL && cb != NULL) {
        size_t remaining_a = ca->used;
        size_t remaining_b = cb->used;
        size_t offset_a = 0u;
        size_t offset_b = 0u;

        while (remaining_a != 0u && remaining_b != 0u) {
            size_t span = (remaining_a < remaining_b) ? remaining_a
                                                      : remaining_b;

            if (sc_memcmp(ca->data + offset_a, cb->data + offset_b,
                          span) != 0) {
                return false;
            }
            offset_a += span;
            offset_b += span;
            remaining_a -= span;
            remaining_b -= span;
        }
        if (remaining_a != 0u || remaining_b != 0u) {
            return false; /* chunk-used boundaries cannot line up */
        }
        ca = ca->next;
        cb = cb->next;
    }
    return ca == NULL && cb == NULL;
}

static bool diff_buffers_equal(const SC_Buffer *a, const SC_Buffer *b)
{
    return diff_lengths_equal(a, b) && diff_chunks_equal(a, b);
}

/* ------------------------------------------------------------------ */
/* ctest.h entry points                                                */
/* ------------------------------------------------------------------ */

OracleDecision diff_compare_preprocessed(const DiffInputs *inputs)
{
    SC_Arena arena;
    SC_Buffer candidate;
    SC_Buffer reference;
    bool ok;

    if (inputs == NULL ||
        (inputs->candidate_output == NULL &&
         inputs->candidate_size != 0u) ||
        (inputs->reference_output == NULL &&
         inputs->reference_size != 0u)) {
        return ORACLE_INCONCLUSIVE;
    }

    if (sc_arena_init(&arena, DIFF_ARENA_INITIAL_HINT,
                      DIFF_ARENA_RETENTION_HINT) != SC_OK) {
        return ORACLE_INCONCLUSIVE;
    }

    if (sc_buffer_init(&candidate, &arena, 0u) != SC_OK ||
        sc_buffer_init(&reference, &arena, 0u) != SC_OK) {
        sc_arena_destroy(&arena);
        return ORACLE_INCONCLUSIVE;
    }

    ok = ct_normalize_tokens(inputs->candidate_output,
                             inputs->candidate_size, &candidate) &&
         ct_normalize_tokens(inputs->reference_output,
                             inputs->reference_size, &reference);

    if (!ok) {
        /* Arena exhaustion or invalid input bytes: no comparison is
         * possible, so no evidence exists (never a failure). */
        sc_arena_destroy(&arena);
        return ORACLE_INCONCLUSIVE;
    }

    {
        OracleDecision decision =
            diff_buffers_equal(&candidate, &reference)
                ? ORACLE_MATCH
                : ORACLE_MISMATCH;

        sc_arena_destroy(&arena);
        return decision;
    }
}

OracleDecision diff_compare_exit_codes(int candidate, int reference)
{
    /*
     * Exit status comparison is an exact value comparison of the two
     * captured statuses (the compiler process's exit code, or the
     * executed program's exit code — the caller supplies the right
     * stage; architecture section 19.3 keeps the stages separate).
     * Signal-terminated children have no exit status: the caller
     * represents them distinctly and never reaches this comparison.
     */
    return (candidate == reference) ? ORACLE_MATCH : ORACLE_MISMATCH;
}

OracleDecision diff_compare_stdout(const DiffInputs *inputs)
{
    if (inputs == NULL ||
        (inputs->candidate_output == NULL &&
         inputs->candidate_size != 0u) ||
        (inputs->reference_output == NULL &&
         inputs->reference_size != 0u)) {
        return ORACLE_INCONCLUSIVE;
    }

    /*
     * Program stdout is compared as exact bytes (architecture
     * section 11 runtime comparison): no normalization, no linemarker
     * handling. A size difference alone is a mismatch.
     */
    if (inputs->candidate_size != inputs->reference_size) {
        return ORACLE_MISMATCH;
    }
    if (inputs->candidate_size == 0u) {
        return ORACLE_MATCH;
    }
    return (sc_memcmp(inputs->candidate_output, inputs->reference_output,
                      inputs->candidate_size) == 0)
               ? ORACLE_MATCH
               : ORACLE_MISMATCH;
}
