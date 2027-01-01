#ifndef SPACEYC_TARGET_X86_64_H
#define SPACEYC_TARGET_X86_64_H

/*
 * x86-64 System V target description: identity contract.
 *
 * This header fixes the STABLE IDENTITIES of the description:
 * target opcode ids, resource view ids, register class ids, and
 * condition code indices (design 5.5.2: identities are target
 * data; generic code reaches them only through src/target.h
 * accessors; the ids are visible here for the spool, the
 * selector, the effect decoder, the assembly writer, and the
 * tests). The DATA TABLES in target_x86_64.c are generated from
 * the definition files under targets/x86_64 by targets/gen_
 * target_tables.c (`make regen-targets`); CI fails when the
 * checked in generated files differ from regeneration
 * (scripts/verify_generated_targets.sh, design section 9.2).
 * The generator also emits the Lean metadata file and the human
 * readable table (targets/x86_64/tables.md) from the same
 * source, carrying the same fingerprint. The generated .c
 * static asserts its agreement with the identities pinned here,
 * so a definition file that drifts from this contract fails the
 * build rather than miscompiling.
 *
 * Resource model (design 5.2): one id per register VIEW. The 64
 * bit views are the family roots (family id == resource id);
 * partial width views record their family and their bit range
 * within the family. The 8 bit high byte views (AH, BH, CH, DH)
 * are defined so the alias model of design 5.2 is complete; no M5
 * selector rule references them.
 */

#include "scstd/base.h"
#include "target.h"

/* --- Target opcodes (ids >= 256; order is the .def order) -------- */

typedef enum {
    SC_OP_MOV = 256,   /* width per operand; sign/zero extension is */
    SC_OP_MOVSX,       /*   selected by distinct opcodes, not flags  */
    SC_OP_MOVZX,
    SC_OP_ADD,
    SC_OP_SUB,
    SC_OP_IMUL,        /* two and three operand forms               */
    SC_OP_IDIV,        /* one explicit operand; AX:DX implicit      */
    SC_OP_DIV,
    SC_OP_CQO,         /* sign extend RAX into RDX:RAX (w8 divide)  */
    SC_OP_CDQ,         /* sign extend EAX into EDX:EAX (w4 divide)  */
    SC_OP_AND,
    SC_OP_OR,
    SC_OP_XOR,
    SC_OP_NOT,
    SC_OP_NEG,
    SC_OP_SHL,
    SC_OP_SAR,
    SC_OP_SHR,
    SC_OP_CMP,
    SC_OP_TEST,
    SC_OP_SETCC,       /* condition code in aux                     */
    SC_OP_JCC,         /* condition code in aux; label operand      */
    SC_OP_JMP,         /* label operand                             */
    SC_OP_X86_64_LAST
} SC_X86_64Opcode;

/* --- Register class ids ------------------------------------------ */

typedef enum {
    SC_CLASS_X86_64_INT8 = 0,
    SC_CLASS_X86_64_INT16,
    SC_CLASS_X86_64_INT32,
    SC_CLASS_X86_64_INT64,
    SC_CLASS_X86_64_COUNT
} SC_X86_64ClassId;

/* --- Resource view ids ------------------------------------------- */

typedef enum {
    /* 64 bit views: the family roots, id == family id */
    SC_RES_RAX = 1, SC_RES_RCX, SC_RES_RDX, SC_RES_RBX,
    SC_RES_RSP, SC_RES_RBP, SC_RES_RSI, SC_RES_RDI,
    SC_RES_R8, SC_RES_R9, SC_RES_R10, SC_RES_R11,
    SC_RES_R12, SC_RES_R13, SC_RES_R14, SC_RES_R15,
    /* 8 bit low views (bits 0..7 of the family) */
    SC_RES_AL, SC_RES_CL, SC_RES_DL, SC_RES_BL,
    SC_RES_SIL, SC_RES_DIL, SC_RES_BPL, SC_RES_SPL,
    SC_RES_R8B, SC_RES_R9B, SC_RES_R10B, SC_RES_R11B,
    SC_RES_R12B, SC_RES_R13B, SC_RES_R14B, SC_RES_R15B,
    /* 8 bit high views (bits 8..15; AH model, design 5.2) */
    SC_RES_AH, SC_RES_CH, SC_RES_DH, SC_RES_BH,
    /* 16 bit views (bits 0..15) */
    SC_RES_AX, SC_RES_CX, SC_RES_DX, SC_RES_BX,
    SC_RES_SP, SC_RES_BP, SC_RES_SI, SC_RES_DI,
    SC_RES_R8W, SC_RES_R9W, SC_RES_R10W, SC_RES_R11W,
    SC_RES_R12W, SC_RES_R13W, SC_RES_R14W, SC_RES_R15W,
    /* 32 bit views (bits 0..31; writes zero extend to 64) */
    SC_RES_EAX, SC_RES_ECX, SC_RES_EDX, SC_RES_EBX,
    SC_RES_ESP, SC_RES_EBP, SC_RES_ESI, SC_RES_EDI,
    SC_RES_R8D, SC_RES_R9D, SC_RES_R10D, SC_RES_R11D,
    SC_RES_R12D, SC_RES_R13D, SC_RES_R14D, SC_RES_R15D,
    SC_RES_X86_64_COUNT,
    SC_RES_X86_64_FIRST = SC_RES_RAX
} SC_X86_64ResourceId;

