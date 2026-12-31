#ifndef TESTING_REDUCTION_REDUCTION_INTERNAL_H
#define TESTING_REDUCTION_REDUCTION_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "scstd/arena.h"
#include "scstd/buffer.h"
#include "testing/include/result_store.h"

/*
 * Reduction layer internals (architecture section 13; result_store.h
 * owns the frozen public contract). Shared by reducer.c (the public
 * reduce_testcase driver: file I/O, logging, pass control), minimize.c
 * (the two in-memory delta-debugging kernels), and predicates.c (the
 * file-content predicate driver used by the self tests and by the
 * future compile-based predicates).
 *
 * Memory discipline: no malloc/calloc/realloc/free, no stdio, no OS
 * headers. ONE per-call arena set (three small scstd arenas, stack
 * control blocks) per reduce_testcase call:
 *   - keep:  long-lived bytes (current best candidate, log path);
 *   - trial: contiguous candidate staging blocks, mark/rewound per
 *            trial (the frozen predicate takes one flat pointer);
 *   - lines: line-start tables, reset per recompute.
 * The input file is only ever read; the reducer writes output_path
 * and the log (output_path + ".log").
 *
 * Reduction NEVER classifies: it changes bytes, not verdicts
 * (result_store.h; section 13: a minimized unresolved mismatch is
 * still unresolved).
 */

/* Three arenas per call; small hints keep small reductions cheap. */
#define REDUCE_ARENA_INITIAL_HINT ((size_t)4096u)
#define REDUCE_ARENA_RETENTION_HINT ((size_t)8192u)

/* Default pass bound when max_passes == 0 (result_store.h contract). */
#define REDUCE_DEFAULT_PASSES ((uint32_t)32u)

/*
 * Work state shared by reducer.c and minimize.c. current holds the
 * best-so-far bytes; every deletion trial is staged as ONE contiguous
 * block in the trial arena, handed to the predicate, and only copied
 * into current after the predicate accepts it (the result_store.h
 * invariant: the predicate is verified after every accepted
 * reduction).
 */
typedef struct {
    SC_Arena keep;              /* current buffer + log path owner */
    SC_Arena trial;             /* candidate blocks (mark/rewind) */
    SC_Arena lines;             /* line tables (reset per recompute) */
    SC_Buffer current;          /* best candidate so far */
    const ReductionPredicate *predicate; /* borrowed, may be NULL */
    const char *log_path;       /* borrowed from keep arena */
    bool log_ok;                /* false once a log append failed */
    char empty_byte;            /* stable pointer for empty candidates */
    size_t predicate_calls;
    size_t accepted_count;
} ReduceWork;

/* Copies length bytes of buffer starting at offset into dst (which
 * must hold length bytes). current is chunked (sc_buffer_bytes
 * documents a first-chunk-only view), so kernels copy spans out. */
void reduce_copy_span(const SC_Buffer *buffer, size_t offset,
                      size_t length, char *dst);

/*
 * Builds the line-start table of work->current in work->lines
 * (resetting that arena first). *count_out receives the line count
 * (0 for an empty current); returns the starts array (work->lines
 * owned) or NULL on arena exhaustion. The array stays valid until
 * the next call. A "line" is [start, next start): its terminating
 * '\n' belongs to it, so deleting lines [i, j) removes exactly the
 * byte range [starts[i], starts[j]) (or the end for j == count).
 */
const size_t *reduce_line_starts(ReduceWork *work, size_t *count_out);

/*
 * One deletion trial: candidate = current minus the byte range
 * [start, end), staged as one contiguous trial-arena block and handed
 * to the predicate. On accept, current is updated to the candidate
 * and true is returned; the trial block is rewound either way. `what`
 * ("line"/"char") and line_index feed the reduction log.
 */
bool reduce_try_delete(ReduceWork *work, size_t start, size_t end,
                       const char *what, size_t line_index);

/*
 * Delta-debugging kernels (minimize.c). Each runs its stage to that
 * stage's fixed point (Zeller-style ddmin: chunk sizes halve, any
 * accepted deletion resets the granularity) and returns the number
 * of accepted reductions. Every accepted trial strictly shrinks the
 * byte count, so both kernels terminate.
 */
size_t minimize_lines(ReduceWork *work);
size_t minimize_characters(ReduceWork *work);

/* ------------------------------------------------------------------ */
/* File-content predicate driver (predicates.c)                        */
/* ------------------------------------------------------------------ */

/*
 * Drives a candidate through the filesystem exactly like the real
 * pipeline (the future compile-based predicate stages the candidate
 * on disk before invoking a compiler): writes the candidate bytes to
 * scratch_path, loads the file back, and calls check with the loaded
 * contents and length. Used by the reduction self tests; loading is
 * platform_read_file with the capture ownership release path.
 */
typedef struct {
    const char *scratch_path;   /* borrowed; candidate staging file */
    bool (*check)(const char *contents, size_t length, void *context);
    void *check_context;
} FileContentDriver;

/*
 * ReductionPredicate.accept adapter for FileContentDriver. context
 * must point at the driver. Tolerates the empty candidate (length 0):
 * an empty scratch file loads back as (data, 0).
 */
bool file_content_driver_accept(const char *candidate_source,
                               size_t length, void *context);

/*
 * Fills predicate as the adapter for driver and returns true; false
 * on invalid arguments. driver itself is caller storage.
 */
bool file_content_predicate_init(ReductionPredicate *predicate,
                                 FileContentDriver *driver,
                                 const char *scratch_path,
                                 bool (*check)(const char *contents,
                                               size_t length,
                                               void *context),
                                 void *check_context);

#endif
