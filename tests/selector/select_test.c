/*
 * Online instruction selector tests (design sections 3.2, 5.6.1 to
 * 5.6.7, 9.13; the W5-D2 brief, selector half).
 *
 * These tests link the target description (src/target.c plus the
 * generated src/target_x86_64.c), the instruction spool, the
 * register allocator, and the selector. Resource ids, opcode ids,
 * and condition indices named below come from the identity contract
 * pinned in src/target_x86_64.h: tests may name target constants,
 * the selector module may not. Everything else (which register a
 * request grants, which rule a form selects) is asserted against
 * the description data and the documented selection order, never
 * against a second copy of the rule table.
 *
 * PROTOCOL NOTES (the settled cross agent contract, as documented
 * in src/instruction_select.c's file header and mirrored here
 * where the assertions depend on it):
 *   - every drive follows the engine lifecycle: activate the
 *     description, create the spool (description bound), the
 *     allocator, and the selector (which registers itself as the
 *     allocator's move emitter), append FUNCTION_BEGIN, emit, then
 *     FUNCTION_END, finalize, and read the records back;
 *   - register descriptors set BOTH location and u.scalar to the
 *     resource id (the frozen instruction.h documents both);
 *   - the live array passed to an emission is the caller's held
 *     values; the selector forwards them to every allocator
 *     request and never consumes them, but a spilled victim's
 *     descriptor IS updated in place in the caller's array (the
 *     H1 write-back: kind SC_LOC_STACK, location and u.slot the
 *     spill slot id), so the caller must read its descriptors
 *     back after the emission;
 *   - the allocator grants the first free class member in
 *     description order and spills the first freeable candidate's
 *     residents when no free member exists, so the first grant of
 *     a fresh width 8 request is the RAX family root and of a
 *     width 4 request the EAX view.
 *
 * LEGALIZATION COUNTER NOTE. A MOVE whose A is an immediate is
 * a tied rule (its recipe reads no A slot), so the emission is
 * the documented two record shape: the materializing move of A
 * into the granted result FIRST, then the recipe, which per the
 * description convention binds the immediate from A for MOVE and
 * STORE (src/instruction_select.c's IMM case comment) and must
 * therefore repeat the SAME immediate. Both records are asserted
 * below; the legalizations counter advances once for the
 * materialization.
 *
 * CONTRACT VIOLATIONS THESE TESTS DOCUMENT (reported to the
 * orchestrator; the assertions encode the documented contract and
 * fail until the selector is fixed):
 *   1. src/instruction_select.c sel_emit_step's IMM case binds
 *      the immediate from b_work whenever its kind is
 *      SC_LOC_IMMEDIATE, and a NULL caller operand b leaves b_work
 *      ZERO INITIALIZED as an immediate 0 sentinel; a MOVE of an
 *      immediate therefore emits its recipe record as
 *      MOV reg, 0, clobbering the just materialized value (the
 *      engine materializes short circuit results through exactly
 *      this path, src/expression.c). The convention comment in the
 *      same case says "A for MOVE and STORE".
 *   2. src/instruction_select.c sc_selector_emit derives
 *      op_unsigned for SC_SEMOP_CMP_* from sel_result_unsigned,
 *      which returns false for comparisons (the RESULT is int);
 *      the file header documents the OPERATION signedness as "the
 *      unsigned flag of a or b". An unsigned comparison therefore
 *      selects the signed condition (L instead of B) and
 *      miscompiles.
 *
 * No GCC probes were needed: no C23 semantic corner arises here.
 */

#define _POSIX_C_SOURCE 200809L /* mkdir(2) */

#include "instruction.h"
#include "instruction_select.h"
#include "regalloc.h"
#include "target.h"
#include "target_x86_64.h"
#include "scstd/arena.h"
#include "test_harness.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/stat.h>

/* --- fixture -------------------------------------------------------------- */

typedef struct {
    SC_Arena arena;              /* scratch borrowed by all three modules */
    SC_Spool *spool;             /* the emission target                   */
    SC_RegAlloc *alloc;          /* the allocator singleton               */
    SC_Selector *sel;            /* the selector singleton                */
    const SC_TargetDesc *target; /* the active description                */
} SC_SelFixture;

/*
 * The selector, allocator, and spool lifecycle of one engine
 * driven function: mkdir the temp directory, activate the built in
 * description, create the spool with the description bound, create
 * the allocator and the selector (the selector registers itself as
 * the allocator's move emitter), and append FUNCTION_BEGIN (the
 * spool requires it as the first record when present).
 */
static bool sc_sel_setup(SC_SelFixture *fx, const char *name,
                         uint64_t identity)
{
    SC_String temp_dir;
    SC_String function_name;
    SC_Instruction begin = {0};
    size_t length = 0u;

    while (name[length] != '\0') {
        ++length;
    }
    if (mkdir("build", 0775) != 0 && errno != EEXIST) {
        return false;
    }
    if (sc_arena_init(&fx->arena, 0u, 0u) != SC_OK) {
        return false;
    }
    if (sc_target_active() == NULL && sc_target_activate() != SC_OK) {
        sc_arena_destroy(&fx->arena);
        return false;
    }
    fx->target = sc_target_active();
    temp_dir.data = "build";
    temp_dir.length = 5u;
    function_name.data = name;
    function_name.length = length;
    if (sc_spool_create(&fx->spool, temp_dir, function_name, identity,
                        sc_target_fingerprint(fx->target),
                        &fx->arena) != SC_OK) {
        sc_arena_destroy(&fx->arena);
        return false;
    }
    if (sc_spool_set_target(fx->spool, fx->target) != SC_OK) {
        sc_spool_destroy(fx->spool);
        sc_arena_destroy(&fx->arena);
        return false;
    }
    if (sc_regalloc_create(&fx->alloc, fx->spool, fx->target,
                           &fx->arena) != SC_OK) {
        sc_spool_destroy(fx->spool);
        sc_arena_destroy(&fx->arena);
        return false;
    }
    if (sc_selector_create(&fx->sel, fx->spool, fx->alloc, fx->target,
                           &fx->arena) != SC_OK) {
        sc_spool_destroy(fx->spool);
        sc_arena_destroy(&fx->arena);
        return false;
    }
    begin.opcode = (uint16_t)SC_OP_FUNCTION_BEGIN;
    if (sc_spool_append(fx->spool, &begin) != SC_OK) {
        sc_selector_destroy(fx->sel);
        sc_regalloc_destroy(fx->alloc);
        sc_spool_destroy(fx->spool);
        sc_arena_destroy(&fx->arena);
        return false;
    }
    return true;
}

static void sc_sel_teardown(SC_SelFixture *fx)
{
    sc_selector_destroy(fx->sel);
    sc_regalloc_destroy(fx->alloc);
    sc_spool_destroy(fx->spool);
    sc_arena_destroy(&fx->arena);
}

/* Appends FUNCTION_END and finalizes (the labels, if any, must be
 * defined by the caller first). */
static SC_Status sc_sel_finish(SC_SelFixture *fx)
{
    SC_Instruction end = {0};

    end.opcode = (uint16_t)SC_OP_FUNCTION_END;
    if (sc_spool_append(fx->spool, &end) != SC_OK) {
        return SC_INVALID_ARGUMENT;
    }
    return sc_spool_finalize(fx->spool);
}

static bool sc_sel_read(const SC_SelFixture *fx, uint64_t index,
                        SC_Instruction *out)
{
    return sc_spool_read(fx->spool, index, out) == SC_OK;
}

/* --- descriptor and operand helpers --------------------------------------- */

static SC_Value sc_sel_value(uint8_t kind, uint8_t flags)
{
    SC_Value value;

    value.type_id = 0u;
    value.location = -1;
    value.escape_value_node = SC_ESCAPE_NODE_NONE;
    value.object_node = SC_ESCAPE_NODE_NONE;
    value.kind = kind;
    value.flags = flags;
    value.reserved = 0u;
    value.u.scalar = 0u;
    return value;
}

/* A register resident descriptor: location AND u.scalar both carry
 * the resource id (the frozen instruction.h documents both). */
static SC_Value sc_sel_reg(SC_ResourceId id, uint8_t flags)
{
    SC_Value value = sc_sel_value((uint8_t)SC_LOC_REGISTER, flags);

    value.location = (int32_t)id;
    value.u.scalar = (uint64_t)id;
    return value;
}

static SC_Value sc_sel_imm(uint64_t bits, uint8_t flags)
{
    SC_Value value = sc_sel_value((uint8_t)SC_LOC_IMMEDIATE, flags);

    value.u.scalar = bits;
    return value;
}

/*
 * A memory object descriptor. is_lvalue selects the object
 * designation flag: a STORE destination carries SC_VALUE_LVALUE
 * (an object designator), a load source is a prvalue with the flag
 * clear. Base ids come from the identity table and fit one byte.
 */
