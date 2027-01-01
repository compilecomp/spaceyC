#define _POSIX_C_SOURCE 200809L

#include "assembly.h"

#include "interner.h"

#include "scstd/memory.h"

#include <errno.h>
#include <stdckdint.h>
#include <stddef.h>
#include <stdint.h>
#include <unistd.h> /* write(2) */

/*
 * Assembly text writer (design sections 3.7, 4.9, 5.3; milestone
 * M5).
 *
 * The writer streams one FINALIZED spool to GNU assembler Intel
 * syntax text: it pulls records one at a time through
 * sc_spool_read and formats each into one reusable scratch arena
 * buffer, flushing to the caller owned descriptor with write(2)
 * when the buffer passes the flush threshold (the partial write
 * and EINTR retry pattern of src/test_harness.c; no stdio,
 * design 4.9). It never holds a second copy of the instruction
 * stream: the buffer holds at most the flush threshold plus one
 * line, and lines are flushed before the next record is read, so
 * resident text stays bounded no matter how large the function is
 * (design 5.3, section 15 prohibitions). The finalized
 * precondition is CHECKED, not assumed: sc_asm_create rejects an
 * unfinalized spool with SC_INVALID_ARGUMENT through
 * sc_spool_finalized (W5-R3 MINOR-5).
 *
 * LABEL NAME SCHEME (contract resolution, documented for the
 * review board in both this header and src/instruction.c): the
 * spool header carries function_identity but no function name,
 * and instruction.h exposes no header accessor, so the identity
 * reaches the writer stamped into record 0, the SC_OP_FUNCTION_
 * BEGIN record (aux holds the low 32 bits, reserved the high 32
 * bits; the spool stamps both). The writer renders the function
 * label as .Lsc_fn_<identity> and local labels as
 * .Lsc_<identity>_<label_id>, decimal, which satisfies design
 * 3.7's stable local name scheme (.Lsc_<function>_<label>) with
 * the identity standing for the function in M5; M6 wires real
 * function names and global symbols. The leading ".L" keeps both
 * forms local in GNU assembler, so no .globl is emitted in M5.
 *
 * SYMBOL NAMES (contract resolution, documented for the review
 * board): assembly.h hands the writer the live symbol table but
 * no interner, and symbol records carry interned name ids
 * (src/symbol.h), so a symbol name must be resolved through the
 * process wide identifier interner. The interner is a documented
 * singleton whose read services ignore the handle ("single
 * instance: the handle is not the state", src/interner.c;
 * sc_interner_lookup's contract even states NULL tolerance), so
 * the writer calls the spelling service without a borrowed
 * handle and range checks ids through sc_interner_count first to
 * stay off the interner's fatal diagnostic path. SYMBOL operands
 * carry the symbol table INDEX as symbol_id (src/symbol.h:
 * symbols are index addressed; the wave 5 expression engine
 * emits exactly that).
 *
 * SYNTAX PROFILE DATA (justified, not architecture data): the
 * size prefix words ("byte", "word", "dword", "qword"), the "ptr"
 * and "rip" keywords, and the operand separators are Intel
 * syntax profile facts, exactly like the directive spellings the
 * description carries through the sc_target_asm_* accessors;
 * target.h has no accessors for them, so they live in this
 * writer's own static tables. No register spelling, mnemonic,
 * condition name, or directive is ever hardcoded here: those all
 * come from the description.
 *
 * RENDERING RULES (deterministic, documented):
 *   - Each sc_asm_write_function call emits the full header
 *     block (the intel syntax and .text directive lines from the
 *     description, both re-emittable), the begin marker comment,
 *     every surviving record in order, and, when the spool ends
 *     with SC_OP_FUNCTION_END, the end marker comment.
 *   - TOMBSTONE records are skipped. SC_OP_FRAME_SIZE_PATCH
 *     records (M6 machinery) render as a comment carrying aux.
 *     An opcode the description does not name (empty mnemonic)
 *     renders conservatively as one comment line using the
 *     description's comment prefix: "<prefix> unknown opcode
 *     <n>". A text writer must not emit ".long 0" style padding
 *     for an instruction it cannot spell.
 *   - A mnemonic that embeds its condition (sc_target_mnemonic_
 *     takes_condition, the "setcc"/"jcc" pattern) is composed by
 *     replacing a trailing "cc" with sc_target_condition_name of
 *     the record's aux; a condition bearing mnemonic without the
 *     trailing "cc" renders verbatim. aux out of range is
 *     SC_CORRUPT_DATA.
 *   - REGISTER operands render through sc_target_resource_
 *     spelling at the operand width. MEMORY base and index
 *     registers are address registers and render at their own
 *     view width from sc_target_resource_width, not at the access
 *     width (the frame base is a 64 bit view; the access width
 *     selects only the size prefix).
 *   - IMMEDIATE operands render truncated to width: unsigned
 *     decimal for widths 1, 2, and 4, signed decimal for width 8
 *     (the simple deterministic rule the wave 5 brief selects;
 *     M5 immediates are small and nonnegative). The masks are a
 *     lossless projection, not a truncation guard: the spool
 *     validation already rejects immediate values that are not
 *     representable at the operand width (W5-R3 MOD-6), so every
 *     value that reaches this code renders whole.
 *   - MEMORY operands render "size ptr [base]", "size
 *     ptr [base+disp]", "size ptr [base+index]", "size
 *     ptr [base+index*scale+disp]", the absolute "size
 *     ptr [disp]", and the RIP relative "size ptr [rip+sym+off]"
 *     where the symbol name comes from the symbol table and the
 *     interned spelling, and the addend renders only when
 *     nonzero, as +n or -n.
 *   - Branch records carry their target as an SC_OPERAND_LABEL
 *     slot (the selector's recipe operand contract); record
 *     label_id is the spool's validated mirror and is not
 *     rendered (see src/instruction.c).
 *   - Every write is checked. A short write is retried, EINTR is
 *     retried, and a hard failure returns SC_IO_ERROR with the
 *     descriptor left open (the caller owns it and the
 *     transactional unlink of the temporary output, design 4.9).
 *
 * MODULE BOUNDARY (design 3.2): owns the formatting buffer state
 * and the counters of one writer. Must not own: the spool, the
 * target description, the symbol table, or the interner (all
 * borrowed; the spool is read only for the writer's lifetime),
 * any second copy of the instruction stream, and any heap
 * storage (the writer object and the buffer live in the caller
 * owned scratch arena; growth abandons the old buffer to the
 * arena).
 *
 * Statistics (design 10.3): bytes counts every byte handed to
 * write(2) successfully, records counts every record that
 * produced at least one output line (structural records and
 * unknown opcode comments included), skipped counts tombstones.
 */

