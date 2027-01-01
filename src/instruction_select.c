#include "instruction_select.h"

#include "scstd/base.h"
#include "instruction.h"
#include "target.h"
#include "regalloc.h"

#include <stddef.h>

/*
 * Online instruction selector (design sections 3.2, 5.6.1 to 5.6.7,
 * 9.13; milestone M5).
 *
 * PURPOSE. sc_selector_emit performs one expression reduction: it
 * receives the semantic operation, the operation width, the operand
 * descriptors, and (for control flow) a label id, enumerates the
 * target description's selector rules without materializing any
 * candidate list (design 5.6.1), retains only the best rule
 * identity and cost (design 5.6.3, 5.5.7), acquires resources
 * through the generic allocator, legalizes operand forms the
 * selected rule cannot take directly, instantiates the rule's
 * emission recipe into concrete spool records, and returns one
 * compact SC_Value for the result (design 2.4). The selector is
 * the only emitter: allocator driven spill stores (and the
 * contractual reload loads) flow back through the registered move
 * callback and the same rule path (design 3.2).
 *
 * RULE SIGNEDNESS VOCABULARY. The frozen src/target.h pins only
 * the four low flag bits of SC_SelectorRule.flags. The description
 * vocabulary extension documented in the generated
 * src/target_x86_64.c header comment and targets/x86_64/README.md
 * defines bit 4 as SIGNED and bit 5 as UNSIGNED: every rule carries
 * at least one, and "the selector matches the operation signedness
 * through them". The two constants below are that schema
 * vocabulary (like SC_RULE_LOC_*), not architecture identities.
 *
 * OPERATION SIGNEDNESS AND THE SC_VALUE_UNSIGNED DERIVATION. The
 * engine sets SC_VALUE_UNSIGNED on every descriptor from the C
 * type sign (the settled cross agent protocol). The selector
 * derives each operation's signedness for rule matching, and the
 * result descriptor's SC_VALUE_UNSIGNED, as follows (the brief's
 * rule 9, restated exactly):
 *   - relational and equality operations (SC_SEMOP_CMP_*): the
 *     result is int, so the result flag is 0; the operation
 *     signedness is the unsigned flag of a or b (the unsigned one
 *     wins, matching the engine's usual conversion convention);
 *   - binary arithmetic (ADD, SUB, MUL, DIV, MOD, AND, OR, XOR):
 *     the operation and result take a OR b, the unsigned one
 *     winning;
 *   - MOVE, LOAD, STORE, NOT, NEG, SHL, SHR, SAR: the operand A
 *     flag alone (the C result type is the promoted left or source
 *     operand's type; the shift count never contributes);
 *   - BRANCH and JUMP produce no value.
 * For a widening MOVE the result keeps the source's flag: that is
 * the handshake the engine relies on when it requests MOVSX versus
 * MOVZX behavior by passing the source flag.
 *
 * WIDENING REGISTER MOVE RESOLUTION (contract ambiguity,
 * documented for the review board). The frozen MOVE rule set
 * contains only same width register and immediate forms, but the
 * engine protocol settles that a MOVE whose result width exceeds
 * the source register's view width selects the sign or zero
 * extending move by the source's SC_VALUE_UNSIGNED flag. The only
 * rules whose recipes are single widening moves are the LOAD
 * extension rules (memory sources). The selector therefore
 * satisfies a widening MOVE by selecting the LOAD rule whose
 * (source class, result class, signedness) match and binding the
 * source register into the rule's source slot in place of the
 * memory operand: the OPCODE and the extension choice stay
 * description data; only the operand binding adapts. Narrowing
 * and same width MOVEs use the ordinary MOVE rules with the source
 * re bound at the destination width (an x86 truncating move reads
 * the low bits of the same family; no description rule is needed).
 *
 * LIVE AND KEEP PROTOCOL (the M5 engine protocol, documented per
 * the brief and the review board's H1 finding). The engine passes
 * its operand stack OUTSIDE a and b as the caller live array with
 * keep_mask NULL (the held values below the two being combined);
 * the selector consumes BOTH operands on success (the header
 * contract), and the held values are never consumed but ARE
 * mutable occupancy records (the H1 write-back protocol below).
 * Each allocator request therefore merges the caller's held
 * values with the reduction's own LOCAL entries, derived from a
 * and b plus synthetic occupancy guards, by three rules:
 *   - an operand whose last reading recipe step lies STRICTLY
 *     AFTER the first result writing step is passed KEPT (the
 *     recipe still needs it; the allocator never spills it and
 *     never grants a conflicting resource);
 *   - an operand whose last reading step IS the first result
 *     writing step (the destructive two operand forms: the ADD
 *     step reads B and writes the result together) is passed KEPT
 *     only when the request is a FREE choice, because only a free
 *     grant could land on the operand's register before the step
 *     reads it; a constrained want is safe without the keep (a
 *     conflicting same step operand either equals the want, which
 *     makes the recipe step an identity copy, or was already
 *     relocated off the fixed set), and keeping it there would
 *     deadlock the constrained request itself;
 *   - a tied rule that writes its result BEFORE the recipe (an
 *     immediate the rule cannot take directly, or a memory A,
 *     materialized into the result, the A preservation MOVE of
 *     the fallback) treats every register
 *     operand the recipe reads as KEPT, keeps the moved A, and
 *     adds the recipe's fixed set as KEPT synthetic REGISTER
 *     guards, because the allocator's only occupancy record is
 *     the live array (design 5.5.4).
 * A consumed operand (the tied destination A of a plain
 * destructive form, an operand read strictly before the first
 * result write) is NOT passed: its register is legitimately
 * reusable. Values in other engine custody are invisible to the
 * selector by the same settled protocol; that is the engine
 * agent's contract.
 *
 * H1 WRITE-BACK PROTOCOL (the review board's finding; the design
 * that keeps O(1) selection state and never drops a mutation).
 * sc_regalloc_request mutates spilled VICTIM descriptors IN PLACE
 * on the array it is given (the regalloc.h live contract): the
 * victim's kind becomes SC_LOC_STACK and location and u.slot carry
 * the spill slot id. The engine's descriptors must therefore SEE
 * that mutation, or a spilled held value keeps claiming a register
 * the allocator reassigned (a miscompile under pressure). sel_request
 * implements three cases: a request with no caller held values
 * passes the local array directly (any mutation lands in this
 * module's live_values storage and is adopted back into the
 * working operand copies at the call sites, sel_adopt_local); a
 * request with no local entries (the common engine case, e.g. a
 * tied immediate materialization under a full operand stack)
 * passes the CALLER's array directly, so in-place mutations land
 * in the engine's own descriptors with no copy at all; a request
 * with both builds the merged copy in scratch, runs the request,
 * and writes BOTH slices back (the caller slice through the
 * sanctioned sel_writable escape, the local slice directly)
 * BEFORE the scratch rewind. The write-back also runs on a failed
 * request: a spill that succeeded before the failure stays
 * recorded. The caller's array is passed to the public API as
 * const SC_Value * (the frozen signature); the engine owns it as
 * mutable storage, and the one sanctioned write path is the same
 * escape regalloc.c documents (resolution 2).
 *
 * TIED DESTINATION SAFETY. A rule whose recipe never reads A
 * through any A bearing source while writing the result is a
 * destructive form: the result reuses A's register (want = A's
 * resource). When such a recipe writes a FIXED resource BEFORE
 * the first result writing step (the variable shift count
 * preload), an A living in that fixed resource's family would be
 * clobbered before the result step consumes it; the tie is then
 * unsafe, the result is a free guarded resource, and one MOVE
 * carries A into it first (counted as a legalization). The M5
 * rule set's instance is the variable shift with its value in
 * the count register's family; the detection reads only recipe
 * sources and the description's conflict relation.
 *
 * STORE PROTOCOL (contract resolution, documented for the review
 * board). The generated STORE rules fix the reading: operand A is
 * the VALUE (a register or immediate; operand_a_locs 1 or 4) and
 * the recipe's SC_RECIPE_OPERAND_MEM_R slot takes the destination
 * memory operand from operand B, the only remaining parameter
 * (the STORE rules' operand_b_locs is 0: B contributes no machine
 * operand slot, only the destination address through u.mem). The
 * spill store the allocator requests follows the same shape. A
 * STORE produces no result descriptor: the engine keeps the
 * stored value's own descriptor when the assignment expression's
 * value is needed, so out_value is left untouched and may be
 * NULL.
 *
 * DIVISOR RELOCATION AND THE RECIPE FIXED SET. A recipe step may
 * write fixed resources (SC_RECIPE_OPERAND_FIXED slots, the rule's
 * result_resource) before the last step that reads operand B. The
 * signed division recipes additionally write the DX family through
 * the zero operand CQO/CDQ step, which the rule schema cannot
 * name; the description expresses that write only through the
 * sibling MOD rule's result_resource (the identical recipe with
 * the remainder as its result; the frozen target.h comment names
 * "the AX:DX pair of division" as the operand_resources use). The
 * selector's fixed set is therefore: every FIXED slot resource of
 * the recipe, the rule's result_resource, and the result_resource
 * of every OTHER rule whose recipe is step by step identical. All
 * are description data; no opcode or register id is assumed. When
 * operand B (a register) conflicts with any member
 * (sc_target_resources_conflict) it is relocated to a fresh
 * resource first, through a MOVE rule, counted as a legalization.
 *
 * WIDTH BINDING (recipe slot widths). A recipe slot width of 0
 * binds the width of the concrete operand at instantiation (the
 * description convention in targets/x86_64/README.md): RESULT at
 * the granted result view width, RESULT_W1/2/4/8 at 1/2/4/8, a
 * register A or B at the operation width unless the step pins a
 * form width (a nonzero FIXED or RESULT_W* slot, the CL count move
 * and the AX preload), a memory operand at its own width unless
 * pinned, IMM at the operation width, LABEL with no width. A
 * register operand binds the view of its descriptor's FAMILY at
 * the slot's access width (a count in a 4 byte view binds the 1
 * byte view of the same family).
 *
 * IMMEDIATE RANGE DATA. The immediate legality check reads
 * sc_target_opcode_imm_range; the current generated projection is
 * vacuous (every slot NONE, a generator gap reported to the
 * orchestrator), so the check carries the documented conservative
 * fallback (see sel_imm_fits): NONE on an IMM_B rule's slot is
 * treated as the sign aware S32 bound. When the generator emits
 * the real range cells the table drives and the fallback is dead.
 *
 * COUNTERS. rules_examined counts every rule row examined for a
 * matching semantic operation (main, materialization, callback
 * enumerations alike). rules_selected counts every selected RULE
 * (one per instantiated recipe, however many records it emits;
 * the spool owns the record counter). legalizations counts every
 * emitted legalization sequence: operand materializations
 * (immediate, memory, spill slot reload), relocations, the tied
 * destination fallback move and the tied safety preservation
 * move, and allocator callback moves (spill stores and
 * contractual reloads, which the allocator also counts by
 * direction in its own counters).
 *
 * MODULE BOUNDARY.
 *   owns: the fixed counters, the borrowed pointers, the move
 *     callback registration (through the allocator).
 *   must not own: the spool, the allocator, the description, the
 *     scratch arena (all borrowed), the operand descriptors (the
 *     engine's; consumed per the header contract), label
 *     allocation (the engine's through the spool), diagnostics
 *     (statuses only; the caller diagnoses).
 *
 * STORAGE: one static selector instance (the interner singleton
 * pattern; one selector per process, bound to one spool and one
 * allocator) plus fixed counters, about 80 bytes. No arena, no
 * allocation, no stdio, no VLAs, no recursion beyond the bounded
 * one level of materialization (a materialization rule takes its
 * operand directly and never needs further materialization).
 */

/* ---------------------------------------------------------------- */
/* Description rule vocabulary (bit 4/5, see file header)            */
/* ---------------------------------------------------------------- */

#define SC_RULE_FLAG_DESC_SIGNED   ((uint16_t)1u << 4)
#define SC_RULE_FLAG_DESC_UNSIGNED ((uint16_t)1u << 5)

/* The live array bound for allocator requests: the schema bounds a
 * recipe at SC_RECIPE_MAX_STEPS steps of three slots, plus the two
 * operands, plus a small sibling margin. Fixed local storage; not
 * a candidate list (design 5.6.1). A request window that would
 * overflow the bound is a controlled SC_ERROR (never a silent
 * drop: a dropped guard would let the allocator grant a resource
 * the recipe clobbers; the M2 review finding). */
#define SEL_LIVE_MAX 16u

/* ---------------------------------------------------------------- */
/* Selector instance                                                 */
/* ---------------------------------------------------------------- */

struct SC_Selector {
    SC_Spool *spool;
    SC_RegAlloc *alloc;
    const SC_TargetDesc *target;
    SC_Arena *scratch;
    uint64_t rules_examined;
    uint64_t rules_selected;
    uint64_t legalizations;
    /* Caller held live values for the emission in progress (the
     * engine's operand stack outside a and b); merged into every
     * allocator request by sel_request. Design 5.5.4: the live
     * descriptors are the occupancy authority. */
    const SC_Value *caller_live;
    size_t caller_live_count;
    const uint8_t *caller_keep;
    bool live;
};

static SC_Selector sc_selector_instance;
static bool sc_selector_instance_live;

