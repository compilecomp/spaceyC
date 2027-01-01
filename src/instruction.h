#ifndef SPACEYC_INSTRUCTION_H
#define SPACEYC_INSTRUCTION_H

#include "scstd/base.h"
#include "scstd/arena.h"

/*
 * Target instruction records, the per function instruction spool,
 * and the SC_Value expression result descriptor (design sections
 * 2.4, 5.1; milestone M5).
 *
 * The spool is the one canonical target instruction stream for one
 * function. It is a temporary file, never a whole function RAM
 * array (design sections 3.1, 5.1, and the section 15 prohibitions:
 * whole function instruction arrays are forbidden). Records are
 * fixed width so record index addressing is a checked multiply.
 * Optimizer passes (later milestones) rewrite records in place and
 * tombstone the dead ones; M5 only appends and reads.
 *
 * Layout obligations (design 5.1) are enforced by compile time
 * assertions in instruction.c: SC_Operand is 24 bytes with its
 * union at offset 8; SC_Instruction is 88 bytes with operands at
 * offset 16. No packed attributes anywhere: the record uses the
 * natural ABI layout. No raw C pointer is ever serialized: symbol
 * and label operands carry stable integer ids.
 *
 * Storage and ownership: the spool owns one temporary file created
 * in the caller provided directory with a recognizable prefix; it
 * is unlinked on every destroy path (success and failure), per the
 * design section 4.9 transactional output rules. The module owns
 * no heap; workspace comes from a caller owned scratch arena and
 * OS file descriptors through scstd file wrappers (no stdio).
 *
 * Singleton discipline: any number of spools may be live (a test
 * process can hold one per function under construction), but the
 * compiler driver creates at most one at a time and reuses the
 * arena across functions.
 */

/* ---------------------------------------------------------------- */
/* Opcode space                                                      */
/* ---------------------------------------------------------------- */

/*
 * Opcode ids 0..255 are structural spool records, identical for
 * every target and defined by the spool format version. Ids 256
 * and above are target opcodes whose meaning is defined by the
 * target description recorded in the spool header (design 5.1).
 * The constants below are the only target independent opcode
 * values generic code may test for.
 */
typedef enum {
    SC_OP_STRUCTURAL_FIRST = 0,
    SC_OP_TOMBSTONE = 1,        /* removed record; writer skips */
    SC_OP_LABEL = 2,            /* label_id names a local label */
    SC_OP_FUNCTION_BEGIN = 3,   /* spool delimiters */
    SC_OP_FUNCTION_END = 4,
    SC_OP_FRAME_SIZE_PATCH = 5, /* prologue frame size placeholder, M6 */
    SC_OP_STRUCTURAL_LAST = 5
} SC_StructuralOpcode;

#define SC_OP_TARGET_FIRST ((uint16_t)256u)

/* ---------------------------------------------------------------- */
/* Operands (design 5.1)                                             */
/* ---------------------------------------------------------------- */

typedef enum {
    SC_OPERAND_NONE = 0,
    SC_OPERAND_REGISTER,
    SC_OPERAND_IMMEDIATE,
    SC_OPERAND_MEMORY,
    SC_OPERAND_LABEL,
    SC_OPERAND_SYMBOL
} SC_OperandKind;

/*
 * Memory operand flags. RIP relative addressing is explicit: when
 * SC_OPERAND_MEM_RIP is set the displacement is the symbolic addend
 * and base/index/scale are ignored by the writer.
 *
 * Spool format invariants, enforced by sc_spool_append and
 * sc_spool_rewrite (format sanity rules, not architecture facts;
 * the M5 emitter produces only base only and RIP relative forms):
 * a nonzero value.memory.symbol_id requires SC_OPERAND_MEM_RIP (the
 * writer renders relocations only in the RIP form, so a symbol in
 * any other memory operand would be silently dropped); an index
 * requires a base; a scale requires an index (the writer has no
 * rendering for the dangling combinations).
 */
#define SC_OPERAND_MEM_RIP  ((uint8_t)1u << 0)

/*
 * One operand. reg/base/index hold target resource ids from
 * src/target.h, never architecture names. width is the access
 * width in bytes (1, 2, 4, or 8 for the initial scalar subset);
 * for SC_OPERAND_REGISTER it is the register view width consumed
 * by the instruction. scale is 0 (absent), 1, 2, 4, or 8 (a scale
 * requires an index, and an index requires a base; see the memory
 * flag comment). IMMEDIATE values must be representable at width:
 * the stored 64 bit pattern is the width's bit pattern zero
 * extended or sign extended. The union is keyed by kind:
 * immediate, memory (displacement plus symbol relocation), label
 * id, or symbol id.
 */
typedef struct {
    uint8_t kind;
    uint8_t width;
    uint8_t reg;
    uint8_t scale;
    uint8_t base;
    uint8_t index;
    uint8_t segment; /* 0 in M5; no segment overrides are emitted */
    uint8_t flags;
    union {
        uint64_t immediate;
        struct {
            int64_t displacement;
            uint32_t symbol_id;
            uint32_t relocation_kind;
        } memory;
        uint32_t label_id;
        uint32_t symbol_id;
    } value;
} SC_Operand;