static SC_Value sc_sel_mem(uint8_t width, int64_t displacement,
                           SC_ResourceId base, bool is_lvalue)
{
    SC_Value value = sc_sel_value(
        (uint8_t)SC_LOC_MEMORY,
        is_lvalue ? (uint8_t)SC_VALUE_LVALUE : 0u);

    value.u.mem.kind = (uint8_t)SC_OPERAND_MEMORY;
    value.u.mem.width = width;
    value.u.mem.reg = 0u;
    value.u.mem.scale = 0u;
    value.u.mem.base = (uint8_t)base;
    value.u.mem.index = 0u;
    value.u.mem.segment = 0u;
    value.u.mem.flags = 0u;
    value.u.mem.value.memory.displacement = displacement;
    value.u.mem.value.memory.symbol_id = 0u;
    value.u.mem.value.memory.relocation_kind = 0u;
    return value;
}

static bool sc_sel_op_reg(const SC_Operand *op, SC_ResourceId id,
                          uint8_t width)
{
    return op->kind == (uint8_t)SC_OPERAND_REGISTER
        && (SC_ResourceId)op->reg == id && op->width == width;
}

static bool sc_sel_op_imm(const SC_Operand *op, uint64_t bits,
                          uint8_t width)
{
    return op->kind == (uint8_t)SC_OPERAND_IMMEDIATE
        && op->width == width && op->value.immediate == bits;
}

static bool sc_sel_op_mem(const SC_Operand *op, uint8_t width,
                          int64_t displacement, SC_ResourceId base)
{
    return op->kind == (uint8_t)SC_OPERAND_MEMORY
        && op->width == width
        && (SC_ResourceId)op->base == base
        && op->value.memory.displacement == displacement;
}

static bool sc_sel_op_label(const SC_Operand *op, uint32_t label_id)
{
    return op->kind == (uint8_t)SC_OPERAND_LABEL
        && op->value.label_id == label_id;
}

/* --- lifecycle and argument validation ------------------------------------ */

/*
 * Create and destroy lifecycle: the counters start at zero, one
 * emission advances them, a create while live reinitializes the
 * singleton (the interner pattern), NULL create arguments are
 * rejected, the accessors tolerate NULL, and an emission after
 * destroy fails with SC_INVALID_ARGUMENT.
 */
static void create_destroy_lifecycle(void)
{
    SC_SelFixture fx;
    SC_Selector *second = NULL;
    SC_Value a;
    SC_Value out;

    SC_TEST_ASSERT(sc_sel_setup(&fx, "sel_life", 1u));
    SC_TEST_ASSERT_EQ_U64(
        sc_selector_stat_rules_examined(fx.sel), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_selector_stat_rules_selected(fx.sel), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_selector_stat_legalizations(fx.sel), 0u);

    a = sc_sel_reg(SC_RES_RBX, 0u);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit(fx.sel, SC_SEMOP_MOVE, 0u, 8u, &a,
                                   NULL, 0u, NULL, 0u, NULL, &out),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT(sc_selector_stat_rules_examined(fx.sel) > 0u);
    SC_TEST_ASSERT_EQ_U64(sc_selector_stat_rules_selected(fx.sel), 1u);

    /* Create while live reinitializes: same singleton, zeroed. */
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_create(&second, fx.spool, fx.alloc,
                                     fx.target, &fx.arena),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT(second == fx.sel);
    SC_TEST_ASSERT_EQ_U64(
        sc_selector_stat_rules_examined(fx.sel), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_selector_stat_rules_selected(fx.sel), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_selector_stat_legalizations(fx.sel), 0u);

    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_create(NULL, fx.spool, fx.alloc, fx.target,
                                     &fx.arena),
        (uint64_t)SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_create(&second, NULL, fx.alloc, fx.target,
                                     &fx.arena),
        (uint64_t)SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_create(&second, fx.spool, NULL, fx.target,
                                     &fx.arena),
        (uint64_t)SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_create(&second, fx.spool, fx.alloc, NULL,
                                     &fx.arena),
        (uint64_t)SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_create(&second, fx.spool, fx.alloc,
                                     fx.target, NULL),
        (uint64_t)SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(second == NULL || second == fx.sel);

    SC_TEST_ASSERT_EQ_U64(sc_selector_stat_rules_examined(NULL), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_selector_stat_rules_selected(NULL), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_selector_stat_legalizations(NULL), 0u);

    /* Emission after destroy fails; repeated destroy is harmless. */
    sc_selector_destroy(fx.sel);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit(fx.sel, SC_SEMOP_MOVE, 0u, 8u, &a,
                                   NULL, 0u, NULL, 0u, NULL, &out),
        (uint64_t)SC_INVALID_ARGUMENT);
    sc_selector_destroy(NULL);
    sc_selector_destroy(fx.sel);

    sc_sel_teardown(&fx);
}

/*
 * Step 1 rejection battery: both operands immediate (the engine
 * folds constants first), an unknown semantic operation, widths
 * outside the M5 profile, arithmetic below the promoted width, the
 * NULL argument shapes, JUMP with operands or a zero label, LOAD
 * with a non memory source, STORE with a non memory destination,
 * BRANCH without a label, and the branch and jump wrappers' own
 * validation. No rejected call emits a record.
 */
static void negative_validation(void)
{
    SC_SelFixture fx;
    SC_Value a = sc_sel_reg(SC_RES_RBX, 0u);
    SC_Value b = sc_sel_reg(SC_RES_RCX, 0u);
    SC_Value imm_a = sc_sel_imm(5u, 0u);
    SC_Value imm_b = sc_sel_imm(7u, 0u);
    SC_Value out;

    SC_TEST_ASSERT(sc_sel_setup(&fx, "sel_neg", 2u));

    /* Both operands immediate: the selector never sees them. */
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit(fx.sel, SC_SEMOP_ADD, 0u, 8u, &imm_a,
                                   &imm_b, 0u, NULL, 0u, NULL, &out),
        (uint64_t)SC_INVALID_ARGUMENT);
    /* Unknown semantic operations. */
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit(fx.sel, SC_SEMOP_COUNT, 0u, 8u, &a,
                                   &b, 0u, NULL, 0u, NULL, &out),
        (uint64_t)SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit(fx.sel, (SC_SemanticOp)999, 0u, 8u,
                                   &a, &b, 0u, NULL, 0u, NULL, &out),
        (uint64_t)SC_INVALID_ARGUMENT);
    /* Width 3 is outside the 1/2/4/8 profile. */
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit(fx.sel, SC_SEMOP_MOVE, 0u, 3u, &a,
                                   NULL, 0u, NULL, 0u, NULL, &out),
        (uint64_t)SC_ERROR);
    /* Arithmetic and comparison below the promoted width. */
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit(fx.sel, SC_SEMOP_ADD, 0u, 1u, &a,
                                   &b, 0u, NULL, 0u, NULL, &out),
        (uint64_t)SC_ERROR);
    /* NULL selector, NULL output, NULL operands. */
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit(NULL, SC_SEMOP_ADD, 0u, 8u, &a, &b,
                                   0u, NULL, 0u, NULL, &out),
        (uint64_t)SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit(fx.sel, SC_SEMOP_ADD, 0u, 8u, &a,
                                   &b, 0u, NULL, 0u, NULL, NULL),
        (uint64_t)SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit(fx.sel, SC_SEMOP_ADD, 0u, 8u, NULL,
                                   &b, 0u, NULL, 0u, NULL, &out),
        (uint64_t)SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit(fx.sel, SC_SEMOP_ADD, 0u, 8u, &a,
                                   NULL, 0u, NULL, 0u, NULL, &out),
        (uint64_t)SC_INVALID_ARGUMENT);
    /* A NULL live array with a nonzero count. */
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit(fx.sel, SC_SEMOP_ADD, 0u, 8u, &a,
                                   &b, 0u, NULL, 2u, NULL, &out),
        (uint64_t)SC_INVALID_ARGUMENT);
    /* A unary operation with a second operand. */
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit(fx.sel, SC_SEMOP_MOVE, 0u, 8u, &a,
                                   &b, 0u, NULL, 0u, NULL, &out),
        (uint64_t)SC_INVALID_ARGUMENT);
    /* JUMP takes no operands and needs a label. */
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit(fx.sel, SC_SEMOP_JUMP, 0u, 4u, &a,
                                   NULL, 1u, NULL, 0u, NULL, NULL),
        (uint64_t)SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit(fx.sel, SC_SEMOP_JUMP, 0u, 4u, NULL,
                                   NULL, 0u, NULL, 0u, NULL, NULL),
        (uint64_t)SC_INVALID_ARGUMENT);
    /* LOAD needs a memory or spill slot source. */
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit(fx.sel, SC_SEMOP_LOAD, 0u, 8u, &a,
                                   NULL, 0u, NULL, 0u, NULL, &out),
        (uint64_t)SC_INVALID_ARGUMENT);
    /* STORE needs a memory lvalue destination. */
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit(fx.sel, SC_SEMOP_STORE, 0u, 8u, &a,
                                   &b, 0u, NULL, 0u, NULL, NULL),
        (uint64_t)SC_INVALID_ARGUMENT);
    /* BRANCH needs a label. */
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit(fx.sel, SC_SEMOP_BRANCH, 0u, 4u, &a,
                                   &b, 0u, NULL, 0u, NULL, NULL),
        (uint64_t)SC_INVALID_ARGUMENT);

    /* The branch wrapper's own validation. */
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit_branch(NULL, SC_SEMOP_CMP_LT, false,
                                          4u, &a, &b, 1u, NULL, 0u,
                                          NULL),
        (uint64_t)SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit_branch(fx.sel, SC_SEMOP_ADD, false,
                                          4u, &a, &b, 1u, NULL, 0u,
                                          NULL),
        (uint64_t)SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit_branch(fx.sel, SC_SEMOP_CMP_LT, false,
                                          4u, &a, NULL, 1u, NULL, 0u,
                                          NULL),
        (uint64_t)SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit_branch(fx.sel, SC_SEMOP_CMP_LT, false,
                                          1u, &a, &b, 1u, NULL, 0u,
                                          NULL),
        (uint64_t)SC_ERROR);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit_branch(fx.sel, SC_SEMOP_CMP_LT, false,
                                          4u, &a, &b, 0u, NULL, 0u,
                                          NULL),
        (uint64_t)SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit_branch(fx.sel, SC_SEMOP_CMP_LT, false,
                                          4u, &imm_a, &imm_b, 1u, NULL,
                                          0u, NULL),
        (uint64_t)SC_INVALID_ARGUMENT);
    /* The jump wrapper's own validation. */
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit_jump(NULL, 1u),
        (uint64_t)SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit_jump(fx.sel, 0u),
        (uint64_t)SC_INVALID_ARGUMENT);

    /* No rejected call emitted anything: BEGIN and END only. */
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_count(fx.spool), 1u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_sel_finish(&fx),
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_count(fx.spool), 2u);

    sc_sel_teardown(&fx);
}

