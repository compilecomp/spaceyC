/*
 * testing/execution/capture.c — the process output ownership protocol
 * and the doubling capture window (process.h / compiler.h consumers).
 *
 * The protocol is documented in capture.h. Implementation notes:
 *
 *  - One CaptureOwner per spawned process (or compile call / workspace
 *    record): a whole anonymous page holding the SC_Arena control
 *    block and the authoritative live-stream countdown. The arena
 *    itself is initialized with hints (0, 0): one page to start,
 *    default retention, exactly as the ownership design specifies.
 *
 *  - Every owned buffer is preceded IMMEDIATELY by the internal
 *    OutHeader { SC_Arena *owner; size_t live_count; }. owner points
 *    at the first member of the CaptureOwner record (the SC_Arena),
 *    so the owner record is reachable from the data pointer alone and
 *    the header carries no OS and no forward-declared types. The
 *    header's live_count is the stream count at creation and is
 *    decremented on release; the owner's countdown is the shared
 *    authority (two headers cannot share one size_t), and the arena
 *    dies when it reaches zero — i.e. when both streams of a process
 *    output have been released, in any order.
 *
 *  - The capture window doubles (4 KiB start, copy on growth) and
 *    every window allocation reserves the OutHeader slot in front of
 *    the data, so finalize publishes the buffer with zero copies.
 *    Superseded windows stay behind in the arena as dead storage and
 *    are reclaimed with it.
 */

#include "testing/execution/capture.h"

#include "scstd/arena.h"
#include "scstd/base.h"
#include "scstd/memory.h"
#include "testing/platform/platform_internal.h"

#include <stddef.h>

/* ------------------------------------------------------------------ */
/* Owner record (one per spawned process / compile call)               */
/* ------------------------------------------------------------------ */

struct CaptureOwner {
    SC_Arena arena;         /* the ONE arena per process (hints 0, 0);
                               FIRST MEMBER: OutHeader.owner points at
                               it, and (CaptureOwner *)header->owner is
                               the owner record (first-member alias) */
    size_t mapped_bytes;    /* owner page length (for unmap) */
    size_t live_count;      /* owned streams still live (authoritative) */
};

CaptureOwner *capture_owner_create(void)
{
    size_t page = sc_arena_page_size();
    size_t mapped = sizeof(CaptureOwner);
    CaptureOwner *owner;

    if (!sc_checked_align_up(mapped, page, &mapped)) {
        return NULL;
    }

    owner = (CaptureOwner *)platform_internal_map(mapped);
    if (owner == NULL) {
        return NULL;
    }

    owner->mapped_bytes = mapped;
    owner->live_count = 0u;

    if (sc_arena_init(&owner->arena, 0u, 0u) != SC_OK) {
        platform_internal_unmap(owner, mapped);
        return NULL;
    }
    return owner;
}

void capture_owner_destroy(CaptureOwner *owner)
{
    if (owner == NULL) {
        return;
    }
    sc_arena_destroy(&owner->arena);
    platform_internal_unmap(owner, owner->mapped_bytes);
}

void *capture_owner_alloc(CaptureOwner *owner, size_t size,
                          size_t alignment)
{
    if (owner == NULL) {
        return NULL;
    }
    return sc_arena_alloc(&owner->arena, size, alignment);
}

void *capture_owner_alloc_zero(CaptureOwner *owner, size_t size,
                               size_t alignment)
{
    if (owner == NULL) {
        return NULL;
    }
    return sc_arena_alloc_zero(&owner->arena, size, alignment);
}

/* ------------------------------------------------------------------ */
/* OutHeader (private; every owned buffer is preceded by it)           */
/* ------------------------------------------------------------------ */

typedef struct OutHeader {
    SC_Arena *owner;    /* &owner->arena (first member: the record base) */
    size_t live_count;  /* streams of this arena at creation; decremented
                           on release */
} OutHeader;

#define CAPTURE_HEADER_ALIGNMENT ((size_t)16u)

/* Owner record from a header's owner pointer (first-member alias). */
static CaptureOwner *capture_header_owner(OutHeader *header)
{
    return (CaptureOwner *)(void *)header->owner;
}

/*
 * Allocates one owned buffer ([OutHeader][capacity bytes][NUL slot]),
 * registers it on the owner (authoritative countdown + 1), records
 * the stream count in the header, and returns the data pointer. The
 * header's live_count/owner fields are NOT written here when the
 * buffer is a growth window (register_at_finalize does that); pass
 * register_now = true for finished buffers.
 */
static char *capture_alloc_stream(CaptureOwner *owner, size_t capacity,
                                  bool register_now)
{
    OutHeader *header;
    char *data;
    size_t total;

    if (owner == NULL) {
        return NULL;
    }
    if (!sc_checked_add(sizeof(OutHeader), capacity, &total)) {
        return NULL;
    }
    if (!sc_checked_add(total, (size_t)1u, &total)) {
        return NULL;
    }

    header = (OutHeader *)sc_arena_alloc(&owner->arena, total,
                                         CAPTURE_HEADER_ALIGNMENT);
    if (header == NULL) {
        return NULL;
    }
    data = (char *)(void *)(header + 1);
    data[capacity] = '\0';

    if (register_now) {
        header->owner = &owner->arena;
        header->live_count = owner->live_count + 1u;
        owner->live_count += 1u;
    } else {
        header->owner = NULL; /* growth window: finalized later */
        header->live_count = 0u;
    }
    return data;
}