/*
 * The one sanctioned write path of the H1 write-back protocol
 * (file header). The public API receives the caller's live array as
 * const SC_Value * (the frozen signature) while the allocator's in
 * place victim mutation must reach the caller's own storage; this
 * helper rederives the writable address through the integer
 * representation of the pointer, which no qualifier discarding
 * cast performs, so the build stays -Wcast-qual clean (the same
 * escape regalloc.c documents as resolution 2). The caller's array
 * is engine owned mutable storage; the write is well defined C.
 */
static SC_Value *sel_writable(const SC_Value *descriptor)
{
    return (SC_Value *)(uintptr_t)(const void *)descriptor;
}

/*
 * One allocator request with the caller's held live values merged
 * in (design 5.5.3/5.5.4: the engine's descriptors are the
 * occupancy record; the selector's local a/b/guard entries are the
 * reduction's own operands). The H1 write-back protocol (file
 * header) has three cases: caller_n == 0 passes the local array
 * directly; local_n == 0 (the common engine case) passes the
 * CALLER's array directly so in-place victim mutations land in the
 * engine's own descriptors; both nonzero build the merged copy in
 * scratch and write both slices back BEFORE the rewind, also on a
 * failed request, so no in-place mutation is ever discarded.
 * local is deliberately writable: the local slice's mutations are
 * handed back through it and adopted into the working operand
 * copies by sel_adopt_local at the call sites. The merged arrays
 * live in the selector scratch for the duration of the request;
 * nothing is ever truncated or dropped.
 */
static SC_Status sel_request(SC_Selector *sel, uint8_t width,
                             SC_ResourceId want,
                             SC_Value *local, size_t local_n,
                             const uint8_t *local_keep,
                             SC_ResourceId *out)
{
    size_t caller_n = sel->caller_live_count;
    size_t total = caller_n + local_n;
    SC_ArenaMark mark;
    SC_Value *merged;
    uint8_t *merged_keep;
    size_t i;
    SC_Status status;

    if (caller_n == 0u) {
        return sc_regalloc_request(sel->alloc, width, want, local,
                                   local_n, local_keep, out);
    }
    if (local_n == 0u) {
        return sc_regalloc_request(sel->alloc, width, want,
                                   sel->caller_live, caller_n,
                                   sel->caller_keep, out);
    }
    mark = sc_arena_mark(sel->scratch);
    merged = (SC_Value *)sc_arena_alloc(
        sel->scratch,
        total * sizeof(SC_Value), _Alignof(SC_Value));
    merged_keep = (uint8_t *)sc_arena_alloc(
        sel->scratch, total * sizeof(uint8_t), _Alignof(uint8_t));
    if (merged == NULL || merged_keep == NULL) {
        (void)sc_arena_rewind(sel->scratch, mark);
        return SC_OUT_OF_MEMORY;
    }
    for (i = 0u; i < caller_n; ++i) {
        merged[i] = sel->caller_live[i];
        merged_keep[i] = (sel->caller_keep != NULL &&
                          sel->caller_keep[i] != 0u)
                             ? 1u
                             : 0u;
    }
    for (i = 0u; i < local_n; ++i) {
        merged[caller_n + i] = local[i];
        merged_keep[caller_n + i] =
            (local_keep != NULL && local_keep[i] != 0u) ? 1u
                                                        : 0u;
    }
    status = sc_regalloc_request(sel->alloc, width, want, merged,
                                 total, merged_keep, out);
    /* H1 write-back (file header): both slices, before the rewind;
     * also on failure, so a spill that succeeded before the failure
     * stays recorded in the caller's descriptors. */
    for (i = 0u; i < caller_n; ++i) {
        sel_writable(sel->caller_live)[i] = merged[i];
    }
    for (i = 0u; i < local_n; ++i) {
        local[i] = merged[caller_n + i];
    }
    (void)sc_arena_rewind(sel->scratch, mark);
    return status;
}

/*
 * Adopts any allocator mutation of a local live entry back into
 * the working operand copy (the H1 write-back protocol, file
 * header). sel_request has already written the request's local
 * slice back into the live_values array; this closes the last gap
 * by refreshing the working copy whose snapshot was placed at
 * slot, with SEL_LIVE_MAX as the "not participating" sentinel.
 * Every local entry is passed KEPT in the M5 keep protocol, so a
 * local entry is never a spill victim today and the adoption is a
 * defensive no-op; the protocol must not depend on that invariant.
 */
static void sel_adopt_local(SC_Value *work, size_t slot,
                            const SC_Value *live_values)
{
    if (slot < SEL_LIVE_MAX) {
        *work = live_values[slot];
    }
}

/* ---------------------------------------------------------------- */
/* Small classification helpers                                      */
/* ---------------------------------------------------------------- */

/* Binary semantic operations require both operands. STORE is
 * special (A is the value, B the memory lvalue) and is listed
 * separately. */
static bool sel_op_is_binary(SC_SemanticOp op)
{
    switch (op) {
    case SC_SEMOP_ADD:
    case SC_SEMOP_SUB:
    case SC_SEMOP_MUL:
    case SC_SEMOP_DIV:
    case SC_SEMOP_MOD:
    case SC_SEMOP_AND:
    case SC_SEMOP_OR:
    case SC_SEMOP_XOR:
    case SC_SEMOP_SHL:
    case SC_SEMOP_SHR:
    case SC_SEMOP_SAR:
    case SC_SEMOP_CMP_LT:
    case SC_SEMOP_CMP_GT:
    case SC_SEMOP_CMP_LE:
    case SC_SEMOP_CMP_GE:
    case SC_SEMOP_CMP_EQ:
    case SC_SEMOP_CMP_NE:
    case SC_SEMOP_BRANCH:
    case SC_SEMOP_STORE:
        return true;
    case SC_SEMOP_MOVE:
    case SC_SEMOP_LOAD:
    case SC_SEMOP_NOT:
    case SC_SEMOP_NEG:
    case SC_SEMOP_JUMP:
        return false;
    default:
        return false;
    }
}

/* Unary operations take exactly A. */
static bool sel_op_is_unary(SC_SemanticOp op)
{
    switch (op) {
    case SC_SEMOP_MOVE:
    case SC_SEMOP_LOAD:
    case SC_SEMOP_NOT:
    case SC_SEMOP_NEG:
        return true;
    default:
        return false;
    }
}

/* Operations whose operands the integer promotions deliver at
 * width 4 or 8 only (design: the M5 arithmetic profile; a narrower
 * call is a caller bug and is rejected with SC_ERROR). MOVE, LOAD
 * and STORE legitimately carry 1 and 2 byte values. */
static bool sel_op_needs_promoted_width(SC_SemanticOp op)
{
    switch (op) {
    case SC_SEMOP_ADD:
    case SC_SEMOP_SUB:
    case SC_SEMOP_MUL:
    case SC_SEMOP_DIV:
    case SC_SEMOP_MOD:
    case SC_SEMOP_AND:
    case SC_SEMOP_OR:
    case SC_SEMOP_XOR:
    case SC_SEMOP_NOT:
    case SC_SEMOP_NEG:
    case SC_SEMOP_SHL:
    case SC_SEMOP_SHR:
    case SC_SEMOP_SAR:
    case SC_SEMOP_CMP_LT:
    case SC_SEMOP_CMP_GT:
    case SC_SEMOP_CMP_LE:
    case SC_SEMOP_CMP_GE:
    case SC_SEMOP_CMP_EQ:
    case SC_SEMOP_CMP_NE:
    case SC_SEMOP_BRANCH:
        return true;
    default:
        return false;
    }
}

static bool sel_width_valid(uint8_t width)
{
    return width == 1u || width == 2u || width == 4u || width == 8u;
}

/* The canonical byte width of a rule type class. ANY_INT is the
 * wildcard (0). BOOL is int ranked: the comparison rules pin
 * result_width 4 in the description, so BOOL fits width 4
 * (documented reading of the frozen enum). */
static uint8_t sel_class_width(SC_RuleTypeClass klass)
{
    switch (klass) {
    case SC_RULE_TYPE_ANY_INT:
        return 0u;
    case SC_RULE_TYPE_INT1:
    case SC_RULE_TYPE_INT8:
        return 1u;
    case SC_RULE_TYPE_INT16:
        return 2u;
    case SC_RULE_TYPE_INT32:
    case SC_RULE_TYPE_BOOL:
        return 4u;
    case SC_RULE_TYPE_INT64:
    case SC_RULE_TYPE_PTR:
        return 8u;
    default:
        return 0u;
    }
}

static bool sel_class_fits(SC_RuleTypeClass klass, uint8_t width)
{
    uint8_t klass_width = sel_class_width(klass);

    if (klass_width == 0u) {
        return true;
    }
    return klass_width == width;
}

/* The bit mask of a width. */
static uint64_t sel_width_mask(uint8_t width)
{
    if (width >= 8u) {
        return ~(uint64_t)0u;
    }
    return ((uint64_t)1u << ((unsigned)width * 8u)) - 1u;
}

/* The register view width of a REGISTER descriptor, in bytes. */
static uint8_t sel_register_width(const SC_TargetDesc *target,
                                  const SC_Value *desc)
{
    uint16_t bits = sc_target_resource_width(
        target, (SC_ResourceId)(uint16_t)desc->location);

    if (bits == 0u || bits > 255u) {
        return 0u;
    }
    return (uint8_t)(bits / 8u);
}

/* ---------------------------------------------------------------- */
/* Immediate range legality                                          */
/* ---------------------------------------------------------------- */

/*
 * True when an immediate value fits the immediate slot of the
 * rule's recipe under the range class the description projects
 * (design 5.6.3 step 3). An IMM64 rule accepts any value. The
 * value bits are interpreted at the operation width (no
 * truncation to the slot width is assumed first): S32 accepts
 * every value whose sign interpretation at its own width lies
 * in the int32 range (the imm32 slots of the M5 rule set sign
 * extend, so a negative constant is encodable and must not be
 * forced through materialization), U32 accepts the zero
 * interpreted value up to 0xffffffff, U64 accepts everything.
 *
 * VACUOUS PROJECTION FALLBACK (contract resolution, documented
 * for the review board). The generated frozen projection
 * (sc_gen_x86_64_imm_ranges, emitted from
 * targets/x86_64/constraints.def) currently carries
 * SC_IMM_RANGE_NONE for every opcode and slot: the generator
 * populates the register width masks but drops the mem/imm cells
 * of the definition file (regeneration is byte identical, so
 * the checked in file and the generator agree; reported to the
 * orchestrator as a generator gap). A NONE projection on a slot
 * a rule itself binds as SC_RECIPE_OPERAND_IMM cannot mean "no
 * immediate is encodable" (the rule set's IMM_B forms would
 * then be unusable and sub 64 bit constants could never move);
 * the selector reads it as missing data and falls back to the
 * S32 sign aware bound, which every sub 64 bit operation width
 * satisfies by construction and which sends out of range 64 bit
 * values through the IMM64 materialization rules. The bound is
 * conservative (over rejection only materializes, which is
 * correct; under rejection would emit unencodable records), and
 * it is dead the moment the generator emits the real ranges.
 */
static bool sel_imm_fits(const SC_TargetDesc *target,
                         const SC_SelectorRule *rule,
                         uint8_t width, uint64_t bits)
{
    SC_ImmRange range = SC_IMM_RANGE_NONE;
    uint64_t value;
    uint64_t mask;
    uint8_t step_index;
    uint8_t slot;

    if ((rule->flags & SC_RULE_FLAG_IMM64) != 0u) {
        return true;
    }
    /* Find the recipe slot that carries the immediate. */
    for (step_index = 0u; step_index < rule->recipe_len
         && step_index < SC_RECIPE_MAX_STEPS; ++step_index) {
        const SC_RecipeStep *step = &rule->recipe[step_index];

        for (slot = 0u; slot < step->operand_count && slot < 3u;
             ++slot) {
            if (step->sources[slot] == SC_RECIPE_OPERAND_IMM) {
                range = sc_target_opcode_imm_range(target,
                                                   step->opcode, slot);
                break;
            }
        }
    }
    mask = sel_width_mask(width);
    value = bits & mask;
    if (range == SC_IMM_RANGE_NONE) {
        /* The vacuous projection fallback (function comment). */
        range = SC_IMM_RANGE_S32;
    }
    switch (range) {
    case SC_IMM_RANGE_S32: {
        uint64_t sign_bit = (mask >> 1u) + 1u;
        int64_t signed_value;

        if ((value & sign_bit) != 0u) {
            /* The value's sign bit at its own width is set. */
            signed_value = (int64_t)(value | ~mask);
        } else {
            signed_value = (int64_t)value;
        }
        return signed_value >= INT64_C(-2147483648)
            && signed_value <= INT64_C(2147483647);
    }
    case SC_IMM_RANGE_U32:
        return value <= UINT64_C(0xffffffff);
    case SC_IMM_RANGE_U64:
        return true;
    case SC_IMM_RANGE_NONE:
    default:
        return false;
    }
}

/* ---------------------------------------------------------------- */
/* Recipe analysis                                                   */
/* ---------------------------------------------------------------- */

/* True when the rule's condition carrying step (the step whose
 * opcode composes with the condition table,
 * sc_target_mnemonic_takes_condition) has the given condition. A
 * rule without such a step matches nothing. */
