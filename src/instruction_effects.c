#include "instruction_effects.h"

#include "instruction.h"
#include "target.h"
#include "target_x86_64.h"

#include <stddef.h>

/*
 * Instruction effect decoder (design sections 5.2, 8.1, 9.2, 9.4;
 * milestone M5).
 *
 * PURPOSE. sc_effect_decode computes the effect summary of one
 * CONCRETE instruction record by combining the generated per opcode
 * static facts (src/target_x86_64.c, design 9.2) with the record's
 * operand slots: which register views it reads and writes (at exact
 * sub register bit ranges), its memory behavior, its flag behavior,
 * and its control flow kind. Later passes (the selector's legality
 * layer in later milestones, DCE and peephole in the optimizer
 * milestones) share this one decoder instead of each re deriving
 * effects (design 9.2: "computed by a small audited decoder shared
 * by all passes").
 *
 * TABLE ACCESS RESOLUTION (contract ambiguity, documented for the
 * review board). The frozen src/target.h exposes accessors for
 * resources, classes, conflicts, rules, and operand constraints,
 * but not for the per opcode effect rows, the implicit use and
 * definition lists, or the per view bit offsets: those exist only
 * as the generated tables declared by src/target_x86_64.h, whose
 * identity comment explicitly lists "the effect decoder" among the
 * consumers of that header. This module therefore reads the
 * compiled in generated tables directly and GUARDS every target
 * opcode decode with a fingerprint agreement check
 * (sc_target_fingerprint == sc_gen_x86_64_fingerprint): when the
 * passed description is not the generation the tables describe,
 * every target opcode decodes as an opaque barrier (design 5.2
 * conservative unknown). The M5 profile builds exactly one
 * description, so the guard never fires in a correct build. All
 * register, family, width, and slice RESOLUTION still goes through
 * the description data (the generated resource rows and the
 * src/target.h accessors); no architectural register name, count,
 * or flag spelling is assumed by the logic below.
 *
 * MASK LAYOUT RESOLUTION (contract ambiguity, documented for the
 * review board). The frozen summary carries uses[4] and defs[4]
 * while the same header states the x86-64 model tracks SIXTEEN
 * register families, so one array element cannot be one family.
 * The only layout that covers the stated universe inside the fixed
 * four word capacity is a four lane packing: family id f (the
 * family roots are resources, so ids start at 1) occupies the 16
 * bit lane number (f - 1) inside uses[(f - 1) / 4], and lane bit i
 * of that field is family slice i, covering bits [16*i, 16*i+16)
 * of the family exactly as the header comment defines. Sixteen
 * families fill all sixteen lanes; a lane is 16 bits so a family
 * up to 256 bits wide fits. Descriptions whose family ids exceed
 * 16 have no lane and are conservatively ignored (the initial
 * description needs ids 1..16 only).
 *
 * WRITE CLASSIFICATION (the audited part). The generated rows
 * classify every M5 opcode into one of three write shapes, derived
 * from row fields only, never from opcode ids:
 *   - barrier rows and unknown opcodes: opaque (design 5.2, 8.2);
 *   - rows with implicit definitions (IDIV, DIV, CQO, CDQ): the
 *     record's operands are READS; the writes are the generated
 *     implicit lists (the AX:DX pair of the divisions, the DX
 *     extension of CQO/CDQ);
 *   - pure compare rows (flags defined, no family write, no
 *     implicit definitions: CMP, TEST): operands are READS, no
 *     register is written, only flags are defined;
 *   - all other rows (MOV, MOVSX, MOVZX, ADD, SUB, IMUL, AND, OR,
 *     XOR, NOT, NEG, SHL, SAR, SHR, SETcc, and harmlessly JCC and
 *     JMP whose only operand is a label): slot 0 is the written
 *     destination. A write of a 4 byte view resolves to the whole
 *     family when the row sets defines_family (x86-64 zero
 *     extension, design 5.2); 1 and 2 byte writes (and SETcc's
 *     byte) define exactly their slices; an 8 byte view is the
 *     full width family and defines every slice naturally.
 * Every register operand, written or not, also contributes a USE
 * of its exact slices: for the read-modify-write forms (ADD, NOT,
 * the shifts, ...) this is exact, and for pure destination forms
 * (MOV, SETcc) it is a conservative extra use, which design 9.4
 * explicitly sanctions ("conservative extra uses/definitions
 * reduce optimization but preserve correctness").
 *
 * SLICE GRANULARITY NOTE for the test author: under the frozen 16
 * bit slice model the 8 bit high view AH (bits 8..15 of its
 * family) lies INSIDE slice 0, the same slice as AL; it does not
 * touch slice 1. The agent brief's test sketch ("the AH view
 * conflicts with slice 1") is unsatisfiable under the frozen
 * header; a record using the AH id decodes with slice 0 set.
 *
 * MODULE BOUNDARY.
 *   owns: nothing at all (no state, no storage, no counters).
 *   must not own: the description (borrowed, read only), the
 *     record (borrowed, read only), the summary (caller owned,
 *     written once per call), any caching of decoded summaries.
 *
 * STORAGE: const static data only. No arena, no allocation, no
 * stdio, no recursion; every loop is bounded by the fixed schema
 * sizes (three operand slots, four implicit list entries, the
 * generated resource count).
 */