/* Initial and flush threshold sizes for the formatting buffer:
 * I/O tuning parameters (design 4.9), not memory ceilings. The
 * buffer grows past the threshold only when a single line (a
 * long symbol name) needs it. */
#define SC_ASM_BUFFER_INITIAL ((size_t)4096u)
#define SC_ASM_FLUSH_THRESHOLD ((size_t)8192u)

struct SC_AsmWriter {
    SC_Spool *spool;         /* see the const note at sc_asm_create */
    const SC_TargetDesc *target;
    SC_SymbolTable *symbols;
    SC_Arena *scratch;

    uint64_t identity;       /* from the FUNCTION_BEGIN stamp */
    uint64_t record_count;   /* copied at create; the spool is
                              * read only for the writer lifetime */

    char *buffer;            /* scratch arena; abandoned on growth */
    size_t capacity;
    size_t used;

    int fd;                  /* write target during write_function */
    uint64_t stat_bytes;
    uint64_t stat_records;
    uint64_t stat_skipped;
};

/*
 * Intel syntax size prefix words and keywords, indexed by the
 * width class (1, 2, 4, 8 bytes). Syntax profile data of this
 * writer, not target data: see the file header justification.
 */
static const char *const sc_asm_size_word[4] = {
    "byte", "word", "dword", "qword"
};