static bool sel_rule_condition_is(const SC_TargetDesc *target,
                                  const SC_SelectorRule *rule,
                                  uint8_t condition)
{
    uint8_t step_index;

    for (step_index = 0u; step_index < rule->recipe_len
         && step_index < SC_RECIPE_MAX_STEPS; ++step_index) {
        const SC_RecipeStep *step = &rule->recipe[step_index];

        if (sc_target_mnemonic_takes_condition(target,
                                               step->opcode)) {
            return step->condition == condition;
        }
    }
    return false;
}

/* The condition of the rule's condition carrying step, or false
 * when the rule has none. */
static bool sel_rule_condition(const SC_TargetDesc *target,
                               const SC_SelectorRule *rule,
                               uint8_t *out_condition)
{
    uint8_t step_index;

    for (step_index = 0u; step_index < rule->recipe_len
         && step_index < SC_RECIPE_MAX_STEPS; ++step_index) {
        const SC_RecipeStep *step = &rule->recipe[step_index];

        if (sc_target_mnemonic_takes_condition(target,
                                               step->opcode)) {
            *out_condition = step->condition;
            return true;
        }
    }
    return false;
}

/* The 1 based index of the last recipe step reading the given
 * operand source (A or B), or 0 when no step reads it. */
static uint8_t sel_last_read_step(const SC_SelectorRule *rule,
                                  uint8_t source)
{
    uint8_t step_index;
    uint8_t last = 0u;

    for (step_index = 0u; step_index < rule->recipe_len
         && step_index < SC_RECIPE_MAX_STEPS; ++step_index) {
        const SC_RecipeStep *step = &rule->recipe[step_index];
        uint8_t slot;

        for (slot = 0u; slot < step->operand_count && slot < 3u;
             ++slot) {
            if (step->sources[slot] == source) {
                last = (uint8_t)(step_index + 1u);
            }
        }
    }
    return last;
}

/*
 * The 1 based index of the first recipe step that writes the
 * result resource: a step with a RESULT or RESULT_W* slot, or a
 * step with a FIXED slot naming the constrained result resource
 * (the division preload). 0 when nothing writes the result.
 */
static uint8_t sel_first_result_write_step(const SC_SelectorRule *rule,
                                           SC_ResourceId want)
{
    uint8_t step_index;
    uint8_t first = 0u;

    for (step_index = 0u; step_index < rule->recipe_len
         && step_index < SC_RECIPE_MAX_STEPS; ++step_index) {
        const SC_RecipeStep *step = &rule->recipe[step_index];
        uint8_t slot;

        for (slot = 0u; slot < step->operand_count && slot < 3u;
             ++slot) {
            uint8_t src = step->sources[slot];
            bool writes = src == SC_RECIPE_OPERAND_RESULT
                || (src >= SC_RECIPE_OPERAND_RESULT_W1
                    && src <= SC_RECIPE_OPERAND_RESULT_W8)
                || (src == SC_RECIPE_OPERAND_FIXED
                    && want != SC_RESOURCE_INVALID
                    && step->operand_resources[slot] == want);

            if (writes && (first == 0u
                           || step_index + 1u < first)) {
                first = (uint8_t)(step_index + 1u);
            }
        }
    }
    return first;
}

/*
 * True when the rule's recipe is step by step identical to the
 * other rule's recipe (opcodes, conditions, operand counts,
 * sources, widths, and fixed resources). The description encodes
 * the division pair's implicit DX write only through the sibling
 * MOD rule, whose recipe is identical but whose result resource
 * names the remainder (file header).
 */
static bool sel_recipe_identical(const SC_SelectorRule *a,
                                 const SC_SelectorRule *b)
{
    uint8_t step_index;

    if (a->recipe_len != b->recipe_len) {
        return false;
    }
    for (step_index = 0u; step_index < a->recipe_len
         && step_index < SC_RECIPE_MAX_STEPS; ++step_index) {
        const SC_RecipeStep *sa = &a->recipe[step_index];
        const SC_RecipeStep *sb = &b->recipe[step_index];
        uint8_t slot;

        if (sa->opcode != sb->opcode || sa->condition != sb->condition
            || sa->operand_count != sb->operand_count) {
            return false;
        }
        for (slot = 0u; slot < 3u; ++slot) {
            if (sa->sources[slot] != sb->sources[slot]
                || sa->widths[slot] != sb->widths[slot]
                || sa->operand_resources[slot]
                   != sb->operand_resources[slot]) {
                return false;
            }
        }
    }
    return true;
}

/*
 * Tied destination safety (file header): true when the rule's
 * recipe writes a fixed resource BEFORE its first result writing
 * step and that fixed write conflicts with the tied operand A's
 * register (the variable shift count preload into the count
 * register is the M5 instance: an A living in the count
 * register's family would be clobbered before the shift step
 * consumes it). Only fixed slots are considered; the M5 rule set
 * has no earlier step writing through any other source, and the
 * approximation is the conservative direction.
 */
static bool sel_tied_clobber_before_write(
    const SC_SelectorRule *rule, const SC_TargetDesc *target,
    SC_ResourceId a_resource)
{
    uint8_t first_write = sel_first_result_write_step(
        rule, SC_RESOURCE_INVALID);
    uint8_t step_index;
    uint8_t slot;

    for (step_index = 0u; step_index < first_write
         && step_index < rule->recipe_len
         && step_index < SC_RECIPE_MAX_STEPS; ++step_index) {
        const SC_RecipeStep *step = &rule->recipe[step_index];

        for (slot = 0u; slot < step->operand_count && slot < 3u;
             ++slot) {
            if (step->sources[slot] == SC_RECIPE_OPERAND_FIXED
                && sc_target_resources_conflict(
                    target, a_resource,
                    step->operand_resources[slot])) {
                return true;
            }
        }
    }
    return false;
}

/*
 * True when the resource conflicts with any resource the selected
 * recipe fixes: FIXED slots, the rule's result resource, and the
 * result resources of all sibling rules with identical recipes
 * (file header; all description data).
 */
static bool sel_conflicts_with_fixed(const SC_SelectorRule *rule,
                                     SC_ResourceId resource,
                                     const SC_TargetDesc *target)
{
    uint16_t count = sc_target_rule_count(target);
    uint16_t id;
    uint8_t step_index;
    uint8_t slot;

    for (step_index = 0u; step_index < rule->recipe_len
         && step_index < SC_RECIPE_MAX_STEPS; ++step_index) {
        const SC_RecipeStep *step = &rule->recipe[step_index];

        for (slot = 0u; slot < step->operand_count && slot < 3u;
             ++slot) {
            if (step->sources[slot] == SC_RECIPE_OPERAND_FIXED
                && sc_target_resources_conflict(
                    target, resource, step->operand_resources[slot])) {
                return true;
            }
        }
    }
    if (rule->result_resource != 0u
        && sc_target_resources_conflict(
            target, resource, (SC_ResourceId)rule->result_resource)) {
        return true;
    }
    for (id = 0u; id < count; ++id) {
        const SC_SelectorRule *other = sc_target_rule(target, id);

        if (other == NULL || other == rule || other->id == rule->id) {
            continue;
        }
        if (other->result_resource != 0u
            && sel_recipe_identical(rule, other)
            && sc_target_resources_conflict(
                target, resource,
                (SC_ResourceId)other->result_resource)) {
            return true;
        }
    }
    return false;
}

/*
 * Builds the synthetic occupancy guard list for the selected
 * rule's fixed set (file header: the live array is the allocator's
 * only occupancy record). Only distinct ids are added, up to the
 * fixed local bound; the initial description's sets have at most
 * three members. Returns SC_OK with the guard count in
 * *out_guard_count, or SC_ERROR when the distinct fixed/sibling
 * set would exceed SEL_LIVE_MAX (M2: a silently dropped guard
 * would let the allocator grant a resource the recipe clobbers
 * before reading a kept operand — a miscompile — so the window
 * overflow is a controlled emission failure the engine latches;
 * unreachable with the current description, defensive against
 * future description growth).
 */
static SC_Status sel_fixed_guards(const SC_SelectorRule *rule,
                                  const SC_TargetDesc *target,
                                  SC_Value *guards,
                                  size_t *out_guard_count)
{
    uint16_t count = sc_target_rule_count(target);
    uint16_t id;
    uint8_t step_index;
    uint8_t slot;
    size_t guard_count = 0u;
    size_t i;

    for (step_index = 0u; step_index < rule->recipe_len
         && step_index < SC_RECIPE_MAX_STEPS; ++step_index) {
        const SC_RecipeStep *step = &rule->recipe[step_index];

        for (slot = 0u; slot < step->operand_count && slot < 3u;
             ++slot) {
            SC_ResourceId member;

            if (step->sources[slot] != SC_RECIPE_OPERAND_FIXED) {
                continue;
            }
            member = step->operand_resources[slot];
            for (i = 0u; i < guard_count; ++i) {
                if ((SC_ResourceId)(uint16_t)guards[i].location
                    == member) {
                    break;
                }
            }
            if (i < guard_count) {
                continue;
            }
            if (guard_count >= SEL_LIVE_MAX) {
                return SC_ERROR; /* M2: never drop a guard */
            }
            guards[guard_count].type_id = 0u;
            guards[guard_count].location = (int32_t)member;
            guards[guard_count].escape_value_node
                = SC_ESCAPE_NODE_NONE;
            guards[guard_count].object_node = SC_ESCAPE_NODE_NONE;
            guards[guard_count].kind = SC_LOC_REGISTER;
            guards[guard_count].flags = 0u;
            guards[guard_count].reserved = 0u;
            guards[guard_count].u.scalar = (uint64_t)member;
            ++guard_count;
        }
    }
    if (rule->result_resource != 0u) {
        SC_ResourceId member = (SC_ResourceId)rule->result_resource;

        for (i = 0u; i < guard_count; ++i) {
            if ((SC_ResourceId)(uint16_t)guards[i].location
                == member) {
                break;
            }
        }
        if (i == guard_count) {
            if (guard_count >= SEL_LIVE_MAX) {
                return SC_ERROR; /* M2: never drop a guard */
            }
            guards[guard_count].type_id = 0u;
            guards[guard_count].location = (int32_t)member;
            guards[guard_count].escape_value_node
                = SC_ESCAPE_NODE_NONE;
            guards[guard_count].object_node = SC_ESCAPE_NODE_NONE;
            guards[guard_count].kind = SC_LOC_REGISTER;
            guards[guard_count].flags = 0u;
            guards[guard_count].reserved = 0u;
            guards[guard_count].u.scalar = (uint64_t)member;
            ++guard_count;
        }
    }
    for (id = 0u; id < count; ++id) {
        const SC_SelectorRule *other = sc_target_rule(target, id);
        SC_ResourceId member;

        if (other == NULL || other == rule
            || other->result_resource == 0u
            || !sel_recipe_identical(rule, other)) {
            continue;
        }
        member = (SC_ResourceId)other->result_resource;
        for (i = 0u; i < guard_count; ++i) {
            if ((SC_ResourceId)(uint16_t)guards[i].location
                == member) {
                break;
            }
        }
        if (i < guard_count) {
            continue;
        }
        if (guard_count >= SEL_LIVE_MAX) {
            return SC_ERROR; /* M2: never drop a guard */
        }
        guards[guard_count].type_id = 0u;
        guards[guard_count].location = (int32_t)member;
        guards[guard_count].escape_value_node = SC_ESCAPE_NODE_NONE;
        guards[guard_count].object_node = SC_ESCAPE_NODE_NONE;
        guards[guard_count].kind = SC_LOC_REGISTER;
        guards[guard_count].flags = 0u;
        guards[guard_count].reserved = 0u;
        guards[guard_count].u.scalar = (uint64_t)member;
        ++guard_count;
    }
    *out_guard_count = guard_count;
    return SC_OK;
}

/* ---------------------------------------------------------------- */
/* Best rule retention (design 5.6.3, 5.6.4)                         */
/* ---------------------------------------------------------------- */

typedef struct {
    bool found;
    SC_RuleId id;
    uint32_t cost;      /* the retained best rule cost            */
    uint32_t records;   /* recipe steps plus legalization records */
    bool a_mat;         /* A must be materialized into a register */
    bool b_mat;         /* B must be materialized into a register */
} sel_best_rule;

/*
 * Evaluates one rule against the operand forms. Returns true when
 * the rule is legal, setting the materialization flags. The rule
 * set's operand location bits decide direct forms; an operand the
 * rule cannot take directly may still be legal through one
 * materialization record when the rule accepts a register in that
 * slot (design 5.6.6 legalization).
 */