/* ---------------------------------------------------------------- */
/* Generated sibling tables                                           */
/* ---------------------------------------------------------------- */

/*
 * The implicit use and definition lists are generated sibling
 * tables documented in the header comment of the generated
 * src/target_x86_64.c (implicit resources read or written per
 * opcode, zero terminated, at most four entries per row) but are
 * not part of the frozen identity header, which declares only the
 * sized tables. They are declared here exactly as the generated
 * file defines them; the generated static asserts and the
 * fingerprint guard below tie any drift to a build or decode
 * failure rather than a silent mismatch.
 */
extern const uint16_t sc_gen_x86_64_implicit_uses[][4];
extern const uint16_t sc_gen_x86_64_implicit_defs[][4];

/* ---------------------------------------------------------------- */
/* Resource and family resolution                                    */
/* ---------------------------------------------------------------- */

/*
 * The number of tracked register families: the family roots are
 * resources whose family is their own id (design 5.2), counted by
 * a bounded scan over the description's resource ids. Pure
 * description data; no count is assumed.
 */
uint16_t sc_effect_family_count(const SC_TargetDesc *target)
{
    uint16_t count = 0u;
    uint16_t total = sc_target_resource_count(target);
    uint16_t id;

    for (id = 1u; id <= total; ++id) {
        if (sc_target_resource_family(target, id) == id) {
            ++count;
        }
    }
    return count;
}

SC_FamilyId sc_effect_resource_family(const SC_TargetDesc *target,
                                      SC_ResourceId id)
{
    return sc_target_resource_family(target, id);
}

/*
 * The family's bit width. sc_target_resource_width is documented
 * in bits for one view, and the family root is a view, so this
 * accessor returns BITS (matching the sibling accessor's unit; the
 * frozen header names no unit, documented for the review board).
 */
uint16_t sc_effect_family_width(const SC_TargetDesc *target,
                                SC_FamilyId family)
{
    return sc_target_resource_width(target, family);
}

/*
 * One generated resource row for a view id, or NULL when the id is
 * outside the compiled in table. Rows are stored in id order, so
 * the row's own id field re validates the index (defense against
 * any future table reorder; the fingerprint guard already ties the
 * description to this generation).
 */
static const SC_GenResource *effect_gen_row(SC_ResourceId id)
{
    size_t index;

    if (id == 0u) {
        return NULL;
    }
    if ((size_t)id >= sizeof sc_gen_x86_64_resources
                      / sizeof sc_gen_x86_64_resources[0]) {
        return NULL;
    }
    index = (size_t)id - 1u;
    if (sc_gen_x86_64_resources[index].id != id) {
        return NULL;
    }
    return &sc_gen_x86_64_resources[index];
}

/* Slice bits covering [bit_offset, bit_offset + bit_width) at the
 * frozen 16 bit granularity: slice i covers [16*i, 16*i+16). The
 * lane is 16 bits wide, so at most bits 0..15 are ever set. */
static uint64_t effect_slice_bits(uint16_t bit_offset, uint16_t bit_width)
{
    uint64_t mask = 0u;
    unsigned first;
    unsigned last;
    unsigned i;

    if (bit_width == 0u) {
        return 0u;
    }
    first = (unsigned)bit_offset / 16u;
    last = ((unsigned)bit_offset + (unsigned)bit_width - 1u) / 16u;
    if (last > 15u) {
        last = 15u;
    }
    for (i = first; i <= last; ++i) {
        mask |= (uint64_t)1u << i;
    }
    return mask;
}

