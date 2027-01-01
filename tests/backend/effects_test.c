/*
 * Instruction effect decoder tests (design sections 5.2, 8.1, 9.2,
 * 9.4; the W5-D2 brief, effects half).
 *
 * These tests activate the built in description and decode hand
 * built SC_Instruction records against the generated per opcode
 * effect tables (src/target_x86_64.c) combined with the record's
 * operand slots. Resource ids, opcode ids, and condition indices
 * named below come from the identity contract pinned in
 * src/target_x86_64.h: tests may name target constants, the
 * decoder module may not. Every expected mask is computed from the
 * family id the description reports for the named view, so the
 * assertions track the description data rather than duplicating a
 * second copy of the lane table.
 *
 * MASK LAYOUT. The frozen SC_EffectSummary carries uses[4] and
 * defs[4] for sixteen families; src/instruction_effects.c resolves
 * that fixed capacity as a four lane packing (its file header
 * documents the resolution for the review board): family f occupies
 * the 16 bit lane (f - 1) inside words[(f - 1) / 4], and bit i of
 * that lane field covers family bits [16*i, 16*i + 16). A full
 * width write of a 64 bit family sets the four slice bits 0xf of
 * its lane; a 4 byte write of a family write opcode sets the same
 * four bits through zero extension (design 5.2); 1 and 2 byte
 * writes set exactly the slice bits their bit range touches.
 *
 * AH NOTE. The brief sketched "MOV to AH: lane 1". Under the frozen
 * 16 bit slice granularity the 8 bit high view (bits 8..15 of its
 * family) lies inside slice 0, the same slice as the low byte; the
 * decoder's file header documents the sketch as unsatisfiable under
 * the frozen header and resolves AH into slice 0. This battery
 * asserts the documented behavior: a MOV to AH defines slice 0 and
 * never touches slice 1.
 *
 * No GCC probes were needed: no C23 semantic corner arises here.
 */

#include "instruction.h"
#include "instruction_effects.h"
#include "target.h"
#include "target_x86_64.h"
#include "test_harness.h"

#include <stddef.h>
#include <stdint.h>

/* --- fixture helpers ---------------------------------------------------- */

/*
 * Activates the built in description once per process and returns
 * it. The M5 profile builds exactly one description, so every test
 * shares it.
 */
static const SC_TargetDesc *eff_target(void)
{
    if (sc_target_active() == NULL && sc_target_activate() != SC_OK) {
        return NULL;
    }
    return sc_target_active();
}

/*
 * The lane packing of src/instruction_effects.c: family f lives in
 * word (f - 1) / 4 at bit offset ((f - 1) % 4) * 16. Family ids
 * here are root resource ids reported by the description and are
 * never zero.
 */
static unsigned eff_word(SC_FamilyId family)
{
    return ((unsigned)family - 1u) / 4u;
}

static uint64_t eff_lane(uint64_t slices, SC_FamilyId family)
{
    unsigned lane = (unsigned)family - 1u;

    return slices << ((lane % 4u) * 16u);
}

/* The full slice set of a 64 bit family (four 16 bit lanes). */
#define EFF_FULL_64 ((uint64_t)0xfu)

/* --- record builders ---------------------------------------------------- */

static SC_Instruction eff_record(uint16_t opcode)
{
    SC_Instruction record = {0};

    record.opcode = opcode;
    return record;
}

/*
 * One register operand. The identity table's resource ids fit one
 * byte (the largest pinned id is below 256), so the narrowing
 * store is provably in range.
 */
static SC_Operand eff_register(SC_ResourceId id, uint8_t width)
{
    SC_Operand op = {0};

    op.kind = (uint8_t)SC_OPERAND_REGISTER;
    op.width = width;
    op.reg = (uint8_t)id;
    return op;
}

static SC_Operand eff_label(uint32_t label_id)
{
    SC_Operand op = {0};

    op.kind = (uint8_t)SC_OPERAND_LABEL;
    op.value.label_id = label_id;
    return op;
}