/* ---------------------------------------------------------------- */
/* Instruction record (design 5.1)                                   */
/* ---------------------------------------------------------------- */

/*
 * One serialized instruction record. operand_count is 0..3. label_id
 * is nonzero only for SC_OP_LABEL (the label this record defines)
 * and branch records (the label they target); aux carries per opcode
 * metadata generated tables define (for example the condition code
 * of a conditional branch). flags and reserved are zero in M5 and
 * exist so later format versions do not change the record size.
 */
typedef struct {
    uint16_t opcode;
    uint8_t operand_count;
    uint8_t flags;
    uint32_t aux;
    uint32_t label_id;
    uint32_t reserved;
    SC_Operand operands[3];
} SC_Instruction;

/* Layout assertions (design 5.1; defined in instruction.c). */
static_assert(offsetof(SC_Operand, value) == 8,
              "SC_Operand union offset changed");
static_assert(sizeof(SC_Operand) == 24, "SC_Operand layout changed");
static_assert(offsetof(SC_Instruction, operands) == 16,
              "SC_Instruction operand offset changed");
static_assert(sizeof(SC_Instruction) == 88,
              "SC_Instruction layout changed");

/* ---------------------------------------------------------------- */
/* SC_Value: live expression value descriptor (design 2.4)           */
/* ---------------------------------------------------------------- */

typedef enum {
    SC_LOC_IMMEDIATE = 0, /* value folded; u.imm holds the bits   */
    SC_LOC_REGISTER,      /* location is a target resource view   */
    SC_LOC_STACK,         /* spilled; location is a spill slot id */
    SC_LOC_MEMORY         /* addressable object; u.mem            */
} SC_LocationKind;

/* Value flags. */
#define SC_VALUE_LVALUE     ((uint8_t)1u << 0) /* designates an   */
        /* object (load or store through it); otherwise a prvalue */
#define SC_VALUE_UNSIGNED   ((uint8_t)1u << 1) /* folded value is */
        /* unsigned; selects printing and comparison behavior     */

#define SC_ESCAPE_NODE_NONE UINT32_MAX

/*
 * The compact result of one expression reduction (design 2.4). It
 * identifies the current location and type of one live value. It
 * is consumed by the parent operator and then reused; it retains
 * no child expression pointers. escape_value_node and object_node
 * carry temporary pointer provenance and known object identity for
 * the escape analysis milestones; they are SC_ESCAPE_NODE_NONE
 * whenever inapplicable (all of M5).
 *
 * u is keyed by kind: IMMEDIATE and REGISTER carry the value bits
 * or the resource id in u.scalar; STACK carries the spill slot id
 * in u.slot; MEMORY carries the object address operand in u.mem
 * (the load or store is emitted only when the surrounding
 * operation requires it, design 2.4).
 */
typedef struct {
    uint32_t type_id;
    int32_t location;   /* resource id or spill slot id; -1 unused */
    uint32_t escape_value_node;
    uint32_t object_node;
    uint8_t kind;       /* SC_LocationKind */
    uint8_t flags;
    uint16_t reserved;
    union {
        uint64_t scalar; /* immediate bits or register resource id */
        uint32_t slot;   /* spill slot id (SC_LOC_STACK)           */
        SC_Operand mem;  /* object address (SC_LOC_MEMORY)         */
    } u;
} SC_Value;

/* ---------------------------------------------------------------- */
/* Spool header                                                      */
/* ---------------------------------------------------------------- */

/*
 * Fixed spool header, validated before every read or optimization
 * pass (design 5.1). format_version guards the record size and
 * header layout; target_fingerprint identifies the target
 * description generation that assigned the target opcode ids.
 */
#define SC_SPOOL_FORMAT_VERSION ((uint32_t)1u)

typedef struct {
    uint32_t format_version;
    uint32_t record_size;
    uint32_t target_fingerprint;
    uint32_t reserved;
    uint64_t function_identity;
    uint64_t record_count;
} SC_SpoolHeader;

/* ---------------------------------------------------------------- */
/* Spool stream                                                      */
/* ---------------------------------------------------------------- */

typedef struct SC_Spool SC_Spool;

/*
 * Creates a spool for one function in temp_dir (an existing
 * directory; the -o publication rules never apply to the spool).
 * function_name and function_identity label the spool header and
 * the rendered label prefix (.Lsc_<name>_<label>, design 3.7);
 * identity is a caller assigned stable id (0 is permitted for
 * tests). target_fingerprint comes from the active target
 * description. scratch is borrowed and must outlive the spool;
 * path formatting and I/O buffers live there (design 4.4 arena
 * roles: one workspace per phase, reused across functions by the
 * driver). Returns SC_OK and *out_spool, or a status: SC_IO_ERROR
 * when the temporary file cannot be created, SC_OUT_OF_MEMORY when
 * scratch growth fails, SC_INVALID_ARGUMENT on NULL outputs or an
 * empty name.
 */