/* --- MOVE forms ----------------------------------------------------------- */

/*
 * MOVE reg,reg at the same width: exactly one MOV record, the
 * source bound in slot 1, the result a fresh register (the rule's
 * recipe reads A, so the result is not tied to it). The first free
 * width 8 member of the description is the RAX family root.
 */
static void move_reg_same_width(void)
{
    SC_SelFixture fx;
    SC_Value a = sc_sel_reg(SC_RES_RBX, 0u);
    SC_Value out;
    SC_Instruction rec;

    SC_TEST_ASSERT(sc_sel_setup(&fx, "sel_mov_rr", 3u));
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit(fx.sel, SC_SEMOP_MOVE, 0u, 8u, &a,
                                   NULL, 0u, NULL, 0u, NULL, &out),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out.kind,
                          (uint64_t)SC_LOC_REGISTER);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out.location,
                          (uint64_t)SC_RES_RAX);
    SC_TEST_ASSERT_EQ_U64(out.u.scalar, (uint64_t)SC_RES_RAX);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_stat_rules_selected(fx.sel), 1u);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_stat_legalizations(fx.sel), 0u);

    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_sel_finish(&fx),
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_count(fx.spool), 3u);
    SC_TEST_ASSERT(sc_sel_read(&fx, 1u, &rec));
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.opcode, (uint64_t)SC_OP_MOV);
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.operand_count, 2u);
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[0], SC_RES_RAX, 8u));
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[1], SC_RES_RBX, 8u));

    sc_sel_teardown(&fx);
}

/*
 * MOVE reg,imm in range: the tied rule binds the ORIGINAL
 * immediate directly (the recipe's IMM slot reads A for MOVE,
 * the description convention), so a DIRECT immediate is exempt
 * from the tied destination materialization and the emission is
 * ONE record. (The gap era materialized the immediate into the
 * granted result first and the recipe then repeated the same
 * move: two identical records, two selected rules, one
 * legalization. The wave 5 short circuit and conditional
 * expression probes pinned the duplicated stream as a defect
 * and flipped this expectation; the IMM binding rule the gap
 * era test really protected — the record must carry A's own
 * value, not a placeholder — stays asserted below.)
 */
static void move_imm_in_range(void)
{
    SC_SelFixture fx;
    SC_Value a = sc_sel_imm(42u, 0u);
    SC_Value out;
    SC_Instruction rec;

    SC_TEST_ASSERT(sc_sel_setup(&fx, "sel_mov_ri", 4u));
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit(fx.sel, SC_SEMOP_MOVE, 0u, 8u, &a,
                                   NULL, 0u, NULL, 0u, NULL, &out),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out.location,
                          (uint64_t)SC_RES_RAX);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_stat_rules_selected(fx.sel), 1u);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_stat_legalizations(fx.sel), 0u);

    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_sel_finish(&fx),
                          (uint64_t)SC_OK);
    /* BEGIN, the recipe MOV, END. */
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_count(fx.spool), 3u);
    SC_TEST_ASSERT(sc_sel_read(&fx, 1u, &rec));
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.opcode, (uint64_t)SC_OP_MOV);
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.operand_count, 2u);
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[0], SC_RES_RAX, 8u));
    /* The record binds A's original immediate (the documented
     * convention); a different value here is the reported IMM
     * binding violation. */
    SC_TEST_ASSERT(sc_sel_op_imm(&rec.operands[1], 42u, 8u));

    sc_sel_teardown(&fx);
}

/*
 * MOVE reg,imm outside the sign aware 32 bit range at width 8:
 * the IMM64 move rule carries the full 64 bit bits directly
 * (the range limited rule could not), still as ONE record: the
 * recipe binds A's original immediate per the convention, so
 * the full value survives to the record. (Gap era: the
 * materializer's IMM64 rule plus the repeated recipe record;
 * flipped with move_imm_in_range by the wave 5 expression
 * probes.)
 */
static void move_imm64_out_of_range(void)
{
    SC_SelFixture fx;
    SC_Value a = sc_sel_imm(UINT64_C(0x123456789), 0u);
    SC_Value out;
    SC_Instruction rec;

    SC_TEST_ASSERT(sc_sel_setup(&fx, "sel_mov_i64", 5u));
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit(fx.sel, SC_SEMOP_MOVE, 0u, 8u, &a,
                                   NULL, 0u, NULL, 0u, NULL, &out),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out.location,
                          (uint64_t)SC_RES_RAX);

    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_sel_finish(&fx),
                          (uint64_t)SC_OK);
    /* BEGIN, the recipe MOV, END. */
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_count(fx.spool), 3u);
    SC_TEST_ASSERT(sc_sel_read(&fx, 1u, &rec));
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.opcode, (uint64_t)SC_OP_MOV);
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.operand_count, 2u);
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[0], SC_RES_RAX, 8u));
    /* The record must carry the SAME full bits (the convention
     * binds A for MOVE); a truncated or zeroed value here is the
     * reported IMM binding violation. */
    SC_TEST_ASSERT(sc_sel_op_imm(&rec.operands[1],
                                 UINT64_C(0x123456789), 8u));

    sc_sel_teardown(&fx);
}

/*
 * A widening MOVE (result width above the source register's view
 * width) selects the extension by the source's SC_VALUE_UNSIGNED
 * flag: the signed source emits MOVSX, the unsigned source MOVZX,
 * and the opcodes differ. The result keeps the source's flag (the
 * engine handshake documented in the selector's file header).
 */
static void move_widening_extension(void)
{
    SC_SelFixture fx;
    SC_Value signed_src = sc_sel_reg(SC_RES_EBX, 0u);
    SC_Value unsigned_src = sc_sel_reg(SC_RES_EBX,
                                       (uint8_t)SC_VALUE_UNSIGNED);
    SC_Value out;
    SC_Instruction rec;

    SC_TEST_ASSERT(sc_sel_setup(&fx, "sel_mov_wide", 6u));
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit(fx.sel, SC_SEMOP_MOVE, 0u, 8u,
                                   &signed_src, NULL, 0u, NULL, 0u,
                                   NULL, &out),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out.kind,
                          (uint64_t)SC_LOC_REGISTER);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out.flags & SC_VALUE_UNSIGNED, 0u);

    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit(fx.sel, SC_SEMOP_MOVE, 0u, 8u,
                                   &unsigned_src, NULL, 0u, NULL, 0u,
                                   NULL, &out),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT((out.flags & SC_VALUE_UNSIGNED) != 0u);

    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_sel_finish(&fx),
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT(sc_sel_read(&fx, 1u, &rec));
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.opcode,
                          (uint64_t)SC_OP_MOVSX);
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.operand_count, 2u);
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[0], SC_RES_RAX, 8u));
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[1], SC_RES_EBX, 4u));
    SC_TEST_ASSERT(sc_sel_read(&fx, 2u, &rec));
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.opcode,
                          (uint64_t)SC_OP_MOVZX);
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[0], SC_RES_RAX, 8u));
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[1], SC_RES_EBX, 4u));

    sc_sel_teardown(&fx);
}

/* --- ADD forms ------------------------------------------------------------ */

/*
 * ADD reg,reg: exactly one ADD record; the rule's recipe reads no
 * A slot, so the result is TIED to A's register and the result
 * descriptor's location equals A's location (the destructive two
 * operand form).
 */
