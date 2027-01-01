#include "target.h"
#include "target_x86_64.h"

#include "instruction_effects.h"

#include <stddef.h>

/*
 * Generic target description access and self validation (design
 * sections 1.2, 5.5.2, 9.2, 9.11; milestone M5.1).
 *
 * REPRESENTATION: SC_TargetDesc is a read only view over the tables
 * generated into target_x86_64.c from the seven .def files under
 * targets/x86_64. This
 * module adds no dynamic storage at all: one static description
 * struct filled once at activation, plus a static SC_RegClass array
 * derived from the generated class name table (four entries; class
 * identity is description data, not architecture code). The
 * description is process wide: sc_target_active returns NULL until
 * sc_target_activate selects the built in description.
 *
 * MODULE BOUNDARY: this module owns the accessor semantics and the
 * design 9.11 validation. It must not own architecture facts: every
 * register name, width, alias, class, cost, or ABI role is read from
 * the generated tables (design 5.5.1, section 15 prohibitions). The
 * only width to table mappings here come from the frozen header
 * contract (argseq64/32/16/8 and ret64/32/16/8 serve widths 8, 4,
 * 2, and 1 bytes) and from the register width mask encoding
 * documented in the generated file.
 *
 * VALIDATION (design 9.11): sc_target_activate runs the full
 * soundness validation over the compiled in tables and returns
 * SC_ERROR on any violation. A crafted bad description cannot reach
 * a compiled in table, so the negative paths are exercised through
 * the validators' observable behavior (the unit tests) and by the
 * generator, which refuses to emit a description that violates the
 * identity contract. The conflict relation is never stored as a
 * second table: sc_target_resources_conflict computes it from the
 * family and bit range columns of the resource rows (design 5.5.4).
 *
 * STORAGE AND LIFETIME: no arenas, no allocation, no stdio. All
 * strings are borrowed from the generated tables and live for the
 * whole process. No function in this module recurses (ACS 24.1);
 * every query is a bounded scan over table rows.
 */

/* --- sibling tables emitted by the generator -----------------------
 *
 * These symbols are defined in the generated target_x86_64.c and
 * documented in its header comment; src/target_x86_64.h declares
 * only the frozen subset. The immediate range detail values are
 * 0 none, 1 S8, 2 S16, 3 S32, 4 U32, 5 U64 (the frozen SC_ImmRange
 * enum has no S8 or S16 member; the frozen projection maps both to
 * SC_IMM_RANGE_S32, which is sound for the M5 operand population,
 * see targets/x86_64/constraints.def). */

extern const uint8_t sc_gen_x86_64_imm_ranges[];
extern const uint8_t sc_gen_x86_64_imm_range_detail[];
extern const uint16_t sc_gen_x86_64_implicit_uses[][4];
extern const uint16_t sc_gen_x86_64_implicit_defs[][4];
extern const char *const sc_gen_x86_64_asm_intel;
extern const char *const sc_gen_x86_64_asm_text;
extern const char *const sc_gen_x86_64_asm_globl;
extern const char *const sc_gen_x86_64_asm_local;
extern const char *const sc_gen_x86_64_asm_align;
extern const char *const sc_gen_x86_64_asm_comment;

/* Description vocabulary beyond the frozen rule flag bits, matching
 * the generated tables and targets/x86_64/README.md: bit 4 marks a
 * rule that serves signed operations, bit 5 unsigned operations. */
#define SC_RULE_FLAG_SIGNED_EXT   ((uint16_t)1u << 4)
#define SC_RULE_FLAG_UNSIGNED_EXT ((uint16_t)1u << 5)

/* Spill slot size ceiling for the design 9.11 validation: a
 * description bug guard (an absurd geometry cannot activate), not a
 * profile limit. The generator's own validator carries the same
 * value as GEN_SPILL_SIZE_MAX (targets/gen_target_tables.c); see
 * the spill geometry block in sc_target_validate_abi for why the
 * duplication cannot be shared (W5-R3 MINOR-9). */
#define SC_TARGET_SPILL_SIZE_MAX ((uint32_t)64u)

struct SC_TargetDesc {
    const char *name;
    uint32_t fingerprint;
    const SC_GenResource *resources;
    uint16_t resource_count;
    const SC_GenOpcodeEffect *effects;
    uint16_t effect_count;
    const SC_SelectorRule *rules;
    uint16_t rule_count;
    SC_RegClass classes[SC_CLASS_X86_64_COUNT];
    uint16_t class_count;
    const char *const *conditions;
    uint16_t condition_count;
    const char *const *mnemonics;
    const uint8_t *mnemonic_condition;
    const uint8_t *accepts_register;  /* class bit masks per opcode/slot */
    const uint8_t *accepts_memory;
    const uint8_t *accepts_immediate;
    const uint8_t *imm_ranges;        /* frozen SC_ImmRange enum     */
    const uint8_t *imm_range_detail;  /* exact S8..U64 classes       */
    const uint16_t *const *argseq;    /* width index 0..3, from the
                                       * header named sequences      */
    const uint16_t *retseq;
    uint16_t frame_base;
    uint16_t stack_pointer;
    uint16_t spill_size;
    uint16_t spill_align;
    uint32_t cost_move;
    uint32_t cost_spill;
    uint32_t cost_reload;
    uint32_t cost_call_clobber;
    const char *asm_intel;
    const char *asm_text;
    const char *asm_globl;
    const char *asm_local;
    const char *asm_align;
    const char *asm_comment;
};