static bool sc_asm_size_class(uint8_t width, uint32_t *cls)
{
    switch (width) {
    case 1u:
        *cls = 0u;
        return true;
    case 2u:
        *cls = 1u;
        return true;
    case 4u:
        *cls = 2u;
        return true;
    case 8u:
        *cls = 3u;
        return true;
    default:
        return false;
    }
}

static SC_String sc_asm_cstr(const char *text)
{
    SC_String out;
    size_t length = 0u;

    while (text[length] != '\0') {
        ++length;
    }
    out.data = text;
    out.length = length;
    return out;
}

/* ---- formatting buffer ------------------------------------------------ */

/*
 * Ensures room for n more bytes, growing by checked doubling (the
 * first allocation is SC_ASM_BUFFER_INITIAL). The old buffer is
 * abandoned to the borrowed scratch arena; the driver's per
 * function arena reset reclaims it.
 */
static SC_Status sc_asm_reserve(SC_AsmWriter *writer, size_t n)
{
    size_t capacity = writer->capacity;
    char *fresh;
    size_t i;

    if (writer->capacity - writer->used >= n) {
        return SC_OK;
    }
    while (capacity - writer->used < n) {
        if (capacity == 0u) {
            capacity = SC_ASM_BUFFER_INITIAL;
        } else if (ckd_mul(&capacity, capacity, 2u)) {
            return SC_OUT_OF_MEMORY;
        }
    }
    if (capacity == writer->capacity) {
        return SC_OK;
    }
    fresh = sc_arena_alloc(writer->scratch, capacity, 1u);
    if (fresh == NULL) {
        return SC_OUT_OF_MEMORY;
    }
    for (i = 0u; i < writer->used; ++i) {
        fresh[i] = writer->buffer[i];
    }
    writer->buffer = fresh;
    writer->capacity = capacity;
    return SC_OK;
}

static SC_Status sc_asm_put_bytes(SC_AsmWriter *writer, const char *data,
                                  size_t length)
{
    SC_Status status;

    if (length == 0u) {
        return SC_OK;
    }
    status = sc_asm_reserve(writer, length);
    if (status != SC_OK) {
        return status;
    }
    (void)sc_memcpy(writer->buffer + writer->used, data, length);
    writer->used += length;
    return SC_OK;
}

static SC_Status sc_asm_put_cstr(SC_AsmWriter *writer, const char *text)
{
    return sc_asm_put_bytes(writer, text,
                            sc_asm_cstr(text).length);
}

static SC_Status sc_asm_put_str(SC_AsmWriter *writer, SC_String text)
{
    if (text.length != 0u && text.data == NULL) {
        return SC_CORRUPT_DATA;
    }
    return sc_asm_put_bytes(writer, text.data, text.length);
}

static SC_Status sc_asm_put_u64(SC_AsmWriter *writer, uint64_t value)
{
    char digits[20]; /* at most 20 decimal digits */
    size_t count = 0u;
    size_t i;

    do {
        digits[count] = (char)('0' + (int)(value % 10u));
        ++count;
        value /= 10u;
    } while (value != 0u && count < sizeof(digits));
    {
        char out[20];
        size_t end = 0u;

        for (i = 0u; i < count; ++i) {
            out[end] = digits[count - 1u - i];
            ++end;
        }
        return sc_asm_put_bytes(writer, out, end);
    }
}

static SC_Status sc_asm_put_i64(SC_AsmWriter *writer, int64_t value)
{
    uint64_t magnitude;

    if (value >= 0) {
        return sc_asm_put_u64(writer, (uint64_t)value);
    }
    /* Negate without overflow: INT64_MIN's magnitude is computed
     * from value + 1. */
    magnitude = (uint64_t)(-(value + 1)) + 1u;
    {
        SC_Status status = sc_asm_put_cstr(writer, "-");

        if (status != SC_OK) {
            return status;
        }
    }
    return sc_asm_put_u64(writer, magnitude);
}

/*
 * Flushes the buffer to the writer's descriptor with the full
 * write retry pattern (short writes and EINTR retried,
 * src/test_harness.c). Bytes actually handed to the kernel are
 * counted even on a later failure so the statistics stay truthful.
 */
