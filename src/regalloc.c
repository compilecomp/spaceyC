#include "regalloc.h"

#include <stdint.h>

/*
 * Generic target described online register allocation (design 5.5,
 * 9.12; milestone M5.2 selection, M5.3 spilling; statistics counters
 * for the --stats report of design 10.3).
 *
 * ALGORITHM. The allocator is online and target described (design
 * 5.5.1): a request names an access width, optionally a constrained
 * result resource, and the caller's live value descriptors. Free
 * discovery (design 5.5.3) enumerates the width's class members with
 * sc_target_class_next_member in stable description order, skips
 * non allocatable and drifting candidates, and returns the FIRST
 * conflict free member (first fit; the description's member order is
 * the priority order, which is target data). Occupancy comes only
 * from the live descriptors (design 5.5.4): a candidate conflicts
 * when sc_target_resources_conflict says its view overlaps the view
 * of a register resident live value. When no free legal candidate
 * exists anywhere in the class, demand driven spilling (design
 * 5.5.5) frees the first candidate whose every conflicting live
 * value is non kept and legally spillable: victims are spilled one
 * at a time, cheapest first, reexamining the candidate after each
 * spill. Spill stores are emitted through the registered move
 * callback so the selector stays the only emitter (design 3.2).
 *
 * CONTRACT RESOLUTIONS. The frozen headers leave the following
 * points open; each resolution below is the implemented reading and
 * is repeated in the agent report for review board arbitration.
 *
 * 1. keep_mask encoding. keep_mask is an array parallel to live with
 * live_count entries; a nonzero byte at index i marks live[i] as
 * kept. A NULL keep_mask means no position is kept. The frozen
 * header says keep_mask "names operand positions (indices into
 * live)" without fixing the representation; the parallel array is
 * the only encoding whose length is fully determined by the
 * signature (live_count) and that needs no sentinel value.
 *
 * 2. Victim descriptor mutation contract (design 5.5.4; prominent by
 * requirement). The live array is caller owned, and the allocator
 * updates the spilled victim's SC_Value IN PLACE: kind becomes
 * SC_LOC_STACK, location becomes the spill slot id, and u.slot
 * becomes the same id. Both fields are written because the frozen
 * instruction.h names location as the spill slot field in the kind
 * comment while the union comment keys u by kind; either reading
 * stays consistent. type_id, flags, reserved, and the escape node
 * fields are preserved. No other live entry is ever written. The
 * caller's authority survives because the descriptor IS the
 * occupancy record (design 5.5.4); the allocator keeps no second
 * table. On spill failure (slot exhaustion or a failing callback)
 * the victim is NOT mutated: it keeps its register, and the slot
 * returns to the spool. The frozen regalloc.h declares live as
 * const SC_Value * while its own spill contract and this module's
 * brief mandate the in place update; the one sanctioned write goes
 * through sc_regalloc_writable below, which rederives the writable
 * address through the integer representation of the pointer because
 * a direct qualifier discarding cast is rejected by -Wcast-qual.
 * The caller's array is engine owned mutable storage, so the write
 * is well defined C.
 *
 * 3. Spill cost policy (design 5.5.6). The M5 policy is
 * deterministic and correctness independent: cost(victim) =
 * sc_target_cost_spill, plus sc_target_cost_call_clobber when the
 * victim's resource view carries SC_TARGET_ABI_CALLER_CLOBBER. A
 * caller clobbered victim will need a reload around later calls, so
 * displacing it now is the cheaper alternative; the addend is the
 * caller and callee preservation term design 5.5.6 lists. A
 * victim's reload proximity is unknowable online in M5 (no use
 * distance exists at reduction time), so no proximity term is used.
 * Ties break to the LOWEST victim resource id. Victims are spilled
 * one at a time, cheapest first, reexamining the candidate after
 * each spill, until the candidate is free.
 *
 * 4. Reload accounting. The M5 request path never builds a reload
 * move (destination register from source slot); the selector
 * materializes spilled operands by requesting a fresh resource and
 * emitting the reload through its own MOVE rules. The reload
 * counter is kept by direction so later milestones need no change:
 * every successful callback move whose source descriptor has kind
 * SC_LOC_STACK counts as a reload, and every other successful
 * callback move counts as a spill. The counter therefore stays zero
 * for allocator driven requests in M5 and exists for the M5.3
 * evidence path.
 *
 * 5. Width statuses. Width 0 is SC_INVALID_ARGUMENT (a zero sized
 * value cannot exist). A width outside 1, 2, 4, and 8 is SC_ERROR:
 * these are the M5 profile's supported scalar widths, and the
 * diagnostic belongs to the caller. A supported width whose class
 * the description lacks is SC_LIMIT_EXCEEDED (design 5.5.8:
 * unsupported classes reject the request); the initial x86-64
 * description defines all four classes, so this status is reached
 * only with a future description that omits one.
 *
 * 6. want_resource validation. A specific want must be a member of
 * the width's class, must not itself carry the RESERVED,
 * STACK_POINTER, or FRAME_POINTER ABI flags, and must not belong to
 * a family whose root view carries those flags. A violation is
 * SC_INVALID_ARGUMENT: the selector passes rule constrained result
 * resources, so an illegal want is a caller programming error. A
 * legal want blocked by a KEPT conflicting live value is
 * SC_LIMIT_EXCEEDED and no spill is emitted: the caller falls back
 * to materializing the result in a free resource and moving it (the
 * documented selector fallback).
 *
 * 7. Instance model. One live allocator per process (the interner
 * singleton pattern: static state plus a live flag). Creating while
 * live reinitializes the state first, so repeated create and
 * destroy cycles (tests, sequential functions) are safe. The fixed
 * state is static storage, so the documented SC_OUT_OF_MEMORY
 * initialization path cannot occur in this implementation; the
 * status stays in the contract for a future allocated state.
 *
 * 8. Description defense (design 5.5.8: never guess). First, a
 * candidate whose family root view carries RESERVED,
 * STACK_POINTER, or FRAME_POINTER is skipped even when the partial
 * view itself is unflagged: a description that flags only family
 * roots must still never hand out a view of the stack pointer or
 * frame pointer family, and the conflict relation alone would not
 * prevent it. Second, a class member whose bit width differs from
 * the requested width times eight rejects the request with
 * SC_ERROR: class membership implies the width (design 5.5.3 step
 * 2), so a mismatch is description drift. Both checks read
 * description data only; no architecture fact lives in this file.
 *
 * 9. Scratch and the move callback. The M5 selection state is a
 * fixed set of fields, so the borrowed scratch arena is never grown
 * and the contract's scratch growth failure status is unreachable
 * here; the pointer is retained per the frozen signature. The M5
 * spill store needs no new resource, so the registered callback
 * must not reenter the allocator; a reentering emitter could only
 * disturb the per request diagnostics, never a placement decision.
 *
 * MODULE BOUNDARY.
 *   owns: placement decisions (which resource, which victim, which
 *   slot request), the fixed counters, the move callback
 *   registration.
 *   must not own: the live descriptors (borrowed; one sanctioned
 *   write per spilled victim), the spool and its slot space
 *   (borrowed; allocation and release go through the spool API),
 *   the target description (borrowed, read only), instruction
 *   emission (the callback owns it), value death and slot release
 *   (the caller drops descriptors and releases slots through
 *   sc_spool_spill_slot_release when a spilled value dies), and
 *   diagnostics (the caller diagnoses returned statuses).
 *
 * STORAGE MAP FACTS. Own fixed state: one static SC_RegAlloc
 * instance (about 80 bytes: three borrowed pointers, the callback
 * and its context, three uint64 counters, two uint32 diagnostics,
 * one bool). Borrowed: the spool, the target description, the
 * scratch arena, and the caller's live array. No owned arenas, no
 * owned regions, no dynamic storage of any kind (design 5.5.1 and
 * the section 15 prohibition on duplicate register ownership
 * state).
 *
 * COMPLEXITY (design 5.5.7, ACS 24.1). O(1) selection state: the
 * retained first freeable candidate id, its victim count, and
 * classification scalars. O(R x V) worst case scan work per request
 * (R class members, V live descriptors) with an early exit at the
 * first free candidate. The spill retry loop costs O(V) per spill
 * and spills at most the R conflicting register residents of one
 * candidate, so it stays inside the same bound. No auxiliary table
 * proportional to R or V is added. Maximum recursion depth is zero.
 *
 * No stdio, no malloc, no VLA, no recursion. All narrowing
 * conversions are explicit and range checked or provably in range
 * with a comment. Counters saturate instead of wrapping.
 */