/* One RIP relative memory operand: base and index stay zero (the
 * writer ignores them for the RIP form, instruction.h). */
static SC_Operand eff_rip_memory(uint8_t width, int64_t displacement,
                                 uint32_t symbol_id)
{
    SC_Operand op = {0};

    op.kind = (uint8_t)SC_OPERAND_MEMORY;
    op.width = width;
    op.flags = (uint8_t)SC_OPERAND_MEM_RIP;
    op.value.memory.displacement = displacement;
    op.value.memory.symbol_id = symbol_id;
    op.value.memory.relocation_kind = 0u;
    return op;
}

/* True when every field of the summary is zero. */
static bool eff_summary_zero(const SC_EffectSummary *s)
{
    return s->uses[0] == 0u && s->uses[1] == 0u && s->uses[2] == 0u
        && s->uses[3] == 0u && s->defs[0] == 0u && s->defs[1] == 0u
        && s->defs[2] == 0u && s->defs[3] == 0u && s->flags_read == 0u
        && s->flags_defined == 0u && s->flags_clobbered == 0u
        && s->memory_width == 0u && s->memory_flags == 0u
        && s->control == 0u && !s->may_trap && !s->observable
        && !s->barrier && !s->deletable && !s->writes_flags;
}

/* --- tests ---------------------------------------------------------------- */

/*
 * The tracked universe: sixteen GPR families (the family roots are
 * resources whose family is their own id), the 32 bit views alias
 * their family, and the family width accessor reports bits (the
 * documented unit reading: 64 for a general purpose family).
 */
static void family_universe(void)
{
    const SC_TargetDesc *target = eff_target();

    SC_TEST_ASSERT(target != NULL);
    SC_TEST_ASSERT_EQ_U64(sc_effect_family_count(target), 16u);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_effect_resource_family(target, SC_RES_RAX),
        (uint64_t)SC_RES_RAX);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_effect_resource_family(target, SC_RES_EAX),
        (uint64_t)SC_RES_RAX);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_effect_resource_family(target, SC_RES_AH),
        (uint64_t)SC_RES_RAX);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_effect_family_width(target,
                                         sc_effect_resource_family(
                                             target, SC_RES_RAX)),
        64u);
}

/*
 * ADD reg,reg at width 8: all six flags defined, the destination
 * family fully defined and fully used, the source family fully
 * used and never defined, no memory, no control flow, not a trap,
 * deletable.
 */
static void add_reg_reg(void)
{
    const SC_TargetDesc *target = eff_target();
    SC_Instruction record = eff_record((uint16_t)SC_OP_ADD);
    SC_FamilyId rax_family;
    SC_FamilyId rcx_family;
    SC_EffectSummary s;

    SC_TEST_ASSERT(target != NULL);
    rax_family = sc_effect_resource_family(target, SC_RES_RAX);
    rcx_family = sc_effect_resource_family(target, SC_RES_RCX);
    record.operand_count = 2u;
    record.operands[0] = eff_register(SC_RES_RAX, 8u);
    record.operands[1] = eff_register(SC_RES_RCX, 8u);

    sc_effect_decode(target, &record, &s);
    SC_TEST_ASSERT_EQ_U64((uint64_t)s.flags_defined,
                          (uint64_t)SC_FLAG_ALL);
    SC_TEST_ASSERT_EQ_U64((uint64_t)s.flags_read, 0u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)s.flags_clobbered, 0u);
    SC_TEST_ASSERT(s.writes_flags);
    /* Both operands are reads of their exact slices. */
    SC_TEST_ASSERT_EQ_U64(
        s.uses[eff_word(rax_family)],
        eff_lane(EFF_FULL_64, rax_family) | eff_lane(EFF_FULL_64, rcx_family));
    SC_TEST_ASSERT_EQ_U64(s.uses[1u], 0u);
    SC_TEST_ASSERT_EQ_U64(s.uses[2u], 0u);
    SC_TEST_ASSERT_EQ_U64(s.uses[3u], 0u);
    /* Slot 0 is the written destination: the whole family. */
    SC_TEST_ASSERT_EQ_U64(s.defs[eff_word(rax_family)],
                          eff_lane(EFF_FULL_64, rax_family));
    SC_TEST_ASSERT_EQ_U64(
        s.defs[eff_word(rcx_family)] & eff_lane(EFF_FULL_64, rcx_family),
        0u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)s.memory_width, 0u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)s.memory_flags, 0u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)s.control,
                          (uint64_t)SC_CTRL_NONE);
    SC_TEST_ASSERT(!s.may_trap);
    SC_TEST_ASSERT(!s.observable);
    SC_TEST_ASSERT(!s.barrier);
    SC_TEST_ASSERT(s.deletable);
}