static SC_Status sc_asm_flush(SC_AsmWriter *writer)
{
    const char *cursor;
    size_t left;

    if (writer->used == 0u) {
        return SC_OK;
    }
    cursor = writer->buffer;
    left = writer->used;
    while (left > 0u) {
        ssize_t written = write(writer->fd, cursor, left);

        if (written < 0) {
            if (errno == EINTR) {
                continue;
            }
            writer->stat_bytes +=
                (uint64_t)(writer->used - left);
            return SC_IO_ERROR;
        }
        if (written == 0) {
            writer->stat_bytes +=
                (uint64_t)(writer->used - left);
            return SC_IO_ERROR; /* zero progress: no spinning */
        }
        cursor += (size_t)written;
        left -= (size_t)written;
    }
    writer->stat_bytes += (uint64_t)writer->used;
    writer->used = 0u;
    return SC_OK;
}

static SC_Status sc_asm_newline(SC_AsmWriter *writer)
{
    return sc_asm_put_bytes(writer, "\n", 1u);
}

/* ---- operand and record rendering ------------------------------------- */

/*
 * Resolves one interned name id to its spelling through the
 * process wide interner singleton (see the file header: the read
 * services are handle independent, and the id is range checked
 * against sc_interner_count first so the interner's defensive
 * fatal path stays unreachable from this writer).
 */
static SC_Status sc_asm_symbol_name(uint32_t name_id,
                                    SC_String *out_name)
{
    size_t live;

    if (name_id == 0u) {
        return SC_CORRUPT_DATA;
    }
    live = sc_interner_count(NULL);
    if ((size_t)name_id > live) {
        return SC_CORRUPT_DATA;
    }
    *out_name = sc_interner_spelling(NULL, name_id);
    if (out_name->length == 0u || out_name->data == NULL) {
        return SC_CORRUPT_DATA;
    }
    return SC_OK;
}

/*
 * Resolves a symbol id (a symbol table index) to its name: the
 * record first, then the interned spelling of its name id.
 */
static SC_Status sc_asm_symbol_spelling(SC_AsmWriter *writer,
                                        uint32_t symbol_id,
                                        SC_String *out_name)
{
    /* SYMBOL operands carry the symbol record index plus one: 0
     * is reserved for "no symbol" in the relocation union
     * (instruction.h), and symbol indices start at 0. The wave 5
     * review input found the unrepresentable index 0; the uniform
     * encoding is documented here and in src/expression.c. */
    const SC_Symbol *symbol =
        sc_symbol_get(writer->symbols, symbol_id - 1u);

    if (symbol == NULL) {
        return SC_CORRUPT_DATA;
    }
    return sc_asm_symbol_name(symbol->name_id, out_name);
}

/*
 * The register spelling for a memory address register: rendered at
 * the register view's own width (sc_target_resource_width), never
 * at the memory access width; the access width only selects the
 * size prefix word.
 */
static SC_Status sc_asm_address_register(SC_AsmWriter *writer, uint8_t id,
                                         SC_String *out_name)
{
    uint16_t bits;
    uint16_t bytes;

    if (id == 0u) {
        return SC_CORRUPT_DATA;
    }
    bits = sc_target_resource_width(writer->target, (SC_ResourceId)id);
    if (bits == 0u || (bits & 7u) != 0u || bits > 64u) {
        return SC_CORRUPT_DATA;
    }
    bytes = (uint16_t)(bits / 8u);
    *out_name = sc_target_resource_spelling(writer->target,
                                            (SC_ResourceId)id,
                                            (uint8_t)bytes);
    if (out_name->length == 0u || out_name->data == NULL) {
        return SC_CORRUPT_DATA;
    }
    return SC_OK;
}