static void add_reg_reg_destructive(void)
{
    SC_SelFixture fx;
    SC_Value a = sc_sel_reg(SC_RES_RBX, 0u);
    SC_Value b = sc_sel_reg(SC_RES_RCX, 0u);
    SC_Value out;
    SC_Instruction rec;

    SC_TEST_ASSERT(sc_sel_setup(&fx, "sel_add_rr", 7u));
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit(fx.sel, SC_SEMOP_ADD, 0u, 8u, &a,
                                   &b, 0u, NULL, 0u, NULL, &out),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out.location,
                          (uint64_t)SC_RES_RBX);
    SC_TEST_ASSERT_EQ_U64(out.u.scalar, (uint64_t)SC_RES_RBX);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_stat_rules_selected(fx.sel), 1u);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_stat_legalizations(fx.sel), 0u);

    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_sel_finish(&fx),
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_count(fx.spool), 3u);
    SC_TEST_ASSERT(sc_sel_read(&fx, 1u, &rec));
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.opcode, (uint64_t)SC_OP_ADD);
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.operand_count, 2u);
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[0], SC_RES_RBX, 8u));
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[1], SC_RES_RCX, 8u));

    sc_sel_teardown(&fx);
}

/* ADD reg,imm: one ADD record with the immediate in slot 1. */
static void add_reg_imm(void)
{
    SC_SelFixture fx;
    SC_Value a = sc_sel_reg(SC_RES_RBX, 0u);
    SC_Value b = sc_sel_imm(7u, 0u);
    SC_Value out;
    SC_Instruction rec;

    SC_TEST_ASSERT(sc_sel_setup(&fx, "sel_add_ri", 8u));
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit(fx.sel, SC_SEMOP_ADD, 0u, 8u, &a,
                                   &b, 0u, NULL, 0u, NULL, &out),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out.location,
                          (uint64_t)SC_RES_RBX);

    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_sel_finish(&fx),
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_count(fx.spool), 3u);
    SC_TEST_ASSERT(sc_sel_read(&fx, 1u, &rec));
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.opcode, (uint64_t)SC_OP_ADD);
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[0], SC_RES_RBX, 8u));
    SC_TEST_ASSERT(sc_sel_op_imm(&rec.operands[1], 7u, 8u));

    sc_sel_teardown(&fx);
}

/*
 * ADD imm,reg: the rule takes A in a register only, so A is
 * materialized FIRST into the tied result register (one extra MOV
 * record before the ADD) and the legalization counter advances.
 * The out of range immediate takes the same path through the
 * materializer's own IMM64 move rule, so the second emission's
 * extra MOV carries the full 64 bit bits.
 */
static void add_imm_reg_materializes(void)
{
    SC_SelFixture fx;
    SC_Value a = sc_sel_imm(5u, 0u);
    SC_Value big = sc_sel_imm(UINT64_C(0x123456789), 0u);
    SC_Value b = sc_sel_reg(SC_RES_RCX, 0u);
    SC_Value out;
    SC_Instruction rec;

    SC_TEST_ASSERT(sc_sel_setup(&fx, "sel_add_ir", 9u));
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit(fx.sel, SC_SEMOP_ADD, 0u, 8u, &a,
                                   &b, 0u, NULL, 0u, NULL, &out),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out.location,
                          (uint64_t)SC_RES_RAX);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_stat_rules_selected(fx.sel), 2u);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_stat_legalizations(fx.sel), 1u);

    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit(fx.sel, SC_SEMOP_ADD, 0u, 8u, &big,
                                   &b, 0u, NULL, 0u, NULL, &out),
        (uint64_t)SC_OK);

    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_sel_finish(&fx),
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_count(fx.spool), 6u);
    /* First emission: materialize then add. */
    SC_TEST_ASSERT(sc_sel_read(&fx, 1u, &rec));
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.opcode, (uint64_t)SC_OP_MOV);
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[0], SC_RES_RAX, 8u));
    SC_TEST_ASSERT(sc_sel_op_imm(&rec.operands[1], 5u, 8u));
    SC_TEST_ASSERT(sc_sel_read(&fx, 2u, &rec));
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.opcode, (uint64_t)SC_OP_ADD);
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[0], SC_RES_RAX, 8u));
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[1], SC_RES_RCX, 8u));
    /* Second emission: the out of range immediate materializes
     * through the IMM64 move rule with the full bits intact. */
    SC_TEST_ASSERT(sc_sel_read(&fx, 3u, &rec));
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.opcode, (uint64_t)SC_OP_MOV);
    SC_TEST_ASSERT(sc_sel_op_imm(&rec.operands[1],
                                 UINT64_C(0x123456789), 8u));
    SC_TEST_ASSERT(sc_sel_read(&fx, 4u, &rec));
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.opcode, (uint64_t)SC_OP_ADD);
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[0], SC_RES_RAX, 8u));
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[1], SC_RES_RCX, 8u));
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_stat_legalizations(fx.sel), 2u);

    sc_sel_teardown(&fx);
}

/* --- memory operands ------------------------------------------------------ */

/*
 * A width 1 memory load at result width 4 selects the extension by
 * the descriptor's SC_VALUE_UNSIGNED flag: the signed source emits
 * MOVSX, the unsigned source MOVZX, and the opcodes differ. The
 * memory operand lands in slot 1 at its own width.
 */
static void load_sign_extension(void)
{
    SC_SelFixture fx;
    SC_Value signed_mem = sc_sel_mem(1u, -20, SC_RES_RBP, false);
    SC_Value unsigned_mem;
    SC_Value out;
    SC_Instruction rec;

    unsigned_mem = sc_sel_mem(1u, -20, SC_RES_RBP, false);
    unsigned_mem.flags = (uint8_t)SC_VALUE_UNSIGNED;
    SC_TEST_ASSERT(sc_sel_setup(&fx, "sel_load_ext", 10u));
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit(fx.sel, SC_SEMOP_LOAD, 0u, 4u,
                                   &signed_mem, NULL, 0u, NULL, 0u,
                                   NULL, &out),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out.kind,
                          (uint64_t)SC_LOC_REGISTER);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out.location,
                          (uint64_t)SC_RES_EAX);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit(fx.sel, SC_SEMOP_LOAD, 0u, 4u,
                                   &unsigned_mem, NULL, 0u, NULL,
                                   0u, NULL, &out),
        (uint64_t)SC_OK);

    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_sel_finish(&fx),
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT(sc_sel_read(&fx, 1u, &rec));
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.opcode,
                          (uint64_t)SC_OP_MOVSX);
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.operand_count, 2u);
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[0], SC_RES_EAX, 4u));
    SC_TEST_ASSERT(sc_sel_op_mem(&rec.operands[1], 1u, -20,
                                 SC_RES_RBP));
    SC_TEST_ASSERT(sc_sel_read(&fx, 2u, &rec));
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.opcode,
                          (uint64_t)SC_OP_MOVZX);
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[0], SC_RES_EAX, 4u));
    SC_TEST_ASSERT(sc_sel_op_mem(&rec.operands[1], 1u, -20,
                                 SC_RES_RBP));

    sc_sel_teardown(&fx);
}

/*
 * Arithmetic with a memory A: the ADD rule takes A in a register
 * only, so the LOAD rule materializes the memory object into the
 * tied result register FIRST (one MOV record with the memory
 * operand in slot 1), then the ADD consumes it. The load counts as
 * one legalization.
 */
static void add_memory_operand(void)
{
    SC_SelFixture fx;
    SC_Value a = sc_sel_mem(4u, -24, SC_RES_RBP, false);
    SC_Value b = sc_sel_reg(SC_RES_ECX, 0u);
    SC_Value out;
    SC_Instruction rec;

    SC_TEST_ASSERT(sc_sel_setup(&fx, "sel_add_mr", 11u));
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit(fx.sel, SC_SEMOP_ADD, 0u, 4u, &a,
                                   &b, 0u, NULL, 0u, NULL, &out),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out.location,
                          (uint64_t)SC_RES_EAX);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_stat_legalizations(fx.sel), 1u);

    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_sel_finish(&fx),
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_count(fx.spool), 4u);
    SC_TEST_ASSERT(sc_sel_read(&fx, 1u, &rec));
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.opcode, (uint64_t)SC_OP_MOV);
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[0], SC_RES_EAX, 4u));
    SC_TEST_ASSERT(sc_sel_op_mem(&rec.operands[1], 4u, -24,
                                 SC_RES_RBP));
    SC_TEST_ASSERT(sc_sel_read(&fx, 2u, &rec));
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.opcode, (uint64_t)SC_OP_ADD);
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[0], SC_RES_EAX, 4u));
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[1], SC_RES_ECX, 4u));

    sc_sel_teardown(&fx);
}

/* --- division and shift recipes ------------------------------------------- */

/*
 * Signed DIV at width 8: the recipe [MOV AX,A][CQO][IDIV B]. The
 * result is constrained to the AX family (the rule's fixed result
 * resource), so the result descriptor's location is the RAX view
 * at the width used; the CQO step carries no operands.
 */