/*
 * MOV to EAX at width 4 defines the WHOLE RAX family: the 4 byte
 * write zero extends into bits 32..63 (design 5.2), so all four
 * 16 bit slices are defined. The 32 bit reads (both slots; the
 * destination contributes the documented conservative extra use)
 * cover slices 0 and 1 only.
 */
static void mov_eax_zero_extend(void)
{
    const SC_TargetDesc *target = eff_target();
    SC_Instruction record = eff_record((uint16_t)SC_OP_MOV);
    SC_FamilyId rax_family;
    SC_FamilyId rbx_family;
    SC_EffectSummary s;

    SC_TEST_ASSERT(target != NULL);
    rax_family = sc_effect_resource_family(target, SC_RES_EAX);
    rbx_family = sc_effect_resource_family(target, SC_RES_EBX);
    record.operand_count = 2u;
    record.operands[0] = eff_register(SC_RES_EAX, 4u);
    record.operands[1] = eff_register(SC_RES_EBX, 4u);

    sc_effect_decode(target, &record, &s);
    SC_TEST_ASSERT_EQ_U64(s.defs[eff_word(rax_family)],
                          eff_lane(EFF_FULL_64, rax_family));
    SC_TEST_ASSERT_EQ_U64(
        s.uses[eff_word(rax_family)],
        eff_lane((uint64_t)0x3u, rax_family)
            | eff_lane((uint64_t)0x3u, rbx_family));
    SC_TEST_ASSERT_EQ_U64((uint64_t)s.flags_defined, 0u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)s.flags_read, 0u);
    SC_TEST_ASSERT(!s.writes_flags);
    SC_TEST_ASSERT(!s.barrier);
    SC_TEST_ASSERT(s.deletable);
}

/*
 * Byte writes define exactly the slice bits they touch. MOV to AL
 * defines lane bit 0 of the RAX family (slice 0). MOV to AH (bits
 * 8..15) also lands in slice 0 under the frozen 16 bit slice
 * granularity: the decoder's file header documents that the high
 * byte view cannot reach slice 1. Both byte writes therefore set
 * slice 0 and never slice 1.
 */
static void mov_byte_lanes(void)
{
    const SC_TargetDesc *target = eff_target();
    SC_Instruction low = eff_record((uint16_t)SC_OP_MOV);
    SC_Instruction high = eff_record((uint16_t)SC_OP_MOV);
    SC_FamilyId rax_family;
    SC_EffectSummary s;

    SC_TEST_ASSERT(target != NULL);
    rax_family = sc_effect_resource_family(target, SC_RES_AL);
    low.operand_count = 2u;
    low.operands[0] = eff_register(SC_RES_AL, 1u);
    low.operands[1] = eff_register(SC_RES_BL, 1u);
    high.operand_count = 2u;
    high.operands[0] = eff_register(SC_RES_AH, 1u);
    high.operands[1] = eff_register(SC_RES_BH, 1u);

    sc_effect_decode(target, &low, &s);
    SC_TEST_ASSERT_EQ_U64(s.defs[eff_word(rax_family)],
                          eff_lane((uint64_t)1u, rax_family));
    SC_TEST_ASSERT_EQ_U64(
        s.defs[eff_word(rax_family)] & eff_lane((uint64_t)2u, rax_family),
        0u);

    sc_effect_decode(target, &high, &s);
    /* AH (bits 8..15) is inside slice 0: bit 0 set, bit 1 clear. */
    SC_TEST_ASSERT_EQ_U64(s.defs[eff_word(rax_family)],
                          eff_lane((uint64_t)1u, rax_family));
    SC_TEST_ASSERT_EQ_U64(
        s.defs[eff_word(rax_family)] & eff_lane((uint64_t)2u, rax_family),
        0u);
}