static SC_TargetDesc sc_target_desc;
static const SC_TargetDesc *sc_target_current;
static const uint16_t *const sc_target_argseq_views[4] = {
    sc_gen_x86_64_argseq64,
    sc_gen_x86_64_argseq32,
    sc_gen_x86_64_argseq16,
    sc_gen_x86_64_argseq8,
};
/* Filled during activation: the return resources are scalar const
 * objects, so their values are not static initializer constants. */
static uint16_t sc_target_retseq_views[4];

/* --- small local helpers ------------------------------------------- */

static bool sc_target_class_member_has(const SC_TargetDesc *target,
                                       uint32_t class_id,
                                       SC_ResourceId id);

static size_t sc_target_cstr_len(const char *text)
{
    const char *cursor = text;

    while (*cursor != '\0') {
        ++cursor;
    }
    return (size_t)(cursor - text);
}

static SC_String sc_target_string(const char *text)
{
    SC_String result;

    result.data = text;
    result.length = (text != NULL) ? sc_target_cstr_len(text) : 0u;
    return result;
}

/* True when id names a row of the resource table (ids are dense
 * from 1, so the test is a range check). */
static bool sc_target_resource_ok(const SC_TargetDesc *target,
                                  SC_ResourceId id)
{
    return id != 0u && id <= target->resource_count;
}

static const SC_GenResource *sc_target_row(const SC_TargetDesc *target,
                                           SC_ResourceId id)
{
    return &target->resources[(size_t)id - 1u];
}

/* Maps an access width in bytes to the argument or return sequence
 * index (the frozen header contract: index 0 serves width 8, then
 * 4, 2, and 1). Returns -1 for any other width. */
static int sc_target_width_index(uint8_t width_bytes)
{
    switch (width_bytes) {
    case 8u:
        return 0;
    case 4u:
        return 1;
    case 2u:
        return 2;
    case 1u:
        return 3;
    default:
        return -1;
    }
}

/*
 * Maps an access width to the register mask bit used by the
 * generated constraint tables. The pinned schema
 * (src/target_x86_64.h): bit i means class i, and the classes are
 * INT8 bit 0, INT16 bit 1, INT32 bit 2, INT64 bit 3 (the wave 5
 * target test found the index convention leaking here: width 8
 * must be bit 3, not 0). Returns -1 for any other width.
 */
static int sc_target_width_bit(uint8_t width_bytes)
{
    switch (width_bytes) {
    case 1u:
        return 0;
    case 2u:
        return 1;
    case 4u:
        return 2;
    case 8u:
        return 3;
    default:
        return -1;
    }
}

/* Opcode table index, or -1 outside the described opcode range. */
static int sc_target_opcode_index(const SC_TargetDesc *target,
                                  SC_TargetOpcode opcode)
{
    if (opcode < (SC_TargetOpcode)SC_OP_TARGET_FIRST) {
        return -1;
    }
    {
        uint32_t index =
            (uint32_t)opcode - (uint32_t)SC_OP_TARGET_FIRST;

        if (index >= (uint32_t)target->effect_count) {
            return -1;
        }
        return (int)index;
    }
}

/* Constraint table cell: index is opcode index times three plus the
 * slot. */
static bool sc_target_slot_ok(uint8_t slot)
{
    return slot < 3u;
}

static uint8_t sc_target_constraint(const uint8_t *table,
                                    int opcode_index, uint8_t slot)
{
    return table[(size_t)opcode_index * 3u + (size_t)slot];
}

/* --- design 9.11 validation ---------------------------------------- */