static void div_signed_w8(void)
{
    SC_SelFixture fx;
    SC_Value a = sc_sel_reg(SC_RES_RSI, 0u);
    SC_Value b = sc_sel_reg(SC_RES_RBX, 0u);
    SC_Value out;
    SC_Instruction rec;

    SC_TEST_ASSERT(sc_sel_setup(&fx, "sel_div_s8", 12u));
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit(fx.sel, SC_SEMOP_DIV, 0u, 8u, &a,
                                   &b, 0u, NULL, 0u, NULL, &out),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out.location,
                          (uint64_t)SC_RES_RAX);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_stat_rules_selected(fx.sel), 1u);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_stat_legalizations(fx.sel), 0u);

    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_sel_finish(&fx),
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_count(fx.spool), 5u);
    SC_TEST_ASSERT(sc_sel_read(&fx, 1u, &rec));
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.opcode, (uint64_t)SC_OP_MOV);
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[0], SC_RES_RAX, 8u));
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[1], SC_RES_RSI, 8u));
    SC_TEST_ASSERT(sc_sel_read(&fx, 2u, &rec));
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.opcode, (uint64_t)SC_OP_CQO);
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.operand_count, 0u);
    SC_TEST_ASSERT(sc_sel_read(&fx, 3u, &rec));
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.opcode,
                          (uint64_t)SC_OP_IDIV);
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.operand_count, 1u);
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[0], SC_RES_RBX, 8u));

    sc_sel_teardown(&fx);
}

/*
 * MOD shares the division recipe but constrains its result to the
 * DX family: same three records, result location the RDX view.
 */
static void mod_signed_w8(void)
{
    SC_SelFixture fx;
    SC_Value a = sc_sel_reg(SC_RES_RSI, 0u);
    SC_Value b = sc_sel_reg(SC_RES_RBX, 0u);
    SC_Value out;

    SC_TEST_ASSERT(sc_sel_setup(&fx, "sel_mod_s8", 13u));
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit(fx.sel, SC_SEMOP_MOD, 0u, 8u, &a,
                                   &b, 0u, NULL, 0u, NULL, &out),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out.location,
                          (uint64_t)SC_RES_RDX);

    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_sel_finish(&fx),
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_count(fx.spool), 5u);

    sc_sel_teardown(&fx);
}

/*
 * Unsigned DIV at width 8: the recipe zeroes the DX high half with
 * XOR instead of sign extending (the description documents why:
 * CQO would put garbage into the high dividend half and trap), and
 * the divide opcode is DIV, not IDIV.
 */
static void div_unsigned_w8(void)
{
    SC_SelFixture fx;
    SC_Value a = sc_sel_reg(SC_RES_RSI,
                            (uint8_t)SC_VALUE_UNSIGNED);
    SC_Value b = sc_sel_reg(SC_RES_RBX,
                            (uint8_t)SC_VALUE_UNSIGNED);
    SC_Value out;
    SC_Instruction rec;

    SC_TEST_ASSERT(sc_sel_setup(&fx, "sel_div_u8", 14u));
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit(fx.sel, SC_SEMOP_DIV, 0u, 8u, &a,
                                   &b, 0u, NULL, 0u, NULL, &out),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out.location,
                          (uint64_t)SC_RES_RAX);

    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_sel_finish(&fx),
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT(sc_sel_read(&fx, 1u, &rec));
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.opcode, (uint64_t)SC_OP_MOV);
    SC_TEST_ASSERT(sc_sel_read(&fx, 2u, &rec));
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.opcode, (uint64_t)SC_OP_XOR);
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[0], SC_RES_EDX, 4u));
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[1], SC_RES_EDX, 4u));
    SC_TEST_ASSERT(sc_sel_read(&fx, 3u, &rec));
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.opcode, (uint64_t)SC_OP_DIV);
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[0], SC_RES_RBX, 8u));

    sc_sel_teardown(&fx);
}

/*
 * Divisor relocation: B starts in a register whose family the
 * recipe fixes (the DX half of the AX:DX pair, reached through the
 * sibling MOD rule's result resource). The selector relocates B to
 * a fresh register FIRST (one extra MOVE record, one legalization),
 * then runs the recipe with B at its new home.
 */
static void div_divisor_relocation(void)
{
    SC_SelFixture fx;
    SC_Value a = sc_sel_reg(SC_RES_RSI, 0u);
    SC_Value b = sc_sel_reg(SC_RES_RDX, 0u);
    SC_Value out;
    SC_Instruction rec;

    SC_TEST_ASSERT(sc_sel_setup(&fx, "sel_div_rel", 15u));
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit(fx.sel, SC_SEMOP_DIV, 0u, 8u, &a,
                                   &b, 0u, NULL, 0u, NULL, &out),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out.location,
                          (uint64_t)SC_RES_RAX);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_stat_legalizations(fx.sel), 1u);

    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_sel_finish(&fx),
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_count(fx.spool), 6u);
    /* The relocation move comes first: B leaves the DX family. */
    SC_TEST_ASSERT(sc_sel_read(&fx, 1u, &rec));
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.opcode, (uint64_t)SC_OP_MOV);
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[0], SC_RES_RCX, 8u));
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[1], SC_RES_RDX, 8u));
    /* Then the recipe, with B bound at its new resource. */
    SC_TEST_ASSERT(sc_sel_read(&fx, 2u, &rec));
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.opcode, (uint64_t)SC_OP_MOV);
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[0], SC_RES_RAX, 8u));
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[1], SC_RES_RSI, 8u));
    SC_TEST_ASSERT(sc_sel_read(&fx, 3u, &rec));
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.opcode, (uint64_t)SC_OP_CQO);
    SC_TEST_ASSERT(sc_sel_read(&fx, 4u, &rec));
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.opcode,
                          (uint64_t)SC_OP_IDIV);
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[0], SC_RES_RCX, 8u));

    sc_sel_teardown(&fx);
}

/*
 * A variable shift count: the recipe [MOV CL, count][SHL reg, CL].
 * The count register is the fixed CL view; a count held in another
 * family is truncated to the 1 byte view of its own family (BL for
 * the RBX family). The shift rule reads no A slot, so the result
 * stays in A's register.
 */
static void shift_variable_count(void)
{
    SC_SelFixture fx;
    SC_Value a = sc_sel_reg(SC_RES_RSI, 0u);
    SC_Value b = sc_sel_reg(SC_RES_RBX, 0u);
    SC_Value out;
    SC_Instruction rec;

    SC_TEST_ASSERT(sc_sel_setup(&fx, "sel_shl_var", 16u));
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit(fx.sel, SC_SEMOP_SHL, 0u, 8u, &a,
                                   &b, 0u, NULL, 0u, NULL, &out),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out.location,
                          (uint64_t)SC_RES_RSI);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_stat_legalizations(fx.sel), 0u);

    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_sel_finish(&fx),
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_count(fx.spool), 4u);
    SC_TEST_ASSERT(sc_sel_read(&fx, 1u, &rec));
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.opcode, (uint64_t)SC_OP_MOV);
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.operand_count, 2u);
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[0], SC_RES_CL, 1u));
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[1], SC_RES_BL, 1u));
    SC_TEST_ASSERT(sc_sel_read(&fx, 2u, &rec));
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.opcode, (uint64_t)SC_OP_SHL);
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[0], SC_RES_RSI, 8u));
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[1], SC_RES_CL, 1u));

    sc_sel_teardown(&fx);
}

/*
 * Tied destination safety: a shift VALUE whose register family is
 * the count register's family would be clobbered by the count
 * preload before the shift consumes it. The selector declines the
 * tie, grants a fresh guarded resource, and moves A into it first
 * (the documented fallback; one legalization).
 */
static void shift_tied_clobber_fallback(void)
{
    SC_SelFixture fx;
    SC_Value a = sc_sel_reg(SC_RES_RCX, 0u);
    SC_Value b = sc_sel_reg(SC_RES_RBX, 0u);
    SC_Value out;
    SC_Instruction rec;

    SC_TEST_ASSERT(sc_sel_setup(&fx, "sel_shl_tie", 17u));
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit(fx.sel, SC_SEMOP_SHL, 0u, 8u, &a,
                                   &b, 0u, NULL, 0u, NULL, &out),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out.location,
                          (uint64_t)SC_RES_RAX);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_stat_legalizations(fx.sel), 1u);

    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_sel_finish(&fx),
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_count(fx.spool), 5u);
    /* The preservation move carries A into the fresh result. */
    SC_TEST_ASSERT(sc_sel_read(&fx, 1u, &rec));
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.opcode, (uint64_t)SC_OP_MOV);
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[0], SC_RES_RAX, 8u));
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[1], SC_RES_RCX, 8u));
    SC_TEST_ASSERT(sc_sel_read(&fx, 2u, &rec));
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[0], SC_RES_CL, 1u));
    SC_TEST_ASSERT(sc_sel_read(&fx, 3u, &rec));
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.opcode, (uint64_t)SC_OP_SHL);
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[0], SC_RES_RAX, 8u));
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[1], SC_RES_CL, 1u));

    sc_sel_teardown(&fx);
}

/* --- comparisons, stores, and control flow --------------------------------- */

/*
 * CMP_LT at width 4: the sequence [CMP][SETcc][MOVZX]. The signed
 * form carries the condition index L and the unsigned form B; the
 * two aux values differ and match the description's condition
 * table. The comparison result is int: the SC_VALUE_UNSIGNED flag
 * stays clear on the result descriptor.
 */