/*
 * IDIV r: the record's operand is a read (the divisor); the AX and
 * DX families are read and written implicitly, all six flags are
 * clobbered with nothing defined, the instruction may trap, and it
 * is never DCE deletable.
 */
static void idiv_implicit_pair(void)
{
    const SC_TargetDesc *target = eff_target();
    SC_Instruction record = eff_record((uint16_t)SC_OP_IDIV);
    SC_FamilyId rax_family;
    SC_FamilyId rdx_family;
    SC_FamilyId rbx_family;
    SC_EffectSummary s;

    SC_TEST_ASSERT(target != NULL);
    rax_family = sc_effect_resource_family(target, SC_RES_RAX);
    rdx_family = sc_effect_resource_family(target, SC_RES_RDX);
    rbx_family = sc_effect_resource_family(target, SC_RES_RBX);
    record.operand_count = 1u;
    record.operands[0] = eff_register(SC_RES_RBX, 8u);

    sc_effect_decode(target, &record, &s);
    SC_TEST_ASSERT(s.may_trap);
    SC_TEST_ASSERT_EQ_U64((uint64_t)s.flags_clobbered,
                          (uint64_t)SC_FLAG_ALL);
    SC_TEST_ASSERT_EQ_U64((uint64_t)s.flags_defined, 0u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)s.flags_read, 0u);
    SC_TEST_ASSERT(s.writes_flags);
    /* Reads: the implicit AX:DX pair plus the explicit divisor. */
    SC_TEST_ASSERT_EQ_U64(
        s.uses[eff_word(rax_family)],
        eff_lane(EFF_FULL_64, rax_family)
            | eff_lane(EFF_FULL_64, rdx_family)
            | eff_lane(EFF_FULL_64, rbx_family));
    /* Writes: the implicit AX:DX pair, both families full. */
    SC_TEST_ASSERT_EQ_U64(
        s.defs[eff_word(rax_family)],
        eff_lane(EFF_FULL_64, rax_family)
            | eff_lane(EFF_FULL_64, rdx_family));
    /* The divisor family is never written. */
    SC_TEST_ASSERT_EQ_U64(
        s.defs[eff_word(rbx_family)] & eff_lane(EFF_FULL_64, rbx_family),
        0u);
    SC_TEST_ASSERT(!s.barrier);
    SC_TEST_ASSERT(!s.deletable);
    SC_TEST_ASSERT_EQ_U64((uint64_t)s.control,
                          (uint64_t)SC_CTRL_NONE);
}

/*
 * CMP defines all six flags and defines NO register resource: the
 * operands are reads only (the pure compare write shape of the
 * decoder's file header).
 */
static void cmp_flags_only(void)
{
    const SC_TargetDesc *target = eff_target();
    SC_Instruction record = eff_record((uint16_t)SC_OP_CMP);
    SC_FamilyId rax_family;
    SC_FamilyId rcx_family;
    SC_EffectSummary s;

    SC_TEST_ASSERT(target != NULL);
    rax_family = sc_effect_resource_family(target, SC_RES_EAX);
    rcx_family = sc_effect_resource_family(target, SC_RES_ECX);
    record.operand_count = 2u;
    record.operands[0] = eff_register(SC_RES_EAX, 4u);
    record.operands[1] = eff_register(SC_RES_ECX, 4u);

    sc_effect_decode(target, &record, &s);
    SC_TEST_ASSERT_EQ_U64((uint64_t)s.flags_defined,
                          (uint64_t)SC_FLAG_ALL);
    SC_TEST_ASSERT_EQ_U64((uint64_t)s.flags_clobbered, 0u);
    SC_TEST_ASSERT(s.writes_flags);
    SC_TEST_ASSERT_EQ_U64(s.defs[0u], 0u);
    SC_TEST_ASSERT_EQ_U64(s.defs[1u], 0u);
    SC_TEST_ASSERT_EQ_U64(s.defs[2u], 0u);
    SC_TEST_ASSERT_EQ_U64(s.defs[3u], 0u);
    SC_TEST_ASSERT_EQ_U64(
        s.uses[eff_word(rax_family)],
        eff_lane((uint64_t)0x3u, rax_family)
            | eff_lane((uint64_t)0x3u, rcx_family));
    SC_TEST_ASSERT(s.deletable);
    SC_TEST_ASSERT(!s.barrier);
}