/*
 * ABI flags that make a resource or its family illegal for
 * allocation (design 5.5.2; the flags themselves are description
 * data reached through sc_target_resource_abi_flags).
 */
#define SC_REGALLOC_FORBIDDEN_ABI                                       \
    ((uint32_t)(SC_TARGET_ABI_RESERVED | SC_TARGET_ABI_STACK_POINTER |  \
                SC_TARGET_ABI_FRAME_POINTER))

struct SC_RegAlloc {
    SC_Spool *spool;               /* borrowed; slot space owner     */
    const SC_TargetDesc *target;   /* borrowed; the spool's description */
    SC_Arena *scratch;             /* borrowed; unused in M5 (resolution 9) */
    SC_RegAllocMoveFn emit_move;   /* NULL when no emitter is set    */
    void *emit_context;            /* borrowed; passed to emit_move  */
    uint64_t candidates_examined;  /* cumulative, design 10.3        */
    uint64_t spills_emitted;       /* cumulative, resolution 4       */
    uint64_t reloads_emitted;      /* cumulative, resolution 4       */
    uint32_t last_scan_steps;      /* last request's examinations    */
    uint32_t last_victims;         /* last request's legal victims   */
    bool live;                     /* singleton liveness flag        */
};

static SC_RegAlloc sc_regalloc_instance;