SC_Status sc_spool_create(SC_Spool **out_spool, SC_String temp_dir,
                          SC_String function_name,
                          uint64_t function_identity,
                          uint32_t target_fingerprint,
                          SC_Arena *scratch);

/*
 * Appends one record after validating it: opcode in range,
 * operand_count at most 3, register operands carry resource ids
 * the target description knows (caller supplies the description
 * through sc_spool_set_target before the first append), label
 * operands reference labels allocated by this spool, memory
 * displacements fit int64. Operand format invariants: immediates
 * are representable at the operand width (zero or sign extended
 * bit patterns), memory operands carry a symbol relocation only
 * in the RIP relative form, an index requires a base, and a scale
 * requires an index. The record is copied. Structural
 * records are appended through the same call. SC_OK, or
 * SC_INVALID_ARGUMENT / SC_IO_ERROR / SC_OUT_OF_MEMORY.
 */
SC_Status sc_spool_append(SC_Spool *spool, const SC_Instruction *record);

/*
 * Reads one record by index. index must be below the record count;
 * reading validates the header first (design 5.1). SC_OK or
 * SC_INVALID_ARGUMENT / SC_IO_ERROR / SC_CORRUPT_DATA (checksum or
 * header mismatch).
 */
SC_Status sc_spool_read(SC_Spool *spool, uint64_t index,
                        SC_Instruction *out_record);

/* Overwrites one record in place (later optimizer passes). */
SC_Status sc_spool_rewrite(SC_Spool *spool, uint64_t index,
                           const SC_Instruction *record);

/* Current record count (the count in the kept header). */
uint64_t sc_spool_count(const SC_Spool *spool);

/*
 * Labels: monotonically increasing function local ids (design
 * 3.7). Branch instructions store label ids, not offsets. A label
 * must be defined exactly once by sc_spool_label_here; definition
 * and use validation runs in sc_spool_finalize.
 */
uint32_t sc_spool_new_label(SC_Spool *spool);
SC_Status sc_spool_label_here(SC_Spool *spool, uint32_t label_id);

/*
 * Verifies every referenced label is defined exactly once
 * (undefined or duplicate labels fail with SC_CORRUPT_DATA) and
 * flushes all buffered writes. M5 emits no forward gotos, so every
 * branch target must be defined by finalize time.
 */
SC_Status sc_spool_finalize(SC_Spool *spool);

/*
 * True when sc_spool_finalize has succeeded on this spool (NULL is
 * false). Consumers that require the finalized stream, above all
 * the assembly writer (the on disk header count is authoritative
 * and label validation has run), check this instead of assuming
 * the sequencing (W5-R3 MINOR-5).
 */
bool sc_spool_finalized(const SC_Spool *spool);

/*
 * Spill slots (design 5.5.5): a per spool slot space of target
 * sized, target aligned slots. Slots are identified by a small
 * integer (SC_Value.location); the operand builder renders a slot
 * as a memory operand on the target described frame base resource
 * with a negative displacement. There is no slot count ceiling;
 * exhaustion of the scratch arena is SC_OUT_OF_MEMORY. A released
 * slot returns to the free structure and is reused for the next
 * size and alignment compatible request (M5.3 acceptance: slots
 * are safely reused). The operand builder rejects a slot that is
 * not live (released; SC_INVALID_ARGUMENT): its bytes may already
 * serve another value.
 *
 * slot_size and slot_alignment come from the target description
 * spill metadata for the resource width being spilled; the request
 * names the width in bytes (1, 2, 4, or 8 in the initial profile).
 */
SC_Status sc_spool_spill_slot_alloc(SC_Spool *spool, uint8_t width,
                                    uint32_t *out_slot);
void sc_spool_spill_slot_release(SC_Spool *spool, uint32_t slot);
SC_Status sc_spool_spill_slot_operand(const SC_Spool *spool,
                                      uint32_t slot, uint8_t width,
                                      SC_Operand *out_operand);
uint32_t sc_spool_spill_slot_peak(const SC_Spool *spool);
uint32_t sc_spool_spill_slots_allocated(const SC_Spool *spool);
uint32_t sc_spool_spill_slots_reused(const SC_Spool *spool);

/*
 * Releases the spool and unlinks its temporary file on every path.
 * A NULL spool is a no operation. The borrowed scratch arena is
 * not reset (the caller owns it).
 */
void sc_spool_destroy(SC_Spool *spool);

/*
 * Statistics counters for --stats (design 10.3): records appended,
 * reads, rewrites, bytes written, and the peak record count.
 */
uint64_t sc_spool_stat_appended(const SC_Spool *spool);
uint64_t sc_spool_stat_bytes_written(const SC_Spool *spool);

/*
 * Binds the target description used for record validation and
 * operand rendering (resource id checks, frame base, spill
 * metadata). Must be called before the first append; the
 * description pointer is borrowed for the spool lifetime.
 */
struct SC_TargetDesc;
SC_Status sc_spool_set_target(SC_Spool *spool,
                              const struct SC_TargetDesc *target);

#endif
