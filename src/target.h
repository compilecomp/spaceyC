#ifndef SPACEYC_TARGET_H
#define SPACEYC_TARGET_H

#include "scstd/base.h"
#include "instruction.h"

/*
 * Target description schema and access (design sections 1.2, 5.5,
 * 9.2, 9.11; milestone M5.1).
 *
 * The selected target description is the sole authority for
 * register/resource identities and printable names, register
 * classes and membership, resource views/widths/aliases and their
 * overlapping bit ranges, legal instruction operand constraints,
 * implicit instruction resource uses, caller clobbered and callee
 * preserved resources, ABI argument and return resources, stack
 * pointer, frame pointer and reserved resource constraints, spill
 * size, alignment and reload rules, allocation cost weights, and
 * the online selector rule tables (design 5.5.2).
 *
 * GENERIC CODE MUST NOT contain architectural register names,
 * fixed candidate lists, fixed priorities, register count
 * assumptions, alias relationships, or ABI rules (design 5.5.1,
 * section 15 prohibitions). Every such fact is data reached
 * through this interface. The initial instantiation is the x86-64
 * System V description generated from the definition files under
 * targets/x86_64 by targets/gen_target_tables.c; the generator
 * also emits the Lean metadata file and a human readable table so the C tables, the
 * Lean definitions, and the review document come from one source
 * (design 9.2). CI regenerates and fails on any diff
 * (scripts/verify_generated_targets.sh).
 *
 * Resource model (design 5.2): a resource id names one VIEW of a
 * register family (for example one width of one general register
 * family on x86-64; the names live in the description). Every view
 * records its parent family id, its bit offset and width within
 * the family, its class memberships, and ABI role flags. Two
 * resources conflict when they share a parent family and their bit
 * ranges intersect (design 5.5.4). Families are resources too (the
 * full width view), so a family wide view conflicts with every
 * partial view of that family.
 *
 * Storage: the generated tables are const static data compiled into
 * the compiler binary (target_x86_64.c, generated). This module
 * adds no dynamic storage at all; SC_TargetDesc is a read only view
 * over the generated tables plus the target fingerprint. The
 * description is process wide: sc_target_active() returns it after
 * sc_target_activate() selects the built in description (the
 * description schema is versioned; a future disk description loader
 * is outside M5 and would flow through the same accessors).
 */

typedef struct SC_TargetDesc SC_TargetDesc;

/* Resource ids and family ids are stable small integers within one
 * description generation. 0 is never a valid resource id. */
typedef uint16_t SC_ResourceId;
typedef uint16_t SC_FamilyId;
#define SC_RESOURCE_INVALID ((SC_ResourceId)0)

/* ABI role bits recorded per resource view (design 5.5.2). */
#define SC_TARGET_ABI_STACK_POINTER   ((uint32_t)1u << 0)
#define SC_TARGET_ABI_FRAME_POINTER   ((uint32_t)1u << 1)
#define SC_TARGET_ABI_RESERVED        ((uint32_t)1u << 2) /* never allocated  */
#define SC_TARGET_ABI_CALLER_CLOBBER  ((uint32_t)1u << 3) /* call clobbered   */
#define SC_TARGET_ABI_CALLEE_PRESERVE ((uint32_t)1u << 4) /* must be restored */
#define SC_TARGET_ABI_ARGUMENT        ((uint32_t)1u << 5) /* arg sequence pos */
#define SC_TARGET_ABI_RETURN          ((uint32_t)1u << 6) /* return resource  */

/*
 * One register class (design 5.5.2). Classes are enumerated by the
 * description; membership is stored on the resource records (one
 * authoritative copy), and class members are enumerated by a scan
 * over resources. This is the deliberate O(R) time for space trade
 * of design 5.5.7.
 */
typedef struct {
    const char *name;
    uint32_t id;
} SC_RegClass;

/* Rule and opcode identity widths (design 5.6.2: rule identity and
 * version are part of the rule record; design 9.2: one generated
 * source of truth). */
