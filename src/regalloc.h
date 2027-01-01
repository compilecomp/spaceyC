#ifndef SPACEYC_REGALLOC_H
#define SPACEYC_REGALLOC_H

#include "scstd/base.h"
#include "instruction.h"
#include "target.h"

/*
 * Generic target described online register allocation (design
 * sections 5.5, 9.12; milestones M5.2 and M5.3).
 *
 * The baseline allocator is online and operates on the existing
 * live SC_Value descriptors. It builds no interference graph, no
 * virtual register chains, no whole function allocation plan, and
 * NO separate register ownership table (design 5.5.1; section 15:
 * duplicate register-ownership state is forbidden in the baseline
 * allocator). The live descriptors supplied by the caller (the
 * expression engine's operand set) are the authoritative occupancy
 * record: a candidate conflicts when the target description says
 * its view overlaps a resource held by a live value (design
 * 5.5.4).
 *
 * Discovery (design 5.5.3): candidates are enumerated from the
 * active target description by sequential class scan; the
 * allocator allocates no candidate array and retains only the
 * current best candidate and its cost. For each candidate it
 * checks class legality, view width, reserved and ABI state,
 * conflict against live values, and spillability.
 *
 * Demand driven spilling (design 5.5.5, M5.3): when no legal
 * unoccupied candidate exists and a legal spill can free one, the
 * allocator enumerates legally spillable live values, computes
 * spill and reload costs from target metadata, selects the lowest
 * cost victim with a deterministic tie break (lowest resource id),
 * allocates or reuses a spill slot from the spool, emits the spill
 * store through the selector, updates the victim's descriptor to
 * the spill location, and retries selection. A spilled value is
 * reloaded when a later operation needs it in a resource; the
 * descriptor is updated after reload. Spill slots are reused only
 * after the prior value's lifetime ends (the caller releases
 * descriptors; released slots return to the spool free structure).
 *
 * Failure behavior (design 5.5.8): no guessing. Unknown target
 * constraints or unsupported classes reject the request. Resource
 * exhaustion is a controlled SC_OUT_OF_MEMORY; a live value is
 * never dropped or treated as dead. There is no fixed spill count
 * or live value ceiling.
 *
 * Complexity (design 5.5.7): O(1) selection state, O(R x V) scan
 * work per request, deliberately trading scan time for memory. No
 * auxiliary table proportional to R or V is added.
 *
 * Storage: the allocator owns a small fixed state (the retained
 * best candidate, counters) plus nothing dynamic; all dynamic
 * objects (spill slots, emitted records) live in the caller's
 * spool. One allocator instance is bound to one spool and one
 * description.
 */

typedef struct SC_RegAlloc SC_RegAlloc;

/*
 * Creates the allocator bound to spool (borrowed) and target
 * (borrowed; the spool's description). scratch is a caller owned
 * arena borrowed for transient selection state. NULL outputs are
 * rejected. Returns SC_OK, or SC_OUT_OF_MEMORY when the fixed
 * state cannot be initialized, SC_INVALID_ARGUMENT on NULL
 * arguments.
 */
SC_Status sc_regalloc_create(SC_RegAlloc **out, SC_Spool *spool,
                             const SC_TargetDesc *target,
                             SC_Arena *scratch);

void sc_regalloc_destroy(SC_RegAlloc *alloc);