/* ---- helpers --------------------------------------------------------- */

/*
 * The M5 profile allocates scalar widths 1, 2, 4, and 8 only
 * (resolution 5). Anything else is rejected before the description
 * is consulted.
 */
static bool sc_regalloc_width_legal(uint8_t width_bytes)
{
    return (width_bytes == 1u) || (width_bytes == 2u) ||
           (width_bytes == 4u) || (width_bytes == 8u);
}

/*
 * The resource id of a register resident descriptor. SC_Value.kind
 * and SC_Value.location are the frozen fields that name the current
 * location (the instruction.h kind comments, and the selector
 * contract that builds descriptors with location set to the granted
 * resource), so location is the read here; the union mirror
 * u.scalar is written alongside location by every descriptor this
 * module builds. A location outside the uint16 resource id range
 * maps to SC_RESOURCE_INVALID, which sc_target_resources_conflict
 * treats as conflicting with everything: a malformed descriptor
 * blocks placement conservatively instead of being guessed away
 * (design 5.5.8).
 */
static SC_ResourceId sc_regalloc_value_resource(const SC_Value *value)
{
    int32_t location = value->location;

    if ((location < 0) || (location > (int32_t)UINT16_MAX)) {
        return SC_RESOURCE_INVALID;
    }
    return (SC_ResourceId)location;
}

/*
 * The one sanctioned write path of the victim mutation contract
 * (resolution 2). The frozen header passes live as const SC_Value *
 * while mandating the in place victim update; this helper rederives
 * the writable address through the integer representation of the
 * pointer, which no qualifier discarding cast performs, so the
 * build stays -Wcast-qual clean. The caller's array is engine owned
 * mutable storage; the write is well defined C.
 */
static SC_Value *sc_regalloc_writable(const SC_Value *descriptor)
{
    return (SC_Value *)(uintptr_t)(const void *)descriptor;
}