static bool sel_rule_legal(const SC_TargetDesc *target,
                           const SC_SelectorRule *rule,
                           SC_SemanticOp op, uint8_t width,
                           bool op_unsigned, const SC_Value *a,
                           const SC_Value *b, bool *out_a_mat,
                           bool *out_b_mat, uint32_t *out_extra)
{
    uint8_t result_width = rule->result_width != 0u
        ? rule->result_width : width;
    bool a_mat = false;
    bool b_mat = false;
    uint32_t extra = 0u;

    *out_a_mat = false;
    *out_b_mat = false;
    *out_extra = 0u;

    /* Signedness vocabulary (file header). */
    if (op_unsigned) {
        if ((rule->flags & SC_RULE_FLAG_DESC_UNSIGNED) == 0u) {
            return false;
        }
    } else {
        if ((rule->flags & SC_RULE_FLAG_DESC_SIGNED) == 0u) {
            return false;
        }
    }
    /* Result type class fits the (rule pinned or operation)
     * width. */
    if (!sel_class_fits(rule->result_type, result_width)) {
        return false;
    }

    /* Operand A. */
    if (op != SC_SEMOP_JUMP) {
        uint8_t a_width;
        bool direct = false;

        if (a->kind == SC_LOC_REGISTER) {
            a_width = sel_register_width(target, a);
            if (op == SC_SEMOP_LOAD) {
                /* The widening register move binds the rule's
                 * memory source slot (file header). */
                direct = (rule->operand_a_locs
                          & SC_RULE_LOC_MEMORY) != 0u;
            } else {
                direct = (rule->operand_a_locs
                          & SC_RULE_LOC_REGISTER) != 0u;
            }
        } else if (a->kind == SC_LOC_IMMEDIATE) {
            a_width = width;
            direct = (rule->operand_a_locs & SC_RULE_LOC_IMMED) != 0u
                && (rule->flags & SC_RULE_FLAG_IMM_B) != 0u
                && sel_imm_fits(target, rule, width, a->u.scalar);
        } else if (a->kind == SC_LOC_MEMORY) {
            a_width = a->u.mem.width;
            direct = (rule->operand_a_locs & SC_RULE_LOC_MEMORY)
                != 0u;
        } else if (a->kind == SC_LOC_STACK) {
            a_width = width;
            direct = false;
        } else {
            return false;
        }
        if (a_width == 0u || !sel_width_valid(a_width)) {
            return false;
        }
        /* MOVE re binds its source at the destination width (file
         * header: the truncating move protocol). */
        if (op == SC_SEMOP_MOVE) {
            a_width = width;
        }
        if (!sel_class_fits(rule->operand_a_type, a_width)) {
            return false;
        }
        if (!direct) {
            if ((rule->operand_a_locs & SC_RULE_LOC_REGISTER) == 0u) {
                return false;
            }
            a_mat = true;
            ++extra;
        }
    } else if (rule->operand_a_locs != 0u) {
        return false;
    }

    /* Operand B. STORE consumes its memory lvalue through the
     * MEM_R source, not through a B recipe slot: its b_locs is 0
     * and no location check applies (file header). */
    if (sel_op_is_binary(op) && op != SC_SEMOP_STORE) {
        uint8_t b_width;
        bool direct = false;

        if (b->kind == SC_LOC_REGISTER) {
            b_width = sel_register_width(target, b);
            direct = (rule->operand_b_locs & SC_RULE_LOC_REGISTER)
                != 0u;
        } else if (b->kind == SC_LOC_IMMEDIATE) {
            b_width = width;
            direct = (rule->operand_b_locs & SC_RULE_LOC_IMMED) != 0u
                && (rule->flags & SC_RULE_FLAG_IMM_B) != 0u
                && sel_imm_fits(target, rule, width, b->u.scalar);
        } else if (b->kind == SC_LOC_MEMORY) {
            b_width = b->u.mem.width;
            direct = (rule->operand_b_locs & SC_RULE_LOC_MEMORY)
                != 0u;
        } else if (b->kind == SC_LOC_STACK) {
            b_width = width;
            direct = false;
        } else {
            return false;
        }
        if (b_width == 0u || !sel_width_valid(b_width)) {
            return false;
        }
        if (!sel_class_fits(rule->operand_b_type, b_width)) {
            return false;
        }
        if (!direct) {
            if ((rule->operand_b_locs & SC_RULE_LOC_REGISTER) == 0u) {
                return false;
            }
            b_mat = true;
            ++extra;
        }
    } else if (op == SC_SEMOP_STORE) {
        if (b->kind != SC_LOC_MEMORY) {
            return false;
        }
    } else if (rule->operand_b_locs != 0u) {
        return false;
    }

    *out_a_mat = a_mat;
    *out_b_mat = b_mat;
    *out_extra = extra;
    return true;
}

/*
 * Steps 2 to 4: enumerate every rule of the semantic operation,
 * count each examination, and retain only the best legal rule
 * under the design 5.6.4 lexicographic order as settled for M5:
 * legality, then fewer emitted records (the recipe steps plus the
 * legalization records the operand forms need; design 5.6.4
 * criteria 3 to 5), then lower rule cost, then lower rule id. The
 * cost policy deliberately stops here for M5: criterion 6 (the
 * encoded size of the emitted records) is future data — the
 * description carries no per record encoding size yet, so the
 * file header's "smaller encodings" term has no input and the
 * order falls through to rule identity (L5, recorded for the
 * review board). No candidate array exists: one fixed retention
 * record (design 5.5.7). cond_filter, when set, restricts the
 * choice to rules whose condition carrying step has the given
 * condition (the branch rule selection).
 */
static void sel_select_best(SC_Selector *sel, SC_SemanticOp op,
                            uint8_t width, bool op_unsigned,
                            const SC_Value *a, const SC_Value *b,
                            bool cond_filter, uint8_t condition,
                            sel_best_rule *best)
{
    const SC_TargetDesc *target = sel->target;
    uint16_t count = sc_target_rule_count(target);
    uint16_t id;

    best->found = false;
    best->id = 0u;
    best->cost = 0u;
    best->records = 0u;
    best->a_mat = false;
    best->b_mat = false;

    for (id = 0u; id < count; ++id) {
        const SC_SelectorRule *rule = sc_target_rule(target, id);
        bool a_mat = false;
        bool b_mat = false;
        uint32_t extra = 0u;
        uint32_t records;
        bool better;

        if (rule == NULL || rule->op != op) {
            continue;
        }
        sel->rules_examined = sel->rules_examined + 1u;
        if (cond_filter
            && !sel_rule_condition_is(target, rule, condition)) {
            continue;
        }
        if (!sel_rule_legal(target, rule, op, width, op_unsigned,
                            a, b, &a_mat, &b_mat, &extra)) {
            continue;
        }
        records = (uint32_t)rule->recipe_len + extra;
        if (!best->found) {
            better = true;
        } else if (records < best->records) {
            better = true;
        } else if (records > best->records) {
            better = false;
        } else if (rule->cost < best->cost) {
            better = true;
        } else if (rule->cost > best->cost) {
            better = false;
        } else {
            better = rule->id < best->id;
        }
        if (better) {
            best->found = true;
            best->id = rule->id;
            best->cost = rule->cost;
            best->records = records;
            best->a_mat = a_mat;
            best->b_mat = b_mat;
        }
    }
}

/* ---------------------------------------------------------------- */
/* Recipe instantiation                                              */
/* ---------------------------------------------------------------- */

/* Zero initialized descriptor helper (local values only). */
static void sel_value_init(SC_Value *value)
{
    value->type_id = 0u;
    value->location = -1;
    value->escape_value_node = SC_ESCAPE_NODE_NONE;
    value->object_node = SC_ESCAPE_NODE_NONE;
    value->kind = SC_LOC_IMMEDIATE;
    value->flags = 0u;
    value->reserved = 0u;
    value->u.scalar = 0u;
}

/* The register view of a family at an access width: the
 * descriptor's own id when it already has that width, else the
 * description's family view (design 5.2 alias table). */
static SC_ResourceId sel_view_at(const SC_TargetDesc *target,
                                 const SC_Value *desc,
                                 uint8_t width)
{
    SC_ResourceId id = (SC_ResourceId)(uint16_t)desc->location;
    SC_FamilyId family;

    if (sel_register_width(target, desc) == width) {
        return id;
    }
    family = sc_target_resource_family(target, id);
    return sc_target_family_view_width(target, family, width);
}

/* Fills one register operand. */
static SC_Status sel_fill_register(SC_Operand *op,
                                    SC_ResourceId id,
                                    uint8_t width)
{
    if (id == SC_RESOURCE_INVALID || id > UINT8_MAX) {
        return SC_ERROR;
    }
    op->kind = SC_OPERAND_REGISTER;
    op->width = width;
    op->reg = (uint8_t)id;
    op->scale = 0u;
    op->base = 0u;
    op->index = 0u;
    op->segment = 0u;
    op->flags = 0u;
    return SC_OK;
}

/* Fills one memory operand from a descriptor's memory operand. */
static void sel_fill_memory(SC_Operand *op, const SC_Operand *mem,
                            uint8_t width)
{
    *op = *mem;
    op->width = width;
}

/*
 * Instantiates one recipe step into one record and appends it to
 * the spool (design 5.6.3 step 7). Fully generic over
 * SC_RecipeStep: RESULT and the RESULT_W* views resolve through
 * the result's family; FIXED takes the step's fixed resource ids;
 * MEM_A and MEM_R take the descriptors' memory operands (a
 * REGISTER descriptor bound to MEM_A is the widening register move
 * path, file header); IMM takes the immediate operand (B for
 * binary operations, A for MOVE and STORE, the description
 * convention); LABEL takes the caller's label id and mirrors it
 * into record label_id (the spool's branch mirror contract).
 */
static SC_Status sel_emit_step(SC_Selector *sel,
                               const SC_RecipeStep *step,
                               uint8_t width,
                               uint8_t result_width,
                               const SC_Value *a,
                               const SC_Value *b,
                               bool b_present,
                               const SC_Value *imm_source,
                               SC_ResourceId result_resource,
                               uint32_t label_id,
                               SC_Instruction *record)
{
    const SC_TargetDesc *target = sel->target;
    uint8_t pin = 0u;
    uint8_t slot;
    SC_Status status;

    record->opcode = step->opcode;
    record->operand_count = step->operand_count;
    record->flags = 0u;
    record->aux = step->condition;
    record->label_id = 0u;
    record->reserved = 0u;

    /* The step's pinned form width: the first nonzero width on a
     * width pinning slot (FIXED or a RESULT_W* view). */
    for (slot = 0u; slot < step->operand_count && slot < 3u;
         ++slot) {
        uint8_t src = step->sources[slot];

        if (step->widths[slot] != 0u
            && (src == SC_RECIPE_OPERAND_FIXED
                || (src >= SC_RECIPE_OPERAND_RESULT_W1
                    && src <= SC_RECIPE_OPERAND_RESULT_W8))) {
            pin = step->widths[slot];
            break;
        }
    }

    for (slot = 0u; slot < step->operand_count && slot < 3u;
         ++slot) {
        uint8_t src = step->sources[slot];
        SC_Operand *op = &record->operands[slot];
        uint8_t slot_width = step->widths[slot];

        switch (src) {
        case SC_RECIPE_OPERAND_A:
        case SC_RECIPE_OPERAND_B: {
            const SC_Value *desc = src == SC_RECIPE_OPERAND_A
                ? a : b;

            if (desc->kind == SC_LOC_REGISTER) {
                uint8_t access = slot_width != 0u ? slot_width
                    : (pin != 0u ? pin : width);
                SC_ResourceId id = sel_view_at(target, desc, access);

                if (access == 0u || !sel_width_valid(access)) {
                    return SC_ERROR;
                }
                status = sel_fill_register(op, id, access);
                if (status != SC_OK) {
                    return status;
                }
            } else if (desc->kind == SC_LOC_IMMEDIATE) {
                uint8_t access = slot_width != 0u ? slot_width
                    : (pin != 0u ? pin : width);

                if (!sel_width_valid(access)) {
                    return SC_ERROR;
                }
                op->kind = SC_OPERAND_IMMEDIATE;
                op->width = access;
                op->reg = 0u;
                op->scale = 0u;
                op->base = 0u;
                op->index = 0u;
                op->segment = 0u;
                op->flags = 0u;
                op->value.immediate = desc->u.scalar;
            } else if (desc->kind == SC_LOC_MEMORY) {
                uint8_t access = slot_width != 0u ? slot_width
                    : (pin != 0u ? pin : desc->u.mem.width);

                if (!sel_width_valid(access)) {
                    return SC_ERROR;
                }
                sel_fill_memory(op, &desc->u.mem, access);
            } else {
                return SC_ERROR;
            }
            break;
        }
        case SC_RECIPE_OPERAND_RESULT: {
            uint8_t access = slot_width != 0u ? slot_width
                : result_width;

            if (!sel_width_valid(access)) {
                return SC_ERROR;
            }
            status = sel_fill_register(op, result_resource, access);
            if (status != SC_OK) {
                return status;
            }
            break;
        }
        case SC_RECIPE_OPERAND_RESULT_W1:
        case SC_RECIPE_OPERAND_RESULT_W2:
        case SC_RECIPE_OPERAND_RESULT_W4:
        case SC_RECIPE_OPERAND_RESULT_W8: {
            uint8_t view_width = (uint8_t)(src
                - SC_RECIPE_OPERAND_RESULT_W1 + 1u);
            uint8_t access = slot_width != 0u ? slot_width
                : view_width;
            SC_FamilyId family
                = sc_target_resource_family(target, result_resource);
            SC_ResourceId id = sc_target_family_view_width(
                target, family, view_width);

            if (!sel_width_valid(access)) {
                return SC_ERROR;
            }
            status = sel_fill_register(op, id, access);
            if (status != SC_OK) {
                return status;
            }
            break;
        }
        case SC_RECIPE_OPERAND_IMM: {
            /* The description convention: the immediate of the
             * operation, B for binary operations, A for MOVE and
             * STORE. */
            /*
             * The immediate source: B for the binary
             * with-immediate forms, the ORIGINAL A operand for
             * MOVE and STORE. Only a PRESENT b participates (a
             * NULL b's working copy is a zero placeholder that
             * hijacked every MOVE of an immediate), and the
             * original A survives A's own materialization into a
             * register (the wave 5 selector tests found both).
             */
            const SC_Value *desc = b_present
                && b->kind == SC_LOC_IMMEDIATE ? b
                : (imm_source != NULL ? imm_source : a);
            uint8_t access = slot_width != 0u ? slot_width
                : (pin != 0u ? pin : width);

            if (desc == NULL || desc->kind != SC_LOC_IMMEDIATE
                || !sel_width_valid(access)) {
                return SC_ERROR;
            }
            op->kind = SC_OPERAND_IMMEDIATE;
            op->width = access;
            op->reg = 0u;
            op->scale = 0u;
            op->base = 0u;
            op->index = 0u;
            op->segment = 0u;
            op->flags = 0u;
            op->value.immediate = desc->u.scalar;
            break;
        }
        case SC_RECIPE_OPERAND_MEM_A: {
            const SC_Value *desc = a;

            if (desc->kind == SC_LOC_REGISTER) {
                /* The widening register move (file header). */
                uint8_t access = slot_width != 0u ? slot_width
                    : sel_register_width(target, desc);

                if (!sel_width_valid(access)) {
                    return SC_ERROR;
                }
                status = sel_fill_register(op, sel_view_at(
                    target, desc, access), access);
                if (status != SC_OK) {
                    return status;
                }
            } else if (desc->kind == SC_LOC_MEMORY) {
                uint8_t access = slot_width != 0u ? slot_width
                    : (pin != 0u ? pin : desc->u.mem.width);

                if (!sel_width_valid(access)) {
                    return SC_ERROR;
                }
                sel_fill_memory(op, &desc->u.mem, access);
            } else {
                return SC_ERROR;
            }
            break;
        }
        case SC_RECIPE_OPERAND_MEM_R: {
            const SC_Value *desc = b;

            if (desc == NULL || desc->kind != SC_LOC_MEMORY) {
                return SC_ERROR;
            }
            {
                uint8_t access = slot_width != 0u ? slot_width
                    : (pin != 0u ? pin : desc->u.mem.width);

                if (!sel_width_valid(access)) {
                    return SC_ERROR;
                }
                sel_fill_memory(op, &desc->u.mem, access);
            }
            break;
        }
        case SC_RECIPE_OPERAND_FIXED: {
            SC_ResourceId id = step->operand_resources[slot];
            uint16_t bits = sc_target_resource_width(target, id);
            uint8_t access = slot_width;

            if (access == 0u) {
                if (bits == 0u || bits > 255u) {
                    return SC_ERROR;
                }
                access = (uint8_t)(bits / 8u);
            }
            if (!sel_width_valid(access)) {
                return SC_ERROR;
            }
            status = sel_fill_register(op, id, access);
            if (status != SC_OK) {
                return status;
            }
            break;
        }
        case SC_RECIPE_OPERAND_LABEL:
            op->kind = SC_OPERAND_LABEL;
            op->width = 0u;
            op->reg = 0u;
            op->scale = 0u;
            op->base = 0u;
            op->index = 0u;
            op->segment = 0u;
            op->flags = 0u;
            op->value.label_id = label_id;
            record->label_id = label_id;
            break;
        case SC_RECIPE_OPERAND_NONE:
        default:
            return SC_ERROR;
        }
    }
    status = sc_spool_append(sel->spool, record);
    if (status != SC_OK) {
        return status;
    }
    return SC_OK;
}