static bool sc_target_validate_resources(const SC_TargetDesc *target)
{
    uint16_t i;

    if (target->resource_count == 0u) {
        return false;
    }
    for (i = 0u; i < target->resource_count; ++i) {
        const SC_GenResource *row = &target->resources[i];
        const SC_GenResource *family;
        uint8_t c;

        /* Every referenced resource identity exists: ids are dense
         * from 1 in table order (design 9.11 clause 1). */
        if (row->id != (uint16_t)(i + 1u)) {
            return false;
        }
        if (row->name == NULL) {
            return false;
        }
        if (row->family == 0u || row->family > target->resource_count) {
            return false;
        }
        family = &target->resources[(size_t)row->family - 1u];
        /* Family roots are self families (clause 2). */
        if (family->family != row->family) {
            return false;
        }
        /* View bit ranges lie inside the family width (clause 2).
         * The 64 bit bound comes from the per family liveness mask
         * model of design 8.1. */
        if (row->bit_width == 0u || row->bit_width > 64u ||
            row->bit_width % 8u != 0u) {
            return false;
        }
        if ((uint32_t)row->bit_offset + (uint32_t)row->bit_width >
            (uint32_t)family->bit_width) {
            return false;
        }
        if (row->bit_offset % 8u != 0u) {
            return false;
        }
        /* Class references are in range (clause 1). The count is
         * the authority: INT8 is class id 0, so no terminator
         * exists (src/target_x86_64.h). */
        if (row->class_count > 4u) {
            return false;
        }
        for (c = 0u; c < row->class_count; ++c) {
            if (row->class_ids[c] >= target->class_count) {
                return false;
            }
        }
        /* Mutually overlapping views are never independent: the
         * conflict relation derives from family and bit ranges only
         * (clause 4), so no stored relation is validated here; the
         * ABI consistency checks below are the 9.11 clause 5
         * internal consistency rules. */
        if ((row->abi_flags & SC_TARGET_ABI_CALLEE_PRESERVE) != 0u &&
            (row->abi_flags & SC_TARGET_ABI_CALLER_CLOBBER) != 0u) {
            return false;
        }
        if (row->abi_flags != family->abi_flags) {
            return false;
        }
    }
    return true;
}

static bool sc_target_validate_classes(const SC_TargetDesc *target)
{
    uint32_t class_id;
    uint16_t i;
    uint8_t width;

    if (target->class_count == 0u) {
        return false;
    }
    for (class_id = 0u; class_id < target->class_count; ++class_id) {
        bool has_member = false;

        if (target->classes[class_id].name == NULL ||
            target->classes[class_id].id != class_id) {
            return false;
        }
        for (i = 0u; i < target->resource_count; ++i) {
            const SC_GenResource *row = &target->resources[i];
            uint8_t c;

            for (c = 0u; c < row->class_count; ++c) {
                if ((uint32_t)row->class_ids[c] == class_id) {
                    has_member = true;
                }
            }
        }
        if (!has_member) {
            return false;
        }
    }
    /* Every supported access width resolves to one class (the M5
     * profile supports 1, 2, 4, and 8 bytes). */
    for (width = 1u; width <= 8u; width *= 2u) {
        if (sc_target_class_for_width(target, width) == UINT32_MAX) {
            return false;
        }
    }
    return true;
}

static bool sc_target_validate_opcodes(const SC_TargetDesc *target)
{
    uint16_t i;
    int index;

    if (target->effect_count == 0u ||
        target->condition_count == 0u) {
        return false;
    }
    for (i = 0u; i < target->effect_count; ++i) {
        const SC_GenOpcodeEffect *effect = &target->effects[i];
        uint8_t column;

        /* First and last opcode ids match the dense contract
         * (clause 1): ids run SC_OP_TARGET_FIRST plus the row. */
        if (effect->opcode !=
            (uint16_t)((uint32_t)SC_OP_TARGET_FIRST + (uint32_t)i)) {
            return false;
        }
        if (effect->operand_count > 3u) {
            return false;
        }
        if (effect->control > (uint8_t)SC_CTRL_RETURN) {
            return false;
        }
        if ((effect->flags_read & ~SC_FLAG_ALL) != 0u ||
            (effect->flags_defined & ~SC_FLAG_ALL) != 0u ||
            (effect->flags_clobbered & ~SC_FLAG_ALL) != 0u) {
            return false;
        }
        if ((effect->flags_defined & effect->flags_clobbered) != 0u) {
            return false;
        }
        if ((effect->mem_flags &
             ~(uint8_t)(SC_EFFECT_MEM_READ | SC_EFFECT_MEM_WRITE)) != 0u) {
            return false;
        }
        if (effect->mem_width > 8u) {
            return false;
        }
        /* Every supported instruction form has a complete effect
         * description (clause 6): the implicit resource lists must
         * reference existing resources. */
        for (column = 0u; column < 4u; ++column) {
            uint16_t use = sc_gen_x86_64_implicit_uses[i][column];

            if (use == 0u) {
                break;
            }
            if (!sc_target_resource_ok(target, use)) {
                return false;
            }
        }
        for (column = 0u; column < 4u; ++column) {
            uint16_t def = sc_gen_x86_64_implicit_defs[i][column];

            if (def == 0u) {
                break;
            }
            if (!sc_target_resource_ok(target, def)) {
                return false;
            }
        }
        if (target->mnemonics[i] == NULL) {
            return false;
        }
    }
    /* Constraint cells: register width masks, memory and immediate
     * flags, and immediate range enums are in range. */
    for (index = 0; index < (int)target->effect_count; ++index) {
        uint8_t slot;

        for (slot = 0u; slot < 3u; ++slot) {
            if ((sc_target_constraint(target->accepts_register, index,
                                      slot) & ~0x0fu) != 0u) {
                return false;
            }
            if (sc_target_constraint(target->accepts_memory, index,
                                     slot) > 1u ||
                sc_target_constraint(target->accepts_immediate, index,
                                     slot) > 1u) {
                return false;
            }
            if (sc_target_constraint(target->imm_ranges, index, slot) >
                (uint8_t)SC_IMM_RANGE_U64) {
                return false;
            }
            if (sc_target_constraint(target->imm_range_detail, index,
                                     slot) > 5u) {
                return false;
            }
            /* An immediate range implies immediate acceptance and
             * the converse. */
            if ((sc_target_constraint(target->imm_ranges, index,
                                      slot) ==
                 (uint8_t)SC_IMM_RANGE_NONE) !=
                (sc_target_constraint(target->accepts_immediate, index,
                                      slot) == 0u)) {
                return false;
            }
        }
    }
    for (i = 0u; i < target->condition_count; ++i) {
        if (target->conditions[i] == NULL) {
            return false;
        }
    }
    return true;
}