/*
 * SETcc (aux = the equal condition): reads all six flags, writes
 * only lane 0 of the destination family (the byte write never zero
 * extends, so the rest of the family is untouched), and defines no
 * flags. The byte destination also contributes the documented
 * conservative extra use of its slice.
 */
static void setcc_byte_write(void)
{
    const SC_TargetDesc *target = eff_target();
    SC_Instruction record = eff_record((uint16_t)SC_OP_SETCC);
    SC_FamilyId rax_family;
    SC_EffectSummary s;

    SC_TEST_ASSERT(target != NULL);
    rax_family = sc_effect_resource_family(target, SC_RES_AL);
    record.operand_count = 1u;
    record.aux = (uint32_t)SC_COND_X86_64_E;
    record.operands[0] = eff_register(SC_RES_AL, 1u);

    sc_effect_decode(target, &record, &s);
    SC_TEST_ASSERT_EQ_U64((uint64_t)s.flags_read,
                          (uint64_t)SC_FLAG_ALL);
    SC_TEST_ASSERT_EQ_U64((uint64_t)s.flags_defined, 0u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)s.flags_clobbered, 0u);
    SC_TEST_ASSERT(!s.writes_flags);
    SC_TEST_ASSERT_EQ_U64(s.defs[eff_word(rax_family)],
                          eff_lane((uint64_t)1u, rax_family));
    SC_TEST_ASSERT_EQ_U64(
        s.defs[eff_word(rax_family)] & ~eff_lane((uint64_t)1u,
                                                 rax_family),
        0u);
    SC_TEST_ASSERT_EQ_U64(s.uses[eff_word(rax_family)],
                          eff_lane((uint64_t)1u, rax_family));
    SC_TEST_ASSERT(!s.barrier);
}

/*
 * Control flow: JCC reads all six flags and is a conditional
 * branch; JMP is an unconditional branch and touches no tracked
 * state. The label operand contributes no register or memory use.
 */
static void branch_control(void)
{
    const SC_TargetDesc *target = eff_target();
    SC_Instruction cond = eff_record((uint16_t)SC_OP_JCC);
    SC_Instruction jump = eff_record((uint16_t)SC_OP_JMP);
    SC_EffectSummary s;

    SC_TEST_ASSERT(target != NULL);
    cond.operand_count = 1u;
    cond.aux = (uint32_t)SC_COND_X86_64_E;
    cond.operands[0] = eff_label(1u);
    jump.operand_count = 1u;
    jump.operands[0] = eff_label(2u);

    sc_effect_decode(target, &cond, &s);
    SC_TEST_ASSERT_EQ_U64((uint64_t)s.flags_read,
                          (uint64_t)SC_FLAG_ALL);
    SC_TEST_ASSERT_EQ_U64((uint64_t)s.control,
                          (uint64_t)SC_CTRL_COND_BRANCH);
    SC_TEST_ASSERT_EQ_U64(s.uses[0u], 0u);
    SC_TEST_ASSERT_EQ_U64(s.defs[0u], 0u);
    SC_TEST_ASSERT(!s.barrier);
    SC_TEST_ASSERT(!s.deletable);

    sc_effect_decode(target, &jump, &s);
    SC_TEST_ASSERT_EQ_U64((uint64_t)s.control,
                          (uint64_t)SC_CTRL_BRANCH);
    SC_TEST_ASSERT_EQ_U64((uint64_t)s.flags_read, 0u);
    SC_TEST_ASSERT(!s.may_trap);
    SC_TEST_ASSERT(!s.barrier);
}