/* Instantiates every step of the selected rule's recipe and
 * accounts the rule as selected (the counter counts selected
 * RULES, not emitted records; the spool owns the record
 * counter). */
static SC_Status sel_emit_recipe(SC_Selector *sel,
                                 const SC_SelectorRule *rule,
                                 uint8_t width,
                                 uint8_t result_width,
                                 const SC_Value *a,
                                 const SC_Value *b,
                                 bool b_present,
                                 const SC_Value *imm_source,
                                 SC_ResourceId result_resource,
                                 uint32_t label_id)
{
    uint8_t step_index;
    SC_Instruction record;

    for (step_index = 0u; step_index < rule->recipe_len
         && step_index < SC_RECIPE_MAX_STEPS; ++step_index) {
        SC_Status status = sel_emit_step(sel,
                                         &rule->recipe[step_index],
                                         width, result_width, a, b,
                                         b_present, imm_source,
                                         result_resource, label_id,
                                         &record);

        if (status != SC_OK) {
            return status;
        }
    }
    sel->rules_selected = sel->rules_selected + 1u;
    return SC_OK;
}

/* ---------------------------------------------------------------- */
/* Operand materialization and relocation                            */
/* ---------------------------------------------------------------- */

/*
 * Appends one already selected and already resourced rule's
 * recipe (used by the materialization helpers, which always force
 * the destination resource).
 */
static SC_Status sel_emit_forced(SC_Selector *sel,
                                 const SC_SelectorRule *rule,
                                 uint8_t width, uint8_t result_width,
                                 const SC_Value *a, const SC_Value *b,
                                 SC_ResourceId result_resource)
{
    return sel_emit_recipe(sel, rule, width, result_width, a, b,
                           b != NULL,
                           a != NULL && a->kind == SC_LOC_IMMEDIATE
                               ? a
                               : NULL,
                           result_resource, 0u);
}

/*
 * Materializes an immediate into a register: selects the best MOVE
 * rule with an immediate source at the width (the IMM64 rule
 * accepts any value; the range classes gate the rest), requests
 * the destination (forced_want, or a free choice guarded by the
 * caller's live array), and instantiates the recipe with the
 * immediate bound. The materialized descriptor preserves the
 * operand's flags (SC_VALUE_UNSIGNED) and type_id like the load
 * and widen helpers do (L2: zeroing them lost the engine's
 * signedness handshake on later uses of the working copy).
 */
static SC_Status sel_materialize_imm(SC_Selector *sel,
                                     const SC_Value *desc,
                                     uint8_t width,
                                     SC_ResourceId forced_want,
                                     SC_Value *live,
                                     const uint8_t *keep,
                                     size_t live_count,
                                     SC_Value *out_desc)
{
    SC_Value imm_desc;
    sel_best_rule best;
    const SC_SelectorRule *rule;
    SC_ResourceId granted = forced_want;
    uint64_t bits;
    SC_Status status;

    if (desc == NULL || desc->kind != SC_LOC_IMMEDIATE) {
        return SC_ERROR;
    }
    bits = desc->u.scalar;
    sel_value_init(&imm_desc);
    imm_desc.kind = SC_LOC_IMMEDIATE;
    imm_desc.u.scalar = bits;

    sel_select_best(sel, SC_SEMOP_MOVE, width, false, &imm_desc,
                    NULL, false, 0u, &best);
    if (!best.found) {
        return SC_ERROR;
    }
    rule = sc_target_rule(sel->target, best.id);
    if (rule == NULL) {
        return SC_ERROR;
    }
    if (forced_want == SC_RESOURCE_INVALID) {
        status = sel_request(sel, width, 0u, live, live_count,
                             keep, &granted);
        if (status != SC_OK) {
            return status;
        }
    }
    status = sel_emit_forced(sel, rule, width, width, &imm_desc,
                             NULL, granted);
    if (status != SC_OK) {
        return status;
    }
    sel->legalizations = sel->legalizations + 1u;
    sel_value_init(out_desc);
    out_desc->kind = SC_LOC_REGISTER;
    out_desc->flags = desc->flags;
    out_desc->type_id = desc->type_id;
    out_desc->location = (int32_t)granted;
    out_desc->u.scalar = (uint64_t)granted;
    return SC_OK;
}

/*
 * Materializes a memory or spill slot value into a register:
 * selects the best LOAD rule for (source width, destination
 * width, signedness from the operand flag; the extension forms
 * carry exactly one signedness bit), requests the destination,
 * and instantiates. A STACK descriptor is rendered as its spill
 * slot memory operand through the spool (the M5 reload path,
 * regalloc.c contract resolution 4).
 */
static SC_Status sel_materialize_load(SC_Selector *sel,
                                      const SC_Value *desc,
                                      uint8_t dest_width,
                                      SC_ResourceId forced_want,
                                      SC_Value *live,
                                      const uint8_t *keep,
                                      size_t live_count,
                                      SC_Value *out_desc)
{
    SC_Value work;
    SC_Operand slot_operand;
    sel_best_rule best;
    const SC_SelectorRule *rule;
    SC_ResourceId granted = forced_want;
    SC_Status status;

    if (desc->kind == SC_LOC_STACK) {
        status = sc_spool_spill_slot_operand(
            sel->spool, desc->u.slot, dest_width, &slot_operand);
        if (status != SC_OK) {
            return status;
        }
        sel_value_init(&work);
        work.kind = SC_LOC_MEMORY;
        work.flags = desc->flags;
        work.u.mem = slot_operand;
    } else if (desc->kind == SC_LOC_MEMORY) {
        work = *desc;
    } else {
        return SC_ERROR;
    }
    {
        bool op_unsigned = (work.flags & SC_VALUE_UNSIGNED) != 0u;

        sel_select_best(sel, SC_SEMOP_LOAD, dest_width, op_unsigned,
                        &work, NULL, false, 0u, &best);
    }
    if (!best.found) {
        return SC_ERROR;
    }
    rule = sc_target_rule(sel->target, best.id);
    if (rule == NULL) {
        return SC_ERROR;
    }
    if (forced_want == SC_RESOURCE_INVALID) {
        status = sel_request(sel, dest_width, 0u, live,
                             live_count, keep, &granted);
        if (status != SC_OK) {
            return status;
        }
    }
    {
        uint8_t result_width = rule->result_width != 0u
            ? rule->result_width : dest_width;

        status = sel_emit_forced(sel, rule, dest_width, result_width,
                                 &work, NULL, granted);
    }
    if (status != SC_OK) {
        return status;
    }
    sel->legalizations = sel->legalizations + 1u;
    sel_value_init(out_desc);
    out_desc->kind = SC_LOC_REGISTER;
    out_desc->flags = desc->flags;
    out_desc->location = (int32_t)granted;
    out_desc->u.scalar = (uint64_t)granted;
    return SC_OK;
}

/*
 * The widening register move (file header): the LOAD rule family
 * supplies the extension recipe; the source register binds the
 * rule's source slot. The result keeps the source's flags (the
 * engine handshake).
 */
static SC_Status sel_widen_register(SC_Selector *sel,
                                    const SC_Value *desc,
                                    uint8_t dest_width,
                                    SC_Value *live,
                                    const uint8_t *keep,
                                    size_t live_count,
                                    SC_Value *out_desc)
{
    SC_Value work = *desc;
    sel_best_rule best;
    const SC_SelectorRule *rule;
    SC_ResourceId granted;
    SC_Status status;
    bool op_unsigned = (desc->flags & SC_VALUE_UNSIGNED) != 0u;

    sel_select_best(sel, SC_SEMOP_LOAD, dest_width, op_unsigned,
                    &work, NULL, false, 0u, &best);
    if (!best.found) {
        return SC_ERROR;
    }
    rule = sc_target_rule(sel->target, best.id);
    if (rule == NULL) {
        return SC_ERROR;
    }
    status = sel_request(sel, dest_width, 0u, live, live_count,
                         keep, &granted);
    if (status != SC_OK) {
        return status;
    }
    {
        uint8_t result_width = rule->result_width != 0u
            ? rule->result_width : dest_width;

        status = sel_emit_forced(sel, rule, dest_width, result_width,
                                 &work, NULL, granted);
    }
    if (status != SC_OK) {
        return status;
    }
    sel->legalizations = sel->legalizations + 1u;
    sel_value_init(out_desc);
    out_desc->kind = SC_LOC_REGISTER;
    out_desc->flags = desc->flags;
    out_desc->type_id = desc->type_id;
    out_desc->location = (int32_t)granted;
    out_desc->u.scalar = (uint64_t)granted;
    return SC_OK;
}

/*
 * Relocates (or copies) a register operand into a specific forced
 * resource through the same width MOVE rules (the divisor
 * relocation and the tied destination fallback). The forced
 * destination is already granted or is the operand's own next
 * location; no allocator request is made here.
 */
static SC_Status sel_move_register(SC_Selector *sel,
                                   const SC_Value *desc,
                                   uint8_t width,
                                   SC_ResourceId forced_want)
{
    SC_Value work = *desc;
    sel_best_rule best;
    const SC_SelectorRule *rule;
    SC_Status status;

    sel_select_best(sel, SC_SEMOP_MOVE, width,
                    (desc->flags & SC_VALUE_UNSIGNED) != 0u, &work,
                    NULL, false, 0u, &best);
    if (!best.found) {
        return SC_ERROR;
    }
    rule = sc_target_rule(sel->target, best.id);
    if (rule == NULL) {
        return SC_ERROR;
    }
    status = sel_emit_forced(sel, rule, width, width, &work, NULL,
                             forced_want);
    if (status != SC_OK) {
        return status;
    }
    sel->legalizations = sel->legalizations + 1u;
    return SC_OK;
}