static bool sc_target_validate_rules(const SC_TargetDesc *target)
{
    uint16_t i;
    int op;

    if (target->rule_count == 0u) {
        return false;
    }
    for (i = 0u; i < target->rule_count; ++i) {
        const SC_SelectorRule *rule = &target->rules[i];
        uint8_t step_index;
        bool writes_flags = false;

        if (rule->id != (SC_RuleId)i) {
            return false;
        }
        if ((uint32_t)rule->op >= (uint32_t)SC_SEMOP_COUNT) {
            return false;
        }
        if ((uint32_t)rule->result_type > (uint32_t)SC_RULE_TYPE_PTR ||
            (uint32_t)rule->operand_a_type >
                (uint32_t)SC_RULE_TYPE_PTR ||
            (uint32_t)rule->operand_b_type >
                (uint32_t)SC_RULE_TYPE_PTR) {
            return false;
        }
        if ((rule->operand_a_locs &
             ~(uint8_t)(SC_RULE_LOC_REGISTER | SC_RULE_LOC_MEMORY |
                        SC_RULE_LOC_IMMED)) != 0u ||
            (rule->operand_b_locs &
             ~(uint8_t)(SC_RULE_LOC_REGISTER | SC_RULE_LOC_MEMORY |
                        SC_RULE_LOC_IMMED)) != 0u) {
            return false;
        }
        if (rule->result_width > 8u) {
            return false;
        }
        if (rule->result_resource != 0u &&
            !sc_target_resource_ok(target, rule->result_resource)) {
            return false;
        }
        /* Rule recipes reference known opcodes (clause 1). */
        if (rule->recipe_len == 0u ||
            rule->recipe_len > SC_RECIPE_MAX_STEPS) {
            return false;
        }
        for (step_index = 0u; step_index < rule->recipe_len;
             ++step_index) {
            const SC_RecipeStep *step = &rule->recipe[step_index];
            int opcode_index =
                sc_target_opcode_index(target, step->opcode);
            uint8_t slot;

            if (opcode_index < 0) {
                return false;
            }
            if (step->condition >= target->condition_count) {
                return false;
            }
            if (step->operand_count > 3u) {
                return false;
            }
            if ((target->effects[opcode_index].flags_defined != 0u) ||
                (target->effects[opcode_index].flags_clobbered != 0u)) {
                writes_flags = true;
            }
            for (slot = 0u; slot < step->operand_count; ++slot) {
                if ((uint32_t)step->sources[slot] >
                    (uint32_t)SC_RECIPE_OPERAND_LABEL) {
                    return false;
                }
                if (step->widths[slot] > 8u) {
                    return false;
                }
                if (step->operand_resources[slot] != 0u &&
                    !sc_target_resource_ok(
                        target, step->operand_resources[slot])) {
                    return false;
                }
                if (step->sources[slot] == SC_RECIPE_OPERAND_FIXED &&
                    step->operand_resources[slot] == 0u) {
                    return false;
                }
            }
        }
        /* WRITES_FLAGS agrees with the recipe's opcode effects, and
         * the immediate and signedness flags agree with the locs
         * (description vocabulary documented with the tables). */
        if (writes_flags !=
            ((rule->flags & SC_RULE_FLAG_WRITES_FLAGS) != 0u)) {
            return false;
        }
        {
            bool has_imm_flag =
                (rule->flags & SC_RULE_FLAG_IMM_B) != 0u;
            bool has_imm_loc =
                ((rule->operand_a_locs | rule->operand_b_locs) &
                 SC_RULE_LOC_IMMED) != 0u;

            if (has_imm_flag != has_imm_loc) {
                return false;
            }
        }
        if ((rule->flags &
             (SC_RULE_FLAG_SIGNED_EXT | SC_RULE_FLAG_UNSIGNED_EXT)) ==
            0u) {
            return false;
        }
    }
    /* The M5 profile covers every semantic operation: the selector
     * depends on the coverage (design 5.6.7). */
    for (op = 0; op < (int)SC_SEMOP_COUNT; ++op) {
        bool covered = false;

        for (i = 0u; i < target->rule_count; ++i) {
            if ((int)target->rules[i].op == op) {
                covered = true;
                break;
            }
        }
        if (!covered) {
            return false;
        }
    }
    return true;
}