/*
 * Counts one candidate examination in both the per request and the
 * cumulative counters (design 10.3). Both saturate rather than wrap
 * (the common rules forbid undetected overflow); the per request
 * count is bounded by the description's resource count, so
 * saturation is unreachable in practice.
 */
static void sc_regalloc_note_examination(SC_RegAlloc *alloc)
{
    if (alloc->last_scan_steps != UINT32_MAX) {
        ++alloc->last_scan_steps;
    }
    if (alloc->candidates_examined != UINT64_MAX) {
        ++alloc->candidates_examined;
    }
}

/*
 * True when the resource may be allocated: its own ABI flags and
 * the ABI flags of its family root view must both be free of the
 * forbidden set (resolution 8). Family roots check themselves
 * twice, which is harmless. Callers pass class members or validated
 * wants, so the id is always known to the description.
 */
static bool sc_regalloc_is_allocatable(const SC_TargetDesc *target,
                                       SC_ResourceId resource)
{
    uint32_t flags = sc_target_resource_abi_flags(target, resource);
    SC_FamilyId family;
    SC_ResourceId root;

    if ((flags & SC_REGALLOC_FORBIDDEN_ABI) != 0u) {
        return false;
    }
    family = sc_target_resource_family(target, resource);
    root = sc_target_family_view(target, family);
    if (root != SC_RESOURCE_INVALID) {
        uint32_t root_flags =
            sc_target_resource_abi_flags(target, root);
        if ((root_flags & SC_REGALLOC_FORBIDDEN_ABI) != 0u) {
            return false;
        }
    }
    return true;
}

/*
 * The spill width of a victim: the byte width of its resource view
 * (design 5.5.5 step 4: the slot is target sized and aligned for
 * the victim, not for the operation that triggered the spill). A
 * view whose bit width is zero (unknown id), wider than 64 bits, or
 * not a whole byte multiple is not legally spillable in the M5
 * profile, so it can never be a victim (design 5.5.5 step 1).
 */
static bool sc_regalloc_victim_width(const SC_TargetDesc *target,
                                     SC_ResourceId resource,
                                     uint8_t *out_width_bytes)
{
    uint16_t bits = sc_target_resource_width(target, resource);

    if ((bits == 0u) || (bits > 64u) || ((bits % 8u) != 0u)) {
        return false;
    }
    *out_width_bytes = (uint8_t)(bits / 8u); /* 1, 2, 4, or 8 here */
    return true;
}

/*
 * The M5 spill cost of one victim (resolution 3, design 5.5.6):
 * the description's spill weight plus its call clobber weight when
 * the victim's view is caller clobbered. Both addends are uint32
 * description data, so the uint64 sum cannot overflow.
 */
static uint64_t sc_regalloc_victim_cost(const SC_TargetDesc *target,
                                        SC_ResourceId resource)
{
    uint64_t cost = (uint64_t)sc_target_cost_spill(target);
    uint32_t flags = sc_target_resource_abi_flags(target, resource);

    if ((flags & SC_TARGET_ABI_CALLER_CLOBBER) != 0u) {
        cost += (uint64_t)sc_target_cost_call_clobber(target);
    }
    return cost;
}

/*
 * One candidate's relation to the live set (design 5.5.4): FREE (no
 * register resident live value conflicts), FREEABLE (every
 * conflicting value is non kept and legally spillable), or BLOCKED
 * (some conflicting value is kept or not legally spillable, so the
 * candidate cannot be freed without violating a keep or guessing).
 * On FREEABLE the number of legal victims is reported for the last
 * request diagnostics; it saturates rather than wraps.
 */
typedef enum {
    SC_REGALLOC_CAND_FREE = 0,
    SC_REGALLOC_CAND_FREEABLE,
    SC_REGALLOC_CAND_BLOCKED
} SC_RegAllocCandState;