typedef uint16_t SC_RuleId;
typedef uint16_t SC_TargetOpcode;

/*
 * Selector rule structure classes. These classify the OPERAND TYPE
 * requirement of a rule (integer of a width, boolean, pointer);
 * they are schema vocabulary shared by the description and the
 * selector, not architecture facts.
 */
typedef enum {
    SC_RULE_TYPE_ANY_INT = 0,
    SC_RULE_TYPE_INT1,
    SC_RULE_TYPE_INT8,
    SC_RULE_TYPE_INT16,
    SC_RULE_TYPE_INT32,
    SC_RULE_TYPE_INT64,
    SC_RULE_TYPE_BOOL,
    SC_RULE_TYPE_PTR
} SC_RuleTypeClass;

/*
 * Accepted operand locations for one rule operand slot (design
 * 5.6.2 "accepted operand locations and encodings").
 */
#define SC_RULE_LOC_REGISTER ((uint8_t)1u << 0)
#define SC_RULE_LOC_MEMORY   ((uint8_t)1u << 1)
#define SC_RULE_LOC_IMMED    ((uint8_t)1u << 2)

/*
 * Source semantic operations the selector rules implement (design
 * 5.6.2 "source operator or semantic operation"). This vocabulary
 * is target independent; each target's rules bind the subset it
 * implements. M5 binds the integer set; control flow glue
 * (branches for short circuit operators) is driven by the
 * expression engine through the branch rule kind below.
 */
typedef enum {
    SC_SEMOP_MOVE = 0,
    SC_SEMOP_LOAD,          /* memory to register, zero/sign chosen */
    SC_SEMOP_STORE,         /* register to memory                    */
    SC_SEMOP_ADD,
    SC_SEMOP_SUB,
    SC_SEMOP_MUL,
    SC_SEMOP_DIV,           /* signed or unsigned per operand flag   */
    SC_SEMOP_MOD,
    SC_SEMOP_AND,
    SC_SEMOP_OR,
    SC_SEMOP_XOR,
    SC_SEMOP_NOT,
    SC_SEMOP_NEG,
    SC_SEMOP_SHL,
    SC_SEMOP_SHR,           /* unsigned right shift                  */
    SC_SEMOP_SAR,           /* signed right shift                    */
    SC_SEMOP_CMP_LT,
    SC_SEMOP_CMP_GT,
    SC_SEMOP_CMP_LE,
    SC_SEMOP_CMP_GE,
    SC_SEMOP_CMP_EQ,
    SC_SEMOP_CMP_NE,
    SC_SEMOP_BRANCH,        /* conditional branch on a comparison    */
    SC_SEMOP_JUMP,          /* unconditional                         */
    SC_SEMOP_COUNT
} SC_SemanticOp;

/*
 * Instruction emission recipes (design 5.6.2). A selected rule
 * emits a fixed short sequence of instruction templates. Each
 * template names a target opcode and, for each of up to three
 * operand slots, where the concrete operand comes from:
 *
 *   SC_RECIPE_OPERAND_NONE     slot unused
 *   SC_RECIPE_OPERAND_A        the rule's first input descriptor
 *   SC_RECIPE_OPERAND_B        the rule's second input descriptor
 *   SC_RECIPE_OPERAND_RESULT   the result resource being bound
 *   SC_RECIPE_OPERAND_IMM      rule immediate (from descriptor)
 *   SC_RECIPE_OPERAND_MEM_A    memory operand of input A (loads)
 *   SC_RECIPE_OPERAND_MEM_R    memory operand of the result slot
 *                              (stores; A supplies the value)
 *   SC_RECIPE_OPERAND_LABEL    the caller supplied label id
 *
 * The selector instantiates templates with concrete SC_Operand
 * values; the recipe carries no per invocation state and no
 * candidate alternatives (design 5.6.1: no candidate instruction
 * sequences are retained; the best rule identity and cost are the
 * only selection state, design 5.6.3).
 */