/*
 * A memory form: MOV reg, [RIP+sym] at width 4. The access is a
 * read of width 4; the RIP form carries no base and no index (the
 * writer ignores them for RIP relative operands), so the decoder
 * records no register reads beyond the destination's own slices.
 * The destination write still defines the whole family (zero
 * extension), and a form with a memory operand is never DCE
 * deletable.
 */
static void mov_rip_memory(void)
{
    const SC_TargetDesc *target = eff_target();
    SC_Instruction record = eff_record((uint16_t)SC_OP_MOV);
    SC_FamilyId rax_family;
    SC_EffectSummary s;

    SC_TEST_ASSERT(target != NULL);
    rax_family = sc_effect_resource_family(target, SC_RES_EAX);
    record.operand_count = 2u;
    record.operands[0] = eff_register(SC_RES_EAX, 4u);
    record.operands[1] = eff_rip_memory(4u, 16, 1u);

    sc_effect_decode(target, &record, &s);
    SC_TEST_ASSERT_EQ_U64((uint64_t)s.memory_flags,
                          (uint64_t)SC_EFFECT_MEM_READ);
    SC_TEST_ASSERT_EQ_U64((uint64_t)s.memory_width, 4u);
    /* Exactly the destination's own 32 bit slices: no base or
     * index reads exist in the RIP form. */
    SC_TEST_ASSERT_EQ_U64(s.uses[eff_word(rax_family)],
                          eff_lane((uint64_t)0x3u, rax_family));
    SC_TEST_ASSERT_EQ_U64(s.defs[eff_word(rax_family)],
                          eff_lane(EFF_FULL_64, rax_family));
    SC_TEST_ASSERT(!s.deletable);
    SC_TEST_ASSERT(!s.barrier);
}

/*
 * An unknown target opcode (outside the generated effect table)
 * decodes as an opaque barrier: all tracked state used, no
 * inferred definitions, and the same full live coverage that
 * sc_effect_all_live seeds for conservative block exits (every
 * family lane's sixteen bits set, all flags read).
 */
static void unknown_opcode_barrier(void)
{
    const SC_TargetDesc *target = eff_target();
    SC_Instruction record = eff_record((uint16_t)60000u);
    SC_EffectSummary s;
    SC_EffectSummary all;
    unsigned lane;

    SC_TEST_ASSERT(target != NULL);
    sc_effect_decode(target, &record, &s);
    SC_TEST_ASSERT(s.barrier);
    SC_TEST_ASSERT(s.observable);
    SC_TEST_ASSERT_EQ_U64((uint64_t)s.flags_read,
                          (uint64_t)SC_FLAG_ALL);
    SC_TEST_ASSERT_EQ_U64((uint64_t)s.flags_defined, 0u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)s.flags_clobbered, 0u);
    SC_TEST_ASSERT(!s.writes_flags);
    SC_TEST_ASSERT(!s.deletable);
    SC_TEST_ASSERT_EQ_U64((uint64_t)s.memory_flags,
                          (uint64_t)(SC_EFFECT_MEM_READ
                                     | SC_EFFECT_MEM_WRITE));

    sc_effect_all_live(&all);
    SC_TEST_ASSERT(!all.barrier);
    SC_TEST_ASSERT_EQ_U64((uint64_t)all.flags_read,
                          (uint64_t)SC_FLAG_ALL);
    /* Every family lane is fully covered by both summaries. */
    for (lane = 0u; lane < 16u; ++lane) {
        uint64_t bits = (uint64_t)0xfu << ((lane % 4u) * 16u);

        SC_TEST_ASSERT_EQ_U64((all.uses[lane / 4u] & bits), bits);
        SC_TEST_ASSERT_EQ_U64((s.uses[lane / 4u] & bits), bits);
    }
    /* A barrier uses everything and defines nothing. */
    SC_TEST_ASSERT_EQ_U64(s.defs[0u], 0u);
    SC_TEST_ASSERT_EQ_U64(s.defs[1u], 0u);
    SC_TEST_ASSERT_EQ_U64(s.defs[2u], 0u);
    SC_TEST_ASSERT_EQ_U64(s.defs[3u], 0u);
}