/* ---------------------------------------------------------------- */
/* The allocator's move callback (design 3.2)                        */
/* ---------------------------------------------------------------- */

/*
 * The registered move emitter. Spill: the allocator hands the
 * spill slot destination (a STACK descriptor whose location is
 * the slot id) and the victim register; the store goes through
 * the STORE rule family with the slot operand rendered by the
 * spool. Reload: the destination register and a spill slot source
 * go through the LOAD rule family with the result forced to the
 * destination (no allocator reentry, regalloc.c contract
 * resolution 9; the M5 request path never builds reloads, so this
 * half exists for the frozen contract's completeness). Both
 * count as selected rules and emitted legalizations (file
 * header).
 */
static SC_Status sel_move_callback(void *context, uint8_t width,
                                   const SC_Value *dst,
                                   const SC_Value *src)
{
    SC_Selector *sel = context;
    SC_Operand slot_operand;
    SC_Status status;

    if (sel == NULL || dst == NULL || src == NULL
        || !sel_width_valid(width)) {
        return SC_INVALID_ARGUMENT;
    }
    if (dst->kind == SC_LOC_STACK && src->kind == SC_LOC_REGISTER) {
        SC_Value value_desc;
        SC_Value mem_desc;
        sel_best_rule best;
        const SC_SelectorRule *rule;

        status = sc_spool_spill_slot_operand(
            sel->spool, dst->u.slot, width, &slot_operand);
        if (status != SC_OK) {
            return status;
        }
        sel_value_init(&value_desc);
        value_desc.kind = SC_LOC_REGISTER;
        value_desc.flags = src->flags;
        value_desc.location = src->location;
        value_desc.u.scalar = (uint64_t)(uint16_t)src->location;
        sel_value_init(&mem_desc);
        mem_desc.kind = SC_LOC_MEMORY;
        mem_desc.flags = SC_VALUE_LVALUE;
        mem_desc.u.mem = slot_operand;
        sel_select_best(sel, SC_SEMOP_STORE, width, false,
                        &value_desc, &mem_desc, false, 0u, &best);
        if (!best.found) {
            return SC_ERROR;
        }
        rule = sc_target_rule(sel->target, best.id);
        if (rule == NULL) {
            return SC_ERROR;
        }
        status = sel_emit_forced(sel, rule, width, width, &value_desc,
                                 &mem_desc, SC_RESOURCE_INVALID);
        if (status != SC_OK) {
            return status;
        }
        sel->legalizations = sel->legalizations + 1u;
        return SC_OK;
    }
    if (dst->kind == SC_LOC_REGISTER && src->kind == SC_LOC_STACK) {
        SC_Value mem_desc;
        sel_best_rule best;
        const SC_SelectorRule *rule;

        status = sc_spool_spill_slot_operand(
            sel->spool, src->u.slot, width, &slot_operand);
        if (status != SC_OK) {
            return status;
        }
        sel_value_init(&mem_desc);
        mem_desc.kind = SC_LOC_MEMORY;
        mem_desc.flags = dst->flags;
        mem_desc.u.mem = slot_operand;
        sel_select_best(sel, SC_SEMOP_LOAD, width, false, &mem_desc,
                        NULL, false, 0u, &best);
        if (!best.found) {
            return SC_ERROR;
        }
        rule = sc_target_rule(sel->target, best.id);
        if (rule == NULL) {
            return SC_ERROR;
        }
        status = sel_emit_forced(sel, rule, width, width, &mem_desc,
                                 NULL,
                                 (SC_ResourceId)(uint16_t)dst->location);
        if (status != SC_OK) {
            return status;
        }
        sel->legalizations = sel->legalizations + 1u;
        return SC_OK;
    }
    return SC_ERROR;
}

/* ---------------------------------------------------------------- */
/* Result signedness (the brief's rule 9, file header)               */
/* ---------------------------------------------------------------- */

static bool sel_result_unsigned(SC_SemanticOp op, const SC_Value *a,
                                const SC_Value *b)
{
    bool a_unsigned = a != NULL
        && (a->flags & SC_VALUE_UNSIGNED) != 0u;
    bool b_unsigned = b != NULL
        && (b->flags & SC_VALUE_UNSIGNED) != 0u;

    switch (op) {
    case SC_SEMOP_CMP_LT:
    case SC_SEMOP_CMP_GT:
    case SC_SEMOP_CMP_LE:
    case SC_SEMOP_CMP_GE:
    case SC_SEMOP_CMP_EQ:
    case SC_SEMOP_CMP_NE:
        /* The comparison result is int: signed. */
        return false;
    case SC_SEMOP_ADD:
    case SC_SEMOP_SUB:
    case SC_SEMOP_MUL:
    case SC_SEMOP_DIV:
    case SC_SEMOP_MOD:
    case SC_SEMOP_AND:
    case SC_SEMOP_OR:
    case SC_SEMOP_XOR:
        /* The usual conversions: the unsigned operand wins. */
        return a_unsigned || b_unsigned;
    case SC_SEMOP_MOVE:
    case SC_SEMOP_LOAD:
    case SC_SEMOP_STORE:
    case SC_SEMOP_NOT:
    case SC_SEMOP_NEG:
    case SC_SEMOP_SHL:
    case SC_SEMOP_SHR:
    case SC_SEMOP_SAR:
        /* The promoted left or source operand's type. */
        return a_unsigned;
    default:
        return false;
    }
}

/* ---------------------------------------------------------------- */
/* The nine step emit core                                           */
/* ---------------------------------------------------------------- */

/*
 * The branch rule selection needs the semantic comparison's
 * target condition. The description maps the comparison to the
 * condition vocabulary through the comparison rules' condition
 * carrying step (SETcc), and the branch rules carry the same
 * vocabulary in their Jcc step, so the selector pairs them without
 * any condition name assumption: find the condition the
 * description binds to (op, signedness), then select the branch
 * rule with that condition.
 */
static bool sel_compare_condition(SC_Selector *sel,
                                  SC_SemanticOp op, bool op_unsigned,
                                  uint8_t *out_condition)
{
    const SC_TargetDesc *target = sel->target;
    uint16_t count = sc_target_rule_count(target);
    uint16_t id;

    for (id = 0u; id < count; ++id) {
        const SC_SelectorRule *rule = sc_target_rule(target, id);
        uint8_t condition;

        if (rule == NULL || rule->op != op) {
            continue;
        }
        if (op_unsigned) {
            if ((rule->flags & SC_RULE_FLAG_DESC_UNSIGNED) == 0u) {
                continue;
            }
        } else {
            if ((rule->flags & SC_RULE_FLAG_DESC_SIGNED) == 0u) {
                continue;
            }
        }
        if (sel_rule_condition(target, rule, &condition)) {
            *out_condition = condition;
            return true;
        }
    }
    return false;
}

/*
 * sc_selector_emit's core. cond_filter selects the branch rule
 * whose condition matches (emit_branch); the label is the control
 * flow target. See the file header for every protocol resolution.
 */
