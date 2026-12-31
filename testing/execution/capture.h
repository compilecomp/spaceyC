#ifndef TESTING_EXECUTION_CAPTURE_H
#define TESTING_EXECUTION_CAPTURE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Process output ownership protocol (the testing layer's only owned
 * memory channel; no malloc/calloc/realloc/free and no stdio exists
 * anywhere under testing/).
 *
 * The protocol, implemented in capture.c and consumed by
 * testing/execution/process.c, testing/compiler/compiler.c, and
 * testing/execution/workspace.c:
 *
 *  - process_spawn and the pool allocate ONE internal SC_Arena per
 *    spawned process, created with sc_arena_init(arena, 0, 0). The
 *    SC_Arena control block cannot live inside the mappings it owns,
 *    so it lives in a small CaptureOwner record mapped through
 *    platform_internal_map (the same allocation channel scstd/arena.c
 *    uses internally; one page per process, unmapped when the last
 *    stream is released).
 *
 *  - Every owned buffer (stdout_data, stderr_data, a compiler result
 *    copy, a workspace command record) is arena storage preceded
 *    IMMEDIATELY by an internal OutHeader { SC_Arena *owner;
 *    size_t live_count; }: the data pointer is (char *)(header + 1),
 *    so destruction recomputes the header from the data pointer alone.
 *
 *  - live_count is the number of owned streams the arena had when
 *    this buffer was created (2 for a process output, 1 for every
 *    single-stream owner). Release decrements the header's count and
 *    the owner's authoritative countdown; the countdown is shared
 *    state, so it lives in the CaptureOwner (two adjacent headers
 *    cannot share one size_t). The arena and the owner page are
 *    destroyed when the countdown reaches zero: exactly when BOTH
 *    streams of a process output have been released, in any order.
 *
 *  - Data buffers grow through a doubling window managed in the
 *    arena: the first window is 4 KiB, each growth doubles the
 *    capacity and copies the committed bytes forward (sc_memcpy; the
 *    superseded windows stay behind as dead arena storage and die
 *    with the arena). Growth never exceeds the capture bound; at the
 *    bound the drain loop keeps reading into a discard buffer so a
 *    full pipe can never deadlock the child, and truncation is
 *    recorded, never silent.
 *
 * The OutHeader layout is private to capture.c. Consumers release
 * buffers through capture_owned_destroy only, and each owned pointer
 * is released exactly once (process_output_destroy zeroes the record,
 * so a well behaved caller cannot double release).
 */

typedef struct CaptureOwner CaptureOwner;

/* Maps the owner record and initializes its ONE arena with hints
 * (0, 0). NULL when the mapping or the arena init fails (callers
 * treat NULL as ENOMEM). */
CaptureOwner *capture_owner_create(void);

/* Destroys the owner unconditionally (cancel paths where no buffer
 * was ever finalized). Safe on NULL. */
void capture_owner_destroy(CaptureOwner *owner);

/* Arena allocation on the owner's arena (pool slot tables, argv
 * vectors, adapter scratch). NULL on exhaustion/invalid alignment. */
void *capture_owner_alloc(CaptureOwner *owner, size_t size,
                          size_t alignment);
void *capture_owner_alloc_zero(CaptureOwner *owner, size_t size,
                               size_t alignment);

/* ------------------------------------------------------------------ */
/* Doubling capture window                                             */
/* ------------------------------------------------------------------ */

typedef struct {
    char *window;       /* live [OutHeader][data window] allocation;
                           NULL before the first captured byte */
    size_t capacity;    /* data bytes in the live window */
    size_t total;       /* bytes committed so far */
    size_t max_bytes;   /* capture bound; SIZE_MAX unbounded */
    bool truncated;     /* bytes were discarded at the bound */
} CaptureBuffer;

/* max_bytes == 0 captures nothing; any arriving byte sets truncated
 * (the drain loop must keep reading to avoid pipe deadlock). */
void capture_buffer_init(CaptureBuffer *buffer, size_t max_bytes);

/* Free space in the live window; grows the window (4 KiB start,
 * doubling, copy on growth, never beyond max_bytes) when it is full.
 * Returns NULL only when the bound leaves no space or the arena is
 * exhausted; *space_out receives the writable byte count. */
char *capture_buffer_space(CaptureBuffer *buffer, CaptureOwner *owner,
                           size_t *space_out);

/* Commits n bytes previously exposed by capture_buffer_space
 * (n <= space). */
void capture_buffer_commit(CaptureBuffer *buffer, size_t n);

/* Bytes captured so far. */
size_t capture_buffer_total(const CaptureBuffer *buffer);

/*
 * Publishes the captured bytes as ONE owned buffer: writes the
 * OutHeader in front of the live window (no copy: the window already
 * sits behind its header slot), NUL terminates (the terminator is not
 * counted in *size_out), and registers the stream on the owner. An
 * empty capture allocates a header plus one terminator byte. Returns
 * NULL on arena exhaustion (nothing registered). The dead windows
 * from growth are not released (they die with the arena).
 */
char *capture_buffer_finalize(CaptureBuffer *buffer, CaptureOwner *owner,
                              size_t *size_out);

/* ------------------------------------------------------------------ */
/* Owned-buffer protocol helpers                                       */
/* ------------------------------------------------------------------ */

/* Copies size bytes into one new owned buffer of owner (NUL
 * terminated; the terminator is not counted in size). Registers the
 * stream on the owner. NULL on arena exhaustion. */
char *capture_owned_copy(CaptureOwner *owner, const char *data,
                         size_t size);

/*
 * Releases one owned buffer returned by capture_buffer_finalize or
 * capture_owned_copy: recomputes the OutHeader from the data pointer,
 * decrements the header's live_count and the owner's countdown, and
 * destroys the arena + owner record when the countdown reaches zero
 * (for a process output that is exactly the moment both streams have
 * been released). Safe on NULL; a pointer whose header was already
 * released is a no-op while its arena is still alive.
 */
void capture_owned_destroy(char *buffer);

#endif