/*
 * Structural records have no machine effects: LABEL and TOMBSTONE
 * (and the FUNCTION delimiters) decode to a zero summary with the
 * barrier flag clear.
 */
static void structural_zero(void)
{
    const SC_TargetDesc *target = eff_target();
    SC_Instruction label = eff_record((uint16_t)SC_OP_LABEL);
    SC_Instruction tombstone = eff_record((uint16_t)SC_OP_TOMBSTONE);
    SC_Instruction begin = eff_record((uint16_t)SC_OP_FUNCTION_BEGIN);
    SC_Instruction end = eff_record((uint16_t)SC_OP_FUNCTION_END);
    SC_EffectSummary s;

    SC_TEST_ASSERT(target != NULL);
    label.label_id = 1u;

    sc_effect_decode(target, &label, &s);
    SC_TEST_ASSERT(eff_summary_zero(&s));
    SC_TEST_ASSERT(!s.barrier);

    sc_effect_decode(target, &tombstone, &s);
    SC_TEST_ASSERT(eff_summary_zero(&s));
    SC_TEST_ASSERT(!s.barrier);

    sc_effect_decode(target, &begin, &s);
    SC_TEST_ASSERT(eff_summary_zero(&s));

    sc_effect_decode(target, &end, &s);
    SC_TEST_ASSERT(eff_summary_zero(&s));
}

/*
 * Defensive paths: a NULL record writes nothing into the caller
 * owned summary (the decoder's documented guard), and a NULL
 * summary pointer is a no operation. The byte fill proves the
 * "writes nothing" half.
 */
static void null_arguments(void)
{
    const SC_TargetDesc *target = eff_target();
    SC_Instruction record = eff_record((uint16_t)SC_OP_ADD);
    SC_EffectSummary s;
    unsigned char *bytes = (unsigned char *)&s;
    size_t i;

    SC_TEST_ASSERT(target != NULL);
    record.operand_count = 2u;
    record.operands[0] = eff_register(SC_RES_RAX, 8u);
    record.operands[1] = eff_register(SC_RES_RCX, 8u);

    for (i = 0u; i < sizeof s; ++i) {
        bytes[i] = (unsigned char)0xa5u;
    }
    sc_effect_decode(target, NULL, &s);
    for (i = 0u; i < sizeof s; ++i) {
        SC_TEST_ASSERT_EQ_U64((uint64_t)bytes[i],
                              (uint64_t)0xa5u);
    }
    /* A NULL summary must not crash. */
    sc_effect_decode(target, &record, NULL);
    sc_effect_all_live(NULL);
}

/* --- table -------------------------------------------------------------- */

const SC_Test sc_effects_test_table[] = {
    { "effects/family_universe", family_universe },
    { "effects/add_reg_reg", add_reg_reg },
    { "effects/mov_eax_zero_extend", mov_eax_zero_extend },
    { "effects/mov_byte_lanes", mov_byte_lanes },
    { "effects/idiv_implicit_pair", idiv_implicit_pair },
    { "effects/cmp_flags_only", cmp_flags_only },
    { "effects/setcc_byte_write", setcc_byte_write },
    { "effects/branch_control", branch_control },
    { "effects/mov_rip_memory", mov_rip_memory },
    { "effects/unknown_opcode_barrier", unknown_opcode_barrier },
    { "effects/structural_zero", structural_zero },
    { "effects/null_arguments", null_arguments },
};

const size_t sc_effects_test_table_count =
    sizeof(sc_effects_test_table) / sizeof(sc_effects_test_table[0]);