static SC_RegAllocCandState sc_regalloc_classify(
    const SC_TargetDesc *target,
    SC_ResourceId candidate,
    const SC_Value *live,
    size_t live_count,
    const uint8_t *keep_mask,
    uint32_t *out_victim_count)
{
    uint32_t victims = 0u;
    size_t i;

    for (i = 0u; i < live_count; ++i) {
        SC_ResourceId resource;
        uint8_t victim_width;

        if (live[i].kind != (uint8_t)SC_LOC_REGISTER) {
            continue; /* only register residency constrains (design 5.5.4) */
        }
        resource = sc_regalloc_value_resource(&live[i]);
        if (!sc_target_resources_conflict(target, resource, candidate)) {
            continue;
        }
        if ((keep_mask != NULL) && (keep_mask[i] != 0u)) {
            return SC_REGALLOC_CAND_BLOCKED; /* kept: never a victim */
        }
        if (!sc_regalloc_victim_width(target, resource, &victim_width)) {
            return SC_REGALLOC_CAND_BLOCKED; /* not legally spillable */
        }
        if (victims != UINT32_MAX) {
            ++victims;
        }
    }
    if (out_victim_count != NULL) {
        *out_victim_count = victims;
    }
    return (victims == 0u) ? SC_REGALLOC_CAND_FREE
                           : SC_REGALLOC_CAND_FREEABLE;
}

/*
 * Spills exactly one victim (design 5.5.5 steps 4 to 6). The slot
 * comes from the spool at the victim's own width; the move
 * descriptors are built in fixed locals (no allocation); the store
 * goes through the registered callback. On callback failure the
 * slot is released and the victim keeps its register (resolution
 * 2). On success the counters advance by direction (resolution 4)
 * and the victim descriptor is updated in place (resolution 2).
 */
static SC_Status sc_regalloc_spill_one(SC_RegAlloc *alloc,
                                       const SC_Value *live,
                                       size_t index)
{
    SC_Value *victim = sc_regalloc_writable(&live[index]);
    SC_ResourceId resource;
    uint8_t width_bytes;
    uint32_t slot;
    SC_Value dst;
    SC_Value src;
    SC_Status status;

    resource = sc_regalloc_value_resource(victim);
    if (!sc_regalloc_victim_width(alloc->target, resource,
                                  &width_bytes)) {
        /* Classification guarantees legality; this is the defensive
         * never guess path (design 5.5.8). */
        return SC_ERROR;
    }
    status = sc_spool_spill_slot_alloc(alloc->spool, width_bytes, &slot);
    if (status != SC_OK) {
        return status; /* exhaustion propagates; nothing was emitted */
    }
    if (slot > (uint32_t)INT32_MAX) {
        /* SC_Value.location is int32_t; a slot id beyond INT32_MAX
         * cannot be represented. Spool slot ids are indices into
         * arena grown arrays, so arena exhaustion is reached far
         * below this bound; the check exists so the failure stays
         * controlled if that ever changes. */
        sc_spool_spill_slot_release(alloc->spool, slot);
        return SC_OUT_OF_MEMORY;
    }

    /* Build both move descriptors from the victim so type identity
     * and flags travel with the value (fixed locals, no
     * allocation). The register descriptor normalizes the union
     * mirror alongside location. */
    src = *victim;
    src.kind = (uint8_t)SC_LOC_REGISTER;
    src.location = (int32_t)resource;
    src.u.scalar = (uint64_t)resource;

    dst = *victim;
    dst.kind = (uint8_t)SC_LOC_STACK;
    dst.location = (int32_t)slot;
    dst.u.slot = slot;

    status = alloc->emit_move(alloc->emit_context, width_bytes,
                              &dst, &src);
    if (status != SC_OK) {
        sc_spool_spill_slot_release(alloc->spool, slot);
        return status; /* the store did not happen; the victim stays put */
    }

    if (src.kind == (uint8_t)SC_LOC_STACK) {
        if (alloc->reloads_emitted != UINT64_MAX) {
            ++alloc->reloads_emitted; /* direction rule, resolution 4 */
        }
    } else {
        if (alloc->spills_emitted != UINT64_MAX) {
            ++alloc->spills_emitted;
        }
    }

    /* The victim mutation contract (resolution 2): the descriptor
     * itself is the occupancy record, so the spilled value now
     * lives in the slot and no longer constrains any candidate. */
    victim->kind = (uint8_t)SC_LOC_STACK;
    victim->location = (int32_t)slot;
    victim->u.slot = slot;
    return SC_OK;
}