typedef enum {
    SC_RECIPE_OPERAND_NONE = 0,
    SC_RECIPE_OPERAND_A,
    SC_RECIPE_OPERAND_B,
    SC_RECIPE_OPERAND_RESULT,
    SC_RECIPE_OPERAND_RESULT_W1, /* the 1 byte view of the result's  */
    SC_RECIPE_OPERAND_RESULT_W2, /* family (SETcc style byte writes) */
    SC_RECIPE_OPERAND_RESULT_W4,
    SC_RECIPE_OPERAND_RESULT_W8,
    SC_RECIPE_OPERAND_IMM,
    SC_RECIPE_OPERAND_MEM_A,
    SC_RECIPE_OPERAND_MEM_R,
    SC_RECIPE_OPERAND_FIXED,   /* step operand_resources names the id */
    SC_RECIPE_OPERAND_LABEL
} SC_RecipeOperandSource;

#define SC_RECIPE_MAX_STEPS 4

typedef struct {
    SC_TargetOpcode opcode;
    uint8_t condition;          /* aux payload: condition code index
                                   from the target description, or 0 */
    uint8_t operand_count;
    uint8_t sources[3];         /* SC_RecipeOperandSource per slot  */
    uint8_t widths[3];          /* access widths per slot, bytes    */
    uint16_t operand_resources[3]; /* fixed resource ids; used when the
                                   slot source is SC_RECIPE_OPERAND_FIXED
                                   (the CL operand of a variable shift,
                                   the AX:DX pair of division) or the
                                   label slot of a branch */
} SC_RecipeStep;

/*
 * One selector rule. flags carry legality data the generic selector
 * checks: whether operand B may be an immediate, the immediate
 * range class (signed 32, unsigned 32, or full 64 materialized),
 * whether the rule writes the flags, and whether the operation
 * commutes (used only for evaluation order notes, never to reorder
 * operands, design 5.6.5).
 */
#define SC_RULE_FLAG_IMM_B      ((uint16_t)1u << 0)
#define SC_RULE_FLAG_IMM64      ((uint16_t)1u << 1) /* materialize  */
#define SC_RULE_FLAG_WRITES_FLAGS ((uint16_t)1u << 2)
#define SC_RULE_FLAG_COMMUTES   ((uint16_t)1u << 3)

typedef struct {
    SC_RuleId id;               /* stable within a description      */
    uint16_t version;
    SC_SemanticOp op;
    uint16_t flags;
    SC_RuleTypeClass result_type;
    SC_RuleTypeClass operand_a_type;
    SC_RuleTypeClass operand_b_type;
    uint8_t operand_a_locs;     /* SC_RULE_LOC_* mask               */
    uint8_t operand_b_locs;     /* SC_RULE_LOC_* mask               */
    uint8_t result_width;       /* bytes, 0 = operand width         */
    uint16_t result_resource;   /* 0 = allocator choice in class; a
                                   nonzero id constrains the result
                                   to one resource (division results
                                   arrive in the AX or DX families)  */
    uint8_t recipe_len;
    SC_RecipeStep recipe[SC_RECIPE_MAX_STEPS];
    uint32_t cost;              /* deterministic base cost          */
} SC_SelectorRule;

/*
 * Immediate range classes for legality checks (design 5.6.3 step
 * 3). The description defines the ranges; the generic selector
 * applies them.
 */
typedef enum {
    SC_IMM_RANGE_NONE = 0,
    SC_IMM_RANGE_S32,
    SC_IMM_RANGE_U32,
    SC_IMM_RANGE_U64
} SC_ImmRange;

/* ---------------------------------------------------------------- */
/* Description access                                                */
/* ---------------------------------------------------------------- */

/*
 * Selects the compiled in description and returns it. Only one
 * description may be active per process (the M5 profile builds
 * exactly one). Returns SC_ERROR when the built in description
 * fails its self validation (never in a correct build; tested by
 * unit tests that validate every table relation of design 9.11).
 */
SC_Status sc_target_activate(void);

