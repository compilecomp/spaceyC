#ifndef SPACEYC_INSTRUCTION_EFFECTS_H
#define SPACEYC_INSTRUCTION_EFFECTS_H

#include "scstd/base.h"
#include "instruction.h"
#include "target.h"

/*
 * Instruction effect summaries (design sections 5.2, 9.2; the
 * audited decoder shared by all passes).
 *
 * Every supported opcode and operand form has one effect
 * description generated from the machine readable definitions
 * (targets/x86_64/instructions.def and effects.def). Static facts
 * are compiled into the generated tables; the functions here are
 * the small audited decoder that computes the effect summary of a
 * CONCRETE instruction record: operand dependent resources (which
 * exact register views a record reads and writes given its
 * operand slots) are resolved here, once, and shared by every
 * later consumer (the selector's legality checks in M5, DCE and
 * peephole passes in later milestones).
 *
 * The initial x86-64 effect model tracks the 16 GPR families with
 * 64 bit live masks, the arithmetic flags CF PF AF ZF SF OF, and
 * memory read/write behavior (design 8.1). XMM state is not
 * tracked: any instruction touching XMM state is reported as an
 * opaque barrier through sc_effect_is_barrier. The decoder itself
 * is target described: resource and flag universes come from the
 * active description; the decoder never assumes sixteen GPRs or
 * x86 flag names (design 5.2 "the generic DCE implementation MUST
 * NOT assume...").
 *
 * Unknown opcodes are opaque: all tracked state used, no inferred
 * definitions (design 5.2, 8.2 rule 8).
 */

/* Flag bits in the tracked flag universe (the order is the
 * description's flag table order; the decoder maps concrete
 * instructions onto these bits through generated per opcode flag
 * masks). */
#define SC_FLAG_CF ((uint32_t)1u << 0)
#define SC_FLAG_PF ((uint32_t)1u << 1)
#define SC_FLAG_AF ((uint32_t)1u << 2)
#define SC_FLAG_ZF ((uint32_t)1u << 3)
#define SC_FLAG_SF ((uint32_t)1u << 4)
#define SC_FLAG_OF ((uint32_t)1u << 5)
#define SC_FLAG_ALL ((uint32_t)0x3fu)

/* Control flow kinds (design 5.2 effect metadata). */
typedef enum {
    SC_CTRL_NONE = 0,
    SC_CTRL_COND_BRANCH,
    SC_CTRL_BRANCH,
    SC_CTRL_RETURN
} SC_ControlKind;

/*
 * Resource universe access: the number of tracked register
 * families and the family id for a resource view (families are the
 * liveness atoms; a 64 bit mask per family expresses partial
 * register writes exactly, design 8.1).
 */
uint16_t sc_effect_family_count(const SC_TargetDesc *target);
SC_FamilyId sc_effect_resource_family(const SC_TargetDesc *target,
                                      SC_ResourceId id);
uint16_t sc_effect_family_width(const SC_TargetDesc *target,
                                SC_FamilyId family);

/*
 * One decoded effect summary for a concrete instruction record.
 * uses/defs are per family bit masks: bit i of family f covers
 * bits [16*i, 16*i+16) of the family's width (a full width view
 * sets every bit of its family's mask; a 32 bit write of a 64 bit
 * family sets all four 16 bit slices through zero extension,
 * design 5.2 register alias semantics). flags_read,
 * flags_defined, flags_clobbered follow the generated per opcode
 * masks. Memory behavior records read and/or write plus the access
 * width. may_trap is true for division (and any instruction the
 * description marks trapping). observable is true for volatile,
 * atomic, call, return, and system effects. deletable records the
 * description's DCE eligibility for the opcode (M5 consumers read
 * it; the DCE pass itself arrives with the optimizer milestones).
 */
typedef struct {
    uint64_t uses[4];      /* per family used bit ranges   */
    uint64_t defs[4];      /* per family defined bits      */
    uint32_t flags_read;
    uint32_t flags_defined;
    uint32_t flags_clobbered;
    uint16_t memory_width; /* bytes; 0 when no memory operand */
    uint8_t memory_flags;  /* SC_EFFECT_MEM_*                */
    uint8_t control;       /* SC_ControlKind                 */
    bool may_trap;
    bool observable;
    bool barrier;          /* opaque: all tracked state used */
    bool deletable;        /* description DCE eligibility    */
    bool writes_flags;
} SC_EffectSummary;

#define SC_EFFECT_MEM_READ  ((uint8_t)1u << 0)
#define SC_EFFECT_MEM_WRITE ((uint8_t)1u << 1)

/*
 * Decodes the concrete record against the active description's
 * generated tables. target must be the description the record's
 * spool was created with (the caller passes the same pointer;
 * fingerprint agreement is the spool's validation business).
 * Structural records (LABEL, FUNCTION_BEGIN/END, TOMBSTONE,
 * FRAME_SIZE_PATCH) decode to a zero summary with barrier false:
 * they have no machine effects. An unknown target opcode decodes
 * as a barrier (conservative, design 5.2).
 */
void sc_effect_decode(const SC_TargetDesc *target,
                      const SC_Instruction *record,
                      SC_EffectSummary *out);

/*
 * The full tracked universe live (used to seed conservative block
 * exits by later passes; provided here so generic consumers never
 * hardcode the universe size).
 */
void sc_effect_all_live(SC_EffectSummary *out);

#endif