static SC_Status sc_asm_render_memory(SC_AsmWriter *writer,
                                      const SC_Operand *op)
{
    SC_Status status;
    uint32_t cls;
    SC_String name;

    if (!sc_asm_size_class(op->width, &cls)) {
        return SC_CORRUPT_DATA; /* the spool validates widths */
    }
    status = sc_asm_put_cstr(writer, sc_asm_size_word[cls]);
    if (status != SC_OK) {
        return status;
    }
    status = sc_asm_put_cstr(writer, " ptr [");
    if (status != SC_OK) {
        return status;
    }

    if ((op->flags & SC_OPERAND_MEM_RIP) != 0u) {
        /* RIP relative: base, index, and scale are ignored by the
         * writer (instruction.h); the displacement is the symbolic
         * addend and renders only when nonzero. */
        status = sc_asm_put_cstr(writer, "rip");
        if (status != SC_OK) {
            return status;
        }
        if (op->value.memory.symbol_id != 0u) {
            status = sc_asm_symbol_spelling(
                writer, op->value.memory.symbol_id, &name);
            if (status != SC_OK) {
                return status;
            }
            status = sc_asm_put_cstr(writer, "+");
            if (status != SC_OK) {
                return status;
            }
            status = sc_asm_put_str(writer, name);
            if (status != SC_OK) {
                return status;
            }
        }
        if (op->value.memory.displacement != 0) {
            if (op->value.memory.displacement > 0) {
                status = sc_asm_put_cstr(writer, "+");
            } else {
                status = sc_asm_put_cstr(writer, "-");
            }
            if (status != SC_OK) {
                return status;
            }
            if (op->value.memory.displacement ==
                INT64_MIN) {
                /* The only magnitude uint64 cannot hold; render the
                 * full 9223372036854775808. */
                status = sc_asm_put_u64(
                    writer, (uint64_t)9223372036854775808ull);
            } else {
                status = sc_asm_put_u64(
                    writer,
                    (uint64_t)(op->value.memory.displacement < 0
                                   ? -op->value.memory.displacement
                                   : op->value.memory.displacement));
            }
            if (status != SC_OK) {
                return status;
            }
        }
        return sc_asm_put_cstr(writer, "]");
    }

    /* Base and index forms. */
    if (op->base != 0u) {
        status = sc_asm_address_register(writer, op->base, &name);
        if (status != SC_OK) {
            return status;
        }
        status = sc_asm_put_str(writer, name);
        if (status != SC_OK) {
            return status;
        }
    }
    if (op->index != 0u) {
        status = sc_asm_put_cstr(writer, "+");
        if (status != SC_OK) {
            return status;
        }
        status = sc_asm_address_register(writer, op->index, &name);
        if (status != SC_OK) {
            return status;
        }
        status = sc_asm_put_str(writer, name);
        if (status != SC_OK) {
            return status;
        }
        if (op->scale != 0u) {
            status = sc_asm_put_cstr(writer, "*");
            if (status != SC_OK) {
                return status;
            }
            status = sc_asm_put_u64(writer, (uint64_t)op->scale);
            if (status != SC_OK) {
                return status;
            }
        }
    }
    if (op->value.memory.displacement != 0 ||
        (op->base == 0u && op->index == 0u)) {
        /* The displacement renders when nonzero, and always for
         * the absolute form [disp] (an empty bracket pair is not
         * a valid operand). */
        if (op->base != 0u || op->index != 0u) {
            status = sc_asm_put_cstr(
                writer,
                op->value.memory.displacement > 0 ? "+" : "-");
            if (status != SC_OK) {
                return status;
            }
        }
        if (op->value.memory.displacement == INT64_MIN) {
            status = sc_asm_put_u64(
                writer, (uint64_t)9223372036854775808ull);
        } else {
            status = sc_asm_put_u64(
                writer,
                (uint64_t)(op->value.memory.displacement < 0
                               ? -op->value.memory.displacement
                               : op->value.memory.displacement));
        }
        if (status != SC_OK) {
            return status;
        }
    }
    return sc_asm_put_cstr(writer, "]");
}