/* Every slice of a family with the given bit width (the full mask
 * for a 64 bit family is four slice bits). */
static uint64_t effect_full_slices(uint16_t family_bits)
{
    return effect_slice_bits(0u, family_bits);
}

/*
 * Adds one mask to the uses or defs words for a family id. Family
 * ids are the root resource ids (1 based). The lane packing is
 * documented in the file header; ids without a lane (a description
 * with more than sixteen families) are ignored, which is
 * conservative for uses only when callers treat an absent family
 * as untracked; the initial description has exactly sixteen.
 */
static void effect_add_mask(uint64_t words[4], SC_FamilyId family,
                            uint64_t bits)
{
    unsigned lane;
    unsigned word;
    unsigned shift;

    if (family == 0u || bits == 0u) {
        return;
    }
    lane = (unsigned)family - 1u;
    if (lane >= 16u) {
        return;
    }
    word = lane / 4u;
    shift = (lane % 4u) * 16u;
    words[word] |= bits << shift;
}

/* The write mask for one view: a 4 byte write of a family-write
 * opcode defines the whole family (zero extension, design 5.2);
 * every other write defines exactly its slices. The family's own
 * width comes from the description (sc_target_resource_width of
 * the family root; never an architecture constant), with the
 * view's own range as the defensive fallback for a family the
 * description does not know. width_bytes 0 falls back to the
 * view's own width (defensive; records carry a valid width). */
static uint64_t effect_write_mask(const SC_GenResource *row,
                                  uint8_t width_bytes,
                                  bool defines_family,
                                  uint16_t family_bits)
{
    uint8_t width = width_bytes;

    if (width != 1u && width != 2u && width != 4u && width != 8u) {
        if (row->bit_width > 255u) {
            return 0u;
        }
        width = (uint8_t)(row->bit_width / 8u);
    }
    if (defines_family && width == 4u) {
        if (family_bits == 0u) {
            return effect_slice_bits(row->bit_offset,
                                     row->bit_width);
        }
        return effect_full_slices(family_bits);
    }
    return effect_slice_bits(row->bit_offset, row->bit_width);
}

/* A use of one view: exactly its slices ("reads use the exact
 * slices"). */
static uint64_t effect_read_mask(const SC_GenResource *row)
{
    return effect_slice_bits(row->bit_offset, row->bit_width);
}

/* Sets every tracked family fully live in a mask array. */
static void effect_all_masks(uint64_t words[4])
{
    unsigned lane;

    for (lane = 0u; lane < 16u; ++lane) {
        unsigned word = lane / 4u;
        unsigned shift = (lane % 4u) * 16u;

        words[word] |= (uint64_t)0xfu << shift;
    }
}

/* ---------------------------------------------------------------- */
/* Decode                                                            */
/* ---------------------------------------------------------------- */

/*
 * The effect row index for a target opcode, or a negative sentinel
 * when the opcode is unknown to the compiled in generation. The
 * first target opcode id (SC_OP_TARGET_FIRST) is the first row of
 * the generated table; the row's opcode field re validates.
 */
static bool effect_row_index(uint16_t opcode, size_t *out_index)
{
    size_t count = (size_t)sc_gen_x86_64_opcode_effect_count;
    size_t index;

    if (opcode < SC_OP_TARGET_FIRST) {
        return false;
    }
    index = (size_t)opcode - (size_t)SC_OP_TARGET_FIRST;
    if (index >= count) {
        return false;
    }
    if (sc_gen_x86_64_opcode_effects[index].opcode != opcode) {
        return false;
    }
    *out_index = index;
    return true;
}

/*
 * Decodes one implicit resource list entry (0 terminated, at most
 * four per opcode) into a use or a def.
 */
static void effect_add_implicit(const SC_TargetDesc *target,
                                uint64_t words[4], SC_ResourceId id,
                                bool as_def, bool defines_family)
{
    const SC_GenResource *row = effect_gen_row(id);

    if (row == NULL) {
        return;
    }
    if (as_def) {
        effect_add_mask(words, row->family,
                        effect_write_mask(
                            row, 0u, defines_family,
                            sc_target_resource_width(target,
                                                     row->family)));
    } else {
        effect_add_mask(words, row->family, effect_read_mask(row));
    }
}