static bool sc_target_validate_abi(const SC_TargetDesc *target)
{
    static const uint8_t widths[4] = { 8u, 4u, 2u, 1u };
    int w;

    /* Argument and return sequences reference existing resources
     * with the right widths and classes (clause 5). */
    for (w = 0; w < 4; ++w) {
        uint16_t bits = (uint16_t)((uint16_t)widths[w] * 8u);
        uint32_t class_id = sc_target_class_for_width(target, widths[w]);
        int position;

        for (position = 0; position < 6; ++position) {
            SC_ResourceId id =
                target->argseq[w][(size_t)position];
            const SC_GenResource *row;

            if (!sc_target_resource_ok(target, id)) {
                return false;
            }
            row = sc_target_row(target, id);
            if (row->bit_width != bits) {
                return false;
            }
            if (!sc_target_class_member_has(target, class_id, id)) {
                return false;
            }
        }
        {
            SC_ResourceId id = target->retseq[w];
            const SC_GenResource *row;

            if (!sc_target_resource_ok(target, id)) {
                return false;
            }
            row = sc_target_row(target, id);
            if (row->bit_width != bits) {
                return false;
            }
            if (!sc_target_class_member_has(target, class_id, id)) {
                return false;
            }
        }
    }
    /* Frame base and stack pointer exist with their ABI roles, and
     * the spill geometry is sane. */
    if (!sc_target_resource_ok(target, target->frame_base) ||
        !sc_target_resource_ok(target, target->stack_pointer)) {
        return false;
    }
    if ((sc_target_row(target, target->frame_base)->abi_flags &
         SC_TARGET_ABI_FRAME_POINTER) == 0u) {
        return false;
    }
    if ((sc_target_row(target, target->stack_pointer)->abi_flags &
         SC_TARGET_ABI_STACK_POINTER) == 0u ||
        (sc_target_row(target, target->stack_pointer)->abi_flags &
         SC_TARGET_ABI_RESERVED) == 0u) {
        return false;
    }
    /* Spill geometry sanity (design 9.11): nonzero, self aligned,
     * and at most SC_TARGET_SPILL_SIZE_MAX bytes. The bound is a
     * description bug guard, not a profile limit; the generator
     * carries the same 64 in its own validator (GEN_SPILL_SIZE_MAX,
     * targets/gen_target_tables.c, the ABI sanity block). The two
     * constants are duplicates by necessity: the generator is
     * self contained and includes no repository header, so the
     * comments cross reference (W5-R3 MINOR-9 aligned the former
     * drift of 8 against 64). */
    if (target->spill_size == 0u || target->spill_align == 0u ||
        target->spill_size % target->spill_align != 0u ||
        (uint32_t)target->spill_size > SC_TARGET_SPILL_SIZE_MAX) {
        return false;
    }
    if (target->name == NULL || target->asm_intel == NULL ||
        target->asm_text == NULL || target->asm_globl == NULL ||
        target->asm_local == NULL || target->asm_align == NULL ||
        target->asm_comment == NULL) {
        return false;
    }
    if (target->fingerprint == 0u) {
        return false;
    }
    return true;
}

static bool sc_target_validate(const SC_TargetDesc *target)
{
    return sc_target_validate_resources(target) &&
           sc_target_validate_classes(target) &&
           sc_target_validate_opcodes(target) &&
           sc_target_validate_rules(target) &&
           sc_target_validate_abi(target);
}

/* --- activation ---------------------------------------------------- */

SC_Status sc_target_activate(void)
{
    SC_TargetDesc *target = &sc_target_desc;
    uint16_t i;

    if (sc_target_current != NULL) {
        /* Idempotent: the description is process wide and already
         * validated. */
        return SC_OK;
    }
    target->name = sc_gen_x86_64_name;
    target->fingerprint = sc_gen_x86_64_fingerprint;
    target->resources = sc_gen_x86_64_resources;
    target->resource_count = sc_gen_x86_64_resource_count;
    target->effects = sc_gen_x86_64_opcode_effects;
    target->effect_count = sc_gen_x86_64_opcode_effect_count;
    target->rules = sc_gen_x86_64_rules;
    target->rule_count = sc_gen_x86_64_rule_count;
    for (i = 0u; i < (uint16_t)SC_CLASS_X86_64_COUNT; ++i) {
        target->classes[i].name = sc_gen_x86_64_class_names[i];
        target->classes[i].id = (uint32_t)i;
    }
    target->class_count = (uint16_t)SC_CLASS_X86_64_COUNT;
    target->conditions = sc_gen_x86_64_conditions;
    target->condition_count = (uint16_t)SC_COND_X86_64_COUNT;
    target->mnemonics = sc_gen_x86_64_mnemonics;
    target->mnemonic_condition = sc_gen_x86_64_mnemonic_condition;
    target->accepts_register = sc_gen_x86_64_accepts_register;
    target->accepts_memory = sc_gen_x86_64_accepts_memory;
    target->accepts_immediate = sc_gen_x86_64_accepts_immediate;
    target->imm_ranges = sc_gen_x86_64_imm_ranges;
    target->imm_range_detail = sc_gen_x86_64_imm_range_detail;
    target->argseq = sc_target_argseq_views;
    target->retseq = sc_target_retseq_views;
    sc_target_retseq_views[0] = sc_gen_x86_64_ret64;
    sc_target_retseq_views[1] = sc_gen_x86_64_ret32;
    sc_target_retseq_views[2] = sc_gen_x86_64_ret16;
    sc_target_retseq_views[3] = sc_gen_x86_64_ret8;
    target->frame_base = sc_gen_x86_64_frame_base;
    target->stack_pointer = sc_gen_x86_64_stack_pointer;
    target->spill_size = sc_gen_x86_64_spill_size_8;
    target->spill_align = sc_gen_x86_64_spill_align_8;
    target->cost_move = sc_gen_x86_64_cost_move;
    target->cost_spill = sc_gen_x86_64_cost_spill;
    target->cost_reload = sc_gen_x86_64_cost_reload;
    target->cost_call_clobber = sc_gen_x86_64_cost_call_clobber;
    target->asm_intel = sc_gen_x86_64_asm_intel;
    target->asm_text = sc_gen_x86_64_asm_text;
    target->asm_globl = sc_gen_x86_64_asm_globl;
    target->asm_local = sc_gen_x86_64_asm_local;
    target->asm_align = sc_gen_x86_64_asm_align;
    target->asm_comment = sc_gen_x86_64_asm_comment;

    if (!sc_target_validate(target)) {
        /* Never in a correct build: the generator refuses to emit a
         * violating description. No diagnostic site exists at this
         * layer (no source location is involved); the failure is a
         * build integrity error surfaced as a status. */
        return SC_ERROR;
    }
    sc_target_current = target;
    return SC_OK;
}