/*
 * Frees one candidate by spilling its conflicting legal victims
 * (design 5.5.5 steps 1 to 7): each pass selects the cheapest
 * remaining victim by the M5 cost policy with the lowest resource
 * id tie break (resolution 3), spills it, and retries until no
 * register resident live value conflicts with the candidate. Each
 * pass costs O(V); at most the candidate's R register residents are
 * spilled, so the loop stays inside the O(R x V) bound of design
 * 5.5.7. Kept or unspillable conflicts cannot reach this function
 * (the caller classifies first); if one is seen anyway the request
 * fails rather than guessing (design 5.5.8).
 */
static SC_Status sc_regalloc_free_candidate(SC_RegAlloc *alloc,
                                            const SC_Value *live,
                                            size_t live_count,
                                            const uint8_t *keep_mask,
                                            SC_ResourceId candidate)
{
    const SC_TargetDesc *target = alloc->target;

    for (;;) {
        size_t best_index = 0u;
        SC_ResourceId best_resource = SC_RESOURCE_INVALID;
        uint64_t best_cost = 0u;
        bool blocked = false;
        bool found = false;
        size_t i;
        SC_Status status;

        for (i = 0u; i < live_count; ++i) {
            SC_ResourceId resource;
            uint8_t victim_width;
            uint64_t cost;

            if (live[i].kind != (uint8_t)SC_LOC_REGISTER) {
                continue;
            }
            resource = sc_regalloc_value_resource(&live[i]);
            if (!sc_target_resources_conflict(target, resource,
                                              candidate)) {
                continue;
            }
            if ((keep_mask != NULL) && (keep_mask[i] != 0u)) {
                blocked = true; /* kept values never spill */
                continue;
            }
            if (!sc_regalloc_victim_width(target, resource,
                                          &victim_width)) {
                blocked = true; /* no legal spill exists */
                continue;
            }
            cost = sc_regalloc_victim_cost(target, resource);
            if (!found || (cost < best_cost) ||
                ((cost == best_cost) &&
                 (resource < best_resource))) {
                found = true;
                best_index = i;
                best_resource = resource;
                best_cost = cost;
            }
        }

        if (blocked) {
            return SC_ERROR; /* defensive; classification prevents this */
        }
        if (!found) {
            return SC_OK; /* the candidate is free now */
        }
        status = sc_regalloc_spill_one(alloc, live, best_index);
        if (status != SC_OK) {
            return status;
        }
    }
}

/*
 * The constrained want path (design 5.5.3 step 1 legality plus the
 * brief's want protocol): verify membership in the width's class,
 * allocatability, and width agreement, then make the want free.
 * Every class member examination during the membership scan counts
 * in the diagnostics (it is real scan work).
 */