static SC_Status sel_emit_core(SC_Selector *sel, SC_SemanticOp op,
                               uint32_t result_type, uint8_t width,
                               const SC_Value *a, const SC_Value *b,
                               uint32_t label_id, bool cond_filter,
                               uint8_t condition, bool op_unsigned,
                               SC_Value *out_value)
{
    const SC_TargetDesc *target;
    const SC_SelectorRule *rule;
    sel_best_rule best;
    SC_Value a_work;
    SC_Value b_work;
    bool produces_result;
    uint8_t result_width;
    bool tied;
    SC_ResourceId result_resource = SC_RESOURCE_INVALID;
    bool result_forced = false;
    SC_Value live_values[SEL_LIVE_MAX];
    uint8_t keep_mask[SEL_LIVE_MAX];
    size_t live_count;
    SC_Value guards[SEL_LIVE_MAX];
    size_t guard_count;
    size_t i;
    uint8_t a_last_read;
    uint8_t b_last_read;
    uint8_t first_write;
    bool a_imm_direct;
    SC_Status status;

    if (sel == NULL) {
        return SC_INVALID_ARGUMENT;
    }
    target = sel->target;

    /* Step 1 validation happened in the caller (argument shapes);
     * this core assumes validated operands. */

    /* Local working copies: the engine's descriptors are const
     * and consumed per the header contract; the copies carry the
     * prepared forms and may be mutated by allocator spills (the
     * keep protocol keeps that from happening to kept operands).
     */
    if (a != NULL) {
        a_work = *a;
    } else {
        sel_value_init(&a_work);
    }
    if (b != NULL) {
        b_work = *b;
    } else {
        /* No B operand. The placeholder must NOT masquerade as a
         * zero immediate: the recipe IMM slot resolves B first
         * for the binary with-immediate forms, and a fake
         * immediate 0 hijacked every MOVE of an immediate (the
         * wave 5 selector test found the clobber). A stack
         * sentinel with no live slot can never match any recipe
         * source check. */
        sel_value_init(&b_work);
        b_work.kind = SC_LOC_STACK;
        b_work.location = -1;
        b_work.u.slot = UINT32_MAX;
    }

    produces_result = op != SC_SEMOP_BRANCH && op != SC_SEMOP_JUMP
        && op != SC_SEMOP_STORE;

    /* The widening register MOVE resolution (file header): the
     * LOAD rule family supplies the extension, the source flag
     * selects the signedness, and the result keeps the flag. The
     * live set is empty under the M5 engine protocol (only the
     * moved value itself is involved). */
    if (op == SC_SEMOP_MOVE && a != NULL
        && a->kind == SC_LOC_REGISTER) {
        uint8_t source_width = sel_register_width(target, a);

        if (source_width != 0u && width > source_width) {
            return sel_widen_register(sel, &a_work, width, NULL,
                                      NULL, 0u, out_value);
        }
    }

    /* Steps 2 to 4: enumerate, legalize, retain the best. */
    sel_select_best(sel, op, width, op_unsigned, a, b, cond_filter,
                    condition, &best);
    if (!best.found) {
        return SC_ERROR;
    }
    rule = sc_target_rule(target, best.id);
    if (rule == NULL) {
        return SC_ERROR;
    }
    result_width = rule->result_width != 0u ? rule->result_width
        : width;

    /* The tied destination (the description convention): the
     * result reuses A's register when no step reads operand A
     * through any A bearing source (A or MEM_A: a rule that reads
     * its operand consumes it, so the result is fresh) and a step
     * writes the result. */
    tied = rule->result_resource == 0u
        && sel_last_read_step(rule, SC_RECIPE_OPERAND_A) == 0u
        && sel_last_read_step(rule, SC_RECIPE_OPERAND_MEM_A) == 0u
        && sel_first_result_write_step(rule, SC_RESOURCE_INVALID)
           != 0u;

    /* Recipe step analysis for the live and keep protocol. */
    a_last_read = sel_last_read_step(rule, SC_RECIPE_OPERAND_A);
    b_last_read = sel_last_read_step(rule, SC_RECIPE_OPERAND_B);

    /* A DIRECT immediate needs no register: when the selected
     * rule consumes A through its immediate slot (the IMM_B form
     * with the value in range), the recipe binds the ORIGINAL
     * immediate itself (the description convention), so the
     * tied destination preparation below must NOT materialize
     * it into the result first. Materializing anyway appended
     * TWO records for one MOVE of an immediate: the
     * materialization MOVE plus the recipe's own immediate MOVE
     * (the wave 5 short circuit and conditional probes). */
    a_imm_direct = a_work.kind == SC_LOC_IMMEDIATE
        && (rule->operand_a_locs & SC_RULE_LOC_IMMED) != 0u
        && (rule->flags & SC_RULE_FLAG_IMM_B) != 0u
        && sel_imm_fits(target, rule, width, a_work.u.scalar);

    /* Divisor relocation (file header): B must leave any resource
     * the recipe fixes before its last read. */
    if (b_work.kind == SC_LOC_REGISTER
        && sel_conflicts_with_fixed(rule,
                                    (SC_ResourceId)(uint16_t)
                                        b_work.location,
                                    target)) {
        SC_ResourceId fresh;
        size_t needed;
        size_t a_slot = SEL_LIVE_MAX;

        status = sel_fixed_guards(rule, target, guards,
                                  &guard_count);
        if (status != SC_OK) {
            return status;
        }
        needed = (a_work.kind == SC_LOC_REGISTER ? 1u : 0u) + 1u
            + guard_count;
        if (needed > SEL_LIVE_MAX) {
            /* M2: the window would overflow; never drop an entry
             * silently (a dropped guard is a miscompile). */
            return SC_ERROR;
        }
        live_count = 0u;
        if (a_work.kind == SC_LOC_REGISTER) {
            a_slot = live_count;
            live_values[live_count] = a_work;
            keep_mask[live_count] = 1u;
            ++live_count;
        }
        live_values[live_count] = b_work;
        keep_mask[live_count] = 1u;
        ++live_count;
        for (i = 0u; i < guard_count; ++i) {
            live_values[live_count] = guards[i];
            keep_mask[live_count] = 1u;
            ++live_count;
        }
        status = sel_request(
            sel, sel_register_width(target, &b_work), 0u,
            live_values, live_count, keep_mask, &fresh);
        if (status != SC_OK) {
            return status;
        }
        /* H1: adopt any local-slice mutation into the surviving
         * working copy (b_work is unconditionally relocated below,
         * so only a_work needs the adoption). */
        sel_adopt_local(&a_work, a_slot, live_values);
        status = sel_move_register(sel, &b_work,
                                   sel_register_width(target,
                                                      &b_work),
                                   fresh);
        if (status != SC_OK) {
            return status;
        }
        b_work.kind = SC_LOC_REGISTER;
        b_work.location = (int32_t)fresh;
        b_work.u.scalar = (uint64_t)fresh;
    }

    /* Operand B preparation: materialize what the rule cannot
     * take directly (immediates the rule lacks IMM_B or the range
     * for, memory forms the rule lacks, spill slots). The request
     * keeps A and the recipe's fixed set. */
    if (best.b_mat && b_work.kind != SC_LOC_REGISTER) {
        size_t needed;
        size_t a_slot = SEL_LIVE_MAX;

        status = sel_fixed_guards(rule, target, guards,
                                  &guard_count);
        if (status != SC_OK) {
            return status;
        }
        needed = (a_work.kind == SC_LOC_REGISTER ? 1u : 0u)
            + guard_count;
        if (needed > SEL_LIVE_MAX) {
            /* M2: the window would overflow; never drop an entry
             * silently (a dropped guard is a miscompile). */
            return SC_ERROR;
        }
        live_count = 0u;
        if (a_work.kind == SC_LOC_REGISTER) {
            a_slot = live_count;
            live_values[live_count] = a_work;
            keep_mask[live_count] = 1u;
            ++live_count;
        }
        for (i = 0u; i < guard_count; ++i) {
            live_values[live_count] = guards[i];
            keep_mask[live_count] = 1u;
            ++live_count;
        }
        if (b_work.kind == SC_LOC_IMMEDIATE) {
            status = sel_materialize_imm(sel, &b_work, width,
                                         SC_RESOURCE_INVALID,
                                         live_values, keep_mask,
                                         live_count, &b_work);
        } else {
            status = sel_materialize_load(sel, &b_work, width,
                                          SC_RESOURCE_INVALID,
                                          live_values, keep_mask,
                                          live_count, &b_work);
        }
        if (status != SC_OK) {
            return status;
        }
        /* H1: adopt any local-slice mutation into the surviving
         * working copy. */
        sel_adopt_local(&a_work, a_slot, live_values);
    }

    /* Step 5: acquire the result resource through the allocator.
     * The want is the rule's constrained result resource, or the
     * tied A's register, or a free choice. A tied A whose recipe
     * writes a fixed resource before the first result step cannot
     * donate its register (that write would clobber the value
     * before the result step consumes it): the result becomes a
     * free guarded resource and the A preservation MOVE below
     * carries the value into it (design 5.6.6, the file header's
     * tied destination safety rule). The live set is derived per
     * the keep protocol (file header); one retry implements the
     * documented fallback for a constrained want the allocator
     * cannot make free (regalloc.c contract resolution 6). */
    if (produces_result) {
        SC_ResourceId want = rule->result_resource != 0u
            ? (SC_ResourceId)rule->result_resource
            : SC_RESOURCE_INVALID;
        unsigned attempt;
        size_t a_slot = SEL_LIVE_MAX;
        size_t b_slot = SEL_LIVE_MAX;

        if (want == SC_RESOURCE_INVALID && tied
            && a_work.kind == SC_LOC_REGISTER) {
            if (sel_tied_clobber_before_write(
                    rule, target,
                    (SC_ResourceId)(uint16_t)a_work.location)) {
                result_forced = true;
            } else {
                want = (SC_ResourceId)(uint16_t)a_work.location;
            }
        }
        if (want == SC_RESOURCE_INVALID) {
            want = 0u;
        }
        for (attempt = 0u; attempt < 2u; ++attempt) {
            bool free_choice = attempt != 0u || want == 0u;
            /* A tied rule writes its result BEFORE the recipe when
             * it materializes A into the result (A not a register
             * and not a direct immediate, or the rule cannot take
             * A's form directly) or moves a preserved A there:
             * every operand the recipe then reads must survive
             * that early write, and the early write must miss the
             * recipe's fixed resources. A direct immediate A
             * writes nothing early: the recipe's own step is the
             * first write. */
            bool pre_recipe_write = tied
                && (result_forced || best.a_mat
                    || (a_work.kind != SC_LOC_REGISTER
                        && !a_imm_direct));

            first_write = sel_first_result_write_step(rule, want);
            if (pre_recipe_write) {
                first_write = 0u;
            }
            live_count = 0u;
            a_slot = SEL_LIVE_MAX;
            b_slot = SEL_LIVE_MAX;
            if (a_work.kind == SC_LOC_REGISTER
                && (result_forced
                    || (a_last_read != 0u
                        && (a_last_read > first_write
                            || (a_last_read == first_write
                                && free_choice))))) {
                a_slot = live_count;
                live_values[live_count] = a_work;
                keep_mask[live_count] = 1u;
                ++live_count;
            }
            if (b_work.kind == SC_LOC_REGISTER && b_last_read != 0u
                && (b_last_read > first_write
                    || (b_last_read == first_write
                        && free_choice))) {
                b_slot = live_count;
                live_values[live_count] = b_work;
                keep_mask[live_count] = 1u;
                ++live_count;
            }
            if (pre_recipe_write) {
                status = sel_fixed_guards(rule, target,
                                          guards, &guard_count);
                if (status != SC_OK) {
                    return status;
                }
                if (live_count + guard_count > SEL_LIVE_MAX) {
                    /* M2: the window would overflow; never drop an
                     * entry silently (a dropped guard is a
                     * miscompile). */
                    return SC_ERROR;
                }
                for (i = 0u; i < guard_count; ++i) {
                    live_values[live_count] = guards[i];
                    keep_mask[live_count] = 1u;
                    ++live_count;
                }
            }
            status = sel_request(
                sel, result_width,
                attempt == 0u ? want : 0u, live_values,
                live_count, keep_mask, &result_resource);
            if (status == SC_LIMIT_EXCEEDED && attempt == 0u
                && want != 0u && tied) {
                /* The documented selector fallback: materialize
                 * the result in a free resource and move A into
                 * it first (the retry rederives the live set for
                 * the free choice). */
                result_forced = true;
                continue;
            }
            break;
        }
        if (status != SC_OK) {
            return status;
        }
        /* H1: adopt any local-slice mutation into the surviving
         * working copies. */
        sel_adopt_local(&a_work, a_slot, live_values);
        sel_adopt_local(&b_work, b_slot, live_values);
    }

    /* Operand A preparation. The tied destination materializes A
     * into the granted result (or moves it there on the fallback);
     * a non tied rule materializes A into a fresh register guarded
     * by the granted result. A DIRECT immediate is exempt in both
     * paths: the recipe binds it from the original descriptor, so
     * any materialization would duplicate the emission. */
    if (op != SC_SEMOP_JUMP) {
        bool a_needs_material = best.a_mat
            || (tied && !a_imm_direct
                && (a_work.kind != SC_LOC_REGISTER
                    || result_forced));
        bool into_result = tied;

        if (a_needs_material) {
            if (into_result) {
                if (a_work.kind == SC_LOC_REGISTER) {
                    /* The fallback move of a surviving tied A. */
                    status = sel_move_register(sel, &a_work, width,
                                               result_resource);
                    if (status != SC_OK) {
                        return status;
                    }
                    a_work.location = (int32_t)result_resource;
                    a_work.u.scalar = (uint64_t)result_resource;
                } else if (a_work.kind == SC_LOC_IMMEDIATE) {
                    status = sel_materialize_imm(
                        sel, &a_work, width, result_resource,
                        NULL, NULL, 0u, &a_work);
                } else {
                    status = sel_materialize_load(
                        sel, &a_work, width, result_resource, NULL,
                        NULL, 0u, &a_work);
                }
                if (status != SC_OK) {
                    return status;
                }
            } else {
                size_t needed;
                size_t b_slot = SEL_LIVE_MAX;

                status = sel_fixed_guards(rule, target, guards,
                                          &guard_count);
                if (status != SC_OK) {
                    return status;
                }
                needed = (b_work.kind == SC_LOC_REGISTER ? 1u : 0u)
                    + (produces_result ? 1u : 0u) + guard_count;
                if (needed > SEL_LIVE_MAX) {
                    /* M2: the window would overflow; never drop an
                     * entry silently (a dropped guard is a
                     * miscompile). */
                    return SC_ERROR;
                }
                live_count = 0u;
                if (b_work.kind == SC_LOC_REGISTER) {
                    b_slot = live_count;
                    live_values[live_count] = b_work;
                    keep_mask[live_count] = 1u;
                    ++live_count;
                }
                if (produces_result) {
                    /* The granted result must not become the
                     * materialization source register. */
                    sel_value_init(&live_values[live_count]);
                    live_values[live_count].kind
                        = SC_LOC_REGISTER;
                    live_values[live_count].location
                        = (int32_t)result_resource;
                    live_values[live_count].u.scalar
                        = (uint64_t)result_resource;
                    keep_mask[live_count] = 1u;
                    ++live_count;
                }
                /* M3: the recipe's fixed set is kept too. A could
                 * otherwise materialize onto a resource the recipe
                 * writes BEFORE reading A (the variable shift
                 * count preload); the B path above has always done
                 * this, and the pre M3 safety relied only on the
                 * description's step order. */
                for (i = 0u; i < guard_count; ++i) {
                    live_values[live_count] = guards[i];
                    keep_mask[live_count] = 1u;
                    ++live_count;
                }
                if (a_work.kind == SC_LOC_IMMEDIATE) {
                    status = sel_materialize_imm(
                        sel, &a_work, width,
                        SC_RESOURCE_INVALID, live_values, keep_mask,
                        live_count, &a_work);
                } else {
                    status = sel_materialize_load(
                        sel, &a_work, width, SC_RESOURCE_INVALID,
                        live_values, keep_mask, live_count,
                        &a_work);
                }
                if (status != SC_OK) {
                    return status;
                }
                /* H1: adopt any local-slice mutation into the
                 * surviving working copy (a_work was just replaced
                 * by the materialization output). */
                sel_adopt_local(&b_work, b_slot, live_values);
            }
        }
    }

    /* Steps 6 to 8: demand driven spilling already happened inside
     * the requests through the move callback; instantiate the
     * recipe (the spool owns the appended counter). */
    status = sel_emit_recipe(sel, rule, width, result_width, &a_work,
                             &b_work, b != NULL,
                             a != NULL
                                 && a->kind == SC_LOC_IMMEDIATE
                                     ? a
                                     : NULL,
                             produces_result
                                 ? result_resource
                                 : SC_RESOURCE_INVALID,
                             label_id);
    if (status != SC_OK) {
        return status;
    }

    /* Step 9: the result descriptor (file header for the
     * SC_VALUE_UNSIGNED derivation). */
    if (produces_result && out_value != NULL) {
        sel_value_init(out_value);
        out_value->type_id = result_type;
        out_value->kind = SC_LOC_REGISTER;
        out_value->location = (int32_t)result_resource;
        out_value->u.scalar = (uint64_t)result_resource;
        if (sel_result_unsigned(op, a, b)) {
            out_value->flags = (uint8_t)(out_value->flags
                                        | SC_VALUE_UNSIGNED);
        }
    }
    return SC_OK;
}

/* ---------------------------------------------------------------- */
/* Public emit API                                                   */
/* ---------------------------------------------------------------- */