void sc_effect_decode(const SC_TargetDesc *target,
                      const SC_Instruction *record,
                      SC_EffectSummary *out)
{
    size_t index = 0u;
    const SC_GenOpcodeEffect *row = NULL;
    bool have_row = false;
    bool implicit_defs = false;
    bool pure_compare = false;
    bool writes_slot0 = false;
    bool has_memory = false;
    uint8_t slot;

    /* The summary is always fully written: zero first, then fill.
     * A NULL record or summary is a caller contract violation, but
     * decoding is a read only query; reject by writing nothing is
     * impossible (the caller owns the summary), so guard the
     * dereference conservatively. */
    if (out == NULL || record == NULL) {
        return;
    }
    out->uses[0] = 0u; out->uses[1] = 0u;
    out->uses[2] = 0u; out->uses[3] = 0u;
    out->defs[0] = 0u; out->defs[1] = 0u;
    out->defs[2] = 0u; out->defs[3] = 0u;
    out->flags_read = 0u;
    out->flags_defined = 0u;
    out->flags_clobbered = 0u;
    out->memory_width = 0u;
    out->memory_flags = 0u;
    out->control = 0u;
    out->may_trap = false;
    out->observable = false;
    out->barrier = false;
    out->deletable = false;
    out->writes_flags = false;

    /* Structural records (ids 0..SC_OP_STRUCTURAL_LAST) have no
     * machine effects: a zero summary, no barrier (the frozen
     * contract). Undefined ids below the target range are unknown
     * opcodes: opaque barriers (design 5.2). */
    if (record->opcode <= SC_OP_STRUCTURAL_LAST) {
        return;
    }
    if (record->opcode < SC_OP_TARGET_FIRST) {
        out->barrier = true;
        out->observable = true;
        out->memory_flags = (uint8_t)(SC_EFFECT_MEM_READ
                                     | SC_EFFECT_MEM_WRITE);
        effect_all_masks(out->uses);
        out->flags_read = SC_FLAG_ALL;
        return;
    }

    /* Target opcode: only the compiled in generation's tables can
     * interpret it (fingerprint guard, file header). */
    if (sc_target_fingerprint(target) != sc_gen_x86_64_fingerprint) {
        out->barrier = true;
        out->observable = true;
        out->memory_flags = (uint8_t)(SC_EFFECT_MEM_READ
                                     | SC_EFFECT_MEM_WRITE);
        effect_all_masks(out->uses);
        out->flags_read = SC_FLAG_ALL;
        return;
    }
    have_row = effect_row_index(record->opcode, &index);
    if (!have_row) {
        out->barrier = true;
        out->observable = true;
        out->memory_flags = (uint8_t)(SC_EFFECT_MEM_READ
                                     | SC_EFFECT_MEM_WRITE);
        effect_all_masks(out->uses);
        out->flags_read = SC_FLAG_ALL;
        return;
    }
    row = &sc_gen_x86_64_opcode_effects[index];

    /* Static facts from the row. */
    out->flags_read = row->flags_read;
    out->flags_defined = row->flags_defined;
    out->flags_clobbered = row->flags_clobbered;
    out->control = row->control;
    out->may_trap = row->may_trap;
    out->observable = row->observable;
    out->memory_flags = row->mem_flags;
    out->memory_width = row->mem_width;
    out->deletable = row->deletable;
    out->writes_flags =
        (row->flags_defined | row->flags_clobbered) != 0u;

    /* An opaque row (a future description marking an instruction
     * the model cannot see) decodes as the barrier form: all
     * tracked state used, no inferred definitions. */
    if (row->barrier) {
        out->barrier = true;
        out->defs[0] = 0u; out->defs[1] = 0u;
        out->defs[2] = 0u; out->defs[3] = 0u;
        out->flags_defined = 0u;
        out->flags_clobbered = 0u;
        effect_all_masks(out->uses);
        out->flags_read = SC_FLAG_ALL;
        return;
    }

    /* Implicit resource effects (the AX:DX pair of the divisions,
     * the DX write of CQO/CDQ), resolved at their exact views. */
    {
        unsigned k;

        for (k = 0u; k < 4u; ++k) {
            SC_ResourceId id = sc_gen_x86_64_implicit_uses[index][k];

            if (id == 0u) {
                break;
            }
            effect_add_implicit(target, out->uses, id, false,
                                false);
        }
        for (k = 0u; k < 4u; ++k) {
            SC_ResourceId id = sc_gen_x86_64_implicit_defs[index][k];

            if (id == 0u) {
                break;
            }
            implicit_defs = true;
            effect_add_implicit(target, out->defs, id, true,
                                row->defines_family);
        }
    }

    /* Write shape classification from row fields only (file
     * header): implicit definition rows never write their operand
     * slots; pure compares define flags only; everything else
     * writes slot 0. */
    pure_compare = !implicit_defs && !row->defines_family
                   && row->flags_defined != 0u;
    writes_slot0 = !implicit_defs && !pure_compare;

    /* Operand dependent resources. Every register operand is a
     * read of its exact slices; slot 0 of a writing form is also a
     * definition per the width rules. Memory operands resolve the
     * memory behavior and read their base and index views. */
    for (slot = 0u; slot < record->operand_count && slot < 3u; ++slot) {
        const SC_Operand *op = &record->operands[slot];

        switch (op->kind) {
        case SC_OPERAND_REGISTER: {
            const SC_GenResource *rrow = effect_gen_row(op->reg);

            if (rrow == NULL) {
                /* Unknown register id: conservative barrier. */
                out->barrier = true;
                effect_all_masks(out->uses);
                out->flags_read = SC_FLAG_ALL;
                out->deletable = false;
                return;
            }
            effect_add_mask(out->uses, rrow->family,
                            effect_read_mask(rrow));
            if (writes_slot0 && slot == 0u) {
                effect_add_mask(out->defs, rrow->family,
                                effect_write_mask(
                                    rrow, op->width,
                                    row->defines_family,
                                    sc_target_resource_width(
                                        target, rrow->family)));
            }
            break;
        }
        case SC_OPERAND_MEMORY: {
            has_memory = true;
            if (op->width != 0u
                && (out->memory_width == 0u
                    || op->width > out->memory_width)) {
                out->memory_width = op->width;
            }
            if (writes_slot0 && slot == 0u) {
                out->memory_flags = (uint8_t)(out->memory_flags
                                             | SC_EFFECT_MEM_WRITE);
            } else {
                out->memory_flags = (uint8_t)(out->memory_flags
                                             | SC_EFFECT_MEM_READ);
            }
            if (op->base != 0u) {
                const SC_GenResource *brow = effect_gen_row(op->base);

                if (brow != NULL) {
                    effect_add_mask(out->uses, brow->family,
                                    effect_read_mask(brow));
                }
            }
            if (op->index != 0u) {
                const SC_GenResource *irow = effect_gen_row(op->index);

                if (irow != NULL) {
                    effect_add_mask(out->uses, irow->family,
                                    effect_read_mask(irow));
                }
            }
            break;
        }
        case SC_OPERAND_IMMEDIATE:
        case SC_OPERAND_LABEL:
        case SC_OPERAND_SYMBOL:
        case SC_OPERAND_NONE:
        default:
            /* No register or memory state touched by these slot
             * kinds. */
            break;
        }
    }

    /* Forms with a memory operand are never DCE deletable in M5
     * (the generated deletable flag is the register form's;
     * effects.def documents the decoder as clearing it here; the
     * initial optimizer retains memory instructions, design 9.3).
     */
    if (has_memory) {
        out->deletable = false;
    }
}

void sc_effect_all_live(SC_EffectSummary *out)
{
    if (out == NULL) {
        return;
    }
    out->uses[0] = 0u; out->uses[1] = 0u;
    out->uses[2] = 0u; out->uses[3] = 0u;
    out->defs[0] = 0u; out->defs[1] = 0u;
    out->defs[2] = 0u; out->defs[3] = 0u;
    effect_all_masks(out->uses);
    out->flags_read = SC_FLAG_ALL;
    out->flags_defined = 0u;
    out->flags_clobbered = 0u;
    out->memory_width = 0u;
    out->memory_flags = 0u;
    out->control = 0u;
    out->may_trap = false;
    out->observable = false;
    out->barrier = false;
    out->deletable = false;
    out->writes_flags = false;
}