/*
 * Requests one resource for a value of width_bytes (1, 2, 4, or 8
 * in the initial profile; other widths are rejected as unsupported
 * with SC_ERROR and a diagnostic left to the caller). want_resource
 * is 0 for a free choice within the width's class, or a specific
 * resource id when the selected rule constrains the result
 * (division results arrive in a fixed family; the selector passes
 * the rule's result_resource). A specific want is honored only
 * when it is class legal and can be made free (kept values are
 * never spilled; conflicting non kept values are spill
 * candidates).
 *
 * live is the caller's array of live value descriptors EXCLUDING
 * the value being placed (the expression engine's remaining operand
 * set). Values whose kind is SC_LOC_REGISTER occupy their
 * resource; values in other locations do not constrain the choice.
 * PASS WRITABLE STORAGE: the allocator updates a spilled victim's
 * descriptor IN PLACE on this array (kind becomes SC_LOC_STACK;
 * location and u.slot carry the spill slot id; type_id, flags, and
 * the node fields are preserved; no other entry is ever written)
 * — the descriptor IS the occupancy record (design 5.5.4), so the
 * mutation must survive in the caller's own storage. The declared
 * const SC_Value * is the frozen signature; the one sanctioned
 * write path is documented in regalloc.c (resolution 2). Dropping
 * the const is a later revision.
 *
 * keep_mask names operand positions (indices into live) that must
 * remain in their current resources: a victim is never a kept
 * position. Values not in keep_mask are spill candidates only when
 * the operation can legally spill them (the caller marks values
 * that cannot move, such as operands already bound to an emitted
 * instruction slot this reduction, through keep_mask).
 *
 * On success *out_resource holds the chosen resource id and
 * SC_OK is returned. The request itself emits no instructions;
 * spill and reload instructions are emitted as part of the
 * request only when spilling is required (through the callback
 * below, so the selector remains the only emitter).
 *
 * Statuses: SC_OK; SC_LIMIT_EXCEEDED when the description has no
 * legal class for the width; SC_OUT_OF_MEMORY when no legal
 * candidate exists and no legal spill can free one (a controlled
 * resource diagnostic, design 5.5.5), or when scratch growth
 * fails; SC_INVALID_ARGUMENT on NULL or a zero width.
 */
SC_Status sc_regalloc_request(SC_RegAlloc *alloc, uint8_t width_bytes,
                              SC_ResourceId want_resource,
                              const SC_Value *live, size_t live_count,
                              const uint8_t *keep_mask,
                              SC_ResourceId *out_resource);

/*
 * Reload callback protocol: sc_regalloc_request may need to emit a
 * spill store or a reload load. To keep the selector the single
 * emitter (design 3.2 module boundaries), the caller registers one
 * move callback before the first request. The allocator invokes
 * emit_move(target, width, dst_resource_or_SLOT, src) for each
 * spill or reload it needs:
 *
 *   spill:  dst is a spill slot (SC_LOC_STACK value descriptor
 *           whose location is the slot id), src is the register
 *           resource id of the victim
 *   reload: dst is a register resource id, src is a spill slot
 *
 * The callback returns SC_OK or the failure status, which the
 * allocator propagates unchanged. The callback receives the
 * allocator's own scratch context (the selector instance).
 */
typedef SC_Status (*SC_RegAllocMoveFn)(void *context,
                                       uint8_t width_bytes,
                                       const SC_Value *dst,
                                       const SC_Value *src);

SC_Status sc_regalloc_set_move_emitter(SC_RegAlloc *alloc,
                                       SC_RegAllocMoveFn emit_move,
                                       void *context);

/*
 * Statistics for --stats (design 10.3): resource candidates
 * examined, spills emitted, reloads emitted. The spool's spill
 * slot counters (allocation, reuse, peak) come from the spool.
 */
uint64_t sc_regalloc_stat_candidates(const SC_RegAlloc *alloc);
uint64_t sc_regalloc_stat_spills(const SC_RegAlloc *alloc);
uint64_t sc_regalloc_stat_reloads(const SC_RegAlloc *alloc);

/*
 * Test and audit hooks (design 9.12 correspondence tests): the
 * last request's scan diagnostics. selection_steps is the number
 * of candidate examinations in the last request; spill_victims is
 * the number of live values considered spillable in the last
 * request. Both are zero after create.
 */
uint32_t sc_regalloc_last_scan_steps(const SC_RegAlloc *alloc);
uint32_t sc_regalloc_last_victims(const SC_RegAlloc *alloc);

#endif