SC_Status sc_selector_emit(SC_Selector *sel, SC_SemanticOp op,
                           uint32_t result_type, uint8_t width_bytes,
                           const SC_Value *a, const SC_Value *b,
                           uint32_t label_id,
                           const SC_Value *live, size_t live_count,
                           const uint8_t *keep_mask,
                           SC_Value *out_value)
{
    bool op_unsigned;
    bool produces_result;
    SC_Status status;

    /* Step 1: validation (design 5.6.3). NULL arguments and
     * unknown semantic operations are caller programming errors.
     * The caller live fields are set only after the LAST validation
     * return and cleared immediately after the core call, so no
     * early return can leak them into the next emission (L3).
     */
    if (sel == NULL || !sel->live) {
        return SC_INVALID_ARGUMENT;
    }
    if (live == NULL && live_count != 0u) {
        return SC_INVALID_ARGUMENT;
    }
    if ((int)op < 0 || op >= SC_SEMOP_COUNT) {
        return SC_INVALID_ARGUMENT;
    }
    produces_result = op != SC_SEMOP_BRANCH && op != SC_SEMOP_JUMP
        && op != SC_SEMOP_STORE;
    if (produces_result && out_value == NULL) {
        return SC_INVALID_ARGUMENT;
    }
    if (!sel_width_valid(width_bytes)) {
        /* Integer promotions guarantee widths 4 and 8 for the
         * arithmetic and comparison profile; MOVE, LOAD and
         * STORE carry the byte and word forms. Anything else is
         * a caller bug (the brief's step 1: SC_ERROR). */
        return SC_ERROR;
    }
    if (sel_op_needs_promoted_width(op)
        && width_bytes != 4u && width_bytes != 8u) {
        return SC_ERROR;
    }
    if (op == SC_SEMOP_JUMP) {
        if (a != NULL || b != NULL) {
            return SC_INVALID_ARGUMENT;
        }
        if (label_id == 0u) {
            return SC_INVALID_ARGUMENT;
        }
    } else {
        if (a == NULL) {
            return SC_INVALID_ARGUMENT;
        }
        if (a->kind != SC_LOC_IMMEDIATE
            && a->kind != SC_LOC_REGISTER
            && a->kind != SC_LOC_STACK
            && a->kind != SC_LOC_MEMORY) {
            return SC_INVALID_ARGUMENT;
        }
        if (sel_op_is_binary(op)) {
            if (b == NULL) {
                return SC_INVALID_ARGUMENT;
            }
            if (b->kind != SC_LOC_IMMEDIATE
                && b->kind != SC_LOC_REGISTER
                && b->kind != SC_LOC_STACK
                && b->kind != SC_LOC_MEMORY) {
                return SC_INVALID_ARGUMENT;
            }
        } else if (op != SC_SEMOP_STORE) {
            if (sel_op_is_unary(op) && b != NULL) {
                return SC_INVALID_ARGUMENT;
            }
        }
        if (op == SC_SEMOP_STORE) {
            if (b == NULL || b->kind != SC_LOC_MEMORY) {
                return SC_INVALID_ARGUMENT;
            }
        }
        if (a->kind == SC_LOC_IMMEDIATE && b != NULL
            && b->kind == SC_LOC_IMMEDIATE) {
            /* The expression engine folds constants before the
             * selector (the settled cross agent protocol and the
             * header contract: the selector is never called with
             * two immediate operands). */
            return SC_INVALID_ARGUMENT;
        }
        if (op == SC_SEMOP_LOAD
            && a->kind != SC_LOC_MEMORY && a->kind != SC_LOC_STACK) {
            return SC_INVALID_ARGUMENT;
        }
    }
    if ((op == SC_SEMOP_BRANCH || op == SC_SEMOP_JUMP)
        && label_id == 0u) {
        return SC_INVALID_ARGUMENT;
    }

    op_unsigned = sel_result_unsigned(op, a, b);
    if (op == SC_SEMOP_BRANCH
        || (op >= SC_SEMOP_CMP_LT && op <= SC_SEMOP_CMP_NE)) {
        /* A direct BRANCH call and every CMP_* emission derive
         * the signedness from the compared OPERANDS (the
         * descriptor flags), never from the int typed result
         * (the file header contract; the wave 5 selector test
         * found the unsigned compare selecting the signed
         * condition). */
        bool a_unsigned = a != NULL
            && (a->flags & SC_VALUE_UNSIGNED) != 0u;
        bool b_unsigned = b != NULL
            && (b->flags & SC_VALUE_UNSIGNED) != 0u;

        op_unsigned = a_unsigned || b_unsigned;
    }

    sel->caller_live = live;
    sel->caller_live_count = live_count;
    sel->caller_keep = keep_mask;
    status = sel_emit_core(sel, op, result_type, width_bytes, a,
                           b, label_id, false, 0u, op_unsigned,
                           out_value);
    sel->caller_live = NULL;
    sel->caller_live_count = 0u;
    sel->caller_keep = NULL;
    return status;
}

SC_Status sc_selector_emit_jump(SC_Selector *sel, uint32_t label_id)
{
    if (sel == NULL || !sel->live) {
        return SC_INVALID_ARGUMENT;
    }
    if (label_id == 0u) {
        return SC_INVALID_ARGUMENT;
    }
    /* The JUMP rule carries no width bearing slot; width 4 is a
     * dummy that passes the promoted width validation. */
    sel->caller_live = NULL;
    sel->caller_live_count = 0u;
    sel->caller_keep = NULL;
    return sel_emit_core(sel, SC_SEMOP_JUMP, 0u, 4u, NULL, NULL,
                         label_id, false, 0u, false, NULL);
}

SC_Status sc_selector_emit_branch(SC_Selector *sel, SC_SemanticOp op,
                                  bool is_unsigned, uint8_t width_bytes,
                                  const SC_Value *a, const SC_Value *b,
                                  uint32_t label_id,
                                  const SC_Value *live, size_t live_count,
                                  const uint8_t *keep_mask)
{
    uint8_t condition;

    if (sel == NULL || !sel->live) {
        return SC_INVALID_ARGUMENT;
    }
    if (op < SC_SEMOP_CMP_LT || op > SC_SEMOP_CMP_NE) {
        return SC_INVALID_ARGUMENT;
    }
    if (a == NULL || b == NULL) {
        return SC_INVALID_ARGUMENT;
    }
    if (width_bytes != 4u && width_bytes != 8u) {
        return SC_ERROR;
    }
    if (label_id == 0u) {
        return SC_INVALID_ARGUMENT;
    }
    if (a->kind == SC_LOC_IMMEDIATE && b->kind == SC_LOC_IMMEDIATE) {
        return SC_INVALID_ARGUMENT;
    }
    /* The description's condition for (comparison, signedness),
     * learned from the comparison rules' condition carrying step
     * (file header); the branch rules carry the same vocabulary.
     */
    if (!sel_compare_condition(sel, op, is_unsigned, &condition)) {
        return SC_ERROR;
    }
    {
        SC_Status status;

        sel->caller_live = live;
        sel->caller_live_count = live_count;
        sel->caller_keep = keep_mask;
        status = sel_emit_core(sel, SC_SEMOP_BRANCH, 0u,
                               width_bytes, a, b, label_id, true,
                               condition, is_unsigned, NULL);
        sel->caller_live = NULL;
        sel->caller_live_count = 0u;
        sel->caller_keep = NULL;
        return status;
    }
}

/*
 * Merge service for the expression engine's control flow glue
 * (design 2.4): moves or stores the value of a into the location
 * the engine already holds. dst is never re-allocated; live and
 * keep_mask are the engine's other held values and flow into every
 * internal request ONLY through the caller_live merge (M4: the
 * internal materializations pass no local entries — passing the
 * same array as BOTH caller lives and locals would duplicate every
 * entry and spill a victim twice — and sel_request hands the
 * caller's array to the allocator directly, so in-place victim
 * mutations reach the engine's descriptors; design 5.5.4).
 */
SC_Status sc_selector_emit_merge(SC_Selector *sel,
                                 const SC_Value *dst,
                                 uint8_t width_bytes,
                                 const SC_Value *a,
                                 const SC_Value *live,
                                 size_t live_count,
                                 const uint8_t *keep_mask,
                                 SC_Value *out_value)
{
    SC_Status status;

    if (sel == NULL || !sel->live || dst == NULL || a == NULL
        || out_value == NULL) {
        return SC_INVALID_ARGUMENT;
    }
    if (live == NULL && live_count != 0u) {
        return SC_INVALID_ARGUMENT;
    }
    if (!sel_width_valid(width_bytes)) {
        return SC_ERROR;
    }
    sel->caller_live = live;
    sel->caller_live_count = live_count;
    sel->caller_keep = keep_mask;

    if (dst->kind == SC_LOC_STACK) {
        /* The held location is a spill slot: the merge is a store
         * through the slot's memory operand. */
        SC_Value slot_val = *dst;
        SC_Value src_work;

        slot_val.kind = SC_LOC_MEMORY;
        slot_val.flags &= (uint8_t)~SC_VALUE_LVALUE;
        slot_val.u.mem.kind = SC_OPERAND_NONE;
        {
            SC_Operand mem;

            status = sc_spool_spill_slot_operand(
                sel->spool, (uint32_t)dst->location, width_bytes,
                &mem);
            if (status != SC_OK) {
                sel->caller_live = NULL;
                sel->caller_live_count = 0u;
                sel->caller_keep = NULL;
                return status;
            }
            slot_val.u.mem = mem;
        }
        src_work = *a;
        if (src_work.kind == SC_LOC_MEMORY) {
            status = sel_materialize_load(
                sel, &src_work, width_bytes,
                SC_RESOURCE_INVALID, NULL, NULL, 0u,
                &src_work);
            if (status != SC_OK) {
                sel->caller_live = NULL;
                sel->caller_live_count = 0u;
                sel->caller_keep = NULL;
                return status;
            }
        }
        if (src_work.kind == SC_LOC_STACK) {
            SC_Value reloaded;

            status = sel_materialize_load(
                sel, &src_work, width_bytes,
                SC_RESOURCE_INVALID, NULL, NULL, 0u,
                &reloaded);
            if (status != SC_OK) {
                sel->caller_live = NULL;
                sel->caller_live_count = 0u;
                sel->caller_keep = NULL;
                return status;
            }
            src_work = reloaded;
        }
        status = sel_emit_core(sel, SC_SEMOP_STORE, a->type_id,
                               width_bytes, &src_work, &slot_val,
                               0u, false, 0u, false, NULL);
    } else if (dst->kind == SC_LOC_REGISTER) {
        /* The held location is a register: a register source is a
         * forced register move; an immediate materializes
         * directly into the held register. Memory and spilled
         * sources load first. */
        SC_Value src_work = *a;

        if (src_work.kind == SC_LOC_MEMORY ||
            src_work.kind == SC_LOC_STACK) {
            status = sel_materialize_load(
                sel, &src_work, width_bytes,
                SC_RESOURCE_INVALID, NULL, NULL, 0u,
                &src_work);
            if (status != SC_OK) {
                sel->caller_live = NULL;
                sel->caller_live_count = 0u;
                sel->caller_keep = NULL;
                return status;
            }
        }
        if (src_work.kind == SC_LOC_IMMEDIATE) {
            status = sel_materialize_imm(
                sel, &src_work, width_bytes,
                (SC_ResourceId)dst->location, NULL, NULL, 0u,
                &src_work);
        } else if (src_work.kind == SC_LOC_REGISTER &&
                   (SC_ResourceId)src_work.location
                       == (SC_ResourceId)dst->location) {
            status = SC_OK; /* identity: already in place */
        } else {
            sel_best_rule best;
            const SC_SelectorRule *rule;

            sel_select_best(sel, SC_SEMOP_MOVE, width_bytes,
                            (src_work.flags & SC_VALUE_UNSIGNED)
                                != 0u,
                            &src_work, NULL, false, 0u, &best);
            if (!best.found) {
                status = SC_ERROR;
            } else {
                rule = sc_target_rule(sel->target, best.id);
                if (rule == NULL) {
                    status = SC_ERROR;
                } else {
                    status = sel_emit_forced(
                        sel, rule, width_bytes, width_bytes,
                        &src_work, NULL,
                        (SC_ResourceId)dst->location);
                }
            }
        }
    } else {
        status = SC_INVALID_ARGUMENT;
    }

    sel->caller_live = NULL;
    sel->caller_live_count = 0u;
    sel->caller_keep = NULL;
    if (status != SC_OK) {
        return status;
    }
    *out_value = *dst;
    out_value->type_id = a->type_id;
    out_value->flags = a->flags & SC_VALUE_UNSIGNED;
    return SC_OK;
}

/* ---------------------------------------------------------------- */
/* Lifecycle and statistics                                          */
/* ---------------------------------------------------------------- */

SC_Status sc_selector_create(SC_Selector **out, SC_Spool *spool,
                             SC_RegAlloc *alloc,
                             const SC_TargetDesc *target,
                             SC_Arena *scratch)
{
    SC_Selector *sel = &sc_selector_instance;
    SC_Status status;

    if (out == NULL || spool == NULL || alloc == NULL
        || target == NULL || scratch == NULL) {
        return SC_INVALID_ARGUMENT;
    }
    /* The singleton discipline (the interner pattern): creating
     * while live reinitializes the borrowed binding first. */
    sel->spool = spool;
    sel->alloc = alloc;
    sel->target = target;
    sel->scratch = scratch;
    sel->caller_live = NULL;
    sel->caller_live_count = 0u;
    sel->caller_keep = NULL;
    sel->rules_examined = 0u;
    sel->rules_selected = 0u;
    sel->legalizations = 0u;
    sel->live = true;
    sc_selector_instance_live = true;
    /* Register as the allocator's move emitter so spills and
     * reloads are selected and emitted here (design 3.2: the
     * selector is the only emitter). */
    status = sc_regalloc_set_move_emitter(alloc, sel_move_callback,
                                          sel);
    if (status != SC_OK) {
        sel->live = false;
        sc_selector_instance_live = false;
        return status;
    }
    *out = sel;
    return SC_OK;
}

void sc_selector_destroy(SC_Selector *sel)
{
    if (sel == NULL) {
        return;
    }
    sel->spool = NULL;
    sel->alloc = NULL;
    sel->target = NULL;
    sel->scratch = NULL;
    sel->live = false;
    sc_selector_instance_live = false;
}

uint64_t sc_selector_stat_rules_examined(const SC_Selector *sel)
{
    if (sel == NULL) {
        return 0u;
    }
    return sel->rules_examined;
}

uint64_t sc_selector_stat_rules_selected(const SC_Selector *sel)
{
    if (sel == NULL) {
        return 0u;
    }
    return sel->rules_selected;
}

uint64_t sc_selector_stat_legalizations(const SC_Selector *sel)
{
    if (sel == NULL) {
        return 0u;
    }
    return sel->legalizations;
}