static SC_Status sc_asm_render_operand(SC_AsmWriter *writer,
                                       const SC_Instruction *record,
                                       uint8_t slot)
{
    const SC_Operand *op = &record->operands[slot];
    SC_Status status;
    SC_String name;

    switch (op->kind) {
    case SC_OPERAND_REGISTER:
        name = sc_target_resource_spelling(writer->target,
                                           (SC_ResourceId)op->reg,
                                           op->width);
        if (name.length == 0u || name.data == NULL) {
            return SC_CORRUPT_DATA;
        }
        return sc_asm_put_str(writer, name);
    case SC_OPERAND_IMMEDIATE:
        /* Project to width; unsigned below 8 bytes, signed at 8
         * (the deterministic rule documented in the file header).
         * The uint64 to int64 reinterpretation at width 8 relies
         * on the toolchain's modulo conversion (gcc), the value
         * being the instruction's immediate bit pattern. The
         * spool guarantees the value is representable at the
         * width (zero or sign extended), so the masks below lose
         * nothing (W5-R3 MOD-6). */
        if (op->width == 8u) {
            return sc_asm_put_i64(writer,
                                  (int64_t)op->value.immediate);
        }
        if (op->width == 4u) {
            return sc_asm_put_u64(
                writer, op->value.immediate & 0xFFFFFFFFu);
        }
        if (op->width == 2u) {
            return sc_asm_put_u64(writer,
                                  op->value.immediate & 0xFFFFu);
        }
        if (op->width == 1u) {
            return sc_asm_put_u64(writer,
                                  op->value.immediate & 0xFFu);
        }
        return SC_CORRUPT_DATA;
    case SC_OPERAND_MEMORY:
        return sc_asm_render_memory(writer, op);
    case SC_OPERAND_LABEL:
        if (op->value.label_id == 0u) {
            return SC_CORRUPT_DATA;
        }
        status = sc_asm_put_cstr(writer, ".Lsc_");
        if (status != SC_OK) {
            return status;
        }
        status = sc_asm_put_u64(writer, writer->identity);
        if (status != SC_OK) {
            return status;
        }
        status = sc_asm_put_cstr(writer, "_");
        if (status != SC_OK) {
            return status;
        }
        return sc_asm_put_u64(writer, (uint64_t)op->value.label_id);
    case SC_OPERAND_SYMBOL:
        status = sc_asm_symbol_spelling(writer, op->value.symbol_id,
                                        &name);
        if (status != SC_OK) {
            return status;
        }
        return sc_asm_put_str(writer, name);
    default:
        return SC_CORRUPT_DATA; /* includes NONE in an active slot */
    }
}

/*
 * One comment line: "<prefix> <text> <number>". The comment
 * prefix comes from the description (syntax profile data).
 */
static SC_Status sc_asm_comment_u64(SC_AsmWriter *writer, const char *text,
                                    uint64_t number)
{
    SC_Status status;

    status = sc_asm_put_str(
        writer, sc_target_asm_comment_prefix(writer->target));
    if (status != SC_OK) {
        return status;
    }
    status = sc_asm_put_cstr(writer, " ");
    if (status != SC_OK) {
        return status;
    }
    status = sc_asm_put_cstr(writer, text);
    if (status != SC_OK) {
        return status;
    }
    status = sc_asm_put_cstr(writer, " ");
    if (status != SC_OK) {
        return status;
    }
    status = sc_asm_put_u64(writer, number);
    if (status != SC_OK) {
        return status;
    }
    return sc_asm_newline(writer);
}