char *capture_owned_copy(CaptureOwner *owner, const char *data,
                         size_t size)
{
    char *out = capture_alloc_stream(owner, size, true);

    if (out == NULL) {
        return NULL;
    }
    if (size != 0u && data != NULL) {
        (void)sc_memcpy(out, data, size);
    }
    return out;
}

void capture_owned_destroy(char *buffer)
{
    OutHeader *header;
    CaptureOwner *owner;

    if (buffer == NULL) {
        return;
    }
    header = (OutHeader *)(void *)(buffer - sizeof(OutHeader));
    if (header->owner == NULL) {
        return; /* already released (or never finalized) */
    }
    owner = capture_header_owner(header);
    header->owner = NULL; /* poison: a repeat release is a no-op */
    if (header->live_count != 0u) {
        header->live_count -= 1u;
    }
    if (owner->live_count != 0u) {
        owner->live_count -= 1u;
        if (owner->live_count == 0u) {
            capture_owner_destroy(owner);
        }
    } else {
        /* Counting underflow would mean an unregistered buffer was
         * released; destroy anyway so the storage can never leak. */
        capture_owner_destroy(owner);
    }
}

/* ------------------------------------------------------------------ */
/* Doubling capture window                                             */
/* ------------------------------------------------------------------ */

#define CAPTURE_FIRST_WINDOW ((size_t)4096u)

void capture_buffer_init(CaptureBuffer *buffer, size_t max_bytes)
{
    buffer->window = NULL;
    buffer->capacity = 0u;
    buffer->total = 0u;
    buffer->max_bytes = max_bytes;
    buffer->truncated = false;
}

size_t capture_buffer_total(const CaptureBuffer *buffer)
{
    return buffer->total;
}

/*
 * Grows the window: doubles the capacity (4 KiB start), clamps the
 * new capacity to the capture BOUND (the window holds the already
 * committed bytes plus the new space, so the clamp is against
 * max_bytes, never against the remaining allowance), allocates the
 * new [header slot][window], and copies the committed bytes forward.
 * The old window stays behind as dead arena storage. Returns false
 * when doubling would overflow, the bound leaves no growth, or the
 * arena cannot serve the allocation.
 */
static bool capture_grow(CaptureBuffer *buffer, CaptureOwner *owner)
{
    size_t capacity = CAPTURE_FIRST_WINDOW;
    char *window;

    if (buffer->window != NULL) {
        if (buffer->capacity > (SIZE_MAX >> 1)) {
            return false; /* doubling would overflow */
        }
        capacity = buffer->capacity * 2u;
    }
    if (buffer->max_bytes != SIZE_MAX && capacity > buffer->max_bytes) {
        capacity = buffer->max_bytes;
    }
    if (buffer->window != NULL && capacity <= buffer->capacity) {
        return false; /* at the bound with no room left to add */
    }

    window = capture_alloc_stream(owner, capacity, false);
    if (window == NULL) {
        return false;
    }
    if (buffer->total != 0u) {
        (void)sc_memcpy(window, buffer->window, buffer->total);
    }
    buffer->window = window;
    buffer->capacity = capacity;
    return true;
}

char *capture_buffer_space(CaptureBuffer *buffer, CaptureOwner *owner,
                           size_t *space_out)
{
    if (space_out != NULL) {
        *space_out = 0u;
    }
    if (buffer->max_bytes != SIZE_MAX &&
        buffer->total >= buffer->max_bytes) {
        return NULL; /* bound reached (also covers max_bytes == 0) */
    }
    if (buffer->window != NULL && buffer->total < buffer->capacity) {
        if (space_out != NULL) {
            *space_out = buffer->capacity - buffer->total;
        }
        return buffer->window + buffer->total;
    }
    if (!capture_grow(buffer, owner)) {
        return NULL;
    }
    if (space_out != NULL) {
        *space_out = buffer->capacity - buffer->total;
    }
    return buffer->window + buffer->total;
}

void capture_buffer_commit(CaptureBuffer *buffer, size_t n)
{
    if (n > buffer->capacity - buffer->total) {
        return; /* invalid commit: rejected, nothing changes */
    }
    buffer->total += n;
}

char *capture_buffer_finalize(CaptureBuffer *buffer, CaptureOwner *owner,
                              size_t *size_out)
{
    OutHeader *header;
    char *data;

    if (buffer->window == NULL) {
        /* Nothing was captured (or the bound was zero): publish an
         * empty owned buffer so the caller always receives both
         * streams of the protocol. */
        data = capture_alloc_stream(owner, 0u, true);
        if (data == NULL) {
            return NULL;
        }
        if (size_out != NULL) {
            *size_out = 0u;
        }
        return data;
    }

    data = buffer->window;
    data[buffer->total] = '\0';
    header = (OutHeader *)(void *)(data - sizeof(OutHeader));
    header->owner = &owner->arena;
    header->live_count = owner->live_count + 1u;
    owner->live_count += 1u;

    if (size_out != NULL) {
        *size_out = buffer->total;
    }
    return data;
}