/* The active description, or NULL before activation. */
const SC_TargetDesc *sc_target_active(void);

/* Human readable target triple/ABI identifier (borrowed string). */
SC_String sc_target_name(const SC_TargetDesc *target);

/*
 * Description identity (design 5.5.2, 18.4): a fingerprint over
 * resource identities, classes, aliases, constraints, ABI roles,
 * costs, rules, and effect tables. Recorded in spool headers and
 * future artifact identities; changes invalidate dependent cached
 * artifacts.
 */
uint32_t sc_target_fingerprint(const SC_TargetDesc *target);

/* Resources and classes. */
uint16_t sc_target_resource_count(const SC_TargetDesc *target);
const char *sc_target_resource_name(const SC_TargetDesc *target,
                                    SC_ResourceId id);
/* Bit width in bits of one view; 0 for an invalid id. */
uint16_t sc_target_resource_width(const SC_TargetDesc *target,
                                  SC_ResourceId id);
/* Family of a view; the family's own id for family views. */
SC_FamilyId sc_target_resource_family(const SC_TargetDesc *target,
                                      SC_ResourceId id);
SC_ResourceId sc_target_family_view(const SC_TargetDesc *target,
                                    SC_FamilyId family);
uint32_t sc_target_resource_abi_flags(const SC_TargetDesc *target,
                                      SC_ResourceId id);

/*
 * True when two resources cannot be simultaneously live (same
 * family, overlapping bit ranges, design 5.5.4). A resource
 * conflicts with itself. Invalid ids conflict with everything
 * (conservative).
 */
bool sc_target_resources_conflict(const SC_TargetDesc *target,
                                  SC_ResourceId a, SC_ResourceId b);

/*
 * The printable register spelling for a view at a given access
 * width (the description stores the alias names; the frame base
 * operand and the assembly writer use this, so no generic module
 * contains architecture spellings).
 */
SC_String sc_target_resource_spelling(const SC_TargetDesc *target,
                                      SC_ResourceId id,
                                      uint8_t width_bytes);

/*
 * Resolves the view of one register FAMILY at an access width (the
 * alias table of design 5.2: writing EAX touches bits 0..63 of
 * the RAX family). Returns SC_RESOURCE_INVALID when the family or
 * width is not described. The 8 bit high byte views are reached
 * only by explicit ids in generated rules, never by this lookup.
 */
SC_ResourceId sc_target_family_view_width(const SC_TargetDesc *target,
                                          SC_FamilyId family,
                                          uint8_t width_bytes);

uint16_t sc_target_class_count(const SC_TargetDesc *target);
const SC_RegClass *sc_target_class(const SC_TargetDesc *target,
                                   uint32_t class_id);

/*
 * Enumerates the members of a class in stable description order
 * without materializing a candidate array (design 5.5.3: no
 * candidate allocation; sequential scan). Returns the next member
 * after *cursor, or SC_RESOURCE_INVALID at the end. Initialize
 * *cursor to 0.
 */
SC_ResourceId sc_target_class_next_member(const SC_TargetDesc *target,
                                          uint32_t class_id,
                                          uint16_t *cursor);

/*
 * The single allocatable class for a given access width in the M5
 * profile (the description defines classes per width; the selector
 * asks which class an operand of width w uses). Returns a class id
 * or UINT32_MAX when the width is unsupported.
 */
uint32_t sc_target_class_for_width(const SC_TargetDesc *target,
                                   uint8_t width_bytes);

/* Spill metadata (design 5.5.2 spill rules). */
uint8_t sc_target_spill_size(const SC_TargetDesc *target,
                             uint8_t width_bytes);
uint8_t sc_target_spill_alignment(const SC_TargetDesc *target,
                                  uint8_t width_bytes);

/*
 * Cost weights (design 5.5.6, allocation_costs.def). Deterministic;
 * correctness independent; part of the description fingerprint.
 */