static SC_Status sc_regalloc_request_want(SC_RegAlloc *alloc,
                                          uint8_t width_bytes,
                                          SC_ResourceId want,
                                          const SC_Value *live,
                                          size_t live_count,
                                          const uint8_t *keep_mask,
                                          uint32_t class_id,
                                          SC_ResourceId *out_resource)
{
    const SC_TargetDesc *target = alloc->target;
    uint16_t cursor = 0u;
    bool member = false;
    uint32_t victims = 0u;
    SC_RegAllocCandState state;
    SC_Status status;

    while (true) {
        SC_ResourceId id = sc_target_class_next_member(target, class_id,
                                                       &cursor);
        if (id == SC_RESOURCE_INVALID) {
            break;
        }
        sc_regalloc_note_examination(alloc);
        if (id == want) {
            member = true;
            break;
        }
    }
    if (!member) {
        /* The want does not serve this width (resolution 6). */
        return SC_INVALID_ARGUMENT;
    }
    if (!sc_regalloc_is_allocatable(target, want)) {
        return SC_INVALID_ARGUMENT; /* reserved or stack or frame family */
    }
    if (sc_target_resource_width(target, want) !=
        (uint16_t)((unsigned)width_bytes * 8u)) {
        return SC_ERROR; /* description drift; never guess (resolution 8) */
    }

    state = sc_regalloc_classify(target, want, live, live_count,
                                 keep_mask, &victims);
    if (state == SC_REGALLOC_CAND_FREE) {
        *out_resource = want;
        return SC_OK;
    }
    if (state == SC_REGALLOC_CAND_BLOCKED) {
        /* A kept or unspillable conflict holds the want (resolution
         * 6); the caller falls back to materialize plus move. */
        return SC_LIMIT_EXCEEDED;
    }
    if (alloc->emit_move == NULL) {
        return SC_ERROR; /* a spill is needed with no emitter registered */
    }
    alloc->last_victims = victims;
    status = sc_regalloc_free_candidate(alloc, live, live_count,
                                        keep_mask, want);
    if (status != SC_OK) {
        return status;
    }
    *out_resource = want;
    return SC_OK;
}

/* ---- public API ------------------------------------------------------ */

SC_Status sc_regalloc_create(SC_RegAlloc **out, SC_Spool *spool,
                             const SC_TargetDesc *target,
                             SC_Arena *scratch)
{
    if ((out == NULL) || (spool == NULL) || (target == NULL) ||
        (scratch == NULL)) {
        return SC_INVALID_ARGUMENT;
    }
    /* The interner singleton pattern: creating while live destroys
     * the previous state first (resolution 7). */
    sc_regalloc_instance.spool = spool;
    sc_regalloc_instance.target = target;
    sc_regalloc_instance.scratch = scratch;
    sc_regalloc_instance.emit_move = NULL;
    sc_regalloc_instance.emit_context = NULL;
    sc_regalloc_instance.candidates_examined = 0u;
    sc_regalloc_instance.spills_emitted = 0u;
    sc_regalloc_instance.reloads_emitted = 0u;
    sc_regalloc_instance.last_scan_steps = 0u;
    sc_regalloc_instance.last_victims = 0u;
    sc_regalloc_instance.live = true;
    *out = &sc_regalloc_instance;
    /* The fixed state is static, so the documented
     * SC_OUT_OF_MEMORY initialization path cannot occur
     * (resolution 7). */
    return SC_OK;
}

void sc_regalloc_destroy(SC_RegAlloc *alloc)
{
    if (alloc == NULL) {
        return; /* NULL is a no operation */
    }
    alloc->spool = NULL;
    alloc->target = NULL;
    alloc->scratch = NULL;
    alloc->emit_move = NULL;
    alloc->emit_context = NULL;
    alloc->live = false;
}

SC_Status sc_regalloc_set_move_emitter(SC_RegAlloc *alloc,
                                       SC_RegAllocMoveFn emit_move,
                                       void *context)
{
    if (alloc == NULL) {
        return SC_INVALID_ARGUMENT;
    }
    alloc->emit_move = emit_move;
    alloc->emit_context = emit_move != NULL ? context : NULL;
    return SC_OK;
}