static void cmp_lt_signed_vs_unsigned(void)
{
    SC_SelFixture fx;
    SC_Value a = sc_sel_reg(SC_RES_EBX, 0u);
    SC_Value b = sc_sel_reg(SC_RES_ECX, 0u);
    SC_Value au = sc_sel_reg(SC_RES_EBX,
                             (uint8_t)SC_VALUE_UNSIGNED);
    SC_Value bu = sc_sel_reg(SC_RES_ECX,
                             (uint8_t)SC_VALUE_UNSIGNED);
    SC_Value out;
    SC_Instruction rec;

    SC_TEST_ASSERT(sc_sel_setup(&fx, "sel_cmplt", 18u));
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit(fx.sel, SC_SEMOP_CMP_LT, 0u, 4u,
                                   &a, &b, 0u, NULL, 0u, NULL, &out),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out.location,
                          (uint64_t)SC_RES_EAX);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out.flags & SC_VALUE_UNSIGNED,
                          0u);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit(fx.sel, SC_SEMOP_CMP_LT, 0u, 4u,
                                   &au, &bu, 0u, NULL, 0u, NULL,
                                   &out),
        (uint64_t)SC_OK);

    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_sel_finish(&fx),
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_count(fx.spool), 8u);
    /* Signed: CMP, SETcc L, MOVZX. */
    SC_TEST_ASSERT(sc_sel_read(&fx, 1u, &rec));
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.opcode, (uint64_t)SC_OP_CMP);
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[0], SC_RES_EBX, 4u));
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[1], SC_RES_ECX, 4u));
    SC_TEST_ASSERT(sc_sel_read(&fx, 2u, &rec));
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.opcode,
                          (uint64_t)SC_OP_SETCC);
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.aux,
                          (uint64_t)SC_COND_X86_64_L);
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[0], SC_RES_AL, 1u));
    SC_TEST_ASSERT(sc_sel_read(&fx, 3u, &rec));
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.opcode,
                          (uint64_t)SC_OP_MOVZX);
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[0], SC_RES_EAX, 4u));
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[1], SC_RES_AL, 1u));
    /* Unsigned: the same shape with the B condition. The file
     * header documents the operation signedness for CMP_* as the
     * unsigned flag of a or b; an L here is the reported signedness
     * derivation violation. */
    SC_TEST_ASSERT(sc_sel_read(&fx, 4u, &rec));
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.opcode, (uint64_t)SC_OP_CMP);
    SC_TEST_ASSERT(sc_sel_read(&fx, 5u, &rec));
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.opcode,
                          (uint64_t)SC_OP_SETCC);
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.aux,
                          (uint64_t)SC_COND_X86_64_B);
    SC_TEST_ASSERT(sc_sel_read(&fx, 6u, &rec));
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.opcode,
                          (uint64_t)SC_OP_MOVZX);
    /* The two condition indices differ, as the table requires. */
    SC_TEST_ASSERT((uint64_t)SC_COND_X86_64_L
                   != (uint64_t)SC_COND_X86_64_B);

    sc_sel_teardown(&fx);
}

/*
 * STORE reg->memory and imm->memory: the STORE convention puts the
 * destination memory operand in SLOT 0 (the MEM_R source) and the
 * value in slot 1. A STORE produces no result descriptor.
 */
static void store_to_memory(void)
{
    SC_SelFixture fx;
    SC_Value reg_val = sc_sel_reg(SC_RES_RBX, 0u);
    SC_Value imm_val = sc_sel_imm(9u, 0u);
    SC_Value lvalue = sc_sel_mem(8u, 8, SC_RES_RSI, true);
    SC_Instruction rec;

    SC_TEST_ASSERT(sc_sel_setup(&fx, "sel_store", 19u));
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit(fx.sel, SC_SEMOP_STORE, 0u, 8u,
                                   &reg_val, &lvalue, 0u, NULL, 0u,
                                   NULL, NULL),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit(fx.sel, SC_SEMOP_STORE, 0u, 8u,
                                   &imm_val, &lvalue, 0u, NULL, 0u,
                                   NULL, NULL),
        (uint64_t)SC_OK);

    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_sel_finish(&fx),
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_count(fx.spool), 4u);
    SC_TEST_ASSERT(sc_sel_read(&fx, 1u, &rec));
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.opcode, (uint64_t)SC_OP_MOV);
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.operand_count, 2u);
    SC_TEST_ASSERT(sc_sel_op_mem(&rec.operands[0], 8u, 8,
                                 SC_RES_RSI));
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[1], SC_RES_RBX, 8u));
    SC_TEST_ASSERT(sc_sel_read(&fx, 2u, &rec));
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.opcode, (uint64_t)SC_OP_MOV);
    SC_TEST_ASSERT(sc_sel_op_mem(&rec.operands[0], 8u, 8,
                                 SC_RES_RSI));
    SC_TEST_ASSERT(sc_sel_op_imm(&rec.operands[1], 9u, 8u));

    sc_sel_teardown(&fx);
}

/*
 * Branch and jump: the branch wrapper emits the compare and the
 * conditional branch with the LABEL operand and the mirrored
 * record label id; the immediate zero comparison form takes the
 * same path; the jump wrapper emits one JMP. Every referenced
 * label must be defined before finalize passes.
 */
static void branch_and_jump(void)
{
    SC_SelFixture fx;
    SC_Value a = sc_sel_reg(SC_RES_EBX, 0u);
    SC_Value b = sc_sel_reg(SC_RES_ECX, 0u);
    SC_Value zero = sc_sel_imm(0u, 0u);
    uint32_t label_lt;
    uint32_t label_eq;
    uint32_t label_end;
    SC_Instruction rec;

    SC_TEST_ASSERT(sc_sel_setup(&fx, "sel_branch", 20u));
    label_lt = sc_spool_new_label(fx.spool);
    label_eq = sc_spool_new_label(fx.spool);
    label_end = sc_spool_new_label(fx.spool);
    SC_TEST_ASSERT_EQ_U64((uint64_t)label_lt, 1u);

    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit_branch(fx.sel, SC_SEMOP_CMP_LT,
                                          false, 4u, &a, &b,
                                          label_lt, NULL, 0u, NULL),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit_branch(fx.sel, SC_SEMOP_CMP_EQ,
                                          false, 4u, &a, &zero,
                                          label_eq, NULL, 0u, NULL),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit_jump(fx.sel, label_end),
        (uint64_t)SC_OK);

    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_spool_label_here(fx.spool, label_lt),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_spool_label_here(fx.spool, label_eq),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_spool_label_here(fx.spool, label_end),
        (uint64_t)SC_OK);

    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_sel_finish(&fx),
                          (uint64_t)SC_OK);
    /* BEGIN, CMP, JCC, CMP, JCC, JMP, three LABELs, END. */
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_count(fx.spool), 10u);
    SC_TEST_ASSERT(sc_sel_read(&fx, 1u, &rec));
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.opcode, (uint64_t)SC_OP_CMP);
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[0], SC_RES_EBX, 4u));
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[1], SC_RES_ECX, 4u));
    SC_TEST_ASSERT(sc_sel_read(&fx, 2u, &rec));
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.opcode, (uint64_t)SC_OP_JCC);
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.aux,
                          (uint64_t)SC_COND_X86_64_L);
    SC_TEST_ASSERT(sc_sel_op_label(&rec.operands[0], label_lt));
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.label_id,
                          (uint64_t)label_lt);
    /* The immediate comparison form: CMP reg, 0 and JCC E. */
    SC_TEST_ASSERT(sc_sel_read(&fx, 3u, &rec));
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.opcode, (uint64_t)SC_OP_CMP);
    SC_TEST_ASSERT(sc_sel_op_imm(&rec.operands[1], 0u, 4u));
    SC_TEST_ASSERT(sc_sel_read(&fx, 4u, &rec));
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.opcode, (uint64_t)SC_OP_JCC);
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.aux,
                          (uint64_t)SC_COND_X86_64_E);
    SC_TEST_ASSERT(sc_sel_op_label(&rec.operands[0], label_eq));
    /* One unconditional jump. */
    SC_TEST_ASSERT(sc_sel_read(&fx, 5u, &rec));
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.opcode, (uint64_t)SC_OP_JMP);
    SC_TEST_ASSERT(sc_sel_op_label(&rec.operands[0], label_end));

    sc_sel_teardown(&fx);
}

/*
 * A referenced but undefined label fails finalize with
 * SC_CORRUPT_DATA (M5 emits no forward gotos: every branch target
 * must be defined by finalize time).
 */
static void branch_label_undefined_finalize_fails(void)
{
    SC_SelFixture fx;
    uint32_t label;

    SC_TEST_ASSERT(sc_sel_setup(&fx, "sel_bradneg", 21u));
    label = sc_spool_new_label(fx.spool);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit_jump(fx.sel, label),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_sel_finish(&fx),
                          (uint64_t)SC_CORRUPT_DATA);

    sc_sel_teardown(&fx);
}

/* --- demand driven spilling ----------------------------------------------- */