const SC_TargetDesc *sc_target_active(void)
{
    return sc_target_current;
}

/* --- description identity and resources ---------------------------- */

SC_String sc_target_name(const SC_TargetDesc *target)
{
    return sc_target_string(target->name);
}

uint32_t sc_target_fingerprint(const SC_TargetDesc *target)
{
    return target->fingerprint;
}

uint16_t sc_target_resource_count(const SC_TargetDesc *target)
{
    return target->resource_count;
}

const char *sc_target_resource_name(const SC_TargetDesc *target,
                                    SC_ResourceId id)
{
    if (!sc_target_resource_ok(target, id)) {
        return NULL;
    }
    return sc_target_row(target, id)->name;
}

uint16_t sc_target_resource_width(const SC_TargetDesc *target,
                                  SC_ResourceId id)
{
    if (!sc_target_resource_ok(target, id)) {
        return 0u;
    }
    return sc_target_row(target, id)->bit_width;
}

SC_FamilyId sc_target_resource_family(const SC_TargetDesc *target,
                                      SC_ResourceId id)
{
    if (!sc_target_resource_ok(target, id)) {
        return 0u;
    }
    return sc_target_row(target, id)->family;
}

SC_ResourceId sc_target_family_view(const SC_TargetDesc *target,
                                    SC_FamilyId family)
{
    if (family == 0u || family > target->resource_count) {
        return SC_RESOURCE_INVALID;
    }
    if (target->resources[(size_t)family - 1u].family != family) {
        return SC_RESOURCE_INVALID;
    }
    return (SC_ResourceId)family;
}

uint32_t sc_target_resource_abi_flags(const SC_TargetDesc *target,
                                      SC_ResourceId id)
{
    if (!sc_target_resource_ok(target, id)) {
        return 0u;
    }
    return sc_target_row(target, id)->abi_flags;
}

bool sc_target_resources_conflict(const SC_TargetDesc *target,
                                  SC_ResourceId a, SC_ResourceId b)
{
    const SC_GenResource *row_a;
    const SC_GenResource *row_b;

    /* Invalid ids conflict with everything (conservative). */
    if (!sc_target_resource_ok(target, a) ||
        !sc_target_resource_ok(target, b)) {
        return true;
    }
    row_a = sc_target_row(target, a);
    row_b = sc_target_row(target, b);
    if (row_a->family != row_b->family) {
        return false;
    }
    /* Same family and overlapping bit ranges (design 5.5.4). A
     * resource conflicts with itself: its range overlaps itself. */
    return (uint32_t)row_a->bit_offset <
               (uint32_t)row_b->bit_offset +
                   (uint32_t)row_b->bit_width &&
           (uint32_t)row_b->bit_offset <
               (uint32_t)row_a->bit_offset +
                   (uint32_t)row_a->bit_width;
}