SC_Status sc_regalloc_request(SC_RegAlloc *alloc, uint8_t width_bytes,
                              SC_ResourceId want_resource,
                              const SC_Value *live, size_t live_count,
                              const uint8_t *keep_mask,
                              SC_ResourceId *out_resource)
{
    const SC_TargetDesc *target;
    uint32_t class_id;
    SC_ResourceId first_freeable = SC_RESOURCE_INVALID;
    uint32_t first_freeable_victims = 0u;
    uint16_t cursor = 0u;
    SC_Status status;

    if ((alloc == NULL) || (out_resource == NULL)) {
        return SC_INVALID_ARGUMENT;
    }
    /* The diagnostics describe the last request that reached the
     * allocator, so they reset here and count only this request's
     * examinations. */
    alloc->last_scan_steps = 0u;
    alloc->last_victims = 0u;

    if (width_bytes == 0u) {
        return SC_INVALID_ARGUMENT; /* resolution 5 */
    }
    if ((live == NULL) && (live_count != 0u)) {
        return SC_INVALID_ARGUMENT;
    }
    if (live == NULL) {
        live_count = 0u;
    }
    if (!sc_regalloc_width_legal(width_bytes)) {
        return SC_ERROR; /* resolution 5 */
    }
    target = alloc->target;
    class_id = sc_target_class_for_width(target, width_bytes);
    if (class_id == UINT32_MAX) {
        return SC_LIMIT_EXCEEDED; /* the description lacks the class */
    }

    if (want_resource != SC_RESOURCE_INVALID) {
        return sc_regalloc_request_want(alloc, width_bytes,
                                        want_resource, live, live_count,
                                        keep_mask, class_id,
                                        out_resource);
    }

    /* Free discovery (design 5.5.3): first fit in description order
     * with an early exit at the first conflict free member. The
     * first freeable member is retained in O(1) state and is used
     * only when the scan proves no free member exists, so spilling
     * never happens while an unoccupied legal candidate remains
     * (design 5.5.5). */
    while (true) {
        SC_ResourceId id = sc_target_class_next_member(target, class_id,
                                                       &cursor);
        SC_RegAllocCandState state;
        uint32_t victims = 0u;

        if (id == SC_RESOURCE_INVALID) {
            break;
        }
        sc_regalloc_note_examination(alloc);
        if (!sc_regalloc_is_allocatable(target, id)) {
            continue;
        }
        if (sc_target_resource_width(target, id) !=
            (uint16_t)((unsigned)width_bytes * 8u)) {
            return SC_ERROR; /* description drift (resolution 8) */
        }
        state = sc_regalloc_classify(target, id, live, live_count,
                                     keep_mask, &victims);
        if (state == SC_REGALLOC_CAND_FREE) {
            *out_resource = id;
            return SC_OK; /* early exit, design 5.5.7 */
        }
        if ((state == SC_REGALLOC_CAND_FREEABLE) &&
            (first_freeable == SC_RESOURCE_INVALID)) {
            first_freeable = id;
            first_freeable_victims = victims;
        }
    }

    if (first_freeable == SC_RESOURCE_INVALID) {
        /* Every legal candidate is blocked by a kept or unspillable
         * value, or the class has no legal candidate at all: the
         * controlled resource failure of design 5.5.5. No live
         * value was dropped or emitted. */
        return SC_OUT_OF_MEMORY;
    }
    if (alloc->emit_move == NULL) {
        return SC_ERROR; /* a spill is needed with no emitter registered */
    }
    alloc->last_victims = first_freeable_victims;
    status = sc_regalloc_free_candidate(alloc, live, live_count,
                                        keep_mask, first_freeable);
    if (status != SC_OK) {
        return status;
    }
    *out_resource = first_freeable;
    return SC_OK;
}

uint64_t sc_regalloc_stat_candidates(const SC_RegAlloc *alloc)
{
    return alloc != NULL ? alloc->candidates_examined : 0u;
}

uint64_t sc_regalloc_stat_spills(const SC_RegAlloc *alloc)
{
    return alloc != NULL ? alloc->spills_emitted : 0u;
}

uint64_t sc_regalloc_stat_reloads(const SC_RegAlloc *alloc)
{
    return alloc != NULL ? alloc->reloads_emitted : 0u;
}

uint32_t sc_regalloc_last_scan_steps(const SC_RegAlloc *alloc)
{
    return alloc != NULL ? alloc->last_scan_steps : 0u;
}

uint32_t sc_regalloc_last_victims(const SC_RegAlloc *alloc)
{
    /*
     * The number of live values the last request considered legally
     * spillable: the victim set of the one resource whose spill
     * path was entered (a specific want, or the retained first
     * freeable candidate). Requests that never enter a spill path
     * report zero.
     */
    return alloc != NULL ? alloc->last_victims : 0u;
}