static SC_Status sc_asm_render_record(SC_AsmWriter *writer,
                                      const SC_Instruction *record)
{
    SC_Status status;
    SC_String mnemonic;
    uint8_t slot;

    switch (record->opcode) {
    case SC_OP_TOMBSTONE:
        ++writer->stat_skipped;
        return SC_OK;
    case SC_OP_LABEL:
        if (record->label_id == 0u) {
            return SC_CORRUPT_DATA;
        }
        status = sc_asm_put_cstr(writer, ".Lsc_");
        if (status != SC_OK) {
            return status;
        }
        status = sc_asm_put_u64(writer, writer->identity);
        if (status != SC_OK) {
            return status;
        }
        status = sc_asm_put_cstr(writer, "_");
        if (status != SC_OK) {
            return status;
        }
        status = sc_asm_put_u64(writer, (uint64_t)record->label_id);
        if (status != SC_OK) {
            return status;
        }
        status = sc_asm_put_cstr(writer, ":");
        if (status != SC_OK) {
            return status;
        }
        ++writer->stat_records;
        return sc_asm_newline(writer);
    case SC_OP_FUNCTION_BEGIN:
        status = sc_asm_put_cstr(writer, ".Lsc_fn_");
        if (status != SC_OK) {
            return status;
        }
        status = sc_asm_put_u64(writer, writer->identity);
        if (status != SC_OK) {
            return status;
        }
        status = sc_asm_put_cstr(writer, ":");
        if (status != SC_OK) {
            return status;
        }
        ++writer->stat_records;
        return sc_asm_newline(writer);
    case SC_OP_FUNCTION_END:
        ++writer->stat_records;
        return sc_asm_comment_u64(writer, "end function",
                                  writer->identity);
    case SC_OP_FRAME_SIZE_PATCH:
        ++writer->stat_records;
        return sc_asm_comment_u64(writer, "frame size patch",
                                  (uint64_t)record->aux);
    default:
        break;
    }

    if (record->opcode < SC_OP_TARGET_FIRST) {
        /* Undefined structural ids cannot pass the spool's append
         * validation; a stream that contains one anyway is
         * corrupt. */
        return SC_CORRUPT_DATA;
    }

    mnemonic = sc_target_opcode_mnemonic(
        writer->target, (SC_TargetOpcode)record->opcode);
    if (mnemonic.length == 0u || mnemonic.data == NULL) {
        /* Unknown opcode: one conservative comment line, never a
         * fabricated instruction (see the file header). */
        ++writer->stat_records;
        return sc_asm_comment_u64(writer, "unknown opcode",
                                  (uint64_t)record->opcode);
    }

    if (sc_target_mnemonic_takes_condition(
            writer->target, (SC_TargetOpcode)record->opcode)) {
        SC_String condition;
        uint16_t count = sc_target_condition_count(writer->target);

        if ((uint32_t)record->aux >= (uint32_t)count ||
            record->aux > UINT8_MAX) {
            return SC_CORRUPT_DATA;
        }
        condition = sc_target_condition_name(
            writer->target, (uint8_t)record->aux);
        if (condition.length == 0u || condition.data == NULL) {
            return SC_CORRUPT_DATA;
        }
        /* Replace the trailing "cc" placeholder with the condition
         * name; a condition bearing mnemonic without the trailing
         * "cc" renders verbatim before the condition. */
        if (mnemonic.length >= 2u &&
            mnemonic.data[mnemonic.length - 1u] == 'c' &&
            mnemonic.data[mnemonic.length - 2u] == 'c') {
            status = sc_asm_put_bytes(writer, mnemonic.data,
                                      mnemonic.length - 2u);
        } else {
            status = sc_asm_put_str(writer, mnemonic);
        }
        if (status != SC_OK) {
            return status;
        }
        status = sc_asm_put_str(writer, condition);
        if (status != SC_OK) {
            return status;
        }
    } else {
        status = sc_asm_put_str(writer, mnemonic);
        if (status != SC_OK) {
            return status;
        }
    }

    for (slot = 0u; slot < record->operand_count; ++slot) {
        /* One blank separates the mnemonic from the first operand
         * and every operand from the next (GNU as Intel syntax);
         * the wave 5 review input found the missing separator. */
        status = sc_asm_put_cstr(writer,
                                 slot == 0u ? " " : ", ");
        if (status != SC_OK) {
            return status;
        }
        status = sc_asm_render_operand(writer, record, slot);
        if (status != SC_OK) {
            return status;
        }
    }
    ++writer->stat_records;
    return sc_asm_newline(writer);
}

/* ---- public interface ------------------------------------------------- */