SC_String sc_target_resource_spelling(const SC_TargetDesc *target,
                                      SC_ResourceId id,
                                      uint8_t width_bytes)
{
    const SC_GenResource *row;
    uint16_t bits_wanted;
    uint16_t i;

    if (!sc_target_resource_ok(target, id)) {
        return sc_target_string(NULL);
    }
    row = sc_target_row(target, id);
    bits_wanted = (uint16_t)((uint16_t)width_bytes * 8u);
    if (row->bit_width == bits_wanted) {
        return sc_target_string(row->name);
    }
    /* The alias table is the resource rows themselves: scan the
     * family for the view of the requested width. */
    for (i = 0u; i < target->resource_count; ++i) {
        const SC_GenResource *other = &target->resources[i];

        if (other->family == row->family &&
            other->bit_offset == 0u &&
            other->bit_width == bits_wanted) {
            return sc_target_string(other->name);
        }
    }
    /* No view of the requested width exists in the family: the
     * empty string, never the row's own name. A silent fallback
     * to the own name would defeat the writer's empty name
     * SC_CORRUPT_DATA check (src/assembly.c renders both REGISTER
     * operands and memory address registers through this accessor
     * and rejects an empty spelling); a wrong width spelling
     * under a size prefix would misassemble (W5-R3 MINOR-8).
     * Callers that cannot rule the width out treat the empty
     * result as corrupt data. */
    return sc_target_string(NULL);
}

SC_ResourceId sc_target_family_view_width(const SC_TargetDesc *target,
                                          SC_FamilyId family,
                                          uint8_t width_bytes)
{
    uint16_t bits_wanted;
    uint16_t i;

    if (family == 0u || family > target->resource_count) {
        return SC_RESOURCE_INVALID;
    }
    bits_wanted = (uint16_t)((uint16_t)width_bytes * 8u);
    /* Linear scan of the family's views; the offset test keeps the
     * high byte views out of this lookup (they are reached only by
     * explicit ids in generated rules). */
    for (i = 0u; i < target->resource_count; ++i) {
        const SC_GenResource *row = &target->resources[i];

        if (row->family == family && row->bit_offset == 0u &&
            row->bit_width == bits_wanted) {
            return row->id;
        }
    }
    return SC_RESOURCE_INVALID;
}

/* --- classes -------------------------------------------------------- */

uint16_t sc_target_class_count(const SC_TargetDesc *target)
{
    return target->class_count;
}

const SC_RegClass *sc_target_class(const SC_TargetDesc *target,
                                   uint32_t class_id)
{
    if (class_id >= (uint32_t)target->class_count) {
        return NULL;
    }
    return &target->classes[class_id];
}

/*
 * True when the resource is a member of the class. Internal helper:
 * the public enumeration protocol is sc_target_class_next_member.
 */
static bool sc_target_class_member_has(const SC_TargetDesc *target,
                                       uint32_t class_id,
                                       SC_ResourceId id)
{
    const SC_GenResource *row;
    uint8_t c;

    if (class_id >= (uint32_t)target->class_count ||
        !sc_target_resource_ok(target, id)) {
        return false;
    }
    row = sc_target_row(target, id);
    for (c = 0u; c < row->class_count; ++c) {
        if ((uint32_t)row->class_ids[c] == class_id) {
            return true;
        }
    }
    return false;
}

SC_ResourceId sc_target_class_next_member(const SC_TargetDesc *target,
                                          uint32_t class_id,
                                          uint16_t *cursor)
{
    uint16_t index;

    if (cursor == NULL || class_id >= (uint32_t)target->class_count) {
        return SC_RESOURCE_INVALID;
    }
    index = *cursor;
    while (index < target->resource_count) {
        SC_ResourceId id = target->resources[index].id;

        ++index;
        if (sc_target_class_member_has(target, class_id, id)) {
            *cursor = index;
            return id;
        }
    }
    *cursor = index;
    return SC_RESOURCE_INVALID;
}

uint32_t sc_target_class_for_width(const SC_TargetDesc *target,
                                   uint8_t width_bytes)
{
    uint16_t bits = (uint16_t)((uint16_t)width_bytes * 8u);
    uint32_t class_id;

    /* The description defines which class serves a width: the class
     * whose members include a view of that width. The first match
     * wins; the M5 profile has exactly one class per width. */
    for (class_id = 0u; class_id < (uint32_t)target->class_count;
         ++class_id) {
        uint16_t i;

        for (i = 0u; i < target->resource_count; ++i) {
            const SC_GenResource *row = &target->resources[i];

            if (row->bit_width == bits &&
                sc_target_class_member_has(target, class_id, row->id)) {
                return class_id;
            }
        }
    }
    return UINT32_MAX;
}

/* --- spill metadata, costs, frame ----------------------------------- */

uint8_t sc_target_spill_size(const SC_TargetDesc *target,
                             uint8_t width_bytes)
{
    /* The M5 profile defines one slot geometry; a width that does
     * not fit a slot is unsupported. */
    if (width_bytes == 0u || width_bytes > target->spill_size) {
        return 0u;
    }
    return (uint8_t)target->spill_size;
}

uint8_t sc_target_spill_alignment(const SC_TargetDesc *target,
                                  uint8_t width_bytes)
{
    if (width_bytes == 0u || width_bytes > target->spill_size) {
        return 0u;
    }
    return (uint8_t)target->spill_align;
}

uint32_t sc_target_cost_move(const SC_TargetDesc *target)
{
    return target->cost_move;
}

uint32_t sc_target_cost_spill(const SC_TargetDesc *target)
{
    return target->cost_spill;
}

uint32_t sc_target_cost_reload(const SC_TargetDesc *target)
{
    return target->cost_reload;
}

