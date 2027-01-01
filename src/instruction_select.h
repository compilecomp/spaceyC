#ifndef SPACEYC_INSTRUCTION_SELECT_H
#define SPACEYC_INSTRUCTION_SELECT_H

#include "scstd/base.h"
#include "instruction.h"
#include "target.h"
#include "regalloc.h"

/*
 * Online instruction selection (design sections 5.6, 9.13;
 * milestone M5).
 *
 * Selection happens during expression reduction. The selector is
 * single pass, syntax directed, and reduction time (design 5.6.1).
 * It MUST NOT construct or retain expression trees, selection DAGs,
 * candidate instruction sequences, alternative plans, cost tables,
 * or dynamic programming tables. For each reduction it receives
 * the semantic operation, result type, operand descriptors, and
 * sequencing constraints, enumerates applicable target rules
 * without materializing a candidate list, checks legality
 * (operand compatibility, legal conversions, encodability,
 * immediate ranges, register constraints), retains only the best
 * rule identity and cost, acquires resources through the generic
 * allocator, performs demand driven spilling or legalization only
 * when required, and emits concrete records directly into the
 * canonical spool (design 5.6.3). The result is one compact
 * SC_Value (design 2.4).
 *
 * Cost ordering (design 5.6.4) is the deterministic lexicographic
 * policy: semantics and ABI correctness first, then constraints,
 * then fewer acquired resources, less spill traffic, fewer
 * emitted records, smaller encodings, then rule identity as the
 * tie breaker. This is a low memory online selector, not a claim
 * of globally optimal code.
 *
 * Evaluation order (design 5.6.5): operand identity and order are
 * preserved; operands are never reordered to reduce register
 * pressure. Commutativity is recorded in the description but is
 * not exercised by the M5 selector.
 *
 * Legalization (design 5.6.6): when an operation has no direct
 * legal form (for example an immediate outside the encodable
 * range), the description provides the legalization rule (a full
 * width immediate materialization). Legalization emits directly to
 * the spool and retains no intermediate sequence.
 *
 * Failure behavior (design 5.6.7): with no supported legal rule
 * the caller diagnoses a precise unsupported operation; a legal
 * rule whose resource acquisition fails propagates the controlled
 * resource error. The selector never emits an approximate
 * sequence and never uses an untracked allocation path.
 *
 * Storage: the selector owns fixed counters plus the borrowed
 * spool, allocator, and description; selector_scratch (design 4.4)
 * is the caller's arena used for transient rule decoding only. One
 * selector instance is bound to one spool.
 */

typedef struct SC_Selector SC_Selector;

/*
 * Creates the selector bound to spool (borrowed), alloc (borrowed,
 * bound to the same spool), and target (borrowed). scratch is
 * borrowed. The selector registers itself as the allocator's move
 * emitter so spills and reloads are selected and emitted through
 * the same rule path (design 3.2: the selector is the only
 * emitter).
 */
SC_Status sc_selector_create(SC_Selector **out, SC_Spool *spool,
                             SC_RegAlloc *alloc,
                             const SC_TargetDesc *target,
                             SC_Arena *scratch);

void sc_selector_destroy(SC_Selector *sel);