uint32_t sc_target_cost_move(const SC_TargetDesc *target);
uint32_t sc_target_cost_spill(const SC_TargetDesc *target);
uint32_t sc_target_cost_reload(const SC_TargetDesc *target);
uint32_t sc_target_cost_call_clobber(const SC_TargetDesc *target);

/* Frame base resource for spill slot operands (design 5.4); the
 * initial x86-64 description names its frame pointer here. */
SC_ResourceId sc_target_frame_base(const SC_TargetDesc *target);

/* The stack pointer resource (reserved; never allocated). */
SC_ResourceId sc_target_stack_pointer(const SC_TargetDesc *target);

/*
 * ABI argument and return sequences (design 5.5.2; the M5 profile
 * defines the INTEGER class sequence; consumption arrives with the
 * call milestones). position is 0 based; returns SC_RESOURCE_INVALID
 * past the end. return_width_bytes selects the return resource for
 * a result width (SC_RESOURCE_INVALID when unsupported).
 */
SC_ResourceId sc_target_argument_resource(const SC_TargetDesc *target,
                                          uint8_t width_bytes,
                                          uint16_t position);
SC_ResourceId sc_target_return_resource(const SC_TargetDesc *target,
                                        uint8_t width_bytes);

/* ---------------------------------------------------------------- */
/* Selector rules                                                    */
/* ---------------------------------------------------------------- */

uint16_t sc_target_rule_count(const SC_TargetDesc *target);
const SC_SelectorRule *sc_target_rule(const SC_TargetDesc *target,
                                      SC_RuleId id);

/*
 * Immediate range class for an operand slot of an opcode form
 * (constraints.def and instructions.def are one generated source,
 * design 9.2). slot is 0..2.
 */
SC_ImmRange sc_target_opcode_imm_range(const SC_TargetDesc *target,
                                       SC_TargetOpcode opcode,
                                       uint8_t slot);

/*
 * True when the opcode form accepts a register operand in the slot
 * from the class that serves width_bytes, a memory operand in the
 * slot, or an immediate in the slot (constraints encoded from the
 * description; the generic selector asks, never assumes).
 */
bool sc_target_opcode_accepts_register(const SC_TargetDesc *target,
                                       SC_TargetOpcode opcode,
                                       uint8_t slot,
                                       uint8_t width_bytes);
bool sc_target_opcode_accepts_memory(const SC_TargetDesc *target,
                                     SC_TargetOpcode opcode,
                                     uint8_t slot);
bool sc_target_opcode_accepts_immediate(const SC_TargetDesc *target,
                                        SC_TargetOpcode opcode,
                                        uint8_t slot);

/*
 * Opcode rendering metadata for the writer (design 5.3): the
 * mnemonic ("mov", "add", ...) and whether the mnemonic embeds the
 * condition suffix (setcc, jcc compose from the condition table).
 */
SC_String sc_target_opcode_mnemonic(const SC_TargetDesc *target,
                                    SC_TargetOpcode opcode);
bool sc_target_mnemonic_takes_condition(const SC_TargetDesc *target,
                                        SC_TargetOpcode opcode);

/* Condition code names for branch/compare rules (description data;
 * aux values index this table). Count and spellings are target
 * facts; the assembly writer renders them. */
uint16_t sc_target_condition_count(const SC_TargetDesc *target);
SC_String sc_target_condition_name(const SC_TargetDesc *target,
                                   uint8_t condition);

/* Assembly syntax profile (design 5.3): the writer asks the
 * description how directives and comments are spelled; the M5
 * x86-64 profile is GNU assembler Intel syntax. */
SC_String sc_target_asm_intel_syntax_directive(const SC_TargetDesc *t);
SC_String sc_target_asm_text_directive(const SC_TargetDesc *t);
SC_String sc_target_asm_globl_directive(const SC_TargetDesc *t);
SC_String sc_target_asm_local_directive(const SC_TargetDesc *t);
SC_String sc_target_asm_align_directive(const SC_TargetDesc *t);
SC_String sc_target_asm_comment_prefix(const SC_TargetDesc *t);

#endif