uint32_t sc_target_cost_call_clobber(const SC_TargetDesc *target)
{
    return target->cost_call_clobber;
}

SC_ResourceId sc_target_frame_base(const SC_TargetDesc *target)
{
    return target->frame_base;
}

SC_ResourceId sc_target_stack_pointer(const SC_TargetDesc *target)
{
    return target->stack_pointer;
}

SC_ResourceId sc_target_argument_resource(const SC_TargetDesc *target,
                                          uint8_t width_bytes,
                                          uint16_t position)
{
    int index = sc_target_width_index(width_bytes);

    if (index < 0 || position >= 6u) {
        return SC_RESOURCE_INVALID;
    }
    return target->argseq[index][(size_t)position];
}

SC_ResourceId sc_target_return_resource(const SC_TargetDesc *target,
                                        uint8_t width_bytes)
{
    int index = sc_target_width_index(width_bytes);

    if (index < 0) {
        return SC_RESOURCE_INVALID;
    }
    return target->retseq[index];
}

/* --- selector rules -------------------------------------------------- */

uint16_t sc_target_rule_count(const SC_TargetDesc *target)
{
    return target->rule_count;
}

const SC_SelectorRule *sc_target_rule(const SC_TargetDesc *target,
                                      SC_RuleId id)
{
    if (id >= target->rule_count) {
        return NULL;
    }
    return &target->rules[id];
}

SC_ImmRange sc_target_opcode_imm_range(const SC_TargetDesc *target,
                                       SC_TargetOpcode opcode,
                                       uint8_t slot)
{
    int index = sc_target_opcode_index(target, opcode);

    if (index < 0 || !sc_target_slot_ok(slot)) {
        return SC_IMM_RANGE_NONE;
    }
    return (SC_ImmRange)sc_target_constraint(target->imm_ranges, index,
                                             slot);
}

bool sc_target_opcode_accepts_register(const SC_TargetDesc *target,
                                       SC_TargetOpcode opcode,
                                       uint8_t slot,
                                       uint8_t width_bytes)
{
    int index = sc_target_opcode_index(target, opcode);
    int bit = sc_target_width_bit(width_bytes);

    if (index < 0 || !sc_target_slot_ok(slot) || bit < 0) {
        return false;
    }
    return (sc_target_constraint(target->accepts_register, index,
                                 slot) &
            (uint8_t)(1u << bit)) != 0u;
}

bool sc_target_opcode_accepts_memory(const SC_TargetDesc *target,
                                     SC_TargetOpcode opcode,
                                     uint8_t slot)
{
    int index = sc_target_opcode_index(target, opcode);

    if (index < 0 || !sc_target_slot_ok(slot)) {
        return false;
    }
    return sc_target_constraint(target->accepts_memory, index, slot) !=
           0u;
}

bool sc_target_opcode_accepts_immediate(const SC_TargetDesc *target,
                                        SC_TargetOpcode opcode,
                                        uint8_t slot)
{
    int index = sc_target_opcode_index(target, opcode);

    if (index < 0 || !sc_target_slot_ok(slot)) {
        return false;
    }
    return sc_target_constraint(target->accepts_immediate, index,
                                slot) != 0u;
}

SC_String sc_target_opcode_mnemonic(const SC_TargetDesc *target,
                                    SC_TargetOpcode opcode)
{
    int index = sc_target_opcode_index(target, opcode);

    if (index < 0) {
        return sc_target_string(NULL);
    }
    return sc_target_string(target->mnemonics[index]);
}

bool sc_target_mnemonic_takes_condition(const SC_TargetDesc *target,
                                        SC_TargetOpcode opcode)
{
    int index = sc_target_opcode_index(target, opcode);

    if (index < 0) {
        return false;
    }
    return target->mnemonic_condition[index] != 0u;
}

uint16_t sc_target_condition_count(const SC_TargetDesc *target)
{
    return target->condition_count;
}

SC_String sc_target_condition_name(const SC_TargetDesc *target,
                                   uint8_t condition)
{
    if (condition >= target->condition_count) {
        return sc_target_string(NULL);
    }
    return sc_target_string(target->conditions[condition]);
}

/* --- assembly syntax profile ----------------------------------------- */

SC_String sc_target_asm_intel_syntax_directive(const SC_TargetDesc *t)
{
    return sc_target_string(t->asm_intel);
}

SC_String sc_target_asm_text_directive(const SC_TargetDesc *t)
{
    return sc_target_string(t->asm_text);
}

SC_String sc_target_asm_globl_directive(const SC_TargetDesc *t)
{
    return sc_target_string(t->asm_globl);
}

SC_String sc_target_asm_local_directive(const SC_TargetDesc *t)
{
    return sc_target_string(t->asm_local);
}

SC_String sc_target_asm_align_directive(const SC_TargetDesc *t)
{
    return sc_target_string(t->asm_align);
}

SC_String sc_target_asm_comment_prefix(const SC_TargetDesc *t)
{
    return sc_target_string(t->asm_comment);
}