/*
 * The spill path: 14 held live values (every allocatable width 8
 * register, taken in class order through the description's member
 * enumeration) leave no free candidate, so the next materialization
 * request spills the first freeable candidate's resident through
 * the selector's move callback. The spill store is a MOV whose
 * slot 0 is the spill slot memory operand on the frame base with a
 * negative displacement; the freed register is granted to the
 * result; the spool's slot counters and the allocator's spill
 * counter advance. The two selector legalizations are the callback
 * spill store and the tied immediate materialization into the
 * granted result.
 */
static void spill_on_demand(void)
{
    SC_SelFixture fx;
    SC_Value live[16];
    SC_ResourceId held[16];
    uint32_t class_id;
    uint16_t cursor = 0u;
    size_t held_count = 0u;
    SC_ResourceId member = SC_RESOURCE_INVALID;
    SC_Value a = sc_sel_imm(42u, 0u);
    SC_Value out;
    SC_Instruction rec;
    size_t i;

    SC_TEST_ASSERT(sc_sel_setup(&fx, "sel_spill", 22u));
    class_id = sc_target_class_for_width(fx.target, 8u);
    SC_TEST_ASSERT(class_id != UINT32_MAX);
    while (held_count < 16u) {
        member = sc_target_class_next_member(fx.target, class_id,
                                             &cursor);
        if (member == SC_RESOURCE_INVALID) {
            break;
        }
        if ((sc_target_resource_abi_flags(fx.target, member)
             & SC_TARGET_ABI_RESERVED)
            != 0u) {
            continue; /* the stack and frame families never allocate */
        }
        live[held_count] = sc_sel_reg(member, 0u);
        held[held_count] = member;
        ++held_count;
    }
    /* The x86-64 profile has exactly 14 allocatable width 8 roots. */
    SC_TEST_ASSERT_EQ_U64((uint64_t)held_count, 14u);

    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit(fx.sel, SC_SEMOP_MOVE, 0u, 8u, &a,
                                   NULL, 0u, live, held_count, NULL,
                                   &out),
        (uint64_t)SC_OK);
    /* The first freeable candidate is the first class member: its
     * resident was spilled and its register granted to the result. */
    SC_TEST_ASSERT_EQ_U64((uint64_t)out.location,
                          (uint64_t)held[0u]);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_stat_spills(fx.alloc), 1u);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_stat_reloads(fx.alloc), 0u);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_spool_spill_slots_allocated(fx.spool), 1u);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_spool_spill_slot_peak(fx.spool), 1u);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_stat_legalizations(fx.sel), 1u);

    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_sel_finish(&fx),
                          (uint64_t)SC_OK);
    /* BEGIN, spill store, the recipe MOV, END. (Gap era: a
     * materializing MOV preceded the recipe MOV; the direct
     * immediate exemption removed it, flip recorded with
     * move_imm_in_range.) */
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_count(fx.spool), 4u);
    /* The spill store: memory slot 0 on the frame base. */
    SC_TEST_ASSERT(sc_sel_read(&fx, 1u, &rec));
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.opcode, (uint64_t)SC_OP_MOV);
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.operand_count, 2u);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)rec.operands[0].kind,
        (uint64_t)SC_OPERAND_MEMORY);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)rec.operands[0].base,
        (uint64_t)sc_target_frame_base(fx.target));
    SC_TEST_ASSERT(rec.operands[0].value.memory.displacement < 0);
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.operands[0].width, 8u);
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[1], held[0u], 8u));
    /* The recipe lands A's original immediate in the freed
     * register directly (the IMM binding convention); a zero or
     * placeholder here is the reported IMM binding violation. */
    SC_TEST_ASSERT(sc_sel_read(&fx, 2u, &rec));
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.opcode, (uint64_t)SC_OP_MOV);
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[0], held[0u], 8u));
    SC_TEST_ASSERT(sc_sel_op_imm(&rec.operands[1], 42u, 8u));

    /* H1 write-back: the spilled victim's descriptor IS updated in
     * the caller's own array — SC_LOC_STACK with the spill slot id
     * (slot 0, the first allocation of a fresh spool) in both
     * location and u.slot. The pre H1 selector rewound its merged
     * scratch copy and silently discarded this mutation, leaving
     * the caller's descriptor claiming the register the allocator
     * had just granted to the result; the request here has a NON
     * EMPTY caller live array and no selector local entries, so
     * sel_request hands the caller's array to the allocator
     * directly and the in-place mutation lands in the engine's
     * storage. */
    SC_TEST_ASSERT_EQ_U64((uint64_t)live[0u].kind,
                          (uint64_t)SC_LOC_STACK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)live[0u].location, 0u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)live[0u].u.slot, 0u);
    /* Every other held value keeps its register: held descriptors
     * are never consumed by the reduction, and no other entry was
     * a victim. */
    for (i = 1u; i < held_count; ++i) {
        SC_TEST_ASSERT_EQ_U64((uint64_t)live[i].kind,
                              (uint64_t)SC_LOC_REGISTER);
        SC_TEST_ASSERT_EQ_U64((uint64_t)live[i].location,
                              (uint64_t)held[i]);
    }

    sc_sel_teardown(&fx);
}

/*
 * The H1 MERGED-PATH proof: a spilling request with a NON EMPTY
 * caller live array AND selector local entries. The tied ADD of
 * an immediate A keeps the register operand B in the request's
 * local slice while the 13 held caller values fill every other
 * allocatable width 8 root, so sel_request builds the merged
 * copy; the spilled victim is a CALLER entry (the first freeable
 * candidate's resident), and its new SC_LOC_STACK descriptor must
 * be written back into the caller's array before the scratch
 * rewind — the pre H1 code discarded exactly this mutation. The
 * kept local entry (B) survives in its own register.
 */
static void spill_merged_path_writeback(void)
{
    SC_SelFixture fx;
    SC_Value live[16];
    SC_ResourceId held[16];
    uint32_t class_id;
    uint16_t cursor = 0u;
    size_t held_count = 0u;
    SC_ResourceId member = SC_RESOURCE_INVALID;
    SC_Value a = sc_sel_imm(42u, 0u);
    SC_Value b = sc_sel_reg(SC_RES_RBX, 0u);
    SC_Value out;
    SC_Instruction rec;
    size_t i;

    SC_TEST_ASSERT(sc_sel_setup(&fx, "sel_spill_merged", 24u));
    class_id = sc_target_class_for_width(fx.target, 8u);
    SC_TEST_ASSERT(class_id != UINT32_MAX);
    /* Every allocatable width 8 root EXCEPT the operand B's own
     * RBX (the engine protocol keeps operands out of the live
     * array): 13 held values. */
    while (held_count < 16u) {
        member = sc_target_class_next_member(fx.target, class_id,
                                             &cursor);
        if (member == SC_RESOURCE_INVALID) {
            break;
        }
        if ((sc_target_resource_abi_flags(fx.target, member)
             & SC_TARGET_ABI_RESERVED)
            != 0u) {
            continue; /* the stack and frame families never allocate */
        }
        if (member == SC_RES_RBX) {
            continue; /* B's register is the operand, not a held value */
        }
        live[held_count] = sc_sel_reg(member, 0u);
        held[held_count] = member;
        ++held_count;
    }
    SC_TEST_ASSERT_EQ_U64((uint64_t)held_count, 13u);

    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit(fx.sel, SC_SEMOP_ADD, 0u, 8u, &a,
                                   &b, 0u, live, held_count, NULL,
                                   &out),
        (uint64_t)SC_OK);
    /* The first freeable candidate is the first class member: its
     * resident was spilled and its register granted to the result
     * (the tied immediate A materializes into it). */
    SC_TEST_ASSERT_EQ_U64((uint64_t)out.location,
                          (uint64_t)held[0u]);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_stat_spills(fx.alloc), 1u);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_stat_reloads(fx.alloc), 0u);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_spool_spill_slots_allocated(fx.spool), 1u);

    /* H1: the caller's victim descriptor shows the spill slot in
     * both location fields; every other held value keeps its
     * register. */
    SC_TEST_ASSERT_EQ_U64((uint64_t)live[0u].kind,
                          (uint64_t)SC_LOC_STACK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)live[0u].location, 0u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)live[0u].u.slot, 0u);
    for (i = 1u; i < held_count; ++i) {
        SC_TEST_ASSERT_EQ_U64((uint64_t)live[i].kind,
                              (uint64_t)SC_LOC_REGISTER);
        SC_TEST_ASSERT_EQ_U64((uint64_t)live[i].location,
                              (uint64_t)held[i]);
    }

    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_sel_finish(&fx),
                          (uint64_t)SC_OK);
    /* BEGIN, spill store, materializing MOV, ADD, END. */
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_count(fx.spool), 5u);
    /* The spill store: the victim's register to slot 0's memory
     * operand on the frame base. */
    SC_TEST_ASSERT(sc_sel_read(&fx, 1u, &rec));
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.opcode, (uint64_t)SC_OP_MOV);
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.operand_count, 2u);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)rec.operands[0].kind,
        (uint64_t)SC_OPERAND_MEMORY);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)rec.operands[0].base,
        (uint64_t)sc_target_frame_base(fx.target));
    SC_TEST_ASSERT(rec.operands[0].value.memory.displacement < 0);
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.operands[0].width, 8u);
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[1], held[0u], 8u));
    /* The materialized immediate lands in the freed register. */
    SC_TEST_ASSERT(sc_sel_read(&fx, 2u, &rec));
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.opcode, (uint64_t)SC_OP_MOV);
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[0], held[0u], 8u));
    SC_TEST_ASSERT(sc_sel_op_imm(&rec.operands[1], 42u, 8u));
    /* The recipe: ADD result, B — the kept local entry survived
     * in its own register (RBX was never a victim). */
    SC_TEST_ASSERT(sc_sel_read(&fx, 3u, &rec));
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.opcode, (uint64_t)SC_OP_ADD);
    SC_TEST_ASSERT_EQ_U64((uint64_t)rec.operand_count, 2u);
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[0], held[0u], 8u));
    SC_TEST_ASSERT(sc_sel_op_reg(&rec.operands[1], SC_RES_RBX, 8u));

    sc_sel_teardown(&fx);
}