/*
 * Selects and emits one semantic operation. a and b are the operand
 * descriptors (b may be NULL for unary operations; for binary
 * operations both must be present and fully reduced). result_type
 * is the C type id of the operation result (from the type table);
 * width_bytes is the operation width (1, 2, 4, or 8). For memory
 * operands (a->kind == SC_LOC_MEMORY with SC_VALUE_LVALUE clear on
 * the value being loaded) the LOAD and STORE semantic operations
 * move data between memory and resources; arithmetic rules accept
 * register or immediate operands and load memory operands through
 * an internal load first (one extra emitted record; the rule's
 * recipe remains the authority for the arithmetic itself).
 *
 * On success the operands are consumed: their resources are
 * released to the caller's live set (the caller drops the
 * descriptors) and *out_value receives the result descriptor with
 * kind SC_LOC_REGISTER (or SC_LOC_IMMEDIATE when the operation was
 * constant folded by the expression engine before this call; the
 * selector is never called with two immediate operands).
 *
 * live and keep_mask are the engine's held values OUTSIDE a and
 * b (the operand stack below the two being combined, plus any
 * value the engine holds across this emission, such as a
 * conditional operator's true arm result). The selector forwards
 * them to every allocator request as the occupancy record (design
 * 5.5.4: the live descriptors are the authority; a request never
 * grants a resource conflicting with a live value, and spills only
 * non kept entries). keep_mask is a parallel byte array over live;
 * NULL means nothing is kept. live may be NULL when live_count is
 * 0. The values in live are NOT consumed by the reduction, but
 * they ARE mutable occupancy records: the allocator updates a
 * spilled victim's descriptor IN PLACE (kind becomes SC_LOC_STACK;
 * location and u.slot carry the spill slot id), and the selector
 * propagates that mutation into the caller's array — pass
 * WRITABLE storage and read the descriptors back after the call
 * (a spilled held value no longer claims its register). The
 * declared const is the frozen signature; the one sanctioned write
 * is the documented escape (regalloc.c resolution 2 and the
 * selector's H1 write-back protocol in instruction_select.c's
 * file header).
 *
 * label_id is used only by SC_SEMOP_BRANCH and SC_SEMOP_JUMP. For
 * SC_SEMOP_BRANCH the comparison semantics come from the operand
 * flags (signed or unsigned) and the rule's condition maps the
 * semantic compare to the target condition code; a and b are the
 * compared values and no result value is produced (out_value may
 * be NULL for branch and jump).
 *
 * Statuses: SC_OK; SC_ERROR when no legal rule exists for the
 * operation and operand forms (the caller diagnoses the unsupported
 * operation with its own diagnostic site), or when a request's
 * live window would overflow the selector's fixed bound (a
 * defensive description growth check); SC_LIMIT_EXCEEDED when the
 * allocator rejects a rule constrained result resource — the
 * DIV/MOD result family blocked by a kept conflict, or a
 * description lacking the width's class (regalloc.h's request
 * statuses; the caller diagnoses the resource failure);
 * SC_OUT_OF_MEMORY on resource or scratch failure; SC_INVALID_ARGUMENT
 * on NULL arguments or an unknown semantic operation.
 */
SC_Status sc_selector_emit(SC_Selector *sel, SC_SemanticOp op,
                           uint32_t result_type, uint8_t width_bytes,
                           const SC_Value *a, const SC_Value *b,
                           uint32_t label_id,
                           const SC_Value *live, size_t live_count,
                           const uint8_t *keep_mask,
                           SC_Value *out_value);

/*
 * Convenience emitters built on sc_selector_emit for control flow
 * glue driven by the expression engine (design 2.4: short circuit
 * operators and the conditional operator emit branches and labels).
 * sc_selector_emit_jump appends one unconditional branch record
 * targeting label_id. sc_selector_emit_branch emits the selected
 * compare-and-branch sequence for a signed or unsigned relational
 * or equality operation (op is one of the SC_SEMOP_CMP_* values;
 * is_unsigned selects the condition mapping).
 */
SC_Status sc_selector_emit_jump(SC_Selector *sel, uint32_t label_id);
SC_Status sc_selector_emit_branch(SC_Selector *sel, SC_SemanticOp op,
                                  bool is_unsigned, uint8_t width_bytes,
                                  const SC_Value *a, const SC_Value *b,
                                  uint32_t label_id,
                                  const SC_Value *live, size_t live_count,
                                  const uint8_t *keep_mask);

/*
 * Moves or stores the value of a into the specific location the
 * engine already holds (dst: a register resident or spilled held
 * value). This is the merge service for the expression engine's
 * control flow glue (design 2.4): the materialization of a short
 * circuit result into the result register under the else label,
 * and the false arm merge of the conditional operator. dst is not
 * re-allocated: the engine owns it; live and keep_mask are the
 * engine's other held values for the internal materialization
 * request when a is an immediate. On success *out_value describes
 * the merged value at dst's location. A register dst receives a
 * register move (or the immediate materialization directly); a
 * spilled dst receives a store into its slot.
 */
SC_Status sc_selector_emit_merge(SC_Selector *sel,
                                 const SC_Value *dst,
                                 uint8_t width_bytes,
                                 const SC_Value *a,
                                 const SC_Value *live,
                                 size_t live_count,
                                 const uint8_t *keep_mask,
                                 SC_Value *out_value);

/*
 * Statistics for --stats (design 10.3): rules examined, rules
 * selected, legalization sequences emitted.
 */
uint64_t sc_selector_stat_rules_examined(const SC_Selector *sel);
uint64_t sc_selector_stat_rules_selected(const SC_Selector *sel);
uint64_t sc_selector_stat_legalizations(const SC_Selector *sel);

#endif