SC_Status sc_asm_create(SC_AsmWriter **out, const SC_Spool *spool,
                        const SC_TargetDesc *target,
                        SC_SymbolTable *symbols,
                        SC_Arena *scratch)
{
    SC_AsmWriter *writer;
    SC_Instruction begin;
    SC_Status status;

    if (out == NULL || spool == NULL || target == NULL || symbols == NULL ||
        scratch == NULL) {
        return SC_INVALID_ARGUMENT;
    }
    *out = NULL;

    if (!sc_spool_finalized(spool)) {
        /* The finalized precondition is enforced, not assumed
         * (W5-R3 MINOR-5): before finalize the on disk header
         * count is not authoritative and label validation has
         * not run, so the stream the writer would render is not
         * the final one. */
        return SC_INVALID_ARGUMENT;
    }

    /*
     * The frozen assembly.h contract hands the writer a const
     * spool: the writer never appends, rewrites, or finalizes.
     * The equally frozen sc_spool_read signature takes a mutable
     * handle because a read may flush the spool's append buffer;
     * over a finalized spool (the writer's precondition) that
     * flush is a no operation, so the read path performs no
     * mutation. The one qualification cast is confined to this
     * line and documented here and in the file header.
     */
    {
        /* One writer object: borrowed scratch arena. */
        writer = sc_arena_alloc_zero(scratch, sizeof *writer,
                                     _Alignof(SC_AsmWriter));
        if (writer == NULL) {
            return SC_OUT_OF_MEMORY;
        }
        writer->spool = (SC_Spool *)(uintptr_t)spool;
    }
    writer->target = target;
    writer->symbols = symbols;
    writer->scratch = scratch;
    writer->fd = -1;
    writer->record_count = sc_spool_count(spool);
    if (writer->record_count == 0u) {
        /* The identity rides the FUNCTION_BEGIN record; a spool
         * without it cannot be rendered (see the file header). */
        return SC_INVALID_ARGUMENT;
    }
    status = sc_spool_read(writer->spool, 0u, &begin);
    if (status != SC_OK) {
        return status;
    }
    if (begin.opcode != SC_OP_FUNCTION_BEGIN) {
        return SC_INVALID_ARGUMENT;
    }
    writer->identity = (uint64_t)begin.aux |
                       ((uint64_t)begin.reserved << 32);

    *out = writer;
    return SC_OK;
}

void sc_asm_destroy(SC_AsmWriter *writer)
{
    /* All writer storage is borrowed scratch arena memory; nothing
     * is released here (the codebase singleton destroy pattern). */
    (void)writer;
}

SC_Status sc_asm_write_function(SC_AsmWriter *writer, int fd)
{
    SC_Status status;
    uint64_t index;

    if (writer == NULL || fd < 0) {
        return SC_INVALID_ARGUMENT;
    }
    writer->fd = fd;
    writer->used = 0u;

    /* Header block: both directive lines come from the description
     * (design 5.3); re-emitting them per function is idempotent. */
    status = sc_asm_put_str(
        writer, sc_target_asm_intel_syntax_directive(writer->target));
    if (status != SC_OK) {
        return status;
    }
    status = sc_asm_newline(writer);
    if (status != SC_OK) {
        return status;
    }
    status = sc_asm_put_str(
        writer, sc_target_asm_text_directive(writer->target));
    if (status != SC_OK) {
        return status;
    }
    status = sc_asm_newline(writer);
    if (status != SC_OK) {
        return status;
    }
    status = sc_asm_comment_u64(writer, "function", writer->identity);
    if (status != SC_OK) {
        return status;
    }

    for (index = 0u; index < writer->record_count; ++index) {
        SC_Instruction record;

        status = sc_spool_read(writer->spool, index, &record);
        if (status != SC_OK) {
            return status;
        }
        status = sc_asm_render_record(writer, &record);
        if (status != SC_OK) {
            return status;
        }
        /* Keep resident text bounded: flush past the threshold so
         * the buffer never accumulates a second copy of the
         * stream (design 5.3). */
        if (writer->used >= SC_ASM_FLUSH_THRESHOLD) {
            status = sc_asm_flush(writer);
            if (status != SC_OK) {
                return status;
            }
        }
    }
    return sc_asm_flush(writer);
}

uint64_t sc_asm_stat_bytes(const SC_AsmWriter *writer)
{
    if (writer == NULL) {
        return 0u;
    }
    return writer->stat_bytes;
}

uint64_t sc_asm_stat_records(const SC_AsmWriter *writer)
{
    if (writer == NULL) {
        return 0u;
    }
    return writer->stat_records;
}

uint64_t sc_asm_stat_skipped(const SC_AsmWriter *writer)
{
    if (writer == NULL) {
        return 0u;
    }
    return writer->stat_skipped;
}