/*
 * The M2 defensive unit check. The SEL_LIVE_MAX overflow path is
 * unreachable with the current description (every rule's distinct
 * fixed/sibling set has at most three members), so the guard is
 * checked against the description data itself: for every rule the
 * DISTINCT resources of its recipe's FIXED slots, its
 * result_resource, and the result_resources of sibling rules with
 * step by step identical recipes must fit the selector's fixed
 * request window, pinned here as the test side mirror of the
 * selector's SEL_LIVE_MAX (tests may pin constants). A future
 * description that grows a fixed set past the window turns every
 * guarded request into a controlled SC_ERROR at emission time
 * (never a silent guard drop); this check fails at description
 * review time instead, so the window is widened deliberately.
 */
#define SEL_TEST_LIVE_WINDOW 16u

static bool sc_sel_recipes_identical(const SC_SelectorRule *a,
                                      const SC_SelectorRule *b)
{
    uint8_t step;
    uint8_t slot;

    if (a->recipe_len != b->recipe_len) {
        return false;
    }
    for (step = 0u; step < a->recipe_len
         && step < SC_RECIPE_MAX_STEPS; ++step) {
        const SC_RecipeStep *sa = &a->recipe[step];
        const SC_RecipeStep *sb = &b->recipe[step];

        if (sa->opcode != sb->opcode
            || sa->condition != sb->condition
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

static void fixed_window_description_fits(void)
{
    SC_SelFixture fx;
    uint16_t count;
    uint16_t id;

    SC_TEST_ASSERT(sc_sel_setup(&fx, "sel_fixed_window", 25u));
    count = sc_target_rule_count(fx.target);
    SC_TEST_ASSERT(count > 0u);
    for (id = 0u; id < count; ++id) {
        const SC_SelectorRule *rule = sc_target_rule(fx.target, id);
        SC_ResourceId members[SEL_TEST_LIVE_WINDOW];
        size_t member_count = 0u;
        uint16_t other_id;
        uint8_t step;
        uint8_t slot;
        size_t m;

        SC_TEST_ASSERT(rule != NULL);
        for (step = 0u; step < rule->recipe_len
             && step < SC_RECIPE_MAX_STEPS; ++step) {
            const SC_RecipeStep *rs = &rule->recipe[step];

            for (slot = 0u; slot < rs->operand_count && slot < 3u;
                 ++slot) {
                SC_ResourceId member;

                if (rs->sources[slot] != SC_RECIPE_OPERAND_FIXED) {
                    continue;
                }
                member = rs->operand_resources[slot];
                for (m = 0u; m < member_count; ++m) {
                    if (members[m] == member) {
                        break;
                    }
                }
                if (m < member_count) {
                    continue; /* already counted */
                }
                /* A distinct member beyond the window is exactly
                 * the M2 condition: fail here, at description
                 * review time. */
                SC_TEST_ASSERT(member_count < SEL_TEST_LIVE_WINDOW);
                members[member_count] = member;
                ++member_count;
            }
        }
        if (rule->result_resource != 0u) {
            SC_ResourceId member
                = (SC_ResourceId)rule->result_resource;

            for (m = 0u; m < member_count; ++m) {
                if (members[m] == member) {
                    break;
                }
            }
            if (m == member_count) {
                /* Not a duplicate: a distinct member beyond the
                 * window is the M2 condition; fail here at
                 * description review time. */
                SC_TEST_ASSERT(member_count < SEL_TEST_LIVE_WINDOW);
                members[member_count] = member;
                ++member_count;
            }
        }
        for (other_id = 0u; other_id < count; ++other_id) {
            const SC_SelectorRule *other
                = sc_target_rule(fx.target, other_id);
            SC_ResourceId member;

            if (other == NULL || other == rule
                || other->result_resource == 0u
                || !sc_sel_recipes_identical(rule, other)) {
                continue;
            }
            member = (SC_ResourceId)other->result_resource;
            for (m = 0u; m < member_count; ++m) {
                if (members[m] == member) {
                    break;
                }
            }
            if (m < member_count) {
                continue; /* already counted */
            }
            SC_TEST_ASSERT(member_count < SEL_TEST_LIVE_WINDOW);
            members[member_count] = member;
            ++member_count;
        }
        /* The description's fixed sets fit the selector's request
         * window (the M2 condition holds for every rule). */
        SC_TEST_ASSERT(member_count <= SEL_TEST_LIVE_WINDOW);
    }

    sc_sel_teardown(&fx);
}

/* --- counters --------------------------------------------------------------- */

/*
 * The statistics counters: rules_examined grows with every rule
 * enumeration, rules_selected counts selected RULES (one per
 * instantiated recipe: the materialization's move rule and the
 * operation's own rule), and legalizations counts the
 * materialization sequences.
 */
static void counters(void)
{
    SC_SelFixture fx;
    SC_Value a_reg = sc_sel_reg(SC_RES_RBX, 0u);
    SC_Value a_imm = sc_sel_imm(5u, 0u);
    SC_Value b = sc_sel_reg(SC_RES_RCX, 0u);
    SC_Value out;
    uint64_t examined_first;

    SC_TEST_ASSERT(sc_sel_setup(&fx, "sel_count", 23u));
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit(fx.sel, SC_SEMOP_MOVE, 0u, 8u,
                                   &a_reg, NULL, 0u, NULL, 0u, NULL,
                                   &out),
        (uint64_t)SC_OK);
    examined_first = sc_selector_stat_rules_examined(fx.sel);
    SC_TEST_ASSERT(examined_first > 0u);
    SC_TEST_ASSERT_EQ_U64(sc_selector_stat_rules_selected(fx.sel),
                          1u);
    SC_TEST_ASSERT_EQ_U64(sc_selector_stat_legalizations(fx.sel),
                          0u);

    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_selector_emit(fx.sel, SC_SEMOP_ADD, 0u, 8u,
                                   &a_imm, &b, 0u, NULL, 0u, NULL,
                                   &out),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT(sc_selector_stat_rules_examined(fx.sel)
                   > examined_first);
    SC_TEST_ASSERT_EQ_U64(sc_selector_stat_rules_selected(fx.sel),
                          3u);
    SC_TEST_ASSERT_EQ_U64(sc_selector_stat_legalizations(fx.sel),
                          1u);

    sc_sel_teardown(&fx);
}

/* --- table --------------------------------------------------------------- */

const SC_Test sc_select_test_table[] = {
    { "select/create_destroy_lifecycle", create_destroy_lifecycle },
    { "select/negative_validation", negative_validation },
    { "select/move_reg_same_width", move_reg_same_width },
    { "select/move_imm_in_range", move_imm_in_range },
    { "select/move_imm64_out_of_range", move_imm64_out_of_range },
    { "select/move_widening_extension", move_widening_extension },
    { "select/add_reg_reg_destructive", add_reg_reg_destructive },
    { "select/add_reg_imm", add_reg_imm },
    { "select/add_imm_reg_materializes", add_imm_reg_materializes },
    { "select/load_sign_extension", load_sign_extension },
    { "select/add_memory_operand", add_memory_operand },
    { "select/div_signed_w8", div_signed_w8 },
    { "select/mod_signed_w8", mod_signed_w8 },
    { "select/div_unsigned_w8", div_unsigned_w8 },
    { "select/div_divisor_relocation", div_divisor_relocation },
    { "select/shift_variable_count", shift_variable_count },
    { "select/shift_tied_clobber_fallback", shift_tied_clobber_fallback },
    { "select/cmp_lt_signed_vs_unsigned", cmp_lt_signed_vs_unsigned },
    { "select/store_to_memory", store_to_memory },
    { "select/branch_and_jump", branch_and_jump },
    { "select/branch_label_undefined_finalize_fails",
      branch_label_undefined_finalize_fails },
    { "select/spill_on_demand", spill_on_demand },
    { "select/spill_merged_path_writeback", spill_merged_path_writeback },
    { "select/fixed_window_description_fits", fixed_window_description_fits },
    { "select/counters", counters },
};

const size_t sc_select_test_table_count =
    sizeof(sc_select_test_table) / sizeof(sc_select_test_table[0]);
