/*
 * testing/reduction/minimize.c — the two delta-debugging kernels
 * (architecture section 13; result_store.h reduce_testcase).
 *
 * Line stage: Zeller-style ddmin over the line-start table. Chunk
 * sizes halve (n/2 down to 1); any accepted deletion resets the
 * granularity to 2 and recomputes the line table, so the kernel runs
 * to the line stage's fixed point.
 *
 * Character stage: ddmin inside each surviving line's byte span
 * (the span includes the terminating '\n', so newline deletion —
 * which merges two lines — is an ordinary character reduction). A
 * sweep walks all lines with a running shift so earlier deletions
 * keep later spans correct; sweeps repeat until one accepts nothing.
 *
 * Both kernels verify the predicate through reduce_try_delete after
 * every candidate change and only ever shrink work->current. They
 * never touch the input file and never classify anything.
 */

#include "testing/reduction/reduction_internal.h"

#include <stddef.h>

/*
 * One ddmin pass over a byte span [start, *end_io): tries deleting
 * every chunk at every halving granularity; on accept shrinks the
 * span by the deleted length and restarts at granularity 2. Returns
 * the number of accepted deletions; *end_io ends at the final span
 * end (the caller derives how many bytes this line lost).
 */
static size_t minimize_span(ReduceWork *work, size_t start,
                            size_t *end_io, size_t line_index)
{
    size_t accepted = 0u;

    for (;;) {
        size_t span = *end_io - start;
        size_t granularity = 2u;
        bool progressed = false;

        if (span == 0u) {
            break;
        }
        for (;;) {
            size_t chunk = span / granularity;
            bool accepted_here = false;

            if (chunk < 1u) {
                chunk = 1u;
            }
            for (size_t i = 0u; i < span; i += chunk) {
                size_t j = i + chunk;

                if (j > span) {
                    j = span;
                }
                if (reduce_try_delete(work, start + i, start + j,
                                      "char", line_index)) {
                    *end_io -= (j - i);
                    ++accepted;
                    accepted_here = true;
                    break;
                }
            }
            if (accepted_here) {
                progressed = true;
                break; /* restart at granularity 2 on the new span */
            }
            if (chunk == 1u) {
                break; /* fixed point for this span */
            }
            granularity *= 2u;
        }
        if (!progressed) {
            break;
        }
    }
    return accepted;
}

size_t minimize_lines(ReduceWork *work)
{
    size_t accepted_total = 0u;

    if (work == NULL) {
        return 0u;
    }
    for (;;) {
        size_t count = 0u;
        const size_t *starts = reduce_line_starts(work, &count);
        size_t granularity = 2u;
        bool sweep_progress = false;

        if (starts == NULL || count == 0u) {
            break;
        }
        for (;;) {
            size_t chunk = count / granularity;
            bool accepted_here = false;

            if (chunk < 1u) {
                chunk = 1u;
            }
            for (size_t i = 0u; i < count; i += chunk) {
                size_t j = i + chunk;
                size_t start = starts[i];
                size_t end;

                if (j > count) {
                    j = count;
                }
                end = (j < count) ? starts[j] : work->current.length;
                if (reduce_try_delete(work, start, end, "line", i)) {
                    accepted_here = true;
                    break;
                }
            }
            if (accepted_here) {
                ++accepted_total;
                sweep_progress = true;
                break; /* recompute the line table, restart ddmin */
            }
            if (chunk == 1u) {
                break; /* line fixed point */
            }
            granularity *= 2u;
        }
        if (!sweep_progress) {
            break;
        }
    }
    return accepted_total;
}

size_t minimize_characters(ReduceWork *work)
{
    size_t accepted_total = 0u;

    if (work == NULL) {
        return 0u;
    }
    for (;;) {
        size_t count = 0u;
        const size_t *starts = reduce_line_starts(work, &count);
        size_t shift = 0u;
        size_t sweep_accepted = 0u;

        if (starts == NULL || count == 0u) {
            break;
        }
        for (size_t k = 0u; k < count; ++k) {
            size_t start = starts[k] - shift;
            size_t end =
                ((k + 1u < count) ? starts[k + 1u]
                                  : work->current.length) -
                shift;
            size_t end_before = end;
            size_t accepted = minimize_span(work, start, &end, k);

            sweep_accepted += accepted;
            /* Bytes this line lost shift every later span left. */
            shift += end_before - end;
        }
        accepted_total += sweep_accepted;
        if (sweep_accepted == 0u) {
            break; /* character fixed point */
        }
    }
    return accepted_total;
}