/* --- Condition code indices (aux payload of SETCC/JCC) ----------- */

typedef enum {
    SC_COND_X86_64_E = 0,   /* equal                     (ZF=1)      */
    SC_COND_X86_64_NE,      /* not equal                              */
    SC_COND_X86_64_L,       /* less                (signed: SF!=OF)  */
    SC_COND_X86_64_LE,      /* less or equal                          */
    SC_COND_X86_64_G,       /* greater                                */
    SC_COND_X86_64_GE,      /* greater or equal                       */
    SC_COND_X86_64_B,       /* below              (unsigned: CF=1)   */
    SC_COND_X86_64_BE,      /* below or equal                         */
    SC_COND_X86_64_A,       /* above                                  */
    SC_COND_X86_64_AE,      /* above or equal                         */
    SC_COND_X86_64_COUNT
} SC_X86_64Condition;

/* --- Generated table schema (consumed by src/target.c) ----------- */

/*
 * One resource view row. Class membership: class_count entries of
 * class_ids are meaningful (class ids start at 0: SC_CLASS_X86_64_
 * INT8 is 0, so a terminator would be unrepresentable; the count
 * is the authority, not a sentinel).
 *
 * Per opcode/slot constraint cells (sc_gen_x86_64_accepts_register
 * / _memory / _immediate, indexed by (opcode - SC_OP_TARGET_FIRST)
 * * 3 + slot): bit i of accepts_register means the slot accepts a
 * register of class i (INT8 bit 0, INT16 bit 1, INT32 bit 2,
 * INT64 bit 3); accepts_memory and accepts_immediate are 0 or 1.
 */
typedef struct {
    const char *name;      /* printable view spelling               */
    uint16_t id;
    uint16_t family;
    uint16_t bit_offset;
    uint16_t bit_width;
    uint32_t abi_flags;    /* SC_TARGET_ABI_* from src/target.h      */
    uint8_t class_count;
    uint8_t class_ids[4];
} SC_GenResource;

/* Per opcode static effect data (the operand dependent decoder in
 * src/instruction_effects.c combines these with concrete operand
 * resources; design 9.2). flags_* use SC_FLAG_* bits. mem bits use
 * SC_EFFECT_MEM_READ/WRITE when the form implies a memory operand
 * in the given slot. */
typedef struct {
    uint16_t opcode;
    uint8_t operand_count;
    uint8_t control;        /* SC_ControlKind                        */
    uint32_t flags_read;
    uint32_t flags_defined;
    uint32_t flags_clobbered;
    uint8_t mem_flags;
    uint8_t mem_width;      /* 0: operand width                      */
    bool may_trap;
    bool observable;
    bool deletable;
    bool barrier;
    bool defines_family;    /* writes resolve to whole family        */
} SC_GenOpcodeEffect;

/* --- Generated tables (defined in target_x86_64.c) --------------- */

extern const SC_GenResource
    sc_gen_x86_64_resources[SC_RES_X86_64_COUNT - 1u];
extern const uint16_t sc_gen_x86_64_resource_count;
extern const SC_GenOpcodeEffect sc_gen_x86_64_opcode_effects[];
extern const uint16_t sc_gen_x86_64_opcode_effect_count;
extern const SC_SelectorRule sc_gen_x86_64_rules[];
extern const uint16_t sc_gen_x86_64_rule_count;
extern const char *const sc_gen_x86_64_class_names[SC_CLASS_X86_64_COUNT];
extern const char *const
    sc_gen_x86_64_conditions[SC_COND_X86_64_COUNT];
extern const uint32_t sc_gen_x86_64_fingerprint;
extern const char sc_gen_x86_64_name[];
extern const uint32_t sc_gen_x86_64_cost_move;
extern const uint32_t sc_gen_x86_64_cost_spill;
extern const uint32_t sc_gen_x86_64_cost_reload;
extern const uint32_t sc_gen_x86_64_cost_call_clobber;

/* Immediate encodability of one opcode/slot (constraints.def). */
extern const uint8_t sc_gen_x86_64_accepts_register[]; /* per opcode/slot */
extern const uint8_t sc_gen_x86_64_accepts_memory[];
extern const uint8_t sc_gen_x86_64_accepts_immediate[];

/* Argument and return sequences (abi_sysv.def; widths in bytes). */
extern const uint16_t sc_gen_x86_64_argseq64[6];  /* INTEGER class */
extern const uint16_t sc_gen_x86_64_argseq32[6];
extern const uint16_t sc_gen_x86_64_argseq16[6];
extern const uint16_t sc_gen_x86_64_argseq8[6];
extern const uint16_t sc_gen_x86_64_ret64;
extern const uint16_t sc_gen_x86_64_ret32;
extern const uint16_t sc_gen_x86_64_ret16;
extern const uint16_t sc_gen_x86_64_ret8;
extern const uint16_t sc_gen_x86_64_frame_base;
extern const uint16_t sc_gen_x86_64_stack_pointer;
extern const uint16_t sc_gen_x86_64_spill_size_8;
extern const uint16_t sc_gen_x86_64_spill_align_8;

/* Writer metadata: mnemonic per opcode (indexed by opcode minus
 * SC_OP_TARGET_FIRST) and whether the mnemonic embeds the aux
 * condition suffix. */
extern const char *const sc_gen_x86_64_mnemonics[];
extern const uint8_t sc_gen_x86_64_mnemonic_condition[];

#endif
